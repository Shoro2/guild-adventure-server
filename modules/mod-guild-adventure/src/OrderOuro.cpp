/*
 * Ouro (Temple of Ahn'Qiraj) in the order planner. Part of OrderService; kept in a file of its own.
 *
 * What he does (boss_ouro.cpp): he is rooted, comes out of his mound when somebody is within 40 yd of it, and hits whom
 * he reaches (22 yd). Every 20 s Sand Blast: 3400 to 4600 nature damage, five seconds of stun and all threat gone for
 * everybody in a cone of 60 degrees before him. Every 22 s Sweep: some 3000 and thrown back, all within 30 yd. After 90 s,
 * or with nobody in his reach for ten seconds, he dives: five Dirt Mounds run after random members for 30 s (Quake, 750
 * a second within 8 yd), then each leaves three or four scarabs and he comes out of one of them, with a Ground Rupture
 * (2500 within 10 yd) and without any threat. Below 20 % he goes berserk and dives no more.
 *
 * What the raid does here:
 *   - it gathers out of his sight, rests, and the tanks wake him;
 *   - one tank holds him on one side of him, the front; the others stand at his flanks, so that a blast takes the threat
 *     of one of them only; the next one he turns to goes to the front;
 *   - healers and casters stand beyond the Sweep and out of the front, the melee behind him, and only while a tank
 *     holds him; who comes near the next tank's threat stops;
 *   - from the mounds everybody runs, first of all whom one of them follows, and the hunters' Aspect of the Pack makes them
 *     faster; before he comes out again a tank stays near each of four of them, all others stay out of his reach until a tank has
 *     him. Who cannot is out of his sight or not to be struck in that moment (Vanish, Ice Block, a paladin's hand, ...).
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
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatManager.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <tuple>
#include <unordered_map>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 OuroEntry = 15517, MoundEntry = 15712, SpawnerEntry = 15957, ScarabEntry = 15718;
    constexpr uint32 SandBlast = 26102;
    constexpr uint32 PauseMs = 450;
    constexpr float ReachYards = 23.0f;          // his melee reach, and a little
    constexpr float FrontArc = 0.85f;            // half of the blast's cone (30 degrees) and a margin
    constexpr float Pi = float(M_PI);

    float Turn(float angle)
    {
        while (angle > Pi)
            angle -= 2.0f * Pi;
        while (angle < -Pi)
            angle += 2.0f * Pi;
        return angle;
    }

    bool CastOne(Player* caster, Unit* target, std::initializer_list<char const*> names)
    {
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(caster, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || caster->HasSpellCooldown(spell) || (target != caster &&
                (!caster->IsWithinCombatRange(target, info->GetMaxRange(true)) || !caster->IsWithinLOSInMap(target))))
                continue;
            if (caster->CastSpell(target, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }
}

void OrderService::StepRaidOuro(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    auto& fight = run.ouro;
    if (run.phase != 2 || lead->GetMapId() != 531 || lead->GetExactDist2d(-9173.0f, 2107.0f) > 220.0f)
    {
        if (fight.since || fight.divedAt || fight.goAt)
            fight = {};
        return;
    }
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    Creature* ouro = lead->FindNearestCreature(OuroEntry, 220.0f, true);
    bool const up = ouro && ouro->IsInCombat() && !ouro->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
    std::vector<Creature*> mounds;
    if (!up)
    {
        std::list<Creature*> found;
        lead->GetCreatureListWithEntryInGrid(found, MoundEntry, 220.0f);
        for (Creature* mound : found)
            if (mound->IsAlive())
                mounds.push_back(mound);
        std::sort(mounds.begin(), mounds.end(), [](Creature* a, Creature* b) { return a->GetGUID() < b->GetGUID(); });
    }
    Creature* spawner = up || !mounds.empty() || !fight.goAt ? nullptr : lead->FindNearestCreature(SpawnerEntry, 220.0f, true);
    if (!up && mounds.empty() && !spawner)
    {
        // (A second passes between his dive and the mounds, and between them and him.)
        if ((fight.since || fight.divedAt) && getMSTimeDiff(fight.seenAt, now) > 4000)
            fight = {};
        return;
    }
    fight.seenAt = now;
    run.raidHoldUntil = now + 800;
    run.combatSpreadUntil = std::max(run.combatSpreadUntil, now + 800);

    std::vector<Player*> tanks, healers, melee, casters, all;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->HasAura(27827))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        DungeonRole const role = bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid);
        all.push_back(member);
        (role == DungeonRole::Tank ? tanks : role == DungeonRole::Healer ? healers : BotDriver::FightsInMelee(member) ? melee : casters)
            .push_back(member);
    }
    if (all.empty())
        return;
    Map* map = lead->GetMap();
    auto ground = [&](float x, float y, float near2) { return map->GetHeight(lead->GetPhaseMask(), x, y, near2 + 8.0f, true, 24.0f); };
    // Thrown by him or on its own jump. (Nobody turns in the air.)
    auto flies = [](Player* member)
    {
        return member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() ||
            (!member->movespline->Finalized() && member->GetMotionMaster()->GetCurrentMovementGeneratorType() == EFFECT_MOTION_TYPE);
    };
    // Down from the rim of his hole or from a rock, to the nearest place under the open sky that has a way to the others.
    auto jumpDown = [&](Player* member, float floor, float x, float y)
    {
        Unit const* const middle = up ? static_cast<Unit const*>(ouro) : !mounds.empty() ? static_cast<Unit const*>(mounds.front()) : lead;
        float const angle = member->GetAngle(x, y), top = member->GetPositionZ();
        for (float yards : { 4.0f, 7.0f, 11.0f })
            for (float turn : { 0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.6f, -1.6f, 2.4f, -2.4f, 3.14f })
            {
                float const downX = member->GetPositionX() + yards * std::cos(angle + turn), downY = member->GetPositionY() + yards * std::sin(angle + turn);
                float const downZ = map->GetHeight(downX, downY, floor + 3.0f, true, 20.0f), sky = map->GetHeight(downX, downY, top + 2.0f, true, 40.0f);
                if (downZ <= INVALID_HEIGHT || top - downZ < 2.5f || std::fabs(sky - downZ) > 1.0f ||
                    !sDungeonNav.FindWay(member->GetMapId(), downX, downY, downZ, middle->GetPositionX(), middle->GetPositionY(), middle->GetPositionZ(),
                        nullptr, nullptr, map))
                    continue;
                sRunTrace.RaidNote(member->GetGUID(), "move", "ouro_jump_down", 0, downX, downY, downZ);
                member->GetMotionMaster()->MoveJump(downX, downY, downZ, 9.0f, 4.0f);
                return true;
            }
        return false;
    };
    // The tank who held him was thrown up, came down on a rock 7 yd over its place and stood there for 35 s, "at its place" and out of
    // every healer's sight, until it was dead (2026-12-30).
    if (getMSTimeDiff(fight.ledgesLooked, now) >= 1000 && (up || !mounds.empty()))
    {
        fight.ledgesLooked = now;
        Unit const* const middle = up ? ouro : mounds.front();
        for (Player* member : all)
        {
            if (!sGuildBotHolder.IsAIPlayed(member->GetGUID()) || flies(member) || member->isMoving())
                continue;
            float const x = member->GetPositionX(), y = member->GetPositionY(), z = member->GetPositionZ();
            float const floor = map->GetHeight(x, y, z - 3.0f, true, 22.0f);
            // (The way may begin on the floor below the rock: that is none.)
            std::vector<NavPoint> way;
            bool const found = floor > INVALID_HEIGHT && sDungeonNav.FindWay(member->GetMapId(), x, y, z, middle->GetPositionX(), middle->GetPositionY(),
                middle->GetPositionZ(), &way, nullptr, map);
            if (floor <= INVALID_HEIGHT || (found && !way.empty() && std::fabs(way.front().z - z) < 3.0f))
                continue;
            member->InterruptNonMeleeSpells(false);
            if (jumpDown(member, floor, middle->GetPositionX(), middle->GetPositionY()))
            {
                fight.moved[member->GetGUID()] = now;
                LOG_INFO(ActivityLog, "activity: {} jumps down from a rock at ({:.0f}, {:.0f}, {:.0f}), {:.0f} yd over the raid's floor", member->GetName(),
                    x, y, z, z - floor);
            }
        }
    }
    auto steer = [&](Player* member, float x, float y, uint32 every, bool interrupt)
    {
        BotDriver::PauseAI(member, PauseMs);
        if (flies(member))
            return;
        if (member->IsNonMeleeSpellCast(false, false, true))
        {
            if (!interrupt)
                return;
            member->InterruptNonMeleeSpells(false);
        }
        if (member->IsMounted())
        {
            member->Dismount();
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        }
        uint32& sent = fight.moved[member->GetGUID()];
        if (member->isMoving() && sent && getMSTimeDiff(sent, now) < every)
            return;
        // (Thrown onto the rim of his hole, 9 yd up, a tank stood there for a minute: it jumps down.)
        if (float const floor = map->GetHeight(member->GetPositionX(), member->GetPositionY(), member->GetPositionZ() + 2.0f, true, 40.0f);
            floor > INVALID_HEIGHT && member->GetPositionZ() - floor > 4.0f && member->GetPositionZ() - floor < 25.0f)
        {
            if (jumpDown(member, floor, x, y))
            {
                sent = now;
                return;
            }
        }
        float z = ground(x, y, member->GetPositionZ());
        bool refused = z <= INVALID_HEIGHT || sGroundGuard.WouldCancel(member, x, y, z);
        // (A rock over the place: the ground is under it.)
        if (float const under = refused && z > INVALID_HEIGHT ? map->GetHeight(x, y, z - 2.5f, true, 20.0f) : INVALID_HEIGHT;
            under > INVALID_HEIGHT && !sGroundGuard.WouldCancel(member, x, y, under))
        {
            z = under;
            refused = false;
        }
        if (refused)
        {
            sRunTrace.RaidNote(member->GetGUID(), "move", "ouro_no_way", 0, x, y, z);
            return;
        }
        member->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        sent = now;
    };
    auto played = [](Player* member) { return sGuildBotHolder.IsAIPlayed(member->GetGUID()); };

    // The tanks go to wake him, the raid stays where he does not see it.
    if (spawner)
    {
        if (getMSTimeDiff(fight.goAt, now) > 30 * IN_MILLISECONDS)
        {
            fight.goAt = 0;
            return;
        }
        for (Player* member : all)
        {
            if (!played(member))
                continue;
            if (std::find(tanks.begin(), tanks.end(), member) != tanks.end())
                steer(member, spawner->GetPositionX(), spawner->GetPositionY(), 1500, true);
            else
            {
                if (member->IsMounted())
                {
                    member->Dismount();
                    member->RemoveAurasByType(SPELL_AURA_MOUNTED);
                }
                if (member->isMoving())
                    member->StopMoving();
                BotDriver::PauseAI(member, PauseMs);
            }
        }
        return;
    }

    // He is down: from the mounds.
    if (!up)
    {
        if (!fight.divedAt)
        {
            fight.divedAt = now;
            fight.since = 0;
            fight.moved.clear();
            fight.hand.clear();
            fight.turned.clear();
            LOG_INFO(ActivityLog, "activity: Ouro dives with {:.0f}% health: the raid runs from his {} mounds", fight.health, mounds.size());
        }
        bool const late = getMSTimeDiff(fight.divedAt, now) > 21 * IN_MILLISECONDS;
        float const lane = late ? 24.0f : 11.0f;     // so far from the way of a mound that follows another one
        std::size_t tankIndex = 0;
        // A mound runs straight at the one it follows, faster than anybody: whoever stands on that line gets it too.
        struct Line { float x, y, dx, dy, length; Unit* target; };
        std::vector<Line> lines;
        for (Creature* mound : mounds)
            if (Unit* target = mound->GetVictim())
            {
                float const length = std::max(0.1f, mound->GetExactDist2d(target));
                lines.push_back({ mound->GetPositionX(), mound->GetPositionY(), (target->GetPositionX() - mound->GetPositionX()) / length,
                    (target->GetPositionY() - mound->GetPositionY()) / length, length + 14.0f, target });
            }
        auto onLine = [](Line const& line, float x, float y)
        {
            float const along = std::clamp((x - line.x) * line.dx + (y - line.y) * line.dy, 0.0f, line.length);
            return std::hypot(x - line.x - along * line.dx, y - line.y - along * line.dy);
        };
        // Where each mound will be in the next three seconds, in quarters of one, when the one it follows runs on as it does. (At
        // the end he comes out of one: a warlock ran before one of them into the way of another, 2026-12-27.)
        constexpr std::size_t Ahead = 12;
        std::vector<std::array<std::pair<float, float>, Ahead + 1>> tracks;
        for (Creature* mound : mounds)
        {
            auto& track = tracks.emplace_back();
            track[0] = { mound->GetPositionX(), mound->GetPositionY() };
            Unit* const target = mound->GetVictim();
            float tx = target ? target->GetPositionX() : track[0].first, ty = target ? target->GetPositionY() : track[0].second;
            float const own = target && target->isMoving() ? target->GetSpeed(MOVE_RUN) * 0.25f : 0.0f;
            float const pace = std::max(target ? target->GetSpeed(MOVE_RUN) * 0.25f : 0.0f, mound->GetSpeed(MOVE_RUN) * 0.25f);
            for (std::size_t tick = 1; tick <= Ahead; ++tick)
            {
                if (target && own > 0.0f)
                {
                    tx += own * std::cos(target->GetOrientation());
                    ty += own * std::sin(target->GetOrientation());
                }
                float const gap = std::hypot(tx - track[tick - 1].first, ty - track[tick - 1].second);
                float const part = gap > 0.1f ? std::min(1.0f, pace / gap) : 0.0f;
                track[tick] = { track[tick - 1].first + (tx - track[tick - 1].first) * part, track[tick - 1].second + (ty - track[tick - 1].second) * part };
            }
        }
        // (The mounds are gone thirty seconds after he dived; what comes after that does not matter.)
        std::size_t const lastTick = std::clamp<std::size_t>((31000 - std::min<uint32>(getMSTimeDiff(fight.divedAt, now), 30500)) / 250, 3, Ahead);
        // A mound turns to somebody else every five to ten seconds, whomever it likes. So in the last three seconds each has many
        // places where he may come out of it, one as likely as another. (All judged by whom they follow now, a warrior went from a good
        // place into the way of one that turned: 20 yards, 6319 of 5629, 2026-12-30.)
        struct Landing { float x, y, odds; Unit* target; };
        std::vector<Landing> landings;
        uint32 const sinceDive = getMSTimeDiff(fight.divedAt, now);
        std::size_t const comesAt = sinceDive < 30200 ? std::size_t(30200 - sinceDive) / 250 : 0;
        for (std::size_t k = 0; k < mounds.size(); ++k)
        {
            Unit* const target = mounds[k]->GetVictim();
            auto& [whom, turnedAt] = fight.turned[mounds[k]->GetGUID()];
            if (target && target->GetGUID() != whom)
            {
                whom = target->GetGUID();
                turnedAt = now;
            }
            if (comesAt > Ahead)
                continue;
            float const age = float(getMSTimeDiff(turnedAt, now)) / 1000.0f, left = float(comesAt) * 0.25f;
            float const turns = std::clamp((age + left - std::max(age, 5.0f)) / std::max(1.0f, 10.0f - std::max(age, 5.0f)), 0.0f, 1.0f);
            landings.push_back({ tracks[k][comesAt].first, tracks[k][comesAt].second, 1.0f - turns, target });
            if (turns < 0.02f)
                continue;
            std::vector<Player*> others;
            for (Player* member : all)
                if (member != target && member->IsAlive())
                    others.push_back(member);
            auto const& [hx, hy] = tracks[k][comesAt / 2];
            float const pace = std::max(8.0f, mounds[k]->GetSpeed(MOVE_RUN)) * left * 0.5f;
            for (Player* member : others)
            {
                float const gap = std::max(0.1f, std::hypot(member->GetPositionX() - hx, member->GetPositionY() - hy));
                float const part = std::min(1.0f, pace / gap);
                landings.push_back({ hx + (member->GetPositionX() - hx) * part, hy + (member->GetPositionY() - hy) * part,
                    turns / float(others.size()), nullptr });
            }
        }
        std::unordered_map<Player*, uint32> helped;
        // Whom a mound follows loses its health in four to five seconds: the nearest healers have an eye on it from the
        // moment the mound turns to it.
        auto help = [&](Player* healer, bool running)
        {
            Player* who = nullptr;
            float worst = 0.0f;
            for (Player* other : all)
            {
                float const away = healer->GetExactDist(other);
                bool const followed = std::any_of(lines.begin(), lines.end(), [&](Line const& line) { return line.target == other; });
                if (away > 40.0f || (!followed && other->HealthAbovePct(70)) || !healer->IsWithinLOSInMap(other))
                    continue;
                float const need = (followed ? 45.0f : 0.0f) + (100.0f - other->GetHealthPct()) - 25.0f * float(helped[other]);
                if (need > worst)
                {
                    worst = need;
                    who = other;
                }
            }
            if (!who)
                return false;
            if (!running)
                ++helped[who];
            if (healer->IsNonMeleeSpellCast(false, false, true))
                return true;
            constexpr uint32 WeakenedSoul = 6788;
            if (healer->getClass() == CLASS_PRIEST && !who->HasAura(WeakenedSoul) && CastOne(healer, who, { "power word: shield" }))
                return true;
            if (healer->getClass() == CLASS_DRUID && !who->HasAura(BotDriver::SpellIdByName(healer, "rejuvenation"), healer->GetGUID()) &&
                CastOne(healer, who, { "rejuvenation" }))
                return true;
            if (running)
                return who->HealthBelowPct(92) && CastOne(healer, who, { "holy shock", "swiftmend", "renew" });
            return who->HealthBelowPct(92) && CastOne(healer, who, { "holy shock", "swiftmend", "riptide", "flash of light", "flash heal",
                "lesser healing wave", "regrowth" });
        };
        // Half a minute after he dived he comes out of one of them, and in the same moment, before any taunt, he strikes one of those
        // within 22 yards of it: 5000 to 7600, on top of the 1700 of his rupture. (Four of eight times one died of that, 2026-12-27: a
        // warlock and a priest without a paladin in reach, a hunter with Deterrence and a mage with Ice Block ready.) So who will be
        // that near and is no tank is out of his reach or cannot be struck: first by what it has itself, else by a paladin's hand.
        uint32 const dived = getMSTimeDiff(fight.divedAt, now);
        auto nearAtReturn = [&](Player* member)
        {
            float least = 999.0f;
            float const left = float(30000 - std::min<uint32>(dived, 30000)) / 1000.0f;
            for (std::size_t k = 0; k < mounds.size(); ++k)
            {
                float const d = member->GetExactDist2d(mounds[k]);
                if (mounds[k]->GetVictim() == member)
                    least = std::min(least, std::max(1.0f, d - std::max(0.0f, mounds[k]->GetSpeed(MOVE_RUN) - member->GetSpeed(MOVE_RUN)) * left));
                else
                    least = std::min({ least, d, std::hypot(member->GetPositionX() - tracks[k][lastTick].first,
                        member->GetPositionY() - tracks[k][lastTick].second) });
            }
            return least;
        };
        constexpr float ReturnReach = 24.5f;
        constexpr uint32 IceBlock = 45438, DivineShield = 642, Deterrence = 19263, Forbearance = 25771, AspectOfThePack = 13159;
        auto ownShield = [](Player* member) -> uint32
        {
            uint32 const spell = member->getClass() == CLASS_MAGE ? IceBlock : member->getClass() == CLASS_PALADIN ? DivineShield :
                member->getClass() == CLASS_HUNTER ? Deterrence : member->getClass() == CLASS_ROGUE ? BotDriver::SpellIdByName(member, "vanish") : 0;
            return spell && member->HasSpell(spell) && !member->HasSpellCooldown(spell) &&
                !(spell == DivineShield && member->HasAura(Forbearance)) ? spell : 0;
        };
        auto shielded = [&](Player* member)
        {
            return member->HasAura(IceBlock) || member->HasAura(DivineShield) || member->HasAura(Deterrence) || member->HasAura(10278) ||
                member->HasAuraType(SPELL_AURA_MOD_STEALTH) || member->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL);
        };
        // The hunters make everybody within forty yards faster by a third while the mounds run: those do 12 yards a second, a raider 7.
        for (Player* member : all)
            if (member->getClass() == CLASS_HUNTER && played(member) && !member->IsCharmed() && !member->HasAura(AspectOfThePack) && dived < 28000)
                CastOne(member, member, { "aspect of the pack" });
        // Who has nothing of its own against his first strike keeps near one of the paladins from the dive on, each with as many. (A mound
        // was nine yards behind a rogue for nine seconds, 2026-12-27, and no paladin comes up with somebody who runs.)
        auto bare = [&](Player* member)
        {
            return std::find(tanks.begin(), tanks.end(), member) == tanks.end() && member->getClass() != CLASS_DRUID &&
                member->getClass() != CLASS_DEATH_KNIGHT && !member->HasAura(Forbearance) && !ownShield(member);
        };
        if (fight.hand.empty())
        {
            std::vector<std::tuple<float, Player*, Player*>> pairs;
            std::size_t hands = 0, need = 0;
            for (Player* healer : healers)
                if (uint32 const hand = healer->getClass() == CLASS_PALADIN ? BotDriver::SpellIdByName(healer, "hand of protection") : 0;
                    hand && played(healer) && !healer->HasSpellCooldown(hand))
                {
                    ++hands;
                    for (Player* member : all)
                        if (bare(member))
                            pairs.emplace_back(healer->GetExactDist2d(member), healer, member);
                }
            need = hands ? pairs.size() / hands : 0;
            std::sort(pairs.begin(), pairs.end(), [](auto const& a, auto const& b) { return std::get<0>(a) < std::get<0>(b); });
            std::unordered_map<Player*, std::size_t> load;
            for (auto const& [d, healer, member] : pairs)
                if (!fight.hand.count(member->GetGUID()) && load[healer] < (need + hands - 1) / hands)
                {
                    fight.hand[member->GetGUID()] = healer->GetGUID();
                    ++load[healer];
                }
        }
        auto handOf = [&](Player* member) -> Player*
        {
            auto const itr = fight.hand.find(member->GetGUID());
            if (itr == fight.hand.end())
                return nullptr;
            auto const guard = std::find_if(all.begin(), all.end(), [&](Player* other) { return other->GetGUID() == itr->second; });
            return guard == all.end() || !bare(member) ? nullptr : *guard;
        };
        // The priests shield whoever has nothing of its own in his last eight seconds, who is nearest to a mound first: 1000 to 2000 less of
        // 5000 to 7600. (Two of three that he killed as he came out lacked 700 and 1400 health, 2026-12-30.)
        if (dived > 22000)
        {
            std::vector<std::pair<float, Player*>> frail;
            for (Player* member : all)
                if (constexpr uint32 WeakenedSoul = 6788; played(member) && !member->HasAura(WeakenedSoul) && !shielded(member) && (bare(member) ||
                    member->getClass() == CLASS_ROGUE || member->getClass() == CLASS_DEATH_KNIGHT || member->getClass() == CLASS_DRUID))
                    frail.emplace_back(nearAtReturn(member), member);
            std::sort(frail.begin(), frail.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
            for (Player* healer : healers)
            {
                if (healer->getClass() != CLASS_PRIEST || !played(healer) || healer->IsCharmed() || healer->HasUnitState(UNIT_STATE_CONTROLLED) ||
                    healer->GetPowerPct(POWER_MANA) < 20.0f || healer->IsNonMeleeSpellCast(false, false, true))
                    continue;
                for (auto itr = frail.begin(); itr != frail.end(); ++itr)
                    if (CastOne(healer, itr->second, { "power word: shield" }))
                    {
                        frail.erase(itr);
                        break;
                    }
            }
        }
        std::vector<std::pair<float, Player*>> wards;   // who needs a hand, the frailest and nearest first
        std::unordered_map<Player*, Player*> guards;    // the paladin that goes with it
        if (dived > 20000)
        {
            for (Player* member : all)
            {
                float const d = nearAtReturn(member);
                uint8 const cls = member->getClass();
                // (His rupture ends a rogue's vanish in the same moment as he strikes: 5850 at one, 2026-12-30. A hand that is left over goes to it.)
                bool const own = ownShield(member) != 0;
                if (d > ReturnReach || std::find(tanks.begin(), tanks.end(), member) != tanks.end() || member->HasAura(Forbearance) ||
                    shielded(member) || (own && cls != CLASS_ROGUE))
                    continue;
                float const frail = own ? -30.0f : cls == CLASS_PRIEST || cls == CLASS_WARLOCK || cls == CLASS_MAGE ? 30.0f : cls == CLASS_SHAMAN || cls == CLASS_HUNTER ||
                    cls == CLASS_ROGUE ? 20.0f : cls == CLASS_DRUID || cls == CLASS_PALADIN ? 12.0f : 0.0f;
                wards.emplace_back(frail + ReturnReach - d, member);
            }
            std::sort(wards.begin(), wards.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
            for (auto const& [need, ward] : wards)
            {
                Player* guard = nullptr;
                for (Player* healer : healers)
                {
                    uint32 const hand = healer->getClass() == CLASS_PALADIN && healer != ward ? BotDriver::SpellIdByName(healer, "hand of protection") : 0;
                    if (hand && played(healer) && !healer->IsCharmed() && !healer->HasSpellCooldown(hand) && !guards.count(healer) &&
                        (!guard || healer->GetExactDist2d(ward) < guard->GetExactDist2d(ward)))
                        guard = healer;
                }
                if (!guard)
                    break;
                guards[guard] = ward;
                bool const chased = std::any_of(lines.begin(), lines.end(), [&, who = ward](Line const& line) { return line.target == who; });
                if (dived < (chased ? 26500u : 28300u) || guard->HasUnitState(UNIT_STATE_CONTROLLED) ||
                    !BotDriver::CouldCast(guard, ward, "hand of protection"))
                    continue;
                if (guard->IsNonMeleeSpellCast(false, false, true))
                    guard->InterruptNonMeleeSpells(false);
                if (CastOne(guard, ward, { "hand of protection" }))
                    LOG_INFO(ActivityLog, "activity: {} protects {} before Ouro comes out", guard->GetName(), ward->GetName());
            }
            // (Deterrence lasts five seconds. A rogue a mound follows vanishes sooner: it turns to somebody else, who is far off.)
            if (dived > 25000)
                for (Player* member : all)
                {
                    if (dived < 28300 && (member->getClass() != CLASS_ROGUE || std::none_of(lines.begin(), lines.end(),
                        [&](Line const& line) { return line.target == member; })))
                        continue;
                    if (std::find(tanks.begin(), tanks.end(), member) != tanks.end() || !played(member) || shielded(member) ||
                        member->HasUnitState(UNIT_STATE_CONTROLLED) || nearAtReturn(member) > ReturnReach)
                        continue;
                    if (uint32 const own = ownShield(member))
                    {
                        member->InterruptNonMeleeSpells(false);
                        if (member->getClass() == CLASS_ROGUE)
                            CastOne(member, member, { "evasion" });
                        if (member->CastSpell(member, own, false) == SPELL_CAST_OK)
                            LOG_INFO(ActivityLog, "activity: {} shields itself before Ouro comes out", member->GetName());
                    }
                    else if (member->getClass() == CLASS_DRUID && !member->HasAura(9634))
                        CastOne(member, member, { "barkskin", "dire bear form" });
                    else if (dived > 28300)
                        CastOne(member, member, { "evasion", "icebound fortitude" });
                }
        }
        std::size_t index = 0;
        for (Player* member : all)
        {
            // (The melee and the tanks stood together at him: each to a side of its own.)
            float const bearing = 2.0f * Pi * float(index++) / float(all.size());
            if (!played(member) || member->IsCharmed())
                continue;
            bool const tank = std::find(tanks.begin(), tanks.end(), member) != tanks.end();
            Creature* chaser = nullptr;
            float nearest = 999.0f;
            for (Creature* mound : mounds)
            {
                float const d = member->GetExactDist2d(mound);
                nearest = std::min(nearest, d);
                if (mound->GetVictim() == member && (!chaser || d < member->GetExactDist2d(chaser)))
                    chaser = mound;
            }
            // (A mage lost 3500 of 4290 to one that was on it for five seconds and the rest when he came out under it. So a
            // mage's block sooner, and at once when he is about to come, and what speed a class has before that.)
            if (chaser && !tank)
            {
                float const d = member->GetExactDist2d(chaser);
                bool const soon = getMSTimeDiff(fight.divedAt, now) > 27000 && d < 13.0f;
                if (soon || (d < 9.0f && member->HealthBelowPct(member->getClass() == CLASS_MAGE ? 75 : 60)))
                    CastOne(member, member, { "ice block", "divine shield", "barkskin", "icebound fortitude", "divine protection" });
                if (d < 7.0f && member->isMoving() && std::cos(member->GetOrientation() - chaser->GetAngle(member)) > 0.5f)
                    CastOne(member, member, { "blink", "sprint", "dash" });
                if (member->HasAura(IceBlock))
                {
                    BotDriver::PauseAI(member, PauseMs);
                    continue;
                }
            }
            // (And a tank with a mound on it behind its shield: five Quakes and his first strike in one second left one 9 % of its
            // health, 2026-12-28.)
            if (chaser && tank && dived > 28000 && member->GetExactDist2d(chaser) < 13.0f && member->HealthBelowPct(80))
                CastOne(member, member, { "shield wall", "last stand", "icebound fortitude", "barkskin" });
            // (A tank near each of them at the end: he comes out of one, and hits whom he reaches within three seconds.)
            if (tank && late)
            {
                Creature* mine = mounds[tankIndex++ % mounds.size()];
                float const d = member->GetExactDist2d(mine);
                if (d < 13.0f || d > 20.0f || nearest < 11.0f)
                {
                    float const angle = mine->GetAngle(member);
                    steer(member, mine->GetPositionX() + 16.0f * std::cos(angle), mine->GetPositionY() + 16.0f * std::sin(angle), 500, true);
                    continue;
                }
                BotDriver::PauseAI(member, PauseMs);
                continue;
            }
            // (Who has nothing against his first strike keeps farther off: a paladin's shield turned a mound from it to a priest in the last
            // second, and he came out 20 yd from a warrior that had kept 27, 2026-12-28.)
            float const wanted = !late ? 16.0f : bare(member) ? 35.0f : 27.0f;
            bool const inWay = std::any_of(lines.begin(), lines.end(), [&](Line const& line)
                { return line.target != member && onLine(line, member->GetPositionX(), member->GetPositionY()) < lane - 1.0f &&
                    (late || member->GetExactDist2d(line.x, line.y) < 32.0f); });
            // How far a second healer is from a place.
            auto toHealer = [&](float x, float y)
            {
                float one = 999.0f, two = 999.0f;
                for (Player* healer : healers)
                    if (healer != member)
                    {
                        float const d = std::hypot(x - healer->GetPositionX(), y - healer->GetPositionY());
                        if (d < one)
                        {
                            two = one;
                            one = d;
                        }
                        else
                            two = std::min(two, d);
                    }
                return two;
            };
            // (A paladin goes with the one its hand is for: thirty yards.)
            Player* ward = guards.count(member) ? guards[member] : nullptr;
            if (!ward && member->getClass() == CLASS_PALADIN)
                for (Line const& line : lines)
                    if (Player* who = line.target->ToPlayer(); who && who != member && handOf(who) == member &&
                        (!ward || member->GetExactDist2d(who) > member->GetExactDist2d(ward)))
                        ward = who;
            if (!ward && !chaser)
                ward = handOf(member);
            bool const farWard = ward && !chaser && member->GetExactDist2d(ward) > 28.0f;
            bool const lonely = member->HealthBelowPct(85) && healers.size() > 2 && toHealer(member->GetPositionX(), member->GetPositionY()) > 36.0f;
            // (Late: nor one that will be here.)
            bool comes = false;
            if (late)
                for (std::size_t k = 0; k < mounds.size() && !comes; ++k)
                    comes = mounds[k]->GetVictim() != member && std::hypot(member->GetPositionX() - tracks[k][lastTick].first,
                        member->GetPositionY() - tracks[k][lastTick].second) < wanted - 1.0f;
            if (nearest >= wanted && !comes && !inWay && !lonely && !farWard && !(chaser && member->GetExactDist2d(chaser) < (late ? 130.0f : 45.0f)))
            {
                if (std::find(healers.begin(), healers.end(), member) != healers.end() && help(member, false))
                {
                    BotDriver::PauseAI(member, 300);
                    continue;
                }
                // Nobody in reach of it needs a heal: to one of those a mound follows that nobody else is near.
                if (std::find(healers.begin(), healers.end(), member) != healers.end())
                {
                    Player* alone = nullptr;
                    for (Line const& line : lines)
                        if (Player* who = line.target->ToPlayer(); who && who != member && who->IsAlive() && who->HealthBelowPct(80) &&
                            member->GetExactDist2d(who) > 36.0f && member->GetExactDist2d(who) < 80.0f &&
                            toHealer(who->GetPositionX(), who->GetPositionY()) > 36.0f &&
                            (!alone || member->GetExactDist2d(who) < member->GetExactDist2d(alone)))
                            alone = who;
                    if (alone)
                    {
                        float const d = member->GetExactDist2d(alone), go = std::min(d - 30.0f, 14.0f);
                        float const x = member->GetPositionX() + (alone->GetPositionX() - member->GetPositionX()) / d * go;
                        float const y = member->GetPositionY() + (alone->GetPositionY() - member->GetPositionY()) / d * go;
                        if (std::none_of(mounds.begin(), mounds.end(), [&](Creature* mound) { return mound->GetExactDist2d(x, y) < 17.0f; }))
                        {
                            steer(member, x, y, 700, true);
                            continue;
                        }
                    }
                }
                // (Nothing for the melee to do, and the healers and casters keep their places.)
                if (!member->IsInCombat() || BotDriver::FightsInMelee(member) || member->getClass() == CLASS_HUNTER)
                    BotDriver::PauseAI(member, PauseMs);
                continue;
            }
            // (Late, whom one follows runs at once, however far off it is: it is faster by two yards a second, and a priest who let it
            // come to 44 yd had him 14 yd behind it when he came out, 2026-12-27.)
            // How long, in quarters of a second out of the next three, mounds that follow the member are beside it on a way in
            // that direction. (A warlock ran from the nearer of two and into the other: both on it for five seconds, 5586
            // health, 2026-12-26. With both behind it one Quake is the most it gets at first.)
            std::vector<Creature*> after;
            for (Creature* mound : mounds)
                if (mound->GetVictim() == member && member->GetExactDist2d(mound) < 45.0f)
                    after.push_back(mound);
            auto beside = [&](float angle)
            {
                float mx = member->GetPositionX(), my = member->GetPositionY();
                float const own = member->GetSpeed(MOVE_RUN) * 0.25f;
                std::vector<std::pair<float, float>> at;
                for (Creature* mound : after)
                    at.emplace_back(mound->GetPositionX(), mound->GetPositionY());
                float ticks = 0.0f;
                for (int tick = 0; tick < 12; ++tick)
                {
                    mx += own * std::cos(angle);
                    my += own * std::sin(angle);
                    for (std::size_t k = 0; k < after.size(); ++k)
                    {
                        float const gap = std::max(0.1f, std::hypot(mx - at[k].first, my - at[k].second));
                        float const pace = std::min(gap, std::max(own, after[k]->GetSpeed(MOVE_RUN) * 0.25f));
                        at[k].first += (mx - at[k].first) / gap * pace;
                        at[k].second += (my - at[k].second) / gap * pace;
                        if (gap - pace < 9.0f)
                            ticks += 1.0f;
                    }
                }
                return ticks;
            };
            float bestScore = -9999.0f, bestX = 0.0f, bestY = 0.0f;
            // The last seconds: all that counts is how near one is to where he may come out, and the best place may be behind a mound that
            // runs past. (Judged by the least distance on the way, a shaman between two that crossed its place turned round twice and
            // stood 14 and 19 yards from them: 6842, 2026-12-30.)
            if (comesAt <= Ahead)
            {
                float const pace = member->GetSpeed(MOVE_RUN) * 0.25f, heading = member->GetOrientation();
                bool const runs = member->isMoving();
                bool stays = false;
                for (int i = -1; i < 24; ++i)
                    for (float const step : { 7.0f, 14.0f, 24.0f })
                    {
                        if (i < 0 && step > 7.0f)
                            continue;
                        float const angle = Pi / 12.0f * float(i), reach = i < 0 ? 0.0f : step;
                        float const x = member->GetPositionX() + reach * std::cos(angle), y = member->GetPositionY() + reach * std::sin(angle);
                        // Where the member is when he comes: on the way still, when the place is too far.
                        float const gone = std::min(reach, pace * float(comesAt));
                        float const px = member->GetPositionX() + gone * std::cos(angle), py = member->GetPositionY() + gone * std::sin(angle);
                        float score = 0.0f;
                        for (Landing const& landing : landings)
                        {
                            float d = std::hypot(px - landing.x, py - landing.y);
                            if (landing.target == member)
                            {
                                float const speed = std::max(member->GetSpeed(MOVE_RUN), chaser ? chaser->GetSpeed(MOVE_RUN) : 0.0f) * 0.25f;
                                d = chaser ? std::max(0.0f, std::hypot(px - chaser->GetPositionX(), py - chaser->GetPositionY()) - speed * float(comesAt)) : d;
                            }
                            // (He reaches 22 yards.)
                            score -= landing.odds * (d < 22.5f ? 100.0f - d : d < 28.0f ? (28.0f - d) * 12.0f : 0.0f);
                            score += landing.odds * 0.1f * std::min(60.0f, d);
                        }
                        // (Nor through one that runs by: each second beside it is a Quake.)
                        for (std::size_t k = 0; k < mounds.size(); ++k)
                            if (mounds[k]->GetVictim() != member)
                                for (std::size_t tick = 0; tick <= comesAt; tick += 2)
                                {
                                    float const at = std::min(reach, pace * float(tick));
                                    if (std::hypot(member->GetPositionX() + at * std::cos(angle) - tracks[k][tick].first,
                                        member->GetPositionY() + at * std::sin(angle) - tracks[k][tick].second) < 8.0f)
                                        score -= 6.0f;
                                }
                        if (runs && i >= 0)
                            score += 3.0f * std::cos(angle - heading);
                        // (Whom a mound follows brings it to whoever is there.)
                        if (chaser)
                            for (Player* other : all)
                                if (float const d = other == member ? 99.0f : std::hypot(px - other->GetPositionX(), py - other->GetPositionY());
                                    d < 28.0f && bare(other))
                                    score -= 0.3f * (28.0f - d);
                        score -= std::max(0.0f, std::hypot(x - fight.x, y - fight.y) - 85.0f) * 1.5f;
                        if (score <= bestScore)
                            continue;
                        if (i >= 0)
                        {
                            float const z = ground(x, y, member->GetPositionZ());
                            if (z <= INVALID_HEIGHT || std::fabs(z - member->GetPositionZ()) > 7.0f || sGroundGuard.WouldCancel(member, x, y, z))
                                continue;
                        }
                        stays = i < 0;
                        bestScore = score;
                        bestX = x;
                        bestY = y;
                    }
                if (stays)
                {
                    if (member->isMoving())
                        member->StopMoving();
                    BotDriver::PauseAI(member, PauseMs);
                }
                else if (bestScore > -9999.0f)
                    steer(member, bestX, bestY, 500, true);
                if (std::find(healers.begin(), healers.end(), member) != healers.end())
                    help(member, true);
                continue;
            }
            for (int i = 0; i < 16; ++i)
            {
                float const caught = after.size() > 1 ? beside(Pi / 8.0f * float(i)) : 0.0f;
                for (float const step : { 22.0f, 12.0f })
                {
                    float const angle = Pi / 8.0f * float(i);
                    float const x = member->GetPositionX() + step * std::cos(angle), y = member->GetPositionY() + step * std::sin(angle);
                    float score = 0.0f;
                    float least = 60.0f;
                    for (std::size_t k = 0; k < mounds.size(); ++k)
                    {
                        Creature* const mound = mounds[k];
                        // Where it is when the member gets there, if it follows; and the way past it.
                        float d = std::hypot(x - mound->GetPositionX(), y - mound->GetPositionY());
                        if (mound->GetVictim() != member)
                            for (std::size_t tick = std::min<std::size_t>(4, lastTick); tick <= lastTick; ++tick)
                            {
                                float const gone = std::min(1.0f, member->GetSpeed(MOVE_RUN) * 0.25f * float(tick) / step);
                                d = std::min(d, std::hypot(member->GetPositionX() + (x - member->GetPositionX()) * gone - tracks[k][tick].first,
                                    member->GetPositionY() + (y - member->GetPositionY()) * gone - tracks[k][tick].second));
                            }
                        least = std::min(least, d);
                        float const half = std::hypot((x + member->GetPositionX()) * 0.5f - mound->GetPositionX(),
                            (y + member->GetPositionY()) * 0.5f - mound->GetPositionY());
                        if (half < 10.0f && half < member->GetExactDist2d(mound))
                            score -= 25.0f;
                    }
                    // (He comes out of any of them and reaches 22 yards: at the end nothing counts as much as that.)
                    score += late ? least - 3.0f * std::max(0.0f, wanted - least) : least;
                    if (chaser)
                        score += std::hypot(x - chaser->GetPositionX(), y - chaser->GetPositionY());
                    for (Line const& line : lines)
                        if (float const d = onLine(line, x, y); line.target != member && d < lane)
                            score -= (late ? 1.5f : 3.0f) * (lane - d);
                    // (In reach of the healers, and not in the middle, where the mounds cross.)
                    float const off = std::hypot(x - fight.x, y - fight.y);
                    score -= std::max(0.0f, off - (late ? 85.0f : 56.0f)) * 1.5f + std::max(0.0f, 24.0f - off);
                    if (healers.size() > 2 && (!late || member->HealthBelowPct(60)))
                        score -= std::max(0.0f, toHealer(x, y) - 34.0f) * (chaser || member->HealthBelowPct(85) ? 2.5f : 1.0f);
                    score += 6.0f * std::cos(std::atan2(y - fight.y, x - fight.x) - bearing);
                    score -= 5.0f * caught;
                    if (farWard)
                        score -= 2.5f * std::max(0.0f, std::hypot(x - ward->GetPositionX(), y - ward->GetPositionY()) - 25.0f);
                    // (Whom a mound follows takes it away from the others.)
                    for (Player* other : all)
                        if (float const d = other == member ? 99.0f : std::hypot(x - other->GetPositionX(), y - other->GetPositionY());
                            d < (chaser && late ? 24.0f : 14.0f))
                            score -= chaser ? 8.0f : d < 9.0f ? 8.0f : 4.0f;
                    if (score <= bestScore)
                        continue;
                    float const z = ground(x, y, member->GetPositionZ());
                    if (z <= INVALID_HEIGHT || std::fabs(z - member->GetPositionZ()) > 7.0f || sGroundGuard.WouldCancel(member, x, y, z))
                        continue;
                    bestScore = score;
                    bestX = x;
                    bestY = y;
                }
            }
            if (bestScore > -9999.0f)
                steer(member, bestX, bestY, 700, true);
            if (std::find(healers.begin(), healers.end(), member) != healers.end())
                help(member, true);
        }
        return;
    }

    // He is up.
    fight.health = ouro->GetHealthPct();
    for (Player* member : all)
        if (member->getClass() == CLASS_HUNTER && played(member) && member->HasAura(13159))
            CastOne(member, member, { "aspect of the dragonhawk", "aspect of the hawk" });
    float const cx = ouro->GetPositionX(), cy = ouro->GetPositionY();
    auto angleOf = [&](Player const* member) { return std::atan2(member->GetPositionY() - cy, member->GetPositionX() - cx); };
    auto offFront = [&](float angle) { return std::fabs(Turn(angle - fight.front)); };
    // The nearest free places of some members on a ring round him, off his front by an angle and no further than another.
    std::vector<std::pair<float, float>> taken;
    auto deal = [&](std::vector<Player*> const& members, float ring, float least2, float most, float apart)
    {
        for (Player* member : members)
        {
            float least = 9999.0f;
            std::pair<float, float> spot { 0.0f, 0.0f };
            for (float const r : { ring, ring + 4.0f })
                for (float a = -Pi; a < Pi; a += 0.10f)
                {
                    if (std::fabs(a) < least2 || std::fabs(a) > most)
                        continue;
                    float const x = cx + r * std::cos(fight.front + a), y = cy + r * std::sin(fight.front + a);
                    float const cost = member->GetExactDist2d(x, y) + (r - ring);
                    if (cost >= least || std::any_of(taken.begin(), taken.end(), [&](std::pair<float, float> const& other)
                        { return std::hypot(other.first - x, other.second - y) < apart; }))
                        continue;
                    float const z = ground(x, y, fight.z);
                    if (z <= INVALID_HEIGHT || std::fabs(z - fight.z) > 6.0f || !map->isInLineOfSight(x, y, z + 2.0f, cx, cy, fight.z + 4.0f,
                        lead->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        continue;
                    least = cost;
                    spot = { x, y };
                }
            if (least < 9999.0f)
            {
                fight.spot[member->GetGUID()] = spot;
                taken.push_back(spot);
            }
        }
    };
    if (!fight.since || fight.guid != ouro->GetGUID())
    {
        fight.guid = ouro->GetGUID();
        fight.since = now;
        fight.divedAt = fight.goAt = fight.tankedSince = 0;
        fight.x = cx;
        fight.y = cy;
        fight.z = ouro->GetPositionZ();
        fight.spot.clear();
        fight.moved.clear();
        fight.cleared = false;
        // The front: where the fewest stand who are no tanks, near a tank.
        float best = 9999.0f;
        for (int i = 0; i < 24; ++i)
        {
            float const angle = Pi / 12.0f * float(i) - Pi;
            float cost = 0.0f;
            for (Player* member : all)
                if (std::find(tanks.begin(), tanks.end(), member) == tanks.end() && std::fabs(Turn(angleOf(member) - angle)) < FrontArc)
                    cost += 1.0f;
            float nearest = Pi;
            for (Player* tank : tanks)
                nearest = std::min(nearest, std::fabs(Turn(angleOf(tank) - angle)));
            cost += nearest;
            float const x = cx + 14.0f * std::cos(angle), y = cy + 14.0f * std::sin(angle);
            if (float const z = ground(x, y, fight.z); z <= INVALID_HEIGHT || std::fabs(z - fight.z) > 5.0f)
                cost += 50.0f;
            if (cost < best)
            {
                best = cost;
                fight.front = angle;
            }
        }
        // (Half of the healers on each side, from his front to his back: all of them stood near the front, and nobody
        // reached the melee behind him, 2026-12-26.)
        std::vector<Player*> sorted = healers, rest;
        std::sort(sorted.begin(), sorted.end(), [&](Player* a, Player* b)
            { return Turn(angleOf(a) - fight.front) < Turn(angleOf(b) - fight.front); });
        std::size_t const left = sorted.size() / 2;
        for (std::size_t i = 0; i < sorted.size(); ++i)
        {
            bool const onLeft = i < left;
            std::size_t const count = onLeft ? left : sorted.size() - left, k = onLeft ? i : i - left;
            float const share = count > 1 ? float(k) / float(count - 1) : 0.5f;
            float const a = fight.front + (onLeft ? -2.7f + 1.75f * share : 0.95f + 1.75f * share);
            float const x = cx + 32.5f * std::cos(a), y = cy + 32.5f * std::sin(a);
            float const z = ground(x, y, fight.z);
            if (z <= INVALID_HEIGHT || std::fabs(z - fight.z) > 6.0f)
            {
                rest.push_back(sorted[i]);
                continue;
            }
            fight.spot[sorted[i]->GetGUID()] = { x, y };
            taken.push_back({ x, y });
        }
        // (The casters beyond the Sweep, beside or behind him.)
        deal(rest, 32.5f, FrontArc + 0.05f, 2.7f, 4.5f);
        deal(casters, 34.0f, FrontArc + 0.05f, Pi, 4.5f);
        LOG_INFO(ActivityLog, "activity: Ouro is up with {:.0f}% health: {} tanks, front {:.0f} degrees, {} places for healers and casters",
            fight.health, tanks.size(), fight.front * 180.0f / Pi, taken.size());
    }

    ThreatManager const& threat = ouro->GetThreatMgr();
    Unit* victim = ouro->GetVictim();
    Player* holder = nullptr;
    for (Player* tank : tanks)
        if (tank == victim)
            holder = tank;
    auto stunned = [](Player* member) { return member->HasUnitState(UNIT_STATE_STUNNED); };
    auto by = [&](Player* a, Player* b) { return threat.GetThreat(a, true) > threat.GetThreat(b, true); };
    std::vector<Player*> ranked = tanks;
    std::sort(ranked.begin(), ranked.end(), by);
    // The blast goes to the one with the most threat, who need not be the one he hits: that one belongs to the front.
    uint32 const upFor = getMSTimeDiff(fight.since, now);
    uint32 const toBlast = 20000 - upFor % 20000;
    Player* front = nullptr;
    for (Player* tank : ranked)
        if (!stunned(tank) && tank->GetExactDist2d(ouro) < 45.0f && (!front || (threat.GetThreat(front, true) < 1.0f &&
            tank->GetExactDist2d(ouro) < front->GetExactDist2d(ouro))))
            front = tank;
    for (Player* tank : tanks)
        if (front && tank->GetGUID() == fight.frontTank && tank != front && !stunned(tank) && toBlast > 6000 &&
            threat.GetThreat(tank, true) > 0.85f * threat.GetThreat(front, true))
            front = tank;
    if (!front)
        front = holder;
    fight.frontTank = front ? front->GetGUID() : ObjectGuid::Empty;
    if (holder && holder->GetExactDist2d(ouro) < ReachYards)
    {
        if (!fight.tankedSince)
            fight.tankedSince = now;
    }
    else
        fight.tankedSince = 0;
    Spell* cast = ouro->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    bool const blasting = cast && cast->GetSpellInfo()->Id == SandBlast;
    if (blasting)
        fight.blastAt = now;
    bool const afterBlast = fight.blastAt && getMSTimeDiff(fight.blastAt, now) < 7000;
    uint32 const toSweep = 22000 - upFor % 22000;
    // The Sweep throws the tanks out of his reach as well, and for a second or two he takes whoever is in it. A warrior who had
    // landed 24 yd from him ran back in before a tank was there and got 4900 in one blow, 2026-12-27.
    bool const swept = upFor > 21800 && (upFor + 200) % 22000 < 6000;
    if (swept && (upFor + 200) % 22000 < 1000)
        fight.tankedSince = 0;
    float next = 0.0f;                           // the threat of the tank he turns to after the blast
    for (Player* tank : ranked)
        if (tank != holder && tank != front && tank->GetExactDist2d(ouro) < 30.0f)
            next = std::max(next, threat.GetThreat(tank, true));

    // Ninety seconds after he came he dives, and all five mounds begin where he was: who has nothing to do there goes
    // before the last Sweep, the tanks when it has thrown them.
    bool const dives = fight.health > 20.5f && upFor > 85500;
    if (dives && !fight.cleared)
    {
        fight.cleared = true;
        for (auto const& [guid, spot] : fight.spot)
            taken.push_back(spot);
        deal(melee, 38.0f, 0.0f, Pi, 8.0f);
        deal(tanks, 38.0f, 0.0f, Pi, 8.0f);
    }

    // Round him, never through his reach or his front.
    auto round = [&](Player* member, float x, float y, uint32 every, bool interrupt)
    {
        float const own = angleOf(member), goal = std::atan2(y - cy, x - cx);
        float const r = member->GetExactDist2d(cx, cy);
        float turn = Turn(goal - own);
        if (r < 28.0f && std::hypot(x - cx, y - cy) > 28.0f && std::fabs(turn) > 0.35f)
        {
            steer(member, cx + 35.0f * std::cos(own + std::clamp(turn, -0.35f, 0.35f)), cy + 35.0f * std::sin(own + std::clamp(turn, -0.35f, 0.35f)), every, interrupt);
            return;
        }
        if (std::fabs(turn) > 0.9f && std::hypot(x - cx, y - cy) > 24.0f)
        {
            // (The way round that does not lead across the front.)
            float const toFront = Turn(fight.front - own);
            if (offFront(own) > FrontArc && toFront * turn > 0.0f && std::fabs(toFront) < std::fabs(turn))
                turn = turn > 0.0f ? turn - 2.0f * Pi : turn + 2.0f * Pi;
            float const step = std::clamp(turn, -0.75f, 0.75f);
            float const wide = std::max(35.0f, std::min(r, 45.0f));
            steer(member, cx + wide * std::cos(own + step), cy + wide * std::sin(own + step), every, interrupt);
            return;
        }
        steer(member, x, y, every, interrupt);
    };

    // He hits somebody who is no tank, for 5000 to 9000: a paladin's hand is over it before his next blow.
    if (Player* wrong = victim ? victim->ToPlayer() : nullptr; wrong && !holder && fight.savedAt + 900 < now && !wrong->HasAura(25771) &&
        wrong->GetExactDist2d(ouro) < ReachYards)
        for (Player* healer : healers)
            if (healer->getClass() == CLASS_PALADIN && healer != wrong && played(healer) && !healer->HasUnitState(UNIT_STATE_CONTROLLED) &&
                healer->GetExactDist(wrong) < 30.0f)
            {
                uint32 const hand = BotDriver::SpellIdByName(healer, "hand of protection");
                if (!hand || !BotDriver::CouldCast(healer, wrong, "hand of protection"))
                    continue;
                if (healer->IsNonMeleeSpellCast(false, false, true))
                    healer->InterruptNonMeleeSpells(false);
                if (CastOne(healer, wrong, { "hand of protection" }))
                {
                    LOG_INFO(ActivityLog, "activity: {} protects {} from Ouro", healer->GetName(), wrong->GetName());
                    fight.savedAt = now;
                    break;
                }
            }

    // The tanks: one before him, the others at his flanks.
    {
        std::vector<float> flanks { fight.front + 1.65f, fight.front - 1.65f, fight.front + 2.35f, fight.front - 2.35f };
        for (Player* tank : tanks)
        {
            float side = fight.front;
            if (tank != front)
            {
                auto const nearest = std::min_element(flanks.begin(), flanks.end(), [&](float a, float b)
                    { return std::fabs(Turn(angleOf(tank) - a)) < std::fabs(Turn(angleOf(tank) - b)); });
                if (nearest == flanks.end())
                    continue;
                side = *nearest;
                flanks.erase(nearest);
            }
            if (!played(tank) || tank->HasUnitState(UNIT_STATE_CONTROLLED))
                continue;
            if (auto const spot = fight.spot.find(tank->GetGUID()); dives && upFor > 89600 && spot != fight.spot.end())
            {
                steer(tank, spot->second.first, spot->second.second, 700, true);
                continue;
            }
            // (Not at him when he dives, 90 s after he came: all five mounds begin there.)
            // (Back at him at once when he comes out, or after a Sweep.)
            if (float const d = tank->GetExactDist2d(ouro); d > 24.0f && d < 44.0f && (!holder || tank == front) && !tank->IsFalling())
                CastOne(tank, ouro, { "charge", "intercept", "feral charge - bear" });
            float const ring = upFor > 80000 && fight.health > 20.0f ? 17.0f : 12.0f;
            float const x = cx + ring * std::cos(side), y = cy + ring * std::sin(side);
            if (tank->GetExactDist2d(x, y) > 4.0f)
            {
                steer(tank, x, y, 700, true);
                // (In his reach already it strikes on its way.)
                if (tank->GetExactDist2d(ouro) > 20.0f)
                    continue;
                BotDriver::PauseAI(tank, 100);
            }
            else if (tank->isMoving())
                tank->StopMoving();
            if (tank->GetVictim() != ouro || tank->GetTarget() != ouro->GetGUID())
                BotDriver::Attack(tank, ouro);
        }
    }

    // The scarabs that came with him: whoever does damage takes the nearest one while the tanks get hold of him.
    std::vector<Creature*> scarabs;
    {
        std::list<Creature*> found;
        ouro->GetCreatureListWithEntryInGrid(found, ScarabEntry, 120.0f);
        for (Creature* scarab : found)
            if (scarab->IsAlive() && scarab->IsInCombat())
                scarabs.push_back(scarab);
    }
    auto scarabFor = [&](Player* member, float yards)
    {
        Creature* best = nullptr;
        for (Creature* scarab : scarabs)
            if (float const d = member->GetExactDist2d(scarab); d < yards && (!best || d < member->GetExactDist2d(best)) &&
                (!BotDriver::FightsInMelee(member) || scarab->GetExactDist2d(cx, cy) > ReachYards + 1.0f))
                best = scarab;
        return best;
    };

    for (std::vector<Player*> const* some : { &healers, &casters })
        for (Player* member : *some)
        {
            if (!played(member) || member->HasUnitState(UNIT_STATE_CONTROLLED))
                continue;
            auto const spot = fight.spot.find(member->GetGUID());
            float const r = member->GetExactDist2d(cx, cy);
            bool const danger = r < 31.0f || offFront(angleOf(member)) < FrontArc - 0.08f;
            if (spot != fight.spot.end())
            {
                float const off = member->GetExactDist2d(spot->second.first, spot->second.second);
                if (off > 3.0f && (danger || off > 6.0f || member->isMoving()))
                {
                    round(member, spot->second.first, spot->second.second, 900, danger);
                    continue;
                }
                if (member->isMoving())
                    member->StopMoving();
            }
            if (some == &healers)
                continue;
            if (Creature* scarab = scarabFor(member, 34.0f))
            {
                if (member->GetTarget() != scarab->GetGUID() && !member->IsNonMeleeSpellCast(false, false, true))
                    BotDriver::Attack(member, scarab);
            }
            else if (!fight.tankedSince || getMSTimeDiff(fight.tankedSince, now) < 1500)
            {
                if (upFor < 8000)
                    BotDriver::PauseAI(member, PauseMs);
            }
            // (He blasts whoever has the most threat, out of his reach or not.)
            else if (front && threat.GetThreat(member, true) > 0.80f * threat.GetThreat(front, true))
            {
                if (member->GetVictim())
                    member->AttackStop();
                BotDriver::PauseAI(member, PauseMs);
            }
            else if (member->GetTarget() != ouro->GetGUID() && !member->IsNonMeleeSpellCast(false, false, true))
                BotDriver::Attack(member, ouro);
        }

    for (Player* member : melee)
    {
        if (!played(member) || member->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        float const own = threat.GetThreat(member, true);
        float const r = member->GetExactDist2d(cx, cy);
        float const angle = angleOf(member);
        bool const held = fight.tankedSince && ((upFor > 6000 && !swept) || getMSTimeDiff(fight.tankedSince, now) > (swept ? 1000u : 2500u));
        bool const loud = own > 0.85f * next && upFor > 6000;
        bool const weak = member->GetHealth() < 3300 && toSweep < 3500;
        bool const away = !held || victim == member || ((blasting || afterBlast) && own > 0.95f * next) || weak ||
            (holder && own > 1.02f * threat.GetThreat(holder, true));
        if (auto const spot = fight.spot.find(member->GetGUID()); dives && spot != fight.spot.end())
        {
            if (member->GetVictim() == ouro)
                member->AttackStop();
            round(member, spot->second.first, spot->second.second, 700, true);
            continue;
        }
        Creature* scarab = scarabFor(member, 45.0f);
        if (away)
        {
            float const ring = weak ? 34.0f : 27.0f;
            if (r < ring - 1.0f || (offFront(angle) < FrontArc && r < 66.0f))
            {
                float const side = Turn(angle - fight.front);
                float const goal = std::fabs(side) < FrontArc + 0.1f ? fight.front + (side < 0.0f ? -(FrontArc + 0.35f) : FrontArc + 0.35f) : angle;
                steer(member, cx + (ring + 1.5f) * std::cos(goal), cy + (ring + 1.5f) * std::sin(goal), 500, true);
                continue;
            }
            if (scarab)
            {
                if (member->GetVictim() != scarab)
                    BotDriver::Attack(member, scarab);
                continue;
            }
            if (member->GetVictim())
                member->AttackStop();
            BotDriver::PauseAI(member, PauseMs);
            continue;
        }
        if (scarab && upFor < 30000)
        {
            if (member->GetVictim() != scarab)
                BotDriver::Attack(member, scarab);
            continue;
        }
        // In behind him.
        if (r > 19.0f || offFront(angle) < FrontArc + 0.1f)
        {
            float const side = Turn(angle - fight.front);
            float const wantedSide = std::max(2.0f, std::min(std::fabs(side), 2.9f));
            float const goal = fight.front + (side < 0.0f ? -wantedSide : wantedSide);
            if (r > 24.0f && std::fabs(Turn(goal - angle)) > 0.4f)
                round(member, cx + 27.0f * std::cos(goal), cy + 27.0f * std::sin(goal), 700, true);
            else
                steer(member, cx + 15.0f * std::cos(goal), cy + 15.0f * std::sin(goal), 700, true);
            continue;
        }
        if (loud)
        {
            if (member->GetVictim())
                member->AttackStop();
            BotDriver::PauseAI(member, PauseMs);
            continue;
        }
        if (member->GetVictim() != ouro)
            BotDriver::Attack(member, ouro);
    }
}
