/*
 * Gluth (Naxxramas) and the way to him in the order planner. Part of OrderService; kept in a file of its own.
 *
 * No walk leads from Grobbulus' hall to Gluth: his room's door opens when he is dead. The way is the pipe behind the balcony of
 * the hall, 95 yards through six clouds of gas (300 to 400 health every two seconds for everybody within ten yards of one),
 * and a fall of 21 yards into his room, where he comes at the first one he sees.
 *
 * What the raid does here: it rests on the balcony, runs through the first four clouds, heals up in the ten yards before the
 * fifth, and then goes down together, the tank first, the other tanks a second after it, then everybody.
 *
 * What he does (boss_gluth.cpp): every ten seconds a Zombie Chow comes in at the south-west and runs to him. One within 6.5
 * yards of him is eaten, for a twentieth of his health. His Mortal Wound takes a tenth of the healing on his tank, once more
 * every ten seconds, for fifteen. Every 110 seconds his Decimate leaves everybody, the chows as well, a twentieth of the
 * health; from then on the chows walk to him and fight nobody. After six minutes he goes berserk.
 *
 * What the raid does here: two tanks hold him in the north-east corner and take turns, the others keep the chows in the
 * opposite one, 55 yards from him. Healers and casters stand between them, so that after a Decimate everybody but his two
 * tanks can kill the chows on their way.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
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
    constexpr uint32 NaxxMap = 533;

    struct Spot { float x, y, z; };
    constexpr Spot Balcony{ 3173.0f, -3294.0f, 319.4f };       // of Grobbulus' hall, before the pipe
    constexpr Spot Gap{ 3234.0f, -3209.0f, 317.5f };           // in the pipe, between the fourth and the fifth cloud
    constexpr Spot Mouth{ 3253.0f, -3189.0f, 318.4f };         // where the pipe ends over his room
    constexpr Spot Below{ 3262.5f, -3179.5f, 297.6f };
    constexpr Spot Middle{ 3293.0f, -3147.0f, 297.6f };        // of his room
    constexpr float RoomYards = 66.0f;
    constexpr float RoomTopZ = 306.0f;
    constexpr float PipeZ = 309.0f;
    constexpr float FallCost = 0.13f;                          // of the full health, for 21 yd (Player::HandleFall)
    constexpr uint32 LeapMs = 3200;
    constexpr uint32 GatherMs = 150 * IN_MILLISECONDS;
    constexpr uint32 HealMs = 35 * IN_MILLISECONDS;
    constexpr uint32 PassMs = 120 * IN_MILLISECONDS;

    constexpr uint32 GluthEntry = 15932, ChowEntry = 16360, MortalWound = 25646;
    constexpr float FloorZ = 297.6f;
    constexpr Spot FrontPlace{ 3330.0f, -3105.0f, FloorZ };    // of the tank he is on; he stands south-west of it
    constexpr Spot ReliefPlace{ 3333.5f, -3109.0f, FloorZ };
    constexpr Spot KeepPlace{ 3284.0f, -3152.0f, FloorZ };     // where the chows are held
    constexpr Spot CasterPlace{ 3306.0f, -3130.0f, FloorZ };
    constexpr Spot TankHealers{ 3311.0f, -3125.0f, FloorZ };
    constexpr Spot KeepHealers{ 3300.0f, -3136.0f, FloorZ };
    constexpr uint32 MostWounds = 4;
    constexpr float Decimated = 6.0f;                          // in per cent of a chow's health
    constexpr float FirstThreat = 2500.0f;                     // of his tank, before the first heal
    constexpr float ChowNear = 15.0f;                          // a healthy chow this near to him is killed at once

    bool InRoom(Player const* member)
    {
        return member->GetPositionZ() < RoomTopZ && member->GetExactDist2d(Middle.x, Middle.y) < RoomYards;
    }

    // In Grobbulus' hall, on its balcony or in the pipe.
    bool OnTheWay(Player const* member)
    {
        return member->GetPositionX() > 3165.0f && member->GetPositionX() < 3345.0f && member->GetPositionY() > -3385.0f &&
            member->GetPositionY() < -3186.0f && !InRoom(member);
    }
}

uint32 OrderService::AskFullRest(Player* leader, std::vector<Player*> const& group, float x, float y, float yards, std::string& who)
{
    constexpr uint8 Full = 90;
    constexpr float FloorYards = 8.0f;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    uint32 count = 0;
    for (Player* member : group)
    {
        if (!member->IsAlive() || member->FindMap() != leader->FindMap() || !sGuildBotHolder.IsAIPlayed(member->GetGUID()))
            continue;
        // (Nor is one there who stands on the floor below: the raid pulled the Four Horsemen without a mage, 2026-12-27.)
        bool const away = member->GetExactDist2d(x, y) > yards || std::fabs(member->GetPositionZ() - leader->GetPositionZ()) > FloorYards;
        bool const hurt = member->GetHealthPct() < Full;
        bool const dry = member->getPowerType() == POWER_MANA && member->GetPowerPct(POWER_MANA) < Full;
        if (BotRuntime* rt = hurt || dry ? FindRuntime(member->GetGUID()) : nullptr)
        {
            rt->gateHealth = hurt ? Full + 5 : 0;
            rt->gateMana = dry ? Full + 5 : 0;
            rt->gateUntil = now + 6 * IN_MILLISECONDS;
        }
        if ((away || hurt || dry) && ++count <= 3)
            who += (who.empty() ? "" : ", ") + member->GetName();
    }
    return count;
}

bool OrderService::StepGluthPipe(Player* leader, BotRuntime& rt, std::vector<Player*> const& group)
{
    auto& pipe = rt.dungeon.pipe;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (pipe.stage)
    {
        rt.why = "In Naxxramas: through the pipe down to Gluth";
        return true;
    }
    if (InRoom(leader))
        return false;
    PauseStuck(rt);
    rt.dungeon.bossStuckSince = now;
    if (leader->GetPositionZ() < PipeZ || leader->GetExactDist2d(Balcony.x, Balcony.y) > 6.0f)
    {
        pipe.gatherAt = 0;
        if (BotDriver::GetRpgState(leader) != RpgState::GoCamp || getMSTimeDiff(rt.task.lastAssert, now) >= 5000)
        {
            DungeonGoTo(leader, NaxxMap, Balcony.x, Balcony.y, Balcony.z);
            rt.task.lastAssert = now;
        }
        rt.why = "In Naxxramas: to the pipe that leads down to Gluth";
        return true;
    }
    leader->StopMoving();
    if (!pipe.gatherAt)
        pipe.gatherAt = now;
    std::string who;
    uint32 const count = AskFullRest(leader, group, Balcony.x, Balcony.y, 35.0f, who);
    if (count && getMSTimeDiff(pipe.gatherAt, now) < GatherMs)
    {
        rt.why = Acore::StringFormat("In Naxxramas: the raid rests before the pipe to Gluth ({} not ready: {})", count, who);
        return true;
    }
    pipe.stage = 1;
    pipe.stageAt = pipe.startedAt = now;
    pipe.leaderDown = 0;
    pipe.leaps.clear();
    LOG_INFO(ActivityLog, "activity: {}'s raid goes through the pipe to Gluth in Naxxramas{}", leader->GetName(),
        count ? Acore::StringFormat(" ({} not ready: {})", count, who) : "");
    return true;
}

void OrderService::StepRaidPipe(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& pipe = run.pipe;
    if (!pipe.stage && !pipe.passed && pipe.leaps.empty())
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!run.id || lead->GetMapId() != NaxxMap || !lead->IsAlive() || (pipe.passed && !InRoom(lead)))
    {
        pipe = {};
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    if (pipe.stage)
    {
        run.raidHoldUntil = now + 800;
        run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    }
    std::vector<Player*> before;
    bool together = true;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        if (auto leap = pipe.leaps.find(guid); leap != pipe.leaps.end())
        {
            if (getMSTimeDiff(leap->second, now) < LeapMs)
            {
                // (The AI wakes from every pause when a fight begins, and he is in one as soon as the leader is down: the healers healed
                // the falls of the others on their own way down, and he met a priestess at the foot of the pipe, 2026-12-30.)
                BotDriver::PauseAI(member, 450);
                if (GuildBot const* bot = guild->FindMember(guid);
                    (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) != DungeonRole::Tank && member->GetVictim())
                    member->AttackStop();
                continue;
            }
            pipe.leaps.erase(leap);
            if (InRoom(member))
                member->EnvironmentalDamage(DAMAGE_FALL, uint32(FallCost * float(member->GetMaxHealth())));
        }
        if (InRoom(member) || !OnTheWay(member))
            continue;
        before.push_back(member);
        together = together && member->GetExactDist2d(Gap.x, Gap.y) < 7.0f && member->GetPositionZ() > PipeZ && member->GetHealthPct() >= 88.0f;
    }
    if (pipe.stage == 1 && (together || getMSTimeDiff(pipe.stageAt, now) > HealMs))
    {
        LOG_INFO(ActivityLog, "activity: {}'s raid leaps down to Gluth, {} s after it came into the pipe", lead->GetName(),
            getMSTimeDiff(pipe.startedAt, now) / IN_MILLISECONDS);
        pipe.stage = 2;
        pipe.stageAt = now;
    }
    if (pipe.stage == 2 && ((before.empty() && pipe.leaps.empty()) || getMSTimeDiff(pipe.startedAt, now) > PassMs))
    {
        pipe.stage = 0;
        pipe.passed = InRoom(lead);
        for (ObjectGuid const& guid : run.groupGuids)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && sGuildBotHolder.IsAIPlayed(guid))
                BotDriver::SetMountAllowed(member, true);
        return;
    }
    uint32 place = 0;
    for (Player* member : before)
    {
        ++place;
        if (member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsCharmed())
            continue;
        BotDriver::SetMountAllowed(member, false);
        Spot to = Mouth;
        if (pipe.stage == 1)
            to = Gap;
        else if (pipe.stage == 2 && member != lead)
        {
            GuildBot const* bot = guild->FindMember(member->GetGUID());
            bool const tank = (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID())) == DungeonRole::Tank;
            if (!InRoom(lead) && (!pipe.leaderDown || getMSTimeDiff(pipe.leaderDown, now) < (tank ? 1000 : LeapMs)))
                to = Gap;
        }
        if (to.x == Gap.x)
        {
            // (Close together, along the pipe.)
            float const on = (float(place % 7) - 3.0f) * 0.7f, side = (float(place % 3) - 1.0f) * 0.8f;
            to.x += 0.74f * on - 0.67f * side;
            to.y += 0.67f * on + 0.74f * side;
            if (member->GetExactDist2d(to.x, to.y) < 2.5f && member->GetPositionZ() > PipeZ)
            {
                // Its AI heals and waits; not when the leader is down: Gluth comes for whoever heals before he has felt his tank, and
                // met a priestess at the foot of the pipe, 2026-12-27.
                if (pipe.stage == 2)
                {
                    if (member->IsNonMeleeSpellCast(false, false, true))
                        member->InterruptNonMeleeSpells(false);
                    BotDriver::PauseAI(member, 900);
                }
                continue;
            }
        }
        else if (member->GetExactDist2d(Mouth.x, Mouth.y) < 3.0f && member->GetPositionZ() > PipeZ)
        {
            float const angle = float(place) * 2.4f, yards = std::min(0.08f * float(place), 2.5f);
            float const x = Below.x + yards * std::cos(angle), y = Below.y + yards * std::sin(angle);
            float const ground = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, Below.z + 3.0f, true, 10.0f);
            BotDriver::PauseAI(member, LeapMs);
            if (member->IsNonMeleeSpellCast(false))
                member->InterruptNonMeleeSpells(false);
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
            member->StopMoving();
            member->GetMotionMaster()->Clear();
            member->GetMotionMaster()->MoveJump(x, y, ground > INVALID_HEIGHT ? ground : Below.z, 8.5f, 3.0f);
            sRunTrace.RaidNote(member->GetGUID(), "move", "leap", 0, x, y, Below.z);
            pipe.leaps[member->GetGUID()] = now;
            if (member == lead)
                pipe.leaderDown = now;
            continue;
        }
        BotDriver::PauseAI(member, 900);
        if (!member->IsStandState())
            member->SetStandState(UNIT_STAND_STATE_STAND);
        uint32& sent = pipe.sent[member->GetGUID()];
        if (member->isMoving() && getMSTimeDiff(sent, now) < 1500)
            continue;
        sent = now;
        WalkDungeonWay(member, to.x, to.y, to.z, true);
    }
}

void OrderService::StepRaidGluth(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.gluth;
    Creature* gluth = nullptr;
    if (run.phase == 2 && lead->GetMapId() == NaxxMap && lead->GetExactDist2d(Middle.x, Middle.y) < 150.0f)
        if (Creature* found = lead->FindNearestCreature(GluthEntry, 140.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            gluth = found;
    if (!gluth && !fight.since)
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> all, tanks, healers, dealers;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() ||
            !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
        if (!member->IsAlive() || member->HasSpiritOfRedemptionAura() || !InRoom(member))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        (role == DungeonRole::Tank ? tanks : role == DungeonRole::Healer ? healers : dealers).push_back(member);
    }
    if (!gluth)
    {
        LOG_INFO(ActivityLog, "activity: the fight with Gluth took {} s", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS);
        for (Player* member : all)
        {
            BotDriver::SetCombatStrategy(member, "naxx", true);
            BotDriver::SetFocusHeal(member, {});
            BotDriver::SetMountAllowed(member, true);
        }
        fight = {};
        return;
    }
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    if (!fight.since)
    {
        fight.since = now;
        LOG_INFO(ActivityLog, "activity: the raid fights Gluth: two tanks for him, {} for his chows", tanks.size() > 2 ? tanks.size() - 2 : 0);
    }
    bool const often = !fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 3000;
    if (often)
    {
        fight.strategyAt = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
    }

    // 1. Who holds what: the leader and the next tank him, the others the chows.
    if (auto it = std::find(tanks.begin(), tanks.end(), lead); it != tanks.end())
        std::rotate(tanks.begin(), it, it + 1);
    std::size_t const mine = tanks.size() > 2 ? 2 : std::min<std::size_t>(tanks.size(), 1);
    std::vector<Player*> const holders(tanks.begin(), tanks.begin() + mine);
    std::vector<Player*> const keepers(tanks.begin() + mine, tanks.end());
    auto contains = [](std::vector<Player*> const& list, Unit const* unit) { return std::find(list.begin(), list.end(), unit) != list.end(); };
    auto busy = [](Player const* member) { return member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->IsCharmed(); };
    auto off = [](Player const* member, Spot const& spot) { return member->GetExactDist2d(spot.x, spot.y); };
    auto go = [&](Player* member, Spot const& spot) { GoFightSpot(member, fight.walks, spot.x, spot.y, FloorZ, now); };
    auto strike = [](Player* member, Unit* target)
    {
        if (BotDriver::IntendedTarget(member) != target)
            BotDriver::Attack(member, target, false);
    };
    auto fan = [](Spot spot, uint32 place, float most)
    {
        float const angle = float(place) * 2.4f, yards = std::min(1.0f + 0.35f * float(place), most);
        spot.x += yards * std::cos(angle);
        spot.y += yards * std::sin(angle);
        return spot;
    };
    std::initializer_list<char const*> const taunts = { "taunt", "hand of reckoning", "growl", "dark command" };

    std::vector<Creature*> healthy, walking;
    std::list<Creature*> list;
    gluth->GetCreatureListWithEntryInGrid(list, ChowEntry, 120.0f);
    for (Creature* chow : list)
        if (chow->IsAlive())
            (chow->GetHealthPct() <= Decimated ? walking : healthy).push_back(chow);
    auto nearer = [gluth](Creature* a, Creature* b) { return a->GetExactDist2d(gluth) < b->GetExactDist2d(gluth); };
    std::sort(healthy.begin(), healthy.end(), nearer);
    std::sort(walking.begin(), walking.end(), nearer);

    // 2. His tanks.
    Unit* const victim = gluth->GetVictim();
    Player* front = nullptr;
    for (Player* tank : holders)
        if (tank->GetGUID() == fight.front)
            front = tank;
    for (Player* tank : holders)
        if (tank == victim)
            front = tank;
    if (!front && !holders.empty())
        front = holders.front();
    if (front)
    {
        fight.front = front->GetGUID();
        run.raidMainTank = front->GetGUID();
        for (Player* tank : holders)
        {
            if (busy(tank))
                continue;
            strike(tank, gluth);
            Spot const& place = tank == front ? FrontPlace : ReliefPlace;
            bool const wounded = tank != front && victim == front && front->GetAuraCount(MortalWound) >= MostWounds && !tank->HasAura(MortalWound) &&
                tank->IsWithinMeleeRange(gluth) && gluth->GetExactDist2d(FrontPlace.x, FrontPlace.y) < 16.0f;
            bool const loose = tank == front && victim != front && !contains(holders, victim);
            if ((wounded || loose) && getMSTimeDiff(fight.swapAt, now) > 2000 && BotDriver::CastFirst(tank, gluth, taunts))
            {
                fight.swapAt = now;
                sRunTrace.RaidEvent("gluth_taunt", tank, gluth, 0, wounded ? 1 : 0);
                continue;
            }
            // (He goes where the tank he is on goes; the other one stands beside it, so a change hardly turns him.)
            if (tank == front ? victim == front && off(tank, place) > 2.5f : off(tank, place) > 3.0f)
                go(tank, place);
        }
    }

    // 3. The chows' tanks. Each new one is taunted as it comes in; none gets near him.
    std::vector<Creature*> loose;
    for (Creature* chow : healthy)
        if (!contains(keepers, chow->GetVictim()))
            loose.push_back(chow);
    std::size_t next = 0;
    for (std::size_t i = 0; i < keepers.size(); ++i)
    {
        Player* const keeper = keepers[i];
        if (busy(keeper))
            continue;
        Spot const place = fan(KeepPlace, uint32(i * 2 + 1), 3.0f);
        Creature* own = nullptr;
        if (next < loose.size())
        {
            Creature* const wild = loose[next];
            if (keeper->GetExactDist2d(wild) < 29.0f && BotDriver::CastFirst(keeper, wild, taunts))
            {
                ++next;
                BotDriver::Attack(keeper, wild, false);
                continue;
            }
            own = wild;
        }
        // (One that is out of a taunt's reach is met half-way.)
        if (own && off(keeper, place) < 22.0f && keeper->GetExactDist2d(own) < 45.0f)
        {
            strike(keeper, own);
            continue;
        }
        if (off(keeper, place) > 4.0f)
        {
            go(keeper, place);
            continue;
        }
        // (The one that hates it least.)
        Creature* target = walking.empty() ? nullptr : walking.back();
        if (!target)
            for (Creature* chow : healthy)
                if (chow->IsWithinMeleeRange(keeper) && (!target || chow->GetThreatMgr().GetThreat(keeper) < target->GetThreatMgr().GetThreat(keeper)))
                    target = chow;
        if (Unit const* const has = BotDriver::IntendedTarget(keeper); target && (!has || !has->IsAlive() || !keeper->IsWithinMeleeRange(has)))
            BotDriver::Attack(keeper, target, false);
    }

    // 4. Healers and damage dealers. (While he walks behind his tank to their corner he hardly strikes it, and it hardly strikes him:
    // the first healing made him turn. So nobody heals before the tank has done its part, unless somebody is about to die.)
    bool const quiet = (!victim || !contains(holders, victim) || gluth->GetThreatMgr().GetThreat(victim) < FirstThreat) &&
        std::none_of(all.begin(), all.end(), [](Player const* member) { return member->GetHealthPct() < 35.0f; });
    fight.quietUntil = quiet ? now + 800 : 0;
    uint32 count = 0;
    for (Player* healer : healers)
    {
        uint32 const i = count++;
        if (often)
        {
            std::list<ObjectGuid> patients;
            if (i % 12 < 5)
                for (Player* tank : holders)
                    patients.push_back(tank->GetGUID());
            else if (i % 12 < 9 && !keepers.empty())
                for (Player* tank : keepers)
                    patients.push_back(tank->GetGUID());
            BotDriver::SetFocusHeal(healer, patients);
        }
        if (busy(healer))
            continue;
        if (Spot const place = fan(i % 12 < 5 ? TankHealers : KeepHealers, i, 4.0f); off(healer, place) > 5.0f)
            go(healer, place);
        if (quiet)
        {
            if (healer->IsNonMeleeSpellCast(false, false, true))
                healer->InterruptNonMeleeSpells(false);
            BotDriver::PauseAI(healer, 450);
        }
    }
    // (Nobody but his tanks strikes him until he stands in their corner, nor whoever would draw him out of it: the whole raid hit him
    // on the way there, he turned on one after the other, and one of them died, 2026-12-27.)
    bool const held = victim && contains(holders, victim) && gluth->GetExactDist2d(FrontPlace.x, FrontPlace.y) < 16.0f;
    if (!held)
        fight.heldAt = 0;
    else if (!fight.heldAt)
        fight.heldAt = now;
    bool const settled = fight.heldAt && getMSTimeDiff(fight.heldAt, now) > 3000;
    float const most = settled ? gluth->GetThreatMgr().GetThreat(victim) : 0.0f;
    count = 0;
    uint32 turned = 0;
    for (Player* member : dealers)
    {
        uint32 const i = count++;
        if (busy(member))
            continue;
        bool const close = BotDriver::FightsInMelee(member);
        if (!close)
            if (Spot const place = fan(CasterPlace, i, 6.0f); off(member, place) > 6.5f)
            {
                go(member, place);
                continue;
            }
        Creature* target = nullptr;
        float const reach = close ? 30.0f : 35.0f;
        // (The first ones on the way to him get the most of them.)
        for (std::size_t n = 0; n < walking.size() && !target; ++n)
            if (Creature* chow = walking[(turned + n) % walking.size()]; member->GetExactDist2d(chow) < reach)
                target = chow;
        if (target)
            ++turned;
        else if (!close && !healthy.empty() && healthy.front()->GetExactDist2d(gluth) < ChowNear)
            target = healthy.front();
        if (!target && gluth->GetThreatMgr().GetThreat(member) >= most * (close ? 0.9f : 1.1f))
        {
            // (On its way too: a warrior ran beside him and his tank and struck him all the while.)
            member->AttackStop();
            if (Spot const place = fan(TankHealers, i, 5.0f); close && !settled && off(member, place) > 6.0f)
                go(member, place);
            else
            {
                if (member->IsNonMeleeSpellCast(false, false, true))
                    member->InterruptNonMeleeSpells(false);
                BotDriver::PauseAI(member, 450);
            }
            continue;
        }
        strike(member, target ? static_cast<Unit*>(target) : gluth);
    }
    if (walking.size() != fight.walking)
    {
        fight.walking = uint32(walking.size());
        sRunTrace.RaidEvent("gluth_chows", lead, gluth, 0, fight.walking, uint32(healthy.size()));
    }
}
