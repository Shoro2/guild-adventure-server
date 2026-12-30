/*
 * Loatheb (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_loatheb.cpp): his Necrotic Aura lets no heal through for 17 seconds, then there are three seconds
 * without it, and so on to the end. His Deathbloom takes some health from everybody every 30 seconds, and from the third
 * minute on his Inevitable Doom takes a third to a half of it, also every 30 seconds.
 *
 * What the healers do here: each has its great heal under way when the aura ends, so that it lands in the first moment
 * without it, then a quick one and one without a cast time, all of them on different members: who has one coming is not
 * chosen again. Between the windows a priest shields those whom the next Doom could kill. Left to themselves all twelve
 * healed the same few, and one window in two gave a third of what the other gave.
 *
 * His spores: whoever stands within ten yards of a dying one (five at most) has Fungal Creep for 90 seconds, which is half
 * again as many critical hits and no threat at all. So a spore dies among five damage dealers that lack it and away from the
 * tanks: it went to all four tanks, none of them made threat any more, and a warrior was at the top of his list.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "FightEscape.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <string>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, LoathebEntry = 16011, NecroticAura = 55593, WeakenedSoul = 6788;
    constexpr uint32 SporeEntry = 16286, FungalCreep = 29232;
    constexpr std::size_t CreepMembers = 5;      // whom one spore covers
    constexpr float CreepYards = 8.5f;           // (its reach is ten)
    constexpr float TankYards = 13.0f;           // no tank nearer than this when it dies
    constexpr int32 CreepLeftMs = 12 * IN_MILLISECONDS; // less than this left: it may have the next one
    constexpr uint32 SporeWaitMs = 14 * IN_MILLISECONDS; // so long a spore waits for all five, and for the tanks to be away
    constexpr uint32 PauseMs = 450;
    constexpr uint32 WindowMs = 3 * IN_MILLISECONDS;
    constexpr uint32 LeadMs = 3700;              // before the window: from here on a healer begins nothing else
    constexpr uint32 DoomMs = 90 * IN_MILLISECONDS;     // from then on everybody is to be full for the first Doom
    constexpr float ShieldBelow = 3400.0f;       // the health a Doom and a Deathbloom may take

    struct HealSpell
    {
        char const* name;
        uint32 amount;      // what it gives one member (measured, level 60)
        uint8 members;      // whom it reaches: 1, 3 (Chain Heal) or 5 (the party of its target)
    };
    struct HealSpells { std::vector<HealSpell> great, quick, instant; };

    HealSpells const& SpellsOf(uint8 playerClass)
    {
        static std::map<uint8, HealSpells> const Spells = {
            { CLASS_PRIEST, { { { "prayer of healing", 1600, 5 }, { "greater heal", 3400, 1 } }, { { "flash heal", 1650, 1 } },
                { { "circle of healing", 700, 5 }, { "prayer of mending", 1000, 1 } } } },
            { CLASS_PALADIN, { { { "holy light", 3700, 1 } }, { { "flash of light", 1200, 1 } }, { { "holy shock", 1000, 1 } } } },
            { CLASS_SHAMAN, { { { "chain heal", 2200, 3 } }, { { "lesser healing wave", 1800, 1 } }, { { "riptide", 900, 1 } } } },
            { CLASS_DRUID, { { { "healing touch", 3400, 1 }, { "regrowth", 1600, 1 } }, { { "nourish", 1500, 1 }, { "regrowth", 1600, 1 } },
                { { "swiftmend", 1600, 1 }, { "wild growth", 500, 5 } } } } };
        static HealSpells const None;
        auto const found = Spells.find(playerClass);
        return found == Spells.end() ? None : found->second;
    }
}

void OrderService::StepRaidLoatheb(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.loatheb;
    if (lead->GetMapId() != NaxxMap || run.phase != 2)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> all, healers, tanks, dealers;
    AdventureGuild* guild = nullptr;
    Creature* loatheb = nullptr;
    if (lead->GetExactDist2d(2909.0f, -3997.0f) < 130.0f)
        if (Creature* found = lead->FindNearestCreature(LoathebEntry, 130.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            loatheb = found;
    if (loatheb)
        guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!loatheb || !guild)
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the fight with Loatheb took {} s: {} windows, {} heals of the plan", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS,
                fight.windows, fight.casts);
            fight = {};
        }
        return;
    }
    if (!fight.since)
    {
        fight.since = now;
        LOG_INFO(ActivityLog, "activity: the raid fights Loatheb: its healers heal together in the three seconds between two auras");
    }
    Aura const* aura = nullptr;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || member->HasAura(27827))
            continue;
        all.push_back(member);
        if (!aura)
            aura = member->GetAura(NecroticAura);
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        if (role == DungeonRole::Tank)
            tanks.push_back(member);
        else if (sGuildBotHolder.IsAIPlayed(guid))
            (role == DungeonRole::Healer ? healers : dealers).push_back(member);
    }

    std::list<Creature*> spores;
    loatheb->GetCreatureListWithEntryInGrid(spores, SporeEntry, 70.0f);
    std::erase_if(dealers, [](Player* member)
    {
        Aura const* creep = member->GetAura(FungalCreep);
        return (creep && creep->GetDuration() > CreepLeftMs) || member->IsCharmed() || member->HasUnitState(UNIT_STATE_CONTROLLED);
    });
    // (A tank that goes for a spore is beside it when it dies.)
    for (Player* tank : tanks)
        if (Unit const* target = tank->GetVictim(); target && target->GetEntry() == SporeEntry && sGuildBotHolder.IsAIPlayed(tank->GetGUID()))
            BotDriver::Attack(tank, loatheb, false);
    for (Creature* spore : spores)
    {
        if (!spore->IsAlive() || dealers.empty())
            continue;
        uint32& seen = fight.spores[spore->GetGUID()];
        if (!seen)
            seen = now;
        bool const waited = getMSTimeDiff(seen, now) > SporeWaitMs;
        std::sort(dealers.begin(), dealers.end(), [spore](Player const* a, Player const* b)
            { return a->GetExactDist2dSq(spore) < b->GetExactDist2dSq(spore); });
        std::size_t const count = std::min(dealers.size(), CreepMembers);
        std::vector<Player*> const five(dealers.begin(), dealers.begin() + count);
        dealers.erase(dealers.begin(), dealers.begin() + count);
        std::size_t const near5 = std::count_if(five.begin(), five.end(), [spore](Player const* member) { return member->GetExactDist2d(spore) <= CreepYards; });
        bool const tankNear = std::any_of(tanks.begin(), tanks.end(), [spore](Player const* tank) { return tank->GetExactDist2d(spore) < TankYards; });
        if ((near5 == count && !tankNear) || (waited && near5 >= std::min<std::size_t>(count, 3)))
        {
            for (std::size_t i = 0; i < std::min<std::size_t>(count, 2); ++i)
                BotDriver::Attack(five[i], spore, false);
            continue;
        }
        for (Player* member : five)
        {
            float const distance = member->GetExactDist2d(spore);
            if (distance > CreepYards - 2.0f)
            {
                // (It walks two yards a second towards somebody: they meet it on their side of it. Some come up in the slime at
                // the edge of his room: nobody follows them in there, and none runs through it.)
                bool found = false;
                for (float const yards : { 4.0f, 7.0f })
                    for (uint8 side = 0; side < 9 && !found; ++side)
                    {
                        float const angle = spore->GetAngle(member) + (side % 2 ? 1.0f : -1.0f) * float((side + 1) / 2) * float(M_PI) / 8.0f;
                        float const x = spore->GetPositionX() + yards * std::cos(angle), y = spore->GetPositionY() + yards * std::sin(angle);
                        bool dry = true;
                        for (float const part : { 0.25f, 0.5f, 0.75f, 1.0f })
                        {
                            float const px = member->GetPositionX() + part * (x - member->GetPositionX());
                            float const py = member->GetPositionY() + part * (y - member->GetPositionY());
                            float const pz = member->GetMap()->GetHeight(member->GetPhaseMask(), px, py, member->GetPositionZ() + 3.0f, true, 10.0f);
                            dry = dry && pz > INVALID_HEIGHT && !Escape::SlimeNear(member, px, py, pz, part < 1.0f ? 0.0f : 2.0f);
                        }
                        if (!dry)
                            continue;
                        found = true;
                        BotDriver::PauseAI(member, PauseMs);
                        GoFightSpot(member, fight.walks, x, y, member->GetPositionZ(), now);
                    }
            }
            else if (BotDriver::FightsInMelee(member) && !member->IsWithinMeleeRange(loatheb) &&
                !Escape::SlimeNear(member, member->GetPositionX(), member->GetPositionY(), member->GetPositionZ()))
                BotDriver::PauseAI(member, PauseMs); // (it would run back to him)
        }
    }
    // (Before his first aura they heal as always.)
    int32 rest = 0;          // until the aura ends; below 0: since then
    if (aura)
    {
        rest = std::max(aura->GetDuration(), 1);
        fight.auraAt = std::max<uint32>(now + uint32(rest), 1);
    }
    else if (fight.auraAt)
        rest = -int32(std::min<uint32>(getMSTimeDiff(fight.auraAt, now), 60000));
    else
        return;
    if (rest < -int32(WindowMs) - 1000)
        return;
    bool const open = rest <= 0;
    // The window this is for, one number for the seconds before it and those in it.
    if (open)
        fight.open = true;
    else if (fight.open)
    {
        fight.open = false;
        ++fight.windows;
    }
    uint32 const window = fight.windows + 1;
    std::erase_if(fight.pending, [&](auto const& heal) { return int32(now - heal.until) >= 0; });

    Unit const* tank = loatheb->GetVictim();
    auto coming = [&](Player* member)
    {
        uint32 sum = 0;
        for (auto const& heal : fight.pending)
            if (heal.guid == member->GetGUID())
                sum += heal.amount;
        return sum;
    };
    auto lacks = [&](Player* member) { return std::max(0.0f, float(member->GetMaxHealth()) - float(member->GetHealth()) - float(coming(member))); };
    auto reach = [](Player* healer, Player* member, SpellInfo const* info)
        { return healer == member || (healer->IsWithinCombatRange(member, info->GetMaxRange(true)) && healer->IsWithinLOSInMap(member)); };
    bool const doom = getMSTimeDiff(fight.since, now) >= DoomMs;

    // Begins the first of these spells that somebody needs. The most hurt first; the tank counts as hurt as it soon is.
    auto heal = [&](Player* healer, std::vector<HealSpell> const& spells, int32 left) -> bool
    {
        for (HealSpell const& entry : spells)
        {
            uint32 const spell = BotDriver::SpellIdByName(healer, entry.name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || healer->HasSpellCooldown(spell) || healer->GetGlobalCooldownMgr().HasGlobalCooldown(info) ||
                int32(healer->GetPower(POWER_MANA)) < info->CalcPowerCost(healer, info->GetSchoolMask()))
                continue;
            int32 const cast = int32(info->CalcCastTime(healer));
            if (open ? cast > left : rest > cast - 60)
                continue;
            Player* best = nullptr;
            std::vector<Player*> bestReached;
            float bestWorth = 0.0f;
            for (Player* member : all)
            {
                if (!reach(healer, member, info))
                    continue;
                std::vector<Player*> reached{ member };
                if (entry.members > 1)
                    for (Player* other : all)
                        if (other != member && reached.size() < entry.members &&
                            (entry.members == 5 ? other->GetSubGroup() == member->GetSubGroup() && other->GetExactDist(member) < 29.0f :
                                lacks(other) > 600.0f && other->GetExactDist(member) < 12.0f))
                            reached.push_back(other);
                float given = 0.0f, worth = 0.0f;
                for (Player* one : reached)
                {
                    float const lack = lacks(one), part = std::min(lack, float(entry.amount));
                    given += part;
                    // (Health that keeps somebody alive counts more than the same health near the full bar.)
                    float const share = 1.0f - lack / float(one->GetMaxHealth());
                    worth += part * (one == tank ? 2.2f : 1.0f) * (share < 0.35f ? 2.0f : share < 0.6f ? 1.4f : 1.0f);
                }
                float const full = float(entry.amount) * float(entry.members == 3 ? 2 : entry.members);
                if (given < full * (doom ? 0.4f : 0.7f) && member != tank)
                    continue;
                if (worth > bestWorth && given > 300.0f)
                {
                    bestWorth = worth;
                    best = member;
                    bestReached = reached;
                }
            }
            if (!best)
                continue;
            if (cast > 0 && healer->isMoving())
                healer->StopMoving();
            if (healer->CastSpell(best, spell, false) != SPELL_CAST_OK)
                continue;
            ++fight.casts;
            for (std::size_t i = 0; i < bestReached.size(); ++i)
                fight.pending.push_back({ bestReached[i]->GetGUID(), entry.members == 3 && i ? uint32(entry.amount / (i + 1)) : entry.amount, now + uint32(cast) + 250 });
            return true;
        }
        return false;
    };

    for (Player* healer : healers)
    {
        if (healer->IsCharmed() || healer->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        HealSpells const& spells = SpellsOf(healer->getClass());
        if (!open && rest > int32(LeadMs))
        {
            // Between two windows: shields, while the mana for the next window is there.
            if (!doom || healer->getClass() != CLASS_PRIEST || healer->GetPowerPct(POWER_MANA) < 30.0f ||
                healer->IsNonMeleeSpellCast(false, false, true) || !BotDriver::CouldCast(healer, healer, "power word: shield"))
                continue;
            Player* weakest = nullptr;
            for (Player* member : all)
                if ((member == tank ? member->HealthBelowPct(70) : float(member->GetHealth()) < ShieldBelow) && !member->HasAura(WeakenedSoul) &&
                    (!weakest || member->GetHealth() < weakest->GetHealth()) && BotDriver::CouldCast(healer, member, "power word: shield"))
                    weakest = member;
            if (weakest)
                healer->CastSpell(weakest, BotDriver::SpellIdByName(healer, "power word: shield"), false);
            continue;
        }
        BotDriver::PauseAI(healer, PauseMs);
        bool const casts = healer->IsNonMeleeSpellCast(false, false, true);
        uint32& great = fight.window[healer->GetGUID()];
        if (!open)
        {
            // (What it had begun before is broken off when it would keep it from its great heal.)
            if (great == window)
                continue;
            if (casts && rest < 3200)
                healer->InterruptNonMeleeSpells(false);
            else if (casts)
                continue;
            if (heal(healer, spells.great, 0))
                great = window;
            continue;
        }
        int32 const left = int32(WindowMs) + rest - 120;
        if (casts || left <= 0)
            continue;
        if (!heal(healer, spells.quick, left))
            heal(healer, spells.instant, left);
    }
}
