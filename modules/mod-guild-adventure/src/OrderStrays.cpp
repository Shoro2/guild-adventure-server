/*
 * A raid's member that fights far from the raid (thrown there, or gone there after its foe) in the order planner. Part of
 * OrderService; kept in a file of its own.
 *
 * Nobody heals who fights alone, and the raid stands where its fight is: whoever has a creature on it and no healer within
 * reach takes the creature along to the nearest healer, as a player does. And whom a blow threw onto a ledge high above
 * the raid jumps down once it has the health for the fall. Who carries a wound that goes on (a Plague) and stands out of
 * every healer's reach, or is left with it after the fight, gets a healer of its own.
 */

#include "OrderService.h"
#include "Ammunition.h"
#include "BotDriver.h"
#include "Creature.h"
#include "DungeonNav.h"
#include "DungeonRoles.h"
#include "FightEscape.h"
#include "GroundGuard.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "PathProbe.h"
#include "Player.h"
#include "RunTrace.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr float HealYards = 45.0f;      // a heal reaches 40 yd; a step of either side more
    constexpr float BackYards = 25.0f;      // so near to a healer it fights on
    constexpr uint32 AloneMs = 3000;
    constexpr uint32 PauseMs = 450;

    // A player's jump from a run: 7 yd/s ahead, 7.96 yd/s up, 1.64 yd high.
    constexpr float JumpAhead = 7.0f;
    constexpr float JumpUp = 7.96f;
    constexpr float JumpHigh = 1.64f;
    constexpr float FallSpeedUp = 19.2911f;

    bool HealWith(Player* healer, Player* patient, std::initializer_list<char const*> names)
    {
        for (char const* name : names)
        {
            uint32 const spell = BotDriver::SpellIdByName(healer, name);
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (!info || healer->HasSpellCooldown(spell) || (patient != healer && (!healer->IsWithinCombatRange(patient, info->GetMaxRange(true)) ||
                !healer->IsWithinLOSInMap(patient))))
                continue;
            if (healer->CastSpell(patient, spell, false) == SPELL_CAST_OK)
                return true;
        }
        return false;
    }

    // Whether something hostile goes on hurting it: a Plague, a poison, a burn.
    bool Wounded(Player const* member)
    {
        for (AuraType type : { SPELL_AURA_PERIODIC_DAMAGE, SPELL_AURA_PERIODIC_DAMAGE_PERCENT, SPELL_AURA_PERIODIC_TRIGGER_SPELL })
            for (AuraEffect const* effect : member->GetAuraEffectsByType(type))
                if (!effect->GetSpellInfo()->IsPositive() && effect->GetCasterGUID() != member->GetGUID())
                    return true;
        return false;
    }

    // A shaman takes its totems back when nobody fights beside the one that shoots, and it is left behind or something sleeps or
    // walks by near it. (Naxxramas, 2026-12-28: a Searing Totem of the last pack shot at a patrol of five that passed it, while
    // the raid went to its places for the Four Horsemen; one of them died.)
    void TakeTotemsBack(Player* shaman, GuidVector const& group)
    {
        constexpr uint32 TotemicRecall = 36936;
        constexpr float UsedYards = 22.0f, LeftYards = 25.0f, NearYards = 45.0f;
        ObjectGuid const guid = shaman->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE];
        Creature* totem = guid ? shaman->GetMap()->GetCreature(guid) : nullptr;
        if (!totem || !totem->IsAlive() || !shaman->HasSpell(TotemicRecall) || shaman->IsNonMeleeSpellCast(false, false, true))
            return;
        SpellInfo const* made = sSpellMgr->GetSpellInfo(totem->GetUInt32Value(UNIT_CREATED_BY_SPELL));
        std::string_view const name = made && made->SpellName[0] ? made->SpellName[0] : "";
        if (!name.starts_with("Searing Totem") && !name.starts_with("Magma Totem") && !name.starts_with("Fire Elemental Totem"))
            return;
        for (ObjectGuid const& other : group)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(other); member && member->FindMap() == shaman->FindMap())
                for (Unit* foe : member->getAttackers())
                    if (foe->IsAlive() && foe->GetExactDist(totem) < UsedYards)
                        return;
        if (shaman->GetExactDist(totem) > LeftYards || Escape::BystanderWithin(shaman, totem->GetPositionX(), totem->GetPositionY(), NearYards))
            shaman->CastSpell(shaman, TotemicRecall, false);
    }

    struct Landing
    {
        float angle = 0.0f, x = 0.0f, y = 0.0f, z = 0.0f;
        float cost = 0.0f;                      // the share of its full health the fall takes
    };

    // Where a jump off here gets the member down to ground with a way to `lead`: the shallowest of sixteen directions.
    bool FindJumpDown(Player* member, Player const* lead, Landing& best)
    {
        Map* map = member->GetMap();
        float const x0 = member->GetPositionX(), y0 = member->GetPositionY(), z0 = member->GetPositionZ();
        bool found = false;
        for (uint8 side = 0; side < 16; ++side)
        {
            float const angle = side * float(M_PI) / 8.0f;
            float x = x0, y = y0, z = z0, floor = INVALID_HEIGHT;
            for (float r = 0.7f; r <= 40.0f; r += 0.7f)
            {
                float const t = r / JumpAhead;
                float const px = x0 + std::cos(angle) * r, py = y0 + std::sin(angle) * r;
                float const pz = z0 + JumpUp * t - FallSpeedUp * t * t / 2.0f;
                bool const wall = !map->isInLineOfSight(x, y, z + 1.0f, px, py, pz + 1.0f, member->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                    VMAP::ModelIgnoreFlags::Nothing);
                // (Against a wall it slides down.)
                float const below = map->GetHeight(member->GetPhaseMask(), wall ? x : px, wall ? y : py, z + 1.0f, true, 120.0f);
                if (wall || (below > INVALID_HEIGHT && pz <= below))
                {
                    floor = below;
                    if (!wall)
                    {
                        x = px;
                        y = py;
                    }
                    break;
                }
                x = px;
                y = py;
                z = pz;
            }
            if (floor <= INVALID_HEIGHT || floor > z0 - 6.0f || (found && floor <= best.z))
                continue;
            NavPoint ground;
            if (!sDungeonNav.NearestOnMesh(member->GetMapId(), x, y, floor, 3.0f, ground) || std::fabs(ground.z - floor) > 3.0f ||
                !sDungeonNav.FindWay(member->GetMapId(), ground.x, ground.y, ground.z, lead->GetPositionX(), lead->GetPositionY(),
                    lead->GetPositionZ(), nullptr, nullptr, map))
                continue;
            float const fall = z0 + JumpHigh - floor;
            best = { angle, x, y, floor, fall < 14.57f ? 0.0f : std::max(0.018f * fall - 0.2426f, 0.0f) }; // (Player::HandleFall)
            found = true;
        }
        return found;
    }
}

void OrderService::StepRaidStrays(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    if (lead->GetMap()->IsRaid() && run.id)
        for (ObjectGuid const& guid : run.groupGuids)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->getClass() == CLASS_SHAMAN && member->IsInWorld() &&
                member->FindMap() == lead->FindMap() && member->IsAlive() && !member->IsCharmed() && sGuildBotHolder.IsAIPlayed(guid))
                TakeTotemsBack(member, run.groupGuids);
    // (Fights with places of their own for everybody see to it themselves.)
    if (!lead->GetMap()->IsRaid() || !run.id || run.skeram.since || run.trio.since || run.heigan.since || run.sartura.since || run.ouro.since || run.cthunEye || run.cthunBody ||
        !run.twinSide.empty() || run.sapphiron.since || run.sapphironGround.since || run.anub.since || run.grobbulus.since ||
        run.poisonLanes.since || rt.pull.active)
    {
        run.strays.clear();
        return;
    }
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (getMSTimeDiff(run.straysLooked, now) < 400)
        return;
    run.straysLooked = now;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> healers, fighters;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive())
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Healer)
            healers.push_back(member);
        else if (member->IsInCombat())
            fighters.push_back(member);
    }
    for (Player* member : fighters)
    {
        auto stray = run.strays.find(member->GetGUID());
        Player* nearest = nullptr;
        for (Player* healer : healers)
            if (!nearest || healer->GetExactDist(member) < nearest->GetExactDist(member))
                nearest = healer;
        bool const back = stray != run.strays.end() && stray->second.back;
        if (!nearest || !sGuildBotHolder.IsAIPlayed(member->GetGUID()) || nearest->GetExactDist(member) <= (back ? BackYards : HealYards) ||
            std::none_of(member->getAttackers().begin(), member->getAttackers().end(), [](Unit* foe) { return foe->IsAlive() && foe->IsCreature(); }))
        {
            if (stray != run.strays.end())
                run.strays.erase(stray);
            continue;
        }
        if (stray == run.strays.end())
        {
            run.strays[member->GetGUID()].since = now;
            continue;
        }
        // (The tank that draws a pack to the line walks there by itself, HoldQirajiLine.)
        if (member == lead && run.qiraji.since && now < run.raidHoldUntil)
            continue;
        if (getMSTimeDiff(stray->second.since, now) < AloneMs || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling() || member->IsCharmed())
            continue;
        BotDriver::PauseAI(member, PauseMs + 400);
        if (stray->second.back && member->isMoving() && getMSTimeDiff(stray->second.sent, now) < 1500)
            continue;
        bool const way = WalkDungeonWay(member, nearest->GetPositionX(), nearest->GetPositionY(), nearest->GetPositionZ(), true);
        if (!stray->second.back)
            LOG_INFO(ActivityLog, "activity: {} fights {:.0f} yd from the next healer {} at ({:.0f}, {:.0f}, {:.0f}): {}", member->GetName(),
                nearest->GetExactDist(member), nearest->GetName(), member->GetPositionX(), member->GetPositionY(), member->GetPositionZ(),
                way ? "it takes its foe along to the raid" : "and there is no way to the raid");
        stray->second.back = true;
        stray->second.sent = now;
    }
}

// Nobody stands in slime. (Naxxramas, 2026-12-27: the leader waited at the edge of the slime across Patchwerk's corridor, a dozen
// members behind it stood in it for four minutes, at 500 health a second, until their healers had no mana left.)
void OrderService::StepRaidSlime(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (lead->GetMapId() != 533 || !run.id || run.slimeFight.stand || getMSTimeDiff(run.slimeLooked, now) < 700)
        return;
    run.slimeLooked = now;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            !sGuildBotHolder.IsAIPlayed(guid) || member->isMoving() || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsCharmed())
            continue;
        float const mx = member->GetPositionX(), my = member->GetPositionY(), mz = member->GetPositionZ();
        if (!Escape::SlimeNear(member, mx, my, mz))
            continue;
        // (Who fights hand to hand as well: a tank and six swords stood in it for five seconds with their foe beside it on dry
        // ground, 2026-12-28. A foe that stands in it itself is StepRaidSlimeFight's.)
        if (Unit* const victim = member->IsInCombat() && BotDriver::FightsInMelee(member) ? member->GetVictim() : nullptr;
            victim && Escape::SlimeNear(member, victim->GetPositionX(), victim->GetPositionY(), victim->GetPositionZ()))
            continue;
        float x = 0.0f, y = 0.0f, z = 0.0f, best = 0.0f;
        for (float yards = 3.0f; yards < 34.0f && (!best || yards < 12.0f); yards += 3.0f)
            for (uint8 step = 0; step < 16; ++step)
            {
                float const angle = float(step) * float(M_PI) / 8.0f;
                float const px = mx + yards * std::cos(angle), py = my + yards * std::sin(angle);
                float const pz = member->GetMap()->GetHeight(member->GetPhaseMask(), px, py, mz + 3.0f, true, 8.0f);
                if (pz <= INVALID_HEIGHT || std::fabs(pz - mz) > 4.0f || Escape::SlimeNear(member, px, py, pz, 4.0f) || !member->IsWithinLOS(px, py, pz + 2.0f))
                    continue;
                // (The near side of it, and rather the leader's.)
                float const cost = yards + 0.4f * lead->GetExactDist2d(px, py);
                if (!best || cost < best)
                {
                    best = cost;
                    x = px;
                    y = py;
                    z = pz;
                }
            }
        if (!best)
            continue;
        if (!member->IsStandState())
            member->SetStandState(UNIT_STAND_STATE_STAND);
        if (member->IsNonMeleeSpellCast(false, false, true))
            member->InterruptNonMeleeSpells(false);
        sRunTrace.RaidNote(guid, "move", "out_of_slime", 0, x, y, z);
        // (Straight: it is in sight. The walk along the dungeon's way stood still with a rogue in the slime until it was dead.)
        GoFightSpot(member, run.slimeFight.walks, x, y, z, now);
        BotDriver::PauseAI(member, 2500);
    }
}

void OrderService::StepRaidLedges(Player* lead, BotRuntime& rt)
{
    // (Temple of Ahn'Qiraj, 2026-12-26: a Vekniss Guardian's Impale threw two warriors 55 yd up onto the top of the hall's
    // wall. No way leads down from there, and they stood on it for a minute until they were put beside their tank.)
    auto& run = rt.dungeon;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!lead->GetMap()->IsRaid() || !run.id || getMSTimeDiff(run.ledgesLooked, now) < 1000)
        return;
    run.ledgesLooked = now;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    // Where the raid is: the member with the most others within 30 yd. (Not the leader: a Guardian threw it 78 yd onto the
    // rock beside the ramp, no higher than the raid stood, and the raid set out for it, 2026-12-27.)
    std::vector<Player*> standing;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* p = ObjectAccessor::FindConnectedPlayer(guid); p && p->IsInWorld() && p->FindMap() == lead->FindMap() && !p->IsBeingTeleported() && p->IsAlive())
            standing.push_back(p);
    Player* base = lead;
    std::ptrdiff_t most = 0;
    for (Player* p : standing)
        if (std::ptrdiff_t const around = std::count_if(standing.begin(), standing.end(), [p](Player* o) { return o->GetExactDist(p) < 30.0f; }); around > most)
        {
            most = around;
            base = p;
        }
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        bool const here = member && member != base && member->IsInWorld() && member->FindMap() == lead->FindMap() && !member->IsBeingTeleported() &&
            member->IsAlive();
        // (Nobody runs 20 yd in a second.)
        bool thrown = false;
        if (here)
        {
            auto const seen = run.ledgeSeen.find(guid);
            thrown = seen != run.ledgeSeen.end() && member->GetExactDist(&seen->second) > 20.0f;
            run.ledgeSeen[guid] = member->GetPosition();
        }
        else
            run.ledgeSeen.erase(guid);
        bool const flies = here && (!member->movespline->Finalized() || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsFalling());
        if (flies && (thrown || run.ledges.count(guid)))
        {
            run.ledges[guid].since = now;
            continue;
        }
        bool const stands = here && !flies && (thrown || run.ledges.count(guid) || member->GetPositionZ() > base->GetPositionZ() + 12.0f) &&
            member->GetExactDist(base) > 12.0f && !member->IsCharmed() && !member->GetTransport() && sGuildBotHolder.IsAIPlayed(guid);
        if (!stands)
        {
            run.ledges.erase(guid);
            continue;
        }
        auto& ledge = run.ledges[guid];
        if (!ledge.since)
            ledge.since = now;
        if (getMSTimeDiff(ledge.since, now) < 2000 || (ledge.sent && getMSTimeDiff(ledge.sent, now) < 4000))
            continue;
        ledge.sent = now;
        Landing down;
        if (sDungeonNav.FindWay(member->GetMapId(), member->GetPositionX(), member->GetPositionY(), member->GetPositionZ(),
                base->GetPositionX(), base->GetPositionY(), base->GetPositionZ(), nullptr, nullptr, member->GetMap()))
        {
            run.ledges.erase(guid);
            continue;
        }
        if (!FindJumpDown(member, base, down))
            continue;
        // (Amid a fight it keeps what the next blow takes; else its healers see to it below. Up there with a foe and without a
        // healer it only gets worse: a tank and a death knight waited 85 s for the health to jump and died, 2026-12-27.)
        float const left = member->GetHealthPct() / 100.0f - down.cost;
        bool const lost = !member->getAttackers().empty() || std::none_of(standing.begin(), standing.end(), [&](Player* other)
            {
                GuildBot const* bot = guild ? guild->FindMember(other->GetGUID()) : nullptr;
                return other != member && (bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(other->GetGUID())) == DungeonRole::Healer &&
                    other->IsWithinCombatRange(member, 40.0f) && other->IsWithinLOSInMap(member);
            });
        bool const jumps = left > (!lead->IsInCombat() ? 0.05f : lost ? 0.1f : 0.3f);
        if (jumps || !ledge.back)
            LOG_INFO(ActivityLog, "activity: {} stands on a ledge at ({:.0f}, {:.0f}, {:.0f}) with no way to the raid: {} ({:.0f} yd down to "
                "({:.0f}, {:.0f}, {:.0f}), the fall costs {:.0f} of its {:.0f}% health)", member->GetName(), member->GetPositionX(),
                member->GetPositionY(), member->GetPositionZ(), jumps ? "it jumps down" : "it waits for the health to jump down",
                member->GetPositionZ() - down.z, down.x, down.y, down.z, down.cost * 100.0f, member->GetHealthPct());
        ledge.back = true;
        if (!jumps)
            continue;
        BotDriver::PauseAI(member, 5000);
        member->InterruptNonMeleeSpells(false);
        member->AttackStop();
        member->Dismount();
        member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        member->StopMoving();
        member->SetFacingTo(down.angle);
        member->KnockbackFrom(member->GetPositionX() - std::cos(down.angle) * 3.0f, member->GetPositionY() - std::sin(down.angle) * 3.0f, JumpAhead, JumpUp);
    }
}

void OrderService::StepRaidFloors(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!lead->GetMap()->IsRaid() || !run.id || getMSTimeDiff(run.floorsLooked, now) < 500)
        return;
    run.floorsLooked = now;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            !member->movespline->Finalized() || member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsCharmed() || member->GetTransport() ||
            !sGuildBotHolder.IsAIPlayed(guid))
        {
            run.below.erase(guid);
            continue;
        }
        float const x = member->GetPositionX(), y = member->GetPositionY(), z = member->GetPositionZ();
        // At the edge of its floor's mesh, where the path finder starts from the floor below: a step back onto the mesh, from
        // which the way it was refused stays on the ground.
        if (GroundRefusals const refused = sGroundGuard.GetRefusals(guid, 1500, false); refused.count && refused.otherFloor)
        {
            constexpr float Across = 4.0f, UpDown = 1.9f, Further = 1.0f;
            float gx = 0.0f, gy = 0.0f, gz = 0.0f;
            if (NavmeshGroundNear(member, x, y, z, Across, UpDown, gx, gy, gz) && std::fabs(gz - z) <= UpDown)
            {
                float const away = std::hypot(gx - x, gy - y);
                if (away > 0.2f)
                {
                    gx += (gx - x) / away * Further;
                    gy += (gy - y) / away * Further;
                    if (PathReport const on = ProbePath(member, gx, gy, gz, refused.x, refused.y, refused.z); on.valid && !on.LeavesTheGround())
                    {
                        LOG_INFO(ActivityLog, "activity: {} steps back from the edge of its floor at ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, "
                            "{:.1f}): from there its way does not start on the floor below", member->GetName(), x, y, z, gx, gy, gz);
                        BotDriver::PauseAI(member, 800);
                        member->GetMotionMaster()->MovePoint(0, gx, gy, gz, FORCED_MOVEMENT_RUN, 0.0f, 0.0f, false);
                        continue;
                    }
                }
            }
        }
        // On a floor below the raid's, where it follows the others from right beneath them: round by the dungeon's own way.
        constexpr float Below = 8.0f, Near = 40.0f;
        constexpr uint32 IdleMs = 2000, AgainMs = 3000;
        if (member == lead || member->IsInCombat() || lead->IsInCombat() || z > lead->GetPositionZ() - Below || member->GetExactDist2d(lead) > Near)
        {
            run.below.erase(guid);
            continue;
        }
        auto& stray = run.below[guid];
        if (!stray.since)
            stray.since = now;
        if (getMSTimeDiff(stray.since, now) < IdleMs || (stray.sent && getMSTimeDiff(stray.sent, now) < AgainMs))
            continue;
        stray.sent = now;
        if (!stray.back)
            LOG_INFO(ActivityLog, "activity: {} stands on the floor below its raid at ({:.0f}, {:.0f}, {:.0f}), {:.0f} yd under it: it takes the way "
                "round", member->GetName(), x, y, z, lead->GetPositionZ() - z);
        stray.back = true;
        BotDriver::PauseAI(member, 2500);
        WalkDungeonWay(member, lead->GetPositionX(), lead->GetPositionY(), lead->GetPositionZ(), true);
    }
}

void OrderService::StepRaidNurse(Player* lead, BotRuntime& rt)
{
    // (Temple of Ahn'Qiraj, 2026-12-26: a tank ran off from the others with an Anubisath Defender's Plague on it, as it
    // should, 38 yd and more from the healers. The fight ended, they sat down to drink, it did likewise, and the Plague
    // killed it 22 s after the last heal, eight healers within 40 yd.)
    auto& run = rt.dungeon;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    // Hand of Sacrifice: who has it on takes it off before its paladin dies of it (a right click on the buff). It runs until
    // the paladin has taken its whole health for the other.
    if (lead->GetMap()->IsRaid() && run.id)
        for (ObjectGuid const& guid : run.groupGuids)
        {
            constexpr uint32 HandOfSacrifice = 6940;
            Player* member = ObjectAccessor::FindConnectedPlayer(guid);
            if (!member || !member->IsInWorld() || !member->IsAlive() || !sGuildBotHolder.IsAIPlayed(guid))
                continue;
            Aura const* hand = member->GetAura(HandOfSacrifice);
            if (!hand)
                continue;
            ObjectGuid const giver = hand->GetCasterGUID();
            Player const* paladin = ObjectAccessor::FindConnectedPlayer(giver);
            if (!paladin || paladin == member || !paladin->IsAlive() || paladin->GetHealthPct() >= 45.0f)
                continue;
            LOG_INFO(ActivityLog, "activity: {} takes the Hand of Sacrifice off: {} has {:.0f}% health left", member->GetName(),
                paladin->GetName(), paladin->GetHealthPct());
            member->RemoveAura(HandOfSacrifice, giver);
        }
    if (!lead->GetMap()->IsRaid() || !run.id || run.skeram.since || run.trio.since || run.heigan.since || run.sartura.since || run.ouro.since || run.cthunEye ||
        run.cthunBody || !run.twinSide.empty() || getMSTimeDiff(run.nurseLooked, now) < 800)
        return;
    run.nurseLooked = now;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> healers, patients;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->IsCharmed())
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Healer && sGuildBotHolder.IsAIPlayed(guid) &&
            !member->HasUnitState(UNIT_STATE_CONTROLLED) && !member->IsFalling() && member->GetPowerPct(POWER_MANA) > 6.0f)
            healers.push_back(member);
        if (member->GetHealthPct() < (Wounded(member) ? 75.0f : 40.0f))
            patients.push_back(member);
    }
    if (patients.empty() || healers.empty())
        return;
    std::sort(patients.begin(), patients.end(), [](Player* a, Player* b) { return a->GetHealthPct() < b->GetHealthPct(); });
    std::vector<Player*> busy;
    for (Player* patient : patients)
    {
        // (Somebody's heal is on its way.)
        if (std::any_of(healers.begin(), healers.end(), [patient](Player* healer)
            {
                Spell const* cast = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                return cast && cast->GetSpellInfo()->IsPositive() && cast->m_targets.GetUnitTargetGUID() == patient->GetGUID();
            }))
            continue;
        Player* nearest = nullptr;
        bool healed = false;
        std::sort(healers.begin(), healers.end(), [patient](Player* a, Player* b) { return a->GetExactDist2d(patient) < b->GetExactDist2d(patient); });
        for (Player* healer : healers)
        {
            if (healer->IsNonMeleeSpellCast(false, false, true) || std::find(busy.begin(), busy.end(), healer) != busy.end())
                continue;
            if (!nearest)
                nearest = healer;
            if (!healer->IsWithinCombatRange(patient, 39.0f) || !healer->IsWithinLOSInMap(patient) || healer->HasUnitState(UNIT_STATE_CASTING))
                continue;
            if (healer->IsMounted())
            {
                healer->Dismount();
                healer->RemoveAurasByType(SPELL_AURA_MOUNTED);
            }
            if (!healer->IsStandState())
                healer->SetStandState(UNIT_STAND_STATE_STAND);
            // On its way to a place a boss's own step gave it, a healer goes on walking and casts what it can cast so: stopped for a
            // heal it was sent on a quarter of a second later, and twelve healers brought not one heal to its end in five seconds
            // (Sapphiron, 2026-12-27).
            if (healer->isMoving() && run.raidHoldUntil && now < run.raidHoldUntil)
            {
                if (HealWith(healer, patient, { "holy shock", "swiftmend", "riptide", "rejuvenation", "renew" }))
                {
                    busy.push_back(healer);
                    healed = true;
                    break;
                }
                continue;
            }
            BotDriver::PauseAI(healer, 1900);
            if (healer->isMoving())
                healer->StopMoving();
            if (HealWith(healer, patient, { "holy shock", "swiftmend", "riptide", "flash of light", "flash heal", "lesser healing wave", "regrowth",
                "rejuvenation", "renew" }))
            {
                busy.push_back(healer);
                healed = true;
                break;
            }
        }
        // (While Sapphiron flies everybody has a place: a paladin walked out of the ice block's shadow to somebody behind the other
        // block, whom the ice hid from it, and died in the breath, 2026-12-27.)
        if (!healed && nearest && !run.sapphiron.since && !run.sapphironGround.since && !run.anub.since && (!nearest->IsInCombat() || patient->GetHealthPct() < 50.0f) &&
            (!nearest->IsWithinCombatRange(patient, 36.0f) || !nearest->IsWithinLOSInMap(patient)))
        {
            busy.push_back(nearest);
            run.nursing[nearest->GetGUID()] = now;
            BotDriver::PauseAI(nearest, 1200);
            if (!nearest->IsStandState())
                nearest->SetStandState(UNIT_STAND_STATE_STAND);
            if (!nearest->isMoving() || nearest->GetExactDist2d(patient) > 45.0f)
                WalkDungeonWay(nearest, patient->GetPositionX(), patient->GetPositionY(), patient->GetPositionZ(), nearest->IsInCombat());
        }
        if (uint32& logged = run.nursed[patient->GetGUID()]; (healed || nearest) && (!logged || getMSTimeDiff(logged, now) > 30000))
        {
            logged = now;
            LOG_INFO(ActivityLog, "activity: {} ({:.0f}% health{}) has no heal on its way in {}: {} {}", patient->GetName(), patient->GetHealthPct(),
                Wounded(patient) ? ", and it goes on losing it" : "", lead->GetMap()->GetMapName(), healed ? busy.back()->GetName() : nearest->GetName(),
                healed ? "heals it" : "goes to it");
        }
    }
}

// A warlock makes a Healthstone for everybody who has none, as in every raid: between the fights, one at a time (nobody
// carries two), a soul shard each, handed over within the reach of a trade. Forty members went through a whole temple
// without one, their warlocks with more than twenty shards each; a warrior with two Eye Tentacles' Mind Flay on it died at
// C'Thun with nothing to help itself (2026-12-26). Its fight uses the stone before a potion (OrderServiceRest.cpp).
void OrderService::StepRaidStones(Player* lead, BotRuntime& rt)
{
    static constexpr uint32 Stones[] = { 36894, 36893, 36892, 36891, 36890, 36889, 22105, 22104, 22103, 19013, 19012, 9421, 19011, 19010, 5510,
        19009, 19008, 5509, 19007, 19006, 5511, 19005, 19004, 5512 };
    constexpr uint32 CreateHealthstone = 6201, SoulShard = 6265, KeptShards = 5;
    constexpr float TradeYards = 10.0f;
    auto& run = rt.dungeon;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!lead->GetMap()->IsRaid() || !run.id || getMSTimeDiff(run.stonesLooked, now) < 700)
        return;
    run.stonesLooked = now;
    std::vector<Player*> warlocks, wanting;
    auto stoneOf = [](Player* member) -> Item*
    {
        for (uint32 entry : Stones)
            if (Item* item = member->GetItemByEntry(entry))
                return item;
        return nullptr;
    };
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->IsInCombat() || member->IsCharmed() || !sGuildBotHolder.IsAIPlayed(guid))
            continue;
        if (member->getClass() == CLASS_WARLOCK && !member->isMoving() && !member->IsNonMeleeSpellCast(false) && !member->IsMounted() &&
            !member->HasUnitState(UNIT_STATE_CONTROLLED))
            warlocks.push_back(member);
        if (!stoneOf(member))
            wanting.push_back(member);
    }
    if (warlocks.empty() || wanting.empty())
        return;
    bool const others = std::any_of(wanting.begin(), wanting.end(), [](Player* member) { return member->getClass() != CLASS_WARLOCK; });
    for (Player* warlock : warlocks)
    {
        if (Item* stone = stoneOf(warlock))
        {
            Player* to = nullptr;
            for (Player* member : wanting)
                if (member != warlock && member->getClass() != CLASS_WARLOCK && member->GetExactDist(warlock) <= TradeYards && warlock->IsWithinLOSInMap(member) &&
                    member->CanUseItem(stone->GetTemplate()) == EQUIP_ERR_OK && (!to || member->GetExactDist(warlock) < to->GetExactDist(warlock)))
                    to = member;
            if (!to)
                continue;
            uint32 const entry = stone->GetEntry();
            std::string const name = stone->GetTemplate()->Name1;
            ItemPosCountVec dest;
            if (to->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry, 1) != EQUIP_ERR_OK)
            {
                wanting.erase(std::find(wanting.begin(), wanting.end(), to));
                continue;
            }
            warlock->DestroyItemCount(entry, 1, true);
            to->StoreNewItem(dest, entry, true);
            wanting.erase(std::find(wanting.begin(), wanting.end(), to));
            if (!run.stonesGiven++)
                LOG_INFO(ActivityLog, "activity: the warlocks of the raid in {} make Healthstones for the others ({} gives {} the first {})",
                    lead->GetMap()->GetMapName(), warlock->GetName(), to->GetName(), name);
            continue;
        }
        // Another one, while somebody near it has none (its own last).
        if (warlock->GetItemCount(SoulShard) <= KeptShards || warlock->GetPowerPct(POWER_MANA) < 35.0f ||
            (others && std::none_of(wanting.begin(), wanting.end(), [warlock](Player* member)
                { return member->getClass() != CLASS_WARLOCK && member->GetExactDist(warlock) <= TradeYards + 5.0f; })))
            continue;
        uint32 spell = 0;
        for (uint32 id = sSpellMgr->GetLastSpellInChain(CreateHealthstone); id && !spell; id = sSpellMgr->GetPrevSpellInChain(id))
            if (warlock->HasSpell(id))
                spell = id;
        if (!spell || warlock->HasSpellCooldown(spell))
            continue;
        if (!warlock->IsStandState())
            warlock->SetStandState(UNIT_STAND_STATE_STAND);
        BotDriver::PauseAI(warlock, 3200);
        warlock->CastSpell(warlock, spell, false);
    }
}

// The Eye Tentacles of C'Thun come up eight at a time, and each holds a Mind Flay on a random member, 750 a second for ten
// seconds, up to 50 yd off. Two of them on the same one killed a warrior in seven seconds, one heal on it in that time
// (2026-12-26). They can be interrupted as any caster can: whoever has a tentacle within the reach of its interrupt stops
// it, first those of a member that several hold or that has little health left, and the healers look after that one first.
void OrderService::StepRaidFlays(Player* lead, BotRuntime& rt)
{
    constexpr uint32 EyeTentacle = 15726, GiantEye = 15334, MindFlay = 26143, WeakenedSoul = 6788;
    constexpr float TickDamage = 750.0f;
    auto& run = rt.dungeon;
    if (!run.id || lead->GetMapId() != 531 || (!run.cthunEye && !run.cthunBody))
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<Player*> members, healers;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        // (Below the chamber's floor: his stomach.)
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->GetPositionZ() < 0.0f || !sGuildBotHolder.IsAIPlayed(guid) ||
            member->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
            continue;
        members.push_back(member);
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Healer)
            healers.push_back(member);
    }
    if (members.empty())
        return;
    std::list<Creature*> tentacles;
    members.front()->GetCreatureListWithEntryInGrid(tentacles, EyeTentacle, 150.0f);
    struct Held
    {
        Player* who = nullptr;
        std::vector<Creature*> by;
    };
    std::vector<Held> held;
    for (Creature* tentacle : tentacles)
    {
        Spell const* channel = tentacle->IsAlive() ? tentacle->GetCurrentSpell(CURRENT_CHANNELED_SPELL) : nullptr;
        if (!channel || channel->GetSpellInfo()->Id != MindFlay)
            continue;
        Player* who = ObjectAccessor::GetPlayer(*tentacle, channel->m_targets.GetUnitTargetGUID());
        if (!who || !who->IsAlive())
            continue;
        auto itr = std::find_if(held.begin(), held.end(), [who](Held const& one) { return one.who == who; });
        if (itr == held.end())
            itr = held.insert(held.end(), Held{ who, {} });
        itr->by.push_back(tentacle);
    }
    if (held.empty())
        return;
    // The seconds each has left with nobody's help.
    auto const left = [](Held const& one) { return float(one.who->GetHealth()) / (TickDamage * float(one.by.size())); };
    std::sort(held.begin(), held.end(), [&](Held const& a, Held const& b) { return left(a) < left(b); });
    // (The mages' Counterspell is for the beams of a Giant Eye Tentacle.)
    bool const giantUp = members.front()->FindNearestCreature(GiantEye, 150.0f, true) != nullptr;
    std::vector<Player*> busy;
    for (Held& one : held)
        for (auto itr = one.by.begin(); itr != one.by.end();)
        {
            Creature* tentacle = *itr;
            bool const pressing = left(one) < 5.0f;
            bool stopped = false;
            for (uint8 kind = 0; kind < 4 && !stopped; ++kind)
                for (Player* member : members)
                {
                    uint8 const cls = member->getClass();
                    bool const fits = kind == 0 ? cls == CLASS_ROGUE || cls == CLASS_WARRIOR || cls == CLASS_DEATH_KNIGHT :
                        kind == 1 ? cls == CLASS_SHAMAN : kind == 2 ? pressing && (cls == CLASS_DEATH_KNIGHT || cls == CLASS_PALADIN) :
                        pressing && !giantUp && cls == CLASS_MAGE;
                    if (!fits || std::find(busy.begin(), busy.end(), member) != busy.end() ||
                        (kind == 0 ? !member->IsWithinMeleeRange(tentacle) : member->GetDistance(tentacle) > (kind == 1 ? 24.0f :
                            cls == CLASS_PALADIN ? 9.5f : 29.0f)) || !member->IsWithinLOSInMap(tentacle))
                        continue;
                    if (member->IsNonMeleeSpellCast(false, false, true))
                    {
                        // (A heal goes on, unless that one is about to die.)
                        if (!pressing)
                            continue;
                        member->InterruptNonMeleeSpells(false);
                    }
                    if (!member->HasInArc(float(M_PI) / 2.0f, tentacle) && !member->isMoving())
                        member->SetFacingToObject(tentacle);
                    char const* used = nullptr;
                    static std::vector<char const*> const Ways[] = { { "kick", "pummel", "shield bash", "mind freeze" }, { "wind shear" },
                        { "strangulate", "hammer of justice" }, { "counterspell" } };
                    for (char const* name : Ways[kind])
                    {
                        uint32 const spell = BotDriver::SpellIdByName(member, name);
                        if (spell && member->HasSpell(spell) && !member->HasSpellCooldown(spell) &&
                            member->CastSpell(tentacle, spell, false) == SPELL_CAST_OK)
                        {
                            used = name;
                            break;
                        }
                    }
                    if (!used)
                        continue;
                    busy.push_back(member);
                    ++run.flaysStopped;
                    stopped = true;
                    if (!run.flaysLogged || getMSTimeDiff(run.flaysLogged, now) > 30000)
                    {
                        run.flaysLogged = now;
                        LOG_INFO(ActivityLog, "activity: {} stops an Eye Tentacle's Mind Flay on {} in {} with {} ({} stopped by now)",
                            member->GetName(), one.who->GetName(), lead->GetMap()->GetMapName(), used, run.flaysStopped);
                    }
                    break;
                }
            itr = stopped ? one.by.erase(itr) : itr + 1;
        }
    // Who is still held and has not long to live is healed first.
    for (Held const& one : held)
    {
        if (one.by.empty() || left(one) > 5.0f)
            continue;
        Player* const patient = one.who;
        if (std::any_of(healers.begin(), healers.end(), [patient](Player* healer)
            {
                Spell const* cast = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                return cast && cast->GetSpellInfo()->IsPositive() && cast->m_targets.GetUnitTargetGUID() == patient->GetGUID();
            }) && left(one) > 2.5f)
            continue;
        std::sort(healers.begin(), healers.end(), [patient](Player* a, Player* b) { return a->GetExactDist2d(patient) < b->GetExactDist2d(patient); });
        bool helped = false;
        for (bool const drop : { false, true })
            for (Player* healer : healers)
            {
                if (helped || (drop && left(one) > 3.5f) || std::find(busy.begin(), busy.end(), healer) != busy.end() ||
                    !healer->IsWithinCombatRange(patient, 39.0f) || !healer->IsWithinLOSInMap(patient))
                    continue;
                if (Spell const* cast = healer->GetCurrentSpell(CURRENT_GENERIC_SPELL))
                {
                    // (Not somebody else's heal who needs it as much.)
                    Unit* const other = cast->m_targets.GetUnitTarget();
                    if (!drop || (other && (other == patient || other->GetHealthPct() < 50.0f)))
                        continue;
                    healer->InterruptNonMeleeSpells(false);
                }
                bool const shield = healer->getClass() == CLASS_PRIEST && !patient->HasAura(WeakenedSoul);
                if ((shield && HealWith(healer, patient, { "power word: shield" })) ||
                    HealWith(healer, patient, { "holy shock", "swiftmend", "riptide" }) ||
                    (!healer->isMoving() && HealWith(healer, patient, { "flash of light", "flash heal", "lesser healing wave", "regrowth" })) ||
                    HealWith(healer, patient, { "rejuvenation", "renew" }))
                {
                    BotDriver::PauseAI(healer, 1600);
                    busy.push_back(healer);
                    helped = true;
                }
            }
    }
}

// A member whose mind is taken is an enemy, and every area spell strikes it: five Blizzards, three Rains of Fire and two
// Volleys on the pack around the raid's tank killed it 3.2 seconds after a Vekniss Brainwasher's Cause Insanity, its health
// full (2026-12-27). So at once, not with the planner's next second: whoever channels one stops it, and nobody begins one
// until the mind is free.
void OrderService::StepRaidCharmed(Player* lead, BotRuntime& rt)
{
    auto& run = rt.dungeon;
    if (!run.id || !lead->GetMap()->IsRaid())
        return;
    std::vector<Player*> charmed, others;
    for (ObjectGuid const& guid : run.groupGuids)
        if (Player* member = ObjectAccessor::FindConnectedPlayer(guid); member && member->IsInWorld() && member->FindMap() == lead->FindMap() &&
            member->IsAlive() && !member->IsBeingTeleported())
        {
            if (member->IsCharmed())
            {
                charmed.push_back(member);
                // Its player has no say in what it does: the core plays it for whoever took its mind. (Its own AI fought on for him
                // with its whole rotation.)
                if (sGuildBotHolder.IsAIPlayed(guid))
                    BotDriver::PauseAI(member, 800);
            }
            else if (sGuildBotHolder.IsAIPlayed(guid))
            {
                others.push_back(member);
                // Who was charmed has lost its stance, and Taunt needs the defensive one: two tanks stood without for 22 s, their taunts
                // failed, and two images of The Prophet Skeram killed a mage with one shock each (2026-12-28).
                constexpr uint32 DefensiveStance = 71;
                if (member->getClass() == CLASS_WARRIOR && member->GetShapeshiftForm() == FORM_NONE && member->HasSpell(DefensiveStance) &&
                    !member->HasUnitState(UNIT_STATE_CONTROLLED) && !member->HasSpellCooldown(DefensiveStance) &&
                    sRoleService.GetRole(guid) == DungeonRole::Tank)
                    member->CastSpell(member, DefensiveStance, false);
            }
        }
    if (charmed.empty())
        return;
    constexpr float AreaYards = 50.0f; // a caster's reach and the breadth of what it casts
    for (Player* member : others)
    {
        if (std::none_of(charmed.begin(), charmed.end(), [member](Player* p) { return p->IsWithinDistInMap(member, AreaYards); }))
            continue;
        BotDriver::DungeonCombatHold hold;
        if (!BotDriver::GetDungeonCombatHold(member, hold))
            hold.expiresAt = getMSTime() + 1500;
        if (!hold.holdPackAoe)
        {
            hold.holdPackAoe = true;
            BotDriver::SetDungeonCombatHold(member, hold);
        }
        BotDriver::StopUnsafeDamage(member, hold);
    }
}

// A foe that hurts whoever strikes it (an Anubisath Sentinel's Thorns: 500 for every blow). A rogue strikes twice a second and
// went on until it was dead, 2026-12-27. A damage dealer stops at six tenths of its health and goes on at nine; meanwhile it
// strikes another foe of the fight, when one without thorns stands near.
void OrderService::StepRaidThorns(Player* lead, BotRuntime& rt)
{
    constexpr int32 Hurts = 250;
    constexpr int32 StopPct = 60, GoOnPct = 90;
    constexpr float OtherYards = 14.0f;
    auto& run = rt.dungeon;
    if (!run.id || !lead->GetMap()->IsRaid() || (!lead->IsInCombat() && run.thorns.empty()))
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || !member->IsAlive() || !member->IsInCombat() ||
            !sGuildBotHolder.IsAIPlayed(guid) || !BotDriver::FightsInMelee(member))
        {
            run.thorns.erase(guid);
            continue;
        }
        Unit* foe = member->GetVictim() ? member->GetVictim() : BotDriver::IntendedTarget(member);
        bool const stopped = run.thorns.count(guid) != 0;
        if (stopped && member->HealthAbovePct(GoOnPct))
        {
            run.thorns.erase(guid);
            continue;
        }
        if (!foe || foe->GetTotalAuraModifier(SPELL_AURA_DAMAGE_SHIELD) < Hurts || (!stopped && !member->HealthBelowPct(StopPct)))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Tank)
            continue;
        if (!stopped)
        {
            run.thorns.insert(guid);
            sRunTrace.RaidEvent("thorns_stop", member, foe, 0, uint32(member->GetHealthPct()), 0);
        }
        Unit* other = nullptr;
        for (ObjectGuid const& fellow : run.groupGuids)
            if (Player* p = ObjectAccessor::FindConnectedPlayer(fellow); p && p != member && p->IsInWorld() && p->FindMap() == lead->FindMap())
                for (Unit* c : p->getAttackers())
                    if (c->IsAlive() && c->IsCreature() && c->GetVictim() == p && c->GetExactDist2d(member) < OtherYards &&
                        c->GetTotalAuraModifier(SPELL_AURA_DAMAGE_SHIELD) < Hurts &&
                        (!other || member->GetExactDist2d(c) < member->GetExactDist2d(other)))
                        other = c;
        if (other)
        {
            BotDriver::Attack(member, other, false);
            continue;
        }
        member->AttackStop();
        BotDriver::DropTarget(member);
        BotDriver::PauseAI(member, 450);
    }
}

void OrderService::StepRaidHots(Player* lead, BotRuntime& rt)
{
    // What hurts everybody at once (Sapphiron's frost aura, 300 every two seconds on each of 40) is a druid's work: a
    // Rejuvenation on one after the other. Its rotation looks at the one member that needs a heal most; when that one has
    // a Rejuvenation the druid waited. Both had 60 to 90 % of their mana left when all others had none and four died,
    // 2026-12-27.
    constexpr float HurtPct = 88.0f, Yards = 39.0f, ManaPct = 12.0f;
    constexpr std::size_t Many = 5;
    constexpr uint32 RejuvenationFlag = 0x10;
    auto& run = rt.dungeon;
    // (Loatheb lets a heal through only in his windows.)
    if (!lead->GetMap()->IsRaid() || !run.id || !lead->IsInCombat() || run.loatheb.since)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    // (Nor while the raid comes down to Gluth and his tank has not got him yet.)
    if (run.pipe.stage == 2 || (run.gluth.quietUntil && int32(run.gluth.quietUntil - now) > 0))
        return;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(lead->GetGUID());
    if (!guild)
        return;
    std::vector<Player*> druids, hurt;
    for (ObjectGuid const& guid : run.groupGuids)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!member || !member->IsInWorld() || member->FindMap() != lead->FindMap() || member->IsBeingTeleported() || !member->IsAlive() ||
            member->IsCharmed())
            continue;
        // A hunter whose kind of ammunition ran out in the fight takes the next kind it carries.
        if (member->getClass() == CLASS_HUNTER && sGuildBotHolder.IsAIPlayed(guid) && !member->GetUInt32Value(PLAYER_AMMO_ID))
        {
            if (Ammo::Count(member))
                Ammo::UseBest(member);
            else if (!run.outOfAmmo.count(guid))
            {
                run.outOfAmmo.insert(guid);
                LOG_INFO(ActivityLog, "activity: {} has no ammunition left in {}: no Auto Shot for the rest of the run", member->GetName(),
                    lead->GetMap()->GetMapName());
            }
        }
        if (member->GetHealthPct() < HurtPct)
            hurt.push_back(member);
        if (member->getClass() != CLASS_DRUID || !sGuildBotHolder.IsAIPlayed(guid) || member->GetPowerPct(POWER_MANA) < ManaPct ||
            member->HasUnitState(UNIT_STATE_CONTROLLED) || member->IsNonMeleeSpellCast(false, false, true))
            continue;
        GuildBot const* bot = guild->FindMember(guid);
        if ((bot ? sRoleService.EffectiveRole(*bot) : sRoleService.GetRole(guid)) == DungeonRole::Healer)
            druids.push_back(member);
    }
    if (hurt.size() < Many || druids.empty())
        return;
    std::sort(hurt.begin(), hurt.end(), [](Player* a, Player* b) { return a->GetHealthPct() < b->GetHealthPct(); });
    for (Player* druid : druids)
    {
        uint32 const spell = BotDriver::SpellIdByName(druid, "rejuvenation");
        SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
        if (!info || druid->GetGlobalCooldownMgr().HasGlobalCooldown(info))
            continue;
        // (The moment after a global cooldown is the rotation's: a Swiftmend, a Wild Growth.)
        uint32& at = run.hotAt[druid->GetGUID()];
        if (at && getMSTimeDiff(at, now) < 1700)
            continue;
        for (Player* member : hurt)
        {
            if (member->GetAuraEffect(SPELL_AURA_PERIODIC_HEAL, SPELLFAMILY_DRUID, RejuvenationFlag, 0, 0) ||
                !druid->IsWithinCombatRange(member, Yards) || !druid->IsWithinLOSInMap(member))
                continue;
            if (druid->CastSpell(member, spell, false) == SPELL_CAST_OK)
                at = now;
            break;
        }
    }
}
