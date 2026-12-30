/*
 * Fights at the slime of Naxxramas in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What it is: a channel of slime, seven yards wide, runs through the halls of the Abomination wing, and some Bile Retchers
 * walk their round in it. Who stands in it loses nine tenths of every attribute (Slime 28801): a tank of 7500 health has
 * 2100, a warrior of 5000 has 1850, and the next Bile Vomit (2200) kills the warrior.
 *
 * What the raid does here: nobody follows a foe into the slime. The tank stands beside the channel, far enough for the foe
 * to come out of it with room behind it for the swords, and calls it from there (taunt, a shot, a throw). The melee
 * fighters wait next to the tank until it is out. (A Retcher had been struck in the middle of it: one dead, 2026-12-27.)
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "FightEscape.h"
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
    constexpr uint32 NaxxMap = 533;
    constexpr float DryYards = 13.0f;        // between the tank and the slime: the foe and those behind it have room
    constexpr float CallYards = 27.0f;       // a taunt reaches 30
    constexpr float HereYards = 8.0f;        // the foe has come
    constexpr uint32 ComeMs = 8 * IN_MILLISECONDS;      // so long it may take from the slime to the tank
    constexpr uint32 CallMs = 45 * IN_MILLISECONDS;     // nobody comes: the raid goes on
    constexpr uint32 PauseMs = 450;

    bool InSlime(Player const* member, WorldObject const* who)
    {
        return Escape::SlimeNear(member, who->GetPositionX(), who->GetPositionY(), who->GetPositionZ(), 0.0f);
    }
}

// Four times a second in Naxxramas.
void OrderService::StepRaidSlimeFight(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.slimeFight;
    if (!run.id || lead->GetMapId() != NaxxMap || run.embalming.since)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> members;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() && member->FindMap() == lead->FindMap() &&
            member->IsAlive() && !member->IsBeingTeleported() && !member->IsCharmed())
            members.push_back(member);
    // The foe: what fights a member, or what the leader is about to pull, and stands in the slime.
    Creature* foe = fight.foe ? ObjectAccessor::GetCreature(*lead, fight.foe) : nullptr;
    if (foe && (!foe->IsAlive() || foe->IsInEvadeMode()))
        foe = nullptr;
    if (foe && InSlime(lead, foe))
        fight.wetAt = now;
    if (foe && (getMSTimeDiff(fight.wetAt, now) > ComeMs || (fight.stand && foe->IsInCombat() && fight.wetAt != now &&
        foe->GetExactDist2d(fight.x, fight.y) < HereYards)))
        foe = nullptr;
    if (!foe)
    {
        auto wet = [&](Unit* unit) -> Creature*
        {
            Creature* const creature = unit ? unit->ToCreature() : nullptr;
            return creature && creature->IsAlive() && !creature->IsInEvadeMode() && !creature->IsPet() && !creature->IsTotem() &&
                !creature->isWorldBoss() && lead->IsValidAttackTarget(creature) && InSlime(lead, creature) ? creature : nullptr;
        };
        for (Player* member : members)
        {
            foe = wet(member->GetVictim());
            for (Unit* attacker : member->getAttackers())
                if (!foe)
                    foe = wet(attacker);
            if (foe)
                break;
        }
        if (!foe && !lead->IsInCombat() && (!fight.gaveUpAt || getMSTimeDiff(fight.gaveUpAt, now) > CallMs))
            if (Creature* const next = wet(BotDriver::IntendedTarget(lead)); next && lead->GetExactDist2d(next) < 50.0f)
                foe = next;
        uint32 const gaveUpAt = fight.gaveUpAt;
        fight = {};
        fight.gaveUpAt = gaveUpAt;
        if (!foe)
            return;
        fight.foe = foe->GetGUID();
        fight.since = fight.wetAt = now;
    }
    bool const called = foe->IsInCombat();
    if (!called && getMSTimeDiff(fight.since, now) > CallMs)
    {
        BotDriver::DropTarget(lead);
        fight = {};
        fight.gaveUpAt = now;
        return;
    }
    // The one who holds it, or the leader who calls it.
    Player* holder = lead;
    for (Player* member : members)
        if (foe->GetVictim() == member)
            holder = member;
    // The place beside the slime: on the raid's side, no idle foes near it, and within the call's reach.
    if (!fight.stand || (!called && foe->GetExactDist2d(fight.x, fight.y) > CallYards + 2.0f))
    {
        float mx = 0.0f, my = 0.0f;
        for (Player* member : members)
        {
            mx += member->GetPositionX() / float(members.size());
            my += member->GetPositionY() / float(members.size());
        }
        std::list<Creature*> idle;
        lead->GetCreatureListWithEntryInGrid(idle, std::vector<uint32>{ 16017, 16018, 16020, 16021, 16022, 16024, 16025, 16028, 16029 }, 90.0f);
        idle.remove_if([&](Creature* other) { return !other->IsAlive() || other->IsInCombat() || other == foe; });
        // (Not where Patchwerk turns round: he comes back every three minutes.)
        Creature const* const patchwerk = lead->FindNearestCreature(16028, 300.0f, true);
        bool const roundEnd = patchwerk && !patchwerk->IsInCombat();
        float const hx = holder->GetPositionX(), hy = holder->GetPositionY(), hz = holder->GetPositionZ();
        float best = 0.0f;
        for (float yards = 0.0f; yards < 37.0f; yards += 3.0f)
            for (uint8 step = 0; step < (yards > 0.0f ? 16 : 1); ++step)
            {
                float const angle = float(step) * float(M_PI) / 8.0f;
                float const px = hx + yards * std::cos(angle), py = hy + yards * std::sin(angle);
                float const pz = holder->GetMap()->GetHeight(holder->GetPhaseMask(), px, py, hz + 3.0f, true, 8.0f);
                if (pz <= INVALID_HEIGHT || std::fabs(pz - hz) > 4.0f || !holder->IsWithinLOS(px, py, pz + 2.0f) ||
                    !foe->IsWithinLOS(px, py, pz + 2.0f) || (roundEnd && std::hypot(px - 3103.0f, py + 3146.0f) < 33.0f) || (!called && foe->GetExactDist2d(px, py) > CallYards))
                    continue;
                float cost = yards + 0.6f * std::hypot(px - mx, py - my);
                for (float on = 1.0f; on < yards; on += 2.0f)
                    if (Escape::SlimeNear(holder, hx + on * std::cos(angle), hy + on * std::sin(angle), hz + (pz - hz) * on / yards, 0.0f))
                        cost += 3.0f;
                for (Creature* other : idle)
                    if (float const away = other->GetExactDist2d(px, py); away < 26.0f)
                        cost += 4.0f * (26.0f - away);
                if ((best && cost >= best) || Escape::SlimeNear(holder, px, py, pz, DryYards))
                    continue;
                best = cost;
                fight.x = px;
                fight.y = py;
                fight.z = pz;
            }
        if (!best)
        {
            // (No room beside it: the usual fight.)
            fight = {};
            fight.gaveUpAt = now;
            return;
        }
        fight.stand = true;
        LOG_INFO(ActivityLog, "activity: {} calls {} out of the slime to ({:.0f}, {:.0f}), {:.0f} yd from it", holder->GetName(),
            foe->GetName(), fight.x, fight.y, foe->GetExactDist2d(fight.x, fight.y));
    }
    run.raidHoldUntil = std::max(run.raidHoldUntil, now + 800);
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    float const fx = fight.x - foe->GetPositionX(), fy = fight.y - foe->GetPositionY(), length = std::max(1.0f, std::hypot(fx, fy));
    uint8 waiting = 0;
    for (Player* member : members)
    {
        if (!sGuildBotHolder.IsAIPlayed(member->GetGUID()) || member->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        // (StepPatchwerkRound has it.)
        if (run.patchwerk.comes && member->GetExactDist2d(3103.0f, -3146.0f) < 33.0f)
            continue;
        bool const melee = BotDriver::FightsInMelee(member);
        if (member != holder && !(melee && (!member->GetVictim() || member->GetVictim() == foe)) && !InSlime(member, member))
            continue;
        // (The others beside the tank and not behind it: the Retcher spits before it.)
        float x = fight.x, y = fight.y;
        if (member != holder)
        {
            float const aside = (waiting & 1 ? -1.0f : 1.0f) * (6.0f + 0.7f * float(waiting / 2));
            ++waiting;
            x += -fy / length * aside;
            y += fx / length * aside;
            if (Escape::SlimeNear(member, x, y, fight.z, 3.0f) || !holder->IsWithinLOS(x, y, fight.z + 2.0f))
            {
                x = fight.x;
                y = fight.y;
            }
            if (melee)
                member->AttackStop();
        }
        if (member->GetExactDist2d(x, y) > 2.5f)
        {
            GoFightSpot(member, fight.walks, x, y, fight.z, now);
            if (member != holder || called)
                continue;
        }
        BotDriver::PauseAI(member, PauseMs);
        if (member != holder && !member->IsInCombat())
            continue;
        if (member->GetExactDist2d(foe) < 30.0f && member->IsWithinLOSInMap(foe) && !InSlime(member, member) &&
            !member->IsNonMeleeSpellCast(false, false, true))
        {
            // The leader calls it once it is in reach of its place; who waits throws what it has.
            if (!member->isMoving())
                member->SetFacingToObject(foe);
            if (member == holder && !called)
            {
                if (foe->GetExactDist2d(fight.x, fight.y) <= CallYards + 2.0f)
                    BotDriver::CastFirst(member, foe, { "taunt", "growl", "hand of reckoning", "dark command", "throw", "shoot" });
            }
            else if (member == holder || foe->GetVictim() == holder)
                BotDriver::CastFirst(member, foe, { "exorcism", "icy touch", "avenger's shield", "faerie fire (feral)", "throw", "shoot" });
        }
    }
}
