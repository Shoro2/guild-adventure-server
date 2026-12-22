/*
 * Fishing: see Fishing.h and docs/orders.md "Fishing". The places, and the task of OrderService that walks to the
 * water, puts the pole into the bot's hand, casts, and takes the catch when the bobber splashes.
 */

#include "MapMgr.h"
#include "Fishing.h"
#include "Bag.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "CellImpl.h"
#include "DBCStores.h"
#include "Farming.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "Item.h"
#include "Log.h"
#include "LootMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "OrderService.h"
#include "MotionMaster.h"
#include "PathProbe.h"
#include "Player.h"
#include "Professions.h"
#include "QuestDef.h"
#include "RiskModel.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";

    // The ranks of the fishing spell, highest first.
    constexpr uint32 FishingSpells[] = { 51294, 33095, 18248, 7732, 7731, 7620 };
    // The bobber lands 10 to 20 yd ahead of the caster: water has to be there.
    constexpr float CastNear = 11.0f;
    constexpr float CastFar = 19.0f;
    // Water this deep is fished in; a place to stand is looked for this far around a place at the water.
    constexpr float MinDepth = 1.0f;
    constexpr float ShoreReach = 70.0f;
    // The bot stands this close to its spot; between two casts; a cast that does not start this often ends the task.
    constexpr float StandDistance = 2.5f;
    constexpr uint32 CastGapMs = 2 * IN_MILLISECONDS;
    constexpr uint32 MaxFailedCasts = 4;
    // A fishing task lasts this long at most; for skill it ends after this many casts.
    constexpr uint32 FishMaxMs = 8 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 SkillCasts = 25;
    // A place where no spot to stand was found, or that was not reached, is left alone for this long.
    constexpr uint32 PlaceGapMs = 20 * MINUTE * IN_MILLISECONDS;
    // Places for skill are looked for this far (walks), and the nearest few are looked at closely.
    constexpr float SkillPlaceDistance = 2500.0f;
    // The water next to the bot is looked for this far, and after a miss not again for this long.
    constexpr float NearShoreReach = 45.0f;
    // At a hub after a hand-in the water may be a short walk away (a town's canal, its pier).
    constexpr float HubShoreReach = 120.0f;
    constexpr uint32 NearShoreLookMs = 3 * MINUTE * IN_MILLISECONDS;
    constexpr std::size_t PlaceChecks = 12;

    int32 FishingSkillBonus(uint32 spellId)
    {
        int32 bonus = 0;
        if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId))
            for (SpellEffectInfo const& effect : spell->GetEffects())
                if (effect.MiscValue == SKILL_FISHING &&
                    (effect.IsAura(SPELL_AURA_MOD_SKILL) || effect.IsAura(SPELL_AURA_MOD_SKILL_TALENT)))
                    bonus += effect.CalcValue();
        return bonus;
    }

    int32 PoleBonus(Item const* pole)
    {
        int32 bonus = 0;
        for (auto const& spell : pole->GetTemplate()->Spells)
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP)
                bonus += FishingSkillBonus(spell.SpellId);

        // A lure is a temporary enchant on this particular pole.
        for (EnchantmentSlot slot : { PERM_ENCHANTMENT_SLOT, TEMP_ENCHANTMENT_SLOT })
            if (auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(pole->GetEnchantmentId(slot)))
                for (uint8 i = 0; i < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++i)
                    if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL)
                        bonus += FishingSkillBonus(enchant->spellid[i]);
        return bonus;
    }

    template <class F>
    void ForEachBagItem(Player const* player, F&& visit)
    {
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            visit(player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
            if (Bag* bag = player->GetBagByPos(bagSlot))
                for (uint32 i = 0; i < bag->GetBagSize(); ++i)
                    visit(bag->GetItemByPos(uint8(i)));
    }

    bool EquipPole(Player* player, BotRuntime& rt, Item* pole)
    {
        Item* hand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (hand && player->CanUnequipItem(hand->GetPos(), true) != EQUIP_ERR_OK)
            return false;

        // Upgrading from another pole must not replace the saved combat weapon.
        if (hand && !Fishing::IsPole(hand) && !rt.fishWeapon)
            rt.fishWeapon = hand->GetGUID();
        if (Item* off = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND); off && !rt.fishOffHand)
            rt.fishOffHand = off->GetGUID();
        player->SwapItem(pole->GetPos(), uint16(INVENTORY_SLOT_BAG_0) << 8 | EQUIPMENT_SLOT_MAINHAND);
        if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND) != pole)
            return false;
        LOG_INFO(ActivityLog, "activity: {} equipped fishing pole {} (Fishing +{})",
            player->GetName(), pole->GetEntry(), PoleBonus(pole));
        return true;
    }

    float Dist2d(Player const* player, SpawnPoint const& spot)
    {
        float const dx = player->GetPositionX() - spot.x, dy = player->GetPositionY() - spot.y;
        return std::sqrt(dx * dx + dy * dy);
    }

    // The water at a point: its surface when it is deep enough to fish in, INVALID_HEIGHT else.
    float SurfaceAt(Player const* player, float x, float y, float z)
    {
        LiquidData const liquid = player->GetMap()->GetLiquidData(player->GetPhaseMask(), x, y, z, player->GetCollisionHeight(), {});
        if (liquid.Level <= INVALID_HEIGHT || liquid.Status == LIQUID_MAP_NO_WATER)
            return INVALID_HEIGHT;
        // (Nothing is caught in lava or slime: the first journey to "water" went to the Great Forge of Ironforge.)
        if (liquid.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME))
            return INVALID_HEIGHT;
        float const ground = player->GetMap()->GetHeight(player->GetPhaseMask(), x, y, liquid.Level + 2.0f, true, 60.0f);
        if (ground > INVALID_HEIGHT && liquid.Level - ground < MinDepth)
            return INVALID_HEIGHT;
        return liquid.Level;
    }

    // From a standing point: a direction in which the bobber's whole landing stretch is water.
    bool WaterAhead(Player const* player, float x, float y, float z, float& orientation)
    {
        constexpr int Directions = 16;
        for (int i = 0; i < Directions; ++i)
        {
            float const angle = 2.0f * float(M_PI) * float(i) / float(Directions);
            bool water = true;
            float surface = INVALID_HEIGHT;
            for (float distance : { CastNear, (CastNear + CastFar) / 2.0f, CastFar })
            {
                surface = SurfaceAt(player, x + std::cos(angle) * distance, y + std::sin(angle) * distance, z);
                // (Not from a cliff: the water a few yards below the feet at most.)
                if (surface <= INVALID_HEIGHT || surface < z - 8.0f || surface > z + 2.0f)
                {
                    water = false;
                    break;
                }
            }
            if (water)
            {
                orientation = angle;
                return true;
            }
        }
        return false;
    }

    // Takes everything out of the loot the character has open; true when something was taken.
    bool TakeCatch(Player* player, GameObject* bobber)
    {
        Loot* loot = &bobber->loot;
        bool taken = false;
        uint32 const slots = loot->GetMaxSlotInLootFor(player);
        for (uint32 i = 0; i < slots; ++i)
        {
            if (!loot->LootItemInSlot(i, player))
                continue;
            InventoryResult msg = EQUIP_ERR_OK;
            player->StoreLootItem(uint8(i), loot, msg);
            taken = taken || msg == EQUIP_ERR_OK;
        }
        return taken;
    }
}

bool Fishing::IsPole(ItemTemplate const* proto)
{
    return proto && proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE;
}

bool Fishing::IsPole(Item const* item)
{
    return item && IsPole(item->GetTemplate());
}

bool Fishing::HasPoleEquipped(Player const* player)
{
    return player && IsPole(player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND));
}

bool Fishing::IsHandGear(ItemTemplate const* proto)
{
    if (!proto || (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR))
        return false;
    switch (proto->InventoryType)
    {
        case INVTYPE_WEAPON:
        case INVTYPE_2HWEAPON:
        case INVTYPE_WEAPONMAINHAND:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_SHIELD:
        case INVTYPE_HOLDABLE:
            return true;
        default:
            return false;
    }
}

uint32 Fishing::SpellOf(Player const* player)
{
    for (uint32 spell : FishingSpells)
        if (player->HasSpell(spell))
            return spell;
    return 0;
}

Item* Fishing::FindPole(Player const* player)
{
    // Keep the pole in hand on a tie. A better pole may become usable between casts.
    Item* best = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!IsPole(best) || best->IsBroken() || player->CanUseItem(best) != EQUIP_ERR_OK)
        best = nullptr;
    int32 bestBonus = best ? PoleBonus(best) : 0;
    ForEachBagItem(player, [&](Item* item)
    {
        if (!IsPole(item) || item->IsBroken())
            return;
        uint16 dest = 0;
        if (player->CanEquipItem(EQUIPMENT_SLOT_MAINHAND, dest, item, true) != EQUIP_ERR_OK)
            return;
        int32 const bonus = PoleBonus(item);
        if (!best || bonus > bestBonus)
        {
            best = item;
            bestBonus = bonus;
        }
    });
    return best;
}

bool Fishing::CanFish(Player const* player)
{
    // (The pole comes with the trip: OrderService::StepFishing.)
    return SpellOf(player) != 0;
}

uint32 Fishing::CatchChance(Player const* player, uint32 zoneId, uint32 areaId)
{
    // GameObject::Use, GAMEOBJECT_TYPE_FISHINGNODE.
    int32 zoneSkill = areaId ? sObjectMgr->GetFishingBaseSkillLevel(areaId) : 0;
    if (!zoneSkill)
        zoneSkill = sObjectMgr->GetFishingBaseSkillLevel(zoneId);
    int32 const noMiss = zoneSkill + 95;
    int32 const skill = player->GetSkillValue(SKILL_FISHING);
    if (skill >= noMiss || noMiss <= 0)
        return 100;
    double const share = double(skill) / double(noMiss);
    return uint32(std::max(1.0, share * share * 100.0));
}

bool Fishing::NeedsFishing(Quest const* quest)
{
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (uint32 const item = quest->RequiredItemId[i])
            if (!sProfessions.GetFishZones(item).empty() && sWorldIndex.GetItemSources(item).empty())
                return true;
    return false;
}

bool Fishing::IsQuietWater(Player const* player, SpawnPoint const& place)
{
    // (As for a fire or an anvil, OrderService::PlanFocusTrip: a level-27 priest was overrun by murlocs of level 12
    // to 15 at Westfall's coast, creatures the risk verdict leaves out as far below it.)
    constexpr float QuietYards = 45.0f;
    constexpr uint32 MostHostile = 1;
    return sWorldIndex.CountHostileSpawns(player, place.mapId, place.x, place.y, place.z, QuietYards) <= MostHostile;
}

std::optional<SpawnPoint> Fishing::PlaceFor(Player* player, BotRuntime const& rt, uint32 item)
{
    std::vector<uint32> const& zones = sProfessions.GetFishZones(item);
    if (zones.empty())
        return std::nullopt;
    auto fits = [&](uint32 zone, uint32 area)
    {
        return std::find(zones.begin(), zones.end(), zone) != zones.end() || std::find(zones.begin(), zones.end(), area) != zones.end();
    };
    // (With a skill that brings up junk nine times in ten the quest waits: the fish come with the skill.)
    constexpr uint32 MinQuestCatchChance = 25;
    // Where it stands, when that is such a zone: the water next to it.
    if (fits(player->GetZoneId(), player->GetAreaId()) && CatchChance(player, player->GetZoneId(), player->GetAreaId()) >= MinQuestCatchChance)
    {
        SpawnPoint here;
        here.mapId = uint16(player->GetMapId());
        here.x = player->GetPositionX();
        here.y = player->GetPositionY();
        here.z = player->GetPositionZ();
        if (!rt.IsInAvoidedArea(here.mapId, here.x, here.y, player->GetLevel()))
            return here;
    }
    // Else the nearest school of fish of such a zone (it marks water), else the zone's hub.
    std::optional<SpawnPoint> best;
    float bestDistance = 0.0f;
    for (SpawnPoint const& pool : sProfessions.GetFishingPools(player->GetMapId()))
    {
        float const distance = Dist2d(player, pool);
        if ((best && distance >= bestDistance) || rt.IsAvoided(pool))
            continue;
        uint32 const poolZone = sWorldIndex.GetSpawnZone(pool);
        if (!fits(poolZone, 0) || CatchChance(player, poolZone, 0) < MinQuestCatchChance)
            continue;
        best = pool;
        bestDistance = distance;
    }
    if (best)
        return best;
    for (uint32 zone : zones)
        if (ZoneHub const* hub = sWorldIndex.GetHub(zone, player->GetTeamId()); hub && hub->mapId == player->GetMapId() &&
            CatchChance(player, zone, 0) >= MinQuestCatchChance)
        {
            SpawnPoint spot;
            spot.mapId = uint16(hub->mapId);
            spot.x = hub->x;
            spot.y = hub->y;
            spot.z = hub->z;
            return spot;
        }
    return std::nullopt;
}

std::optional<SpawnPoint> Fishing::PlaceForSkill(Player* player, BotRuntime const& rt)
{
    int32 const skill = player->GetSkillValue(SKILL_FISHING);
    uint8 const level = player->GetLevel();
    std::vector<std::pair<float, SpawnPoint const*>> candidates;
    for (SpawnPoint const& pool : sProfessions.GetFishingPools(player->GetMapId()))
    {
        float const distance = Dist2d(player, pool);
        if (distance > SkillPlaceDistance || rt.IsAvoided(pool) || rt.IsInAvoidedArea(pool.mapId, pool.x, pool.y, level))
            continue;
        candidates.emplace_back(distance, &pool);
    }
    std::size_t const looked = std::min(candidates.size(), PlaceChecks);
    std::partial_sort(candidates.begin(), candidates.begin() + looked, candidates.end(),
        [](auto const& a, auto const& b) { return a.first < b.first; });
    for (std::size_t i = 0; i < looked; ++i)
    {
        SpawnPoint const& pool = *candidates[i].second;
        // Water its skill catches something in (the zone's skill, as the bobber asks), not in a zone above the bot, nor
        // at a place the risk rules keep it from.
        uint32 const zoneId = sWorldIndex.GetSpawnZone(pool);
        if (sObjectMgr->GetFishingBaseSkillLevel(zoneId) > skill)
            continue;
        ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(zoneId);
        if ((zone && zone->minLevel > level) || !Risk::JudgeSpot(player, rt, pool).usable || !IsQuietWater(player, pool))
            continue;
        return pool;
    }
    return std::nullopt;
}

std::optional<SpawnPoint> Fishing::WaterForSkill(Player* player, BotRuntime const& rt, std::string& name)
{
    constexpr std::size_t Places = 10;     // how many inns and flight masters are looked at (terrain lookups)
    // (Water right by the inn or the flight master: 150 yd found a lake of Ironforge behind a wall of the Great Forge,
    // 134 yd away and a walk around the city's ring.)
    constexpr float ShoreReach = 70.0f;
    int32 const skill = player->GetSkillValue(SKILL_FISHING);
    uint8 const level = player->GetLevel();
    Region const here = GetRegion(player);
    // A school of fish marks open water that is fished: the nearest one on its land mass in a zone its skill reaches,
    // however far (the place on the shore is found when the bot gets there, as for the schools near it).
    {
        SpawnPoint const* best = nullptr;
        float bestDistance = 0.0f;
        std::vector<std::pair<float, SpawnPoint const*>> pools;
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(player->GetMapId()))
            if (!rt.IsAvoided(pool) && !rt.IsInAvoidedArea(pool.mapId, pool.x, pool.y, level))
                pools.emplace_back(player->GetExactDist2d(pool.x, pool.y), &pool);
        std::size_t const lookedPools = std::min<std::size_t>(pools.size(), 60);
        std::partial_sort(pools.begin(), pools.begin() + lookedPools, pools.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (std::size_t i = 0; i < lookedPools && !best; ++i)
        {
            SpawnPoint const& pool = *pools[i].second;
            uint32 const zoneId = sWorldIndex.GetSpawnZone(pool);
            int32 const base = sObjectMgr->GetFishingBaseSkillLevel(zoneId);
            if (!base || base > skill || sWorldIndex.GetSpawnRegion(pool) != here)
                continue;
            ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(zoneId);
            if ((zone && zone->minLevel > level) || !Risk::JudgeSpot(player, rt, pool).usable || !IsQuietWater(player, pool))
                continue;
            best = &pool;
            bestDistance = pools[i].first;
            name = zone ? "a school of fish in " + std::string(zone->name) : std::string("a school of fish");
        }
        if (best)
        {
            (void)bestDistance;
            return *best;
        }
    }
    std::vector<std::pair<float, ServicePoint const*>> candidates;
    for (ServiceType type : { ServiceType::Innkeeper, ServiceType::FlightMaster })
        for (ServicePoint const& service : sWorldIndex.GetServices(type))
        {
            SpawnPoint const& spawn = service.spawn;
            if (spawn.mapId != player->GetMapId() || rt.IsAvoided(spawn) || rt.IsInAvoidedArea(spawn.mapId, spawn.x, spawn.y, level))
                continue;
            // Water its skill catches something in (the area's level, else the zone's, as the bobber asks).
            uint32 const zoneId = sWorldIndex.GetSpawnZone(spawn);
            uint32 const areaId = sMapMgr->GetAreaId(PHASEMASK_NORMAL, spawn.mapId, spawn.x, spawn.y, spawn.z);
            int32 base = sObjectMgr->GetFishingBaseSkillLevel(areaId);
            if (!base)
                base = sObjectMgr->GetFishingBaseSkillLevel(zoneId);
            if (!base || base > skill)
                continue;
            ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(zoneId);
            if (zone && zone->minLevel > level)
                continue;
            candidates.emplace_back(player->GetExactDist2d(spawn.x, spawn.y), &service);
        }
    std::size_t const looked = std::min(candidates.size(), Places);
    std::partial_sort(candidates.begin(), candidates.begin() + looked, candidates.end(),
        [](auto const& a, auto const& b) { return a.first < b.first; });
    for (std::size_t i = 0; i < looked; ++i)
    {
        ServicePoint const& service = *candidates[i].second;
        if (sWorldIndex.GetSpawnRegion(service.spawn) != here)
            continue;
        SpawnPoint stand;
        float orientation = 0.0f;
        if (!FindShore(player, service.spawn.x, service.spawn.y, service.spawn.z, ShoreReach, stand, orientation, true) ||
            !Risk::JudgeSpot(player, rt, stand).usable || !IsQuietWater(player, stand))
            continue;
        name = service.name;
        return stand;
    }
    return std::nullopt;
}

bool Fishing::FindShore(Player* player, float x, float y, float z, float reach, SpawnPoint& stand, float& orientation, bool fromPlace)
{
    constexpr int Directions = 12;
    constexpr float Ring = 6.0f;
    Map* map = player->GetMap();
    bool found = false;
    float best = 0.0f;
    for (float radius = 0.0f; radius <= reach; radius += Ring)
    {
        for (int i = 0; i < (radius > 0.0f ? Directions : 1); ++i)
        {
            float const angle = 2.0f * float(M_PI) * float(i) / float(Directions);
            float const px = x + std::cos(angle) * radius, py = y + std::sin(angle) * radius;
            float const ground = map->GetHeight(player->GetPhaseMask(), px, py, z + 15.0f, true, 60.0f);
            if (ground <= INVALID_HEIGHT)
                continue;
            // Dry ground (ankle-deep at most).
            LiquidData const liquid = map->GetLiquidData(player->GetPhaseMask(), px, py, ground, player->GetCollisionHeight(), {});
            if (liquid.Level > INVALID_HEIGHT && liquid.Status != LIQUID_MAP_NO_WATER && liquid.Level - ground > 0.5f)
                continue;
            float const walk = fromPlace ? std::sqrt((px - x) * (px - x) + (py - y) * (py - y)) : player->GetExactDist(px, py, ground);
            if (found && walk >= best)
                continue;
            float ahead = 0.0f;
            if (!WaterAhead(player, px, py, ground, ahead))
                continue;
            float pathLength = 0.0f;
            if (walk > StandDistance)
            {
                bool const reaches = fromPlace
                    ? WalkReaches(player, x, y, z, px, py, ground, &pathLength)
                    : WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), px, py, ground, &pathLength);
                if (!reaches)
                    continue;
                // Reject cliff-drop shore spots whose real walkable navmesh path detours far around terrain (F-34).
                if (pathLength > std::max(reach * 2.5f, 80.0f))
                    continue;
            }
            float const scoreDist = pathLength > 0.0f ? pathLength : walk;
            if (found && scoreDist >= best)
                continue;
            found = true;
            best = scoreDist;
            stand.mapId = uint16(player->GetMapId());
            stand.x = px;
            stand.y = py;
            stand.z = ground;
            orientation = ahead;
        }
        // (The first ring with a spot is near enough to the place; farther rings only when it has none.)
        if (found)
            break;
    }
    return found;
}

GameObject* Fishing::FindLiveSchool(Player* player, SpawnPoint const& spot, float range)
{
    if (!player || !player->IsInWorld())
        return nullptr;
    struct SchoolCheck
    {
        Player const* player;
        SpawnPoint const& spot;
        float range;
        bool operator()(GameObject* go) const
        {
            if (!go || go->GetGoType() != GAMEOBJECT_TYPE_FISHINGHOLE || !go->isSpawned())
                return false;
            if (spot.entry && go->GetEntry() != spot.entry)
                return false;
            return go->GetExactDist2d(spot.x, spot.y) <= range && player->IsWithinDistInMap(go, range + 40.0f);
        }
    };
    std::list<GameObject*> objects;
    SchoolCheck check{ player, spot, range };
    Acore::GameObjectListSearcher<SchoolCheck> searcher(player, objects, check);
    Cell::VisitObjects(player, searcher, range + 40.0f);
    GameObject* best = nullptr;
    float bestDist = 0.0f;
    for (GameObject* go : objects)
    {
        if (spot.spawnId && go->GetSpawnId() == spot.spawnId)
            return go;
        float const d = go->GetExactDist2d(spot.x, spot.y);
        if (!best || d < bestDist)
        {
            best = go;
            bestDist = d;
        }
    }
    return best;
}

bool Fishing::FindShoreForSchool(Player* player, GameObject const* school, SpawnPoint& stand, float& orientation)
{
    if (!player || !school)
        return false;
    Map* map = player->GetMap();
    float const sx = school->GetPositionX();
    float const sy = school->GetPositionY();
    float const sz = school->GetPositionZ();
    constexpr float Radii[] = { 14.0f, 16.5f, 12.0f, 18.5f };
    constexpr int Directions = 24;
    bool found = false;
    float bestScore = 0.0f;
    for (float radius : Radii)
    {
        for (int i = 0; i < Directions; ++i)
        {
            float const angle = 2.0f * float(M_PI) * float(i) / float(Directions);
            float const px = sx + std::cos(angle) * radius;
            float const py = sy + std::sin(angle) * radius;
            float const ground = map->GetHeight(player->GetPhaseMask(), px, py, sz + 15.0f, true, 60.0f);
            if (ground <= INVALID_HEIGHT || sz < ground - 8.0f || sz > ground + 2.0f)
                continue;
            LiquidData const liquid = map->GetLiquidData(player->GetPhaseMask(), px, py, ground, player->GetCollisionHeight(), {});
            if (liquid.Level > INVALID_HEIGHT && liquid.Status != LIQUID_MAP_NO_WATER && liquid.Level - ground > 0.5f)
                continue;
            SpawnPoint cand;
            cand.mapId = uint16(player->GetMapId());
            cand.x = px;
            cand.y = py;
            cand.z = ground;
            if (!IsQuietWater(player, cand))
                continue;
            float pathLen = 0.0f;
            float const walk = player->GetExactDist(px, py, ground);
            if (walk > StandDistance)
            {
                if (!WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), px, py, ground, &pathLen))
                    continue;
                if (pathLen > std::max(ShoreReach * 2.5f, 90.0f))
                    continue;
            }
            float const score = pathLen > 0.0f ? pathLen : walk;
            if (found && score >= bestScore)
                continue;
            found = true;
            bestScore = score;
            stand = cand;
            stand.entry = school->GetEntry();
            stand.spawnId = school->GetSpawnId();
            stand.gameObject = true;
            orientation = std::atan2(sy - py, sx - px);
        }
        if (found)
            break;
    }
    return found;
}

// ---------------------------------------------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------------------------------------------

void OrderService::RestoreWeapon(Player* player, BotRuntime& rt)
{
    if (!player || !player->IsInWorld() || !player->IsAlive())
        return;
    Item* hand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    bool const holdingPole = Fishing::IsPole(hand);
    if (!holdingPole && !rt.fishWeapon && !rt.fishOffHand)
        return;

    // Stop an active fishing channel so weapon swaps succeed immediately (e.g. pulled into combat or a dungeon).
    if (Spell const* channeled = player->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        if (uint32 const fishSpell = Fishing::SpellOf(player); fishSpell && channeled->GetSpellInfo()->Id == fishSpell)
            player->InterruptSpell(CURRENT_CHANNELED_SPELL);

    // Wait for the next tick if another cast or CC blocks swapping; never drop rt.fishWeapon/fishOffHand on a failed try.
    if (player->HasUnitState(UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED | UNIT_STATE_FLEEING | UNIT_STATE_CASTING))
        return;

    auto tryEquip = [&](Item* item, uint8 slot) -> bool
    {
        if (!item || item->IsEquipped() || !player->IsInventoryPos(item->GetPos()))
            return false;
        uint16 dest = 0;
        if (player->CanEquipItem(slot, dest, item, true) != EQUIP_ERR_OK)
            return false;
        player->SwapItem(item->GetPos(), dest);
        return player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) == item;
    };

    // 1. Restore the saved main-hand weapon if we still remember its GUID.
    if (rt.fishWeapon)
    {
        Item* weapon = player->GetItemByGuid(rt.fishWeapon);
        if (!weapon || weapon->IsEquipped())
            rt.fishWeapon.Clear();
        else if (!hand || holdingPole)
        {
            if (tryEquip(weapon, EQUIPMENT_SLOT_MAINHAND))
            {
                LOG_INFO(ActivityLog, "activity: {} put its fishing pole away and re-equipped {}", player->GetName(),
                    weapon->GetTemplate()->Name1);
                rt.fishWeapon.Clear();
            }
        }
        else
            rt.fishWeapon.Clear(); // a combat weapon is already in hand
    }

    hand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);

    // 2. Fallback when still holding a fishing pole (e.g. after a server restart or relog where rt.fishWeapon was
    //    lost in RAM): equip the strongest usable combat weapon (+ off-hand/shield) from the bot's bags.
    if (Fishing::IsPole(hand))
    {
        auto canWearTemplate = [&](ItemTemplate const* proto) -> bool
        {
            if (!proto || player->CanUseItem(proto) != EQUIP_ERR_OK)
                return false;
            uint32 const skill = proto->GetSkill();
            return !skill || player->GetSkillValue(skill) > 0;
        };
        auto scoreItem = [&](Item const* item) -> float
        {
            float const s = BotDriver::ItemScore(player, item->GetEntry(), item->GetItemRandomPropertyId());
            return s > 0.0f ? s : float(item->GetTemplate()->ItemLevel) * 0.01f;
        };

        Item* bestTwo = nullptr;
        float bestTwoScore = -1.0f;
        Item* bestOne = nullptr;
        float bestOneScore = -1.0f;
        Item* bestOff = nullptr;
        float bestOffScore = -1.0f;

        auto isOffHandKind = [&](ItemTemplate const* proto) -> bool
        {
            return proto->InventoryType == INVTYPE_SHIELD || proto->InventoryType == INVTYPE_HOLDABLE ||
                proto->InventoryType == INVTYPE_WEAPONOFFHAND ||
                (proto->InventoryType == INVTYPE_WEAPON && player->CanDualWield());
        };

        ForEachBagItem(player, [&](Item* item)
        {
            if (!item || item->IsEquipped() || Fishing::IsPole(item))
                return;
            ItemTemplate const* proto = item->GetTemplate();
            if (!proto || !Fishing::IsHandGear(proto) || !canWearTemplate(proto))
                return;
            uint16 dest = 0;
            if (proto->InventoryType == INVTYPE_2HWEAPON)
            {
                if (player->CanEquipItem(EQUIPMENT_SLOT_MAINHAND, dest, item, true) == EQUIP_ERR_OK)
                    if (float const s = scoreItem(item); !bestTwo || s > bestTwoScore)
                    {
                        bestTwo = item;
                        bestTwoScore = s;
                    }
            }
            else if (proto->InventoryType == INVTYPE_WEAPON || proto->InventoryType == INVTYPE_WEAPONMAINHAND)
            {
                if (player->CanEquipItem(EQUIPMENT_SLOT_MAINHAND, dest, item, true) == EQUIP_ERR_OK)
                    if (float const s = scoreItem(item); !bestOne || s > bestOneScore)
                    {
                        bestOne = item;
                        bestOneScore = s;
                    }
            }
            // Note: do not call CanEquipItem(OFFHAND) yet while the 2H fishing pole is still in main hand;
            // canWearTemplate checks level/class/skill, and tryEquip validates OFFHAND after swapping main hand.
            if (isOffHandKind(proto))
                if (float const s = scoreItem(item); !bestOff || s > bestOffScore)
                {
                    bestOff = item;
                    bestOffScore = s;
                }
        });

        // For dual-wielders, do not count the exact same 1H item in both hands: pick a distinct second off-hand.
        if (bestOff && bestOff == bestOne)
        {
            bestOff = nullptr;
            bestOffScore = -1.0f;
            ForEachBagItem(player, [&](Item* item)
            {
                if (!item || item == bestOne || item->IsEquipped() || Fishing::IsPole(item))
                    return;
                ItemTemplate const* proto = item->GetTemplate();
                if (!proto || !isOffHandKind(proto) || !canWearTemplate(proto))
                    return;
                if (float const s = scoreItem(item); !bestOff || s > bestOffScore)
                {
                    bestOff = item;
                    bestOffScore = s;
                }
            });
        }

        float const oneTotal = bestOne ? bestOneScore + (bestOff ? bestOffScore : 0.0f) : -1.0f;
        Item* chosenMain = (bestTwo && (!bestOne || bestTwoScore > oneTotal)) ? bestTwo : bestOne;
        if (chosenMain && tryEquip(chosenMain, EQUIPMENT_SLOT_MAINHAND))
        {
            std::string equipped = chosenMain->GetTemplate()->Name1;
            if (chosenMain == bestOne && bestOff && !player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
                if (tryEquip(bestOff, EQUIPMENT_SLOT_OFFHAND))
                    equipped += " + " + bestOff->GetTemplate()->Name1;
            LOG_INFO(ActivityLog, "activity: {} put its fishing pole away and equipped {} from its bags",
                player->GetName(), equipped);
        }
    }

    // 3. Restore the saved off-hand/shield once the main hand is no longer a 2H weapon or fishing pole.
    if (rt.fishOffHand)
    {
        hand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        Item* off = player->GetItemByGuid(rt.fishOffHand);
        bool const mainIsTwoHand = hand && hand->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;
        if (!off || off->IsEquipped() || (mainIsTwoHand && !Fishing::IsPole(hand)))
            rt.fishOffHand.Clear();
        else if (!Fishing::IsPole(hand) && !player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
        {
            if (tryEquip(off, EQUIPMENT_SLOT_OFFHAND))
            {
                LOG_INFO(ActivityLog, "activity: {} re-equipped {} in its off hand after fishing", player->GetName(),
                    off->GetTemplate()->Name1);
                rt.fishOffHand.Clear();
            }
        }
    }
}

bool OrderService::PlanFishing(GuildBot const& bot, Player* player, BotRuntime& rt, uint32 nearCasts)
{
    // `nearCasts` (AUTO, at a hub after a hand-in): only at water next to the bot, and only that many casts.
    if (!Professions::HasWork(bot, player, SKILL_FISHING) || !Fishing::CanFish(player))
        return false;
    BotTask task;
    task.kind = TaskKind::Fish;
    task.hasSpot = true;
    task.targetName = "the water";
    // The water next to where it stands (a canal, a pond by the inn), when its skill catches something there; looked
    // for once in a while (many height and water lookups).
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (now >= rt.nextShoreLook)
    {
        rt.nextShoreLook = now + NearShoreLookMs;
        int32 baseSkill = sObjectMgr->GetFishingBaseSkillLevel(player->GetAreaId());
        if (!baseSkill)
            baseSkill = sObjectMgr->GetFishingBaseSkillLevel(player->GetZoneId());
        float orientation = 0.0f;
        if (baseSkill <= int32(player->GetSkillValue(SKILL_FISHING)) &&
            Fishing::FindShore(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                nearCasts ? HubShoreReach : NearShoreReach, task.spot, orientation) &&
            !rt.IsInAvoidedArea(task.spot.mapId, task.spot.x, task.spot.y, player->GetLevel()) && Fishing::IsQuietWater(player, task.spot))
        {
            task.fishStand = true;
            task.fishOrientation = orientation;
            rt.nextShoreLook = 0;
        }
    }
    if (!task.fishStand)
    {
        if (nearCasts)
            return false;
        std::optional<SpawnPoint> place = Fishing::PlaceForSkill(player, rt);
        if (!place)
        {
            // No water its skill reaches within a walk: a journey to some (looked for every few minutes: terrain
            // lookups around ten places). The profession mode's travel takes it there; the casts begin when it stands
            // at the water.
            constexpr uint32 WaterLookMs = 5 * MINUTE * IN_MILLISECONDS;
            if (now < rt.nextWaterLook)
                return false;
            rt.nextWaterLook = now + WaterLookMs;
            std::string name;
            std::optional<SpawnPoint> water = Fishing::WaterForSkill(player, rt, name);
            if (!water)
                return false;
            BotTask trip;
            trip.kind = TaskKind::Travel;
            trip.gatherRound = true;
            trip.fishTrip = true;
            trip.hasSpot = true;
            trip.spot = *water;
            trip.targetName = "the water by " + name;
            trip.fishNear = water->gameObject; // a school of fish: the place on the shore is found from near it
            StartTask(player, rt, trip);
            LOG_INFO(ActivityLog, "activity: {} travels to the water by {} to fish for its profession ({:.0f} yd; Fishing {} of {}: no water "
                "its skill reaches is nearer)", bot.name, name, player->GetExactDist2d(water->x, water->y),
                player->GetPureSkillValue(SKILL_FISHING), player->GetPureMaxSkillValue(SKILL_FISHING));
            rt.why = Acore::StringFormat("Profession mode: travelling to the water by {} to fish (Fishing {} of {})", name,
                player->GetPureSkillValue(SKILL_FISHING), player->GetPureMaxSkillValue(SKILL_FISHING));
            return true;
        }
        task.spot = *place;
    }
    task.fishCastLimit = nearCasts;
    StartTask(player, rt, task);
    if (nearCasts)
    {
        LOG_INFO(ActivityLog, "activity: {} fishes at the water by the hub for its profession: {} casts (Fishing {} of {})", bot.name,
            nearCasts, player->GetPureSkillValue(SKILL_FISHING), player->GetPureMaxSkillValue(SKILL_FISHING));
        rt.why = Acore::StringFormat("Fishing at the water here for its profession (Fishing {} of {})",
            player->GetPureSkillValue(SKILL_FISHING), player->GetPureMaxSkillValue(SKILL_FISHING));
    }
    else
        rt.why = Acore::StringFormat("Profession mode: going fishing (Fishing {} of {})", player->GetPureSkillValue(SKILL_FISHING),
            player->GetPureMaxSkillValue(SKILL_FISHING));
    return true;
}

bool OrderService::PlanFarmFish(AdventureGuild& guild, GuildBot& bot, Player* player, BotRuntime& rt, uint32 item,
    GuildFarmOrder const* guildOrder, std::string& reason)
{
    reason.clear();
    uint32 const guildOrderId = guildOrder ? guildOrder->id : 0u;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    std::string const itemName = proto ? proto->Name1 : Acore::StringFormat("item {}", item);
    if (!Fishing::CanFish(player))
    {
        reason = Acore::StringFormat("{} does not know Fishing (professions are not taught for farm orders)", bot.name);
        return false;
    }
    uint32 const fishSkill = player->GetSkillValue(SKILL_FISHING);
    uint8 const level = player->GetLevel();
    Region const here = GetRegion(player);
    float const minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    float const floorChance = sFarming.SourceFloor(item, player->GetTeamId(), minChance);

    std::unordered_map<uint32, float> validSchools;
    uint16 lowestNeed = 0;
    for (auto const& [goEntry, yield] : sFarming.FarmSchoolYields(item))
    {
        if (yield < floorChance)
            continue;
        uint16 const req = sFarming.SchoolFishSkill(goEntry);
        if (!req)
            continue;
        if (!lowestNeed || req < lowestNeed)
            lowestNeed = req;
        if (fishSkill >= req)
            validSchools[goEntry] = yield;
    }

    std::unordered_map<uint32, float> validAreas;
    std::unordered_set<uint32> validZones;
    for (auto const& [areaOrZone, yield] : sFarming.FishZoneYields(item))
    {
        if (yield < floorChance)
            continue;
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaOrZone);
        if (!area || (area->mapid != 0 && area->mapid != 1 && area->mapid != 530 && area->mapid != 571))
            continue;
        uint32 const zone = area->zone ? area->zone : areaOrZone;
        if (sWorldIndex.IsRegionBeyondCap(GetRegion(area->mapid, zone)))
            continue;
        uint16 const req = Farming::FishSkillOfArea(areaOrZone, area->zone);
        if (!lowestNeed || req < lowestNeed)
            lowestNeed = req;
        if (fishSkill < req)
            continue;
        ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
        if (zt && zt->minLevel > level)
            continue;
        validAreas[areaOrZone] = yield;
        validZones.insert(zone);
    }

    if (validSchools.empty() && validAreas.empty())
    {
        if (lowestNeed && fishSkill < lowestNeed)
            reason = Acore::StringFormat("{} needs Fishing {} (it has {}; professions are not taught for farm orders)",
                bot.name, uint32(lowestNeed), fishSkill);
        else
            reason = "no safe fishing water or school of it fits its level and skill";
        return false;
    }

    // Separate multiple guild workers across different schools/spots.
    std::vector<SpawnPoint> otherFishSpots;
    for (auto const& [otherGuid, otherBot] : guild.bots)
    {
        if (otherGuid == bot.guid)
            continue;
        if (BotRuntime const* ort = GetRuntime(otherGuid); ort && ort->task.hasSpot && ort->task.spot.mapId == player->GetMapId() &&
            (ort->task.kind == TaskKind::Fish || (ort->task.kind == TaskKind::Travel && ort->task.fishTrip)))
            otherFishSpots.push_back(ort->task.spot);
    }
    auto nearOther = [&](SpawnPoint const& sp) -> bool
    {
        for (SpawnPoint const& o : otherFishSpots)
            if (std::hypot(o.x - sp.x, o.y - sp.y) <= 45.0f)
                return true;
        return false;
    };

    auto startFish = [&](SpawnPoint const& spot, std::string const& targetName, bool isSchool, bool haveStand, float orient) -> bool
    {
        float const dist = Dist2d(player, spot);
        std::string const zone = GetAreaName(sWorldIndex.GetSpawnZone(spot));
        if (!haveStand && dist > 140.0f)
        {
            BotTask trip;
            trip.kind = TaskKind::Travel;
            trip.gatherRound = true;
            trip.fishTrip = true;
            trip.fishNear = spot.gameObject || isSchool;
            trip.fishSchool = isSchool;
            trip.farmItem = item;
            trip.farmGuildOrder = guildOrderId;
            trip.hasSpot = true;
            trip.spot = spot;
            trip.targetName = targetName;
            StartTask(player, rt, trip);
            LOG_INFO(ActivityLog, "activity: {} (level {}) farms {} by fishing: travels to {} in {} ({:.0f} yd away, Fishing {}{})",
                bot.name, uint32(level), itemName, targetName, zone.empty() ? "the open world" : zone, dist,
                player->GetPureSkillValue(SKILL_FISHING),
                guildOrderId ? Acore::StringFormat("; guild farm order #{}", guildOrderId) : std::string());
            rt.why = Acore::StringFormat("{} {}: travelling to {} to fish", guildOrder ? "Guild farm" : "Farming",
                itemName, targetName);
            return true;
        }
        BotTask task;
        task.kind = TaskKind::Fish;
        task.hasSpot = true;
        task.spot = spot;
        task.targetName = targetName;
        task.farmItem = item;
        task.fishItem = item;
        task.fishSchool = isSchool;
        task.farmGuildOrder = guildOrderId;
        task.fishStand = haveStand;
        task.fishOrientation = orient;
        StartTask(player, rt, task);
        LOG_INFO(ActivityLog, "activity: {} (level {}) farms {} by fishing at {} in {} (Fishing {}{})",
            bot.name, uint32(level), itemName, targetName, zone.empty() ? "the open world" : zone,
            player->GetPureSkillValue(SKILL_FISHING),
            guildOrderId ? Acore::StringFormat("; guild farm order #{}", guildOrderId) : std::string());
        rt.why = Acore::StringFormat("{} {}: fishing at {}", guildOrder ? "Guild farm" : "Farming", itemName, targetName);
        return true;
    };

    // 1. Prefer live fishing schools that hold the item (100 % catch rate + high school drop chance, e.g. Stonescale Eel Swarm).
    if (!validSchools.empty())
    {
        struct SchoolCand
        {
            float score = 0.0f;
            SpawnPoint const* pool = nullptr;
        };
        std::vector<SchoolCand> cands;
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(player->GetMapId()))
        {
            auto sItr = validSchools.find(pool.entry);
            if (sItr == validSchools.end())
                continue;
            if (sWorldIndex.GetSpawnRegion(pool) != here)
                continue;
            if (rt.IsAvoided(pool) || rt.IsInAvoidedArea(pool.mapId, pool.x, pool.y, level))
                continue;
            if (IsSpawnDown(player, pool))
                continue;
            uint32 const zone = sWorldIndex.GetSpawnZone(pool);
            uint32 const area = sWorldIndex.GetSpawnArea(pool);
            if (fishSkill < Farming::FishSkillOfArea(area, zone))
                continue;
            ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
            if (zt && zt->minLevel > level)
                continue;
            float const dist = Dist2d(player, pool);
            float const score = (dist + 300.0f) / std::sqrt(std::clamp(sItr->second, 0.05f, 5.0f)) + (nearOther(pool) ? 3000.0f : 0.0f);
            cands.push_back({ score, &pool });
        }
        std::sort(cands.begin(), cands.end(), [](SchoolCand const& a, SchoolCand const& b) { return a.score < b.score; });
        std::size_t const looked = std::min<std::size_t>(cands.size(), 30);
        for (std::size_t i = 0; i < looked; ++i)
        {
            SpawnPoint const& pool = *cands[i].pool;
            if (!Risk::JudgeSpot(player, rt, pool).usable || !Fishing::IsQuietWater(player, pool))
                continue;
            GameObjectTemplate const* goInfo = sObjectMgr->GetGameObjectTemplate(pool.entry);
            std::string const label = goInfo ? goInfo->name : std::string("a school of fish");
            return startFish(pool, label, true, false, 0.0f);
        }
    }

    // 2. Open water in a matching zone/area on the current landmass.
    if (!validAreas.empty())
    {
        auto areaMatches = [&](uint32 areaId, uint32 zoneId) -> bool
        {
            return validAreas.count(areaId) > 0 || validAreas.count(zoneId) > 0;
        };
        // Already in a matching zone/area: fish at quiet water nearby.
        if (areaMatches(player->GetAreaId(), player->GetZoneId()) &&
            Fishing::CatchChance(player, player->GetZoneId(), player->GetAreaId()) >= 25)
        {
            SpawnPoint stand;
            float orient = 0.0f;
            if (Fishing::FindShore(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), 100.0f, stand, orient) &&
                !rt.IsInAvoidedArea(stand.mapId, stand.x, stand.y, level) && Fishing::IsQuietWater(player, stand))
                return startFish(stand, GetAreaName(player->GetZoneId()), false, true, orient);
        }

        // Any fishing pool in a matching zone marks deep, fishable water.
        std::vector<std::pair<float, SpawnPoint const*>> waterSpots;
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(player->GetMapId()))
        {
            if (sWorldIndex.GetSpawnRegion(pool) != here)
                continue;
            if (rt.IsAvoided(pool) || rt.IsInAvoidedArea(pool.mapId, pool.x, pool.y, level))
                continue;
            uint32 const zone = sWorldIndex.GetSpawnZone(pool);
            uint32 const area = sWorldIndex.GetSpawnArea(pool);
            if (!areaMatches(area, zone) || Fishing::CatchChance(player, zone, area) < 25)
                continue;
            float const yield = validAreas.count(area) ? validAreas[area] : validAreas[zone];
            float const score = (Dist2d(player, pool) + 300.0f) / std::sqrt(std::clamp(yield, 0.05f, 5.0f));
            waterSpots.emplace_back(score, &pool);
        }
        std::sort(waterSpots.begin(), waterSpots.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        std::size_t const looked = std::min<std::size_t>(waterSpots.size(), 30);
        for (std::size_t i = 0; i < looked; ++i)
        {
            SpawnPoint const& pool = *waterSpots[i].second;
            if (!Risk::JudgeSpot(player, rt, pool).usable || !Fishing::IsQuietWater(player, pool))
                continue;
            std::string const zName = GetAreaName(sWorldIndex.GetSpawnZone(pool));
            return startFish(pool, zName.empty() ? "the water" : ("the water in " + zName), false, false, 0.0f);
        }

        // Fallback: shore near an inn, flight master or zone hub in a matching zone.
        for (uint32 zone : validZones)
        {
            ZoneHub const* hub = sWorldIndex.GetHub(zone, player->GetTeamId());
            if (!hub || hub->mapId != player->GetMapId())
                continue;
            SpawnPoint spot;
            spot.mapId = uint16(hub->mapId);
            spot.x = hub->x;
            spot.y = hub->y;
            spot.z = hub->z;
            if (sWorldIndex.GetSpawnRegion(spot) != here || rt.IsInAvoidedArea(spot.mapId, spot.x, spot.y, level))
                continue;
            if (!Risk::JudgeSpot(player, rt, spot).usable)
                continue;
            std::string const zName = GetAreaName(zone);
            return startFish(spot, zName.empty() ? "the water" : ("the water in " + zName), false, false, 0.0f);
        }
    }

    // 3. Cross-continent voyage to a matching school or open-water zone on another landmass within the level cap.
    constexpr uint32 OpenMaps[] = { 0, 1, 530, 571 };
    for (uint32 mapId : OpenMaps)
    {
        if (sWorldIndex.IsRegionBeyondCap(GetRegion(mapId, 0)))
            continue;
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(mapId))
        {
            Region const targetRegion = sWorldIndex.GetSpawnRegion(pool);
            if (targetRegion == Region::None || targetRegion == here || sWorldIndex.IsRegionBeyondCap(targetRegion))
                continue;
            uint32 const zone = sWorldIndex.GetSpawnZone(pool);
            uint32 const area = sWorldIndex.GetSpawnArea(pool);
            bool const matchSchool = validSchools.count(pool.entry) && fishSkill >= Farming::FishSkillOfArea(area, zone);
            bool const matchArea = validAreas.count(area) || validAreas.count(zone);
            if (!matchSchool && !matchArea)
                continue;
            ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
            if (zt && zt->minLevel > level)
                continue;
            if (TravelLink const* link = CrossingTowards(player, rt, here, targetRegion, pool.mapId, pool.x, pool.y, pool.z, 0, 0, true))
            {
                LOG_INFO(ActivityLog, "activity: {} (level {}) farms {} by fishing: travelling from {} to {} ({} from {} to {})",
                    bot.name, uint32(level), itemName, ToString(here), ToString(targetRegion), link->name, link->fromName, link->toName);
                StartVoyage(player, rt, *link);
                rt.task.farmItem = item;
                rt.task.fishTrip = true;
                rt.task.farmGuildOrder = guildOrderId;
                rt.why = Acore::StringFormat("{} {}: travelling to {} to fish ({})", guildOrder ? "Guild farm" : "Farming",
                    itemName, ToString(targetRegion), link->name);
                return true;
            }
            break;
        }
    }

    reason = "no safe fishing water or school of it is currently reachable";
    return false;
}

bool OrderService::StepFishing(GuildAdventure::AdventureGuild& /*guild*/, GuildBot& bot, Player* player, BotRuntime& rt)
{
    BotTask& task = rt.task;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    uint32 const spell = Fishing::SpellOf(player);
    if (!spell)
    {
        ClearTask(rt, 0, "no fishing spell");
        RestoreWeapon(player, rt);
        return false;
    }
    // What it is here for: the fish of a quest, a farm order (FA-4), or its skill.
    Quest const* quest = task.questId ? sObjectMgr->GetQuestTemplate(task.questId) : nullptr;
    if (task.questId)
    {
        bool open = false;
        if (quest && player->GetQuestStatus(task.questId) == QUEST_STATUS_INCOMPLETE)
            for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                if (quest->RequiredItemId[i] == task.fishItem && player->GetItemCount(task.fishItem) < quest->RequiredItemCount[i])
                    open = true;
        if (!open)
        {
            ClearTask(rt, 0, "objective done");
            RestoreWeapon(player, rt);
            return false;
        }
    }
    else if (task.farmItem)
    {
        if (task.farmGuildOrder)
        {
            GuildFarmOrder const* gfo = sFarming.FindOrder(task.farmGuildOrder);
            if (!gfo || (gfo->targetStock && gfo->progress >= gfo->targetStock))
            {
                ClearTask(rt, 0, "guild farm target reached");
                RestoreWeapon(player, rt);
                return false;
            }
        }
        else if (bot.order.type == OrderType::Farm && bot.order.farmTarget)
        {
            uint32 const owner = sStorageService.GetStorageOwnerOf(player);
            uint32 const stock = (owner ? sStorageService.GetStoredOfEntry(owner, task.farmItem) : 0) + player->GetItemCount(task.farmItem);
            if (stock >= bot.order.farmTarget)
            {
                ClearTask(rt, 0, "farm target reached");
                RestoreWeapon(player, rt);
                return false;
            }
        }
        // When fishing a specific school, stop as soon as it despawns (no channel running) so PlanFarm picks the next school.
        if (task.fishSchool && task.fishStand && !player->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        {
            GameObject* school = Fishing::FindLiveSchool(player, task.spot, 35.0f);
            if (!school)
            {
                LOG_INFO(ActivityLog, "activity: {} finished fishing {} (school despawned after {} catches in {} casts)",
                    bot.name, task.targetName, task.fishCaught, task.fishCasts);
                rt.Avoid(task.spot, 5 * MINUTE * IN_MILLISECONDS);
                ClearTask(rt, 0, "school fished out");
                RestoreWeapon(player, rt);
                return false;
            }
            task.fishOrientation = std::atan2(school->GetPositionY() - player->GetPositionY(),
                school->GetPositionX() - player->GetPositionX());
        }
    }
    else if (task.fishCasts >= (task.fishCastLimit ? task.fishCastLimit : SkillCasts) || !Professions::HasWork(bot, player, SKILL_FISHING))
    {
        ClearTask(rt, 0, "fished");
        RestoreWeapon(player, rt);
        return false;
    }
    if (now - task.startedAt > FishMaxMs || player->GetFreeInventorySpace() < 2)
    {
        if (task.questId && task.hasSpot)
            rt.Avoid(task.spot, PlaceGapMs);
        ClearTask(rt, 0, player->GetFreeInventorySpace() < 2 ? "bags full" : "fishing time over");
        RestoreWeapon(player, rt);
        return false;
    }
    // Attacked: its weapon back into its hand; the fight is playerbots'.
    if (player->IsInCombat())
    {
        RestoreWeapon(player, rt);
        return true;
    }

    // The spot on the shore, once the bot is near the place.
    float const distance = Dist2d(player, task.spot);
    if (!task.fishStand)
    {
        if (distance > ShoreReach / 2.0f)
        {
            if (UpdateStuck(player, rt, task.spot.x, task.spot.y))
            {
                rt.Avoid(task.spot, PlaceGapMs);
                rt.AddAvoidArea(task.spot.mapId, task.spot.x, task.spot.y, 255, PlaceGapMs, false);
                ClearTask(rt, 5 * IN_MILLISECONDS, "water not reached");
                return false;
            }
            WalkTo(player, rt, task.spot.mapId, task.spot.x, task.spot.y, task.spot.z);
            SpawnPoint const place = task.spot;
            if (LeaveDangerousWalk(bot, player, rt, sBotSettings.Get(player, Setting::WalksMaxLevelsAbove), true))
            {
                // (The place, not only its spawn: several schools of fish share one spot.)
                rt.AddAvoidArea(place.mapId, place.x, place.y, 255, PlaceGapMs, false);
                return false;
            }
            return true;
        }
        SpawnPoint stand;
        float orientation = 0.0f;
        SpawnPoint const place = task.spot;
        bool shoreFound = false;
        if (task.fishSchool)
        {
            GameObject* school = Fishing::FindLiveSchool(player, place, 55.0f);
            if (!school)
            {
                LOG_INFO(ActivityLog, "activity: {} reached {} at ({:.0f}, {:.0f}) map {}, but the school is gone",
                    bot.name, task.targetName, place.x, place.y, uint32(place.mapId));
                rt.Avoid(place, 5 * MINUTE * IN_MILLISECONDS);
                ClearTask(rt, 0, "school gone");
                return false;
            }
            shoreFound = Fishing::FindShoreForSchool(player, school, stand, orientation);
        }
        if (!shoreFound)
            shoreFound = Fishing::FindShore(player, place.x, place.y, player->GetPositionZ(), ShoreReach, stand, orientation);
        if (!shoreFound)
        {
            LOG_INFO(ActivityLog, "activity: {} finds no spot to fish from at ({:.0f}, {:.0f}) map {}", bot.name, place.x, place.y,
                uint32(place.mapId));
            rt.Avoid(place, PlaceGapMs);
            rt.AddAvoidArea(place.mapId, place.x, place.y, 255, PlaceGapMs, false);
            ClearTask(rt, 5 * IN_MILLISECONDS, "no spot at the water");
            return false;
        }
        // Not among hostile creatures, whatever their level: it stands there for minutes.
        if (!Fishing::IsQuietWater(player, stand))
        {
            LOG_INFO(ActivityLog, "activity: {} does not fish at ({:.0f}, {:.0f}) map {}: hostile creatures live at that water", bot.name,
                stand.x, stand.y, uint32(stand.mapId));
            rt.Avoid(place, PlaceGapMs);
            rt.AddAvoidArea(place.mapId, place.x, place.y, 255, PlaceGapMs, false);
            ClearTask(rt, 5 * IN_MILLISECONDS, "hostile creatures at the water");
            return false;
        }
        task.spot = stand;
        task.fishOrientation = orientation;
        task.fishStand = true;
        task.walkX = task.walkY = 0.0f;
        rt.stuckSince = 0;
        return true;
    }
    if (distance > StandDistance && !player->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
    {
        if (UpdateStuck(player, rt, task.spot.x, task.spot.y))
        {
            rt.AddAvoidArea(task.spot.mapId, task.spot.x, task.spot.y, 255, PlaceGapMs, false);
            ClearTask(rt, 5 * IN_MILLISECONDS, "spot at the water not reached");
            return false;
        }
        // The last yards to the spot on the shore are the planner's own point movement along the core's path, and a spot
        // the path finder has no whole way to from here is no spot: set aside at once. (NewRpg's walk did not set off from
        // the water below a bank: a priest stood more than two minutes 12 yd from its spot, in the water, until the stuck
        // rule ended the task.)
        if (!task.standChecked)
        {
            task.standChecked = true;
            if (!WalkReaches(player, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), task.spot.x, task.spot.y,
                task.spot.z))
            {
                LOG_INFO(ActivityLog, "activity: {} finds no way from ({:.0f}, {:.0f}, {:.0f}) to its spot at the water at ({:.0f}, {:.0f}, "
                    "{:.0f}): the place is set aside", bot.name, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
                    task.spot.x, task.spot.y, task.spot.z);
                rt.AddAvoidArea(task.spot.mapId, task.spot.x, task.spot.y, 255, PlaceGapMs, false);
                ClearTask(rt, 5 * IN_MILLISECONDS, "no way to the spot at the water");
                return false;
            }
        }
        // When GroundGuard refused a straight MovePoint step (setting task.ownSteps), or the shore spot sits across
        // a slope/height drop, behind a wall (F-60: Darnassus Temple Gardens), or more than a few yards away, let
        // WalkTo drive the validated navmesh/ownSteps path instead of re-issuing MovePoint every 3 s until stuck_timeout.
        bool const wallBlocked = distance <= 12.0f &&
            !player->GetMap()->isInLineOfSight(player->GetPositionX(), player->GetPositionY(), player->GetPositionZ() + 1.5f,
                task.spot.x, task.spot.y, task.spot.z + 1.5f, player->GetPhaseMask(), LINEOFSIGHT_CHECK_VMAP,
                VMAP::ModelIgnoreFlags::M2);
        if (wallBlocked)
            task.ownSteps = true;
        if (task.ownSteps || distance > 12.0f || std::fabs(player->GetPositionZ() - task.spot.z) > 4.0f)
        {
            WalkTo(player, rt, task.spot.mapId, task.spot.x, task.spot.y, task.spot.z);
            return true;
        }
        if (now - task.lastAssert >= 3 * IN_MILLISECONDS)
        {
            BotDriver::Rest(player);
            player->GetMotionMaster()->MovePoint(0, task.spot.x, task.spot.y, task.spot.z);
            task.lastAssert = now;
        }
        return true;
    }

    // At the water: stand, the pole in hand, face the water, cast; take the catch when the bobber splashes.
    if (!task.nearSince)
    {
        task.nearSince = now;
        rt.stuckSince = 0;
    }
    PauseStuck(rt);
    if (BotDriver::GetRpgState(player) != RpgState::Rest)
        BotDriver::Rest(player);
    if (player->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
    {
        GameObject* bobber = player->GetGameObject(spell);
        if (bobber && bobber->getLootState() == GO_READY)
        {
            bobber->Use(player);
            // Open water opens loot on the bobber itself; a fishing school (GAMEOBJECT_TYPE_FISHINGHOLE) opens loot
            // on the school gameobject (GameObject.cpp:1912 -> fishingHole->Use(player) -> SendLoot(fishingHole)).
            ObjectGuid const lootGuid = player->GetLootGUID();
            if (!lootGuid.IsEmpty())
            {
                GameObject* lootObj = (lootGuid == bobber->GetGUID()) ? bobber : ObjectAccessor::GetGameObject(*player, lootGuid);
                if (lootObj && TakeCatch(player, lootObj))
                    ++task.fishCaught;
                player->GetSession()->DoLootRelease(lootGuid);
            }
        }
        return true;
    }
    if (now - task.fishCastAt < CastGapMs || player->IsNonMeleeSpellCast(false) ||
        player->HasUnitState(UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED | UNIT_STATE_FLEEING))
        return true;
    if (player->isMoving())
    {
        player->GetMotionMaster()->Clear(false);
        player->StopMoving();
        return true;
    }
    // Nobody fishes from the saddle, nor in an animal form: a bot of level 20 and more rides to the water, and every
    // cast failed "not while mounted" (cast result 64, on the live server and for both test anglers).
    if (player->IsMounted())
    {
        player->Dismount();
        player->RemoveAurasByType(SPELL_AURA_MOUNTED);
    }
    if (player->GetShapeshiftForm() != FORM_NONE && (player->getClass() == CLASS_DRUID || player->GetShapeshiftForm() == FORM_GHOSTWOLF))
        player->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    // Choose only between casts. CanEquipItem rejects swaps while channeling, even for a usable pole.
    Item* pole = Fishing::FindPole(player);
    if (!pole)
    {
        // A bot may own only poles above its skill. Check the basic pole before granting one, too.
        constexpr uint32 BasicPole = 6256;
        uint16 dest = 0;
        if (player->CanEquipNewItem(EQUIPMENT_SLOT_MAINHAND, dest, BasicPole, true) == EQUIP_ERR_OK &&
            player->AddItem(BasicPole, 1))
        {
            LOG_INFO(ActivityLog, "activity: {} got a fishing pole for its trip", bot.name);
            pole = Fishing::FindPole(player);
        }
    }
    if (!pole || !pole->IsEquipped())
    {
        if (pole && EquipPole(player, rt, pole))
            return true;
        ClearTask(rt, 5 * IN_MILLISECONDS, "cannot equip a fishing pole");
        RestoreWeapon(player, rt);
        return false;
    }
    player->SetFacingTo(task.fishOrientation);
    task.fishCastAt = now;
    if (SpellCastResult const result = player->CastSpell(player, spell, false); result != SPELL_CAST_OK)
    {
        if (++task.fishFailed >= MaxFailedCasts)
        {
            LOG_INFO(ActivityLog, "activity: {} cannot cast its line at ({:.0f}, {:.0f}) map {} (spell {}, cast result {}, pole in hand {})",
                bot.name, task.spot.x, task.spot.y, uint32(task.spot.mapId), spell, uint32(result),
                Fishing::IsPole(player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND)) ? "yes" : "no");
            rt.AddAvoidArea(task.spot.mapId, task.spot.x, task.spot.y, 255, PlaceGapMs, false);
            ClearTask(rt, 5 * IN_MILLISECONDS, "cannot fish here");
            RestoreWeapon(player, rt);
            return false;
        }
        return true;
    }
    task.fishFailed = 0;
    ++task.fishCasts;
    if (task.questId)
        rt.why = Acore::StringFormat("Fishing for \"{}\" ({} of {} casts caught something)", quest ? quest->GetTitle() : "a quest",
            task.fishCaught, task.fishCasts);
    else if (task.farmItem)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(task.farmItem);
        rt.why = Acore::StringFormat("{} {}: fishing at {} ({} caught, {} casts)",
            task.farmGuildOrder ? "Guild farm" : "Farming",
            proto ? proto->Name1 : Acore::StringFormat("item {}", task.farmItem),
            task.targetName, task.fishCaught, task.fishCasts);
    }
    else
        rt.why = Acore::StringFormat("Profession mode: fishing (Fishing {} of {}, cast {} of {})",
            player->GetPureSkillValue(SKILL_FISHING), player->GetPureMaxSkillValue(SKILL_FISHING), task.fishCasts, SkillCasts);
    return true;
}
