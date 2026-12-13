/*
 * The order FARM and guild-wide farm orders in the order planner (docs/orders.md "Farm orders").
 * Part of OrderService; kept in a file of its own.
 *
 * Supports:
 *   - personal per-bot FARM orders (bot.order.type == OrderType::Farm);
 *   - guild-wide farm orders (Farming::GuildFarmOrder: auto-assigned free AUTO/IDLE bots or specific assigned bots,
 *     leaving bot.order untouched so bots automatically return to AUTO/IDLE once the target stock is reached);
 *   - open-world vendor purchases (travels to nearest reachable faction-friendly vendor and buys into guild storage);
 *   - open-world hunting (normal drops, skinning drops, and elite drops/skins — with automatic temporary farm squad
 *     coordination when 2+ bots hunt elites together).
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Creature.h"
#include "Farming.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildEvents.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "LootMgr.h"
#include "LootService.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Professions.h"
#include "Squads.h"
#include "StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldIndex.h"
#include <algorithm>
#include <cmath>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";

    constexpr float FarmTravelDistance = 300.0f;
    constexpr uint32 FarmRespawnMs = 3 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 FarmRetryMs = 5 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 FarmNoticeGapMs = 60 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 FarmWaitLookMs = 30 * IN_MILLISECONDS;
    constexpr uint32 FarmUnreachedMs = 20 * MINUTE * IN_MILLISECONDS;
    constexpr float CorpseLookYards = 45.0f;
    constexpr float CorpseReachYards = 3.0f;
    constexpr uint32 CorpseMaxMs = 12 * IN_MILLISECONDS;
    constexpr uint32 CorpseAssertMs = 2 * IN_MILLISECONDS;
    constexpr uint32 FarmStockLookMs = 5 * IN_MILLISECONDS;

    float Dist2d(Player const* player, SpawnPoint const& spot)
    {
        return player->GetExactDist2d(spot.x, spot.y);
    }

    std::string ItemName(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? proto->Name1 : Acore::StringFormat("item {}", item);
    }

    uint32 FarmStock(Player* player, uint32 item)
    {
        uint32 const owner = sStorageService.GetStorageOwnerOf(player);
        return (owner ? sStorageService.GetStoredOfEntry(owner, item) : 0) + player->GetItemCount(item);
    }

    std::string FarmProgress(Player* player, uint32 item, uint32 targetStock, BotRuntime const& rt, GuildFarmOrder const* guildOrder = nullptr)
    {
        if (guildOrder)
        {
            if (targetStock)
                return Acore::StringFormat("{} of {} for this order", guildOrder->progress, targetStock);
            return Acore::StringFormat("{} acquired for this order", guildOrder->progress);
        }
        if (targetStock)
            return Acore::StringFormat("{} of {} in the guild storage", FarmStock(player, item), targetStock);
        return Acore::StringFormat("{} looted so far", rt.farm.looted);
    }

    bool IsNothingToFarm(uint8 problem)
    {
        return problem != uint8(FarmProblem::None) && problem != uint8(FarmProblem::Waiting);
    }

    // Best Skinning skill across `player` and any assigned workers / squad partners.
    uint32 BestGroupSkinSkill(Player const* player, GuildFarmOrder const* guildOrder)
    {
        uint32 best = player ? uint32(player->GetSkillValue(SKILL_SKINNING)) : 0u;
        if (guildOrder)
        {
            for (ObjectGuid const& g : guildOrder->workers)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(g); member && member->IsInWorld())
                    best = std::max<uint32>(best, member->GetSkillValue(SKILL_SKINNING));
        }
        else if (player)
        {
            for (Player* partner : sSquadService.GetPartners(player, 60.0f))
                if (partner && partner->IsInWorld())
                    best = std::max<uint32>(best, partner->GetSkillValue(SKILL_SKINNING));
        }
        return best;
    }
}

bool OrderService::CheckFarmOrder(AdventureGuild const& guild, uint32 item, std::string& error) const
{
    return sFarming.CheckItem(item, guild.team, error);
}

std::vector<std::string> OrderService::DescribeFarm(Player* player, uint32 item) const
{
    static BotRuntime const noRuntime;
    auto itr = _runtime.find(player->GetGUID());
    return sFarming.Describe(player, itr != _runtime.end() ? itr->second : noRuntime, item);
}

void OrderService::OnFarmLoot(ObjectGuid bot, uint32 item, uint32 count)
{
    if (BotRuntime* rt = FindRuntime(bot))
    {
        rt->farm.looted += count;
        if (count)
            rt->farm.failures = 0;
    }
    sFarming.OnWorkerAcquired(bot, item, count);
}

void OrderService::ClearGuildFarmTask(ObjectGuid bot, uint32 orderId)
{
    if (BotRuntime* rt = FindRuntime(bot))
    {
        if (rt->task.kind != TaskKind::None && rt->task.farmGuildOrder == orderId)
            ClearTask(*rt, 0, "guild farm order ended");
        // Its state for that order goes with it: a later pick starts afresh (failures, emptied grounds).
        if (rt->farm.guildOrderId == orderId)
            rt->farm = BotRuntime::Farm();
    }
}

void OrderService::RunFarm(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt, GuildFarmOrder const* guildOrder)
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    uint32 const item = guildOrder ? guildOrder->item : bot.order.zoneId;
    uint32 const targetStock = guildOrder ? guildOrder->targetStock : bot.order.farmTarget;
    uint32 const guildOrderId = guildOrder ? guildOrder->id : 0u;
    std::string const prefix = guildOrder ? "Guild farm" : "Farming";

    rt.targetZone = 0; // the walks of this order end at hunting grounds or vendors, not in a zone
    if (rt.farm.item != item || rt.farm.guildOrderId != guildOrderId)
    {
        rt.farm = BotRuntime::Farm();
        rt.farm.item = item;
        rt.farm.guildOrderId = guildOrderId;
        // Switching onto a different farm order (even for the same item): drop any previous task cleanly.
        if (rt.task.kind != TaskKind::None && (rt.task.farmItem != item || rt.task.farmGuildOrder != guildOrderId))
            ClearTask(rt, 0, "switched to farm order");
    }

    // A worker whose farm tasks keep ending for what stood in their way, or with no way to the ground, gives a guild order
    // back and goes back to its own order (each such ground was set aside for 20 min by ClearTask).
    if (guildOrder && rt.farm.failures >= uint32(std::max(1, sBotSettings.GetForGuild(guild.ownerAccount, Setting::FarmGuildGiveBackFailures))))
    {
        uint32 const failures = rt.farm.failures;
        sFarming.GiveBack(guild, guildOrderId, bot.guid, Acore::StringFormat("{} of its farm tasks in a row ended for what stood in "
            "the way or with no way to the hunting ground", failures));
        return;
    }

    // Personal FARM order target stock completion (guild farm orders are completed centrally by Farming::UpdateGuildOrders).
    if (!guildOrder && targetStock && !player->IsInCombat() && now >= rt.farm.nextStockLook)
    {
        rt.farm.nextStockLook = now + FarmStockLookMs;
        uint32 const stock = FarmStock(player, item);
        if (stock >= targetStock)
        {
            std::string const itemName = ItemName(item);
            LOG_INFO(ActivityLog, "activity: {} has farmed {} up to the target stock ({} of {} in the guild storage, {} looted under "
                "this order)", bot.name, itemName, stock, targetStock, rt.farm.looted);
            if (AdvanceOrderQueue(guild, bot, "farm target reached"))
                return;
            RecordEvent(guild, "FARM", bot.guid, Acore::StringFormat("{} has farmed {} up to the target stock ({} of {} in the guild "
                "storage) and is back on the autopilot.", bot.name, itemName, stock, targetStock), player->GetLevel(),
                player->GetZoneId());
            bot.order.type = OrderType::Auto;
            bot.order.zoneId = 0;
            bot.order.farmTarget = 0;
            bot.order.timeoutMin = 0;
            sGuildAdventureMgr.SaveOrder(bot);
            OnOrderChanged(guild, bot);
            PushBot(guild, bot.guid, false);
            return;
        }
    }

    // A node of its profession plan beside the way is fetched, as under every order.
    if (GatherDetour(bot, player, rt))
        return;

    // Gathering nodes for this farm order (FA-3).
    if (rt.task.kind == TaskKind::Travel && rt.task.farmItem == item && rt.task.farmNode)
    {
        StepFarmNode(guild, bot, player, rt);
        return;
    }

    // Travelling to water or a school of fish for this farm order (FA-4).
    if (rt.task.kind == TaskKind::Travel && rt.task.farmItem == item && rt.task.fishTrip)
    {
        SpawnPoint const spot = rt.task.spot;
        float const arriveDist = rt.task.fishNear ? 120.0f : 35.0f;
        if (Dist2d(player, spot) <= arriveDist)
        {
            BotTask const travelled = rt.task;
            ClearTask(rt, 0, "at the fishing spot");
            rt.farm.nextLook = 0;
            BotTask fish;
            fish.kind = TaskKind::Fish;
            fish.hasSpot = true;
            fish.spot = spot;
            fish.targetName = travelled.targetName;
            fish.farmItem = item;
            fish.fishItem = item;
            fish.fishSchool = travelled.fishSchool;
            fish.farmGuildOrder = travelled.farmGuildOrder;
            StartTask(player, rt, fish);
            rt.why = Acore::StringFormat("{} {}: fishing at {} ({})", prefix, ItemName(item), fish.targetName,
                FarmProgress(player, item, targetStock, rt, guildOrder));
            return;
        }
        if (!StepTask(guild, bot, player, rt) && rt.task.kind == TaskKind::None)
        {
            rt.AddAvoidArea(spot.mapId, spot.x, spot.y, 255, FarmUnreachedMs, false);
            rt.farm.nextLook = 0;
        }
        return;
    }

    // Fishing for this farm order (FA-4).
    if (rt.task.kind == TaskKind::Fish && rt.task.farmItem == item)
    {
        if (!StepTask(guild, bot, player, rt))
            rt.farm.nextLook = 0;
        return;
    }

    // Traveling to a far hunting ground or vendor: switches to Grind / Vendor once near.
    if (rt.task.kind == TaskKind::Travel && rt.task.farmItem == item)
    {
        SpawnPoint const spot = rt.task.spot;
        if (Dist2d(player, spot) <= FarmTravelDistance)
        {
            BotTask const travelled = rt.task;
            ClearTask(rt, 0, travelled.farmVendor ? "near the vendor" : "near the hunting ground");
            rt.farm.nextLook = 0;
            // A bot that arrives at its hunting ground hunts there; it looks at the grounds again once this one is
            // emptied or refused. A fresh look on arrival ranked them anew, and a worker that had travelled 21 minutes
            // found the ground it had left first again (its set-aside had run out) and travelled back.
            float const radius = std::max(10.0f, sBotSettings.GetFloat(player, Setting::FarmGroundRadius));
            bool const emptied = std::any_of(rt.farm.emptied.begin(), rt.farm.emptied.end(), [&](BotRuntime::Farm::Emptied const& ground)
                {
                    return ground.mapId == spot.mapId && now < ground.until && std::hypot(ground.x - spot.x, ground.y - spot.y) <= radius;
                });
            if (!travelled.farmVendor && travelled.grindMax && !emptied && !rt.IsAvoided(spot) &&
                !rt.IsInAvoidedArea(spot.mapId, spot.x, spot.y, player->GetLevel()))
            {
                BotTask hunt;
                hunt.kind = TaskKind::Grind;
                hunt.hasSpot = true;
                hunt.spot = spot;
                hunt.targetName = travelled.targetName;
                hunt.farmItem = item;
                hunt.farmElite = travelled.farmElite;
                hunt.skinHunt = travelled.skinHunt;
                hunt.farmGuildOrder = travelled.farmGuildOrder;
                hunt.grindMin = travelled.grindMin;
                hunt.grindMax = travelled.grindMax;
                hunt.grindAround = travelled.grindAround;
                hunt.farmPatrol = travelled.farmPatrol;
                StartTask(player, rt, hunt);
                LOG_INFO(ActivityLog, "activity: {} (level {}) hunts {} at the hunting ground it travelled to, for {}{}", bot.name,
                    uint32(player->GetLevel()), hunt.targetName, ItemName(item),
                    hunt.farmGuildOrder ? Acore::StringFormat(" (guild farm order #{})", hunt.farmGuildOrder) : std::string());
                rt.why = Acore::StringFormat("{} {}: hunting {} ({})", prefix, ItemName(item), hunt.targetName,
                    FarmProgress(player, item, targetStock, rt, guildOrder));
            }
            return;
        }
        if (!StepTask(guild, bot, player, rt) && rt.task.kind == TaskKind::None)
            rt.AddAvoidArea(spot.mapId, spot.x, spot.y, 255, FarmUnreachedMs, false);
        return;
    }

    // Buying a vendor item for this farm order.
    if (rt.task.kind == TaskKind::Vendor && rt.task.farmVendor && rt.task.farmItem == item)
    {
        if (StepTask(guild, bot, player, rt))
        {
            rt.why = Acore::StringFormat("{} {}: buying from {} ({})", prefix, ItemName(item), rt.task.targetName,
                FarmProgress(player, item, targetStock, rt, guildOrder));
            return;
        }
        bool const reached = targetStock && (guildOrder ? guildOrder->progress >= targetStock : FarmStock(player, item) >= targetStock);
        if (reached)
            rt.farm.nextLook = now + FarmStockLookMs;
        return;
    }

    // Hunting at a ground (normal, skinning, or elite).
    if (rt.task.kind == TaskKind::Grind && rt.task.farmItem == item)
    {
        if (!player->IsInCombat() && StepFarmLoot(player, rt, item, rt.task.skinHunt))
            return;
        // Elite farm group: wait at the hunting ground until at least one farm-group partner is beside the leader
        // before pulling elite creatures.
        if (guildOrder && guildOrder->eliteGroup && rt.task.farmElite && !player->IsInCombat() &&
            sSquadService.CountTogether(player, 45.0f) < 2)
        {
            if (rt.task.nearSince)
            {
                BotDriver::Rest(player);
                PauseStuck(rt);
                rt.why = Acore::StringFormat("Farm group for {}: waiting for group members to arrive ({})", ItemName(item),
                    FarmProgress(player, item, targetStock, rt, guildOrder));
                return;
            }
        }
        SpawnPoint const spot = rt.task.spot;
        std::string const name = rt.task.targetName;
        if (StepTask(guild, bot, player, rt))
        {
            if (rt.task.nearSince)
                rt.why = Acore::StringFormat("{} {}: hunting {}{} in {} ({})", prefix, ItemName(item),
                    rt.task.farmElite ? "elite " : "", name, GetAreaName(player->GetZoneId()),
                    FarmProgress(player, item, targetStock, rt, guildOrder));
            return;
        }
        if (rt.task.kind == TaskKind::None && rt.IsAvoided(spot))
        {
            rt.farm.emptied.push_back({ spot.mapId, spot.x, spot.y, now + FarmRespawnMs });
            LOG_INFO(ActivityLog, "activity: {} has emptied the hunting ground at {} ({:.0f}, {:.0f}) for {}: it counts again in {} s",
                bot.name, name, spot.x, spot.y, ItemName(item), FarmRespawnMs / IN_MILLISECONDS);
        }
        rt.farm.nextLook = 0;
        return;
    }

    // Nothing to farm / waiting to retry vendor: hold/inn until nextLook (a guild order is given back instead: PlanFarm).
    if (IsNothingToFarm(rt.farm.problem) && now < rt.farm.nextLook &&
        (rt.task.kind == TaskKind::None || rt.task.kind == TaskKind::SafeSpot || rt.task.kind == TaskKind::Hold))
    {
        if (guildOrder)
        {
            sFarming.GiveBack(guild, guildOrderId, bot.guid, Acore::StringFormat("it has nothing to farm {} from", ItemName(item)));
            return;
        }
        std::string const why = rt.why;
        RunIdle(bot, player, rt);
        rt.why = why.rfind("Farm order", 0) == 0 || why.rfind("Guild farm", 0) == 0 ? why :
            Acore::StringFormat("{} for {}: waiting ({})", prefix, ItemName(item), rt.why);
        return;
    }

    if (rt.task.kind != TaskKind::None && StepTask(guild, bot, player, rt))
        return;
    if (now < rt.waitUntil)
        return;
    if (now < rt.farm.nextLook)
    {
        rt.why = Acore::StringFormat("{} {}: waiting before next attempt ({})", prefix, ItemName(item),
            FarmProgress(player, item, targetStock, rt, guildOrder));
        return;
    }
    if (PlanUpkeep(bot, player, rt))
        return;
    PlanFarm(guild, bot, player, rt, guildOrder);
    (void)guildOrderId;
}

bool OrderService::PlanFarm(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt, GuildFarmOrder const* guildOrder)
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    uint32 const item = guildOrder ? guildOrder->item : bot.order.zoneId;
    uint32 const targetStock = guildOrder ? guildOrder->targetStock : bot.order.farmTarget;
    uint32 const guildOrderId = guildOrder ? guildOrder->id : 0u;
    std::string const itemName = ItemName(item);
    uint8 const level = player->GetLevel();
    rt.farm.emptied.erase(std::remove_if(rt.farm.emptied.begin(), rt.farm.emptied.end(),
        [now](BotRuntime::Farm::Emptied const& ground) { return now >= ground.until; }), rt.farm.emptied.end());

    float const minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    FarmItem const inspect = sFarming.InspectItem(item, guild.team, minChance);
    FarmSource const orderSource = guildOrder ? Farming::EffectiveSource(*guildOrder, inspect) : FarmSource::Auto;
    bool const hasMobs = inspect.hasNormal || inspect.hasSkin || inspect.hasElite;
    bool const hasWorld = hasMobs || inspect.hasNode || inspect.hasFish;
    bool const allowVendor = guildOrder ? (orderSource == FarmSource::Vendor) : (!hasWorld && inspect.hasVendor);
    bool const allowWorld = guildOrder ? (orderSource != FarmSource::Vendor) : hasWorld;

    // 1. Vendor purchase path: runs only for vendor-mode orders (or personal FARM of a vendor-only item).
    if (allowVendor && inspect.hasVendor)
    {
        FarmVendor const vendor = sFarming.FindVendor(player, rt, item);
        if (vendor.found)
        {
            rt.farm.problem = uint8(FarmProblem::None);
            rt.farm.noticeProblem = 0;
            bool const travel = vendor.distance > FarmTravelDistance;
            BotTask task;
            task.kind = travel ? TaskKind::Travel : TaskKind::Vendor;
            task.hasSpot = true;
            task.spot = vendor.spot;
            task.targetName = vendor.name.empty() ? "vendor" : vendor.name;
            task.farmItem = item;
            task.farmVendor = true;
            task.farmGuildOrder = guildOrderId;
            StartTask(player, rt, task);
            std::string const zone = GetAreaName(sWorldIndex.GetSpawnZone(vendor.spot));
            LOG_INFO(ActivityLog, "activity: {} (level {}) buys {} from vendor {} in {} ({:.0f} yd away{})",
                bot.name, uint32(level), itemName, task.targetName, zone.empty() ? "the open world" : zone,
                vendor.distance, guildOrderId ? Acore::StringFormat(", guild farm order #{}", guildOrderId) : std::string());
            rt.why = Acore::StringFormat("{} {}: {} vendor {} in {}", guildOrder ? "Guild farm" : "Farming", itemName,
                travel ? "travelling to" : "walking to", task.targetName, zone.empty() ? "the open world" : zone);
            return true;
        }
        if (vendor.voyage)
        {
            Region const here = GetRegion(player);
            if (TravelLink const* link = CrossingTowards(player, rt, here, vendor.voyageRegion, vendor.voyageSpot.mapId,
                vendor.voyageSpot.x, vendor.voyageSpot.y, vendor.voyageSpot.z, 0, 0, true))
            {
                rt.farm.problem = uint8(FarmProblem::None);
                rt.farm.noticeProblem = 0;
                LOG_INFO(ActivityLog, "activity: {} (level {}) buys {}: travelling to {} for vendor {} ({} from {} to {})",
                    bot.name, uint32(level), itemName, vendor.elsewhere, vendor.name, link->name, link->fromName, link->toName);
                StartVoyage(player, rt, *link);
                rt.task.farmItem = item;
                rt.task.farmVendor = true;
                rt.task.farmGuildOrder = guildOrderId;
                rt.why = Acore::StringFormat("{} {}: travelling to {} for vendor ({})", guildOrder ? "Guild farm" : "Farming",
                    itemName, vendor.elsewhere, link->name);
                return true;
            }
        }
        // Vendor temporarily avoided (sold out / short gold) or unreachable: explicit vendor orders wait and retry
        // cleanly instead of falling back to mob grinding.
        if (!allowWorld)
        {
            if (guildOrder)
            {
                sFarming.GiveBack(guild, guildOrderId, bot.guid, vendor.reason.empty() ?
                    Acore::StringFormat("no vendor of {} it can get to", itemName) : vendor.reason);
                return false;
            }
            rt.farm.problem = uint8(FarmProblem::Refused);
            rt.farm.nextLook = now + FarmRetryMs;
            RunIdle(bot, player, rt);
            rt.why = Acore::StringFormat("{} {}: {}", guildOrder ? "Guild farm" : "Farm order", itemName, vendor.reason);
            return false;
        }
    }

    if (!allowWorld)
    {
        if (guildOrder)
        {
            sFarming.GiveBack(guild, guildOrderId, bot.guid, Acore::StringFormat("no open-world source of {}", itemName));
            return false;
        }
        rt.farm.problem = uint8(FarmProblem::NotGrindable);
        rt.farm.nextLook = now + FarmRetryMs;
        RunIdle(bot, player, rt);
        rt.why = Acore::StringFormat("{} {}: no open-world source available", guildOrder ? "Guild farm" : "Farm order", itemName);
        return false;
    }

    // 2. Open-world source selection (FA-2..FA-5): pick the highest-yield source THIS bot qualifies for (Nodes, Fish, Mobs).
    uint32 const groupSize = guildOrder && guildOrder->eliteGroup ? std::max<uint32>(2, uint32(guildOrder->workers.size())) :
        sSquadService.CountTogether(player, 60.0f);
    uint32 const groupSkinSkill = BestGroupSkinSkill(player, guildOrder);
    bool const openAny = orderSource == FarmSource::Auto || orderSource == FarmSource::World;
    bool const tryNodes = inspect.hasNode && (openAny || orderSource == FarmSource::Nodes);
    bool const tryFish = inspect.hasFish && (openAny || orderSource == FarmSource::Fish);
    bool const tryMobs = hasMobs && (openAny || orderSource == FarmSource::Mobs);

    FarmSource const primary = sFarming.BestSourceForBot(player, item, orderSource, groupSize, groupSkinSkill);
    std::vector<FarmSource> orderToTry;
    auto pushUnique = [&](FarmSource s)
    {
        if (s != FarmSource::Auto && std::find(orderToTry.begin(), orderToTry.end(), s) == orderToTry.end())
            orderToTry.push_back(s);
    };
    if (primary == FarmSource::Nodes && tryNodes)
        pushUnique(FarmSource::Nodes);
    else if (primary == FarmSource::Fish && tryFish)
        pushUnique(FarmSource::Fish);
    else if (primary == FarmSource::Mobs && tryMobs)
        pushUnique(FarmSource::Mobs);
    if (tryNodes)
        pushUnique(FarmSource::Nodes);
    if (tryFish)
        pushUnique(FarmSource::Fish);
    if (tryMobs)
        pushUnique(FarmSource::Mobs);

    std::string gatherReason;
    bool gatherWaiting = false;
    FarmSearch search;
    bool searchedMobs = false;

    for (FarmSource attempt : orderToTry)
    {
        if (attempt == FarmSource::Nodes)
        {
            std::string nodeReason;
            if (PlanFarmNode(guild, bot, player, rt, item, guildOrder, nodeReason))
            {
                rt.farm.problem = uint8(FarmProblem::None);
                rt.farm.noticeProblem = 0;
                return true;
            }
            if (gatherReason.empty())
                gatherReason = nodeReason;
            if (nodeReason.find("currently in reach") != std::string::npos)
                gatherWaiting = true;
            continue;
        }
        if (attempt == FarmSource::Fish)
        {
            std::string fishReason;
            if (PlanFarmFish(guild, bot, player, rt, item, guildOrder, fishReason))
            {
                rt.farm.problem = uint8(FarmProblem::None);
                rt.farm.noticeProblem = 0;
                return true;
            }
            if (gatherReason.empty())
                gatherReason = fishReason;
            if (fishReason.find("currently reachable") != std::string::npos)
                gatherWaiting = true;
            continue;
        }
        if (attempt == FarmSource::Mobs)
        {
            searchedMobs = true;
            bool const allowElite = true; // FindGrounds enforces solo margin (level >= elite + 10) vs group margin (level + 2)
            search = sFarming.FindGrounds(player, rt, item, 1, allowElite, true, groupSize, groupSkinSkill);
            rt.farm.problem = uint8(search.problem);

            if (search.problem == FarmProblem::None)
            {
                FarmGround const& ground = search.grounds.front();
                rt.farm.noticeProblem = 0;
                std::string const zone = GetAreaName(sWorldIndex.GetSpawnZone(ground.spot));
                BotTask task;
                task.hasSpot = true;
                task.spot = ground.spot;
                task.targetName = ground.name;
                task.farmItem = item;
                task.farmElite = ground.elite;
                task.skinHunt = ground.skin;
                task.farmGuildOrder = guildOrderId;
                // The hunt's levels and reach ride along on a journey: on arrival the bot hunts at this ground (RunFarm).
                task.grindMin = 1;
                task.grindMax = std::max<uint8>(search.levelLimit, 1);
                task.grindAround = sBotSettings.GetFloat(player, Setting::FarmGroundRadius);
                task.farmPatrol = ground.patrol;
                bool const travel = ground.distance > FarmTravelDistance;
                task.kind = travel ? TaskKind::Travel : TaskKind::Grind;
                StartTask(player, rt, task);
                LOG_INFO(ActivityLog, "activity: {} (level {}) farms {}{}{}: {} {} in {} ({} creatures of {} kind{}, level {}-{}, about {:.2f} per round; "
                    "{:.0f} yd away{}{})", bot.name, uint32(level), itemName, ground.elite ? " [elite]" : "", ground.skin ? " [skin]" : "",
                    travel ? "travels to the hunting ground at" : "hunts", ground.name, zone.empty() ? "the open world" : zone, ground.spawns,
                    ground.kinds, ground.kinds == 1 ? "" : "s", uint32(ground.minLevel), uint32(ground.maxLevel), ground.yield, ground.distance,
                    ground.patrol > 0.0f ? Acore::StringFormat("; they walk up to {:.0f} yd from their spawns on patrol", ground.patrol) : std::string(),
                    guildOrderId ? Acore::StringFormat("; guild farm order #{}, group {}", guildOrderId, groupSize) : std::string());
                rt.why = Acore::StringFormat("{} {}: {} {}{} in {} ({} creatures)", guildOrder ? "Guild farm" : "Farming", itemName,
                    travel ? "on the way to" : "going to hunt", ground.elite ? "elite " : "", ground.name,
                    zone.empty() ? "the open world" : zone, ground.spawns);
                return true;
            }

            if (search.problem == FarmProblem::Waiting)
            {
                BotTask hold;
                hold.kind = TaskKind::Hold;
                hold.targetName = "its hunting ground";
                hold.farmGuildOrder = guildOrderId;
                StartTask(player, rt, hold);
                rt.farm.nextLook = now + FarmWaitLookMs;
                rt.why = Acore::StringFormat("{} {}: waiting for the creatures to come back ({})", guildOrder ? "Guild farm" : "Farming",
                    itemName, FarmProgress(player, item, targetStock, rt, guildOrder));
                return true;
            }

            if (search.problem == FarmProblem::Elsewhere && search.voyage)
            {
                Region const here = GetRegion(player);
                if (TravelLink const* link = CrossingTowards(player, rt, here, search.voyageRegion, search.voyageSpot.mapId,
                    search.voyageSpot.x, search.voyageSpot.y, search.voyageSpot.z, 0, 0, true))
                {
                    rt.farm.noticeProblem = 0;
                    rt.farm.problem = uint8(FarmProblem::None);
                    LOG_INFO(ActivityLog, "activity: {} (level {}) farms {}: travelling from {} to {} ({} "
                        "creatures at {} there, {} leg{} by ship, zeppelin or portal): {} from {} to {}", bot.name, uint32(level), itemName,
                        ToString(here), search.elsewhere, search.voyageSpawns, search.voyageName, search.voyageLegs,
                        search.voyageLegs == 1 ? "" : "s", link->name, link->fromName, link->toName);
                    StartVoyage(player, rt, *link);
                    rt.task.farmItem = item;
                    rt.task.farmGuildOrder = guildOrderId;
                    rt.why = Acore::StringFormat("{} {}: travelling to {} ({})", guildOrder ? "Guild farm" : "Farming", itemName,
                        search.elsewhere, link->name);
                    return true;
                }
            }
        }
    }

    // All gathering nodes / fishing spots temporarily avoided or respawning: hold briefly instead of giving up right away.
    if (gatherWaiting && (!guildOrder || rt.farm.failures == 0))
    {
        rt.farm.problem = uint8(FarmProblem::Waiting);
        BotTask hold;
        hold.kind = TaskKind::Hold;
        hold.targetName = "nodes or water to come back";
        hold.farmGuildOrder = guildOrderId;
        StartTask(player, rt, hold);
        rt.farm.nextLook = now + FarmWaitLookMs;
        rt.why = Acore::StringFormat("{} {}: waiting for nodes or schools to respawn ({})", guildOrder ? "Guild farm" : "Farming",
            itemName, FarmProgress(player, item, targetStock, rt, guildOrder));
        return true;
    }

    FarmProblem const finalProblem = searchedMobs ? search.problem : FarmProblem::NotGrindable;
    rt.farm.problem = uint8(finalProblem);
    std::string const reason = !gatherReason.empty() && (!searchedMobs || search.problem == FarmProblem::NoCreatures)
        ? gatherReason
        : (searchedMobs && search.problem == FarmProblem::Elsewhere && search.voyage
            ? Acore::StringFormat("the creatures it could farm {} from live in {}, and no ship, zeppelin or portal for its side leads "
                "there from here", itemName, search.elsewhere)
            : (searchedMobs ? search.reason : gatherReason));
    if (rt.farm.noticeProblem != uint8(finalProblem) || rt.farm.noticeLevel != level ||
        getMSTimeDiff(rt.farm.noticeAt, now) >= FarmNoticeGapMs)
    {
        rt.farm.noticeProblem = uint8(finalProblem);
        rt.farm.noticeLevel = level;
        rt.farm.noticeAt = now;
        LOG_INFO(ActivityLog, "activity: {} (level {}) has nothing to farm {} from: {}", bot.name, uint32(level), itemName, reason);
        // A guild order says it in its own status note (Farming::GiveBack); an event for each bot that tried it would
        // fill the feed.
        if (!guildOrder)
            RecordEvent(guild, "FARM", bot.guid, Acore::StringFormat("{} cannot farm {}: {}.", bot.name, itemName, reason), level,
                player->GetZoneId());
    }
    if (guildOrder)
    {
        // A guild order does not keep the bot at an inn: it goes back to its own order, another bot may do it.
        sFarming.GiveBack(guild, guildOrderId, bot.guid, Acore::StringFormat("it has nothing to farm {} from: {}", itemName, reason));
        return false;
    }
    rt.farm.nextLook = now + FarmRetryMs;
    RunIdle(bot, player, rt);
    rt.why = Acore::StringFormat("Farm order for {}: nothing to farm: {}", itemName, reason);
    return false;
}

bool OrderService::StepFarmLoot(Player* player, BotRuntime& rt, uint32 farmItem, bool skinHunt)
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!player->GetFreeInventorySpace())
        return false;

    bool const canPlayerSkin = player->HasSkill(SKILL_SKINNING);
    std::list<Creature*> dead;
    player->GetDeadCreatureListInGrid(dead, CorpseLookYards);
    Group const* group = player->GetGroup();
    Creature* corpse = nullptr;
    bool corpseIsSkin = false;
    float best = 0.0f;
    for (Creature* creature : dead)
    {
        if (std::find(rt.farm.corpsesLeft.begin(), rt.farm.corpsesLeft.end(), creature->GetGUID()) != rt.farm.corpsesLeft.end())
            continue;
        bool const ours = creature->GetLootRecipient() == player || (group && creature->GetLootRecipientGroup() == group);
        bool const lootable = ours && creature->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) &&
            creature->loot.loot_type != LOOT_SKINNING && !creature->loot.isLooted();
        bool const skinnable = !lootable && canPlayerSkin && !creature->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) &&
            creature->HasUnitFlag(UNIT_FLAG_SKINNABLE) && Professions::CanSkin(player, creature->GetLevel()) &&
            (skinHunt || (farmItem && sFarming.SkinYieldOf(creature->GetEntry(), farmItem) > 0.0f));
        if (!lootable && !skinnable)
            continue;
        float const distance = player->GetDistance(creature);
        if (!corpse || distance < best)
        {
            corpse = creature;
            corpseIsSkin = skinnable;
            best = distance;
        }
    }
    if (!corpse)
    {
        rt.farm.corpse.Clear();
        if (dead.empty())
            rt.farm.corpsesLeft.clear();
        return false;
    }
    if (corpse->GetGUID() != rt.farm.corpse)
    {
        rt.farm.corpse = corpse->GetGUID();
        rt.farm.corpseSince = now;
        rt.farm.corpseAssert = 0;
    }
    if (getMSTimeDiff(rt.farm.corpseSince, now) > CorpseMaxMs)
    {
        rt.farm.corpsesLeft.push_back(corpse->GetGUID());
        rt.farm.corpse.Clear();
        return false;
    }
    if (corpseIsSkin && best <= CorpseReachYards + 2.0f)
    {
        if (LootService::TrySkinCorpse(player, corpse))
            rt.farm.corpse.Clear();
        return true;
    }
    if (best > CorpseReachYards && (!rt.farm.corpseAssert || getMSTimeDiff(rt.farm.corpseAssert, now) >= CorpseAssertMs))
    {
        BotDriver::GoTo(player, player->GetMapId(), corpse->GetPositionX(), corpse->GetPositionY(), corpse->GetPositionZ(), false);
        rt.farm.corpseAssert = now;
    }
    return true;
}
