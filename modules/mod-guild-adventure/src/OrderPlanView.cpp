/*
 * What a guild character does now and what comes next, in words for its owner: the Details window of the addon's control
 * bar (GADV GET what=plan, docs/protocol.md section 7.27).
 * Part of OrderService; kept in a file of its own.
 *
 * It only reads the planner's state and changes nothing. A step is named only when the planner's state holds it (the task,
 * the quest it works on, the last ranking of the zone's quests, the run's bosses, the order queue); where nothing is
 * decided yet the view says so.
 */

#include "OrderService.h"
#include "BotSettings.h"
#include "Corpse.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "Farming.h"
#include "GameTime.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "ItemTemplate.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Professions.h"
#include "QuestDef.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Squads.h"
#include "StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldIndex.h"
#include <algorithm>
#include <array>
#include <cctype>

using namespace GuildAdventure;

namespace
{
    // Lines of the window: what comes next at most, and names of a list before "and N more".
    constexpr std::size_t MaxNext = 6;
    constexpr std::size_t MaxNames = 3;
    // Farther from the target than this the bot is on its way, nearer it works on it.
    constexpr float AtTargetYards = 60.0f;

    std::string QuestTitle(uint32 questId)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        return quest ? quest->GetTitle() : Acore::StringFormat("quest {}", questId);
    }

    std::string ZoneName(uint32 zoneId)
    {
        if (ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(zoneId))
            return zone->name;
        std::string const name = GetAreaName(zoneId);
        return name.empty() ? Acore::StringFormat("zone {}", zoneId) : name;
    }

    std::string ItemName(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? proto->Name1 : Acore::StringFormat("item {}", item);
    }

    std::string SpawnName(SpawnPoint const& spawn)
    {
        if (spawn.gameObject)
        {
            GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(spawn.entry);
            return info ? info->name : "an object";
        }
        CreatureTemplate const* info = sObjectMgr->GetCreatureTemplate(spawn.entry);
        return info ? info->Name : "someone";
    }

    std::string SkillName(uint32 skill)
    {
        SkillLineEntry const* line = sSkillLineStore.LookupEntry(skill);
        return line ? DbcText(line->name, "a profession") : "a profession";
    }

    std::string Capitalised(std::string text)
    {
        if (!text.empty())
            text[0] = char(std::toupper(static_cast<unsigned char>(text[0])));
        return text;
    }

    bool StartsWith(std::string const& text, char const* prefix)
    {
        return text.rfind(prefix, 0) == 0;
    }

    // "180 yd": to the next ten yards, a bot on its way changes it with every look otherwise.
    std::string Yards(float distance)
    {
        return Acore::StringFormat("{} yd", distance < 10.0f ? uint32(distance) : (uint32(distance) + 5) / 10 * 10);
    }

    uint32 HealthPercent(Player const* player)
    {
        return uint32(player->GetHealthPct());
    }

    uint32 ManaPercent(Player const* player)
    {
        uint32 const most = player->GetMaxPower(POWER_MANA);
        return most ? uint32(100.0f * float(player->GetPower(POWER_MANA)) / float(most)) : 100;
    }

    // Food (SPELL_AURA_MOD_REGEN) or drink (SPELL_AURA_MOD_POWER_REGEN) at work: what ends when the character stands up.
    bool IsTaking(Player const* player, AuraType type)
    {
        for (AuraEffect const* effect : player->GetAuraEffectsByType(type))
            if (effect->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED)
                return true;
        return false;
    }

    // "A, B, C and 4 more".
    std::string ShortList(std::vector<std::string> const& names)
    {
        std::string text;
        std::size_t const shown = names.size() > MaxNames + 1 ? MaxNames : names.size();
        for (std::size_t i = 0; i < shown; ++i)
            text += (i ? ", " : "") + names[i];
        if (names.size() > shown)
            text += Acore::StringFormat(" and {} more", names.size() - shown);
        return text;
    }

    // The parts of a list. Commas inside brackets and before "which" are left alone: "A mana 40%, B would pass a wolf (level 5,
    // 9 yd from it) on its way, which is in no fight".
    std::vector<std::string> SplitList(std::string const& text)
    {
        std::vector<std::string> parts(1);
        int32 depth = 0;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == ',' && depth == 0 && text.compare(i, 2, ", ") == 0 && text.compare(i, 8, ", which ") != 0)
            {
                parts.emplace_back();
                ++i;
                continue;
            }
            depth += text[i] == '(' ? 1 : text[i] == ')' ? -1 : 0;
            parts.back() += text[i];
        }
        return parts;
    }

    // Splits "gathering before X (A mana 40%, B catches up (90 yd behind))" into the words before the bracket at its end and
    // the list in it.
    bool SplitBracket(std::string const& text, std::string& before, std::vector<std::string>& list)
    {
        if (text.empty() || text.back() != ')')
            return false;
        std::size_t at = text.size();
        for (int32 depth = 0; at > 0;)
        {
            --at;
            if (text[at] == ')')
                ++depth;
            else if (text[at] == '(' && --depth == 0)
                break;
        }
        if (at < 2 || text[at - 1] != ' ')
            return false;
        --at;
        before = text.substr(0, at);
        list = SplitList(text.substr(at + 2, text.size() - at - 3));
        return true;
    }

    // One objective of a quest in the log: its name and how much of it is done. Index as BotTask::objective: 0-3
    // creatures and objects, 4-9 items.
    struct Objective
    {
        int32 index = 0;
        std::string name;
        uint32 done = 0;
        uint32 wanted = 0;
        bool item = false;
        bool object = false;
        [[nodiscard]] bool IsOpen() const { return done < wanted; }
        [[nodiscard]] std::string Text() const { return Acore::StringFormat("{} {} of {}", name, done, wanted); }
    };

    std::vector<Objective> ObjectivesOf(Player const* player, uint32 questId)
    {
        std::vector<Objective> result;
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        uint16 const slot = player->FindQuestSlot(questId);
        if (!quest || slot >= MAX_QUEST_LOG_SIZE)
            return result;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            int32 const entry = quest->RequiredNpcOrGo[i];
            if (!entry || !quest->RequiredNpcOrGoCount[i])
                continue;
            Objective objective;
            objective.index = i;
            objective.object = entry < 0;
            objective.wanted = quest->RequiredNpcOrGoCount[i];
            objective.done = std::min<uint32>(player->GetQuestSlotCounter(slot, i), objective.wanted);
            if (!quest->ObjectiveText[i].empty())
                objective.name = quest->ObjectiveText[i];
            else if (entry > 0)
            {
                CreatureTemplate const* info = sObjectMgr->GetCreatureTemplate(entry);
                objective.name = info ? info->Name : "creatures";
            }
            else
            {
                GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(uint32(-entry));
                objective.name = info ? info->name : "objects";
            }
            result.push_back(std::move(objective));
        }
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            if (!quest->RequiredItemId[i] || !quest->RequiredItemCount[i])
                continue;
            Objective objective;
            objective.index = QUEST_OBJECTIVES_COUNT + i;
            objective.item = true;
            objective.wanted = quest->RequiredItemCount[i];
            objective.done = std::min<uint32>(player->GetItemCount(quest->RequiredItemId[i]), objective.wanted);
            objective.name = ItemName(quest->RequiredItemId[i]);
            result.push_back(std::move(objective));
        }
        return result;
    }

    // "Young Wolf 5 of 8, Old Wolf 0 of 4": what of a quest is still to do.
    std::string OpenObjectives(Player const* player, uint32 questId)
    {
        std::vector<std::string> open;
        for (Objective const& objective : ObjectivesOf(player, questId))
            if (objective.IsOpen())
                open.push_back(objective.Text());
        return ShortList(open);
    }

    // A boss of this instance that fell: the map holds a long respawn time for its spawn.
    bool BossFell(Map const* map, uint32 spawnId)
    {
        if (!map || !spawnId)
            return false;
        time_t const respawnAt = map->GetCreatureRespawnTime(spawnId);
        return respawnAt && respawnAt > GameTime::GetGameTime().count() + 5 * MINUTE;
    }

    std::string OrderText(BotOrder const& order)
    {
        auto dungeon = [&]()
        {
            DungeonPlan const* plan = sDungeons.GetPlan(order.zoneId);
            return plan ? plan->name : std::string("a dungeon");
        };
        switch (order.type)
        {
            case OrderType::Auto:          return "Autopilot";
            case OrderType::Idle:          return "Idle";
            case OrderType::Follow:        return "Follow";
            case OrderType::LevelZone:     return "Level in " + ZoneName(order.zoneId);
            case OrderType::Craft:         return "Professions";
            case OrderType::Dungeon:       return "Dungeon run " + dungeon();
            case OrderType::DungeonQuests: return "Dungeon quests for " + dungeon();
            case OrderType::Farm:          return "Farm " + ItemName(order.zoneId);
            default:                       return ToToken(order.type);
        }
    }
}

// The view of one character. For a squad member it reads the view of its leader as well, who decides the way.
struct OrderService::PlanView
{
    OrderService const& service;
    AdventureGuild& guild;
    GuildBot const& bot;
    Player* player;
    BotRuntime const& rt;

    std::string now;
    std::string lead;              // a squad member: what its leader does
    std::vector<std::string> wait; // what it waits for, with the value it goes on at
    std::vector<std::string> goal; // what this is for, with how far it is
    std::vector<std::string> next; // the steps that are planned, in their order
    std::string open;              // what is not decided yet
    uint32 fights = 0;             // the entry of the creature it fights

    PlanView(OrderService const& orders, AdventureGuild& ownGuild, GuildBot const& ownBot, Player* ownPlayer, BotRuntime const& ownRt)
        : service(orders), guild(ownGuild), bot(ownBot), player(ownPlayer), rt(ownRt) { }

    void Build()
    {
        now = Headline();
        if (rt.squad.following && rt.squad.leader && rt.squad.leader != bot.guid)
        {
            DescribeMember();
            return;
        }
        DescribeWaits();
        if (!player->IsAlive())
            DescribeDeath();
        if (rt.dungeon.id)
            DescribeRun();
        else
            DescribeOrder();
        DescribeOrderEnd();
    }

    // -----------------------------------------------------------------------------------------------------------
    // Now
    // -----------------------------------------------------------------------------------------------------------

    std::string Headline()
    {
        if (!player->IsAlive())
            return DeadLine();
        if (rt.escape.active)
            return Clean(rt.why);
        if (std::string const pull = PullLine(); !pull.empty())
            return pull;
        if (player->IsInCombat())
            return FightLine();
        if (rt.rest.active)
            return RestLine();
        if (player->IsInFlight())
            return FlightLine();
        if (StartsWith(rt.why, "Questing in ") && rt.task.questId)
            return QuestLine();
        if (StartsWith(rt.why, "Squad: following "))
            return "Follows " + NameOf(rt.squad.leader);
        return Clean(rt.why);
    }

    // The planner's own line, without what the window says elsewhere and with long lists of names cut.
    [[nodiscard]] std::string Clean(std::string why) const
    {
        if (why.empty())
            return "Thinking about its next step";
        if (rt.dungeon.id)
            if (DungeonPlan const* plan = sDungeons.GetPlan(rt.dungeon.id))
                if (std::string const prefix = "In " + plan->name + ": "; StartsWith(why, prefix.c_str()))
                    why = why.substr(prefix.size());
        if (StartsWith(why, "Squad: "))
            why = why.substr(7);
        std::string before;
        std::vector<std::string> list;
        if (SplitBracket(why, before, list) && list.size() > MaxNames + 1)
            why = before + " (" + ShortList(list) + ")";
        return Capitalised(why);
    }

    [[nodiscard]] std::string DeadLine() const
    {
        // (In a dungeon run the planner says who brings it back.)
        if (!StartsWith(rt.why, "Dead: running back") && rt.why != "Dead" && !rt.why.empty())
            return Clean(rt.why);
        if (rt.spiritRes)
            return "Dead: the spirit healer brings it back to life";
        if (!player->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            return "Dead: its spirit has not left its body yet";
        Corpse const* corpse = player->GetCorpse();
        if (corpse && corpse->GetMapId() == player->GetMapId())
            return Acore::StringFormat("Dead: runs back to its corpse ({} away)", Yards(player->GetExactDist2d(corpse)));
        return "Dead: runs back to its corpse";
    }

    // The careful pull in progress (FightEscape.cpp, PullPhase).
    [[nodiscard]] std::string PullLine() const
    {
        if (!rt.pull.active)
            return {};
        Unit const* target = ObjectAccessor::GetUnit(*player, rt.pull.target);
        if (!target)
            return {};
        std::string const& name = target->GetName();
        switch (rt.pull.phase)
        {
            case 1:  return Acore::StringFormat("Goes to the place it pulls {} from", name);
            case 2:  return Acore::StringFormat("Opens the fight with {} from range", name);
            case 3:  return Acore::StringFormat("Walks into the sight of {} to pull it", name);
            case 4:  return Acore::StringFormat("Brings {} back to {}", name, rt.pull.forGroup ? "its group" : "a safe place");
            case 5:  return Acore::StringFormat("Waits for {} to come to it", name);
            case 6:  return Acore::StringFormat("Lures {} closer", name);
            default: return {};
        }
    }

    std::string FightLine()
    {
        Unit const* foe = player->GetVictim();
        bool const own = foe != nullptr;
        if (!foe && rt.squad.following)
            if (Player const* leader = ObjectAccessor::FindPlayer(rt.squad.leader); leader && leader->IsInMap(player))
                foe = leader->GetVictim();
        if (!foe && !player->getAttackers().empty())
            foe = *player->getAttackers().begin();
        if (!foe)
            return "In a fight";
        fights = foe->GetEntry();
        std::size_t const onIt = player->getAttackers().size();
        std::string const level = player->GetMap()->IsDungeon() ? std::string() : Acore::StringFormat("level {}, ", uint32(foe->GetLevel()));
        std::string const who = Acore::StringFormat("{} ({}{}% health)", foe->GetName(), level, uint32(foe->GetHealthPct()));
        if (onIt > 1)
            return Acore::StringFormat("Fights {} enemies at once, now {}", onIt, who);
        return (own ? "Fights " : "In the fight with ") + who;
    }

    // What a character that rests, or that its group waits for, still lacks: "mana 40%, goes on at 95%". Empty: nothing.
    static std::string RestNote(Player const* who, BotRuntime const& state)
    {
        bool const asked = state.gateUntil && getMSTime() < state.gateUntil;
        uint32 wantHealth = asked ? uint32(state.gateHealth) : 0;
        uint32 wantMana = asked ? uint32(state.gateMana) : 0;
        if (state.rest.active && state.rest.forHealth)
            wantHealth = std::max<uint32>(wantHealth, uint32(sBotSettings.Get(who, Setting::RestUntilHealth)));
        if (state.rest.active && state.rest.forMana && state.rest.usesMana)
            wantMana = std::max<uint32>(wantMana, uint32(sBotSettings.Get(who, Setting::RestUntilMana)));
        uint32 const health = HealthPercent(who);
        uint32 const mana = ManaPercent(who);
        bool const lacksHealth = health < wantHealth;
        bool const lacksMana = who->getPowerType() != POWER_RUNIC_POWER && who->GetMaxPower(POWER_MANA) && mana < wantMana;
        if (lacksHealth && lacksMana)
            return Acore::StringFormat("health {}% and mana {}%, goes on at {}% and {}%", health, mana, wantHealth, wantMana);
        if (lacksHealth)
            return Acore::StringFormat("health {}%, goes on at {}%", health, wantHealth);
        if (lacksMana)
            return Acore::StringFormat("mana {}%, goes on at {}%", mana, wantMana);
        return {};
    }

    static char const* RestVerb(Player const* who)
    {
        bool const eats = IsTaking(who, SPELL_AURA_MOD_REGEN);
        bool const drinks = IsTaking(who, SPELL_AURA_MOD_POWER_REGEN);
        return eats && drinks ? "eats and drinks" : eats ? "eats" : drinks ? "drinks" : "rests";
    }

    [[nodiscard]] std::string RestLine() const
    {
        std::string const note = RestNote(player, rt);
        if (note.empty() || rt.rest.walkUntil || rt.rest.forAir || rt.rest.onlyConjure)
            return Clean(rt.why);
        return Capitalised(RestVerb(player)) + ": " + note;
    }

    [[nodiscard]] std::string FlightLine() const
    {
        if (!player->m_taxi.empty())
            if (TaxiNodesEntry const* node = sTaxiNodesStore.LookupEntry(player->m_taxi.GetPath().back()))
                if (std::string const name = DbcText(node->name, ""); !name.empty())
                    return "Flies to " + name;
        return Clean(rt.why);
    }

    // A quest task whose why line only names the quest: what it is after, and whether it is there yet.
    [[nodiscard]] std::string QuestLine() const
    {
        BotTask const& task = rt.task;
        std::string target = task.targetName.empty() ? "the quest's place" : task.targetName;
        // (A mark in the names of invisible helpers of the world database.)
        if (std::size_t const mark = target.find(" (DND)"); mark != std::string::npos)
            target.erase(mark, 6);
        if (task.hasSpot && task.spot.mapId == player->GetMapId())
            if (float const distance = player->GetExactDist2d(task.spot.x, task.spot.y); distance > AtTargetYards)
                return Acore::StringFormat("On its way to {} ({} away)", target, Yards(distance));
        // (An interaction names what it does: "use Ooze Buster on Bubbling Swamp Ooze".)
        if (task.kind == TaskKind::Interact)
            return Capitalised(target);
        // (No spawn is known, only the quest's point on the map.)
        bool const area = task.targetName == "the quest area";
        for (Objective const& objective : ObjectivesOf(player, task.questId))
            if (objective.index == task.objective && area)
                return Acore::StringFormat("Looks for {} in the quest area", objective.name);
            else if (objective.index == task.objective)
                return objective.item ? Acore::StringFormat("Collects {} ({})", objective.name, target) :
                    Acore::StringFormat("{} {}", objective.object ? "Looks for" : "Hunts", target);
        return area ? std::string("Works in the quest area") : "Works on it: " + target;
    }

    // -----------------------------------------------------------------------------------------------------------
    // What it waits for
    // -----------------------------------------------------------------------------------------------------------

    // A leader that waits for its squad or its dungeon group: who keeps it, with the value that ends the wait.
    void DescribeWaits()
    {
        if (!player->IsAlive() || player->IsInCombat())
            return;
        std::string const why = Clean(rt.why);
        bool const waits = StartsWith(why, "Waiting for its") || StartsWith(why, "Waiting (") || StartsWith(why, "Gathering before") ||
            StartsWith(why, "The group rests");
        if (!waits)
            return;
        std::string before;
        std::vector<std::string> reasons;
        if (!SplitBracket(Unprefixed(), before, reasons))
            return;
        now = Capitalised(before == "waiting" ? std::string("waiting for its squad") : before);
        // The members that rest, by their own state; the other reasons (behind, dead, in a fight) as the planner names them.
        std::vector<std::string> resting;
        std::vector<ObjectGuid> group = sSquadService.GetMembers(bot.guid);
        group.push_back(bot.guid);
        for (ObjectGuid const& guid : group)
        {
            Player const* member = ObjectAccessor::FindPlayer(guid);
            BotRuntime const* state = service.GetRuntime(guid);
            if (!member || !state || !member->IsAlive())
                continue;
            std::string const note = RestNote(member, *state);
            if (note.empty())
                continue;
            resting.push_back(Acore::StringFormat("{} {}: {}", member->GetName(), RestVerb(member), note));
            std::erase_if(reasons, [&](std::string const& reason) { return StartsWith(reason, (member->GetName() + " ").c_str()); });
        }
        wait = reasons;
        wait.insert(wait.end(), resting.begin(), resting.end());
        if (wait.size() > MaxNames + 1)
        {
            std::size_t const more = wait.size() - MaxNames;
            wait.resize(MaxNames);
            wait.push_back(Acore::StringFormat("and {} more", more));
        }
        for (std::string& line : wait)
            line = Capitalised(line);
    }

    // The why line without its prefix, its list uncut.
    [[nodiscard]] std::string Unprefixed() const
    {
        std::string why = rt.why;
        if (rt.dungeon.id)
            if (DungeonPlan const* plan = sDungeons.GetPlan(rt.dungeon.id))
                if (std::string const prefix = "In " + plan->name + ": "; StartsWith(why, prefix.c_str()))
                    why = why.substr(prefix.size());
        return StartsWith(why, "Squad: ") ? why.substr(7) : why;
    }

    // -----------------------------------------------------------------------------------------------------------
    // A squad member: its leader decides
    // -----------------------------------------------------------------------------------------------------------

    [[nodiscard]] std::string NameOf(ObjectGuid guid) const
    {
        if (GuildBot const* other = guild.FindBot(guid))
            return other->name;
        if (guid == guild.leader && !guild.leaderPlan.name.empty())
            return guild.leaderPlan.name;
        Player const* other = ObjectAccessor::FindPlayer(guid);
        return other ? other->GetName() : std::string("its leader");
    }

    void DescribeMember()
    {
        ObjectGuid const leaderGuid = rt.squad.leader;
        std::string const leaderName = NameOf(leaderGuid);
        if (!player->IsAlive())
            DescribeDeath();
        if (rt.squad.partnerQuest)
            goal.push_back(Acore::StringFormat("Quest partner of {} for \"{}\"", leaderName, QuestTitle(rt.squad.partnerQuest)));

        GuildBot const* leaderBot = guild.FindPlanned(leaderGuid);
        Player* leader = sGuildBotHolder.GetPlannedPlayer(leaderGuid);
        BotRuntime const* state = service.GetRuntime(leaderGuid);
        if (!leaderBot || !leader || !state || (state->squad.following && state->squad.leader))
        {
            open = leader || !ObjectAccessor::FindPlayer(leaderGuid) ? leaderName + " leads the way" :
                Acore::StringFormat("You play {}: it goes where you go", leaderName);
            return;
        }
        PlanView view(service, guild, *leaderBot, leader, *state);
        view.Build();
        lead = leaderName + ": " + view.now;
        // (What it lacks itself stands in its own line already.)
        for (std::string const& line : view.wait)
            if (!StartsWith(line, (player->GetName() + " ").c_str()))
                wait.push_back(line);
        goal.insert(goal.end(), view.goal.begin(), view.goal.end());
        if (service.IsRaidLatecomer(bot.guid))
            if (DungeonPlan const* plan = sDungeons.GetPlan(state->dungeon.id))
                next.push_back(Acore::StringFormat("Follow the raid into {} as soon as it is free and ready", plan->name));
        next.insert(next.end(), view.next.begin(), view.next.end());
        open = view.open;
    }

    // -----------------------------------------------------------------------------------------------------------
    // Death
    // -----------------------------------------------------------------------------------------------------------

    void DescribeDeath()
    {
        if (player->GetMap()->IsDungeon() || rt.dungeon.id)
            return; // its group brings it back: the headline says how
        next.push_back(rt.spiritRes ? "Comes back to life at the graveyard" : "Comes back to life at its corpse");
    }

    // -----------------------------------------------------------------------------------------------------------
    // Dungeon and raid runs
    // -----------------------------------------------------------------------------------------------------------

    void DescribeRun()
    {
        BotRuntime::DungeonRun const& run = rt.dungeon;
        DungeonPlan const* plan = sDungeons.GetPlan(run.id);
        if (!plan)
            return;
        bool const inside = run.phase == 2;
        std::size_t const count = RunBossCount(run, *plan);

        // How far it is: bosses, the item it farms, which run of how many, wipes.
        std::string progress = plan->name;
        if (inside && run.farmItem && run.farmPlanned)
            progress += Acore::StringFormat(": farms {}, {} of {} targets left", ItemName(run.farmItem), run.farmLeft, run.farmTotal);
        else if (inside)
            progress += Acore::StringFormat(": {} of {} boss{} done", uint32(run.bossesDown), count, count == 1 ? "" : "es");
        if (inside && run.wipes)
            progress += Acore::StringFormat(", {} wipe{}", uint32(run.wipes), run.wipes == 1 ? "" : "s");
        auto const runs = service._dungeonRuns.find(bot.guid.GetCounter());
        uint32 const left = runs != service._dungeonRuns.end() ? runs->second.left : 1;
        uint32 const done = runs != service._dungeonRuns.end() ? runs->second.done : 0;
        if (left == DungeonRunsEndless)
            progress += Acore::StringFormat(", run {} (until you stop it)", done + 1);
        else if (left + done > 1)
            progress += Acore::StringFormat(", run {} of {}", done + 1, done + left);
        goal.push_back(progress);

        // (A raid does not wait for its last few: OrderService::FindRaidLatecomers.)
        int32 const share = plan->raid ? sBotSettings.Get(player, Setting::DungeonsRaidStartReady) : 100;
        if (!inside && share < 100)
            next.push_back(Acore::StringFormat("Enter {} when the tanks, the healers and {}% of the raid are ready", plan->name, share));
        else if (!inside)
            next.push_back(Acore::StringFormat("Enter {} when the whole group is there and ready", plan->name));
        else if (!player->IsInCombat() && !rt.pull.active)
            if (std::string const target = PullTarget(run); !target.empty())
                next.push_back("Pull " + target);

        if (inside && run.farmItem && !run.farmTargetName.empty())
            next.push_back("Next target: " + run.farmTargetName);
        DescribeBosses(run, *plan, count, inside);

        next.push_back("Leave " + plan->name);
        if (left == DungeonRunsEndless || left > 1)
            next.push_back("Start the next run");
    }

    // The creature the group stands ready for: the camp of a careful pull or a patrol it waits for.
    [[nodiscard]] std::string PullTarget(BotRuntime::DungeonRun const& run) const
    {
        for (ObjectGuid const& guid : { run.campFor, run.patrol })
            if (guid)
                if (Creature const* creature = ObjectAccessor::GetCreature(*player, guid); creature && creature->IsAlive())
                    return creature->GetName();
        return {};
    }

    void DescribeBosses(BotRuntime::DungeonRun const& run, DungeonPlan const& plan, std::size_t count, bool inside)
    {
        // Outside the order of the way is known only when a run has set it before (OrderService::BossOrder).
        std::vector<uint8> const* order = nullptr;
        if (!inside)
            if (auto const known = service._bossOrders.find(plan.id); known != service._bossOrders.end() &&
                known->second.size() == plan.bosses.size())
                order = &known->second;
        if (!inside && !order && plan.bosses.size() > 1)
        {
            next.push_back(Acore::StringFormat("{} bosses, their order is set inside", plan.bosses.size()));
            return;
        }
        constexpr std::size_t MaxBosses = 2;
        Map const* map = inside && player->GetMapId() == plan.mapId ? player->GetMap() : nullptr;
        std::size_t shown = 0, more = 0;
        std::string last;
        for (std::size_t i = inside ? run.boss : 0; i < count; ++i)
        {
            DungeonBoss const& boss = order ? plan.bosses[(*order)[i]] : RunBoss(run, plan, i);
            if ((boss.entry && boss.entry == fights) || (inside && i == run.boss && run.lootSince) ||
                (!boss.IsEvent() && BossFell(map, boss.spawnId)))
                continue;
            last = boss.name;
            if (shown == MaxBosses)
            {
                ++more;
                continue;
            }
            std::string text = Acore::StringFormat("Boss {} of {}: {}", i + 1, count, boss.name);
            if (map && !shown && boss.x != 0.0f)
                text += Acore::StringFormat(" ({} away)", Yards(player->GetExactDist2d(boss.x, boss.y)));
            next.push_back(text);
            ++shown;
        }
        if (more == 1)
            next.push_back("Then the last boss: " + last);
        else if (more)
            next.push_back(Acore::StringFormat("Then {} more bosses up to {}", more, last));
    }

    // -----------------------------------------------------------------------------------------------------------
    // Orders in the open world
    // -----------------------------------------------------------------------------------------------------------

    void DescribeOrder()
    {
        if (GuildFarmOrder const* order = sFarming.ActiveOrderFor(bot.guid))
        {
            goal.push_back(Acore::StringFormat("Guild farm order: {}, {}", ItemName(order->item), order->targetStock ?
                Acore::StringFormat("{} of {}", order->progress, order->targetStock) : Acore::StringFormat("{} so far", order->progress)));
            DescribeTravel();
            DescribeFarmEnd(order->targetStock);
            next.push_back("Back to its own order: " + OrderText(bot.order));
            return;
        }
        switch (bot.order.type)
        {
            case OrderType::Idle:
                goal.push_back("Order: Idle");
                open = "Nothing is planned: it stays there until it gets another order";
                return;
            case OrderType::Follow:
                goal.push_back("Order: Follow");
                open = "It goes where you go and has no plan of its own";
                return;
            case OrderType::Farm:
            {
                uint32 const owner = sStorageService.GetStorageOwnerOf(player);
                uint32 const stock = (owner ? sStorageService.GetStoredOfEntry(owner, bot.order.zoneId) : 0) +
                    player->GetItemCount(bot.order.zoneId);
                goal.push_back(Acore::StringFormat("Order: Farm {}, {}", ItemName(bot.order.zoneId), bot.order.farmTarget ?
                    Acore::StringFormat("{} of {} in the guild storage", stock, bot.order.farmTarget) :
                    Acore::StringFormat("{} looted so far", rt.farm.looted)));
                DescribeTravel();
                DescribeFarmEnd(bot.order.farmTarget);
                return;
            }
            case OrderType::Craft:
                goal.push_back("Order: Professions");
                DescribeProfessions();
                DescribeTravel();
                next.push_back("Go on until every profession has reached its target");
                open = "Which recipe or node comes next is decided step by step";
                return;
            default:
                break;
        }
        DescribeLevelling();
    }

    void DescribeFarmEnd(uint32 target)
    {
        next.push_back(target ? Acore::StringFormat("Farm on until there are {}", target) :
            std::string("Farm on: the order has no target and ends when you change it"));
    }

    void DescribeProfessions()
    {
        std::vector<std::string> skills;
        for (uint32 const skill : Professions::PlannedSkills(bot))
        {
            uint32 target = 0;
            for (std::size_t i = 0; i < 2; ++i)
                if (bot.professions.primary[i] == skill)
                    target = bot.professions.target[i];
            if (Professions::HasWork(bot, player, skill))
                skills.push_back(Acore::StringFormat("{} {} of {}", SkillName(skill), player->GetPureSkillValue(skill), target ? target : 300u));
        }
        if (!skills.empty())
            goal.push_back(ShortList(skills));
        if (rt.professionFocus)
            goal.push_back(SkillName(rt.professionFocus) + " first: it is far behind the others");
    }

    // The way of a journey: flight, ship, portal, and where it leads.
    void DescribeTravel()
    {
        BotTask const& task = rt.task;
        if (task.kind != TaskKind::Travel && task.kind != TaskKind::Voyage)
            return;
        if (task.hasFlightVia && !player->IsInFlight())
            next.push_back(Acore::StringFormat("Take a flight from {}", SpawnName(task.flightVia)));
        if (task.kind == TaskKind::Voyage)
        {
            TravelLink const& link = task.link;
            if (link.tram)
                next.push_back(Acore::StringFormat("Take the Deeprun Tram to {}", link.toName));
            else if (link.areaTrigger || link.gameObject)
                next.push_back(Acore::StringFormat("Go through {} to {}", link.name, link.toName));
            else if (task.voyage == VoyagePhase::Ride || task.voyage == VoyagePhase::Disembark)
                next.push_back(Acore::StringFormat("Go ashore in {}", link.toName));
            else
            {
                if (task.voyage == VoyagePhase::ToDock)
                    next.push_back(Acore::StringFormat("Wait for {} in {}", link.name, link.fromName));
                next.push_back(Acore::StringFormat("Sail with {} to {}", link.name, link.toName));
            }
        }
        // (The step after the way names the place itself: a hand-in, quests to pick up, the zone it looks for quests in.)
        else if (!task.targetName.empty() && !rt.errandQuest && !rt.cityPickupZone &&
            !(rt.targetZone && task.targetName == ZoneName(rt.targetZone)))
            next.push_back("Travel to " + task.targetName);
    }

    // AUTO, LEVEL_ZONE and dungeon quests: the quest it works on, the journey, and what the last look at the zone found.
    void DescribeLevelling()
    {
        BotTask const& task = rt.task;
        std::string order = "Order: " + OrderText(bot.order);
        if (bot.order.type == OrderType::Auto && rt.targetZone)
            order += ", levelling in " + ZoneName(rt.targetZone);

        uint32 current = task.questId && player->GetQuestStatus(task.questId) == QUEST_STATUS_INCOMPLETE ? task.questId : 0;
        // (Between two tasks, at a vendor or on a journey: the quest it has begun and goes on with.)
        if (!current && rt.activeQuest && player->GetQuestStatus(rt.activeQuest) == QUEST_STATUS_INCOMPLETE)
            current = rt.activeQuest;
        if (current)
        {
            std::string const left = OpenObjectives(player, current);
            goal.push_back(Acore::StringFormat("Quest \"{}\"{}", QuestTitle(current), left.empty() ? "" : ": " + left));
        }
        if (rt.catchUp.skill)
            goal.push_back(Acore::StringFormat("Catches up on {}: {} of {} for {}", SkillName(rt.catchUp.skill),
                player->GetPureSkillValue(rt.catchUp.skill), rt.catchUp.target, ZoneName(rt.catchUp.zone)));
        goal.push_back(order);

        DescribeTravel();
        bool const journey = task.kind == TaskKind::Travel || task.kind == TaskKind::Voyage;
        if (rt.errandQuest)
            next.push_back(Acore::StringFormat("Hand in \"{}\" at {}", QuestTitle(rt.errandQuest), rt.errandName));
        else if (rt.cityPickupZone && !rt.cityPickupName.empty())
            next.push_back("Pick up quests at " + rt.cityPickupName);
        else if (rt.catchUp.skill)
            next.push_back(Acore::StringFormat("Quest on in {} with {} at {}", ZoneName(rt.catchUp.zone), SkillName(rt.catchUp.skill),
                rt.catchUp.target));
        else if (journey && rt.targetZone && rt.targetZone != player->GetZoneId())
            next.push_back("Look for quests in " + ZoneName(rt.targetZone));

        if (current)
        {
            // What of it is left beside the task: the goal's line has the numbers.
            if (current != task.questId)
                next.push_back(Acore::StringFormat("Go on with \"{}\"", QuestTitle(current)));
            else
            {
                std::vector<std::string> others;
                for (Objective const& objective : ObjectivesOf(player, current))
                    if (objective.IsOpen() && objective.index != task.objective)
                        others.push_back(objective.name);
                if (!others.empty())
                    next.push_back("Then the rest of the quest: " + ShortList(others));
            }
            if (std::string const where = EnderOf(current); !where.empty())
                next.push_back(Acore::StringFormat("Hand in \"{}\" at {}", QuestTitle(current), where));
        }
        DescribeUpcoming(current);
        if (next.empty())
            open = "What comes next is decided when this is done";
        else
            open = "What comes after that is decided on the way";
    }

    // The NPC or object a quest is handed in at, the nearest on this map: "Marshal Dughan in Elwynn Forest".
    [[nodiscard]] std::string EnderOf(uint32 questId) const
    {
        std::vector<SpawnPoint> const enders = sWorldIndex.GetQuestEnders(questId);
        SpawnPoint const* best = nullptr;
        float bestDistance = 0.0f;
        for (SpawnPoint const& ender : enders)
        {
            bool const here = ender.mapId == player->GetMapId();
            float const distance = here ? player->GetExactDist2d(ender.x, ender.y) : 1000000.0f;
            if (!best || distance < bestDistance)
            {
                best = &ender;
                bestDistance = distance;
            }
        }
        if (!best)
            return {};
        uint32 const zone = sWorldIndex.GetSpawnZone(*best);
        return SpawnName(*best) + (zone ? " in " + ZoneName(zone) : std::string());
    }

    // What the last look at the zone's quests ranked behind the task (OrderService::PlanQuests), as far as it still holds.
    void DescribeUpcoming(uint32 current)
    {
        for (BotRuntime::Upcoming const& step : rt.upcoming)
        {
            if (step.questId == current || step.questId == rt.task.questId || step.questId == rt.errandQuest)
                continue;
            QuestStatus const status = player->GetQuestStatus(step.questId);
            std::string const title = QuestTitle(step.questId);
            if (step.kind == TaskKind::Pickup)
            {
                if (status == QUEST_STATUS_NONE && !player->GetQuestRewardStatus(step.questId))
                    next.push_back(Acore::StringFormat("Pick up \"{}\" from {}", title, step.targetName));
            }
            else if (step.kind == TaskKind::TurnIn)
            {
                if (status == QUEST_STATUS_COMPLETE)
                    next.push_back(Acore::StringFormat("Hand in \"{}\" at {}", title, step.targetName));
            }
            else if (status == QUEST_STATUS_INCOMPLETE)
            {
                std::string const left = OpenObjectives(player, step.questId);
                next.push_back(Acore::StringFormat("Quest \"{}\"{}", title, left.empty() ? "" : ": " + left));
            }
        }
    }

    // -----------------------------------------------------------------------------------------------------------
    // The end of the order
    // -----------------------------------------------------------------------------------------------------------

    void DescribeOrderEnd()
    {
        // What follows an order that ends by itself: the first of the queue, for a group of the run window what its
        // leader did before, else the autopilot.
        std::string after;
        if (!bot.orderQueue.empty())
            after = OrderText(bot.orderQueue.front());
        else if (auto const group = service._dungeonGroups.find(bot.guid.GetCounter());
            bot.order.type == OrderType::Dungeon && group != service._dungeonGroups.end())
        {
            BotOrder before;
            std::optional<OrderType> const type = OrderTypeFromToken(group->second.prevOrder);
            before.type = type && *type != OrderType::Dungeon ? *type : OrderType::Auto;
            before.zoneId = before.type == OrderType::Auto ? 0 : group->second.prevZone;
            after = OrderText(before);
        }
        else
            after = "Autopilot";

        bool const endless = bot.order.type == OrderType::Farm && !bot.order.farmTarget;
        bool const ends = bot.order.type == OrderType::Dungeon || bot.order.type == OrderType::DungeonQuests ||
            bot.order.type == OrderType::Craft || (bot.order.type == OrderType::Farm && !endless) ||
            (bot.order.type == OrderType::LevelZone && !bot.orderQueue.empty());
        auto const runs = service._dungeonRuns.find(bot.guid.GetCounter());
        bool const repeats = bot.order.type == OrderType::Dungeon && runs != service._dungeonRuns.end() &&
            runs->second.left == DungeonRunsEndless;

        std::string line;
        if (bot.order.timeoutMin && bot.order.setAt)
        {
            uint32 const endsAt = bot.order.setAt + uint32(bot.order.timeoutMin) * MINUTE;
            uint32 const left = endsAt > Now() ? (endsAt - Now() + MINUTE - 1) / MINUTE : 0;
            line = Acore::StringFormat("In {} min at the latest: {}", left, after);
        }
        else if (ends && !repeats)
            line = "After this order: " + after;

        // The last line is the order's: what does not fit goes from the middle.
        std::size_t const room = line.empty() ? MaxNext : MaxNext - 1;
        if (next.size() > room)
            next.resize(room);
        if (!line.empty())
            next.push_back(line);
    }
};

std::vector<std::pair<std::string, std::string>> OrderService::DescribeNext(ObjectGuid guid) const
{
    std::vector<std::pair<std::string, std::string>> lines;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(guid);
    GuildBot const* bot = guild ? guild->FindPlanned(guid) : nullptr;
    if (!bot)
    {
        lines.emplace_back("now", guild ? "Holds its position: it has no order" : "Not a guild character");
        if (guild)
            lines.emplace_back("open", "Nothing is planned until it gets an order");
        return lines;
    }
    Player* planned = sGuildBotHolder.GetPlannedPlayer(guid);
    if (!planned)
    {
        if (ObjectAccessor::FindPlayer(guid))
        {
            lines.emplace_back("now", "You play it yourself: the AI plans nothing meanwhile");
            lines.emplace_back("next", "When you hand it back: " + OrderText(bot->order));
        }
        else
            lines.emplace_back("now", "It is not in the world");
        return lines;
    }
    auto const itr = _runtime.find(guid);
    if (itr == _runtime.end())
    {
        lines.emplace_back("now", "The planner has not looked at it yet");
        return lines;
    }

    PlanView view(*this, *guild, *bot, planned, itr->second);
    view.Build();
    lines.emplace_back("now", view.now);
    if (!view.lead.empty())
        lines.emplace_back("lead", view.lead);
    for (std::string const& line : view.wait)
        lines.emplace_back("wait", line);
    for (std::string const& line : view.goal)
        lines.emplace_back("goal", line);
    for (std::string const& line : view.next)
        lines.emplace_back("next", line);
    if (!view.open.empty())
        lines.emplace_back("open", view.open);
    return lines;
}
