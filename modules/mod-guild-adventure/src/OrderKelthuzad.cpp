/*
 * Kel'Thuzad (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What the fight does (boss_kelthuzad.cpp): for 228 seconds he cannot be touched and calls his servants from seven corners.
 * A Soldier of the Frozen Wastes comes every 3 seconds and bursts at the first raider it reaches, which hurts the whole raid;
 * an Unstoppable Abomination every 18 seconds, a Soul Weaver every 30. More of them stand in the corners and join when
 * somebody comes near. Then he fights himself: a frostbolt on his tank, one on everybody, a block of frost over all within ten
 * yards of its target that costs a quarter of the health each second, a shadow under somebody's feet that kills, a mana user
 * that bursts. Below 45 % two Guardians of Icecrown join him.
 *
 * What the raid does here: in the first part it stands in the middle. Three casters take each soldier while it still walks,
 * the tanks take the abominations and the melee kills them one after the other beside the middle; nobody goes to the corners.
 * A weaver wails when it strikes the one it hunts, and it is slower than anybody walks: that one keeps out of its reach.
 * When he comes himself healers and casters stay there until the last soldiers and weavers are dead, 22 seconds at most: his
 * first shadow comes after 25. Then he stands in the middle, the melee around him in five places and the others in two rings,
 * each twelve yards from the next. The three healers nearest to a frozen raider heal nobody else.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "ThreatManager.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <unordered_map>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, KelthuzadEntry = 15990;
    constexpr uint32 Soldier = 16427, Abomination = 16428, Weaver = 16429, IceGuard = 16441, Fissure = 16129;
    constexpr uint32 FrostBlast = 27808;
    constexpr float MidX = 3716.0f, MidY = -5106.5f, FloorZ = 141.3f;
    constexpr float TankX = 3704.5f, TankY = -5104.0f;       // he stops ten yards before his tank: in the middle
    constexpr float CasterReach = 30.0f;                     // a servant is shot at from here on
    constexpr float MeleeLeash = 18.0f;                      // nobody goes further from the middle than this in the first part
    constexpr float MeleeRing = 11.7f, HealerRing = 24.0f, CasterRing = 35.0f;
    constexpr uint8 MeleePlaces = 5, HealerPlaces = 12, CasterPlaces = 18;
    constexpr uint8 PerSoldier = 3;
    // A weaver that gets to the raid throws all of it into the corners with its wail. It has the health of twenty soldiers and
    // needs twenty seconds from the casters' reach to the middle: these stay on it whatever else comes, 2026-12-27.
    constexpr uint8 PerWeaver = 6;
    constexpr uint32 LeadMs = 5 * IN_MILLISECONDS;
    constexpr uint32 GatherMs = 22 * IN_MILLISECONDS;
    constexpr float WeaverYards = 14.0f;                     // nobody walks up to one
    constexpr float HuntedYards = 16.0f;                     // nor lets the one that hunts him come nearer than this
    constexpr uint32 PauseMs = 700;
}

void OrderService::StepRaidKelthuzad(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.kelthuzad;
    if (lead->GetMapId() != NaxxMap || (!fight.since && lead->GetExactDist2d(MidX, MidY) > 110.0f))
        return;
    Creature* lich = lead->FindNearestCreature(KelthuzadEntry, 150.0f, true);
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    AdventureGuild* guild = lich && lich->IsInCombat() && !lich->IsInEvadeMode() ? sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID()) : nullptr;
    if (!guild)
    {
        // His last shadow still bursts when he is dead: a priest died in it five seconds after the victory, 2026-12-30.
        std::list<Creature*> shadows;
        if (fight.since && !lich)
            lead->GetCreatureListWithEntryInGrid(shadows, Fissure, 120.0f);
        if (!shadows.empty() && (!fight.overAt || getMSTimeDiff(fight.overAt, now) < 8 * IN_MILLISECONDS))
        {
            if (!fight.overAt)
                fight.overAt = now;
            run.raidHoldUntil = now + 800;
            for (ObjectGuid const& guid : run.groupGuids)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsAlive() && sGuildBotHolder.IsAIPlayed(guid) &&
                    member->FindMap() == lead->FindMap())
                    for (Creature* shadow : shadows)
                        if (float const yards = member->GetExactDist2d(shadow); yards < 7.5f)
                        {
                            float const angle = yards > 0.3f ? shadow->GetAngle(member) : 0.0f;
                            BotDriver::PauseAI(member, PauseMs);
                            GoFightSpot(member, fight.walks, shadow->GetPositionX() + 9.0f * std::cos(angle), shadow->GetPositionY() + 9.0f * std::sin(angle),
                                FloorZ, now);
                            break;
                        }
            return;
        }
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the fight with Kel'Thuzad ends after {} s", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS);
            for (ObjectGuid const& guid : run.groupGuids)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && sGuildBotHolder.IsAIPlayed(guid))
                {
                    BotDriver::SetCombatStrategy(member, "naxx", true);
                    BotDriver::SetFocusHeal(member, {});
                }
            fight = {};
        }
        return;
    }
    if (!fight.since)
    {
        fight.since = now;
        LOG_INFO(ActivityLog, "activity: the raid fights Kel'Thuzad: it waits for his servants in the middle of the chamber");
    }
    struct Member { Player* player; DungeonRole role; bool melee; };
    std::vector<Member> living;
    std::vector<Player*> tanks, healers, melee, casters;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || member->HasAura(27827) ||
            !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        bool const close = role != DungeonRole::Healer && BotDriver::FightsInMelee(member);
        living.push_back({ member, role, close });
        (role == DungeonRole::Tank ? tanks : role == DungeonRole::Healer ? healers : close ? melee : casters).push_back(member);
    }
    if (living.empty())
        return;
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    if (!fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 3000)
    {
        fight.strategyAt = now;
        for (Member const& one : living)
            BotDriver::SetCombatStrategy(one.player, "naxx", false);
    }
    auto isTank = [&](Unit const* unit) { return unit && std::any_of(tanks.begin(), tanks.end(), [&](Player* tank) { return tank == unit; }); };
    auto busy = [](Player* member) { return member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsCharmed() || member->HasAura(FrostBlast); };
    auto attack = [](Player* member, Unit* target)
    {
        if (BotDriver::IntendedTarget(member) != target || (BotDriver::FightsInMelee(member) && member->GetVictim() != target))
            BotDriver::Attack(member, target, false);
    };
    auto hold = [](Player* member)
    {
        member->AttackStop();
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        BotDriver::PauseAI(member, PauseMs);
    };

    // His servants that have joined the fight, the nearest to the middle first.
    std::unordered_map<uint32, std::vector<Creature*>> servants;
    for (uint32 const entry : { Soldier, Abomination, Weaver, IceGuard })
    {
        std::list<Creature*> found;
        lich->GetCreatureListWithEntryInGrid(found, entry, 130.0f);
        auto& list = servants[entry];
        for (Creature* servant : found)
            if (servant->IsAlive() && servant->IsInCombat() && !servant->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
                list.push_back(servant);
        std::sort(list.begin(), list.end(), [](Creature* a, Creature* b) { return a->GetExactDist2d(MidX, MidY) < b->GetExactDist2d(MidX, MidY); });
    }

    // The weaver that hunts this member. Its own stroke sets off the wail, over thirty yards before it. (A tank fetched an abomination
    // past the one that hunted him: two wails, thirty and twenty-two struck, ten dead, 2026-12-30.)
    auto hunter = [&](Player const* member) -> Creature*
    {
        for (Creature* weaver : servants[Weaver])
            if (weaver->GetVictim() == member)
                return weaver;
        return nullptr;
    };
    auto besideHunter = [&](Player const* member, Unit const* servant)
    {
        Creature const* const weaver = hunter(member);
        return weaver && servant->GetExactDist2d(weaver) < HuntedYards + 2.0f;
    };
    auto keepAway = [&](Player* member, float yards)
    {
        Creature* const weaver = hunter(member);
        if (!weaver || member->GetExactDist2d(weaver) > HuntedYards)
            return false;
        // The other side of the middle, or as far from it as is safe when it has come that near.
        float const off = weaver->GetExactDist2d(MidX, MidY);
        float const angle = off > 1.0f ? std::atan2(MidY - weaver->GetPositionY(), MidX - weaver->GetPositionX()) : weaver->GetAngle(member);
        float const from = std::max(off + yards, HuntedYards + 4.0f);
        GoFightSpot(member, fight.walks, weaver->GetPositionX() + from * std::cos(angle), weaver->GetPositionY() + from * std::sin(angle), FloorZ, now);
        return true;
    };

    // The casters: soldiers first, then a weaver, then what a tank holds.
    auto shoot = [&](std::vector<Player*> const& kind, Unit* after)
    {
        std::unordered_map<ObjectGuid, uint8> on;
        std::vector<Player*> free;
        auto inReach = [&](Player* member, Unit const* servant) { return member->GetExactDist2d(servant) < CasterReach + servant->GetCombatReach(); };
        auto quota = [](Creature const* soldier) { return soldier->GetExactDist2d(MidX, MidY) < 15.0f ? uint8(PerSoldier + 3) : PerSoldier; };
        Creature* first = nullptr;
        for (Creature* weaver : servants[Weaver])
            if (!first && std::any_of(kind.begin(), kind.end(), [&](Player* member) { return inReach(member, weaver); }))
                first = weaver;
        for (Player* member : kind)
        {
            if (busy(member))
                continue;
            Unit* const now_ = BotDriver::IntendedTarget(member);
            Creature* const servant = now_ ? now_->ToCreature() : nullptr;
            if (servant && servant->IsAlive() && inReach(member, servant) && ((servant->GetEntry() == Soldier && on[servant->GetGUID()] < quota(servant)) ||
                (servant == first && on[servant->GetGUID()] < PerWeaver)))
                ++on[servant->GetGUID()];
            else
                free.push_back(member);
        }
        for (auto itr = free.begin(); first && itr != free.end() && on[first->GetGUID()] < PerWeaver;)
            if (inReach(*itr, first))
            {
                attack(*itr, first);
                ++on[first->GetGUID()];
                itr = free.erase(itr);
            }
            else
                ++itr;
        for (Creature* soldier : servants[Soldier])
            while (on[soldier->GetGUID()] < quota(soldier))
            {
                auto const itr = std::find_if(free.begin(), free.end(), [&](Player* member) { return inReach(member, soldier); });
                if (itr == free.end())
                    break;
                // (What it was casting at something else would come too late.)
                if ((*itr)->IsNonMeleeSpellCast(false, false, true) && soldier->GetExactDist2d(MidX, MidY) < 20.0f)
                    (*itr)->InterruptNonMeleeSpells(false);
                attack(*itr, soldier);
                ++on[soldier->GetGUID()];
                free.erase(itr);
            }
        for (Player* member : free)
        {
            Unit* target = nullptr;
            for (Creature* weaver : servants[Weaver])
                if (!target && inReach(member, weaver))
                    target = weaver;
            for (uint32 const entry : { IceGuard, Abomination })
                for (Creature* servant : servants[entry])
                    if ((!target || (target->GetEntry() == entry && servant->GetHealth() < target->GetHealth())) && isTank(servant->GetVictim()) &&
                        inReach(member, servant) && !servant->HasUnitState(UNIT_STATE_STUNNED))
                        target = servant;
            if (!target)
                target = after;
            if (target)
                attack(member, target);
            else if (BotDriver::IntendedTarget(member))
                BotDriver::DropTarget(member);
        }
    };
    // Every servant a tank does not hold yet goes to the tank with the fewest.
    auto takeServants = [&](std::vector<Player*> const& keepers, float within)
    {
        std::unordered_map<ObjectGuid, uint8> has;
        for (uint32 const entry : { IceGuard, Abomination })
            for (Creature* servant : servants[entry])
                if (servant->GetVictim())
                    ++has[servant->GetVictim()->GetGUID()];
        for (uint32 const entry : { IceGuard, Abomination })
            for (Creature* servant : servants[entry])
            {
                if (isTank(servant->GetVictim()) || servant->GetExactDist2d(MidX, MidY) > within || servant->HasUnitState(UNIT_STATE_STUNNED))
                    continue;
                Player* best = nullptr;
                for (Player* tank : keepers)
                    if (!busy(tank) && !besideHunter(tank, servant) && (!best || has[tank->GetGUID()] < has[best->GetGUID()] ||
                        (has[tank->GetGUID()] == has[best->GetGUID()] && tank->GetExactDist2d(servant) < best->GetExactDist2d(servant))))
                        best = tank;
                if (best)
                {
                    ++has[best->GetGUID()];
                    BotDriver::CastFirst(best, servant, { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" });
                    attack(best, servant);
                }
            }
    };

    if (lich->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE))
    {
        uint32 place = 0;
        for (Member const& one : living)
        {
            ++place;
            Player* const member = one.player;
            if (busy(member) || keepAway(member, one.melee ? 10.0f : 7.0f))
                continue;
            float const from = member->GetExactDist2d(MidX, MidY);
            // The casters and healers close together, the others around them.
            float const angle = float(place) * 2.4f, yards = one.melee ? 9.0f : 1.1f * std::sqrt(float(place));
            bool const fights = one.melee && member->GetVictim() && member->GetVictim()->IsAlive();
            if (from > (one.melee ? (fights ? MeleeLeash : 12.0f) : 8.5f))
                GoFightSpot(member, fight.walks, MidX + yards * std::cos(angle), MidY + yards * std::sin(angle), FloorZ, now);
        }
        takeServants(tanks, 27.0f);
        for (Player* tank : tanks)
            if (!busy(tank))
            {
                // What it holds already, else nothing: it waits for the next one.
                Unit* const target = BotDriver::IntendedTarget(tank);
                if (target && (!target->IsAlive() || !target->IsInCombat() || target->GetExactDist2d(MidX, MidY) > 30.0f))
                    BotDriver::DropTarget(tank);
                for (Creature* servant : servants[Abomination])
                    if (servant->GetVictim() == tank && servant->GetExactDist2d(MidX, MidY) < MeleeLeash + 4.0f && !besideHunter(tank, servant))
                    {
                        attack(tank, servant);
                        break;
                    }
            }
        Creature* prey = nullptr;
        for (Creature* servant : servants[Abomination])
            if (servant->GetExactDist2d(MidX, MidY) < MeleeLeash && isTank(servant->GetVictim()) && (!prey || servant->GetHealth() < prey->GetHealth()))
                prey = servant;
        // (Without an abomination a weaver that has come this near, as long as the one it hunts is out of its reach.)
        for (Creature* weaver : servants[Weaver])
            if (!prey && weaver->GetExactDist2d(MidX, MidY) < MeleeLeash && weaver->GetVictim() && weaver->GetExactDist2d(weaver->GetVictim()) > WeaverYards - 2.0f)
                prey = weaver;
        for (Player* member : melee)
            if (!busy(member))
            {
                if (prey && !besideHunter(member, prey))
                    attack(member, prey);
                else if (BotDriver::IntendedTarget(member))
                    BotDriver::DropTarget(member);
            }
        shoot(casters, nullptr);
        return;
    }

    if (!fight.second)
    {
        fight.second = now;
        LOG_INFO(ActivityLog, "activity: Kel'Thuzad fights himself after {} s, {} of the raid stand, {} soldiers, {} abominations and {} weavers are left",
            getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, living.size(), servants[Soldier].size(), servants[Abomination].size(), servants[Weaver].size());
        // Every place goes to the nearest of its kind. The first of the melee's is the tank's. (Five, 13.7 yd from each other: the ice
        // of a Frost Blast leaps ten yards from everybody it has caught. With six it went round him and came back to who had just
        // got out of it: 15 seconds, four dead, 2026-12-28.)
        auto deal = [&](std::vector<Player*> const& kind, float ring, uint8 places)
        {
            places = std::max<uint8>(places, uint8(kind.size()));
            std::vector<bool> taken(places, false);
            for (Player* member : kind)
            {
                int32 best = -1;
                float bestYards = 0.0f, bestAngle = 0.0f;
                for (uint8 i = 0; i < places; ++i)
                {
                    float const angle = 2.0f * float(M_PI) * float(i) / float(places);
                    float const yards = member->GetExactDist2d(MidX + ring * std::cos(angle), MidY + ring * std::sin(angle));
                    if (!taken[i] && (best < 0 || yards < bestYards))
                        best = i, bestYards = yards, bestAngle = angle;
                }
                taken[best] = true;
                fight.place[member->GetGUID()] = { ring, bestAngle };
            }
        };
        deal(healers, HealerRing, HealerPlaces);
        deal(casters, CasterRing, CasterPlaces);
        float const toTank = std::atan2(TankY - MidY, TankX - MidX);
        uint8 next = 0;
        for (auto const* kind : { &tanks, &melee })
            for (Player* member : *kind)
                if (member != lead)
                    fight.place[member->GetGUID()] = { MeleeRing, toTank + 2.0f * float(M_PI) * float(1 + next++ % (MeleePlaces - 1)) / float(MeleePlaces) };
    }
    // Whom he fights should be a tank: the leader, or whoever is left.
    Player* keeper = isTank(lich->GetVictim()) ? lich->GetVictim()->ToPlayer() : nullptr;
    if (!keeper)
        for (Player* tank : tanks)
            if (!busy(tank) && (!keeper || tank == lead))
                keeper = tank;
    float const threat = keeper && lich->GetVictim() == keeper ? lich->GetThreatMgr().GetThreat(keeper) : 0.0f;
    std::vector<Player*> others;
    for (Player* tank : tanks)
        if (tank != keeper)
            others.push_back(tank);
    takeServants(others.empty() ? tanks : others, 60.0f);

    std::list<Creature*> fissures;
    lich->GetCreatureListWithEntryInGrid(fissures, Fissure, 80.0f);
    std::vector<Player*> frozen;
    for (Member const& one : living)
        if (one.player->HasAura(FrostBlast))
            frozen.push_back(one.player);
    // The ice takes a quarter of its victim's health a second, and his volley may come on top. So the healers are dealt out by what
    // each of them will be short of, not in turn: nine were frozen at once, two of them had two healers each and a full bar, the
    // last two had none and died, 2026-12-28.
    constexpr float TickShare = 0.26f, VolleyHealth = 2200.0f, HealHealth = 1500.0f;
    std::unordered_map<ObjectGuid, Player*> cares;
    std::vector<std::pair<Player*, float>> spare;
    for (Player* patient : frozen)
    {
        Aura const* ice = patient->GetAura(FrostBlast);
        float const ticks = ice ? std::ceil(float(std::max(ice->GetDuration(), 0)) / float(IN_MILLISECONDS)) : 0.0f;
        spare.emplace_back(patient, float(patient->GetHealth()) - ticks * TickShare * float(patient->GetMaxHealth()) - VolleyHealth);
    }
    // (Who heals one of them already goes on with it.)
    for (Player* healer : healers)
        if (Spell const* spell = busy(healer) ? nullptr : healer->GetCurrentSpell(CURRENT_GENERIC_SPELL))
            for (auto& [patient, left] : spare)
                if (spell->m_targets.GetUnitTargetGUID() == patient->GetGUID() && left < HealHealth)
                {
                    cares[healer->GetGUID()] = patient;
                    left += HealHealth;
                }
    while (!spare.empty())
    {
        auto const worst = std::min_element(spare.begin(), spare.end(), [](auto const& one, auto const& other) { return one.second < other.second; });
        if (worst->second >= 0.0f)
            break;
        Player* best = nullptr;
        for (Player* healer : healers)
            if (!busy(healer) && !cares.count(healer->GetGUID()) && healer->GetExactDist(worst->first) < 40.0f &&
                (!best || healer->GetExactDist2d(worst->first) < best->GetExactDist2d(worst->first)))
                best = healer;
        if (!best)
        {
            spare.erase(worst);
            continue;
        }
        cares[best->GetGUID()] = worst->first;
        worst->second += HealHealth;
    }

    // Whose mana bursts strikes all within ten yards for as much as it had, in five seconds: more than a hunter's whole health. The
    // places are twelve yards apart, but who stepped out of a shadow waits beside his own. (One stood nine yards from a marked
    // priest for the whole five seconds and died, 2026-12-27.) So the marked one and those around it make room.
    constexpr uint32 DetonateMana = 27819;
    constexpr float BurstYards = 13.0f;
    std::vector<Player*> marked;
    for (Member const& one : living)
        if (one.player->HasAura(DetonateMana))
            marked.push_back(one.player);
    auto crowd = [&](Player* member, float x, float y)
    {
        float cost = 0.0f;
        if (std::find(marked.begin(), marked.end(), member) != marked.end())
        {
            for (Member const& other : living)
                if (other.player != member)
                    cost += std::max(0.0f, BurstYards - other.player->GetExactDist2d(x, y));
        }
        else
            for (Player* other : marked)
                cost += std::max(0.0f, BurstYards - other->GetExactDist2d(x, y));
        return cost;
    };
    auto makeRoom = [&](Player* member)
    {
        float const here = crowd(member, member->GetPositionX(), member->GetPositionY());
        if (here <= 0.0f)
            return false;
        float best = here * 4.0f, bestX = 0.0f, bestY = 0.0f;
        for (float const yards : { 3.0f, 5.0f, 7.5f, 10.0f })
            for (uint8 i = 0; i < 16; ++i)
            {
                float const angle = float(M_PI) / 8.0f * float(i);
                float const x = member->GetPositionX() + yards * std::cos(angle), y = member->GetPositionY() + yards * std::sin(angle);
                if (std::hypot(x - MidX, y - MidY) > CasterRing + 6.0f || std::any_of(fissures.begin(), fissures.end(), [&](Creature* fissure)
                    { return fissure->GetExactDist2d(x, y) < 7.0f; }))
                    continue;
                if (float const cost = crowd(member, x, y) * 4.0f + yards; cost < best)
                    best = cost, bestX = x, bestY = y;
            }
        if (best >= here * 4.0f)
            return false;
        GoFightSpot(member, fight.walks, bestX, bestY, FloorZ, now);
        return true;
    };

    // A shadow under his keeper draws him off the middle, and the melee's places go with him, up to the healers'. (Seven yards off he
    // stood for four minutes: the ice leapt from the melee to the healers, 2026-12-28.) His keeper then takes him back: he stops ten yards
    // before it.
    float const backX = MidX - lich->GetPositionX(), backY = MidY - lich->GetPositionY(), offYards = std::hypot(backX, backY);
    fight.leadsBack = offYards > (fight.leadsBack ? 2.5f : 4.0f);

    // Whether servants of the first part still come. (Healers and casters went out to their places at once, towards six soldiers and
    // three weavers: four bursts within ten seconds and two wails, two healers dead at 14 of 15, 2026-12-29.)
    bool const gathers = getMSTimeDiff(fight.second, now) < GatherMs && (std::any_of(servants[Soldier].begin(), servants[Soldier].end(),
        [](Creature* servant) { return servant->GetExactDist2d(MidX, MidY) < 60.0f; }) || std::any_of(servants[Weaver].begin(), servants[Weaver].end(),
        [](Creature* servant) { return servant->GetExactDist2d(MidX, MidY) < 45.0f; }));
    uint32 inMiddle = 0;

    std::vector<Player*> shooters;
    for (Member const& one : living)
    {
        Player* const member = one.player;
        if (busy(member))
            continue;
        // Out of the shadow before anything else.
        bool leaves = false;
        for (Creature* fissure : fissures)
            if (float const yards = member->GetExactDist2d(fissure); yards < 6.5f)
            {
                float const angle = yards > 0.3f ? fissure->GetAngle(member) : std::atan2(member->GetPositionY() - MidY, member->GetPositionX() - MidX) + 1.6f;
                GoFightSpot(member, fight.walks, fissure->GetPositionX() + 8.0f * std::cos(angle), fissure->GetPositionY() + 8.0f * std::sin(angle), FloorZ, now);
                leaves = true;
                break;
            }
        if (leaves || (!marked.empty() && member != keeper && makeRoom(member)) || (member != keeper && keepAway(member, 7.0f)))
            continue;
        if (one.role == DungeonRole::Healer)
            if (auto const care = cares.find(member->GetGUID()); care != cares.end())
            {
                Spell const* spell = member->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                bool const mine = spell && spell->m_targets.GetUnitTargetGUID() == care->second->GetGUID();
                BotDriver::PauseAI(member, PauseMs);
                if (spell && !mine)
                    member->InterruptNonMeleeSpells(false);
                if (!mine)
                {
                    if (member->isMoving())
                        member->StopMoving();
                    BotDriver::CastFirst(member, care->second, { "holy shock", "swiftmend", "riptide", "power word: shield", "flash heal", "flash of light",
                        "lesser healing wave", "regrowth", "healing touch" });
                }
                continue;
            }
        float x = TankX, y = TankY, within = 2.5f;
        if (member == keeper && fight.leadsBack)
        {
            x = MidX + 10.0f * backX / offYards;
            y = MidY + 10.0f * backY / offYards;
            within = 1.0f;
        }
        Creature* const held = one.role == DungeonRole::Tank && member != keeper && member->GetVictim() ? member->GetVictim()->ToCreature() : nullptr;
        if (member != keeper)
        {
            auto const itr = fight.place.find(member->GetGUID());
            if (itr == fight.place.end() || (held && held != lich))
                continue;
            // The melee's places go with him, the others' stay.
            bool const with = itr->second.first < HealerRing - 1.0f;
            x = (with ? lich->GetPositionX() : MidX) + itr->second.first * std::cos(itr->second.second);
            y = (with ? lich->GetPositionY() : MidY) + itr->second.first * std::sin(itr->second.second);
            within = with ? 1.5f : 0.8f;
            if (gathers && !with)
            {
                ++inMiddle;
                float const angle = float(inMiddle) * 2.4f, yards = 1.6f * std::sqrt(float(inMiddle));
                x = MidX + yards * std::cos(angle);
                y = MidY + yards * std::sin(angle);
                within = 8.5f;
            }
            else if (!with && std::any_of(servants[Weaver].begin(), servants[Weaver].end(), [&](Creature* weaver)
                { return weaver->GetExactDist2d(x, y) < WeaverYards; }))
                within = 40.0f;    // (not yet: a weaver is there)
            for (Creature* fissure : fissures)
                if (std::hypot(fissure->GetPositionX() - x, fissure->GetPositionY() - y) < 7.0f)
                    within = 9.5f; // (it waits beside its place)
            if (!marked.empty() && crowd(member, x, y) > 0.0f)
                within = 40.0f;    // (nor back beside one that bursts)
        }
        if (member->GetExactDist2d(x, y) > within)
        {
            GoFightSpot(member, fight.walks, x, y, FloorZ, now);
            if (one.role != DungeonRole::Tank)
                continue;
        }
        if (one.role == DungeonRole::Healer)
            continue;
        if (member == keeper)
        {
            if (lich->GetVictim() != member)
                BotDriver::CastFirst(member, lich, { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" });
            attack(member, lich);
            continue;
        }
        bool const early = getMSTimeDiff(fight.second, now) < LeadMs || !threat;
        bool const much = threat > 0.0f && lich->GetThreatMgr().GetThreat(member) > threat * (one.melee ? 0.95f : 1.1f);
        if (one.melee)
        {
            if (early || much)
                hold(member);
            else
                attack(member, lich);
        }
        else if (much && BotDriver::IntendedTarget(member) == lich)
            hold(member);
        else
            shooters.push_back(member);
    }
    shoot(shooters, getMSTimeDiff(fight.second, now) < LeadMs || !threat ? nullptr : lich);
}
