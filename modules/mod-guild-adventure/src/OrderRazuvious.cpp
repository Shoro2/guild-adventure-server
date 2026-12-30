/*
 * Instructor Razuvious (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * His blows kill whoever wears no shield, and his Unbalancing Strike most who do. His two Death Knight Understudies can hold him:
 * their Bone Barrier takes three quarters of every blow (20 of 30 seconds) and their Taunt holds him for 20 seconds (once in 20).
 * An Obedience Crystal, two of them stand in his room, gives a player one of them for at most 90 seconds.
 *
 * What the raid does here: it rests on the landing above his room, out of his sight: his round comes within 17 yards of the
 * crystals. When he walks towards that side one tank goes down the ramp and calls him. Two damage dealers, mages if there are
 * any, stand at a crystal each for the whole fight and lead an Understudy. The two take turns: Bone Barrier, then Taunt,
 * whenever the barrier of the other one runs out. The one that was relieved is taken anew when its time would end during its
 * next turn, so the two never go free together. The raid's tank has him until the first Taunt, and the damage dealers wait for
 * that.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "SpellAuras.h"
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
    constexpr uint32 NaxxMap = 533;
    constexpr uint32 RazuviousEntry = 16061, UnderstudyEntry = 16803, CrystalEntry = 29912;
    constexpr uint32 ForceObedience = 55479, UnderstudyTaunt = 29060, BoneBarrier = 29061, BloodStrike = 61696;
    constexpr float RoomYards = 110.0f;
    constexpr float ClickYards = 4.0f;
    constexpr uint32 PauseMs = 800;
    constexpr uint32 ClickEveryMs = 400;
    constexpr int32 ReliefMs = 2500;                           // left of the other one's barrier when the next takes him
    constexpr int32 AnewMs = 42 * IN_MILLISECONDS;             // two turns: less than this left, and the relieved one is taken anew
    constexpr int32 AnewSafeMs = 9 * IN_MILLISECONDS;          // left of the other one's barrier meanwhile
    constexpr uint32 WaitMs = 15 * IN_MILLISECONDS;            // the damage dealers wait no longer for the first Taunt
    constexpr uint32 HealersWaitMs = 2000;

    struct Spot { float x, y, z; };
    constexpr Spot Landing{ 2828.0f, -3124.0f, 274.0f };       // above his room, 45 yd from his round
    constexpr float LandingYards = 18.0f;
    constexpr Spot CallPlace{ 2803.5f, -3105.0f, 269.2f };     // at the foot of the ramp, where his tank fights him
    constexpr std::array<Spot, 2> Crystals{ { { 2798.35f, -3110.24f, 267.8f }, { 2798.43f, -3088.71f, 267.8f } } };
    constexpr std::array<Spot, 2> Waiting{ { { 2813.0f, -3112.0f, 272.9f }, { 2812.0f, -3104.0f, 272.5f } } };   // up on the ramp
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 RoundMs = 50 * IN_MILLISECONDS;           // one round of his and a half
    constexpr uint32 PullMs = 100 * IN_MILLISECONDS;

    // Who takes the crystal at that place.
    Player* ChooseHand(std::vector<Player*> const& dealers, Spot const& crystal, ObjectGuid const& other)
    {
        Player* best = nullptr;
        float least = 0.0f;
        for (Player* member : dealers)
        {
            if (member->GetGUID() == other || member->IsCharmed() || member->HasUnitState(UNIT_STATE_CONTROLLED))
                continue;
            // (Who leads a pet leaves it to itself for the time.)
            float const cost = (member->getClass() == CLASS_MAGE ? 0.0f : BotDriver::FightsInMelee(member) ? 80.0f : 40.0f) +
                member->GetExactDist2d(crystal.x, crystal.y);
            if (!best || cost < least)
                best = member, least = cost;
        }
        return best;
    }
}

bool OrderService::StepRazuviousPull(Player* leader, BotRuntime& rt, std::vector<Player*> const& group)
{
    auto& fight = rt.dungeon.razuvious;
    Creature* raz = leader->FindNearestCreature(RazuviousEntry, RoomYards, true);
    if (!raz || raz->IsInCombat() || leader->IsInCombat() ||
        std::any_of(group.begin(), group.end(), [](Player* member) { return !member->IsAlive(); }))
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (fight.goAt)
    {
        rt.why = "In Naxxramas: calls Instructor Razuvious when his round brings him near";
        return true;
    }
    if (!fight.gatherAt)
        fight.gatherAt = now;
    std::string who;
    uint32 const count = AskFullRest(leader, group, Landing.x, Landing.y, LandingYards, who);
    if (count && getMSTimeDiff(fight.gatherAt, now) < RestMs)
    {
        rt.why = Acore::StringFormat("In Naxxramas: the raid rests above Instructor Razuvious' room ({} not ready: {})", count, who);
        return true;
    }
    fight.goAt = now;
    LOG_INFO(ActivityLog, "activity: {}'s raid waits above Instructor Razuvious' room for him to come near{}", leader->GetName(),
        count ? Acore::StringFormat(" ({} not ready: {})", count, who) : "");
    return true;
}

void OrderService::StepRaidRazuvious(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.razuvious;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    Creature* raz = lead->GetMapId() == NaxxMap && run.phase == 2 ? lead->FindNearestCreature(RazuviousEntry, RoomYards, true) : nullptr;
    Creature* const waiting = raz && !raz->IsInCombat() && !fight.since && fight.goAt ? raz : nullptr;
    if (raz && !raz->IsInCombat())
        raz = nullptr;
    if (!raz && !fight.since && !fight.goAt)
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> all, dealers, healers;
    bool hurt = false;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        all.push_back(member);
        if (!member->IsAlive())
            continue;
        hurt = hurt || member->GetHealthPct() < 70.0f;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        if (role == DungeonRole::None)
            dealers.push_back(member);
        else if (role == DungeonRole::Healer)
            healers.push_back(member);
    }
    if (waiting)
    {
        // Everybody stays where it is but the tank that calls him and the two that wait on the ramp for their crystals.
        if (getMSTimeDiff(fight.goAt, now) > PullMs || !lead->IsAlive() || dealers.size() < 2)
        {
            fight = {};
            return;
        }
        run.raidHoldUntil = now + 800;
        for (Player* member : all)
            BotDriver::PauseAI(member, PauseMs);
        for (std::size_t i = 0; i < Crystals.size(); ++i)
        {
            auto hand = std::find_if(dealers.begin(), dealers.end(), [&](Player* member) { return member->GetGUID() == fight.hands[i]; });
            Player* const player = hand != dealers.end() ? *hand : ChooseHand(dealers, Crystals[i], fight.hands[1 - i]);
            if (!player)
                continue;
            fight.hands[i] = player->GetGUID();
            if (player->GetExactDist2d(Waiting[i].x, Waiting[i].y) > 2.0f)
                GoFightSpot(player, fight.walks, Waiting[i].x, Waiting[i].y, Waiting[i].z, now);
        }
        // (He walks 2758 -3092, 2773 -3086, 2784 -3101, 2773 -3113, 2759 -3107: towards the ramp between the second and the third.)
        if (!fight.calledAt && ((waiting->GetPositionX() > 2774.0f && waiting->GetPositionY() > -3099.0f) || getMSTimeDiff(fight.goAt, now) > RoundMs))
            fight.calledAt = now;
        if (!fight.calledAt || BotDriver::CastFirst(lead, waiting, { "heroic throw", "taunt", "hand of reckoning", "growl", "dark command", "shoot" }))
            return;
        if (lead->GetExactDist2d(CallPlace.x, CallPlace.y) > 1.5f)
            GoFightSpot(lead, fight.walks, CallPlace.x, CallPlace.y, CallPlace.z, now);
        return;
    }
    if (!raz && !fight.since)
    {
        fight = {};
        return;
    }
    if (!raz)
    {
        LOG_INFO(ActivityLog, "activity: the fight with Instructor Razuvious took {} s, his Understudies held him in {} turns",
            getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.turns);
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", true);
        fight = {};
        return;
    }
    if (!fight.since)
        fight.since = now;
    // (Playerbots' own rule has the tanks take the crystals, the one he is on as well.)
    if (!fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 3000)
    {
        fight.strategyAt = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
    }

    // 1. Who stands at which crystal.
    std::list<Creature*> crystals;
    raz->GetCreatureListWithEntryInGrid(crystals, CrystalEntry, RoomYards);
    crystals.sort([](Creature const* a, Creature const* b) { return a->GetSpawnId() < b->GetSpawnId(); });
    struct Hand { Player* player = nullptr; Creature* crystal = nullptr; Creature* understudy = nullptr; int32 left = 0; };
    std::array<Hand, 2> hands{};
    std::size_t index = 0;
    for (Creature* crystal : crystals)
    {
        if (index >= hands.size())
            break;
        Hand& hand = hands[index];
        ObjectGuid& chosen = fight.hands[index];
        ObjectGuid const& other = fight.hands[1 - index];
        ++index;
        hand.crystal = crystal;
        for (Player* member : dealers)
            if (member->GetGUID() == chosen)
                hand.player = member;
        if (!hand.player)
        {
            hand.player = ChooseHand(dealers, { crystal->GetPositionX(), crystal->GetPositionY(), crystal->GetPositionZ() }, other);
            if (!hand.player)
                continue;
            chosen = hand.player->GetGUID();
            LOG_INFO(ActivityLog, "activity: {} takes an Obedience Crystal, for a Death Knight Understudy to hold Instructor Razuvious", hand.player->GetName());
        }
        if (Unit* charm = hand.player->GetCharm(); charm && charm->IsAlive() && charm->GetEntry() == UnderstudyEntry)
            if (Aura const* aura = charm->GetAura(ForceObedience, hand.player->GetGUID()))
            {
                hand.understudy = charm->ToCreature();
                hand.left = aura->GetDuration();
            }
    }

    // 2. The two take turns.
    Unit const* const victim = raz->GetVictim();
    auto barrierLeft = [](Unit const* unit)
    {
        Aura const* barrier = unit ? unit->GetAura(BoneBarrier) : nullptr;
        return barrier ? barrier->GetDuration() : 0;
    };
    bool const holds = std::any_of(hands.begin(), hands.end(), [&](Hand const& hand) { return hand.understudy && hand.understudy == victim; });
    if (holds && !fight.held)
    {
        fight.held = true;
        LOG_INFO(ActivityLog, "activity: a Death Knight Understudy holds Instructor Razuvious after {:.1f} s: the raid strikes",
            float(getMSTimeDiff(fight.since, now)) / IN_MILLISECONDS);
    }
    bool taunted = false;
    for (std::size_t i = 0; i < hands.size(); ++i)
    {
        Hand& hand = hands[i];
        if (!hand.player || !hand.crystal || hand.player->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        Hand const& other = hands[1 - i];
        BotDriver::PauseAI(hand.player, PauseMs);
        if (hand.understudy)
        {
            Creature* const mine = hand.understudy;
            if (mine != victim && other.understudy && other.understudy == victim && barrierLeft(victim) > AnewSafeMs && hand.left < AnewMs)
            {
                hand.player->InterruptNonMeleeSpells(true);
                fight.clickAt[i] = 0;
                continue;
            }
            if (mine->GetVictim() != raz)
                mine->Attack(raz, true);
            if (!mine->IsWithinMeleeRange(raz))
            {
                if (!mine->isMoving() || getMSTimeDiff(fight.walkAt[i], now) > 500)
                {
                    fight.walkAt[i] = now;
                    float const angle = raz->GetAngle(mine);
                    mine->GetMotionMaster()->MovePoint(0, raz->GetPositionX() + 2.0f * std::cos(angle), raz->GetPositionY() + 2.0f * std::sin(angle),
                        raz->GetPositionZ(), FORCED_MOVEMENT_RUN);
                }
                continue;
            }
            mine->SetInFront(raz);
            bool const relieve = !holds || (mine != victim && barrierLeft(victim) <= ReliefMs);
            if (relieve && !taunted && !mine->HasSpellCooldown(UnderstudyTaunt))
            {
                if (!mine->HasAura(BoneBarrier) && !mine->HasSpellCooldown(BoneBarrier))
                    mine->CastSpell(mine, BoneBarrier, false);
                if (mine->CastSpell(raz, UnderstudyTaunt, false) == SPELL_CAST_OK)
                {
                    taunted = true;
                    ++fight.turns;
                }
            }
            else if (mine == victim && !mine->HasAura(BoneBarrier) && !mine->HasSpellCooldown(BoneBarrier))
                mine->CastSpell(mine, BoneBarrier, false);
            else if (!mine->HasSpellCooldown(BloodStrike))
                mine->CastSpell(raz, BloodStrike, false);
            continue;
        }
        if (hand.player->GetExactDist2d(hand.crystal) > ClickYards)
        {
            GoFightSpot(hand.player, fight.walks, hand.crystal->GetPositionX(), hand.crystal->GetPositionY(), hand.crystal->GetPositionZ(), now);
            continue;
        }
        if (hand.player->isMoving())
            hand.player->StopMoving();
        if (hand.player->IsNonMeleeSpellCast(false, false, true) && !hand.player->GetCharm())
            hand.player->InterruptNonMeleeSpells(false);
        if (!fight.clickAt[i] || getMSTimeDiff(fight.clickAt[i], now) > ClickEveryMs)
        {
            fight.clickAt[i] = now;
            hand.crystal->HandleSpellClick(hand.player);
            break;                                              // (one at a time: a click takes hold of both for a moment)
        }
    }

    // 3. Nobody strikes him before the first Taunt: his tank has had no time for more than his attention. (Nor does a healer do
    // anything in the first two seconds unless somebody is hurt: the tank's Taunt missed, and a blessing brought him to a paladin.)
    if (!fight.held && !hurt && getMSTimeDiff(fight.since, now) < HealersWaitMs)
        for (Player* healer : healers)
            BotDriver::PauseAI(healer, 400);
    if (!fight.held && getMSTimeDiff(fight.since, now) < WaitMs)
        for (Player* member : dealers)
            if (member->GetGUID() != fight.hands[0] && member->GetGUID() != fight.hands[1])
            {
                BotDriver::PauseAI(member, 500);
                if (member->GetVictim())
                    member->AttackStop();
                if (member->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
                    member->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
            }
}
