/*
 * Princess Huhuran's last third (Temple of Ahn'Qiraj) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What she does (boss_huhuran.cpp): below 30 % of her health a Poison Bolt hits the fifteen nearest every two seconds, 1000 to
 * 2000 each. Those are her tanks and the melee. When a Noxious Poison (26053: up to 750 every two seconds, for eight seconds)
 * has landed among them just before, both together take more than the healers give back: a rogue went from full health to
 * nothing in seven seconds, though thirty members were unhurt.
 *
 * What the raid does here, four times a second:
 *  - Whoever would not live through the next bolt takes its Healthstone or its potion at once, not at the usual share of its
 *    health.
 *  - A few warlocks and mages in good health step up to her when the bolts are near: so there are more than fifteen beside
 *    her, and one of them can step back.
 *  - A damage dealer (one of these casters too) whom the next bolt would kill, and who has nothing left to take, steps back
 *    behind the fifteen nearest. It comes in again when it can take two bolts.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 TempleMap = 531, HuhuranEntry = 15509, NoxiousPoison = 26053;
    constexpr float BoltsBelow = 30.0f;          // percent of her health
    constexpr float AheadPct = 5.0f;             // the others step up to her so much earlier
    constexpr uint32 BoltMost = 2000, PoisonMost = 750;
    constexpr std::size_t BoltTargets = 15;
    constexpr std::size_t StandIns = 4;
    constexpr float InnerYards = 12.0f;          // who stands nearer counts among the fifteen
    constexpr float StandInYards = 8.5f;
    constexpr float OutYards = 18.0f;            // (the healers and the others stand 23 yards from her and more)
    constexpr uint32 PauseMs = 450;
    constexpr uint32 DrinkLookMs = 1000;
    constexpr uint32 LeastOutMs = 1500;
}

void OrderService::StepHuhuranBolts(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.huhuran;
    if (lead->GetMapId() != TempleMap)
        return;
    Creature* huhuran = lead->FindNearestCreature(HuhuranEntry, 100.0f, true);
    AdventureGuild* guild = nullptr;
    if (huhuran && huhuran->IsInCombat() && !huhuran->IsInEvadeMode() && huhuran->GetHealthPct() < BoltsBelow + AheadPct)
        guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
    {
        if (fight.since)
        {
            LOG_INFO(ActivityLog, "activity: the raid is through with Huhuran's bolts: {} stepped back from them, {} took a stone or a potion in time",
                fight.steppedBack, fight.drinks);
            fight = {};
        }
        return;
    }
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> all, melee, casters;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive())
            continue;
        all.push_back(member);
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        if (role == DungeonRole::Tank || role == DungeonRole::Healer || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        if (BotDriver::FightsInMelee(member))
            melee.push_back(member);
        else if (member->getClass() == CLASS_WARLOCK || member->getClass() == CLASS_MAGE)
            casters.push_back(member);
    }
    auto place = [&](Player* member, float yards)
    {
        float const angle = huhuran->GetAngle(member);
        GoFightSpot(member, fight.walks, huhuran->GetPositionX() + yards * std::cos(angle), huhuran->GetPositionY() + yards * std::sin(angle),
            member->GetPositionZ(), now);
    };
    if (!fight.since)
    {
        fight.since = now;
        std::erase_if(casters, [](Player* member) { return member->GetHealthPct() < 80.0f || member->HasAura(NoxiousPoison); });
        std::sort(casters.begin(), casters.end(), [](Player* a, Player* b) { return a->GetHealth() > b->GetHealth(); });
        if (casters.size() > StandIns)
            casters.resize(StandIns);
        std::string names;
        for (Player* member : casters)
        {
            fight.standIns.insert(member->GetGUID());
            names += (names.empty() ? "" : ", ") + member->GetName();
        }
        LOG_INFO(ActivityLog, "activity: the raid waits for Huhuran's bolts: {} step up to her, so that others can step back",
            names.empty() ? "none" : names);
    }

    // What the next bolt and the poison may take from it.
    auto next = [](Player* member) { return BoltMost + (member->HasAura(NoxiousPoison) ? PoisonMost : 0); };
    auto controlled = [](Player* member) { return member->IsCharmed() || member->HasUnitState(UNIT_STATE_CONTROLLED); };
    bool const bolts = huhuran->GetHealthPct() < BoltsBelow + 1.0f;
    std::size_t inside = 0;
    for (Player* member : all)
        if (!fight.out.count(member->GetGUID()) && member->GetExactDist(huhuran) < InnerYards)
            ++inside;

    if (bolts)
        for (Player* member : all)
        {
            if (member->GetHealth() >= next(member) || member->GetExactDist(huhuran) > OutYards || !sGuildBotHolder.IsAIPlayed(member->GetGUID()) ||
                controlled(member))
                continue;
            uint32& looked = fight.drinkAt[member->GetGUID()];
            BotRuntime* state = FindRuntime(member->GetGUID());
            if (!state || (looked && getMSTimeDiff(looked, now) < DrinkLookMs))
                continue;
            looked = now;
            uint32 const before = member->GetHealth();
            state->drinkBelow = next(member);
            state->nextPotion = 0;
            StepPotion(member, *state);
            state->drinkBelow = 0;
            if (member->GetHealth() > before)
                ++fight.drinks;
        }

    // (Those who stepped up to her step back as the melee do: a warlock was down to 6 % where a rogue would have been healed.)
    std::vector<Player*> struck = melee;
    for (Player* member : casters)
        if (fight.standIns.count(member->GetGUID()))
            struck.push_back(member);
    for (Player* member : struck)
    {
        ObjectGuid const guid = member->GetGUID();
        if (controlled(member) || member == huhuran->GetVictim())
        {
            fight.out.erase(guid);
            continue;
        }
        auto const out = fight.out.find(guid);
        if (out == fight.out.end())
        {
            if (!bolts || member->GetHealth() >= next(member) || inside <= BoltTargets)
                continue;
            fight.out[guid] = now;
            ++fight.steppedBack;
            --inside;
        }
        else if (getMSTimeDiff(out->second, now) >= LeastOutMs && (member->GetHealth() >= next(member) + BoltMost || member->GetHealthPct() > 80.0f))
        {
            fight.out.erase(out);
            ++inside;
            continue;
        }
        bool const caster = fight.standIns.count(guid) != 0;
        if (!caster)
            member->AttackStop();
        if (member->GetExactDist2d(huhuran) < OutYards - 1.5f)
            place(member, OutYards);
        else if (!caster)
            BotDriver::PauseAI(member, PauseMs);
    }

    // (They cast from there as from anywhere else.)
    for (Player* member : casters)
        if (fight.standIns.count(member->GetGUID()) && !fight.out.count(member->GetGUID()) && !controlled(member) &&
            (member->GetExactDist2d(huhuran) > InnerYards - 1.5f || member->GetExactDist2d(huhuran) < StandInYards - 4.0f))
            place(member, StandInYards);
}
