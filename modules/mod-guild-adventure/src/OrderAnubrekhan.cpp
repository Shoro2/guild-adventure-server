/*
 * Anub'Rekhan's Locust Swarm (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_anubrekhan.cpp): 70 to 120 s into the fight and every 90 s from then on he casts for three seconds and is
 * then for 16 s in a swarm that bites everybody within 25 yd of him every two seconds, each bite worse than the one before,
 * and silences. He is slower than a running player meanwhile (his 10 yd a second less 40 %).
 *
 * What the raid does here: whoever he is after leads him out of the middle of the room, away from the others, and then along
 * the round of the room, some 28 yd ahead of him, so that the swarm does not reach it. The hunters' Aspect of the Pack makes
 * that possible: at a player's own pace he cuts the round short and is 20 yd behind, where the swarm bites, and near enough
 * to strike and daze (the tank was at a quarter of its health, 2026-12-28). All others go from the cast on to the
 * nearest place that is out of the swarm's reach and not on that way, and not past him; a healer to one from which it reaches
 * the tank. They change the place only when he comes near it.
 *
 * Before, this was left to mod-playerbots' rule, which has the main tank lead him along the rim and sends everybody else to the
 * middle, another tank that holds him as well: it ran to and fro between him and the middle, he stood in the middle of the room for the
 * whole swarm, and no place within 20 yd of the middle was out of his reach (40 members in the swarm, one died, 2026-12-27).
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 AnubEntry = 15956, LocustSwarm = 28785, AspectOfThePack = 13159;
    constexpr float RoomX = 3272.0f, RoomY = -3476.0f, FloorZ = 287.1f;
    constexpr float RimZ = 293.0f;               // whom his Impale threw onto the rim jumps down first (StepRaidBursts)
    constexpr float SwarmYards = 31.0f;          // 25 yd, the size of who is bitten, and a step
    constexpr float TankYards = 28.0f;           // he comes to where his tank is
    constexpr float RoundYards = 44.0f;          // the round his tank leads him on: the floor is level to 50 yd from the middle
    constexpr uint8 RoundPoints = 16;
    constexpr float LeadYards = 32.0f;           // farther ahead of him his tank waits
    constexpr float HealYards = 37.0f;
    constexpr float Rings[] = { 0.0f, 5.0f, 10.0f, 15.0f, 20.0f, 25.0f, 30.0f, 35.0f, 40.0f };

    // From the way a to b to the point p.
    float FromWay(float ax, float ay, float bx, float by, float px, float py)
    {
        float const dx = bx - ax, dy = by - ay, square = dx * dx + dy * dy;
        float const share = square > 0.0f ? std::clamp(((px - ax) * dx + (py - ay) * dy) / square, 0.0f, 1.0f) : 0.0f;
        return std::hypot(px - ax - share * dx, py - ay - share * dy);
    }

    // A hunter's own Aspect of the Pack on, or off again.
    void SetPack(Player* member, bool on)
    {
        if (member->getClass() != CLASS_HUNTER || member->IsCharmed() || member->HasAura(AspectOfThePack, member->GetGUID()) == on)
            return;
        if (on)
            BotDriver::CastFirst(member, member, { "aspect of the pack" });
        else
            BotDriver::CastFirst(member, member, { "aspect of the dragonhawk", "aspect of the hawk" });
    }

    std::pair<float, float> RoundPoint(uint8 index)
    {
        float const angle = 2.0f * float(M_PI) / float(RoundPoints) * float(index % RoundPoints);
        return { RoomX + RoundYards * std::cos(angle), RoomY + RoundYards * std::sin(angle) };
    }
}

void OrderService::StepRaidAnubrekhan(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.anub;
    if (lead->GetMapId() != 533 || (run.phase != 2 && !fight.since))
        return;
    Creature* boss = run.phase == 2 ? lead->FindNearestCreature(AnubEntry, 150.0f, true) : nullptr;
    Spell const* cast = boss ? boss->GetCurrentSpell(CURRENT_GENERIC_SPELL) : nullptr;
    bool const swarm = boss && boss->IsInCombat() && (boss->HasAura(LocustSwarm) || (cast && cast->GetSpellInfo()->Id == LocustSwarm));
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!swarm)
    {
        if (fight.since)
        {
            for (ObjectGuid const& guid : run.groupGuids)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && sGuildBotHolder.IsAIPlayed(guid))
                {
                    BotDriver::SetCombatStrategy(member, "naxx", true);
                    if (member->IsAlive())
                        SetPack(member, false);
                }
            fight = {};
        }
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    Unit* const tank = boss->GetVictim();
    if (!guild || !tank)
        return;
    std::vector<Player*> all;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || member == tank || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() ||
            !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
    }
    if (!fight.since)
    {
        fight = {};
        fight.since = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
        LOG_INFO(ActivityLog, "activity: Anub'Rekhan's Locust Swarm comes: {} members leave him, {} leads him round the room",
            all.size(), tank->GetName());
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 1500);
    // (Their profiles leave it on for that long: DungeonMultiplier in BotDriver.cpp.)
    for (Player* member : all)
        SetPack(member, true);

    auto yards = [](float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); };
    float const bx = boss->GetPositionX(), by = boss->GetPositionY(), tx = tank->GetPositionX(), ty = tank->GetPositionY();
    float goalX = tx, goalY = ty;
    // Whoever he is after leads him: first out to the round, away from the others, then along it.
    if (Player* leads = tank->ToPlayer(); leads && sGuildBotHolder.IsAIPlayed(leads->GetGUID()) &&
        std::find(run.groupGuids.begin(), run.groupGuids.end(), leads->GetGUID()) != run.groupGuids.end())
    {
        if (fight.leads != leads->GetGUID())
        {
            // The point of the round that is farthest from the others for the way to it, and not behind him.
            float cx = 0.0f, cy = 0.0f;
            int8 side = 1;
            for (Player const* member : all)
                cx += member->GetPositionX(), cy += member->GetPositionY();
            cx /= float(std::max<std::size_t>(all.size(), 1));
            cy /= float(std::max<std::size_t>(all.size(), 1));
            // And round the room to the side that leads away from him: he comes straight after the tank and cuts the corner on the other
            // one. (He was 14 yd behind for twelve seconds, the healers on the far side, and the tank had 5 % left, 2026-12-29.)
            float best = 1.0e9f;
            for (uint8 i = 0; i < RoundPoints; ++i)
                for (int8 const step : { int8(1), int8(-1) })
                {
                    if (fight.step && fight.step != step)
                        continue;
                    auto const [x, y] = RoundPoint(i);
                    auto const [ax, ay] = RoundPoint(uint8(i + RoundPoints + 3 * step));
                    float const cost = yards(x, y, tx, ty) - yards(x, y, cx, cy) + std::max(0.0f, SwarmYards - yards(x, y, bx, by)) * 2.0f -
                        3.0f * yards(ax, ay, bx, by) - 0.5f * yards(ax, ay, cx, cy);
                    if (cost < best)
                        best = cost, fight.lead = i, side = step;
                }
            fight.step = side;
            fight.leads = leads->GetGUID();
            BotDriver::SetCombatStrategy(leads, "naxx", false);
        }
        auto goal = RoundPoint(fight.lead);
        if (yards(goal.first, goal.second, tx, ty) < 4.0f)
        {
            fight.lead = uint8((fight.lead + RoundPoints + fight.step) % RoundPoints);
            goal = RoundPoint(fight.lead);
        }
        goalX = goal.first;
        goalY = goal.second;
        if (!leads->HasUnitState(UNIT_STATE_CONTROLLED) && !leads->IsFalling() && leads->GetPositionZ() < RimZ)
        {
            if (yards(tx, ty, bx, by) < LeadYards)
                GoFightSpot(leads, fight.walks, goalX, goalY, FloorZ, now);
            else
            {
                BotDriver::PauseAI(leads, 450);
                if (leads->isMoving())
                    leads->StopMoving();
            }
        }
    }
    // The next stretch of the round is no place for the others either.
    std::array<std::pair<float, float>, 2> const coming{ fight.step ? RoundPoint(uint8(fight.lead + RoundPoints + 2 * fight.step)) : std::pair{ goalX, goalY },
        fight.step ? RoundPoint(uint8(fight.lead + RoundPoints + 4 * fight.step)) : std::pair{ goalX, goalY } };
    for (Player* member : all)
    {
        if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->GetPositionZ() > RimZ)
            continue;
        ObjectGuid const guid = member->GetGUID();
        GuildBot const* bot = guild->FindMember(guid);
        bool const heals = (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Healer;
        float const mx = member->GetPositionX(), my = member->GetPositionY();
        auto itr = fight.place.find(guid);
        // (On the far side of him the way to the tank is past him: a druid ran through the swarm after it and was at a tenth of
        // its health, 2026-12-28. There are healers enough on the tank's side.)
        float const off = std::min(yards(mx, my, bx, by), SwarmYards - 2.0f);
        auto past = [&](float x, float y)
        {
            return std::max(0.0f, off - std::min(FromWay(mx, my, x, y, bx, by), FromWay(mx, my, x, y, bx + 0.3f * (tx - bx), by + 0.3f * (ty - by))));
        };
        bool const good = itr != fight.place.end() && yards(itr->second.first, itr->second.second, bx, by) > SwarmYards &&
            yards(itr->second.first, itr->second.second, tx, ty) > TankYards - 2.0f &&
            (!heals || yards(itr->second.first, itr->second.second, tx, ty) < HealYards + 2.0f);
        if (!good)
        {
            float best = 1.0e9f, px = RoomX, py = RoomY;
            for (float const radius : Rings)
                for (uint8 i = 0; i < (radius > 0.0f ? 16 : 1); ++i)
                {
                    float const angle = float(M_PI) / 8.0f * float(i);
                    float const x = RoomX + radius * std::cos(angle), y = RoomY + radius * std::sin(angle);
                    float const him = yards(x, y, bx, by), her = yards(x, y, tx, ty);
                    float const ahead = yards(x, y, goalX, goalY);
                    float cost = yards(x, y, mx, my) + std::max(0.0f, SwarmYards + 2.0f - him) * 20.0f + std::max(0.0f, TankYards - her) * 10.0f +
                        std::max(0.0f, TankYards - ahead) * 10.0f;
                    if (heals)
                        cost += std::min(std::max(0.0f, her - HealYards) * 8.0f, 60.0f);
                    cost += past(x, y) * 15.0f;
                    for (auto const& [wx, wy] : coming)
                        cost += std::max(0.0f, 22.0f - yards(x, y, wx, wy)) * 3.0f;
                    if (itr != fight.place.end() && yards(x, y, itr->second.first, itr->second.second) < 1.0f)
                        cost -= 8.0f;
                    for (auto const& [other, place] : fight.place)
                        if (other != guid && yards(x, y, place.first, place.second) < 1.0f)
                            cost += 2.0f;
                    if (cost < best)
                        best = cost, px = x, py = y;
                }
            fight.place[guid] = { px, py };
            itr = fight.place.find(guid);
        }
        float const x = itr->second.first, y = itr->second.second;
        if (yards(x, y, mx, my) > 2.0f)
        {
            // (A healer in safety finishes its heal first.)
            if (heals && yards(mx, my, bx, by) > SwarmYards + 4.0f && member->IsNonMeleeSpellCast(false, false, true))
                continue;
            BotDriver::PauseAI(member, 700);
            if (member->IsNonMeleeSpellCast(false, false, true))
                member->InterruptNonMeleeSpells(false);
            GoFightSpot(member, fight.walks, x, y, FloorZ, now);
            continue;
        }
        if (member->isMoving())
            member->StopMoving();
        // At its place: heals and shots go on; who fights hand to hand has only his guards and scarabs here.
        if (!heals && (BotDriver::FightsInMelee(member) || (bot && sRoleService.EffectiveRole(*bot) == DungeonRole::Tank)))
        {
            Unit const* foe = member->GetVictim();
            bool const beside = foe && foe != boss && foe->IsAlive() && member->GetDistance(foe) < 8.0f;
            bool const attacked = std::any_of(member->getAttackers().begin(), member->getAttackers().end(), [&](Unit const* unit) { return unit != boss; });
            if (!beside && !attacked)
            {
                BotDriver::PauseAI(member, 700);
                if (foe == boss)
                    member->AttackStop();
            }
        }
    }
}
