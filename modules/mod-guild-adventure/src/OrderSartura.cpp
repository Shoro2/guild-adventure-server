/*
 * Battleguard Sartura (Temple of Ahn'Qiraj) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What she and her three Royal Guards do (boss_sartura.cpp): a whirlwind, hers for 15 s, theirs for 8 s, that hits
 * everybody within 10 yd once a second for some 1700. While it lasts they run at 15 yd a second after a random member and
 * turn to another one every two to seven seconds, all threat gone; at its end it is gone again. The first comes 12 to 22 s
 * (hers) and 6 to 10 s (theirs) after the pull, the next 5 to 11 s and up to 9 s after the last one's end. Nobody outruns
 * them, but they can be taunted at any time, and stunned while they do not whirl: a stunned one misses its whirlwind.
 *
 * What the raid does here:
 *   - healers and casters stand apart on a ring round the place where the tanks fight, so that a whirlwind that runs to one
 *     of them hits few others (the raid stood behind its tank and lost five mages and warlocks in one second, 2026-12-26);
 *   - a whirlwind that runs to a member who is no tank is taunted back at once, and its victim gets a shield;
 *   - who is no tank keeps out of the reach of a whirlwind, the melee fight what does not whirl;
 *   - the stuns are kept for the moments a whirlwind is due, one after the other: one that lands early only wastes the
 *     diminishing returns of the next.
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
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatManager.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 SarturaEntry = 15516, GuardEntry = 15984;
    constexpr uint32 SarturaWhirl = 26083, GuardWhirl = 26038;
    constexpr uint32 PauseMs = 450;
    constexpr float WhirlYards = 12.5f;          // the whirlwind's ten yards and the size of whom it hits
    constexpr float PlaceX = -8300.0f, PlaceY = 1697.0f, PlaceZ = -21.0f;   // the middle of her cave
    constexpr float Pi = float(M_PI);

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

void OrderService::StepRaidSartura(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.sartura;
    if (run.phase != 2 || lead->GetMapId() != 531 || lead->GetExactDist2d(PlaceX, PlaceY) > 200.0f)
    {
        if (fight.since)
            fight = {};
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Creature*> foes;
    for (uint32 const entry : { SarturaEntry, GuardEntry })
    {
        std::list<Creature*> found;
        lead->GetCreatureListWithEntryInGrid(found, entry, 200.0f);
        for (Creature* foe : found)
            if (foe->IsAlive() && foe->IsInCombat())
                foes.push_back(foe);
    }
    if (foes.empty())
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the fight with Battleguard Sartura took {} s: {} whirlwinds, {} stuns, {} taunts",
                getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.whirls, fight.stuns, fight.taunts);
            fight = {};
        }
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);

    std::vector<Player*> tanks, healers, melee, casters, all;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        all.push_back(member);
        (role == DungeonRole::Tank ? tanks : role == DungeonRole::Healer ? healers : BotDriver::FightsInMelee(member) ? melee : casters)
            .push_back(member);
    }
    if (all.empty())
        return;
    Map* map = lead->GetMap();
    auto played = [](Player* member) { return sGuildBotHolder.IsAIPlayed(member->GetGUID()); };
    auto ready = [&](Player* member) { return played(member) && !member->IsCharmed() && !member->HasUnitState(UNIT_STATE_CONTROLLED); };
    auto isTank = [&](Unit const* unit) { return std::find(tanks.begin(), tanks.end(), unit) != tanks.end(); };
    auto whirls = [](Creature const* foe) { return foe->HasAura(foe->GetEntry() == SarturaEntry ? SarturaWhirl : GuardWhirl); };
    auto ground = [&](float x, float y, float level) { return map->GetHeight(lead->GetPhaseMask(), x, y, level + 6.0f, true, 24.0f); };
    auto steer = [&](Player* member, float x, float y, uint32 every, bool interrupt)
    {
        BotDriver::PauseAI(member, PauseMs);
        if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling())
            return;
        if (member->IsNonMeleeSpellCast(false, false, true))
        {
            if (!interrupt)
                return;
            member->InterruptNonMeleeSpells(false);
        }
        if (member->IsMounted())
        {
            member->Dismount();
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        }
        uint32& sent = fight.moved[member->GetGUID()];
        if (member->isMoving() && sent && getMSTimeDiff(sent, now) < every)
            return;
        float const z = ground(x, y, member->GetPositionZ());
        if (z <= INVALID_HEIGHT || sGroundGuard.WouldCancel(member, x, y, z))
        {
            // (The guards' knock-backs threw all four tanks up the ramp at once; no straight way leads down from there, and
            // they stood 60 yd away for the rest of the fight, 2026-12-26.)
            if (!sent || getMSTimeDiff(sent, now) >= every)
            {
                bool const goes = WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : PlaceZ, true);
                sRunTrace.RaidNote(member->GetGUID(), "move", goes ? "sartura_way_round" : "sartura_no_way", 0, x, y, z);
                sent = now;
            }
            return;
        }
        member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        sent = now;
    };

    // The places of the healers and casters on a ring round the middle of the cave, dealt once, from the nearest.
    if (!fight.since)
    {
        fight.since = now;
        struct Spot { float x, y; };
        std::vector<Spot> spots, taken;
        for (float ring = 17.0f; ring <= 32.0f; ring += 3.0f)
            for (float angle = -Pi; angle < Pi; angle += 2.5f / ring)
            {
                float const x = PlaceX + ring * std::cos(angle), y = PlaceY + ring * std::sin(angle);
                float const z = ground(x, y, PlaceZ);
                if (z <= INVALID_HEIGHT || std::fabs(z - PlaceZ) > 9.0f || !map->isInLineOfSight(x, y, z + 2.0f, PlaceX, PlaceY, PlaceZ + 2.5f,
                    lead->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing) || sGroundGuard.WouldCancel(lead, x, y, z))
                    continue;
                spots.push_back({ x, y });
            }
        std::vector<Player*> afar = healers;
        afar.insert(afar.end(), casters.begin(), casters.end());
        std::size_t without = 0;
        for (Player* member : afar)
        {
            Spot const* best = nullptr;
            for (float const apart : { 9.0f, 8.0f, 7.0f, 5.5f })
            {
                for (Spot const& spot : spots)
                    if (std::none_of(taken.begin(), taken.end(), [&](Spot const& other)
                            { return std::hypot(other.x - spot.x, other.y - spot.y) < apart; }) &&
                        (!best || member->GetExactDist2d(spot.x, spot.y) < member->GetExactDist2d(best->x, best->y)))
                        best = &spot;
                if (best)
                    break;
            }
            if (!best)
            {
                ++without;
                continue;
            }
            taken.push_back(*best);
            fight.spot[member->GetGUID()] = { best->x, best->y };
            sRunTrace.RaidNote(member->GetGUID(), "move", "sartura_spot", 0, best->x, best->y, PlaceZ);
        }
        LOG_INFO(ActivityLog, "activity: the raid fights Battleguard Sartura: {} healers and casters apart round its {} tanks ({} of {} places{})",
            afar.size(), tanks.size(), taken.size(), spots.size(), without ? Acore::StringFormat(", {} without one", without) : "");
    }

    // When a whirlwind is due. (What a player's timer shows: from the pull, from the end of the last one, and from the time
    // the last one would have come when a stun kept it back.)
    std::vector<Creature*> whirling, loose;
    // A guard's Knock Away throws a tank over the ring, and what whirls runs after it right through the healers.
    auto thrownOff = [&](Creature* foe)
    {
        Unit* victim = foe->GetVictim();
        return victim && isTank(victim) && whirls(foe) && victim->GetExactDist2d(foe) > 7.0f && victim->GetExactDist2d(PlaceX, PlaceY) > 12.0f;
    };
    for (Creature* foe : foes)
    {
        bool const boss = foe->GetEntry() == SarturaEntry;
        auto& known = fight.foes[foe->GetGUID()];
        if (!known.since)
        {
            known.since = now;
            known.from = now + (boss ? 12000 : 6000);
            known.to = now + (boss ? 22000 : 10000);
        }
        if (whirls(foe))
        {
            if (!known.whirling)
                ++fight.whirls;
            known.whirling = true;
            whirling.push_back(foe);
        }
        else if (known.whirling)
        {
            known.whirling = false;
            known.from = now + (boss ? 5000 : 500);
            known.to = now + (boss ? 11000 : 9000);
        }
        else if (int32(now - known.to) > 0)
        {
            known.from += boss ? 20000 : 8500;
            known.to += boss ? 26000 : 17000;
        }
        if (Player* victim = foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr; victim &&
            (!isTank(victim) || thrownOff(foe)) && !foe->HasUnitState(UNIT_STATE_STUNNED))
            loose.push_back(foe);
    }
    Creature* sartura = foes.front()->GetEntry() == SarturaEntry ? foes.front() : nullptr;

    // Nobody spends a stun by itself.
    for (Player* member : all)
        if (played(member))
            BotDriver::HoldStuns(member, 1000);
    for (Creature* foe : foes)
    {
        auto& known = fight.foes[foe->GetGUID()];
        if (known.whirling || int32(now + 400 - known.from) < 0 || int32(now - known.to) > 0 ||
            foe->GetDiminishing(DIMINISHING_CONTROLLED_STUN) >= DIMINISHING_LEVEL_IMMUNE)
            continue;
        int32 left = 0;
        for (AuraEffect const* effect : foe->GetAuraEffectsByType(SPELL_AURA_MOD_STUN))
            left = std::max(left, effect->GetBase()->GetDuration());
        if (left > 260)
            continue;
        Player* by = nullptr;
        for (int kind = 0; kind < 5 && !by; ++kind)
            for (Player* member : all)
            {
                if (!ready(member) || member->IsNonMeleeSpellCast(false, false, true))
                    continue;
                char const* name = nullptr;
                switch (kind)
                {
                    case 0:
                        if (member->getClass() == CLASS_ROGUE && member->GetComboPoints(foe) >= 4)
                            name = "kidney shot";
                        break;
                    case 1:
                        if (member->getClass() == CLASS_PALADIN)
                            name = "hammer of justice";
                        break;
                    case 2:
                        if (member->getClass() == CLASS_WARRIOR)
                            name = "concussion blow";
                        break;
                    case 3:
                        // (It stuns all before the warrior: never her with a guard, long before her own is due.)
                        if (member->getClass() == CLASS_WARRIOR && member->GetExactDist(foe) < 8.0f &&
                            (foe == sartura || !sartura || member->GetExactDist(sartura) > 13.0f))
                            name = "shockwave";
                        break;
                    default:
                        if (member->getClass() == CLASS_DRUID)
                            name = "bash";
                        break;
                }
                if (!name)
                    continue;
                if (kind == 3)
                    member->SetFacingToObject(foe);
                if (CastOne(member, kind == 3 ? static_cast<Unit*>(member) : foe, { name }))
                {
                    by = member;
                    break;
                }
            }
        if (by)
        {
            ++fight.stuns;
            sRunTrace.RaidEvent("sartura_stun", by, foe, 0, uint32(foe->GetDiminishing(DIMINISHING_CONTROLLED_STUN)), 0);
        }
    }

    // Taunted back: a whirlwind first, hers before the others'.
    std::stable_sort(loose.begin(), loose.end(), [&](Creature* a, Creature* b) { return whirls(a) > whirls(b); });
    for (Creature* foe : loose)
    {
        bool const thrown = thrownOff(foe);
        if (foe->HasAuraType(SPELL_AURA_MOD_TAUNT) && isTank(foe->GetVictim()) && !thrown)
            continue;
        auto held = [&](Player* tank)
        {
            return std::count_if(foes.begin(), foes.end(), [&](Creature* other) { return other != foe && other->GetVictim() == tank; });
        };
        std::vector<Player*> order;
        for (Player* tank : tanks)
            if (ready(tank) && (!thrown || (tank != foe->GetVictim() && tank->GetExactDist2d(PlaceX, PlaceY) < 12.0f)))
                order.push_back(tank);
        std::sort(order.begin(), order.end(), [&](Player* a, Player* b)
            { return held(a) != held(b) ? held(a) < held(b) : a->GetExactDist2d(foe) < b->GetExactDist2d(foe); });
        for (Player* tank : order)
            if (CastOne(tank, foe, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }))
            {
                ++fight.taunts;
                sRunTrace.RaidEvent("sartura_taunt", tank, foe, 0, uint32(tank->GetExactDist2d(foe)), 0);
                break;
            }
        // Until it turns: a shield for whom it runs to, and what that one has itself.
        Player* victim = foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr;
        if (!victim || isTank(victim) || !whirls(foe))
            continue;
        constexpr uint32 WeakenedSoul = 6788, Forbearance = 25771;
        float const away = victim->GetExactDist2d(foe);
        if (played(victim) && away < 14.0f && victim->HealthBelowPct(55))
            CastOne(victim, victim, { "ice block", "divine shield", "evasion", "barkskin", "icebound fortitude" });
        if (!victim->HasAura(WeakenedSoul))
            for (Player* healer : healers)
                if (healer->getClass() == CLASS_PRIEST && ready(healer) && BotDriver::CouldCast(healer, victim, "power word: shield"))
                {
                    if (healer->IsNonMeleeSpellCast(false, false, true))
                        healer->InterruptNonMeleeSpells(false);
                    if (CastOne(healer, victim, { "power word: shield" }))
                        break;
                }
        if (away < 14.0f && victim->HealthBelowPct(50) && !victim->HasAura(Forbearance) && victim->getClass() != CLASS_PALADIN)
            for (Player* healer : healers)
                if (healer->getClass() == CLASS_PALADIN && ready(healer) && BotDriver::CouldCast(healer, victim, "hand of protection"))
                {
                    if (healer->IsNonMeleeSpellCast(false, false, true))
                        healer->InterruptNonMeleeSpells(false);
                    if (CastOne(healer, victim, { "hand of protection" }))
                    {
                        LOG_INFO(ActivityLog, "activity: {} protects {} from the whirlwind of {}", healer->GetName(), victim->GetName(), foe->GetName());
                        break;
                    }
                }
    }

    // How near the nearest whirlwind is to a place, and the lane it runs along to whom it follows (its hits on the way back
    // to its tank killed as many as it did where it was).
    auto nearestWhirl = [&](float x, float y, Player* self)
    {
        constexpr float LaneYards = 24.0f;
        float least = 999.0f;
        for (Creature* foe : whirling)
        {
            least = std::min(least, foe->GetExactDist2d(x, y));
            Unit* victim = foe->GetVictim();
            if (!victim || victim == self)
                continue;
            float const away = victim->GetExactDist2d(foe);
            if (away < 6.0f)
                continue;
            float const dx = (victim->GetPositionX() - foe->GetPositionX()) / away, dy = (victim->GetPositionY() - foe->GetPositionY()) / away;
            for (float at = 3.0f; at <= std::min(away, LaneYards); at += 3.0f)
                least = std::min(least, std::hypot(foe->GetPositionX() + at * dx - x, foe->GetPositionY() + at * dy - y) + 0.12f * at);
        }
        return least;
    };
    auto stepOut = [&](Player* member)
    {
        float bestScore = -9999.0f, bestX = 0.0f, bestY = 0.0f;
        for (int i = 0; i < 16; ++i)
            for (float const step : { 7.0f, 13.0f })
            {
                float const angle = Pi / 8.0f * float(i);
                float const x = member->GetPositionX() + step * std::cos(angle), y = member->GetPositionY() + step * std::sin(angle);
                float const least = nearestWhirl(x, y, member);
                float score = 4.0f * std::min(least, WhirlYards + 2.0f) - 0.5f * step;
                score -= 0.6f * std::max(0.0f, std::hypot(x - PlaceX, y - PlaceY) - 30.0f);
                for (Player* other : all)
                    if (other != member && !isTank(other) && other->GetExactDist2d(x, y) < 5.0f)
                        score -= 1.0f;
                if (score <= bestScore)
                    continue;
                float const z = ground(x, y, member->GetPositionZ());
                if (z <= INVALID_HEIGHT || std::fabs(z - member->GetPositionZ()) > 6.0f || sGroundGuard.WouldCancel(member, x, y, z))
                    continue;
                bestScore = score;
                bestX = x;
                bestY = y;
            }
        if (bestScore > -9999.0f)
            steer(member, bestX, bestY, 600, true);
    };

    // The tanks: who holds one brings it to the middle and stands; who holds none stays near, out of the whirlwinds.
    for (Player* tank : tanks)
    {
        if (!ready(tank))
            continue;
        Creature* mine = nullptr;
        for (Creature* foe : foes)
            if (foe->GetVictim() == tank && (!mine || whirls(foe)))
                mine = foe;
        if (mine)
        {
            if (tank->GetExactDist2d(PlaceX, PlaceY) > 8.0f && !mine->HasUnitState(UNIT_STATE_STUNNED))
                steer(tank, PlaceX, PlaceY, 1000, false);
            else if (tank->GetVictim() != mine)
                BotDriver::Attack(tank, mine, false);
            continue;
        }
        if (nearestWhirl(tank->GetPositionX(), tank->GetPositionY(), tank) < WhirlYards)
            stepOut(tank);
        else if (tank->GetExactDist2d(PlaceX, PlaceY) > 24.0f)
            steer(tank, PlaceX, PlaceY, 1000, false);
    }

    // The melee: the weakest guard first, and only what does not whirl nor stands in the reach of one that does.
    std::vector<Creature*> safe;
    for (Creature* foe : foes)
        if (!whirls(foe) && nearestWhirl(foe->GetPositionX(), foe->GetPositionY(), nullptr) > WhirlYards + 1.0f)
            safe.push_back(foe);
    std::sort(safe.begin(), safe.end(), [&](Creature* a, Creature* b)
        { return (a == sartura) != (b == sartura) ? b == sartura : a->GetHealth() < b->GetHealth(); });
    for (Player* member : melee)
    {
        if (!ready(member))
            continue;
        if (nearestWhirl(member->GetPositionX(), member->GetPositionY(), member) < WhirlYards)
        {
            member->AttackStop();
            stepOut(member);
        }
        else if (safe.empty())
        {
            if (member->GetVictim())
                member->AttackStop();
            if (member->isMoving())
                member->StopMoving();
            BotDriver::PauseAI(member, PauseMs);
        }
        else if (Unit* target = member->GetVictim(); std::find(safe.begin(), safe.end(), target) == safe.end() ||
            (target == sartura && safe.front() != sartura))
            BotDriver::Attack(member, safe.front(), false);
    }

    // Healers and casters: in their places, out of a whirlwind that runs to somebody else.
    Creature* kill = nullptr;
    for (Creature* foe : foes)
        if (!kill || (kill == sartura) || (foe != sartura && foe->GetHealth() < kill->GetHealth()))
            kill = foe;
    for (std::vector<Player*> const* some : { &healers, &casters })
        for (Player* member : *some)
        {
            if (!ready(member))
                continue;
            bool const followed = std::any_of(whirling.begin(), whirling.end(), [&](Creature* foe) { return foe->GetVictim() == member; });
            if (!followed && nearestWhirl(member->GetPositionX(), member->GetPositionY(), member) < WhirlYards)
            {
                stepOut(member);
                continue;
            }
            auto const spot = fight.spot.find(member->GetGUID());
            if (spot != fight.spot.end() && !followed && member->GetExactDist2d(spot->second.first, spot->second.second) > 3.0f &&
                nearestWhirl(spot->second.first, spot->second.second, member) > WhirlYards + 1.0f)
            {
                // (On the way there in the first seconds, before anything whirls: at once.)
                steer(member, spot->second.first, spot->second.second, 1500, getMSTimeDiff(fight.since, now) < 6000);
                continue;
            }
            if (some == &casters && kill)
                if (Unit* target = BotDriver::IntendedTarget(member); target != kill && member->IsWithinLOSInMap(kill) &&
                    !member->IsNonMeleeSpellCast(false, false, true) && member->GetExactDist2d(kill) < 38.0f)
                    BotDriver::Attack(member, kill, true);
        }
}
