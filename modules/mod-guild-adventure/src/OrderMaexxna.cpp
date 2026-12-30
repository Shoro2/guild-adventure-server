/*
 * Maexxna's webs (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * Every 40 seconds she throws a raider at the wall of her lair and spins him in: from two seconds later he loses a tenth
 * of his health every two seconds, stunned, until somebody has broken the web. It hangs up to 65 yd from where she is
 * fought, out of reach of nearly everybody there: a tank was dead after 22 seconds, before the first blow at his web
 * (2026-12-27). Here casters and hunters start for him the moment he flies, the nearest of them, and two healers with
 * them; the others stay with her.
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
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, MaexxnaEntry = 15952, WebEntry = 16486;
    constexpr uint32 ThrownSpell = 28618, SpunSpell = 28622;   // the five seconds from the throw on; the web itself
    constexpr std::size_t Breakers = 6, Healers = 2;
    constexpr float BreakYards = 28.0f, HealYards = 34.0f;
    constexpr uint32 PauseMs = 450;

    // One spell of the list, by the game's rules.
    bool CastOneOf(Player* caster, Unit* target, std::vector<char const*> const& names)
    {
        if (caster->IsNonMeleeSpellCast(false, false, true))
            return true;
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(caster, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || caster->HasSpellCooldown(spell) || caster->GetGlobalCooldownMgr().HasGlobalCooldown(info) ||
                (caster->isMoving() && info->CalcCastTime() > 0) || !caster->IsWithinCombatRange(target, info->GetMaxRange(info->IsPositive())) ||
                (info->GetMinRange(false) > 0 && caster->IsWithinCombatRange(target, info->GetMinRange(false))))
                continue;
            caster->SetInFront(target);
            if (caster->CastSpell(target, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }

    std::vector<char const*> const& StrikesOf(Player const* member)
    {
        static std::vector<char const*> const Mage{ "fire blast", "frostbolt" }, Warlock{ "shadowburn", "shadow bolt" }, Hunter{ "arcane shot", "multi-shot", "steady shot" },
            Shaman{ "earth shock", "lightning bolt" }, Priest{ "mind blast", "smite" }, Druid{ "moonfire", "wrath" }, None;
        switch (member->getClass())
        {
            case CLASS_MAGE: return Mage;
            case CLASS_WARLOCK: return Warlock;
            case CLASS_HUNTER: return Hunter;
            case CLASS_SHAMAN: return Shaman;
            case CLASS_PRIEST: return Priest;
            case CLASS_DRUID: return Druid;
            default: return None;
        }
    }

    std::vector<char const*> const& HealsOf(Player const* member)
    {
        static std::vector<char const*> const Priest{ "power word: shield", "renew", "flash heal" }, Paladin{ "flash of light", "holy light" },
            Shaman{ "riptide", "lesser healing wave", "healing wave" }, Druid{ "rejuvenation", "regrowth", "healing touch" }, None;
        switch (member->getClass())
        {
            case CLASS_PRIEST: return Priest;
            case CLASS_PALADIN: return Paladin;
            case CLASS_SHAMAN: return Shaman;
            case CLASS_DRUID: return Druid;
            default: return None;
        }
    }
}

void OrderService::StepRaidWebs(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    if (lead->GetMapId() != NaxxMap || run.phase != 2)
    {
        run.webs.clear();
        return;
    }
    Creature* maexxna = lead->FindNearestCreature(MaexxnaEntry, 130.0f, true);
    if (!maexxna || !maexxna->IsInCombat())
    {
        run.webs.clear();
        return;
    }
    std::vector<Player*> all, victims;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() && member->FindMap() == lead->FindMap() &&
            member->IsAlive() && !member->IsBeingTeleported())
        {
            all.push_back(member);
            if (member->HasAura(ThrownSpell) || member->HasAura(SpunSpell))
                victims.push_back(member);
        }
    for (auto it = run.webs.begin(); it != run.webs.end();)
        it = std::none_of(victims.begin(), victims.end(), [&](Player* victim) { return victim->GetGUID() == it->first; }) ? run.webs.erase(it) : std::next(it);
    if (victims.empty())
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    auto roleOf = [&](Player* member)
    {
        GuildBot const* bot = guild->FindMember(member->GetGUID());
        return bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
    };
    std::list<Creature*> webs;
    maexxna->GetCreatureListWithEntryInGrid(webs, WebEntry, 130.0f);
    for (Player* victim : victims)
    {
        auto [entry, thrown] = run.webs.try_emplace(victim->GetGUID());
        std::vector<ObjectGuid>& helpers = entry->second;
        if (thrown)
        {
            // Whoever is nearest to him as he flies; nobody who already goes for another.
            std::vector<Player*> nearest = all;
            std::sort(nearest.begin(), nearest.end(), [&](Player* a, Player* b) { return a->GetExactDist2d(victim) < b->GetExactDist2d(victim); });
            std::size_t breakers = 0, healers = 0;
            for (Player* member : nearest)
            {
                bool const busy = std::any_of(run.webs.begin(), run.webs.end(), [&](auto const& other)
                    { return std::find(other.second.begin(), other.second.end(), member->GetGUID()) != other.second.end(); });
                if (member == victim || busy || !sGuildBotHolder.IsAIPlayed(member->GetGUID()) ||
                    std::find(victims.begin(), victims.end(), member) != victims.end())
                    continue;
                DungeonRole const role = roleOf(member);
                if (role == DungeonRole::Healer ? healers >= Healers : role == DungeonRole::Tank || BotDriver::FightsInMelee(member) || breakers >= Breakers)
                    continue;
                ++(role == DungeonRole::Healer ? healers : breakers);
                helpers.push_back(member->GetGUID());
            }
            LOG_INFO(ActivityLog, "activity: Maexxna throws {} at the wall, {:.0f} yd from her: {} go to break the web, {} to heal", victim->GetName(),
                victim->GetExactDist2d(maexxna), breakers, healers);
        }
        Creature* web = nullptr;
        for (Creature* found : webs)
            if (found->IsAlive() && found->GetExactDist2d(victim) < 8.0f && (!web || found->GetExactDist2d(victim) < web->GetExactDist2d(victim)))
                web = found;
        for (ObjectGuid const& guid : helpers)
        {
            auto const found = std::find_if(all.begin(), all.end(), [&](Player* member) { return member->GetGUID() == guid; });
            if (found == all.end() || (*found)->HasUnitState(UNIT_STATE_CONTROLLED) || !sGuildBotHolder.IsAIPlayed(guid))
                continue;
            Player* member = *found;
            bool const heals = roleOf(member) == DungeonRole::Healer;
            float const reach = heals ? HealYards : BreakYards;
            if (member->GetExactDist(victim) > reach || !member->IsWithinLOSInMap(victim))
            {
                BotDriver::PauseAI(member, PauseMs);
                // (Straight for him; the last place he was sent to holds while he is on his way.)
                if (member->isMoving() && member->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE)
                    if (float x = 0.0f, y = 0.0f, z = 0.0f; member->GetMotionMaster()->GetDestination(x, y, z) && victim->GetExactDist2d(x, y) < reach - 2.0f)
                        continue;
                if (member->IsNonMeleeSpellCast(false, false, true))
                    member->InterruptNonMeleeSpells(false);
                float const angle = victim->GetAngle(member);
                float const stand = std::min(reach - 6.0f, std::max(member->GetExactDist2d(victim) - 6.0f, 4.0f));
                float const x = victim->GetPositionX() + std::cos(angle) * stand, y = victim->GetPositionY() + std::sin(angle) * stand;
                float const z = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, std::max(victim->GetPositionZ(), member->GetPositionZ()) + 6.0f, true, 30.0f);
                if (z > INVALID_HEIGHT && !sGroundGuard.WouldCancel(member, x, y, z))
                    member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
                else
                    WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : member->GetPositionZ(), true);
                continue;
            }
            if (heals)
            {
                if (victim->GetHealthPct() < 90.0f && CastOneOf(member, victim, HealsOf(member)))
                    BotDriver::PauseAI(member, PauseMs);
                continue;
            }
            if (!web || !member->IsValidAttackTarget(web))
                continue;
            if (member->GetVictim() != web)
                BotDriver::Attack(member, web, false);
            if (CastOneOf(member, web, StrikesOf(member)))
                BotDriver::PauseAI(member, PauseMs);
        }
    }
}
