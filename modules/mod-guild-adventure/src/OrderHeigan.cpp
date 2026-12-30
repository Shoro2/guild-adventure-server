/*
 * Heigan the Unclean (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_heigan.cpp): the floor of his room is four sections of plague fissures, and all but one of them erupt
 * at once, for more health than most raiders have. For 90 seconds he fights, the first eruption 15 s after the pull and the
 * others every 10 s; then he stands on his platform for 45 seconds in a cloud of 21 yd that kills in three seconds, and the
 * fissures erupt after 7 s and then every 4 s. The section that is spared goes from the one at the entrance to the last one
 * and back, one further each time. While he fights, whoever is within 20 yd has his Decrepit Fever (half its health), and
 * within 30 yd casts take four times as long.
 *
 * What the raid does here: it gathers inside the room, where the first section is spared, and a tank fetches him there.
 * While he fights, his tank leads him from section to section, with those who fight in melee; healers and casters stand on
 * his platform, which no eruption reaches, just beyond his 30 yd. For the dance everybody goes to the places where the
 * sections meet: from one to the next it is nine yards, and all are out of his cloud. Healers and casters go back up when
 * he has left it; before the dance they wait at its far end until he is on his platform, out of his last Fever.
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
#include "SpellAuras.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, HeiganEntry = 15936, CloudSpell = 29350;
    constexpr uint32 PauseMs = 450;
    constexpr uint32 SlowMs = 90 * IN_MILLISECONDS, FastMs = 45 * IN_MILLISECONDS;
    constexpr uint32 CloudDelayMs = 1000;    // his cloud comes this long after he has gone to his platform
    constexpr uint32 MarginMs = 250;         // who leaves with the eruption is still in it

    struct Spot { float x, y; };
    constexpr Spot Platform = { 2794.26f, -3706.67f };
    constexpr float FloorZ = 273.7f;
    // The middle of each section, the one at the entrance first: 13.6 yd from every fissure of another one.
    constexpr Spot Middle[4] = { { 2794.88f, -3668.12f }, { 2775.49f, -3674.43f }, { 2762.30f, -3684.59f }, { 2755.99f, -3703.96f } };
    // Where each of them is nearest to the next: 8.5 yd from every fissure of another one, 25 yd from the platform.
    constexpr Spot Dance[4] = { { 2788.0f, -3681.0f }, { 2780.0f, -3686.0f }, { 2773.0f, -3692.0f }, { 2767.0f, -3699.0f } };
    // Where healers and casters wait after the last eruption of the slow phase: 40 yd from him, 28 yd from the platform.
    constexpr Spot Wait = { 2767.0f, -3699.0f };
    constexpr float MeleeYards = 5.5f;       // how far from the middle who fights in melee may stand
    constexpr float CastYards = 32.5f;       // from him: out of his Spell Disruption, in reach of theirs
    constexpr float LeftYards = 23.0f;       // he has left his platform
}

void OrderService::StepRaidHeigan(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.heigan;
    Creature* heigan = nullptr;
    if (run.phase == 2 && lead->GetMapId() == NaxxMap && lead->GetExactDist2d(Platform.x, Platform.y) < 120.0f)
        if (Creature* found = lead->FindNearestCreature(HeiganEntry, 130.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            heigan = found;
    if (!heigan && !fight.since)
        return;
    std::vector<Player*> all;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() && member->FindMap() == lead->FindMap() &&
            !member->IsBeingTeleported() && sGuildBotHolder.IsAIPlayed(guid))
            all.push_back(member);
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!heigan)
    {
        LOG_INFO(ActivityLog, "activity: the fight with Heigan the Unclean took {} s, {} dances", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS,
            fight.dances);
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", true);
        fight = {};
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    if (!fight.since)
    {
        fight.since = fight.phaseAt = now;
        LOG_INFO(ActivityLog, "activity: the raid fights Heigan the Unclean: healers and casters on his platform, the others with him from section to section, all of them in the dance");
    }
    // (Playerbots' own steps for him lead to other places.)
    if (!fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 5 * IN_MILLISECONDS)
    {
        fight.strategyAt = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
    }

    // The clock of the eruptions, set right by his cloud in each dance.
    if (Aura const* cloud = heigan->GetAura(CloudSpell))
    {
        if (!fight.fast)
            ++fight.dances;
        fight.fast = true;
        fight.phaseAt = now - CloudDelayMs - uint32(std::max(cloud->GetMaxDuration() - cloud->GetDuration(), 0));
    }
    else if (fight.fast && getMSTimeDiff(fight.phaseAt, now) >= FastMs)
    {
        fight.fast = false;
        fight.phaseAt += FastMs;
    }
    else if (!fight.fast && getMSTimeDiff(fight.phaseAt, now) >= SlowMs)
    {
        ++fight.dances;
        fight.fast = true;
        fight.phaseAt += SlowMs;
    }
    uint32 const elapsed = getMSTimeDiff(fight.phaseAt, now);
    uint32 const first = (fight.fast ? 7 : 15) * IN_MILLISECONDS, every = (fight.fast ? 4 : 10) * IN_MILLISECONDS, count = fight.fast ? 10 : 8;
    uint32 const erupted = elapsed < first + MarginMs ? 0 : (elapsed - first - MarginMs) / every + 1;
    // (After the last eruption of a phase: the first of the next one spares the section at the entrance.)
    uint32 const turn = erupted >= count ? 0 : erupted % 6;
    uint32 const section = turn < 4 ? turn : 6 - turn;
    bool const danceNext = !fight.fast && erupted >= count;
    bool const dance = fight.fast || danceNext;
    if (fight.section != section + 1)
    {
        fight.section = section + 1;
        sRunTrace.RaidEvent("heigan_section", lead, heigan, 0, section, fight.fast ? 1 : 0);
    }

    auto go = [&](Player* member, float x, float y)
    {
        BotDriver::PauseAI(member, PauseMs);
        auto& [sentX, sentY, sentAt] = fight.sent[member->GetGUID()];
        if (member->isMoving() && sentAt && getMSTimeDiff(sentAt, now) < 1200 && std::hypot(sentX - x, sentY - y) < 1.0f)
            return;
        if (member->IsMounted())
        {
            member->Dismount();
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        }
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        float const z = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, std::max(member->GetPositionZ(), FloorZ) + 4.0f, true, 14.0f);
        sentX = x;
        sentY = y;
        sentAt = now;
        if (z > INVALID_HEIGHT && !sGroundGuard.WouldCancel(member, x, y, z))
            member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        else if (!WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : FloorZ, true))
            sRunTrace.RaidNote(member->GetGUID(), "move", "heigan_no_way", 0, x, y, FloorZ);
    };

    Spot const& middle = Middle[section];
    Spot const& step = Dance[section];
    bool const left = heigan->GetExactDist2d(Platform.x, Platform.y) > LeftYards;
    Player* holder = heigan->GetVictim() ? heigan->GetVictim()->ToPlayer() : nullptr;
    std::size_t place = 0;
    for (Player* member : all)
    {
        ++place;
        if (!member->IsAlive() || member->HasAura(27827) || member->IsCharmed() || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling())
            continue;
        GuildBot const* bot = guild->FindMember(member->GetGUID());
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
        bool const ranged = role == DungeonRole::Healer || (role != DungeonRole::Tank && !BotDriver::FightsInMelee(member));
        float const angle = float(place) * 2.4f;   // (beside each other, not all in one point)
        if (dance)
        {
            // (Who fights in melee has nothing to do now, and would run after him into his cloud.)
            if (!ranged)
            {
                member->AttackStop();
                BotDriver::PauseAI(member, PauseMs);
            }
            // (Those who came down to him had his Fever at half their health for the whole dance: 32 of 40, 2026-12-27.)
            Spot const& to = ranged && danceNext && left ? Wait : step;
            float const x = to.x + 1.0f * std::cos(angle), y = to.y + 1.0f * std::sin(angle);
            if (member->GetExactDist2d(x, y) > 1.0f)
                go(member, x, y);
            continue;
        }
        if (ranged)
        {
            // Up on his platform, at its edge towards him, once he has left it; until then with the others.
            if (!left)
            {
                float const x = step.x + 1.0f * std::cos(angle), y = step.y + 1.0f * std::sin(angle);
                if (member->GetExactDist2d(x, y) > 2.0f)
                    go(member, x, y);
                continue;
            }
            float const dx = middle.x - Platform.x, dy = middle.y - Platform.y, length = std::hypot(dx, dy);
            float const forward = std::clamp(length - CastYards, -4.0f, 7.0f);
            float const x = Platform.x + dx / length * forward + 2.0f * std::cos(angle), y = Platform.y + dy / length * forward + 2.0f * std::sin(angle);
            if (member->GetExactDist2d(x, y) > 2.5f)
                go(member, x, y);
            continue;
        }
        float const off = member->GetExactDist2d(middle.x, middle.y);
        if (member == holder)
        {
            if (off > 1.5f)
                go(member, middle.x, middle.y);
            continue;
        }
        if (off > MeleeYards)
            go(member, middle.x + 2.5f * std::cos(angle), middle.y + 2.5f * std::sin(angle));
        else if (heigan->GetExactDist2d(middle.x, middle.y) > MeleeYards + 1.0f && role != DungeonRole::Tank)
            BotDriver::PauseAI(member, PauseMs);     // (he comes: nobody runs back to meet him)
    }
}
