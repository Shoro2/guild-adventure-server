/*
 * The Living Poisons of Naxxramas in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What they are (instance_naxxramas.cpp): behind the place where Patchwerk turns round, three rows of slimes walk across the
 * corridor to Grobbulus, a new one in each row every five seconds. Who comes within two yards of one sets it off, and
 * everybody within five yards of it is dead or nearly so. Nobody can fight them.
 *
 * What the raid does here: it gathers before the first row. Then everybody looks for himself: he runs when the slimes leave a
 * gap for his whole way, over all three rows if there is one, else to the floor between two of them, and waits there for the
 * next. Behind the last row the raid gathers again. Who comes later does the same.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "FightEscape.h"
#include "GroundGuard.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "PathProbe.h"
#include "Player.h"
#include "RunTrace.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, PoisonEntry = 16027, PatchwerkEntry = 16028;
    constexpr uint32 GrobbulusEntry = 15931, GluthEntry = 15932, ThaddiusEntry = 15928;
    constexpr uint32 PauseMs = 700;
    constexpr uint32 GatherMs = 45 * IN_MILLISECONDS;       // so long the raid waits for the last one before the first row
    constexpr uint32 UnseenMs = 12 * IN_MILLISECONDS;       // no slime seen in a row for so long: there is none
    constexpr uint32 GiveUpMs = 150 * IN_MILLISECONDS;
    constexpr float FloorZ = 294.2f;
    constexpr float WalkSpeed = 2.5f, SpawnSeconds = 5.0f, LifeSeconds = 15.2f;
    constexpr float KeepYards = 4.3f;                       // they go off at two and a half

    struct Spot { float x, y; };
    struct Row
    {
        Spot from, to;
        float Length() const { return std::hypot(to.x - from.x, to.y - from.y); }
        // How far a place is behind the row (negative: before it), as the raid comes.
        float Behind(float x, float y) const
        {
            float const length = Length(), dx = (to.x - from.x) / length, dy = (to.y - from.y) / length;
            return -dy * (x - from.x) + dx * (y - from.y);
        }
        float Along(float x, float y) const
        {
            float const length = Length();
            return ((x - from.x) * (to.x - from.x) + (y - from.y) * (to.y - from.y)) / length;
        }
        // Where the row is at that latitude.
        float XAt(float y) const { return from.x + (to.x - from.x) * (y - from.y) / (to.y - from.y); }
    };
    constexpr std::array<Row, 3> Rows = { {
        { { 3128.6f, -3118.8f }, { 3130.3f, -3156.5f } },
        { { 3154.3f, -3125.7f }, { 3144.8f, -3158.4f } },
        { { 3175.4f, -3134.9f }, { 3158.8f, -3164.2f } } } };

    // How many rows lie behind somebody; -1: he is not in this hall.
    int32 RowsPassed(float x, float y)
    {
        if (x > 3185.0f && x < 3330.0f && y > -3300.0f && y < -3140.0f)
            return 3;
        if (x < 3056.0f || x > 3205.0f || y > -3112.0f || y < -3186.0f)
            return -1;
        int32 passed = 0;
        for (Row const& row : Rows)
            passed += row.Behind(x, y) > 0.0f ? 1 : 0;
        return passed;
    }

    // The place of the member with that number: before the rows, between two of them, or behind them.
    Spot PlaceIn(int32 zone, uint32 number)
    {
        uint32 const column = number % 5, row = (number / 5) % 8;
        if (zone == 0)
            return { 3116.0f - 3.0f * float(column), -3134.0f - 2.6f * float(row) };
        if (zone == 3)
        {
            float const along = 3.0f * float(column), across = 2.4f * (float(row) - 3.5f);
            return { 3181.0f + 0.72f * along + 0.69f * across, -3158.0f - 0.69f * along + 0.72f * across };
        }
        float const y = (zone == 1 ? -3127.0f : -3132.0f) - 3.0f * float(row);
        return { (Rows[zone - 1].XAt(y) + Rows[zone].XAt(y)) / 2.0f + 1.4f * (float(column % 3) - 1.0f), y };
    }

    // The slimes of each row as they are now: how far each has come.
    struct Slimes
    {
        std::array<std::vector<float>, 3> along;
        // Can somebody run from here to there, beginning now, and meet none of them?
        bool Free(Spot const& from, Spot const& to, float speed) const
        {
            float const length = std::hypot(to.x - from.x, to.y - from.y);
            float const seconds = length / std::max(speed, 1.0f);
            for (float t = 0.0f; t <= seconds + 0.4f; t += 0.1f)
            {
                float const done = std::clamp((t - 0.15f) / std::max(seconds, 0.1f), 0.0f, 1.0f);
                float const x = from.x + (to.x - from.x) * done, y = from.y + (to.y - from.y) * done;
                for (std::size_t i = 0; i < Rows.size(); ++i)
                {
                    if (along[i].empty())
                        continue;
                    Row const& row = Rows[i];
                    float const end = row.Length();
                    auto meets = [&](float start)
                    {
                        float const come = start + WalkSpeed * t;
                        if (come < 0.0f || come > WalkSpeed * LifeSeconds + 1.0f)
                            return false;
                        float const f = std::min(come, end) / end;
                        return std::hypot(x - (row.from.x + (row.to.x - row.from.x) * f), y - (row.from.y + (row.to.y - row.from.y) * f)) < KeepYards;
                    };
                    float const last = *std::min_element(along[i].begin(), along[i].end());
                    if (std::any_of(along[i].begin(), along[i].end(), meets) || meets(last - WalkSpeed * SpawnSeconds) ||
                        meets(last - 2.0f * WalkSpeed * SpawnSeconds) || meets(last - 3.0f * WalkSpeed * SpawnSeconds))
                        return false;
                }
            }
            return true;
        }
    };
}

// The leader's planner, once a second: true while the raid is busy with the rows on its way to the bosses behind them.
bool OrderService::HoldForPoisonLanes(Player* leader, BotRuntime& rt, uint32 bossEntry)
{
    auto& lanes = rt.dungeon.poisonLanes;
    if (leader->GetMapId() != NaxxMap || (bossEntry != GrobbulusEntry && bossEntry != GluthEntry && bossEntry != ThaddiusEntry))
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    int32 const passed = RowsPassed(leader->GetPositionX(), leader->GetPositionY());
    if (!lanes.since && (passed < 0 || passed > 2 || leader->IsInCombat() || (lanes.gaveUpAt && getMSTimeDiff(lanes.gaveUpAt, now) < 5 * MINUTE * IN_MILLISECONDS)))
        return false;
    lanes.wantedAt = now;
    rt.why = lanes.go ? "In Naxxramas: the raid runs through between the Living Poisons" : "In Naxxramas: the raid gathers before the Living Poisons";
    return true;
}

// Four times a second in Naxxramas.
void OrderService::StepRaidPoisonLanes(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& lanes = run.poisonLanes;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!run.id || lead->GetMapId() != NaxxMap || (!lanes.since && getMSTimeDiff(lanes.looked, now) < 700))
        return;
    lanes.looked = now;
    int32 const leadPassed = RowsPassed(lead->GetPositionX(), lead->GetPositionY());
    bool const wanted = lanes.wantedAt && getMSTimeDiff(lanes.wantedAt, now) < 4 * IN_MILLISECONDS;
    if (!lanes.since && !wanted && leadPassed != 3)
        return;
    struct Walker { Player* player; uint32 number; int32 passed; };
    std::vector<Walker> walkers;
    uint32 number = 0, behind = 0, elsewhere = 0;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        uint32 const own = number++;
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->IsInCombat() || member->IsCharmed() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        int32 const passed = RowsPassed(member->GetPositionX(), member->GetPositionY());
        walkers.push_back({ member, own, passed });
        behind += passed == 3 ? 1 : 0;
        elsewhere += passed < 0 ? 1 : 0;
    }
    bool const before = std::any_of(walkers.begin(), walkers.end(), [](Walker const& walker) { return walker.passed >= 0 && walker.passed < 3; });
    if (!before || (!lanes.since && lead->FindNearestCreature(PatchwerkEntry, 250.0f, true)))
    {
        if (lanes.since)
        {
            LOG_INFO(ActivityLog, "activity: the raid is through between the Living Poisons after {} s ({} behind them, {} on the way)",
                getMSTimeDiff(lanes.since, now) / IN_MILLISECONDS, behind, elsewhere);
            lanes = {};
        }
        return;
    }
    if (!lanes.since)
    {
        lanes.since = now;
        lanes.go = leadPassed == 3;
        LOG_INFO(ActivityLog, "activity: {} members of the raid are before the Living Poisons, {}", walkers.size() - behind - elsewhere,
            lanes.go ? "the others are through" : "they gather there");
    }
    else if (getMSTimeDiff(lanes.since, now) > GiveUpMs)
    {
        LOG_INFO(ActivityLog, "activity: the raid did not get through between the Living Poisons in {} s, it walks on", GiveUpMs / IN_MILLISECONDS);
        lanes = {};
        lanes.gaveUpAt = now;
        return;
    }

    Slimes slimes;
    std::list<Creature*> found;
    // (Seen from somebody who stands in the hall: the leader may be far on.)
    for (Walker const& walker : walkers)
        if (walker.passed >= 0 && walker.passed < 3)
        {
            walker.player->GetCreatureListWithEntryInGrid(found, PoisonEntry, 110.0f);
            break;
        }
    for (Creature* slime : found)
        for (std::size_t i = 0; i < Rows.size(); ++i)
            if (slime->IsAlive() && std::fabs(Rows[i].Behind(slime->GetPositionX(), slime->GetPositionY())) < 2.0f)
            {
                slimes.along[i].push_back(Rows[i].Along(slime->GetPositionX(), slime->GetPositionY()));
                break;
            }
    bool const known = std::all_of(slimes.along.begin(), slimes.along.end(), [](auto const& row) { return !row.empty(); }) ||
        getMSTimeDiff(lanes.since, now) > UnseenMs;

    if (!lanes.go)
    {
        uint32 away = 0;
        for (Walker const& walker : walkers)
            if (walker.passed <= 0)
            {
                Spot const place = PlaceIn(0, walker.number);
                bool const there = walker.player->GetExactDist2d(place.x, place.y) < 2.5f;
                away += there && walker.player->GetHealthPct() > 70.0f ? 0 : 1;
                if (walker.passed == 0 && !there)
                    GoFightSpot(walker.player, lanes.walks, place.x, place.y, FloorZ, now);
                // (Who stands there may drink.)
                BotDriver::SetMountAllowed(walker.player, false);
            }
        if (away && getMSTimeDiff(lanes.since, now) < GatherMs)
            return;
        lanes.go = true;
        LOG_INFO(ActivityLog, "activity: the raid runs through between the Living Poisons ({} not there yet)", away);
    }
    for (Walker const& walker : walkers)
    {
        Player* const member = walker.player;
        if (walker.passed < 0)
            continue;
        BotDriver::PauseAI(member, PauseMs);
        if (walker.passed == 3 || !known)
            continue;
        uint32& until = lanes.runsUntil[member->GetGUID()];
        if (until && now < until && member->isMoving())
            continue;
        Spot const here = { member->GetPositionX(), member->GetPositionY() };
        // (Who comes late from far off walks up to the rows first.)
        if (walker.passed == 0 && here.x < 3095.0f)
        {
            Spot const place = PlaceIn(0, walker.number);
            GoFightSpot(member, lanes.walks, place.x, place.y, FloorZ, now);
            continue;
        }
        float const speed = member->GetSpeed(MOVE_RUN);
        for (int32 zone = 3; zone > walker.passed; --zone)
        {
            bool runs = false;
            // (The eight places of its own column first, then any other: from one of them each way ran along the last row, and a
            // warrior stood between the rows until the raid's look for strays sent it through them, 2026-12-27.)
            for (uint32 other = 0; other < 40 && !runs; ++other)
            {
                Spot const place = PlaceIn(zone, walker.number + 5 * (other % 8) + other / 8);
                if (!slimes.Free(here, place, speed) || Escape::SlimeNear(member, place.x, place.y, FloorZ, 1.0f))
                    continue;
                PathReport const way = ProbePath(member, here.x, here.y, member->GetPositionZ(), place.x, place.y, FloorZ);
                if (!way.valid || way.length > way.straight * 1.04f + 0.5f || sGroundGuard.WouldCancel(member, place.x, place.y, FloorZ))
                    continue;
                if (!member->IsStandState())
                    member->SetStandState(UNIT_STAND_STATE_STAND);
                if (member->IsNonMeleeSpellCast(false, false, true))
                    member->InterruptNonMeleeSpells(false);
                member->GetMotionMaster()->MovePoint(0, place.x, place.y, FloorZ, FORCED_MOVEMENT_RUN);
                until = now + uint32(1000.0f * std::hypot(place.x - here.x, place.y - here.y) / speed) + 500;
                sRunTrace.RaidNote(member->GetGUID(), "move", "poison_lanes", uint32(zone), place.x, place.y, FloorZ);
                runs = true;
            }
            if (runs)
                break;
        }
    }
}
