/*
 * Patchwerk (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_patchwerk.cpp, ClassicNaxx.cpp): he walks up and down his corridor, with a stop at both ends. In the
 * fight he hits, about once a second, one of the three highest on his threat list besides his victim that stand within his
 * reach: the one with the most health, for most of what a tank has. After six minutes he goes berserk.
 *
 * What the raid does here: it rests before the corridor (at the end of it the raid has come to), and goes in when he has just left this end of
 * it. It stands ready when he comes back: his tank in front, the other tanks beside it, healers and casters 28 yards from
 * him. The other tanks stay at his feet and at the top of his list, so the strikes go round among them; each of them has
 * healers of its own. Damage dealers begin when the tanks have had him for some seconds, and who fights in melee stays
 * below the threat of the last of these tanks.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "FightEscape.h"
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
#include "SpellAuras.h"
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
    constexpr uint32 NaxxMap = 533, PatchwerkEntry = 16028, ShieldWall = 871;
    constexpr uint32 PauseMs = 450;
    // Before the pull this step comes once a second only: with 450 ms their own follow led the raid back to the tank in between,
    // and it walked to and fro for minutes, 2026-12-27.
    constexpr uint32 PullPauseMs = 1300;

    struct Spot { float x, y; };
    struct End
    {
        Spot harbour;       // before the corridor (ApproachPlaceOf)
        Spot roundEnd;      // where he turns round
        Spot tank, melee, ranged;
        float back;         // which way the other tanks stand behind the first one
    };
    // From Grobbulus' side, round the corridor's corner.
    constexpr End East = { { 3290.0f, -3285.0f }, { 3294.0f, -3233.0f }, { 3268.0f, -3232.0f }, { 3280.0f, -3233.0f }, { 3290.0f, -3233.0f }, 3.0f };
    // From the entrance of the wing: he turns round short of the slime. The rows of Living Poisons begin 25 yards behind the tank.
    constexpr End West = { { 3071.0f, -3176.0f }, { 3103.0f, -3146.0f }, { 3104.0f, -3148.0f }, { 3093.0f, -3154.0f }, { 3083.0f, -3161.0f }, -3.0f };
    constexpr float WestOf = 3190.0f;
    constexpr float FloorZ = 294.1f;
    constexpr uint32 RestMs = 150 * IN_MILLISECONDS;
    constexpr uint32 LeadMs = 8 * IN_MILLISECONDS;      // the tanks have him alone for this long
    constexpr float ReadyPct = 90.0f;
}

// Where a member stands when he comes: the tanks towards him, healers and casters farthest off.
static Spot PatchwerkPlace(End const& end, DungeonRole role, bool melee, uint32 count)
{
    float const angle = float(count) * 2.4f;
    if (role == DungeonRole::Tank)
        return count == 0 ? end.tank : Spot{ end.tank.x + end.back, end.tank.y + 3.0f * float(int32(count) - 2) };
    Spot const& middle = role != DungeonRole::Healer && melee ? end.melee : end.ranged;
    float const yards = std::min(1.0f + 0.25f * float(count), 4.0f);
    return { middle.x + yards * std::cos(angle), middle.y + yards * std::sin(angle) };
}

void OrderService::GoPatchwerk(Player* member, BotRuntime& rt, float x, float y, uint32 now)
{
    auto& sent = rt.dungeon.patchwerk.sent[member->GetGUID()];
    BotDriver::PauseAI(member, rt.dungeon.patchwerk.since ? PauseMs : PullPauseMs);
    if (member->isMoving() && sent && getMSTimeDiff(sent, now) < 1200)
        return;
    BotDriver::SetMountAllowed(member, false);
    if (!member->IsStandState())
        member->SetStandState(UNIT_STAND_STATE_STAND);
    if (member->IsNonMeleeSpellCast(false, false, true))
        member->InterruptNonMeleeSpells(false);
    float const z = member->GetMap()->GetHeight(member->GetPhaseMask(), x, y, FloorZ + 4.0f, true, 14.0f);
    sent = now;
    if (!WalkDungeonWay(member, x, y, z > INVALID_HEIGHT ? z : FloorZ, true))
        sRunTrace.RaidNote(member->GetGUID(), "move", "patchwerk_no_way", 0, x, y, FloorZ);
}

// Before the pull. True while this step leads the raid.
// Whoever pulls him has every living creature of his wing at the raid (instance_naxxramas.cpp, BOSS_PATCHWERK in progress: the
// packs of the outer ring too, a hundred yards off). Twenty-four of them came with him and the raid was dead in 20 s, 2026-12-27.
Creature* OrderService::PatchwerkSweepTarget(Player* leader, BotRuntime& rt, bool& wait)
{
    auto& fight = rt.dungeon.patchwerk;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    wait = false;
    constexpr uint32 SweepMaxMs = 25 * MINUTE * IN_MILLISECONDS, TargetMs = 3 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 Called[] = { 16017, 16018, 16020, 16021, 16022, 16029 };
    constexpr float RoundEndX = 3103.0f, RoundEndY = -3146.0f;
    if (!fight.sweepAt)
        fight.sweepAt = now;
    Creature* next = nullptr;
    std::size_t left = 0;
    for (uint32 entry : Called)
    {
        std::list<Creature*> found;
        leader->GetCreatureListWithEntryInGrid(found, entry, 300.0f);
        for (Creature* one : found)
        {
            // (Those before his wing do not answer him.)
            if (!one->IsAlive() || !leader->IsValidAttackTarget(one) || fight.sweepSkip.count(one->GetGUID()) ||
                ((entry == 16018 || entry == 16029) && one->GetPositionY() <= -3258.0f))
                continue;
            ++left;
            // (The one it chose stays the next one until it is dead.)
            if (one->GetGUID() == fight.sweepTarget)
                next = one;
            else if (!next || (next->GetGUID() != fight.sweepTarget && leader->GetExactDist2d(one) < leader->GetExactDist2d(next)))
                next = one;
        }
    }
    if (!next || getMSTimeDiff(fight.sweepAt, now) > SweepMaxMs)
    {
        fight.swept = true;
        LOG_INFO(ActivityLog, "activity: Patchwerk's wing is cleared before his pull: {} left after {} s", left,
            getMSTimeDiff(fight.sweepAt, now) / IN_MILLISECONDS);
        return nullptr;
    }
    // A Bile Retcher beside a pack goes first: with two of them in the pack's fight the vomit of both came down on the same melee
    // fighters, and two rogues were dead (2026-12-30: eight at once). One on a round only when it is here.
    if (constexpr uint32 Retcher = 16018; next->GetEntry() != Retcher && !leader->IsInCombat())
    {
        constexpr float BesideYards = 28.0f, HereYards = 45.0f;
        std::list<Creature*> retchers;
        next->GetCreatureListWithEntryInGrid(retchers, Retcher, BesideYards);
        Creature* first = nullptr;
        for (Creature* one : retchers)
            if (one->IsAlive() && !one->IsInCombat() && leader->IsValidAttackTarget(one) && !fight.sweepSkip.count(one->GetGUID()) &&
                one->GetPositionY() > -3258.0f && (one->GetDefaultMovementType() != WAYPOINT_MOTION_TYPE || leader->IsWithinDistInMap(one, HereYards)) &&
                (!first || leader->GetExactDist2d(one) < leader->GetExactDist2d(first)))
                first = one;
        if (first)
        {
            LOG_INFO(ActivityLog, "activity: the raid takes {} first: it stands {:.0f} yd from {} in Patchwerk's wing", first->GetName(),
                first->GetExactDist2d(next), next->GetName());
            next = first;
        }
    }
    if (next->GetGUID() != fight.sweepTarget)
    {
        if (!fight.sweepTarget)
            LOG_INFO(ActivityLog, "activity: the raid clears Patchwerk's wing first: {} creatures there would come with him", left);
        fight.sweepTarget = next->GetGUID();
        fight.sweepTargetAt = now;
    }
    else if (getMSTimeDiff(fight.sweepTargetAt, now) > TargetMs)
    {
        LOG_INFO(ActivityLog, "activity: the raid leaves {} in Patchwerk's wing: not reached in {} s", next->GetName(), TargetMs / IN_MILLISECONDS);
        fight.sweepSkip.insert(next->GetGUID());
        return next;
    }
    // Near this end of his round only while he is far from it.
    if (Creature const* patchwerk = leader->FindNearestCreature(16028, 300.0f, true); patchwerk && !patchwerk->IsInCombat())
    {
        float const off = patchwerk->GetExactDist2d(RoundEndX, RoundEndY);
        bool const leaves = off > fight.sweepOff;
        fight.sweepOff = off;
        wait = next->GetExactDist2d(RoundEndX, RoundEndY) < 75.0f && !(leaves ? off > 40.0f : off > 130.0f);
        if (wait)
            fight.sweepTargetAt = now;
    }
    return next;
}

// Four times a second, while the raid clears his wing: whoever stands where he turns round goes back to the raid's dry place when he
// comes, in a fight too, and the tanks take their foes along. (The next target was only chosen while he was far; the fight for it
// went on for 40 yards, and he found the raid at his end with half its mana. His wing came with him: two wipes, 2026-12-28.)
void OrderService::StepPatchwerkRound(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.patchwerk;
    constexpr float RoundYards = 33.0f, ComesYards = 130.0f, GoneYards = 40.0f;
    bool const before = fight.comes;
    fight.comes = false;
    if (!run.id || lead->GetMapId() != NaxxMap || fight.since || fight.crossAt || lead->GetPositionX() > WestOf)
        return;
    Creature const* const patchwerk = lead->FindNearestCreature(PatchwerkEntry, 300.0f, true);
    if (!patchwerk || patchwerk->IsInCombat())
        return;
    Spot const& end = West.roundEnd;
    float const off = patchwerk->GetExactDist2d(end.x, end.y);
    if (std::fabs(off - fight.roundOff) > 0.3f)
    {
        fight.leaving = fight.roundOff && off > fight.roundOff;
        fight.roundOff = std::max(off, 0.1f);
    }
    if (fight.leaving ? off > GoneYards : off > ComesYards)
        return;
    fight.comes = true;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    // Away from him, on the side where the raid is. (All went to the dry place south of it, from a fight north of it past his feet.)
    auto dry = [&](float angle, float yards, float& x, float& y)
    {
        x = end.x + yards * std::cos(angle);
        y = end.y + yards * std::sin(angle);
        float const z = lead->GetMap()->GetHeight(lead->GetPhaseMask(), x, y, FloorZ + 4.0f, true, 14.0f);
        return z > INVALID_HEIGHT && std::fabs(z - FloorZ) < 4.0f && !Escape::SlimeNear(lead, x, y, z, 3.0f) &&
            lead->GetMap()->isInLineOfSight(end.x, end.y, FloorZ + 2.0f, x, y, z + 2.0f, lead->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
    };
    auto roomFrom = [&](float fromX, float fromY, float& x, float& y)
    {
        constexpr float RoomYards = 39.0f, StepAngle = 0.3f;
        float const straight = std::atan2(fromY - end.y, fromX - end.x);
        for (uint8 step = 0; step < 13; ++step)
            if (dry(straight + (step % 2 ? 1.0f : -1.0f) * StepAngle * float((step + 1) / 2), RoomYards, x, y))
                return;
        x = West.harbour.x;
        y = West.harbour.y;
    };
    if (!before)
    {
        float mx = 0.0f, my = 0.0f;
        uint32 alive = 0;
        for (ObjectGuid const& guid : run.groupGuids)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() && member->FindMap() == lead->FindMap() && member->IsAlive())
            {
                mx += member->GetPositionX();
                my += member->GetPositionY();
                ++alive;
            }
        roomFrom(mx / float(std::max(alive, 1u)), my / float(std::max(alive, 1u)), fight.roomX, fight.roomY);
    }
    uint32 there = 0, count = 0;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || member->IsBeingTeleported() ||
            member->HasUnitState(UNIT_STATE_CONTROLLED) || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        ++count;
        if (member->GetExactDist2d(end.x, end.y) < RoundYards)
        {
            ++there;
            float const angle = float(count) * 2.4f, yards = std::min(1.0f + 0.2f * float(count), 4.0f);
            float x = fight.roomX, y = fight.roomY;
            // (Whose way there leads past his end goes straight away from it.)
            float const wx = x - member->GetPositionX(), wy = y - member->GetPositionY(), length = std::max(std::hypot(wx, wy), 0.1f);
            float const on = std::clamp(((end.x - member->GetPositionX()) * wx + (end.y - member->GetPositionY()) * wy) / length, 0.0f, length);
            if (float const past = std::hypot(member->GetPositionX() + wx * on / length - end.x, member->GetPositionY() + wy * on / length - end.y);
                past < 20.0f && past < member->GetExactDist2d(end.x, end.y) - 3.0f)
                roomFrom(member->GetPositionX(), member->GetPositionY(), x, y);
            GoPatchwerk(member, rt, x + yards * std::cos(angle), y + yards * std::sin(angle), now);
            continue;
        }
        // Nobody runs in after a foe that is still there.
        Unit* const target = member->IsInCombat() ? BotDriver::IntendedTarget(member) : nullptr;
        if (target && BotDriver::FightsInMelee(member) && target->GetExactDist2d(end.x, end.y) < RoundYards)
        {
            if (member->isMoving())
                member->StopMoving();
            BotDriver::PauseAI(member, PauseMs);
        }
    }
    if (there)
    {
        run.raidHoldUntil = std::max(run.raidHoldUntil, now + 800);
        run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
        if (!before)
            LOG_INFO(ActivityLog, "activity: Patchwerk comes back to this end of his round ({:.0f} yd): {} of the raid make room for him", off, there);
    }
}

bool OrderService::StepPatchwerkPull(AdventureGuild& guild, Player* leader, BotRuntime& rt, std::vector<Player*> const& group,
    Creature* patchwerk)
{
    auto& run = rt.dungeon;
    auto& fight = run.patchwerk;
    if (!patchwerk || !patchwerk->IsAlive() || patchwerk->IsInCombat() || leader->IsInCombat())
        return false;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!fight.gatherAt)
        fight.west = leader->GetPositionX() < WestOf;
    End const& end = fight.west ? West : East;
    float const off = patchwerk->GetExactDist2d(end.roundEnd.x, end.roundEnd.y);
    bool const leaves = fight.lastOff && off > fight.lastOff + 0.2f;
    if (!fight.lastOff || std::fabs(off - fight.lastOff) > 0.2f)
        fight.lastOff = std::max(off, 0.1f);
    if (!fight.gatherAt)
        fight.gatherAt = now;
    if (!fight.crossAt)
    {
        std::string waits;
        uint32 count = 0;
        for (Player* member : group)
        {
            if (!member->IsAlive())
                return false;
            bool const away = member->GetExactDist2d(end.harbour.x, end.harbour.y) > 30.0f;
            bool const tired = member->GetHealthPct() < ReadyPct ||
                (member->getPowerType() == POWER_MANA && member->GetPowerPct(POWER_MANA) < ReadyPct);
            if (!away && !tired)
                continue;
            if (++count <= 3)
                waits += (waits.empty() ? "" : ", ") + member->GetName();
        }
        rt.why = count ? Acore::StringFormat("In {}: the raid rests before Patchwerk's corridor ({} not ready: {})", "Naxxramas", count, waits) :
            "In Naxxramas: the raid waits until Patchwerk has left this end of his corridor";
        if (count && getMSTimeDiff(fight.gatherAt, now) < RestMs)
            return true;
        if (off < 45.0f || (!leaves && off < 120.0f))
            return true;
        fight.crossAt = now;
        LOG_INFO(ActivityLog, "activity: the raid goes into Patchwerk's corridor behind him ({:.0f} yd from this end of it) and waits for him there", off);
    }
    uint32 tanks = 0, melee = 0, ranged = 0, away = 0;
    for (Player* member : group)
    {
        if (!member->IsAlive() || !sGuildBotHolder.IsAIPlayed(member->GetGUID()))
            continue;
        GuildBot const* bot = guild.FindMember(member->GetGUID());
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(member->GetGUID());
        bool const close = BotDriver::FightsInMelee(member);
        uint32& count = role == DungeonRole::Tank ? tanks : role != DungeonRole::Healer && close ? melee : ranged;
        // (The leader's own place is the first one: it is the tank that takes him.)
        if (role == DungeonRole::Tank && !tanks && member != leader)
            ++tanks;
        Spot const place = PatchwerkPlace(end, role, close, member == leader ? 0 : count);
        if (member != leader || role != DungeonRole::Tank)
            ++count;
        else
            tanks = std::max<uint32>(tanks, 1);
        if (member->GetExactDist2d(place.x, place.y) > 2.5f)
        {
            ++away;
            GoPatchwerk(member, rt, place.x, place.y, now);
        }
        // (Who has drunk enough stands; who has not goes on until he is near.)
        else if (off < 60.0f || (member->GetHealthPct() >= 98.0f &&
            (member->getPowerType() != POWER_MANA || member->GetPowerPct(POWER_MANA) >= 98.0f)))
            BotDriver::PauseAI(member, PullPauseMs);
    }
    rt.why = Acore::StringFormat("In Naxxramas: the raid waits for Patchwerk in his corridor ({} on the way to their places)", away);
    if (!leaves && patchwerk->GetExactDist2d(leader) < 32.0f && patchwerk->IsWithinLOSInMap(leader))
    {
        BotDriver::Attack(leader, patchwerk, false);
        return false;
    }
    return true;
}

// Four to seven thousand every 1.2 s, on tanks with 7300 to 7900: a heal begun after a strike lands after the next one. (A tank of 7619
// took 5440 and, two seconds later, 6710, with one small heal in between, while its healers had cast once in four seconds,
// 2026-12-27.) So every healer always has a great heal under way for its tank, and breaks it off in its last moment when nobody
// needs it: that costs no mana.
void OrderService::HealPatchwerkTanks(std::vector<Player*> const& healers, std::vector<Player*> const& takers, BotRuntime& rt)
{
    auto& fight = rt.dungeon.patchwerk;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    struct Great { char const* name; uint32 amount; };
    auto greatOf = [](uint8 playerClass) -> Great
    {
        switch (playerClass)
        {
            case CLASS_PRIEST: return { "greater heal", 3400 };
            case CLASS_PALADIN: return { "holy light", 3700 };
            case CLASS_SHAMAN: return { "healing wave", 3000 };
            default: return { "healing touch", 3400 };
        }
    };
    constexpr int32 LastMomentMs = 300;
    // (Below 900 at first: two great heals were broken off with 510 missing, and a strike of 7451 killed the tank of 7729, 2026-12-28.)
    constexpr uint32 FullBelow = 250, ManaKept = 900;
    constexpr float DyingPct = 34.0f;
    // The strikes go to the healthiest of three, so two of them take nearly all in turn while the third stands there at full health:
    // its four healers broke off one heal after the other, and the tank beside it had two seconds for 6300 health, 2026-12-30.
    // Healers whose own tank is full and has not been struck lately heal those that are.
    constexpr uint32 LatelyMs = 7 * IN_MILLISECONDS, StrikeDrop = 2500;
    for (Player* taker : takers)
    {
        auto& [at, health] = fight.struck[taker->GetGUID()];
        if (health > taker->GetHealth() + StrikeDrop)
            at = now;
        health = taker->GetHealth();
    }
    auto lately = [&](Player* taker)
    {
        uint32 const at = fight.struck[taker->GetGUID()].first;
        return at && getMSTimeDiff(at, now) < LatelyMs;
    };
    auto healed = [&](Player* healer) -> Player*
    {
        Spell* const running = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!running || running->getState() != SPELL_STATE_PREPARING || !running->GetSpellInfo()->IsPositive())
            return nullptr;
        auto const target = std::find_if(takers.begin(), takers.end(), [&](Player* p) { return p->GetGUID() == running->m_targets.GetUnitTargetGUID(); });
        return target == takers.end() ? nullptr : *target;
    };
    std::unordered_map<ObjectGuid, uint32> underWay; // great heals begun for each of them
    for (Player* healer : healers)
        if (Player* target = healed(healer))
            ++underWay[target->GetGUID()];
    std::unordered_map<ObjectGuid, uint32> lands; // what lands on each of them before the next look
    for (Player* healer : healers)
    {
        auto const focus = fight.focus.find(healer->GetGUID());
        Player* tank = focus == fight.focus.end() ? nullptr : ObjectAccessor::FindConnectedPlayer(focus->second);
        if (Player* target = healed(healer))
            tank = target;
        else if (tank && std::find(takers.begin(), takers.end(), tank) != takers.end() && tank->GetHealth() + FullBelow >= tank->GetMaxHealth() && !lately(tank))
        {
            Player* other = nullptr;
            for (Player* taker : takers)
                if (taker != tank && lately(taker) && healer->GetExactDist(taker) < 39.0f && healer->IsWithinLOSInMap(taker) &&
                    (!other || underWay[taker->GetGUID()] < underWay[other->GetGUID()]))
                    other = taker;
            if (other)
                tank = other;
        }
        if (!tank || !tank->IsInWorld() || !tank->IsAlive() || tank->FindMap() != healer->FindMap() || healer->isMoving() ||
            healer->HasUnitState(UNIT_STATE_CONTROLLED) || healer->GetExactDist(tank) > 39.0f || !healer->IsWithinLOSInMap(tank))
            continue;
        uint32& landing = lands[tank->GetGUID()];
        uint32 const missing = tank->GetMaxHealth() - tank->GetHealth();
        Great const great = greatOf(healer->getClass());
        // The heals without a cast time are for the one whom the next strike kills.
        if (tank->GetHealthPct() < DyingPct && landing + tank->GetHealth() < 5000)
        {
            Spell* const running = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            bool const soon = running && running->getState() == SPELL_STATE_PREPARING && running->GetCastTimeRemaining() <= LastMomentMs;
            bool saved = false;
            if (!soon && healer->getClass() == CLASS_PALADIN && BotDriver::CouldCast(healer, tank, "lay on hands"))
            {
                healer->InterruptNonMeleeSpells(false);
                saved = BotDriver::CastFirst(healer, tank, { "lay on hands" });
            }
            else if (!soon && (healer->getClass() == CLASS_DRUID || healer->getClass() == CLASS_SHAMAN) &&
                (healer->HasAura(17116) || healer->HasAura(16188) || BotDriver::CouldCast(healer, healer, "nature's swiftness")))
            {
                healer->InterruptNonMeleeSpells(false);
                if (!healer->HasAura(17116) && !healer->HasAura(16188))
                    BotDriver::CastFirst(healer, healer, { "nature's swiftness" });
                saved = BotDriver::CastFirst(healer, tank, { great.name });
            }
            if (saved)
            {
                landing += great.amount;
                sRunTrace.RaidEvent("patchwerk_saved", healer, tank, 0, tank->GetHealth(), missing);
                BotDriver::PauseAI(healer, PauseMs);
                continue;
            }
        }
        if (Spell* const running = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL); running && running->getState() == SPELL_STATE_PREPARING)
        {
            BotDriver::PauseAI(healer, PauseMs);
            if (!running->GetSpellInfo()->IsPositive() || running->GetCastTimeRemaining() > LastMomentMs)
                continue;
            if (missing >= landing + FullBelow)
            {
                landing += great.amount;
                ++fight.heals;
                continue;
            }
            healer->InterruptNonMeleeSpells(false);
            ++fight.heldBack;
        }
        if (healer->IsNonMeleeSpellCast(false, false, true) || healer->GetPower(POWER_MANA) < ManaKept)
            continue;
        // (Druids keep three heals over time on it first: their own rotation does.)
        if (healer->getClass() == CLASS_DRUID && missing < 2500)
            continue;
        if ((missing > 3000 && BotDriver::CastFirst(healer, tank, { "holy shock", "riptide", "swiftmend" })) ||
            BotDriver::CastFirst(healer, tank, { great.name }))
        {
            ++underWay[tank->GetGUID()];
            BotDriver::PauseAI(healer, PauseMs);
        }
    }
}

void OrderService::StepRaidPatchwerk(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.patchwerk;
    Creature* patchwerk = nullptr;
    if (run.phase == 2 && lead->GetMapId() == NaxxMap && lead->GetExactDist2d(East.tank.x, East.tank.y) < 250.0f)
        if (Creature* found = lead->FindNearestCreature(PatchwerkEntry, 130.0f, true); found && found->IsInCombat() && !found->IsInEvadeMode())
            patchwerk = found;
    if (!patchwerk && !fight.since)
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
        if (!member->IsAlive() || member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        (role == DungeonRole::Tank ? tanks : role == DungeonRole::Healer ? healers : dealers).push_back(member);
    }
    if (!patchwerk)
    {
        LOG_INFO(ActivityLog, "activity: the fight with Patchwerk took {} s, {} great heals for his tanks and {} broken off in time",
            getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.heals, fight.heldBack);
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
        LOG_INFO(ActivityLog, "activity: the raid fights Patchwerk: {} tanks at his feet for his strikes, {} healers dealt to them", tanks.size(), healers.size());
    }
    if (!fight.strategyAt || getMSTimeDiff(fight.strategyAt, now) > 5 * IN_MILLISECONDS)
    {
        fight.strategyAt = now;
        for (Player* member : all)
            BotDriver::SetCombatStrategy(member, "naxx", false);
    }
    PatchwerkTanksDrink(tanks, run, now);
    Unit* const victim = patchwerk->GetVictim();
    float const reach = patchwerk->GetCombatReach() + 5.0f;

    // The tanks he does not look at take the strikes: each has healers of its own, his victim, whom he hits for little, one.
    std::vector<Player*> takers;
    Player* holder = nullptr;
    for (Player* tank : tanks)
        if (tank == victim)
            holder = tank;
        else
            takers.push_back(tank);
    if (!takers.empty())
    {
        std::vector<Player*> dealt;
        for (uint8 const wanted : { CLASS_PALADIN, CLASS_PRIEST, CLASS_SHAMAN, CLASS_DRUID })
            for (Player* healer : healers)
                if (healer->getClass() == wanted)
                    dealt.push_back(healer);
        // (Each keeps its tank while that takes strikes. They were dealt anew each time he turned to another tank, every six seconds.)
        Player* const single = holder && dealt.size() > 6 ? dealt.back() : nullptr;
        std::size_t const each = (dealt.size() - (single ? 1 : 0) + takers.size() - 1) / takers.size();
        std::unordered_map<ObjectGuid, std::size_t> has;
        std::vector<Player*> open;
        auto give = [&](Player* healer, Player* tank)
        {
            ObjectGuid& own = fight.focus[healer->GetGUID()];
            if (own == tank->GetGUID())
                return;
            own = tank->GetGUID();
            BotDriver::SetFocusHeal(healer, { tank->GetGUID() });
        };
        for (Player* healer : dealt)
        {
            if (healer == single)
                continue;
            ObjectGuid const own = fight.focus[healer->GetGUID()];
            if (std::any_of(takers.begin(), takers.end(), [&](Player* p) { return p->GetGUID() == own; }) && has[own] < each)
                ++has[own];
            else
                open.push_back(healer);
        }
        for (Player* healer : open)
        {
            Player* const tank = *std::min_element(takers.begin(), takers.end(), [&](Player* a, Player* b) { return has[a->GetGUID()] < has[b->GetGUID()]; });
            ++has[tank->GetGUID()];
            give(healer, tank);
        }
        if (single)
            give(single, holder);
        HealPatchwerkTanks(healers, takers, rt);
    }
    // In his last twentieth he strikes a quarter harder and faster, 8800 on tanks with 8000 health: all four fell within ten seconds
    // with three hundredths of him left, 2026-12-27. Every tank keeps its Shield Wall for that moment, then its Last Stand, and the
    // dealers spend what they have left.
    if (patchwerk->HealthBelowPct(8))
        for (Player* dealer : dealers)
            BotDriver::CastFirst(dealer, dealer, { "recklessness", "death wish", "arcane power", "icy veins", "rapid fire", "adrenaline rush", "blood fury", "berserking" });
    if (patchwerk->GetHealthPct() < 5.3f)
    {
        if (!fight.frenzyAt)
        {
            fight.frenzyAt = now;
            LOG_INFO(ActivityLog, "activity: Patchwerk's frenzy, {} s into the fight: {} tanks behind their Shield Walls", getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, tanks.size());
        }
        for (Player* tank : tanks)
        {
            // (The Last Stand before the wall falls: 0.3 seconds after it a strike of 9189 killed a tank of 7799 from full, and he fell
            // 0.2 seconds later, 2026-12-28.)
            Aura const* wall = tank->GetAura(ShieldWall);
            if (!wall && BotDriver::CastFirst(tank, tank, { "shield wall" }))
                continue;
            if ((!wall || wall->GetDuration() < 1400) && tank != victim)
                BotDriver::CastFirst(tank, tank, { "last stand" });
        }
    }
    float least = 0.0f;
    uint32 atFeet = 0;
    for (Player* tank : tanks)
    {
        if (tank->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        if (BotDriver::IntendedTarget(tank) != patchwerk)
            BotDriver::Attack(tank, patchwerk, false);
        if (tank == victim)
            continue;
        float const threat = patchwerk->GetThreatMgr().GetThreat(tank);
        if (tank->GetExactDist2d(patchwerk) > reach)
        {
            float const angle = patchwerk->GetAngle(tank);
            GoPatchwerk(tank, rt, patchwerk->GetPositionX() + 3.5f * std::cos(angle), patchwerk->GetPositionY() + 3.5f * std::sin(angle), now);
            continue;
        }
        least = atFeet++ ? std::min(least, threat) : threat;
    }
    bool const early = getMSTimeDiff(fight.since, now) < LeadMs;
    // Healers and casters stay out of his reach, 12.5 yd from his middle: whoever stands in it with more threat than the last of the
    // tanks takes that one's place among the three he chooses from. Three mages ten yards from him did, and with two tanks low he
    // struck one of them again, not the fourth tank with its full health (2026-12-30).
    constexpr float OutYards = 17.0f, AwayYards = 24.0f;
    Spot const& behind = (patchwerk->GetPositionX() < WestOf ? West : East).ranged;
    uint32 stood = 0;
    for (auto const* list : { &healers, &dealers })
        for (Player* member : *list)
        {
            if ((list == &dealers && BotDriver::FightsInMelee(member)) || member->HasUnitState(UNIT_STATE_CONTROLLED) ||
                member->GetExactDist2d(patchwerk) > OutYards)
                continue;
            float const angle = patchwerk->GetAngle(behind.x, behind.y) + 0.08f * float(int32(stood++ % 5) - 2);
            GoPatchwerk(member, rt, patchwerk->GetPositionX() + AwayYards * std::cos(angle), patchwerk->GetPositionY() + AwayYards * std::sin(angle), now);
        }
    uint32 held = 0;
    for (Player* member : dealers)
    {
        bool const close = BotDriver::FightsInMelee(member);
        if (!early && (!close || (atFeet && patchwerk->GetThreatMgr().GetThreat(member) < 0.85f * least)))
            continue;
        ++held;
        member->AttackStop();
        if (!close && member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        BotDriver::PauseAI(member, PauseMs);
        // (Nobody of them stands at his feet when no tank is there to take the strikes.)
        if (close && !atFeet && member->GetExactDist2d(patchwerk) < reach + 4.0f)
        {
            float const angle = patchwerk->GetAngle(member);
            GoPatchwerk(member, rt, patchwerk->GetPositionX() + (reach + 7.0f) * std::cos(angle), patchwerk->GetPositionY() + (reach + 7.0f) * std::sin(angle), now);
        }
    }
    if (held != fight.held)
    {
        fight.held = held;
        sRunTrace.RaidEvent("patchwerk_held", lead, patchwerk, 0, held, atFeet);
    }
}
