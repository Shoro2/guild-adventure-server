/*
 * BotTelemetry implementation. See BotTelemetry.h.
 */

#include "BotTelemetry.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "JsonUtil.h"
#include "PathProbe.h"
#include "Bag.h"
#include "CellImpl.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "Map.h"
#include "MoveSpline.h"
#include "Player.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <list>
#include <vector>

using namespace GuildAdventure;

namespace
{
    constexpr std::size_t MaxPosSamples = 90;
    constexpr std::size_t MaxDecisionEvents = 80;
    constexpr std::size_t MaxCombatEvents = 80;
    constexpr std::size_t MaxRecentIncidents = 100;

    int64 NowEpochSecs()
    {
        return static_cast<int64>(std::time(nullptr));
    }

    std::string AreaName(uint32 id)
    {
        if (AreaTableEntry const* ae = id ? sAreaTableStore.LookupEntry(id) : nullptr)
            if (char const* nm = GuildAdventure::DbcText(ae->area_name); nm[0])
                return nm;
        return "";
    }

    uint8 PowerPct(Player const* player)
    {
        if (!player)
            return 0;
        Powers const pt = player->getPowerType();
        uint32 const mx = player->GetMaxPower(pt);
        if (!mx)
            return 0;
        return uint8(std::clamp<uint32>((player->GetPower(pt) * 100) / mx, 0, 100));
    }

    bool HasUsableHealingPotionInBags(Player* player)
    {
        if (!player)
            return false;
        auto checkItem = [&](Item* it) -> bool
        {
            if (!it)
                return false;
            ItemTemplate const* proto = it->GetTemplate();
            if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || proto->SubClass != ITEM_SUBCLASS_POTION)
                return false;
            if (proto->RequiredLevel > player->GetLevel())
                return false;
            if (player->CanUseItem(it) != EQUIP_ERR_OK)
                return false;
            for (auto const& sp : proto->Spells)
            {
                if (!sp.SpellId)
                    continue;
                SpellInfo const* si = sSpellMgr->GetSpellInfo(sp.SpellId);
                if (!si || player->HasSpellCooldown(sp.SpellId))
                    continue;
                for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                    if (si->Effects[e].Effect == SPELL_EFFECT_HEAL)
                        return true;
            }
            return false;
        };
        for (uint8 s = INVENTORY_SLOT_ITEM_START; s < INVENTORY_SLOT_ITEM_END; ++s)
            if (checkItem(player->GetItemByPos(INVENTORY_SLOT_BAG_0, s)))
                return true;
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            if (Bag* bag = player->GetBagByPos(b))
                for (uint8 s = 0; s < bag->GetBagSize(); ++s)
                    if (checkItem(bag->GetItemByPos(s)))
                        return true;
        return false;
    }

    uint32 CountBagsAndConsumables(Player* player, uint32& outTotal, uint32& outPotions, uint32& outFood, uint32& outDrink)
    {
        outTotal = 16;
        outPotions = 0;
        outFood = 0;
        outDrink = 0;
        uint32 freeSlots = 0;
        if (!player)
            return 0;
        auto classify = [&](Item* it)
        {
            if (!it)
            {
                ++freeSlots;
                return;
            }
            ItemTemplate const* p = it->GetTemplate();
            if (!p || p->Class != ITEM_CLASS_CONSUMABLE)
                return;
            if (p->SubClass == ITEM_SUBCLASS_POTION)
            {
                for (auto const& sp : p->Spells)
                    if (SpellInfo const* si = sp.SpellId ? sSpellMgr->GetSpellInfo(sp.SpellId) : nullptr)
                        for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                            if (si->Effects[e].Effect == SPELL_EFFECT_HEAL)
                            {
                                outPotions += it->GetCount();
                                return;
                            }
            }
            else if (p->SubClass == ITEM_SUBCLASS_FOOD)
            {
                for (auto const& sp : p->Spells)
                    if (SpellInfo const* si = sp.SpellId ? sSpellMgr->GetSpellInfo(sp.SpellId) : nullptr)
                    {
                        bool isFood = sp.SpellCategory == 11;
                        bool isDrink = sp.SpellCategory == 59;
                        if (!isFood && !isDrink)
                            for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                            {
                                if (si->Effects[e].ApplyAuraName == SPELL_AURA_OBS_MOD_HEALTH)
                                    isFood = true;
                                else if (si->Effects[e].ApplyAuraName == SPELL_AURA_OBS_MOD_POWER &&
                                         si->Effects[e].MiscValue == POWER_MANA)
                                    isDrink = true;
                            }
                        if (isFood)
                            outFood += it->GetCount();
                        if (isDrink)
                            outDrink += it->GetCount();
                    }
            }
        };
        for (uint8 s = INVENTORY_SLOT_ITEM_START; s < INVENTORY_SLOT_ITEM_END; ++s)
            classify(player->GetItemByPos(INVENTORY_SLOT_BAG_0, s));
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            if (Bag* bag = player->GetBagByPos(b))
            {
                uint32 const sz = bag->GetBagSize();
                outTotal += sz;
                for (uint8 s = 0; s < sz; ++s)
                    classify(bag->GetItemByPos(s));
            }
        return freeSlots;
    }

    uint32 MinDurabilityPct(Player* player)
    {
        if (!player)
            return 100;
        uint32 minPct = 100;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it)
                continue;
            uint32 const maxD = it->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            if (!maxD)
                continue;
            uint32 const curD = it->GetUInt32Value(ITEM_FIELD_DURABILITY);
            minPct = std::min(minPct, (curD * 100) / maxD);
        }
        return minPct;
    }

    uint32 ComputeGearScore(Player* player)
    {
        if (!player)
            return 0;
        uint32 sum = 0;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            if (slot == EQUIPMENT_SLOT_TABARD || slot == EQUIPMENT_SLOT_BODY)
                continue;
            if (Item* it = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (ItemTemplate const* proto = it->GetTemplate())
                    sum += proto->ItemLevel * std::max<uint32>(1, proto->Quality + 1);
        }
        return sum;
    }

    std::string InferMoveWriter(Player* player, BotRuntime const* rt)
    {
        if (!player)
            return "none";
        if (!player->movespline || player->movespline->Finalized())
            return "idle";
        if (rt)
        {
            if (rt->escape.active)
                return rt->escape.detour ? "escape_detour" : (rt->escape.aside ? "escape_aside" : "escape_flee");
            if (rt->rest.active && rt->rest.walkUntil)
                return "rest_walk";
            if (rt->task.liftAt)
                return "lift";
            if (!rt->task.swim.empty())
                return "swim";
            if (rt->task.wadeUntil)
                return "wade_out";
            if (rt->task.navSplineUntil)
                return "nav_surface";
            if (rt->task.ownSteps)
                return "own_step";
            if (rt->pull.active)
                return "careful_pull";
        }
        if (player->IsInCombat())
            return "playerbot_combat";
        if (BotDriver::GetRpgState(player) == RpgState::GoCamp)
            return "newrpg_camp";
        return "playerbot_nc";
    }

    static constexpr uint32 ProfessionSkills[] = {
        SKILL_ALCHEMY, SKILL_BLACKSMITHING, SKILL_ENCHANTING, SKILL_ENGINEERING,
        SKILL_HERBALISM, SKILL_INSCRIPTION, SKILL_JEWELCRAFTING, SKILL_LEATHERWORKING,
        SKILL_MINING, SKILL_SKINNING, SKILL_TAILORING, SKILL_COOKING, SKILL_FIRST_AID, SKILL_FISHING
    };
}

BotTelemetry& BotTelemetry::Instance()
{
    static BotTelemetry instance;
    return instance;
}

BotTelemetry::Buffer& BotTelemetry::Touch(ObjectGuid guid)
{
    return _buffers[guid];
}

void BotTelemetry::Forget(ObjectGuid guid)
{
    _buffers.erase(guid);
}

void BotTelemetry::RecordEvent(ObjectGuid guid, uint32 nowMs, std::string const& kind, std::string const& detail)
{
    Buffer& buf = Touch(guid);
    buf.events.push_back(DecisionEvent{ nowMs, kind, detail });
    while (buf.events.size() > MaxDecisionEvents)
        buf.events.pop_front();
}

void BotTelemetry::RecordCombat(ObjectGuid guid, uint32 nowMs, std::string const& kind, uint32 spellOrEntry,
    std::string const& actor, int32 amount, uint8 hpPct, std::string const& note)
{
    Buffer& buf = Touch(guid);
    buf.combat.push_back(CombatEvent{ nowMs, kind, spellOrEntry, actor, amount, hpPct, note });
    while (buf.combat.size() > MaxCombatEvents)
        buf.combat.pop_front();
}

void BotTelemetry::SampleTick(Player* player, BotRuntime const& rt, uint32 nowMs)
{
    if (!player || !player->IsInWorld())
        return;

    Buffer& buf = Touch(player->GetGUID());
    if (buf.levelEnteredEpoch == 0)
    {
        buf.levelEnteredEpoch = NowEpochSecs();
        buf.deathsAtLastLevel = rt.total.deaths;
    }

    uint8 const hpPct = uint8(std::clamp(player->GetHealthPct(), 0.0f, 100.0f));

    // 1. Task & why transition tracking (event-driven, no spam)
    if (rt.task.kind != buf.lastTaskKind || rt.task.questId != buf.lastTaskQuest || rt.task.targetName != buf.lastTaskTarget)
    {
        buf.lastTaskKind = rt.task.kind;
        buf.lastTaskQuest = rt.task.questId;
        buf.lastTaskTarget = rt.task.targetName;
        std::string detail = ToString(rt.task.kind);
        if (rt.task.questId)
            detail += " q=" + std::to_string(rt.task.questId);
        if (!rt.task.targetName.empty())
            detail += " target=" + rt.task.targetName;
        RecordEvent(player->GetGUID(), nowMs, "task", detail);
    }
    if (rt.why != buf.lastWhy && !rt.why.empty())
    {
        // Only record meaningful status changes, not distance ticks like "(120 yd)" -> "(110 yd)"
        auto stripParen = [](std::string const& s) -> std::string_view
        {
            std::size_t const pos = s.find(" (");
            return pos == std::string::npos ? std::string_view(s) : std::string_view(s).substr(0, pos);
        };
        if (stripParen(rt.why) != stripParen(buf.lastWhy))
            RecordEvent(player->GetGUID(), nowMs, "why", rt.why);
        buf.lastWhy = rt.why;
    }

    // 2. CC / movement impairment transitions
    uint32 impairedMask = 0;
    if (player->HasUnitState(UNIT_STATE_ROOT) || player->HasAuraType(SPELL_AURA_MOD_ROOT))
        impairedMask |= 1u;
    if (player->HasUnitState(UNIT_STATE_STUNNED) || player->HasAuraType(SPELL_AURA_MOD_STUN))
        impairedMask |= 2u;
    if (player->HasUnitState(UNIT_STATE_FLEEING) || player->HasAuraType(SPELL_AURA_MOD_FEAR))
        impairedMask |= 4u;
    if (player->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED))
        impairedMask |= 8u;
    if (impairedMask != buf.lastImpairedMask)
    {
        uint32 const added = impairedMask & ~buf.lastImpairedMask;
        buf.lastImpairedMask = impairedMask;
        if (added != 0)
        {
            std::string cc;
            if (added & 1u) cc += "root ";
            if (added & 2u) cc += "stun ";
            if (added & 4u) cc += "fear ";
            if (added & 8u) cc += "slow/daze ";
            if (!cc.empty() && cc.back() == ' ')
                cc.pop_back();
            RecordCombat(player->GetGUID(), nowMs, "cc", added, player->GetName(), 0, hpPct, cc);
        }
    }

    // 3. Newly aggroed attackers
    if (player->IsInCombat())
    {
        std::unordered_set<uint64> curAttackers;
        std::size_t const atkTotal = player->getAttackers().size();
        for (Unit* atk : player->getAttackers())
        {
            if (!atk || !atk->IsAlive() || !atk->IsInWorld())
                continue;
            uint64 const ag = atk->GetGUID().GetRawValue();
            curAttackers.insert(ag);
            if (!buf.seenAttackers.count(ag))
            {
                uint32 const entry = atk->ToCreature() ? atk->ToCreature()->GetEntry() : 0;
                uint32 const rank = (atk->ToCreature() && atk->ToCreature()->GetCreatureTemplate())
                    ? atk->ToCreature()->GetCreatureTemplate()->rank : 0;
                std::string note = Acore::StringFormat("lv={} dist={} adds={}{}",
                    uint32(atk->GetLevel()), int32(player->GetDistance(atk)), atkTotal,
                    rank > CREATURE_ELITE_NORMAL ? " elite" : "");
                RecordCombat(player->GetGUID(), nowMs, "aggro", entry, atk->GetName(),
                    int32(atk->GetHealth()), hpPct, note);
            }
        }
        buf.seenAttackers = std::move(curAttackers);
    }
    else if (!buf.seenAttackers.empty())
        buf.seenAttackers.clear();

    // 4. 1-second position + move-writer breadcrumb
    if (buf.lastSampleMs == 0 || getMSTimeDiff(buf.lastSampleMs, nowMs) >= 1000)
    {
        buf.lastSampleMs = nowMs;
        PosSample s;
        s.ms = nowMs;
        s.map = player->GetMapId();
        s.x = player->GetPositionX();
        s.y = player->GetPositionY();
        s.z = player->GetPositionZ();
        s.yaw = player->GetOrientation();
        s.hpPct = hpPct;
        s.powerPct = PowerPct(player);
        s.flags = (player->IsInCombat() ? 1u : 0u) |
                  ((player->movespline && !player->movespline->Finalized()) ? 2u : 0u) |
                  (rt.rest.active ? 4u : 0u) |
                  ((impairedMask & 7u) ? 8u : 0u) |
                  ((player->IsInWater() || player->IsUnderWater()) ? 16u : 0u);
        s.writer = InferMoveWriter(player, &rt);
        buf.positions.push_back(std::move(s));
        while (buf.positions.size() > MaxPosSamples)
            buf.positions.pop_front();
    }
}

std::string BotTelemetry::ClassifyDeathAutoTag(Player* player, BotRuntime const& rt, Creature* killer) const
{
    if (!player)
        return "unknown";

    int32 const botLvl = int32(player->GetLevel());
    int32 attackers = 0;
    for (Unit* u : player->getAttackers())
        if (u && u->IsAlive())
            ++attackers;
    if (rt.fight.active && int32(rt.fight.foes) > attackers)
        attackers = int32(rt.fight.foes);
    if (killer && attackers == 0)
        attackers = 1;

    uint32 const foeAgo = rt.lastFoeEntry ? getMSTimeDiff(rt.lastFoeAt, getMSTime()) : 0;
    bool const foeFresh = rt.lastFoeEntry != 0 && foeAgo <= 20 * IN_MILLISECONDS;
    if (!killer && !foeFresh && attackers == 0)
        return "died_environmental";

    if (rt.rest.active)
        return "died_while_resting";

    int32 const killerLvl = killer ? int32(killer->GetLevel()) : (foeFresh ? int32(rt.lastFoeLevel) : botLvl);
    bool const killerRed = killerLvl >= botLvl + 4;
    bool const killerElite = killer && killer->GetCreatureTemplate() &&
        killer->GetCreatureTemplate()->rank > CREATURE_ELITE_NORMAL;
    bool const inGroup = player->GetGroup() && player->GetGroup()->GetMembersCount() >= 2;

    if (rt.escape.active)
    {
        if (attackers >= 2 || killerRed || (killerElite && !inGroup))
            return "died_while_retreating_adds";
        return "died_fleeing_1v1";
    }

    bool const travelling = rt.task.kind == TaskKind::Travel || rt.task.kind == TaskKind::Voyage ||
        rt.task.kind == TaskKind::Vendor || rt.task.kind == TaskKind::TurnIn || rt.task.kind == TaskKind::Pickup;
    if (travelling && killerRed)
        return "died_to_red_mob_travelling";

    int32 nearbyHostiles = attackers;
    if (player->IsInWorld())
    {
        std::list<Creature*> nearMobs;
        Acore::AllWorldObjectsInRange check(player, 20.0f);
        Acore::CreatureListSearcher<Acore::AllWorldObjectsInRange> searcher(player, nearMobs, check);
        Cell::VisitObjects(player, searcher, 20.0f);
        int32 cnt = 0;
        for (Creature* c : nearMobs)
            if (c && c->IsAlive() && c->IsInWorld() && player->IsHostileTo(c) &&
                c->GetCreatureType() != CREATURE_TYPE_CRITTER &&
                c->GetCreatureType() != CREATURE_TYPE_NON_COMBAT_PET)
                ++cnt;
        nearbyHostiles = std::max(nearbyHostiles, cnt);
    }

    if (sBotSettings.Get(player, Setting::FightPotionBelowHealth) > 0 &&
        player->GetLastPotionId() == 0 && HasUsableHealingPotionInBags(player))
        return "died_with_potion_ready";

    if (killerElite && !inGroup)
        return "died_to_elite_solo";

    if (killerRed)
        return "died_to_red_mob";

    if (attackers >= 3 || nearbyHostiles >= 3)
        return "overpulled_pack_3plus";

    if (attackers == 2)
        return "overpulled_2_mobs";

    return "fair_1v1";
}

std::string BotTelemetry::BuildBlackboxJson(Player* player, BotRuntime const* rt,
    char const* triggerKind, char const* autoTag, Creature* killer) const
{
    if (!player)
        return "{}";

    uint32 const nowMs = getMSTime();
    JsonWriter w(8192);
    w.BeginObject();

    // 1. Metadata
    AdventureGuild const* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID());
    GuildBot const* bot = guild ? guild->FindPlanned(player->GetGUID()) : nullptr;
    w.Key("meta");
    w.BeginObject();
    w.FieldInt("ts", NowEpochSecs());
    w.FieldUInt("nowMs", nowMs);
    w.FieldString("trigger", triggerKind ? triggerKind : "manual");
    w.FieldString("autoTag", autoTag ? autoTag : "");
    w.FieldUInt("guid", player->GetGUID().GetCounter());
    w.FieldUInt("guildOwner", guild ? guild->ownerAccount : 0u);
    w.FieldString("name", player->GetName());
    w.FieldUInt("level", player->GetLevel());
    w.FieldUInt("class", player->getClass());
    w.FieldUInt("race", player->getRace());
    w.FieldUInt("map", player->GetMapId());
    w.FieldUInt("zoneId", player->GetZoneId());
    w.FieldString("zoneName", AreaName(player->GetZoneId()));
    w.FieldUInt("areaId", player->GetAreaId());
    w.FieldString("areaName", AreaName(player->GetAreaId()));
    w.FieldDouble("x", player->GetPositionX());
    w.FieldDouble("y", player->GetPositionY());
    w.FieldDouble("z", player->GetPositionZ());
    w.FieldDouble("yaw", player->GetOrientation());
    w.FieldUInt("hp", player->GetHealth());
    w.FieldUInt("hpMax", player->GetMaxHealth());
    w.FieldDouble("hpPct", player->GetHealthPct());
    Powers const pt = player->getPowerType();
    w.FieldUInt("powerType", uint32(pt));
    w.FieldUInt("power", player->GetPower(pt));
    w.FieldUInt("powerMax", player->GetMaxPower(pt));
    w.FieldBool("alive", player->IsAlive());
    w.FieldBool("ghost", player->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST));
    w.FieldBool("inCombat", player->IsInCombat());
    w.FieldBool("resting", rt && rt->rest.active);
    w.FieldBool("mounted", player->IsMounted());
    w.FieldBool("falling", player->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR));
    if (std::string const mountBlock = BotDriver::LastMountBlockReason(player->GetGUID()); !mountBlock.empty())
        w.FieldString("lastMountBlockReason", mountBlock);
    w.FieldBool("inWater", player->IsInWater());
    w.FieldBool("swimming", IsSwimming(player));
    bool const indoors = player->GetMap() &&
        (player->GetMap()->GetHeight(player->GetPhaseMask(), player->GetPositionX(), player->GetPositionY(), MAX_HEIGHT, true, MAX_HEIGHT) >
         player->GetPositionZ() + 6.0f);
    w.FieldBool("indoors", indoors);
    w.FieldUInt("durabilityMin", MinDurabilityPct(player));
    w.FieldUInt("gearScore", ComputeGearScore(player));
    w.FieldInt("moneyCopper", int64(player->GetMoney()));
    w.FieldUInt("deaths", bot ? bot->deaths : (rt ? rt->total.deaths : 0u));
    w.FieldUInt("kills", bot ? bot->kills : 0u);
    w.FieldUInt("playedTotalSecs", player->GetTotalPlayedTime());
    w.EndObject();

    // 2. Killer (if death)
    if (killer)
    {
        w.Key("killer");
        w.BeginObject();
        w.FieldUInt("entry", killer->GetEntry());
        w.FieldString("name", killer->GetName());
        w.FieldUInt("level", killer->GetLevel());
        w.FieldUInt("rank", killer->GetCreatureTemplate() ? killer->GetCreatureTemplate()->rank : 0);
        w.FieldDouble("hpPct", killer->GetHealthPct());
        w.FieldDouble("dist", player->GetDistance(killer));
        w.EndObject();
    }

    // 3. Decision & navigation state
    w.Key("decision");
    w.BeginObject();
    w.FieldString("order", bot ? ToToken(bot->order.type) : "NONE");
    w.FieldString("rpgState", ToString(BotDriver::GetRpgState(player)));
    w.FieldString("moveWriter", InferMoveWriter(player, rt));
    if (rt)
    {
        w.FieldString("task", ToString(rt->task.kind));
        w.FieldUInt("questId", rt->task.questId);
        w.FieldString("targetName", rt->task.targetName);
        w.FieldString("why", rt->why);
        w.FieldUInt("targetZone", rt->targetZone);
        w.FieldBool("ownSteps", rt->task.ownSteps);
        w.FieldUInt("ownRounds", rt->task.ownRounds);
        w.FieldBool("escapeActive", rt->escape.active);
        w.FieldBool("escapeAside", rt->escape.aside);
        w.FieldBool("escapeDetour", rt->escape.detour);
        w.FieldBool("routeFound", rt->task.route.found);
        w.FieldUInt("routeIdx", rt->task.routeIndex);
        w.FieldUInt("routeTotal", uint32(rt->task.route.points.size()));
        w.FieldString("routeVia", rt->task.route.via);
        w.FieldUInt("oscBreaksTotal", rt->total.oscBreaks);
        w.FieldUInt("oscBreaksInTask", rt->osc.breaksInTask);
        w.FieldInt("detourSide", (rt->osc.detourSideUntil && nowMs < rt->osc.detourSideUntil) ? int64(rt->osc.detourSide) : 0);
        w.FieldUInt("turnBacksTotal", rt->total.turnBacks);
        w.FieldDouble("walkedYardsTotal", rt->total.walkedYards);
        w.FieldUInt("stoodMsTotal", rt->total.stoodMs);

        w.Key("nextWaypoints");
        w.BeginArray();
        if (rt->task.route.found && rt->task.routeIndex < rt->task.route.points.size())
        {
            std::size_t const lim = std::min<std::size_t>(rt->task.route.points.size(), rt->task.routeIndex + 8);
            for (std::size_t i = rt->task.routeIndex; i < lim; ++i)
            {
                RoutePoint const& wp = rt->task.route.points[i];
                w.BeginObject();
                w.FieldUInt("i", uint32(i));
                w.FieldDouble("x", wp.x);
                w.FieldDouble("y", wp.y);
                w.FieldDouble("z", wp.z);
                w.EndObject();
            }
        }
        w.EndArray();
    }
    w.EndObject();

    // 4. Survival, consumables & active auras
    uint32 totalSlots = 0, healPots = 0, foodCnt = 0, drinkCnt = 0;
    uint32 const freeSlots = CountBagsAndConsumables(player, totalSlots, healPots, foodCnt, drinkCnt);
    w.Key("survival");
    w.BeginObject();
    w.FieldBool("potionLockedInCombat", player->GetLastPotionId() != 0);
    w.FieldBool("hasReadyHealPotion", HasUsableHealingPotionInBags(player));
    w.FieldUInt("healPotionsInBags", healPots);
    w.FieldUInt("foodInBags", foodCnt);
    w.FieldUInt("drinkInBags", drinkCnt);
    w.FieldUInt("bagFreeSlots", freeSlots);
    w.FieldUInt("bagTotalSlots", totalSlots);
    w.FieldUInt("hearthstoneCdMs", player->GetSpellCooldownDelay(8690));
    w.Key("auras");
    w.BeginArray();
    // Emit active (non-passive) buffs/debuffs/stances first so gear enchants & passive talents never push real buffs
    // (such as Greater Blessing of Might or raid debuffs) past the snapshot cap.
    constexpr int MaxBlackBoxAuras = 48;
    int auraCount = 0;
    auto writeAura = [&](uint32 spId, AuraApplication const* aurApp, Aura const* aura)
    {
        SpellInfo const* si = aura->GetSpellInfo();
        w.BeginObject();
        w.FieldUInt("id", spId);
        w.FieldString("name", si ? GuildAdventure::DbcText(si->SpellName) : "");
        w.FieldInt("durMs", aura->GetDuration());
        w.FieldBool("debuff", !aurApp->IsPositive());
        w.EndObject();
        ++auraCount;
    };
    for (int pass = 0; pass < 2 && auraCount < MaxBlackBoxAuras; ++pass)
    {
        for (auto const& [spId, aurApp] : player->GetAppliedAuras())
        {
            if (auraCount >= MaxBlackBoxAuras)
                break;
            if (!aurApp)
                continue;
            Aura const* aura = aurApp->GetBase();
            if (!aura || aura->IsExpired())
                continue;
            bool const isPassive = aura->IsPassive();
            if ((pass == 0 && isPassive) || (pass == 1 && !isPassive))
                continue;
            writeAura(spId, aurApp, aura);
        }
    }
    w.EndArray();
    w.EndObject();

    // 5. Professions
    w.Key("professions");
    w.BeginArray();
    for (uint32 sid : ProfessionSkills)
    {
        if (!player->HasSkill(sid))
            continue;
        SkillLineEntry const* sl = sSkillLineStore.LookupEntry(sid);
        w.BeginObject();
        w.FieldUInt("id", sid);
        char const* slName = sl ? GuildAdventure::DbcText(sl->name) : "";
        w.FieldString("name", slName[0] ? std::string(slName) : std::to_string(sid));
        w.FieldUInt("value", player->GetPureSkillValue(sid));
        w.FieldUInt("max", player->GetPureMaxSkillValue(sid));
        w.EndObject();
    }
    w.EndArray();

    // 6. 60-yard live radar
    w.Key("radar60yd");
    w.BeginObject();
    if (player->IsInWorld())
    {
        std::list<Creature*> nearCreatures;
        Acore::AllWorldObjectsInRange cCheck(player, 60.0f);
        Acore::CreatureListSearcher<Acore::AllWorldObjectsInRange> cSearcher(player, nearCreatures, cCheck);
        Cell::VisitObjects(player, cSearcher, 60.0f);

        std::vector<std::pair<float, Creature*>> sortedC;
        sortedC.reserve(nearCreatures.size());
        for (Creature* c : nearCreatures)
            if (c && c->IsInWorld() && c->GetCreatureType() != CREATURE_TYPE_CRITTER)
                sortedC.emplace_back(player->GetDistance(c), c);
        std::sort(sortedC.begin(), sortedC.end(), [](auto const& a, auto const& b) { return a.first < b.first; });

        w.Key("creatures");
        w.BeginArray();
        std::size_t const cLim = std::min<std::size_t>(sortedC.size(), 25);
        for (std::size_t i = 0; i < cLim; ++i)
        {
            Creature* c = sortedC[i].second;
            char const* react = player->IsHostileTo(c) ? "hostile" : (c->IsFriendlyTo(player) ? "friendly" : "neutral");
            w.BeginObject();
            w.FieldUInt("guid", c->GetGUID().GetCounter());
            w.FieldUInt("entry", c->GetEntry());
            w.FieldString("name", c->GetName());
            w.FieldUInt("lvl", c->GetLevel());
            w.FieldUInt("rank", c->GetCreatureTemplate() ? c->GetCreatureTemplate()->rank : 0);
            w.FieldBool("alive", c->IsAlive());
            w.FieldDouble("hpPct", c->GetHealthPct());
            w.FieldString("react", react);
            w.FieldDouble("dist", sortedC[i].first);
            w.FieldBool("inCombat", c->IsInCombat());
            w.FieldBool("targetingBot", c->GetVictim() == player);
            w.EndObject();
        }
        w.EndArray();

        std::list<GameObject*> nearGos;
        Acore::AllWorldObjectsInRange gCheck(player, 45.0f);
        Acore::GameObjectListSearcher<Acore::AllWorldObjectsInRange> gSearcher(player, nearGos, gCheck);
        Cell::VisitObjects(player, gSearcher, 45.0f);

        std::vector<std::pair<float, GameObject*>> sortedG;
        sortedG.reserve(nearGos.size());
        for (GameObject* go : nearGos)
        {
            if (!go || !go->isSpawned() || !go->IsInWorld())
                continue;
            uint32 const gt = go->GetGoType();
            if (gt == GAMEOBJECT_TYPE_CHEST || gt == GAMEOBJECT_TYPE_QUESTGIVER ||
                gt == GAMEOBJECT_TYPE_SPELL_FOCUS || gt == GAMEOBJECT_TYPE_GOOBER)
                sortedG.emplace_back(player->GetDistance(go), go);
        }
        std::sort(sortedG.begin(), sortedG.end(), [](auto const& a, auto const& b) { return a.first < b.first; });

        w.Key("gameObjects");
        w.BeginArray();
        std::size_t const gLim = std::min<std::size_t>(sortedG.size(), 15);
        for (std::size_t i = 0; i < gLim; ++i)
        {
            GameObject* go = sortedG[i].second;
            w.BeginObject();
            w.FieldUInt("entry", go->GetEntry());
            w.FieldString("name", go->GetName());
            w.FieldUInt("type", go->GetGoType());
            w.FieldUInt("lootState", uint32(go->getLootState()));
            w.FieldDouble("dist", sortedG[i].first);
            w.EndObject();
        }
        w.EndArray();
    }
    w.EndObject();

    // 7. Risk state
    w.Key("risk");
    w.BeginObject();
    if (rt)
    {
        w.FieldDouble("fightCost", rt->fightCost);
        w.FieldDouble("runFactor", rt->runFactor);
        w.FieldUInt("avoidAreas", uint32(rt->avoidAreas.size()));
        w.FieldUInt("recentDeaths", uint32(rt->recentDeaths.size()));
        w.FieldBool("cautious", rt->cautiousUntil != 0 && nowMs < rt->cautiousUntil);
        w.FieldUInt("dangerousQuests", uint32(rt->dangerousQuests.size()));
    }
    w.EndObject();

    // 8. 90-second Flight Recorder
    w.Key("flightRecorder");
    w.BeginObject();
    auto const bit = _buffers.find(player->GetGUID());
    w.Key("positions");
    w.BeginArray();
    if (bit != _buffers.end())
    {
        for (PosSample const& p : bit->second.positions)
        {
            w.BeginObject();
            w.FieldInt("ageMs", int64(getMSTimeDiff(p.ms, nowMs)));
            w.FieldUInt("map", p.map);
            w.FieldDouble("x", p.x);
            w.FieldDouble("y", p.y);
            w.FieldDouble("z", p.z);
            w.FieldUInt("hp", p.hpPct);
            w.FieldUInt("pwr", p.powerPct);
            w.FieldUInt("flags", p.flags);
            w.FieldString("w", p.writer);
            w.EndObject();
        }
    }
    w.EndArray();

    w.Key("events");
    w.BeginArray();
    if (bit != _buffers.end())
    {
        for (DecisionEvent const& e : bit->second.events)
        {
            w.BeginObject();
            w.FieldInt("ageMs", int64(getMSTimeDiff(e.ms, nowMs)));
            w.FieldString("k", e.kind);
            w.FieldString("d", e.detail);
            w.EndObject();
        }
    }
    w.EndArray();

    w.Key("combat");
    w.BeginArray();
    if (bit != _buffers.end())
    {
        for (CombatEvent const& c : bit->second.combat)
        {
            w.BeginObject();
            w.FieldInt("ageMs", int64(getMSTimeDiff(c.ms, nowMs)));
            w.FieldString("k", c.kind);
            w.FieldUInt("id", c.spellOrEntry);
            w.FieldString("a", c.actor);
            w.FieldInt("amt", c.amount);
            w.FieldUInt("hp", c.hpPct);
            if (!c.note.empty())
                w.FieldString("n", c.note);
            w.EndObject();
        }
    }
    w.EndArray();

    w.EndObject(); // flightRecorder
    w.EndObject(); // root
    return w.Take();
}

void BotTelemetry::RecordIncident(Player* player, BotRuntime const& rt, std::string const& kind,
    std::string const& autoTag, std::string const& summary, Creature* killer, uint32 cooldownMs)
{
    if (!player)
        return;

    uint32 const nowMs = getMSTime();
    Buffer& buf = Touch(player->GetGUID());
    if (kind != "death" && cooldownMs > 0)
    {
        auto it = buf.lastIncidentMsByKind.find(kind);
        if (it != buf.lastIncidentMsByKind.end() && getMSTimeDiff(it->second, nowMs) < cooldownMs)
            return;
        buf.lastIncidentMsByKind[kind] = nowMs;
    }

    int64 const nowEpoch = NowEpochSecs();
    std::string const blackbox = BuildBlackboxJson(player, &rt, kind.c_str(), autoTag.c_str(), killer);
    AdventureGuild const* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID());
    uint32 const guildOwner = guild ? guild->ownerAccount : 0u;
    std::string const zoneName = AreaName(player->GetZoneId());

    IncidentSummary rec;
    rec.seq = _nextSeq++;
    rec.createdAt = nowEpoch;
    rec.guid = player->GetGUID().GetCounter();
    rec.guildOwner = guildOwner;
    rec.botName = player->GetName();
    rec.level = player->GetLevel();
    rec.kind = kind;
    rec.autoTag = autoTag;
    rec.mapId = player->GetMapId();
    rec.zoneId = player->GetZoneId();
    rec.zoneName = zoneName;
    rec.x = player->GetPositionX();
    rec.y = player->GetPositionY();
    rec.z = player->GetPositionZ();
    rec.summary = summary.size() > 250 ? summary.substr(0, 250) : summary;
    _recentIncidents.push_back(rec);
    while (_recentIncidents.size() > MaxRecentIncidents)
        _recentIncidents.pop_front();

    std::string escName = player->GetName();
    std::string escKind = kind;
    std::string escTag = autoTag;
    std::string escZone = zoneName;
    std::string escKiller = killer ? killer->GetName() : "";
    std::string escSummary = rec.summary;
    std::string escJson = blackbox;
    CharacterDatabase.EscapeString(escName);
    CharacterDatabase.EscapeString(escKind);
    CharacterDatabase.EscapeString(escTag);
    CharacterDatabase.EscapeString(escZone);
    CharacterDatabase.EscapeString(escKiller);
    CharacterDatabase.EscapeString(escSummary);
    CharacterDatabase.EscapeString(escJson);

    uint32 const killerEntry = killer ? killer->GetEntry() : 0u;
    CharacterDatabase.Execute(
        "INSERT INTO ga_bot_incident "
        "(guid, guild_owner, bot_name, bot_level, bot_class, kind, auto_tag, map_id, zone_id, zone_name, "
        " pos_x, pos_y, pos_z, killer_entry, killer_name, summary, blackbox_json, created_at) "
        "VALUES ({}, {}, '{}', {}, {}, '{}', '{}', {}, {}, '{}', {:.2f}, {:.2f}, {:.2f}, {}, '{}', '{}', '{}', {})",
        rec.guid, guildOwner, escName, uint32(player->GetLevel()), uint32(player->getClass()),
        escKind, escTag, rec.mapId, rec.zoneId, escZone, rec.x, rec.y, rec.z,
        killerEntry, escKiller, escSummary, escJson, nowEpoch);

    LOG_INFO("module", "mod-guild-adventure: blackbox incident kind='{}' tag='{}' for {} (lv{} {}): {}",
        kind, autoTag, player->GetName(), uint32(player->GetLevel()), zoneName, rec.summary);
}

void BotTelemetry::RecordLevelMilestone(Player* player, GuildBot const& bot, BotRuntime const& rt, uint8 /*oldLevel*/)
{
    if (!player)
        return;

    Buffer& buf = Touch(player->GetGUID());
    int64 const nowEpoch = NowEpochSecs();
    uint32 const levelDur = (buf.levelEnteredEpoch > 0 && nowEpoch >= buf.levelEnteredEpoch)
        ? uint32(nowEpoch - buf.levelEnteredEpoch) : 0u;
    uint32 const deathsThisLvl = rt.total.deaths >= buf.deathsAtLastLevel
        ? (rt.total.deaths - buf.deathsAtLastLevel) : 0u;

    buf.levelEnteredEpoch = nowEpoch;
    buf.deathsAtLastLevel = rt.total.deaths;

    JsonWriter pw(256);
    pw.BeginObject();
    for (uint32 sid : ProfessionSkills)
    {
        if (!player->HasSkill(sid))
            continue;
        SkillLineEntry const* sl = sSkillLineStore.LookupEntry(sid);
        char const* slName = sl ? GuildAdventure::DbcText(sl->name) : "";
        std::string const nm = slName[0] ? std::string(slName) : std::to_string(sid);
        pw.FieldString(nm, Acore::StringFormat("{}/{}", player->GetPureSkillValue(sid), player->GetPureMaxSkillValue(sid)));
    }
    pw.EndObject();

    AdventureGuild const* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID());
    uint32 const guildOwner = guild ? guild->ownerAccount : 0u;
    std::string escName = player->GetName();
    std::string escZone = AreaName(player->GetZoneId());
    std::string escProf = pw.Take();
    CharacterDatabase.EscapeString(escName);
    CharacterDatabase.EscapeString(escZone);
    CharacterDatabase.EscapeString(escProf);

    CharacterDatabase.Execute(
        "INSERT INTO ga_bot_level_milestone "
        "(guid, guild_owner, bot_name, bot_class, new_level, played_total_secs, level_duration_secs, "
        " deaths_total, deaths_this_level, kills_total, money_copper, gear_score, zone_id, zone_name, "
        " professions_json, created_at) "
        "VALUES ({}, {}, '{}', {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}', '{}', {})",
        player->GetGUID().GetCounter(), guildOwner, escName, uint32(player->getClass()),
        uint32(player->GetLevel()), player->GetTotalPlayedTime(), levelDur,
        bot.deaths, deathsThisLvl, uint64(bot.kills), uint64(player->GetMoney()),
        ComputeGearScore(player), player->GetZoneId(), escZone, escProf, nowEpoch);

    RecordEvent(player->GetGUID(), getMSTime(), "level_up",
        Acore::StringFormat("lv{} deaths_lvl={} dur={}s", uint32(player->GetLevel()), deathsThisLvl, levelDur));
}

std::vector<std::string> BotTelemetry::DescribeSummary(Player* player, BotRuntime const* rt) const
{
    std::vector<std::string> lines;
    if (!player)
        return lines;

    uint32 const nowMs = getMSTime();
    uint32 totalSlots = 0, healPots = 0, foodCnt = 0, drinkCnt = 0;
    uint32 const freeSlots = CountBagsAndConsumables(player, totalSlots, healPots, foodCnt, drinkCnt);

    lines.push_back(Acore::StringFormat("Blackbox {}: lv{} in {} ({:.0f}, {:.0f}, {:.0f}) map {}, HP {:.0f}%, writer={}",
        player->GetName(), uint32(player->GetLevel()), AreaName(player->GetZoneId()),
        player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetMapId(),
        player->GetHealthPct(), InferMoveWriter(player, rt)));

    if (rt)
        lines.push_back(Acore::StringFormat("  task={} quest={} target='{}' ownSteps={} oscBreaks={} turnBacks={} why='{}'",
            ToString(rt->task.kind), rt->task.questId, rt->task.targetName, rt->task.ownSteps ? 1 : 0,
            rt->total.oscBreaks, rt->total.turnBacks, rt->why));

    lines.push_back(Acore::StringFormat("  bags={}/{} free, healPots={} (ready={}), food={}, drink={}, durMin={}%",
        freeSlots, totalSlots, healPots, HasUsableHealingPotionInBags(player) ? "yes" : "no",
        foodCnt, drinkCnt, MinDurabilityPct(player)));

    auto const bit = _buffers.find(player->GetGUID());
    if (bit != _buffers.end())
    {
        Buffer const& buf = bit->second;
        lines.push_back(Acore::StringFormat("  ring: {} pos samples, {} decision events, {} combat events",
            buf.positions.size(), buf.events.size(), buf.combat.size()));
        std::size_t const evStart = buf.events.size() > 5 ? buf.events.size() - 5 : 0;
        for (std::size_t i = evStart; i < buf.events.size(); ++i)
            lines.push_back(Acore::StringFormat("  event -{}s [{}]: {}",
                getMSTimeDiff(buf.events[i].ms, nowMs) / 1000, buf.events[i].kind, buf.events[i].detail));
        std::size_t const cbStart = buf.combat.size() > 5 ? buf.combat.size() - 5 : 0;
        for (std::size_t i = cbStart; i < buf.combat.size(); ++i)
            lines.push_back(Acore::StringFormat("  combat -{}s [{}] {} ({}) hp={}% {}",
                getMSTimeDiff(buf.combat[i].ms, nowMs) / 1000, buf.combat[i].kind,
                buf.combat[i].actor, buf.combat[i].spellOrEntry, uint32(buf.combat[i].hpPct), buf.combat[i].note));
    }
    return lines;
}

std::string BotTelemetry::BuildRecentIncidentsJson(std::size_t limit) const
{
    JsonWriter w(2048);
    w.BeginObject();
    w.Key("incidents");
    w.BeginArray();
    std::size_t const count = std::min(limit, _recentIncidents.size());
    std::size_t const start = _recentIncidents.size() - count;
    for (std::size_t i = start; i < _recentIncidents.size(); ++i)
    {
        IncidentSummary const& inc = _recentIncidents[i];
        w.BeginObject();
        w.FieldUInt("seq", inc.seq);
        w.FieldInt("ts", inc.createdAt);
        w.FieldUInt("guid", inc.guid);
        w.FieldUInt("guildOwner", inc.guildOwner);
        w.FieldString("botName", inc.botName);
        w.FieldUInt("level", inc.level);
        w.FieldString("kind", inc.kind);
        w.FieldString("autoTag", inc.autoTag);
        w.FieldUInt("map", inc.mapId);
        w.FieldUInt("zoneId", inc.zoneId);
        w.FieldString("zoneName", inc.zoneName);
        w.FieldDouble("x", inc.x);
        w.FieldDouble("y", inc.y);
        w.FieldDouble("z", inc.z);
        w.FieldString("summary", inc.summary);
        w.EndObject();
    }
    w.EndArray();
    w.EndObject();
    return w.Take();
}

void BotTelemetry::PruneOldIncidents(uint32 keepDays)
{
    if (!keepDays)
        return;
    int64 const cutoff = NowEpochSecs() - int64(keepDays) * int64(DAY);
    CharacterDatabase.Execute("DELETE FROM ga_bot_incident WHERE created_at < {}", cutoff);
}
