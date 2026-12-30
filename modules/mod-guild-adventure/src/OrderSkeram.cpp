/*
 * The Prophet Skeram (Temple of Ahn'Qiraj) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_skeram.cpp): every 10 to 45 s he blinks to one of three places and forgets all threat. At 75, 50 and
 * 25 % of his health he makes two images of himself, and 2 s later each of the three stands at a place of its own, without
 * any threat. Each shocks whoever it is on (some 1350 every 1.2 s) until it stands beside a victim that fights it, and then
 * hits it for 1900. So an image that comes out where no tank is kills a caster in two seconds.
 *
 * Every 20 to 30 s each of them takes the mind of the player nearest to it but one for 20 s (True Fulfillment).
 *
 * What the raid does here: a tank waits at each of the three places and takes what comes out there, the fourth in the
 * middle, for one whose mind is taken; the others hit the weakest that a tank has, and none on which they would come
 * near its tank's threat; whose mind is taken is a sheep at once. Two healers stand up at each of the two side places: they lie
 * 7 yd above the middle, and nobody there sees the tank.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonNav.h"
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
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatManager.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <map>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 SkeramEntry = 15263;
    constexpr uint32 PauseMs = 450;
    constexpr uint32 LeaveMs = 1200;             // from the moment a tank has him until the others hit him
    constexpr float NextHit = 1500.0f;           // the threat of a member's next spell or blow
    constexpr uint32 TrueFulfillment = 785;
    constexpr float PostYards = 4.0f;            // how far from the middle of his place a tank waits, towards the raid
    constexpr float AtHimYards = 1.2f;           // and how near to him it stands when it has him
    constexpr uint32 LastHealth = 40000;         // what the raid does in three seconds: such a one is brought down, tank or not

    struct Place { float x, y, z; };
    // spell_target_position of his three blinks (8195, 4801, 20449); he stands at the first one.
    constexpr std::array<Place, 3> Places = { { { -8344.97f, 2081.36f, 125.65f }, { -8306.68f, 2060.84f, 133.06f }, { -8330.63f, 2123.14f, 133.06f } } };
    constexpr float MidX = -8323.0f, MidY = 2091.0f; // 24 to 35 yd from each

    bool CastOne(Player* caster, Unit* target, std::initializer_list<char const*> names)
    {
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(caster, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || caster->HasSpellCooldown(spell) || !caster->IsWithinCombatRange(target, info->GetMaxRange(info->IsPositive())) ||
                !caster->IsWithinLOSInMap(target))
                continue;
            // (An image that has gone past its tank: Mocking Blow failed for a second because he looked the other way.)
            if (caster != target && !caster->isMoving() && !caster->HasInArc(float(M_PI) * 0.9f, target))
                caster->SetFacingToObject(target);
            if (caster->CastSpell(target, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }
}

void OrderService::StepRaidSkeram(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.skeram;
    auto end = [&]()
    {
        for (auto const& nurses : fight.nurses)
            for (ObjectGuid const guid : { nurses.first, nurses.second })
                if (Player* healer = guid ? ObjectAccessor::FindConnectedPlayer(guid) : nullptr)
                    BotDriver::SetFocusHeal(healer, {});
        fight = {};
    };
    if (run.phase != 2 || lead->GetMapId() != 531 || lead->GetExactDist2d(MidX, MidY) > 120.0f)
    {
        if (fight.since)
            end();
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Creature*> foes;
    bool fights = false;
    std::list<Creature*> found;
    lead->GetCreatureListWithEntryInGrid(found, SkeramEntry, 120.0f);
    for (Creature* foe : found)
        if (foe->IsAlive() && foe->IsInCombat())
        {
            fights = true;
            // (Not while he makes his images: then nobody can touch them.)
            if (!foe->IsImmuneToPC())
                foes.push_back(foe);
        }
    if (!fights)
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the fight with The Prophet Skeram took {} s: {} times without a tank, {} taunts",
                getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.loose, fight.taunts);
            end();
        }
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);

    std::vector<Player*> tanks, dealers, healers, all;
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
        else if (role != DungeonRole::Healer)
            dealers.push_back(member);
        else
            healers.push_back(member);
    }
    if (tanks.empty())
        return;
    auto ready = [](Player* member)
        { return sGuildBotHolder.IsAIPlayed(member->GetGUID()) && !member->IsCharmed() && !member->HasUnitState(UNIT_STATE_CONTROLLED); };
    auto isTank = [&](Unit const* unit) { return std::find(tanks.begin(), tanks.end(), unit) != tanks.end(); };
    auto placeOf = [](Unit const* unit)
    {
        std::size_t best = 0;
        for (std::size_t i = 1; i < Places.size(); ++i)
            if (unit->GetExactDist2d(Places[i].x, Places[i].y) < unit->GetExactDist2d(Places[best].x, Places[best].y))
                best = i;
        return best;
    };
    if (!fight.since)
    {
        fight.since = now;
        LOG_INFO(ActivityLog, "activity: the raid fights The Prophet Skeram with a tank at each of his {} places ({} tanks)", Places.size(), tanks.size());
        // Where the healers of the side places stand: in sight of the whole place, not among the nearest to him (he takes the mind of
        // the second nearest), as near to the middle as that goes.
        Map* const map = lead->GetMap();
        for (std::size_t i = 1; i < Places.size(); ++i)
        {
            auto const& place = Places[i];
            float const dx = MidX - place.x, dy = MidY - place.y, away = std::hypot(dx, dy);
            Place const post{ place.x + PostYards * dx / away, place.y + PostYards * dy / away, place.z };
            std::vector<std::pair<float, Place>> spots;
            for (float reach : { 13.0f, 16.0f, 19.0f, 22.0f, 25.0f, 28.0f })
                for (uint32 step = 0; step < 24; ++step)
                {
                    float const angle = float(step) * float(M_PI) / 12.0f;
                    Place p{ post.x + reach * std::cos(angle), post.y + reach * std::sin(angle), 0.0f };
                    p.z = map->GetHeight(lead->GetPhaseMask(), p.x, p.y, place.z + 4.0f, true, 14.0f);
                    auto sees = [&](float x, float y, float z)
                    {
                        return map->isInLineOfSight(p.x, p.y, p.z + 2.0f, x, y, z + 2.0f, lead->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                            VMAP::ModelIgnoreFlags::Nothing);
                    };
                    if (p.z <= INVALID_HEIGHT || std::fabs(p.z - place.z) > 9.0f || !sees(post.x, post.y, post.z) || !sees(place.x, place.y, place.z))
                        continue;
                    spots.emplace_back(std::hypot(p.x - MidX, p.y - MidY) + 0.5f * reach - (sees(MidX, MidY, 126.0f) ? 15.0f : 0.0f), p);
                }
            std::sort(spots.begin(), spots.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
            auto& nurses = fight.nurses[i];
            for (auto const& [score, p] : spots)
            {
                float length = 0.0f;
                if (!sDungeonNav.FindWay(lead->GetMapId(), MidX, MidY, 126.0f, p.x, p.y, p.z, nullptr, &length, map) || length > 75.0f)
                    continue;
                nurses.x = p.x;
                nurses.y = p.y;
                nurses.z = p.z;
                nurses.there = true;
                break;
            }
            // (A paladin and another one: a strong heal for one and whatever the other has.)
            auto choose = [&](bool paladin) -> ObjectGuid
            {
                Player* best = nullptr;
                for (Player* healer : healers)
                    if ((healer->getClass() == CLASS_PALADIN) == paladin && !fight.IsNurse(healer->GetGUID()) &&
                        (!best || healer->GetExactDist2d(nurses.x, nurses.y) < best->GetExactDist2d(nurses.x, nurses.y)))
                        best = healer;
                return best ? best->GetGUID() : ObjectGuid::Empty;
            };
            if (nurses.there)
            {
                nurses.first = choose(true);
                nurses.second = choose(false);
            }
            LOG_INFO(ActivityLog, "activity: the healers of The Prophet Skeram's place ({:.0f}, {:.0f}): {} spots in sight of it, {} at ({:.0f}, {:.0f}, {:.0f})",
                place.x, place.y, spots.size(), nurses.there ? "two" : "nobody", nurses.x, nurses.y, nurses.z);
        }
    }

    // Who waits where. A tank that has one of them keeps the place it fights at; the others take the places left, each the
    // nearest free tank.
    auto holds = [&](Player* tank) { return std::any_of(foes.begin(), foes.end(), [&](Creature* foe) { return foe->GetVictim() == tank; }); };
    std::array<Player*, Places.size()> at{};
    for (Creature* foe : foes)
        if (Unit* victim = foe->GetVictim(); isTank(victim) && std::find(at.begin(), at.end(), victim) == at.end() && !at[placeOf(foe)])
            at[placeOf(foe)] = victim->ToPlayer();
    for (std::size_t i = 0; i < Places.size(); ++i)
        if (!at[i])
            for (Player* tank : tanks)
                if (tank->GetGUID() == fight.post[i] && ready(tank) && std::find(at.begin(), at.end(), tank) == at.end())
                    at[i] = tank;
    for (std::size_t i = 0; i < Places.size(); ++i)
        if (!at[i])
            for (Player* tank : tanks)
                if (ready(tank) && std::find(at.begin(), at.end(), tank) == at.end() &&
                    (!at[i] || tank->GetExactDist2d(Places[i].x, Places[i].y) < at[i]->GetExactDist2d(Places[i].x, Places[i].y)))
                    at[i] = tank;
    for (std::size_t i = 0; i < Places.size(); ++i)
        fight.post[i] = at[i] ? at[i]->GetGUID() : ObjectGuid::Empty;

    // What no tank has is taunted, first of all by the tank of its place.
    std::vector<Creature*> leave;
    std::map<Player*, Creature*> chase;
    for (Creature* foe : foes)
    {
        uint32& held = fight.held[foe->GetGUID()];
        if (isTank(foe->GetVictim()))
        {
            if (!held)
                held = now;
            if (getMSTimeDiff(held, now) < LeaveMs)
                leave.push_back(foe);
            continue;
        }
        if (held || !fight.seen.count(foe->GetGUID()))
        {
            ++fight.loose;
            float most = 0.0f;
            for (Player* tank : tanks)
                most = std::max(most, foe->GetThreatMgr().GetThreat(tank));
            sRunTrace.RaidEvent("skeram_loose", foe->GetVictim(), foe, 0, foe->GetVictim() ? uint32(foe->GetThreatMgr().GetThreat(foe->GetVictim())) : 0,
                uint32(most));
        }
        fight.seen.insert(foe->GetGUID());
        held = 0;
        std::vector<Player*> order;
        // (Who has one leaves it to the others: it would lose its own to the healers.)
        bool const urgent = foe->GetVictim() && foe->GetVictim()->HealthBelowPct(45);
        for (Player* tank : tanks)
            if (ready(tank) && (urgent || !holds(tank)))
                order.push_back(tank);
        Player* const own = at[placeOf(foe)];
        std::sort(order.begin(), order.end(), [&](Player* a, Player* b)
        {
            if (holds(a) != holds(b))
                return !holds(a);
            if ((a == own) != (b == own))
                return a == own;
            return a->GetExactDist2d(foe) < b->GetExactDist2d(foe);
        });
        bool taunted = false;
        for (Player* tank : order)
            if (CastOne(tank, foe, { "taunt", "hand of reckoning", "growl", "dark command", "mocking blow" }))
            {
                ++fight.taunts;
                taunted = true;
                BotDriver::Attack(tank, foe, false);
                sRunTrace.RaidEvent("skeram_taunt", tank, foe, 0, uint32(tank->GetExactDist2d(foe)), 0);
                break;
            }
        // (One taunt in six misses him. Its tank goes after it then and hits it, and shouts at it when it is beside it: it
        // stood at its place, and the image killed a healer 19 yd away, 2026-12-27.)
        for (Player* tank : order)
            if (!holds(tank) && !chase.count(tank) && tank->GetExactDist2d(foe) < 45.0f)
            {
                chase[tank] = foe;
                if (tank->GetPower(POWER_RAGE) < 200 && tank->getClass() == CLASS_WARRIOR)
                    CastOne(tank, tank, { "bloodrage" });
                if (!taunted && tank->GetExactDist(foe) < 9.0f && CastOne(tank, tank, { "challenging shout", "challenging roar" }))
                    sRunTrace.RaidEvent("skeram_taunt", tank, foe, 1, uint32(tank->GetExactDist2d(foe)), 0);
                break;
            }
        // (Three of four tanks had lost their minds within five seconds, and the raid stood and watched an image with 5 % of its
        // health left kill a warlock, 2026-12-27.)
        bool const tankComes = taunted || std::any_of(chase.begin(), chase.end(), [&](auto const& entry) { return entry.second == foe; });
        if (tankComes && foe->GetHealth() > LastHealth)
            leave.push_back(foe);
        // He throws an Earth Shock every 1.2 s at whom he is on, unless that one stands within his reach and hits him.
        if (Player* victim = foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr; victim && !isTank(victim) && ready(victim) &&
            victim->GetVictim() != foe && foe->IsWithinMeleeRange(victim))
        {
            victim->Attack(foe, true);
            if (!victim->isMoving() && !victim->HasInArc(float(M_PI), foe))
                victim->SetFacingToObject(foe);
            sRunTrace.RaidEvent("skeram_hits_back", victim, foe, 0, 0, 0);
        }
        // No taunt took hold: whom it is on gets out of its sight, or a paladin's hand does that. (He blinked with four mages' bolts in
        // the air, one tank's Taunt was used up, the other's shout missed him: a shock and a blow killed the first mage, 4438 of 3960
        // health in 0.3 s, a second and a half after he had turned to it. 2026-12-28)
        bool saved = false;
        if (Player* victim = foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr; victim && !isTank(victim) && ready(victim) && !taunted)
        {
            if (victim->IsNonMeleeSpellCast(false, false, true))
                victim->InterruptNonMeleeSpells(false);
            saved = CastOne(victim, victim, { "ice block", "divine shield", "deterrence", "fade", "evasion", "barkskin", "icebound fortitude" });
            if (!saved && !BotDriver::FightsInMelee(victim))
                for (Player* healer : all)
                    if (healer != victim && healer->getClass() == CLASS_PALADIN && ready(healer) && CastOne(healer, victim, { "hand of protection" }))
                    {
                        saved = true;
                        break;
                    }
            if (saved)
                sRunTrace.RaidEvent("skeram_saved", victim, foe, 0, 0, 0);
        }
        // Whom it is on until then: a priest's shield.
        constexpr uint32 WeakenedSoul = 6788;
        if (Player* victim = foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr; victim && !saved && !isTank(victim) && !victim->HasAura(WeakenedSoul))
            for (Player* healer : all)
                if (healer->getClass() == CLASS_PRIEST && ready(healer) && BotDriver::CouldCast(healer, victim, "power word: shield"))
                {
                    if (healer->IsNonMeleeSpellCast(false, false, true))
                        healer->InterruptNonMeleeSpells(false);
                    if (CastOne(healer, victim, { "power word: shield" }))
                        break;
                }
    }

    // The tanks: each at its place, what it has comes there with it. (One too many waits in the middle: beside another's
    // Skeram it is the next whose mind he takes.)
    auto go = [&](Player* tank, float x, float y, float level)
    {
        BotDriver::PauseAI(tank, PauseMs);
        uint32& sent = fight.moved[tank->GetGUID()];
        if (tank->isMoving() && sent && getMSTimeDiff(sent, now) < 1000)
            return;
        if (tank->IsMounted())
        {
            tank->Dismount();
            tank->RemoveAurasByType(SPELL_AURA_MOUNTED);
        }
        float const z = tank->GetMap()->GetHeight(tank->GetPhaseMask(), x, y, level + 4.0f, true, 12.0f);
        sent = now;
        if (z > INVALID_HEIGHT && !sGroundGuard.WouldCancel(tank, x, y, z))
            tank->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        else if (!WalkDungeonWay(tank, x, y, z > INVALID_HEIGHT ? z : level, true))
            sRunTrace.RaidNote(tank->GetGUID(), "move", "skeram_no_way", 0, x, y, level);
    };
    // Who has one stands right at him, nearer than anybody else: it is the second nearest whose mind he takes, and of eight
    // minds taken in one fight five were tanks' that stood 8 yd from him, 2026-12-27.
    auto closeUp = [&](Player* tank, Creature* own)
    {
        float const apart = tank->GetExactDist2d(own);
        if (apart <= AtHimYards + 0.6f || own->isMoving() || tank->IsNonMeleeSpellCast(false, false, true))
            return;
        float const share = AtHimYards / apart;
        go(tank, own->GetPositionX() + (tank->GetPositionX() - own->GetPositionX()) * share,
            own->GetPositionY() + (tank->GetPositionY() - own->GetPositionY()) * share, own->GetPositionZ());
    };
    for (Player* tank : tanks)
    {
        if (!ready(tank) || tank->IsFalling())
            continue;
        std::size_t const i = std::find(at.begin(), at.end(), tank) - at.begin();
        bool const spare = i == at.size(), has = holds(tank);
        float x = MidX, y = MidY;
        if (!spare)
        {
            float const dx = MidX - Places[i].x, dy = MidY - Places[i].y, away = std::hypot(dx, dy);
            x = Places[i].x + PostYards * dx / away;
            y = Places[i].y + PostYards * dy / away;
        }
        // (Its own one stays its target: it charged another tank's, and lost its own to the healers.)
        Creature* own = nullptr;
        if (has)
        {
            for (Creature* foe : foes)
                if (foe->GetVictim() == tank && (!own || foe->GetExactDist2d(tank) < own->GetExactDist2d(tank)))
                    own = foe;
            if (own && BotDriver::IntendedTarget(tank) != own)
                BotDriver::Attack(tank, own, false);
        }
        if (spare && has)
        {
            if (own)
                closeUp(tank, own);
            continue;
        }
        if (auto const found = chase.find(tank); found != chase.end() && !has)
        {
            if (BotDriver::IntendedTarget(tank) != found->second)
                BotDriver::Attack(tank, found->second, false);
            if (tank->GetExactDist2d(found->second) > 8.0f)
                go(tank, found->second->GetPositionX(), found->second->GetPositionY(), found->second->GetPositionZ());
            continue;
        }
        if (tank->GetExactDist2d(x, y) > (has ? 7.0f : spare ? 5.0f : 2.5f))
        {
            go(tank, x, y, spare ? 126.0f : Places[i].z);
            continue;
        }
        if (has)
        {
            if (own && own->GetExactDist2d(x, y) < 8.0f)
                closeUp(tank, own);
            continue;
        }
        // (Nothing here yet: it waits, and does not run after the one that is fought elsewhere.)
        if (tank->GetVictim())
            tank->AttackStop();
        if (tank->isMoving())
            tank->StopMoving();
        BotDriver::PauseAI(tank, PauseMs);
    }

    // The healers of the side places. (A tank stood at one of them with 38 % of its health for 35 seconds, twelve healers 30 yd away
    // in the middle: none of them saw it, 2026-12-28.)
    for (std::size_t i = 1; i < Places.size(); ++i)
    {
        auto& nurses = fight.nurses[i];
        if (!nurses.there)
            continue;
        for (ObjectGuid* const guid : { &nurses.first, &nurses.second })
        {
            Player* healer = *guid ? ObjectAccessor::FindConnectedPlayer(*guid) : nullptr;
            if (!healer || !healer->IsAlive() || healer->FindMap() != lead->FindMap())
            {
                // (Another one for who has died.)
                healer = nullptr;
                for (Player* other : healers)
                    if (ready(other) && !fight.IsNurse(other->GetGUID()) &&
                        (!healer || other->GetExactDist2d(nurses.x, nurses.y) < healer->GetExactDist2d(nurses.x, nurses.y)))
                        healer = other;
                *guid = healer ? healer->GetGUID() : ObjectGuid::Empty;
            }
            if (!healer || !ready(healer) || healer->IsFalling())
                continue;
            float const x = nurses.x + (guid == &nurses.first ? 0.8f : -0.8f), y = nurses.y;
            if (healer->GetExactDist2d(x, y) > 4.0f || std::fabs(healer->GetPositionZ() - nurses.z) > 4.0f)
            {
                go(healer, x, y, nurses.z);
                continue;
            }
            // (Its tank first while that has something on it; the others whom it sees when there is nothing to do.)
            bool const busyTank = at[i] && (holds(at[i]) || at[i]->HealthBelowPct(90)) && healer->IsWithinLOSInMap(at[i]);
            if (busyTank)
                BotDriver::SetFocusHeal(healer, { at[i]->GetGUID(), nurses.first, nurses.second });
            else
                BotDriver::SetFocusHeal(healer, {});
        }
    }

    // Whose mind is taken strikes three times as hard as ever: it is held at once, the cast under way broken off for it, and for all the
    // twenty seconds. Each kind of hold lasts half as long the second time, so the kinds take turns, and one that has to be cast is
    // begun so that it lands as the last one ends. (Between two holds a paladin's Exorcism killed a healer from full health with
    // 5557, 2026-12-28.)
    std::vector<Player*> busy;
    for (Player* taken : all)
    {
        Aura const* const mind = taken->GetAura(TrueFulfillment);
        if (!mind)
            continue;
        int32 held = 0;
        for (AuraType type : { SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_FEAR })
            for (AuraEffect const* effect : taken->GetAuraEffectsByType(type))
                held = std::max(held, effect->GetBase()->GetDuration());
        if (held && held >= mind->GetDuration())
            continue;
        uint32& next = fight.moved[taken->GetGUID()];
        if (next && int32(now - next) < 0)
            continue;
        static std::pair<uint8, char const*> const Holds[] = { { CLASS_PALADIN, "hammer of justice" }, { CLASS_MAGE, "polymorph" },
            { CLASS_WARLOCK, "fear" }, { CLASS_PALADIN, "repentance" }, { CLASS_ROGUE, "blind" }, { CLASS_HUNTER, "scatter shot" } };
        bool done = false;
        for (uint8 turn = 0; turn < 3 * std::size(Holds) && !done; ++turn)
        {
            auto const& [holderClass, name] = Holds[turn % std::size(Holds)];
            uint8 const level = turn / std::size(Holds);
            for (Player* member : all)
            {
                if (done || member->getClass() != holderClass || !ready(member) || !member->IsHostileTo(taken) ||
                    std::find(busy.begin(), busy.end(), member) != busy.end())
                    continue;
                uint32 const spell = BotDriver::SpellIdByName(member, name);
                SpellInfo const* const info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
                if (!info)
                    continue;
                DiminishingGroup const kind = GetDiminishingReturnsGroupForSpell(info, false);
                if ((kind == DIMINISHING_NONE ? 0 : uint8(taken->GetDiminishing(kind))) != level)
                    continue;
                int32 const casting = int32(info->CalcCastTime(member));
                if (held && (casting < 500 || held > casting + 250))
                    continue;
                // (It holds another one just now.)
                if (Spell const* cast = member->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && cast->m_targets.GetUnitTargetGUID().IsPlayer() &&
                    !cast->GetSpellInfo()->IsPositive())
                    continue;
                if (!BotDriver::CouldCast(member, taken, name))
                    continue;
                if (member->IsNonMeleeSpellCast(false, false, true))
                    member->InterruptNonMeleeSpells(false);
                BotDriver::PauseAI(member, 1900);
                if (member->isMoving())
                    member->StopMoving();
                member->SetFacingToObject(taken);
                if (member->CastSpell(taken, spell, false) == SPELL_CAST_OK)
                {
                    done = true;
                    busy.push_back(member);
                    next = now + 2000;
                    sRunTrace.RaidEvent("skeram_sheep", member, taken, spell, 0, 0);
                }
            }
        }
    }

    // Who does damage: the weakest one first (an image has a tenth to a half of his health), that a tank has and whose
    // tank is far enough ahead.
    std::vector<Creature*> order = foes;
    std::sort(order.begin(), order.end(), [](Creature* a, Creature* b) { return a->GetHealth() < b->GetHealth(); });
    for (Player* member : dealers)
    {
        if (!ready(member) || std::find(busy.begin(), busy.end(), member) != busy.end())
            continue;
        // (The Polymorph for a mind he took goes on: two mages broke off nine of them for want of a foe with a tank, and the
        // tank whose mind it was killed one of the two, 2026-12-26.)
        if (Spell const* cast = member->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && cast->m_targets.GetUnitTargetGUID().IsPlayer())
            continue;
        bool const inMelee = BotDriver::FightsInMelee(member);
        Creature* best = nullptr;
        // (Who hits back at the one that is on it, see above, stays at that one.)
        for (Creature* foe : foes)
            if (foe->GetVictim() == member && foe->IsWithinMeleeRange(member))
                best = foe;
        for (Creature* foe : order)
        {
            if (best)
                break;
            if (std::find(leave.begin(), leave.end(), foe) != leave.end() || !foe->GetVictim())
                continue;
            float const mine = foe->GetThreatMgr().GetThreat(member), his = foe->GetThreatMgr().GetThreat(foe->GetVictim());
            // (He turns to who has 110 % of his victim's threat in melee, 130 % from afar.)
            // (Whom no tank has, turns to whom he likes anyway.)
            if (isTank(foe->GetVictim()) && mine + NextHit > (inMelee ? 1.1f : 1.3f) * his && foe->GetHealth() > 6000)
                continue;
            if (!inMelee && (member->GetExactDist(foe) > 45.0f || !member->IsWithinLOSInMap(foe)))
                continue;
            best = foe;
            break;
        }
        Unit* target = BotDriver::IntendedTarget(member);
        if (!target)
            target = member->GetVictim();
        if (best)
        {
            if (target != best)
                BotDriver::Attack(member, best, !inMelee);
            continue;
        }
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        member->AttackStop();
        BotDriver::PauseAI(member, PauseMs);
    }
}
