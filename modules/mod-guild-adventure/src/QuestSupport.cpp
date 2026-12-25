/*
 * QuestSupport implementation. See QuestSupport.h.
 */

#include "QuestSupport.h"
#include "Formulas.h"
#include "GameTime.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Config.h"
#include "Fishing.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "QuestEvents.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldIndex.h"
#include <algorithm>
#include <mutex>

using namespace GuildAdventure;

namespace
{
    // The planner's failure reason that says "it cannot be done" (FailQuest in OrderService.cpp); deaths and quest NPCs
    // that did not answer say something about the bot or the moment, not about the quest.
    constexpr char const* NoProgress = "no_progress";

    // A quest item the bot would have to use: it has a spell cast on use. Quests that complete through such an item are
    // not "scripted events" here (the planner's quest interactions deal with them).
    bool HasUseSpell(uint32 itemId)
    {
        ItemTemplate const* item = itemId ? sObjectMgr->GetItemTemplate(itemId) : nullptr;
        if (!item)
            return false;
        for (_Spell const& spell : item->Spells)
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                return true;
        return false;
    }

    bool HasQuestItemToUse(Quest const* quest)
    {
        if (HasUseSpell(quest->GetSrcItemId()))
            return true;
        for (uint32 item : quest->ItemDrop)
            if (HasUseSpell(item))
                return true;
        return false;
    }

    // Re-entrancy guard: IsProviderSubQuestCandidate calls player->CanTakeQuest(), which invokes MayTake() via CP-9.
    thread_local bool sInProviderSubQuestCheck = false;

    struct ScopedProviderCheck
    {
        bool prev;
        ScopedProviderCheck() : prev(sInProviderSubQuestCheck) { sInProviderSubQuestCheck = true; }
        ~ScopedProviderCheck() { sInProviderSubQuestCheck = prev; }
    };

    bool IsHolidayOrEventQuest(Quest const* quest)
    {
        if (!quest)
            return false;
        if (quest->IsSeasonal())
            return true;
        switch (-quest->GetZoneOrSort())
        {
            case QUEST_SORT_SEASONAL:
            case QUEST_SORT_SPECIAL:
            case QUEST_SORT_DARKMOON_FAIRE:
            case QUEST_SORT_LUNAR_FESTIVAL:
            case QUEST_SORT_INVASION:
            case QUEST_SORT_MIDSUMMER:
            case QUEST_SORT_BREWFEST:
            case QUEST_SORT_NOBLEGARDEN:
            case QUEST_SORT_PILGRIMS_BOUNTY:
            case QUEST_SORT_LOVE_IS_IN_THE_AIR:
                return true;
            default:
                return false;
        }
    }

    uint32 ProviderRewardCountFor(Quest const* provQ, uint32 itemId)
    {
        if (!provQ || !itemId)
            return 1u;
        for (uint8 i = 0; i < QUEST_REWARDS_COUNT; ++i)
            if (provQ->RewardItemId[i] == itemId && provQ->RewardItemIdCount[i] > 0)
                return provQ->RewardItemIdCount[i];
        for (uint8 i = 0; i < QUEST_REWARD_CHOICES_COUNT; ++i)
            if (provQ->RewardChoiceItemId[i] == itemId && provQ->RewardChoiceItemCount[i] > 0)
                return provQ->RewardChoiceItemCount[i];
        return 1u;
    }

    void NoteProtectedItem(uint32 itemId, uint32 neededCount, std::unordered_set<uint32>& outProtectedItems,
        std::unordered_map<uint32, uint32>* outProtectedCounts)
    {
        if (!itemId)
            return;
        outProtectedItems.insert(itemId);
        if (outProtectedCounts)
        {
            uint32& slot = (*outProtectedCounts)[itemId];
            slot = std::max<uint32>(slot, std::max<uint32>(1u, neededCount));
        }
    }

    void CollectTransitiveProviderSubQuestsImpl(Player* player, uint32 questId, int depth, uint32 turnsNeeded,
        std::unordered_set<uint32>& visited, std::vector<uint32>& outSubQuests,
        std::unordered_set<uint32>& outProtectedItems, std::unordered_map<uint32, uint32>* outProtectedCounts)
    {
        if (!player || !questId || depth > 4 || !visited.insert(questId).second)
            return;
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
            return;
        uint32 const mult = std::max<uint32>(1u, turnsNeeded);

        if (uint32 const srcItem = quest->GetSrcItemId())
            NoteProtectedItem(srcItem, std::max<uint32>(1u, quest->GetSrcItemCount()), outProtectedItems, outProtectedCounts);
        for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
            if (quest->ItemDrop[i])
                NoteProtectedItem(quest->ItemDrop[i], std::max<uint32>(1u, quest->ItemDropQuantity[i]), outProtectedItems, outProtectedCounts);

        // Follow prerequisite chain (PrevQuestId > 0) when this sub-quest is still gated behind a prereq.
        if (depth > 0)
        {
            int32 const prev = quest->GetPrevQuestId();
            if (prev > 0 && !player->GetQuestRewardStatus(uint32(prev)))
            {
                uint32 const prevId = uint32(prev);
                if (std::find(outSubQuests.begin(), outSubQuests.end(), prevId) == outSubQuests.end())
                    outSubQuests.push_back(prevId);
                CollectTransitiveProviderSubQuestsImpl(player, prevId, depth + 1, 1u, visited, outSubQuests,
                    outProtectedItems, outProtectedCounts);
            }
        }

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 const reqItem = quest->RequiredItemId[i];
            uint32 const reqCount = quest->RequiredItemCount[i];
            if (!reqItem || !reqCount)
                continue;
            uint32 const scaledNeed = reqCount * mult;
            NoteProtectedItem(reqItem, scaledNeed, outProtectedItems, outProtectedCounts);
            uint32 const have = player->GetItemCount(reqItem, false);
            if (have >= scaledNeed)
                continue;
            uint32 const stillNeed = scaledNeed - have;

            for (uint32 pqid : sWorldIndex.GetQuestsRewarding(reqItem))
            {
                Quest const* provQ = sObjectMgr->GetQuestTemplate(pqid);
                uint32 lockedByPrev = 0;
                if (!QuestSupport::IsProviderSubQuestCandidate(player, provQ, questId, lockedByPrev))
                    continue;
                if (lockedByPrev)
                {
                    if (std::find(outSubQuests.begin(), outSubQuests.end(), lockedByPrev) == outSubQuests.end())
                        outSubQuests.push_back(lockedByPrev);
                    CollectTransitiveProviderSubQuestsImpl(player, lockedByPrev, depth + 1, 1u, visited, outSubQuests,
                        outProtectedItems, outProtectedCounts);
                }
                if (std::find(outSubQuests.begin(), outSubQuests.end(), pqid) == outSubQuests.end())
                    outSubQuests.push_back(pqid);
                uint32 const rewPerTurn = ProviderRewardCountFor(provQ, reqItem);
                uint32 const subTurns = provQ->IsRepeatable() ? ((stillNeed + rewPerTurn - 1u) / rewPerTurn) : 1u;
                CollectTransitiveProviderSubQuestsImpl(player, pqid, depth + 1, subTurns, visited, outSubQuests,
                    outProtectedItems, outProtectedCounts);
            }
        }
    }
}

char const* GuildAdventure::ToString(QuestVerdict verdict)
{
    switch (verdict)
    {
        case QuestVerdict::Supported:     return "supported";
        case QuestVerdict::Listed:        return "listed";
        case QuestVerdict::ScriptedEvent: return "scripted event";
        case QuestVerdict::Learned:       return "learned";
        case QuestVerdict::BeyondCap:     return "beyond the level cap";
    }
    return "supported";
}

QuestSupport& QuestSupport::Instance()
{
    static QuestSupport instance;
    return instance;
}

void QuestSupport::Load()
{
    // What the planner can do about script events comes first: such a quest is not left alone.
    sQuestEvents.Load();

    uint32 const start = getMSTime();
    std::unordered_map<uint32, Entry> entries;
    std::unordered_map<uint32, std::unordered_set<uint32>> blockedBy;
    uint32 listed = 0, scripted = 0, learned = 0, played = 0;

    // (1) The hand-checked list. A row with a setting applies only while that module setting is on (a setting that
    // does not exist, because the feature is not installed, counts as off).
    uint32 inactive = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT quest_id, reason, setting FROM ga_quest_block_template"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const questId = fields[0].Get<uint32>();
            std::string const setting = fields[2].Get<std::string>();
            if (!setting.empty() && !sConfigMgr->GetOption<bool>("GuildAdventure." + setting, false, false))
            {
                ++inactive;
                continue;
            }
            if (!sObjectMgr->GetQuestTemplate(questId))
            {
                LOG_ERROR("module", "mod-guild-adventure: ga_quest_block_template lists unknown quest {}, skipped", questId);
                continue;
            }
            entries[questId] = { QuestVerdict::Listed, fields[1].Get<std::string>() };
            ++listed;
        } while (result->NextRow());
    }

    // (1b) Quests of content beyond the level cap: a quest whose zone lies in a region the level cap closes (Outland and
    // Northrend at a cap of 60, WorldIndex::IsRegionBeyondCap) is given in classic zones too, and it sends the character
    // there. "Through the Dark Portal" (9407, its Alliance twin 10119) is taken from the heralds in the Blasted Lands at
    // level 58, and its ender stands in Hellfire Peninsula, behind the Dark Portal (the owner: classic content only,
    // 2026-12-03). Only while the zones are held to the level cap and some are loaded (the region's test asks them).
    uint32 beyondCap = 0;
    if (GetSettings().zonesWithinLevelCap && !sGuildAdventureMgr.GetZones().empty())
    {
        for (auto const& [questId, quest] : sObjectMgr->GetQuestTemplates())
        {
            if (entries.count(questId) || quest->GetZoneOrSort() <= 0)
                continue;
            AreaTableEntry const* area = sAreaTableStore.LookupEntry(uint32(quest->GetZoneOrSort()));
            if (!area)
                continue;
            Region const region = GetRegion(area->mapid, area->zone ? area->zone : area->ID);
            if (!sWorldIndex.IsRegionBeyondCap(region))
                continue;
            entries[questId] = { QuestVerdict::BeyondCap, Acore::StringFormat("content beyond the level cap ({})", ToString(region)) };
            ++beyondCap;
        }
    }

    // (2) Quests that complete through a script event: the "exploration or event" flag without an area trigger to walk
    // into and without a quest item to use.
    std::unordered_set<uint32> explored;
    if (QueryResult result = WorldDatabase.Query("SELECT quest FROM areatrigger_involvedrelation"))
    {
        do
            explored.insert(result->Fetch()[0].Get<uint32>());
        while (result->NextRow());
    }

    // Escorts: the quest giver walks a waypoint path once the quest is taken. Its path is either in script_waypoint
    // (C++ escort scripts) or started by its SmartAI (action 53, "waypoint start", in its own script or in one of its
    // timed action lists, whose ids are entry * 100 + n). The planner follows such an NPC (OrderService, task "escort").
    std::unordered_set<uint32> walkers;
    std::unordered_map<uint32, uint32> escorts;
    // Escorts are always looked for: whether a bot does them is its bot setting Quests.Escorts (IsLeftAlone).
    {
        if (QueryResult result = WorldDatabase.Query("SELECT DISTINCT entry FROM script_waypoint"))
        {
            do
                walkers.insert(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());
        }
        if (QueryResult result = WorldDatabase.Query("SELECT DISTINCT entryorguid, source_type FROM smart_scripts WHERE action_type = 53 "
            "AND source_type IN (0, 9) AND entryorguid > 0"))
        {
            do
            {
                Field* fields = result->Fetch();
                int64 const id = fields[0].Get<int64>();
                walkers.insert(uint32(fields[1].Get<uint8>() == 9 ? id / 100 : id));
            } while (result->NextRow());
        }
    }
    auto escortOf = [&](uint32 questId) -> uint32
    {
        if (QuestRelations const* relations = sObjectMgr->GetCreatureQuestRelationMap())
            for (auto const& [entry, quest] : *relations)
                if (quest == questId && walkers.count(entry))
                    return entry;
        return 0;
    };
    for (auto const& [questId, quest] : sObjectMgr->GetQuestTemplates())
    {
        if (!quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT) || explored.count(questId) || entries.count(questId))
            continue;
        // A kill, object or item objective beside the event: the bots try those (for some of them the script event is
        // the kill itself); what really cannot be done ends up learned. Note: zero-objective EXPLORATION_OR_EVENT
        // quests that only carry a StartItem (such as a cage key with no RequiredNpcOrGo/RequiredItemId, e.g. Q2969)
        // cannot be resolved by QuestInteraction unless given an explicit QuestEvents plan, so do not blindly exempt
        // them via HasQuestItemToUse before checking hasObjective and QuestEvents.
        bool hasObjective = false;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT && !hasObjective; ++i)
            hasObjective = quest->RequiredNpcOrGo[i] != 0;
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT && !hasObjective; ++i)
            hasObjective = quest->RequiredItemId[i] != 0;
        if (hasObjective)
            continue;
        // An event the planner can play (QuestEvents: a talk, an event at the giver, an NPC to lead). A talk whose
        // credit was traced comes before the guess "its giver walks somewhere, so it is an escort" (J.D. Collie walks
        // for one of his quests; the three pylon quests are talks to the pylons).
        QuestEventPlan const* event = sQuestEvents.GetEventPlan(questId);
        if (event && event->kind == QuestEventKind::Talk)
        {
            ++played;
            continue;
        }
        if (uint32 const walker = walkers.empty() ? 0 : escortOf(questId))
        {
            escorts[questId] = walker;
            continue;
        }
        if (event)
        {
            ++played;
            continue;
        }
        entries[questId] = { QuestVerdict::ScriptedEvent, "completes through a script event (defence, talk, an NPC that follows)" };
        ++scripted;
    }

    // (3) What the guild bots learned the hard way.
    uint32 const needed = GetSettings().questsLearnedBlockBots;
    if (QueryResult result = CharacterDatabase.Query("SELECT quest_id, bot_guid FROM ga_bot_quest_block WHERE blocked = 1 AND reason = '{}'",
        NoProgress))
    {
        do
        {
            Field* fields = result->Fetch();
            blockedBy[fields[0].Get<uint32>()].insert(fields[1].Get<uint32>());
        } while (result->NextRow());
    }
    if (needed)
    {
        for (auto const& [questId, bots] : blockedBy)
        {
            if (bots.size() < needed || entries.count(questId))
                continue;
            entries[questId] = { QuestVerdict::Learned, Acore::StringFormat("{} guild bots made no progress on it", bots.size()) };
            ++learned;
        }
    }

    {
        std::unique_lock lock(_lock);
        _entries = std::move(entries);
        _blockedBy = std::move(blockedBy);
        _escorts = std::move(escorts);
    }

    std::size_t escortCount = 0;
    {
        std::shared_lock lock(_lock);
        escortCount = _escorts.size();
    }
    LOG_INFO("module", "mod-guild-adventure: quest support: {} listed ({} more wait for their setting), {} beyond the level cap, "
        "{} scripted events, {} learned quests are left alone by AI-played characters{}; {} escort quests are followed, {} event "
        "quests are played ({} ms)", listed, inactive, beyondCap, scripted, learned, GetSettings().questsFilter ? "" : " (filter off)",
        escortCount, played, GetMSTimeDiffToNow(start));
}

QuestVerdict QuestSupport::GetVerdict(uint32 questId) const
{
    std::shared_lock lock(_lock);
    auto itr = _entries.find(questId);
    return itr != _entries.end() ? itr->second.verdict : QuestVerdict::Supported;
}

std::string QuestSupport::GetReason(uint32 questId) const
{
    std::shared_lock lock(_lock);
    auto itr = _entries.find(questId);
    return itr != _entries.end() ? itr->second.reason : std::string();
}

uint32 QuestSupport::GetEscortNpc(uint32 questId) const
{
    std::shared_lock lock(_lock);
    auto itr = _escorts.find(questId);
    return itr != _escorts.end() ? itr->second : 0;
}

void QuestSupport::NoteDropped(ObjectGuid guid, uint32 questId, uint32 untilUnix)
{
    std::unique_lock lock(_lock);
    _dropped[(uint64(guid.GetCounter()) << 32) | questId] = untilUnix;
}

bool QuestSupport::WasDropped(ObjectGuid guid, uint32 questId) const
{
    std::shared_lock lock(_lock);
    auto itr = _dropped.find((uint64(guid.GetCounter()) << 32) | questId);
    return itr != _dropped.end() && itr->second > uint32(GameTime::GetGameTime().count());
}

std::vector<std::pair<uint32, uint32>> QuestSupport::DroppedBy(ObjectGuid guid) const
{
    std::vector<std::pair<uint32, uint32>> quests;
    uint32 const now = uint32(GameTime::GetGameTime().count());
    std::shared_lock lock(_lock);
    for (auto const& [key, until] : _dropped)
        if (uint32(key >> 32) == guid.GetCounter() && until > now)
            quests.emplace_back(uint32(key & 0xFFFFFFFFu), until);
    return quests;
}

bool QuestSupport::MayTake(Player* player, Quest const* quest) const
{
    if (!quest || !GetSettings().questsFilter)
        return true;
    // Only characters the AI plays (a bot, a watched character, a planned leader): their owner takes what he likes.
    if (!BotDriver::GetAI(player))
        return true;
    // While evaluating candidate provider sub-quests, only apply the left-alone verdict (skip grey/dropped/free-slot
    // vetoes so needed grey or direct-turn-in sub-quests are still recognized).
    if (sInProviderSubQuestCheck)
        return !IsLeftAlone(player, quest->GetQuestId());

    bool const isProvider = IsNeededAsProviderSubQuest(player, quest->GetQuestId());
    bool const isClassSpell = sWorldIndex.QuestTeachesUnlearnedSpell(player, quest->GetQuestId());
    // Not what the planner has just dropped to keep the quest log open (unless now needed as a provider sub-quest).
    if (!isProvider && WasDropped(player->GetGUID(), quest->GetQuestId()))
        return false;
    // Never accept a quest whose Unique fixed reward item the bot already owns (e.g. Argent Dawn Commission, Standard
    // Issue Flare Gun): Player::CanRewardQuest(quest, choice, false) would refuse the turn-in with CANT_CARRY_MORE_OF_THIS.
    if (!isProvider && OwnsUniqueQuestReward(player, quest))
        return false;
    // Azshara Tower repeatable teleporter quests (Sanath Lim-yo 3503, Nyrill 3421) are used only by LocalPortal routing.
    if (quest->GetQuestId() == 3503u || quest->GetQuestId() == 3421u)
        return false;
    // Repeatable Writs / reputation turn-ins are done at most once per bot in AUTO / quest mode: AzerothCore records
    // first completion in m_RewardedQuests (IsQuestRewarded) even though GetQuestRewardStatus returns false for repeats.
    if (!isProvider && quest->IsRepeatable() &&
        (quest->IsDailyOrWeekly() || quest->IsMonthly() || quest->IsDFQuest() || quest->IsPVPQuest() ||
         player->IsQuestRewarded(quest->GetQuestId())))
        return false;
    // The last two slots of the quest log stay free. mod-playerbots' NewRpg empties a log with fewer than two free
    // slots the next time it looks at a quest giver (NewRpgBaseAction::OrganizeQuestLog): quests far below the bot and
    // quests of other zones go, finished ones included, and NewRpg takes quests in passing. (A shaman's finished quest
    // was dropped on the ship to its hand-in, after it had taken four quests in two cities on the way; it sailed back.)
    // The planner itself picks quests up only with three slots free. Direct turn-in provider sub-quests never consume a
    // quest log slot; normal provider sub-quests and unlearned spell-teaching class quests only need one free slot.
    if (!(isProvider && IsDirectTurnInQuest(quest)))
    {
        uint32 freeSlots = 0;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (!player->GetQuestSlotQuestId(slot))
                ++freeSlots;
        if (freeSlots <= ((isProvider || isClassSpell) ? 0u : 2u))
            return false;
    }
    // A quest that is grey for the character is not taken where it would be abandoned at the next look
    // (Quests.AbandonGrey): an item in a shaman's bags started "Signs of the Legion" 59 times in an hour.
    // Needed provider sub-quests and spell-teaching class quests whose spell is not yet learned are exempt.
    if (!isProvider && !isClassSpell && quest->GetQuestLevel() > 0 && uint32(quest->GetQuestLevel()) <= Acore::XP::GetGrayLevel(player->GetLevel()) &&
        sBotSettings.IsOn(player, Setting::QuestsAbandonGrey))
        return false;
    return !IsLeftAlone(player, quest->GetQuestId());
}

bool QuestSupport::CanOpenGameObjectLock(Player* player, uint32 goEntry)
{
    if (!player || !goEntry)
        return false;
    GameObjectTemplate const* tpl = sObjectMgr->GetGameObjectTemplate(goEntry);
    if (!tpl)
        return false;
    uint32 const lockId = tpl->GetLockId();
    if (!lockId)
        return true;
    LockEntry const* lock = sLockStore.LookupEntry(lockId);
    if (!lock)
        return true;

    for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
    {
        if (lock->Type[i] == LOCK_KEY_ITEM && lock->Index[i] != 0)
        {
            if (player->GetItemCount(lock->Index[i]) > 0)
                return true;
        }
        else if (lock->Type[i] == LOCK_KEY_SPELL && lock->Index[i] != 0)
        {
            if (player->HasSpell(lock->Index[i]))
                return true;
        }
        else if (lock->Type[i] == LOCK_KEY_SKILL)
        {
            uint32 const lockType = lock->Index[i];
            uint32 const reqSkill = lock->Skill[i];
            if ((lockType == LOCKTYPE_OPEN || lockType == LOCKTYPE_TREASURE ||
                 lockType == LOCKTYPE_QUICK_OPEN || lockType == LOCKTYPE_SLOW_OPEN ||
                 lockType == LOCKTYPE_OPEN_KNEELING) && reqSkill == 0)
                return true;
            // (The skill itself first: a node of skill 0 asks for none, and GetSkillValue is 0 for a skill the
            // character does not have. Copper Veins (lock 38, Mining 0) counted as openable without Mining, and a
            // level-22 warrior without it walked to the veins of Rethban Caverns for "Rethban Ore" while the Redridge
            // Drudgers there drop it too; a player's report, 2026-12-06.)
            if (lockType == LOCKTYPE_PICKLOCK && player->HasSkill(SKILL_LOCKPICKING) &&
                player->GetSkillValue(SKILL_LOCKPICKING) >= reqSkill)
                return true;
            if (lockType == LOCKTYPE_MINING && player->HasSkill(SKILL_MINING) && player->GetSkillValue(SKILL_MINING) >= reqSkill)
                return true;
            if (lockType == LOCKTYPE_HERBALISM && player->HasSkill(SKILL_HERBALISM) &&
                player->GetSkillValue(SKILL_HERBALISM) >= reqSkill)
                return true;
        }
    }
    return false;
}

bool QuestSupport::IsDirectTurnInQuest(Quest const* quest)
{
    return quest && (!quest->GetQuestMethod() || quest->IsAutoComplete());
}

bool QuestSupport::OwnsUniqueQuestReward(Player const* player, Quest const* quest)
{
    if (!player || !quest)
        return false;
    for (uint8 i = 0; i < QUEST_REWARDS_COUNT; ++i)
    {
        uint32 const itemId = quest->RewardItemId[i];
        uint32 const count = quest->RewardItemIdCount[i];
        if (!itemId || !count)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (proto && proto->MaxCount > 0 && player->GetItemCount(itemId, true) + count > uint32(proto->MaxCount))
            return true;
    }
    return false;
}

bool QuestSupport::CanRewardQuestFull(Player* player, Quest const* quest)
{
    if (!player || !quest)
        return false;
    if (OwnsUniqueQuestReward(player, quest))
        return false;
    uint32 const choices = quest->GetRewChoiceItemsCount();
    if (choices == 0)
        return player->CanRewardQuest(quest, 0, false);
    for (uint32 i = 0; i < choices; ++i)
        if (player->CanRewardQuest(quest, i, false))
            return true;
    return false;
}

bool QuestSupport::HasAllDirectTurnInItems(Player* player, Quest const* quest)
{
    if (!player || !quest)
        return false;
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
    {
        if (quest->RequiredItemId[i] && quest->RequiredItemCount[i])
            if (player->GetItemCount(quest->RequiredItemId[i], false) < quest->RequiredItemCount[i])
                return false;
    }
    if (quest->GetRewOrReqMoney() < 0 && !player->HasEnoughMoney(uint32(-quest->GetRewOrReqMoney())))
        return false;
    return true;
}

bool QuestSupport::IsProviderSubQuestCandidate(Player* player, Quest const* provQ, uint32 parentQuestId, uint32& outLockedByPrev)
{
    outLockedByPrev = 0;
    if (!player || !provQ)
        return false;
    uint32 const pqid = provQ->GetQuestId();
    if (!pqid || pqid == parentQuestId)
        return false;
    if (IsHolidayOrEventQuest(provQ) || provQ->IsPVPQuest())
        return false;
    if (provQ->GetZoneOrSort() == -QUEST_SORT_BATTLEGROUNDS)
        return false;
    if (provQ->GetType() == QUEST_TYPE_RAID || provQ->GetType() == QUEST_TYPE_RAID_10 || provQ->GetType() == QUEST_TYPE_RAID_25)
        return false;
    if (sQuestSupport.IsLeftAlone(player, pqid))
        return false;

    QuestStatus const pst = player->GetQuestStatus(pqid);
    if (pst == QUEST_STATUS_INCOMPLETE || pst == QUEST_STATUS_COMPLETE)
        return true;

    if (!provQ->IsRepeatable() && player->GetQuestRewardStatus(pqid))
        return false;

    if (!player->SatisfyQuestClass(provQ, false) ||
        !player->SatisfyQuestRace(provQ, false) ||
        !player->SatisfyQuestLevel(provQ, false) ||
        !player->SatisfyQuestReputation(provQ, false) ||
        !player->SatisfyQuestSkill(provQ, false))
        return false;

    int32 const prev = provQ->GetPrevQuestId();
    if (prev < 0)
    {
        uint32 const needActive = uint32(-prev);
        QuestStatus const st = player->GetQuestStatus(needActive);
        if (st != QUEST_STATUS_INCOMPLETE && st != QUEST_STATUS_COMPLETE)
            return false;
    }
    else if (prev > 0)
    {
        uint32 const needDone = uint32(prev);
        if (!player->GetQuestRewardStatus(needDone))
        {
            outLockedByPrev = needDone;
            return true;
        }
    }

    ScopedProviderCheck const guard;
    return player->CanTakeQuest(provQ, false);
}

void QuestSupport::CollectTransitiveProviderSubQuests(Player* player, uint32 rootQuestId, std::vector<uint32>& outSubQuests,
    std::unordered_set<uint32>& outProtectedItems, std::unordered_map<uint32, uint32>* outProtectedCounts)
{
    if (!player)
        return;
    ScopedProviderCheck const guard;
    std::unordered_set<uint32> visited;
    if (rootQuestId)
    {
        CollectTransitiveProviderSubQuestsImpl(player, rootQuestId, 0, 1u, visited, outSubQuests,
            outProtectedItems, outProtectedCounts);
        return;
    }
    for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const qid = player->GetQuestSlotQuestId(slot);
        if (!qid)
            continue;
        QuestStatus const status = player->GetQuestStatus(qid);
        if (status == QUEST_STATUS_INCOMPLETE)
            CollectTransitiveProviderSubQuestsImpl(player, qid, 0, 1u, visited, outSubQuests,
                outProtectedItems, outProtectedCounts);
        else if (status == QUEST_STATUS_COMPLETE)
        {
            if (Quest const* q = sObjectMgr->GetQuestTemplate(qid))
            {
                if (uint32 const src = q->GetSrcItemId())
                    NoteProtectedItem(src, std::max<uint32>(1u, q->GetSrcItemCount()), outProtectedItems, outProtectedCounts);
                for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                    if (q->RequiredItemId[i] && q->RequiredItemCount[i])
                        NoteProtectedItem(q->RequiredItemId[i], q->RequiredItemCount[i], outProtectedItems, outProtectedCounts);
                for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
                    if (q->ItemDrop[i])
                        NoteProtectedItem(q->ItemDrop[i], std::max<uint32>(1u, q->ItemDropQuantity[i]), outProtectedItems, outProtectedCounts);
            }
        }
    }
}

bool QuestSupport::IsNeededAsProviderSubQuest(Player* player, uint32 questId)
{
    if (!player || !questId || sInProviderSubQuestCheck)
        return false;
    std::vector<uint32> subQuests;
    std::unordered_set<uint32> protectedItems;
    CollectTransitiveProviderSubQuests(player, 0, subQuests, protectedItems);
    return std::find(subQuests.begin(), subQuests.end(), questId) != subQuests.end();
}

bool QuestSupport::IsReputationQuest(Quest const* quest)
{
    static std::once_flag once;
    static std::unordered_set<uint32> quests;
    std::call_once(once, []()
    {
        for (auto const& [id, q] : sObjectMgr->GetQuestTemplates())
        {
            bool reputation = false;
            for (uint8 i = 0; i < QUEST_REPUTATIONS_COUNT; ++i)
                if (q->RewardFactionId[i] && (q->RewardFactionValueId[i] > 0 || q->RewardFactionValueIdOverride[i] > 0))
                    reputation = true;
            if (!reputation)
                continue;
            // Items only: no creature, object, player kill or exploration to it.
            bool itemsOnly = q->GetReqItemsCount() > 0 && !q->GetPlayersSlain() &&
                !q->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT);
            for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT && itemsOnly; ++i)
                if (q->RequiredNpcOrGo[i])
                    itemsOnly = false;
            if (!itemsOnly)
                continue;
            bool turnIn = q->IsRepeatable() || q->IsDailyOrWeekly();
            if (!turnIn)
            {
                // A cloth donation: cloth only, and nothing but reputation (and money) for it.
                bool cloth = true;
                for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT && cloth; ++i)
                    if (q->RequiredItemId[i])
                    {
                        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(q->RequiredItemId[i]);
                        cloth = proto && proto->Class == ITEM_CLASS_TRADE_GOODS && proto->SubClass == ITEM_SUBCLASS_CLOTH;
                    }
                for (uint8 i = 0; i < QUEST_REWARDS_COUNT && cloth; ++i)
                    if (q->RewardItemId[i])
                        cloth = false;
                for (uint8 i = 0; i < QUEST_REWARD_CHOICES_COUNT && cloth; ++i)
                    if (q->RewardChoiceItemId[i])
                        cloth = false;
                turnIn = cloth;
            }
            if (turnIn)
                quests.insert(id);
        }
        LOG_INFO("module", "mod-guild-adventure: {} reputation turn-ins and cloth donations are left alone while Quests.SkipReputation "
            "is on", quests.size());
    });
    return quest && quests.count(quest->GetQuestId()) != 0;
}

bool QuestSupport::IsLeftAlone(Player const* player, uint32 questId) const
{
    if (GetVerdict(questId) != QuestVerdict::Supported)
        return true;
    // (L17) Reputation turn-ins and cloth donations (the owner, 2026-12-03: [quote left out]): a level-60 bot farmed "A Donation of Wool" from creatures 30 levels below it for 37 minutes of tasks
    // and ten lift rides, the guild storage feeding it a piece at a time.
    if (sBotSettings.IsOn(player, Setting::QuestsSkipReputation) && IsReputationQuest(sObjectMgr->GetQuestTemplate(questId)))
        return true;
    // Escort and event quests are known whatever the conf says; the guild leader's settings decide per character
    // (GuildAdventure.Quests.Escorts / .Events are their defaults, docs/bot-settings.md).
    // An NPC that walks its own way, or follows the character on a way the quest sets, goes past what the quest is
    // made for: such a quest waits until the character has the quest's level. (A level-17 character led the sleeper of
    // "The Sleeper Has Awakened", a level-20 quest, along Ashenvale's coast and died to a level-21 naga; nothing judges
    // that way, and the character cannot choose another.)
    auto const tooLow = [&]()
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        return quest && quest->GetQuestLevel() > 0 && int32(player->GetLevel()) < quest->GetQuestLevel();
    };
    if (GetEscortNpc(questId))
        return !sBotSettings.IsOn(player, Setting::QuestsEscorts) || tooLow();
    if (auto const plan = sQuestEvents.GetEventPlan(questId))
        return !sBotSettings.IsOn(player, Setting::QuestsEvents) || (plan->kind == QuestEventKind::Lead && tooLow());
    // A quest that asks for fish is for those who can fish: the spell and a pole ("The Family and the Fishing Pole").
    if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId); quest && Fishing::NeedsFishing(quest))
        return !Fishing::CanFish(player);
    return false;
}

void QuestSupport::OnQuestBlocked(uint32 questId, uint32 botLowGuid, std::string const& reason)
{
    if (reason != NoProgress)
        return;

    uint32 const needed = GetSettings().questsLearnedBlockBots;
    std::size_t bots = 0;
    bool learnedNow = false;
    {
        std::unique_lock lock(_lock);
        std::unordered_set<uint32>& set = _blockedBy[questId];
        set.insert(botLowGuid);
        bots = set.size();
        if (needed && bots >= needed && !_entries.count(questId))
        {
            _entries[questId] = { QuestVerdict::Learned, Acore::StringFormat("{} guild bots made no progress on it", bots) };
            learnedNow = true;
        }
    }

    if (learnedNow)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        LOG_INFO("module", "mod-guild-adventure: quest {} \"{}\" is left alone from now on: {} guild bots made no progress on it",
            questId, quest ? quest->GetTitle() : "?", bots);
    }
}

uint32 QuestSupport::ForgetLearned()
{
    uint32 rows = 0;
    for (auto& [owner, guild] : sGuildAdventureMgr.GetGuilds())
    {
        for (auto& [guid, bot] : guild.bots)
        {
            rows += uint32(bot.questBlocks.size());
            bot.questBlocks.clear();
        }
    }
    CharacterDatabase.Execute("DELETE FROM ga_bot_quest_block");

    {
        std::unique_lock lock(_lock);
        _blockedBy.clear();
        std::erase_if(_entries, [](auto const& entry) { return entry.second.verdict == QuestVerdict::Learned; });
    }
    return rows;
}

std::vector<std::string> QuestSupport::DescribeScripted(uint32 maxLevel) const
{
    std::vector<std::pair<int32, uint32>> quests; // (level, id)
    {
        std::shared_lock lock(_lock);
        for (auto const& [questId, entry] : _entries)
        {
            if (entry.verdict != QuestVerdict::ScriptedEvent)
                continue;
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            if (quest && quest->GetZoneOrSort() > 0 && quest->GetQuestLevel() > 0 && uint32(quest->GetQuestLevel()) <= maxLevel)
                quests.emplace_back(quest->GetQuestLevel(), questId);
        }
    }
    std::sort(quests.begin(), quests.end());

    std::vector<std::string> lines;
    lines.push_back(Acore::StringFormat("{} zone quests up to level {} are left alone as script events:", quests.size(), maxLevel));
    for (auto const& [level, questId] : quests)
        lines.push_back(Acore::StringFormat("  {} (level {}) \"{}\"", questId, level, sObjectMgr->GetQuestTemplate(questId)->GetTitle()));
    return lines;
}

std::vector<std::string> QuestSupport::Describe() const
{
    std::vector<std::string> lines;
    std::shared_lock lock(_lock);

    uint32 listed = 0, scripted = 0, learned = 0, beyondCap = 0;
    std::vector<uint32> learnedIds;
    for (auto const& [questId, entry] : _entries)
    {
        switch (entry.verdict)
        {
            case QuestVerdict::Listed:        ++listed; break;
            case QuestVerdict::ScriptedEvent: ++scripted; break;
            case QuestVerdict::Learned:       ++learned; learnedIds.push_back(questId); break;
            case QuestVerdict::BeyondCap:     ++beyondCap; break;
            default: break;
        }
    }
    lines.push_back(Acore::StringFormat("Quests AI-played characters leave alone: {} listed (ga_quest_block_template), {} beyond "
        "the level cap, {} scripted events, {} learned; filter {}", listed, beyondCap, scripted, learned,
        GetSettings().questsFilter ? "on" : "off"));

    std::sort(learnedIds.begin(), learnedIds.end());
    for (uint32 questId : learnedIds)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        lines.push_back(Acore::StringFormat("  learned: {} \"{}\" ({})", questId, quest ? quest->GetTitle() : "?", _entries.at(questId).reason));
    }
    return lines;
}

// ---------------------------------------------------------------------------------------------------------------
// Scripts
// ---------------------------------------------------------------------------------------------------------------

class GuildAdventureQuestPlayerScript : public PlayerScript
{
public:
    GuildAdventureQuestPlayerScript() : PlayerScript("GuildAdventureQuestPlayerScript", {
        PLAYERHOOK_ON_CAN_TAKE_QUEST
    }) { }

    // Core patch CP-9: called at the end of Player::CanTakeQuest, on map threads too.
    bool OnPlayerCanTakeQuest(Player* player, Quest const* quest) override
    {
        return sQuestSupport.MayTake(player, quest);
    }
};

class GuildAdventureQuestWorldScript : public WorldScript
{
public:
    GuildAdventureQuestWorldScript() : WorldScript("GuildAdventureQuestWorldScript", {
        WORLDHOOK_ON_STARTUP
    }) { }

    void OnStartup() override
    {
        sQuestSupport.Load();
    }
};

void AddGuildAdventureQuestScripts()
{
    new GuildAdventureQuestPlayerScript();
    new GuildAdventureQuestWorldScript();
}
