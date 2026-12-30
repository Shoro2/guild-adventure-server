/*
 * The Bug Trio (Temple of Ahn'Qiraj: Lord Kri, Princess Yauj, Vem) in the order planner. Part of OrderService; kept in a
 * file of its own.
 *
 * What they do (boss_bug_trio.cpp): Vem charges, every 15 to 27 s, somebody out of his reach for 2000 to 3400, for twice
 * that once he is the last one, and knocks his victim away. Yauj makes everybody within 45 yd run in fear every 20 s and
 * forgets all threat, and heals the others. Kri's poison hits the whole raid, his cleave three beside each other. The two
 * that are left run to the one that dies, eat it, are at full health again and have forgotten all threat.
 *
 * What the raid does here: Vem is held some 20 yd from the two others, and healers and casters stand within his reach, so
 * his charge goes to a melee fighter at the others, who lives through it; those stand behind Kri. Each of the three has a tank of its own. Who is
 * out of his reach nevertheless, running in fear, gets a priest's shield. When he is the last one, the whole raid stands
 * within his reach, and as soon as he knocks his tank away, the next one takes him, so he stays where he is. Yauj gets
 * her last blows only when healers and casters are back from her fear and the next is not due.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "CharmInfo.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "GroundGuard.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatManager.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <set>
#include <unordered_set>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 KriEntry = 15511, YaujEntry = 15543, VemEntry = 15544, CloudEntry = 15933, BroodEntry = 15621;
    constexpr uint32 PauseMs = 450;
    constexpr float FloorZ = -6.0f;
    constexpr float ReachYards = 4.5f;       // his reach is 5.6 yd from a player
    constexpr float RingYards = 3.0f;
    constexpr float CloudYards = 13.0f;      // Kri's poison cloud reaches 10 yd
    constexpr float FollowYards = 13.0f;     // how far from his place the raid stays with Vem
    constexpr uint32 LeaveMs = 2500;         // from the moment a tank stands at one until the others hit it
    constexpr uint32 FearEveryMs = 20600, FearSpell = 26580;
    constexpr float WeakHealth = 4300.0f;    // whom a charge could kill, or nearly
    constexpr float VengefulHealth = 6500.0f;

    struct Spot { float x, y; };
    constexpr Spot VemPlace = { -8588.0f, 2146.0f };
    constexpr Spot KriPlace = { -8576.0f, 2166.0f };   // Yauj's too, while he lives: whoever hits him kicks her heal
    constexpr Spot YaujPlace = { -8598.0f, 2165.0f };  // and hers beside his poison cloud

    bool CastOne(Player* caster, Unit* target, std::initializer_list<char const*> names)
    {
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(caster, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || caster->HasSpellCooldown(spell) || caster->GetGlobalCooldownMgr().HasGlobalCooldown(info) ||
                !caster->IsWithinCombatRange(target, info->GetMaxRange(info->IsPositive())) ||
                !caster->IsWithinLOSInMap(target))
                continue;
            // (Nobody strikes over its shoulder: a tank that ran ahead of Kri tried Mocking Blow for two seconds, while he killed a
            // healer but for 8 %, 2026-12-28.)
            if (caster != target && !caster->HasInArc(float(M_PI) * 0.9f, target))
                caster->SetInFront(target);
            if (caster->CastSpell(target, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }
}

void OrderService::StepRaidTrio(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.trio;
    Creature* kri = nullptr;
    Creature* yauj = nullptr;
    Creature* vem = nullptr;
    if (run.phase == 2 && lead->GetMapId() == 531 && lead->GetExactDist2d(VemPlace.x, VemPlace.y) < 130.0f)
        for (Creature** boss : { &kri, &yauj, &vem })
        {
            uint32 const entry = boss == &kri ? KriEntry : boss == &yauj ? YaujEntry : VemEntry;
            if (Creature* found = lead->FindNearestCreature(entry, 130.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
                *boss = found;
        }
    if (!kri && !yauj && !vem)
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the fight with the Bug Trio took {} s: {} shields for who stood out of Vem's reach, {} freed of fear, {} changes of tank",
                getMSTimeDiff(fight.since, getMSTime()) / IN_MILLISECONDS, fight.shields, fight.freed, fight.changes);
            fight = {};
        }
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);

    std::vector<Player*> tanks, all, crowd;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        all.push_back(member);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        if (role == DungeonRole::Tank)
            tanks.push_back(member);
        else if (role == DungeonRole::Healer || !BotDriver::FightsInMelee(member) || (vem && !kri && !yauj))
            crowd.push_back(member);
    }
    if (tanks.empty())
        return;
    auto ready = [](Player* member)
    {
        return sGuildBotHolder.IsAIPlayed(member->GetGUID()) && !member->IsCharmed() && !member->HasUnitState(UNIT_STATE_CONTROLLED) &&
            !member->IsFalling();
    };
    auto isTank = [&](Unit const* unit) { return std::find(tanks.begin(), tanks.end(), unit) != tanks.end(); };
    if (!fight.since)
    {
        fight.since = now;
        // Tremor Totem frees its caster's party only: whoever can take the fear off the others is in there. (The first priest
        // or paladin was free after 8 s, and so was the raid, in every fear but the first, 2026-12-26.)
        if (Group* party = lead->GetGroup(); party && party->isRaidGroup())
        {
            std::vector<ObjectGuid> shamans, freers;
            for (Player* member : all)
                if (member->getClass() == CLASS_SHAMAN)
                    shamans.push_back(member->GetGUID());
            for (uint8 const wanted : { CLASS_PRIEST, CLASS_PALADIN })
                for (Player* member : all)
                    if (member->getClass() == wanted && !isTank(member))
                        freers.push_back(member->GetGUID());
            std::unordered_set<ObjectGuid> placed(shamans.begin(), shamans.end());
            auto put = [&](ObjectGuid guid, uint8 subgroup)
            {
                uint8 const from = party->GetMemberGroup(guid);
                if (from == subgroup)
                    return true;
                if (!party->HasFreeSlotSubGroup(subgroup))
                {
                    auto const& slots = party->GetMemberSlots();
                    auto const out = std::find_if(slots.begin(), slots.end(), [&](auto const& slot) { return slot.group == subgroup && !placed.count(slot.guid); });
                    if (out == slots.end())
                        return false;
                    ObjectGuid const other = out->guid;
                    party->ChangeMembersGroup(other, from);
                }
                party->ChangeMembersGroup(guid, subgroup);
                return true;
            };
            std::set<uint8> used;
            std::size_t next = 0;
            for (ObjectGuid const& shaman : shamans)
            {
                uint8 subgroup = party->GetMemberGroup(shaman);
                while (used.count(subgroup))
                    subgroup = (subgroup + 1) % MAX_RAID_SUBGROUPS;
                if (!party->IsMember(shaman) || !put(shaman, subgroup))
                    continue;
                used.insert(subgroup);
                // (Priests and paladins by turns between the totems.)
                for (std::size_t i = next++, count = 0; i < freers.size() && count + 1 < MAXGROUPSIZE; i += shamans.size())
                {
                    placed.insert(freers[i]);
                    if (put(freers[i], subgroup))
                        ++count;
                }
            }
        }
        LOG_INFO(ActivityLog, "activity: the raid fights the Bug Trio: Vem in the middle of its {} healers and casters, each of the three with a tank of its own ({} tanks)",
            crowd.size(), tanks.size());
    }

    std::vector<Creature*> bosses;
    for (Creature* boss : { vem, kri, yauj })
        if (boss)
            bosses.push_back(boss);
    bool const alone = vem && bosses.size() == 1;
    Creature* const cloud = lead->FindNearestCreature(CloudEntry, 130.0f, true);
    auto inCloud = [&](float x, float y) { return cloud && cloud->GetExactDist2d(x, y) < CloudYards; };
    // A way that would lead through Kri's cloud goes round it: gives the next point on its rim. (A rogue whom fear had taken
    // behind it stood there for ninety seconds, until Vem charged it for 4320, 2026-12-26.)
    auto roundCloud = [&](Player* member, float& x, float& y)
    {
        float const mx = member->GetPositionX(), my = member->GetPositionY(), dx = x - mx, dy = y - my;
        float const length = dx * dx + dy * dy;
        if (!cloud || length < 1.0f)
            return false;
        float const cx = cloud->GetPositionX(), cy = cloud->GetPositionY();
        float const at = std::clamp(((cx - mx) * dx + (cy - my) * dy) / length, 0.0f, 1.0f);
        if (std::hypot(mx + at * dx - cx, my + at * dy - cy) >= CloudYards - 1.0f || at <= 0.0f || inCloud(x, y))
        {
            fight.round.erase(member->GetGUID());
            return false;
        }
        constexpr float RimYards = CloudYards + 2.0f, RimStep = 0.9f;
        float const from = std::atan2(my - cy, mx - cx);
        auto const way = fight.round.try_emplace(member->GetGUID(),
            Position::NormalizeOrientation(std::atan2(y - cy, x - cx) - from) < float(M_PI) ? 1.0f : -1.0f).first;
        for (uint8 tried = 0; tried < 2; ++tried)
        {
            float const px = cx + RimYards * std::cos(from + way->second * RimStep), py = cy + RimYards * std::sin(from + way->second * RimStep);
            float const pz = member->GetMap()->GetHeight(member->GetPhaseMask(), px, py, std::max(member->GetPositionZ(), FloorZ) + 4.0f, true, 14.0f);
            if (pz > INVALID_HEIGHT && !sGroundGuard.WouldCancel(member, px, py, pz))
            {
                x = px;
                y = py;
                return true;
            }
            way->second = -way->second;
        }
        return false;
    };

    // Which tank has which. Whoever of them has one alone keeps it; one that has two gives one to the tank meant for it.
    auto held = [&](Player* tank) { return std::count_if(bosses.begin(), bosses.end(), [&](Creature* boss) { return boss->GetVictim() == tank; }); };
    for (Creature* boss : bosses)
    {
        ObjectGuid& keeper = fight.keeper[boss->GetEntry()];
        Player* victim = boss->GetVictim() ? boss->GetVictim()->ToPlayer() : nullptr;
        auto keepsOther = [&](Player* tank)
        {
            return std::any_of(bosses.begin(), bosses.end(), [&](Creature* other)
                { return other != boss && fight.keeper[other->GetEntry()] == tank->GetGUID(); });
        };
        if (victim && isTank(victim) && held(victim) == 1 && !keepsOther(victim) && keeper != victim->GetGUID())
        {
            keeper = victim->GetGUID();
            ++fight.changes;
        }
        Player* own = keeper ? ObjectAccessor::FindConnectedPlayer(keeper) : nullptr;
        if (!own || !isTank(own))
        {
            own = nullptr;
            for (Player* tank : tanks)
                if (!keepsOther(tank) && (!own || tank->GetExactDist2d(boss) < own->GetExactDist2d(boss)))
                    own = tank;
            keeper = own ? own->GetGUID() : ObjectGuid::Empty;
        }
    }

    // Taunts: what no tank has, the second one a tank has, and Vem when he has knocked his tank out of his reach.
    for (Creature* boss : bosses)
    {
        // (While it eats a dead one it turns to nobody.)
        if (boss->HasReactState(REACT_PASSIVE))
            continue;
        Player* victim = boss->GetVictim() ? boss->GetVictim()->ToPlayer() : nullptr;
        bool const onTank = victim && isTank(victim);
        ObjectGuid const keeper = fight.keeper[boss->GetEntry()];
        bool const second = onTank && held(victim) > 1 && victim->GetGUID() != keeper;
        bool const knocked = onTank && boss == vem && victim->GetExactDist2d(boss) > 8.0f && fight.settled &&
            getMSTimeDiff(fight.settled, now) < 3000;
        if (boss == vem && onTank && victim->GetExactDist2d(boss) < 6.0f)
            fight.settled = now;
        if (onTank && !second && !knocked)
            continue;
        std::vector<Player*> order;
        for (Player* tank : tanks)
            if (ready(tank) && tank != victim && (tank->GetGUID() == keeper || !held(tank)))
                order.push_back(tank);
        std::sort(order.begin(), order.end(), [&](Player* a, Player* b)
        {
            if ((a->GetGUID() == keeper) != (b->GetGUID() == keeper))
                return a->GetGUID() == keeper;
            return a->GetExactDist2d(boss) < b->GetExactDist2d(boss);
        });
        bool taken = false;
        for (Player* tank : order)
        {
            if (knocked && tank->GetExactDist2d(boss) > 9.0f)
                continue;
            if (CastOne(tank, boss, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }))
            {
                BotDriver::Attack(tank, boss, false);
                sRunTrace.RaidEvent("trio_taunt", tank, boss, 0, uint32(tank->GetExactDist2d(boss)), knocked ? 1 : 0);
                taken = true;
                break;
            }
        }
        // No tank can take it now: whom it strikes saves itself, or a paladin does.
        if (taken || onTank || !victim || !ready(victim) || !victim->HealthBelowPct(70) || boss->GetExactDist2d(victim) > 8.0f)
            continue;
        if (victim->IsNonMeleeSpellCast(false, false, true))
            victim->InterruptNonMeleeSpells(false);
        if (CastOne(victim, victim, { "divine shield", "ice block", "deterrence", "evasion", "fade", "barkskin", "icebound fortitude" }) ||
            BotDriver::FightsInMelee(victim))
            continue;
        for (Player* healer : all)
            if (healer != victim && healer->getClass() == CLASS_PALADIN && ready(healer) && CastOne(healer, victim, { "hand of protection" }))
                break;
    }

    auto go = [&](Player* member, float x, float y)
    {
        BotDriver::PauseAI(member, PauseMs);
        uint32& sent = fight.moved[member->GetGUID()];
        if (member->isMoving() && sent && getMSTimeDiff(sent, now) < 700)
            return;
        roundCloud(member, x, y);
        if (member->IsMounted())
        {
            member->Dismount();
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        }
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        float const z = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, std::max(member->GetPositionZ(), FloorZ) + 4.0f, true, 14.0f);
        sent = now;
        if (z > INVALID_HEIGHT && !sGroundGuard.WouldCancel(member, x, y, z))
            member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        else if (!WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : FloorZ, true))
            sRunTrace.RaidNote(member->GetGUID(), "move", "trio_no_way", 0, x, y, FloorZ);
    };

    // Yauj's brood: ten come out where she falls, at once and in one heap, with threat for nobody. They run to whoever is first on
    // their lists and from there to the first who hits or heals: ten blows and ten head butts, 4500 in half a second. So a tank calls
    // them all with its shout the moment they reach it, and until then nobody but the tanks and healers does anything. (They went over
    // the tank to a mage beside it, dead from 3822 in 0.3 seconds, 2026-12-28.)
    std::vector<Creature*> brood;
    {
        std::list<Creature*> around;
        lead->GetCreatureListWithEntryInGrid(around, BroodEntry, 130.0f);
        for (Creature* one : around)
            if (one->IsAlive() && !one->IsInEvadeMode())
                brood.push_back(one);
    }
    if (brood.empty())
    {
        fight.broodSince = 0;
        fight.broodTank = ObjectGuid::Empty;
    }
    else
    {
        if (!fight.broodSince)
        {
            fight.broodSince = now;
            fight.broodShout = 0;
        }
        auto loose = [&](Creature* one)
        {
            Unit* victim = one->GetVictim();
            return !victim || !isTank(victim) || one->GetThreatMgr().GetThreat(victim) < 50.0f;
        };
        std::size_t const free = std::count_if(brood.begin(), brood.end(), loose);
        if (free && (!fight.broodShout || getMSTimeDiff(fight.broodShout, now) > 5500))
        {
            std::vector<Player*> order;
            for (Player* tank : tanks)
                if (ready(tank))
                    order.push_back(tank);
            // (Whoever has a boss calls them last.)
            std::stable_sort(order.begin(), order.end(), [&](Player* a, Player* b) { return !held(a) && held(b); });
            for (Player* tank : order)
            {
                std::size_t const near1 = std::count_if(brood.begin(), brood.end(), [&](Creature* one) { return loose(one) && tank->GetDistance(one) < 9.0f; });
                if (near1 >= 3 && near1 * 2 >= free && CastOne(tank, tank, { "challenging shout", "challenging roar" }))
                {
                    fight.broodShout = now;
                    fight.broodTank = tank->GetGUID();
                    sRunTrace.RaidEvent("trio_shout", tank, brood.front(), 0, uint32(near1), uint32(free));
                    break;
                }
            }
        }
        // Whoever called them keeps them; before that the nearest tank without a boss goes to meet them.
        Player* own = fight.broodTank ? ObjectAccessor::FindConnectedPlayer(fight.broodTank) : nullptr;
        if (!own || !isTank(own))
        {
            own = nullptr;
            for (Player* tank : tanks)
                if (ready(tank) && !held(tank) && (!own || tank->GetExactDist2d(brood.front()) < own->GetExactDist2d(brood.front())))
                    own = tank;
        }
        if (own && ready(own))
        {
            Creature* next = nullptr;
            for (Creature* one : brood)
                if (!next || loose(one) > loose(next) || (loose(one) == loose(next) && own->GetExactDist2d(one) < own->GetExactDist2d(next)))
                    next = one;
            if (!held(own) && BotDriver::IntendedTarget(own) != next)
                BotDriver::Attack(own, next, false);
            if (own->GetDistance(next) < 7.0f)
                CastOne(own, own, { "thunder clap" });
            else if (!held(own))
                go(own, next->GetPositionX(), next->GetPositionY());
            if (!fight.broodTank && !held(own))
                fight.broodTank = own->GetGUID();
        }
        bool const wild = free >= 3 && getMSTimeDiff(fight.broodSince, now) < 4 * IN_MILLISECONDS;
        for (Player* member : all)
        {
            if (isTank(member) || !ready(member))
                continue;
            std::size_t const upon = std::count_if(brood.begin(), brood.end(), [&](Creature* one)
                { return one->GetVictim() == member && one->GetDistance(member) < 8.0f; });
            if (upon >= 3)
            {
                if (member->IsNonMeleeSpellCast(false, false, true))
                    member->InterruptNonMeleeSpells(false);
                if (!CastOne(member, member, { "divine shield", "ice block", "deterrence", "evasion", "frost nova", "fade", "barkskin", "icebound fortitude" }))
                    for (Player* healer : all)
                        if (healer != member && healer->getClass() == CLASS_PALADIN && ready(healer) && !BotDriver::FightsInMelee(member) &&
                            CastOne(healer, member, { "hand of protection" }))
                            break;
            }
            GuildBot const* bot = wild ? guild->FindMember(member->GetGUID()) : nullptr;
            if (!wild || (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID())) == DungeonRole::Healer)
                continue;
            if (Spell const* cast = member->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && !cast->GetSpellInfo()->IsPositive())
                member->InterruptNonMeleeSpells(false);
            if (member->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
                member->InterruptNonMeleeSpells(false);
            member->AttackStop();
            BotDriver::PauseAI(member, PauseMs);
        }
    }

    // Who has one brings it to its place; the tanks left over stand by at Vem's, for the moment he knocks his tank away.
    Spot const yaujAt = kri ? KriPlace : YaujPlace;
    for (Player* tank : tanks)
    {
        if (!ready(tank))
            continue;
        Creature* own = nullptr;
        for (Creature* boss : bosses)
            if (fight.keeper[boss->GetEntry()] == tank->GetGUID() || (!own && boss->GetVictim() == tank))
                own = boss;
        if (!own && tank->GetGUID() == fight.broodTank)
            continue;
        if (!own)
            own = vem ? vem : bosses.front();
        if (BotDriver::IntendedTarget(tank) != own)
            BotDriver::Attack(tank, own, false);
        if (own->GetVictim() != tank)
            continue;
        Spot const place = own == vem ? VemPlace : own == kri ? KriPlace : yaujAt;
        bool const cloudy = inCloud(own->GetPositionX(), own->GetPositionY());
        // (The last one stays where it is: a hunter was charged while Vem followed his tank back to his place, 2026-12-26.)
        if (alone && !cloudy)
            continue;
        float const off = own->GetExactDist2d(place.x, place.y);
        // (Kri to the yard: where he dies his cloud lies, and 7 yd nearer to Yauj's place Vem stood at its rim at the end, and
        // his tank and all healers walked about while he killed two tanks, 2026-12-26.)
        if (off < (cloudy ? 3.0f : own == kri ? 3.5f : 7.0f))
            continue;
        // (Past the place by its reach: it stops that far short of its tank.)
        float const dx = place.x - own->GetPositionX(), dy = place.y - own->GetPositionY(), far1 = std::max(std::hypot(dx, dy), 0.1f);
        go(tank, place.x + 3.5f * dx / far1, place.y + 3.5f * dy / far1);
        // (And strikes it on the way: a taunt lasts three seconds, and then it goes back to whoever it had before.)
        CastOne(tank, own, { "shield slam", "revenge", "heroic throw", "devastate" });
    }

    // Kri on the way: his tank flees from Yauj's fear or brings him back, past his place and round, and he turns right about. Whoever
    // had just come up behind him stands before him then. So the others keep off until he is back. (A death knight and a rogue, on
    // their way back from fear themselves, killed by one cleave, 2026-12-28.)
    if (Player* front = kri && kri->GetVictim() ? kri->GetVictim()->ToPlayer() : nullptr;
        front && (front->HasUnitState(UNIT_STATE_FLEEING) || ((front->isMoving() || kri->isMoving()) && kri->GetExactDist2d(KriPlace.x, KriPlace.y) > 4.0f)))
        fight.ledAt = now;
    bool const led = kri && fight.ledAt && getMSTimeDiff(fight.ledAt, now) < 700;
    // Nobody else hits one before a tank has stood at it for a moment. (Kri turned from the tank he had just come to, and
    // killed a rogue with one blow, 2026-12-26.)
    for (Creature* boss : bosses)
    {
        Player* victim = boss->GetVictim() ? boss->GetVictim()->ToPlayer() : nullptr;
        uint32& since = fight.held[boss->GetEntry()];
        if (!victim || !isTank(victim) || boss->HasReactState(REACT_PASSIVE))
            since = 0;
        else if (!since && victim->GetExactDist2d(boss) < 8.0f)
            since = now;
    }
    std::size_t const fleeing = std::count_if(all.begin(), all.end(), [](Player* member) { return member->HasUnitState(UNIT_STATE_FLEEING); });
    if (fleeing >= 3 && (!fight.fearAt || getMSTimeDiff(fight.fearAt, now) > 12 * IN_MILLISECONDS))
        fight.fearAt = now;
    // Who is free takes the fear off the others: first off those who can do the same, then off the weakest.
    if (fleeing)
    {
        std::vector<Player*> feared;
        for (Player* member : all)
            if (member->HasAura(FearSpell))
                feared.push_back(member);
        auto rank = [&](Player* member)
        {
            uint8 const cls = member->getClass();
            return isTank(member) ? 0 : cls == CLASS_PRIEST || cls == CLASS_PALADIN ? 1 : 2;
        };
        std::sort(feared.begin(), feared.end(), [&](Player* a, Player* b)
        {
            int const ra = rank(a), rb = rank(b);
            return ra != rb ? ra < rb : a->GetHealth() < b->GetHealth();
        });
        bool const tankInNeed = std::any_of(tanks.begin(), tanks.end(), [](Player* tank) { return tank->GetHealthPct() < 45.0f; });
        for (Player* freer : all)
        {
            if (feared.empty())
                break;
            uint8 const cls = freer->getClass();
            if ((cls != CLASS_PRIEST && cls != CLASS_PALADIN) || isTank(freer) || !ready(freer) || (tankInNeed && cls == CLASS_PALADIN))
                continue;
            if (freer->IsNonMeleeSpellCast(false, false, true))
                continue;
            BotDriver::PauseAI(freer, PauseMs);
            for (auto it = feared.begin(); it != feared.end(); ++it)
                if (*it != freer && CastOne(freer, *it, { cls == CLASS_PRIEST ? "dispel magic" : "cleanse" }))
                {
                    ++fight.freed;
                    feared.erase(it);
                    break;
                }
        }
    }
    // Kri's volley leaves a poison on everybody that grows with each one, 120 every two seconds apiece, and five of them come while his
    // tank brings him back from a fear. A paladin takes one off at a time, and playerbots' choice began at the same end of the raid each
    // time: a hunter carried five through fifty seconds and lived through Vem's charge with 250, 2026-12-28. So the worst comes first,
    // and a druid's Abolish Poison, which takes one off every three seconds, goes round every other cast.
    {
        constexpr uint32 Volley = 25812, Abolish = 2893, AbolishEveryMs = 2900;
        std::vector<std::pair<Player*, uint8>> poisoned;
        for (Player* member : all)
            if (Aura const* poison = member->GetAura(Volley))
                poisoned.emplace_back(member, poison->GetStackAmount());
        std::sort(poisoned.begin(), poisoned.end(), [](auto const& a, auto const& b)
            { return a.second != b.second ? a.second > b.second : a.first->GetHealth() < b.first->GetHealth(); });
        bool const tankInNeed = std::any_of(tanks.begin(), tanks.end(), [](Player* tank) { return tank->GetHealthPct() < 50.0f; });
        for (Player* healer : all)
        {
            uint8 const cls = healer->getClass();
            if (poisoned.empty() || tankInNeed)
                break;
            if ((cls != CLASS_PALADIN && cls != CLASS_DRUID) || isTank(healer) || !ready(healer) || healer->IsNonMeleeSpellCast(false, false, true))
                continue;
            GuildBot const* bot = guild->FindMember(healer->GetGUID());
            if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(healer->GetGUID())) != DungeonRole::Healer)
                continue;
            uint32& last = fight.cured[healer->GetGUID()];
            if (cls == CLASS_DRUID && last && getMSTimeDiff(last, now) < AbolishEveryMs)
                continue;
            for (auto it = poisoned.begin(); it != poisoned.end(); ++it)
            {
                if (cls == CLASS_DRUID ? it->first->HasAura(Abolish) : it->second < 2)
                    continue;
                if (!CastOne(healer, it->first, { cls == CLASS_DRUID ? "abolish poison" : "cleanse" }))
                    continue;
                last = now;
                poisoned.erase(it);
                break;
            }
        }
    }
    // Yauj dies when healers and casters stand with Vem and her next fear is some seconds off: from then on his charge kills
    // whoever is not at him. (She died 3 s after her fear, and he charged a priest on the way back for 4843, 2026-12-26.)
    bool mercy = false;
    if (yauj && vem && !kri && yauj->GetHealthPct() < 7.0f && !yauj->HasReactState(REACT_PASSIVE))
    {
        std::size_t const there = std::count_if(crowd.begin(), crowd.end(), [&](Player* member)
            { return !member->HasUnitState(UNIT_STATE_FLEEING) && member->GetExactDist2d(vem) <= ReachYards + 1.5f; });
        uint32 const since = fight.fearAt ? getMSTimeDiff(fight.fearAt, now) % FearEveryMs : 0;
        mercy = there * 10 < crowd.size() * 9 || since > FearEveryMs - 5 * IN_MILLISECONDS;
        if (mercy && !fight.mercySince)
            fight.mercySince = now;
        // (Not for ever: she heals herself.)
        if (fight.mercySince && getMSTimeDiff(fight.mercySince, now) > 25 * IN_MILLISECONDS)
            mercy = false;
    }
    auto open = [&](Unit* target)
    {
        if (!target || std::find(bosses.begin(), bosses.end(), target) == bosses.end())
            return true;
        if (led && target == kri)
            return false;
        uint32 const since = fight.held[target->GetEntry()];
        return since && getMSTimeDiff(since, now) >= LeaveMs && !(mercy && target == yauj);
    };
    for (Player* member : all)
    {
        // (Nor a pet: three hunters' pets bit Kri while his tank ran ahead of him to his place, took him from it, and he
        // stayed in the raid, 2026-12-28.)
        if (Guardian* pet = member->GetGuardianPet(); pet && pet->IsAlive() && pet->GetVictim() && !open(pet->GetVictim()))
        {
            pet->AttackStop();
            pet->InterruptNonMeleeSpells(false);
            if (CharmInfo* charm = pet->GetCharmInfo())
            {
                charm->SetCommandState(COMMAND_FOLLOW);
                charm->SetIsCommandAttack(false);
                charm->SetIsFollowing(true);
            }
            pet->GetMotionMaster()->MoveFollow(member, PET_FOLLOW_DIST, pet->GetFollowAngle());
        }
        if (isTank(member) || !ready(member))
            continue;
        Unit* target = BotDriver::IntendedTarget(member);
        if (!target)
            target = member->GetVictim();
        if (open(target))
            continue;
        // (A healer strikes nobody, but heals on: all twelve had Kri for their target, were held with the others for eight
        // seconds, and his tank died, 2026-12-28.)
        if (GuildBot const* bot = guild->FindMember(member->GetGUID());
            (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID())) == DungeonRole::Healer)
        {
            member->AttackStop();
            continue;
        }
        if (SpellInfo const* info = member->GetCurrentSpell(CURRENT_GENERIC_SPELL) ? member->GetCurrentSpell(CURRENT_GENERIC_SPELL)->GetSpellInfo() : nullptr;
            info && !info->IsPositive())
            member->InterruptNonMeleeSpells(false);
        member->AttackStop();
        BotDriver::PauseAI(member, PauseMs);
    }

    // Who fights in melee stands behind Kri: his cleave takes two more of those before him within 10 yd of his tank (3462
    // on a rogue of 3423 health, 2026-12-26). Who comes back from where fear took it goes round him.
    if (Player* front = kri && kri->GetVictim() ? kri->GetVictim()->ToPlayer() : nullptr; front && isTank(front) && !kri->HasReactState(REACT_PASSIVE))
    {
        constexpr float BackYards = 4.0f;
        float const back = kri->GetAngle(front) + float(M_PI);
        std::size_t place = 0;
        for (Player* member : all)
        {
            if (isTank(member) || std::find(crowd.begin(), crowd.end(), member) != crowd.end())
                continue;
            ++place;
            if (!ready(member) || member->GetExactDist2d(kri) > 24.0f)
                continue;
            if (led)
            {
                constexpr float ClearYards = 13.0f, WaitYards = 15.0f;
                float const at = kri->GetExactDist2d(member);
                if (at >= ClearYards)
                {
                    if (member->isMoving())
                        member->StopMoving();
                    BotDriver::PauseAI(member, PauseMs);
                    continue;
                }
                // (To its own side of him, never across his front.)
                float const turn = Position::NormalizeOrientation(kri->GetAngle(member) - kri->GetAngle(front));
                float const off = turn < float(M_PI) ? std::max(turn, 1.95f) : std::min(turn, 2.0f * float(M_PI) - 1.95f);
                go(member, kri->GetPositionX() + WaitYards * std::cos(kri->GetAngle(front) + off),
                    kri->GetPositionY() + WaitYards * std::sin(kri->GetAngle(front) + off));
                continue;
            }
            if (!kri->HasInArc(float(M_PI) * 1.15f, member))
                continue;
            float angle = back + (place % 2 ? 1.0f : -1.0f) * 0.12f * float(place / 2), yards = BackYards;
            // (Nor through him: a rogue came back from fear beside his tank, ran 0.9 seconds before him, and his cleave took all
            // its 4303 health, 2026-12-27. Sideways it is out of the tank's reach in half of that.)
            float const aside = std::fabs(std::remainder(kri->GetAngle(member) - kri->GetAngle(front), 2.0f * float(M_PI)));
            if (member->GetExactDist2d(kri) > 8.0f || (aside < 1.2f && member->GetExactDist2d(kri) > 3.0f))
            {
                constexpr float RoundYards = 15.0f;
                bool const left = Position::NormalizeOrientation(kri->GetAngle(member) - kri->GetAngle(front)) < float(M_PI);
                angle = kri->GetAngle(front) + (left ? 1.0f : -1.0f) * 1.95f;
                yards = RoundYards;
            }
            go(member, kri->GetPositionX() + yards * std::cos(angle), kri->GetPositionY() + yards * std::sin(angle));
        }
        // Fear drives them before him: a priest's shield for whoever is there, it takes a third of the cleave.
        constexpr uint32 WeakenedSoul = 6788;
        constexpr float CleaveYards = 12.0f;
        constexpr uint32 CleaveHealth = 5800;
        for (Player* member : all)
        {
            if (isTank(member) || member->HasAura(WeakenedSoul) || member->GetHealth() > CleaveHealth || member->GetExactDist2d(front) > CleaveYards ||
                !kri->HasInArc(float(M_PI) * 1.15f, member))
                continue;
            for (Player* healer : all)
                if (healer->getClass() == CLASS_PRIEST && ready(healer) && !healer->IsNonMeleeSpellCast(false, false, true) &&
                    BotDriver::CouldCast(healer, member, "power word: shield") && CastOne(healer, member, { "power word: shield" }))
                {
                    ++fight.shields;
                    break;
                }
        }
    }

    // Who fights in melee and has the cloud between itself and its target.
    if (cloud)
        for (Player* member : all)
        {
            Unit* target = BotDriver::IntendedTarget(member);
            if (!target || target->GetExactDist2d(member) < 6.0f || !ready(member) || isTank(member) ||
                std::find(crowd.begin(), crowd.end(), member) != crowd.end() || std::find(bosses.begin(), bosses.end(), target) == bosses.end())
                continue;
            float x = target->GetPositionX(), y = target->GetPositionY();
            if (roundCloud(member, x, y))
                go(member, x, y);
        }

    // Healers and casters, and at the end everybody, within Vem's reach: whom he can hit he does not charge.
    if (vem)
    {
        bool const with = !inCloud(vem->GetPositionX(), vem->GetPositionY()) &&
            (alone || (!vem->HasReactState(REACT_PASSIVE) && vem->GetExactDist2d(VemPlace.x, VemPlace.y) < FollowYards));
        float const cx = with ? vem->GetPositionX() : VemPlace.x, cy = with ? vem->GetPositionY() : VemPlace.y;
        // On the way healers heal the tanks: with what needs no standing still, and three of them stop for one in need. (Kri
        // hit his tank five times in five seconds, while all twelve healers were on their way to their places, 2026-12-27.)
        std::vector<Player*> hurt;
        for (Player* tank : tanks)
            if (held(tank) && tank->GetHealthPct() < 92.0f)
                hurt.push_back(tank);
        std::sort(hurt.begin(), hurt.end(), [](Player* a, Player* b) { return a->GetHealthPct() < b->GetHealthPct(); });
        std::map<Player*, uint8> stopped;
        auto healsOnTheWay = [&](Player* member)
        {
            GuildBot const* bot = guild->FindMember(member->GetGUID());
            if (hurt.empty() || (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID())) != DungeonRole::Healer)
                return false;
            if (Spell const* cast = member->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && cast->GetSpellInfo()->IsPositive())
                for (Player* tank : hurt)
                    if (cast->m_targets.GetUnitTargetGUID() == tank->GetGUID() && tank->GetHealthPct() < 80.0f)
                    {
                        ++stopped[tank];
                        return true;
                    }
            if (member->IsNonMeleeSpellCast(false, false, true) || member->IsMounted())
                return false;
            for (Player* tank : hurt)
            {
                if (CastOne(member, tank, { "holy shock", "swiftmend", "riptide" }))
                    return false;
                if (tank->GetHealthPct() < 65.0f && stopped[tank] < 3 && member->IsWithinCombatRange(tank, 38.0f) && member->IsWithinLOSInMap(tank))
                {
                    BotDriver::PauseAI(member, PauseMs);
                    member->StopMoving();
                    if (CastOne(member, tank, { "flash heal", "flash of light", "lesser healing wave", "regrowth" }))
                    {
                        ++stopped[tank];
                        return true;
                    }
                }
                for (auto const& [name, icon] : { std::pair{ "renew", CLASS_PRIEST }, std::pair{ "rejuvenation", CLASS_DRUID } })
                    if (member->getClass() == icon)
                        if (uint32 const spell = BotDriver::SpellIdByName(member, name); spell && !tank->HasAura(spell, member->GetGUID()) &&
                            CastOne(member, tank, { name }))
                            return false;
            }
            return false;
        };
        for (Player* member : crowd)
        {
            if (!ready(member) || member == vem->GetVictim())
                continue;
            float const away = member->GetExactDist2d(cx, cy);
            if (away <= (with ? ReachYards : 6.0f) || healsOnTheWay(member))
                continue;
            float const angle = std::atan2(member->GetPositionY() - cy, member->GetPositionX() - cx);
            go(member, cx + RingYards * std::cos(angle), cy + RingYards * std::sin(angle));
        }

        // A shield for whom he could charge and kill.
        constexpr uint32 WeakenedSoul = 6788;
        std::vector<Player*> weak;
        for (Player* member : all)
            if (!isTank(member) && !member->HasAura(WeakenedSoul) && member->GetDistance(vem) > 2.5f && member->GetExactDist2d(vem) > 5.0f &&
                member->GetHealth() < (alone ? VengefulHealth : WeakHealth))
                weak.push_back(member);
        std::sort(weak.begin(), weak.end(), [](Player* a, Player* b) { return a->GetHealth() < b->GetHealth(); });
        for (Player* healer : all)
        {
            if (weak.empty())
                break;
            if (healer->getClass() != CLASS_PRIEST || !ready(healer) || healer->IsNonMeleeSpellCast(false, false, true))
                continue;
            for (auto it = weak.begin(); it != weak.end(); ++it)
                if (BotDriver::CouldCast(healer, *it, "power word: shield") && CastOne(healer, *it, { "power word: shield" }))
                {
                    ++fight.shields;
                    weak.erase(it);
                    break;
                }
        }
    }
}
