/*
 * Gothik the Harvester (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * He stands on a balcony, 17 yards over the floor of his room, and sends his recruits for four and a half minutes before he
 * comes down. No walk leads up to him, and none is needed: the raid rests on the floor before the balcony, a tank challenges
 * him from below, and the recruits come to where the raid stands.
 *
 * When he comes down he goes for whoever healed the most, and every twenty seconds he changes to the other half of the room
 * and has forgotten who fought him. So two tanks keep their taunt for him, one of them waits where he arrives, and whenever
 * he goes for a member who is no tank, the nearest one that can takes him back at once: all four had used theirs on his last
 * recruits, and a healer died of his first two blows (2026-12-27).
 *
 * The raid stands on the living side only, so two minutes after the pull the gate opens, and the ten dead recruits behind it
 * all run to whoever stands nearest to him. The eight Trainees among them strike everybody within twenty yards of them every
 * two and a half seconds, all at once: four thousand, a healer's whole health. A tank stands right below him from then on,
 * and nobody else within twenty-five yards of it until most of them are dead.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "GameObject.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 GothikEntry = 16060, NaxxMap = 533;
    constexpr uint32 DownMs = 274 * IN_MILLISECONDS;                        // his recruits' waves (boss_gothik.cpp)
    constexpr uint32 SaveMs = 12 * IN_MILLISECONDS, WaitMs = 7 * IN_MILLISECONDS;
    constexpr float LandX = 2703.0f, LandY = -3409.0f;                      // where he arrives (spell_target_position 28026)
    constexpr float CampX = 2684.0f, CampY = -3398.0f, FloorZ = 267.9f;     // on the living side (ApproachPlaceOf)
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 GateMs = 120 * IN_MILLISECONDS, ReadyMs = 12 * IN_MILLISECONDS;    // the inner gate opens; before it
    constexpr float BelowX = 2642.0f, BelowY = -3387.0f;                    // right under him: nobody can be nearer to him
    // (Eight Trainees round a tank stand up to five yards nearer than it does: at 25 yd from it two casters fell to a fifth of their
    // health, 2026-12-28.)
    constexpr float ApartYards = 25.0f, StandYards = 30.0f, RingYards = 33.0f;
    constexpr uint32 DeadTrainee = 16127, DeadKnight = 16148, DeadHorse = 16149, DeadRider = 16150;
    constexpr uint32 InnerGate = 181170;
}

// Before the pull. True while this step leads the raid.
bool OrderService::StepGothikPull(Player* leader, BotRuntime& rt, std::vector<Player*> const& group)
{
    auto& fight = rt.dungeon.gothik;
    Creature* gothik = leader->FindNearestCreature(GothikEntry, 120.0f, true);
    if (!gothik || gothik->IsInCombat() || leader->IsInCombat() ||
        std::any_of(group.begin(), group.end(), [](Player* member) { return !member->IsAlive(); }))
    {
        fight = {};
        return false;
    }
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.goAt)
    {
        if (!fight.gatherAt)
            fight.gatherAt = now;
        std::string who;
        uint32 const count = AskFullRest(leader, group, CampX, CampY, 25.0f, who);
        if (count && getMSTimeDiff(fight.gatherAt, now) < RestMs)
        {
            rt.why = Acore::StringFormat("In Naxxramas: the raid rests below Gothik's balcony ({} not ready: {})", count, who);
            return true;
        }
        fight.goAt = now;
    }
    rt.why = "In Naxxramas: challenges Gothik the Harvester from below";
    if (BotDriver::CastFirst(leader, gothik, { "taunt", "heroic throw", "hand of reckoning", "growl", "dark command", "shoot" }))
        return true;
    if (leader->isMoving() && getMSTimeDiff(fight.sentAt, now) < 2500)
        return true;
    // The nearest floor within his sight and 27 yards of him.
    float bestX = 0.0f, bestY = 0.0f, bestZ = 0.0f, best = 0.0f;
    for (float yards = 14.0f; yards <= 21.0f; yards += 3.5f)
        for (uint8 step = 0; step < 24; ++step)
        {
            float const angle = float(step) * float(M_PI) / 12.0f;
            float const x = gothik->GetPositionX() + yards * std::cos(angle), y = gothik->GetPositionY() + yards * std::sin(angle);
            float const z = leader->GetMap()->GetHeight(leader->GetPhaseMask(), x, y, FloorZ + 3.0f, true, 6.0f);
            if (z <= INVALID_HEIGHT || std::fabs(z - FloorZ) > 2.0f || !gothik->IsWithinLOS(x, y, z + 2.0f))
                continue;
            float const way = leader->GetExactDist2d(x, y);
            if (!best || way < best)
                best = std::max(way, 0.1f), bestX = x, bestY = y, bestZ = z;
        }
    if (!best)
        return false;
    fight.sentAt = now;
    BotDriver::PauseAI(leader, 1500);
    WalkDungeonWay(leader, bestX, bestY, bestZ, true);
    return true;
}

// From shortly before the gate opens until he comes down.
void OrderService::StepGothikGate(Player* lead, BotRuntime& rt, Creature* gothik, uint32 passed, uint32 now)
{
    auto& run = rt.dungeon;
    auto& fight = run.harvester;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Creature*> dead;
    uint32 trainees = 0;
    for (uint32 entry : { DeadTrainee, DeadKnight, DeadHorse, DeadRider })
    {
        std::list<Creature*> found;
        gothik->GetCreatureListWithEntryInGrid(found, entry, 120.0f);
        for (Creature* c : found)
            if (c->IsAlive())
            {
                dead.push_back(c);
                trainees += entry == DeadTrainee;
            }
    }
    GameObject* const gate = gothik->FindNearestGameObject(InnerGate, 120.0f);
    bool const closed = gate && gate->GetGoState() == GO_STATE_READY;
    std::vector<Player*> tanks, others;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || member->IsBeingTeleported() ||
            member->IsCharmed())
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Tank)
            tanks.push_back(member);
        else
            others.push_back(member);
    }
    auto handled = [](Player* member)
        { return sGuildBotHolder.IsAIPlayed(member->GetGUID()) && !member->HasUnitState(UNIT_STATE_CONTROLLED); };
    auto find = [&](ObjectGuid const& guid) -> Player*
    {
        auto const at = std::find_if(tanks.begin(), tanks.end(), [&guid](Player* tank) { return tank->GetGUID() == guid; });
        return at == tanks.end() ? nullptr : *at;
    };
    if (!find(fight.catcher))
    {
        // The one with the fewest foes on it, not the leader, who takes Gothik himself.
        Player* best = nullptr;
        auto worth = [&](Player* tank)
            { return tank->GetHealthPct() - 20.0f * float(tank->getAttackers().size()) - (tank == lead ? 100.0f : 0.0f); };
        for (Player* tank : tanks)
            if (handled(tank) && (!best || worth(tank) > worth(best)))
                best = tank;
        if (!best)
            return;
        fight.catcher = best->GetGUID();
        LOG_INFO(ActivityLog, "activity: {} waits right below Gothik for the dead recruits behind the gate ({} so far, {} s after the pull)",
            best->GetName(), dead.size(), passed / IN_MILLISECONDS);
    }
    Player* const catcher = find(fight.catcher);
    // Nobody runs to a tank in need now, and no ring is drawn round it.
    bool const apart = closed || trainees >= 3;
    if (apart)
        run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    uint32 atHim = 0;
    Creature* loose = nullptr;
    for (Creature* c : dead)
    {
        atHim += c->GetExactDist2d(catcher) < 9.0f;
        if (!closed && c->GetVictim() && c->GetVictim() != catcher && !find(c->GetVictim()->GetGUID()))
            loose = c;
    }
    if (handled(catcher))
    {
        if (catcher->GetExactDist2d(BelowX, BelowY) > 3.5f)
            GoFightSpot(catcher, fight.walks, BelowX, BelowY, FloorZ, now);
        else
        {
            if (catcher->isMoving())
                catcher->StopMoving();
            // (Its own living foe stays its target until the dead ones are there.)
            if (!atHim && !catcher->IsWithinMeleeRange(catcher->GetVictim() ? catcher->GetVictim() : catcher))
                catcher->AttackStop();
            if (!atHim)
                BotDriver::PauseAI(catcher, 450);
        }
        if (catcher->GetPower(POWER_RAGE) < 300 && passed + 3 * IN_MILLISECONDS >= GateMs)
            BotDriver::CastFirst(catcher, catcher, { "bloodrage" });
        if (atHim >= 3)
        {
            if (atHim >= 5)
                BotDriver::CastFirst(catcher, catcher, { "shield wall", "icebound fortitude", "barkskin" });
            if (!fight.shoutAt || loose)
                if (BotDriver::CastFirst(catcher, catcher, { "challenging shout", "challenging roar" }) && !fight.shoutAt)
                {
                    fight.shoutAt = now;
                    LOG_INFO(ActivityLog, "activity: {} has {} of Gothik's dead recruits round it", catcher->GetName(), atHim);
                }
            if (!fight.shoutAt && atHim + 2 >= dead.size())
                fight.shoutAt = now;
            BotDriver::CastFirst(catcher, catcher, { "thunder clap", "consecration", "death and decay" });
        }
    }
    // What runs to somebody else: whichever tank can takes it.
    if (loose && (!fight.tauntAt || getMSTimeDiff(fight.tauntAt, now) > 400))
        for (Player* tank : tanks)
            if (handled(tank) && BotDriver::CastFirst(tank, loose, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }))
            {
                fight.tauntAt = now;
                break;
            }
    if (!apart)
        return;
    // The others: out of the Trainees' reach, on the side away from the gate; the melee fighters keep to the living.
    constexpr uint32 AheadMs = 1500;
    bool const wait = !fight.shoutAt || getMSTimeDiff(fight.shoutAt, now) < AheadMs;
    for (Player* tank : tanks)
        if (tank != catcher)
            others.push_back(tank);
    for (Player* member : others)
    {
        if (!handled(member))
            continue;
        if (member->GetExactDist2d(BelowX, BelowY) < StandYards)
        {
            float const angle = std::clamp(std::atan2(member->GetPositionY() - BelowY, member->GetPositionX() - BelowX), -float(M_PI) / 3.0f, -float(M_PI) / 9.0f);
            GoFightSpot(member, fight.walks, BelowX + RingYards * std::cos(angle), BelowY + RingYards * std::sin(angle), FloorZ, now);
            continue;
        }
        Unit* target = BotDriver::IntendedTarget(member);
        if (!target)
            target = member->GetVictim();
        if (!target || std::find(dead.begin(), dead.end(), target) == dead.end())
        {
            // (A living one beside the catcher is no place for a sword either.)
            if (target && BotDriver::FightsInMelee(member) && target->GetExactDist2d(BelowX, BelowY) < ApartYards)
            {
                BotDriver::DropTarget(member);
                BotDriver::PauseAI(member, 450);
            }
            continue;
        }
        if (wait || BotDriver::FightsInMelee(member))
        {
            BotDriver::DropTarget(member);
            if (std::find(tanks.begin(), tanks.end(), member) == tanks.end())
                BotDriver::PauseAI(member, 450);
        }
    }
}

// Four times a second in his fight.
void OrderService::StepRaidGothik(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.harvester;
    Creature* gothik = nullptr;
    if (run.id && lead->GetMapId() == NaxxMap && lead->IsInCombat() && lead->GetExactDist2d(CampX, CampY) < 160.0f)
        if (Creature* found = lead->FindNearestCreature(GothikEntry, 150.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            gothik = found;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!gothik)
    {
        if (fight.downAt)
            LOG_INFO(ActivityLog, "activity: Gothik's fight on the floor took {} s: {} taunts brought him back to a tank",
                getMSTimeDiff(fight.downAt, now) / IN_MILLISECONDS, fight.taunts);
        if (fight.since)
            fight = {};
        return;
    }
    if (!fight.since)
        fight.since = now;
    bool const above = gothik->HasUnitFlag(UNIT_FLAG_DISABLE_MOVE);
    uint32 const passed = getMSTimeDiff(fight.since, now);
    if (above && passed + ReadyMs >= GateMs)
        StepGothikGate(lead, rt, gothik, passed, now);
    if (above && passed + SaveMs < DownMs)
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> tanks;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        GuildBot const* bot = member ? guild->FindMember(guid) : nullptr;
        if (member && member->IsInWorld() && member->FindMap() == lead->FindMap() && member->IsAlive() && !member->IsBeingTeleported() &&
            !member->IsCharmed() && (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Tank)
            tanks.push_back(member);
    }
    if (tanks.empty())
        return;
    auto chosen = [&tanks](ObjectGuid const& guid) -> Player*
    {
        auto const at = std::find_if(tanks.begin(), tanks.end(), [&guid](Player* tank) { return tank->GetGUID() == guid; });
        return at == tanks.end() ? nullptr : *at;
    };
    auto choose = [&](ObjectGuid& slot, ObjectGuid const& other)
    {
        if (chosen(slot))
            return;
        slot.Clear();
        Player* best = nullptr;
        for (Player* tank : tanks)
            if (tank->GetGUID() != other && (!best || (tank == lead && tank->HealthAbovePct(50)) ||
                (best != lead && tank->GetHealthPct() > best->GetHealthPct())))
                best = tank;
        if (best)
            slot = best->GetGUID();
    };
    choose(fight.first, fight.second);
    choose(fight.second, fight.first);
    Player* const first = chosen(fight.first);
    if (above)
    {
        // His last recruits are the other two tanks' until then.
        fight.saving = true;
        if (first && passed + WaitMs >= DownMs && sGuildBotHolder.IsAIPlayed(first->GetGUID()) && !first->HasUnitState(UNIT_STATE_CONTROLLED) &&
            first->GetExactDist2d(LandX, LandY) > 3.0f)
            GoFightSpot(first, fight.walks, LandX, LandY, FloorZ, now);
        return;
    }
    if (!fight.downAt)
    {
        fight.downAt = now;
        LOG_INFO(ActivityLog, "activity: Gothik comes down after {} s, {} waits {:.0f} yd from him", passed / IN_MILLISECONDS,
            first ? first->GetName() : std::string("nobody"), first ? first->GetExactDist2d(gothik) : 0.0f);
    }
    Unit* const victim = gothik->GetVictim();
    if (victim && std::any_of(tanks.begin(), tanks.end(), [victim](Player* tank) { return tank == victim; }))
        return;
    if (fight.tauntAt && getMSTimeDiff(fight.tauntAt, now) < 600)
        return;
    // Whoever waits for him first, then the nearest.
    std::sort(tanks.begin(), tanks.end(), [&](Player* a, Player* b)
        { return (a == first) != (b == first) ? a == first : a->GetExactDist2d(gothik) < b->GetExactDist2d(gothik); });
    for (Player* tank : tanks)
    {
        if (!sGuildBotHolder.IsAIPlayed(tank->GetGUID()) || tank->HasUnitState(UNIT_STATE_CONTROLLED) || tank->HealthBelowPct(20) ||
            !BotDriver::CastFirst(tank, gothik, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }))
            continue;
        fight.tauntAt = now;
        ++fight.taunts;
        sRunTrace.RaidEvent("gothik_taunt", tank, gothik, 0, uint32(tank->GetExactDist2d(gothik)), 0);
        BotDriver::Attack(tank, gothik, false);
        return;
    }
    // None can from where it stands: the first one goes to him.
    if (first && sGuildBotHolder.IsAIPlayed(first->GetGUID()) && !first->HasUnitState(UNIT_STATE_CONTROLLED) && first->GetExactDist2d(gothik) > 8.0f)
        GoFightSpot(first, fight.walks, gothik->GetPositionX(), gothik->GetPositionY(), gothik->GetPositionZ(), now);
}
