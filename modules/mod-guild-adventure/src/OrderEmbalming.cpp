/*
 * The Embalming Slimes before Patchwerk (Naxxramas) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What they are: sixteen slimes in one room, all in one pack. Each strikes everything within 8 yd of it every two seconds
 * (Embalming Cloud 28322, about 1550 at level 60), so three of them side by side kill anybody. But they creep with 3 yd/s,
 * a player runs with 7, and they die quickly (some 5000 health).
 *
 * What the raid does here, as raids always did: nobody goes to them. The casters and hunters rain their area spells on the
 * pack as it creeps up, the melee fighters keep back and throw what they have, and whoever has one coming too near walks
 * back along the way the raid came, and round the middle of the hub when that is not enough. (The tank had met them in the doorway: 25 dead in ten seconds, 2026-12-27.)
 * Those that stand somewhere and do not come are fetched: the casters and hunters go near enough to shoot at them.
 */

#include "OrderService.h"
#include "BotDriver.h"
#include "Creature.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 NaxxMap = 533, SlimeEntry = 16024;
    constexpr float RoomX = 3137.0f, RoomY = -3216.0f;
    constexpr float NearYards = 16.0f;       // the cloud's 8, their size, and a second and a half of their way
    constexpr float BackYards = 33.0f;       // so far from all of them the next stand is
    constexpr float ShootYards = 36.0f;
    constexpr float SightYards = 46.0f;      // farther off they are the usual pull's
    constexpr float WaitingYards = 100.0f;   // once it has begun, not so soon
    constexpr float FetchYards = 31.0f;
    constexpr uint32 StillMs = 5000;
    constexpr uint32 PauseMs = 450;

    struct Place { float x, y, z; };
    // The way back from their room, one stand behind the other, and then round the hub.
    constexpr Place Way[] = { { 3145.0f, -3290.0f, 294.0f }, { 3149.0f, -3301.0f, 294.0f }, { 3121.0f, -3305.0f, 294.0f }, { 3106.0f, -3324.0f, 294.0f },
        { 3091.0f, -3343.0f, 296.0f }, { 3075.0f, -3362.0f, 298.3f }, { 3060.0f, -3381.0f, 298.3f }, { 3049.0f, -3396.0f, 299.0f },
        { 3049.0f, -3422.0f, 298.4f }, { 3049.0f, -3446.0f, 298.3f }, { 3038.0f, -3466.0f, 298.3f }, { 3018.0f, -3477.0f, 298.4f },
        { 2994.0f, -3477.0f, 298.4f }, { 2974.0f, -3466.0f, 298.2f }, { 2963.0f, -3446.0f, 298.4f }, { 2963.0f, -3422.0f, 298.3f },
        { 2974.0f, -3402.0f, 298.3f } };

    // A mage's, a warlock's or a hunter's rain on the pack, a little before the slimes, which creep on.
    bool RainOn(Player* caster, std::vector<Creature*> const& slimes)
    {
        char const* const name = caster->getClass() == CLASS_MAGE ? "blizzard" : caster->getClass() == CLASS_WARLOCK ? "rain of fire" :
            caster->getClass() == CLASS_HUNTER ? "volley" : nullptr;
        uint32 const spell = name ? BotDriver::SpellIdByName(caster, name) : 0;
        SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
        if (!info || caster->HasSpellCooldown(spell) || caster->GetGlobalCooldownMgr().HasGlobalCooldown(info))
            return false;
        Creature* middle = nullptr;
        std::ptrdiff_t most = 2;
        for (Creature* slime : slimes)
        {
            if (caster->GetExactDist2d(slime) > info->GetMaxRange(false) || !caster->IsWithinLOSInMap(slime))
                continue;
            auto const round = std::count_if(slimes.begin(), slimes.end(), [slime](Creature* other) { return other->GetExactDist2d(slime) < 8.0f; });
            if (round > most)
            {
                most = round;
                middle = slime;
            }
        }
        if (!middle)
            return false;
        float const away = caster->GetExactDist2d(middle), ahead = std::min(5.0f, away * 0.3f);
        float const x = middle->GetPositionX() + (caster->GetPositionX() - middle->GetPositionX()) * ahead / std::max(away, 1.0f);
        float const y = middle->GetPositionY() + (caster->GetPositionY() - middle->GetPositionY()) * ahead / std::max(away, 1.0f);
        if (caster->isMoving())
            caster->StopMoving();
        caster->SetFacingToObject(middle);
        return caster->CastSpell(x, y, middle->GetPositionZ(), spell, false) == SPELL_CAST_OK;
    }

    // How near a straight walk comes to a point.
    float WalkPast(float ax, float ay, float bx, float by, float px, float py)
    {
        float const dx = bx - ax, dy = by - ay, length = dx * dx + dy * dy;
        float const at = length > 0.01f ? std::clamp(((px - ax) * dx + (py - ay) * dy) / length, 0.0f, 1.0f) : 0.0f;
        return std::hypot(ax + at * dx - px, ay + at * dy - py);
    }
}

// Four times a second while they are there.
void OrderService::StepRaidEmbalming(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.embalming;
    std::vector<Creature*> slimes;
    if (run.id && lead->GetMapId() == NaxxMap && lead->IsAlive() && lead->GetExactDist2d(RoomX, RoomY) < 260.0f)
    {
        std::list<Creature*> found;
        lead->GetCreatureListWithEntryInGrid(found, SlimeEntry, 120.0f);
        for (Creature* slime : found)
            if (slime->IsAlive() && slime->IsInCombat() && !slime->IsInEvadeMode())
                slimes.push_back(slime);
    }
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> members;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* member = slimes.empty() ? nullptr : ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() &&
            member->FindMap() == lead->FindMap() && member->IsAlive() && !member->IsBeingTeleported() && !member->IsCharmed())
            members.push_back(member);
    auto nearestTo = [&slimes](Player const* member) -> Creature*
    {
        return *std::min_element(slimes.begin(), slimes.end(),
            [member](Creature* a, Creature* b) { return member->GetExactDist2d(a) < member->GetExactDist2d(b); });
    };
    if (std::none_of(members.begin(), members.end(), [&](Player* member) { return member->GetExactDist2d(nearestTo(member)) < (fight.since ? WaitingYards : SightYards); }))
    {
        if (fight.since && slimes.empty())
            LOG_INFO(ActivityLog, "activity: the raid shot the Embalming Slimes in {} s and walked back {} times, {} area spells",
                getMSTimeDiff(fight.since, now) / IN_MILLISECONDS, fight.back, fight.rains);
        if (fight.since)
            fight = {};
        return;
    }
    if (!fight.since)
        fight.since = now;
    run.raidHoldUntil = std::max(run.raidHoldUntil, now + 800);
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);
    // (Four of them stood 65 yd off and did not come. The raid waited for them for twelve minutes, 2026-12-29.)
    if (!fight.creptAt)
        fight.creptAt = now;
    for (Creature* slime : slimes)
    {
        auto& [x, y] = fight.slimesAt[slime->GetGUID()];
        if (slime->GetExactDist2d(x, y) > 1.5f)
        {
            fight.creptAt = now;
            x = slime->GetPositionX();
            y = slime->GetPositionY();
        }
    }
    bool const still = getMSTimeDiff(fight.creptAt, now) > StillMs;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        Player* const member = members[i];
        if (!sGuildBotHolder.IsAIPlayed(member->GetGUID()) || member->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        Creature* const slime = nearestTo(member);
        float const yards = member->GetExactDist2d(slime);
        auto& going = fight.going[member->GetGUID()];
        if (yards < NearYards || going)
        {
            // The nearest stand that is far from all of them and whose way leads past none.
            Place const* best = nullptr;
            float shortest = 0.0f;
            for (Place const& place : Way)
            {
                bool const free = std::all_of(slimes.begin(), slimes.end(), [&](Creature* other)
                {
                    float const past = WalkPast(member->GetPositionX(), member->GetPositionY(), place.x, place.y, other->GetPositionX(), other->GetPositionY());
                    return other->GetExactDist2d(place.x, place.y) > BackYards && past > std::min(10.0f, member->GetExactDist2d(other) - 1.0f);
                });
                float const way = member->GetExactDist2d(place.x, place.y);
                if (free && (!best || way < shortest))
                {
                    best = &place;
                    shortest = way;
                }
            }
            // (The last one all the same: rather a long way than none.)
            if (!best)
                best = &Way[std::size(Way) - 1];
            if (!going)
                ++fight.back;
            going = shortest > 5.0f || yards < NearYards;
            if (going)
            {
                float const angle = float(i) * 2.4f, off = 0.7f * std::sqrt(float(i));
                GoFightSpot(member, fight.walks, best->x + off * std::cos(angle), best->y + off * std::sin(angle), best->z, now);
                continue;
            }
        }
        if (BotDriver::FightsInMelee(member))
        {
            // No sword in their cloud: what can be thrown or cast is thrown.
            BotDriver::PauseAI(member, PauseMs);
            if (member->isMoving())
                member->StopMoving();
            member->AttackStop();
            if (yards < 30.0f && !member->IsNonMeleeSpellCast(false, false, true) && !member->HasUnitState(UNIT_STATE_CASTING))
            {
                member->SetFacingToObject(slime);
                BotDriver::CastFirst(member, slime, { "heroic throw", "exorcism", "icy touch", "death coil", "avenger's shield", "faerie fire (feral)", "throw", "shoot" });
            }
            continue;
        }
        // The casters and hunters: their area spell while three are together, else the nearest one, and no step towards any.
        if (Spell const* rain = member->GetCurrentSpell(CURRENT_CHANNELED_SPELL); rain && rain->GetSpellInfo()->IsTargetingArea())
        {
            BotDriver::PauseAI(member, PauseMs);
            continue;
        }
        if (!member->IsNonMeleeSpellCast(false, false, true) && !BotDriver::IsHeal(member) && RainOn(member, slimes))
        {
            ++fight.rains;
            BotDriver::PauseAI(member, PauseMs);
            continue;
        }
        if (still && !BotDriver::IsHeal(member) && (yards > FetchYards || !member->IsWithinLOSInMap(slime)))
        {
            BotDriver::PauseAI(member, PauseMs);
            if (!member->IsNonMeleeSpellCast(false, false, true) && !member->isMoving())
                WalkDungeonWay(member, slime->GetPositionX(), slime->GetPositionY(), slime->GetPositionZ(), true);
            continue;
        }
        if (still && member->isMoving() && !BotDriver::IsHeal(member))
            member->StopMoving();
        Unit const* const target = member->GetVictim();
        if (yards < ShootYards && member->IsWithinLOSInMap(slime) && !BotDriver::IsHeal(member) &&
            (!target || member->GetExactDist2d(target) > ShootYards || member->GetExactDist2d(target) > yards + 8.0f))
            BotDriver::Attack(member, slime, false);
    }
}
