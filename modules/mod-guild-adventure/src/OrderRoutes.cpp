/*
 * Walking for the order planner: OrderService::WalkTo (docs/orders.md "Routes"). Part of OrderService; kept in a file of
 * its own.
 *
 * A walk of a task (to a zone hub, an ender, a dock, an NPC) used to be one NewRpg "go camp" to the destination: the
 * navmesh search towards it, step by step, across whatever lies in between. A longer walk now follows a route of the
 * road map (RoadMap): the planner hands NewRpg a point of the route a short way ahead of the bot and moves it on as
 * the bot gets there, so every step is one the navmesh search covers and the way as a whole avoids what is far above
 * the bot's level.
 */

#include "OrderService.h"
#include "DungeonNav.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "CellImpl.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "FightEscape.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroundGuard.h"
#include "Group.h"
#include "ObjectMgr.h"
#include "PathProbe.h"
#include "PathGenerator.h"
#include "QuestDef.h"
#include "GuildAdventureSettings.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "Player.h"
#include "RiskModel.h"
#include "RoadMap.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Map.h"
#include "GameObject.h"
#include "ObjectAccessor.h"
#include "Transport.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 AssertGapMs = 5 * IN_MILLISECONDS;
    // A route is planned again at most this often (a destination that moves, a bot that strayed).
    constexpr uint32 RoutePlanGapMs = 15 * IN_MILLISECONDS;
    // The bot has passed a route point when it is this close to it.
    constexpr float PassDistance = 40.0f;
    constexpr float PassHeight = 25.0f;
    // NewRpg's target lies this many route points ahead of the last one passed (they are about five yards apart), and
    // is moved on when the bot has come this many points further.
    constexpr float AheadDistance = 80.0f;
    // The bot is on its route when the point it has reached is this close; farther away it walks to that point first.
    constexpr float OnRouteDistance = 60.0f;
    // A diving bot whose destination is farther away than this swims up before it sets out.
    constexpr float SurfaceFirstDistance = 60.0f;
    constexpr float RetargetDistance = 40.0f;
    // How far ahead of the last passed point the next one is looked for (a fight may carry the bot along the route).
    constexpr uint32 ScanPoints = 80;
    // Farther than this from its route (a death, a fight that led away): plan again from where the bot is.
    constexpr float StrayDistance = 250.0f;
    // A bot that has not moved this far this long after taking a route does not get going on it.
    constexpr uint32 RouteStartMs = 40 * IN_MILLISECONDS;
    constexpr float RouteStartDistance = 10.0f;
    // A walk that found no route and has not moved that far after this time has no way at all.
    constexpr uint32 StraightStartMs = 60 * IN_MILLISECONDS;
    // A route is not worth it when it is this much longer than the straight line.
    constexpr float MaxDetour = 12.0f;
    // Walks shorter than this are not looked at (the last steps to an NPC).
    constexpr float ShortProbeMin = 20.0f;
    // Walks shorter than ShortWalk go straight when the route would be ShortWalkDetour times as long and the
    // straight way passes StraightWayIsSafe + WalkReaches/ChainReaches.
    constexpr float ShortWalk = 1000.0f;
    constexpr float ShortWalkDetour = 1.5f;

    float Dist2d(float x1, float y1, float x2, float y2)
    {
        return std::sqrt((x1 - x2) * (x1 - x2) + (y1 - y2) * (y1 - y2));
    }

    float Dist2d(Player const* player, float x, float y)
    {
        float const dx = player->GetPositionX() - x;
        float const dy = player->GetPositionY() - y;
        return std::sqrt(dx * dx + dy * dy);
    }
}

namespace
{
    // The walks to the first and from the last node of a route: not where the path finder has nothing (no path, a
    // straight line, a path that ends where it starts).
    RoadMap::LegCheck LegCheckFor(Player* player)
    {
        return [player](RoutePoint const& from, RoutePoint const& to)
        {
            return WalkReaches(player, from.x, from.y, from.z, to.x, to.y, to.z);
        };
    }
}

float OrderService::WalkLength(Player* player, uint32 mapId, float x, float y, float z) const
{
    if (mapId != player->GetMapId())
        return -1.0f;
    float const direct = Dist2d(player, x, y);
    if (direct <= 15.0f)
        return direct;
    // A route of the road map for long walks (it knows the roads), else what the path finder walks.
    float walked = 0.0f;
    if (direct <= sBotSettings.GetFloat(player, Setting::RoadsMinDistance) &&
        WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &walked))
        return std::max(walked, direct);
    if (sBotSettings.IsOn(player, Setting::RoadsEnable))
    {
        RoadRoute const route = sRoadMap.FindRoute(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z,
            player->GetTeamId(), player->GetLevel(), LegCheckFor(player));
        // (A route whose end is a guess, no node near the place with a walk to it, counts only when the navmesh has a way
        // from its last point there: Grimwing on Acherus, 300 yd above Light's Hope, was 328 yd from the chapel's inn
        // by such a route, the straight line, and Bramhorn walked into the cliff below him for 15 minutes, L21.)
        if (route.found && (!route.endGuessed || sRoadMap.GuessedEndReaches(route, x, y, z)))
            return std::max(route.length, direct);
    }
    if (direct > sBotSettings.GetFloat(player, Setting::RoadsMinDistance) &&
        WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &walked))
        return std::max(walked, direct);
    return -1.0f;
}

namespace
{
    struct PathBridge
    {
        uint32 id = 0;
        uint32 mapId = 0;
        RoutePoint a, b;
        std::string comment;
    };
    struct BridgeStepState
    {
        uint32 mapId = 0;
        RoutePoint beyond;
        uint32 untilMs = 0;
    };
    std::vector<PathBridge> sPathBridges;
    std::unordered_map<ObjectGuid, BridgeStepState> sBridgeCrossing;
    std::unordered_map<ObjectGuid, uint32> sBridgeProbeAt;
    constexpr float BridgeMaxYards = 15.0f; // the two points of a crossing this far apart at most

    // Straight non-navmesh movement over a verified seam/drop/ledge: AzerothCore's PointMovementGenerator::DoInitialize
    // passes generatePath=true to MoveSplineInit::MoveTo even when MovePoint(..., generatePath=false) is called, which
    // truncates the spline at the near navmesh edge whenever PathGenerator returns PATHFIND_INCOMPLETE (NAV-4: Stormwind
    // Park eastern archway stopping at -8735.7, 944.8). A 3-point MoveSplinePath invokes MovebyPath directly.
    void MoveStraightTo(Player* player, float x, float y, float z)
    {
        float const sx = player->GetPositionX();
        float const sy = player->GetPositionY();
        float const sz = player->GetPositionZ();
        Movement::PointsArray straight;
        straight.reserve(3);
        straight.emplace_back(sx, sy, sz);
        straight.emplace_back(0.5f * (sx + x), 0.5f * (sy + y), 0.5f * (sz + z));
        straight.emplace_back(x, y, z);
        player->StopMoving();
        player->GetMotionMaster()->Clear();
        player->GetMotionMaster()->MoveSplinePath(&straight, FORCED_MOVEMENT_RUN);
    }

    struct DryWayCacheEntry
    {
        uint32 mapId = 0;
        float destX = 0.0f, destY = 0.0f, destZ = 0.0f;
        uint32 atMs = 0;
        Movement::PointsArray pts;
        float len = 0.0f;
    };
    std::unordered_map<ObjectGuid, DryWayCacheEntry> sDryWayCache;

    struct RouteLoopWatch
    {
        uint32 taskStartedAt = 0;
        std::string lastVia;
        uint8 sameViaCount = 0;
        float bestDirectOnVia = 0.0f;
        uint32 anchorAt = 0;
        float anchorDist = 0.0f;
        float lastX = 0.0f, lastY = 0.0f;
        float walkedYards = 0.0f;
    };
    std::unordered_map<ObjectGuid, RouteLoopWatch> sRouteLoopWatch;
}

void OrderService::LoadPathBridges()
{
    sPathBridges.clear();
    sBridgeCrossing.clear();
    sBridgeProbeAt.clear();
    uint32 refused = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT id, map, x1, y1, z1, x2, y2, z2, comment FROM ga_path_bridge ORDER BY id"))
        do
        {
            Field* fields = result->Fetch();
            PathBridge bridge;
            bridge.id = fields[0].Get<uint32>();
            bridge.mapId = fields[1].Get<uint16>();
            bridge.a = { fields[2].Get<float>(), fields[3].Get<float>(), fields[4].Get<float>() };
            bridge.b = { fields[5].Get<float>(), fields[6].Get<float>(), fields[7].Get<float>() };
            bridge.comment = fields[8].Get<std::string>();
            float const length = std::sqrt((bridge.a.x - bridge.b.x) * (bridge.a.x - bridge.b.x) +
                (bridge.a.y - bridge.b.y) * (bridge.a.y - bridge.b.y) + (bridge.a.z - bridge.b.z) * (bridge.a.z - bridge.b.z));
            if (length > BridgeMaxYards)
            {
                LOG_ERROR("module", "mod-guild-adventure: ga_path_bridge {} ({}): its points are {:.0f} yd apart ({} at most), skipped",
                    bridge.id, bridge.comment, length, uint32(BridgeMaxYards));
                ++refused;
                continue;
            }
            sPathBridges.push_back(std::move(bridge));
        } while (result->NextRow());
    LOG_INFO("module", "mod-guild-adventure: {} crossings of gaps in the path finder's ground (ga_path_bridge){}", sPathBridges.size(),
        refused ? Acore::StringFormat(", {} refused", refused) : std::string());
}

// The keep of Stormwind: the ground of the library wing and the ground of the hall before it are two pieces for the
// path finder. They lie 2.5 yd apart where the corridor to the library leaves the entrance ramp, at (-8471.8, 413.0,
// 111.6) and (-8469.3, 413.0, 112.0); a guard's patrol walks across. A level-28 hunter sailed from Auberdine for its
// hand-in at the historian in the library, stood at the hall's nearest point to him, a wall and 68 yd away ("the way
// leaves the ground"), gave up, sailed back, and set out again, three times in an evening.
// (A search for such gaps by the path finder alone was tried: the two grounds are nearest to each other through a
// wall, and nothing tells the doorway from the wall but a look at the place. So the crossings are hand-listed.)
bool OrderService::IsBesideGap(Player const* player, float yards)
{
    return std::any_of(sPathBridges.begin(), sPathBridges.end(), [player, yards](PathBridge const& gap)
        { return gap.mapId == player->GetMapId() && std::min(player->GetExactDist2d(gap.a.x, gap.a.y),
            player->GetExactDist2d(gap.b.x, gap.b.y)) <= yards; });
}

bool OrderService::BridgeGap(Player* player, BotTask& task, float x, float y, float z)
{
    constexpr float BridgeReach = 400.0f;    // nearer side of the crossing must lie within this distance
    constexpr float BridgeBotReach = 650.0f; // farther side (e.g. Stormwind Flight Master -> Park archway)
    constexpr float BridgeEdge = 2.5f;       // the bot stands at its first point
    constexpr uint8 BridgesMax = 3;          // per task
    if (sPathBridges.empty() || task.bridges >= BridgesMax)
        return false;
    auto whole = [](PathGenerator const& path, float tx, float ty, float tz) -> bool
    {
        if ((path.GetPathType() & (PATHFIND_INCOMPLETE | PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) ||
            path.GetPath().size() < 2)
            return false;
        G3D::Vector3 const& end = path.GetPath().back();
        return std::hypot(end.x - tx, end.y - ty) <= 6.0f && std::fabs(end.z - tz) <= 3.5f;
    };
    auto canReach = [&](float fx, float fy, float fz, float tx, float ty, float tz, float maxNavLen, float& outDist) -> bool
    {
        // Keep the Euclidean shortcut tight (0.75 yd) so standing 1.5-2.0 yd from the outdoor endpoint of a narrow
        // doorway seam (e.g. Everlook Goblin Inn) never falsely claims the far side of the seam is walkable.
        if (std::hypot(tx - fx, ty - fy) <= 0.75f && std::fabs(tz - fz) <= 2.0f)
        {
            outDist = 0.0f;
            return true;
        }
        PathGenerator path(player);
        ApplyDryBias(player, path);
        path.CalculatePath(fx, fy, fz, tx, ty, tz, false);
        if (whole(path, tx, ty, tz))
        {
            outDist = path.getPathLength();
            return true;
        }
        // Dense city navmeshes (Stormwind Canals / Cathedral Square) can exceed PathGenerator's 74-polygon budget over
        // 200-600 yd even on a continuous flat street; verify with a drop-free full-navmesh query on open-world maps (F-78).
        if (!player->GetMap()->Instanceable())
        {
            std::vector<NavPoint> corners;
            float navLen = 0.0f;
            if (sDungeonNav.FindWay(player->GetMapId(), fx, fy, fz, tx, ty, tz, &corners, &navLen, player->GetMap()) &&
                !corners.empty() && navLen <= maxNavLen &&
                std::none_of(corners.begin(), corners.end(), [](NavPoint const& c) { return c.drop || c.swim; }))
            {
                outDist = navLen;
                return true;
            }
        }
        return false;
    };

    // Per-bot cooldown after crossing a ga_path_bridge so a nearby shop/porch bridge cannot hijack or ping-pong a bot (NAV-8).
    struct BridgeCooldownEntry
    {
        std::size_t index = 0;
        bool forward = true;
        uint32 until = 0;
        uint32 reverseUntil = 0;
    };
    static std::unordered_map<ObjectGuid, BridgeCooldownEntry> sBridgeCooldown;

    uint32 const nowMs = std::max<uint32>(getMSTime(), 1);
    if (!task.bridgeFound)
    {
        if (task.bridgeSearched)
            return false;
        bool anyInRange = false;
        bool picked = false;
        float bestTotal = 1.0e9f;
        std::size_t bestIndex = 0;
        bool bestForward = true;
        RoutePoint bestEdge{}, bestBeyond{};
        std::string bestComment;
        float const px = player->GetPositionX(), py = player->GetPositionY(), pz = player->GetPositionZ();
        // Check once whether a drop-free direct navmesh path already connects player -> target (NAV-8).
        // When already connected, only accept a bridge that genuinely shortens the walk by >= 15 yd,
        // preventing disconnected shop porches (e.g. Trias' Cheese in Stormwind) from hijacking street travel
        // and avoiding redundant FindWay calls per tick.
        float directDist = 0.0f;
        bool directChecked = false;
        bool directOk = false;
        auto const cdItr = sBridgeCooldown.find(player->GetGUID());
        for (std::size_t idx = 0; idx < sPathBridges.size(); ++idx)
        {
            PathBridge const& bridge = sPathBridges[idx];
            if (bridge.mapId != player->GetMapId())
                continue;
            float const dPlayer = player->GetExactDist2d(bridge.a.x, bridge.a.y);
            float const dDest = std::hypot(bridge.a.x - x, bridge.a.y - y);
            // Exiting a bridged building/interior (e.g. Everlook/Gadgetzan/Mudsprocket Goblin Inn) toward a distant
            // destination (> BridgeBotReach): allow checking the seam against the nearest outdoor road node.
            bool const longExit = dPlayer <= 35.0f && dDest > BridgeBotReach;
            if (!longExit && (std::min(dPlayer, dDest) > BridgeReach || std::max(dPlayer, dDest) > BridgeBotReach))
                continue;
            anyInRange = true;
            if (!longExit && !directChecked)
            {
                directChecked = true;
                directOk = canReach(px, py, pz, x, y, z, 950.0f, directDist);
            }
            for (bool forward : { true, false })
            {
                if (cdItr != sBridgeCooldown.end() && cdItr->second.index == idx)
                {
                    if (cdItr->second.forward == forward && int32(cdItr->second.until - nowMs) > 0)
                        continue;
                    if (cdItr->second.forward != forward && int32(cdItr->second.reverseUntil - nowMs) > 0)
                        continue;
                }
                RoutePoint const& edge = forward ? bridge.a : bridge.b;
                RoutePoint const& beyond = forward ? bridge.b : bridge.a;
                if (longExit)
                {
                    float distToEdge = 0.0f;
                    float distBeyond = 0.0f;
                    float tmpDist = 0.0f;
                    if (!canReach(px, py, pz, edge.x, edge.y, edge.z, 60.0f, distToEdge))
                        continue;
                    // Must actually be separated by a navmesh seam from `beyond`, and `beyond` must reach a road
                    // node that `player` cannot reach directly.
                    if (canReach(px, py, pz, beyond.x, beyond.y, beyond.z, 60.0f, tmpDist))
                        continue;
                    RoutePoint roadSpot;
                    std::string roadName;
                    if (!sRoadMap.FindNearestNode(player->GetMapId(), beyond.x, beyond.y, 0.0f, 500.0f, roadSpot, roadName))
                        continue;
                    if (!canReach(beyond.x, beyond.y, beyond.z, roadSpot.x, roadSpot.y, roadSpot.z, 950.0f, distBeyond))
                        continue;
                    if (canReach(px, py, pz, roadSpot.x, roadSpot.y, roadSpot.z, 950.0f, tmpDist))
                        continue;
                    float const total = distToEdge + distBeyond;
                    if (!picked || total < bestTotal)
                    {
                        picked = true;
                        bestTotal = total;
                        bestIndex = idx;
                        bestForward = forward;
                        bestEdge = edge;
                        bestBeyond = beyond;
                        bestComment = bridge.comment;
                    }
                    continue;
                }
                if (directOk)
                {
                    float const lowerBound = std::hypot(px - edge.x, py - edge.y) + std::hypot(beyond.x - x, beyond.y - y);
                    if (lowerBound + 15.0f >= directDist)
                        continue;
                }
                float distToEdge = 0.0f;
                float distBeyond = 0.0f;
                // The bot's ground reaches the one point ...
                if (!canReach(px, py, pz, edge.x, edge.y, edge.z, 950.0f, distToEdge))
                    continue;
                // ... and the target is reached from the other.
                if (!canReach(beyond.x, beyond.y, beyond.z, x, y, z, 950.0f, distBeyond))
                    continue;
                float const total = distToEdge + distBeyond;
                if (directOk && total + 15.0f >= directDist)
                    continue;
                if (!picked || total < bestTotal)
                {
                    picked = true;
                    bestTotal = total;
                    bestIndex = idx;
                    bestForward = forward;
                    bestEdge = edge;
                    bestBeyond = beyond;
                    bestComment = bridge.comment;
                }
            }
        }
        if (anyInRange)
            task.bridgeSearched = true;
        if (!picked)
            return false;
        task.bridgeFound = true;
        task.bridgeEdge = bestEdge;
        task.bridgeBeyond = bestBeyond;
        sBridgeCooldown[player->GetGUID()] = BridgeCooldownEntry{ bestIndex, bestForward, nowMs + 30 * IN_MILLISECONDS,
            nowMs + 10 * IN_MILLISECONDS };
        // Clear any stale detour route (e.g. Stormwind City innkeeper) so the bot walks straight to the archway.
        task.route = RoadRoute();
        task.routePlanned = true;
        LOG_INFO(ActivityLog, "activity: {} takes the crossing \"{}\" on its way to ({:.0f}, {:.0f}, {:.0f}): the path finder's "
            "ground ends at ({:.1f}, {:.1f}, {:.1f}) and goes on at ({:.1f}, {:.1f}, {:.1f}); it walks there ({:.0f} yd) and steps "
            "across", player->GetName(), bestComment, x, y, z, bestEdge.x, bestEdge.y, bestEdge.z, bestBeyond.x, bestBeyond.y,
            bestBeyond.z, player->GetExactDist(bestEdge.x, bestEdge.y, bestEdge.z));
    }

    uint32 const now = std::max<uint32>(getMSTime(), 1);
    RoutePoint const& edge = task.bridgeEdge;
    RoutePoint const& beyond = task.bridgeBeyond;
    if (BotDriver::GetRpgState(player) != RpgState::Rest)
        BotDriver::Rest(player);
    if (player->GetExactDist(edge.x, edge.y, edge.z) > BridgeEdge)
    {
        // To its first point (avoid restarting an active MovePoint spline every tick while walking smoothly up to it).
        // When the crossing lies > 74 polygons away on a dense city navmesh, step 45 yd along sDungeonNav.PointAlong.
        bool const needStep = player->movespline->Finalized() ||
            player->GetExactDist(task.ownStepX, task.ownStepY, task.ownStepZ) <= 12.0f ||
            !task.ownStepAt || getMSTimeDiff(task.ownStepAt, now) >= 4 * IN_MILLISECONDS;
        if (needStep)
        {
            float sx = edge.x, sy = edge.y, sz = edge.z;
            PathGenerator toEdge(player);
            ApplyDryBias(player, toEdge);
            toEdge.CalculatePath(edge.x, edge.y, edge.z, false);
            if (!whole(toEdge, edge.x, edge.y, edge.z) && !player->GetMap()->Instanceable())
            {
                for (float const stepAhead : { 45.0f, 20.0f })
                {
                    NavPoint step;
                    float len = 0.0f;
                    if (!sDungeonNav.PointAlong(player->GetMapId(), player->GetPositionX(), player->GetPositionY(),
                            player->GetPositionZ(), edge.x, edge.y, edge.z, stepAhead, step, &len, nullptr, player->GetMap()) ||
                        step.drop || step.swim || player->GetExactDist(step.x, step.y, step.z) < 3.0f)
                        continue;
                    PathGenerator toStep(player);
                    ApplyDryBias(player, toStep);
                    toStep.CalculatePath(step.x, step.y, step.z, false);
                    if (whole(toStep, step.x, step.y, step.z))
                    {
                        sx = step.x;
                        sy = step.y;
                        sz = step.z;
                        break;
                    }
                }
            }
            ++task.ownMade;
            task.ownStepAt = now;
            task.ownStepX = sx;
            task.ownStepY = sy;
            task.ownStepZ = sz;
            player->GetMotionMaster()->MovePoint(0, sx, sy, sz);
        }
        return true;
    }
    ++task.ownMade;
    task.ownStepAt = now;
    ++task.bridges;
    task.bridgeFound = false;
    task.bridgeSearched = false;
    task.routePlanned = false;
    task.nextRoutePlan = 0;
    task.shortProbed = false;
    LOG_INFO(ActivityLog, "activity: {} steps across the gap in the path finder's ground, from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, "
        "{:.1f})", player->GetName(), edge.x, edge.y, edge.z, beyond.x, beyond.y, beyond.z);
    // (The straight step is the planner's own: the ground guard would ask the path finder, which has no path here.)
    sGroundGuard.AllowFor(player->GetGUID(), 4 * IN_MILLISECONDS);
    sBridgeCrossing[player->GetGUID()] = BridgeStepState{ player->GetMapId(), beyond, now + 4 * IN_MILLISECONDS };
    task.ownStepX = beyond.x;
    task.ownStepY = beyond.y;
    task.ownStepZ = beyond.z;
    MoveStraightTo(player, beyond.x, beyond.y, beyond.z);
    return true;
}

// The steps at Naxxramas' entrance: the navmesh of the platform and of the stairs lie two yards apart. A tank's walk and
// whoever follows at its heels run over it; four of forty that stopped at the edge were refused every further step and
// were put beside the tank a minute later (2026-12-27).
bool OrderService::BridgeDungeonGap(Player* member, Player const* leader)
{
    constexpr float EdgeYards = 8.0f;   // this near to an end of the crossing it is the member's way on
    constexpr float AtEdgeYards = 1.5f;
    if (sPathBridges.empty() || member->IsFalling() || member->GetTransport() || member->IsCharmed() ||
        member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsNonMeleeSpellCast(false))
        return false;
    auto leads = [&](float x, float y, float z)
    {
        return sDungeonNav.FindWay(member->GetMapId(), x, y, z, leader->GetPositionX(), leader->GetPositionY(),
            leader->GetPositionZ(), nullptr, nullptr, member->GetMap());
    };
    // (The path finder's own word, as the ground guard asks it: the dungeon's navmesh snaps from the platform onto the stairs
    // and called that a way, and four members stood there for their minute again, 2026-12-27.)
    auto walks = [&](RoutePoint const& to)
    {
        PathReport const check = ProbePath(member, member->GetPositionX(), member->GetPositionY(), member->GetPositionZ(), to.x, to.y, to.z);
        return check.valid && check.type == PATHFIND_NORMAL && !check.straightLine && !check.LeavesTheGround() &&
            std::hypot(check.endX - to.x, check.endY - to.y) < 1.0f;
    };
    uint32 const now = getMSTime();
    if (auto const step = sBridgeCrossing.find(member->GetGUID()); step != sBridgeCrossing.end() &&
        step->second.mapId == member->GetMapId() && int32(step->second.untilMs - now) > 0 && member->isMoving())
        return true;
    for (PathBridge const& bridge : sPathBridges)
    {
        if (bridge.mapId != member->GetMapId())
            continue;
        for (bool const forward : { true, false })
        {
            RoutePoint const& edge = forward ? bridge.a : bridge.b;
            RoutePoint const& beyond = forward ? bridge.b : bridge.a;
            float const off = member->GetExactDist(edge.x, edge.y, edge.z);
            if (off > EdgeYards || member->GetExactDist(beyond.x, beyond.y, beyond.z) < off || walks(beyond) ||
                !leads(beyond.x, beyond.y, beyond.z))
                continue;
            BotDriver::PauseAI(member, 1500);
            sGroundGuard.AllowFor(member->GetGUID(), 2 * IN_MILLISECONDS);
            RoutePoint const& next = off > AtEdgeYards ? edge : beyond;
            if (off <= AtEdgeYards)
            {
                sBridgeCrossing[member->GetGUID()] = BridgeStepState{ member->GetMapId(), beyond, now + 2 * IN_MILLISECONDS };
                LOG_INFO(ActivityLog, "activity: {} steps across the gap in the path finder's ground after {} ({})", member->GetName(),
                    leader->GetName(), bridge.comment);
            }
            MoveStraightTo(member, next.x, next.y, next.z);
            return true;
        }
    }
    return false;
}

bool OrderService::ChainReaches(Player* player, float x, float y, float z, float& length) const
{
    constexpr float HopYards = 180.0f;     // one hop of the path finder
    constexpr float HopMissYards = 35.0f;  // a hop that ends this near to its point is one (a tree, a rock stands there)
    constexpr int HopsMax = 10;
    Map* map = player->GetMap();
    float cx = player->GetPositionX(), cy = player->GetPositionY(), cz = player->GetPositionZ();
    length = 0.0f;
    for (int hop = 0; hop < HopsMax; ++hop)
    {
        float const left = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
        bool const last = left <= HopYards * 1.3f;
        float nx = x, ny = y, nz = z;
        if (!last)
        {
            nx = cx + (x - cx) * HopYards / left;
            ny = cy + (y - cy) * HopYards / left;
            nz = map->GetHeight(player->GetPhaseMask(), nx, ny, cz + 80.0f, true, 300.0f);
            if (nz <= INVALID_HEIGHT)
                return false;
        }
        PathGenerator path(player);
        ApplyDryBias(player, path);
        path.CalculatePath(cx, cy, cz, nx, ny, nz, false);
        Movement::PointsArray const& points = path.GetPath();
        if ((path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH)) || points.size() < 2)
            return false;
        G3D::Vector3 const& end = points.back();
        float const miss = std::sqrt((end.x - nx) * (end.x - nx) + (end.y - ny) * (end.y - ny));
        if (miss > (last ? 12.0f : HopMissYards) || (last && std::fabs(end.z - nz) > 10.0f))
            return false;
        // (A hop that got no nearer leads nowhere.)
        if (!last && std::sqrt((x - end.x) * (x - end.x) + (y - end.y) * (y - end.y)) > left - HopYards * 0.5f)
            return false;
        for (std::size_t i = 1; i < points.size(); ++i)
            length += (points[i] - points[i - 1]).length();
        if (last)
            return true;
        cx = end.x;
        cy = end.y;
        cz = end.z;
    }
    return false;
}

namespace
{
    constexpr float SwimPi = 3.14159265f;
    constexpr float SwimCellYards = 6.0f;
    constexpr float SwimMinDepth = 2.0f;

    // The water's surface at a point where it is deep enough to swim in (not lava, not slime, and not fatigue
    // open sea unless allowDarkWater is requested for escaping dark water; F-107); INVALID_HEIGHT else.
    float SwimSurface(Player const* player, float x, float y, bool allowDarkWater = false)
    {
        Map* map = player->GetMap();
        float const level = map->GetWaterLevel(x, y);
        if (level <= INVALID_HEIGHT)
            return INVALID_HEIGHT;
        LiquidData const liquid = map->GetLiquidData(player->GetPhaseMask(), x, y, level - 1.0f, player->GetCollisionHeight(), {});
        uint32 const badFlags = MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME |
            (allowDarkWater ? 0u : uint32(MAP_LIQUID_TYPE_DARK_WATER));
        if (liquid.Status == LIQUID_MAP_NO_WATER || (liquid.Flags & badFlags))
            return INVALID_HEIGHT;
        float const ground = map->GetHeight(player->GetPhaseMask(), x, y, level + 2.0f, true, 60.0f);
        if (ground > INVALID_HEIGHT && level - ground < SwimMinDepth)
            return INVALID_HEIGHT;
        return level;
    }

    // A straight swim between two points in the water: water all the way, nothing solid in between.
    bool SwimsStraight(Player const* player, float ax, float ay, float bx, float by)
    {
        float const length = std::hypot(bx - ax, by - ay);
        int const steps = std::max(1, int(length / 3.0f));
        float lastLevel = INVALID_HEIGHT;
        for (int i = 0; i <= steps; ++i)
        {
            float const t = float(i) / float(steps);
            float const level = SwimSurface(player, ax + (bx - ax) * t, ay + (by - ay) * t);
            if (level <= INVALID_HEIGHT)
                return false;
            lastLevel = level;
        }
        float const az = SwimSurface(player, ax, ay) - 1.0f;
        float const bz = lastLevel - 1.0f;
        return player->GetMap()->isInLineOfSight(ax, ay, az + 0.5f, bx, by, bz + 0.5f, player->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
            VMAP::ModelIgnoreFlags::Nothing);
    }

    // Explicit 3+ point surface/ramp spline for water legs, pier jumps, and dry-shore exits: EscortMovementGenerator
    // uses MovebyPath directly for size >= 3 without calling PathGenerator (unlike MovePoint(..., false) which still
    // calls init.MoveTo(..., true) in PointMovementGenerator and snaps deep-water starts down to the lakebed).
    Movement::PointsArray BuildSurfaceSwimSpline(Player const* player, float toX, float toY, float toZ, bool toDryShore, bool jumpIn = false)
    {
        Map* map = player->GetMap();
        uint32 const phaseMask = player->GetPhaseMask();
        float const sx = player->GetPositionX(), sy = player->GetPositionY(), sz = player->GetPositionZ();
        float const dist2d = std::hypot(toX - sx, toY - sy);
        float const endSurf = SwimSurface(player, toX, toY);

        // Edge-clearing arc off a pier/dock/low ledge into deep water: step out past the deck before descending so
        // the bot never clips diagonally down through wooden pier planks.
        if (!toDryShore && endSurf > INVALID_HEIGHT && sz > endSurf + 1.5f && (jumpIn || dist2d <= 20.0f))
        {
            Movement::PointsArray arc;
            arc.reserve(4);
            arc.emplace_back(sx, sy, sz);
            arc.emplace_back(sx + (toX - sx) * 0.65f, sy + (toY - sy) * 0.65f, sz + 0.4f);
            arc.emplace_back(toX, toY, endSurf + 0.5f);
            arc.emplace_back(toX, toY, toZ);
            return arc;
        }

        int const steps = std::max(2, int(std::ceil(dist2d / 12.0f)));
        bool const divingLeg = !toDryShore && endSurf > INVALID_HEIGHT && toZ < endSurf - 3.0f;

        Movement::PointsArray way;
        way.reserve(std::size_t(steps) + 1);
        way.emplace_back(sx, sy, sz);
        for (int i = 1; i < steps; ++i)
        {
            float const t = float(i) / float(steps);
            float const ix = sx + (toX - sx) * t;
            float const iy = sy + (toY - sy) * t;
            float const surf = SwimSurface(player, ix, iy);
            float iz = sz + (toZ - sz) * t;
            if (toDryShore)
            {
                if (surf > INVALID_HEIGHT)
                    iz = surf - 0.85f;
                else
                {
                    float const ground = map->GetHeight(phaseMask, ix, iy, std::max(sz, toZ) + 4.0f, true, 12.0f);
                    if (ground > INVALID_HEIGHT)
                        iz = ground;
                }
            }
            else if (!divingLeg && surf > INVALID_HEIGHT)
            {
                iz = surf - 0.85f;
            }
            else
            {
                float const terrain = map->GetGridHeight(ix, iy);
                if (terrain > INVALID_HEIGHT && iz < terrain + 0.5f)
                    iz = terrain + 0.5f;
            }
            way.emplace_back(ix, iy, iz);
        }
        way.emplace_back(toX, toY, toZ);
        return way;
    }
}

bool OrderService::StepSwim(Player* player, BotTask& task, float x, float y, float z)
{
    constexpr float MinYards = 30.0f;
    constexpr float FromWaterMinYards = 15.0f;
    constexpr float MaxYards = 1500.0f;
    constexpr float LandingMax = 60.0f;
    constexpr float MaxSwimLegYards = 160.0f; // keeps spline offsets well below appendPackXYZ's +/-256 yd limit
    // (The way out of a bay may lead far around: Booty Bay's mouth lies 200 yd beyond the line from its docks to the
    // Bloodsail hulks off the Wild Shore.)
    constexpr float BoxMargin = 300.0f;
    constexpr uint32 MaxCells = 60000;
    constexpr uint32 LegGiveUpMs = 40 * IN_MILLISECONDS;
    uint32 const now = std::max<uint32>(getMSTime(), 1);

    // On its way through the water: point by point, NewRpg resting.
    if (!task.swim.empty())
    {
        // (A fight on the way holds the leg's clock: Mojowind fought a Drysnap Pincer 24 s on its swim to Shadowprey's flight
        // master and gave the swim up five seconds after it, "gets no nearer", on the j5 instance, 2026-11-26.)
        if (!player->IsAlive() || player->IsInCombat() || player->IsNonMeleeSpellCast(false))
        {
            task.swimLegSince = now;
            return true;
        }
        BotTask::SwimPoint const* next = &task.swim[task.swimNext];
        // (In three dimensions: the last leg may lead straight down to a target on the sea floor, below the point over it.)
        auto const leftTo = [&](BotTask::SwimPoint const* point)
        {
            return point->walk ? Dist2d(player, point->x, point->y) : player->GetExactDist(point->x, point->y, point->z);
        };
        float left = leftTo(next);
        float reachDist = (task.swimNext + 1 < task.swim.size()) ? 6.0f : 4.0f;
        if (next->walk && task.swimNext + 1 < task.swim.size())
        {
            if (task.swim[task.swimNext + 1].jump)
                reachDist = 2.5f;
            else if (!task.swim[task.swimNext + 1].walk)
                reachDist = 4.0f;
            else if (player->IsMounted())
                reachDist = 14.0f;
        }
        if (left < reachDist)
        {
            if (++task.swimNext >= task.swim.size())
            {
                LOG_INFO(ActivityLog, "activity: {} has swum to ({:.0f}, {:.0f}): the walk to its target goes on from there", player->GetName(),
                    next->x, next->y);
                task.swim.clear();
                // Replan cleanly from the dry shore rather than keeping stale mid-lake route/walk state.
                task.routePlanned = false;
                task.nextRoutePlan = 0;
                task.walkX = task.walkY = 0.0f;
                task.stallSince = 0;
                return false;
            }
            next = &task.swim[task.swimNext];
            left = leftTo(next);
            task.swimLegSince = now;
            task.swimLegBest = left;
            task.swimMovedAt = 0;
        }
        if (left + 2.0f < task.swimLegBest)
        {
            task.swimLegBest = left;
            task.swimLegSince = now;
        }
        else if (now - task.swimLegSince >= LegGiveUpMs)
        {
            LOG_INFO(ActivityLog, "activity: {} gets no nearer to ({:.0f}, {:.0f}) on its swim ({:.0f} yd left): it gives the swim up",
                player->GetName(), next->x, next->y, left);
            task.swim.clear();
            return false;
        }
        // Hold NewRpg AI while actively following the planned swim so it does not launch competing point moves.
        BotDriver::PauseAI(player, 2500);
        // Mount up for dry-land walks to the coast before entering the water (F-110).
        if (next->walk && !player->IsMounted() && !IsSwimming(player))
        {
            BotRuntime const* rt = FindRuntime(player->GetGUID());
            bool const onFoot = rt && (rt->onFoot || rt->lootWaits || rt->rest.active || rt->escape.active);
            if (!onFoot)
            {
                float dryAhead = left;
                for (std::size_t k = task.swimNext; k + 1 < task.swim.size() && task.swim[k + 1].walk; ++k)
                    dryAhead += std::hypot(task.swim[k + 1].x - task.swim[k].x, task.swim[k + 1].y - task.swim[k].y);
                if (dryAhead >= 45.0f && BotDriver::TryMountForTravel(player, next->x, next->y, next->z, dryAhead))
                {
                    task.swimMovedAt = 0;
                    return true;
                }
            }
        }
        // Down to a point under the surface: nothing that holds it on the water. A shaman's AI put Water Walking on
        // Mojowind a second after its swim to a Drysnap Crawler 47 yd down began (Clam Bait, on the j5 instance,
        // 2026-11-26): on the water no character dives. The AI rests meanwhile, and the aura goes.
        if (!next->walk)
            if (float const surface = SwimSurface(player, next->x, next->y); surface > INVALID_HEIGHT && next->z < surface - 3.0f &&
                player->GetPositionZ() > next->z + 3.0f)
            {
                if (player->HasAuraType(SPELL_AURA_WATER_WALK))
                    player->RemoveAurasByType(SPELL_AURA_WATER_WALK);
            }
        bool const splineRunning = player->isMoving() && player->movespline && !player->movespline->Finalized();
        bool onLeg = false;
        if (splineRunning)
        {
            G3D::Vector3 const dest = player->movespline->FinalDestination();
            onLeg = std::hypot(dest.x - next->x, dest.y - next->y) <= 5.0f && std::fabs(dest.z - next->z) <= 5.0f;
        }
        if (!task.swimMovedAt || !onLeg)
        {
            if (BotDriver::GetRpgState(player) != RpgState::Rest)
                BotDriver::Rest(player);
            task.swimMovedAt = now;
            player->GetMotionMaster()->Clear();
            if (!next->walk)
            {
                if (next->jump && player->IsMounted())
                {
                    player->Dismount();
                    player->RemoveAurasByType(SPELL_AURA_MOUNTED);
                }
                Movement::PointsArray swimWay = BuildSurfaceSwimSpline(player, next->x, next->y, next->z, false, next->jump);
                player->GetMotionMaster()->MoveSplinePath(&swimWay, FORCED_MOVEMENT_RUN);
            }
            else if (IsSwimming(player) && Dist2d(player, next->x, next->y) <= 45.0f)
            {
                Movement::PointsArray shoreWay = BuildSurfaceSwimSpline(player, next->x, next->y, next->z, true);
                player->GetMotionMaster()->MoveSplinePath(&shoreWay, FORCED_MOVEMENT_RUN);
            }
            else
            {
                player->GetMotionMaster()->MovePoint(0, next->x, next->y, next->z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true);
            }
        }
        return true;
    }
    // Only after a step towards the target was refused for having no way on the ground (UpdateBot arms it) or
    // proactively from WalkTo when swimming in deep water toward dry land or approaching a submerged target.
    float const direct = Dist2d(player, x, y);
    bool const fromWater = IsSwimming(player) || IsDiving(player);
    float const targetSurf = SwimSurface(player, x, y);
    // Only treat a target as submerged when the 3D point (x, y, z) itself is in water with open water up to the
    // surface — underground dry WMOs beneath an ocean/lake (e.g. The Exodar at z=-87 under Azuremyst Ocean z=0)
    // have a surface water height overhead in 2D but solid terrain/ceiling between z and targetSurf (F-55).
    bool targetInWater = false;
    if (targetSurf > INVALID_HEIGHT && z < targetSurf - 0.25f)
    {
        Map* m = player->GetMap();
        uint32 const pm = player->GetPhaseMask();
        bool const clearToSurface = (targetSurf - z <= 1.5f) ||
            m->isInLineOfSight(x, y, z + 1.0f, x, y, targetSurf - 0.5f, pm, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::M2);
        targetInWater = clearToSurface && m->IsInWater(pm, x, y, std::min(z + 0.5f, targetSurf - 0.25f), player->GetCollisionHeight());
    }
    float const minYards = fromWater ? FromWaterMinYards : (targetInWater ? 8.0f : MinYards);
    if (!task.swimArmed || !task.SwimTryDue(player->GetPositionX(), player->GetPositionY()) ||
        direct < minYards || (!fromWater && direct > MaxYards) || player->GetMap()->IsDungeon())
        return false;
    task.swimArmed = false;
    task.swimLooked = true;
    ++task.swimTries;
    task.swimLookedX = player->GetPositionX();
    task.swimLookedY = player->GetPositionY();

    // Only a target with water beside it ...
    bool waterNear = targetInWater;
    for (int i = 0; i < 16 && !waterNear; ++i)
        for (float r : { 20.0f, 45.0f })
            if (SwimSurface(player, x + std::cos(float(i) * SwimPi / 8.0f) * r, y + std::sin(float(i) * SwimPi / 8.0f) * r) >
                INVALID_HEIGHT)
            {
                waterNear = true;
                break;
            }
    // ... or a bot in the water whose target lies on land (the last clam of "Pearl Diving" on the sea floor of the Vile
    // Reef, the next target ashore: it was rescued as "cut off from every road").
    if (!waterNear && !fromWater)
        return false;

    // The landing: the target itself when it lies in the water (a grind spot among fish on a lake's floor), else the
    // nearest point in the water from which the path finder leads to the target.
    BotTask::SwimPoint landing;
    BotTask::SwimPoint dryExit;
    bool landed = false;
    bool hasDryExit = false;
    if (targetInWater)
    {
        landing = { x, y, std::min(z, targetSurf - 0.85f) };
        landed = true;
    }
    // When already swimming toward a far dry-land destination (> 250 yd), do not aim for a disconnected river/pond
    // that happens to sit near the destination; prefer exiting our current body of water to its own dry shore first.
    // Search the side of the island/target facing the bot first so a mid-channel swimmer lands on the near beach
    // instead of circling 500 yd around the island into open-sea fatigue water (Fray Island Q1718; F-107).
    bool const tryWaterNear = waterNear && (!fromWater || direct <= 250.0f);
    float const landingBaseAng = std::atan2(player->GetPositionY() - y, player->GetPositionX() - x);
    for (float r = 8.0f; r <= LandingMax && !landed && tryWaterNear; r += 6.0f)
        for (int step = 0; step < 24 && !landed; ++step)
        {
            int const offset = (step % 2 == 0) ? (step / 2) : -((step + 1) / 2);
            float const ang = landingBaseAng + float(offset) * (SwimPi / 12.0f);
            float const px = x + std::cos(ang) * r;
            float const py = y + std::sin(ang) * r;
            float const level = SwimSurface(player, px, py);
            if (level <= INVALID_HEIGHT)
                continue;
            PathReport const report = ProbePath(player, px, py, level - 0.5f, x, y, z);
            if (!report.valid || (report.type & PATHFIND_NOPATH) || report.LeavesTheGround() ||
                std::hypot(report.endX - x, report.endY - y) > 4.0f || std::fabs(report.endZ - z) > 4.0f)
                continue;
            landing = { px, py, level - 0.85f };
            landed = true;
        }
    // Out of the water towards a target on land: march rays outward to locate real shoreline boundaries (water edge
    // adjacent to dry walkable navmesh), rank by swim + remaining distance, and step cleanly onto dry ground.
    auto const findShoreExit = [&]() -> bool
    {
        constexpr float AshoreMax = 450.0f;
        constexpr float RayStep = 8.0f;
        constexpr int Rays = 32;
        constexpr int AshoreTries = 16;
        struct ShoreCandidate
        {
            float wx, wy, wz;
            float sx, sy, sz;
            float score;
        };
        Map* map = player->GetMap();
        uint32 const mapId = player->GetMapId();
        uint32 const phaseMask = player->GetPhaseMask();
        bool const hasNav = sDungeonNav.HasNavMesh(mapId);
        float const ox = player->GetPositionX(), oy = player->GetPositionY();
        float const baseAngle = std::atan2(y - oy, x - ox);
        float const startSurf = SwimSurface(player, ox, oy, true);
        bool const startInDark = startSurf > INVALID_HEIGHT && SwimSurface(player, ox, oy, false) <= INVALID_HEIGHT;
        std::vector<ShoreCandidate> shores;
        shores.reserve(Rays);
        for (int i = 0; i < Rays; ++i)
        {
            float const angle = baseAngle + float(i) * (2.0f * SwimPi / float(Rays));
            float const dx = std::cos(angle), dy = std::sin(angle);
            bool hasWater = startSurf > INVALID_HEIGHT;
            float wx = ox, wy = oy, wLevel = startSurf;
            for (float r = RayStep; r <= AshoreMax; r += RayStep)
            {
                float const rx = ox + dx * r;
                float const ry = oy + dy * r;
                float const surf = SwimSurface(player, rx, ry, startInDark);
                if (surf > INVALID_HEIGHT)
                {
                    hasWater = true;
                    wx = rx;
                    wy = ry;
                    wLevel = surf;
                    continue;
                }
                if (!hasWater)
                    break;
                // Do not exit onto lava, slime, or dark-water open sea.
                LiquidData const liq = map->GetLiquidData(phaseMask, rx, ry, wLevel, player->GetCollisionHeight(), {});
                if (liq.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME | MAP_LIQUID_TYPE_DARK_WATER))
                    break;
                float const ground = map->GetHeight(phaseMask, rx, ry, wLevel + 6.0f, true, 14.0f);
                if (ground <= INVALID_HEIGHT || ground < wLevel - 0.8f || ground > wLevel + 4.5f)
                    break;
                NavPoint drySpot;
                bool gotDry = false;
                if (hasNav)
                    gotDry = sDungeonNav.NearestOnMesh(mapId, rx, ry, ground, 14.0f, drySpot, /*dryOnly=*/true, 5.0f);
                else
                    gotDry = NavmeshGroundNear(player, rx, ry, ground, 10.0f, 5.0f, drySpot.x, drySpot.y, drySpot.z);
                if (!gotDry || drySpot.z < wLevel - 0.5f || drySpot.z > wLevel + 5.0f)
                    break;
                float const dryWater = map->GetWaterLevel(drySpot.x, drySpot.y);
                if (dryWater > INVALID_HEIGHT && dryWater >= drySpot.z + 0.4f)
                    break;
                if (std::hypot(drySpot.x - wx, drySpot.y - wy) > 32.0f)
                    break;
                if (!map->isInLineOfSight(wx, wy, wLevel + 0.5f, drySpot.x, drySpot.y, drySpot.z + 1.5f, phaseMask,
                        LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                    break;
                float const swimDist = std::hypot(wx - ox, wy - oy);
                float const remDist = std::hypot(x - drySpot.x, y - drySpot.y);
                shores.push_back({ wx, wy, wLevel - 0.85f, drySpot.x, drySpot.y, drySpot.z, swimDist * 1.6f + remDist });
                break;
            }
        }
        std::sort(shores.begin(), shores.end(), [](ShoreCandidate const& a, ShoreCandidate const& b) { return a.score < b.score; });
        bool hasFallback = false;
        ShoreCandidate fallback{};
        int tries = 0;
        for (ShoreCandidate const& shore : shores)
        {
            if (++tries > AshoreTries)
                break;
            PathReport const report = ProbePath(player, shore.sx, shore.sy, shore.sz, x, y, z);
            if (!report.valid || (report.type & PATHFIND_NOPATH) || report.straightLine || report.LeavesTheGround())
                continue;
            float const endWater = map->GetWaterLevel(report.endX, report.endY);
            bool const endDry = endWater <= INVALID_HEIGHT || report.endZ >= endWater - 0.4f;
            float const movedOnLand = std::hypot(report.endX - shore.sx, report.endY - shore.sy);
            if (!endDry || movedOnLand < 15.0f)
                continue;
            bool const approaches = std::hypot(report.endX - x, report.endY - y) + 15.0f < std::hypot(shore.sx - x, shore.sy - y);
            if (approaches || (hasNav && sDungeonNav.FindWay(mapId, shore.sx, shore.sy, shore.sz, x, y, z, nullptr, nullptr, map)))
            {
                landing = { shore.wx, shore.wy, shore.wz };
                dryExit = { shore.sx, shore.sy, shore.sz, true };
                hasDryExit = true;
                return true;
            }
            if (!hasFallback && movedOnLand >= 20.0f)
            {
                fallback = shore;
                hasFallback = true;
            }
        }
        if (hasFallback)
        {
            landing = { fallback.wx, fallback.wy, fallback.wz };
            dryExit = { fallback.sx, fallback.sy, fallback.sz, true };
            hasDryExit = true;
            return true;
        }
        return false;
    };
    if (!landed && fromWater)
        landed = findShoreExit();
    if (!landed)
        return false;

    // Into the water: unify safe direct pier/dock/low-ledge water jumps with closest walkable dry-shore entries and
    // pick the lowest effective travel-time route (walking on dry land + swimming) whose water A* reaches `landing`.
    struct EntryPlan
    {
        std::vector<BotTask::SwimPoint> approach; // dry walk waypoints (walk = true), ending at pier edge or beach
        BotTask::SwimPoint entry;                 // water entry point (walk = false; jump = true for pier/ledge drop)
        float walkLen = 0.0f;
        float cost = 0.0f;
        float drop = 0.0f;
        bool isJump = false;
    };
    std::vector<EntryPlan> entryPlans;
    Map* map = player->GetMap();
    uint32 const mapId = player->GetMapId();
    uint32 const phaseMask = player->GetPhaseMask();
    bool const hasNav = sDungeonNav.HasNavMesh(mapId);
    float const fx = player->GetPositionX(), fy = player->GetPositionY(), fz = player->GetPositionZ();
    float const swimWeight = player->IsMounted() ? 2.4f : 1.6f;

    if (float const here = SwimSurface(player, fx, fy); here > INVALID_HEIGHT && fz < here + 1.0f)
    {
        EntryPlan plan;
        plan.entry = { fx, fy, here - 0.5f, false, false };
        plan.cost = std::hypot(landing.x - fx, landing.y - fy) * swimWeight;
        entryPlans.push_back(std::move(plan));
    }
    else
    {
        // Mode 1: Direct jump/step off a pier, dock, or low waterside ledge (<= 15 yd drop into >= 2.5 yd deep open
        // water, with clear waist+head LOS over the edge and no planks/rocks under the splash point).
        constexpr int JumpRays = 24;
        constexpr float JumpRayMax = 32.0f;
        constexpr float JumpRayStep = 2.0f;
        constexpr float MaxSafeDrop = 15.0f;
        for (int i = 0; i < JumpRays; ++i)
        {
            float const angle = float(i) * (2.0f * SwimPi / float(JumpRays));
            float const dx = std::cos(angle), dy = std::sin(angle);
            float edgeX = fx, edgeY = fy, edgeZ = fz, prevZ = fz;
            for (float r = JumpRayStep; r <= JumpRayMax; r += JumpRayStep)
            {
                float const rx = fx + dx * r;
                float const ry = fy + dy * r;
                float const deck = map->GetHeight(phaseMask, rx, ry, prevZ + 1.5f, true, 4.0f);
                float const surfHere = SwimSurface(player, rx, ry);
                bool const solidStep = deck > INVALID_HEIGHT && std::fabs(deck - prevZ) <= 1.5f &&
                    deck <= fz + 2.5f && deck >= fz - 12.0f &&
                    (surfHere <= INVALID_HEIGHT || deck > surfHere + 0.3f);
                if (solidStep)
                {
                    if (!map->isInLineOfSight(edgeX, edgeY, edgeZ + 0.85f, rx, ry, deck + 0.85f, phaseMask,
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        break;
                    edgeX = rx;
                    edgeY = ry;
                    edgeZ = deck;
                    prevZ = deck;
                    continue;
                }
                // Stepped off the deck/ledge or into the water: probe 2.5..6.5 yd past the edge for open deep water.
                for (float extra : { 2.5f, 4.5f, 6.5f })
                {
                    float const wx = edgeX + dx * extra;
                    float const wy = edgeY + dy * extra;
                    float const level = SwimSurface(player, wx, wy);
                    if (level <= INVALID_HEIGHT)
                        continue;
                    float const drop = edgeZ - level;
                    if (drop < -1.5f || drop > MaxSafeDrop)
                        continue;
                    float const underSplash = map->GetHeight(phaseMask, wx, wy, edgeZ + 1.0f, true, drop + 4.5f);
                    float const minDepth = drop > 2.0f ? 2.5f : 1.8f;
                    if (underSplash > INVALID_HEIGHT && level - underSplash < minDepth)
                        continue;
                    if (!map->isInLineOfSight(edgeX, edgeY, edgeZ + 0.85f, wx, wy, edgeZ + 0.85f, phaseMask,
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing) ||
                        !map->isInLineOfSight(edgeX, edgeY, edgeZ + 1.75f, wx, wy, edgeZ + 1.75f, phaseMask,
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing) ||
                        !map->isInLineOfSight(wx, wy, edgeZ + 0.85f, wx, wy, level + 0.5f, phaseMask,
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing) ||
                        !map->isInLineOfSight(edgeX, edgeY, edgeZ + 1.5f, wx, wy, level + 0.5f, phaseMask,
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        continue;
                    EntryPlan plan;
                    float const toEdgeDist = std::hypot(edgeX - fx, edgeY - fy);
                    if (toEdgeDist > 3.0f)
                    {
                        PathReport const toEdge = ProbePath(player, fx, fy, fz, edgeX, edgeY, edgeZ);
                        if (!toEdge.valid || (toEdge.type & (PATHFIND_NOPATH | PATHFIND_INCOMPLETE)) ||
                            toEdge.straightLine || toEdge.LeavesTheGround() ||
                            std::hypot(toEdge.endX - edgeX, toEdge.endY - edgeY) > 3.0f ||
                            std::fabs(toEdge.endZ - edgeZ) > 2.5f)
                            continue;
                        plan.approach.push_back({ toEdge.endX, toEdge.endY, toEdge.endZ, true, false });
                        plan.walkLen = toEdge.length;
                    }
                    else
                        plan.walkLen = toEdgeDist;
                    plan.drop = drop;
                    plan.isJump = drop > 2.0f;
                    plan.entry = { wx, wy, level - 0.85f, false, plan.isJump };
                    plan.cost = plan.walkLen + (plan.isJump ? 6.0f : 0.0f) +
                        std::hypot(landing.x - wx, landing.y - wy) * swimWeight;
                    entryPlans.push_back(std::move(plan));
                    break;
                }
                break;
            }
        }

        // Mode 2: Direct closest-shoreline entry. Scan real water<->dry shoreline transitions around BOTH `landing`
        // (coastline facing the target) and the bot (nearby beaches south/north of piers or cliffs), deduplicate into
        // distinct coastal clusters, and score by actual dry-navmesh walk distance + weighted swim distance.
        struct ShoreCand
        {
            float sx, sy, sz;
            float wx, wy, wLevel;
            float heur;
        };
        std::vector<ShoreCand> shoreCands;
        auto const addShoreCand = [&](float wx, float wy, float wLevel, float rx, float ry)
        {
            LiquidData const liq = map->GetLiquidData(phaseMask, rx, ry, wLevel, player->GetCollisionHeight(), {});
            if (liq.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME))
                return;
            float const ground = map->GetHeight(phaseMask, rx, ry, wLevel + 5.0f, true, 12.0f);
            if (ground <= INVALID_HEIGHT || ground < wLevel - 0.8f || ground > wLevel + 3.8f)
                return;
            NavPoint drySpot;
            bool gotDry = false;
            if (hasNav)
                gotDry = sDungeonNav.NearestOnMesh(mapId, rx, ry, ground, 14.0f, drySpot, /*dryOnly=*/true, 5.0f);
            else
                gotDry = NavmeshGroundNear(player, rx, ry, ground, 10.0f, 5.0f, drySpot.x, drySpot.y, drySpot.z);
            if (!gotDry || drySpot.z < wLevel - 0.5f || drySpot.z > wLevel + 4.0f)
                return;
            float const dryWater = map->GetWaterLevel(drySpot.x, drySpot.y);
            if (dryWater > INVALID_HEIGHT && dryWater >= drySpot.z + 0.4f)
                return;
            if (std::hypot(drySpot.x - wx, drySpot.y - wy) > 28.0f)
                return;
            if (!map->isInLineOfSight(drySpot.x, drySpot.y, drySpot.z + 1.5f, wx, wy, wLevel + 0.5f, phaseMask,
                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                return;
            float const heur = std::hypot(drySpot.x - fx, drySpot.y - fy) +
                std::hypot(landing.x - wx, landing.y - wy) * swimWeight;
            constexpr float ClusterYards = 24.0f;
            for (ShoreCand& existing : shoreCands)
            {
                if (std::hypot(existing.sx - drySpot.x, existing.sy - drySpot.y) < ClusterYards)
                {
                    if (heur < existing.heur)
                        existing = { drySpot.x, drySpot.y, drySpot.z, wx, wy, wLevel, heur };
                    return;
                }
            }
            shoreCands.push_back({ drySpot.x, drySpot.y, drySpot.z, wx, wy, wLevel, heur });
        };

        // Fan A: 32 rays outward from `landing` to locate real beaches facing the water target.
        constexpr int TargetRays = 32;
        constexpr float TargetShoreMax = 380.0f;
        constexpr float TargetRayStep = 8.0f;
        float const landSurf = SwimSurface(player, landing.x, landing.y);
        float const baseAng = std::atan2(fy - landing.y, fx - landing.x);
        for (int i = 0; i < TargetRays; ++i)
        {
            float const angle = baseAng + float(i) * (2.0f * SwimPi / float(TargetRays));
            float const dx = std::cos(angle), dy = std::sin(angle);
            bool hasWater = landSurf > INVALID_HEIGHT;
            float wx = landing.x, wy = landing.y, wLevel = landSurf;
            for (float r = TargetRayStep; r <= TargetShoreMax; r += TargetRayStep)
            {
                float const rx = landing.x + dx * r;
                float const ry = landing.y + dy * r;
                float const surf = SwimSurface(player, rx, ry);
                if (surf > INVALID_HEIGHT)
                {
                    hasWater = true;
                    wx = rx;
                    wy = ry;
                    wLevel = surf;
                    continue;
                }
                if (hasWater)
                    addShoreCand(wx, wy, wLevel, rx, ry);
                break;
            }
        }

        // Fan B: 32 rays outward from the bot to catch adjacent beaches (e.g. south of a pier or cove).
        constexpr int BotRays = 32;
        constexpr float BotShoreMax = 320.0f;
        constexpr float BotRayStep = 10.0f;
        for (int i = 0; i < BotRays; ++i)
        {
            float const angle = float(i) * (2.0f * SwimPi / float(BotRays));
            float const dx = std::cos(angle), dy = std::sin(angle);
            bool prevOpenWater = false;
            float prevX = fx, prevY = fy, prevLevel = INVALID_HEIGHT;
            for (float r = BotRayStep; r <= BotShoreMax; r += BotRayStep)
            {
                float const rx = fx + dx * r;
                float const ry = fy + dy * r;
                float const surf = SwimSurface(player, rx, ry);
                bool openWater = false;
                if (surf > INVALID_HEIGHT)
                {
                    float const deck = map->GetHeight(phaseMask, rx, ry, surf + 18.0f, true, 18.0f);
                    openWater = deck <= INVALID_HEIGHT || deck <= surf + 0.5f;
                }
                if (openWater && !prevOpenWater)
                {
                    addShoreCand(rx, ry, surf, prevX, prevY);
                    prevOpenWater = true;
                    prevX = rx;
                    prevY = ry;
                    prevLevel = surf;
                    continue;
                }
                if (!openWater && prevOpenWater)
                {
                    addShoreCand(prevX, prevY, prevLevel, rx, ry);
                    break;
                }
                prevOpenWater = openWater;
                prevX = rx;
                prevY = ry;
                prevLevel = surf;
            }
        }

        std::sort(shoreCands.begin(), shoreCands.end(), [](ShoreCand const& a, ShoreCand const& b) { return a.heur < b.heur; });

        constexpr int ShoreTries = 14;
        constexpr float MaxShoreWalkYards = 550.0f;
        int tries = 0;
        int validShores = 0;
        float bestShoreCost = 1.0e9f;
        TeamId const team = player->GetTeamId();
        for (ShoreCand const& cand : shoreCands)
        {
            if (++tries > ShoreTries)
                break;
            if (validShores >= 2 && cand.heur >= bestShoreCost)
                break;
            if (sRoadMap.InHostileTown(mapId, cand.sx, cand.sy, team))
                continue;

            EntryPlan plan;
            bool reachable = false;
            PathReport const report = ProbePath(player, fx, fy, fz, cand.sx, cand.sy, cand.sz);
            if (report.valid && !(report.type & (PATHFIND_NOPATH | PATHFIND_INCOMPLETE)) &&
                !report.straightLine && !report.LeavesTheGround() &&
                std::hypot(report.endX - cand.sx, report.endY - cand.sy) <= 8.0f &&
                std::fabs(report.endZ - cand.sz) <= 4.0f && report.length <= MaxShoreWalkYards)
            {
                plan.approach.push_back({ report.endX, report.endY, report.endZ, true, false });
                plan.walkLen = report.length;
                reachable = true;
            }
            else if (hasNav)
            {
                std::vector<NavPoint> dryCorners;
                float dryLen = 0.0f;
                if (sDungeonNav.FindDryWay(mapId, fx, fy, fz, cand.sx, cand.sy, cand.sz, dryCorners, &dryLen) &&
                    dryCorners.size() >= 2 && dryLen <= MaxShoreWalkYards)
                {
                    // Chunk long dry walks (e.g. walking off Auberdine pier onto the southern beach) into ~65 yd
                    // waypoints so every MovePoint leg stays well inside PathGenerator's polygon budget.
                    float accum = 0.0f;
                    for (std::size_t ci = 1; ci + 1 < dryCorners.size(); ++ci)
                    {
                        accum += std::hypot(dryCorners[ci].x - dryCorners[ci - 1].x, dryCorners[ci].y - dryCorners[ci - 1].y);
                        if (accum >= 65.0f)
                        {
                            plan.approach.push_back({ dryCorners[ci].x, dryCorners[ci].y, dryCorners[ci].z, true, false });
                            accum = 0.0f;
                        }
                    }
                    plan.approach.push_back({ cand.sx, cand.sy, cand.sz, true, false });
                    plan.walkLen = dryLen;
                    reachable = true;
                }
            }
            if (!reachable)
                continue;

            float dangerPen = 0.0f;
            if (plan.walkLen > 45.0f)
            {
                uint8 const danger = sRoadMap.DangerAlong(mapId, fx, fy, cand.sx, cand.sy, team);
                if (danger >= RoadMap::TownDanger)
                    continue;
                if (int32(danger) > int32(player->GetLevel()) + 4)
                    dangerPen = 400.0f;
            }
            plan.entry = { cand.wx, cand.wy, cand.wLevel - 0.85f, false, false };
            plan.cost = plan.walkLen + dangerPen + std::hypot(landing.x - cand.wx, landing.y - cand.wy) * swimWeight;
            if (plan.cost < bestShoreCost)
                bestShoreCost = plan.cost;
            ++validShores;
            entryPlans.push_back(std::move(plan));
        }
    }
    if (entryPlans.empty())
    {
        LOG_INFO(ActivityLog, "activity: {} finds no water to swim from towards ({:.0f}, {:.0f}): no way on the ground leads there",
            player->GetName(), x, y);
        return false;
    }
    std::sort(entryPlans.begin(), entryPlans.end(), [](EntryPlan const& a, EntryPlan const& b) { return a.cost < b.cost; });

    BotTask::SwimPoint entry = entryPlans.front().entry;

    // The way through the water: a search over cells of water around both ends, then straight stretches.
    auto const searchWater = [&](std::vector<BotTask::SwimPoint>& outCells, uint32& outExpanded) -> bool
    {
        float const minX = std::min(entry.x, landing.x) - BoxMargin, maxX = std::max(entry.x, landing.x) + BoxMargin;
        float const minY = std::min(entry.y, landing.y) - BoxMargin, maxY = std::max(entry.y, landing.y) + BoxMargin;
        int const width = int((maxX - minX) / SwimCellYards) + 1, height = int((maxY - minY) / SwimCellYards) + 1;
        auto const cellOf = [&](float px, float py) { return std::make_pair(int((px - minX) / SwimCellYards), int((py - minY) / SwimCellYards)); };
        auto const keyOf = [&](int cx, int cy) { return cy * width + cx; };
        auto const centre = [&](int cx, int cy) { return std::make_pair(minX + (float(cx) + 0.5f) * SwimCellYards, minY + (float(cy) + 0.5f) * SwimCellYards); };
        std::unordered_map<int, int8> water; // cell -> 1 water, 0 none
        auto const isWater = [&](int cx, int cy)
        {
            if (cx < 0 || cy < 0 || cx >= width || cy >= height)
                return false;
            auto [itr, added] = water.emplace(keyOf(cx, cy), 0);
            if (added)
            {
                auto const [px, py] = centre(cx, cy);
                itr->second = SwimSurface(player, px, py) > INVALID_HEIGHT ? 1 : 0;
            }
            return itr->second == 1;
        };
        auto const [sx, sy] = cellOf(entry.x, entry.y);
        auto const [gx, gy] = cellOf(landing.x, landing.y);
        std::unordered_map<int, int> from;
        std::unordered_map<int, float> cost;
        using Open = std::pair<float, int>;
        std::priority_queue<Open, std::vector<Open>, std::greater<Open>> open;
        int const start = keyOf(sx, sy), goal = keyOf(gx, gy);
        cost[start] = 0.0f;
        from[start] = start;
        open.push({ 0.0f, start });
        bool found = false;
        outExpanded = 0;
        while (!open.empty() && outExpanded < MaxCells)
        {
            int const current = open.top().second;
            open.pop();
            ++outExpanded;
            if (current == goal)
            {
                found = true;
                break;
            }
            int const cx = current % width, cy = current / width;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                {
                    if (!dx && !dy)
                        continue;
                    int const nx = cx + dx, ny = cy + dy;
                    int const next = keyOf(nx, ny);
                    // (The two ends count as water: the entry may lie at the shore, the landing beside a hull.)
                    if (next != goal && next != start && !isWater(nx, ny))
                        continue;
                    float const step = (dx && dy) ? 1.4142f : 1.0f;
                    float const total = cost[current] + step;
                    auto const known = cost.find(next);
                    if (known != cost.end() && known->second <= total)
                        continue;
                    cost[next] = total;
                    from[next] = current;
                    open.push({ total + std::hypot(float(gx - nx), float(gy - ny)), next });
                }
        }
        if (!found)
            return false;
        outCells.clear();
        for (int at = goal; ; at = from[at])
        {
            auto const [px, py] = centre(at % width, at / width);
            outCells.push_back({ px, py, 0.0f });
            if (at == start)
                break;
        }
        std::reverse(outCells.begin(), outCells.end());
        outCells.front() = entry;
        outCells.back() = landing;
        return true;
    };
    std::vector<BotTask::SwimPoint> cells;
    uint32 expanded = 0;
    bool found = false;
    EntryPlan const* chosenPlan = &entryPlans.front();
    constexpr std::size_t MaxWaterAttempts = 4;
    for (std::size_t pi = 0; pi < entryPlans.size() && pi < MaxWaterAttempts; ++pi)
    {
        entry = entryPlans[pi].entry;
        if (searchWater(cells, expanded))
        {
            chosenPlan = &entryPlans[pi];
            found = true;
            break;
        }
    }
    // If waterNear picked a disconnected river/pond near a dry-land target, fall back to exiting our current lake/bay.
    if (!found && fromWater && !hasDryExit && findShoreExit())
    {
        entry = entryPlans.front().entry;
        chosenPlan = &entryPlans.front();
        found = searchWater(cells, expanded);
    }
    if (!found)
    {
        LOG_INFO(ActivityLog, "activity: {} finds no way through the water towards ({:.0f}, {:.0f}) from ({:.0f}, {:.0f}) to ({:.0f}, "
            "{:.0f}) ({} cells looked at): no way on the ground leads there either", player->GetName(), x, y, entry.x, entry.y, landing.x,
            landing.y, expanded);
        return false;
    }
    // Straight stretches: from each point the farthest one within MaxSwimLegYards a straight swim reaches.
    std::vector<BotTask::SwimPoint> way;
    std::size_t at = 0;
    while (at + 1 < cells.size())
    {
        std::size_t reach = at + 1;
        for (std::size_t j = cells.size() - 1; j > at + 1; --j)
            if (std::hypot(cells[j].x - cells[at].x, cells[j].y - cells[at].y) <= MaxSwimLegYards &&
                SwimsStraight(player, cells[at].x, cells[at].y, cells[j].x, cells[j].y))
            {
                reach = j;
                break;
            }
        BotTask::SwimPoint point = cells[reach];
        if (reach + 1 < cells.size())
            point.z = SwimSurface(player, point.x, point.y) - 0.85f;
        way.push_back(point);
        at = reach;
    }
    // A landing deep in the water (a target on the sea floor): over it at the surface first, then straight down. The last
    // stretch went from the surface to the target's depth in one slanting line, and where the floor rises between them
    // that line runs through the rock: Ainuha (16) swam 211 yd towards a Drysnap Crawler of "Clam Bait" off Shadowprey
    // Village and was 34 yd under the sea floor 26 s later, rescued; Frostvein's next swim there ended 11 yd under it,
    // 2026-11-26.
    if (!way.empty())
        if (float const above = SwimSurface(player, landing.x, landing.y); above > INVALID_HEIGHT && landing.z < above - 3.0f)
            way.insert(way.end() - 1, BotTask::SwimPoint{ landing.x, landing.y, above - 0.85f });
    float length = 0.0f;
    for (std::size_t i = 0; i < way.size(); ++i)
        length += std::hypot(way[i].x - (i ? way[i - 1].x : entry.x), way[i].y - (i ? way[i - 1].y : entry.y));
    bool const walkFirst = !chosenPlan->approach.empty();
    task.swim.clear();
    if (walkFirst)
    {
        length += chosenPlan->walkLen + std::hypot(entry.x - chosenPlan->approach.back().x, entry.y - chosenPlan->approach.back().y);
        task.swim.insert(task.swim.end(), chosenPlan->approach.begin(), chosenPlan->approach.end());
    }
    else
        length += Dist2d(player, entry.x, entry.y);
    if (walkFirst || chosenPlan->isJump || Dist2d(player, entry.x, entry.y) >= 4.0f || way.empty())
        task.swim.push_back(entry);
    task.swim.insert(task.swim.end(), way.begin(), way.end());
    if (hasDryExit)
    {
        length += std::hypot(dryExit.x - landing.x, dryExit.y - landing.y);
        task.swim.push_back(dryExit);
    }
    task.swimNext = 0;
    task.swimLegSince = now;
    task.swimLegBest = task.swim.front().walk ? Dist2d(player, task.swim.front().x, task.swim.front().y) :
        player->GetExactDist(task.swim.front().x, task.swim.front().y, task.swim.front().z);
    task.swimMovedAt = 0;
    std::string entryNote;
    if (chosenPlan->isJump)
        entryNote = Acore::StringFormat(", jumping in ({:.0f} yd drop){}", chosenPlan->drop,
            walkFirst ? Acore::StringFormat(" from ({:.0f}, {:.0f})", chosenPlan->approach.back().x, chosenPlan->approach.back().y) : std::string());
    else if (walkFirst)
        entryNote = Acore::StringFormat(", walking {:.0f} yd to the shore at ({:.0f}, {:.0f})",
            chosenPlan->walkLen, chosenPlan->approach.back().x, chosenPlan->approach.back().y);
    LOG_INFO(ActivityLog, "activity: {} swims to ({:.0f}, {:.0f}) for its target at ({:.0f}, {:.0f}): no way on the ground leads there; "
        "{:.0f} yd through the water over {} points, from ({:.0f}, {:.0f}){}", player->GetName(), landing.x, landing.y, x, y, length,
        task.swim.size(), entry.x, entry.y, entryNote);
    return StepSwim(player, task, x, y, z);
}

bool OrderService::OwnStep(Player* player, BotTask& task, uint32 mapId, float x, float y, float z)
{
    constexpr float StepYards = 45.0f;       // how far one step leads along the path (on foot)
    constexpr uint32 StepGapMs = 1500;
    float const stepYards = player->IsMounted() ? 80.0f : StepYards;
    float const earlyAdvance = player->IsMounted() ? 22.0f : 10.0f;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (mapId != player->GetMapId() || !player->IsAlive() || player->IsInCombat() || player->IsNonMeleeSpellCast(false) ||
        player->IsRooted() || player->IsImmobilizedState())
        return true;
    // mod-playerbots' AI is held while the planner walks: its own movements (a grind target it goes for, the reach of
    // a creature beside the way) took each step over a moment after it began. A tauren's own steps towards the tigers
    // of "Tiger Mastery" came every 2 s and each got it 2 yd on, 19 steps for 70 yd, on j5, 2026-11-26. (A fight is not
    // held: the step above returns before this, and the hold runs out within a step's gap.)
    constexpr uint32 HoldMs = StepGapMs;
    // The step it is on, while it gets nearer to its end.
    if (task.ownStepAt && now - task.ownStepAt < StepGapMs)
    {
        BotDriver::PauseAI(player, HoldMs);
        return true;
    }
    // (By its spline, not Player::isMoving: a bot's movement flags can stay set after its movement ended, and its own
    // steps then waited 20 s each.)
    if (task.ownStepAt && !player->movespline->Finalized() &&
        player->GetExactDist(task.ownStepX, task.ownStepY, task.ownStepZ) > earlyAdvance && now - task.ownStepAt < 20 * IN_MILLISECONDS)
    {
        BotDriver::PauseAI(player, HoldMs);
        return true;
    }
    // (With the debug setting: how the step before ended, to tell what cut it short.)
    float const leftOfLast = task.ownStepAt ? player->GetExactDist(task.ownStepX, task.ownStepY, task.ownStepZ) : 0.0f;
    uint32 const motionBefore = uint32(player->GetMotionMaster()->GetCurrentMovementGeneratorType());
    bool const splineDone = player->movespline->Finalized();

    EnsureNavmesh(player, player->GetPositionX(), player->GetPositionY(), x, y);
    PathGenerator path(player);
    ApplyDryBias(player, path);
    path.CalculatePath(x, y, z, false);
    Movement::PointsArray const& points = path.GetPath();
    auto fail = [&](char const* what, float length)
    {
        ++task.ownFailed;
        task.ownNote = Acore::StringFormat("{} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}): path type {:#x}, {} points, "
            "{:.0f} yd", what, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, uint32(path.GetPathType()),
            points.size(), length);
        return false;
    };
    // The path ends short of the target: a hand-listed crossing of a gap in the path finder's ground leads on, perhaps.
    if ((path.GetPathType() & (PATHFIND_INCOMPLETE | PATHFIND_NOPATH)) && BridgeGap(player, task, x, y, z))
        return true;
    // The core's path finder gives up after its limit of polygons, and in a city's dense navmesh a way of 80 yd is past it:
    // a paladin in Stormwind's Trade District on its way to the harbour had every step towards its route's next point
    // handed out as a straight line ("normal + not using a path"), refused, and it left its route and stood, while the
    // whole navmesh has a way of 84 yd there (2026-11-28, the owner's test). The whole navmesh's way then gives the step: a
    // point a step's length along it, which the core's path finder reaches.
    constexpr uint32 NoWholePath = PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE;
    if (((path.GetPathType() & NoWholePath) || points.size() < 2) && !player->GetTransport())
    {
        float const straight = player->GetExactDist(x, y, z);
        // On dense city navmeshes (Stormwind), a long step can still hit the core's 148-polygon cap; fall back to a
        // shorter 20-yd step along the same navmesh way before giving up.
        for (float const stepAhead : { stepYards, 20.0f })
        {
            NavPoint step;
            float length = 0.0f;
            if (!sDungeonNav.PointAlong(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z,
                    stepAhead, step, &length, nullptr, player->GetMap()) || step.drop || length > straight * 3.0f + 60.0f ||
                player->GetExactDist(step.x, step.y, step.z) < 3.0f)
                continue;
            PathGenerator toStep(player);
            ApplyDryBias(player, toStep);
            toStep.CalculatePath(step.x, step.y, step.z, false);
            if (!(toStep.GetPathType() & NoWholePath) && toStep.GetPath().size() >= 2)
            {
                if (BotDriver::GetRpgState(player) != RpgState::Rest)
                    BotDriver::Rest(player);
                ++task.ownMade;
                task.ownStepAt = now;
                task.ownStepX = step.x;
                task.ownStepY = step.y;
                task.ownStepZ = step.z;
                if (GetSettings().debug)
                    LOG_INFO(ActivityLog, "activity: {} own step {} along the navmesh's way ({:.0f} yd) to ({:.0f}, {:.0f}, {:.0f}): the "
                        "path finder has no whole way to ({:.0f}, {:.0f}, {:.0f}) (path type {:#x})", player->GetName(), task.ownMade, length,
                        step.x, step.y, step.z, x, y, z, uint32(path.GetPathType()));
                player->GetMotionMaster()->MovePoint(0, step.x, step.y, step.z);
                BotDriver::PauseAI(player, HoldMs);
                return true;
            }
        }
    }
    if ((path.GetPathType() & PATHFIND_NOPATH) || points.size() < 2)
        return fail("no path", 0.0f);
    // A straight line the core hands out for want of a path is no step (a warlock's own steps "began" 55 times on the
    // Searing Gorge's scaffold towards a vendor 2017 yd away, each one the line through 677 yd of rock, and it stood).
    if (path.GetPathType() & (PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT))
        return fail("only a straight line", 0.0f);
    // The point about a step's length along the path.
    std::size_t target = 1;
    float along = 0.0f;
    for (; target < points.size(); ++target)
    {
        along += (points[target] - points[target - 1]).length();
        if (along >= stepYards)
            break;
    }
    target = std::min(target, points.size() - 1);
    // A partial path that ends where the bot stands leads nowhere.
    if (along < 3.0f)
        return fail("the path ends where it stands", along);

    // NewRpg would pull the bot back to the point it holds for the nearest: it rests while the planner walks.
    if (BotDriver::GetRpgState(player) != RpgState::Rest)
        BotDriver::Rest(player);
    ++task.ownMade;
    task.ownStepAt = now;
    task.ownStepX = points[target].x;
    task.ownStepY = points[target].y;
    task.ownStepZ = points[target].z;
    // (With the debug setting: each step, its goal and the path it was taken from, to tell a walk that goes to and fro
    // from one that gets on.)
    if (GetSettings().debug)
        LOG_INFO(ActivityLog, "activity: {} own step {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}), {:.0f} yd along a path "
            "of type {:#x} with {} points towards ({:.0f}, {:.0f}, {:.0f}) ({:.0f} yd straight); the step before: {:.0f} yd short of its "
            "end, movement {}, spline {}", player->GetName(), task.ownMade, player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), points[target].x, points[target].y, points[target].z, along, uint32(path.GetPathType()), points.size(),
            x, y, z, player->GetExactDist2d(x, y), leftOfLast, motionBefore, splineDone ? "ended" : "running");
    player->GetMotionMaster()->MovePoint(0, points[target].x, points[target].y, points[target].z);
    BotDriver::PauseAI(player, HoldMs);
    return true;
}

bool OrderService::WadeOut(Player* player, BotTask& task, float x, float y, float z, char const* why)
{
    // The floor of the Undercity's canals lies 2 yd under the water and is a part of the navmesh of its own (101
    // polygons from the War Quarter to the east wall); the water's surface over it joins the city by a ramp out of the
    // canal at (1747, 375). The core keeps a swimmer 1.6 yd under the surface, half a yard over that floor, and every
    // path starts on the floor: none leads out. A level-15 shaman walked into the canal on its way to Brill, its routes,
    // voyages and flights all ended "no way on the ground" there for an hour, round 226. A player swims along the
    // surface to the ramp and walks up: the bot follows the path from the surface, as far as the shore and a few yards
    // on, in one movement (the points are walked as they are; a new path would start on the floor again).
    constexpr float MinDepth = 1.0f;        // water this deep over the floor (a wade through a stream needs nothing)
    constexpr float BeyondShoreYards = 12.0f;
    constexpr float MaxSwimYards = 300.0f;
    constexpr int NodesAsked = 6;
    // (Wading only: under water the path finder has straight lines and no whole path anyway, and a diver works its
    // target down there or comes up for air by its own rules. A warrior fighting naga 24 yd under Desolace's coast was
    // sent "out along the surface" to the shore twice on its way to the next naga, 2026-11-25.)
    if (task.wadeLooked || player->GetTransport() || player->IsInCombat() || player->IsInFlight() || !player->IsAlive() ||
        !IsSwimming(player) || IsDiving(player))
        return false;
    Map* map = player->GetMap();
    float const px = player->GetPositionX(), py = player->GetPositionY(), pz = player->GetPositionZ();
    // (Asked half a yard over its feet: at the floor's own height the core gave no level at all.)
    LiquidData const liquid = map->GetLiquidData(player->GetPhaseMask(), px, py, pz + 0.5f, player->GetCollisionHeight(), {});
    if (liquid.Level <= INVALID_HEIGHT || liquid.Level - pz < MinDepth)
        return false;
    task.wadeLooked = true;
    auto inWater = [&](G3D::Vector3 const& p)
    {
        return map->IsInWater(player->GetPhaseMask(), p.x, p.y, WaterProbeZ(map, p.x, p.y, p.z), player->GetCollisionHeight());
    };
    // A walk to a place in this water (a diver's objective) stays in it.
    constexpr float WaterGoalYards = 400.0f;
    float const goalYards = Dist2d(px, py, x, y);
    if (goalYards > 5.0f && goalYards <= WaterGoalYards && inWater(G3D::Vector3(x, y, z)))
        return false;
    // A point of the path on dry ground: ground right under it, and no water over that ground. (Not "a point out of
    // the water": at the canal's edge the core puts a point 3 yd over the water, between its floor and the walkway.)
    auto ashore = [&](G3D::Vector3 const& p)
    {
        float const ground = map->GetHeight(player->GetPhaseMask(), p.x, p.y, p.z + 1.5f, true, 4.0f);
        if (ground <= INVALID_HEIGHT || std::fabs(ground - p.z) > 1.5f)
            return false;
        LiquidData const there = map->GetLiquidData(player->GetPhaseMask(), p.x, p.y, ground + 0.3f, player->GetCollisionHeight(), {});
        return there.Level <= INVALID_HEIGHT || there.Level < ground + 0.5f;
    };
    // Where a path out of the water reaches the shore: the index of its first point on dry ground from which it stays
    // dry for DryYards (or to its end), or none within MaxSwimYards. (A step in the canal's bend is dry ground for 3 yd,
    // and the path goes on in the water.)
    constexpr float DryYards = 10.0f;
    auto shoreOf = [&](Movement::PointsArray const& points, float& swum)
    {
        swum = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            swum += (points[i] - points[i - 1]).length();
            if (swum > MaxSwimYards)
                return std::size_t(0);
            if (!ashore(points[i]))
                continue;
            float dry = 0.0f;
            std::size_t j = i + 1;
            for (; j < points.size() && dry < DryYards; ++j)
            {
                if (!ashore(points[j]))
                    break;
                dry += (points[j] - points[j - 1]).length();
            }
            if (dry >= DryYards || j >= points.size())
                return i;
        }
        return std::size_t(0);
    };
    // The goals: the walk's own destination, and the nearest nodes of the road map (a far destination's tile may not
    // be loaded: the path finder then has only a straight line).
    std::vector<G3D::Vector3> goals{ G3D::Vector3(x, y, z) };
    float minDistance = 20.0f;
    for (int i = 0; i < NodesAsked; ++i)
    {
        RoutePoint node;
        std::string name;
        if (!sRoadMap.FindNearestNode(player->GetMapId(), px, py, minDistance, MaxSwimYards * 2.0f, node, name))
            break;
        minDistance = Dist2d(px, py, node.x, node.y) + 10.0f;
        goals.emplace_back(node.x, node.y, node.z);
    }
    // (The path is asked from a hair over the surface: from under it Detour takes the floor's polygon below, which the
    // point stands over within climbing height, before the water's above.)
    float const surfaceZ = liquid.Level + 0.3f;
    // First the floor's own paths: one whole path to a goal on dry ground and the floor is no pocket, the walk lacked a
    // whole path for another reason (its destination). Nothing to do and nothing to say: in round 230 a wading bot
    // wrote "none from the surface leads out" about every five minutes in ordinary lakes, its floor reaching 3 or 4 of
    // the road nodes asked. (A goal in the water, a node on the canal's floor itself, says nothing about the way out.)
    std::vector<bool> reached(goals.size(), false);
    uint32 fromFloor = 0;
    for (std::size_t i = 0; i < goals.size(); ++i)
    {
        PathGenerator own(player);
        own.CalculatePath(goals[i].x, goals[i].y, goals[i].z, false);
        if (own.GetPathType() != PATHFIND_NORMAL)
            continue;
        reached[i] = true;
        ++fromFloor;
        if (!inWater(goals[i]))
            return false;
    }
    for (std::size_t i = 0; i < goals.size(); ++i)
    {
        // One the floor has no whole path to and the surface has is the floor's pocket.
        if (reached[i])
            continue;
        G3D::Vector3 const& goal = goals[i];
        float swum = 0.0f;
        PathGenerator surface(player);
        constexpr uint32 SurfaceBadFlags = PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT;
        // In lakes deeper than 7 yd, PathGenerator sets PATHFIND_INCOMPLETE | PATHFIND_FARFROMPOLY_START even when the
        // path reaches dry shore; accept incomplete/far-from-poly paths as long as shoreOf finds genuine dry ground.
        if (!surface.CalculatePath(px, py, surfaceZ, goal.x, goal.y, goal.z, false) ||
            (surface.GetPathType() & SurfaceBadFlags))
            continue;
        Movement::PointsArray const& points = surface.GetPath();
        std::size_t const shore = shoreOf(points, swum);
        if (!shore)
            continue;
        // Keep the single MoveSplinePath span well under appendPackXYZ's +/-256 yd midpoint limit.
        if (std::fabs(points[shore].x - px) > 180.0f || std::fabs(points[shore].y - py) > 180.0f)
            continue;
        // On to a few yards beyond the shore, along the path; lift underwater pre-shore waypoints to the surface so a
        // deep-lake path does not plunge down to the lakebed.
        Movement::PointsArray way;
        way.reserve(shore + 8);
        way.emplace_back(px, py, pz);
        for (std::size_t k = 1; k <= shore; ++k)
        {
            G3D::Vector3 pt = points[k];
            if (k < shore)
            {
                float const ptSurf = SwimSurface(player, pt.x, pt.y);
                if (ptSurf > INVALID_HEIGHT && pt.z < ptSurf - 1.5f &&
                    map->isInLineOfSight(way.back().x, way.back().y, way.back().z + 0.5f, pt.x, pt.y, ptSurf - 0.35f,
                        player->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                    pt.z = ptSurf - 0.85f;
            }
            way.push_back(pt);
        }
        float beyond = 0.0f;
        for (std::size_t k = shore + 1; k < points.size() && beyond < BeyondShoreYards; ++k)
        {
            if (std::fabs(points[k].x - px) > 195.0f || std::fabs(points[k].y - py) > 195.0f)
                break;
            beyond += (points[k] - points[k - 1]).length();
            way.push_back(points[k]);
        }
        if (way.size() < 3)
            continue;
        if (BotDriver::GetRpgState(player) != RpgState::Rest)
            BotDriver::Rest(player);
        player->GetMotionMaster()->Clear();
        player->GetMotionMaster()->MoveSplinePath(&way, FORCED_MOVEMENT_RUN);
        float const yards = swum + beyond;
        uint32 const now = std::max<uint32>(getMSTime(), 1);
        task.wadeUntil = now + uint32(yards / 3.0f * float(IN_MILLISECONDS)) + 10 * IN_MILLISECONDS;
        task.walkX = task.walkY = 0.0f; // the walk is set again from the shore
        BotDriver::PauseAI(player, 3 * IN_MILLISECONDS);
        LOG_INFO(ActivityLog, "activity: {} stands on a floor {:.1f} yd under the water at ({:.0f}, {:.0f}, {:.0f}) map {} that leads "
            "nowhere ({}): it swims out along the surface, {:.0f} yd to the shore at ({:.0f}, {:.0f}, {:.0f})", player->GetName(),
            liquid.Level - pz, px, py, pz, player->GetMapId(), why, swum, points[shore].x, points[shore].y, points[shore].z);
        return true;
    }
    LOG_INFO(ActivityLog, "activity: {} stands {:.1f} yd under the water at ({:.0f}, {:.0f}, {:.0f}) map {} with no whole path from there "
        "({}), and none from the surface leads out within {:.0f} yd ({} goals asked, {} of them reached from where it stands)",
        player->GetName(), liquid.Level - pz, px, py, pz, player->GetMapId(), why, MaxSwimYards, uint32(goals.size()), fromFloor);
    return false;
}

bool OrderService::LiftLanding(Player* player, BotTask& task, float stopX, float stopY, float stopZ, bool quiet)
{
    // A lift's stop is the platform's own place: over its empty shaft while the platform is at the other stop. The walk
    // to the upper stop of Freewind Post's lift went to the shaft's floor 130 yd below (its only ground there), the
    // ground guard refused it, and the guild leader stood on the mesa 15 yd from the lift (2026-11-25). The bot walks to
    // the landing beside the stop instead: ground at the stop's height (the map and the world's models, not the
    // platform) 4 to 14 yd from it, the nearest with a way from the bot.
    if (task.liftLandLooked && std::fabs(task.liftLandForX - stopX) + std::fabs(task.liftLandForY - stopY) +
        std::fabs(task.liftLandForZ - stopZ) < 1.0f)
        return task.liftLandOk;
    task.liftLandOk = false;
    task.liftLandLooked = true;
    task.liftLandForX = stopX;
    task.liftLandForY = stopY;
    task.liftLandForZ = stopZ;
    Map* map = player->GetMap();
    if (!map)
        return false;
    struct Candidate
    {
        float x, y, z, score;
    };
    std::vector<Candidate> candidates;
    constexpr int Directions = 16;
    for (float ring = 4.0f; ring <= 14.0f; ring += 2.0f)
        for (int i = 0; i < Directions; ++i)
        {
            float const angle = float(i) * 2.0f * float(M_PI) / float(Directions);
            float const x = stopX + ring * std::cos(angle);
            float const y = stopY + ring * std::sin(angle);
            float const ground = map->GetHeight(x, y, stopZ + 3.0f, true, 6.0f);
            if (ground <= INVALID_HEIGHT || std::fabs(ground - stopZ) > 4.0f)
                continue;
            candidates.push_back({ x, y, ground, ring + 0.05f * player->GetExactDist2d(x, y) });
        }
    std::sort(candidates.begin(), candidates.end(), [](Candidate const& a, Candidate const& b) { return a.score < b.score; });
    constexpr std::size_t MaxPaths = 8;
    for (std::size_t i = 0; i < candidates.size() && i < MaxPaths; ++i)
    {
        Candidate const& c = candidates[i];
        if (!PathEndsAt(player, c.x, c.y, c.z))
            continue;
        task.liftLandOk = true;
        task.liftLandX = c.x;
        task.liftLandY = c.y;
        task.liftLandZ = c.z;
        if (!quiet)
            LOG_INFO(ActivityLog, "activity: {} walks to the landing at ({:.0f}, {:.0f}, {:.0f}) beside the lift's stop at ({:.0f}, {:.0f}, "
            "{:.0f}), {:.0f} yd from it", player->GetName(), c.x, c.y, c.z, stopX, stopY, stopZ, std::hypot(c.x - stopX, c.y - stopY));
        return true;
    }
    return false;
}

bool OrderService::StepStrayLiftPassenger(Player* player, BotRuntime& rt, Transport* platform)
{
    // The planner waits out anything a bot rides, and a passenger of a lift without a ride of its own was waited out for
    // good: Mojowind entered the world on the Mesa Elevator of Freewind Post after a restart during its ride and stood
    // there from 18:28 to past 19:22, "task none", moved 0 yd; Ashmire stood on it half an hour after it had followed its
    // leader onto it (2026-11-25). It gets off at the platform's next stop, onto the landing beside it.
    constexpr float NearYards = 12.0f;         // farther from its platform: it walked off it without leaving it
    constexpr float StillYards = 0.1f;         // the platform stands at a stop while its height changes less than this ..
    constexpr uint32 StillMs = 1500;           // .. for this long
    constexpr uint32 GiveUpMs = 2 * MINUTE * IN_MILLISECONDS;
    uint32 const now = getMSTime();
    float const x = player->GetPositionX(), y = player->GetPositionY(), z = player->GetPositionZ();
    if (!rt.strayLiftSince)
    {
        rt.strayLiftSince = now;
        rt.strayLiftStillSince = now;
        rt.strayLiftZ = platform->GetPositionZ();
        rt.strayLiftStayZ = -100000.0f;
        LOG_INFO(ActivityLog, "activity: {} is a passenger of the lift {} without a ride of its own at ({:.0f}, {:.0f}, {:.0f}) (task {}): "
            "it gets off at the platform's next stop", player->GetName(), platform->GetName(), x, y, z, ToString(rt.task.kind));
    }
    auto done = [&]()
    {
        rt.strayLiftSince = 0;
        rt.hasLastPosition = false;
        rt.strandSince = 0;
        return true;
    };

    // Away from its platform (it walked off it without leaving it: every ride carries it up and down through the rock,
    // Thunder Bluff 2026-11-24), or no stop in two minutes: off the lift where it stands, on the ground under it or above
    // it when the rides took it into the rock.
    if (player->GetExactDist2d(platform) > NearYards || now - rt.strayLiftSince > GiveUpMs)
    {
        BotDriver::LeaveTransport(player);
        float ground = player->GetMap()->GetHeight(player->GetPhaseMask(), x, y, z + 2.0f, true, 30.0f);
        if (ground <= INVALID_HEIGHT || z - ground > 30.0f)
            ground = player->GetMap()->GetHeight(player->GetPhaseMask(), x, y, z + 80.0f, true, 100.0f);
        LOG_INFO(ActivityLog, "activity: {} is a passenger of the lift {} {:.0f} yd away from it at ({:.0f}, {:.0f}, {:.0f}) (task {}, "
            "lift step {}): it is taken off the lift{}", player->GetName(), platform->GetName(), player->GetExactDist2d(platform), x, y, z,
            ToString(rt.task.kind), uint32(rt.task.liftAt), ground > INVALID_HEIGHT && std::fabs(ground - z) > 1.0f ?
            Acore::StringFormat(" and stands on the ground at height {:.0f}", ground) : std::string());
        if (ground > INVALID_HEIGHT && std::fabs(ground - z) > 1.0f)
            player->NearTeleportTo(x, y, ground + 0.5f, player->GetOrientation());
        return done();
    }

    if (std::fabs(platform->GetPositionZ() - rt.strayLiftZ) > StillYards)
    {
        rt.strayLiftZ = platform->GetPositionZ();
        rt.strayLiftStillSince = now;
    }
    BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
    rt.why = Acore::StringFormat("Riding the lift {}", platform->GetName());
    if (now - rt.strayLiftStillSince < StillMs || player->IsBeingTeleported())
        return true;

    // A stop no walk leads from is no place to get off: the Scaffold Cars of the Searing Gorge stop at height 193 beside a
    // ledge no way leaves, and Caelithra, on the car after a restart, was put there and rescued (2026-12-03, L2). It
    // rides on to the next stop (the two minutes above still hold).
    float const stopZ = std::fabs(z - platform->GetPositionZ()) > 4.0f ? platform->GetPositionZ() : z;
    if (sRoadMap.IsLiftStopWithoutWalk(player->GetMapId(), platform->GetPositionX(), platform->GetPositionY(), stopZ))
    {
        if (std::fabs(rt.strayLiftStayZ - platform->GetPositionZ()) > 1.0f)
        {
            rt.strayLiftStayZ = platform->GetPositionZ();
            LOG_INFO(ActivityLog, "activity: {} stays on the lift {} at its stop at height {:.0f}: no walk leads from that stop",
                player->GetName(), platform->GetName(), platform->GetPositionZ());
        }
        return true;
    }

    // At a stop: onto the landing beside it, at the height the platform carries it at (its own position is not its
    // floor: the lifts of Thunder Bluff have it 8 yd above), else at the platform's (Ashmire was carried 24 yd under the
    // lower stop of the Mesa Elevator, its place on the platform taken where it boarded).
    BotTask look;
    bool landing = LiftLanding(player, look, platform->GetPositionX(), platform->GetPositionY(), z, true);
    if (!landing && std::fabs(z - platform->GetPositionZ()) > 4.0f)
        landing = LiftLanding(player, look, platform->GetPositionX(), platform->GetPositionY(), platform->GetPositionZ(), true);
    float lx = landing ? look.liftLandX : x, ly = landing ? look.liftLandY : y, lz = landing ? look.liftLandZ : z;
    if (!landing)
        SnapToNavmesh(player, player->GetMapId(), lx, ly, lz);
    BotDriver::LeaveTransport(player);
    BotDriver::Hop(player, lx, ly, lz + 0.5f);
    LOG_INFO(ActivityLog, "activity: {} gets off the lift {} at its stop at height {:.0f} after {} s: onto {} at ({:.0f}, {:.0f}, {:.0f})",
        player->GetName(), platform->GetName(), platform->GetPositionZ(), (now - rt.strayLiftSince) / IN_MILLISECONDS,
        landing ? "the landing beside it" : "the walkable ground nearest to it", lx, ly, lz);
    return done();
}

bool OrderService::StepLift(Player* player, BotRuntime& rt)
{
    BotTask& task = rt.task;
    if (!task.liftAt)
        return false;
    // A lift comes round within a minute or two; a ride takes less than one.
    constexpr uint32 LiftWaitMs = 150 * IN_MILLISECONDS;
    constexpr uint32 LiftRideMs = 90 * IN_MILLISECONDS;
    // The platform stands at a stop while it is this close to the stop's height (the stops are its own positions there).
    constexpr float StopHeight = 1.0f;
    constexpr float PlatformYards = 15.0f;
    uint32 const now = getMSTime();
    auto giveUp = [&](std::string const& why)
    {
        LOG_INFO(ActivityLog, "activity: {} gives up its ride on the lift at ({:.0f}, {:.0f}, {:.0f}): {}; the rest of the walk "
            "without the road map", player->GetName(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), why);
        if (player->GetTransport())
            BotDriver::LeaveTransport(player);
        task.liftAt = 0;
        task.liftRiding = false;
        task.liftGuid.Clear();
        task.route.found = false;
        task.routeBlocked = true;
        return false;
    };
    if (task.liftAt >= task.route.points.size() || player->GetMapId() != task.route.mapId)
        return giveUp("its route changed");
    RoutePoint const& from = task.route.points[task.liftAt - 1];

    // The platform: a static transport of the map (they are not stored in the grid: a grid search does not find them).
    Transport* platform = nullptr;
    float best = PlatformYards;
    for (Transport* one : player->GetMap()->GetAllTransports())
    {
        if (!one || !one->IsInWorld() || one->GetEntry() != task.liftEntry)
            continue;
        if (task.liftGuid ? one->GetGUID() == task.liftGuid :
            Dist2d(one->GetPositionX(), one->GetPositionY(), from.x, from.y) < best)
        {
            best = Dist2d(one->GetPositionX(), one->GetPositionY(), from.x, from.y);
            platform = one;
            if (task.liftGuid)
                break;
        }
    }
    if (!platform)
        return giveUp("no platform of it in sight");
    task.liftGuid = platform->GetGUID();
    GameObject* lift = platform;

    // The AI does nothing while the bot waits at the stop or rides (no walk off the platform).
    BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
    if (player->GetTransport() == platform)
    {
        if (!task.liftRiding)
        {
            task.liftRiding = true;
            task.liftSince = now;
        }
        if (std::fabs(lift->GetPositionZ() - task.liftToZ) <= StopHeight)
        {
            // At the other stop: off the platform onto the landing, a step along the route beyond the stop (the platform
            // hangs beside the landing, off the walkable ground: from Thunder Bluff's lift the next walk "started far
            // from the navmesh"), at the height the platform carried it to.
            float x = player->GetPositionX(), y = player->GetPositionY(), z = player->GetPositionZ();
            constexpr float LandingMin = 5.0f, LandingMax = 20.0f;
            std::vector<RoutePoint> const& points = task.route.points;
            for (std::size_t i = task.liftAt + 1; i < points.size(); ++i)
            {
                float const off = Dist2d(points[i].x, points[i].y, task.liftToX, task.liftToY);
                if (off > LandingMax)
                    break;
                if (off < LandingMin)
                    continue;
                float const ground = player->GetMap()->GetHeight(player->GetPhaseMask(), points[i].x, points[i].y,
                    std::max(points[i].z, z) + 3.0f, true, 12.0f);
                if (ground > INVALID_HEIGHT)
                {
                    x = points[i].x;
                    y = points[i].y;
                    z = ground;
                }
                break;
            }
            SnapToNavmesh(player, player->GetMapId(), x, y, z);
            BotDriver::LeaveTransport(player);
            BotDriver::Hop(player, x, y, z + 0.5f);
            LOG_INFO(ActivityLog, "activity: {} rode the lift {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}) in {} s",
                player->GetName(), lift->GetName(), from.x, from.y, from.z, x, y, z, (now - task.liftSince) / IN_MILLISECONDS);
            task.routeIndex = task.liftAt;
            task.routeTarget = -1;
            task.lastAssert = 0;
            task.walkX = task.walkY = 0.0f;
            task.liftAt = 0;
            task.liftRiding = false;
            task.liftGuid.Clear();
            return false;
        }
        if (now - task.liftSince > LiftRideMs)
            return giveUp("the ride does not end");
        rt.why = Acore::StringFormat("Riding the lift {}", lift->GetName());
        return true;
    }
    if (task.liftRiding)
        return giveUp("it came off the platform during the ride");

    if (!task.liftSince)
        task.liftSince = now;
    if (now - task.liftSince > LiftWaitMs)
        return giveUp(Acore::StringFormat("the platform did not come in {} s", LiftWaitMs / IN_MILLISECONDS));
    rt.why = Acore::StringFormat("Waiting for the lift {}", lift->GetName());
    // The platform stands at this stop: onto it (a hop, as onto a ship's deck), and once the bot stands there it becomes
    // its passenger (it carries the bot; StaticTransport moves its passengers). The teleport of the hop would take a
    // passenger off its transport, so the two are a tick apart.
    if (std::fabs(lift->GetPositionZ() - from.z) <= StopHeight &&
        Dist2d(lift->GetPositionX(), lift->GetPositionY(), from.x, from.y) <= StopHeight + 2.0f && !player->IsBeingTeleported())
    {
        // (The platform's position is not its floor: the lifts of Thunder Bluff have it 8 yd above. The floor is where
        // the bot stands at the stop, the platform's or the ground under it.)
        if (Dist2d(player, lift->GetPositionX(), lift->GetPositionY()) <= 2.0f)
        {
            platform->AddPassenger(player, true);
            task.liftRiding = true;
            task.liftSince = now;
            LOG_INFO(ActivityLog, "activity: {} steps onto the lift {} at ({:.0f}, {:.0f}, {:.0f}) for the stop at height {:.0f}",
                player->GetName(), lift->GetName(), from.x, from.y, from.z, task.liftToZ);
        }
        else
        {
            float floor = player->GetMap()->GetHeight(player->GetPhaseMask(), lift->GetPositionX(), lift->GetPositionY(),
                player->GetPositionZ() + 3.0f, true, 12.0f);
            if (floor <= INVALID_HEIGHT)
                floor = player->GetPositionZ();
            BotDriver::Hop(player, lift->GetPositionX(), lift->GetPositionY(), floor + 0.3f);
        }
        return true;
    }
    // Not at the stop (a fight pushed it away): back to it, to the landing beside it when it has one (the stop itself is
    // over the shaft while the platform is away).
    bool const landing = LiftLanding(player, task, from.x, from.y, from.z);
    float const waitX = landing ? task.liftLandX : from.x;
    float const waitY = landing ? task.liftLandY : from.y;
    float const waitZ = landing ? task.liftLandZ : player->GetPositionZ();
    // Over the shaft with the platform gone: the hop onto it came as it left (the window above is a yard of its way), and
    // the bot stood in the air at the stop until a rescue (Bullhide at the upper stop of Thunder Bluff's Mesa Elevator,
    // 32 yd above the platform, 2026-11-27). Back onto the landing, where it waits for the next one.
    if (landing && !player->GetTransport() && Dist2d(player, from.x, from.y) <= 3.0f && Dist2d(player, waitX, waitY) > 1.5f)
    {
        constexpr float FloorYards = 3.0f;
        float const below = player->GetMap()->GetHeight(player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ() + 1.0f, true, FloorYards + 1.0f);
        if (below <= INVALID_HEIGHT || player->GetPositionZ() - below > FloorYards)
        {
            LOG_INFO(ActivityLog, "activity: {} stands over the shaft of the lift {} at ({:.0f}, {:.0f}, {:.0f}) with the platform "
                "gone: back onto the landing at ({:.0f}, {:.0f}, {:.0f})", player->GetName(), lift->GetName(), player->GetPositionX(),
                player->GetPositionY(), player->GetPositionZ(), waitX, waitY, waitZ);
            BotDriver::Hop(player, waitX, waitY, waitZ + 0.3f);
            return true;
        }
    }
    if (Dist2d(player, waitX, waitY) > 3.0f && Dist2d(player, from.x, from.y) > 3.0f && now - task.lastAssert >= AssertGapMs)
    {
        BotDriver::GoTo(player, player->GetMapId(), waitX, waitY, waitZ, false);
        task.lastAssert = now;
    }
    else if (player->isMoving() && (Dist2d(player, waitX, waitY) <= 3.0f || Dist2d(player, from.x, from.y) <= 3.0f))
        player->StopMoving();
    return true;
}

bool OrderService::ViaDungeonPath(Player* player, BotRuntime& rt, float& x, float& y, float& z)
{
    // (Shadowfang Keep, 2026-11-24: the way from the entrance to Odo the Blindwatcher, 23 yd above it, is 620 yd through
    // the courtyard and the stables; the core's path ended below Odo, and the group was put on his floor by a teleport.
    // the owner: [quote left out].)
    // Open-world navmesh walks (task.openWay) ride at up to 16 yd/s on epic mounts: using dungeon-scale 35 yd / 10 yd
    // steps caused a full stop every ~2 s. Scale lookahead and early-advance thresholds for cities and open terrain so
    // each leg splices seamlessly ~3.5 s before arrival.
    BotTask& task = rt.task;
    Map* map = player->GetMap();
    if (!map || (!map->IsDungeon() && !task.openWay) || player->GetTransport() || player->IsInFlight())
    {
        task.navActive = false;
        return false;
    }
    bool const openWorld = !map->IsDungeon();
    bool inCity = false;
    bool inCave = false;
    if (openWorld)
    {
        uint32 const areaId = map->GetAreaId(player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
        if (AreaTableEntry const* area = areaId ? sAreaTableStore.LookupEntry(areaId) : nullptr)
            inCity = (area->flags & (AREA_FLAG_CAPITAL | AREA_FLAG_SLAVE_CAPITAL | AREA_FLAG_SLAVE_CAPITAL2 | AREA_FLAG_SANCTUARY)) != 0;
        if (!inCity)
            inCave = IsUnderRoof(map, player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), 6.0f);
    }
    bool const tightCorridor = !openWorld || inCave;
    bool const mounted = player->IsMounted();
    // Underground open-world tunnels (e.g. Silithus Hive'Regal) wind tightly like dungeons: open-world 90-130 yd
    // lookahead skips across hairpin turns through solid rock walls and causes heading-reversal oscillations.
    float const aheadYards = inCave ? 24.0f : (!openWorld ? 35.0f : (inCity ? 65.0f : (mounted ? 130.0f : 90.0f)));
    float const nearYards  = tightCorridor ? 10.0f : (inCity ? 14.0f : (mounted ? 20.0f : 16.0f));
    float const nextYards  = tightCorridor ? 10.0f : (inCity ? 28.0f : (mounted ? 55.0f : 35.0f));
    uint32 const refreshMs = inCave ? 4 * IN_MILLISECONDS : (!openWorld ? 5 * IN_MILLISECONDS : (inCity ? 6 * IN_MILLISECONDS : 8 * IN_MILLISECONDS));
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    // A point a few yards off that nothing brings the bot to (the rule is below, at the way's next point): the same for
    // a destination this near. The run's stretches give the top of a drop 4.7 yd away as the destination, which NewRpg
    // walked to from where the leader floated at the pool's edge without a yard for eight minutes (Blackfathom Deeps,
    // Ghamoo-ra, 2026-11-25, after the rule for the way's next point was in).
    // On multi-deck dungeons (e.g. Deadmines pirate ship), a destination > 4 yd above/below without LOS is on another
    // deck and must keep using ViaDungeonPath up the ramp rather than handing off directly (F-67).
    if (player->GetExactDist(x, y, z) <= nearYards &&
        (std::fabs(player->GetPositionZ() - z) <= 4.0f || player->IsWithinLOS(x, y, z + 1.0f)))
    {
        task.navActive = false;
        if (map->IsDungeon() && !player->IsInCombat() && !rt.rest.active && std::fabs(player->GetPositionZ() - z) <= 8.0f &&
            (std::fabs(player->GetPositionZ() - z) <= 3.5f || player->IsWithinLOS(x, y, z + 1.0f)) &&
            player->GetExactDist(x, y, z) > 2.0f)
        {
            if (!task.navStillSince || Dist2d(player, task.navStillX, task.navStillY) > 1.0f)
            {
                task.navStillSince = now;
                task.navStillX = player->GetPositionX();
                task.navStillY = player->GetPositionY();
            }
            else if (getMSTimeDiff(task.navStillSince, now) >= 6 * IN_MILLISECONDS)
            {
                LOG_INFO(ActivityLog, "activity: {} does not get to ({:.0f}, {:.0f}, {:.0f}) in {}, {:.0f} yd away, in {} s: it goes there straight",
                    player->GetName(), x, y, z, map->GetMapName(), player->GetExactDist(x, y, z), getMSTimeDiff(task.navStillSince, now) / IN_MILLISECONDS);
                task.navStillSince = now;
                BotDriver::Rest(player);
                BotDriver::PauseAI(player, 3 * IN_MILLISECONDS);
                if (player->IsNonMeleeSpellCast(false))
                    player->InterruptNonMeleeSpells(false);
                MoveStraightTo(player, x, y, z);
                return true;
            }
        }
        else
            task.navStillSince = 0;
        return false;
    }
    // A drop or swim under way: on to its landing, nothing planned anew meanwhile (DropDown).
    // Finish all the way onto the landing polygon (<= 0.75 yd while moving) so bots do not stop 1.7 yd short on a
    // shore sliver belonging to the previous navmesh island (Blackfathom Deeps swim ping-pong, F-84).
    if (rt.dropUntil && now < rt.dropUntil)
    {
        float const toDrop = player->GetExactDist(rt.dropX, rt.dropY, rt.dropZ);
        bool const splineActive = player->isMoving() && !player->movespline->Finalized();
        if (toDrop > 0.75f && (splineActive || toDrop > 2.0f))
        {
            KeepDropMoving(player, rt);
            return true;
        }
        rt.dropUntil = 0;
    }
    else if (rt.dropUntil)
        DropDone(player, rt);
    // A walk along the navmesh's surface under way (below): nothing else moves it meanwhile.
    if (task.navSplineUntil)
    {
        if (now < task.navSplineUntil && !player->movespline->Finalized() && !player->IsInCombat() && player->IsAlive())
        {
            BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
            return true;
        }
        task.navSplineUntil = 0;
    }
    bool const sameGoal = task.navActive && std::fabs(task.navToX - x) + std::fabs(task.navToY - y) + std::fabs(task.navToZ - z) < 3.0f;
    // Also refresh immediately if the bot is directly above/below an intermediate ramp/tower waypoint on a different
    // floor (e.g. Searing Gorge sentry towers, Q3463), otherwise OwnStep repeatedly tries to walk straight through the
    // ceiling for refreshMs and trips task.noWay.
    bool const staleOverhead = !task.navDrop && player->GetExactDist2d(task.navX, task.navY) <= 12.0f &&
        std::fabs(player->GetPositionZ() - task.navZ) > 3.5f;
    if (!sameGoal || getMSTimeDiff(task.navAt, now) >= refreshMs || staleOverhead ||
        (!task.navDrop && player->GetExactDist(task.navX, task.navY, task.navZ) <= nextYards &&
            std::fabs(player->GetPositionZ() - task.navZ) <= 3.5f))
    {
        NavPoint point, top;
        float length = 0.0f;
        float fromX, fromY, fromZ;
        bool const fromLanding = NavFrom(player, rt, fromX, fromY, fromZ);
        bool gotPoint = false;
        // For open-world walks to dry destinations (task.openWay), follow NAV_GROUND-only FindDryWay first so
        // ViaDungeonPath and go()'s PathCutsDeepWater dry-bridge steering always agree on the same dry bridge instead
        // of pulling in opposite directions every refreshMs (8 s) along a riverbank (F-82).
        if (openWorld && !IsSwimming(player))
        {
            float const targetSurf = SwimSurface(player, x, y);
            bool const destDry = targetSurf <= INVALID_HEIGHT || z >= targetSurf - 0.25f;
            if (destDry)
            {
                std::vector<NavPoint> dryCorners;
                float dryLen = 0.0f;
                if (sDungeonNav.FindDryWay(player->GetMapId(), fromX, fromY, fromZ, x, y, z, dryCorners, &dryLen) &&
                    dryCorners.size() >= 2)
                {
                    length = dryLen;
                    point = dryCorners.back();
                    float walked = 0.0f;
                    for (std::size_t i = 1; i < dryCorners.size(); ++i)
                    {
                        float const seg = std::sqrt(
                            (dryCorners[i].x - dryCorners[i - 1].x) * (dryCorners[i].x - dryCorners[i - 1].x) +
                            (dryCorners[i].y - dryCorners[i - 1].y) * (dryCorners[i].y - dryCorners[i - 1].y) +
                            (dryCorners[i].z - dryCorners[i - 1].z) * (dryCorners[i].z - dryCorners[i - 1].z));
                        if (walked + seg >= aheadYards && seg > 0.1f)
                        {
                            float const t = (aheadYards - walked) / seg;
                            point.x = dryCorners[i - 1].x + (dryCorners[i].x - dryCorners[i - 1].x) * t;
                            point.y = dryCorners[i - 1].y + (dryCorners[i].y - dryCorners[i - 1].y) * t;
                            point.z = dryCorners[i - 1].z + (dryCorners[i].z - dryCorners[i - 1].z) * t;
                            point.drop = false;
                            point.swim = false;
                            break;
                        }
                        walked += seg;
                    }
                    gotPoint = true;
                }
            }
        }
        if (!gotPoint && !sDungeonNav.PointAlong(player->GetMapId(), fromX, fromY, fromZ, x, y, z, aheadYards, point, &length, &top, map))
        {
            task.navActive = false;
            if (!map->IsDungeon())
                task.openWay = false;
            return false;
        }
        if (fromLanding && !point.drop && player->GetPositionZ() - fromZ > 2.5f && !player->IsInCombat())
        {
            SwimAlong(player, rt, point.x, point.y, point.z);
            task.navActive = false;
            return true;
        }
        // (A line when the way winds: it is not the straight line the walk would have taken.)
        if ((!task.navActive || !sameGoal) && length > 1.3f * player->GetExactDist(x, y, z) + 20.0f)
            LOG_INFO(ActivityLog, "activity: {} walks the navmesh's way to ({:.0f}, {:.0f}, {:.0f}) in {}: {:.0f} yd ({:.0f} yd straight)",
                player->GetName(), x, y, z, map->GetMapName(), length, player->GetExactDist(x, y, z));
        task.navActive = true;
        task.navAt = now;
        task.navLeft = length;
        task.navDrop = point.drop;
        task.navSwim = point.swim;
        task.navX = point.drop ? top.x : point.x;
        task.navY = point.drop ? top.y : point.y;
        task.navZ = point.drop ? top.z : point.z;
        task.navLandX = point.x;
        task.navLandY = point.y;
        task.navLandZ = point.z;
        task.navToX = x;
        task.navToY = y;
        task.navToZ = z;
    }
    // The core's path finder has no way to the next point where the dungeon's navmesh has one: the owner's group stood twelve
    // minutes at the top of the ramp down to Highlord Omokk in Lower Blackrock Spire, every walk refused as "shortcut + no
    // path" (no polygon found for its start or end by the core's query of that instance), while the navmesh had a way of
    // 91 yd and a fresh instance's path finder found it, 2026-11-25. After a refused walk the bot walks the straight leg
    // to the next point along the navmesh's surface itself (a spline over points on it, no path finder).
    constexpr float SurfaceStepYards = 6.0f;
    constexpr uint32 SurfaceRefusalWindowMs = 30 * IN_MILLISECONDS;
    // ... and also when the bot gets no nearer to the next point for a while, refused or not: where the core's path finder
    // has no way, mod-playerbots' long walk (NewRpg's MoveFarTo) samples points in a cone towards the goal and then walks to
    // a random point near by, again and again. The owner's group in Scholomance, 2026-11-25 (23:53 to 00:02, [quote left out]): its tank walked 1611 yd in five minutes with 19 turns back and came 35 yd on,
    // then 1770 yd with 34, its walk to its place in Jandice Barov's room refused once and then handed to that walk, until
    // the room's ten minutes ran out.
    // Note: StepDungeonWay shifts its intermediate waypoint (x, y, z) every AssertMs/refreshMs (5 s), which previously
    // reset task.navBestAt before SurfaceStallMs (8 s) could fire while a tank paced back and forth on Shadowfang Keep's
    // stairs (790 yd walked, 15 turns back). Track net 3D displacement from an anchor inside dungeons too so pacing in
    // place on stairs reliably triggers the navmesh MoveSplinePath fallback after 7 s.
    constexpr uint32 SurfaceStallMs = 8 * IN_MILLISECONDS;
    constexpr float SurfaceStallGain = 3.0f;
    struct DungeonProgress
    {
        uint32 mapId = 0;
        float anchorX = 0.0f, anchorY = 0.0f, anchorZ = 0.0f;
        uint32 anchorAt = 0;
    };
    static std::unordered_map<ObjectGuid, DungeonProgress> sDungeonProgress;
    static std::unordered_map<ObjectGuid, float> sNavBestForZ;
    static std::unordered_map<ObjectGuid, float> sNavSplineZ;
    bool stalled = false;
    uint32 stallMs = 0;
    if (task.navActive && !task.navDrop)
    {
        float const toPoint = player->GetExactDist(task.navX, task.navY, task.navZ);
        auto const bestZIt = sNavBestForZ.find(player->GetGUID());
        bool const samePoint = bestZIt != sNavBestForZ.end() &&
            std::fabs(task.navBestForX - task.navX) + std::fabs(task.navBestForY - task.navY) + std::fabs(bestZIt->second - task.navZ) < 1.0f;
        // Capture PauseStuck/busy reset before task.navBestAt is refreshed so sDungeonProgress resets cleanly too (F-66).
        bool const navReset = !task.navBestAt;
        if (!samePoint || navReset || toPoint + SurfaceStallGain < task.navBestDist || player->IsInCombat() || rt.rest.active)
        {
            task.navBestForX = task.navX;
            task.navBestForY = task.navY;
            sNavBestForZ[player->GetGUID()] = task.navZ;
            task.navBestDist = toPoint;
            task.navBestAt = now;
        }
        else if (uint32 const elapsed = getMSTimeDiff(task.navBestAt, now); elapsed >= SurfaceStallMs)
        {
            stalled = true;
            stallMs = elapsed;
        }

        if (tightCorridor)
        {
            DungeonProgress& prog = sDungeonProgress[player->GetGUID()];
            float const px = player->GetPositionX(), py = player->GetPositionY(), pz = player->GetPositionZ();
            constexpr float DungeonNetMoveYards = 10.0f;
            constexpr uint32 DungeonPaceStallMs = 7 * IN_MILLISECONDS;
            if (prog.mapId != player->GetMapId() || !prog.anchorAt || navReset || player->IsInCombat() || rt.rest.active ||
                std::hypot(px - prog.anchorX, py - prog.anchorY) + std::fabs(pz - prog.anchorZ) >= DungeonNetMoveYards)
            {
                prog.mapId = player->GetMapId();
                prog.anchorX = px;
                prog.anchorY = py;
                prog.anchorZ = pz;
                prog.anchorAt = now;
            }
            else if (uint32 const elapsed = getMSTimeDiff(prog.anchorAt, now); elapsed >= DungeonPaceStallMs)
            {
                stalled = true;
                stallMs = std::max(stallMs, elapsed);
            }
        }
    }
    else if (tightCorridor)
        sDungeonProgress.erase(player->GetGUID());

    auto const splineZIt = sNavSplineZ.find(player->GetGUID());
    bool const newSplineGoal = splineZIt == sNavSplineZ.end() ||
        std::fabs(task.navSplineX - task.navX) + std::fabs(task.navSplineY - task.navY) + std::fabs(splineZIt->second - task.navZ) > 1.0f;
    if (task.navActive && !task.navDrop && !player->IsInCombat() && !rt.rest.active &&
        (player->GetExactDist(task.navX, task.navY, task.navZ) > (tightCorridor ? 8.0f : 12.0f) ||
            std::fabs(player->GetPositionZ() - task.navZ) > 3.5f) &&
        (stalled || (newSplineGoal &&
            (sGroundGuard.GetRefusals(player->GetGUID(), SurfaceRefusalWindowMs, false).count > 0 ||
             (task.navRefusedAt && getMSTimeDiff(task.navRefusedAt, now) <= SurfaceRefusalWindowMs)))))
    {
        float const stepYards = tightCorridor ? 2.5f : SurfaceStepYards;
        std::vector<NavPoint> surface;
        // Require 3D Z match too: on multi-deck ships/towers (e.g. Deadmines Juggernaut), SurfaceLine along the lower
        // deck stops directly beneath an upper-deck waypoint (Dist2d = 0.6 yd, |dZ| = 9.4 yd); without a Z check
        // reachesPoint() returned true and skipped the FindWay ramp-corner path onto the upper deck (F-67).
        auto reachesPoint = [&]()
        {
            return surface.size() >= 2 && Dist2d(surface.back().x, surface.back().y, task.navX, task.navY) <= 3.0f &&
                std::fabs(surface.back().z - task.navZ) <= 3.0f;
        };
        sDungeonNav.SurfaceLine(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), task.navX,
            task.navY, task.navZ, stepYards, surface);
        // The straight line to the next point clips a corner (a door frame, the edge of a stair): it stops short there. Then
        // the navmesh's own corners to that point, the surface walked leg by leg (Palatwo stood an hour at the top of the
        // East Garrison's stair in Blackrock Depths, (597, -64, -52), its next point 77 yd on: the straight line from there
        // clipped the stair's side 4 yd out, the way bends round it; from 6 yd beside it the same line had gone through,
        // 2026-11-26). On tight dungeon spiral stairs where a chord clips slightly, follow the navmesh funnel corners directly.
        if (!reachesPoint())
        {
            std::vector<NavPoint> corners;
            float walked = 0.0f;
            surface.clear();
            if (sDungeonNav.FindWay(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), task.navX,
                    task.navY, task.navZ, &corners, &walked, map) && corners.size() >= 2)
            {
                for (std::size_t i = 1; i < corners.size(); ++i)
                {
                    std::vector<NavPoint> leg;
                    if (sDungeonNav.SurfaceLine(player->GetMapId(), corners[i - 1].x, corners[i - 1].y, corners[i - 1].z, corners[i].x,
                            corners[i].y, corners[i].z, stepYards, leg) &&
                        Dist2d(leg.back().x, leg.back().y, corners[i].x, corners[i].y) <= 1.5f &&
                        std::fabs(leg.back().z - corners[i].z) <= 2.5f)
                    {
                        surface.insert(surface.end(), leg.begin(), leg.end());
                    }
                    else if (!corners[i].drop)
                    {
                        if (surface.empty())
                            surface.push_back(corners[i - 1]);
                        surface.push_back(corners[i]);
                    }
                    else
                    {
                        surface.clear();
                        break;
                    }
                }
            }
        }
        if (reachesPoint())
        {
            Movement::PointsArray way;
            way.emplace_back(player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
            for (NavPoint const& p : surface)
                way.emplace_back(p.x, p.y, p.z);
            float yards = 0.0f;
            for (std::size_t i = 1; i < way.size(); ++i)
                yards += (way[i] - way[i - 1]).length();
            LOG_INFO(ActivityLog, "activity: {} walks the navmesh's surface to ({:.0f}, {:.0f}, {:.0f}) in {}, {:.0f} yd: {}", player->GetName(),
                task.navX, task.navY, task.navZ, map->GetMapName(), yards, stalled ? Acore::StringFormat("it got no nearer in {} s",
                stallMs / IN_MILLISECONDS) : std::string("the path finder had no way there"));
            task.navSplineX = task.navX;
            task.navSplineY = task.navY;
            sNavSplineZ[player->GetGUID()] = task.navZ;
            task.navBestAt = now;
            if (tightCorridor)
                sDungeonProgress.erase(player->GetGUID());
            task.navSplineUntil = std::max<uint32>(now + uint32(yards / 3.0f * float(IN_MILLISECONDS)) + 5 * IN_MILLISECONDS, 1);
            BotDriver::Rest(player);
            BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
            if (player->IsNonMeleeSpellCast(false))
                player->InterruptNonMeleeSpells(false);
            player->StopMoving();
            player->GetMotionMaster()->Clear();
            player->GetMotionMaster()->MoveSplinePath(&way, FORCED_MOVEMENT_RUN);
            return true;
        }
    }
    // A next point a few yards off that nothing brings the bot to: NewRpg's walk from where it floats or stands beside
    // the navmesh has no path, and the stall rule of WalkTo waits only for points 8 yd and more away. Blackfathom Deeps,
    // 2026-11-25: the leader stood eight minutes each at Ghamoo-ra, Lady Sarevess and Old Serra'kis, 6 to 7 yd from the
    // edge its next swim began at, without a log line, and gave the boss up. After 6 s without a yard it goes there
    // straight. (Never straight through a solid deck/ceiling to another floor without LOS; F-67.)
    // Keep NearPointYards above nearYards (12 yd) so a room-camp step sitting at 12-16 yd (e.g. RFK Death Speaker
    // Jargba, 12.7 yd from roomCamp, F-86) never falls into a dead zone if SurfaceLine cannot reach within 3 yd.
    constexpr float NearPointYards = 16.0f;
    constexpr float NearPointHeight = 8.0f;
    constexpr uint32 NearStillMs = 6 * IN_MILLISECONDS;
    if (task.navActive && !player->IsInCombat() && !rt.rest.active && Dist2d(player, task.navX, task.navY) <= NearPointYards &&
        std::fabs(player->GetPositionZ() - task.navZ) <= NearPointHeight &&
        (task.navDrop || std::fabs(player->GetPositionZ() - task.navZ) <= 3.5f || player->IsWithinLOS(task.navX, task.navY, task.navZ + 1.0f)) &&
        player->GetExactDist(task.navX, task.navY, task.navZ) > 2.0f)
    {
        if (!task.navStillSince || Dist2d(player, task.navStillX, task.navStillY) > 1.0f)
        {
            task.navStillSince = now;
            task.navStillX = player->GetPositionX();
            task.navStillY = player->GetPositionY();
        }
        else if (getMSTimeDiff(task.navStillSince, now) >= NearStillMs)
        {
            LOG_INFO(ActivityLog, "activity: {} does not get to the next point of its way at ({:.0f}, {:.0f}, {:.0f}) in {}, {:.0f} yd away, in {} s: "
                "it goes there straight", player->GetName(), task.navX, task.navY, task.navZ, map->GetMapName(),
                player->GetExactDist(task.navX, task.navY, task.navZ), getMSTimeDiff(task.navStillSince, now) / IN_MILLISECONDS);
            task.navStillSince = now;
            // (The edge of a drop or swim: down it from where the bot stands, the walk to the edge was what failed.)
            if (task.navDrop && player->GetExactDist(task.navLandX, task.navLandY, task.navLandZ) <= 15.0f)
            {
                DropDown(player, task.navLandX, task.navLandY, task.navLandZ, task.navSwim);
                task.navActive = false;
                task.navDrop = false;
                return true;
            }
            BotDriver::Rest(player);
            BotDriver::PauseAI(player, 3 * IN_MILLISECONDS);
            if (player->IsNonMeleeSpellCast(false))
                player->InterruptNonMeleeSpells(false);
            MoveStraightTo(player, task.navX, task.navY, task.navZ);
            return true;
        }
    }
    else
        task.navStillSince = 0;
    // At the edge of a drop: down it, as a player jumps down a ledge (a straight fall onto the part below, which no
    // walk joins: the plateau of Lord Serpentis in the Wailing Caverns lies 6 yd below the way above it).
    if (task.navDrop && Dist2d(player, task.navX, task.navY) <= 2.5f && std::fabs(player->GetPositionZ() - task.navZ) <= 3.0f &&
        !player->IsInCombat())
    {
        DropDown(player, task.navLandX, task.navLandY, task.navLandZ, task.navSwim);
        task.navActive = false;
        task.navDrop = false;
        return true;
    }
    x = task.navX;
    y = task.navY;
    z = task.navZ;
    return false;
}

void OrderService::DropDown(Player* player, float x, float y, float z, bool swim)
{
    if (swim)
        LOG_INFO(ActivityLog, "activity: {} swims {:.0f} yd from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}) in {}: no walk leads "
            "there, the water does", player->GetName(), player->GetExactDist2d(x, y), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, player->GetMap()->GetMapName());
    else
        LOG_INFO(ActivityLog, "activity: {} jumps down {:.0f} yd from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}) in {}: no walk leads "
            "there, a drop does", player->GetName(), player->GetPositionZ() - z, player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, player->GetMap()->GetMapName());
    BotDriver::Rest(player);
    BotDriver::PauseAI(player, 3 * IN_MILLISECONDS);
    // (A cast holds a player in place: a warlock of the test group began Create Soulstone again and again at the shore
    // and "swam" from it every two seconds for half a minute without a yard, 2026-11-25.)
    if (player->IsNonMeleeSpellCast(false))
        player->InterruptNonMeleeSpells(false);
    // Straight 3-point spline without PathGenerator so drops/swims never truncate on the near navmesh edge.
    MoveStraightTo(player, x, y, z);
    // (A member of the test group swam 9 yd every two seconds for a minute: half way across its way was planned again
    // from the water, began at the edge behind it, and it turned back to that edge, 2026-11-25.)
    if (BotRuntime* rt = FindRuntime(player->GetGUID()))
    {
        float const across = player->GetExactDist(x, y, z);
        rt->dropUntil = std::max<uint32>(getMSTime() + uint32(across / 3.0f * IN_MILLISECONDS) + 2 * IN_MILLISECONDS, 1);
        rt->dropX = x;
        rt->dropY = y;
        rt->dropZ = z;
        rt->dropAt = std::max<uint32>(getMSTime(), 1);
        rt->dropFromX = player->GetPositionX();
        rt->dropFromY = player->GetPositionY();
        rt->dropFromZ = player->GetPositionZ();
    }
}

void OrderService::DropDone(Player* player, BotRuntime& rt)
{
    rt.dropUntil = 0;
    // (Blackfathom Deeps, 2026-11-25: the jump of 4 yd off a ledge before Ghamoo-ra ended on a floor the collision data has
    // and the navmesh lacks, 4 yd above its landing and beside the ledge it came from; every way began with the same
    // jump again, for minutes.)
    if (player->GetPositionZ() - rt.dropZ <= 2.5f || Dist2d(player, rt.dropX, rt.dropY) > 6.0f)
        return;
    // (Over water it floats above its landing: that is a swim, not a drop that failed.)
    if (player->GetMap()->IsInWater(player->GetPhaseMask(), rt.dropX, rt.dropY, rt.dropZ + 1.0f, 2.0f) ||
        player->GetMap()->IsInWater(player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ() - 1.0f, 2.0f))
        return;
    uint32 const blocked = sDungeonNav.BlockDrop(player->GetMapId(), rt.dropFromX, rt.dropFromY, rt.dropFromZ, rt.dropX, rt.dropY, rt.dropZ);
    rt.dropAt = 0;
    LOG_INFO(ActivityLog, "activity: {} came down at ({:.0f}, {:.0f}, {:.0f}) in {}, {:.0f} yd above the landing at ({:.0f}, {:.0f}, {:.0f}): "
        "the {} of the navmesh there no longer count{}", player->GetName(), player->GetPositionX(), player->GetPositionY(),
        player->GetPositionZ(), player->GetMap()->GetMapName(), player->GetPositionZ() - rt.dropZ, rt.dropX, rt.dropY, rt.dropZ,
        blocked == 1 ? "drop" : Acore::StringFormat("{} drops", blocked), blocked == 1 ? "s" : "");
}

bool OrderService::NavFrom(Player* player, BotRuntime const& rt, float& x, float& y, float& z) const
{
    // (Blackfathom Deeps, 2026-11-25: after the jump of 4 yd into the dry pool before Ghamoo-ra the leader stood on the
    // floor of the collision data 4 yd above the navmesh's part there, 1 yd under the ledge it had come from; planned
    // from where it stood, every way began on that ledge and with the swim and the jump again, every ten seconds for
    // eight minutes.)
    x = player->GetPositionX();
    y = player->GetPositionY();
    z = player->GetPositionZ();
    if (rt.dropAt && getMSTimeDiff(rt.dropAt, getMSTime()) < 30 * IN_MILLISECONDS && Dist2d(player, rt.dropX, rt.dropY) <= 6.0f &&
        std::fabs(z - rt.dropZ) <= 6.0f)
    {
        x = rt.dropX;
        y = rt.dropY;
        z = rt.dropZ;
        return true;
    }
    return false;
}

void OrderService::SwimAlong(Player* player, BotRuntime& rt, float x, float y, float z)
{
    // (Blackfathom Deeps, 2026-11-25: after the jump into the pool before Ghamoo-ra the leader floated at the surface 4 yd
    // above the pool's floor, the way's part; every walk the path finder made from there began on the ledge beside the
    // pool and had no way, and it stood or went back to the ledge for half an hour.)
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!rt.swimAlongLogged || getMSTimeDiff(rt.swimAlongLogged, now) >= 30 * IN_MILLISECONDS)
    {
        rt.swimAlongLogged = now;
        LOG_INFO(ActivityLog, "activity: {} swims along its way in {}, {:.0f} yd above the way's ground under the water: on to ({:.0f}, {:.0f}, "
            "{:.0f})", player->GetName(), player->GetMap()->GetMapName(), player->GetPositionZ() - z, x, y, z);
    }
    BotDriver::Rest(player);
    BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
    if (player->IsNonMeleeSpellCast(false))
        player->InterruptNonMeleeSpells(false);
    player->StopMoving();
    player->GetMotionMaster()->Clear();
    player->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, false);
    float const across = player->GetExactDist(x, y, z);
    rt.dropFromX = player->GetPositionX();
    rt.dropFromY = player->GetPositionY();
    rt.dropFromZ = player->GetPositionZ();
    rt.dropUntil = std::max<uint32>(now + uint32(across / 4.0f * IN_MILLISECONDS) + IN_MILLISECONDS, 1);
    rt.dropX = x;
    rt.dropY = y;
    rt.dropZ = z;
    rt.dropAt = now;
}

void OrderService::KeepDropMoving(Player* player, BotRuntime& rt)
{
    BotDriver::PauseAI(player, 2 * IN_MILLISECONDS);
    if (player->IsNonMeleeSpellCast(false))
        return;
    bool onIt = false;
    if (player->isMoving() && !player->movespline->Finalized())
    {
        G3D::Vector3 const end = player->movespline->FinalDestination();
        onIt = std::fabs(end.x - rt.dropX) + std::fabs(end.y - rt.dropY) + std::fabs(end.z - rt.dropZ) < 3.0f;
    }
    if (onIt)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!rt.dropKeptLogged || getMSTimeDiff(rt.dropKeptLogged, now) >= 30 * IN_MILLISECONDS)
    {
        rt.dropKeptLogged = now;
        LOG_INFO(ActivityLog, "activity: {} is off its way down or through the water in {} at ({:.0f}, {:.0f}, {:.0f}) ({}, movement {}): "
            "on again to ({:.0f}, {:.0f}, {:.0f})", player->GetName(), player->GetMap()->GetMapName(), player->GetPositionX(),
            player->GetPositionY(), player->GetPositionZ(), player->isMoving() ? "moving elsewhere" : "standing",
            uint32(player->GetMotionMaster()->GetCurrentMovementGeneratorType()), rt.dropX, rt.dropY, rt.dropZ);
    }
    player->StopMoving();
    player->GetMotionMaster()->Clear();
    player->GetMotionMaster()->MovePoint(0, rt.dropX, rt.dropY, rt.dropZ, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, false);
}

bool OrderService::WalkDungeonWay(Player* player, float x, float y, float z, bool inFight)
{
    // Do not cancel a follower's 1.5 s mount cast with a catch-up order.
    // The conductor also protects its own slot moves, but spread and squad
    // recovery both issue independent paths on the planner tick.
    if (!inFight && !player->IsInCombat() && player->GetMap()->IsRaid())
        if (Spell const* cast = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            cast && cast->GetSpellInfo()->HasAura(SPELL_AURA_MOUNTED))
            return true;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    BotRuntime* rt = FindRuntime(player->GetGUID());
    // A drop or swim under way: finish onto its landing (<= 0.75 yd while spline runs) so bots do not stop short
    // on the departure shore's navmesh polygon and walk back to the top (Blackfathom Deeps, F-84).
    if (rt && rt->dropUntil && now < rt->dropUntil)
    {
        float const toDrop = player->GetExactDist(rt->dropX, rt->dropY, rt->dropZ);
        bool const splineActive = player->isMoving() && !player->movespline->Finalized();
        if (toDrop > 0.75f && (splineActive || toDrop > 2.0f))
        {
            // (Something stopped it on the way or moved it elsewhere: on again, straight.)
            KeepDropMoving(player, *rt);
            return true;
        }
        rt->dropUntil = 0;
    }
    else if (rt && rt->dropUntil)
        DropDone(player, *rt);
    // A member of a dungeon group on the way to its tank: mod-playerbots' follow walks only what the core's path finder
    // has (148 polygons) and no drop, so far behind the member walks the navmesh's way itself, a stretch at a time.
    Map* map = player->GetMap();
    if (!map || !map->IsDungeon() || (player->IsInCombat() && !inFight) || player->GetTransport() || !player->IsAlive())
        return false;
    // Guard against repeating the exact same drop/swim link without making progress (e.g. water-edge oscillation):
    // after 3 identical repeats within 45 s, pause WalkDungeonWay for 30 s so StepDungeonSpread can recover cleanly
    // without corrupting the shared MapNav link for other bots (F-84).
    struct DropRepeatState
    {
        uint32 mapId = 0;
        float fromX = 0.0f, fromY = 0.0f, fromZ = 0.0f;
        float toX = 0.0f, toY = 0.0f, toZ = 0.0f;
        uint32 lastAt = 0;
        uint32 pausedUntil = 0;
        uint8 count = 0;
    };
    static std::unordered_map<ObjectGuid, DropRepeatState> sDropRepeats;
    if (auto const repIt = sDropRepeats.find(player->GetGUID()); repIt != sDropRepeats.end())
    {
        if (repIt->second.mapId != player->GetMapId())
            sDropRepeats.erase(repIt);
        else if (repIt->second.pausedUntil && now < repIt->second.pausedUntil)
            return false;
    }
    struct WalkWayProgress
    {
        uint32 mapId = 0;
        float lastX = 0.0f, lastY = 0.0f, lastZ = 0.0f;
        uint32 progressAt = 0;
        uint32 stalledUntil = 0;
        uint32 askedAt = 0;
    };
    static std::unordered_map<ObjectGuid, WalkWayProgress> sWalkWayProgress;
    WalkWayProgress& prog = sWalkWayProgress[player->GetGUID()];
    if (prog.mapId != player->GetMapId())
    {
        prog = WalkWayProgress{};
        prog.mapId = player->GetMapId();
    }
    if (prog.stalledUntil && now < prog.stalledUntil)
        return false;
    prog.stalledUntil = 0;
    float const curX = player->GetPositionX(), curY = player->GetPositionY(), curZ = player->GetPositionZ();
    // (Only while it is sent on without a break. Whoever had stood in a fight for ten seconds counted as stuck when it was sent
    // away, and stood for fifteen more: twenty members took the fifth mark of Lady Blaumeux that way, 2026-12-29.)
    bool const anew = !prog.askedAt || getMSTimeDiff(prog.askedAt, now) > 5 * IN_MILLISECONDS;
    prog.askedAt = now;
    if (!prog.progressAt || anew ||
        Dist2d(curX, curY, prog.lastX, prog.lastY) >= 1.5f || std::fabs(curZ - prog.lastZ) >= 1.5f)
    {
        prog.lastX = curX;
        prog.lastY = curY;
        prog.lastZ = curZ;
        prog.progressAt = now;
    }
    uint32 const stalledMs = getMSTimeDiff(prog.progressAt, now);
    if (stalledMs >= 10 * IN_MILLISECONDS)
    {
        // Zero movement for 10 s: stop holding PauseAI and return false for 15 s so OrderSquads / StepDungeonSpread
        // stops resetting farSince = 0 forever and can recover the bot cleanly.
        prog.progressAt = 0;
        prog.stalledUntil = now + 15 * IN_MILLISECONDS;
        BotDriver::PauseAI(player, 0);
        return false;
    }
    float fromX = player->GetPositionX(), fromY = player->GetPositionY(), fromZ = player->GetPositionZ();
    bool const fromLanding = rt && NavFrom(player, *rt, fromX, fromY, fromZ);
    NavPoint point, top;
    if (!sDungeonNav.PointAlong(player->GetMapId(), fromX, fromY, fromZ, x, y, z, 30.0f, point, nullptr, &top, map))
        return false;
    if (fromLanding && !point.drop && player->GetPositionZ() - fromZ > 2.5f && !player->IsInCombat())
    {
        SwimAlong(player, *rt, point.x, point.y, point.z);
        return true;
    }
    if (point.drop)
    {
        // Never drop off elevated ledges inside Onyxia's Lair (map 249): the entire lair has a smooth walkable ramp,
        // and off-mesh drop links at (-75, -248, -82) throw raiders 9 yd straight into the sunken Whelp Egg pits.
        if (map->GetId() == 249)
            return false;
        if (Dist2d(player, top.x, top.y) <= 2.5f && std::fabs(player->GetPositionZ() - top.z) <= 3.0f)
        {
            constexpr uint32 RepeatWindowMs = 45 * IN_MILLISECONDS;
            constexpr uint32 RepeatPauseMs = 30 * IN_MILLISECONDS;
            constexpr uint8 RepeatLimit = 3;
            DropRepeatState& rep = sDropRepeats[player->GetGUID()];
            bool const sameLink = rep.mapId == player->GetMapId() && rep.lastAt &&
                getMSTimeDiff(rep.lastAt, now) <= RepeatWindowMs &&
                Dist2d(rep.fromX, rep.fromY, top.x, top.y) <= 6.0f && std::fabs(rep.fromZ - top.z) <= 4.0f &&
                Dist2d(rep.toX, rep.toY, point.x, point.y) <= 6.0f && std::fabs(rep.toZ - point.z) <= 4.0f;
            if (sameLink)
                ++rep.count;
            else
            {
                rep.mapId = player->GetMapId();
                rep.fromX = top.x;
                rep.fromY = top.y;
                rep.fromZ = top.z;
                rep.toX = point.x;
                rep.toY = point.y;
                rep.toZ = point.z;
                rep.count = 1;
            }
            rep.lastAt = now;
            if (rep.count >= RepeatLimit)
            {
                rep.count = 0;
                rep.pausedUntil = now + RepeatPauseMs;
                LOG_INFO(ActivityLog, "activity: {} repeated the same {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}) in {} "
                    "{} times: pausing its dungeon walk for {} s", player->GetName(), point.swim ? "swim" : "drop", top.x, top.y, top.z,
                    point.x, point.y, point.z, map->GetMapName(), uint32(RepeatLimit), RepeatPauseMs / IN_MILLISECONDS);
                return false;
            }
            DropDown(player, point.x, point.y, point.z, point.swim);
            return true;
        }
        point = top;
    }
    // Reject degenerate waypoints right under the bot's feet so WalkDungeonWay never holds PauseAI while idle.
    if (Dist2d(player, point.x, point.y) < 1.0f && std::fabs(player->GetPositionZ() - point.z) < 2.0f)
        return false;
    // Keep an active spline to the same navmesh waypoint running instead of restarting MovePoint every tick, and hold
    // PauseAI long enough that FollowMasterAction cannot pull the bot backwards between ticks (F-84).
    if (player->isMoving() && !player->movespline->Finalized())
    {
        G3D::Vector3 const end = player->movespline->FinalDestination();
        if (std::fabs(end.x - point.x) + std::fabs(end.y - point.y) + std::fabs(end.z - point.z) < 2.5f)
        {
            BotDriver::PauseAI(player, 3500);
            return true;
        }
    }
    BotDriver::Rest(player);
    BotDriver::PauseAI(player, 3500);
    if (player->IsNonMeleeSpellCast(false))
        player->InterruptNonMeleeSpells(false);
    // If GroundGuard recently refused the core pathfinder OR the bot made < 1.5 yd progress for 4 s, walk the
    // navmesh surface spline directly.
    if (stalledMs >= 4 * IN_MILLISECONDS ||
        sGroundGuard.GetRefusals(player->GetGUID(), 10 * IN_MILLISECONDS, false).count > 0)
    {
        std::vector<NavPoint> surface;
        if (sDungeonNav.SurfaceLine(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                point.x, point.y, point.z, 2.5f, surface) && surface.size() >= 2 &&
            Dist2d(surface.back().x, surface.back().y, point.x, point.y) <= 3.0f &&
            std::fabs(surface.back().z - point.z) <= 3.0f)
        {
            Movement::PointsArray way;
            way.emplace_back(player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
            for (NavPoint const& p : surface)
                way.emplace_back(p.x, p.y, p.z);
            player->StopMoving();
            player->GetMotionMaster()->Clear();
            player->GetMotionMaster()->MoveSplinePath(&way, FORCED_MOVEMENT_RUN);
            return true;
        }
    }
    if (!player->isMoving())
        player->GetMotionMaster()->Clear();
    player->GetMotionMaster()->MovePoint(0, point.x, point.y, point.z, FORCED_MOVEMENT_RUN);
    return true;
}

void OrderService::DungeonGoTo(Player* player, uint32 mapId, float x, float y, float z)
{
    if (mapId == player->GetMapId())
        if (BotRuntime* rt = FindRuntime(player->GetGUID()))
            if (ViaDungeonPath(player, *rt, x, y, z))
                return;
    BotDriver::GoTo(player, mapId, x, y, z, false);
}

void OrderService::WalkTo(Player* player, BotRuntime& rt, uint32 mapId, float x, float y, float z)
{
    uint32 const now = getMSTime();
    BotTask& task = rt.task;
    // Kept for the refusal reaction, which asks the whole navmesh for it (OpenWayAfterRefusal, L13).
    task.walkDestSet = true;
    task.walkDestMap = mapId;
    task.walkDestX = x;
    task.walkDestY = y;
    task.walkDestZ = z;
    // Never interrupt an active mount cast with a new GoTo/MovePoint assertion.
    if (Spell const* curSpell = player->GetCurrentSpell(CURRENT_GENERIC_SPELL))
        if (SpellInfo const* info = curSpell->GetSpellInfo(); info && info->HasAura(SPELL_AURA_MOUNTED))
            return;
    // Calm hold after a fast oscillation break so competing movement writers stop cleanly before replanning.
    if (rt.osc.holdUntil && now < rt.osc.holdUntil)
    {
        BotDriver::PauseAI(player, 1000);
        if (player->isMoving())
            player->StopMoving();
        return;
    }
    // Goal commitment & ping-pong tracking (P0.2): ignore rapid flip-backs (< 6 s) to a goal dropped moments ago
    // while already moving smoothly along an active spline on the same task, and count A -> B -> A -> B ping-pongs
    // within 20 s for StepOscillationBreaker.
    if (mapId == player->GetMapId() && task.kind != TaskKind::None && getMSTimeDiff(task.startedAt, now) > 2 * IN_MILLISECONDS)
    {
        bool const sameGoal = rt.osc.goalSince != 0 &&
            std::hypot(rt.osc.goalX - x, rt.osc.goalY - y) <= 14.0f &&
            std::fabs(rt.osc.goalZ - z) <= 8.0f;
        if (!sameGoal)
        {
            bool const moving = player->movespline && !player->movespline->Finalized();
            bool const nearPrev = rt.osc.prevGoalLeftAt != 0 &&
                std::hypot(rt.osc.prevGoalX - x, rt.osc.prevGoalY - y) <= 14.0f;
            if (moving && !task.ownSteps && nearPrev && getMSTimeDiff(rt.osc.prevGoalLeftAt, now) < 6 * IN_MILLISECONDS)
                return;
            bool const returning = nearPrev && getMSTimeDiff(rt.osc.prevGoalLeftAt, now) < 20 * IN_MILLISECONDS;
            rt.osc.returnStreak = returning ? uint8(std::min<uint32>(rt.osc.returnStreak + 1, 255)) : 0;
            rt.osc.prevGoalX = rt.osc.goalX;
            rt.osc.prevGoalY = rt.osc.goalY;
            rt.osc.prevGoalLeftAt = rt.osc.goalSince != 0 ? std::max<uint32>(now, 1) : 0;
            rt.osc.goalX = x;
            rt.osc.goalY = y;
            rt.osc.goalZ = z;
            rt.osc.goalSince = std::max<uint32>(now, 1);
            // Keep detour side lock while advancing along an active route so waypoint transitions do not flip sides.
            if (!task.route.found || task.routeIndex + 1 >= task.route.points.size())
            {
                rt.osc.detourSide = 0;
                rt.osc.detourSideUntil = 0;
            }
        }
    }
    // Finish an active straight crossing over a hand-listed navmesh gap (ga_path_bridge) BEFORE ViaDungeonPath /
    // NewRpg runs so neither openWay splines nor NewRpg can overwrite the 4-8 yd step across the seam (F-61, NAV-4).
    if (auto bit = sBridgeCrossing.find(player->GetGUID()); bit != sBridgeCrossing.end())
    {
        if (bit->second.mapId == player->GetMapId() && player->IsAlive() && !player->IsInCombat() && !player->GetTransport() &&
            now < bit->second.untilMs &&
            player->GetExactDist(bit->second.beyond.x, bit->second.beyond.y, bit->second.beyond.z) > 1.5f)
        {
            BotDriver::PauseAI(player, 1500);
            return;
        }
        sBridgeCrossing.erase(bit);
        task.walkX = task.walkY = 0.0f;
        task.lastAssert = 0;
        task.stallSince = 0;
    }
    // Out of a room only a teleporter leads out of: to the teleporter first (LeaveLocalRoom changes the destination).
    if (mapId == player->GetMapId() && LeaveLocalRoom(player, rt, x, y, z))
        return;
    // A target on another level reached from a road node only: that node first (ViaRoadNode changes the destination).
    if (mapId == player->GetMapId())
        ViaRoadNode(player, rt, x, y, z);
    // Proactive 3D cave routing: lead into a cave entrance before stepping toward an underground destination.
    if (mapId == player->GetMapId())
        StepCaveWay(player, rt, x, y, z);
    // Inside a dungeon along the whole navmesh's way (the core's path finder stops after 148 polygons).
    if (mapId == player->GetMapId() && ViaDungeonPath(player, rt, x, y, z))
        return;
    // The grids on the way exist before water probes or the path finder are asked (with a grid not created after a
    // restart, GetWaterLevel returns INVALID_HEIGHT and PathGenerator returns a straight line through the hills).
    if (mapId == player->GetMapId())
        EnsureNavmesh(player, player->GetPositionX(), player->GetPositionY(), x, y);
    // Proactively arm StepSwim in two open-world cases:
    //  1) Deep water -> dry-land target: swim along the surface to dry shore instead of letting PathGenerator snap
    //     starts > 7 yd above the lakebed down to the floor.
    //  2) Dry land/pier/coast -> submerged water target within 280 yd: jump cleanly off an unobstructed pier/low ledge
    //     or walk directly to the closest beach instead of taking RoadMap/cliff detours first.
    if (mapId == player->GetMapId() && task.SwimTryDue(player->GetPositionX(), player->GetPositionY()) &&
        !task.swimArmed && task.swim.empty() && !player->GetTransport() && !player->GetMap()->IsDungeon() &&
        !player->IsInCombat())
    {
        Map* map = player->GetMap();
        float const px = player->GetPositionX(), py = player->GetPositionY();
        float const dist2d = Dist2d(px, py, x, y);
        float const targetSurf = SwimSurface(player, x, y);
        bool const targetInWater = targetSurf > INVALID_HEIGHT && z < targetSurf - 0.25f;
        if (IsSwimming(player) && !IsDiving(player) && dist2d >= 15.0f)
        {
            float const surf = SwimSurface(player, px, py);
            bool const targetWet = targetInWater || (dist2d <= 400.0f &&
                map->IsInWater(player->GetPhaseMask(), x, y, WaterProbeZ(map, x, y, z), player->GetCollisionHeight()));
            if (surf > INVALID_HEIGHT && !targetWet)
            {
                float const floorZ = map->GetHeight(player->GetPhaseMask(), px, py, surf + 2.0f, true, 60.0f);
                if (floorZ <= INVALID_HEIGHT || surf - floorZ >= 2.5f)
                    task.swimArmed = true;
            }
        }
        else if (!IsSwimming(player) && !IsDiving(player) && targetInWater && dist2d >= 8.0f && dist2d <= 280.0f)
            task.swimArmed = true;
    }
    // A target across water that no way on the ground leads to: it swims there (the Bloodsail Charts on the ships off
    // Booty Bay; the road map's only way led over the ship's pier and the Wild Shore, and every step was refused).
    if (mapId == player->GetMapId() && StepSwim(player, task, x, y, z))
        return;
    // Out of a canal whose floor leads nowhere: along the surface to the shore first (WadeOut), and while it swims there
    // nothing else moves it.
    if (task.wadeUntil)
    {
        if (now < task.wadeUntil && player->isMoving() && !player->IsInCombat() && player->IsAlive())
        {
            BotDriver::PauseAI(player, 3 * IN_MILLISECONDS);
            rt.why = "Swimming out of the water to the shore";
            return;
        }
        task.wadeUntil = 0;
        task.walkX = task.walkY = 0.0f;
        task.stallSince = 0;
    }
    if (mapId == player->GetMapId() && WadeOut(player, task, x, y, z, "its walk"))
        return;
    // Continue approaching the near edge of a selected ga_path_bridge crossing (even when walking a RoadMap route
    // without task.ownSteps enabled).
    if (task.bridgeFound && mapId == player->GetMapId() && !player->GetTransport())
    {
        if (!player->IsAlive() || player->IsInCombat() || player->IsNonMeleeSpellCast(false) ||
            player->IsRooted() || player->IsImmobilizedState())
            return;
        if (player->GetExactDist2d(task.bridgeEdge.x, task.bridgeEdge.y) > 700.0f)
        {
            task.bridgeFound = false;
            task.walkX = task.walkY = 0.0f;
        }
        else if (BridgeGap(player, task, x, y, z))
        {
            BotDriver::PauseAI(player, 1500);
            return;
        }
    }
    float const direct = Dist2d(player, x, y);
    Settings const settings = sBotSettings.For(player);

    // NewRpg's long-distance walk goes for the point nearest to its goal and stays there when the way on leads away
    // from the goal first (the rim of Whelgar's Excavation in the Wetlands: bot after bot stood there, mounted, for
    // five minutes and again, with a path down the slope a few yards beside it). A walk that has not moved the bot
    // for ten seconds is walked by the planner itself from then on: along the core's own path, a stretch at a time.
    constexpr uint32 WalkStallMs = 10 * IN_MILLISECONDS;
    if (!task.ownSteps && mapId == player->GetMapId())
    {
        bool const busy = !player->IsAlive() || player->IsInCombat() || player->IsNonMeleeSpellCast(false) || player->IsInFlight() ||
            player->GetTransport() || player->IsRooted() || player->IsImmobilizedState() ||
            BotDriver::GetRpgState(player) == RpgState::TravelFlight || task.liftAt;
        if (busy || !task.stallSince || now - task.stallSeen > 3 * IN_MILLISECONDS || Dist2d(player, task.stallX, task.stallY) > 3.0f)
        {
            task.stallSince = now ? now : 1;
            task.stallX = player->GetPositionX();
            task.stallY = player->GetPositionY();
        }
        else if (now - task.stallSince >= WalkStallMs && (direct > 8.0f || std::fabs(player->GetPositionZ() - z) > 8.0f))
        {
            task.ownSteps = true;
            task.ownFromX = player->GetPositionX();
            task.ownFromY = player->GetPositionY();
            ++task.ownRounds;
            // (The line names NewRpg's state and the AI's, so the cause of these stalls can be read off the log: in an hour
            // of the integration server, 2026-11-26, 145 walks stood 10 s here, most of them seconds after a fight or a
            // loot; no moving flag was left set in any of them.)
            LOG_INFO(ActivityLog, "activity: {} does not get on with its walk ({} s at ({:.0f}, {:.0f}), {:.0f} yd to go; rpg {}, movement "
                "{}; ai {}): the planner walks it along the path itself", player->GetName(), (now - task.stallSince) / IN_MILLISECONDS,
                player->GetPositionX(), player->GetPositionY(), direct, ToString(BotDriver::GetRpgState(player)),
                uint32(player->GetMotionMaster()->GetCurrentMovementGeneratorType()), BotDriver::AIState(player));
        }
        task.stallSeen = now;
    }
    // The own steps are a stretch, not the rest of the walk: NewRpg rides, the planner's steps go on foot, and past the
    // place it hung at NewRpg walks as well as ever. After 150 yd it gets the walk back; a walk that went over to own
    // steps three times stays with them.
    constexpr float OwnStretch = 150.0f;
    constexpr uint8 OwnRoundsMax = 3;
    if (task.ownSteps && task.ownRounds && task.ownRounds < OwnRoundsMax && !task.tookOver && !task.caveActive &&
        Dist2d(player, task.ownFromX, task.ownFromY) >= OwnStretch)
    {
        task.ownSteps = false;
        task.stallSince = 0;
        task.ownStepAt = 0;
        task.walkX = task.walkY = 0.0f; // the walk is set again for NewRpg
    }
    // Where NewRpg is sent, or where the planner's own step leads.
    // A walk straight to its destination (no route) whose own steps find no way this often in a row has none: the
    // task's stuck rule fires at once. The rim of Whelgar's Excavation again: "War Banners" lies 89 yd from it and 20 yd
    // up a cliff; the bot stood four and a half minutes before the task ended, and the next task began at the same
    // place.
    constexpr uint8 OwnFailLimit = 3;
    // Per-bot intermediate dry bridge waypoint (world-thread only) so WalkTo advances seamlessly at 18 yd
    // without waiting for NewRpg to arrive and pause at the bridge corner.
    static std::unordered_map<ObjectGuid, std::pair<float, float>> sDryBridgeWaypoints;

    auto go = [&](float px, float py, float pz)
    {
        if (task.ownSteps)
        {
            sDryBridgeWaypoints.erase(player->GetGUID());
            if (OwnStep(player, task, mapId, px, py, pz))
            {
                task.ownFailStreak = 0;
                return;
            }
            // Route whose first node is unreachable from where the bot stands (e.g. off-road across a river): drop
            // the stalled route after OwnFailLimit failed steps instead of waiting 30 more seconds for RouteStartMs.
            if (task.route.found && !player->IsInCombat() && !task.noWay &&
                Dist2d(player, task.routeStartX, task.routeStartY) < RouteStartDistance &&
                task.ownFailStreak < 255 && ++task.ownFailStreak >= OwnFailLimit)
            {
                LOG_INFO(ActivityLog, "activity: {} cannot get onto its route ({}) after {} failed steps: it walks straight instead",
                    player->GetName(), task.route.via, uint32(task.ownFailStreak));
                task.route.found = false;
                task.routeStartAt = 0;
                task.ownFailStreak = 0;
                return;
            }
            if (!task.route.found && !player->IsInCombat() && task.ownFailStreak < 255 && ++task.ownFailStreak >= OwnFailLimit &&
                !task.noWay)
            {
                // If OwnStep failed against an intermediate ViaDungeonPath waypoint (e.g. an upper-floor tower ramp
                // after the bot stepped down a level), replan cleanly from the bot's actual current position before
                // setting task.noWay (which blocks the real task destination for 24 h).
                static std::unordered_map<ObjectGuid, uint32> sNavReplanAt;
                bool const intermediateNav = task.navActive &&
                    (std::hypot(px - task.navToX, py - task.navToY) > 10.0f || std::fabs(pz - task.navToZ) > 5.0f);
                if (intermediateNav)
                {
                    auto const rit = sNavReplanAt.find(player->GetGUID());
                    if ((rit == sNavReplanAt.end() || getMSTimeDiff(rit->second, now) >= 15 * IN_MILLISECONDS) &&
                        sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                            task.navToX, task.navToY, task.navToZ, nullptr, nullptr, player->GetMap()))
                    {
                        sNavReplanAt[player->GetGUID()] = now;
                        task.navActive = false;
                        task.ownSteps = false;
                        task.ownFailStreak = 0;
                        task.stallSince = 0;
                        return;
                    }
                }
                // Perhaps the water leads there (a ship's deck off the coast): a swim is looked for once first.
                if (task.SwimTryDue(player->GetPositionX(), player->GetPositionY()))
                {
                    task.swimArmed = true;
                    if (StepSwim(player, task, x, y, z))
                        return;
                }
                // The whole navmesh may have it: the core's path finder sees 148 polygons of the loaded grids, and a long
                // straight walk often lies beyond that (Liriel, level 36, in Arathi on 2026-11-26: "no path ... path type
                // 0xa" for Syndicate Highwaymen 877 and 640 yd away, which the navmesh reaches in 893 and 932 yd along an
                // almost straight line; the end was counted against the spot for the whole guild, which then left two of
                // the quest's camps alone for a day). Once per task, in the open world.
                constexpr float OpenWayYards = 4000.0f;
                std::string navWhy;
                if (!player->GetMap()->Instanceable() && task.OpenTryDue(player->GetPositionX(), player->GetPositionY()))
                {
                    float length = 0.0f;
                    std::vector<NavPoint> corners;
                    std::string unsafe;
                    if (!sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &corners,
                            &length, player->GetMap(), &navWhy))
                        navWhy = "; the navmesh has none either: " + navWhy;
                    else if (length > OpenWayYards)
                    {
                        navWhy = Acore::StringFormat("; the navmesh's is {:.0f} yd", length);
                        length = 0.0f;
                    }
                    else if (!NavWayIsSafe(player, rt, corners, unsafe))
                        navWhy = Acore::StringFormat("; the navmesh's ({:.0f} yd) does not do: {}", length, unsafe);
                    else
                    {
                        task.openWay = true;
                        task.navActive = false;
                        task.ownSteps = false;
                        task.ownFailStreak = 0;
                        task.stallSince = 0;
                        task.walkX = task.walkY = 0.0f;
                        LOG_INFO(ActivityLog, "activity: {} finds no path with the path finder from ({:.0f}, {:.0f}, {:.0f}) towards {} ({}): "
                            "the navmesh has a way of {:.0f} yd there ({:.0f} yd straight), and it walks that way", player->GetName(),
                            player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                            task.targetName.empty() ? std::string("its target") : task.targetName,
                            task.ownNote.empty() ? std::string("none") : task.ownNote, length, player->GetExactDist(x, y, z));
                        return;
                    }
                }
                task.noWay = true;
                LOG_INFO(ActivityLog, "activity: {} has no way from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}): {}{}",
                    player->GetName(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), px, py, pz,
                    task.ownNote.empty() ? std::string("the path finder has none") : task.ownNote, navWhy);
            }
            // No path leads on: NewRpg's walk again, set once and left alone.
            if (BotDriver::GetRpgState(player) == RpgState::GoCamp)
                return;
        }
        // Proactively cross a hand-listed navmesh gap (ga_path_bridge, e.g. South Gate Pass eastern tunnel mouth,
        // Stormwind Keep library ramp, Stormwind Park archways) when approaching within 80 yd and the core's path to
        // either the next walk target or the task destination is blocked by the gap, instead of letting NewRpg get
        // refused or loop back to a RoadMap hub behind the bot (F-61, F-78).
        if (!task.ownSteps && !sPathBridges.empty() && mapId == player->GetMapId() && !player->GetMap()->IsDungeon() &&
            !IsSwimming(player) && !player->GetTransport() &&
            (player->GetExactDist2d(px, py) > 6.0f || std::fabs(player->GetPositionZ() - pz) > 3.0f ||
             std::fabs(player->GetPositionZ() - z) > 3.0f))
        {
            constexpr float BridgeApproachYards = 80.0f;
            bool nearBridge = false;
            bool destNearBridge = false;
            for (PathBridge const& b : sPathBridges)
            {
                if (b.mapId != mapId)
                    continue;
                float const dp = std::min(player->GetExactDist2d(b.a.x, b.a.y), player->GetExactDist2d(b.b.x, b.b.y));
                float const dd = std::min(Dist2d(x, y, b.a.x, b.a.y), Dist2d(x, y, b.b.x, b.b.y));
                if (std::min(dp, dd) <= BridgeApproachYards && std::max(dp, dd) <= 650.0f)
                {
                    nearBridge = true;
                    destNearBridge = dd <= 400.0f;
                    break;
                }
            }
            if (nearBridge)
            {
                auto& lastProbe = sBridgeProbeAt[player->GetGUID()];
                if (!lastProbe || getMSTimeDiff(lastProbe, now) >= 2 * IN_MILLISECONDS)
                {
                    EnsureNavmesh(player, player->GetPositionX(), player->GetPositionY(), px, py);
                    PathGenerator bridgePath(player);
                    ApplyDryBias(player, bridgePath);
                    bridgePath.CalculatePath(px, py, pz, false);
                    constexpr uint32 GapFlags = PATHFIND_INCOMPLETE | PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT;
                    auto pathMissed = [](PathGenerator const& p, float tx, float ty, float tz) -> bool
                    {
                        if ((p.GetPathType() & GapFlags) || p.GetPath().size() < 2)
                            return true;
                        G3D::Vector3 const& end = p.GetPath().back();
                        return std::hypot(end.x - tx, end.y - ty) > 6.0f || std::fabs(end.z - tz) > 3.5f;
                    };
                    if (pathMissed(bridgePath, px, py, pz))
                    {
                        lastProbe = now;
                        task.bridgeSearched = false;
                        if (BridgeGap(player, task, px, py, pz))
                        {
                            BotDriver::PauseAI(player, 1500);
                            return;
                        }
                    }
                    else if (destNearBridge && (std::fabs(px - x) > 5.0f || std::fabs(py - y) > 5.0f || std::fabs(pz - z) > 2.5f))
                    {
                        PathGenerator destPath(player);
                        ApplyDryBias(player, destPath);
                        destPath.CalculatePath(x, y, z, false);
                        if (pathMissed(destPath, x, y, z))
                        {
                            lastProbe = now;
                            task.bridgeSearched = false;
                            if (BridgeGap(player, task, x, y, z))
                            {
                                BotDriver::PauseAI(player, 1500);
                                return;
                            }
                        }
                    }
                }
            }
        }
        // If NewRpg's unweighted MovePoint would cut through deep water (e.g. Stormwind canals — especially in watch
        // mode where PathGenerator::CreateFilter skips the headless NAV_WATER cost), hard-exclude NAV_WATER to find a
        // dry bridge route and steer NewRpg smoothly via the furthest dry bridge corner whose unweighted leg stays dry.
        float goX = px, goY = py, goZ = pz;
        if (!task.ownSteps && mapId == player->GetMapId() && !player->GetMap()->IsDungeon() && !IsSwimming(player) &&
            !player->GetTransport() && player->GetExactDist2d(px, py) > 20.0f &&
            !player->GetMap()->IsInWater(player->GetPhaseMask(), px, py, WaterProbeZ(player->GetMap(), px, py, pz),
                player->GetCollisionHeight()))
        {
            PathGenerator rawPath(player);
            if (rawPath.CalculatePath(px, py, pz, false) &&
                !(rawPath.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH)) &&
                PathCutsDeepWater(player, rawPath))
            {
                float const rawLen = rawPath.getPathLength();
                Movement::PointsArray dryPts;
                float dryLen = 0.0f;

                PathGenerator dryCheck(player);
                dryCheck.SetExcludeFlags(NAV_WATER | NAV_MAGMA | NAV_SLIME | NAV_GROUND_STEEP);
                if (dryCheck.CalculatePath(px, py, pz, false) &&
                    !(dryCheck.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE)) &&
                    !PathCutsDeepWater(player, dryCheck) && dryCheck.GetPath().size() >= 2)
                {
                    dryLen = dryCheck.getPathLength();
                    if (dryLen <= rawLen * 4.5f + 350.0f)
                        dryPts = dryCheck.GetPath();
                }
                else
                {
                    // Dense cities/rivers can exceed PathGenerator's 74-poly limit; cache FindDryWay results per bot for
                    // 10 s so we never re-run a 150 ms full-navmesh A* query on every single tick (NAV-5).
                    DryWayCacheEntry& cache = sDryWayCache[player->GetGUID()];
                    bool const cacheHit = cache.mapId == mapId && !cache.pts.empty() &&
                        getMSTimeDiff(cache.atMs, now) < 10 * IN_MILLISECONDS &&
                        Dist2d(cache.destX, cache.destY, px, py) <= 15.0f &&
                        std::fabs(cache.destZ - pz) <= 6.0f;
                    if (cacheHit)
                    {
                        // Slice cached dryPts from the point closest to the bot onward.
                        std::size_t bestIdx = 0;
                        float bestD2 = 1.0e12f;
                        for (std::size_t ci = 0; ci < cache.pts.size(); ++ci)
                        {
                            float const dx = cache.pts[ci].x - player->GetPositionX();
                            float const dy = cache.pts[ci].y - player->GetPositionY();
                            float const d2 = dx * dx + dy * dy;
                            if (d2 < bestD2)
                            {
                                bestD2 = d2;
                                bestIdx = ci;
                            }
                        }
                        if (bestD2 <= 45.0f * 45.0f && bestIdx + 1 < cache.pts.size())
                        {
                            dryPts.assign(cache.pts.begin() + std::ptrdiff_t(bestIdx), cache.pts.end());
                            dryLen = cache.len;
                        }
                    }
                    if (dryPts.empty())
                    {
                        std::vector<NavPoint> dryCorners;
                        if (sDungeonNav.FindDryWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                                px, py, pz, dryCorners, &dryLen) &&
                            dryCorners.size() >= 2 && dryLen <= rawLen * 4.5f + 350.0f)
                        {
                            dryPts.push_back(G3D::Vector3(dryCorners[0].x, dryCorners[0].y, dryCorners[0].z));
                            for (std::size_t ci = 1; ci < dryCorners.size(); ++ci)
                            {
                                G3D::Vector3 const a(dryCorners[ci - 1].x, dryCorners[ci - 1].y, dryCorners[ci - 1].z);
                                G3D::Vector3 const b(dryCorners[ci].x, dryCorners[ci].y, dryCorners[ci].z);
                                float const seg = (b - a).length();
                                int const steps = std::max(1, int(std::ceil(seg / 10.0f)));
                                for (int s = 1; s <= steps; ++s)
                                {
                                    float const t = float(s) / float(steps);
                                    dryPts.push_back(a + (b - a) * t);
                                }
                            }
                            cache = DryWayCacheEntry{ mapId, px, py, pz, now, dryPts, dryLen };
                        }
                        else
                        {
                            cache.mapId = mapId;
                            cache.destX = px;
                            cache.destY = py;
                            cache.destZ = pz;
                            cache.atMs = now;
                            cache.pts.clear();
                            cache.len = 0.0f;
                        }
                    }
                }

                if (dryPts.size() >= 2)
                {
                    // Pick the furthest point (10..85 yd) along the complete dry bridge path whose unweighted MovePoint stays dry.
                    std::size_t pick = 0;
                    float accum = 0.0f;
                    for (std::size_t i = 1; i < dryPts.size(); ++i)
                    {
                        accum += (dryPts[i] - dryPts[i - 1]).length();
                        if (accum >= 10.0f)
                        {
                            PathGenerator leg(player);
                            if (leg.CalculatePath(dryPts[i].x, dryPts[i].y, dryPts[i].z, false) &&
                                !(leg.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH)) &&
                                !PathCutsDeepWater(player, leg))
                                pick = i;
                            else if (pick > 0)
                                break;
                        }
                        if (accum >= 85.0f)
                            break;
                    }
                    if (pick > 0)
                    {
                        goX = dryPts[pick].x;
                        goY = dryPts[pick].y;
                        goZ = dryPts[pick].z;
                    }
                }
            }
            else if (player->GetExactDist2d(px, py) <= 150.0f &&
                (rawPath.GetPathType() & (PATHFIND_NOPATH | PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE | PATHFIND_NOT_USING_PATH)))
            {
                // Core PathGenerator hit a WMO corridor/doorway shortcut or 74-poly cap (e.g. Darkshire Town Hall);
                // let Detour's full navmesh (OwnStep) steer around the corridor instead of handing NewRpg a
                // guaranteed GroundGuard refusal.
                float navLen = 0.0f;
                if (sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                        px, py, pz, nullptr, &navLen, player->GetMap()) &&
                    navLen <= std::max(player->GetExactDist(px, py, pz) * 4.5f, 180.0f))
                {
                    task.ownSteps = true;
                    if (OwnStep(player, task, mapId, px, py, pz))
                    {
                        sDryBridgeWaypoints.erase(player->GetGUID());
                        return;
                    }
                    task.ownSteps = false;
                }
            }
        }
        if (goX != px || goY != py)
            sDryBridgeWaypoints[player->GetGUID()] = { goX, goY };
        else
            sDryBridgeWaypoints.erase(player->GetGUID());
        BotDriver::GoTo(player, mapId, goX, goY, goZ, false);
    };

    // Under water with a way to go to a place that is not under water: up to the surface first, once per task. From
    // the sea floor the way to a place ashore is a line into the rising slope, which the ground guard cancels (it used
    // to end under the map).
    // (Not latched while the bot is out of the water: a task that began ashore may take it down later. Sheesh mined an
    // Iron Deposit 58 yd down in Faldir's Cove on a detour of its vendor walk, and every walk on from there ran through
    // the rock of the cove: refused for a minute and a half, the vendor given up, 2026-11-26.)
    if (!task.surfaced && direct > SurfaceFirstDistance && mapId == player->GetMapId() && !player->IsInCombat() && IsDiving(player))
    {
        if (player->GetMap()->IsUnderWater(player->GetPhaseMask(), x, y, z, player->GetCollisionHeight()))
            task.surfaced = true; // the destination is down there too
        else
        {
            if (!player->isMoving() || now - task.lastAssert >= AssertGapMs)
            {
                SwimToSurface(player);
                task.lastAssert = now;
                task.walkX = task.walkY = 0.0f; // the walk is set again from the surface
            }
            return;
        }
    }

    // Global macro route-loop watchdog (NAV-5): catches silent 300-yd river/road circles where the bot walks smoothly
    // so neither stuck nor heading-reversal oscillation triggers. If the bot walks >= 650 yd over >= 90 s without
    // closing at least 60 yd closer to its destination (or replans the exact same RoadMap via >= 3 times with no gain),
    // break out of RoadMap and switch to openWay / full navmesh (or mark noWay).
    if (mapId == player->GetMapId() && !player->GetMap()->IsDungeon() && !player->GetTransport() && !player->IsInFlight() &&
        player->IsAlive() && !player->IsInCombat() && !rt.rest.active && task.kind != TaskKind::None &&
        BotDriver::GetRpgState(player) != RpgState::TravelFlight)
    {
        RouteLoopWatch& watch = sRouteLoopWatch[player->GetGUID()];
        float const px = player->GetPositionX(), py = player->GetPositionY();
        if (watch.taskStartedAt != task.startedAt || !watch.anchorAt)
        {
            watch = RouteLoopWatch{};
            watch.taskStartedAt = task.startedAt;
            watch.anchorAt = now ? now : 1;
            watch.anchorDist = direct;
            watch.lastX = px;
            watch.lastY = py;
        }
        else
        {
            float const stepDist = Dist2d(px, py, watch.lastX, watch.lastY);
            if (stepDist < 120.0f)
                watch.walkedYards += stepDist;
            watch.lastX = px;
            watch.lastY = py;
            if (direct + 60.0f <= watch.anchorDist)
            {
                watch.anchorAt = now ? now : 1;
                watch.anchorDist = direct;
                watch.walkedYards = 0.0f;
            }
            else if (watch.walkedYards >= 650.0f && getMSTimeDiff(watch.anchorAt, now) >= 90 * IN_MILLISECONDS && !task.openWay)
            {
                LOG_INFO(ActivityLog, "activity: {} breaks out of a walking loop towards {} ({:.0f} yd walked in {} s, still {:.0f} yd away, "
                    "route {}): switching off the road map", player->GetName(),
                    task.targetName.empty() ? std::string("its target") : task.targetName, watch.walkedYards,
                    getMSTimeDiff(watch.anchorAt, now) / IN_MILLISECONDS, direct,
                    task.route.found ? task.route.via : std::string("none"));
                watch.anchorAt = now ? now : 1;
                watch.anchorDist = direct;
                watch.walkedYards = 0.0f;
                task.routeBlocked = true;
                task.route.found = false;
                sDryBridgeWaypoints.erase(player->GetGUID());
                if (OpenWayAfterRefusal(player, rt))
                    return;
                task.noWay = true;
                return;
            }
        }
    }

    bool const mayRoute = settings.roadsEnable && mapId == player->GetMapId() && !player->GetTransport() && !task.routeBlocked && !task.openWay;
    // A short walk goes straight, unless the path finder has no whole path for it (the destination is on another
    // level: the flight master on Stormwind's wall, 27 yd above the gate): then the road map is asked as well.
    // Asked again from where the bot stands every 40 yd of a straight walk: the walk NewRpg makes is not the path that
    // was asked for (from Theramore's flight master the path finder has a way onto the pier; 89 yd on, beside it, the
    // next step to the ship ran 156 yd through the air, and the bot was rescued; the road map leads over the pier).
    constexpr float ShortReprobeYards = 40.0f;
    // (A destination right above or below counts too: a level-50 priest on the Cauldron's rim walked to its squad
    // leader 8 yd away on the map and 50 yd below it, beside the lift; no probe asked, no route, its straight steps
    // down refused every 30 s for two minutes, twice, 2026-11-27.)
    constexpr float ShortProbeHeight = 8.0f;
    if (mayRoute && direct <= settings.roadsMinDistance &&
        (direct > ShortProbeMin || std::fabs(player->GetPositionZ() - z) > ShortProbeHeight) &&
        (!task.shortProbed || std::fabs(task.shortX - x) + std::fabs(task.shortY - y) > 30.0f ||
         (!task.shortNoPath && Dist2d(player, task.shortFromX, task.shortFromY) > ShortReprobeYards)))
    {
        bool const hadPath = task.shortProbed && !task.shortNoPath;
        task.shortProbed = true;
        task.shortX = x;
        task.shortY = y;
        task.shortFromX = player->GetPositionX();
        task.shortFromY = player->GetPositionY();
        task.shortNoPath = !WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z);
        // Without a whole path the road map is asked now, unless a route was planned from here already. (Not only when
        // the path was lost on the way: a route planned before a flight from far away kept the walk from the landing
        // to Theramore's ship from asking the road map at all.)
        if (task.shortNoPath && (hadPath || !task.route.found || Dist2d(player, task.routeStartX, task.routeStartY) > ShortReprobeYards))
        {
            task.routePlanned = false;
            task.nextRoutePlan = 0;
        }
    }
    bool const shortNoPath = task.shortProbed && task.shortNoPath && direct <= settings.roadsMinDistance;
    bool const wantsRoute = mayRoute && (direct > settings.roadsMinDistance || shortNoPath);
    if (wantsRoute)
    {
        bool plan = !task.routePlanned || task.route.mapId != mapId ||
            std::fabs(task.routeDestX - x) + std::fabs(task.routeDestY - y) > 30.0f;
        if (!plan && task.route.found && task.routeIndex < task.route.points.size())
        {
            RoutePoint const& at = task.route.points[task.routeIndex];
            // While actively steering around a river/canal over a dry bridge, allow a wider detour radius before
            // aborting and replanning back into the wet link (NAV-5).
            float const strayCap = sDryBridgeWaypoints.count(player->GetGUID()) ? 650.0f : StrayDistance;
            plan = Dist2d(player, at.x, at.y) > strayCap && task.routeIndex > 0;
        }
        if (plan && now >= task.nextRoutePlan)
        {
            task.nextRoutePlan = now + RoutePlanGapMs;
            task.routePlanned = true;
            task.liftAt = 0; // a ride of the old route is not boarded (the planner does not plan during a ride)
            task.routeDestX = x;
            task.routeDestY = y;
            task.routeIndex = 0;
            task.routeTarget = -1;
            // Around the places the bot has set aside (where it kept dying or lost its fights), when there is a way around.
            uint8 const level = player->GetLevel();
            auto avoided = [&rt, mapId, level](float px, float py) { return rt.IsInAvoidedArea(mapId, px, py, level); };
            // And around the groups it cannot take (the risk model's answer for this bot).
            auto canTake = [&rt, player](uint8 count, uint8 crowdLevel) { return Risk::CanFight(player, rt, crowdLevel, count); };
            // Not from a node the bot twice did not get to for what stood before it (BotRuntime::NoteRefusedStart).
            RoadMap::LegCheck const walkable = LegCheckFor(player);
            float const hereX = player->GetPositionX(), hereY = player->GetPositionY();
            auto legs = [&rt, &walkable, hereX, hereY, now](RoutePoint const& from, RoutePoint const& to)
            {
                bool const firstLeg = std::fabs(from.x - hereX) + std::fabs(from.y - hereY) < 5.0f;
                return !(firstLeg && rt.IsRefusedStart(to.x, to.y, now)) && walkable(from, to);
            };
            task.route = sRoadMap.FindRoute(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z,
                player->GetTeamId(), level, rt.refusedStarts.empty() ? walkable : RoadMap::LegCheck(legs),
                rt.avoidAreas.empty() ? RoadMap::AvoidCheck() : RoadMap::AvoidCheck(avoided), canTake,
                task.wideStart ? RoadMap::CampOutStretch : RoadMap::CrowdStartStretch);
            // Repeated identical-route replan detector (NAV-5): if the same task replans the exact same route `via`
            // 3+ times without closing at least 80 yd toward its destination, drop RoadMap and hand off to openWay.
            if (task.route.found && !task.route.via.empty())
            {
                RouteLoopWatch& watch = sRouteLoopWatch[player->GetGUID()];
                if (watch.taskStartedAt == task.startedAt && watch.lastVia == task.route.via &&
                    direct + 80.0f > watch.bestDirectOnVia)
                {
                    if (++watch.sameViaCount >= 3)
                    {
                        LOG_INFO(ActivityLog, "activity: {} replanned the same route ({}) {} times without progress ({:.0f} yd left): "
                            "switching off the road map", player->GetName(), task.route.via, uint32(watch.sameViaCount), direct);
                        task.routeBlocked = true;
                        task.route.found = false;
                        sDryBridgeWaypoints.erase(player->GetGUID());
                        if (OpenWayAfterRefusal(player, rt))
                            return;
                        task.noWay = true;
                        return;
                    }
                }
                else
                {
                    watch.taskStartedAt = task.startedAt;
                    watch.lastVia = task.route.via;
                    watch.sameViaCount = 1;
                    watch.bestDirectOnVia = direct;
                }
            }
            // (Not for a walk that has no other way: any route is better than none.)
            // A travel is not walked straight in its place unless the path finder has a straight way, hop by hop: from
            // Theramore's pier the Shimmering Flats are 2256 yd away and 30702 yd by road (around the mountains, through
            // the Barrens). The travel there "found no route and walked straight", to the end of the pier and into the
            // pirates moored beside it, five times in six minutes, before its zone was set aside. It ends at once.
            bool farAround = false;
            if (task.route.found && !shortNoPath && task.route.length > task.route.direct * MaxDetour + 2000.0f)
            {
                float chain = 0.0f;
                if (task.kind == TaskKind::Travel && !task.retreat && !ChainReaches(player, x, y, z, chain))
                {
                    farAround = true;
                    task.noWay = true;
                    task.farAround = true;
                    LOG_INFO(ActivityLog, "activity: {} has no way worth walking to ({:.0f}, {:.0f}): the road ({}) is {:.0f} yd for "
                        "{:.0f} yd straight, and the path finder has no straight way", player->GetName(), x, y, task.route.via,
                        task.route.length, task.route.direct);
                }
                task.route.found = false;
            }
            // A short/medium walk (< ShortWalk = 1000 yd) whose road route makes a large detour (> 1.5x straight)
            // while the straight way passes the full walk safety gate (level margin, crowds, camps, avoided areas) and
            // is walkable hop-by-hop skips the detour. Using ChainReaches beyond a single PathGenerator's polygon limit
            // avoids 3x-5x road detours (e.g. Brewnall Village -> The Grizzled Den 448 yd vs 2395 yd road, Maclure
            // Vineyards -> Jasperlode Mine 873 yd vs 2569 yd road) and avoids 150-180 ms full-navmesh fallback queries.
            if (task.route.found && !shortNoPath && direct < ShortWalk && task.route.length > direct * ShortWalkDetour)
            {
                bool const beforeOnly = task.kind == TaskKind::Objective || task.kind == TaskKind::Grind ||
                    task.kind == TaskKind::Interact || task.kind == TaskKind::Event;
                float chain = 0.0f;
                if (StraightWayIsSafe(player, rt, x, y, z, beforeOnly) &&
                    (WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &chain) ||
                     ChainReaches(player, x, y, z, chain)) &&
                    chain <= std::min(task.route.length - 60.0f, direct * 1.6f + 100.0f))
                {
                    LOG_INFO(ActivityLog, "activity: {} takes the straight way ({:.0f} yd, {:.0f} yd straight) towards {} instead of the road ({}, {:.0f} yd)",
                        player->GetName(), chain, direct, task.targetName.empty() ? std::string("its target") : task.targetName,
                        task.route.via, task.route.length);
                    task.route.found = false;
                    task.walkX = task.walkY = 0.0f;
                    return WalkTo(player, rt, mapId, x, y, z);
                }
            }
            // No walk the path finder proves leads from where the bot stands to a node, it stands under the surface (a
            // cave, a hive, a building) and it came here on foot: the way it came first, then a route from there.
            // (Inside Hive'Ashi in Silithus the route began at the node above the hive; the path finder's partial path
            // towards it ended in a pocket 18 yd under the surface from which nothing led on or back, and a mage was
            // "rescued" there again and again, round 146. In the open, in a lake or on a snow field, the first stretch
            // of such a route is walked as before: the test turned two such walks into a minute's walk back.)
            constexpr float UnderSurfaceYards = 8.0f;
            auto underSurface = [player]()
            {
                float const surface = player->GetMap()->GetHeight(player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(),
                    MAX_HEIGHT, true, MAX_HEIGHT);
                return surface > INVALID_HEIGHT && surface - player->GetPositionZ() > UnderSurfaceYards;
            };
            // (But a whole path of the path finder to the target itself is walked: a paladin grinding inside Hive'Zora
            // turned to a Reaver 208 yd off in the hive, the route's start was a guess, and it walked back the way it
            // came, twice in two hours, the second time 91 s among the hive's packs, round 183.)
            if (task.route.found && task.route.startGuessed && underSurface() &&
                WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z))
            {
                task.route.found = false;
                return WalkTo(player, rt, mapId, x, y, z);
            }
            // The whole navmesh first, once per task (before the short-walk detour check below, so that a short walk
            // with a guessed start node is asked with the full 4000 yd): off a mesa or an isolated shack across a
            // river, the path finder does not see the way onto the road.
            bool navDeadEnd = false;
            if (task.route.found && task.route.startGuessed && !player->GetMap()->Instanceable() &&
                task.OpenTryDue(player->GetPositionX(), player->GetPositionY()))
            {
                float length = 0.0f;
                std::string navWhy;
                std::vector<NavPoint> corners;
                std::string unsafe;
                if (!sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &corners, &length,
                        player->GetMap(), &navWhy))
                {
                    navDeadEnd = true;
                    LOG_INFO(ActivityLog, "activity: {} finds no walk from ({:.0f}, {:.0f}, {:.0f}) to the road ({}) towards {}, and the navmesh "
                        "has none either: {}", player->GetName(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                        task.route.via, task.targetName.empty() ? std::string("its target") : task.targetName, navWhy);
                }
                // (The navmesh's way is the shortest, and it knows no creatures: Stonehorn, level 49, on a cliff above
                // the Southsea pirates' cove in Tanaris, took it four times in a minute, each time "its way led into the
                // middle of their camp" (32 creatures), and used its hearthstone, round 257.)
                else if (length <= 4000.0f && !NavWayIsSafe(player, rt, corners, unsafe))
                    LOG_INFO(ActivityLog, "activity: {} finds no walk from ({:.0f}, {:.0f}, {:.0f}) to the road ({}) towards {}, and the navmesh's "
                        "way ({:.0f} yd) does not do: {}", player->GetName(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                        task.route.via, task.targetName.empty() ? std::string("its target") : task.targetName, length, unsafe);
                else if (length <= 4000.0f)
                {
                    task.openWay = true;
                    task.navActive = false;
                    task.route.found = false;
                    LOG_INFO(ActivityLog, "activity: {} finds no walk from where it stands to the road ({}) towards {}: the navmesh has a way "
                        "of {:.0f} yd there ({:.0f} yd straight), and it walks that way", player->GetName(), task.route.via,
                        task.targetName.empty() ? std::string("its target") : task.targetName, length, player->GetExactDist(x, y, z));
                    return WalkTo(player, rt, mapId, x, y, z);
                }
                else
                    LOG_INFO(ActivityLog, "activity: {} finds no walk from ({:.0f}, {:.0f}, {:.0f}) to the road ({}) towards {}, and the navmesh's "
                        "way is {:.0f} yd", player->GetName(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                        task.route.via, task.targetName.empty() ? std::string("its target") : task.targetName, length);
            }
            // Exiting a disconnected district/island (e.g. Stormwind Park) onto a road route whose first node lies on
            // the main city navmesh: cross the hand-listed archway first before attempting the road (F-78).
            if (task.route.found && task.route.startGuessed && !sPathBridges.empty() && !task.route.points.empty() &&
                !player->GetMap()->Instanceable())
            {
                RoutePoint const& firstNode = task.route.points.front();
                if (BridgeGap(player, task, firstNode.x, firstNode.y, firstNode.z))
                {
                    BotDriver::PauseAI(player, 1500);
                    return;
                }
            }
            // A short walk the road map only reaches by a long detour — or by a single-node Euclidean guess with no
            // road links when the core's 148-polygon path finder could not reach the target in one pass (inside a city
            // whose travel nodes sit in a few hubs while the streets between districts have direct navmesh paths): ask
            // the whole navmesh before taking the detour or climbing up to a single hub node like Stormwind's flight
            // master roost.
            // (Tries of its own, ShortcutTryDue: what it refuses is no answer for the ways out of a dead end, L25.)
            bool const singleNodeShort = shortNoPath && task.route.nodes <= 1;
            if (task.route.found && direct < ShortWalk && (task.route.length > direct * ShortWalkDetour || singleNodeShort) &&
                !player->GetMap()->Instanceable() && task.ShortcutTryDue(player->GetPositionX(), player->GetPositionY()))
            {
                float length = 0.0f;
                std::string navWhy;
                std::vector<NavPoint> corners;
                std::string unsafe;
                // When replacing a dry RoadMap route with a short-walk navmesh shortcut, require a dry NAV_GROUND-only
                // way (FindDryWay) whenever both ends are dry so a mounted bot never ditches a road bridge (e.g. Elwynn
                // -> Duskwood) for a shorter wet river swim that go()'s PathCutsDeepWater then rejects (F-82).
                float const targetSurf = SwimSurface(player, x, y);
                bool const useDry = !IsSwimming(player) && (targetSurf <= INVALID_HEIGHT || z >= targetSurf - 0.25f);
                bool const foundNav = useDry
                    ? sDungeonNav.FindDryWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, corners, &length)
                    : sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &corners, &length,
                          player->GetMap(), &navWhy);
                float const maxLength = std::min(2500.0f, direct * 4.0f + 200.0f);
                std::string refusal;
                if (foundNav && !singleNodeShort && length + 60.0f >= task.route.length)
                    refusal = "it is not shorter than the road";
                else if (foundNav && length > maxLength)
                    refusal = Acore::StringFormat("it is longer than {:.0f} yd", maxLength);
                else if (foundNav && !NavWayIsSafe(player, rt, corners, unsafe))
                    refusal = unsafe;
                if (foundNav && refusal.empty())
                {
                    task.openWay = true;
                    task.navActive = false;
                    task.route.found = false;
                    LOG_INFO(ActivityLog, "activity: {} takes the navmesh's way ({:.0f} yd, {:.0f} yd straight) towards {} instead of the road "
                        "({}, {:.0f} yd)", player->GetName(), length, direct, task.targetName.empty() ? std::string("its target") : task.targetName,
                        task.route.via, task.route.length);
                    return WalkTo(player, rt, mapId, x, y, z);
                }
                // (A way it refuses says why: two such refusals left no line on the way to Andormu, L25.)
                if (foundNav)
                    LOG_INFO(ActivityLog, "activity: {} does not take the navmesh's way ({:.0f} yd, {:.0f} yd straight) towards {} instead of "
                        "the road ({}, {:.0f} yd): {}", player->GetName(), length, direct,
                        task.targetName.empty() ? std::string("its target") : task.targetName, task.route.via, task.route.length, refusal);
                // Entering or exiting a disconnected city district (e.g. Stormwind Park, Stormwind Keep Library): if
                // FindWay found no direct navmesh path and a hand-listed bridge joins our island to the target, walk
                // straight across the archway instead of detouring backwards to Stormwind City innkeeper (F-78).
                if (!sPathBridges.empty() && BridgeGap(player, task, x, y, z))
                {
                    BotDriver::PauseAI(player, 1500);
                    return;
                }
                // A 1-node road guess for a short walk with no path (e.g. Gerenzo Wrenchwhistle 89 yd up on the
                // disconnected Stonetalon waterwheel platform, F-92a): if neither the bot nor the route's sole node has
                // any navmesh walk to the destination (and no lift/bridge leads there), reject the bogus 1200+ yd detour
                // immediately so the task does not oscillate back and forth under the cliff for minutes.
                if (singleNodeShort && !foundNav && task.route.lifts.empty() && !task.route.points.empty() &&
                    (!useDry || !sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                        x, y, z, nullptr, nullptr, player->GetMap())))
                {
                    RoutePoint const& tail = task.route.points.back();
                    if (!sDungeonNav.FindWay(mapId, tail.x, tail.y, tail.z, x, y, z, nullptr, nullptr, player->GetMap()))
                        task.route.found = false;
                }
            }
            // Outdoor disconnected rock/cliff/ledge (F-92b): when startGuessed AND FindWay failed to both the target
            // and the route's first node (while not swimming and no BridgeGap led out), walk back the trail we came on
            // right away instead of burning 6 tasks / 2.5 min of nohead refusals before 8 refusals trigger StartTrailOut.
            bool const strandedOnLedge = navDeadEnd && !IsSwimming(player) && !task.route.points.empty() &&
                !sDungeonNav.FindWay(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                    task.route.points.front().x, task.route.points.front().y, task.route.points.front().z,
                    nullptr, nullptr, player->GetMap());
            if (task.route.found && task.route.startGuessed && (underSurface() || strandedOnLedge) &&
                StartTrailOut(player, rt, Acore::StringFormat("no walk leads from where it stands to the road ({}) towards {}",
                    task.route.via, task.targetName.empty() ? std::string("its target") : task.targetName)))
                return;
            task.routeStartAt = task.route.found ? now : 0;
            task.routeStartX = player->GetPositionX();
            task.routeStartY = player->GetPositionY();
            if (task.route.found)
                LOG_INFO(ActivityLog, "activity: {} takes the route {} ({:.0f} yd, {:.0f} yd straight; {})", player->GetName(),
                    task.route.via, task.route.length, task.route.direct, task.route.danger >= RoadMap::TownDanger ?
                        std::string("it leads through a town of the other side") :
                        Acore::StringFormat("strongest hostile creatures on it level {}", uint32(task.route.danger)));
            else if (!farAround && !task.retreat && (direct > settings.roadsMinDistance || shortNoPath))
            {
                // No route and no whole way of the path finder hop by hop: the walk does not start (the owner: no walk goes
                // blindly straight). (A warlock in the Searing Gorge "found no route for 2264 yd" to a vendor in the
                // Burning Steppes, walked straight, came onto a scaffold of the Cauldron and stood there.)
                float chain = 0.0f;
                TeamId const noRouteTeam = player->GetTeamId();
                bool const noRouteInTown = sRoadMap.InHostileTown(mapId, player->GetPositionX(), player->GetPositionY(), noRouteTeam);
                bool const straightCrossesTown = !noRouteInTown &&
                    sRoadMap.DangerAlong(mapId, player->GetPositionX(), player->GetPositionY(), x, y, noRouteTeam) >= RoadMap::TownDanger;
                if (straightCrossesTown || !ChainReaches(player, x, y, z, chain))
                {
                    // Check hand-listed navmesh crossings before declaring noWay (e.g. disconnected district; F-78).
                    if (!sPathBridges.empty() && BridgeGap(player, task, x, y, z))
                    {
                        BotDriver::PauseAI(player, 1500);
                        return;
                    }
                    // An island has no way on the ground: the water first, once per task. Kodahorn (34) was given
                    // the hand-in of "Claim Rackmore's Treasure!" at Rackmore's Chest on Ranazjar Isle, 680-850 yd
                    // off Desolace's coast; its travel ended "stuck" at once, twice, and the errand was given up for
                    // half an hour, again and again (round 257): the swim is armed only by a refused step, and a
                    // walk that never starts refuses none.
                    if (mapId == player->GetMapId() && task.SwimTryDue(player->GetPositionX(), player->GetPositionY()))
                    {
                        task.swimArmed = true;
                        if (StepSwim(player, task, x, y, z))
                            return;
                    }
                    // The whole navmesh before the walk counts as having none, once per task (L13b): with the road
                    // map's links out of Booty Bay cut, Thanegrim's walks out of the town found "no route" and ended at
                    // once, again and again, while the navmesh had ways of 509 and 740 yd (2026-12-03, round 5).
                    if (mapId == player->GetMapId() && OpenWayAfterRefusal(player, rt))
                        return;
                    task.noWay = true;
                    LOG_INFO(ActivityLog, "activity: {} finds no way to walk to ({:.0f}, {:.0f}): no route of the road map for {:.0f} yd, "
                        "and the path finder has no whole way there", player->GetName(), x, y, direct);
                }
                else
                {
                    LOG_INFO(ActivityLog, "activity: {} finds no route for {:.0f} yd to ({:.0f}, {:.0f}) and walks the path finder's way",
                        player->GetName(), direct, x, y);
                    task.ownSteps = true;
                    task.ownFailStreak = 0;
                    task.ownStepAt = 0;
                }
            }
            else if (!farAround)
            {
                LOG_INFO(ActivityLog, "activity: {} finds no route for {:.0f} yd to ({:.0f}, {:.0f}) and walks straight", player->GetName(),
                    direct, x, y);
                if (!task.straightSince && !task.noWay)
                {
                    task.straightSince = now ? now : 1;
                    task.straightX = player->GetPositionX();
                    task.straightY = player->GetPositionY();
                }
            }
        }
    }
    // A route given up for a step with no way on the ground (OrderService: "leaves its route") leaves the rest of the
    // walk without the road map, and its destination still wants a way: not NewRpg's walk towards it, which goes for
    // the nearest point it can get to. (From the floor of Un'Goro the route to Silithus began at Valor's Rest, 200 yd
    // up the passage the path finder has no way through; NewRpg walked a hunter 1100 yd the other way, into the Golakka
    // basin under Silithus's cliffs, whose ground the map counts to Silithus: the travel "arrived", and every way out of
    // the basin passed elite Stegodons, until its hearthstone, round 158.) Without a whole way of the path finder hop by
    // hop the walk has none, and the task's stuck rule ends it.
    if (task.routeBlocked && !task.noWay && !task.retreat && mapId == player->GetMapId() && !player->GetTransport() &&
        (direct > 20.0f || std::fabs(player->GetPositionZ() - z) > 3.5f) &&
        (!task.blockedProbed || std::fabs(task.blockedX - x) + std::fabs(task.blockedY - y) > 30.0f))
    {
        task.blockedProbed = true;
        task.blockedX = x;
        task.blockedY = y;
        float chain = 0.0f;
        if (!ChainReaches(player, x, y, z, chain))
        {
            if (!sPathBridges.empty())
            {
                task.bridgeSearched = false;
                if (BridgeGap(player, task, x, y, z))
                {
                    BotDriver::PauseAI(player, 1500);
                    return;
                }
            }
            // The whole navmesh first, once per task (L13b): the path finder sees 148 polygons of the loaded grids. Thanegrim
            // (45) left its route out of Booty Bay twice for a straight step through the cliff, and both tasks ended at once
            // ("no route, and it has not moved since") while the cut lines named navmesh ways of 740 and 509 yd.
            if (OpenWayAfterRefusal(player, rt))
                return;
            task.noWay = true;
            LOG_INFO(ActivityLog, "activity: {} has no way on the ground to ({:.0f}, {:.0f}) once it left its route: the path finder "
                "has no whole way there either ({:.0f} yd)", player->GetName(), x, y, direct);
            BotDriver::Rest(player);
            return;
        }
        task.ownSteps = true;
        task.ownFailStreak = 0;
        task.ownStepAt = 0;
    }
    // Not through a town of the other side (RoadMap::InHostileTown), whatever the task and the bot's level. The tasks
    // with a walk gate of their own (pickups, hand-ins, vendors, trainers, objectives, interactions, travels and the
    // walk to a dock) refuse such a way there on initial start, with their reasons; this catches the rest AND any gated
    // task whose route is replanned mid-walk through an enemy town (task.dangerChecked; NAV-13). A bot inside such a
    // town may walk out.
    // (The travels to an anvil or forge and to a waiting squad member have no gate of their own: a level-35 Horde miner
    // walked to the forge of Goldshire on one, round 244.)
    bool const gated = task.kind == TaskKind::Pickup || task.kind == TaskKind::TurnIn || task.kind == TaskKind::Vendor ||
        task.kind == TaskKind::Train || task.kind == TaskKind::Objective || task.kind == TaskKind::Interact ||
        task.kind == TaskKind::Voyage || (task.kind == TaskKind::Travel && !task.retreat && !task.hubFocus && !task.fetchSquad);
    if ((!gated || task.dangerChecked) && mapId == player->GetMapId() && !task.noWay && !player->GetTransport() &&
        (!task.townChecked || task.townRoute != task.route.found || std::fabs(task.townX - x) + std::fabs(task.townY - y) > 30.0f))
    {
        task.townChecked = true;
        task.townRoute = task.route.found;
        task.townX = x;
        task.townY = y;
        TeamId const team = player->GetTeamId();
        bool const inTown = sRoadMap.InHostileTown(mapId, player->GetPositionX(), player->GetPositionY(), team);
        // The road map's way leads through the town and a straight way the path finder has passes it by: that one. (A
        // level-28 Horde bot at Raynewood Retreat in Ashenvale was sent 351 yd out of a camp to the spirit healer of
        // Nightsong Woods; the path finder walks straight there, the road map's way of 1491 yd led past the Ashenvale
        // Sentinels 75 yd beside it, the walk was refused, and it went home by hearthstone, round 244.)
        constexpr float StraightMaxDetour = 1.6f;
        float chain = 0.0f;
        if (!inTown && task.route.found && task.route.danger >= RoadMap::TownDanger &&
            sRoadMap.DangerAlong(mapId, player->GetPositionX(), player->GetPositionY(), x, y, team) < RoadMap::TownDanger &&
            ChainReaches(player, x, y, z, chain) && chain <= task.route.direct * StraightMaxDetour + 100.0f)
        {
            LOG_INFO(ActivityLog, "activity: {} takes the straight way to ({:.0f}, {:.0f}) ({}): the road map's way ({}) leads through "
                "a town of the other side; the path finder has one of {:.0f} yd ({:.0f} yd straight) past it", player->GetName(), x, y,
                ToString(task.kind), task.route.via, chain, task.route.direct);
            task.route = RoadRoute();
            task.routeBlocked = true; // the rest of the task walks without the road map
            task.walkX = task.walkY = 0.0f;
            task.townRoute = false;
        }
        else if (!inTown && (task.route.found ? task.route.danger :
                sRoadMap.DangerAlong(mapId, player->GetPositionX(), player->GetPositionY(), x, y, team)) >= RoadMap::TownDanger)
        {
            if (OpenWayAfterRefusal(player, rt))
            {
                task.townRoute = false;
                return;
            }
            LOG_INFO(ActivityLog, "activity: {} does not walk to ({:.0f}, {:.0f}) ({}): the way{} leads through a town of the other "
                "side", player->GetName(), x, y, ToString(task.kind), task.route.found ? " (" + task.route.via + ")" : "");
            task.route = RoadRoute();
            task.noWay = true;
            BotDriver::Rest(player);
            return;
        }
    }
    // A straight walk for want of a route that does not get going (NewRpg has no path either and stands).
    if (task.straightSince && now - task.straightSince > StraightStartMs)
    {
        // (Not the rest the planner's own steps keep NewRpg in: with it the minute never ran out.)
        if (player->IsInCombat() || (BotDriver::GetRpgState(player) == RpgState::Rest && !task.ownSteps))
            task.straightSince = now; // a fight or a rest took the minute: once more
        else
        {
            if (Dist2d(player, task.straightX, task.straightY) < RouteStartDistance)
                task.noWay = true;
            task.straightSince = 0;
        }
    }
    else if (task.routePlanned && direct <= settings.roadsMinDistance && !shortNoPath)
        task.route.found = false; // the last stretch is a plain walk
    // (Not the route of a short walk that has no whole path: it is the only way there. It was thrown away in the tick
    // it was planned in, and the bot walked the straight line the ground guard refuses: a level-19 character stood
    // inside the Exodar, 59 yd beside and 141 yd below the flight master outside, for three quarters of an hour.)

    if (wantsRoute && task.route.found && !task.route.points.empty())
    {
        std::vector<RoutePoint> const& points = task.route.points;
        std::size_t const last = points.size() - 1;

        // The next ride on a lift of the route: its boarding stop is not passed until the ride took the bot to the
        // other stop (the two stand one above the other, sometimes less than PassHeight apart).
        std::size_t liftStop = last;
        uint32 liftEntry = 0;
        for (RoadRoute::Lift const& lift : task.route.lifts)
            if (lift.at >= task.routeIndex && lift.at < liftStop && lift.at + 1 <= last)
            {
                liftStop = lift.at;
                liftEntry = lift.entry;
            }
        // The furthest point the bot has reached, looking a stretch ahead of the last one.
        std::size_t const scanEnd = std::min<std::size_t>({ last, task.routeIndex + ScanPoints, liftStop });
        // (A point on another level is not reached: a route out of a building passes above or below itself.
        // Never mark a node > 6 yd above/below — e.g. Stormwind Gryphon Roost 10 yd above the alley — or the final
        // node of a shortNoPath detour as passed unless a walkable path actually reaches it; F-90.)
        auto pointPassed = [&](std::size_t i) -> bool
        {
            if (Dist2d(player, points[i].x, points[i].y) > PassDistance)
                return false;
            float const dz = std::fabs(points[i].z - player->GetPositionZ());
            if (dz > PassHeight)
                return false;
            if (dz > 6.0f || (shortNoPath && i == last))
                return WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                    points[i].x, points[i].y, points[i].z);
            return true;
        };
        for (std::size_t i = task.routeIndex; i <= scanEnd; ++i)
            if (pointPassed(i))
                task.routeIndex = uint32(i);

        // At the boarding stop of a lift: the planner boards and rides (StepLift); NewRpg rests meanwhile. (The stop is
        // the platform's own position there, which is not its floor: the lifts of Thunder Bluff have it 8 yd above.)
        constexpr float LiftBoardYards = 8.0f, LiftBoardHeight = 12.0f, LandingYards = 3.0f;
        bool const atLanding = liftEntry && task.routeIndex == liftStop &&
            LiftLanding(player, task, points[liftStop].x, points[liftStop].y, points[liftStop].z) &&
            Dist2d(player, task.liftLandX, task.liftLandY) <= LandingYards;
        if (task.route.found && liftEntry && !task.liftAt && task.routeIndex == liftStop &&
            (Dist2d(player, points[liftStop].x, points[liftStop].y) <= LiftBoardYards || atLanding) &&
            std::fabs(points[liftStop].z - player->GetPositionZ()) <= LiftBoardHeight)
        {
            task.liftAt = uint32(liftStop) + 1;
            task.liftEntry = liftEntry;
            task.liftSince = 0;
            task.liftRiding = false;
            task.liftGuid.Clear();
            task.liftToX = points[liftStop + 1].x;
            task.liftToY = points[liftStop + 1].y;
            task.liftToZ = points[liftStop + 1].z;
            BotDriver::Rest(player);
        }
        if (task.liftAt && StepLift(player, rt))
            return;

        // A route the bot does not get going on (nothing moved since it was planned): the straight walk, as before
        // routes existed, is tried instead.
        if (task.routeStartAt && now - task.routeStartAt > RouteStartMs)
        {
            if (Dist2d(player, task.routeStartX, task.routeStartY) < RouteStartDistance)
            {
                LOG_INFO(ActivityLog, "activity: {} has not moved {} s after taking its route: it walks straight instead", player->GetName(),
                    RouteStartMs / IN_MILLISECONDS);
                task.route.found = false;
            }
            task.routeStartAt = 0;
        }

        // Past the last node: the rest is a plain walk to the destination.
        if (task.route.found && task.routeIndex >= last && pointPassed(last))
            task.route.found = false;

        if (task.route.found)
        {
            // The point about AheadDistance along the route from where the bot is (the points of a link lie 5 to 60 yd
            // apart: a fixed number of points ahead was a walk of up to 280 yd in one step).
            // A bot that is not on the route yet (the walk to its first node) goes to that point itself: the step to
            // a point farther along is not the walk the route was checked for (from the Wild Shore the node at the
            // graveyard above Booty Bay is a walk; a point 80 yd on, down in the tunnel, is 14 yd of rock away).
            std::size_t target = task.routeIndex;
            bool const onRoute = Dist2d(player, points[target].x, points[target].y) <= OnRouteDistance;
            float const aheadDist = player->IsMounted() ? 105.0f : AheadDistance;
            float const retargetDist = player->IsMounted() ? 55.0f : RetargetDistance;
            float const bridgeDist = player->IsMounted() ? 32.0f : 18.0f;
            // (Not past the boarding stop of the next lift: the bot walks to the stop and waits there.
            // Also stop before a hand-listed ga_path_bridge endpoint or a sharp hairpin/switchback — e.g. Booty Bay's
            // 150-degree U-turn into the Cape tunnel past bridge #7 — so mounted lookahead never cuts through rock.)
            RoutePoint const& routeStart = points[task.routeIndex];
            for (float along = 0.0f; onRoute && target < liftStop && along < aheadDist; ++target)
            {
                if (target > task.routeIndex)
                {
                    bool atBridge = false;
                    for (PathBridge const& b : sPathBridges)
                    {
                        if (b.mapId != mapId)
                            continue;
                        if ((Dist2d(points[target].x, points[target].y, b.a.x, b.a.y) <= 10.0f &&
                                std::fabs(points[target].z - b.a.z) <= 6.0f) ||
                            (Dist2d(points[target].x, points[target].y, b.b.x, b.b.y) <= 10.0f &&
                                std::fabs(points[target].z - b.b.z) <= 6.0f))
                        {
                            atBridge = true;
                            break;
                        }
                    }
                    if (atBridge)
                        break;
                }
                float const seg = std::sqrt((points[target + 1].x - points[target].x) * (points[target + 1].x - points[target].x) +
                    (points[target + 1].y - points[target].y) * (points[target + 1].y - points[target].y));
                float const nextAlong = along + seg;
                if (target > task.routeIndex && nextAlong >= 24.0f &&
                    nextAlong > Dist2d(routeStart.x, routeStart.y, points[target + 1].x, points[target + 1].y) * 1.35f + 10.0f)
                    break;
                along = nextAlong;
            }
            bool moveOn = task.routeTarget < 0 || std::size_t(task.routeTarget) > last;
            if (!moveOn && target > std::size_t(task.routeTarget))
            {
                RoutePoint const& current = points[std::size_t(task.routeTarget)];
                moveOn = task.routeIndex >= std::size_t(task.routeTarget) || Dist2d(player, current.x, current.y) <= retargetDist;
            }
            bool bridgeReady = false;
            if (auto bit = sDryBridgeWaypoints.find(player->GetGUID()); bit != sDryBridgeWaypoints.end())
                bridgeReady = Dist2d(player, bit->second.first, bit->second.second) <= bridgeDist;
            bool const lost = BotDriver::GetRpgState(player) != RpgState::GoCamp && now - task.lastAssert >= AssertGapMs;
            if (!player->IsMounted() && !rt.onFoot && !rt.lootWaits && !rt.rest.active && !rt.escape.active &&
                direct >= 45.0f && mapId == player->GetMapId())
            {
                RoutePoint const& aheadPt = points[moveOn ? target : std::size_t(std::max<int32>(task.routeTarget, 0))];
                if (BotDriver::TryMountForTravel(player, aheadPt.x, aheadPt.y, aheadPt.z, direct))
                    return;
            }
            if (moveOn || lost || bridgeReady || task.ownSteps)
            {
                RoutePoint point = points[moveOn ? target : std::size_t(std::max<int32>(task.routeTarget, 0))];
                if (moveOn)
                    task.routeTarget = int32(target);
                // (The boarding stop of a lift: its landing, LiftLanding.)
                std::size_t const toward = std::size_t(std::max<int32>(task.routeTarget, 0));
                if (liftEntry && toward == liftStop && LiftLanding(player, task, point.x, point.y, point.z))
                    point = RoutePoint{ task.liftLandX, task.liftLandY, task.liftLandZ };
                // A route that ends at a ship transport node in the water (e.g. Ship (The Bravery) at z = 0) while the
                // task walks to the dry pier beside it: walk to the dry pier destination instead of the water node so
                // the bot does not jump off the pier into the harbor on its final stretch.
                else if (toward == last && std::fabs(x - point.x) + std::fabs(y - point.y) <= 50.0f)
                {
                    float const water = player->GetMap()->GetWaterLevel(point.x, point.y);
                    if (water > INVALID_HEIGHT && point.z <= water + 1.5f && z >= water + 2.0f)
                        point = RoutePoint{ x, y, z };
                }
                // A point of the road map under or over the ground the path finder walks on goes onto that ground: the
                // road up to Thunder Bluff's Hunter Rise lies 3 yd under the ramp, the core's path to such a point ended
                // short of it, the ground guard refused the climb ("no way leads back down"), and an undead warlock
                // left its route and stood 14 minutes at the ramp's foot, round 260. (The nearest ground: a point on a
                // road under a bridge keeps the road.)
                else
                {
                    constexpr float PointAcross = 2.0f;   // sideways
                    constexpr float PointUpDown = 5.0f;   // up or down
                    constexpr float PointOffYards = 1.0f; // nearer than this: the point is on the ground
                    float gx = 0.0f, gy = 0.0f, gz = 0.0f;
                    if (NavmeshGroundNear(player, point.x, point.y, point.z, PointAcross, PointUpDown, gx, gy, gz) &&
                        std::fabs(gz - point.z) > PointOffYards)
                        point = RoutePoint{ gx, gy, gz };
                }
                go(point.x, point.y, point.z);
                task.lastAssert = now;
                task.walkX = point.x;
                task.walkY = point.y;
            }
            return;
        }
    }

    // Straight to the destination. Also when NewRpg still walks to a point of a route that was given up meanwhile.
    if (!player->IsMounted() && !rt.onFoot && !rt.lootWaits && !rt.rest.active && !rt.escape.active &&
        direct >= 45.0f && mapId == player->GetMapId() && BotDriver::TryMountForTravel(player, x, y, z, direct))
        return;
    bool bridgeReady = false;
    if (auto bit = sDryBridgeWaypoints.find(player->GetGUID()); bit != sDryBridgeWaypoints.end())
        bridgeReady = Dist2d(player, bit->second.first, bit->second.second) <= (player->IsMounted() ? 32.0f : 18.0f);
    bool const otherTarget = std::fabs(task.walkX - x) + std::fabs(task.walkY - y) > 5.0f;
    if (otherTarget || bridgeReady || task.ownSteps || (BotDriver::GetRpgState(player) != RpgState::GoCamp && now - task.lastAssert >= AssertGapMs))
    {
        go(x, y, z);
        task.lastAssert = now;
        task.walkX = x;
        task.walkY = y;
    }
}

namespace
{
    constexpr float CampPi = 3.14159265f;

    float PointToSegmentDist2d(float px, float py, float ax, float ay, float bx, float by)
    {
        float const vx = bx - ax;
        float const vy = by - ay;
        float const lenSq = vx * vx + vy * vy;
        float t = 0.0f;
        if (lenSq > 0.0001f)
            t = std::clamp(((px - ax) * vx + (py - ay) * vy) / lenSq, 0.0f, 1.0f);
        float const cx = ax + vx * t;
        float const cy = ay + vy * t;
        return std::hypot(px - cx, py - cy);
    }

    bool IsQuestKillEntry(Quest const* quest, uint32 entry)
    {
        if (!quest || !entry)
            return false;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            if (quest->RequiredNpcOrGo[i] > 0 && uint32(quest->RequiredNpcOrGo[i]) == entry)
                return true;
        return false;
    }

    bool IsCampGuard(Player const* player, Creature const* creature, Quest const* quest, TaskKind kind, SpawnPoint const& spot,
        InteractionPlan const* plan = nullptr)
    {
        if (!creature || !creature->IsAlive() || creature->IsPet() || creature->IsTotem() || creature->IsCritter() ||
            creature->IsCivilian() || creature->IsInEvadeMode())
            return false;
        if (creature->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC))
            return false;
        if (!creature->IsHostileTo(player) || !player->IsHostileTo(creature) || !player->IsValidAttackTarget(creature))
            return false;
        // Trivial grey mobs more than 6 levels below the bot do not require camp flanking or peeling.
        if (int32(creature->GetLevel()) + 6 < int32(player->GetLevel()))
            return false;
        // On kill/drop objectives, the objective's own target creature is not a guard to flank away from.
        if (kind == TaskKind::Objective && !spot.gameObject)
            if ((spot.entry && creature->GetEntry() == spot.entry) || IsQuestKillEntry(quest, creature->GetEntry()))
                return false;
        // Nor for an interaction the creatures of its plan (to act on, to kill beside its totem, ...): the bot flanked and
        // killed the oozes of "Corrosion Prevention" as camp guards (the bug triage's #21).
        if (kind == TaskKind::Interact && plan && QuestInteraction::PlanCreature(*plan, creature->GetEntry()))
            return false;
        return true;
    }

    struct CampAreaGuardCheck
    {
        Player const* player;
        Quest const* quest;
        TaskKind kind;
        SpawnPoint spot;
        float cx, cy, cz;
        float radius;
        float maxDz;
        InteractionPlan const* plan = nullptr;

        bool operator()(Creature* c) const
        {
            if (!IsCampGuard(player, c, quest, kind, spot, plan))
                return false;
            if (std::fabs(c->GetPositionZ() - cz) > maxDz)
                return false;
            return std::hypot(c->GetPositionX() - cx, c->GetPositionY() - cy) <= radius;
        }
    };

    struct HostileNearbyCheck
    {
        Player const* player;
        float radius;
        float maxDz;

        bool operator()(Creature* c) const
        {
            if (!c || !c->IsAlive() || c->IsPet() || c->IsTotem() || c->IsCritter() || c->IsCivilian() || c->IsInEvadeMode())
                return false;
            if (c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC))
                return false;
            if (!c->IsHostileTo(player) || !player->IsHostileTo(c) || !player->IsValidAttackTarget(c))
                return false;
            if (std::fabs(c->GetPositionZ() - player->GetPositionZ()) > maxDz)
                return false;
            return player->GetExactDist2d(c) <= radius;
        }
    };
}

void OrderService::StepCaveWay(Player* player, BotRuntime& rt, float& x, float& y, float& z)
{
    Map* map = player->GetMap();
    BotTask& task = rt.task;
    if (!map || map->IsDungeon() || map->IsBattlegroundOrArena() || player->GetTransport() || task.openWay)
        return;

    // Never treat capital cities or sanctuaries (e.g. Stormwind shops/forges/archways, Darnassus Temple Gardens,
    // Ironforge, Undercity) as wild caves: cities have full RoadMap/navmesh routing and overhead roofs/arches trigger
    // false cave detours. Check both the sub-area and its parent zone since sub-areas often omit AREA_FLAG_CAPITAL (F-60).
    auto isCapitalOrSanctuary = [](AreaTableEntry const* entry)
    {
        return entry && (entry->flags & (AREA_FLAG_CAPITAL | AREA_FLAG_SLAVE_CAPITAL | AREA_FLAG_SLAVE_CAPITAL2 | AREA_FLAG_SANCTUARY)) != 0;
    };
    uint32 const destAreaId = map->GetAreaId(player->GetPhaseMask(), x, y, z);
    if (AreaTableEntry const* destArea = destAreaId ? sAreaTableStore.LookupEntry(destAreaId) : nullptr)
        if (isCapitalOrSanctuary(destArea) || (destArea->zone && isCapitalOrSanctuary(sAreaTableStore.LookupEntry(destArea->zone))))
            return;

    // A call with one of the cave route's own waypoints as its destination is the same walk: the route rewrites the
    // destination to its next waypoint at the end of this function, and what WalkTo does with that point afterwards
    // (the straight way, the navmesh's way, a route planned to it) comes back here with it. Such a call is judged by
    // the destination the cave route was found for. (Zalinja, 56, in Tanaris: the route through the tunnel of the
    // Caverns of Time to Andormu, 219 yd under the desert, was found, the straight-way recursion came back with the
    // tunnel's mouth as its destination, 675 yd from Andormu, the reset below took that for a new target and dropped
    // the route, and the road map led onto the desert above Andormu, which was set aside for two hours, L25,
    // 2026-12-03.)
    if (task.caveLooked)
        for (RoutePoint const& wp : task.caveWay)
            if (std::fabs(wp.x - x) < 0.5f && std::fabs(wp.y - y) < 0.5f && std::fabs(wp.z - z) < 0.5f)
            {
                x = task.caveForX;
                y = task.caveForY;
                z = task.caveForZ;
                break;
            }

    // Reset cached cave route when the task destination moves materially.
    if (task.caveLooked && (Dist2d(x, y, task.caveForX, task.caveForY) > 8.0f || std::fabs(z - task.caveForZ) > 4.0f))
    {
        task.caveLooked = false;
        task.caveActive = false;
        task.caveWay.clear();
        task.caveIndex = 0;
    }

    // Do not hijack long cross-city or cross-zone walks before RoadMap gets the bot near the destination, nor
    // intermediate RoadMap waypoints inside mountain pass tunnels (e.g. Dun Morogh's North Gate Pass) where the bot is
    // simply following the road straight through rather than entering a wild cave destination.
    // (Not a route planned to one of the cave route's own waypoints: the walk to the cave's mouth is routed as any walk,
    // and that route's destination is the mouth, not the task's target. This guard took it for a long walk's road and
    // ended the cave guidance on the next tick, L25.)
    auto routeForCave = [&task]()
    {
        if (!task.caveActive)
            return false;
        for (RoutePoint const& wp : task.caveWay)
            if (Dist2d(wp.x, wp.y, task.routeDestX, task.routeDestY) <= 40.0f)
                return true;
        return false;
    };
    if (task.route.found && Dist2d(x, y, task.routeDestX, task.routeDestY) > 120.0f && !routeForCave())
    {
        if (task.caveActive)
        {
            task.caveActive = false;
            LOG_INFO(ActivityLog, "activity: {} leaves its way through the cave to ({:.0f}, {:.0f}, {:.0f}): it follows the road map's route "
                "to ({:.0f}, {:.0f}) first", player->GetName(), x, y, z, task.routeDestX, task.routeDestY);
        }
        return;
    }
    float const d2 = Dist2d(player, x, y);
    if (!task.caveActive && d2 > 200.0f)
        return;

    uint32 const phaseMask = player->GetPhaseMask();
    if (!task.caveLooked)
    {
        task.caveLooked = true;
        task.caveForX = x;
        task.caveForY = y;
        task.caveForZ = z;

        if (IsUnderRoof(map, phaseMask, x, y, z, 7.0f))
        {
            float const dz = std::fabs(player->GetPositionZ() - z);
            // Skip normal city shops, hallways, and archways that are already cleanly reachable on the same floor
            // (prevents hijacking e.g. Stormwind vendors or the Deeprun Tram entrance when a direct dry path exists).
            float directWalkLen = 0.0f;
            bool const directReachable = dz <= 10.0f &&
                WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z, &directWalkLen) &&
                directWalkLen <= d2 * 2.5f + 80.0f;
            bool const botUnderRoof = IsUnderRoof(map, phaseMask, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), 6.0f);
            bool const alreadySameFloor = botUnderRoof && d2 <= 45.0f && dz <= 6.0f && PathEndsAt(player, x, y, z);
            if (!directReachable && !alreadySameFloor && (!botUnderRoof || dz > 6.0f || d2 > 45.0f))
            {
                if (std::optional<CaveRoute> const cave = FindCaveNavRoute(player, x, y, z); cave && cave->waypoints.size() >= 2)
                {
                    // Verify the chosen cave entrance is actually reachable from the bot without crossing a solid
                    // rock roof/floor or looping > 500 yd around a multi-level cavern (e.g. Searing Gorge Slag Pit:
                    // bot on lower ramp z=198 directly underneath upper entrance z=209, 1,187 yd around; NAV-15).
                    float const entD2 = Dist2d(player, cave->entrance.x, cave->entrance.y);
                    float const entDz = std::fabs(player->GetPositionZ() - cave->entrance.z);
                    bool entranceUsable = true;
                    if (!WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                            cave->entrance.x, cave->entrance.y, cave->entrance.z))
                    {
                        float entNavLen = 0.0f;
                        if ((entD2 <= 30.0f && entDz > 6.0f) ||
                            !sDungeonNav.FindWay(map->GetId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                                cave->entrance.x, cave->entrance.y, cave->entrance.z, nullptr, &entNavLen, map) ||
                            entNavLen > std::max(entD2 * 4.0f + 150.0f, 500.0f))
                            entranceUsable = false;
                    }
                    if (entranceUsable)
                    {
                        task.caveWay.clear();
                        task.caveWay.reserve(cave->waypoints.size());
                        for (CavePoint const& wp : cave->waypoints)
                            task.caveWay.push_back(RoutePoint{ wp.x, wp.y, wp.z });
                        task.caveActive = true;
                        task.caveIndex = 0;
                        LOG_INFO(ActivityLog, "activity: {} routes to underground target ({:.0f}, {:.0f}, {:.0f}) via cave entrance ({:.0f}, {:.0f}, {:.0f}) ({} waypoints)",
                            player->GetName(), x, y, z, cave->entrance.x, cave->entrance.y, cave->entrance.z, task.caveWay.size());
                    }
                }
            }
        }
    }

    if (!task.caveActive || task.caveWay.empty())
        return;

    bool const botUnderRoof = IsUnderRoof(map, phaseMask, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), 6.0f);

    // If the bot has already entered the cave/bunker (past the entrance waypoint or under the same roof) and is close
    // to the actual destination on the same floor with a direct path, finish cave guidance early. Do not cancel while
    // still outside before the entrance waypoint — dwarven bunkers (e.g. Algaz Station) can have a straight terrain
    // path under the solid wall/floor while the NPC sits 7 yd higher inside the WMO.
    if ((task.caveIndex > 0 || botUnderRoof) && d2 <= 45.0f && std::fabs(player->GetPositionZ() - z) <= 6.0f &&
        WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), x, y, z))
    {
        task.caveActive = false;
        return;
    }

    // Advance past reached waypoints (and allow snapping onto a deeper tunnel waypoint if already inside).
    for (std::size_t i = task.caveIndex; i < task.caveWay.size(); ++i)
    {
        RoutePoint const& wp = task.caveWay[i];
        float const reach = (i == 0 && !botUnderRoof) ? 14.0f : 12.0f;
        if (Dist2d(player, wp.x, wp.y) <= reach && std::fabs(player->GetPositionZ() - wp.z) <= 6.0f)
            task.caveIndex = i + 1;
    }

    if (task.caveIndex >= task.caveWay.size())
    {
        task.caveActive = false;
        return;
    }

    // If the bot walked underneath or above the entrance waypoint across a solid ceiling/floor (e.g. Searing Gorge
    // Slag Pit lower ramp z=198 directly under upper entrance z=209; NAV-15), snap to a deeper waypoint on the
    // bot's floor or drop cave guidance instead of retrying 12 yd vertically into the roof.
    if (task.caveIndex == 0)
    {
        RoutePoint const& ent = task.caveWay[0];
        if (Dist2d(player, ent.x, ent.y) <= 18.0f && std::fabs(player->GetPositionZ() - ent.z) > 6.0f &&
            !WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), ent.x, ent.y, ent.z))
        {
            bool snapped = false;
            for (std::size_t i = 1; i < task.caveWay.size(); ++i)
                if (Dist2d(player, task.caveWay[i].x, task.caveWay[i].y) <= 30.0f &&
                    std::fabs(player->GetPositionZ() - task.caveWay[i].z) <= 6.0f)
                {
                    task.caveIndex = i;
                    snapped = true;
                    break;
                }
            if (!snapped)
            {
                task.caveActive = false;
                LOG_INFO(ActivityLog, "activity: {} drops cave guidance to ({:.0f}, {:.0f}, {:.0f}): cave entrance ({:.0f}, {:.0f}, {:.0f}) lies {:.0f} yd vertically across a ceiling/floor",
                    player->GetName(), x, y, z, ent.x, ent.y, ent.z, std::fabs(player->GetPositionZ() - ent.z));
                return;
            }
        }
    }

    // Look ahead up to 35 yd along the cave chain once past the entrance so OwnStep walks smoothly instead of stopping every 12 yd.
    std::size_t targetIdx = task.caveIndex;
    if (task.caveIndex > 0)
    {
        float ahead = 0.0f;
        while (targetIdx + 1 < task.caveWay.size())
        {
            float const seg = Dist2d(task.caveWay[targetIdx].x, task.caveWay[targetIdx].y,
                task.caveWay[targetIdx + 1].x, task.caveWay[targetIdx + 1].y);
            if (ahead + seg > 35.0f)
                break;
            ahead += seg;
            ++targetIdx;
        }
    }

    RoutePoint const& next = task.caveWay[targetIdx];
    x = next.x;
    y = next.y;
    z = next.z;

    // Once past the cave entrance, step along the tunnel directly so NewRpg does not route back over the roof.
    if (task.caveIndex > 0)
    {
        task.ownSteps = true;
        task.ownFromX = player->GetPositionX();
        task.ownFromY = player->GetPositionY();
        task.route.found = false;
    }
}

bool OrderService::StepCampApproach(Player* player, BotRuntime& rt, float fx, float fy, float fz)
{
    Map* map = player->GetMap();
    BotTask& task = rt.task;
    if (!map || map->IsDungeon() || map->IsBattlegroundOrArena() || player->IsInCombat() || player->GetTransport())
        return false;
    if (task.caveActive || task.openWay || !task.swim.empty())
        return false;
    if (Group const* grp = player->GetGroup(); grp && grp->GetMembersCount() >= 3)
        return false;
    if (task.kind != TaskKind::Interact && task.kind != TaskKind::TurnIn && task.kind != TaskKind::Pickup && task.kind != TaskKind::Objective)
        return false;

    BotTask::CampPlan& plan = task.campPlan;
    if (plan.refuse || plan.stageReached)
        return false;

    float const distFinal = Dist2d(player, fx, fy);
    if (distFinal > 95.0f || distFinal < 44.0f)
        return false;

    uint32 const now = std::max<uint32>(getMSTime(), 1);
    bool const needsPlan = !plan.plannedAt || plan.questId != task.questId ||
        Dist2d(plan.fx, plan.fy, fx, fy) > 5.0f || getMSTimeDiff(plan.plannedAt, now) >= 90 * IN_MILLISECONDS;

    if (needsPlan)
    {
        plan = BotTask::CampPlan();
        plan.questId = task.questId;
        plan.fx = fx;
        plan.fy = fy;
        plan.plannedAt = now;

        Quest const* quest = task.questId ? sObjectMgr->GetQuestTemplate(task.questId) : nullptr;
        std::list<Creature*> guards;
        CampAreaGuardCheck check{ player, quest, task.kind, task.spot, fx, fy, fz, 70.0f, 16.0f,
            task.kind == TaskKind::Interact ? &task.plan : nullptr };
        Acore::CreatureListSearcher<CampAreaGuardCheck> searcher(player, guards, check);
        Cell::VisitObjects(player, searcher, 170.0f);

        uint32 guardsNearTarget = 0;
        for (Creature const* g : guards)
            if (Dist2d(g->GetPositionX(), g->GetPositionY(), fx, fy) <= 26.0f)
                ++guardsNearTarget;
        if (!guardsNearTarget)
            return false;

        uint32 const phaseMask = player->GetPhaseMask();
        struct BearingCandidate
        {
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            float ang = 0.0f;
            float score = 0.0f;
            uint32 outerLinked = 0;
            uint32 strongestLevel = 0;
            bool hasLethal = false;
        };
        std::vector<BearingCandidate> candidates;
        candidates.reserve(12);

        for (int b = 0; b < 12; ++b)
        {
            float const ang = float(b) * (2.0f * CampPi / 12.0f);
            float const sx = fx + std::cos(ang) * 40.0f;
            float const sy = fy + std::sin(ang) * 40.0f;
            float const sz = map->GetHeight(phaseMask, sx, sy, fz + 12.0f, true, 35.0f);
            if (sz <= INVALID_HEIGHT || std::fabs(sz - fz) > 10.0f)
                continue;
            if (map->IsInWater(phaseMask, sx, sy, sz, player->GetCollisionHeight()) || Escape::WaterDepth(player, sx, sy, sz) > 0.5f)
                continue;

            BearingCandidate cand;
            cand.sx = sx;
            cand.sy = sy;
            cand.sz = sz;
            cand.ang = ang;
            for (Creature const* g : guards)
            {
                float const gx = g->GetPositionX();
                float const gy = g->GetPositionY();
                float const dTarget = Dist2d(gx, gy, fx, fy);
                if (dTarget <= 12.0f)
                    continue;
                float const dStage = Dist2d(gx, gy, sx, sy);
                float const dSeg = PointToSegmentDist2d(gx, gy, sx, sy, fx, fy);
                if (dStage <= 16.0f || dSeg <= 18.0f)
                {
                    uint32 const str = Escape::StrengthOfCreature(g);
                    bool const lethal = g->isElite() || int32(str) >= int32(player->GetLevel()) + 3;
                    cand.score += lethal ? 100.0f : 1.0f;
                    cand.hasLethal = cand.hasLethal || lethal;
                    ++cand.outerLinked;
                    cand.strongestLevel = std::max(cand.strongestLevel, str);
                }
            }
            cand.score += 0.002f * Dist2d(player, sx, sy);
            candidates.push_back(cand);
        }

        if (candidates.empty())
            return false;

        std::sort(candidates.begin(), candidates.end(), [](BearingCandidate const& a, BearingCandidate const& b)
        {
            return a.score < b.score;
        });

        BearingCandidate const* chosen = nullptr;
        bool anySafeBearing = false;
        for (BearingCandidate const& cand : candidates)
        {
            bool const bearable = !cand.hasLethal && (cand.outerLinked <= 3 ||
                Risk::CanFight(player, rt, uint8(std::min<uint32>(cand.strongestLevel, 255)), 3));
            if (bearable)
                anySafeBearing = true;
            if (!chosen && bearable && PathEndsAt(player, cand.sx, cand.sy, cand.sz))
            {
                chosen = &cand;
                break;
            }
        }

        if (!anySafeBearing)
        {
            plan.refuse = true;
            LOG_INFO(ActivityLog, "activity: {} finds no safe flanking angle to {} ({} guards around target; every bearing has lethal or >3 linked guards)",
                player->GetName(), task.targetName.empty() ? std::string("quest spot") : task.targetName, guardsNearTarget);
            return false;
        }
        if (!chosen)
            return false;

        // Evaluate 55-yd outer ring danger to choose CW vs CCW arc.
        float ringDanger[12] = {};
        for (int b = 0; b < 12; ++b)
        {
            float const ang = float(b) * (2.0f * CampPi / 12.0f);
            float const rx = fx + std::cos(ang) * 55.0f;
            float const ry = fy + std::sin(ang) * 55.0f;
            for (Creature const* g : guards)
            {
                if (Dist2d(g->GetPositionX(), g->GetPositionY(), rx, ry) <= 22.0f)
                {
                    uint32 const str = Escape::StrengthOfCreature(g);
                    bool const lethal = g->isElite() || int32(str) >= int32(player->GetLevel()) + 3;
                    ringDanger[b] += lethal ? 10.0f : 1.0f;
                }
            }
        }

        auto bearingOf = [](float ang)
        {
            float norm = std::fmod(ang, 2.0f * CampPi);
            if (norm < 0.0f)
                norm += 2.0f * CampPi;
            return int(std::lround(norm / (2.0f * CampPi / 12.0f))) % 12;
        };
        int const startB = bearingOf(std::atan2(player->GetPositionY() - fy, player->GetPositionX() - fx));
        int const endB = bearingOf(chosen->ang);
        float ccwCost = 0.0f;
        for (int b = startB; b != endB; b = (b + 1) % 12)
            ccwCost += ringDanger[b] + 0.1f;
        float cwCost = 0.0f;
        for (int b = startB; b != endB; b = (b + 11) % 12)
            cwCost += ringDanger[b] + 0.1f;

        plan.stageX = chosen->sx;
        plan.stageY = chosen->sy;
        plan.stageZ = chosen->sz;
        plan.stageAng = chosen->ang;
        plan.arcDir = (ccwCost <= cwCost) ? 1 : -1;
        plan.hasStage = true;
        plan.progressX = player->GetPositionX();
        plan.progressY = player->GetPositionY();
        plan.progressSince = now;

        LOG_INFO(ActivityLog, "activity: {} flanks {} ({} guards) via 40 yd bearing {:.0f} deg ({} arc)",
            player->GetName(), task.targetName.empty() ? std::string("quest spot") : task.targetName,
            guardsNearTarget, plan.stageAng * 180.0f / CampPi, plan.arcDir > 0 ? "CCW" : "CW");
    }

    if (!plan.hasStage)
        return false;

    // If an isolated outer guard is already right in front of us, peel it immediately.
    if (Creature* outer = FindCampGuardToPeel(player, rt, fx, fy, fz); outer && player->GetExactDist2d(outer) <= 32.0f)
    {
        plan.stageReached = true;
        return false;
    }

    if (Dist2d(player, plan.stageX, plan.stageY) <= 14.0f)
    {
        plan.stageReached = true;
        return false;
    }

    // Anti-stuck safeguard: stop orbiting if geometry blocks progress for 6 seconds.
    if (Dist2d(player, plan.progressX, plan.progressY) >= 3.0f)
    {
        plan.progressX = player->GetPositionX();
        plan.progressY = player->GetPositionY();
        plan.progressSince = now;
    }
    else if (getMSTimeDiff(plan.progressSince, now) >= 6 * IN_MILLISECONDS)
    {
        plan.stageReached = true;
        return false;
    }

    float const curAng = std::atan2(player->GetPositionY() - fy, player->GetPositionX() - fx);
    float delta = (plan.arcDir > 0) ? (plan.stageAng - curAng) : (curAng - plan.stageAng);
    while (delta < 0.0f)
        delta += 2.0f * CampPi;
    while (delta >= 2.0f * CampPi)
        delta -= 2.0f * CampPi;

    float wx = plan.stageX, wy = plan.stageY, wz = plan.stageZ;
    if (delta > 1.05f)
    {
        float const stepAng = curAng + float(plan.arcDir) * 0.85f;
        float const orbitR = std::clamp(distFinal, 48.0f, 65.0f);
        float const tx = fx + std::cos(stepAng) * orbitR;
        float const ty = fy + std::sin(stepAng) * orbitR;
        float const tz = map->GetHeight(player->GetPhaseMask(), tx, ty, player->GetPositionZ() + 12.0f, true, 35.0f);
        if (tz > INVALID_HEIGHT && std::fabs(tz - fz) <= 10.0f && std::fabs(tz - player->GetPositionZ()) <= 10.0f &&
            !map->IsInWater(player->GetPhaseMask(), tx, ty, tz, player->GetCollisionHeight()) &&
            PathEndsAt(player, tx, ty, tz))
        {
            wx = tx;
            wy = ty;
            wz = tz;
        }
    }

    if (OwnStep(player, task, player->GetMapId(), wx, wy, wz))
        return true;
    if ((wx != plan.stageX || wy != plan.stageY) && OwnStep(player, task, player->GetMapId(), plan.stageX, plan.stageY, plan.stageZ))
        return true;

    plan.stageReached = true;
    return false;
}

Creature* OrderService::FindCampGuardToPeel(Player* player, BotRuntime const& rt, float fx, float fy, float fz) const
{
    Map* map = player->GetMap();
    if (!map || map->IsDungeon() || map->IsBattlegroundOrArena() || !player->IsAlive() || player->IsInCombat() || rt.pull.active)
        return nullptr;
    if (Group const* grp = player->GetGroup(); grp && grp->GetMembersCount() >= 3)
        return nullptr;

    BotTask const& task = rt.task;
    float const maxTargetDist = (task.kind == TaskKind::Objective) ? 45.0f : 75.0f;
    float const distToFinal = Dist2d(player, fx, fy);
    if (distToFinal > maxTargetDist)
        return nullptr;

    std::list<Creature*> nearby;
    HostileNearbyCheck check{ player, 50.0f, 12.0f };
    Acore::CreatureListSearcher<HostileNearbyCheck> searcher(player, nearby, check);
    Cell::VisitObjects(player, searcher, 52.0f);
    if (nearby.empty())
        return nullptr;

    uint32 const now = getMSTime();
    Quest const* quest = task.questId ? sObjectMgr->GetQuestTemplate(task.questId) : nullptr;
    Creature* best = nullptr;
    float bestScore = 0.0f;

    for (Creature* c : nearby)
    {
        float const dHero = player->GetExactDist2d(c);
        if (dHero > 34.0f || std::fabs(c->GetPositionZ() - player->GetPositionZ()) > 10.0f)
            continue;
        if (!IsCampGuard(player, c, quest, task.kind, task.spot, task.kind == TaskKind::Interact ? &task.plan : nullptr))
            continue;
        if (auto itr = rt.undyingFoes.find(c->GetGUID()); itr != rt.undyingFoes.end() && now < itr->second)
            continue;
        uint32 const str = Escape::StrengthOfCreature(c);
        if (c->isElite() || str >= uint32(player->GetLevel()) + 4)
            continue;
        if (!player->IsWithinLOSInMap(c))
            continue;

        float const dTarget = Dist2d(c->GetPositionX(), c->GetPositionY(), fx, fy);
        float const dSeg = PointToSegmentDist2d(c->GetPositionX(), c->GetPositionY(),
            player->GetPositionX(), player->GetPositionY(), fx, fy);
        bool const guardsTarget = dTarget <= 26.0f && std::fabs(c->GetPositionZ() - fz) <= 14.0f;
        bool const blocksPath = dSeg <= 18.0f && dTarget < distToFinal + 6.0f;
        if (!guardsTarget && !blocksPath)
            continue;

        uint32 pack = 0;
        for (Creature const* other : nearby)
        {
            if (other == c)
                continue;
            float const dPair = c->GetExactDist2d(other);
            if (dPair <= 12.0f || (dPair <= 16.0f && Escape::WouldAssist(other, c, player)))
                ++pack;
        }
        if (!Risk::CanFight(player, rt, uint8(std::min<uint32>(str, 255)), uint8(std::min<uint32>(pack + 1, 255))))
            continue;

        float const score = dHero + float(pack) * 8.0f + (pack ? 15.0f : 0.0f);
        if (!best || score < bestScore)
        {
            best = c;
            bestScore = score;
        }
    }
    return best;
}
