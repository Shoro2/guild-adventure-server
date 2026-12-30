/*
 * GroundGuard implementation. See GroundGuard.h.
 */

#include "GroundGuard.h"
#include "RazorgoreGate.h"
#include "GameObject.h"
#include "InstanceScript.h"
#include "RunTrace.h"
#include "BotDriver.h"
#include "CellImpl.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "PathGenerator.h"
#include "PathProbe.h"
#include "Player.h"
#include "RoadMap.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";

    // BWL's navmesh can route straight through the closed portcullis.
    // Keep checking until the boss dies, including gaps between waves
    // and the entire second phase. The instance owns the gate.
    bool BlockedByRazorgoreGate(Player* player, PathGenerator const* path, float x, float y, float z)
    {
        if (!player || player->GetMapId() != 469 || !player->IsInWorld() || !player->IsAlive() ||
            player->GetPositionZ() < 400.0f || player->GetPositionZ() > 420.0f || !BotDriver::GetAI(player))
            return false;
        auto const* instance = player->GetInstanceScript();
        if (!instance)
            return false;
        float const from = RazorgoreGate::Depth(player->GetPositionX(), player->GetPositionY());
        auto blocked = [from](float px, float py, float pz)
        {
            return RazorgoreGate::Outside(px, py, pz) && RazorgoreGate::Depth(px, py) > from;
        };
        if (!blocked(x, y, z) && (!path || std::none_of(path->GetPath().begin(), path->GetPath().end(),
            [&](auto const& p) { return blocked(p.x, p.y, p.z); })))
            return false;
        if (instance->GetBossState(RazorgoreGate::Encounter) != DONE)
            return true;
        if (from <= 0.0f)
            if (GameObject* gate = player->FindNearestGameObject(RazorgoreGate::Entry, 140.0f, true))
                return gate->GetGoState() == GO_STATE_READY;
        return false;
    }

    // Whether the path finder has walkable ground at a point. The core looks for a polygon of the navmesh within 3 yd of
    // it across (and 50 yd up or down); for a character without one at either end it builds no way but a straight line
    // (PathGenerator::BuildPolyPath: a player "can fly" there), and with no navmesh tile at all the same. A polygon more
    // than 7 yd away (the path finder's "far from the navmesh") is no ground at the point either: the foot of a rock
    // under its face.
    bool HasNavmeshAt(Player* player, float x, float y, float z)
    {
        EnsureNavmesh(player, x, y, x, y);
        PathGenerator probe(player);
        if (!probe.CalculatePath(x, y, z, x, y, z, false))
            return false;
        if (probe.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_FARFROMPOLY))
            return false;
        // And near the navmesh's surface, not only near a polygon: the core takes a polygon within 7 yd for one the point
        // lies on, and a point on the rock beside Light's Hope 3 to 6 yd above the slope at its foot counted as walkable
        // ground; a chase climbed onto it from there and the bot was rescued from its top again, round 161.
        constexpr float SurfaceYards = 3.0f;
        G3D::Vector3 const& surface = probe.GetActualEndPosition();
        float const dx = surface.x - x, dy = surface.y - y, dz = surface.z - z;
        return dx * dx + dy * dy + dz * dz <= SurfaceYards * SurfaceYards;
    }

    // A walk from walkable ground to a point that has none, not in the water: the bot stands off the navmesh where it
    // ends, nothing leads it on from there, and the rescue takes it off again. (A Noxious Plaguebat hangs on a rock beside
    // Light's Hope whose top the navmesh does not cover; for a character the core turns every walk to it into a straight
    // line, which from the hill above or the rock's foot runs on the ground and so passed the other rules: bots stood on
    // the rock and were rescued from it again and again, rounds 151 to 153.)
    // At the edge of its floor's mesh, on a ledge, the path finder takes the polygon right below a character for the one it
    // stands on, and the path's first steps lead over the edge: a "normal" path all the same. (Naxxramas, 2026-12-27: two
    // mages stood at the edge of the way to the Four Horsemen, their walk to their tank 24 yd away began on the floor 11 yd
    // below, 383 yd round, and one of them stood down there through the fight until it died.) Only where the mesh of its own
    // floor is beside it. The drops a dungeon needs are straight lines (DungeonNav), not paths.
    bool StartsOnFloorBelow(Player* player, PathGenerator const& path)
    {
        constexpr float NearStart = 8.0f, DropYards = 4.0f, DropSlope = 1.8f, Across = 4.0f, UpDown = 1.9f;
        Movement::PointsArray const& line = path.GetPath();
        G3D::Vector3 last(player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
        float gone = 0.0f;
        for (std::size_t i = 1; i < line.size() && gone < NearStart; ++i)
        {
            float const drop = last.z - line[i].z, flat = std::hypot(line[i].x - last.x, line[i].y - last.y);
            if (drop >= DropYards && drop > flat * DropSlope)
            {
                // (The nearest point of a polygon whose box touches may lie far below: characters thrown onto a ledge without a
                // mesh of its own were refused the way off it, Temple of Ahn'Qiraj, 2026-12-27.)
                float x = 0.0f, y = 0.0f, z = 0.0f;
                return NavmeshGroundNear(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), Across, UpDown, x, y, z) &&
                    std::fabs(z - player->GetPositionZ()) <= UpDown && player->GetExactDist2d(x, y) <= Across;
            }
            gone += (line[i] - last).length();
            last = line[i];
        }
        return false;
    }

    // Whether a straight line runs through a wall: the map's static models (a building's walls are WMOs) block the line
    // between the two places at chest height. The checks below sample the ground under a line and see a floor on both
    // sides of a wall; a bot of a player's guild walked through a wall of Stormwind's Trade District, where the navmesh
    // has a whole way round (2026-11-28). (Doodads, trees and planters, are left out: they do not stop a walk.)
    bool ThroughWall(Player* player, float x, float y, float z)
    {
        constexpr float ChestYards = 1.5f;
        return !player->GetMap()->isInLineOfSight(player->GetPositionX(), player->GetPositionY(), player->GetPositionZ() + ChestYards,
            x, y, z + ChestYards, player->GetPhaseMask(), LINEOFSIGHT_CHECK_VMAP, VMAP::ModelIgnoreFlags::M2);
    }

    // Whether a walk leads from a point to the road: to one of the three nodes of the road map nearest to it within 300 yd
    // (true when no node is that near: nothing to tell).
    bool ReachesRoad(Player* player, float x, float y, float z)
    {
        constexpr float RoadYards = 300.0f;
        constexpr uint8 NodesLooked = 3;
        float minDistance = 0.0f;
        bool any = false;
        for (uint8 i = 0; i < NodesLooked; ++i)
        {
            RoutePoint node;
            std::string name;
            if (!sRoadMap.FindNearestNode(player->GetMapId(), x, y, minDistance, RoadYards, node, name))
                break;
            any = true;
            if (WalkReaches(player, x, y, z, node.x, node.y, node.z))
                return true;
            minDistance = std::hypot(node.x - x, node.y - y) + 0.01f;
        }
        return !any;
    }

    bool EndsOffTheNavmesh(Player* player, float x, float y, float z)
    {
        if (player->GetMap()->IsInWater(player->GetPhaseMask(), x, y, z, player->GetCollisionHeight()))
            return false;
        return !HasNavmeshAt(player, x, y, z) &&
            HasNavmeshAt(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
    }

    // Where a forward leap (Blink: TARGET_DEST_CASTER_FRONT_LEAP) of a character ends, worked out as the core does it
    // (Spell::SelectImplicitDestTargets): in steps of 2 yd along its facing, each step onto the ground the map has there
    // (terrain and models, 25 yd up or down), back 0.6 yd at a wall, the height of the shore kept over water. The core
    // picks the place only when the spell is cast, after its check, and never asks the navmesh about it: a Blink from the
    // top of a slope follows the slope down, and over water from a ledge it ends in the air at the ledge's height. A bot
    // has no fall of its own: it stays there, with no way on from a place without navmesh (Discord report of v0.2.2,
    // "Mage blink keeps blinking into mid-air and making the bot stuck"; reproduced 2026-12-03 in the Eastern
    // Plaguelands: Probemage blinked from (1992, -4114, 81) facing east and stood at (2004, -4114, 68), 13 yd down the
    // slope, where the navmesh has no ground).
    void PredictFrontLeap(Player* player, float distance, float& outX, float& outY, float& outZ)
    {
        Map* map = player->GetMap();
        uint32 const phasemask = player->GetPhaseMask();
        float const collisionHeight = player->GetCollisionHeight();
        float const startx = player->GetPositionX(), starty = player->GetPositionY(), startz = player->GetPositionZ();
        float const orientation = player->GetOrientation();
        float destx = startx + distance * std::cos(orientation);
        float desty = starty + distance * std::sin(orientation);
        float destz = startz;
        float ground = map->GetHeight(phasemask, startx, starty, startz + GROUND_HEIGHT_TOLERANCE);
        bool const isCasterInWater = player->IsInWater();
        if (player->HasUnitMovementFlag(MOVEMENTFLAG_FALLING) && !(startz - ground < distance))
        {
            float z = startz;
            bool const col = map->GetMapCollisionData().GetStaticTree().GetObjectHitPos(startx, starty, z, destx, desty, z, destx, desty, z, -0.5f);
            bool const dcol = map->GetMapCollisionData().GetDynamicTree().GetObjectHitPos(phasemask, startx, starty, z, destx, desty, z, destx, desty, z, -0.5f);
            if (col || dcol)
            {
                destx -= 0.6f * std::cos(orientation);
                desty -= 0.6f * std::sin(orientation);
            }
            outX = destx;
            outY = desty;
            outZ = z;
            return;
        }

        float tstX = 0.0f, tstY = 0.0f, tstZ = 0.0f, prevX = 0.0f, prevY = 0.0f, prevZ = 0.0f;
        float tstZ1 = 0.0f, tstZ2 = 0.0f, tstZ3 = 0.0f, srange = 0.0f, srange1 = 0.0f, srange2 = 0.0f, srange3 = 0.0f;
        float const maxtravelDistZ = 2.65f;
        float overdistance = 0.0f, totalpath = 0.0f, beforewaterz = 0.0f;
        bool inwater = false, wcol = false;
        float const step = 2.0f;
        uint8 const numChecks = uint8(std::ceil(std::fabs(distance / step)));
        if (!numChecks)
        {
            outX = startx;
            outY = starty;
            outZ = startz;
            return;
        }
        float const deltaX = (destx - startx) / numChecks;
        float const deltaY = (desty - starty) / numChecks;
        for (int j = 1; j < numChecks + 1; ++j)
        {
            prevX = startx + float(j - 1) * deltaX;
            prevY = starty + float(j - 1) * deltaY;
            tstX = startx + float(j) * deltaX;
            tstY = starty + float(j) * deltaY;
            prevZ = j < 2 ? startz : tstZ;

            tstZ = map->GetHeight(phasemask, tstX, tstY, prevZ + maxtravelDistZ, true);
            ground = tstZ;
            if (!isCasterInWater)
            {
                if (map->IsInWater(phasemask, tstX, tstY, tstZ, collisionHeight))
                {
                    if (!(beforewaterz != 0.0f))
                        beforewaterz = prevZ;
                    tstZ = beforewaterz;
                    srange = std::sqrt((tstY - prevY) * (tstY - prevY) + (tstX - prevX) * (tstX - prevX));
                }
            }
            else if (map->IsInWater(phasemask, tstX, tstY, tstZ, collisionHeight))
            {
                prevZ = startz;
                tstZ = startz;
                srange = std::sqrt((tstY - prevY) * (tstY - prevY) + (tstX - prevX) * (tstX - prevX));
                inwater = true;
                if (std::fabs(tstZ - ground) < 2.0f)
                    wcol = true;
            }

            bool const stepInWater = map->IsInWater(phasemask, tstX, tstY, tstZ, collisionHeight);
            if ((!stepInWater && tstZ != beforewaterz) || wcol)
            {
                if (inwater && !stepInWater)
                    inwater = false;
                tstZ1 = map->GetHeight(phasemask, tstX, tstY, prevZ + maxtravelDistZ, true, 25.0f);
                tstZ2 = map->GetHeight(phasemask, tstX, tstY, prevZ, true, 25.0f);
                tstZ3 = map->GetHeight(phasemask, tstX, tstY, prevZ - maxtravelDistZ / 2, true, 25.0f);
                float const flat = (tstY - prevY) * (tstY - prevY) + (tstX - prevX) * (tstX - prevX);
                srange1 = std::sqrt(flat + (tstZ1 - prevZ) * (tstZ1 - prevZ));
                srange2 = std::sqrt(flat + (tstZ2 - prevZ) * (tstZ2 - prevZ));
                srange3 = std::sqrt(flat + (tstZ3 - prevZ) * (tstZ3 - prevZ));
                if (srange1 < srange2)
                {
                    tstZ = tstZ1;
                    srange = srange1;
                }
                else if (srange3 < srange2)
                {
                    tstZ = tstZ3;
                    srange = srange3;
                }
                else
                {
                    tstZ = tstZ2;
                    srange = srange2;
                }
            }

            destx = tstX;
            desty = tstY;
            destz = tstZ;
            totalpath += srange;
            if (totalpath > distance)
                overdistance = totalpath - distance;

            bool const col = map->GetMapCollisionData().GetStaticTree().GetObjectHitPos(prevX, prevY, prevZ + 0.5f, tstX, tstY, tstZ + 0.5f, tstX, tstY, tstZ, -0.5f);
            bool const dcol = map->GetMapCollisionData().GetDynamicTree().GetObjectHitPos(phasemask, prevX, prevY, prevZ + 0.5f, tstX, tstY, tstZ + 0.5f, tstX, tstY, tstZ, -0.5f);
            if (col || dcol || (overdistance > 0.0f && !map->IsInWater(phasemask, tstX, tstY, ground, collisionHeight)) ||
                (std::fabs(prevZ - tstZ) > maxtravelDistZ && tstZ > prevZ))
            {
                if (overdistance > 0.0f && overdistance < 1.0f)
                {
                    destx = prevX + overdistance * std::cos(orientation);
                    desty = prevY + overdistance * std::sin(orientation);
                }
                else
                {
                    destx = tstX - 0.6f * std::cos(orientation);
                    desty = tstY - 0.6f * std::sin(orientation);
                }
                float const destz1 = map->GetHeight(phasemask, destx, desty, prevZ + maxtravelDistZ, true, 25.0f);
                float const destz2 = map->GetHeight(phasemask, destx, desty, prevZ, true, 25.0f);
                float const destz3 = map->GetHeight(phasemask, destx, desty, prevZ - maxtravelDistZ / 2, true, 25.0f);
                float const flat = (desty - prevY) * (desty - prevY) + (destx - prevX) * (destx - prevX);
                srange1 = std::sqrt(flat + (destz1 - prevZ) * (destz1 - prevZ));
                srange2 = std::sqrt(flat + (destz2 - prevZ) * (destz2 - prevZ));
                srange3 = std::sqrt(flat + (destz3 - prevZ) * (destz3 - prevZ));
                if (srange1 < srange2)
                    destz = destz1;
                else if (srange3 < srange2)
                    destz = destz3;
                else
                    destz = destz2;
                if (inwater && destz < prevZ && !wcol)
                    destz = prevZ;
                if ((deltaX > 0 && startx > destx) || (deltaX < 0 && startx < destx) ||
                    (deltaY > 0 && starty > desty) || (deltaY < 0 && starty < desty))
                {
                    destx = startx;
                    desty = starty;
                    destz = startz;
                }
                break;
            }
        }
        outX = destx;
        outY = desty;
        outZ = destz;
    }
    // How far under a floor a way may end: the core puts a swimmer a hair under a lake's floor (2 yd until round 183:
    // a step that ended 1.9 yd under it passed, and the bot went on into the ground from there).
    constexpr float UnderFloorYards = 1.0f;

    // How far a swimmer's way ends under the floor of the water: out of the water there (the core counts no water under
    // the ground), no floor under the end (the terrain is the lowest floor), and the top of the ground at least 2 yd
    // above it (0 = it does not). A lake's floor rises toward its shore, and a straight swim to a creature on the slope,
    // or a chase beside it, ends inside the ground: Shamanheal fought Plague Ravagers in Lake Mereldar and stood 2.6 and
    // 3.5 yd under its floor afterwards, rescued twice from one spot, round 154. The 3 yd through solid ground a swim may
    // run (SwimmerSolid) and the steps under 3 yd that are not looked at let it through.
    float UnderTheFloor(Player* player, float x, float y, float z)
    {
        Map const* map = player->GetMap();
        uint32 const phaseMask = player->GetPhaseMask();
        // (In water only above the terrain: the core counts water down to 2 yd under the ground, so a swim that ended
        // under a lake's floor still "was in water", round 184.)
        float const terrain = map->GetGridHeight(x, y);
        bool const underTerrain = terrain > INVALID_HEIGHT && z < terrain - UnderFloorYards;
        if (!underTerrain && map->IsInWater(phaseMask, x, y, z, player->GetCollisionHeight()))
            return 0.0f;
        float const top = map->GetHeight(phaseMask, x, y, MAX_HEIGHT, true, MAX_HEIGHT);
        if (top <= INVALID_HEIGHT || z > top - UnderFloorYards)
            return 0.0f;
        return map->GetHeight(phaseMask, x, y, z + 2.0f, true, 100.0f) <= INVALID_HEIGHT ? top - z : 0.0f;
    }

    // How far a point lies under the terrain with no floor under it (0 = it does not): a walker that ends there stands
    // inside the ground. The terrain first (cheap); only a point below it asks the map for a floor (a cave's).
    float UnderTheGround(Player* player, float x, float y, float z)
    {
        Map const* map = player->GetMap();
        float const terrain = map->GetGridHeight(x, y);
        if (terrain <= INVALID_HEIGHT || z > terrain - UnderFloorYards)
            return 0.0f;
        uint32 const phaseMask = player->GetPhaseMask();
        return map->GetHeight(phaseMask, x, y, z + 2.0f, true, 100.0f) <= INVALID_HEIGHT ? terrain - z : 0.0f;
    }

    // Refusals older than this do not count any more.
    constexpr uint32 RefusalWindowMs = MINUTE * IN_MILLISECONDS;
    // One log line per character at most this often.
    constexpr uint32 LogGapMs = 30 * IN_MILLISECONDS;
    // A movement shorter than this is a step on the spot (turning, a small correction).
    constexpr float MinDistance = 3.0f;
    // A swimmer's movement may run this far through solid ground (LeavesTheGround's own limit for it), or this far
    // through the air (bank transitions; PathProbe skips water samples from offGround, so air for a swimmer means
    // flying above water or land).
    constexpr float SwimmerSolid = 3.0f;
    constexpr float SwimmerAir = 8.0f;
}

GroundGuard& GroundGuard::Instance()
{
    static GroundGuard instance;
    return instance;
}

// (Loatheb's room, 2026-12-30: the lid of the pit at (2882, -3969) is no wider than a hand from its rim, and there the model has no
// floor. A tank's next step to him, 1.3 yd, ended in that gap, the core put it on the pit's floor three yards below, and it stood in
// the slime under the lid, with no way up, until it was dead.)
bool GroundGuard::InCrack(Player* player, float& x, float& y, float& z)
{
    constexpr float DeepYards = 1.5f;  // below the floor on both sides
    constexpr float BesideYards = 1.0f;
    constexpr float SearchUp = 4.0f;
    Map* map = player->GetMap();
    uint32 const phase = player->GetPhaseMask();
    auto floorAt = [&](float px, float py) { return map->GetHeight(phase, px, py, z + SearchUp, true, SearchUp + 2.0f); };
    // (A floor over the point itself: it lies under a bridge or a lid, not in a gap of one.)
    if (floorAt(x, y) > z + 1.0f)
        return false;
    uint32 across = 0;
    float bestX = 0.0f, bestY = 0.0f, bestZ = 0.0f, best = 0.0f;
    for (uint32 step = 0; step < 4; ++step)
    {
        float const angle = float(step) * float(M_PI) / 4.0f;
        float const dx = BesideYards * std::cos(angle), dy = BesideYards * std::sin(angle);
        float const one = floorAt(x + dx, y + dy), other = floorAt(x - dx, y - dy);
        if (one < z + DeepYards || other < z + DeepYards || std::fabs(one - other) > 1.0f)
            continue;
        ++across;
        for (float const side : { 1.0f, -1.0f })
            if (float const yards = player->GetExactDist2d(x + side * dx, y + side * dy); !best || yards < best)
            {
                best = yards;
                bestX = x + side * dx;
                bestY = y + side * dy;
                bestZ = side > 0.0f ? one : other;
            }
    }
    if (!across)
        return false;
    x = bestX;
    y = bestY;
    z = bestZ;
    return true;
}

bool GroundGuard::MayMove(Player* player, PathGenerator const& path, bool usesPath, float x, float y, float z)
{
    if (!GetSettings().pathsStayOnGround || !player || !player->IsInWorld())
        return true;
    // Only characters the AI plays. Not on a ship or zeppelin (the deck is no floor of the map), not flying or dead
    // (a ghost may take the short way).
    if (!BotDriver::GetAI(player) || player->GetTransport() || !player->IsAlive() || player->IsInFlight() || player->IsFlying() ||
        player->GetVehicle())
        return true;
    // The grids on the way are created for the next movement (this one's path is computed already: with a grid that did
    // not exist it is a straight line, which the checks below refuse).
    EnsureNavmesh(player, player->GetPositionX(), player->GetPositionY(), x, y);
    // A swimmer leaves no ground by swimming, whatever is or is not under its feet; only a way through solid ground
    // counts for it: the straight line from the sea floor to a place ashore runs into the rising slope and ends under
    // the map (a bot 28 yd under an islet off Auberdine).
    bool const swimming = IsSwimming(player);
    // (And a walker: a step that ends inside the ground, deeper than it starts, is no way. A priest fought Blighted
    // Surges in Lake Mereldar, its swim ended a little under the lake's sloping floor, where the core counts no water,
    // and its next steps, a walker's of under 3 yd, went on into the shore: it was rescued 3.4 yd under the ground,
    // round 183. Up to 1 yd under the floor passes: the core puts a swimmer there.)
    // (Where the movement ends: a plain navmesh path is walkable ground by construction, its mesh may lie a little under
    // the terrain on a slope; a straight line ends where it was sent.)
    float underFloor = swimming ? UnderTheFloor(player, x, y, z) : 0.0f;
    if (swimming && usesPath && path.GetPath().size() >= 2)
    {
        G3D::Vector3 const& end = path.GetPath().back();
        underFloor = std::max(underFloor, UnderTheFloor(player, end.x, end.y, end.z));
    }
    if (!swimming && !(usesPath && path.GetPathType() == PATHFIND_NORMAL))
    {
        G3D::Vector3 end(x, y, z);
        if (usesPath && path.GetPath().size() >= 2)
            end = path.GetPath().back();
        if (float const deep = UnderTheGround(player, end.x, end.y, end.z);
            deep > 0.0f && deep > UnderTheGround(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ()) - 0.25f)
            underFloor = deep;
    }
    // Nobody steps into a crack of the floor: beside it instead.
    if (!swimming && player->GetMap()->IsDungeon())
    {
        G3D::Vector3 end(x, y, z);
        if (usesPath && path.GetPath().size() >= 2)
            end = path.GetPath().back();
        float const from = player->GetPositionZ();
        if (end.z < from - 1.5f && InCrack(player, end.x, end.y, end.z) && end.z > from - 1.5f)
        {
            constexpr uint32 AgainMs = 1000;
            uint32 const at = std::max<uint32>(getMSTime(), 1);
            bool again = false;
            {
                std::lock_guard lock(_lock);
                uint32& last = _crackAt[player->GetGUID()];
                again = last && getMSTimeDiff(last, at) < AgainMs;
                if (!again)
                    last = at;
            }
            if (!again)
            {
                LOG_INFO(ActivityLog, "activity: {} steps beside a crack of the floor at ({:.1f}, {:.1f}, {:.1f}) on map {}, not into it",
                    player->GetName(), x, y, z, player->GetMapId());
                // (Not from within the start of the movement it takes the place of.)
                player->m_Events.AddEventAtOffset([player, end]()
                {
                    if (player->IsAlive() && player->IsInWorld() && !player->isMoving() && !player->HasUnitState(UNIT_STATE_NOT_MOVE | UNIT_STATE_CONTROLLED) &&
                        player->GetExactDist2d(end.x, end.y) > 0.3f)
                        player->GetMotionMaster()->MovePoint(0, end.x, end.y, end.z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, false);
                }, 1ms);
            }
            return false;
        }
    }
    // Even on PATHFIND_NORMAL, broken cave/mine navmesh seams (e.g. Drywhisker Gorge, Westfall/Duskwood mines) can
    // step off a solid cave floor into void beneath the WMO floor. Refuse stepping from solid ground down into void
    // while terrain or a cave floor lies overhead.
    if (!swimming && !underFloor && usesPath && path.GetPathType() == PATHFIND_NORMAL && path.GetPath().size() >= 2)
    {
        G3D::Vector3 const& end = path.GetPath().back();
        if (end.z < player->GetPositionZ() - 1.0f &&
            !player->GetMap()->IsInWater(player->GetPhaseMask(), end.x, end.y, end.z, player->GetCollisionHeight()))
        {
            Map* map = player->GetMap();
            uint32 const phase = player->GetPhaseMask();
            float const startFloor = map->GetHeight(phase, player->GetPositionX(), player->GetPositionY(),
                player->GetPositionZ() + 2.0f, true, 12.0f);
            float const endFloor = map->GetHeight(phase, end.x, end.y, end.z + 2.0f, true, 100.0f);
            if (startFloor > INVALID_HEIGHT && endFloor <= INVALID_HEIGHT)
            {
                float const above = map->GetHeight(phase, end.x, end.y, end.z + 20.0f, true, 19.0f);
                float const top = map->GetHeight(phase, end.x, end.y, MAX_HEIGHT, true, MAX_HEIGHT);
                // Outdoors on a PATHFIND_NORMAL path, Recast's voxel mesh on steep lakeside banks/porches (e.g.
                // exiting Lakeshire Inn upstairs to (-9263, -2125, 63)) can sit up to PathProbe's HumpAbove (4 yd)
                // below the outdoor surface while PathProbe reports 0 solid / 0 air. Keep the strict 1.5 yd void
                // check indoors (cave/mine WMO seams; F-54).
                PositionFullTerrainStatus status;
                map->GetFullTerrainStatusForPosition(phase, end.x, end.y,
                    above > end.z + 1.5f ? above : end.z, DEFAULT_COLLISION_HEIGHT, status);
                float const maxHump = status.outdoors ? 4.5f : 1.5f;
                if (above > end.z + maxHump)
                    underFloor = above - end.z;
                else if (top > end.z + maxHump)
                    underFloor = top - end.z;
            }
        }
    }
    // A short step up onto a place without navmesh is looked at too: a chase climbed the face of the rock beside Light's
    // Hope in steps of 3 yd and less toward the plaguebat on its top, round 154.
    // (Steps of half a yard up count: a chase moves in small ones.)
    // (And from a place without navmesh too: once the first step is off it, the next ones started there and passed. A
    // hunter's chase of a Living Decay at a Rich Thorium Vein in the Eastern Plaguelands climbed 17 yd up the slope
    // beside the vein so, round 179.)
    // (And a straight line of any length from a place without navmesh: EndsOffTheNavmesh asks only for a walk that
    // starts on it, so once a bot stood on the rock's slope beside Light's Hope (off the navmesh, 6 yd above its foot)
    // an 8 yd straight line up onto its top passed every rule and it was rescued from there, round 221. Up onto ground
    // the navmesh does not cover is no way from anywhere.)
    constexpr float StepRiseYards = 0.5f;
    float const distance = player->GetExactDist(x, y, z);
    bool const climbsOffMesh = !swimming && (distance < MinDistance || !usesPath) && z - player->GetPositionZ() >= StepRiseYards &&
        !player->GetMap()->IsInWater(player->GetPhaseMask(), x, y, z, player->GetCollisionHeight()) && !HasNavmeshAt(player, x, y, z);
    if (!underFloor && !climbsOffMesh && distance < MinDistance)
    {
        // MoveSplineInit recalculates even a two-point path. In the
        // Firemaw doorway a 2 yd sidestep on the same floor resolved
        // to an endpoint 14 yd below it. Check the actual path before
        // taking the short-step shortcut. A rejected flank is optional,
        // so do not feed it to the stuck recovery counter.
        if (!swimming && player->GetMap()->IsDungeon() && !(path.GetPathType() & PATHFIND_NOPATH) &&
            path.GetPath().size() >= 2)
        {
            G3D::Vector3 const& end = path.GetPath().back();
            if (player->GetExactDist(end.x, end.y, end.z) >= MinDistance)
            {
                PathReport const step = ProbeMovement(player, path, usesPath, x, y, z);
                if (step.valid && step.LeavesTheGround())
                    return false;
            }
        }
        return true;
    }
    uint32 const now = getMSTime();
    bool pass = false;
    {
        std::lock_guard lock(_lock);
        if (auto const free = _freeUntil.find(player->GetGUID()); free != _freeUntil.end())
        {
            if (now < free->second)
                return true;
            _freeUntil.erase(free);
        }
        auto itr = _passUntil.find(player->GetGUID());
        if (itr != _passUntil.end())
        {
            if (now < itr->second)
                pass = true;
            else
                _passUntil.erase(itr);
        }
    }

    ++_checked;
    if (!swimming && !pass && usesPath && player->GetMap()->IsDungeon() && StartsOnFloorBelow(player, path))
    {
        ++_refused;
        bool log = false;
        {
            std::lock_guard lock(_lock);
            GroundRefusals& refusals = _refusals[player->GetGUID()];
            if (!refusals.count || getMSTimeDiff(refusals.firstAt, now) > RefusalWindowMs)
            {
                refusals.count = 0;
                refusals.firstAt = now;
            }
            log = !refusals.loggedAt || getMSTimeDiff(refusals.loggedAt, now) > LogGapMs;
            if (log)
                refusals.loggedAt = now;
            ++refusals.count;
            refusals.lastAt = now;
            refusals.mapId = player->GetMapId();
            refusals.x = x;
            refusals.y = y;
            refusals.z = z;
            refusals.solid = refusals.air = 0.0f;
            refusals.otherFloor = true;
        }
        if (log)
            LOG_INFO(ActivityLog, "activity: {} does not walk from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}): it stands at the edge of its "
                "floor, and the way begins on the floor below", player->GetName(), player->GetPositionX(), player->GetPositionY(),
                player->GetPositionZ(), x, y, z);
        return false;
    }
    PathReport const report = ProbeMovement(player, path, usesPath, x, y, z);
    // The last stretch of a path whose end the core forced: the path finder's way ended short of the destination, and the
    // core put the destination in place of its last point (PathGenerator::BuildPointPath with MovePoint's
    // forceDestination; the path type is PATHFIND_NOT_USING_PATH, its points are kept, so it counts as a path here). That
    // stretch is a straight line, which the wall test below did not look at (it looks at movements without a path), and it
    // may end on ground no walk leaves. The shipwreck by Theramore is a part of the navmesh of its own, its floor 3 yd
    // below the marsh around it, and the stretch from the marsh to the Deserter Propaganda on its floor ran through the
    // hull: four bots of the test guild walked in, found every way out refused ("a straight line of 21 yd through a
    // wall") and were rescued (2026-12-03, L10).
    bool forcedWall = false, forcedPocket = false;
    float forcedLeg = 0.0f;
    if (!swimming && usesPath && (path.GetPathType() & PATHFIND_NOT_USING_PATH) && path.GetPath().size() >= 2)
    {
        G3D::Vector3 const& from = path.GetPath()[path.GetPath().size() - 2];
        G3D::Vector3 const& to = path.GetPath().back();
        forcedLeg = (to - from).length();
        if (forcedLeg >= MinDistance)
        {
            constexpr float ChestYards = 1.5f;
            forcedWall = !player->GetMap()->isInLineOfSight(from.x, from.y, from.z + ChestYards, to.x, to.y, to.z + ChestYards,
                player->GetPhaseMask(), LINEOFSIGHT_CHECK_VMAP, VMAP::ModelIgnoreFlags::M2);
            // Onto ground of another part of the navmesh that no walk joins to the road: a pocket. (Out of a pocket onto the
            // road's ground is a way out, not in; inside a dungeon its parts are joined by drops, DungeonNav's.)
            if (!forcedWall && !player->GetMap()->IsDungeon() && HasNavmeshAt(player, to.x, to.y, to.z) &&
                HasNavmeshAt(player, from.x, from.y, from.z) && !WalkReaches(player, to.x, to.y, to.z, from.x, from.y, from.z))
                forcedPocket = !ReachesRoad(player, to.x, to.y, to.z);
        }
    }
    // Up through the air: the air a walk may pass is a drop, a way down. A straight line that rises to a place above
    // over the air is no way at all: seven bots walked "9 to 23 yd through the air" onto a rock beside Light's Hope where
    // a plaguebat hangs, 10 yd above where they stood and off the navmesh, and were rescued from it one after the
    // other, round 151.
    constexpr float ClimbRiseYards = 3.0f;
    constexpr float ClimbAirYards = 5.0f;
    bool const climbsAir = !swimming && report.valid && !usesPath && z - player->GetPositionZ() >= ClimbRiseYards &&
        report.offGround - report.throughSolid >= ClimbAirYards;
    bool const offMesh = climbsOffMesh || (!swimming && report.valid && !usesPath && distance >= MinDistance &&
        EndsOffTheNavmesh(player, x, y, z));
    // A jump down into deep water inside a dungeon: the way a player leaves a ledge above a pool (the Wailing Caverns'
    // plateau of Lord Serpentis and Verdan the Everliving lies 28 yd above the water of the cave below it, and no walk
    // leads back down; DungeonNav's drops into water). Straight down through the air only, into water at its end.
    // (Onto ground a drop of up to 30 yd: the plateau falls 27 to 29 yd onto the floor of the cave below, the one way off
    // it.)
    constexpr float WaterDropYards = 55.0f;
    constexpr float GroundDropYards = 30.0f;
    float const fall = player->GetPositionZ() - z;
    // (And across water to a shore at about the same height: DungeonNav's swims, the island of Lady Sarevess.)
    constexpr float SwimRiseYards = 5.0f;
    float const midX = (player->GetPositionX() + x) / 2.0f, midY = (player->GetPositionY() + y) / 2.0f;
    bool const swimsAcross = !usesPath && report.valid && player->GetMap()->IsDungeon() && report.throughSolid <= 1.0f &&
        std::fabs(fall) <= SwimRiseYards && player->GetExactDist2d(x, y) >= 4.0f &&
        player->GetMap()->IsInWater(player->GetPhaseMask(), midX, midY, std::min(z, player->GetPositionZ()) - 0.5f,
            player->GetCollisionHeight());
    bool const intoWater = swimsAcross || (!swimming && !usesPath && report.valid && player->GetMap()->IsDungeon() &&
        report.throughSolid <= 1.0f && fall >= 2.0f && (fall <= GroundDropYards || (fall <= WaterDropYards &&
        player->GetMap()->IsInWater(player->GetPhaseMask(), x, y, z + 0.5f, player->GetCollisionHeight()))));
    bool const targetInWater = player->GetMap()->IsInWater(player->GetPhaseMask(), x, y,
        WaterProbeZ(player->GetMap(), x, y, z), player->GetCollisionHeight());
    bool const throughWall = report.valid && !usesPath && !intoWater && distance >= MinDistance &&
        (!swimming || !targetInWater) && ThroughWall(player, x, y, z);
    bool const swimmerLeaves = report.throughSolid > SwimmerSolid ||
        report.offGround - report.throughSolid > SwimmerAir;
    bool const leaves = underFloor > 0.0f || throughWall || forcedWall || forcedPocket || (report.valid && !intoWater &&
        (swimming ? swimmerLeaves : (report.LeavesTheGround() || climbsAir || offMesh)));
    // A drop the bot could not climb back from: the walk jumps down a ledge, and from below no way leads back to where
    // it stands. (The guild leader dropped into the Searing Gorge's Cauldron, whose floor only the scaffold lifts join
    // to the rim, fought there and was taken out by a rescue; a target down there is not worth the jump.)
    constexpr float DropAir = 6.0f;
    constexpr float DungeonDropYards = 25.0f;
    float dropX = 0.0f, dropY = 0.0f, dropZ = INVALID_HEIGHT;
    bool noWayBack = false;
    // (A way back to where the bot stands is only asked for where it stands on walkable ground: from below no path leads
    // to a place the navmesh does not cover, so off the navmesh every way down was refused, and the way down is the way
    // out. The hunter of round 179 stood on the slope beside the vein, its step down 13 yd to the floor refused for "no
    // way back up", and was rescued.)
    int startOnMesh = -1;
    auto standsOnMesh = [&]()
    {
        if (startOnMesh < 0)
            startOnMesh = HasNavmeshAt(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ()) ? 1 : 0;
        return startOnMesh == 1;
    };
    if (!leaves && !swimming && !pass && !intoWater && report.valid && report.offGround - report.throughSolid >= DropAir && standsOnMesh())
    {
        dropX = report.worstX;
        dropY = report.worstY;
        dropZ = player->GetMap()->GetHeight(player->GetPhaseMask(), dropX, dropY, report.worstZ, true, 60.0f);
        noWayBack = dropZ > INVALID_HEIGHT && player->GetPositionZ() - dropZ >= DropAir &&
            !WalkReaches(player, dropX, dropY, dropZ, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
        // Inside a dungeon a drop of up to 25 yd is a way on: its levels are joined that way, and the run leads the group
        // on from below (Dire Maul West, 2026-11-21: the group stood 15 minutes on top of Immol'thar's force field, 18
        // yd above the way to Prince Tortheldrin, every step down refused).
        if (noWayBack && player->GetMap()->IsDungeon() && player->GetPositionZ() - dropZ <= DungeonDropYards)
            noWayBack = false;
    }
    // A climb the bot could not walk back down from: the movement ends some yards above it on ground the path finder
    // joins to nothing below (a rock top). A paladin grinding in the Eastern Plaguelands fought a Cannibal Ghoul that
    // wanders at the foot of a rock beside Terrordale, ended on the rock's top 7 yd above, and stood there cut off from
    // every road until the rescue took it down, round 174: from the top every path is "incomplete" and ends at its edge.
    constexpr float ClimbNoWayBackYards = 2.5f;
    bool climbNoWayBack = false;
    // (Where the movement ends: a path that ends below the rock's top leads nowhere new.)
    if (!leaves && !noWayBack && !swimming && !pass && report.valid && !player->GetMap()->IsDungeon() &&
        report.endZ - player->GetPositionZ() >= ClimbNoWayBackYards && !(usesPath && path.GetPathType() == PATHFIND_NORMAL) &&
        standsOnMesh())
        climbNoWayBack = !WalkReaches(player, report.endX, report.endY, report.endZ, player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ());
    // With the check off (the way out of a dead end) a short cut passes: through a wall's corner, off a cliff. A walk
    // through a hill does not: it ends under the map.
    if ((!leaves && !noWayBack && !climbNoWayBack) ||
        (pass && !underFloor && report.throughSolid <= GroundPassSolid && report.offGround - report.throughSolid <= GroundPassAir))
    {
        std::lock_guard lock(_lock);
        Passed& passed = _passed[player->GetGUID()];
        passed.at = now;
        passed.fromX = player->GetPositionX();
        passed.fromY = player->GetPositionY();
        passed.fromZ = player->GetPositionZ();
        passed.x = x;
        passed.y = y;
        passed.z = z;
        passed.report = report;
        passed.byPass = leaves;
        return true;
    }

    // In dungeons/raids, a teammate launched mid-air by Impale/Knockup (e.g. AQ40 Vekniss Guardians, Ouro,
    // Naxxramas Anub'Rekhan) or an airborne dragon (Onyxia/Ayamiss) produces a transient mid-air destination
    // (>= 6 yd above the floor). Still refuse the invalid air-walk, but do NOT count it as a ground-guard
    // refusal so healers on walkable floor never trigger LeaveUnreachableFoe and abandon healing.
    if (player->GetMap()->IsDungeon() && !swimming && z > player->GetPositionZ() + 6.0f)
    {
        float const destFloor = player->GetMap()->GetHeight(player->GetPhaseMask(), x, y, z + 2.0f, true, 120.0f);
        if (destFloor <= INVALID_HEIGHT || (z - destFloor) >= 6.0f)
            return false;
    }

    ++_refused;
    bool log = false;
    uint32 count = 0;
    {
        std::lock_guard lock(_lock);
        GroundRefusals& refusals = _refusals[player->GetGUID()];
        if (!refusals.count || getMSTimeDiff(refusals.firstAt, now) > RefusalWindowMs)
        {
            refusals.count = 0;
            refusals.firstAt = now;
        }
        if (!refusals.loggedAt || getMSTimeDiff(refusals.loggedAt, now) > LogGapMs)
        {
            log = true;
            refusals.loggedAt = now;
        }
        count = ++refusals.count;
        refusals.lastAt = now;
        refusals.mapId = player->GetMapId();
        refusals.x = x;
        refusals.y = y;
        refusals.z = z;
        refusals.solid = report.throughSolid;
        refusals.air = report.offGround - report.throughSolid;
        refusals.otherFloor = false;
    }
    // NewRpg walking to a quest giver it passes would try again for ever: it gives that giver up now. (Not for a
    // fight's chase, which asks the same hook since core patch CP-13.)
    bool const chase = player->GetMotionMaster()->GetCurrentMovementGeneratorType() == CHASE_MOTION_TYPE;
    bool const gaveUp = !chase && BotDriver::GiveUpQuestGiverAt(player, x, y, z);
    if ((log || gaveUp) && underFloor > 0.0f)
        LOG_INFO(ActivityLog, "activity: {} does not {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: the way ends {:.1f} yd "
            "under the {} ({}){}", player->GetName(), swimming ? "swim" : "walk", player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", underFloor,
            swimming ? "floor of the water" : "ground", DescribeShort(report), gaveUp ? "; it leaves the quest giver there alone" : "");
    else if ((log || gaveUp) && noWayBack)
        LOG_INFO(ActivityLog, "activity: {} does not walk from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}): the way drops {:.0f} yd "
            "at ({:.0f}, {:.0f}) and no way leads back up from there{}", player->GetName(), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, player->GetPositionZ() - dropZ, dropX, dropY, gaveUp ? "; it leaves the quest giver there alone" : "");
    else if ((log || gaveUp) && climbNoWayBack)
        LOG_INFO(ActivityLog, "activity: {} does not walk from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: it would climb {:.0f} yd "
            "onto ground from which no way leads back down{}", player->GetName(), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", report.endZ - player->GetPositionZ(),
            gaveUp ? "; it leaves the quest giver there alone" : "");
    else if ((log || gaveUp) && (forcedWall || forcedPocket) && !throughWall && !report.LeavesTheGround() && !climbsAir && !offMesh)
        LOG_INFO(ActivityLog, "activity: {} does not walk from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: the path finder's way "
            "ends short of it, and its last {:.0f} yd straight onto it {}{}", player->GetName(), player->GetPositionX(),
            player->GetPositionY(), player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", forcedLeg,
            forcedWall ? "run through a wall" : "lead onto ground no walk leaves (a part of the navmesh no walk joins to the road)",
            gaveUp ? "; it leaves the quest giver there alone" : "");
    else if ((log || gaveUp) && throughWall && !report.LeavesTheGround() && !climbsAir && !offMesh)
        LOG_INFO(ActivityLog, "activity: {} does not {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: a straight line of "
            "{:.0f} yd through a wall{}", player->GetName(), swimming ? "swim" : "walk", player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", player->GetExactDist(x, y, z),
            gaveUp ? "; it leaves the quest giver there alone" : "");
    else if ((log || gaveUp) && offMesh && !report.LeavesTheGround() && !climbsAir)
        LOG_INFO(ActivityLog, "activity: {} does not walk from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: the path finder has no "
            "walkable ground there (a straight line of {:.0f} yd onto it){}", player->GetName(), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", player->GetExactDist(x, y, z),
            gaveUp ? "; it leaves the quest giver there alone" : "");
    else if (log || gaveUp)
        LOG_INFO(ActivityLog, "activity: {} does not {} from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}){}: the way leaves the "
            "ground ({}){}", player->GetName(), swimming ? "swim" : "walk", player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), x, y, z, chase ? " (its chase in a fight)" : "", DescribeShort(report),
            gaveUp ? "; it leaves the quest giver there alone" : "");
    else if (GetSettings().debug)
        LOG_INFO("module", "mod-guild-adventure: ground guard: {} refused again ({} in a row): {}", player->GetName(), count,
            DescribeShort(report));
    return false;
}

bool GroundGuard::MayLeap(Player* player, SpellInfo const* spell, float x, float y, float z, char const* targetName, Unit const* target)
{
    if (BlockedByRazorgoreGate(player, nullptr, x, y, z))
        return false;
    if (!GetSettings().pathsStayOnGround || !player || !spell || !player->IsInWorld())
        return true;
    if (!BotDriver::GetAI(player) || player->GetTransport() || !player->IsAlive() || player->IsInFlight() || player->IsFlying() ||
        player->GetVehicle() || IsSwimming(player))
        return true;

    auto logLeap = [&](std::string const& message)
    {
        uint32 const now = getMSTime();
        bool log = false;
        {
            std::lock_guard lock(_lock);
            uint32& loggedAt = _leapLoggedAt[player->GetGUID()];
            if (!loggedAt || getMSTimeDiff(loggedAt, now) > LogGapMs)
            {
                loggedAt = now;
                log = true;
            }
        }
        if (log)
            LOG_INFO(ActivityLog, "{}", message);
    };

    if (EndsOffTheNavmesh(player, x, y, z))
    {
        ++_refused;
        logLeap(Acore::StringFormat("activity: {} does not cast {} at {} ({:.0f}, {:.0f}, {:.0f}): the path finder has no walkable ground there "
            "(it would leap {:.0f} yd onto it)", player->GetName(), GuildAdventure::DbcText(spell->SpellName), targetName, x, y, z, player->GetExactDist(x, y, z)));
        return false;
    }

    // Charge-in-pack guard (P1.1): refuse open-world Charge / Intercept / Feral Charge when unengaged packmates stand
    // within 16 yd of the landing point so melee openers do not leap headfirst into extra mobs.
    Map const* map = player->FindMap();
    bool const isCharge = spell->HasEffect(SPELL_EFFECT_CHARGE) || spell->HasEffect(SPELL_EFFECT_CHARGE_DEST);
    if (isCharge && map && !map->IsDungeon() && !map->IsBattlegroundOrArena())
    {
        constexpr float ChargePackRadius = 16.0f;
        constexpr float ChargePackDz = 10.0f;
        float const searchRange = std::min(player->GetExactDist2d(x, y) + ChargePackRadius + 4.0f, 70.0f);
        struct ChargePackCheck
        {
            Player const* player;
            Unit const* target;
            float x, y, z;
            bool operator()(Creature* c) const
            {
                if (!c || c == target || !c->IsAlive() || c->IsInCombat() || c->IsPet() || c->IsTotem() || c->IsCritter() ||
                    c->IsCivilian() || c->IsInEvadeMode())
                    return false;
                if (c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE))
                    return false;
                if (int32(c->GetLevel()) + 6 < int32(player->GetLevel()))
                    return false;
                if (std::fabs(c->GetPositionZ() - z) > ChargePackDz)
                    return false;
                if (std::hypot(c->GetPositionX() - x, c->GetPositionY() - y) > ChargePackRadius)
                    return false;
                return player->IsHostileTo(c) || (target && c->GetFaction() == target->GetFaction() && player->IsValidAttackTarget(c));
            }
        };
        Creature* packmate = nullptr;
        ChargePackCheck check{ player, target, x, y, z };
        Acore::CreatureSearcher<ChargePackCheck> searcher(player, packmate, check);
        Cell::VisitObjects(player, searcher, searchRange);
        if (packmate)
        {
            ++_refused;
            logLeap(Acore::StringFormat("activity: {} does not cast {} at {}: unengaged packmate {} (level {}) stands {:.0f} yd from landing",
                player->GetName(), GuildAdventure::DbcText(spell->SpellName), targetName, packmate->GetName(), uint32(packmate->GetLevel()),
                std::hypot(packmate->GetPositionX() - x, packmate->GetPositionY() - y)));
            return false;
        }
    }
    return true;
}

void GroundGuard::NoHealsFor(ObjectGuid guid, uint32 durationMs)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!durationMs)
    {
        _noHealUntil.erase(guid);
        return;
    }
    _noHealUntil[guid] = std::max<uint32>(getMSTime() + durationMs, 1);
}

void GroundGuard::SetHealConserveBelowPct(ObjectGuid guid, float nonTankBelowPct, uint32 durationMs)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!durationMs || nonTankBelowPct <= 0.0f)
    {
        _healConserve.erase(guid);
        return;
    }
    _healConserve[guid] = { std::max<uint32>(getMSTime() + durationMs, 1), nonTankBelowPct };
}

bool GroundGuard::MayCastHeal(Player* player, Spell* spell)
{
    if (!player || !spell || spell->IsTriggered() || spell->m_CastItem || !player->IsInWorld())
        return true;
    Map const* map = player->FindMap();
    if (!map || !map->IsRaid() || !BotDriver::GetAI(player))
        return true;
    SpellInfo const* info = spell->GetSpellInfo();
    if (!info || info->IsPassive())
        return true;
    // A healing spell: an effect that heals, or an aura that heals over time, on somebody other than its own pet (Mend
    // Pet, Health Funnel stay), and no effect that deals damage (Holy Nova, Drain Life are no heals here).
    bool heals = false;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        if (!effect.Effect)
            continue;
        if (effect.Effect == SPELL_EFFECT_SCHOOL_DAMAGE || effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE ||
            effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL || effect.Effect == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE ||
            effect.Effect == SPELL_EFFECT_NORMALIZED_WEAPON_DMG || effect.Effect == SPELL_EFFECT_HEALTH_LEECH ||
            (effect.Effect == SPELL_EFFECT_APPLY_AURA && (effect.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE ||
                effect.ApplyAuraName == SPELL_AURA_PERIODIC_LEECH)))
            return true;
        if (effect.TargetA.GetTarget() == TARGET_UNIT_PET)
            continue;
        if (effect.Effect == SPELL_EFFECT_HEAL || effect.Effect == SPELL_EFFECT_HEAL_PCT || effect.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
            effect.Effect == SPELL_EFFECT_HEAL_MECHANICAL ||
            (effect.Effect == SPELL_EFFECT_APPLY_AURA && effect.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL))
            heals = true;
    }
    if (!heals)
        return true;
    uint32 const now = getMSTime();
    float conservePct = 0.0f;
    {
        std::lock_guard<std::mutex> guard(_lock);
        auto itr = _noHealUntil.find(player->GetGUID());
        if (itr != _noHealUntil.end() && int32(itr->second - now) > 0)
        {
            uint32& logged = _healLoggedAt[player->GetGUID()];
            if (!logged || getMSTimeDiff(logged, now) >= 5 * MINUTE * IN_MILLISECONDS)
            {
                logged = std::max<uint32>(now, 1);
                LOG_INFO("module.ga.activity", "activity: {} does not cast {} in {}: in a raid only its healers heal", player->GetName(),
                    GuildAdventure::DbcText(info->SpellName), map->GetMapName());
            }
            return false;
        }
        if (auto cItr = _healConserve.find(player->GetGUID()); cItr != _healConserve.end() && int32(cItr->second.first - now) > 0)
            conservePct = cItr->second.second;
    }
    // P3: Healer mana conservation (e.g. Nefarian Phase 1 Drakonids): allow all heals on tanks and any member below
    // conservePct; skip top-off heals on healthy non-tanks so healers reach Phase 2 with > 50% mana.
    if (conservePct > 0.0f)
    {
        if (Unit const* target = spell->m_targets.GetUnitTarget())
        {
            if (target->GetHealthPct() < conservePct)
                return true;
            if (Player* tp = const_cast<Unit*>(target)->ToPlayer(); tp && BotDriver::IsTank(tp))
                return true;
            return false;
        }
        if (player->GetHealthPct() < conservePct)
            return true;
        if (Group const* grp = player->GetGroup())
            for (GroupReference const* ref = grp->GetFirstMember(); ref; ref = ref->next())
                if (Player const* m = ref->GetSource(); m && m->IsAlive() && m->GetMapId() == player->GetMapId() &&
                    player->IsWithinDistInMap(m, 35.0f) && m->GetHealthPct() < conservePct)
                    return true;
        return false;
    }
    return true;
}

bool GroundGuard::MayCastOffensiveAoe(Player* player, Spell* spell)
{
    if (!player || !spell || !player->IsInWorld() || !player->IsAlive() || !BotDriver::GetAI(player))
        return true;
    Map const* map = player->FindMap();
    if (!map || map->IsDungeon() || map->IsBattlegroundOrArena())
        return true;
    SpellInfo const* info = spell->GetSpellInfo();
    if (!info || info->IsPositive() || info->IsPassive())
        return true;

    bool isPbaoe = false;
    bool isCone = false;
    bool isTargetAoe = false;
    bool dealsDamage = false;
    float aoeRadius = 0.0f;

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& eff = info->Effects[i];
        if (!eff.Effect)
            continue;
        if (eff.Effect == SPELL_EFFECT_SCHOOL_DAMAGE || eff.Effect == SPELL_EFFECT_WEAPON_DAMAGE ||
            eff.Effect == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE || eff.Effect == SPELL_EFFECT_NORMALIZED_WEAPON_DMG ||
            eff.Effect == SPELL_EFFECT_HEALTH_LEECH || eff.Effect == SPELL_EFFECT_ENVIRONMENTAL_DAMAGE ||
            (eff.Effect == SPELL_EFFECT_APPLY_AURA &&
                (eff.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || eff.ApplyAuraName == SPELL_AURA_PERIODIC_LEECH)))
            dealsDamage = true;

        uint32 const tA = eff.TargetA.GetTarget();
        uint32 const tB = eff.TargetB.GetTarget();
        auto checkTarget = [&](uint32 t)
        {
            switch (t)
            {
                case TARGET_UNIT_SRC_AREA_ENEMY:
                    isPbaoe = true;
                    break;
                case TARGET_UNIT_CONE_ENEMY_24:
                case TARGET_UNIT_CONE_ENEMY_54:
                case TARGET_UNIT_CONE_ENEMY_104:
                    isCone = true;
                    break;
                case TARGET_UNIT_DEST_AREA_ENEMY:
                case TARGET_DEST_DYNOBJ_ENEMY:
                    isTargetAoe = true;
                    break;
                default:
                    break;
            }
        };
        checkTarget(tA);
        checkTarget(tB);
        if (eff.ChainTarget > 1 && (tA == TARGET_UNIT_TARGET_ENEMY || tB == TARGET_UNIT_TARGET_ENEMY))
            isTargetAoe = true;

        if (isPbaoe || isCone || isTargetAoe)
            aoeRadius = std::max(aoeRadius, eff.CalcRadius(player));
    }

    if (!isPbaoe && !isCone && !isTargetAoe)
        return true;

    aoeRadius = std::clamp(aoeRadius > 0.1f ? aoeRadius : 8.0f, 5.0f, 16.0f);
    float const scanRadius = std::min(aoeRadius + 4.0f, 20.0f);

    float cx = player->GetPositionX();
    float cy = player->GetPositionY();
    float cz = player->GetPositionZ();
    Unit const* primaryTarget = spell->m_targets.GetUnitTarget();
    if (!isPbaoe && !isCone)
    {
        if (primaryTarget)
        {
            cx = primaryTarget->GetPositionX();
            cy = primaryTarget->GetPositionY();
            cz = primaryTarget->GetPositionZ();
        }
        else if (spell->m_targets.HasDst())
        {
            if (WorldLocation const* dst = spell->m_targets.GetDstPos())
            {
                cx = dst->GetPositionX();
                cy = dst->GetPositionY();
                cz = dst->GetPositionZ();
            }
        }
    }

    float const searchRange = std::min(player->GetExactDist2d(cx, cy) + scanRadius + 4.0f, 65.0f);
    struct AoeNearbyCheck
    {
        Player const* player;
        float cx, cy, cz, radius;
        bool operator()(Creature* c) const
        {
            if (!c || !c->IsAlive() || c->IsPet() || c->IsTotem() || c->IsCritter() || c->IsInEvadeMode())
                return false;
            if (c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE))
                return false;
            if (!player->IsValidAttackTarget(c))
                return false;
            if (std::fabs(c->GetPositionZ() - cz) > 8.0f)
                return false;
            return std::hypot(c->GetPositionX() - cx, c->GetPositionY() - cy) <= radius;
        }
    };

    std::list<Creature*> creatures;
    AoeNearbyCheck check{ player, cx, cy, cz, scanRadius };
    Acore::CreatureListSearcher<AoeNearbyCheck> searcher(player, creatures, check);
    Cell::VisitObjects(player, searcher, searchRange);

    bool hasLiveEnemyInRange = false;
    Creature const* ccVictim = nullptr;
    Creature const* bystander = nullptr;

    for (Creature const* c : creatures)
    {
        if (isCone && !player->HasInArc(float(M_PI), c))
            continue;
        float const dist = std::hypot(c->GetPositionX() - cx, c->GetPositionY() - cy);
        if (c->IsInCombat())
        {
            if (dist <= aoeRadius + 2.0f)
                hasLiveEnemyInRange = true;
            if (dealsDamage && !ccVictim && c->HasBreakableByDamageCrowdControlAura())
                ccVictim = c;
        }
        else if (c != primaryTarget)
        {
            if (!bystander)
                bystander = c;
        }
    }

    bool const whiffPbaoe = isPbaoe && !isCone && !isTargetAoe && player->IsInCombat() && !hasLiveEnemyInRange;
    if (!ccVictim && !bystander && !whiffPbaoe)
        return true;

    ++_refused;
    uint32 const now = getMSTime();
    bool log = false;
    {
        std::lock_guard lock(_lock);
        uint32& loggedAt = _aoeLoggedAt[player->GetGUID()];
        if (!loggedAt || getMSTimeDiff(loggedAt, now) > LogGapMs)
        {
            loggedAt = now;
            log = true;
        }
    }
    if (log)
    {
        if (ccVictim)
            LOG_INFO(ActivityLog, "activity: {} does not cast {}: {} (level {}) has breakable crowd control within {:.0f} yd",
                player->GetName(), GuildAdventure::DbcText(info->SpellName), ccVictim->GetName(), uint32(ccVictim->GetLevel()),
                std::hypot(ccVictim->GetPositionX() - cx, ccVictim->GetPositionY() - cy));
        else if (bystander)
            LOG_INFO(ActivityLog, "activity: {} does not cast {}: unengaged {} (level {}) stands {:.0f} yd from impact",
                player->GetName(), GuildAdventure::DbcText(info->SpellName), bystander->GetName(), uint32(bystander->GetLevel()),
                std::hypot(bystander->GetPositionX() - cx, bystander->GetPositionY() - cy));
        else if (GetSettings().debug)
            LOG_INFO(ActivityLog, "activity: {} does not cast {}: no engaged enemy within {:.0f} yd",
                player->GetName(), GuildAdventure::DbcText(info->SpellName), aoeRadius);
    }
    return false;
}

bool GroundGuard::HasGroundAt(Player* player, float x, float y, float z)
{
    if (player->GetMap()->IsInWater(player->GetPhaseMask(), x, y, z, player->GetCollisionHeight()))
        return true;
    return HasNavmeshAt(player, x, y, z);
}

bool GroundGuard::WouldCancel(Player* player, float x, float y, float z) const
{
    if (BlockedByRazorgoreGate(player, nullptr, x, y, z))
        return true;
    if (!GetSettings().pathsStayOnGround || !player || !player->IsInWorld() || !player->FindMap())
        return false;
    EnsureNavmesh(player, player->GetPositionX(), player->GetPositionY(), x, y);
    PathGenerator path(player);
    bool const result = path.CalculatePath(x, y, z, false);
    bool const usesPath = result && !(path.GetPathType() & PATHFIND_NOPATH) && path.GetPath().size() > 2;
    // Test the same hazards as point movement while the planner can
    // still choose a different exit from a throne or laboratory.
    if ((player->GetMapId() == 531 || player->GetMapId() == 509 || player->GetMapId() == 469) &&
        BotDriver::CrossesLiveHazard(player, path, usesPath, x, y, z))
        return true;
    PathReport const report = ProbeMovement(player, path, usesPath, x, y, z);
    // (Up through the air as in MayMove.)
    bool const climbsAir = !usesPath && ((z - player->GetPositionZ() >= 3.0f && report.offGround - report.throughSolid >= 5.0f) ||
        EndsOffTheNavmesh(player, x, y, z));
    if (IsSwimming(player) && UnderTheFloor(player, x, y, z) > 0.0f)
        return true;
    if (!IsSwimming(player) && !usesPath && UnderTheGround(player, x, y, z) > 0.0f)
        return true;
    if (!usesPath && !IsSwimming(player) && player->GetExactDist(x, y, z) >= MinDistance && ThroughWall(player, x, y, z))
        return true;
    return report.valid && (report.LeavesTheGround() || (climbsAir && !IsSwimming(player)));
}

GroundRefusals GroundGuard::GetRefusals(ObjectGuid guid, uint32 windowMs, bool take)
{
    std::lock_guard lock(_lock);
    auto itr = _refusals.find(guid);
    if (itr == _refusals.end())
        return {};
    GroundRefusals result = itr->second;
    if (getMSTimeDiff(result.lastAt, getMSTime()) > windowMs)
        result.count = 0;
    if (take)
        itr->second.count = 0;
    return result;
}

std::string GroundGuard::DescribeLastPassed(ObjectGuid guid)
{
    std::lock_guard lock(_lock);
    auto itr = _passed.find(guid);
    if (itr == _passed.end())
        return std::string();
    Passed const& passed = itr->second;
    return Acore::StringFormat("{} s ago from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}): {}{}",
        getMSTimeDiff(passed.at, getMSTime()) / IN_MILLISECONDS, passed.fromX, passed.fromY, passed.fromZ, passed.x, passed.y, passed.z,
        passed.report.valid ? DescribeShort(passed.report) : "no path", passed.byPass ? ", let through with the ground check off" : "");
}

void GroundGuard::Forget(ObjectGuid guid)
{
    std::lock_guard lock(_lock);
    _refusals.erase(guid);
    _passUntil.erase(guid);
    _freeUntil.erase(guid);
    _leapLoggedAt.erase(guid);
    _aoeLoggedAt.erase(guid);
    _noHealUntil.erase(guid);
    _healConserve.erase(guid);
    _healLoggedAt.erase(guid);
    _crackAt.erase(guid);
}

void GroundGuard::FreeFor(ObjectGuid guid, uint32 durationMs)
{
    std::lock_guard lock(_lock);
    _freeUntil[guid] = getMSTime() + durationMs;
    _refusals.erase(guid);
}

void GroundGuard::AllowFor(ObjectGuid guid, uint32 durationMs)
{
    std::lock_guard lock(_lock);
    _passUntil[guid] = getMSTime() + durationMs;
    _refusals.erase(guid);
}

// ---------------------------------------------------------------------------------------------------------------
// Script
// ---------------------------------------------------------------------------------------------------------------

class GuildAdventureGroundPlayerScript : public PlayerScript
{
public:
    GuildAdventureGroundPlayerScript() : PlayerScript("GuildAdventureGroundPlayerScript", {
        PLAYERHOOK_ON_CAN_START_POINT_MOVEMENT
    }) { }

    // Core patch CP-10: before a point movement with a generated path starts; map thread.
    bool OnPlayerCanStartPointMovement(Player* player, PathGenerator const& path, bool usesPath, float x, float y, float z) override
    {
        if (BlockedByRazorgoreGate(player, usesPath ? &path : nullptr, x, y, z))
        {
            if (sRunTrace.RaidEnabled())
                sRunTrace.RaidNote(player->GetGUID(), "move", "razorgore_gate_veto", RazorgoreGate::Entry, x, y, z);
            return false;
        }
        if (BotDriver::CrossesLiveHazard(player, path, usesPath, x, y, z))
        {
            if (sRunTrace.RaidEnabled())
                sRunTrace.RaidNote(player->GetGUID(), "move", "hazard_veto", usesPath, x, y, z);
            return false;
        }
        bool const allowed = sGroundGuard.MayMove(player, path, usesPath, x, y, z);
        if (player && sRunTrace.RaidEnabled())
            sRunTrace.RaidNote(player->GetGUID(), "move", allowed ? "allowed" : "ground_veto", usesPath, x, y, z);
        return allowed;
    }
};

// A charge is a movement the core starts by itself (Spell::EffectCharge, MotionMaster::MoveCharge): no point movement asks
// the guard about it, and core patch CP-13 covers the chase only. Since walks onto the rock beside Light's Hope were refused
// (round 153), only warriors and a feral druid got onto its top, by Charge at a Noxious Plaguebat hanging there: Sheesh,
// Cleaveyo, Lilwar, Baumi three times in an afternoon, each rescued from it, round 163.
class GuildAdventureGroundSpellScript : public AllSpellScript
{
public:
    GuildAdventureGroundSpellScript() : AllSpellScript("GuildAdventureGroundSpellScript", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool /*strict*/, SpellCastResult& res) override
    {
        if (res != SPELL_CAST_OK || !spell)
            return;
        Player* player = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        SpellInfo const* info = spell->GetSpellInfo();
        if (!player || !info)
            return;
        if (info->HasEffect(SPELL_EFFECT_CHARGE) || info->HasEffect(SPELL_EFFECT_CHARGE_DEST) ||
            info->HasEffect(SPELL_EFFECT_JUMP) || info->HasEffect(SPELL_EFFECT_JUMP_DEST))
        {
            if (Unit const* target = spell->m_targets.GetUnitTarget())
            {
                if (!sGroundGuard.MayLeap(player, info, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(),
                    target->GetName().c_str(), target))
                    res = SPELL_FAILED_NOPATH;
            }
            else if (spell->m_targets.HasDst())
            {
                WorldLocation const* dest = spell->m_targets.GetDstPos();
                if (dest && !sGroundGuard.MayLeap(player, info, dest->GetPositionX(), dest->GetPositionY(), dest->GetPositionZ(), "a place"))
                    res = SPELL_FAILED_NOPATH;
            }
        }
        // A forward leap (Blink) has no destination yet at its check: the core picks it when the spell is cast. The guard
        // works it out the same way and asks MayLeap about it.
        if (res == SPELL_CAST_OK && info->HasEffect(SPELL_EFFECT_LEAP) && BotDriver::GetAI(player))
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                SpellEffectInfo const& effect = info->Effects[i];
                if (effect.Effect != SPELL_EFFECT_LEAP || (effect.TargetA.GetTarget() != TARGET_DEST_CASTER_FRONT_LEAP &&
                    effect.TargetB.GetTarget() != TARGET_DEST_CASTER_FRONT_LEAP))
                    continue;
                float x = 0.0f, y = 0.0f, z = 0.0f;
                PredictFrontLeap(player, effect.CalcRadius(player), x, y, z);
                if (!sGroundGuard.MayLeap(player, info, x, y, z, "the place ahead"))
                    res = SPELL_FAILED_NOPATH;
                break;
            }
        if (res == SPELL_CAST_OK && !sGroundGuard.MayCastOffensiveAoe(player, spell))
            res = SPELL_FAILED_BAD_TARGETS;
        if (res == SPELL_CAST_OK && !sGroundGuard.MayCastHeal(player, spell))
            res = SPELL_FAILED_DONT_REPORT;
    }
};

class GuildAdventureSteepNavMapScript : public AllMapScript
{
public:
    GuildAdventureSteepNavMapScript() : AllMapScript("GuildAdventureSteepNavMapScript", {
        ALLMAPHOOK_ON_CREATE_MAP,
        ALLMAPHOOK_ON_DESTROY_MAP,
        ALLMAPHOOK_ON_PLAYER_ENTER_ALL,
        ALLMAPHOOK_ON_MAP_UPDATE
    }) { }

    void OnCreateMap(Map* map) override
    {
        EnsureSteepPolyTags(map, true);
    }

    void OnDestroyMap(Map* map) override
    {
        ForgetSteepPolyTags(map);
    }

    void OnPlayerEnterAll(Map* map, Player* /*player*/) override
    {
        EnsureSteepPolyTags(map, true);
    }

    void OnMapUpdate(Map* map, uint32 /*diff*/) override
    {
        EnsureSteepPolyTags(map, false);
    }
};

void AddGuildAdventureGroundScripts()
{
    new GuildAdventureGroundPlayerScript();
    new GuildAdventureGroundSpellScript();
    new GuildAdventureSteepNavMapScript();
}
