/*
 * Fankriss the Unyielding (Temple of Ahn'Qiraj) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_fankriss.cpp): every 25 to 55 s he throws a random member into one of three webs of the room, and with
 * it twelve Vekniss Hatchlings come, four from each web. They have no target of their own: they run to whom they hate most,
 * which is a healer, and all twelve on one bring it down in two seconds. Every 22 to 70 s up to three Spawns of Fankriss
 * creep out of the webs, 130 yd off: they need ten seconds to the raid and strike cloth down with one blow (4522). The raid
 * burns them (OrderDungeons.cpp).
 *
 * What the raid does here:
 *   - as soon as hatchlings are there, a tank that holds neither him nor a Spawn runs to where most healers stand, so that
 *     it is there before them; a second one goes to the member that most of them run to;
 *   - they shout one after the other, clap and taunt; whom the hatchlings have is shielded and, when a tank is near, goes
 *     to it; a mage that has them on itself freezes them to the ground;
 *   - each Spawn has one tank of its own from the moment it is there. That tank keeps its taunt for it, meets it, and only
 *     when it has held it for a moment do the others strike it (FankrissFight::unheld). No tank taunts anything else in this
 *     fight: all four taunts had gone into one Spawn and two drones when the second Spawn came, 2026-12-27;
 *   - the area spells are free: the Vekniss Drones of the room come back every 25 seconds and are no reason to hold them
 *     (DungeonAoeHazardTarget in BotDriver.cpp).
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "GroundGuard.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <list>
#include <string_view>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 FankrissEntry = 15510, SpawnEntry = 15630, HatchlingEntry = 15962;
    constexpr uint32 PauseMs = 450;
    constexpr uint32 ShoutMs = 5000;             // so long the next tank keeps its shout: the last one still holds them
    constexpr float ShoutYards = 9.0f, ClapYards = 7.5f;
    constexpr uint32 HeldMs = 1500;              // so long a tank has a Spawn before the others strike it
    constexpr float MeetYards = 45.0f, TauntYards = 28.0f;

    bool TauntReady(Player* tank)
    {
        for (char const* name : { "taunt", "hand of reckoning", "growl", "dark command" })
            if (uint32 const spell = BotDriver::SpellIdByName(tank, name); spell && !tank->HasSpellCooldown(spell))
                return true;
        return false;
    }

    bool CastOne(Player* caster, Unit* target, std::initializer_list<char const*> names)
    {
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(caster, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || caster->HasSpellCooldown(spell) || (target != caster &&
                (!caster->IsWithinCombatRange(target, info->GetMaxRange(info->IsPositive())) || !caster->IsWithinLOSInMap(target))))
                continue;
            if (caster->CastSpell(target, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }
}

void OrderService::StepRaidFankriss(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.fankriss;
    if (run.phase != 2 || lead->GetMapId() != 531)
    {
        if (fight.since)
            fight = {};
        return;
    }
    Creature* boss = lead->FindNearestCreature(FankrissEntry, 150.0f, true);
    if (!boss || !boss->IsInCombat())
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the raid met {} waves of Vekniss Hatchlings and {} Spawns at Fankriss: {} shouts, {} taunts, {} shields",
                fight.waves, fight.wormsMet, fight.shouts, fight.taunts, fight.shields);
            fight = {};
        }
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.since)
        fight.since = now;
    std::vector<Player*> tanks, healers, all;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        all.push_back(member);
        if (role == DungeonRole::Tank)
            tanks.push_back(member);
        else if (role == DungeonRole::Healer)
            healers.push_back(member);
    }
    auto ready = [](Player* member)
    {
        return sGuildBotHolder.IsAIPlayed(member->GetGUID()) && !member->IsCharmed() && !member->HasUnitState(UNIT_STATE_CONTROLLED);
    };
    auto isTank = [&](Unit const* unit) { return std::find(tanks.begin(), tanks.end(), unit) != tanks.end(); };
    std::list<Creature*> spawns;
    boss->GetCreatureListWithEntryInGrid(spawns, SpawnEntry, 200.0f);
    spawns.remove_if([](Creature* spawn) { return !spawn->IsAlive(); });
    StepFankrissSpawns(lead, rt, boss, spawns, all, tanks, now);

    std::list<Creature*> found;
    boss->GetCreatureListWithEntryInGrid(found, HatchlingEntry, 150.0f);
    std::vector<Creature*> hatchlings;
    for (Creature* foe : found)
        if (foe->IsAlive())
            hatchlings.push_back(foe);
    if (hatchlings.empty())
    {
        fight.there = false;
        fight.guard.Clear();
        fight.second.Clear();
        return;
    }
    if (!fight.there)
    {
        fight.there = true;
        ++fight.waves;
    }

    std::vector<Creature*> loose;
    for (Creature* foe : hatchlings)
        if (foe->GetVictim() && !isTank(foe->GetVictim()))
            loose.push_back(foe);
    auto around = [&](Unit const* unit, float yards)
        { return std::count_if(loose.begin(), loose.end(), [&](Creature* foe) { return foe->GetDistance(unit) < yards; }); };
    auto onto = [&](Player const* member)
        { return std::count_if(loose.begin(), loose.end(), [&](Creature* foe) { return foe->GetVictim() == member; }); };

    // The tanks that have neither him nor a Spawn.
    std::vector<Player*> idle;
    for (Player* tank : tanks)
        if (ready(tank) && boss->GetVictim() != tank &&
            std::none_of(spawns.begin(), spawns.end(), [&](Creature* spawn) { return spawn->GetVictim() == tank; }) &&
            std::none_of(fight.worms.begin(), fight.worms.end(), [&](auto const& worm) { return worm.second.tank == tank->GetGUID(); }))
            idle.push_back(tank);

    auto steer = [&](Player* member, Unit const* to)
    {
        BotDriver::PauseAI(member, PauseMs);
        if (member->IsFalling())
            return;
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        uint32& sent = fight.moved[member->GetGUID()];
        if (member->isMoving() && sent && getMSTimeDiff(sent, now) < 500)
            return;
        sent = now;
        float const x = to->GetPositionX(), y = to->GetPositionY(), z = to->GetPositionZ();
        if (sGroundGuard.WouldCancel(member, x, y, z))
            WalkDungeonWay(member, x, y, z, true);
        else
            member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
    };

    // Where most healers stand, and whom most hatchlings run to.
    Player* middle = nullptr;
    std::ptrdiff_t most = 0;
    for (Player* healer : healers)
    {
        auto const beside = std::count_if(healers.begin(), healers.end(), [&](Player* other) { return other->GetExactDist2d(healer) < 15.0f; });
        if (beside > most)
        {
            most = beside;
            middle = healer;
        }
    }
    Player* prey = nullptr;
    std::ptrdiff_t chased = 1;
    for (Player* member : all)
        if (!isTank(member))
            if (auto const count = onto(member); count > chased)
            {
                chased = count;
                prey = member;
            }

    auto nearest = [&](Unit const* to, ObjectGuid const& other) -> Player*
    {
        Player* best = nullptr;
        for (Player* tank : idle)
            if (tank->GetGUID() != other && (!best || tank->GetExactDist2d(to) < best->GetExactDist2d(to)))
                best = tank;
        return best;
    };
    auto keeps = [&](ObjectGuid& post, Unit const* to, ObjectGuid const& other) -> Player*
    {
        for (Player* tank : idle)
            if (tank->GetGUID() == post && post != other)
                return tank;
        Player* tank = to ? nearest(to, other) : nullptr;
        if (tank)
            post = tank->GetGUID();
        else
            post.Clear();
        return tank;
    };
    Player* guard = keeps(fight.guard, middle, ObjectGuid::Empty);
    Player* second = keeps(fight.second, prey, fight.guard);
    for (Player* tank : { guard, second })
    {
        if (!tank)
            continue;
        if (around(tank, ShoutYards) >= 3 && (!fight.shoutAt || getMSTimeDiff(fight.shoutAt, now) > ShoutMs) &&
            CastOne(tank, tank, { "challenging shout", "challenging roar" }))
        {
            fight.shoutAt = now;
            ++fight.shouts;
            sRunTrace.RaidNote(tank->GetGUID(), "threat", "hatchling_shout", uint32(around(tank, ShoutYards)));
        }
        else
        {
            if (std::count_if(hatchlings.begin(), hatchlings.end(), [&](Creature* foe) { return foe->GetDistance(tank) < ClapYards; }) >= 2)
                CastOne(tank, tank, { "thunder clap", "demoralizing shout" });
            if (!fight.shoutAt || getMSTimeDiff(fight.shoutAt, now) > ShoutMs)
            {
                Creature* next = nullptr;
                for (Creature* foe : loose)
                    if (foe->GetDistance(tank) < 28.0f && (!next || foe->GetExactDist(tank) < next->GetExactDist(tank)))
                        next = foe;
                if (next && CastOne(tank, next, { "taunt", "hand of reckoning", "growl", "dark command" }))
                {
                    ++fight.taunts;
                    loose.erase(std::find(loose.begin(), loose.end(), next));
                }
            }
        }
        Unit const* to = tank == second && prey ? prey : middle;
        if (to && tank->GetExactDist2d(to) > (tank == guard ? 5.0f : 4.0f))
            steer(tank, to);
        else if (Creature* foe = tank->FindNearestCreature(HatchlingEntry, 12.0f, true); foe && tank->GetTarget() != foe->GetGUID())
            BotDriver::Attack(tank, foe, false);
    }

    // Whom they have.
    constexpr uint32 WeakenedSoul = 6788, Forbearance = 25771;
    for (Player* member : all)
    {
        if (isTank(member))
            continue;
        auto const count = onto(member);
        if (count < 2)
            continue;
        if (ready(member) && member->getClass() == CLASS_MAGE && around(member, 9.0f) >= 3 && CastOne(member, member, { "frost nova" }))
            continue;
        if (ready(member) && member->HealthBelowPct(60) &&
            CastOne(member, member, { "ice block", "divine shield", "evasion", "barkskin", "icebound fortitude" }))
            continue;
        uint32& at = fight.shieldAt[member->GetGUID()];
        if (at && getMSTimeDiff(at, now) < 1000)
            continue;
        bool const hand = member->HealthBelowPct(60) && !member->HasAura(Forbearance) && member->getClass() != CLASS_PALADIN;
        bool const shield = !member->HasAura(WeakenedSoul);
        bool given = false;
        for (Player* healer : healers)
        {
            bool const paladin = healer->getClass() == CLASS_PALADIN;
            if (given || !ready(healer) || !(paladin ? hand : healer->getClass() == CLASS_PRIEST && shield))
                continue;
            char const* const name = paladin ? "hand of protection" : "power word: shield";
            if (!BotDriver::CouldCast(healer, member, name))
                continue;
            if (healer->IsNonMeleeSpellCast(false, false, true))
                healer->InterruptNonMeleeSpells(false);
            given = CastOne(healer, member, { name });
        }
        if (given)
        {
            at = now;
            ++fight.shields;
        }
        // To the tank that waits for them, when it is not far.
        if (guard && ready(member) && around(member, 12.0f) >= 2 && member->GetExactDist2d(guard) > 6.0f && member->GetExactDist2d(guard) < 25.0f)
            steer(member, guard);
    }
}

// The Spawns of Fankriss: one tank for each, its taunt kept for it, and nobody else strikes it before that tank has it.
void OrderService::StepFankrissSpawns(Player* lead, BotRuntime& rt, Creature* boss, std::list<Creature*> const& spawns,
    std::vector<Player*> const& all, std::vector<Player*> const& tanks, uint32 now)
{
    auto& fight = rt.dungeon.fankriss;
    for (auto it = fight.worms.begin(); it != fight.worms.end();)
        if (std::none_of(spawns.begin(), spawns.end(), [&](Creature* spawn) { return spawn->GetGUID() == it->first; }))
            it = fight.worms.erase(it);
        else
            ++it;
    fight.unheld.clear();
    constexpr uint32 MortalWound = 25646, Forbearance = 25771, WeakenedSoul = 6788;
    auto ready = [](Player* member)
    {
        return sGuildBotHolder.IsAIPlayed(member->GetGUID()) && !member->IsCharmed() && !member->HasUnitState(UNIT_STATE_CONTROLLED);
    };
    auto isTank = [&](Unit const* unit) { return unit && std::find(tanks.begin(), tanks.end(), unit) != tanks.end(); };
    auto hasOther = [&](Player const* tank, Creature const* spawn)
    {
        return std::any_of(fight.worms.begin(), fight.worms.end(), [&](auto const& worm)
            { return worm.first != spawn->GetGUID() && worm.second.tank == tank->GetGUID(); });
    };
    for (Creature* spawn : spawns)
    {
        if (!fight.worms.count(spawn->GetGUID()))
            ++fight.wormsMet;
        auto& worm = fight.worms[spawn->GetGUID()];
        if (!worm.since)
            worm.since = now;
        Unit* victim = spawn->GetVictim();
        bool const held = isTank(victim);
        if (!held)
            worm.heldSince = 0;
        else if (!worm.heldSince)
            worm.heldSince = now;
        if (!held || getMSTimeDiff(worm.heldSince, now) < HeldMs)
            fight.unheld.insert(spawn->GetGUID());

        // Whose it is: the tank that has it, else the one chosen before, unless its taunt is gone and somebody is in danger.
        Player* owner = nullptr;
        for (Player* tank : tanks)
            if (tank->GetGUID() == worm.tank && ready(tank) && boss->GetVictim() != tank)
                owner = tank;
        if (held && victim != boss->GetVictim() && victim != owner && !hasOther(victim->ToPlayer(), spawn))
            owner = victim->ToPlayer();
        bool const danger = victim && !held && spawn->GetDistance(victim) < 14.0f;
        if (!owner || (danger && !TauntReady(owner)))
        {
            Player* best = nullptr;
            float most = 0.0f;
            for (Player* tank : tanks)
            {
                if (tank == owner || !ready(tank) || boss->GetVictim() == tank || hasOther(tank, spawn))
                    continue;
                // One with Mortal Wound cannot take Fankriss next, one without a taunt cannot take the Spawn.
                float const worth = 1.0f + tank->GetHealthPct() * 0.5f + (tank->GetAuraCount(MortalWound) > 1 ? 40.0f : 0.0f) +
                    (TauntReady(tank) ? 100.0f : 0.0f) - std::min(tank->GetExactDist2d(spawn), 60.0f) * 0.2f;
                if (worth > most)
                {
                    most = worth;
                    best = tank;
                }
            }
            if (best && (!owner || TauntReady(best)))
                owner = best;
        }
        if (owner && owner->GetGUID() != worm.tank)
        {
            worm.tank = owner->GetGUID();
            sRunTrace.RaidEvent("spawn_tank", owner, spawn, 0, uint32(owner->GetExactDist2d(spawn)), uint32(fight.worms.size()));
        }
        if (owner)
        {
            float const yards = owner->GetExactDist2d(spawn);
            if (victim != owner)
            {
                if (yards < TauntYards && CastOne(owner, spawn, { "taunt", "hand of reckoning", "growl", "dark command" }))
                    ++fight.taunts;
                else if (danger && owner->IsWithinMeleeRange(spawn))
                    CastOne(owner, spawn, { "mocking blow" });
            }
            if (victim != owner && yards < MeetYards && !owner->IsWithinMeleeRange(spawn))
            {
                BotDriver::PauseAI(owner, PauseMs);
                uint32& sent = fight.moved[owner->GetGUID()];
                if (!owner->IsFalling() && (!owner->isMoving() || !sent || getMSTimeDiff(sent, now) > 500))
                {
                    sent = now;
                    float const x = spawn->GetPositionX(), y = spawn->GetPositionY(), z = spawn->GetPositionZ();
                    if (sGroundGuard.WouldCancel(owner, x, y, z))
                        WalkDungeonWay(owner, x, y, z, true);
                    else
                        owner->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
                }
            }
            else if (owner->GetVictim() != spawn && owner->IsWithinMeleeRange(spawn))
                BotDriver::Attack(owner, spawn, false);
        }

        // Half a minute after it came it goes berserk and strikes a tank for 6400, twice in three seconds (a tank was left with
        // 900 health, 2026-12-28). Its tank raises what it has right before that, and a paladin and a priest help one that has nothing.
        constexpr uint32 BraceMs = 28500;
        constexpr uint32 ShieldWall = 871, LastStand = 12975, HandOfSacrifice = 6940;
        if (owner && victim == owner && getMSTimeDiff(worm.since, now) >= BraceMs && !owner->HasAura(ShieldWall) &&
            !CastOne(owner, owner, { "shield wall" }))
        {
            if (!owner->HasAura(LastStand))
                CastOne(owner, owner, { "last stand" });
            CastOne(owner, owner, { "shield block" });
            uint32& at = fight.shieldAt[owner->GetGUID()];
            if (!at || getMSTimeDiff(at, now) >= 1000)
                for (char const* name : { "hand of sacrifice", "pain suppression", "power word: shield" })
                {
                    uint8 const helperClass = std::string_view(name).starts_with("hand") ? CLASS_PALADIN : CLASS_PRIEST;
                    if (owner->HasAura(HandOfSacrifice) && helperClass == CLASS_PALADIN)
                        continue;
                    if (owner->HasAura(WeakenedSoul) && std::string_view(name).starts_with("power"))
                        continue;
                    if (std::any_of(all.begin(), all.end(), [&](Player* helper)
                        { return helper != owner && helper->getClass() == helperClass && ready(helper) &&
                            !helper->IsNonMeleeSpellCast(false, false, true) && CastOne(helper, owner, { name }); }))
                    {
                        at = now;
                        ++fight.shields;
                        break;
                    }
                }
        }

        // Whom it has all the same: a paladin's hand stops its blows, a priest's shield takes one.
        Player* prey = danger ? victim->ToPlayer() : nullptr;
        if (!prey || std::find(all.begin(), all.end(), prey) == all.end())
            continue;
        if (ready(prey) && CastOne(prey, prey, { "ice block", "divine shield", "evasion" }))
            continue;
        uint32& at = fight.shieldAt[prey->GetGUID()];
        if (at && getMSTimeDiff(at, now) < 1000)
            continue;
        for (bool const paladins : { true, false })
        {
            if (prey->HasAura(paladins ? Forbearance : WeakenedSoul))
                continue;
            char const* const name = paladins ? "hand of protection" : "power word: shield";
            bool given = false;
            for (Player* helper : all)
            {
                if (given || helper->getClass() != (paladins ? CLASS_PALADIN : CLASS_PRIEST) || !ready(helper) ||
                    !BotDriver::CouldCast(helper, prey, name))
                    continue;
                if (helper->IsNonMeleeSpellCast(false, false, true))
                    helper->InterruptNonMeleeSpells(false);
                given = CastOne(helper, prey, { name });
            }
            if (given)
            {
                at = now;
                ++fight.shields;
                break;
            }
        }
    }
}
