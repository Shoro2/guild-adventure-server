/*
 * PathProbe implementation. See PathProbe.h.
 */

#include "PathProbe.h"
#include "DatabaseEnv.h"
#include "DetourCommon.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"
#include "GuildAdventureSettings.h"
#include "Log.h"
#include "Map.h"
#include "MapDefines.h"
#include "Object.h"
#include "PathGenerator.h"
#include "Perf.h"
#include "Player.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Unit.h"
#include "WorldSession.h"
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using namespace GuildAdventure;

namespace
{
    // The path is sampled this often.
    constexpr float SampleStep = 1.0f;
    // A floor "under the feet": looked for from this far above the sample, accepted down to this far below it.
    constexpr float FeetAbove = 1.5f;
    constexpr float FloorBelow = 3.0f;
    // A path between two navmesh corners may run under a hump of the ground: a floor up to this far above the sample
    // counts too.
    constexpr float HumpAbove = 4.0f;
    // How far below a sample a floor is looked for (buildings and caves; the terrain is found at any depth).
    constexpr float FloorSearch = 10.0f;
    // The floor under two neighbouring samples differs by more than this: the path steps from one level to another
    // without a slope (from a hill onto the floor of the tunnel underneath).
    constexpr float FloorBreak = 3.5f;
    // A sample this far below the surface (terrain or the top of a building) is inside something: the hill above a
    // mine, a tower. Less deep it only clips a slope on its way down, like a player who jumps off a ledge.
    constexpr float BelowSurface = 6.0f;
    // A drop steeper than about 68 degrees is no walk (the straight line down to a mob in the tunnel below).
    // Ceilings and galleries on the way would otherwise pass as floors.
    constexpr float DropHeight = 4.0f;
    constexpr float DropSlope = 2.5f;
    // An uphill climb steeper than ~51 degrees over ClimbHeight is unwalkable for a WoW 3.3.5a player (players slide
    // off slopes steeper than 50 degrees; stairs and ramps stay well below 45 degrees).
    constexpr float ClimbHeight = 3.0f;
    constexpr float ClimbSlope = 1.25f;

    // The floor a walker at the sample stands on, INVALID_HEIGHT when there is none in reach.
    float FloorAt(Map const* map, uint32 phaseMask, G3D::Vector3 const& sample)
    {
        float const floor = map->GetHeight(phaseMask, sample.x, sample.y, sample.z + FeetAbove, true, FloorSearch);
        if (floor > INVALID_HEIGHT && floor >= sample.z - FloorBelow)
            return floor;
        float const hump = map->GetHeight(phaseMask, sample.x, sample.y, sample.z + HumpAbove, true, HumpAbove);
        if (hump > INVALID_HEIGHT && hump > sample.z + FeetAbove)
            return hump;
        return INVALID_HEIGHT;
    }

    void Sample(WorldObject const* source, Movement::PointsArray const& points, float fromEnds, PathReport& report)
    {
        Map* map = source->FindMap();
        uint32 const phaseMask = source->GetPhaseMask();
        float const collisionHeight = source->GetCollisionHeight();
        // A swimmer's way under the floor of its water is inside the ground, however shallow. The core counts water down
        // to 2 yd under a lake's floor, and a sample less than 4 yd under the terrain finds it as a "hump" above it, so a
        // straight swim could run up to six yards under a sloping lake floor and pass as no way through solid ground at all;
        // a swimmer whose movement ended or stopped on such a line stood inside the ground. A hunter fighting Blighted
        // Surges in Lake Mereldar (one of them spawns 3 yd under its floor) stood 3.7 yd inside the ground and was lifted out,
        // round 204, as two characters had been in rounds 183 and 184. (Not for a walker: its straight lines down a ledge
        // clip the slope on their way, and its own rules judge the drop.)
        Unit const* unit = source->ToUnit();
        bool const swimmer = unit && (IsSwimming(unit) || IsDiving(unit));

        float total = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i)
            total += (points[i] - points[i - 1]).length();
        report.length = total;

        float walked = 0.0f;
        float lastFloor = INVALID_HEIGHT;
        bool hasLast = false;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            G3D::Vector3 const& from = points[i - 1];
            G3D::Vector3 const& to = points[i];
            float const segment = (to - from).length();
            if (segment < 0.01f)
                continue;

            float const dz = to.z - from.z;
            float const rise = std::fabs(dz);
            float const run = std::sqrt((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y));
            // Straight up or down in water is a dive, not a drop.
            G3D::Vector3 const half = (from + to) * 0.5f;
            bool const dive = map->IsInWater(phaseMask, half.x, half.y, half.z, collisionHeight) &&
                (map->IsInWater(phaseMask, to.x, to.y, to.z, collisionHeight) || map->IsInWater(phaseMask, from.x, from.y, from.z, collisionHeight));
            bool const steepDrop = dz < 0.0f && rise > DropHeight && rise > DropSlope * run;
            bool const steepClimb = dz > 0.0f && dz > ClimbHeight && dz > ClimbSlope * run;
            if ((steepDrop || steepClimb) && !dive)
            {
                walked += segment;
                ++report.breaks;
                report.offGround += segment;
                G3D::Vector3 const middle = (from + to) * 0.5f;
                float const top = map->GetHeight(phaseMask, middle.x, middle.y, MAX_HEIGHT, true, MAX_HEIGHT);
                if (top > INVALID_HEIGHT && middle.z < top - BelowSurface)
                    report.throughSolid += segment;
                if (rise > report.worstGap)
                {
                    report.worstGap = rise;
                    report.worstX = to.x;
                    report.worstY = to.y;
                    report.worstZ = to.z;
                }
                hasLast = false;
                continue;
            }

            uint32 const steps = std::max<uint32>(1, uint32(segment / SampleStep));
            float const stepLength = segment / float(steps);
            for (uint32 step = 1; step <= steps; ++step)
            {
                walked += stepLength;
                // Only the ends of a path the navmesh vouches for: that is where the path finder joins the real
                // positions to the mesh.
                if (fromEnds > 0.0f && walked > fromEnds && walked < total - fromEnds)
                {
                    hasLast = false;
                    continue;
                }

                G3D::Vector3 const sample = from + (to - from) * (float(step) / float(steps));
                if (swimmer)
                {
                    // (Under the terrain by more than 2 yd, measured as the ground guard's UnderTheGround does, with no floor
                    // of a building or a cave below it.)
                    float const terrain = map->GetGridHeight(sample.x, sample.y);
                    if (terrain > INVALID_HEIGHT && sample.z < terrain - 1.0f &&
                        map->GetHeight(phaseMask, sample.x, sample.y, sample.z + 2.0f, true, 100.0f) <= INVALID_HEIGHT)
                    {
                        report.offGround += stepLength;
                        report.throughSolid += stepLength;
                        if (terrain - sample.z > report.worstGap)
                        {
                            report.worstGap = terrain - sample.z;
                            report.worstX = sample.x;
                            report.worstY = sample.y;
                            report.worstZ = sample.z;
                        }
                        hasLast = false;
                        continue;
                    }
                }
                if (map->IsInWater(phaseMask, sample.x, sample.y, sample.z, collisionHeight))
                {
                    hasLast = false;
                    continue;
                }

                float const floor = FloorAt(map, phaseMask, sample);
                bool const supported = floor > INVALID_HEIGHT;
                bool const broke = supported && hasLast && std::fabs(floor - lastFloor) > FloorBreak;
                hasLast = supported;
                lastFloor = floor;
                if (supported && !broke)
                    continue;

                if (broke)
                    ++report.breaks;
                report.offGround += stepLength;
                float const surface = map->GetHeight(phaseMask, sample.x, sample.y, MAX_HEIGHT, true, MAX_HEIGHT);
                if (surface > INVALID_HEIGHT && sample.z < surface - BelowSurface)
                    report.throughSolid += stepLength;
                float const gap = supported ? std::fabs(floor - sample.z) + FloorBreak : FloorSearch;
                if (gap > report.worstGap)
                {
                    report.worstGap = gap;
                    report.worstX = sample.x;
                    report.worstY = sample.y;
                    report.worstZ = sample.z;
                }
            }
        }
    }
}

void GuildAdventure::EnsureNavmesh(WorldObject const* source, float x, float y, float destX, float destY)
{
    constexpr float StepYards = 100.0f;   // well under a grid's 533 yd: every grid the line crosses
    constexpr float MaxYards = 3000.0f;   // beyond this only the two ends (routes walk such ways leg by leg)
    Map* map = source ? source->FindMap() : nullptr;
    if (!map)
        return;
    float const length = std::hypot(destX - x, destY - y);
    uint32 const steps = length > MaxYards ? 1 : uint32(std::ceil(length / StepYards));
    int32 lastX = -1, lastY = -1;
    bool created = false;
    for (uint32 i = 0; i <= steps; ++i)
    {
        float const t = steps ? float(i) / float(steps) : 0.0f;
        GridCoord const grid = Acore::ComputeGridCoord(x + (destX - x) * t, y + (destY - y) * t);
        if (int32(grid.x_coord) == lastX && int32(grid.y_coord) == lastY)
            continue;
        lastX = int32(grid.x_coord);
        lastY = int32(grid.y_coord);
        if (grid.x_coord < MAX_NUMBER_OF_GRIDS && grid.y_coord < MAX_NUMBER_OF_GRIDS && !map->IsGridCreated(grid))
        {
            map->GetGridTerrainData(grid);
            created = true;
        }
    }
    if (created)
        EnsureSteepPolyTags(map, true);
}

namespace
{
    struct SteepNavState
    {
        std::unordered_set<dtTileRef> seenTiles;
        bool loggedStockFallback = false;
        uint32 waysGeneration = 0;  // the generation of sSteepWays the loaded tiles were made walkable for
    };
    std::mutex sSteepNavMutex;
    std::unordered_map<dtNavMesh const*, SteepNavState> sSteepNavByMesh;
    std::unordered_map<Map const*, uint32> sSteepNavLastScanMs;

    // Ways along which steep ground is walkable (ga_nav_steep_way); under sSteepNavMutex.
    struct SteepWay
    {
        uint32 mapId = 0;
        float radius = 0.0f;
        std::vector<std::array<float, 3>> points;  // Detour's axes: (y, z, x) of the world
        float lo[3] = { 0.0f, 0.0f, 0.0f };
        float hi[3] = { 0.0f, 0.0f, 0.0f };
    };
    std::vector<SteepWay> sSteepWays;
    uint32 sSteepWaysGeneration = 1;
    constexpr float SteepWayHeight = 5.0f;  // a polygon this far above or below a stretch of the way does not count

    // Whether a polygon lies within the way's radius of one of its stretches (across: Detour's x and z) and within
    // SteepWayHeight of its height. The same test as tools/navpath's PolyNearWay, which the generator walks with.
    bool PolyNearSteepWay(dtMeshTile const* tile, dtPoly const& poly, SteepWay const& way)
    {
        float verts[DT_VERTS_PER_POLYGON * 3];
        float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
        float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        int const n = poly.vertCount;
        for (int i = 0; i < n; ++i)
        {
            dtVcopy(&verts[i * 3], &tile->verts[poly.verts[i] * 3]);
            dtVmin(lo, &verts[i * 3]);
            dtVmax(hi, &verts[i * 3]);
        }
        float const r = way.radius;
        if (hi[0] < way.lo[0] - r || lo[0] > way.hi[0] + r || hi[2] < way.lo[2] - r || lo[2] > way.hi[2] + r ||
            hi[1] < way.lo[1] - SteepWayHeight || lo[1] > way.hi[1] + SteepWayHeight)
            return false;
        float const r2 = r * r;
        for (std::size_t s = 1; s < way.points.size(); ++s)
        {
            float const* a = way.points[s - 1].data();
            float const* b = way.points[s].data();
            if (hi[1] < std::min(a[1], b[1]) - SteepWayHeight || lo[1] > std::max(a[1], b[1]) + SteepWayHeight)
                continue;
            if (std::max(a[0], b[0]) < lo[0] - r || std::min(a[0], b[0]) > hi[0] + r ||
                std::max(a[2], b[2]) < lo[2] - r || std::min(a[2], b[2]) > hi[2] + r)
                continue;
            if (dtPointInPolygon(a, verts, n) || dtPointInPolygon(b, verts, n))
                return true;
            for (int i = 0, j = n - 1; i < n; j = i++)
            {
                float const* p = &verts[j * 3];
                float const* q = &verts[i * 3];
                float sp = 0.0f, tq = 0.0f, t = 0.0f;
                if (dtIntersectSegSeg2D(a, b, p, q, sp, tq) && sp >= 0.0f && sp <= 1.0f && tq >= 0.0f && tq <= 1.0f)
                    return true;
                if (dtDistancePtSegSqr2D(p, a, b, t) <= r2 || dtDistancePtSegSqr2D(a, p, q, t) <= r2 ||
                    dtDistancePtSegSqr2D(b, p, q, t) <= r2)
                    return true;
            }
        }
        return false;
    }

    // The steep polygons of a tile along the ways of its map become walkable ground. Under sSteepNavMutex.
    uint32 WalkableSteepTileLocked(dtNavMesh* navMesh, dtMeshTile const* tile, uint32 mapId)
    {
        if (sSteepWays.empty() || !navMesh || !tile || !tile->header || !tile->polys || !tile->verts)
            return 0;
        float const* tlo = tile->header->bmin;
        float const* thi = tile->header->bmax;
        dtPolyRef const base = navMesh->getPolyRefBase(tile);
        uint32 cleared = 0;
        for (SteepWay const& way : sSteepWays)
        {
            float const r = way.radius;
            if (way.mapId != mapId || thi[0] < way.lo[0] - r || tlo[0] > way.hi[0] + r || thi[2] < way.lo[2] - r ||
                tlo[2] > way.hi[2] + r)
                continue;
            for (int p = 0; p < tile->header->polyCount; ++p)
            {
                dtPoly const& poly = tile->polys[p];
                if (poly.getType() != DT_POLYTYPE_GROUND || poly.flags != NAV_GROUND_STEEP || poly.vertCount < 3)
                    continue;
                if (!PolyNearSteepWay(tile, poly, way))
                    continue;
                dtPolyRef const ref = base | dtPolyRef(p);
                navMesh->setPolyFlags(ref, NAV_GROUND);
                navMesh->setPolyArea(ref, NAV_GROUND);
                ++cleared;
            }
        }
        return cleared;
    }
}

void GuildAdventure::LoadWalkableSteepWays()
{
    std::vector<SteepWay> ways;
    if (QueryResult result = WorldDatabase.Query("SELECT map_id, radius, points FROM ga_nav_steep_way"))
    {
        do
        {
            Field* fields = result->Fetch();
            SteepWay way;
            way.mapId = fields[0].Get<uint32>();
            way.radius = fields[1].Get<float>();
            std::istringstream points(fields[2].Get<std::string>());
            std::string point;
            while (std::getline(points, point, ';'))
            {
                std::istringstream xyz(point);
                float x = 0.0f, y = 0.0f, z = 0.0f;
                if (xyz >> x >> y >> z)
                    way.points.push_back({ y, z, x });
            }
            if (way.points.size() < 2 || way.radius <= 0.0f)
                continue;
            dtVcopy(way.lo, way.points[0].data());
            dtVcopy(way.hi, way.points[0].data());
            for (auto const& p : way.points)
            {
                dtVmin(way.lo, p.data());
                dtVmax(way.hi, p.data());
            }
            ways.push_back(std::move(way));
        } while (result->NextRow());
    }
    std::lock_guard<std::mutex> guard(sSteepNavMutex);
    sSteepWays = std::move(ways);
    ++sSteepWaysGeneration;
    LOG_INFO("module", "mod-guild-adventure: {} ways with walkable steep ground (ga_nav_steep_way)", sSteepWays.size());
}

uint32 GuildAdventure::WalkableSteepTile(dtNavMesh* navMesh, dtMeshTile const* tile, uint32 mapId)
{
    std::lock_guard<std::mutex> guard(sSteepNavMutex);
    return WalkableSteepTileLocked(navMesh, tile, mapId);
}

uint32 GuildAdventure::TagStockSteepTile(dtNavMesh* navMesh, dtMeshTile const* tile)
{
    if (!navMesh || !tile || !tile->header || !tile->polys || !tile->verts || !tile->detailMeshes || !tile->detailTris)
        return 0;

    int const polyCount = tile->header->polyCount;
    // Fast check: if the tile already carries any native NAV_GROUND_STEEP polygon (self-extracted with
    // mod-playerbots' modAlmostUnwalkableTriangles), leave it untouched.
    for (int p = 0; p < polyCount; ++p)
        if (tile->polys[p].flags & NAV_GROUND_STEEP)
            return 0;

    // Empirical thresholds verified on stock AC v20 tiles (Stormwind, Ironforge, Dun Morogh, Elwynn):
    //   - cos(50 deg) matches the WoW 3.3.5a client walkability limit
    //   - vertical span >= 2.0 yd preserves curbs, doorway thresholds, and 1.6-yd walkableClimb steps in cities
    //   - >= 60% steep detail-mesh surface area preserves wide road-edge polygons (e.g. Ironforge ramp) while
    //     blocking steep mountainside faces
    constexpr float CosSteep50 = 0.6427876f;
    constexpr float MinVerticalSpan = 2.0f;
    constexpr float MinSteepAreaFrac = 0.60f;

    dtPolyRef const baseRef = navMesh->getPolyRefBase(tile);
    uint32 tagged = 0;
    for (int p = 0; p < polyCount; ++p)
    {
        dtPoly const& poly = tile->polys[p];
        if (poly.getType() != DT_POLYTYPE_GROUND || poly.flags != NAV_GROUND || poly.vertCount < 3)
            continue;

        float minY = std::numeric_limits<float>::max();
        float maxY = std::numeric_limits<float>::lowest();
        for (unsigned char v = 0; v < poly.vertCount; ++v)
        {
            float const y = tile->verts[poly.verts[v] * 3 + 1];
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
        if (maxY - minY < MinVerticalSpan)
            continue;

        dtPolyDetail const& pd = tile->detailMeshes[p];
        auto getVert = [&](unsigned char idx) -> float const*
        {
            if (idx < poly.vertCount)
                return &tile->verts[poly.verts[idx] * 3];
            return &tile->detailVerts[(pd.vertBase + idx - poly.vertCount) * 3];
        };

        float totalArea = 0.0f;
        float steepArea = 0.0f;
        for (unsigned char t = 0; t < pd.triCount; ++t)
        {
            unsigned char const* tri = &tile->detailTris[(pd.triBase + t) * 4];
            float const* v0 = getVert(tri[0]);
            float const* v1 = getVert(tri[1]);
            float const* v2 = getVert(tri[2]);
            float const e0x = v1[0] - v0[0], e0y = v1[1] - v0[1], e0z = v1[2] - v0[2];
            float const e1x = v2[0] - v0[0], e1y = v2[1] - v0[1], e1z = v2[2] - v0[2];
            float const nx = e0y * e1z - e0z * e1y;
            float const ny = e0z * e1x - e0x * e1z;
            float const nz = e0x * e1y - e0y * e1x;
            float const len = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (len > 1e-6f)
            {
                float const area = 0.5f * len;
                totalArea += area;
                if (std::fabs(ny) / len <= CosSteep50)
                    steepArea += area;
            }
        }
        if (totalArea > 0.0f && steepArea >= MinSteepAreaFrac * totalArea)
        {
            dtPolyRef const ref = baseRef | dtPolyRef(p);
            navMesh->setPolyFlags(ref, NAV_GROUND_STEEP);
            navMesh->setPolyArea(ref, NAV_GROUND_STEEP);
            ++tagged;
        }
    }
    return tagged;
}

void GuildAdventure::EnsureSteepPolyTags(Map* map, bool force)
{
    if (!map)
        return;
    std::shared_ptr<dtNavMesh> const navMesh = map->GetMapCollisionData().GetMMapNavMeshSharedPtr();
    if (!navMesh)
        return;

    constexpr uint32 ScanIntervalMs = 1000;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::lock_guard<std::mutex> guard(sSteepNavMutex);
    if (!force)
    {
        uint32& lastMs = sSteepNavLastScanMs[map];
        if (lastMs && getMSTimeDiff(lastMs, now) < ScanIntervalMs)
            return;
        lastMs = now;
    }

    SteepNavState& state = sSteepNavByMesh[navMesh.get()];
    // Ways read (again) since the last scan: the tiles loaded before them are made walkable along them too.
    bool const waysChanged = state.waysGeneration != sSteepWaysGeneration;
    state.waysGeneration = sSteepWaysGeneration;
    dtNavMesh const* constMesh = navMesh.get();
    int const maxTiles = constMesh->getMaxTiles();
    uint32 newlyTagged = 0;
    uint32 newlyTaggedTiles = 0;
    uint32 madeWalkable = 0;
    for (int i = 0; i < maxTiles; ++i)
    {
        dtMeshTile const* tile = constMesh->getTile(i);
        if (!tile || !tile->header)
            continue;
        dtTileRef const ref = constMesh->getTileRef(tile);
        bool const fresh = state.seenTiles.insert(ref).second;
        if (fresh)
            if (uint32 const n = TagStockSteepTile(navMesh.get(), tile))
            {
                newlyTagged += n;
                ++newlyTaggedTiles;
            }
        if (fresh || waysChanged)
            madeWalkable += WalkableSteepTileLocked(navMesh.get(), tile, map->GetId());
    }
    if (madeWalkable > 0)
        LOG_INFO("module", "mod-guild-adventure: map {}: {} steep polygons along the ways with walkable steep ground "
            "(ga_nav_steep_way) are walkable ground", map->GetId(), madeWalkable);
    if (newlyTagged > 0 && !state.loggedStockFallback)
    {
        state.loggedStockFallback = true;
        LOG_INFO("module", "mod-guild-adventure: map {} uses stock mmaps without NAV_GROUND_STEEP flags; runtime steep-slope "
            "fallback tagged {} steep polygons across {} tile(s) (>50 deg, dz >= 2 yd)",
            map->GetId(), newlyTagged, newlyTaggedTiles);
    }
}

void GuildAdventure::ForgetSteepPolyTags(Map const* map)
{
    if (!map)
        return;
    std::lock_guard<std::mutex> guard(sSteepNavMutex);
    sSteepNavLastScanMs.erase(map);
    if (!map->GetInstanceId())
        if (std::shared_ptr<dtNavMesh> const navMesh = map->GetMapCollisionData().GetMMapNavMeshSharedPtr())
            sSteepNavByMesh.erase(navMesh.get());
}

bool GuildAdventure::NavmeshGroundNear(WorldObject const* source, float x, float y, float z, float across, float upDown,
    float& groundX, float& groundY, float& groundZ)
{
    Map* map = source ? source->FindMap() : nullptr;
    if (!map)
        return false;
    EnsureNavmesh(source, x, y, x, y);
    dtNavMeshQuery const* query = map->GetMapCollisionData().GetMMapData().GetNavMeshQuery();
    if (!query)
        return false;
    dtQueryFilter filter;
    filter.setIncludeFlags(NAV_GROUND | NAV_WATER);
    filter.setExcludeFlags(NAV_MAGMA | NAV_SLIME | NAV_GROUND_STEEP);
    // (Detour's axes: y, z, x.)
    float const centre[3] = { y, z, x };
    float const extents[3] = { across, upDown, across };
    dtPolyRef ref = 0;
    float nearest[3] = { 0.0f, 0.0f, 0.0f };
    if (dtStatusFailed(query->findNearestPoly(centre, extents, &filter, &ref, nearest)) || !ref)
        return false;
    groundX = nearest[2];
    groundY = nearest[0];
    groundZ = nearest[1];
    return true;
}

bool GuildAdventure::PathEndsAt(WorldObject const* source, float destX, float destY, float destZ)
{
    constexpr float NearYards = 6.0f;   // within this (its height included) the spot is there anyway
    constexpr float EndYards = 6.0f;    // the path's end this far from the spot across
    constexpr float EndHeight = 4.0f;   // ... and up or down
    if (!source || !source->FindMap())
        return false;
    float const dx = destX - source->GetPositionX();
    float const dy = destY - source->GetPositionY();
    float const dz = destZ - source->GetPositionZ();
    if (dx * dx + dy * dy + dz * dz <= NearYards * NearYards && std::fabs(dz) <= 2.5f &&
        source->IsWithinLOS(destX, destY, destZ + 1.0f))
        return true;
    EnsureNavmesh(source, source->GetPositionX(), source->GetPositionY(), destX, destY);
    PathGenerator path(source);
    ApplyDryBias(source, path);
    if (!path.CalculatePath(destX, destY, destZ, false))
        return false;
    Movement::PointsArray const& points = path.GetPath();
    if ((path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) || points.size() < 2)
        return false;
    G3D::Vector3 const& end = points.back();
    return std::hypot(end.x - destX, end.y - destY) <= EndYards && std::fabs(end.z - destZ) <= EndHeight;
}

namespace
{
    bool ComputeWalkReaches(WorldObject const* source, float x, float y, float z, float destX, float destY, float destZ, float* length);

    // The walk cache (docs/performance.md PF-2). Nearly every route search proves the walks between the start and its
    // nearest road nodes and between the nodes nearest to the destination and the destination with the path finder,
    // and nothing changed between two searches: the navmesh, the nodes, the flight masters stay where they are. A
    // walk is remembered by map, the walker's kind (the path finder's filter: a bot keeps off steep slopes, a client
    // does not; in water or not) and both ends rounded to CellYards. A "no" lives shorter: the navmesh of a grid that
    // was not loaded answers no as well.
    constexpr float CellYards = 8.0f;
    constexpr uint64 YesTtlMs = 10 * MINUTE * IN_MILLISECONDS;
    constexpr uint64 NoTtlMs = 3 * MINUTE * IN_MILLISECONDS;
    constexpr uint64 PurgeEveryMs = MINUTE * IN_MILLISECONDS;
    constexpr std::size_t MaxEntries = 400000;

    struct WalkKey
    {
        uint32 map = 0;
        uint32 kind = 0;
        int32 fx = 0, fy = 0, fz = 0, tx = 0, ty = 0, tz = 0;
        bool operator==(WalkKey const& other) const
        {
            return map == other.map && kind == other.kind && fx == other.fx && fy == other.fy && fz == other.fz &&
                tx == other.tx && ty == other.ty && tz == other.tz;
        }
    };

    struct WalkKeyHash
    {
        std::size_t operator()(WalkKey const& key) const
        {
            uint64 h = 1469598103934665603ull;
            for (uint32 part : { key.map, key.kind, uint32(key.fx), uint32(key.fy), uint32(key.fz), uint32(key.tx), uint32(key.ty),
                uint32(key.tz) })
            {
                h ^= part;
                h *= 1099511628211ull;
            }
            return std::size_t(h);
        }
    };

    struct WalkAnswer
    {
        bool reaches = false;
        float length = 0.0f;
        uint64 expiresAt = 0;
    };

    std::mutex walkCacheLock;
    std::unordered_map<WalkKey, WalkAnswer, WalkKeyHash> walkCache;
    uint64 walkCachePurgeAt = 0;

    struct CaveCacheEntry
    {
        bool found = false;
        CaveRoute route;
        uint64 expiresAt = 0;
    };
    constexpr std::size_t MaxCaveCacheEntries = 2048;
    constexpr uint64 CaveYesTtlMs = 30 * MINUTE * IN_MILLISECONDS;
    constexpr uint64 CaveNoTtlMs = 5 * MINUTE * IN_MILLISECONDS;
    std::mutex caveCacheLock;
    std::unordered_map<uint64, CaveCacheEntry> caveCache;

    int32 WalkCell(float coordinate) { return int32(std::floor(coordinate / CellYards)); }
}

bool GuildAdventure::WalkReaches(WorldObject const* source, float x, float y, float z, float destX, float destY, float destZ, float* length)
{
    Player const* player = source ? source->ToPlayer() : nullptr;
    if (!player || !GetSettings().plannerRouteCache)
    {
        Perf::Counters& counters = Perf::Get();
        counters.walkProbes.fetch_add(1, std::memory_order_relaxed);
        Perf::ScopedUs timer(counters.walkUs);
        return ComputeWalkReaches(source, x, y, z, destX, destY, destZ, length);
    }

    // The path finder's filter for this walker (PathGenerator::CreateFilter / UpdateFilter): a headless session's
    // character or a watched character (CP-14) keeps off steep slopes; one in water may swim from where it is.
    uint32 kind = player->GetPhaseMask() << 2;
    if ((player->GetSession() && player->GetSession()->IsHeadless())
#ifdef GUILDADVENTURE_CP14_BOT_PATH_FILTER
        || player->UsesBotPathFilter()
#endif
    )
        kind |= 1;
    if (player->IsInWater() || player->IsUnderWater())
        kind |= 2;
    WalkKey const key{ player->GetMapId(), kind, WalkCell(x), WalkCell(y), WalkCell(z), WalkCell(destX), WalkCell(destY), WalkCell(destZ) };
    uint64 const now = Perf::NowMs();
    Perf::Counters& counters = Perf::Get();
    {
        std::lock_guard<std::mutex> guard(walkCacheLock);
        if (now >= walkCachePurgeAt)
        {
            walkCachePurgeAt = now + PurgeEveryMs;
            for (auto itr = walkCache.begin(); itr != walkCache.end();)
                itr = now >= itr->second.expiresAt ? walkCache.erase(itr) : std::next(itr);
            if (walkCache.size() > MaxEntries)
                walkCache.clear();
        }
        auto known = walkCache.find(key);
        if (known != walkCache.end() && now < known->second.expiresAt)
        {
            counters.walkHits.fetch_add(1, std::memory_order_relaxed);
            if (length && known->second.reaches)
                *length = known->second.length;
            return known->second.reaches;
        }
    }

    float walked = 0.0f;
    bool reaches;
    {
        counters.walkProbes.fetch_add(1, std::memory_order_relaxed);
        Perf::ScopedUs timer(counters.walkUs);
        reaches = ComputeWalkReaches(source, x, y, z, destX, destY, destZ, &walked);
    }
    {
        std::lock_guard<std::mutex> guard(walkCacheLock);
        walkCache[key] = WalkAnswer{ reaches, walked, now + (reaches ? YesTtlMs : NoTtlMs) };
    }
    if (length && reaches)
        *length = walked;
    return reaches;
}

std::size_t GuildAdventure::WalkCacheSize()
{
    std::lock_guard<std::mutex> guard(walkCacheLock);
    return walkCache.size();
}

void GuildAdventure::ClearWalkCache()
{
    {
        std::lock_guard<std::mutex> guard(walkCacheLock);
        walkCache.clear();
    }
    {
        std::lock_guard<std::mutex> guard(caveCacheLock);
        caveCache.clear();
    }
}

namespace
{
bool ComputeWalkReaches(WorldObject const* source, float x, float y, float z, float destX, float destY, float destZ, float* length)
{
    constexpr int MaxHops = 16;
    constexpr float Headway = 15.0f; // a path that ends less than this closer to the target has run into something
    constexpr float Arrived = 12.0f;  // NPCs stand a few yards off the navmesh (on a pier, behind a counter)

    if (!source || !source->FindMap())
        return false;
    float walked = 0.0f;
    EnsureNavmesh(source, x, y, destX, destY);
    for (int hop = 0; hop < MaxHops; ++hop)
    {
        float const left = std::sqrt((destX - x) * (destX - x) + (destY - y) * (destY - y) + (destZ - z) * (destZ - z));
        if (left <= Arrived && std::fabs(destZ - z) <= 3.5f)
        {
            if (length)
                *length = walked;
            return true;
        }
        PathGenerator path(source);
        ApplyDryBias(source, path);
        if (!path.CalculatePath(x, y, z, destX, destY, destZ, false))
            return false;
        uint32 const type = path.GetPathType();
        Movement::PointsArray const& points = path.GetPath();
        if ((type & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) || points.size() < 2)
            return false;
        // A start far from the navmesh: the path begins with a stretch from the start to the nearest polygon, through
        // whatever lies between (bug triage L3: a mage on a cave floor of Tanaris' Gaping Chasm, 35 yd under the surface,
        // "reached" road node 3158 92 yd away by a path whose first leg ran 35 yd up through the rock, so IsCutOff never
        // saw it cut off, for 34 minutes). Its first stretch has to be one the ground guard lets a bot walk.
        if (type & PATHFIND_FARFROMPOLY_START)
        {
            constexpr std::size_t HeadPoints = 12;
            Movement::PointsArray head(points.begin(), points.begin() + std::min(points.size(), HeadPoints));
            PathReport headReport;
            Sample(source, head, 0.0f, headReport);
            if (headReport.LeavesTheGround())
                return false;
        }
        float hopLength = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i)
            hopLength += (points[i] - points[i - 1]).length();
        if (!(type & PATHFIND_INCOMPLETE))
        {
            if (length)
                *length = walked + hopLength;
            return true;
        }
        // Incomplete: a path of a single polygon ends at the target itself although nothing leads there; any other
        // ends where the search stopped.
        if (points.size() <= 2)
            return false;
        G3D::Vector3 const& end = points.back();
        float const leftThen = std::sqrt((destX - end.x) * (destX - end.x) + (destY - end.y) * (destY - end.y) + (destZ - end.z) * (destZ - end.z));
        if (leftThen <= Arrived && std::fabs(destZ - end.z) <= 3.5f)
        {
            // An incomplete path can end at the target itself whatever lies between it and where the navmesh part
            // ends (14 yd of rock: the path over the hill above Booty Bay's tunnel "reached" a node inside the
            // tunnel). Its last stretch has to be one the ground guard lets a bot walk.
            constexpr std::size_t TailPoints = 12;
            Movement::PointsArray tail(points.end() - std::min(points.size(), TailPoints), points.end());
            PathReport tailReport;
            Sample(source, tail, 0.0f, tailReport);
            if (tailReport.LeavesTheGround())
                return false;
            if (length)
                *length = walked + hopLength;
            return true;
        }
        if (leftThen > left - Headway)
            return false;
        walked += hopLength;
        x = end.x;
        y = end.y;
        z = end.z;
    }
    return false;
}
}

bool GuildAdventure::PathPointAhead(WorldObject const* source, float x, float y, float z, float destX, float destY, float destZ,
    float ahead, float& outX, float& outY, float& outZ)
{
    constexpr float MinLength = 15.0f;
    if (!source || !source->FindMap())
        return false;
    EnsureNavmesh(source, x, y, destX, destY);
    PathGenerator path(source);
    ApplyDryBias(source, path);
    if (!path.CalculatePath(x, y, z, destX, destY, destZ, false))
        return false;
    Movement::PointsArray const& points = path.GetPath();
    if ((path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) || points.size() < 3)
        return false;
    float along = 0.0f;
    std::size_t at = 0;
    for (std::size_t i = 1; i < points.size() && along < ahead; ++i)
    {
        along += (points[i] - points[i - 1]).length();
        at = i;
    }
    if (along < MinLength)
        return false;
    outX = points[at].x;
    outY = points[at].y;
    outZ = points[at].z;
    return true;
}

bool GuildAdventure::NavmeshStart(WorldObject const* source, float x, float y, float z, float towardX, float towardY, float towardZ,
    float& outX, float& outY, float& outZ)
{
    if (!source || !source->FindMap())
        return false;
    EnsureNavmesh(source, x, y, towardX, towardY);
    PathGenerator path(source);
    ApplyDryBias(source, path);
    if (!path.CalculatePath(x, y, z, towardX, towardY, towardZ, false) || (path.GetPathType() & PATHFIND_NOPATH) ||
        path.GetPath().size() < 2 || (path.GetPathType() & PATHFIND_NOT_USING_PATH))
        return false;
    G3D::Vector3 const& first = path.GetPath().front();
    outX = first.x;
    outY = first.y;
    outZ = first.z;
    return true;
}

void GuildAdventure::ApplyDryBias(WorldObject const* source, PathGenerator& path)
{
    if (!source)
        return;
    Map* map = source->FindMap();
    if (!map || map->IsDungeon())
        return;
    Unit const* unit = source->ToUnit();
    if (unit && (IsSwimming(unit) || IsDiving(unit)))
        return;
    // Prefer dry roads & bridges (e.g. Stormwind canals) over cutting through water, and keep off magma, slime, and
    // steep (>50 deg) mountainsides (SetExcludeFlags replaces the filter mask, so NAV_GROUND_STEEP must be preserved).
    path.SetNavTerrainCost(NAV_WATER, 8.0f);
    path.SetExcludeFlags(NAV_MAGMA | NAV_SLIME | NAV_GROUND_STEEP);
}

bool GuildAdventure::PathCutsDeepWater(WorldObject const* source, PathGenerator const& path)
{
    Movement::PointsArray const& pts = path.GetPath();
    if (!source || pts.size() < 2)
        return false;
    Map* map = source->FindMap();
    if (!map || map->IsDungeon())
        return false;

    uint32 const phaseMask = source->GetPhaseMask();
    float const collHeight = source->GetCollisionHeight();
    auto isDeepWater = [&](float px, float py, float pz) -> bool
    {
        float const probeZ = WaterProbeZ(map, px, py, pz);
        if (!map->IsInWater(phaseMask, px, py, probeZ, collHeight))
            return false;
        LiquidData const liquid = map->GetLiquidData(phaseMask, px, py, probeZ + 0.5f, collHeight, {});
        if (liquid.Status == LIQUID_MAP_UNDER_WATER || liquid.Status == LIQUID_MAP_IN_WATER)
        {
            float const floorZ = map->GetHeight(phaseMask, px, py, liquid.Level, true, 30.0f);
            if (floorZ <= INVALID_HEIGHT + 100.0f || liquid.Level - floorZ >= 1.2f)
                return true;
        }
        return false;
    };

    for (std::size_t i = 1; i < pts.size(); ++i)
    {
        G3D::Vector3 const& a = pts[i - 1];
        G3D::Vector3 const& b = pts[i];
        float const seg = (b - a).length();
        int const steps = std::clamp(int(std::ceil(seg / 5.0f)), 1, 24);
        for (int s = 1; s <= steps; ++s)
        {
            // Skip the very last endpoint (destination itself is checked by caller).
            if (i + 1 == pts.size() && s == steps)
                continue;
            float const t = float(s) / float(steps);
            float const px = a.x + (b.x - a.x) * t;
            float const py = a.y + (b.y - a.y) * t;
            float const pz = a.z + (b.z - a.z) * t;
            if (isDeepWater(px, py, pz))
                return true;
        }
    }
    return false;
}

bool GuildAdventure::IsUnderRoof(Map const* map, uint32 phaseMask, float x, float y, float z, float roofDelta)
{
    if (!map)
        return false;
    float const skyZ = map->GetHeight(phaseMask, x, y, MAX_HEIGHT, true, MAX_HEIGHT);
    if (skyZ <= INVALID_HEIGHT + 100.0f)
        return false;
    return (skyZ - z) > roofDelta;
}

std::optional<CaveRoute> GuildAdventure::FindCaveNavRoute(WorldObject const* source, float tx, float ty, float tz)
{
    Map* map = source ? source->FindMap() : nullptr;
    if (!map || map->IsDungeon())
        return std::nullopt;

    uint32 const mapId = source->GetMapId();
    uint32 const phaseMask = source->GetPhaseMask();
    float const collHeight = source->GetCollisionHeight();

    uint64 const qx = uint64(int64(std::floor(tx / 6.0f))) & 0xFFFFFull;
    uint64 const qy = uint64(int64(std::floor(ty / 6.0f))) & 0xFFFFFull;
    uint64 const qz = uint64(int64(std::floor(tz / 6.0f))) & 0xFFFull;
    uint64 const cacheKey = (uint64(mapId & 0xFFFu) << 52) | (qz << 40) | (qx << 20) | qy;
    uint64 const now = Perf::NowMs();

    {
        std::lock_guard<std::mutex> guard(caveCacheLock);
        auto it = caveCache.find(cacheKey);
        if (it != caveCache.end() && now < it->second.expiresAt)
            return it->second.found ? std::optional<CaveRoute>(it->second.route) : std::nullopt;
    }

    EnsureNavmesh(source, tx, ty, tx, ty);

    auto isGenuineOpenSky = [&](float x, float y, float z) -> bool
    {
        float const skyZ = map->GetHeight(phaseMask, x, y, MAX_HEIGHT, true, MAX_HEIGHT);
        if (skyZ <= INVALID_HEIGHT + 100.0f || (skyZ - z) > 3.8f)
            return false;
        if (map->IsUnderWater(phaseMask, x, y, z, collHeight))
            return false;
        return true;
    };

    auto polyCentroidWoW = [](dtMeshTile const* tile, dtPoly const* poly, float& ox, float& oy, float& oz) -> bool
    {
        if (!tile || !poly || poly->vertCount == 0)
            return false;
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        for (unsigned char v = 0; v < poly->vertCount; ++v)
        {
            float const* vp = &tile->verts[poly->verts[v] * 3];
            // Detour (x, y, z) -> WoW (z, x, y)
            sx += vp[2];
            sy += vp[0];
            sz += vp[1];
        }
        float const inv = 1.0f / float(poly->vertCount);
        ox = sx * inv;
        oy = sy * inv;
        oz = sz * inv;
        return true;
    };

    auto storeCache = [&](std::optional<CaveRoute> const& result)
    {
        std::lock_guard<std::mutex> guard(caveCacheLock);
        if (caveCache.size() >= MaxCaveCacheEntries)
            caveCache.clear();
        CaveCacheEntry entry;
        entry.found = result.has_value();
        if (result)
            entry.route = *result;
        entry.expiresAt = now + (entry.found ? CaveYesTtlMs : CaveNoTtlMs);
        caveCache[cacheKey] = std::move(entry);
    };

    // 1. Primary solver: Detour polygon-graph Dijkstra across intra-tile and cross-tile links.
    dtNavMesh const* navMesh = map->GetMapCollisionData().GetMMapData().GetNavMesh();
    dtNavMeshQuery const* navQuery = map->GetMapCollisionData().GetMMapData().GetNavMeshQuery();
    if (navMesh && navQuery)
    {
        dtQueryFilter filter;
        filter.setIncludeFlags(NAV_GROUND | NAV_WATER);
        filter.setExcludeFlags(NAV_MAGMA | NAV_SLIME | NAV_GROUND_STEEP);

        float const dtStart[3] = { ty, tz, tx };
        float const extents[3] = { 4.0f, 6.0f, 4.0f };
        dtPolyRef startPoly = 0;
        float nearestPt[3] = { 0.0f, 0.0f, 0.0f };
        if (dtStatusSucceed(navQuery->findNearestPoly(dtStart, extents, &filter, &startPoly, nearestPt)) &&
            startPoly != 0 && std::fabs(nearestPt[1] - tz) <= 6.0f)
        {
            constexpr std::size_t MaxPolys = 4096;
            std::unordered_map<dtPolyRef, dtPolyRef> parent;
            std::unordered_map<dtPolyRef, float> bestDist;
            std::unordered_map<dtPolyRef, bool> openSky;
            std::unordered_map<dtPolyRef, CavePoint> centroid;
            parent.reserve(1024);
            bestDist.reserve(1024);
            openSky.reserve(1024);
            centroid.reserve(1024);

            using PQItem = std::pair<float, dtPolyRef>;
            std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;

            parent[startPoly] = 0;
            bestDist[startPoly] = 0.0f;
            openSky[startPoly] = false;
            centroid[startPoly] = { nearestPt[2], nearestPt[0], nearestPt[1] };
            pq.emplace(0.0f, startPoly);

            dtPolyRef foundMouthPoly = 0;
            while (!pq.empty() && parent.size() < MaxPolys)
            {
                auto const [curDist, curRef] = pq.top();
                pq.pop();
                if (auto dit = bestDist.find(curRef); dit != bestDist.end() && curDist > dit->second + 0.01f)
                    continue;

                dtMeshTile const* tile = nullptr;
                dtPoly const* poly = nullptr;
                if (dtStatusFailed(navMesh->getTileAndPolyByRef(curRef, &tile, &poly)) || !tile || !poly)
                    continue;

                bool const curOpen = openSky[curRef];
                CavePoint const curPos = centroid[curRef];
                for (unsigned int linkIdx = poly->firstLink; linkIdx != DT_NULL_LINK; linkIdx = tile->links[linkIdx].next)
                {
                    dtPolyRef const neiRef = tile->links[linkIdx].ref;
                    if (!neiRef)
                        continue;

                    dtMeshTile const* neiTile = nullptr;
                    dtPoly const* neiPoly = nullptr;
                    if (dtStatusFailed(navMesh->getTileAndPolyByRef(neiRef, &neiTile, &neiPoly)) || !neiTile || !neiPoly)
                        continue;
                    if (neiPoly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION || (neiPoly->flags & NAV_GROUND) == 0)
                        continue;

                    float cx = 0.0f, cy = 0.0f, cz = 0.0f;
                    if (!polyCentroidWoW(neiTile, neiPoly, cx, cy, cz))
                        continue;

                    float const step3D = std::sqrt(
                        (cx - curPos.x) * (cx - curPos.x) +
                        (cy - curPos.y) * (cy - curPos.y) +
                        (cz - curPos.z) * (cz - curPos.z));
                    float const nextDist = curDist + std::max(0.5f, step3D);
                    if (auto dit = bestDist.find(neiRef); dit != bestDist.end() && nextDist >= dit->second - 0.01f)
                        continue;

                    bool const neiOpen = isGenuineOpenSky(cx, cy, cz);
                    bestDist[neiRef] = nextDist;
                    parent[neiRef] = curRef;
                    openSky[neiRef] = neiOpen;
                    centroid[neiRef] = { cx, cy, cz };

                    // Two consecutive open-sky polygons prevent tiny cave skylights/holes from acting as entrances.
                    if (curOpen && neiOpen)
                    {
                        foundMouthPoly = neiRef;
                        break;
                    }
                    pq.emplace(nextDist, neiRef);
                }
                if (foundMouthPoly)
                    break;
            }

            if (foundMouthPoly)
            {
                std::vector<CavePoint> rawPts;
                dtPolyRef walk = foundMouthPoly;
                std::size_t guard = 0;
                while (walk && guard++ < MaxPolys)
                {
                    if (auto cit = centroid.find(walk); cit != centroid.end())
                        rawPts.push_back(cit->second);
                    auto pit = parent.find(walk);
                    walk = pit != parent.end() ? pit->second : 0;
                }
                if (!rawPts.empty())
                {
                    CaveRoute route;
                    route.entrance = rawPts.front();
                    // Prefer Detour's string-pulled PathGenerator corridor from the cave mouth to the target over raw
                    // triangle centroids (triangle centroids zig-zag left/right along straight tunnels).
                    PathGenerator smooth(source);
                    ApplyDryBias(source, smooth);
                    if (smooth.CalculatePath(route.entrance.x, route.entrance.y, route.entrance.z, tx, ty, tz, false) &&
                        !(smooth.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) &&
                        smooth.GetPath().size() >= 2)
                    {
                        Movement::PointsArray const& sp = smooth.GetPath();
                        route.waypoints.push_back(route.entrance);
                        CavePoint lastKept = route.entrance;
                        float accum = 0.0f;
                        for (std::size_t i = 1; i < sp.size(); ++i)
                        {
                            accum += (sp[i] - sp[i - 1]).length();
                            float const dKept = std::hypot(sp[i].x - lastKept.x, sp[i].y - lastKept.y);
                            float const dzKept = std::fabs(sp[i].z - lastKept.z);
                            if (dKept >= 28.0f || dzKept >= 4.5f)
                            {
                                lastKept = { sp[i].x, sp[i].y, sp[i].z };
                                route.waypoints.push_back(lastKept);
                            }
                        }
                        if (std::hypot(tx - lastKept.x, ty - lastKept.y) > 4.0f || std::fabs(tz - lastKept.z) > 2.5f)
                            route.waypoints.push_back({ tx, ty, tz });
                        else
                            route.waypoints.back() = { tx, ty, tz };
                        route.pathLength = accum;
                    }
                    else
                    {
                        route.waypoints.push_back(rawPts.front());
                        float accum = 0.0f;
                        CavePoint lastKept = rawPts.front();
                        for (std::size_t i = 1; i < rawPts.size(); ++i)
                        {
                            accum += std::hypot(rawPts[i].x - rawPts[i - 1].x, rawPts[i].y - rawPts[i - 1].y);
                            float const dKept = std::hypot(rawPts[i].x - lastKept.x, rawPts[i].y - lastKept.y);
                            float const dzKept = std::fabs(rawPts[i].z - lastKept.z);
                            if (dKept >= 24.0f || dzKept >= 4.0f)
                            {
                                route.waypoints.push_back(rawPts[i]);
                                lastKept = rawPts[i];
                            }
                        }
                        if (std::hypot(tx - lastKept.x, ty - lastKept.y) > 4.0f || std::fabs(tz - lastKept.z) > 2.5f)
                            route.waypoints.push_back({ tx, ty, tz });
                        else
                            route.waypoints.back() = { tx, ty, tz };
                        route.pathLength = accum;
                    }

                    if (GetSettings().debug)
                        LOG_INFO("module", "mod-guild-adventure: cave BFS solved ({:.1f}, {:.1f}, {:.1f}) -> mouth ({:.1f}, {:.1f}, {:.1f}) "
                            "via {} waypoints (~{:.0f} yd, {} polys)", tx, ty, tz, route.entrance.x, route.entrance.y, route.entrance.z,
                            route.waypoints.size(), route.pathLength, parent.size());
                    std::optional<CaveRoute> res = std::move(route);
                    storeCache(res);
                    return res;
                }
            }
        }
    }

    // 2. Fallback: radial outward PathGenerator trace when Detour poly-BFS cannot connect to open sky.
    std::optional<CaveRoute> bestRoute;
    float bestPathLen = std::numeric_limits<float>::max();
    constexpr float Radii[] = { 65.0f, 115.0f, 165.0f, 220.0f };
    constexpr int Angles = 16;
    for (float radius : Radii)
    {
        for (int a = 0; a < Angles; ++a)
        {
            float const ang = float(a) * (2.0f * float(M_PI) / float(Angles));
            float const ox = tx + std::cos(ang) * radius;
            float const oy = ty + std::sin(ang) * radius;
            float const oz = map->GetHeight(phaseMask, ox, oy, MAX_HEIGHT, true, MAX_HEIGHT);
            if (oz <= INVALID_HEIGHT + 100.0f || map->IsUnderWater(phaseMask, ox, oy, oz, collHeight))
                continue;

            PathGenerator path(source);
            ApplyDryBias(source, path);
            if (!path.CalculatePath(tx, ty, tz, ox, oy, oz, false))
                continue;
            if (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH))
                continue;
            Movement::PointsArray const& pts = path.GetPath();
            if (pts.size() < 2)
                continue;

            float accumLen = 0.0f;
            for (std::size_t i = 1; i < pts.size(); ++i)
            {
                accumLen += std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
                bool const prevRoof = IsUnderRoof(map, phaseMask, pts[i - 1].x, pts[i - 1].y, pts[i - 1].z, 6.0f);
                bool const curRoof = IsUnderRoof(map, phaseMask, pts[i].x, pts[i].y, pts[i].z, 6.0f);
                if (prevRoof && !curRoof)
                {
                    std::size_t const pickIdx =
                        (i + 1 < pts.size() && !IsUnderRoof(map, phaseMask, pts[i + 1].x, pts[i + 1].y, pts[i + 1].z, 6.0f))
                            ? (i + 1) : i;
                    if (accumLen < bestPathLen)
                    {
                        bestPathLen = accumLen;
                        CaveRoute r;
                        r.entrance = { pts[pickIdx].x, pts[pickIdx].y, pts[pickIdx].z };
                        r.pathLength = accumLen;
                        CavePoint last = r.entrance;
                        r.waypoints.push_back(last);
                        for (int k = int(pickIdx) - 1; k >= 0; --k)
                        {
                            if (std::hypot(pts[k].x - last.x, pts[k].y - last.y) >= 12.0f || std::fabs(pts[k].z - last.z) >= 3.5f)
                            {
                                last = { pts[k].x, pts[k].y, pts[k].z };
                                r.waypoints.push_back(last);
                            }
                        }
                        r.waypoints.push_back({ tx, ty, tz });
                        bestRoute = std::move(r);
                    }
                    break;
                }
            }
        }
        if (bestRoute)
            break;
    }

    storeCache(bestRoute);
    return bestRoute;
}

float GuildAdventure::WaterProbeZ(Map const* map, float x, float y, float z)
{
    // The core's water test (GridTerrainData::GetLiquidData) wants the point no more than 0.2 yd under the terrain.
    constexpr float BedSlackYards = 3.0f;
    if (!map)
        return z;
    float const ground = map->GetGridHeight(x, y);
    if (ground > INVALID_HEIGHT && z < ground && ground - z <= BedSlackYards)
        return ground + 0.05f;
    return z;
}

bool GuildAdventure::IsSwimming(Unit const* unit)
{
    Map const* map = unit ? unit->FindMap() : nullptr;
    return map && map->IsInWater(unit->GetPhaseMask(), unit->GetPositionX(), unit->GetPositionY(),
        WaterProbeZ(map, unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()), unit->GetCollisionHeight());
}

bool GuildAdventure::IsDiving(Unit const* unit)
{
    Map const* map = unit ? unit->FindMap() : nullptr;
    return map && map->IsUnderWater(unit->GetPhaseMask(), unit->GetPositionX(), unit->GetPositionY(),
        WaterProbeZ(map, unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()), unit->GetCollisionHeight());
}

PathReport GuildAdventure::ProbePath(WorldObject const* source, float x, float y, float z, float destX, float destY, float destZ)
{
    PathReport report;
    if (!source || !source->FindMap())
        return report;

    EnsureNavmesh(source, x, y, destX, destY);
    PathGenerator path(source);
    if (!path.CalculatePath(x, y, z, destX, destY, destZ, false))
        return report;

    report.valid = true;
    report.type = path.GetPathType();
    report.points = path.GetPath().size();
    report.straight = std::sqrt((destX - x) * (destX - x) + (destY - y) * (destY - y) + (destZ - z) * (destZ - z));
    // The point movement follows the path's points; without a path (PATHFIND_NOPATH) it runs a straight line to the
    // destination. A path of two points is a straight line too, to wherever the path finder put its end: for a target
    // it cannot reach from the start polygon that is the target itself.
    report.straightLine = (report.type & PATHFIND_NOPATH) || report.points <= 2;
    Movement::PointsArray line = path.GetPath();
    if ((report.type & PATHFIND_NOPATH) || line.size() < 2)
    {
        line.clear();
        line.push_back(G3D::Vector3(x, y, z));
        line.push_back(G3D::Vector3(destX, destY, destZ));
    }
    report.endX = line.back().x;
    report.endY = line.back().y;
    report.endZ = line.back().z;
    Sample(source, line, 0.0f, report);
    return report;
}

PathReport GuildAdventure::ProbeMovement(Unit const* unit, PathGenerator const& path, bool usesPath, float destX, float destY, float destZ)
{
    // The unit stands off the navmesh when the path's first point lies farther from it than this.
    constexpr float OffMeshStart = 3.0f;
    constexpr uint32 Suspicious = PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE | PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH |
        PATHFIND_FARFROMPOLY;

    PathReport report;
    if (!unit || !unit->FindMap())
        return report;

    report.valid = true;
    report.type = path.GetPathType();
    report.points = path.GetPath().size();
    report.straight = unit->GetExactDist(destX, destY, destZ);
    report.straightLine = !usesPath;

    // What PointMovementGenerator does next: MovebyPath along the points, or MoveSplineInit::MoveTo, which takes the
    // path's points again unless there is no path at all (then a straight line to the destination).
    Movement::PointsArray line = path.GetPath();
    if ((report.type & PATHFIND_NOPATH) || line.size() < 2)
    {
        line.clear();
        line.push_back(G3D::Vector3(unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()));
        line.push_back(G3D::Vector3(destX, destY, destZ));
    }
    // The spline starts where the unit stands; the path's first point is the navmesh's idea of it, which can lie on
    // another level when the unit stands off the mesh.
    G3D::Vector3 const position(unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ());
    bool const offMesh = (line[0] - position).length() > OffMeshStart;
    line[0] = position;
    report.endX = line.back().x;
    report.endY = line.back().y;
    report.endZ = line.back().z;

    // A plain navmesh path is walkable ground by construction (the floor lookup would only misjudge it inside
    // buildings: stairs, upper storeys). What the mesh does not vouch for is the step onto it when the unit stands
    // off the mesh, and the step off it at the end.
    if (usesPath && !(report.type & Suspicious))
    {
        // Except its last leg, from the last corner to the destination: near the last polygon the core ends a path at
        // the point asked for, also when that lies in a wall. (A Tin Vein in the wall of Thelgen Rock: the navmesh ends
        // 4 yd before it, the last leg of a "normal" path ran into the rock, and the bot stood there "under the ground"
        // until a rescue.)
        constexpr float LastLegMin = 1.0f;
        if (line.size() >= 2 && (line.back() - line[line.size() - 2]).length() > LastLegMin)
        {
            Movement::PointsArray lastLeg;
            lastLeg.push_back(line[line.size() - 2]);
            lastLeg.push_back(line.back());
            Sample(unit, lastLeg, 0.0f, report);
        }
        if (offMesh)
        {
            Movement::PointsArray step;
            step.push_back(line[0]);
            step.push_back(line[1]);
            Sample(unit, step, 0.0f, report);
        }
        // (Sample set the length of the legs it looked at: the whole path's length now.)
        report.length = 0.0f;
        for (std::size_t i = 1; i < line.size(); ++i)
            report.length += (line[i] - line[i - 1]).length();
        return report;
    }
    Sample(unit, line, 0.0f, report);
    return report;
}

std::string GuildAdventure::DescribePathType(uint32 type)
{
    static std::pair<uint32, char const*> const Flags[] =
    {
        { PATHFIND_NORMAL, "normal" }, { PATHFIND_SHORTCUT, "shortcut" }, { PATHFIND_INCOMPLETE, "incomplete" },
        { PATHFIND_NOPATH, "no path" }, { PATHFIND_NOT_USING_PATH, "not using a path" }, { PATHFIND_SHORT, "short" },
        { PATHFIND_FARFROMPOLY_START, "start far from the navmesh" }, { PATHFIND_FARFROMPOLY_END, "end far from the navmesh" }
    };
    std::string text;
    for (auto const& [flag, name] : Flags)
        if (type & flag)
            text += (text.empty() ? "" : " + ") + std::string(name);
    return text.empty() ? "blank" : text;
}

std::string GuildAdventure::DescribeShort(PathReport const& report)
{
    return Acore::StringFormat("{}, {} points, {:.0f} yd{}; {:.0f} yd through solid ground, {:.0f} yd through the air, worst at "
        "({:.1f}, {:.1f}, {:.1f})", DescribePathType(report.type), report.points, report.length,
        report.straightLine ? " as a straight line" : "", report.throughSolid, report.offGround - report.throughSolid, report.worstX,
        report.worstY, report.worstZ);
}

std::vector<std::string> GuildAdventure::Describe(PathReport const& report)
{
    std::vector<std::string> lines;
    if (!report.valid)
    {
        lines.push_back("no path computed (invalid coordinates or no map)");
        return lines;
    }
    lines.push_back(Acore::StringFormat("path: {}; {} points, {:.0f} yd along the path, {:.0f} yd straight to the target; ends at "
        "({:.1f}, {:.1f}, {:.1f}){}", DescribePathType(report.type), report.points, report.length, report.straight, report.endX,
        report.endY, report.endZ, report.straightLine ? " as a STRAIGHT LINE" : ""));
    if (report.offGround > 0.0f)
        lines.push_back(Acore::StringFormat("off the ground: {:.0f} yd through solid ground, {:.0f} yd through the air, worst at "
            "({:.1f}, {:.1f}, {:.1f}){}", report.throughSolid, report.offGround - report.throughSolid, report.worstX, report.worstY,
            report.worstZ, report.LeavesTheGround() ? " -> leaves the ground" : " (passes: a step or a jump)"));
    else
        lines.push_back("on the ground all the way");
    return lines;
}
