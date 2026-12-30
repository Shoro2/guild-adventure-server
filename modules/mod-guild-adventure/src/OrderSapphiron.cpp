/*
 * Sapphiron (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What the fight does (boss_sapphiron.cpp): 45 seconds after the pull and after each landing he walks to the middle of his
 * room, lifts off, and three seconds later freezes two raiders one after the other. Each bolt also hits everybody within ten
 * yards of the one it freezes. Ten seconds after the second bolt his breath kills whoever has no frozen raider between
 * himself and the dragon: within two yards of the line and no more than ten yards behind.
 *
 * What the raid does here: while he walks to the middle it spreads out, eleven yards from one to the next, so that a bolt hits
 * one and not five. While he casts the second bolt, two seconds, whoever is not near the one it is for sets out behind the
 * first block; with the second one standing the rest goes behind the nearer one, a healer when it is time to, and until then
 * it heals. The frost of his aura goes on hurting the frozen for twelve seconds, and the block hides them from every heal: what
 * they need, a shield and heals over time, they get while the bolt is still cast at them.
 *
 * On the ground: his aura takes 300 health from everybody in the room every two seconds, so nobody may be out of the healers' reach.
 * He is so large that he can be struck from 23 yards off his middle. One tank stands before him and does not move, everybody else has a
 * place on his two flanks, 15 to 21 yards from his middle: clear of his cleave and his tail, and no two farther apart than a heal reaches.
 * Of a blizzard only those make room whose places it comes near.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "CellImpl.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "DynamicObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Spell.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <list>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, SapphironEntry = 15989, BlizzardEntry = 16474;
    constexpr uint32 IceBlock = 28522, IceboltCast = 28526;
    constexpr float RoomX = 3522.0f, RoomY = -5237.0f, FloorZ = 137.7f;    // where he lifts off
    constexpr uint8 Blocks = 2;                                             // as many as he freezes per flight
    constexpr uint32 BehindMs = 8300;                                       // after the last bolt: the breath comes 9.5 s after it
    constexpr uint32 HealMs = 2700;                                         // a heal, and the moment to turn round
    constexpr uint32 LastBlockMs = 4500;                                    // no further bolt after this: the breath comes
    // A blizzard walks three yards a second and leaves a patch of ice where it is every three seconds. The patch stays for ten and hits
    // everybody within four and a half yards of it. (Only the blizzards themselves were looked at: six went to places in a patch one of
    // them had left, stood there for eight seconds, and a paladin died. 2026-12-29.)
    constexpr uint32 BlizzardIce = 28547;
    constexpr float PatchYards = 5.0f, BlizzardYards = 6.0f;
    struct Cold { float x, y, yards; };
    constexpr float BoltYards = 11.5f;                                      // his bolt hits within ten of whom it is for
    constexpr uint32 FrostAura = 19898;                                     // a paladin's Frost Resistance Aura

    // The bolt hurts everybody within 10 yd of whom it is for, 2400 each: places for 40, each 10.6 yd or more from the next. (With
    // eight between them every bolt hit five, and a shaman beside both died, 2026-12-27.)
    struct Ring { float radius; uint8 places; };
    constexpr Ring Rings[] = { { 0.0f, 1 }, { 11.5f, 6 }, { 22.5f, 13 }, { 34.0f, 20 } };

    // On the ground.
    constexpr float TankYards = 17.0f, NearYards = 15.0f, FarYards = 21.0f;
    constexpr float FlankFrom = 0.90f, FlankTo = 2.20f;                     // off the side he faces: 52 to 126 degrees
    constexpr float SpareYards = 2.5f;                                      // a new place is clear of all ice by this much more
    constexpr uint32 BirthMs = 40 * IN_MILLISECONDS;                        // he rises 21.5 s after somebody has come into his lair
    constexpr char const* Taunts[] = { "taunt", "mocking blow", "hand of reckoning", "growl", "dark command" };

    float TurnOf(float angle, float from) { return std::remainder(angle - from, 2.0f * float(M_PI)); }

    // His blizzards and the ice they have left.
    std::vector<Cold> ColdPlaces(Creature* dragon)
    {
        std::vector<Cold> places;
        std::list<WorldObject*> found;
        Acore::AllWorldObjectsInRange check(dragon, 80.0f);
        Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(dragon, found, check, GRID_MAP_TYPE_MASK_DYNAMICOBJECT | GRID_MAP_TYPE_MASK_CREATURE);
        Cell::VisitObjects(dragon, searcher, 80.0f);
        for (WorldObject* one : found)
        {
            if (DynamicObject const* ice = one->ToDynObject(); ice && ice->GetSpellId() == BlizzardIce)
                places.push_back({ ice->GetPositionX(), ice->GetPositionY(), PatchYards });
            else if (Creature const* blizzard = one->ToCreature(); blizzard && blizzard->GetEntry() == BlizzardEntry && blizzard->IsAlive())
                places.push_back({ blizzard->GetPositionX(), blizzard->GetPositionY(), BlizzardYards });
        }
        return places;
    }
}

void OrderService::StepSapphironGround(Player* lead, BotRuntime& rt, Creature* dragon, uint32 now)
{
    auto& run = rt.dungeon;
    auto& ground = run.sapphironGround;
    bool const fights = dragon && dragon->IsAlive() && dragon->IsInCombat() && !dragon->IsInEvadeMode();
    if (dragon && !fights && !dragon->IsVisible() && !ground.seenAt)
        ground.seenAt = now;
    bool const rises = dragon && !fights && !dragon->IsVisible() && getMSTimeDiff(ground.seenAt, now) < BirthMs;
    AdventureGuild* guild = fights || rises ? sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID()) : nullptr;
    if (!guild)
    {
        if (ground.since)
        {
            for (ObjectGuid const& guid : run.groupGuids)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && sGuildBotHolder.IsAIPlayed(guid))
                    BotDriver::SetCombatStrategy(member, "naxx", true);
            uint32 const seenAt = ground.seenAt;
            ground = {};
            ground.seenAt = dragon ? seenAt : 0;
        }
        return;
    }
    struct Member { Player* player; DungeonRole role; bool melee; };
    std::vector<Member> living;
    std::vector<Player*> tanks;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || member->HasSpiritOfRedemptionAura() ||
            member->GetExactDist2d(RoomX, RoomY) > 90.0f)
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        living.push_back({ member, role, role == DungeonRole::Tank || BotDriver::FightsInMelee(member) });
        if (role == DungeonRole::Tank && sGuildBotHolder.IsAIPlayed(guid))
            tanks.insert(member == lead ? tanks.begin() : tanks.end(), member);
    }
    if (tanks.empty())
        return;
    if (!ground.since || (fights && !ground.fightAt))
    {
        // (Playerbots' own rule led its tank 16 yd away from him at the pull, he went for a healer and nobody held him; and it led all
        // fifteen that fight in melee round the room together, 50 yd from every healer, until one of them died. 2026-12-29.)
        for (Member const& one : living)
            BotDriver::SetCombatStrategy(one.player, "naxx", false);
        if (!ground.since)
            LOG_INFO(ActivityLog, "activity: the raid takes its places for Sapphiron: one tank before him, everybody else on his flanks");
        ground.since = now;
        if (fights)
            ground.fightAt = now;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 1500);

    // 1. Who holds him: the first of the tanks, or another one he has gone for and stays with.
    Player* keeper = nullptr;
    for (Player* tank : tanks)
        if (tank->GetGUID() == ground.keeper)
            keeper = tank;
    Player* const victim = fights && dragon->GetVictim() ? dragon->GetVictim()->ToPlayer() : nullptr;
    bool const tankHasHim = victim && std::find(tanks.begin(), tanks.end(), victim) != tanks.end();
    if (tankHasHim && victim != keeper)
    {
        if (!ground.otherAt)
            ground.otherAt = now;
        if (!keeper || getMSTimeDiff(ground.otherAt, now) > 4000)
            keeper = victim;
    }
    else
        ground.otherAt = 0;
    if (!keeper)
        keeper = tanks.front();
    if (ground.keeper != keeper->GetGUID())
    {
        ground.keeper = keeper->GetGUID();
        ground.place.erase(ground.keeper);
        ground.x = 0.0f;
    }
    // Where he stands: when he has landed he walks up to whoever has him, and everybody's place goes with him. (With places round the
    // middle of the room, and him twelve yards off it, a healer and four others had his tail and a blizzard's ice at once, 2026-12-29.)
    float const hisX = fights ? dragon->GetPositionX() : RoomX, hisY = fights ? dragon->GetPositionY() : RoomY;
    if (ground.x == 0.0f || ((!fights || !dragon->isMoving()) && std::hypot(hisX - ground.x, hisY - ground.y) > 1.5f))
    {
        ground.x = hisX;
        ground.y = hisY;
        if (keeper->GetExactDist2d(hisX, hisY) > 3.0f)
            ground.faces = std::atan2(keeper->GetPositionY() - hisY, keeper->GetPositionX() - hisX);
    }

    std::vector<Cold> const colds = ColdPlaces(dragon);
    auto cold = [&](float x, float y, float spare)
    {
        float cost = 0.0f;
        for (Cold const& ice : colds)
            cost += std::max(0.0f, ice.yards + spare - std::hypot(ice.x - x, ice.y - y));
        return cost;
    };
    auto at = [&ground](float angle, float yards) { return std::pair<float, float>{ ground.x + yards * std::cos(angle), ground.y + yards * std::sin(angle) }; };

    // 2. His tank goes round him only when a blizzard comes to it, and no farther than it must: he turns with it.
    if (auto const [x, y] = at(ground.faces, TankYards); cold(x, y, 0.0f) > 0.0f)
    {
        float best = 1.0e9f, faces = ground.faces;
        for (float const turn : { 0.0f, 0.35f, -0.35f, 0.7f, -0.7f, 1.05f, -1.05f, 1.4f, -1.4f })
        {
            auto const [tx, ty] = at(ground.faces + turn, TankYards);
            if (float const cost = std::fabs(turn) * TankYards + cold(tx, ty, SpareYards) * 6.0f; cost < best)
                best = cost, faces = ground.faces + turn;
        }
        ground.faces = faces;
    }

    // 3. Everybody else: the nearest place on a flank that no blizzard comes near. As many healers on the one as on the other.
    std::array<int32, 2> healersOn{};
    auto sideOf = [&](float x, float y) { return TurnOf(std::atan2(y - ground.y, x - ground.x), ground.faces) > 0.0f ? 0 : 1; };
    for (Member const& one : living)
        if (auto const itr = ground.place.find(one.player->GetGUID()); one.role == DungeonRole::Healer && itr != ground.place.end())
            ++healersOn[sideOf(itr->second.first, itr->second.second)];
    for (Member const& one : living)
    {
        Player* const member = one.player;
        ObjectGuid const guid = member->GetGUID();
        if (!sGuildBotHolder.IsAIPlayed(guid) || member->IsCharmed() || member->HasAura(IceBlock) ||
            member->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT) || member->IsFalling())
            continue;
        bool const heals = one.role == DungeonRole::Healer;
        if (member == keeper)
            ground.place[guid] = at(ground.faces, TankYards);
        else
        {
            auto const itr = ground.place.find(guid);
            // (Who neither heals nor fights in melee has more room.)
            bool const close = heals || one.melee;
            float const from = NearYards + (close ? 0.0f : 3.0f), upTo = FarYards + (close ? 0.0f : 6.0f);
            float const px = itr != ground.place.end() ? itr->second.first - ground.x : 0.0f, py = itr != ground.place.end() ? itr->second.second - ground.y : 0.0f;
            float const off = std::fabs(TurnOf(std::atan2(py, px), ground.faces)), yardsOff = std::hypot(px, py);
            if (itr == ground.place.end() || off < FlankFrom - 0.15f || off > FlankTo + 0.15f || yardsOff < from - 3.0f || yardsOff > upTo + 2.0f || cold(itr->second.first, itr->second.second, 0.0f) > 0.0f)
            {
                float const mx = member->GetPositionX(), my = member->GetPositionY();
                int32 const mine = heals && itr != ground.place.end() ? sideOf(itr->second.first, itr->second.second) : -1;
                float best = 1.0e9f;
                std::pair<float, float> to{};
                for (uint8 side = 0; side < 2; ++side)
                    for (uint8 step = 0; step <= 8; ++step)
                        for (float const part : { 0.0f, 0.5f, 1.0f })
                        {
                            float const yards = from + part * (upTo - from);
                            float const turn = FlankFrom + (FlankTo - FlankFrom) * float(step) / 8.0f;
                            auto const [x, y] = at(ground.faces + (side ? -turn : turn), yards);
                            float const way = std::hypot(x - mx, y - my);
                            float cost = way + cold(x, y, SpareYards) * 6.0f;
                            // (Not through one either.)
                            for (Cold const& ice : colds)
                            {
                                float const bx = ice.x - mx, by = ice.y - my;
                                float const along = way > 0.5f ? std::clamp((bx * (x - mx) + by * (y - my)) / (way * way), 0.0f, 1.0f) : 0.0f;
                                if (std::hypot(bx - along * (x - mx), by - along * (y - my)) < ice.yards && std::hypot(bx, by) > ice.yards)
                                    cost += 12.0f;
                            }
                            if (heals)
                                cost += 8.0f * float(std::max(0, healersOn[side] - (mine == side ? 1 : 0) - healersOn[1 - side] + (mine == 1 - side ? 1 : 0)));
                            for (auto const& [other, place] : ground.place)
                                if (other != guid)
                                    cost += 4.0f * std::max(0.0f, 2.5f - std::hypot(place.first - x, place.second - y));
                            if (cost < best)
                                best = cost, to = { x, y };
                        }
                if (heals)
                {
                    if (mine >= 0)
                        --healersOn[mine];
                    ++healersOn[sideOf(to.first, to.second)];
                }
                ground.place[guid] = to;
            }
        }
        auto const [x, y] = ground.place[guid];
        float const away = member->GetExactDist2d(x, y);
        if (away > (member->isMoving() ? 0.8f : 2.0f))
            GoFightSpot(member, ground.walks, x, y, FloorZ, now);
        else if (rises)
            BotDriver::PauseAI(member, 700);
        if (member == keeper && fights && away < 6.0f && member->GetVictim() != dragon)
            BotDriver::Attack(member, dragon, false);
    }

    // 4. The taunts: his tank's, and when it has none and he strikes somebody who is no tank, one of another tank at a time.
    if (!fights || victim == keeper || (tankHasHim && getMSTimeDiff(ground.otherAt, now) < 1500))
        return;
    auto taunt = [&](Player* tank)
    {
        if (tank->GetDistance(dragon) > 28.0f || !BotDriver::CastFirst(tank, dragon, { Taunts[0], Taunts[1], Taunts[2], Taunts[3], Taunts[4] }))
            return false;
        ground.tauntAt = now;
        return true;
    };
    if (taunt(keeper) || tankHasHim || (ground.tauntAt && getMSTimeDiff(ground.tauntAt, now) < 1500))
        return;
    for (Player* tank : tanks)
        if (tank != keeper && taunt(tank))
            break;
}

void OrderService::StepRaidSapphiron(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.sapphiron;
    if (lead->GetMapId() != NaxxMap || run.phase != 2 || lead->GetExactDist2d(RoomX, RoomY) > 90.0f)
    {
        run.sapphironFlights = 0;
        if (run.sapphironGround.since || run.sapphironGround.seenAt)
            StepSapphironGround(lead, rt, nullptr, std::max<uint32>(getMSTime(), 1));
        run.sapphironGround.seenAt = 0;
        return;
    }
    Creature* dragon = lead->FindNearestCreature(SapphironEntry, 120.0f, true);
    bool const flies = dragon && dragon->IsInCombat() && !dragon->IsInEvadeMode() && dragon->HasReactState(REACT_PASSIVE);
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!flies)
    {
        // The frost of his aura is the fight: a paladin turns to the aura against it, one whose own is not the one the raid has.
        if (dragon && dragon->IsInCombat())
        {
            Player* warden = nullptr;
            bool held = false;
            for (ObjectGuid const& guid : run.groupGuids)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->FindMap() == lead->FindMap() && member->IsAlive() &&
                    member->getClass() == CLASS_PALADIN && member->HasSpell(FrostAura) && sGuildBotHolder.IsAIPlayed(guid))
                {
                    held |= member->HasAura(FrostAura, guid);
                    if (!warden || (warden->HasAura(19746, warden->GetGUID()) && !member->HasAura(19746, guid)))
                        warden = member;
                }
            if (warden && !held && !warden->IsNonMeleeSpellCast(false, false, true) && warden->CastSpell(warden, FrostAura, false) == SPELL_CAST_OK &&
                !run.burstLogged.count(FrostAura))
            {
                run.burstLogged.insert(FrostAura);
                LOG_INFO(ActivityLog, "activity: {} turns to the Frost Resistance Aura against Sapphiron", warden->GetName());
            }
        }
        if (fight.since)
        {
            if (!fight.blocks.empty())
                LOG_INFO(ActivityLog, "activity: Sapphiron's flight {} is over: {} heals went ahead to the frozen", run.sapphironFlights, fight.frozenHeals);
            fight = {};
            run.sapphironGround.place.clear();
            run.sapphironGround.x = 0.0f;
        }
        StepSapphironGround(lead, rt, dragon, now);
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> all, healers, melee, casters;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        (role == DungeonRole::Healer ? healers : role == DungeonRole::Tank || BotDriver::FightsInMelee(member) ? melee : casters).push_back(member);
    }
    if (!fight.since)
    {
        // Every place goes to the nearest member of its kind.
        fight = {};
        fight.since = now;
        ++run.sapphironFlights;
        run.sapphironGround.otherAt = 0;
        // Playerbots' own rule hides behind a block too, but not always behind the same one: a priestess ran to and fro between
        // the two and died in the breath, 2026-12-27.
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
        struct Place { float x, y; uint8 ring; bool taken; };
        std::vector<Place> places;
        for (uint8 ring = 0; ring < std::size(Rings); ++ring)
            for (uint8 i = 0; i < Rings[ring].places; ++i)
            {
                float const angle = 2.0f * float(M_PI) * float(i) / float(Rings[ring].places);
                places.push_back({ RoomX + Rings[ring].radius * std::cos(angle), RoomY + Rings[ring].radius * std::sin(angle), ring, false });
            }
        // (Yards more a place of each ring counts for its kind: the healers in the middle, the casters outside.)
        auto deal = [&](std::vector<Player*> const& kind, std::array<float, std::size(Rings)> const& more)
        {
            for (Player* member : kind)
            {
                Place* best = nullptr;
                float least = 0.0f;
                for (Place& place : places)
                    if (float const yards = member->GetExactDist2d(place.x, place.y) + more[place.ring]; !place.taken && (!best || yards < least))
                        best = &place, least = yards;
                if (!best)
                    continue;
                best->taken = true;
                fight.place[member->GetGUID()] = { best->x, best->y };
            }
        };
        deal(healers, { 0.0f, 0.0f, 12.0f, 60.0f });
        deal(casters, { 60.0f, 60.0f, 15.0f, 0.0f });
        deal(melee, { 0.0f, 0.0f, 0.0f, 10.0f });
        LOG_INFO(ActivityLog, "activity: Sapphiron takes off ({}): the raid of {} spreads out, eleven yards from one to the next", run.sapphironFlights, all.size());
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 1500);

    // Who is frozen, and where. (A block shields even when the one in it has died.)
    for (Player* member : all)
        if (member->HasAura(IceBlock) && std::none_of(fight.blocks.begin(), fight.blocks.end(), [&](auto const& block) { return block.guid == member->GetGUID(); }))
        {
            fight.blocks.push_back({ member->GetGUID(), member->GetPositionX(), member->GetPositionY() });
            fight.blockAt = now;
        }
    Spell const* cast = dragon->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    bool const bolt = cast && cast->m_spellInfo->Id == IceboltCast;
    if (bolt && std::find(fight.bolts.begin(), fight.bolts.end(), cast->m_targets.GetUnitTargetGUID()) == fight.bolts.end())
        fight.bolts.push_back(cast->m_targets.GetUnitTargetGUID());
    // Whom the bolt itself kills is in a block all the same. The raid waited for a second one, had four seconds left behind the
    // other, and eighteen died in the breath, 2026-12-27.
    for (ObjectGuid const& guid : fight.bolts)
        if (Player const* hit = ObjectAccessor::FindConnectedPlayer(guid); hit && hit->FindMap() == lead->FindMap() && !hit->IsAlive() &&
            !hit->HasPlayerFlag(PLAYER_FLAGS_GHOST) &&
            std::none_of(fight.blocks.begin(), fight.blocks.end(), [&](auto const& block) { return block.guid == guid; }))
        {
            fight.blocks.push_back({ guid, hit->GetPositionX(), hit->GetPositionY() });
            fight.blockAt = now;
        }
    bool const hide = fight.blocks.size() >= Blocks || (!fight.blocks.empty() && !bolt && getMSTimeDiff(fight.blockAt, now) > LastBlockMs);
    if (hide && !fight.hideAt)
    {
        fight.hideAt = now;
        LOG_INFO(ActivityLog, "activity: Sapphiron's breath comes: the raid goes behind {} block{}", fight.blocks.size(), fight.blocks.size() == 1 ? "" : "s");
    }

    std::vector<Cold> const colds = ColdPlaces(dragon);
    // For whom he casts right now. The block stands two seconds after that and takes every heal's line of sight (three flights
    // without one heal that reached a frozen one, 2026-12-27): each healer in reach gives one that needs no cast before.
    Player* aimed = bolt ? ObjectAccessor::FindConnectedPlayer(cast->m_targets.GetUnitTargetGUID()) : nullptr;
    if (aimed && (aimed->FindMap() != lead->FindMap() || !aimed->IsAlive()))
        aimed = nullptr;
    if (aimed)
    {
        struct Help { uint8 cls; char const* spell; uint8 most; };
        static constexpr Help helps[] = { { CLASS_PRIEST, "power word: shield", 1 }, { CLASS_PRIEST, "renew", 2 }, { CLASS_DRUID, "rejuvenation", 2 },
            { CLASS_SHAMAN, "riptide", 1 }, { CLASS_PALADIN, "holy shock", 2 } };
        auto& given = fight.given[aimed->GetGUID()];
        for (Player* healer : healers)
        {
            if (given.healers.count(healer->GetGUID()) || healer->HasAura(IceBlock) || !healer->IsWithinCombatRange(aimed, 39.0f))
                continue;
            for (uint8 i = 0; i < std::size(helps); ++i)
            {
                Help const& help = helps[i];
                if (help.cls != healer->getClass() || given.spells[i] >= help.most || (help.cls == CLASS_PALADIN && aimed->GetHealthPct() > 85.0f))
                    continue;
                // (Its own rotation waits this long: the next cast of a second and a half would take the moment.)
                BotDriver::PauseAI(healer, 400);
                if (healer->IsNonMeleeSpellCast(false, false, true) || !BotDriver::CastFirst(healer, aimed, { help.spell }))
                    continue;
                ++given.spells[i];
                given.healers.insert(healer->GetGUID());
                ++fight.frozenHeals;
                break;
            }
        }
    }
    // One heal of a healer that stands, for the most hurt nobody casts at: the cheap ones, there are twelve seconds of frost in
    // each flight. (Quick ones for everybody below 85 % left all twelve without mana after the second flight, 2026-12-27.)
    auto heal = [&](Player* healer)
    {
        if (healer->IsNonMeleeSpellCast(false, false, true))
            return;
        Player* patient = nullptr;
        uint8 hurt = 0;
        for (Player* member : all)
            if (float const health = member->GetHealthPct(); health < 80.0f && healer->IsWithinCombatRange(member, 39.0f) && healer->IsWithinLOSInMap(member))
            {
                ++hurt;
                if (health < (patient ? patient->GetHealthPct() : 65.0f) && std::none_of(healers.begin(), healers.end(), [&](Player* other)
                    {
                        Spell const* theirs = other->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                        return other != healer && theirs && theirs->m_targets.GetUnitTargetGUID() == member->GetGUID();
                    }))
                    patient = member;
            }
        if (!patient)
            return;
        if (hurt >= 4)
            BotDriver::CastFirst(healer, patient, { "circle of healing", "wild growth", "flash of light", "chain heal", "rejuvenation", "flash heal" });
        else
            BotDriver::CastFirst(healer, patient, { "flash of light", "riptide", "lesser healing wave", "swiftmend", "rejuvenation", "flash heal" });
    };
    // The place of a member behind a block: once behind one it stays there.
    auto shelter = [&](Player* member, std::size_t block)
    {
        auto const [itr, isNew] = fight.chosen.try_emplace(member->GetGUID(), uint8(block), uint8(0));
        if (isNew)
            itr->second.second = fight.behind[block % Blocks]++;
        auto const& ice = fight.blocks[itr->second.first];
        float const angle = std::atan2(ice.y - RoomY, ice.x - RoomX);
        float const back = 2.5f + 1.2f * float(itr->second.second % 5);
        return std::pair<float, float>{ ice.x + back * std::cos(angle), ice.y + back * std::sin(angle) };
    };
    // The last bolt is on its way, and whom it is for is known.
    Player* const last = !hide && aimed && fight.bolts.size() >= Blocks && !fight.blocks.empty() ? aimed : nullptr;
    auto early = [&](Player* member)
    {
        if (!last || member == last)
            return false;
        float const mx = member->GetPositionX(), my = member->GetPositionY(), bx = fight.blocks[0].x, by = fight.blocks[0].y;
        float const lx = last->GetPositionX() - mx, ly = last->GetPositionY() - my, dx = bx - mx, dy = by - my;
        float const way = std::max(0.1f, dx * dx + dy * dy), part = std::clamp((lx * dx + ly * dy) / way, 0.0f, 1.0f);
        return std::hypot(lx - part * dx, ly - part * dy) > BoltYards && std::hypot(last->GetPositionX() - bx, last->GetPositionY() - by) > BoltYards + 6.0f &&
            std::hypot(dx, dy) < std::hypot(lx, ly);
    };

    for (Player* member : all)
    {
        if (member->HasAura(IceBlock) || member->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        // Nobody reaches him in the air with a sword, and behind the block nobody goes anywhere: the AI of a rogue and a death knight
        // walked them back towards him every second, out of the shadow at the moment of the breath, 2026-12-27.
        bool const heals = std::find(healers.begin(), healers.end(), member) != healers.end();
        bool const goes = hide || fight.chosen.count(member->GetGUID()) ||
            ((!heals || member->GetExactDist2d(fight.blocks.empty() ? RoomX : fight.blocks[0].x, fight.blocks.empty() ? RoomY : fight.blocks[0].y) > 45.0f) && early(member));
        if (goes || (!heals && BotDriver::FightsInMelee(member)))
            BotDriver::PauseAI(member, 700);
        std::size_t nearest = 0;
        for (std::size_t i = 1; i < fight.blocks.size(); ++i)
            if (member->GetExactDist2d(fight.blocks[i].x, fight.blocks[i].y) < member->GetExactDist2d(fight.blocks[nearest].x, fight.blocks[nearest].y))
                nearest = i;
        float x = 0.0f, y = 0.0f, within = 0.8f;
        if (goes)
        {
            std::tie(x, y) = shelter(member, nearest);
            within = 0.7f;
        }
        else
        {
            auto const itr = fight.place.find(member->GetGUID());
            if (itr == fight.place.end())
                continue;
            x = itr->second.first;
            y = itr->second.second;
            for (Cold const& ice : colds)
                if (std::hypot(ice.x - x, ice.y - y) < ice.yards)
                {
                    float const angle = std::atan2(y - ice.y, x - ice.x);
                    x = ice.x + (ice.yards + 1.0f) * std::cos(angle);
                    y = ice.y + (ice.yards + 1.0f) * std::sin(angle);
                }
        }
        // A healer goes behind the block when it is time to, and heals until then: all twelve set out at once, five seconds
        // without a heal, and a frozen shaman died with 2600 health missing, 2026-12-27.
        if (heals && hide && member->GetExactDist2d(x, y) > within)
        {
            uint32 const gone = getMSTimeDiff(fight.hideAt, now);
            uint32 const way = uint32(member->GetExactDist2d(x, y) / std::max(2.0f, member->GetSpeed(MOVE_RUN)) * 1000.0f);
            bool const cold = std::any_of(colds.begin(), colds.end(), [&](Cold const& ice) { return member->GetExactDist2d(ice.x, ice.y) < ice.yards; });
            bool const casts = member->IsNonMeleeSpellCast(false, false, true);
            if (!cold && gone + way + (casts ? 0 : HealMs) < BehindMs)
            {
                if (member->isMoving())
                    member->StopMoving();
                heal(member);
                continue;
            }
        }
        if (member->GetExactDist2d(x, y) > within)
        {
            // Round a blizzard on the way: its hit costs a second's health, but its chill half the speed.
            float const mx = member->GetPositionX(), my = member->GetPositionY(), dx = x - mx, dy = y - my, way = std::hypot(dx, dy);
            Cold const* first = nullptr;
            float ahead = way, aside = 0.0f;
            for (Cold const& ice : colds)
            {
                float const bx = ice.x - mx, by = ice.y - my;
                float const along = (bx * dx + by * dy) / way, off = (bx * dy - by * dx) / way;
                if (along > 0.0f && along < ahead && std::fabs(off) < ice.yards - 0.5f)
                    first = &ice, ahead = along, aside = off;
            }
            if (first)
            {
                float const side = aside > 0.0f ? -1.0f : 1.0f;
                x = first->x + side * (first->yards + 0.5f) * dy / way;
                y = first->y - side * (first->yards + 0.5f) * dx / way;
            }
            GoFightSpot(member, fight.walks, x, y, FloorZ, now);
        }
        else
        {
            if (member->isMoving())
                member->StopMoving();
            if (heals && hide)
                heal(member);
        }
    }
}
