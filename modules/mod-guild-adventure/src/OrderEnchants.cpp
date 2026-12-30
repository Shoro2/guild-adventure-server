/*
 * The enchantments for head, legs and shoulders (docs/orders.md "Prepare a raid"). Part of OrderService; kept in a file of
 * its own.
 *
 * Head and legs: Zanza the Restless in Zul'Gurub gives a character its class's enchantment for a Primal Hakkari Idol and a
 * Punctured Voodoo Doll, once the Zandalar Tribe is friendly to it. A raid that is through with Zul'Gurub passes by him on
 * its way out (StepZanza), and whoever lacks one hands in what the guild storage has.
 *
 * Shoulders: no profession of Classic makes an enchantment for the shoulders: it is a signet that Rin'wosho the Trader on Yojamba
 * Isle gives for Zandalar Honor Tokens, to a character that is exalted with the Zandalar Tribe. Vinchaxa beside him
 * gives a token for three coins of Zul'Gurub, and those lie in the guild storage. So a character whose shoulders have
 * no such enchantment takes the coins along, travels there, hands them in, chooses the signet that does most for its
 * role, and puts it on (Professions::UseBoundEnchant).
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "GroundGuard.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Professions.h"
#include "QuestDef.h"
#include "RaidPreparation.h"
#include "ReputationMgr.h"
#include "Storage/StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldIndex.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 SignetQuest = 8246;                       // Signets of the Zandalar: 15 tokens
    constexpr uint32 HonorToken = 19858;                       // Zandalar Honor Token
    constexpr uint32 CoinQuests[] = { 8195, 8238, 8239 };      // three different coins each: one token
    constexpr uint32 SignetLookMs = 2 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 SignetRetryMs = HOUR * IN_MILLISECONDS;
    constexpr uint8 SignetMaxFails = 3;                        // then the character goes without until the next start

    uint32 TokensAsked()
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(SignetQuest);
        if (!quest)
            return 0;
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (quest->RequiredItemId[i] == HonorToken)
                return quest->RequiredItemCount[i];
        return 0;
    }

    // The coins of `quest` for `tokens` tokens are in the bags and the guild storage (above its reserves).
    bool HasCoins(Player const* player, uint32 owner, Quest const* quest, uint32 tokens)
    {
        bool any = false;
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (uint32 const coin = quest->RequiredItemId[i])
            {
                any = true;
                if (player->GetItemCount(coin) + sStorageService.GetAmount(owner, coin, 0) < quest->RequiredItemCount[i] * tokens)
                    return false;
            }
        return any;
    }

    // The coin quest whose coins it carries, else the one the guild has most of; 0: no coins for that many tokens.
    uint32 CoinQuestFor(Player const* player, uint32 owner, uint32 tokens)
    {
        uint32 best = 0, most = 0;
        for (uint32 questId : CoinQuests)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            if (!quest || !HasCoins(player, owner, quest, tokens))
                continue;
            uint32 least = std::numeric_limits<uint32>::max();
            bool carried = true;
            for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                if (uint32 const coin = quest->RequiredItemId[i])
                {
                    least = std::min<uint32>(least, sStorageService.GetAmount(owner, coin, 0));
                    carried = carried && player->GetItemCount(coin) >= quest->RequiredItemCount[i] * tokens;
                }
            // (The coins it has taken along already are the ones it goes on with.)
            if (carried)
                return questId;
            if (!best || least > most)
            {
                best = questId;
                most = least;
            }
        }
        return best;
    }

    float Dist2d(Player const* player, SpawnPoint const& spot)
    {
        return std::hypot(player->GetPositionX() - spot.x, player->GetPositionY() - spot.y);
    }

    std::string NameOf(SpawnPoint const& spawn)
    {
        CreatureTemplate const* cinfo = spawn.gameObject ? nullptr : sObjectMgr->GetCreatureTemplate(spawn.entry);
        return cinfo ? cinfo->Name : "someone";
    }

    // Zanza the Restless: his place in Zul'Gurub, and the quests that give a class's enchantment for head or legs.
    constexpr uint32 ZulGurub = 309, Zanza = 15042;
    constexpr uint32 ZanzaQuests[] = { 8184, 8185, 8186, 8187, 8188, 8189, 8190, 8191, 8192 };

    CreatureData const* ZanzaSpawn()
    {
        static CreatureData const* spawn = nullptr;
        static bool looked = false;
        if (!looked)
        {
            looked = true;
            for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
                if (data.id == Zanza && data.mapid == ZulGurub)
                    spawn = &data;
        }
        return spawn;
    }

    // May hand the quest in at Zanza. (Not Player::CanTakeQuest: the module's own veto in there, QuestSupport::MayTake, keeps
    // the bots off every raid quest, and from a repeatable one it has done once. It is never taken here, only handed in.)
    bool MayHandInAtZanza(Player* player, Quest const* quest)
    {
        return quest && player->SatisfyQuestStatus(quest, false) && player->SatisfyQuestClass(quest, false) &&
            player->SatisfyQuestRace(quest, false) && player->SatisfyQuestLevel(quest, false) && player->SatisfyQuestReputation(quest, false);
    }

    // The quest at Zanza that gives `player` an enchantment one of its pieces lacks, 0: none. (What the guild storage must
    // hold for it is looked at by the caller.)
    Quest const* ZanzaQuestFor(Player* player)
    {
        if (!sStorageService.HasAccess(player) || !sBotSettings.IsOn(player, Setting::ProfessionsEnchantScrolls))
            return nullptr;
        for (uint32 questId : ZanzaQuests)
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId); MayHandInAtZanza(player, quest))
                if (uint32 const reward = quest->RewardItemId[0]; reward && !player->HasItemCount(reward, 1) &&
                    sProfessions.EnchantItemGain(player, reward) > 0.0f)
                    return quest;
        return nullptr;
    }

    char const* ItemName(uint32 entry)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        return proto ? proto->Name1.c_str() : "?";
    }
}

uint32 OrderService::SignetFor(Player* player) const
{
    uint32 const owner = sStorageService.GetStorageOwnerOf(player);
    Quest const* quest = sObjectMgr->GetQuestTemplate(SignetQuest);
    if (!owner || !quest || player->GetLevel() < quest->GetMinLevel() || !sStorageService.HasAccess(player) ||
        !sBotSettings.IsOn(player, Setting::ProfessionsEnchantScrolls) ||
        player->GetReputationMgr().GetReputation(quest->GetRequiredMinRepFaction()) < quest->GetRequiredMinRepValue())
        return 0;
    if (auto const itr = _runtime.find(player->GetGUID()); itr != _runtime.end() && itr->second.signet.fails >= SignetMaxFails)
        return 0;
    int32 const choice = sProfessions.EnchantChoice(player, quest);
    if (choice < 0)
        return 0;
    uint32 const signet = quest->RewardChoiceItemId[choice];
    uint32 const asked = TokensAsked(), has = player->GetItemCount(HonorToken);
    if (!player->HasItemCount(signet, 1) && has < asked && !CoinQuestFor(player, owner, asked - has))
        return 0;
    return signet;
}

bool OrderService::IsOnSignetTrip(ObjectGuid guid) const
{
    auto const itr = _runtime.find(guid);
    return itr != _runtime.end() && itr->second.signet.active;
}

bool OrderService::PlanSignet(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt)
{
    BotRuntime::Signet& state = rt.signet;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    auto const giveUp = [&](std::string const& why)
    {
        ++state.fails;
        LOG_INFO(ActivityLog, "activity: {} gives up its way to a signet for its shoulders: {}{}", bot.name, why,
            state.fails < SignetMaxFails ? "; tried again in an hour" : "");
        state.active = false;
        state.starts = 0;
        rt.nextSignetLook = now + SignetRetryMs;
        return false;
    };

    if (!state.active)
    {
        if (now < rt.nextSignetLook || !sRaidPreparation.IsActive(guild.ownerAccount))
            return false;
        rt.nextSignetLook = now + SignetLookMs;
        if (bot.order.type != OrderType::Auto || rt.task.kind != TaskKind::None || !player->IsAlive() || player->IsInCombat() ||
            player->GetMap()->IsDungeon() || rt.squad.following || rt.squad.partnerQuest || rt.squad.farmOrder ||
            IsOnDungeonRun(guild, bot))
            return false;
        uint32 const signet = SignetFor(player);
        if (!signet || player->HasItemCount(signet, 1))
            return false;
        state.active = true;
        state.starts = 0;
        LOG_INFO(ActivityLog, "activity: {} sets out for {}: its shoulders have no enchantment, and it is exalted with the Zandalar Tribe",
            bot.name, ItemName(signet));
    }

    uint32 const signet = SignetFor(player);
    if (!signet || player->HasItemCount(signet, 1))
    {
        // It has it (the supply step puts it on), or there is nothing to get any more.
        LOG_INFO(ActivityLog, "activity: {} {}", bot.name, signet ? Acore::StringFormat("has its {}", ItemName(signet)) :
            std::string("needs no signet for its shoulders any more"));
        state = {};
        rt.nextScrollUse = 0;
        rt.nextSignetLook = now + SignetLookMs;
        return false;
    }

    uint32 const owner = sStorageService.GetStorageOwnerOf(player);
    uint32 const asked = TokensAsked(), has = player->GetItemCount(HonorToken);
    uint32 const questId = has >= asked ? SignetQuest : CoinQuestFor(player, owner, asked - has);
    Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
    if (!quest)
        return giveUp("the guild has no coins of Zul'Gurub left");

    SpawnPoint spot;
    bool found = false;
    for (SpawnPoint const& ender : sWorldIndex.GetQuestEnders(questId))
        if (!rt.IsAvoided(ender) && !IsNpcBlocked(player, ender) && IsPlaceUsable(player, rt, ender.mapId, ender.x, ender.y, ender.z) &&
            (!found || (ender.mapId == player->GetMapId() && Dist2d(player, ender) < Dist2d(player, spot))))
        {
            spot = ender;
            found = true;
        }
    if (!found)
        return giveUp("it cannot get to the Zandalar on Yojamba Isle now");
    std::string const name = NameOf(spot);

    if (HearthTowards(player, rt, spot.mapId, spot.x, spot.y, Acore::StringFormat("its inn stands next to {}", name)))
        return true;
    Region const here = GetRegion(player);
    Region const there = sWorldIndex.GetSpawnRegion(spot);
    if (here != there)
    {
        TravelLink const* link = CrossingTowards(player, rt, here, there, spot.mapId, spot.x, spot.y, spot.z, 0, player->GetLevel(), true);
        if (!link)
            return giveUp("no ship, zeppelin or portal goes there from here");
        StartVoyage(player, rt, *link);
        rt.task.errand = true;
        rt.task.questId = questId;
        StepTask(guild, bot, player, rt);
        return true;
    }
    if (spot.mapId != player->GetMapId())
        return giveUp("the Zandalar are on another map");

    if (float const left = Dist2d(player, spot); left > ErrandArriveDistance)
    {
        // As for a hand-in (PlanErrand): begun again and again without getting nearer, it waits.
        constexpr uint8 RestartLimit = 4;
        constexpr uint32 RestartWindowMs = 10 * MINUTE * IN_MILLISECONDS;
        constexpr float RestartProgress = 150.0f;
        if (!state.starts || getMSTimeDiff(state.startedAt, now) > RestartWindowMs || left < state.left - RestartProgress)
        {
            state.starts = 0;
            state.startedAt = now;
            state.left = left;
        }
        if (++state.starts > RestartLimit)
            return giveUp("its travel was begun again and again without getting nearer");
        BotTask task;
        task.kind = TaskKind::Travel;
        task.errand = true;
        task.questId = questId;
        task.hasSpot = true;
        task.spot = spot;
        task.targetName = name + " on Yojamba Isle";
        StartTask(player, rt, task);
        rt.why = Acore::StringFormat("Travelling to Yojamba Isle for {}", ItemName(signet));
        StepTask(guild, bot, player, rt);
        return true;
    }

    // There: the coins out of the guild storage, for all the tokens it lacks.
    if (questId != SignetQuest)
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (uint32 const coin = quest->RequiredItemId[i])
            {
                uint32 const want = quest->RequiredItemCount[i] * (asked - has), carried = player->GetItemCount(coin);
                std::string error;
                if (carried < want)
                    sStorageService.Withdraw(player, coin, 0, want - carried, error);
                if (player->GetItemCount(coin) < quest->RequiredItemCount[i])
                    return giveUp("its bags have no room for the coins");
            }
    BotTask task;
    task.kind = TaskKind::TurnIn;
    task.directTurnIn = true;
    task.questId = questId;
    task.hasSpot = true;
    task.spot = spot;
    task.targetName = name;
    StartTask(player, rt, task);
    rt.why = questId == SignetQuest ? Acore::StringFormat("Getting {} from {}", ItemName(signet), name)
                                    : Acore::StringFormat("Exchanging coins of Zul'Gurub for honor tokens at {} ({} of {})", name, has, asked);
    return true;
}

bool OrderService::StepZanza(AdventureGuild& guild, GuildBot& bot, Player* leader, BotRuntime& rt, DungeonPlan const& plan,
    std::vector<Player*> const& group, Player* guest)
{
    BotRuntime::DungeonRun& run = rt.dungeon;
    CreatureData const* spawn = plan.mapId == ZulGurub && !run.zanzaDone ? ZanzaSpawn() : nullptr;
    if (!spawn || leader->GetMapId() != plan.mapId)
        return false;
    if (leader->IsInCombat() || !leader->IsAlive())
        return true;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    constexpr uint32 AtMost = 10 * MINUTE * IN_MILLISECONDS;

    // Who gets one with what the guild has: the tanks first, then the healers, then the others.
    struct Wish
    {
        Player* member;
        Quest const* quest;
        uint8 order;
    };
    std::vector<Wish> wishes;
    for (Player* member : group)
        if (member->IsAlive() && member->GetMapId() == plan.mapId && BotDriver::GetAI(member))
            if (Quest const* quest = ZanzaQuestFor(member))
            {
                DungeonRole const role = sRoleService.GetRole(member->GetGUID());
                wishes.push_back({ member, quest, uint8(role == DungeonRole::Tank ? 0 : role == DungeonRole::Healer ? 1 : 2) });
            }
    std::stable_sort(wishes.begin(), wishes.end(), [](Wish const& a, Wish const& b) { return a.order < b.order; });
    std::unordered_map<uint32, uint32> taken;
    std::erase_if(wishes, [&](Wish const& wish)
    {
        uint32 const owner = sStorageService.GetStorageOwnerOf(wish.member);
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (uint32 const item = wish.quest->RequiredItemId[i])
                if (wish.member->GetItemCount(item) + sStorageService.GetAmount(owner, item, 0) < wish.quest->RequiredItemCount[i] + taken[item])
                    return true;
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (uint32 const item = wish.quest->RequiredItemId[i]; item && !wish.member->HasItemCount(item, wish.quest->RequiredItemCount[i]))
                taken[item] += wish.quest->RequiredItemCount[i];
        return false;
    });
    if (wishes.empty() || (run.zanzaSince && getMSTimeDiff(run.zanzaSince, now) > AtMost))
    {
        if (!run.zanzaSince)
        {
            uint32 closed = 0, refused = 0, without = 0, poor = 0;
            for (Player* member : group)
                if (!member->IsAlive() || member->GetMapId() != plan.mapId || !BotDriver::GetAI(member) || !sStorageService.HasAccess(member) ||
                    !sBotSettings.IsOn(member, Setting::ProfessionsEnchantScrolls))
                    ++closed;
                else if (std::none_of(std::begin(ZanzaQuests), std::end(ZanzaQuests), [member](uint32 id)
                    { return MayHandInAtZanza(member, sObjectMgr->GetQuestTemplate(id)); }))
                    ++refused;
                else if (!ZanzaQuestFor(member))
                    ++without;
                else
                    ++poor;
            LOG_INFO(ActivityLog, "activity: {}'s raid does not pass by Zanza the Restless: {} members do not use the guild's enchantments, {} may "
                "not take his quest, {} need none of his, for {} the guild storage lacks what he wants", bot.name, closed, refused, without, poor);
        }
        run.zanzaDone = true;
        if (run.zanzaSince)
            LOG_INFO(ActivityLog, "activity: {}'s raid is done with Zanza the Restless{}", bot.name,
                wishes.empty() ? "" : Acore::StringFormat(": {} members did not get to him", wishes.size()));
        return false;
    }
    if (!run.zanzaSince)
    {
        run.zanzaSince = now;
        LOG_INFO(ActivityLog, "activity: {}'s raid passes by Zanza the Restless: {} members can get an enchantment for head or legs", bot.name,
            wishes.size());
    }
    PauseStuck(rt);
    run.bossStuckSince = now;
    rt.why = Acore::StringFormat("In {}: to Zanza the Restless for {} enchantments", plan.name, wishes.size());

    float const x = spawn->posX, y = spawn->posY, z = spawn->posZ;
    constexpr float LeaderNear = 10.0f, MemberNear = 6.0f;
    constexpr uint32 WalkAgainMs = 5 * IN_MILLISECONDS;
    if (leader->GetExactDist(x, y, z) > LeaderNear)
    {
        float wayX = x, wayY = y, wayZ = z;
        if (StepDungeonWay(guild, bot, leader, rt, plan, group, guest, x, y, z, wayX, wayY, wayZ))
            return true;
        if (BotDriver::GetRpgState(leader) != RpgState::GoCamp || getMSTimeDiff(rt.task.lastAssert, now) >= WalkAgainMs ||
            std::fabs(wayX - run.wayX) + std::fabs(wayY - run.wayY) > 6.0f)
        {
            BotDriver::GoTo(leader, plan.mapId, wayX, wayY, wayZ, false);
            rt.task.lastAssert = now;
            run.wayX = wayX;
            run.wayY = wayY;
        }
        return true;
    }
    if (leader->isMoving())
        leader->StopMoving();

    // One after the other: the member steps up to him and hands in.
    Creature* zanza = leader->FindNearestCreature(Zanza, 30.0f, true);
    if (!zanza)
    {
        run.zanzaDone = true;
        LOG_INFO(ActivityLog, "activity: {}'s raid does not find Zanza the Restless at his place", bot.name);
        return false;
    }
    Wish const& next = wishes.front();
    if (next.member->GetExactDist(zanza) > MemberNear)
    {
        BotDriver::PauseAI(next.member, 3 * IN_MILLISECONDS);
        if (!next.member->isMoving())
        {
            sGroundGuard.AllowFor(next.member->GetGUID(), 3 * IN_MILLISECONDS);
            next.member->GetMotionMaster()->MovePoint(0, x, y, z);
        }
        return true;
    }
    next.member->StopMoving();
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (uint32 const item = next.quest->RequiredItemId[i])
            if (uint32 const has = next.member->GetItemCount(item); has < next.quest->RequiredItemCount[i])
            {
                std::string error;
                sStorageService.Withdraw(next.member, item, 0, next.quest->RequiredItemCount[i] - has, error);
            }
    bool const handedIn = HandInAt(next.member, next.quest, zanza);
    LOG_INFO(ActivityLog, "activity: {} {} at Zanza the Restless", next.member->GetName(),
        handedIn ? Acore::StringFormat("gets {}", ItemName(next.quest->RewardItemId[0])) :
        Acore::StringFormat("cannot hand in \"{}\"", next.quest->GetTitle()));
    if (!handedIn)
        run.zanzaDone = true;
    return true;
}
