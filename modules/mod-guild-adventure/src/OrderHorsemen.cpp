/*
 * The Four Horsemen (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What the fight does (boss_four_horsemen.cpp): when it begins each runs to a corner of the room. Thane Korth'azz and Baron
 * Rivendare then fight whoever holds them. Lady Blaumeux and Sir Zeliek stay where they are and shoot at the nearest player;
 * with nobody within 45 yards of one of them he hits the whole raid. Each marks everybody around him, 45 yards the Lady and the
 * Sir (every 15 s), 55 the other two (every 12 s): the third mark in a row costs 800 health, the fourth 2200, the fifth 6900.
 * It runs out after 25 seconds. The Thane's meteor (9000) is shared by all within 8 yards of his tank, the Lady puts a void
 * zone under her target.
 *
 * What the raid does here: one tank waits at the Thane's corner, one at the Baron's, two members where the Lady and the Sir
 * come by. The raid kills the Thane, the Baron, the Lady and the Sir one after the other. Nobody takes a fourth mark of the
 * same one when it can be helped: tanks, healers and the two in the middle take turns. While those who fight in melee let the
 * Thane's marks run out, four of the healers stand beside his tank for the meteor. The middle of the room is out of reach
 * of all four marks; from there the healers reach the two that keep the Lady and the Sir busy.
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
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, VoidZone = 16697;
    enum Rider : uint8 { Thane, Baron, Lady, Sir, Nobody };         // in the order the raid kills them
    constexpr std::array<uint32, 4> Entries{ 16064, 30549, 16065, 16063 };
    constexpr std::array<uint32, 4> Marks{ 28832, 28834, 28833, 28835 };

    struct Spot { float x, y; };
    constexpr Spot Hall{ 2566.0f, -2998.0f };                       // inside the door, out of their sight (ApproachPlaceOf)
    // On the raised round in the middle, out of the reach of all four marks. The two that keep the Lady and the Sir busy stand on it
    // too: from its foot, four yards lower, three of the five healers did not see them, and three of the warlocks died, 2026-12-27.
    constexpr Spot Middle{ 2527.0f, -2951.0f };
    constexpr Spot PullFrom{ 2541.0f, -2975.0f };
    constexpr std::array<Spot, 2> TankAt{ { { 2529.0f, -3030.0f }, { 2605.0f, -2957.0f } } };
    // The casters' and healers' places: at the Thane, the Baron, the Lady, the Sir.
    constexpr std::array<Spot, 4> Afar{ { { 2549.0f, -3011.0f }, { 2581.0f, -2971.0f }, { 2489.0f, -2967.0f }, { 2541.0f, -2913.0f } } };
    constexpr std::array<Spot, 2> SoakWait{ { { 2494.0f, -2981.0f }, { 2549.0f, -2918.0f } } };
    constexpr std::array<Spot, 2> SoakAt{ { { 2510.0f, -2951.9f }, { 2525.7f, -2936.7f } } };
    // Where the others that fight in melee wait while the Sir is the last one: his Holy Wrath reaches 45 yards and leaps on over
    // fifteen, and whoever goes to him from here has nobody within that when it comes into his reach.
    constexpr Spot SirWait{ 2489.0f, -2967.0f };
    constexpr float FloorZ = 241.4f;
    constexpr float VoidYards = 6.0f;
    constexpr uint8 MostMarks = 3;                                  // then its marks run out first
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 PlaceMs = 30 * IN_MILLISECONDS;
    constexpr uint32 LeadMs = 5 * IN_MILLISECONDS;

    float Yards(Player const* member, Spot const& spot) { return member->GetExactDist2d(spot.x, spot.y); }

    // Whether something else than the riders fights it.
    bool Beset(Player* member)
    {
        return std::any_of(member->getAttackers().begin(), member->getAttackers().end(), [](Unit const* foe)
        {
            return foe->IsAlive() && foe->IsCreature() && std::find(Entries.begin(), Entries.end(), foe->GetEntry()) == Entries.end();
        });
    }
}

// Sends a member to a place a fight's own step has chosen: straight over open floor, else along the dungeon's way.
void OrderService::GoFightSpot(Player* member, BotRuntime::DungeonRun::FightWalks& walks, float x, float y, float z, uint32 now)
{
    BotDriver::PauseAI(member, 450);
    auto& [sentX, sentY, sentAt] = walks[member->GetGUID()];
    if (member->isMoving() && sentAt && getMSTimeDiff(sentAt, now) < 1500 && std::hypot(sentX - x, sentY - y) < 1.0f)
        return;
    BotDriver::SetMountAllowed(member, false);
    if (!member->IsStandState())
        member->SetStandState(UNIT_STAND_STATE_STAND);
    if (member->IsNonMeleeSpellCast(false, false, true))
        member->InterruptNonMeleeSpells(false);
    sentX = x;
    sentY = y;
    sentAt = now;
    float const ground = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, z + 3.0f, true, 8.0f);
    float const at = ground > INVALID_HEIGHT ? ground : z;
    if (std::fabs(member->GetPositionZ() - at) < 3.0f && member->GetExactDist2d(x, y) < 40.0f && !sGroundGuard.WouldCancel(member, x, y, at))
        member->GetMotionMaster()->MovePoint(0, x, y, at, FORCED_MOVEMENT_RUN);
    else if (!WalkDungeonWay(member, x, y, at, true))
        sRunTrace.RaidNote(member->GetGUID(), "move", "fight_spot_no_way", 0, x, y, at);
}

// Before the pull. True while this step leads the raid.
bool OrderService::StepHorsemenPull(Player* leader, BotRuntime& rt, std::vector<Player*> const& group)
{
    auto& fight = rt.dungeon.horsemen;
    if (fight.goAt)
    {
        rt.why = "In Naxxramas: the raid takes its places for the Four Horsemen";
        return true;
    }
    Creature* thane = leader->FindNearestCreature(Entries[Thane], 150.0f, true);
    if (!thane || thane->IsInCombat() || leader->IsInCombat() ||
        std::any_of(group.begin(), group.end(), [](Player* member) { return !member->IsAlive() || Beset(member); }))
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.gatherAt)
        fight.gatherAt = now;
    std::string who;
    uint32 const count = AskFullRest(leader, group, Hall.x, Hall.y, 20.0f, who);
    if (count && getMSTimeDiff(fight.gatherAt, now) < RestMs)
    {
        rt.why = Acore::StringFormat("In Naxxramas: the raid rests before the Four Horsemen ({} not ready: {})", count, who);
        return true;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(leader->GetGUID());
    if (!guild)
        return false;
    std::vector<Player*> tanks, healers, casters;
    for (Player* member : group)
    {
        if (!sGuildBotHolder.IsAIPlayed(member->GetGUID()))
            continue;
        GuildBot const* bot = guild->FindMember(member->GetGUID());
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
        if (role == DungeonRole::Tank && member != leader)
            tanks.push_back(member);
        else if (role == DungeonRole::Healer)
            healers.push_back(member);
        else if (role != DungeonRole::Tank && !BotDriver::FightsInMelee(member))
            casters.push_back(member);
    }
    if (tanks.size() < 2 || casters.size() < 4)
        return false;
    std::sort(healers.begin(), healers.end(), [](Player* a, Player* b) { return a->getClass() < b->getClass(); });
    std::sort(casters.begin(), casters.end(), [](Player* a, Player* b)
    {
        bool const warlock = a->getClass() == CLASS_WARLOCK, other = b->getClass() == CLASS_WARLOCK;
        return warlock != other ? warlock : a->GetMaxHealth() > b->GetMaxHealth();
    });
    fight = {};
    fight.relief = { tanks[0]->GetGUID(), tanks[1]->GetGUID() };
    for (uint8 i = 0; i < 4; ++i)
        fight.soakers[casters[i]->GetGUID()] = i % 2;
    fight.soaker = { casters[0]->GetGUID(), casters[1]->GetGUID() };
    for (std::size_t i = 0; i < healers.size(); ++i)
        fight.healsAt[healers[i]->GetGUID()] = std::array<uint8, 3>{ Thane, Nobody, Baron }[i % 3];
    fight.goAt = now;
    LOG_INFO(ActivityLog, "activity: {}'s raid takes its places for the Four Horsemen in Naxxramas: {} at the Thane's corner, {} at the Baron's, {} and {} for the Lady and the Sir{}",
        leader->GetName(), tanks[0]->GetName(), tanks[1]->GetName(), casters[0]->GetName(), casters[1]->GetName(),
        count ? Acore::StringFormat(" ({} not ready: {})", count, who) : "");
    return true;
}

void OrderService::StepRaidHorsemen(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.horsemen;
    if (!fight.goAt)
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    struct Member { Player* player; DungeonRole role; bool melee; };
    std::vector<Player*> all;
    std::vector<Member> living;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
        if (!member->IsAlive() || member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        living.push_back({ member, role, role != DungeonRole::Healer && BotDriver::FightsInMelee(member) });
    }
    std::array<Creature*, 4> riders{};
    bool engaged = false;
    uint8 first = Nobody;                                           // whom the raid kills now
    if (lead->GetMapId() == NaxxMap)
        for (uint8 i = 0; i < 4; ++i)
        {
            riders[i] = lead->FindNearestCreature(Entries[i], 200.0f, true);
            engaged = engaged || (riders[i] && riders[i]->IsInCombat());
            if (riders[i] && first == Nobody)
                first = i;
        }
    if (engaged)
        fight.engagedAt = now;
    // (A patrol at one of them before the pull: that comes first. The leader fetched the riders while four of a patrol killed a warrior
    // behind the raid, 2026-12-28.)
    auto const beset = engaged || fight.engagedAt ? living.end() : std::find_if(living.begin(), living.end(), [](Member const& one) { return Beset(one.player); });
    if (beset != living.end())
        LOG_INFO(ActivityLog, "activity: {}'s raid puts the Four Horsemen off: {} is attacked", lead->GetName(), beset->player->GetName());
    if (beset != living.end() || first == Nobody || living.empty() || run.boss >= run.order.size() || (fight.engagedAt && getMSTimeDiff(fight.engagedAt, now) > 4000) ||
        (!fight.engagedAt && getMSTimeDiff(fight.goAt, now) > 90 * IN_MILLISECONDS))
    {
        LOG_INFO(ActivityLog, "activity: the fight with the Four Horsemen {} after {} s", first == Nobody ? "is won" : "ends", getMSTimeDiff(fight.goAt, now) / IN_MILLISECONDS);
        for (Player* member : all)
        {
            BotDriver::SetCombatStrategy(member, "naxx", true);
            BotDriver::SetMountAllowed(member, true);
            BotDriver::SetFocusHeal(member, {});
        }
        fight = {};
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    bool const often = !fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 3000;
    if (often)
    {
        fight.strategyAt = now;
        for (Member const& one : living)
        {
            BotDriver::SetCombatStrategy(one.player, "naxx", false);
            BotDriver::SetMountAllowed(one.player, false);
        }
    }
    auto go = [&](Player* member, Spot const& to) { GoFightSpot(member, fight.sent, to.x, to.y, FloorZ + 2.0f, now); };
    auto livingMember = [&](ObjectGuid const& guid) -> Player*
    {
        for (Member const& one : living)
            if (one.player->GetGUID() == guid)
                return one.player;
        return nullptr;
    };

    // 1. The places before the pull; then the leader fetches them.
    if (!engaged)
    {
        uint32 away = 0;
        for (uint8 i = 0; i < 2; ++i)
        {
            if (Player* tank = livingMember(fight.relief[i]); tank && Yards(tank, TankAt[i]) > 3.0f)
                ++away, go(tank, TankAt[i]);
            if (Player* soaker = livingMember(fight.soaker[i]); soaker && Yards(soaker, SoakWait[i]) > 3.0f)
                ++away, go(soaker, SoakWait[i]);
        }
        // (A second one at the Thane's corner: two Taunts of the first missed, and he stood with the Baron for twenty seconds, 2026-12-29.)
        for (Member const& one : living)
            if (one.role == DungeonRole::Tank && one.player != lead && one.player->GetGUID() != fight.relief[0] && one.player->GetGUID() != fight.relief[1] &&
                Yards(one.player, TankAt[Thane]) > 4.0f)
                ++away, go(one.player, { TankAt[Thane].x + 2.5f, TankAt[Thane].y + 2.5f });
        if (away && getMSTimeDiff(fight.goAt, now) < PlaceMs)
            return;
        Creature* nearest = nullptr;
        for (Creature* rider : riders)
            if (rider && (!nearest || lead->GetExactDist2d(rider) < lead->GetExactDist2d(nearest)))
                nearest = rider;
        if (!BotDriver::CastFirst(lead, nearest, { "taunt", "heroic throw", "hand of reckoning", "growl", "dark command", "shoot", "throw" }))
            go(lead, Yards(lead, PullFrom) > 2.0f && getMSTimeDiff(fight.goAt, now) < PlaceMs + 15 * IN_MILLISECONDS ? PullFrom :
                Spot{ nearest->GetPositionX(), nearest->GetPositionY() });
        return;
    }
    if (!fight.pulledAt)
    {
        fight.pulledAt = now;
        LOG_INFO(ActivityLog, "activity: {}'s raid fights the Four Horsemen", lead->GetName());
    }
    for (uint8 i = 0; i < 4; ++i)
        if (riders[i] && !fight.stoodAt[i] && riders[i]->HasReactState(REACT_AGGRESSIVE))
            fight.stoodAt[i] = now;

    std::list<Creature*> zones;
    lead->GetCreatureListWithEntryInGrid(zones, VoidZone, 200.0f);
    auto fouled = [&](float x, float y, float yards)
    {
        return std::any_of(zones.begin(), zones.end(), [&](Creature* zone) { return zone->IsAlive() && zone->GetExactDist2d(x, y) < yards; });
    };
    // The place itself, or the nearest one round it without a void zone.
    auto clear = [&](Spot const& spot, Rider only = Nobody)
    {
        if (!fouled(spot.x, spot.y, VoidYards))
            return spot;
        for (float yards = 5.0f; yards < 20.0f; yards += 4.0f)
            for (uint8 step = 0; step < 12; ++step)
            {
                float const angle = float(step) * float(M_PI) / 6.0f;
                Spot const other{ spot.x + yards * std::cos(angle), spot.y + yards * std::sin(angle) };
                if (fouled(other.x, other.y, VoidYards))
                    continue;
                if (only != Nobody && ((riders[only] && riders[only]->GetExactDist2d(other.x, other.y) > 43.5f) ||
                    (riders[only == Lady ? Sir : Lady] && riders[only == Lady ? Sir : Lady]->GetExactDist2d(other.x, other.y) < 47.0f)))
                    continue;
                return other;
            }
        return spot;
    };
    auto fan = [](Spot spot, uint32 place, float most)
    {
        float const angle = float(place) * 2.4f, yards = std::min(0.8f + 0.3f * float(place), most);
        spot.x += yards * std::cos(angle);
        spot.y += yards * std::sin(angle);
        return spot;
    };
    auto marks = [](Player const* member, uint8 rider) { return rider < 4 ? uint32(member->GetAuraCount(Marks[rider])) : 0u; };
    auto hold = [&](Player* member)
    {
        member->AttackStop();
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        BotDriver::PauseAI(member, 450);
    };
    // The four sturdiest that fight in melee take a fourth mark of the Thane: they share the next meteor while the others leave and the
    // healers that share the one after it are on their way. (His tank took one or two alone in every fight of more than one round,
    // 4400 to 6400 health each, and died of one in n26, 2026-12-29.)
    std::vector<Player*> sturdy;
    if (riders[Thane])
    {
        for (Member const& one : living)
            if (one.role == DungeonRole::None && one.melee)
                sturdy.push_back(one.player);
        std::sort(sturdy.begin(), sturdy.end(), [](Player* a, Player* b)
        {
            return a->GetMaxHealth() != b->GetMaxHealth() ? a->GetMaxHealth() > b->GetMaxHealth() : a->GetGUID() < b->GetGUID();
        });
        if (sturdy.size() > 4)
            sturdy.resize(4);
    }
    // Whose marks each one lets run out.
    for (Member const& one : living)
    {
        uint8& avoids = fight.avoids[one.player->GetGUID()];
        for (uint8 i = 0; i < 4; ++i)
        {
            uint32 const count = marks(one.player, i);
            // (He loses a quarter of his health from one mark to the next. At 26 % all went at their third, his tank stood alone under the
            // meteor and died of it and of its fifth mark, 2026-12-29.)
            bool const nearlyDead = riders[i] && riders[i]->GetHealthPct() < 35.0f;
            bool const stays = i == Thane && one.player->GetHealthPct() > 65.0f &&
                std::find(sturdy.begin(), sturdy.end(), one.player) != sturdy.end();
            if (count >= uint32(MostMarks + (nearlyDead || stays ? 1 : 0)))
                avoids |= uint8(1 << i);
            else if (!count || (nearlyDead && count < uint32(MostMarks + 1)))
                avoids &= uint8(~(1 << i));
        }
    }
    auto avoids = [&](Player* member, uint8 rider) { return (fight.avoids[member->GetGUID()] & (1 << rider)) != 0; };

    // Whether the Thane's tank has company for the meteor: no more from when the first of the swords leaves until five are back.
    if (riders[Thane])
    {
        uint32 beside = 0;
        bool leaves = false;
        for (Member const& one : living)
            if (one.role == DungeonRole::None && one.melee)
            {
                beside += one.player->GetExactDist2d(riders[Thane]) < 9.0f ? 1 : 0;
                leaves = leaves || avoids(one.player, Thane);
            }
        fight.swordsAway = leaves || (fight.swordsAway && beside < 5);
    }

    // 2. The tanks of the Thane and the Baron.
    std::array<Player*, 2> holder{};
    for (Member const& one : living)
        if (one.role == DungeonRole::Tank)
            for (uint8 i = 0; i < 2; ++i)
                if (riders[i] && riders[i]->GetVictim() == one.player)
                    holder[i] = one.player;
    // Who has him at the other one's corner does not hold him: the tank that waits at his own takes him over. The Baron stood a
    // minute with the Thane and the raid had the marks of both, 2026-12-27.
    for (uint8 i = 0; i < 2; ++i)
        if (holder[i] && riders[0] && riders[1] && Yards(holder[i], TankAt[i]) > Yards(holder[i], TankAt[1 - i]))
            holder[i] = nullptr;
    for (uint8 i = 0; i < 2; ++i)
    {
        Player* relief = livingMember(fight.relief[i]);
        if (!riders[i] || (relief && relief == holder[i]))
            relief = nullptr;
        // (A Taunt can miss. The Mocking Blow after it holds him for six seconds only, then he goes back to the one before: whoever took
        // him takes him again, it stands beside him, and no other tank from the far corner. 2026-12-29.)
        if (Player* taker = riders[i] ? livingMember(fight.taker[i]) : nullptr; taker && taker != holder[i] && taker != holder[1 - i] &&
            getMSTimeDiff(fight.takenAt[i], now) < 25 * IN_MILLISECONDS && marks(taker, i) < MostMarks)
            relief = taker;
        if (!relief && riders[i] && (!holder[i] || marks(holder[i], i) >= MostMarks - 1))
            for (Member const& one : living)
                if (one.role == DungeonRole::Tank && one.player != holder[0] && one.player != holder[1] && one.player->GetGUID() != fight.relief[1 - i] &&
                    (!relief || marks(one.player, i) < marks(relief, i)))
                    relief = one.player;
        fight.relief[i] = relief ? relief->GetGUID() : ObjectGuid::Empty;
    }
    // 3. Who keeps the Lady and the Sir busy.
    for (uint8 i = 0; i < 2; ++i)
    {
        uint8 const rider = uint8(Lady + i);
        Player* present = livingMember(fight.soaker[i]);
        Player* coming = livingMember(fight.coming[i]);
        if (!riders[rider] || (present && !avoids(present, rider)))
        {
            fight.coming[i] = ObjectGuid::Empty;
            continue;
        }
        if (coming && avoids(coming, rider))
            coming = nullptr;
        if (coming)
        {
            // The one goes when the other is there: with both on their way nobody stood near enough for four seconds, and the Lady
            // and the Sir hit all forty, 2026-12-27. And the other is there when it stands: one that had stopped 43.7 yd from the Sir never
            // counted, the one before it stayed for a fifth mark and died of it, 2026-12-28. (They strike as far as 45 yd.)
            if (!present || coming->GetExactDist2d(riders[rider]) < 44.5f)
            {
                fight.soaker[i] = coming->GetGUID();
                fight.coming[i] = ObjectGuid::Empty;
            }
            continue;
        }
        Player* next = nullptr;
        for (auto const& [guid, side] : fight.soakers)
            if (Player* member = livingMember(guid); member && member != present && guid != fight.soaker[1 - i] && guid != fight.coming[1 - i] && !avoids(member, rider) &&
                (!next || marks(member, rider) < marks(next, rider) || (marks(member, rider) == marks(next, rider) && side == i)))
                next = member;
        if (!next && !present)
            for (Member const& one : living)
                if (one.role == DungeonRole::None && !one.melee && !avoids(one.player, rider) && one.player->GetGUID() != fight.soaker[1 - i] &&
                    one.player->GetGUID() != fight.coming[1 - i])
                {
                    next = one.player;
                    fight.soakers[next->GetGUID()] = i;
                    break;
                }
        if (next)
            (present ? fight.coming : fight.soaker)[i] = next->GetGUID();
    }
    // Who strikes the Sir from beside him: four at most, his tanks first. His Holy Wrath leaps to ten that stand together, each
    // time for half as much again: 900 for the first, 18900 for the tenth. (Ten died of two of them, 2026-12-27.)
    std::vector<ObjectGuid> besideSir;
    for (bool tanks : { true, false })
        for (Member const& one : living)
            if (one.melee && (one.role == DungeonRole::Tank) == tanks && besideSir.size() < 4 && !avoids(one.player, Sir))
                besideSir.push_back(one.player->GetGUID());
    // It begins with whoever is nearest to him: the four go first and alone, everybody else when one of them stands there. (The casters
    // ran past his corner ten yards ahead of the tanks, one of them was the nearest, and the wrath killed four of the ten behind; and it
    // began with a tank on its way and killed four of the six swords that ran behind it, 2026-12-29.)
    if (riders[Sir] && std::any_of(living.begin(), living.end(), [&](Member const& one)
        { return one.melee && one.player->GetExactDist2d(riders[Sir]) < 8.0f && std::find(besideSir.begin(), besideSir.end(), one.player->GetGUID()) != besideSir.end(); }))
        fight.sirHeldAt = now;
    bool const sirHeld = (fight.sirHeldAt && getMSTimeDiff(fight.sirHeldAt, now) < 1500) ||
        std::none_of(living.begin(), living.end(), [](Member const& one) { return one.melee; });

    // 4. The healers: some with the raid, some with the other tank, the rest in the middle.
    std::array<uint32, 5> healers{}, wanted{};
    wanted[first] = first == Sir && !sirHeld ? 0 : 5;
    if (first == Thane && riders[Baron])
        wanted[Thane] = 4, wanted[Baron] = 3;
    // Who has the marks of the Lady goes on to the Sir, and healers with it. (Two tanks went to him while all twelve healers were with
    // the raid and in the middle, 57 yd away, and one of them died of eight Holy Bolts, 2026-12-28.)
    if (first == Lady && riders[Sir] && sirHeld && std::any_of(living.begin(), living.end(), [&](Member const& one)
        { return one.role != DungeonRole::Healer && avoids(one.player, Lady) && !avoids(one.player, Sir) && !fight.soakers.count(one.player->GetGUID()); }))
        wanted[Sir] = 3;
    for (Member const& one : living)
        if (one.role == DungeonRole::Healer)
        {
            uint8& at = fight.healsAt.emplace(one.player->GetGUID(), uint8(Nobody)).first->second;
            if (at != Nobody && (!riders[at] || !wanted[at] || avoids(one.player, at) || healers[at] >= wanted[at]))
                at = Nobody;
            ++healers[at];
        }
    for (uint8 i = 0; i < 4; ++i)
        while (riders[i] && healers[i] < wanted[i] && healers[Nobody] > 2)
        {
            Player* best = nullptr;
            for (Member const& one : living)
                if (one.role == DungeonRole::Healer && fight.healsAt[one.player->GetGUID()] == Nobody && !avoids(one.player, i) &&
                    (!best || marks(one.player, i) < marks(best, i)))
                    best = one.player;
            if (!best)
                break;
            fight.healsAt[best->GetGUID()] = i;
            ++healers[i];
            --healers[Nobody];
        }

    bool const sirHealed = first == Sir || std::count_if(living.begin(), living.end(), [&](Member const& one)
        { return one.role == DungeonRole::Healer && (sirHeld ? fight.healsAt[one.player->GetGUID()] == Sir && Yards(one.player, Afar[Sir]) < 12.0f :
            !avoids(one.player, Sir) && fight.healsAt[one.player->GetGUID()] == Nobody); }) >= 2;

    uint32 place = 0;
    for (Member const& one : living)
    {
        ++place;
        Player* const member = one.player;
        if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->IsCharmed())
            continue;
        ObjectGuid const guid = member->GetGUID();
        bool const inVoid = fouled(member->GetPositionX(), member->GetPositionY(), VoidYards - 1.0f);
        if (one.role == DungeonRole::Healer)
        {
            uint8 const at = fight.healsAt[guid];
            Spot const to = clear(fan(at == Nobody ? Middle : at == Thane && fight.swordsAway ? TankAt[Thane] : Afar[at], place % 12, 4.0f));
            if (Yards(member, to) > 3.5f || inVoid)
                go(member, to);
            if (often)
            {
                std::list<ObjectGuid> patients;
                for (Member const& other : living)
                    if (other.player->GetExactDist2d(to.x, to.y) < 42.0f)
                        patients.push_back(other.player->GetGUID());
                BotDriver::SetFocusHeal(member, patients);
            }
            continue;
        }
        if (guid == fight.soaker[0] || guid == fight.soaker[1] || guid == fight.coming[0] || guid == fight.coming[1])
        {
            uint8 const i = guid == fight.soaker[0] || guid == fight.coming[0] ? 0 : 1;
            if (riders[Lady + i])
            {
                Spot const to = clear(SoakAt[i], Rider(Lady + i));
                if (Yards(member, to) > 1.0f || inVoid)
                    go(member, to);
                else
                    BotDriver::DropTarget(member);
                continue;
            }
        }
        else if (fight.soakers.count(guid) && (riders[Lady] || riders[Sir]) && first < Lady)
        {
            // (Its turn comes again: until then in the middle, where its marks run out.)
            Spot const to = clear(fan(Middle, place % 12, 4.0f));
            if (Yards(member, to) > 3.5f || inVoid)
                go(member, to);
            else
                BotDriver::DropTarget(member);
            continue;
        }
        if (one.role == DungeonRole::Tank && first < Lady)
        {
            bool busy = false;
            for (uint8 i = 0; i < 2 && !busy; ++i)
            {
                bool const relief = guid == fight.relief[i];
                if (!riders[i] || (holder[i] != member && !relief))
                    continue;
                busy = true;
                Spot const to = clear(TankAt[i]);
                bool const takes = relief && fight.stoodAt[i] && (!holder[i] || marks(holder[i], i) >= MostMarks);
                if (takes && member->GetExactDist2d(riders[i]) < 28.0f &&
                    (BotDriver::CastFirst(member, riders[i], { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" }) ||
                    (member->GetExactDist2d(riders[i]) < 8.0f && BotDriver::CastFirst(member, member, { "challenging shout" }))))
                {
                    if (fight.taker[i] != guid || getMSTimeDiff(fight.takenAt[i], now) > 60 * IN_MILLISECONDS)
                        fight.takenAt[i] = now;
                    fight.taker[i] = guid;
                    sRunTrace.RaidEvent("horsemen_taunt", member, riders[i], 0, i, holder[i] ? marks(holder[i], i) : 0);
                }
                if (takes && riders[i]->GetVictim() != member && member->GetExactDist2d(riders[i]) >= 26.0f)
                {
                    // He is too far away for a taunt: his tank fetches him.
                    float const off = member->GetExactDist2d(riders[i]), share = (off - 22.0f) / off;
                    go(member, clear({ member->GetPositionX() + (riders[i]->GetPositionX() - member->GetPositionX()) * share,
                        member->GetPositionY() + (riders[i]->GetPositionY() - member->GetPositionY()) * share }));
                    continue;
                }
                if (Yards(member, to) > 4.0f || inVoid)
                {
                    go(member, to);
                    continue;
                }
                if (!relief || takes || !holder[i])
                    BotDriver::Attack(member, riders[i], false);
                else
                    BotDriver::DropTarget(member);
            }
            if (!busy && riders[Thane] && !holder[Thane] && getMSTimeDiff(fight.pulledAt, now) < 20 * IN_MILLISECONDS && Yards(member, TankAt[Thane]) < 30.0f)
            {
                // The second one there: when the first one's Taunt has missed.
                Player* const other = livingMember(fight.relief[Thane]);
                if (fight.stoodAt[Thane] && (!other || (other->HasSpellCooldown(355) && riders[Thane]->GetVictim() != other)) && member->GetExactDist2d(riders[Thane]) < 28.0f &&
                    BotDriver::CastFirst(member, riders[Thane], { "taunt", "hand of reckoning", "growl", "dark command" }))
                    sRunTrace.RaidEvent("horsemen_taunt", member, riders[Thane], 0, Thane, 9);
                BotDriver::PauseAI(member, 450);
                continue;
            }
            if (!busy)
            {
                Spot const to = clear(fan(Middle, place % 12, 4.0f));
                if (Yards(member, to) > 3.5f || inVoid)
                    go(member, to);
                else
                    BotDriver::DropTarget(member);
            }
            continue;
        }
        // 5. Everybody else on the first of them whose marks it can take.
        uint8 target = Nobody;
        for (uint8 i = 0; i < 4 && target == Nobody; ++i)
            if (riders[i] && !avoids(member, i))
                target = i;
        bool const strikesSir = std::find(besideSir.begin(), besideSir.end(), guid) != besideSir.end();
        if (target == Sir && (one.melee ? !strikesSir || (!sirHeld && !sirHealed) : !sirHeld || !sirHealed))
            target = Nobody;
        if (target == Nobody)
        {
            Spot const to = clear(fan(first == Sir && one.melee ? SirWait : Middle, place % 12, 4.0f));
            if (Yards(member, to) > 3.5f || inVoid)
                go(member, to);
            else
                BotDriver::DropTarget(member);
            continue;
        }
        Creature* const rider = riders[target];
        Spot to = clear(fan(Afar[target], place % 14, 5.0f));
        Unit* const victim = rider->GetVictim();
        bool const stands = fight.stoodAt[target] && getMSTimeDiff(fight.stoodAt[target], now) > LeadMs && rider->GetExactDist2d(Afar[target].x, Afar[target].y) < 40.0f;
        if (one.melee && stands)
        {
            // Beside him, within 8 yards of his tank (the meteor), the half on either side.
            float const ahead = victim ? rider->GetAngle(victim) : rider->GetOrientation();
            float const angle = target < Lady ? ahead + (place % 2 ? 1.0f : -1.0f) * (0.7f + 0.12f * float(place % 7)) : float(place) * 0.55f;
            float const yards = std::max(1.0f, rider->GetMeleeRange(member) - 1.5f);
            to = clear({ rider->GetPositionX() + yards * std::cos(angle), rider->GetPositionY() + yards * std::sin(angle) });
        }
        if (Yards(member, to) > (one.melee ? 3.0f : 4.0f) || inVoid)
        {
            go(member, to);
            continue;
        }
        float const top = target < Lady && victim ? rider->GetThreatMgr().GetThreat(victim) : 0.0f;
        if (!stands || (target < Lady && (!holder[target] || rider->GetThreatMgr().GetThreat(member) > top * (one.melee ? 0.95f : 1.15f))))
        {
            hold(member);
            continue;
        }
        if (BotDriver::IntendedTarget(member) != rider || (one.melee && member->GetVictim() != rider))
            BotDriver::Attack(member, rider, false);
    }
}
