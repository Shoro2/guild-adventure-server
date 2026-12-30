/*
 * Thaddius (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What the fight does (boss_thaddius.cpp): Stalagg and Feugen stand on two platforms 81 yards apart, slime between them. They
 * must fall within five seconds of each other, else the first gets up again. Every twenty seconds each pulls the other's tank
 * over to himself. When both are down there are twelve seconds to leap from the platforms down to Thaddius' own. Every thirty
 * seconds he gives everybody a charge, positive or negative: whoever stands within 13 yards of the other kind hurts it every
 * five seconds, whoever stands with its own kind hits the harder for each of them.
 *
 * What the raid does here: it rests before the slime, goes up in two halves, begins on both at once, holds back where one of
 * the two falls too fast, leaps down from the edges, and stands on either side of Thaddius by its charge, the tank too.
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
#include <tuple>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533;
    constexpr uint32 ThaddiusEntry = 15928, StalaggEntry = 15929, FeugenEntry = 15930;
    constexpr uint32 PositiveCharge = 28059, NegativeCharge = 28084;
    constexpr uint32 PauseMs = 450;

    struct Spot { float x, y, z; };
    constexpr Spot Foyer{ 3424.0f, -3005.0f, 295.7f };                              // before the slime (ApproachPlaceOf)
    // Stalagg's platform first, then Feugen's.
    constexpr std::array<Spot, 2> Head{ { { 3432.5f, -2953.5f, 311.8f }, { 3480.0f, -3012.0f, 309.0f } } };     // of the ramp
    constexpr std::array<Spot, 2> Home{ { { 3450.5f, -2931.4f, 312.3f }, { 3508.1f, -2988.7f, 312.3f } } };
    constexpr std::array<Spot, 2> Afar{ { { 3440.0f, -2941.5f, 312.3f }, { 3495.5f, -2998.5f, 312.3f } } };     // healers, casters
    constexpr std::array<Spot, 2> Edge{ { { 3463.0f, -2918.9f, 312.4f }, { 3520.6f, -2976.5f, 312.4f } } };
    constexpr std::array<Spot, 2> Below{ { { 3471.9f, -2910.2f, 303.9f }, { 3529.2f, -2966.6f, 303.9f } } };
    constexpr Spot Middle{ 3514.0f, -2927.0f, 303.1f };                             // Thaddius
    constexpr std::array<Spot, 2> Side{ { { 3507.3f, -2918.9f, 303.1f }, { 3520.7f, -2935.1f, 303.1f } } };     // negative, positive
    constexpr float PlatformZ = 308.5f, SlimeZ = 297.5f;
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 ClimbMs = 45 * IN_MILLISECONDS;
    constexpr uint32 LeadMs = 5 * IN_MILLISECONDS;          // the tanks have them alone for this long
    constexpr uint32 LeapMs = 1700;

    // The platform it stands on, -1: neither.
    int32 PlatformOf(Player const* member)
    {
        if (member->GetPositionZ() < PlatformZ)
            return -1;
        return member->GetExactDist2d(Home[0].x, Home[0].y) < member->GetExactDist2d(Home[1].x, Home[1].y) ? 0 : 1;
    }

    bool OnHisFloor(Player const* member)
    {
        return member->GetPositionZ() > 300.0f && member->GetPositionZ() < PlatformZ && member->GetExactDist2d(Middle.x, Middle.y) < 62.0f;
    }

    bool Fights(Creature const* twin)
    {
        return twin && twin->IsAlive() && !twin->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
    }
}

// Before the pull. True while this step leads the raid.
bool OrderService::StepThaddiusPull(Player* leader, BotRuntime& rt, std::vector<Player*> const& group)
{
    auto& fight = rt.dungeon.thaddius;
    if (fight.goAt)
    {
        rt.why = "In Naxxramas: the raid goes up to Stalagg and Feugen in two halves";
        return true;
    }
    Creature* thaddius = leader->FindNearestCreature(ThaddiusEntry, 200.0f, true);
    if (!thaddius || thaddius->IsInCombat() || leader->IsInCombat() ||
        std::any_of(group.begin(), group.end(), [](Player* member) { return !member->IsAlive(); }))
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.gatherAt)
        fight.gatherAt = now;
    std::string who;
    uint32 const count = AskFullRest(leader, group, Foyer.x, Foyer.y, 25.0f, who);
    if (count && getMSTimeDiff(fight.gatherAt, now) < RestMs)
    {
        rt.why = Acore::StringFormat("In Naxxramas: the raid rests before Stalagg and Feugen ({} not ready: {})", count, who);
        return true;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(leader->GetGUID());
    if (!guild)
        return false;
    // Two halves with the same of each kind.
    std::vector<std::tuple<uint8, uint8, Player*>> order;
    for (Player* member : group)
    {
        GuildBot const* bot = guild->FindMember(member->GetGUID());
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
        uint8 const kind = member == leader ? 0 : role == DungeonRole::Tank ? 1 : role == DungeonRole::Healer ? 2 : BotDriver::FightsInMelee(member) ? 3 : 4;
        order.emplace_back(kind, member->getClass(), member);
    }
    std::sort(order.begin(), order.end(), [](auto const& a, auto const& b)
    {
        return std::tie(std::get<0>(a), std::get<1>(a)) < std::tie(std::get<0>(b), std::get<1>(b));
    });
    fight.side.clear();
    uint32 place = 0;
    for (auto const& [kind, playerClass, member] : order)
        fight.side[member->GetGUID()] = uint8(place++ % 2);
    fight.goAt = now;
    LOG_INFO(ActivityLog, "activity: {}'s raid goes up to Stalagg and Feugen in Naxxramas in two halves{}", leader->GetName(),
        count ? Acore::StringFormat(" ({} not ready: {})", count, who) : "");
    return true;
}

void OrderService::StepRaidThaddius(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.thaddius;
    auto& sent = fight.sent;
    if (!fight.goAt && (run.phase != 2 || lead->GetMapId() != NaxxMap || lead->GetExactDist2d(Middle.x, Middle.y) > 150.0f))
        return;
    Creature* thaddius = lead->GetMapId() == NaxxMap ? lead->FindNearestCreature(ThaddiusEntry, 250.0f, true) : nullptr;
    if (!fight.goAt && (!thaddius || !thaddius->IsInCombat()))
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.goAt)
        fight.goAt = fight.pulledAt = now;                  // (begun by somebody who walked in)
    struct Member { Player* player; DungeonRole role; bool melee; uint8 side; };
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
        auto const side = fight.side.emplace(guid, uint8(fight.side.size() % 2)).first;
        living.push_back({ member, role, role != DungeonRole::Healer && BotDriver::FightsInMelee(member), side->second });
    }
    std::array<Creature*, 2> twins{ thaddius ? thaddius->FindNearestCreature(StalaggEntry, 250.0f, true) : nullptr,
        thaddius ? thaddius->FindNearestCreature(FeugenEntry, 250.0f, true) : nullptr };
    bool const engaged = thaddius && (thaddius->IsInCombat() || (twins[0] && twins[0]->IsInCombat()) || (twins[1] && twins[1]->IsInCombat()));
    if (engaged)
        fight.engagedAt = now;
    if (!thaddius || living.empty() || run.boss >= run.order.size() || (fight.engagedAt && getMSTimeDiff(fight.engagedAt, now) > 4000) ||
        (!fight.engagedAt && getMSTimeDiff(fight.goAt, now) > ClimbMs + 30 * IN_MILLISECONDS))
    {
        LOG_INFO(ActivityLog, "activity: the fight with Thaddius {} after {} s", thaddius ? "ends" : "is won", getMSTimeDiff(fight.goAt, now) / IN_MILLISECONDS);
        for (Player* member : all)
        {
            BotDriver::SetCombatStrategy(member, "naxx", true);
            BotDriver::SetMountAllowed(member, true);
            BotDriver::SetFocusHeal(member, {});
        }
        fight = {};
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    bool const often = getMSTimeDiff(fight.strategyAt, now) > 3000 || !fight.strategyAt;
    if (often)
    {
        fight.strategyAt = now;
        for (Member const& one : living)
        {
            BotDriver::SetCombatStrategy(one.player, "naxx", false);
            BotDriver::SetMountAllowed(one.player, false);
        }
    }
    auto fan = [](Spot spot, uint32 place, float most)
    {
        float const angle = float(place) * 2.4f, yards = std::min(0.6f + 0.18f * float(place), most);
        spot.x += yards * std::cos(angle);
        spot.y += yards * std::sin(angle);
        return spot;
    };
    auto hold = [&](Player* member)
    {
        member->AttackStop();
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        BotDriver::PauseAI(member, PauseMs);
    };

    if (thaddius->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE))
    {
        std::array<bool, 2> const up{ Fights(twins[0]), Fights(twins[1]) };
        // 1. Up the ramps.
        if (!fight.pulledAt)
        {
            uint32 place = 0, away = 0;
            for (Member const& one : living)
            {
                Spot const to = fan(Head[one.side], place++ / 2, 3.0f);
                if (one.player->GetExactDist2d(to.x, to.y) > 3.0f || PlatformOf(one.player) < 0)
                {
                    ++away;
                    GoFightSpot(one.player, sent, to.x, to.y, to.z, now);
                }
            }
            // (Never with half of the raid still below. After ClimbMs and half a minute the raid gathers and sets out anew.)
            if (away > (getMSTimeDiff(fight.goAt, now) < ClimbMs ? 2u : 4u) && !engaged)
                return;
            fight.pulledAt = now;
            LOG_INFO(ActivityLog, "activity: {}'s raid begins on Stalagg and Feugen, {} s after it set out ({} not up yet)", lead->GetName(),
                getMSTimeDiff(fight.goAt, now) / IN_MILLISECONDS, away);
        }
        // 3. Both down: down to Thaddius' own platform.
        if (engaged && !up[0] && !up[1])
        {
            if (!fight.fellAt)
            {
                fight.fellAt = now;
                LOG_INFO(ActivityLog, "activity: Stalagg and Feugen are down after {} s, the raid leaps to Thaddius", getMSTimeDiff(fight.pulledAt, now) / IN_MILLISECONDS);
            }
        }
        else
        {
            // 2. The two of them.
            std::array<float, 2> const left{ up[0] ? twins[0]->GetHealthPct() : 0.0f, up[1] ? twins[1]->GetHealthPct() : 0.0f };
            std::array<bool, 2> holds{};
            for (uint8 side = 0; side < 2; ++side)
                if (up[0] && up[1])
                    holds[side] = left[side] < 3.0f ? left[1 - side] > 3.0f : left[side] + 3.5f < left[1 - side];
            std::array<std::list<ObjectGuid>, 2> patients;
            for (Member const& one : living)
                if (int32 const on = PlatformOf(one.player); on >= 0)
                    patients[on].push_back(one.player->GetGUID());
            std::array<Player*, 2> keeper{};
            std::array<std::vector<Player*>, 2> tanks;
            for (Member const& one : living)
                if (int32 const on = PlatformOf(one.player); on >= 0 && one.role == DungeonRole::Tank)
                {
                    tanks[on].push_back(one.player);
                    if (twins[on] && twins[on]->GetVictim() == one.player)
                        keeper[on] = one.player;
                }
            // (They throw their tanks at each other and stand still for 3 s, each with the other's tank first on its list. A tank that
            // taunted in the air took its old one along: Feugen went down his ramp after it, his coil struck the raid dead, 2026-12-27.)
            bool const thrown = (up[0] && twins[0]->HasUnitState(UNIT_STATE_STUNNED)) || (up[1] && twins[1]->HasUnitState(UNIT_STATE_STUNNED));
            std::array<bool, 2> taunted{};
            uint32 place = 0;
            for (Member const& one : living)
            {
                ++place;
                Player* const member = one.player;
                if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->IsCharmed())
                    continue;
                if (thrown && one.role == DungeonRole::Tank && member->GetPositionZ() > Home[0].z + 1.5f)
                {
                    BotDriver::PauseAI(member, PauseMs);
                    continue;
                }
                int32 const on = PlatformOf(member);
                if (on < 0)
                {
                    // (In the slime or on its way up.)
                    Spot const& to = Head[one.side];
                    GoFightSpot(member, sent, to.x, to.y, to.z, now);
                    continue;
                }
                Creature* const twin = up[on] ? twins[on] : nullptr;
                if (one.role == DungeonRole::Healer)
                {
                    if (often)
                        BotDriver::SetFocusHeal(member, patients[on]);
                    Spot const to = fan(Afar[on], place / 4, 4.0f);
                    if (member->GetExactDist2d(to.x, to.y) > 4.5f)
                        GoFightSpot(member, sent, to.x, to.y, to.z, now);
                    continue;
                }
                if (one.role == DungeonRole::Tank)
                {
                    if (!twin)
                        continue;
                    if (holds[on] && left[on] < 3.0f)
                    {
                        hold(member);
                        continue;
                    }
                    if (BotDriver::IntendedTarget(member) != twin || member->GetVictim() != twin)
                        BotDriver::Attack(member, twin, false);
                    if (!thrown && !keeper[on] && !taunted[on] && twin->GetVictim())
                        taunted[on] = BotDriver::CastFirst(member, twin, { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" });
                    // (More than 28 yd from its place its coil lets go of it and strikes the raid.)
                    if (!thrown && keeper[on] == member && twin->GetExactDist2d(Home[on].x, Home[on].y) > 9.0f)
                        GoFightSpot(member, sent, Home[on].x, Home[on].y, Home[on].z, now);
                    continue;
                }
                bool const early = getMSTimeDiff(fight.pulledAt, now) < LeadMs;
                if (!one.melee)
                    if (Spot const to = fan(Afar[on], place / 4, 4.0f); member->GetExactDist2d(to.x, to.y) > 4.5f)
                    {
                        GoFightSpot(member, sent, to.x, to.y, to.z, now);
                        continue;
                    }
                if (early || holds[on] || !twin)
                {
                    hold(member);
                    continue;
                }
                if (BotDriver::IntendedTarget(member) != twin)
                    BotDriver::Attack(member, twin, false);
            }
            uint8 const held = uint8(holds[0] ? 1 : 0) | uint8(holds[1] ? 2 : 0);
            if (held != fight.held)
            {
                fight.held = held;
                sRunTrace.RaidEvent("thaddius_held", lead, twins[holds[0] ? 0 : 1], 0, held, uint32(left[0] * 10.0f));
            }
            return;
        }
    }
    else if (!fight.since)
    {
        fight.since = now;
        for (Player* member : all)
            BotDriver::SetFocusHeal(member, {});
        LOG_INFO(ActivityLog, "activity: Thaddius comes to life, {} of {} are on his platform",
            std::count_if(living.begin(), living.end(), [](Member const& one) { return OnHisFloor(one.player); }), living.size());
    }

    // 4. On his platform.
    Player* holder = thaddius->GetVictim() ? thaddius->GetVictim()->ToPlayer() : nullptr;
    if (holder && std::none_of(living.begin(), living.end(), [&](Member const& one) { return one.player == holder && one.role == DungeonRole::Tank; }))
        holder = nullptr;
    float const threat = holder ? thaddius->GetThreatMgr().GetThreat(holder) : 0.0f;
    bool taunted = holder || !fight.since;
    uint32 place = 0;
    for (Member const& one : living)
    {
        ++place;
        Player* const member = one.player;
        if (auto leap = fight.leaps.find(member->GetGUID()); leap != fight.leaps.end())
        {
            if (getMSTimeDiff(leap->second, now) < LeapMs)
                continue;
            fight.leaps.erase(leap);
        }
        if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->IsCharmed())
            continue;
        if (int32 const on = PlatformOf(member); on >= 0)
        {
            Spot const& edge = Edge[on];
            if (member->GetExactDist2d(edge.x, edge.y) > 2.5f)
            {
                GoFightSpot(member, sent, edge.x, edge.y, edge.z, now);
                continue;
            }
            Spot const to = fan(Below[on], place, 1.8f);
            float const ground = member->GetMap()->GetHeight(member->GetPhaseMask(), to.x, to.y, to.z + 3.0f, true, 6.0f);
            BotDriver::PauseAI(member, LeapMs);
            member->StopMoving();
            member->GetMotionMaster()->Clear();
            member->GetMotionMaster()->MoveJump(to.x, to.y, ground > INVALID_HEIGHT ? ground : to.z, 9.0f, 6.0f);
            sRunTrace.RaidNote(member->GetGUID(), "move", "leap", 0, to.x, to.y, to.z);
            fight.leaps[member->GetGUID()] = now;
            continue;
        }
        if (!OnHisFloor(member))
        {
            // (In the slime: up its ramp again, and down from there.)
            Spot const& to = Head[one.side];
            GoFightSpot(member, sent, to.x, to.y, to.z, now);
            continue;
        }
        // By its charge; before the first one half of the raid on either side.
        uint8 const side = member->HasAura(NegativeCharge) ? 0 : member->HasAura(PositiveCharge) ? 1 : one.side;
        Spot const to = fan(Side[side], place / 2, 2.6f);
        bool const tank = one.role == DungeonRole::Tank;
        if (member->GetExactDist2d(to.x, to.y) > 1.6f)
        {
            GoFightSpot(member, sent, to.x, to.y, to.z, now);
            if (!tank)
                continue;
        }
        if (!fight.since || one.role == DungeonRole::Healer)
            continue;
        if (tank)
        {
            if (!taunted && thaddius->GetVictim())
                taunted = BotDriver::CastFirst(member, thaddius, { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" });
        }
        else if (getMSTimeDiff(fight.since, now) < LeadMs || (threat > 0.0f && thaddius->GetThreatMgr().GetThreat(member) > threat * (one.melee ? 0.95f : 1.1f)))
        {
            hold(member);
            continue;
        }
        if (BotDriver::IntendedTarget(member) != thaddius || (one.melee && member->GetVictim() != thaddius))
            BotDriver::Attack(member, thaddius, false);
    }
}
