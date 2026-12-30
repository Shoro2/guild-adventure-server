/*
 * Grobbulus (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_grobbulus.cpp): every 15 seconds a cloud of poison is left where he stands, which grows to 20 yards and
 * lasts 75 seconds. Every 20 seconds he sprays slime over everybody before him, and out of each one hit comes a Fallout Slime.
 * Every 18 seconds, later every 6, he injects somebody, who bursts ten seconds later for everybody within 20 yards and leaves
 * a cloud as well. His pull brings every living Stitched Giant of the hall.
 *
 * What the raid does here: the giants die first, while he is on the upper half of his round. Then its tank leads him along
 * the walls of the hall, one step on with every cloud; healers and casters stand together at his side, out of the clouds and
 * never before him; the injected go away from everybody and come back when it is over; the other tanks take the slimes.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "GroundGuard.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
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
    constexpr uint32 NaxxMap = 533, GrobbulusEntry = 15931, CloudEntry = 16363, SlimeEntry = 16290, GiantEntry = 16025, Injection = 28169, AbolishDisease = 552;
    constexpr uint32 PauseMs = 450;
    // Before the pull this step comes once a second only: with 450 ms their own follow led the raid back to the tank in between,
    // and it walked to and fro for minutes, 2026-12-27.
    constexpr uint32 PullPauseMs = 1300;

    struct Spot { float x, y; };
    constexpr Spot Harbour = { 3290.0f, -3285.0f };     // where the raid comes into the hall (ApproachPlaceOf)
    constexpr Spot Stand = { 3250.0f, -3309.0f };       // where his round stops for a minute, in the middle of the hall
    constexpr float FloorZ = 292.8f, UpZ = 302.0f;
    // The way he is led, from the raid's entrance along the walls and round.
    constexpr std::array<Spot, 5> Ring = { { { 3262.0f, -3275.0f }, { 3326.0f, -3275.0f }, { 3326.0f, -3338.0f }, { 3202.0f, -3338.0f }, { 3202.0f, -3275.0f } } };
    constexpr float StartAt = 28.0f;                    // of that way: (3290, -3275)
    constexpr float CloudYards = 22.0f;                 // from a cloud to the tank's next place
    constexpr float BurstYards = 21.5f;
    constexpr uint32 RoundUpMs = 146 * IN_MILLISECONDS; // from the foot of his ramp up and back to it
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 LeadMs = 6 * IN_MILLISECONDS;

    float RingLength()
    {
        float length = 0.0f;
        for (std::size_t i = 0; i < Ring.size(); ++i)
        {
            Spot const& a = Ring[i];
            Spot const& b = Ring[(i + 1) % Ring.size()];
            length += std::hypot(b.x - a.x, b.y - a.y);
        }
        return length;
    }

    Spot RingAt(float at)
    {
        static float const Length = RingLength();
        at = std::fmod(std::fmod(at, Length) + Length, Length);
        for (std::size_t i = 0; i < Ring.size(); ++i)
        {
            Spot const& a = Ring[i];
            Spot const& b = Ring[(i + 1) % Ring.size()];
            float const part = std::hypot(b.x - a.x, b.y - a.y);
            if (at <= part)
                return { a.x + (b.x - a.x) * at / part, a.y + (b.y - a.y) * at / part };
            at -= part;
        }
        return Ring[0];
    }

    float Yards(Spot const& a, Spot const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

    // Where the raid stands with him there: on the inner side of his way. The clouds he leaves along the walls never close the middle.
    Spot Inner(float at)
    {
        Spot const spot = RingAt(at);
        return { std::clamp(spot.x, 3224.0f, 3304.0f), std::clamp(spot.y, -3316.0f, -3297.0f) };
    }

    // How often a cloud that is left there in ten seconds would stand in his or the raid's way while it lasts.
    uint32 InTheWay(Spot const& at, float ring)
    {
        uint32 count = 0;
        for (float on = 12.0f; on <= 132.0f; on += 12.0f)
        {
            // (He is led some 24 yards on in 15 seconds.)
            float const reach = 2.0f + 0.25f * std::max(on / 1.6f - 10.0f, 0.0f);
            count += Yards(at, RingAt(ring + on)) < std::max(CloudYards, reach + 7.0f) ? 1 : 0;
            count += Yards(at, Inner(ring + on)) < reach + 7.0f ? 1 : 0;
        }
        return count;
    }

    // Of the hall's floor, without the foot of the ramp and the cut-off corner. (The path finder reaches all of it. An injected
    // warrior was sent ten seconds long to a place in the wall, stayed among the raid and burst there, 2026-12-27.)
    bool InHall(Spot const& at)
    {
        return at.x >= 3194.0f && at.x <= 3333.0f && at.y >= -3362.0f && at.y <= -3267.0f && at.x - at.y <= 6677.0f &&
            !(at.x > 3211.0f && at.x < 3249.0f && at.y < -3341.0f);
    }

    template <typename Take>
    void ForHall(Take const& take)
    {
        for (float x = 3196.0f; x <= 3336.0f; x += 5.0f)
            for (float y = -3360.0f; y <= -3270.0f; y += 5.0f)
                if (Spot const at{ x, y }; InHall(at))
                    take(at);
    }

    float FromLine(Spot const& a, Spot const& b, Spot const& p)
    {
        float const dx = b.x - a.x, dy = b.y - a.y, square = dx * dx + dy * dy;
        float const share = square > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / square, 0.0f, 1.0f) : 0.0f;
        return std::hypot(p.x - a.x - share * dx, p.y - a.y - share * dy);
    }

    // His clouds, and the ways round them. (A priest walked fifty yards straight through three of them to the casters' next
    // place, 2026-12-27.)
    struct Clouds
    {
        struct Cloud { Spot at; float reach; };
        std::vector<Cloud> all;

        explicit Clouds(WorldObject const* around)
        {
            std::list<Creature*> found;
            around->GetCreatureListWithEntryInGrid(found, CloudEntry, 150.0f);
            for (Creature* cloud : found)
                if (cloud->IsAlive())
                    all.push_back({ { cloud->GetPositionX(), cloud->GetPositionY() }, cloud->GetCombatReach() });
        }

        // (A cloud reaches whoever stands within its size and his own yard and a half.)
        bool Clear(Spot const& at, float margin) const
        {
            return std::none_of(all.begin(), all.end(), [&](Cloud const& cloud) { return Yards(cloud.at, at) < cloud.reach + margin; });
        }

        float Nearest(Spot const& at) const
        {
            float least = 1000.0f;
            for (Cloud const& cloud : all)
                least = std::min(least, Yards(cloud.at, at) - cloud.reach);
            return least;
        }

        bool Straight(Spot const& a, Spot const& b) const
        {
            return std::none_of(all.begin(), all.end(), [&](Cloud const& cloud) { return FromLine(a, b, cloud.at) < cloud.reach + 2.2f; });
        }

        static constexpr uint32 Wide = 28, High = 19;
        static Spot Node(uint32 index) { return { 3196.0f + 5.0f * float(index % Wide), -3360.0f + 5.0f * float(index / Wide) }; }

        // From every node of the hall's grid the yards to the goal, round the clouds; -1: no way.
        std::vector<float> Field(Spot const& goal) const
        {
            std::vector<float> yards(Wide * High, -1.0f);
            std::vector<bool> open(Wide * High), done(Wide * High, false);
            for (uint32 i = 0; i < Wide * High; ++i)
            {
                Spot const at = Node(i);
                open[i] = InHall(at) && Clear(at, 2.2f);
                if (open[i] && Yards(at, goal) < 9.0f && Straight(at, goal))
                    yards[i] = Yards(at, goal);
            }
            for (;;)
            {
                uint32 next = Wide * High;
                for (uint32 i = 0; i < Wide * High; ++i)
                    if (!done[i] && yards[i] >= 0.0f && (next == Wide * High || yards[i] < yards[next]))
                        next = i;
                if (next == Wide * High)
                    return yards;
                done[next] = true;
                int32 const column = int32(next % Wide), row = int32(next / Wide);
                for (int32 dy = -1; dy <= 1; ++dy)
                    for (int32 dx = -1; dx <= 1; ++dx)
                    {
                        int32 const x = column + dx, y = row + dy;
                        if (x < 0 || y < 0 || x >= int32(Wide) || y >= int32(High))
                            continue;
                        uint32 const i = uint32(y) * Wide + uint32(x);
                        float const sum = yards[next] + 5.0f * ((dx && dy) ? 1.4142f : 1.0f);
                        if (open[i] && !done[i] && (yards[i] < 0.0f || sum < yards[i]) && Straight(Node(next), Node(i)))
                            yards[i] = sum;
                    }
            }
        }

        // The yards of the way to a node of the grid, from the goal of that field; -1: none.
        static float Way(std::vector<float> const& field, Spot const& at)
        {
            uint32 const column = uint32((at.x - 3196.0f) / 5.0f + 0.5f), row = uint32((at.y + 3360.0f) / 5.0f + 0.5f);
            return column < Wide && row < High && !field.empty() ? field[row * Wide + column] : -1.0f;
        }

        // Yards of a straight line inside his clouds, each cloud by itself.
        float Inside(Spot const& a, Spot const& b) const
        {
            uint32 const parts = std::max<uint32>(uint32(Yards(a, b)), 1);
            uint32 hits = 0;
            for (uint32 part = 0; part <= parts; ++part)
            {
                float const share = float(part) / float(parts);
                Spot const at{ a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share };
                hits += uint32(std::count_if(all.begin(), all.end(), [&](Cloud const& cloud) { return Yards(cloud.at, at) < cloud.reach + 1.6f; }));
            }
            return Yards(a, b) * float(hits) / float(parts + 1);
        }

        // The ways to one goal: round the clouds; and through the thinnest of them, with the yards inside.
        struct Ways { std::vector<float> round, through, inside; };

        void Through(Spot const& goal, Ways& ways) const
        {
            constexpr float InCloud = 8.0f;     // a yard inside counts as so many
            ways.through.assign(Wide * High, -1.0f);
            ways.inside.assign(Wide * High, 0.0f);
            std::vector<bool> done(Wide * High, false);
            for (uint32 i = 0; i < Wide * High; ++i)
                if (Spot const at = Node(i); InHall(at) && Yards(at, goal) < 9.0f)
                {
                    ways.inside[i] = Inside(at, goal);
                    ways.through[i] = Yards(at, goal) + InCloud * ways.inside[i];
                }
            for (;;)
            {
                uint32 next = Wide * High;
                for (uint32 i = 0; i < Wide * High; ++i)
                    if (!done[i] && ways.through[i] >= 0.0f && (next == Wide * High || ways.through[i] < ways.through[next]))
                        next = i;
                if (next == Wide * High)
                    return;
                done[next] = true;
                int32 const column = int32(next % Wide), row = int32(next / Wide);
                for (int32 dy = -1; dy <= 1; ++dy)
                    for (int32 dx = -1; dx <= 1; ++dx)
                    {
                        int32 const x = column + dx, y = row + dy;
                        if (x < 0 || y < 0 || x >= int32(Wide) || y >= int32(High))
                            continue;
                        uint32 const i = uint32(y) * Wide + uint32(x);
                        if (done[i] || !InHall(Node(i)))
                            continue;
                        float const inside = Inside(Node(next), Node(i));
                        float const sum = ways.through[next] + Yards(Node(next), Node(i)) + InCloud * inside;
                        if (ways.through[i] < 0.0f || sum < ways.through[i])
                        {
                            ways.through[i] = sum;
                            ways.inside[i] = ways.inside[next] + inside;
                        }
                    }
            }
        }

        // The next corner of the way; the goal itself with nothing between. With no way round the clouds: through them, while that is no
        // more than so many yards inside, else the clear place next to the goal, and there it waits. (Twenty-three of the raid ran to and
        // fro in a cloud before his last clouds, with an injected mage among them; and a rogue waited in a corner until the clouds had
        // grown over it, and died on forty yards through them, 2026-12-28 and 29.)
        Spot Via(Spot const& from, Spot const& goal, Ways& ways, float most) const
        {
            if (all.empty() || Yards(from, goal) < 4.0f || Straight(from, goal))
                return goal;
            if (ways.round.empty())
                ways.round = Field(goal);
            Spot chosen = from;
            float best = 1.0e6f;
            // Out of the cloud it stands in, by the way with the least of it: to where the way goes on, and to anywhere.
            Spot out = from, away = from;
            float outInside = 1.0e6f;
            bool const stands = !Clear(from, 1.6f);
            if (!stands)
            {
                for (uint32 i = 0; i < Wide * High; ++i)
                    if (ways.round[i] >= 0.0f)
                    {
                        Spot const at = Node(i);
                        float const yards = Yards(from, at) + ways.round[i];
                        if (yards < best && Yards(from, at) > 1.5f && Straight(from, at))
                        {
                            best = yards;
                            chosen = at;
                        }
                    }
                if (best < 1.0e6f)
                    return chosen;
            }
            else
            {
                float least = 1.0e6f;
                ForHall([&](Spot const& at)
                {
                    if (Yards(from, at) > 45.0f || !Clear(at, 2.5f))
                        return;
                    float const inside = Inside(from, at), cost = 3.0f * inside + 0.4f * Yards(from, at) + 0.1f * Yards(at, goal);
                    if (cost < least)
                    {
                        least = cost;
                        away = at;
                    }
                    if (cost < best && Way(ways.round, at) >= 0.0f)
                    {
                        best = cost;
                        out = at;
                        outInside = inside;
                    }
                });
            }
            if (ways.through.empty())
                Through(goal, ways);
            float within = 1.0e6f;
            best = 1.0e6f;
            for (uint32 i = 0; i < Wide * High; ++i)
                if (Spot const at = Node(i); ways.through[i] >= 0.0f && Yards(from, at) > 1.5f && Yards(from, at) < 9.0f)
                {
                    float const inside = Inside(from, at), cost = Yards(from, at) + 8.0f * inside + ways.through[i];
                    if (cost < best)
                    {
                        best = cost;
                        chosen = at;
                        within = inside + ways.inside[i];
                    }
                }
            if (stands && outInside <= within + 3.0f)
                return out;
            if (within < most)
                return chosen;
            if (stands)
                return away;
            // Closed in: it waits.
            chosen = from;
            float least = Yards(from, goal) - 4.0f;
            ForHall([&](Spot const& at)
            {
                if (float const yards = Yards(at, goal); yards < least && Clear(at, 4.0f) && Straight(from, at))
                {
                    least = yards;
                    chosen = at;
                }
            });
            return chosen;
        }
    };
}

void OrderService::GoGrobbulus(Player* member, BotRuntime& rt, float x, float y, uint32 now)
{
    BotDriver::PauseAI(member, rt.dungeon.grobbulus.since ? PauseMs : PullPauseMs);
    auto& [sentX, sentY, sentAt] = rt.dungeon.grobbulus.sent[member->GetGUID()];
    if (member->isMoving() && sentAt && getMSTimeDiff(sentAt, now) < 1500 && std::hypot(sentX - x, sentY - y) < 1.0f)
        return;
    BotDriver::SetMountAllowed(member, false);
    if (!member->IsStandState())
        member->SetStandState(UNIT_STAND_STATE_STAND);
    if (member->IsNonMeleeSpellCast(false, false, true))
        member->InterruptNonMeleeSpells(false);
    sentX = x;
    sentY = y;
    sentAt = now;
    float const z = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, FloorZ + 4.0f, true, 14.0f);
    if (z > INVALID_HEIGHT && std::fabs(member->GetPositionZ() - FloorZ) < 4.0f && !sGroundGuard.WouldCancel(member, x, y, z))
        member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
    else if (!WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : FloorZ, true))
        sRunTrace.RaidNote(member->GetGUID(), "move", "grobbulus_no_way", 0, x, y, FloorZ);
}

// The next Stitched Giant to fight before him, nullptr: the raid waits until he has gone up.
Creature* OrderService::ChooseGrobbulusGiant(BotRuntime& rt, Creature const* grobbulus, std::list<Creature*> const& room, Creature* chosen)
{
    // His round comes down into the hall for two minutes of every four: he walked into the raid's fight with the second
    // giant, and all six were on it, 2026-12-27.
    constexpr uint32 NearMs = 70 * IN_MILLISECONDS, FarMs = 100 * IN_MILLISECONDS;
    auto& fight = rt.dungeon.grobbulus;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    float const z = grobbulus->GetPositionZ();
    if (z <= UpZ)
    {
        fight.below = true;
        fight.upAt = 0;
    }
    else if (fight.below)
    {
        fight.below = false;
        fight.upAt = now;
    }
    uint32 const gone = fight.upAt ? getMSTimeDiff(fight.upAt, now) : RoundUpMs;
    uint32 const left = gone < RoundUpMs ? RoundUpMs - gone : 0;
    Spot const him{ grobbulus->GetPositionX(), grobbulus->GetPositionY() };
    auto fits = [&](Creature* giant)
    {
        if (giant->GetEntry() != GiantEntry)
            return false;
        Spot const at{ giant->GetPositionX(), giant->GetPositionY() };
        // (Those at the east wall are out of his sight wherever he is.)
        if (Yards(at, Stand) > 60.0f && FromLine(Harbour, at, Stand) > 37.0f && (z > UpZ || (Yards(at, him) > 45.0f && FromLine(Harbour, at, him) > 32.0f)))
            return true;
        return left > (Yards(at, Harbour) > 80.0f ? FarMs : NearMs);
    };
    if (chosen && fits(chosen))
        return chosen;
    Creature* best = nullptr;
    for (Creature* giant : room)
        if (fits(giant) && (!best || giant->GetExactDist2d(Harbour.x, Harbour.y) < best->GetExactDist2d(Harbour.x, Harbour.y)))
            best = giant;
    return best;
}

// Before the pull, the giants dead. True while this step leads the raid.
bool OrderService::StepGrobbulusPull(AdventureGuild& guild, Player* leader, BotRuntime& rt, std::vector<Player*> const& group, Creature* grobbulus)
{
    auto& fight = rt.dungeon.grobbulus;
    if (!grobbulus || !grobbulus->IsAlive() || grobbulus->IsInCombat() || leader->IsInCombat())
        return false;
    std::list<Creature*> giants;
    grobbulus->GetCreatureListWithEntryInGrid(giants, GiantEntry, 200.0f);
    if (std::any_of(giants.begin(), giants.end(), [](Creature* giant) { return giant->IsAlive(); }))
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    bool const stands = grobbulus->GetPositionZ() < UpZ && grobbulus->GetExactDist2d(Stand.x, Stand.y) < 6.0f && !grobbulus->isMoving();
    if (!stands)
        fight.standsAt = 0;
    else if (!fight.standsAt)
        fight.standsAt = now;
    if (!fight.gatherAt)
        fight.gatherAt = now;
    if (std::any_of(group.begin(), group.end(), [](Player* member) { return !member->IsAlive(); }))
        return false;
    std::string waits;
    uint32 const count = fight.goAt ? 0 : AskFullRest(leader, group, Harbour.x, Harbour.y, 35.0f, waits);
    if (!fight.goAt)
    {
        constexpr uint32 StandLeftMs = 35 * IN_MILLISECONDS;    // of his minute there, enough of it is left
        rt.why = count ? Acore::StringFormat("In Naxxramas: the raid rests before Grobbulus ({} not ready: {})", count, waits) :
            "In Naxxramas: the raid waits until Grobbulus stands in the hall";
        if ((count && getMSTimeDiff(fight.gatherAt, now) < RestMs) || !stands || getMSTimeDiff(fight.standsAt, now) > StandLeftMs)
            return true;
        fight.goAt = now;
        LOG_INFO(ActivityLog, "activity: {} goes to bring Grobbulus from the middle of the hall to its wall", leader->GetName());
    }
    // (He went on before the tank had him: again when he stands there the next time.)
    if (!stands)
    {
        fight.goAt = 0;
        return true;
    }
    uint32 place = 0;
    for (Player* member : group)
    {
        ++place;
        if (!sGuildBotHolder.IsAIPlayed(member->GetGUID()))
            continue;
        if (member == leader)
        {
            GoGrobbulus(member, rt, Stand.x, Stand.y, now);
            continue;
        }
        GuildBot const* bot = guild.FindMember(member->GetGUID());
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
        Spot const middle = role == DungeonRole::Tank ? Spot{ 3282.0f, -3280.0f } : Spot{ 3287.0f, -3294.0f };
        float const angle = float(place) * 2.4f, yards = std::min(1.0f + 0.15f * float(place), 5.0f);
        float const x = middle.x + yards * std::cos(angle), y = middle.y + yards * std::sin(angle);
        if (member->GetExactDist2d(x, y) > 3.0f)
            GoGrobbulus(member, rt, x, y, now);
        else
            BotDriver::PauseAI(member, PullPauseMs);
    }
    rt.why = "In Naxxramas: the tank brings Grobbulus to the wall of his hall";
    return true;
}

void OrderService::StepRaidGrobbulus(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.grobbulus;
    Creature* grobbulus = nullptr;
    if (run.phase == 2 && lead->GetMapId() == NaxxMap && lead->GetExactDist2d(Stand.x, Stand.y) < 160.0f)
        if (Creature* found = lead->FindNearestCreature(GrobbulusEntry, 160.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            grobbulus = found;
    if (!grobbulus && !fight.since)
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    struct Member { Player* player; DungeonRole role; bool melee; bool injected; };
    std::vector<Player*> all;
    std::vector<Member> living;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
        if (!member->IsAlive() || member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        living.push_back({ member, role, role != DungeonRole::Healer && BotDriver::FightsInMelee(member), member->HasAura(Injection) });
    }
    // He is dead, his clouds still grow for a minute and a quarter: the raid stands together where none of them reaches, and heals.
    // (Two more died among them while everybody rested where it stood, 2026-12-27.)
    if (!grobbulus && lead->GetMapId() == NaxxMap && !living.empty())
    {
        if (!fight.deadAt)
        {
            fight.deadAt = now;
            fight.placeX = 0.0f;
        }
        if (Clouds const clouds(lead); !clouds.all.empty() && getMSTimeDiff(fight.deadAt, now) < 80 * IN_MILLISECONDS)
        {
            run.raidHoldUntil = now + 800;
            run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
            if (!fight.placeX || !clouds.Clear({ fight.placeX, fight.placeY }, 7.0f))
            {
                float best = 1.0e6f;
                ForHall([&](Spot const& at)
                {
                    float yards = 0.0f;
                    for (Member const& one : living)
                        yards += one.player->GetExactDist2d(at.x, at.y) / float(living.size());
                    yards -= 1.5f * std::min(clouds.Nearest(at), 26.0f);
                    if (yards < best && clouds.Clear(at, 7.0f))
                    {
                        best = yards;
                        fight.placeX = at.x;
                        fight.placeY = at.y;
                    }
                });
            }
            if (fight.placeX)
            {
                Clouds::Ways field;
                for (Member const& one : living)
                {
                    float const off = one.player->GetExactDist2d(fight.placeX, fight.placeY);
                    if (off > 6.0f)
                    {
                        Spot const via = clouds.Via({ one.player->GetPositionX(), one.player->GetPositionY() }, { fight.placeX, fight.placeY }, field,
                            float(one.player->GetHealth()) * 0.5f * 7.0f / 1150.0f);
                        GoGrobbulus(one.player, rt, via.x, via.y, now);
                    }
                    else if (one.role != DungeonRole::Healer)
                        BotDriver::PauseAI(one.player, PauseMs);
                    else if (off < 3.0f && one.player->isMoving())
                        one.player->StopMoving();
                }
                return;
            }
        }
    }
    if (!grobbulus)
    {
        LOG_INFO(ActivityLog, "activity: the fight with Grobbulus took {} s, {} clouds", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.steps);
        for (Player* member : all)
        {
            BotDriver::SetCombatStrategy(member, "naxx", true);
            BotDriver::SetMountAllowed(member, true);
        }
        fight = {};
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    Unit* const victim = grobbulus->GetVictim();
    Player* holder = nullptr;
    std::vector<Player*> others;
    for (Member const& one : living)
        if (one.role == DungeonRole::Tank)
        {
            if (one.player == victim)
                holder = one.player;
            else
                others.push_back(one.player);
        }
    if (!holder && !others.empty())
    {
        std::sort(others.begin(), others.end(), [&](Player* a, Player* b) { return grobbulus->GetExactDist2d(a) < grobbulus->GetExactDist2d(b); });
        holder = others.front();
        others.erase(others.begin());
        BotDriver::Attack(holder, grobbulus, false);
        // (Whoever can: he stood with his back to the raid's tanks for eight seconds and sprayed fourteen, 2026-12-28.)
        if (!BotDriver::CastFirst(holder, grobbulus, { "taunt", "hand of reckoning", "growl", "dark command" }))
            for (Player* other : others)
                if (BotDriver::CastFirst(other, grobbulus, { "taunt", "hand of reckoning", "growl", "dark command" }))
                    break;
    }
    if (!holder)
        return;
    if (!fight.since)
    {
        fight.since = now;
        // (The place of the way nearest to the tank.)
        float least = 1000.0f;
        for (float at = 0.0f; at < RingLength(); at += 4.0f)
        {
            Spot const spot = RingAt(at);
            if (float const off = holder->GetExactDist2d(spot.x, spot.y); off < least)
            {
                least = off;
                fight.at = at;
            }
        }
        if (Yards(RingAt(fight.at), RingAt(StartAt)) < 60.0f)
            fight.at = StartAt;
        LOG_INFO(ActivityLog, "activity: the raid fights Grobbulus: {} leads him along the walls of the hall, a step on with every cloud", holder->GetName());
    }
    if (!fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 5 * IN_MILLISECONDS)
    {
        fight.strategyAt = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
    }

    Clouds const map(grobbulus);
    auto const& clouds = map.all;
    std::list<Creature*> found;
    std::vector<Creature*> slimes;
    grobbulus->GetCreatureListWithEntryInGrid(found, SlimeEntry, 100.0f);
    for (Creature* slime : found)
        if (slime->IsAlive())
            slimes.push_back(slime);
    std::sort(slimes.begin(), slimes.end(), [](Creature* a, Creature* b)
        { return a->GetHealth() != b->GetHealth() ? a->GetHealth() < b->GetHealth() : a->GetGUID() < b->GetGUID(); });
    for (Creature* slime : found)
        if (uint32 const born = slime->GetGUID().GetCounter(); born > fight.slimeNewest)
        {
            fight.slimeNewest = born;
            fight.sprayAt = now;
        }
    // How long until his next Slime Spray: ten seconds after the pull, then every twenty.
    int32 const sprayIn = int32(fight.sprayAt ? 20 * IN_MILLISECONDS : 11 * IN_MILLISECONDS) - int32(getMSTimeDiff(fight.sprayAt ? fight.sprayAt : fight.since, now));
    auto clear = [&](Spot const& at, float margin) { return map.Clear(at, margin); };
    // False: closed in, it stays where it is.
    // (A second inside costs some 1100 health: a way through them for no more than half of what it has.)
    auto dares = [](Player const* member) { return float(member->GetHealth()) * 0.5f * 7.0f / 1150.0f; };
    auto go = [&](Player* member, Spot const& to, Clouds::Ways& field)
    {
        Spot const from{ member->GetPositionX(), member->GetPositionY() };
        Spot const via = map.Via(from, to, field, dares(member));
        if (Yards(from, via) < 1.0f && Yards(from, to) > 4.0f)
        {
            BotDriver::PauseAI(member, PauseMs);
            return false;
        }
        GoGrobbulus(member, rt, via.x, via.y, now);
        return true;
    };
    Clouds::Ways toTank, toPlace, toMelee, toAside;

    // The tank's place: on along the way until no cloud is near.
    auto open = [&](float at)
    {
        Spot const spot = RingAt(at);
        return std::none_of(clouds.begin(), clouds.end(), [&](Clouds::Cloud const& cloud) { return Yards(cloud.at, spot) < std::max(CloudYards, cloud.reach + 7.0f); });
    };
    // (After a whole round the next such place was a hundred yards on, behind a wall of clouds: nobody but the swords came along,
    // 2026-12-28. Then rather one with less room, a short step on.)
    auto narrow = [&](float at)
    {
        Spot const spot = RingAt(at);
        return std::none_of(clouds.begin(), clouds.end(), [&](Clouds::Cloud const& cloud) { return Yards(cloud.at, spot) < std::max(CloudYards - 4.0f, cloud.reach + 9.0f); });
    };
    // The place of healers and casters: beside him, not before him, in no cloud. (Tight: any place his tank can be healed from.)
    auto besideOf = [&](Spot const& at, Spot const& tank, Spot const& boss, float margin, bool tight = false)
    {
        float const off = Yards(at, boss), apart = std::max(Yards(tank, boss), 0.1f);
        if (off < (tight ? 12.0f : 15.0f) || off > (tight ? 34.0f : 27.0f) || Yards(at, tank) > (tight ? 35.0f : 30.0f) || !clear(at, margin))
            return false;
        return ((at.x - boss.x) * (tank.x - boss.x) + (at.y - boss.y) * (tank.y - boss.y)) / off / apart < (tight ? 0.4f : 0.2f);
    };
    Spot crowd{ 0.0f, 0.0f };
    uint32 afar = 0;
    for (Member const& one : living)
        if (!one.injected && !one.melee && one.role != DungeonRole::Tank)
        {
            crowd.x += one.player->GetPositionX();
            crowd.y += one.player->GetPositionY();
            ++afar;
        }
    crowd = afar ? Spot{ crowd.x / float(afar), crowd.y / float(afar) } : Spot{ fight.placeX, fight.placeY };
    // Where somebody is about to burst.
    auto bursting = [&](Spot const& at, float yards)
    {
        return std::any_of(living.begin(), living.end(), [&](Member const& one)
        {
            auto const spot = fight.burst.find(one.player->GetGUID());
            return one.injected && one.player != holder && spot != fight.burst.end() && Yards(at, { spot->second.first, spot->second.second }) < yards;
        });
    };
    if (!open(fight.at))
    {
        // (Only where healers and casters can follow him: they stood behind their clouds, fifty yards off, while his tank died, 2026-12-28.)
        std::vector<float> const reach = map.Field(crowd);
        bool const free = afar && std::any_of(reach.begin(), reach.end(), [](float yards) { return yards >= 0.0f; });
        auto followed = [&](float at)
        {
            if (!free)
                return true;
            Spot const tank = RingAt(at), boss = RingAt(at - 6.0f);
            for (uint32 i = 0; i < reach.size(); ++i)
                if (reach[i] >= 0.0f && reach[i] < 65.0f && besideOf(Clouds::Node(i), tank, boss, 9.0f))
                    return true;
            return false;
        };
        // (A choice, not a condition: he stood half a minute in two of his own clouds because they could not follow anywhere, 2026-12-28.)
        constexpr float LongStep = 48.0f;
        float step = 0.0f, least = 1.0e6f;
        for (float on = 4.0f; on < 200.0f && on < least; on += 4.0f)
        {
            bool const wide = open(fight.at + on);
            if (!wide && !narrow(fight.at + on))
                continue;
            if (float const cost = on + (wide ? 0.0f : 20.0f) + (followed(fight.at + on) ? 0.0f : 40.0f) +
                (bursting(RingAt(fight.at + on), BurstYards + 2.0f) ? 20.0f : 0.0f); cost < least)
            {
                least = cost;
                step = on;
            }
        }
        // (Such a place is not open either: he stays there while it is not too narrow.)
        if (step > LongStep && narrow(fight.at))
            step = 0.0f;
        // (He sprays all before him within 45 yd, and leaves a slime for each: no step that he would spray on. Four that ran along with him
        // were hit, and their four slimes killed a warrior among the raid, 2026-12-28.)
        if (step && sprayIn > 0 && sprayIn < int32((step / 7.0f + 1.0f) * float(IN_MILLISECONDS)))
            step = 0.0f;
        // (Nor past somebody who is about to burst, while the tank still has room: thirty-six ran past an injected warrior, 2026-12-29.)
        auto passes = [&](Spot const& from, Spot const& to)
        {
            return std::any_of(living.begin(), living.end(), [&](Member const& one)
            {
                auto const spot = fight.burst.find(one.player->GetGUID());
                return one.injected && one.player != holder && spot != fight.burst.end() &&
                    FromLine(from, to, { spot->second.first, spot->second.second }) < BurstYards + 2.0f;
            });
        };
        if (step && clear(RingAt(fight.at), 2.0f) && (passes({ grobbulus->GetPositionX(), grobbulus->GetPositionY() }, RingAt(fight.at + step)) ||
            passes(crowd, Inner(fight.at + step))))
            step = 0.0f;
        if (step)
        {
            fight.at += step;
            ++fight.steps;
            sRunTrace.RaidEvent("grobbulus_step", holder, grobbulus, 0, uint32(fight.at), uint32(clouds.size()));
        }
    }
    Spot const tankAt = RingAt(fight.at), bossAt = RingAt(fight.at - 6.0f);
    float const length = std::max(Yards(tankAt, bossAt), 0.1f);
    Spot const ahead{ (tankAt.x - bossAt.x) / length, (tankAt.y - bossAt.y) / length };
    if (holder->GetExactDist2d(tankAt.x, tankAt.y) > 3.0f && !holder->HasUnitState(UNIT_STATE_CONTROLLED))
        go(holder, tankAt, toTank);
    bool const comes = grobbulus->GetExactDist2d(bossAt.x, bossAt.y) > 7.0f;

    Spot place{ fight.placeX, fight.placeY };
    // (Not between his way and the wall: thirteen stood in such a corner until the clouds had closed it, 2026-12-28.)
    auto innerSide = [](Spot const& at) { return at.x > 3213.0f && at.x < 3315.0f && at.y < -3286.0f && at.y > -3327.0f; };
    // (With clouds on both sides of his new place no spot had eleven yards of room: healers and casters stayed at the old one, 47 yards from
    // his tank, for twenty seconds, until it was down to 22 %, 2026-12-30. Then rather a spot with less room.)
    struct Room { float keep, take; bool tight; };
    constexpr std::array<Room, 3> Rooms = { { { 6.0f, 11.0f, false }, { 3.5f, 7.0f, false }, { 2.0f, 4.0f, true } } };
    for (Room const& room : Rooms)
    {
        if (fight.placeX && besideOf(place, tankAt, bossAt, room.keep, room.tight))
            break;
        Spot const next = Inner(fight.at + 24.0f);
        float best = 1.0e6f;
        Spot chosen = place;
        std::vector<float> ways;
        if (fight.placeX)
            ways = map.Field(place);
        bool const known = std::any_of(ways.begin(), ways.end(), [](float yards) { return yards >= 0.0f; });
        ForHall([&](Spot const& at)
        {
            if (!besideOf(at, tankAt, bossAt, room.take, room.tight))
                return;
            float const way = known ? Clouds::Way(ways, at) : -1.0f;
            float const score = (fight.placeX ? 0.7f * std::max(Yards(at, place), way) : 0.0f) + 0.5f * Yards(at, next) + std::fabs(Yards(at, bossAt) - 20.0f) +
                (known && way < 0.0f ? 60.0f : 0.0f) + (innerSide(at) ? 0.0f : 50.0f) +
                (bursting(at, BurstYards + 4.0f) ? 60.0f : 0.0f);
            if (score < best)
            {
                best = score;
                chosen = at;
            }
        });
        if (best < 1.0e6f)
        {
            place = chosen;
            fight.placeX = place.x;
            fight.placeY = place.y;
            sRunTrace.RaidNote(holder->GetGUID(), "move", room.tight ? "grobbulus_tight_place" : "grobbulus_place", 0, place.x, place.y, FloorZ);
            break;
        }
    }
    if (!fight.placeX)
        place = bossAt;
    if (holder->HealthBelowPct(45))
        BotDriver::CastFirst(holder, holder, { "shield wall", "last stand", "icebound fortitude", "divine protection", "barkskin" });

    // The injected: each to a place of its own, far enough from everybody.
    for (auto it = fight.burst.begin(); it != fight.burst.end();)
    {
        bool const still = std::any_of(living.begin(), living.end(), [&](Member const& one) { return one.injected && one.player->GetGUID() == it->first; });
        it = still ? std::next(it) : fight.burst.erase(it);
    }
    // (Not beside the way the raid is about to take either: a priest burst on it while fifteen ran past, 2026-12-28.)
    Spot const bossNow{ grobbulus->GetPositionX(), grobbulus->GetPositionY() };
    auto beforeRaid = [&](Spot const& at) { return FromLine(crowd, place, at) < BurstYards + 2.0f || FromLine(bossNow, bossAt, at) < BurstYards + 3.0f; };
    // (Less room is enough for a place somebody is on the way to: one that changed it twenty times burst among fifteen, 2026-12-28.)
    auto alone = [&](Spot const& at, ObjectGuid self, bool chosen)
    {
        float const more = chosen ? 1.0f : 5.0f;
        return Yards(at, place) > BurstYards + more && Yards(at, tankAt) > BurstYards && Yards(at, bossAt) > BurstYards + more && clear(at, chosen ? 1.6f : 4.5f) &&
            std::none_of(fight.burst.begin(), fight.burst.end(), [&](auto const& other)
                { return other.first != self && Yards(at, { other.second.first, other.second.second }) < BurstYards - (chosen ? 4.0f : 0.0f); });
    };
    bool const early = getMSTimeDiff(fight.since, now) < LeadMs;
    // While he walks to his next place the swords run at his side, towards the middle of the hall, never before him.
    Spot const to0{ holder->GetPositionX() - bossNow.x, holder->GetPositionY() - bossNow.y };
    float const lead0 = std::hypot(to0.x, to0.y);
    Spot const heads = lead0 > 1.0f ? Spot{ to0.x / lead0, to0.y / lead0 } : ahead;
    float const inner = (3265.0f - bossNow.x) * -heads.y + (-3315.0f - bossNow.y) * heads.x >= 0.0f ? 1.0f : -1.0f;
    auto beside0 = [&](float side, float back)
    {
        for (float turn : { inner, -inner })
            if (Spot const at{ bossNow.x - heads.y * side * turn - heads.x * back, bossNow.y + heads.x * side * turn - heads.y * back }; InHall(at) && clear(at, 1.6f))
                return at;
        return Spot{ bossNow.x - heads.x * (side + back), bossNow.y - heads.y * (side + back) };
    };
    // Many slimes at once are held where their clouds reach nobody else.
    Spot aside{ 0.0f, 0.0f };
    if (slimes.size() >= 3)
    {
        float best = 1.0e6f;
        Spot const by{ slimes.front()->GetPositionX(), slimes.front()->GetPositionY() };
        ForHall([&](Spot const& at)
        {
            if (Yards(at, place) < 21.0f || Yards(at, bossAt) < 21.0f || Yards(at, bossNow) < 21.0f || !clear(at, 4.0f))
                return;
            if (float const score = Yards(at, by) + std::max(Yards(at, place) - 32.0f, 0.0f) * 2.0f; score < best)
            {
                best = score;
                aside = at;
            }
        });
    }

    uint32 count = 0;
    for (Member const& one : living)
    {
        Player* const member = one.player;
        ++count;
        // Abolish Disease goes on curing for twenty seconds: it is cancelled as soon as it has done its work. (It took the next injection
        // off a druid a quarter of a second after it came, in the middle of the raid, and the burst hit forty-four, 2026-12-29.)
        if (member->HasAura(AbolishDisease))
            member->RemoveAurasDueToSpell(AbolishDisease);
        if (member == holder || member->IsCharmed() || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling())
            continue;
        if (one.injected && member != victim)
        {
            auto const has = fight.burst.find(member->GetGUID());
            Aura const* const injection = member->GetAura(Injection);
            float const reaches = injection ? std::max(float(injection->GetDuration()) / float(IN_MILLISECONDS) * 6.3f, 6.0f) : 60.0f;
            // (Two stood still, their way cut off by a cloud that had grown, and burst among twenty-five, 2026-12-28.)
            bool cut = false;
            if (has != fight.burst.end() && member->GetExactDist2d(has->second.first, has->second.second) > 6.0f)
            {
                std::vector<float> const back = map.Field({ has->second.first, has->second.second });
                cut = true;
                for (uint32 i = 0; i < back.size() && cut; ++i)
                    if (Spot const at = Clouds::Node(i); back[i] >= 0.0f && member->GetExactDist2d(at.x, at.y) < 8.0f)
                        cut = false;
            }
            if (has == fight.burst.end() || cut || !alone({ has->second.first, has->second.second }, member->GetGUID(), true))
            {
                Spot const from{ member->GetPositionX(), member->GetPositionY() };
                float best = 1.0e6f;
                Spot chosen = from;
                std::vector<float> const ways = map.Field(from);
                bool const known = std::any_of(ways.begin(), ways.end(), [](float yards) { return yards >= 0.0f; });
                ForHall([&](Spot const& at)
                {
                    if (!alone(at, member->GetGUID(), false))
                        return;
                    float const way = known ? Clouds::Way(ways, at) : Yards(at, from);
                    if (way < 0.0f || way > reaches)
                        return;
                    // (Beside another cloud, so that the two take less of the hall together.)
                    float score = std::max(way, Yards(at, from)) + (beforeRaid(at) ? 60.0f : 0.0f) + std::max(Yards(at, place) - 38.0f, 0.0f) * 2.0f +
                        std::max(31.0f - Yards(at, place), 0.0f) * 6.0f + 0.6f * std::clamp(map.Nearest(at) - 5.0f, 0.0f, 40.0f);
                    // (Behind him or at the other wall, not where he and the raid come to within the cloud's minute and a quarter.)
                    score += 25.0f * float(InTheWay(at, fight.at));
                    if (score < best)
                    {
                        best = score;
                        chosen = at;
                    }
                });
                // No such place in its time: the one farthest from everybody.
                if (best == 1.0e6f)
                    ForHall([&](Spot const& at)
                    {
                        float const way = known ? Clouds::Way(ways, at) : Yards(at, from);
                        if (way < 0.0f || way > reaches || !clear(at, 2.5f))
                            return;
                        float apart = std::min(Yards(at, place), 24.0f);
                        uint32 hit = 0;
                        for (Member const& other : living)
                            if (float const yards = other.player->GetExactDist2d(at.x, at.y); other.player != member && yards < BurstYards)
                            {
                                apart = std::min(apart, yards);
                                ++hit;
                            }
                        float const score = 6.0f * float(hit) - apart + 0.2f * way -
                            (has != fight.burst.end() && Yards(at, { has->second.first, has->second.second }) < 1.0f ? 8.0f : 0.0f);
                        if (score < best)
                        {
                            best = score;
                            chosen = at;
                        }
                    });
                if (best < 1.0e6f)
                    fight.burst[member->GetGUID()] = { chosen.x, chosen.y };
                sRunTrace.RaidNote(member->GetGUID(), "move", best < 1.0e6f ? "grobbulus_burst" : "grobbulus_no_burst", Injection, chosen.x, chosen.y, FloorZ);
            }
            if (auto const to = fight.burst.find(member->GetGUID()); to != fight.burst.end())
            {
                member->AttackStop();
                if (member->GetExactDist2d(to->second.first, to->second.second) > 1.5f)
                {
                    Clouds::Ways field;
                    go(member, { to->second.first, to->second.second }, field);
                }
                else
                    BotDriver::PauseAI(member, PauseMs);
                continue;
            }
        }
        float const angle = float(count) * 2.4f;
        if (one.role == DungeonRole::Tank)
        {
            // A slime of its own, else behind him.
            Creature* own = nullptr;
            for (Creature* slime : slimes)
                if (slime->GetVictim() == member)
                    own = slime;
            for (Creature* slime : slimes)
            {
                Unit* const has = slime->GetVictim();
                bool const held = has && std::find(others.begin(), others.end(), has) != others.end();
                if (held || slime->GetExactDist2d(member) > 40.0f)
                    continue;
                if (BotDriver::CastFirst(member, slime, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }) || !own)
                    own = slime;
                break;
            }
            bool const drags = own && own->GetVictim() == member && aside.x;
            Spot const to = drags ? aside : comes ? beside0(6.0f, 5.0f) : Spot{ bossAt.x - 7.0f * ahead.x, bossAt.y - 7.0f * ahead.y };
            bool const off = std::hypot(member->GetPositionX() - to.x, member->GetPositionY() - to.y) > (own && !drags ? 12.0f : 4.0f);
            if (own && BotDriver::IntendedTarget(member) != own)
                BotDriver::Attack(member, own, false);
            if (off && (!own || own->GetVictim() == member))
                go(member, to, drags ? toAside : toMelee);
            else if (!own)
            {
                member->AttackStop();
                BotDriver::PauseAI(member, PauseMs);
            }
            continue;
        }
        if (one.melee)
        {
            Spot const spot = comes ? beside0(5.0f, 2.5f) : Spot{ bossAt.x - 4.5f * ahead.x, bossAt.y - 4.5f * ahead.y };
            Spot const to{ spot.x + 1.5f * std::cos(angle), spot.y + 1.5f * std::sin(angle) };
            float const dx = member->GetPositionX() - bossAt.x, dy = member->GetPositionY() - bossAt.y, off = std::max(std::hypot(dx, dy), 0.1f);
            bool const before = (dx * ahead.x + dy * ahead.y) / off > 0.35f;
            // (His Slime Spray hits whoever stands inside him, behind his back too, and each hit is one slime more.)
            bool const inside = off < 2.6f && std::hypot(member->GetPositionX() - grobbulus->GetPositionX(), member->GetPositionY() - grobbulus->GetPositionY()) < 2.6f;
            float const most = inside ? 1.0f : 3.0f;
            // (In the two seconds before his spray nobody runs in past him: three that did were hit, 2026-12-28.)
            if (!early && !comes && sprayIn > -300 && sprayIn < 2200 && !inside && !before && grobbulus->GetExactDist2d(member) > 6.0f &&
                clear({ member->GetPositionX(), member->GetPositionY() }, 1.5f))
            {
                member->AttackStop();
                BotDriver::PauseAI(member, PauseMs);
                if (member->isMoving())
                    member->StopMoving();
                continue;
            }
            if (early || ((comes || before || inside || !clear({ member->GetPositionX(), member->GetPositionY() }, 1.5f)) &&
                member->GetExactDist2d(to.x, to.y) > most))
            {
                if (early)
                    member->AttackStop();
                if (member->GetExactDist2d(to.x, to.y) > 9.0f && !early)
                    go(member, spot, toMelee);
                else if (member->GetExactDist2d(to.x, to.y) > most && !early)
                    GoGrobbulus(member, rt, to.x, to.y, now);
                else
                    BotDriver::PauseAI(member, PauseMs);
                continue;
            }
        }
        else
        {
            float const yards = std::min(1.0f + 0.12f * float(count), 4.5f);
            float x = place.x + yards * std::cos(angle), y = place.y + yards * std::sin(angle);
            if (!InHall({ x, y }))
            {
                x = place.x;
                y = place.y;
            }
            if (member->GetExactDist2d(x, y) > (member->IsNonMeleeSpellCast(false, false, true) && Yards({ member->GetPositionX(), member->GetPositionY() }, place) < 9.0f ? 8.0f : 3.0f))
            {
                // (Who is closed in heals and casts from there.)
                Spot const from{ member->GetPositionX(), member->GetPositionY() };
                if (member->GetExactDist2d(x, y) <= 9.0f)
                {
                    GoGrobbulus(member, rt, x, y, now);
                    continue;
                }
                if (Spot const via = map.Via(from, place, toPlace, dares(member)); Yards(from, via) >= 1.0f)
                {
                    GoGrobbulus(member, rt, via.x, via.y, now);
                    continue;
                }
            }
        }
        if (one.role != DungeonRole::None)
            continue;
        if (early)
        {
            member->AttackStop();
            BotDriver::PauseAI(member, PauseMs);
            continue;
        }
        // The slimes first, by those who need not run to them.
        Creature* target = grobbulus;
        if (!slimes.empty() && (!one.melee || slimes.size() >= 2) && member->GetExactDist2d(slimes.front()) < (one.melee ? 12.0f : 34.0f))
            target = slimes.front();
        if (BotDriver::IntendedTarget(member) != target)
            BotDriver::Attack(member, target, false);
    }
}
