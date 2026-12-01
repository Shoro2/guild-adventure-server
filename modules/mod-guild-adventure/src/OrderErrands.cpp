/*
 * Errands of the order planner: completed quests whose ender stands outside the bot's target zone
 * (docs/orders.md "Errands"). Part of OrderService; kept in a file of its own.
 *
 * The quest planner works one zone: a turn-in is a task only when the ender is in the target zone, or within a few
 * hundred yards. Quests that end in a capital, in the next zone or across the sea ("Report to Ironforge", every
 * delivery) stayed in the log for good, and with them the chains behind them. An errand is the trip to such an ender:
 * the travel code the zone travel uses (flight paths, ships, zeppelins, portals), then an ordinary turn-in task.
 *
 * When: all reachable hand-ins when the zone has no quest work left or the bot is outside its zone anyway (about to
 * travel there); else only when a batch has gathered or the quest log runs short.
 *
 * What counts as reachable: an ender in the bot's region within walking distance, or with a flight that covers the way;
 * across regions at most two legs (ship, zeppelin, portal) with a short walk at both ends. Never into a zone whose level
 * range starts far above the bot.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Creature.h"
#include "DBCStores.h"
#include "Dungeons.h"
#include "Formulas.h"
#include "GameObject.h"
#include "GameTime.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildEvents.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Perf.h"
#include "Player.h"
#include "QuestDef.h"
#include "QuestSupport.h"
#include "Readiness.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldIndex.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_set>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";

    // In the zone and with quest work left, the bot leaves for hand-ins only when this many wait outside ...
    constexpr uint32 ErrandBatch = 3;
    // ... or when the quest log has fewer free slots than this.
    constexpr uint32 ErrandLogPressure = 3;
    // An ender this far away is walked to; farther ones need a flight that covers the way.
    constexpr float ErrandWalkDistance = 3000.0f;
    // Across regions: at most this many legs (ship, zeppelin, portal); a leg counts as this many yards.
    constexpr int32 ErrandMaxLegs = 2;
    constexpr float ErrandLegCost = 6000.0f;
    // A flight counts as this many yards on top of the walks to and from it.
    constexpr float ErrandFlightCost = 500.0f;
    // Outside its zone, or after an errand, hand-ins follow without the batch only when their trip costs at most this
    // (no voyage: a leg costs ErrandLegCost); a single one only when it is close (the way back counts as well: a priest
    // walked 2,314 yd to one hand-in and back, eleven minutes).
    constexpr float ErrandChainCost = 2500.0f;
    constexpr float ErrandSingleCost = 1000.0f;
    constexpr float ErrandSingleFarCost = 1500.0f;
    // Not into a zone whose level range starts more than this above the bot.
    constexpr uint8 ErrandLevelMargin = 5;
    // An errand the bot gave up is not tried again for this long.
    constexpr uint32 ErrandSkipMs = 30 * MINUTE * IN_MILLISECONDS;
    // The same limits the quest planner uses for turn-ins it treats as zone work (OrderService.cpp).
    constexpr float ZoneTurnInDistance = 2500.0f;
    constexpr float NearbyTurnInDistance = 400.0f;

    float Dist2d(float x1, float y1, float x2, float y2)
    {
        return std::sqrt((x1 - x2) * (x1 - x2) + (y1 - y2) * (y1 - y2));
    }

    float Dist2d(Player const* player, SpawnPoint const& spot)
    {
        return Dist2d(player->GetPositionX(), player->GetPositionY(), spot.x, spot.y);
    }

    std::string ZoneName(uint32 zoneId)
    {
        if (ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(zoneId))
            return zone->name;
        AreaTableEntry const* area = zoneId ? sAreaTableStore.LookupEntry(zoneId) : nullptr;
        return area ? area->area_name[LOCALE_enUS] : "the wilds";
    }

    std::string SpawnName(SpawnPoint const& spawn)
    {
        if (spawn.gameObject)
        {
            GameObjectTemplate const* goinfo = sObjectMgr->GetGameObjectTemplate(spawn.entry);
            return goinfo ? goinfo->name : "an object";
        }
        CreatureTemplate const* cinfo = sObjectMgr->GetCreatureTemplate(spawn.entry);
        return cinfo ? cinfo->Name : "someone";
    }

    bool CanTalkTo(SpawnPoint const& spawn, Player const* player)
    {
        if (spawn.gameObject)
            return true;
        CreatureTemplate const* cinfo = sObjectMgr->GetCreatureTemplate(spawn.entry);
        return cinfo && WorldIndex::IsFriendlyFaction(cinfo->faction, player);
    }

    uint32 FreeQuestSlots(Player const* player)
    {
        uint32 free = 0;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (!player->GetQuestSlotQuestId(slot))
                ++free;
        return free;
    }
}

void OrderService::DropErrand(GuildBot const& bot, BotRuntime& rt, char const* why)
{
    if (!rt.errandQuest)
        return;
    Quest const* quest = sObjectMgr->GetQuestTemplate(rt.errandQuest);
    LOG_INFO(ActivityLog, "activity: {} gives up the hand-in of quest {} \"{}\" at {}: {}; not tried again for {} min", bot.name,
        rt.errandQuest, quest ? quest->GetTitle() : "?", rt.errandName, why, ErrandSkipMs / (MINUTE * IN_MILLISECONDS));
    rt.errandSkip[rt.errandQuest] = getMSTime() + ErrandSkipMs;
    rt.errandQuest = 0;
    rt.errandStuck = 0;
}

std::optional<OrderService::ErrandOption> OrderService::FindErrand(GuildBot const& bot, Player* player, BotRuntime const& rt,
    uint32 zoneId, uint32 questId, std::string* whyNot) const
{
    Perf::Get().errands.fetch_add(1, std::memory_order_relaxed);
    auto no = [&](char const* why) -> std::optional<ErrandOption>
    {
        if (whyNot)
            *whyNot = why;
        return std::nullopt;
    };

    uint32 const now = getMSTime();
    TeamId const team = player->GetTeamId();
    uint8 const level = player->GetLevel();
    Region const here = GetRegion(player);
    // A quest far below the bot (grey: its hand-in gives next to nothing), unless it teaches an unlearned class spell.
    Quest const* questTemplate = sObjectMgr->GetQuestTemplate(questId);
    if (questTemplate && QuestSupport::OwnsUniqueQuestReward(player, questTemplate))
        return no("already owns its unique reward item");
    bool const classSpell = sWorldIndex.QuestTeachesUnlearnedSpell(player, questId);
    bool const grey = !classSpell && questTemplate && uint32(player->GetQuestLevel(questTemplate)) <= Acore::XP::GetGrayLevel(level);

    auto block = bot.questBlocks.find(questId);
    if (block != bot.questBlocks.end() && block->second.blocked)
        return no("its turn-in failed twice");
    auto skip = rt.errandSkip.find(questId);
    if (skip != rt.errandSkip.end() && now < skip->second)
        return no("given up a moment ago");

    std::vector<SpawnPoint> enders;
    for (SpawnPoint const& ender : sWorldIndex.GetQuestEnders(questId))
        if (!IsNpcBlocked(player, ender))
            enders.push_back(ender);
    if (enders.empty())
        return no(sWorldIndex.GetQuestEnders(questId).empty() ? "no ender in the open world" :
            "the guild's characters could not get to its ender (left alone for a day)");

    // Zone work: in its target zone PlanQuests turns it into a turn-in task. Outside the zone the quest planner does
    // not run, so every hand-in is an errand there, the one next door too.
    bool const inZone = player->GetZoneId() == zoneId;
    for (SpawnPoint const& ender : enders)
    {
        if (!inZone || rt.IsAvoided(ender) || !CanTalkTo(ender, player))
            continue;
        if (ender.mapId == player->GetMapId() && sWorldIndex.GetSpawnRegion(ender) == here)
        {
            float const distance = Dist2d(player, ender);
            if (distance <= NearbyTurnInDistance || (distance <= ZoneTurnInDistance && sWorldIndex.GetSpawnZone(ender) == zoneId))
                return no("zone work");
        }
    }

    // What the trip to a spot costs (yards of walking, legs and flights counted in), or why the bot should not go.
    char const* reason = "no ender the bot can talk to";
    auto reach = [&](SpawnPoint const& spot) -> std::optional<float>
    {
        // A place set aside after deaths or a lost fight (RiskModel, FightEscape): no errand into it for the time.
        // (On any map: the verdict is the spawn data's. Mojowind, 50, sailed from Tanaris to the Bloodsail
        // Correspondence in the middle of the pirates' camp on the Wild Shore, round 259.)
        if (!IsPlaceUsable(player, rt, spot.mapId, spot.x, spot.y, spot.z))
        {
            reason = "the ender stands among creatures the bot cannot take";
            return std::nullopt;
        }
        if (rt.IsInAvoidedArea(spot.mapId, spot.x, spot.y, level))
        {
            reason = "the place is set aside after deaths or a lost fight";
            return std::nullopt;
        }

        if (ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(sWorldIndex.GetSpawnZone(spot)))
            if (zone->minLevel > level + ErrandLevelMargin)
            {
                reason = "the zone of the ender is too high";
                return std::nullopt;
            }

        Region const there = sWorldIndex.GetSpawnRegion(spot);
        if (here == Region::None || there == Region::None)
        {
            reason = "unknown region";
            return std::nullopt;
        }

        if (here == there)
        {
            if (spot.mapId != player->GetMapId())
            {
                reason = "another map";
                return std::nullopt;
            }
            float const distance = Dist2d(player, spot);
            if (distance <= ErrandWalkDistance)
                return distance;
            FlightPlan flight;
            if (FindFlight(player, rt, spot.mapId, spot.x, spot.y, spot.z, flight, sBotSettings.Get(player, Setting::WalksMaxLevelsAbove)))
                return flight.toMaster + flight.fromLanding + ErrandFlightCost;
            reason = "too far to walk and no flight covers the way";
            return std::nullopt;
        }

        // Across the sea only for a quest that still gives something (a level-25 shaman sailed to Theramore for a
        // level-10 quest whose ender stands on Bloodmyst Isle, two ships and a continent's walk away).
        if (grey)
        {
            reason = "the quest is far below its level: its hand-in is not worth a voyage";
            return std::nullopt;
        }
        int32 const legs = sWorldIndex.CountTravelLegs(here, there, team, player->GetLevel());
        if (legs < 1 || legs > ErrandMaxLegs)
        {
            reason = legs < 1 ? "no ship, zeppelin or portal goes there" : "too many legs";
            return std::nullopt;
        }
        // Not back across the sea it has just crossed: the hand-ins over there wait the hour the zone choice waits.
        // (The errand that crossing was for may take its second leg.)
        if (rt.CrossedLately() && rt.errandCrossing != questId)
        {
            reason = "it went ashore less than an hour ago and stays on this side";
            return std::nullopt;
        }
        if (rt.SeaClosed(now, player->GetMapId(), player->GetPositionX(), player->GetPositionY()))
        {
            reason = "the way to the ship was refused from here a moment ago";
            return std::nullopt;
        }
        TravelLink const* link = sWorldIndex.NextTravelLink(here, there, team, player->GetMapId(), player->GetPositionX(),
            player->GetPositionY(), spot.mapId, spot.x, spot.y, player->GetLevel());
        if (!link || link->from.mapId != player->GetMapId())
        {
            reason = "no ship, zeppelin or portal goes there";
            return std::nullopt;
        }

        float toDock = Dist2d(player->GetPositionX(), player->GetPositionY(), link->from.x, link->from.y);
        if (toDock > ErrandWalkDistance)
        {
            FlightPlan flight;
            if (!FindFlight(player, rt, link->from.mapId, link->from.x, link->from.y, link->from.z, flight))
            {
                reason = "the dock is too far to walk and no flight covers the way";
                return std::nullopt;
            }
            toDock = flight.toMaster + flight.fromLanding + ErrandFlightCost;
        }
        // The walk at the far end is known when one leg gets there; after two legs the errand is looked at again.
        float fromDock = 0.0f;
        if (legs == 1)
        {
            if (link->to.mapId != spot.mapId)
            {
                reason = "another map";
                return std::nullopt;
            }
            fromDock = Dist2d(link->to.x, link->to.y, spot.x, spot.y);
            if (fromDock > ErrandWalkDistance)
            {
                reason = "too far from the dock";
                return std::nullopt;
            }
        }
        return toDock + float(legs) * ErrandLegCost + fromDock;
    };

    std::optional<ErrandOption> best;
    for (SpawnPoint const& ender : enders)
    {
        if (rt.IsAvoided(ender) || !CanTalkTo(ender, player))
            continue;
        if (std::optional<float> cost = reach(ender))
            if (!best || *cost < best->cost)
                best = ErrandOption{ questId, ender, *cost };
    }
    if (!best)
        return no(reason);
    return best;
}

void OrderService::DescribeErrands(GuildBot const& bot, Player* player, BotRuntime const& rt, std::vector<std::string>& lines) const
{
    if (rt.errandQuest)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(rt.errandQuest);
        lines.push_back(Acore::StringFormat("errand: hand in quest {} \"{}\" at {}", rt.errandQuest, quest ? quest->GetTitle() : "?",
            rt.errandName));
    }
    for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = player->GetQuestSlotQuestId(slot);
        if (!questId || questId == rt.errandQuest || player->GetQuestStatus(questId) != QUEST_STATUS_COMPLETE)
            continue;
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        std::string whyNot;
        if (std::optional<ErrandOption> option = FindErrand(bot, player, rt, rt.targetZone, questId, &whyNot))
            lines.push_back(Acore::StringFormat("hand-in outside the zone: quest {} \"{}\" at {} in {}, about {:.0f} yd", questId,
                quest ? quest->GetTitle() : "?", SpawnName(option->spot), ZoneName(sWorldIndex.GetSpawnZone(option->spot)), option->cost));
        else if (whyNot != "zone work")
            lines.push_back(Acore::StringFormat("hand-in outside the zone: quest {} \"{}\": not now ({})", questId,
                quest ? quest->GetTitle() : "?", whyNot));
    }
}

bool OrderService::PlanErrand(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt, uint32 zoneId, bool all, bool distant)
{
    uint32 const now = getMSTime();
    TeamId const team = player->GetTeamId();

    // A running errand: still to do?
    if (rt.errandQuest)
    {
        auto block = bot.questBlocks.find(rt.errandQuest);
        if (player->GetQuestStatus(rt.errandQuest) != QUEST_STATUS_COMPLETE)
        {
            rt.errandQuest = 0;
            rt.errandStuck = 0;
            all = true; // on the road already: the other hand-ins that can be reached from here follow
        }
        else if (rt.IsAvoided(rt.errandSpot) || (block != bot.questBlocks.end() && block->second.blocked))
        {
            DropErrand(bot, rt, "the ender could not be dealt with");
            all = true;
        }
    }

    if (!rt.errandQuest)
    {
        // Skips that ran out.
        for (auto itr = rt.errandSkip.begin(); itr != rt.errandSkip.end();)
            itr = now >= itr->second ? rt.errandSkip.erase(itr) : std::next(itr);

        std::vector<ErrandOption> errands;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const questId = player->GetQuestSlotQuestId(slot);
            if (!questId || player->GetQuestStatus(questId) != QUEST_STATUS_COMPLETE)
                continue;
            if (std::optional<ErrandOption> errand = FindErrand(bot, player, rt, zoneId, questId))
                errands.push_back(*errand);
        }
        if (errands.empty())
            return false;
        // Completed class quests that teach a spell the bot has not yet learned bypass errand batching and go first.
        bool const hasClassSpell = std::any_of(errands.begin(), errands.end(), [&](ErrandOption const& errand)
        {
            return sWorldIndex.QuestTeachesUnlearnedSpell(player, errand.questId);
        });
        if (hasClassSpell)
            std::erase_if(errands, [&](ErrandOption const& errand)
            {
                return !sWorldIndex.QuestTeachesUnlearnedSpell(player, errand.questId);
            });
        else if (errands.size() < ErrandBatch && FreeQuestSlots(player) >= ErrandLogPressure)
        {
            if (!all && !distant)
                return false;
            // Outside its zone, or on the road already (an errand has just been done): the hand-ins near follow. One
            // that is a voyage or a long way off waits for the batch, or until the zone has nothing left (a shaman's
            // third hand-in in a row was a single quest two ships away, straight after two in Stormwind and Ironforge).
            if (!distant)
                std::erase_if(errands, [](ErrandOption const& errand) { return errand.cost > ErrandChainCost; });
            // A single hand-in only when it is close, a little farther when the zone has nothing left.
            if (errands.size() == 1 && errands.front().cost > (distant ? ErrandSingleFarCost : ErrandSingleCost))
                errands.clear();
            if (errands.empty())
                return false;
        }

        auto best = std::min_element(errands.begin(), errands.end(), [](ErrandOption const& a, ErrandOption const& b)
        {
            return a.cost < b.cost || (a.cost == b.cost && a.questId < b.questId);
        });
        rt.errandQuest = best->questId;
        rt.errandSpot = best->spot;
        rt.errandStuck = 0;
        rt.errandTravelStarts = 0;
        rt.errandName = Acore::StringFormat("{} in {}", SpawnName(best->spot), ZoneName(sWorldIndex.GetSpawnZone(best->spot)));
        Quest const* quest = sObjectMgr->GetQuestTemplate(best->questId);
        LOG_INFO(ActivityLog, "activity: {} starts an errand: hand in quest {} \"{}\" at {} (about {:.0f} yd; {} hand-in{} outside {})",
            bot.name, best->questId, quest ? quest->GetTitle() : "?", rt.errandName, best->cost, errands.size(),
            errands.size() == 1 ? " waits" : "s wait", ZoneName(zoneId));
    }

    Quest const* quest = sObjectMgr->GetQuestTemplate(rt.errandQuest);
    std::string const title = quest ? quest->GetTitle() : "?";

    // The ender stands next to the bot's inn, and the inn is far from here: the hearthstone is the way.
    if (HearthTowards(player, rt, rt.errandSpot.mapId, rt.errandSpot.x, rt.errandSpot.y,
        Acore::StringFormat("its inn stands next to {}, where it hands in quest {}", rt.errandName, rt.errandQuest)))
        return true;

    // Another region: the next ship, zeppelin or portal towards the ender.
    Region const here = GetRegion(player);
    Region const there = sWorldIndex.GetSpawnRegion(rt.errandSpot);
    if (here != there)
    {
        TravelLink const* link = sWorldIndex.NextTravelLink(here, there, team, player->GetMapId(), player->GetPositionX(),
            player->GetPositionY(), rt.errandSpot.mapId, rt.errandSpot.x, rt.errandSpot.y, player->GetLevel());
        if (!link)
        {
            DropErrand(bot, rt, "no ship, zeppelin or portal goes there from here");
            return false;
        }
        StartVoyage(player, rt, *link);
        // The voyage is the errand's: without the mark its refused walk to the dock set the bot's own zone aside and
        // sent it home by hearthstone, where the errand went on (a level-45 warrior at Thorium Point: its zone, the
        // Searing Gorge, written off for a hand-in at Theramore, a hearth to Booty Bay, the ship to Ratchet), and the
        // look at the zones after going ashore for a hand-in never came (it sailed back for a zone on the side it
        // had left, with twelve quests waiting on the side it stood on).
        rt.task.errand = true;
        rt.task.questId = rt.errandQuest;
        StepTask(guild, bot, player, rt);
        return true;
    }

    if (rt.errandSpot.mapId != player->GetMapId())
    {
        DropErrand(bot, rt, "the ender is on another map");
        return false;
    }

    constexpr float PortalRoomYards = 60.0f;
    constexpr float PortalRoomHeight = 12.0f;
    BotTask task;
    task.hasSpot = true;
    task.spot = rt.errandSpot;
    // An ender in a room only a local teleporter reaches (e.g. Jennea Cannon in Stormwind's Wizard's Sanctum): travel
    // to the teleporter entrance first so RoadMap routes through the city instead of dead-ending outside a cliff wall
    // at the underground room's height. Once within ErrandArriveDistance of the entrance, TurnIn hands off to
    // ThroughLocalPortal.
    SpawnPoint travelSpot = rt.errandSpot;
    LocalPortal portal;
    if (sWorldIndex.FindLocalPortalInto(rt.errandSpot.mapId, rt.errandSpot.x, rt.errandSpot.y, rt.errandSpot.z,
            PortalRoomYards, PortalRoomHeight, portal) &&
        (Dist2d(player->GetPositionX(), player->GetPositionY(), portal.targetX, portal.targetY) > PortalRoomYards ||
            std::fabs(player->GetPositionZ() - portal.targetZ) > PortalRoomHeight))
    {
        travelSpot.x = portal.x;
        travelSpot.y = portal.y;
        travelSpot.z = portal.z;
    }
    if (Dist2d(player, travelSpot) > ErrandArriveDistance)
    {
        // Begun again and again without getting nearer (a pack or a fight on the way ended it each time; a level-22
        // priest began one such travel ten times in four minutes, six of them within one): the hand-in waits.
        constexpr uint8 RestartLimit = 3;
        constexpr uint32 RestartWindowMs = 10 * MINUTE * IN_MILLISECONDS;
        constexpr float RestartProgress = 150.0f;
        float const left = Dist2d(player, travelSpot);
        if (!rt.errandTravelStarts || getMSTimeDiff(rt.errandTravelAt, now) > RestartWindowMs || left < rt.errandTravelLeft - RestartProgress)
        {
            rt.errandTravelStarts = 0;
            rt.errandTravelAt = now;
            rt.errandTravelLeft = left;
        }
        if (++rt.errandTravelStarts > RestartLimit)
        {
            rt.errandTravelStarts = 0;
            DropErrand(bot, rt, "its travel was begun 4 times without getting nearer (a pack or a fight on the way each time)");
            return false;
        }
        task.spot = travelSpot;
        task.kind = TaskKind::Travel;
        task.errand = true;
        task.questId = rt.errandQuest;
        task.targetName = rt.errandName;
        StartTask(player, rt, task);
        rt.why = Acore::StringFormat("Travelling to {} to turn in \"{}\"", rt.errandName, title);
        StepTask(guild, bot, player, rt);
        return true;
    }

    task.kind = TaskKind::TurnIn;
    task.questId = rt.errandQuest;
    task.targetName = SpawnName(rt.errandSpot);
    StartTask(player, rt, task);
    rt.why = Acore::StringFormat("Turning in \"{}\" at {}", title, rt.errandName);
    return true;
}

bool OrderService::PlanCityPickup(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt, uint32 zoneId, bool atCapEmpty)
{
    if (bot.order.type != OrderType::Auto || rt.squad.partnerQuest)
        return false;

    constexpr uint32 CityPickupCooldownMs = 45 * MINUTE * IN_MILLISECONDS;
    constexpr float CitySweepRadius = 700.0f;
    constexpr uint32 CityMinFreeSlots = 5; // keep headroom above MinFreeQuestSlots (3) so log care never drops them
    constexpr uint32 CityMinQuestsToVisit = 2;

    uint32 const now = getMSTime();
    uint32 const curZone = player->GetZoneId();
    TeamId const team = player->GetTeamId();
    uint8 const level = player->GetLevel();

    // (1) Already standing inside one of our capital cities (e.g. after an errand, training, crafting or arrival):
    // sweep all nearby pickable quests & local turn-ins before leaving for the leveling zone.
    if (curZone != zoneId && WorldIndex::IsCapitalQuestZone(curZone, team))
    {
        if (PlanQuests(bot, player, rt, curZone, CitySweepRadius, true))
            return true;
        if (rt.cityPickupZone == curZone)
        {
            rt.cityPickupZone = 0;
            rt.cityPickupQuest = 0;
            rt.cityPickupTravelStarts = 0;
        }
        rt.cityPickupCooldown[curZone] = now + CityPickupCooldownMs;
        return false;
    }

    if (FreeQuestSlots(player) < CityMinFreeSlots)
    {
        rt.cityPickupZone = 0;
        rt.cityPickupQuest = 0;
        return false;
    }

    auto findCityQuests = [&](uint32 cityZone, uint32& targetZoneMatches, uint32& sampleQuest, SpawnPoint& sampleSpot) -> uint32
    {
        uint32 count = 0;
        targetZoneMatches = 0;
        sampleQuest = 0;
        float bestDist = 0.0f;
        for (uint32 qid : sWorldIndex.GetZoneQuests(cityZone))
        {
            Quest const* q = sObjectMgr->GetQuestTemplate(qid);
            if (!q || rt.IsDangerous(qid, level) || sQuestSupport.IsLeftAlone(player, qid) || !IsQuestPickable(bot, player, q))
                continue;
            // Only visit for quests that are yellow/green/orange (never red).
            if (q->GetQuestLevel() > 0 && player->GetQuestLevel(q) >= int32(level) + 5)
                continue;
            std::optional<SpawnPoint> giver;
            for (SpawnPoint const& sp : sWorldIndex.GetQuestStarters(qid))
            {
                if (sp.mapId != player->GetMapId() || sWorldIndex.GetSpawnZone(sp) != cityZone)
                    continue;
                if (rt.IsAvoided(sp) || IsNpcBlocked(player, sp) || !CanTalkTo(sp, player))
                    continue;
                if (rt.IsInAvoidedArea(sp.mapId, sp.x, sp.y, level) || !IsPlaceUsable(player, rt, sp.mapId, sp.x, sp.y, sp.z))
                    continue;
                giver = sp;
                break;
            }
            if (!giver)
                continue;
            ++count;
            if (zoneId && sWorldIndex.GetQuestZone(qid) == zoneId)
                ++targetZoneMatches;
            float const d = Dist2d(player, *giver);
            if (!sampleQuest || d < bestDist)
            {
                bestDist = d;
                sampleQuest = qid;
                sampleSpot = *giver;
            }
        }
        return count;
    };

    // (2) Continue an active capital-city pickup trip if still valid.
    if (rt.cityPickupZone)
    {
        uint32 targetMatches = 0, sampleQuest = 0;
        SpawnPoint sampleSpot;
        uint32 const avail = findCityQuests(rt.cityPickupZone, targetMatches, sampleQuest, sampleSpot);
        if (avail == 0 || !sampleQuest)
        {
            rt.cityPickupCooldown[rt.cityPickupZone] = now + CityPickupCooldownMs;
            rt.cityPickupZone = 0;
            rt.cityPickupQuest = 0;
            rt.cityPickupTravelStarts = 0;
            return false;
        }
        rt.cityPickupQuest = sampleQuest;
        rt.cityPickupSpot = sampleSpot;
        rt.cityPickupName = Acore::StringFormat("{} in {}", SpawnName(sampleSpot), ZoneName(rt.cityPickupZone));
    }
    else
    {
        // Only start a fresh proactive capital trip when outside the leveling zone, at level-cap empty, or when a
        // same-region capital holds a batch of quests (or a quest specifically for our target zone) off cooldown.
        Region const here = GetRegion(player);
        uint32 bestCity = 0, bestQuest = 0, bestCount = 0;
        float bestCost = 0.0f;
        SpawnPoint bestSpot;
        for (uint32 cityZone : WorldIndex::CapitalQuestZones(team))
        {
            if (auto cd = rt.cityPickupCooldown.find(cityZone); cd != rt.cityPickupCooldown.end() && now < cd->second)
                continue;
            uint32 targetMatches = 0, sampleQuest = 0;
            SpawnPoint sampleSpot;
            uint32 const count = findCityQuests(cityZone, targetMatches, sampleQuest, sampleSpot);
            uint32 const needed = (atCapEmpty || targetMatches > 0) ? 1u : CityMinQuestsToVisit;
            if (count < needed || !sampleQuest)
                continue;
            if (sWorldIndex.GetSpawnRegion(sampleSpot) != here || sampleSpot.mapId != player->GetMapId())
                continue;
            float cost = Dist2d(player, sampleSpot);
            if (cost > ErrandWalkDistance)
            {
                FlightPlan flight;
                if (!FindFlight(player, rt, sampleSpot.mapId, sampleSpot.x, sampleSpot.y, sampleSpot.z, flight,
                        sBotSettings.Get(player, Setting::WalksMaxLevelsAbove)))
                    continue;
                cost = flight.toMaster + flight.fromLanding + ErrandFlightCost;
            }
            if (!bestCity || cost < bestCost || (cost == bestCost && count > bestCount))
            {
                bestCity = cityZone;
                bestQuest = sampleQuest;
                bestCount = count;
                bestCost = cost;
                bestSpot = sampleSpot;
            }
        }
        if (!bestCity)
            return false;
        rt.cityPickupZone = bestCity;
        rt.cityPickupQuest = bestQuest;
        rt.cityPickupSpot = bestSpot;
        rt.cityPickupName = Acore::StringFormat("{} in {}", SpawnName(bestSpot), ZoneName(bestCity));
        rt.cityPickupTravelStarts = 0;
        LOG_INFO(ActivityLog, "activity: {} travels to {} to pick up {} available quest{} (about {:.0f} yd)",
            bot.name, ZoneName(bestCity), bestCount, bestCount == 1 ? "" : "s", bestCost);
    }

    // Travel to the capital giver (reuses travel/flight machinery; once inside the city, branch (1) sweeps all quests).
    constexpr uint8 RestartLimit = 3;
    constexpr uint32 RestartWindowMs = 10 * MINUTE * IN_MILLISECONDS;
    constexpr float RestartProgress = 150.0f;
    float const left = Dist2d(player, rt.cityPickupSpot);
    if (!rt.cityPickupTravelStarts || getMSTimeDiff(rt.cityPickupTravelAt, now) > RestartWindowMs || left < rt.cityPickupTravelLeft - RestartProgress)
    {
        rt.cityPickupTravelStarts = 0;
        rt.cityPickupTravelAt = now;
        rt.cityPickupTravelLeft = left;
    }
    if (++rt.cityPickupTravelStarts > RestartLimit)
    {
        rt.cityPickupTravelStarts = 0;
        rt.cityPickupCooldown[rt.cityPickupZone] = now + CityPickupCooldownMs;
        LOG_INFO(ActivityLog, "activity: {} puts off its quest pickup trip to {} for {} min (travel restarted 4 times without getting nearer)",
            bot.name, ZoneName(rt.cityPickupZone), CityPickupCooldownMs / (MINUTE * IN_MILLISECONDS));
        rt.cityPickupZone = 0;
        rt.cityPickupQuest = 0;
        return false;
    }

    BotTask task;
    task.kind = TaskKind::Travel;
    task.errand = true;
    task.questId = rt.cityPickupQuest;
    task.hasSpot = true;
    task.spot = rt.cityPickupSpot;
    task.targetName = rt.cityPickupName;
    StartTask(player, rt, task);
    rt.why = Acore::StringFormat("Travelling to {} to pick up quests", ZoneName(rt.cityPickupZone));
    StepTask(guild, bot, player, rt);
    return true;
}

bool OrderService::CheckDungeonQuestsOrder(AdventureGuild const& guild, uint32 dungeonId, std::string& error) const
{
    DungeonPlan const* plan = sDungeons.GetPlan(dungeonId);
    DungeonInfo const* info = sReadiness.Find(dungeonId);
    if (!plan || !info)
    {
        error = "that dungeon or raid is not known";
        return false;
    }
    if (info->team < 2 && info->team != uint8(guild.team))
    {
        error = Acore::StringFormat("{} lies in the other side's capital", plan->name);
        return false;
    }
    return true;
}

void OrderService::RunDungeonQuests(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt)
{
    if (rt.task.kind != TaskKind::None && StepTask(guild, bot, player, rt))
        return;

    uint32 const now = getMSTime();
    if (now < rt.waitUntil)
        return;

    // A fresh script event or upkeep / poison top-up takes precedence before travelling to the next step.
    CareForStaleQuests(guild, bot, player, rt);
    if (PlanFreshEvent(bot, player, rt) || PlanUpkeep(bot, player, rt) || PlanPoisonStop(player, rt))
        return;

    auto finishOrder = [&](std::string const& summary)
    {
        LOG_INFO(ActivityLog, "activity: {} finished DUNGEON_QUESTS: {}", bot.name, summary);
        RecordEvent(guild, "ORDER", bot.guid, Acore::StringFormat("{}: {}", bot.name, summary), player->GetLevel());
        if (AdvanceOrderQueue(guild, bot, "dungeon quests finished"))
            return;
        bot.order.type = OrderType::Auto;
        bot.order.zoneId = 0;
        bot.order.setAt = uint32(GameTime::GetGameTime().count());
        sGuildAdventureMgr.SaveOrder(bot);
        OnOrderChanged(guild, bot);
        PushBot(guild, bot.guid, false);
    };

    DungeonPlan const* plan = sDungeons.GetPlan(bot.order.zoneId);
    if (!plan)
    {
        finishOrder("unknown dungeon or raid; returning to Autopilot.");
        return;
    }

    std::vector<uint32> const& dqList = sWorldIndex.GetDungeonQuests(plan->mapId);
    if (dqList.empty())
    {
        finishOrder(Acore::StringFormat("no open-world prequests or dungeon quests found for {}.", plan->name));
        return;
    }

    Region const here = GetRegion(player);
    TeamId const team = player->GetTeamId();
    uint8 const level = player->GetLevel();
    int32 const walkMargin = sBotSettings.Get(player, Setting::WalksMaxLevelsAbove);

    constexpr float DirectTurnInYards = 2500.0f;
    constexpr float DirectPickupYards = 1500.0f;
    constexpr float DirectWorkYards = 2500.0f;
    constexpr uint32 SkipMs = 10 * MINUTE * IN_MILLISECONDS;

    auto isSkipped = [&](uint32 qid) -> bool
    {
        auto itr = rt.dungeonQuestSkip.find(qid);
        return itr != rt.dungeonQuestSkip.end() && now < itr->second;
    };

    auto spotReachCost = [&](SpawnPoint const& spot, bool npcCheck) -> std::optional<float>
    {
        if (rt.IsAvoided(spot) || rt.IsInAvoidedArea(spot.mapId, spot.x, spot.y, level))
            return std::nullopt;
        if (npcCheck && (IsNpcBlocked(player, spot) || !CanTalkTo(spot, player)))
            return std::nullopt;
        if (npcCheck && !IsPlaceUsable(player, rt, spot.mapId, spot.x, spot.y, spot.z))
            return std::nullopt;
        if (ZoneTemplate const* z = sGuildAdventureMgr.GetZone(sWorldIndex.GetSpawnZone(spot)))
            if (z->minLevel > level + ErrandLevelMargin + 2)
                return std::nullopt;
        Region const there = sWorldIndex.GetSpawnRegion(spot);
        if (here == Region::None || there == Region::None)
            return std::nullopt;
        if (here == there)
        {
            if (spot.mapId != player->GetMapId())
                return std::nullopt;
            float const d = Dist2d(player, spot);
            if (d <= ErrandWalkDistance)
                return d;
            FlightPlan flight;
            if (FindFlight(player, rt, spot.mapId, spot.x, spot.y, spot.z, flight, walkMargin))
                return flight.toMaster + flight.fromLanding + ErrandFlightCost;
            // Allow longer on-foot travel on the same landmass if no flight is known yet.
            return d + ErrandFlightCost * 2.0f;
        }
        int32 const legs = sWorldIndex.CountTravelLegs(here, there, team, level);
        if (legs < 1 || legs > ErrandMaxLegs)
            return std::nullopt;
        if (!sWorldIndex.NextTravelLink(here, there, team, player->GetMapId(), player->GetPositionX(), player->GetPositionY(),
                spot.mapId, spot.x, spot.y, level))
            return std::nullopt;
        return float(legs) * ErrandLegCost;
    };

    auto bestReachableSpot = [&](std::vector<SpawnPoint> const& spots, bool npcCheck, SpawnPoint& outSpot, float& outCost) -> bool
    {
        bool found = false;
        for (SpawnPoint const& sp : spots)
        {
            std::optional<float> cost = spotReachCost(sp, npcCheck);
            if (!cost)
                continue;
            if (!found || *cost < outCost)
            {
                found = true;
                outSpot = sp;
                outCost = *cost;
            }
        }
        return found;
    };

    auto travelTo = [&](SpawnPoint const& spot, uint32 qid, std::string const& reasonText) -> bool
    {
        Region const there = sWorldIndex.GetSpawnRegion(spot);
        if (here != there)
        {
            if (TravelLink const* link = sWorldIndex.NextTravelLink(here, there, team, player->GetMapId(),
                    player->GetPositionX(), player->GetPositionY(), spot.mapId, spot.x, spot.y, level))
            {
                StartVoyage(player, rt, *link);
                rt.why = Acore::StringFormat("{}: {} ({} -> {})", plan->name, reasonText, link->fromName, link->toName);
                StepTask(guild, bot, player, rt);
                return true;
            }
            return false;
        }
        SpawnPoint travelSpot = spot;
        LocalPortal portal;
        if (sWorldIndex.FindLocalPortalInto(spot.mapId, spot.x, spot.y, spot.z, 25.0f, 35.0f, portal) &&
            (Dist2d(player->GetPositionX(), player->GetPositionY(), portal.targetX, portal.targetY) > 25.0f ||
                std::fabs(player->GetPositionZ() - portal.targetZ) > 35.0f))
        {
            travelSpot.x = portal.x;
            travelSpot.y = portal.y;
            travelSpot.z = portal.z;
        }
        BotTask task;
        task.kind = TaskKind::Travel;
        task.errand = true;
        task.questId = qid;
        task.hasSpot = true;
        task.spot = travelSpot;
        task.targetName = Acore::StringFormat("{} in {}", SpawnName(spot), ZoneName(sWorldIndex.GetSpawnZone(spot)));
        StartTask(player, rt, task);
        rt.why = Acore::StringFormat("{}: {}", plan->name, reasonText);
        StepTask(guild, bot, player, rt);
        return true;
    };

    // (1) Turn in any completed quest of this dungeon/raid whose ender stands in the open world (unlocks chain follow-ups!).
    {
        uint32 bestQ = 0;
        SpawnPoint bestSpot;
        float bestCost = 0.0f;
        for (uint32 qid : dqList)
        {
            if (isSkipped(qid) || player->GetQuestStatus(qid) != QUEST_STATUS_COMPLETE)
                continue;
            auto blk = bot.questBlocks.find(qid);
            if (blk != bot.questBlocks.end() && blk->second.blocked)
                continue;
            SpawnPoint sp;
            float cost = 0.0f;
            if (!bestReachableSpot(sWorldIndex.GetQuestEnders(qid), true, sp, cost))
                continue;
            if (!bestQ || cost < bestCost)
            {
                bestQ = qid;
                bestSpot = sp;
                bestCost = cost;
            }
        }
        if (bestQ)
        {
            Quest const* q = sObjectMgr->GetQuestTemplate(bestQ);
            std::string const title = q ? q->GetTitle() : std::to_string(bestQ);
            if (bestSpot.mapId == player->GetMapId() && sWorldIndex.GetSpawnRegion(bestSpot) == here &&
                Dist2d(player, bestSpot) <= DirectTurnInYards)
            {
                BotTask task;
                task.kind = TaskKind::TurnIn;
                task.questId = bestQ;
                task.hasSpot = true;
                task.spot = bestSpot;
                task.targetName = SpawnName(bestSpot);
                StartTask(player, rt, task);
                rt.why = Acore::StringFormat("{}: turning in \"{}\" at {}", plan->name, title, task.targetName);
                return;
            }
            if (travelTo(bestSpot, bestQ, Acore::StringFormat("travelling to turn in \"{}\"", title)))
                return;
            rt.dungeonQuestSkip[bestQ] = now + SkipMs;
        }
    }

    // (2) Work any incomplete open-world prequest of this dungeon/raid that is already in the quest log.
    {
        struct WorkChoice { uint32 qid; uint32 workZone; SpawnPoint spot; float cost; bool nearby; };
        std::vector<WorkChoice> openWork;
        for (uint32 qid : dqList)
        {
            if (isSkipped(qid) || sWorldIndex.IsDungeonInstanceQuest(qid) ||
                player->GetQuestStatus(qid) != QUEST_STATUS_INCOMPLETE)
                continue;
            Quest const* q = sObjectMgr->GetQuestTemplate(qid);
            if (!q || sQuestSupport.IsLeftAlone(player, qid) || rt.IsDangerous(qid, level))
                continue;
            auto blk = bot.questBlocks.find(qid);
            if (blk != bot.questBlocks.end() && blk->second.blocked)
                continue;

            // Locate an open-world spot for this prequest's objectives (or its zone hub / ender).
            std::vector<SpawnPoint> spots;
            for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            {
                int32 const req = q->RequiredNpcOrGo[i];
                if (!req || !q->RequiredNpcOrGoCount[i])
                    continue;
                auto const& s = req > 0 ? sWorldIndex.GetCreatureSpawns(uint32(req)) : sWorldIndex.GetGameObjectSpawns(uint32(-req));
                spots.insert(spots.end(), s.begin(), s.end());
            }
            for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT && spots.empty(); ++i)
            {
                uint32 const item = q->RequiredItemId[i];
                if (!item || !q->RequiredItemCount[i])
                    continue;
                auto s = sWorldIndex.GetItemSources(item);
                spots.insert(spots.end(), s.begin(), s.end());
                if (spots.empty())
                {
                    auto v = sWorldIndex.GetItemVendors(item);
                    spots.insert(spots.end(), v.begin(), v.end());
                }
            }
            uint32 workZone = sWorldIndex.GetQuestZone(qid);
            if (spots.empty() && workZone)
                if (ZoneHub const* hub = sWorldIndex.GetHub(workZone, team))
                {
                    SpawnPoint hp;
                    hp.mapId = hub->mapId;
                    hp.x = hub->x;
                    hp.y = hub->y;
                    hp.z = hub->z;
                    spots.push_back(hp);
                }
            if (spots.empty())
                spots = sWorldIndex.GetQuestEnders(qid);

            SpawnPoint bestSpot;
            float bestCost = 0.0f;
            if (!bestReachableSpot(spots, false, bestSpot, bestCost))
                continue;
            if (!workZone)
                workZone = sWorldIndex.GetSpawnZone(bestSpot);
            bool const nearby = (workZone && player->GetZoneId() == workZone) ||
                (bestSpot.mapId == player->GetMapId() && sWorldIndex.GetSpawnRegion(bestSpot) == here &&
                 Dist2d(player, bestSpot) <= DirectWorkYards);
            openWork.push_back({ qid, workZone ? workZone : player->GetZoneId(), bestSpot, bestCost, nearby });
        }
        std::sort(openWork.begin(), openWork.end(), [](WorkChoice const& a, WorkChoice const& b)
        {
            if (a.nearby != b.nearby)
                return a.nearby;
            return a.cost < b.cost;
        });
        for (WorkChoice const& wc : openWork)
        {
            if (wc.nearby)
            {
                rt.targetZone = wc.workZone;
                rt.activeQuest = wc.qid;
                rt.activeQuestNoSpawnSince = 0;
                if (PlanQuests(bot, player, rt, wc.workZone) &&
                    (rt.task.questId == wc.qid || rt.task.parentQuestId == wc.qid))
                    return;
                // PlanQuests didn't schedule this quest (e.g. needs partner, too high, guarded): skip for now.
                if (rt.task.kind != TaskKind::None)
                    ClearTask(rt, 0, "unrelated quest during dungeon prequest");
                rt.activeQuest = 0;
                rt.dungeonQuestSkip[wc.qid] = now + SkipMs;
                continue;
            }
            Quest const* q = sObjectMgr->GetQuestTemplate(wc.qid);
            std::string const title = q ? q->GetTitle() : std::to_string(wc.qid);
            if (travelTo(wc.spot, wc.qid, Acore::StringFormat("travelling to work on \"{}\"", title)))
                return;
            rt.dungeonQuestSkip[wc.qid] = now + SkipMs;
        }
    }

    // (3) Pick up available open-world prequests first, then available open-world-started dungeon/raid quests!
    uint32 const freeSlots = FreeQuestSlots(player);
    if (freeSlots >= 1)
    {
        uint32 bestQ = 0;
        uint8 bestTier = 255; // 0 = open-world prequest, 1 = in-instance dungeon/raid quest
        SpawnPoint bestSpot;
        float bestCost = 0.0f;

        for (uint32 qid : dqList)
        {
            if (isSkipped(qid) || player->GetQuestStatus(qid) != QUEST_STATUS_NONE || player->GetQuestRewardStatus(qid))
                continue;
            bool const instQ = sWorldIndex.IsDungeonInstanceQuest(qid);
            // Keep at least 1 free quest slot for chain follow-ups when picking up final in-instance quests.
            if (instQ && freeSlots < 2)
                continue;
            auto blk = bot.questBlocks.find(qid);
            if (blk != bot.questBlocks.end() && blk->second.blocked)
                continue;
            if (sQuestSupport.WasDropped(player->GetGUID(), qid) || sQuestSupport.IsLeftAlone(player, qid) ||
                rt.IsDangerous(qid, level))
                continue;
            Quest const* q = sObjectMgr->GetQuestTemplate(qid);
            if (!q || !player->CanTakeQuest(q, false) || !player->CanAddQuest(q, false))
                continue;
            if (QuestSupport::OwnsUniqueQuestReward(player, q))
                continue;
            if (QuestSupport::IsDirectTurnInQuest(q) && !QuestSupport::CanRewardQuestFull(player, q))
                continue;
            // Skip red quests far above the bot's level.
            if (q->GetQuestLevel() > 0 && player->GetQuestLevel(q) > int32(level) + 5)
                continue;

            SpawnPoint sp;
            float cost = 0.0f;
            if (!bestReachableSpot(sWorldIndex.GetQuestStarters(qid), true, sp, cost))
                continue;
            uint8 const tier = instQ ? 1 : 0;
            if (!bestQ || tier < bestTier || (tier == bestTier && cost < bestCost))
            {
                bestQ = qid;
                bestTier = tier;
                bestSpot = sp;
                bestCost = cost;
            }
        }

        if (bestQ)
        {
            Quest const* q = sObjectMgr->GetQuestTemplate(bestQ);
            std::string const title = q ? q->GetTitle() : std::to_string(bestQ);
            if (bestSpot.mapId == player->GetMapId() && sWorldIndex.GetSpawnRegion(bestSpot) == here &&
                Dist2d(player, bestSpot) <= DirectPickupYards)
            {
                BotTask task;
                task.kind = TaskKind::Pickup;
                task.directAccept = true;
                task.questId = bestQ;
                task.hasSpot = true;
                task.spot = bestSpot;
                task.targetName = SpawnName(bestSpot);
                StartTask(player, rt, task);
                rt.why = Acore::StringFormat("{}: picking up \"{}\" from {}", plan->name, title, task.targetName);
                return;
            }
            if (travelTo(bestSpot, bestQ, Acore::StringFormat("travelling to pick up \"{}\"", title)))
                return;
            rt.dungeonQuestSkip[bestQ] = now + SkipMs;
        }
    }

    // (4) Nothing left to turn in, work, or pick up for this dungeon/raid: advance queue or return to Autopilot.
    uint32 readyInLog = 0;
    for (uint32 qid : dqList)
        if (sWorldIndex.IsDungeonInstanceQuest(qid) && player->GetQuestStatus(qid) == QUEST_STATUS_INCOMPLETE)
            ++readyInLog;
    finishOrder(Acore::StringFormat("finished dungeon quests for {} ({} {} quest{} ready in quest log).",
        plan->name, readyInLog, plan->raid ? "raid" : "dungeon", readyInLog == 1 ? "" : "s"));
}
