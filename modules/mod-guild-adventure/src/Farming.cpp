/*
 * Farming: where an item can be farmed or bought, plus guild-wide farm orders (Farming.h, docs/orders.md "Farm orders").
 */

#include "Farming.h"
#include "BotSettings.h"
#include "ClassicOnyxia.h"
#include "ClassicNaxx.h"
#include "CraftOrders.h"
#include "Creature.h"
#include "CreatureData.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "Fishing.h"
#include "GadvProtocol.h"
#include "GameTime.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "GuildEvents.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "LootService.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "OrderService.h"
#include "Player.h"
#include "Professions.h"
#include "RiskModel.h"
#include "Squads.h"
#include "StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <sstream>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    // The open-world maps bots hunt on.
    constexpr uint32 OpenWorldMaps[] = { 0, 1, 530, 571 };
    // Reference tables roll on reference tables; deeper than this nothing in the world database goes.
    constexpr uint8 MaxReferenceDepth = 4;
    // A ground farther than this on another land mass is not walked to (as for the profession mode's places).
    constexpr float SameLandMassDistance = 2500.0f;
    // What a bot kills at one ground before the first creatures are back: more spawns than this add nothing.
    constexpr float UsefulSpawns = 12.0f;
    // A ground this far away is worth half of one next to the bot.
    constexpr float HalfValueDistance = 3000.0f;
    // The risk model judges at most this many grounds per look (best first).
    constexpr std::size_t MaxJudged = 12;
    // Faction templates of a player of each side (human, orc), for questions without a character at hand.
    constexpr uint32 AllianceFactionTemplate = 1;
    constexpr uint32 HordeFactionTemplate = 2;
    // Guild farm order scheduling cadence per guild.
    constexpr uint32 GuildFarmTickMs = 3 * IN_MILLISECONDS;
    // Solo bot farming an elite requires at least this many levels above the elite.
    constexpr int32 SoloEliteMarginMin = 10;

    // The highest level of an ordinary creature a bot of this level farms (Farm.LevelsBelow below it). No bot is ever
    // above the level cap, so at the cap the margin shrinks to what the cap leaves: creatures up to the cap's own
    // level count there (the risk model still judges every ground). Without that, an item only creatures of level 57
    // and above drop wanted a bot of level 61 at a cap of 60.
    int32 NormalFarmLimit(int32 level, int32 margin)
    {
        int32 const cap = int32(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
        return level >= cap ? std::max(level - margin, cap) : level - margin;
    }
    // Worker choice of guild farm orders: a source on another map counts this many yards away.
    constexpr float OtherMapSourceYards = 20000.0f;
    // SourceDistance of a bot for an item is kept this long (the worker choice asks every 3 s while an order waits).
    constexpr uint32 SourceDistanceCacheMs = MINUTE * IN_MILLISECONDS;
    // A worker that gave an order back is not taken for it again for this long.
    constexpr uint32 WorkerBarMs = 30 * MINUTE * IN_MILLISECONDS;
    // After a give-back the order waits this long before it takes the next free bot; after GiveBacksBeforePause
    // give-backs without progress the long pause (each picked bot would only find the same nothing).
    constexpr uint32 PickPauseShortMs = MINUTE * IN_MILLISECONDS;
    constexpr uint32 PickPauseLongMs = 15 * MINUTE * IN_MILLISECONDS;
    constexpr uint8 GiveBacksBeforePause = 3;
    // A bot that takes the same guild farm order again within this time gets no second event (FA-1).
    constexpr uint32 StartEventQuietMs = 10 * MINUTE * IN_MILLISECONDS;
    // "Nothing to farm" event for a guild farm order without eligible workers: at most once per order in this time (FA-1).
    constexpr uint32 NothingEventQuietMs = 30 * MINUTE * IN_MILLISECONDS;
    // Nominal hourly rates used to compare sources of an item (FA-2, shown by ".ga admin farm"):
    // open-world normal kills/hr, elite-group kills/hr, open-water catches/hr (at ~80 % catch chance),
    // school catches/hr (capped by pool occupancy), and gathering nodes/hr (capped by pool occupancy).
    constexpr float KillsPerHourNormal = 75.0f;
    constexpr float KillsPerHourElite = 30.0f;
    constexpr float OpenWaterCatchesPerHour = 120.0f;
    constexpr float SchoolCatchesPerHourMax = 60.0f;
    constexpr float NodesPerHourMax = 30.0f;

    float NodeGathersPerHour(float activeSpawns)
    {
        if (activeSpawns <= 0.0f)
            return 0.0f;
        // A rare pooled herb (Black Lotus: 3-4 active across the world) gives a few gathers/hr;
        // dense veins/herbs (60+ active) saturate the travel-and-gather rate around 30/hr.
        return std::clamp(activeSpawns * 0.5f, 1.0f, NodesPerHourMax);
    }

    float SchoolCatchesPerHour(float activeSchools)
    {
        if (activeSchools <= 0.0f)
            return 0.0f;
        // Each school gives ~3-4 catches before despawning; scaled by active schools in the world.
        return std::clamp(activeSchools * 4.0f, 4.0f, SchoolCatchesPerHourMax);
    }

    bool IsCapValidOpenWorldArea(uint32 areaOrZone, uint32* outZone = nullptr)
    {
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaOrZone);
        if (!area)
            return false;
        if (std::find(std::begin(OpenWorldMaps), std::end(OpenWorldMaps), area->mapid) == std::end(OpenWorldMaps))
            return false;
        uint32 const zone = area->zone ? area->zone : areaOrZone;
        if (sWorldIndex.IsRegionBeyondCap(GetRegion(area->mapid, zone)))
            return false;
        if (outZone)
            *outZone = zone;
        return true;
    }

    // A status note without the give-back pause's countdown ("... (next bot in 42 s)").
    std::string StableNote(std::string const& note)
    {
        std::size_t const at = note.find(" (next bot in ");
        return at == std::string::npos ? note : note.substr(0, at);
    }

    uint64 BarKey(uint32 orderId, ObjectGuid bot)
    {
        return (uint64(orderId) << 32) | uint64(bot.GetCounter());
    }

    bool IsAttackableBy(uint32 factionTemplateId, TeamId team)
    {
        FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(factionTemplateId);
        FactionTemplateEntry const* own = sFactionTemplateStore.LookupEntry(team == TEAM_HORDE ? HordeFactionTemplate : AllianceFactionTemplate);
        return faction && own && !faction->IsFriendlyTo(*own);
    }

    bool IsFriendlyVendorFor(uint32 factionTemplateId, TeamId team)
    {
        FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(factionTemplateId);
        FactionTemplateEntry const* own = sFactionTemplateStore.LookupEntry(team == TEAM_HORDE ? HordeFactionTemplate : AllianceFactionTemplate);
        return faction && own && !faction->IsHostileTo(*own);
    }

    bool CanSkinWithSkill(uint32 skill, uint8 level)
    {
        int32 const s = int32(skill);
        return s > 0 && (s < 100 ? (int32(level) - 10) * 10 : int32(level) * 5) <= s;
    }

    // The Fishing skill that catches something in an area at least one cast in four (Fishing::CatchChance's 25 %).
    uint16 FishSkillFor(uint32 areaId, uint32 zoneId)
    {
        int32 base = sObjectMgr->GetFishingBaseSkillLevel(areaId);
        if (!base && zoneId)
            base = sObjectMgr->GetFishingBaseSkillLevel(zoneId);
        int32 const noMiss = std::max(base, 0) + 95;
        return uint16(std::max<int32>(1, int32(std::ceil(float(noMiss) * 0.5f))));
    }

    float ConfMinChance()
    {
        return float(std::clamp(BotSettings::Default(Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    }

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    }

    int64 CellKey(float x, float y, float cell)
    {
        return (int64(std::floor(x / cell)) << 32) ^ (int64(std::floor(y / cell)) & 0xFFFFFFFFll);
    }

    std::string EncodeGuids(std::vector<ObjectGuid> const& guids)
    {
        std::string out;
        for (ObjectGuid const& g : guids)
        {
            if (!out.empty())
                out += ',';
            out += std::to_string(g.GetCounter());
        }
        return out;
    }

    std::vector<ObjectGuid> DecodeGuids(std::string const& text)
    {
        std::vector<ObjectGuid> out;
        std::stringstream ss(text);
        std::string part;
        while (std::getline(ss, part, ','))
        {
            if (part.empty())
                continue;
            uint32 const low = uint32(std::strtoul(part.c_str(), nullptr, 10));
            if (low)
            {
                ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(low);
                if (std::find(out.begin(), out.end(), guid) == out.end())
                    out.push_back(guid);
            }
        }
        return out;
    }

    // A spawn a bot may farm an item from, and the ground around it.
    struct Target
    {
        MobSpawn const* mob = nullptr;
        float yield = 0.0f;
        float distance = 0.0f; // from the bot (0 on another map)
        bool elite = false;
        bool skin = false;
        uint32 spawns = 0;     // targets within the radius, itself included
        float groundYield = 0.0f;
        float rank = 0.0f;
    };

    uint32 RankGrounds(std::vector<Target>& targets, float radius)
    {
        std::unordered_map<int64, std::vector<uint32>> grid;
        for (uint32 i = 0; i < targets.size(); ++i)
            grid[CellKey(targets[i].mob->spawn.x, targets[i].mob->spawn.y, radius)].push_back(i);
        uint32 biggest = 0;
        for (Target& target : targets)
        {
            SpawnPoint const& spot = target.mob->spawn;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                {
                    auto cell = grid.find(CellKey(spot.x + float(dx) * radius, spot.y + float(dy) * radius, radius));
                    if (cell == grid.end())
                        continue;
                    for (uint32 index : cell->second)
                    {
                        SpawnPoint const& other = targets[index].mob->spawn;
                        if (std::hypot(other.x - spot.x, other.y - spot.y) <= radius && std::fabs(other.z - spot.z) <= radius)
                        {
                            ++target.spawns;
                            target.groundYield += targets[index].yield;
                        }
                    }
                }
            biggest = std::max(biggest, target.spawns);
            float const useful = target.groundYield * std::min(1.0f, UsefulSpawns / float(target.spawns));
            target.rank = useful / (1.0f + target.distance / HalfValueDistance);
        }
        return biggest;
    }
}

Farming& Farming::Instance()
{
    static Farming instance;
    return instance;
}

void Farming::Load()
{
    uint32 const started = getMSTime();
    _creatureLoot.clear();
    _skinLoot.clear();
    _referenceLoot.clear();
    _lootsOfItem.clear();
    _skinLootsOfItem.clear();
    _refsOfItem.clear();
    _lootsOfRef.clear();
    _skinLootsOfRef.clear();
    _refsOfRef.clear();
    _creaturesOfLoot.clear();
    _creaturesOfSkinLoot.clear();
    _grindKinds.clear();
    _eliteKinds.clear();
    _vendorSources.clear();
    _yields.clear();
    _sourceSpots.clear();
    _sourceDistances.clear();
    _skinYields.clear();
    _searchableItems.clear();
    _objectLoot.clear();
    _fishLoot.clear();
    _itemLoot.clear();
    _spellLoot.clear();
    _objectLootsOfItem.clear();
    _objectLootsOfRef.clear();
    _fishLootsOfItem.clear();
    _fishLootsOfRef.clear();
    _itemLootsOfItem.clear();
    _itemLootsOfRef.clear();
    _spellLootsOfItem.clear();
    _spellLootsOfRef.clear();
    _nodeKinds.clear();
    _nodesOfLoot.clear();
    _schoolsOfLoot.clear();
    _schoolActiveSpawns.clear();
    _containersOfItemLoot.clear();
    _containersOfSpellLoot.clear();
    _nodeYields.clear();
    _schoolYields.clear();
    _farmSchoolYields.clear();
    _fishZoneYields.clear();
    _containerYields.clear();
    _farmYields.clear();
    _schoolFishSkill.clear();
    _dungeonIndexBuilt = false;
    _creatureDungeon.clear();
    _itemDungeonCache.clear();

    // The loot tables as the core rolls them in the open world (loot mode 1). A stray negative reference is skipped.
    auto load = [&](char const* table, std::unordered_map<uint32, LootTable>& store,
        std::unordered_map<uint32, std::vector<uint32>>& ofItem, std::unordered_map<uint32, std::vector<uint32>>& ofRef,
        bool searchable)
    {
        uint32 rows = 0;
        QueryResult result = WorldDatabase.Query("SELECT Entry, Item, Reference, Chance, QuestRequired, GroupId, MinCount, MaxCount "
            "FROM {} WHERE (LootMode & 1) <> 0", table);
        if (!result)
            return rows;
        do
        {
            Field* fields = result->Fetch();
            uint32 const id = fields[0].Get<uint32>();
            int32 const reference = fields[2].Get<int32>();
            if (reference < 0)
                continue;
            LootRow row;
            row.item = fields[1].Get<uint32>();
            row.reference = uint32(reference);
            row.chance = std::fabs(fields[3].Get<float>());
            row.quest = fields[4].Get<bool>();
            row.group = fields[5].Get<uint8>();
            row.minCount = fields[6].Get<uint8>();
            row.maxCount = fields[7].Get<uint8>();
            store[id].push_back(row);
            ++rows;
            if (row.reference)
                ofRef[row.reference].push_back(id);
            else if (!row.quest && row.item)
            {
                ofItem[row.item].push_back(id);
                if (searchable)
                    _searchableItems.insert(row.item);
            }
        } while (result->NextRow());
        return rows;
    };
    uint32 const creatureRows = load("creature_loot_template", _creatureLoot, _lootsOfItem, _lootsOfRef, true);
    uint32 const skinRows = load("skinning_loot_template", _skinLoot, _skinLootsOfItem, _skinLootsOfRef, true);
    uint32 const referenceRows = load("reference_loot_template", _referenceLoot, _refsOfItem, _refsOfRef, true);
    // Nodes, fishing waters, schools and containers: their items become searchable below, once their owners are known.
    uint32 const objectRows = load("gameobject_loot_template", _objectLoot, _objectLootsOfItem, _objectLootsOfRef, false);
    uint32 const fishRows = load("fishing_loot_template", _fishLoot, _fishLootsOfItem, _fishLootsOfRef, false);
    uint32 const itemRows = load("item_loot_template", _itemLoot, _itemLootsOfItem, _itemLootsOfRef, false);
    uint32 const spellRows = load("spell_loot_template", _spellLoot, _spellLootsOfItem, _spellLootsOfRef, false);

    for (auto const& [entry, cinfo] : *sObjectMgr->GetCreatureTemplates())
    {
        uint32 lootId = (entry == ClassicOnyxiaEntry && IsClassicOnyxiaActive()) ? ClassicOnyxiaLootId : cinfo.lootid;
        lootId = ClassicNaxxCreatureLootId(entry, lootId);
        if (lootId)
            _creaturesOfLoot[lootId].push_back(entry);
        if (cinfo.SkinLootId && cinfo.GetRequiredLootSkill() == SKILL_SKINNING)
            _creaturesOfSkinLoot[cinfo.SkinLootId].push_back(entry);
    }

    // Normal open-world creatures bots grind. (Not those of a continent beyond the level cap, as for the nodes below: at the
    // cap of 60 an order for Felweed or Fel Scales waited for a bot that could hunt in Outland.)
    for (uint32 mapId : OpenWorldMaps)
        for (MobSpawn const& mob : sWorldIndex.GetMobSpawns(mapId))
        {
            if (sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(mob.spawn)))
                continue;
            auto [itr, added] = _grindKinds.try_emplace(mob.spawn.entry);
            if (!added)
                continue;
            itr->second.minLevel = mob.minLevel;
            itr->second.maxLevel = mob.maxLevel;
            itr->second.factionTemplate = mob.factionTemplate;
            if (CreatureTemplate const* cinfo = sObjectMgr->GetCreatureTemplate(mob.spawn.entry))
                itr->second.name = cinfo->Name;
        }

    // Open-world elite creatures (no world bosses, no NPCs/guards, must have loot or skinning loot).
    for (uint32 mapId : OpenWorldMaps)
        for (MobSpawn const& mob : sWorldIndex.GetStrongSpawns(mapId))
        {
            if (mob.patrol || !mob.elite || sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(mob.spawn)))
                continue;
            CreatureTemplate const* cinfo = sObjectMgr->GetCreatureTemplate(mob.spawn.entry);
            if (!cinfo || cinfo->npcflag != 0)
                continue;
            if (cinfo->rank != CREATURE_ELITE_ELITE && cinfo->rank != CREATURE_ELITE_RAREELITE)
                continue;
            if (!cinfo->lootid && !(cinfo->SkinLootId && cinfo->GetRequiredLootSkill() == SKILL_SKINNING))
                continue;
            auto [itr, added] = _eliteKinds.try_emplace(mob.spawn.entry);
            if (!added)
                continue;
            itr->second.minLevel = mob.minLevel;
            itr->second.maxLevel = mob.maxLevel;
            itr->second.factionTemplate = mob.factionTemplate;
            itr->second.name = cinfo->Name;
        }

    // Open-world vendor items sold for gold (matching ShoppingList / guild storage rules).
    FactionTemplateEntry const* alliance = sFactionTemplateStore.LookupEntry(AllianceFactionTemplate);
    FactionTemplateEntry const* horde = sFactionTemplateStore.LookupEntry(HordeFactionTemplate);
    for (ServicePoint const& service : sWorldIndex.GetServices(ServiceType::Vendor))
    {
        VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(service.spawn.entry);
        if (!items || items->Empty() || sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(service.spawn)))
            continue;
        FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(service.factionTemplate);
        bool const forAlliance = faction && alliance && !faction->IsHostileTo(*alliance);
        bool const forHorde = faction && horde && !faction->IsHostileTo(*horde);
        if (!forAlliance && !forHorde)
            continue;
        for (uint32 i = 0; i < items->GetItemCount(); ++i)
        {
            VendorItem const* vendorItem = items->GetItem(i);
            if (!vendorItem || vendorItem->ExtendedCost)
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(vendorItem->item);
            if (!proto || proto->BuyPrice <= 0)
                continue;
            if (proto->Class == ITEM_CLASS_PROJECTILE || proto->Bonding == BIND_WHEN_PICKED_UP ||
                proto->Bonding == BIND_QUEST_ITEM || proto->Bonding == BIND_QUEST_ITEM1 ||
                StorageService::RefuseReason(proto))
                continue;
            VendorInfo& info = _vendorSources[proto->ItemId];
            if (!info.price)
            {
                info.price = uint32(std::max<int32>(proto->BuyPrice, 0));
                info.bundle = std::max<uint32>(1, proto->BuyCount);
            }
            info.alliance = info.alliance || forAlliance;
            info.horde = info.horde || forHorde;
            info.spawns.push_back({ service.spawn, service.factionTemplate, service.name, vendorItem->maxcount });
            _searchableItems.insert(proto->ItemId);
        }
    }

    // Pool occupancy for gameobjects (nodes and fishing schools, Risk #2): accounts for child pools and mother pools
    // so hourly yield estimates reflect how many veins/herbs/schools are concurrently spawned in the world.
    std::unordered_map<uint32, uint32> poolLimit;
    if (QueryResult res = WorldDatabase.Query("SELECT entry, max_limit FROM pool_template"))
        do
        {
            Field* f = res->Fetch();
            poolLimit[f[0].Get<uint32>()] = f[1].Get<uint32>();
        } while (res->NextRow());
    std::unordered_map<ObjectGuid::LowType, uint32> goPool;
    std::unordered_map<uint32, uint32> poolMembers;
    if (QueryResult res = WorldDatabase.Query("SELECT guid, pool_entry FROM pool_gameobject"))
        do
        {
            Field* f = res->Fetch();
            ObjectGuid::LowType const guid = f[0].Get<uint32>();
            uint32 const pool = f[1].Get<uint32>();
            goPool[guid] = pool;
            ++poolMembers[pool];
        } while (res->NextRow());
    std::unordered_map<uint32, uint32> motherPool;
    std::unordered_map<uint32, uint32> motherChildren;
    if (QueryResult res = WorldDatabase.Query("SELECT pool_id, mother_pool FROM pool_pool"))
        do
        {
            Field* f = res->Fetch();
            uint32 const child = f[0].Get<uint32>();
            uint32 const mother = f[1].Get<uint32>();
            motherPool[child] = mother;
            ++motherChildren[mother];
        } while (res->NextRow());
    auto poolOccupancy = [&](ObjectGuid::LowType spawnId) -> float
    {
        auto itr = goPool.find(spawnId);
        if (itr == goPool.end())
            return 1.0f;
        float occ = 1.0f;
        uint32 pool = itr->second;
        if (uint32 const lim = poolLimit[pool]; lim > 0)
            if (uint32 const cnt = poolMembers[pool]; cnt > lim)
                occ *= float(lim) / float(cnt);
        for (uint8 depth = 0; depth < 3; ++depth)
        {
            auto mItr = motherPool.find(pool);
            if (mItr == motherPool.end())
                break;
            uint32 const mother = mItr->second;
            if (uint32 const mLim = poolLimit[mother]; mLim > 0)
                if (uint32 const mCnt = motherChildren[mother]; mCnt > mLim)
                    occ *= float(mLim) / float(mCnt);
            pool = mother;
        }
        return occ;
    };

    // Gathering nodes (FA-3): every open-world vein and herb the profession index knows, by its loot.
    for (uint32 mapId : OpenWorldMaps)
        for (NodeSpawn const& node : sProfessions.GetNodeSpawns(mapId))
        {
            auto [itr, added] = _nodeKinds.try_emplace(node.spawn.entry);
            if (!sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(node.spawn)))
            {
                itr->second.withinCap = true;
                ++itr->second.totalSpawns;
                itr->second.activeSpawns += poolOccupancy(node.spawn.spawnId);
            }
            if (!added)
                continue;
            GameObjectTemplate const* goInfo = sObjectMgr->GetGameObjectTemplate(node.spawn.entry);
            uint32 const lootId = goInfo ? goInfo->GetLootId() : 0;
            itr->second.skill = node.skill;
            itr->second.required = std::max<uint16>(node.required, 1);
            itr->second.lootId = lootId;
            if (lootId)
                _nodesOfLoot[lootId].push_back(node.spawn.entry);
        }
    // Schools of fish (FA-4): a fishing hole rolls its own gameobject loot.
    std::unordered_set<uint32> schoolKinds;
    for (uint32 mapId : OpenWorldMaps)
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(mapId))
        {
            if (!sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(pool)))
                _schoolActiveSpawns[pool.entry] += poolOccupancy(pool.spawnId);
            if (!schoolKinds.insert(pool.entry).second)
                continue;
            GameObjectTemplate const* goInfo = sObjectMgr->GetGameObjectTemplate(pool.entry);
            if (uint32 const lootId = goInfo ? goInfo->GetLootId() : 0)
                _schoolsOfLoot[lootId].push_back(pool.entry);
        }
    // What a node or a school holds can be farmed; open-water fish too (fishing_loot_template by zone).
    auto searchableFrom = [&](std::unordered_map<uint32, std::vector<uint32>> const& ownersOfLoot)
    {
        for (auto const& [item, loots] : _objectLootsOfItem)
            for (uint32 loot : loots)
                if (ownersOfLoot.count(loot))
                {
                    _searchableItems.insert(item);
                    break;
                }
    };
    searchableFrom(_nodesOfLoot);
    searchableFrom(_schoolsOfLoot);
    for (auto const& [item, zones] : sProfessions.GetAllFishZones())
        if (!zones.empty())
            _searchableItems.insert(item);
    for (auto const& [item, loots] : _fishLootsOfItem)
        if (!loots.empty())
            _searchableItems.insert(item);

    // Containers (FA-5): an item that opens with its own loot or a clam's use spell. Lockboxes stay out (a rogue
    // opens them, docs/storage.md "Containers"). Counts when an open-world creature drops it OR it is fished (open
    // water or a fishing school such as Wreckage/Debris).
    uint32 containers = 0;
    for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
    {
        LootService::ContainerKind const kind = LootService::ContainerKindOf(&proto);
        if (kind == LootService::ContainerKind::Loot)
            _containersOfItemLoot[entry].push_back(entry);
        else if (kind == LootService::ContainerKind::Spell)
            _containersOfSpellLoot[uint32(proto.Spells[0].SpellId)].push_back(entry);
        else
            continue;
        bool obtainable = false;
        for (auto const& [creature, yield] : Yields(entry))
            if (yield > 0.0f && (_grindKinds.count(creature) || _eliteKinds.count(creature)))
            {
                obtainable = true;
                break;
            }
        if (!obtainable && !SchoolYields(entry).empty())
            obtainable = true;
        if (!obtainable && !sProfessions.GetFishZones(entry).empty())
            obtainable = true;
        if (!obtainable)
            continue;
        ++containers;
        LootTable const* table = nullptr;
        if (kind == LootService::ContainerKind::Loot)
        {
            if (auto own = _itemLoot.find(entry); own != _itemLoot.end())
                table = &own->second;
        }
        else if (auto own = _spellLoot.find(uint32(proto.Spells[0].SpellId)); own != _spellLoot.end())
            table = &own->second;
        if (table)
            for (LootRow const& row : *table)
                if (!row.reference && !row.quest && row.item)
                    _searchableItems.insert(row.item);
    }

    LOG_INFO("module", "mod-guild-adventure: farming: {} creature loot rows, {} skinning rows, {} reference rows, {} object rows, "
        "{} fishing rows, {} item rows, {} spell rows, {} searchable items, {} normal kinds, {} elite kinds, {} vendor items, "
        "{} kinds of node, {} kinds of school, {} obtainable containers ({} ms)", creatureRows, skinRows, referenceRows,
        objectRows, fishRows, itemRows, spellRows, _searchableItems.size(), _grindKinds.size(), _eliteKinds.size(),
        _vendorSources.size(), _nodeKinds.size(), schoolKinds.size(), containers, GetMSTimeDiffToNow(started));
}

void Farming::LoadOrders()
{
    for (auto& [owner, orders] : _guildOrders)
        for (GuildFarmOrder const& order : orders)
            sSquadService.ClearFarmOrder(order.id);
    _guildOrders.clear();
    _nextOrderTick.clear();
    _nextOrderId = 1;

    // Seamless upgrade for installations whose ga_guild_farm_order table predates source_mode / progress.
    if (QueryResult tableCheck = CharacterDatabase.Query("SHOW TABLES LIKE 'ga_guild_farm_order'"))
    {
        if (!CharacterDatabase.Query("SHOW COLUMNS FROM ga_guild_farm_order LIKE 'source_mode'"))
            CharacterDatabase.DirectExecute("ALTER TABLE ga_guild_farm_order ADD COLUMN source_mode TINYINT UNSIGNED NOT NULL DEFAULT 0 AFTER assigned_bots");
        if (!CharacterDatabase.Query("SHOW COLUMNS FROM ga_guild_farm_order LIKE 'progress'"))
            CharacterDatabase.DirectExecute("ALTER TABLE ga_guild_farm_order ADD COLUMN progress INT UNSIGNED NOT NULL DEFAULT 0 AFTER target_stock");
        // Display-only columns (FA-1): who works an order and what it waits for, written as it changes.
        if (!CharacterDatabase.Query("SHOW COLUMNS FROM ga_guild_farm_order LIKE 'workers'"))
            CharacterDatabase.DirectExecute("ALTER TABLE ga_guild_farm_order ADD COLUMN workers VARCHAR(128) NOT NULL DEFAULT '' AFTER created_at");
        if (!CharacterDatabase.Query("SHOW COLUMNS FROM ga_guild_farm_order LIKE 'elite_group'"))
            CharacterDatabase.DirectExecute("ALTER TABLE ga_guild_farm_order ADD COLUMN elite_group TINYINT UNSIGNED NOT NULL DEFAULT 0 AFTER workers");
        if (!CharacterDatabase.Query("SHOW COLUMNS FROM ga_guild_farm_order LIKE 'status_note'"))
            CharacterDatabase.DirectExecute("ALTER TABLE ga_guild_farm_order ADD COLUMN status_note VARCHAR(255) NOT NULL DEFAULT '' AFTER elite_group");
        // Workers are picked anew after a start: nothing works an order yet.
        CharacterDatabase.DirectExecute("UPDATE ga_guild_farm_order SET workers = '', elite_group = 0, status_note = 'Waiting for the first pick after a server start'");
    }

    uint32 count = 0;
    if (QueryResult result = CharacterDatabase.Query("SELECT id, owner_account, item_entry, target_stock, progress, bot_count, assigned_bots, source_mode, created_at "
        "FROM ga_guild_farm_order ORDER BY id"))
    {
        do
        {
            Field* fields = result->Fetch();
            GuildFarmOrder order;
            order.id = fields[0].Get<uint32>();
            order.ownerAccount = fields[1].Get<uint32>();
            order.item = fields[2].Get<uint32>();
            order.targetStock = fields[3].Get<uint32>();
            order.progress = fields[4].Get<uint32>();
            order.botCount = std::clamp<uint8>(fields[5].Get<uint8>(), 1, MaxBotsPerOrder);
            order.assigned = DecodeGuids(fields[6].Get<std::string>());
            uint8 const rawSrc = fields[7].Get<uint8>();
            order.source = rawSrc <= uint8(FarmSource::Vendor) ? FarmSource(rawSrc) : FarmSource::Auto;
            order.createdAt = fields[8].Get<uint32>();
            _nextOrderId = std::max(_nextOrderId, order.id + 1);
            _guildOrders[order.ownerAccount].push_back(std::move(order));
            ++count;
        } while (result->NextRow());
    }
    LOG_INFO("module", "mod-guild-adventure: loaded {} guild farm orders", count);
}

void Farming::SaveOrder(GuildFarmOrder const& order) const
{
    // An upsert, so the display-only columns (SaveOrderDisplay) keep what they show.
    CharacterDatabase.Execute("INSERT INTO ga_guild_farm_order (id, owner_account, item_entry, target_stock, progress, bot_count, assigned_bots, source_mode, created_at) "
        "VALUES ({}, {}, {}, {}, {}, {}, '{}', {}, {}) ON DUPLICATE KEY UPDATE owner_account = VALUES(owner_account), item_entry = VALUES(item_entry), "
        "target_stock = VALUES(target_stock), progress = VALUES(progress), bot_count = VALUES(bot_count), assigned_bots = VALUES(assigned_bots), "
        "source_mode = VALUES(source_mode), created_at = VALUES(created_at)", order.id, order.ownerAccount, order.item, order.targetStock,
        order.progress, uint32(order.botCount), EncodeGuids(order.assigned), uint32(order.source), order.createdAt);
}

void Farming::SaveOrderDisplay(AdventureGuild const& guild, GuildFarmOrder const& order) const
{
    std::string names;
    for (ObjectGuid const& g : order.workers)
    {
        GuildBot const* bot = guild.FindBot(g);
        if (!names.empty())
            names += ", ";
        names += bot ? bot->name : std::to_string(g.GetCounter());
    }
    if (names.size() > 128)
        names.resize(128);
    std::string note = StableNote(order.statusNote);
    if (note.size() > 255)
        note.resize(255);
    CharacterDatabase.EscapeString(names);
    CharacterDatabase.EscapeString(note);
    CharacterDatabase.Execute("UPDATE ga_guild_farm_order SET workers = '{}', elite_group = {}, status_note = '{}' WHERE id = {}",
        names, order.eliteGroup ? 1 : 0, note, order.id);
}

void Farming::DeleteOrderRow(uint32 orderId) const
{
    CharacterDatabase.Execute("DELETE FROM ga_guild_farm_order WHERE id = {}", orderId);
}

void Farming::EnsureDungeonIndex()
{
    if (_dungeonIndexBuilt)
        return;
    std::vector<DungeonPlan> const& plans = sDungeons.GetPlans();
    if (plans.empty())
        return;
    _dungeonIndexBuilt = true;
    _creatureDungeon.clear();
    _itemDungeonCache.clear();

    std::unordered_map<uint32, std::vector<DungeonPlan const*>> byMap;
    for (DungeonPlan const& plan : plans)
    {
        byMap[plan.mapId].push_back(&plan);
        for (DungeonBoss const& boss : plan.bosses)
        {
            if (!boss.entry)
                continue;
            auto itr = _creatureDungeon.find(boss.entry);
            if (itr == _creatureDungeon.end() || (!itr->second.boss) || (!itr->second.supported && plan.supported))
                _creatureDungeon[boss.entry] = { plan.id, plan.name, plan.raid, plan.supported, true };
        }
    }

    // Index all dungeon/raid trash & spawned creatures on plans' maps (picking closest wing on multi-wing maps).
    for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
    {
        auto mapItr = byMap.find(data.mapid);
        if (mapItr == byMap.end())
            continue;
        auto existing = _creatureDungeon.find(data.id);
        if (existing != _creatureDungeon.end() && existing->second.boss)
            continue;
        DungeonPlan const* bestPlan = mapItr->second.front();
        if (mapItr->second.size() > 1)
        {
            float bestDist = std::numeric_limits<float>::max();
            for (DungeonPlan const* plan : mapItr->second)
            {
                float d = std::hypot(data.posX - plan->inX, data.posY - plan->inY);
                for (DungeonBoss const& boss : plan->bosses)
                    d = std::min(d, std::hypot(data.posX - boss.x, data.posY - boss.y));
                if (d < bestDist)
                {
                    bestDist = d;
                    bestPlan = plan;
                }
            }
        }
        if (existing == _creatureDungeon.end() || (!existing->second.supported && bestPlan->supported))
            _creatureDungeon[data.id] = { bestPlan->id, bestPlan->name, bestPlan->raid, bestPlan->supported, false };
    }
}

Farming::DungeonSource Farming::FindDungeonSource(uint32 item)
{
    EnsureDungeonIndex();
    if (!_dungeonIndexBuilt)
        return {};
    auto cached = _itemDungeonCache.find(item);
    if (cached != _itemDungeonCache.end())
        return cached->second;

    DungeonSource best;
    float bestYield = 0.0f;
    auto checkMap = [&](std::unordered_map<uint32, float> const& yields)
    {
        for (auto const& [entry, yield] : yields)
        {
            auto itr = _creatureDungeon.find(entry);
            if (itr == _creatureDungeon.end())
                continue;
            DungeonSource const& src = itr->second;
            bool const better = !best.dungeonId ||
                (src.boss != best.boss ? src.boss :
                 (src.supported != best.supported ? src.supported : yield > bestYield));
            if (better)
            {
                best = src;
                bestYield = yield;
            }
        }
    };
    checkMap(Yields(item));
    checkMap(SkinYields(item));
    _itemDungeonCache[item] = best;
    return best;
}

float Farming::GroupShare(LootTable const& table, LootRow const& row)
{
    float explicitSum = 0.0f;
    uint32 equal = 0;
    for (LootRow const& other : table)
    {
        if (other.group != row.group)
            continue;
        if (other.chance > 0.0f)
            explicitSum += other.chance;
        else
            ++equal;
    }
    if (row.chance > 0.0f)
        return std::min(row.chance, 100.0f) / 100.0f;
    return equal ? std::max(0.0f, 100.0f - explicitSum) / 100.0f / float(equal) : 0.0f;
}

float Farming::TableYield(std::unordered_map<uint32, LootTable> const& store, uint32 id, uint32 item, uint8 depth) const
{
    auto itr = store.find(id);
    if (itr == store.end() || depth > MaxReferenceDepth)
        return 0.0f;
    float total = 0.0f;
    for (LootRow const& row : itr->second)
    {
        if (row.quest || (!row.reference && row.item != item))
            continue;
        float const share = row.group ? GroupShare(itr->second, row) : std::min(row.chance, 100.0f) / 100.0f;
        if (share <= 0.0f)
            continue;
        if (row.reference)
        {
            float const inner = TableYield(_referenceLoot, row.reference, item, uint8(depth + 1));
            if (inner > 0.0f)
                total += share * float(std::max<uint8>(row.maxCount, 1)) * inner;
        }
        else
            total += share * (float(row.minCount) + float(row.maxCount)) / 2.0f;
    }
    return total;
}

std::unordered_set<uint32> Farming::ReferenceAncestors(uint32 item) const
{
    std::unordered_set<uint32> references;
    std::vector<uint32> open;
    if (auto direct = _refsOfItem.find(item); direct != _refsOfItem.end())
        for (uint32 reference : direct->second)
            if (references.insert(reference).second)
                open.push_back(reference);
    for (uint8 depth = 0; depth < MaxReferenceDepth && !open.empty(); ++depth)
    {
        std::vector<uint32> next;
        for (uint32 reference : open)
            if (auto parents = _refsOfRef.find(reference); parents != _refsOfRef.end())
                for (uint32 parent : parents->second)
                    if (references.insert(parent).second)
                        next.push_back(parent);
        open.swap(next);
    }
    return references;
}

std::unordered_map<uint32, float> const& Farming::Yields(uint32 item)
{
    auto cached = _yields.find(item);
    if (cached != _yields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _yields[item];

    std::unordered_set<uint32> const references = ReferenceAncestors(item);
    std::unordered_set<uint32> loots;
    if (auto direct = _lootsOfItem.find(item); direct != _lootsOfItem.end())
        loots.insert(direct->second.begin(), direct->second.end());
    for (uint32 reference : references)
        if (auto rolling = _lootsOfRef.find(reference); rolling != _lootsOfRef.end())
            loots.insert(rolling->second.begin(), rolling->second.end());

    for (uint32 loot : loots)
    {
        auto creatures = _creaturesOfLoot.find(loot);
        if (creatures == _creaturesOfLoot.end())
            continue;
        float const yield = TableYield(_creatureLoot, loot, item, 0);
        if (yield <= 0.0f)
            continue;
        for (uint32 entry : creatures->second)
            yields[entry] = yield;
    }
    return yields;
}

float Farming::YieldOf(uint32 creatureEntry, uint32 item)
{
    std::unordered_map<uint32, float> const& yields = Yields(item);
    auto itr = yields.find(creatureEntry);
    return itr != yields.end() ? itr->second : 0.0f;
}

std::unordered_map<uint32, float> const& Farming::SkinYields(uint32 item)
{
    auto cached = _skinYields.find(item);
    if (cached != _skinYields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _skinYields[item];

    std::unordered_set<uint32> const references = ReferenceAncestors(item);
    std::unordered_set<uint32> loots;
    if (auto direct = _skinLootsOfItem.find(item); direct != _skinLootsOfItem.end())
        loots.insert(direct->second.begin(), direct->second.end());
    for (uint32 reference : references)
        if (auto rolling = _skinLootsOfRef.find(reference); rolling != _skinLootsOfRef.end())
            loots.insert(rolling->second.begin(), rolling->second.end());

    for (uint32 loot : loots)
    {
        auto creatures = _creaturesOfSkinLoot.find(loot);
        if (creatures == _creaturesOfSkinLoot.end())
            continue;
        float const yield = TableYield(_skinLoot, loot, item, 0);
        if (yield <= 0.0f)
            continue;
        for (uint32 entry : creatures->second)
            yields[entry] = yield;
    }
    return yields;
}

float Farming::SkinYieldOf(uint32 creatureEntry, uint32 item)
{
    std::unordered_map<uint32, float> const& yields = SkinYields(item);
    auto itr = yields.find(creatureEntry);
    return itr != yields.end() ? itr->second : 0.0f;
}

void Farming::OwnerYields(uint32 item, std::unordered_map<uint32, LootTable> const& store,
    std::unordered_map<uint32, std::vector<uint32>> const& ofItem, std::unordered_map<uint32, std::vector<uint32>> const& ofRef,
    std::unordered_map<uint32, std::vector<uint32>> const& ownersOfLoot, std::unordered_map<uint32, float>& out) const
{
    std::unordered_set<uint32> loots;
    if (auto direct = ofItem.find(item); direct != ofItem.end())
        loots.insert(direct->second.begin(), direct->second.end());
    for (uint32 reference : ReferenceAncestors(item))
        if (auto rolling = ofRef.find(reference); rolling != ofRef.end())
            loots.insert(rolling->second.begin(), rolling->second.end());
    for (uint32 loot : loots)
    {
        auto owners = ownersOfLoot.find(loot);
        if (owners == ownersOfLoot.end())
            continue;
        float const yield = TableYield(store, loot, item, 0);
        if (yield <= 0.0f)
            continue;
        for (uint32 owner : owners->second)
            out[owner] = std::max(out[owner], yield);
    }
}

std::unordered_map<uint32, float> const& Farming::ContainerYields(uint32 item)
{
    auto cached = _containerYields.find(item);
    if (cached != _containerYields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _containerYields[item];
    OwnerYields(item, _itemLoot, _itemLootsOfItem, _itemLootsOfRef, _containersOfItemLoot, yields);
    OwnerYields(item, _spellLoot, _spellLootsOfItem, _spellLootsOfRef, _containersOfSpellLoot, yields);
    return yields;
}

std::unordered_map<uint32, float> const& Farming::FarmYields(uint32 item)
{
    auto cached = _farmYields.find(item);
    if (cached != _farmYields.end())
        return cached->second;
    // One level of containers: a creature drops the clam, the clam holds the pearl.
    std::unordered_map<uint32, float> yields = Yields(item);
    for (auto const& [container, perOpen] : ContainerYields(item))
    {
        if (container == item)
            continue;
        for (auto const& [creature, perKill] : Yields(container))
            yields[creature] += perKill * perOpen;
    }
    return _farmYields[item] = std::move(yields);
}

float Farming::FarmYieldOf(uint32 creatureEntry, uint32 item)
{
    std::unordered_map<uint32, float> const& yields = FarmYields(item);
    auto itr = yields.find(creatureEntry);
    return itr != yields.end() ? itr->second : 0.0f;
}

std::unordered_map<uint32, float> const& Farming::NodeYields(uint32 item)
{
    auto cached = _nodeYields.find(item);
    if (cached != _nodeYields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _nodeYields[item];
    OwnerYields(item, _objectLoot, _objectLootsOfItem, _objectLootsOfRef, _nodesOfLoot, yields);
    return yields;
}

float Farming::NodeYieldOf(uint32 goEntry, uint32 item)
{
    std::unordered_map<uint32, float> const& yields = NodeYields(item);
    auto itr = yields.find(goEntry);
    return itr != yields.end() ? itr->second : 0.0f;
}

Farming::NodeKind const* Farming::NodeKindOf(uint32 goEntry) const
{
    auto itr = _nodeKinds.find(goEntry);
    return itr != _nodeKinds.end() ? &itr->second : nullptr;
}

std::unordered_map<uint32, float> const& Farming::SchoolYields(uint32 item)
{
    auto cached = _schoolYields.find(item);
    if (cached != _schoolYields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _schoolYields[item];
    OwnerYields(item, _objectLoot, _objectLootsOfItem, _objectLootsOfRef, _schoolsOfLoot, yields);
    return yields;
}

std::unordered_map<uint32, float> const& Farming::FarmSchoolYields(uint32 item)
{
    auto cached = _farmSchoolYields.find(item);
    if (cached != _farmSchoolYields.end())
        return cached->second;
    std::unordered_map<uint32, float> yields = SchoolYields(item);
    for (auto const& [container, perOpen] : ContainerYields(item))
    {
        if (container == item)
            continue;
        for (auto const& [school, perCatch] : SchoolYields(container))
            yields[school] += perCatch * perOpen;
    }
    return _farmSchoolYields[item] = std::move(yields);
}

float Farming::SchoolYieldOf(uint32 goEntry, uint32 item)
{
    std::unordered_map<uint32, float> const& yields = FarmSchoolYields(item);
    auto itr = yields.find(goEntry);
    return itr != yields.end() ? itr->second : 0.0f;
}

std::unordered_map<uint32, float> const& Farming::FishZoneYields(uint32 item)
{
    auto cached = _fishZoneYields.find(item);
    if (cached != _fishZoneYields.end())
        return cached->second;
    std::unordered_map<uint32, float>& yields = _fishZoneYields[item];
    auto addDirect = [&](uint32 what, float scale)
    {
        std::unordered_set<uint32> entries;
        if (auto direct = _fishLootsOfItem.find(what); direct != _fishLootsOfItem.end())
            entries.insert(direct->second.begin(), direct->second.end());
        for (uint32 ref : ReferenceAncestors(what))
            if (auto rolling = _fishLootsOfRef.find(ref); rolling != _fishLootsOfRef.end())
                entries.insert(rolling->second.begin(), rolling->second.end());
        for (uint32 areaOrZone : entries)
        {
            float const y = TableYield(_fishLoot, areaOrZone, what, 0) * scale;
            if (y > 0.0f)
                yields[areaOrZone] += y;
        }
    };
    addDirect(item, 1.0f);
    for (auto const& [container, perOpen] : ContainerYields(item))
        if (container != item && perOpen > 0.0f)
            addDirect(container, perOpen);
    return yields;
}

uint16 Farming::FishSkillOfArea(uint32 areaId, uint32 zoneId)
{
    return FishSkillFor(areaId, zoneId);
}

uint16 Farming::SchoolFishSkill(uint32 goEntry)
{
    if (auto cached = _schoolFishSkill.find(goEntry); cached != _schoolFishSkill.end())
        return cached->second;
    uint16 best = 0;
    for (uint32 mapId : OpenWorldMaps)
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(mapId))
        {
            if (pool.entry != goEntry || sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(pool)))
                continue;
            uint32 const zone = sWorldIndex.GetSpawnZone(pool);
            if (!zone)
                continue;
            uint16 const skill = FishSkillFor(sWorldIndex.GetSpawnArea(pool), zone);
            if (!best || skill < best)
                best = skill;
        }
    if (best)
        _schoolFishSkill[goEntry] = best;
    return best;
}

float Farming::SourceFloor(uint32 item, TeamId team, float minChance)
{
    if (minChance <= 0.0f)
        return 0.0f;
    if (HasVendorSource(item, team))
        return minChance;
    for (auto const& [goEntry, yield] : NodeYields(item))
        if (yield >= minChance)
            if (NodeKind const* kind = NodeKindOf(goEntry); kind && kind->withinCap)
                return minChance;
    for (auto const& [goEntry, yield] : FarmSchoolYields(item))
        if (yield >= minChance && SchoolFishSkill(goEntry))
            return minChance;
    for (auto const& [areaOrZone, yield] : FishZoneYields(item))
        if (yield >= minChance && IsCapValidOpenWorldArea(areaOrZone))
            return minChance;
    auto attackable = [&](uint32 creature)
    {
        if (auto kind = _grindKinds.find(creature); kind != _grindKinds.end() && IsAttackableBy(kind->second.factionTemplate, team))
            return true;
        if (auto elite = _eliteKinds.find(creature); elite != _eliteKinds.end() && IsAttackableBy(elite->second.factionTemplate, team))
            return true;
        return false;
    };
    for (auto const& [creature, yield] : FarmYields(item))
        if (yield >= minChance && attackable(creature))
            return minChance;
    for (auto const& [creature, yield] : SkinYields(item))
        if (yield >= minChance && attackable(creature))
            return minChance;
    return 0.0f;
}

FarmYieldEstimate Farming::EstimateYields(uint32 item, TeamId team, float minChance)
{
    FarmYieldEstimate est;
    if (minChance < 0.0f)
        minChance = ConfMinChance();
    float const floorChance = SourceFloor(item, team, minChance);

    float bestNormal = 0.0f;
    float bestElite = 0.0f;
    auto addCreatures = [&](std::unordered_map<uint32, float> const& yields)
    {
        for (auto const& [creature, yield] : yields)
        {
            if (yield < floorChance)
                continue;
            if (auto kind = _grindKinds.find(creature); kind != _grindKinds.end() && IsAttackableBy(kind->second.factionTemplate, team))
                bestNormal = std::max(bestNormal, yield);
            else if (auto elite = _eliteKinds.find(creature); elite != _eliteKinds.end() && IsAttackableBy(elite->second.factionTemplate, team))
                bestElite = std::max(bestElite, yield);
        }
    };
    addCreatures(FarmYields(item));
    addCreatures(SkinYields(item));
    est.mobPerHour = bestNormal * KillsPerHourNormal;
    est.elitePerHour = bestElite * KillsPerHourElite;

    // Nodes (pool-adjusted): group by profession (Mining vs Herbalism) so active spawns of Thorium + Rich Thorium
    // sum together, weighted by yield per gather.
    float weightedYield[2] = { 0.0f, 0.0f };
    float activeSum[2] = { 0.0f, 0.0f };
    uint32 totalSum[2] = { 0u, 0u };
    for (auto const& [goEntry, yield] : NodeYields(item))
    {
        if (yield < floorChance)
            continue;
        NodeKind const* kind = NodeKindOf(goEntry);
        if (!kind || !kind->withinCap || kind->activeSpawns <= 0.0f)
            continue;
        int const idx = kind->skill == SKILL_HERBALISM ? 1 : 0;
        weightedYield[idx] += yield * kind->activeSpawns;
        activeSum[idx] += kind->activeSpawns;
        totalSum[idx] += kind->totalSpawns;
    }
    for (int idx = 0; idx < 2; ++idx)
    {
        if (activeSum[idx] <= 0.0f)
            continue;
        float const avgYield = weightedYield[idx] / activeSum[idx];
        float const perHour = avgYield * NodeGathersPerHour(activeSum[idx]);
        if (perHour > est.nodePerHour)
        {
            est.nodePerHour = perHour;
            est.nodeActiveSpawns = activeSum[idx];
            est.nodeTotalSpawns = totalSum[idx];
        }
    }

    // Open-water fishing: best cap-valid zone/area yield * nominal catches/hr.
    float bestOpenWater = 0.0f;
    for (auto const& [areaOrZone, yield] : FishZoneYields(item))
        if (yield >= floorChance && IsCapValidOpenWorldArea(areaOrZone))
            bestOpenWater = std::max(bestOpenWater, yield);
    est.openWaterPerHour = bestOpenWater * OpenWaterCatchesPerHour;

    // Fishing schools (pool-adjusted): sum active schools weighted by yield per catch.
    float schoolWeighted = 0.0f;
    float schoolActive = 0.0f;
    float bestSchool = 0.0f;
    for (auto const& [goEntry, yield] : FarmSchoolYields(item))
    {
        if (yield < floorChance || !SchoolFishSkill(goEntry))
            continue;
        float const active = _schoolActiveSpawns.count(goEntry) ? _schoolActiveSpawns[goEntry] : 0.0f;
        if (active <= 0.0f)
            continue;
        bestSchool = std::max(bestSchool, yield);
        schoolWeighted += yield * active;
        schoolActive += active;
    }
    if (schoolActive > 0.0f)
    {
        float const avgSchool = schoolWeighted / schoolActive;
        est.schoolPerHour = avgSchool * SchoolCatchesPerHour(schoolActive);
        est.schoolActiveSpawns = schoolActive;
    }
    est.bestFishYield = std::max(bestOpenWater, bestSchool);
    est.fishPerHour = std::max(est.openWaterPerHour, est.schoolPerHour);
    return est;
}

bool Farming::HasVendorSource(uint32 item, TeamId team) const
{
    auto itr = _vendorSources.find(item);
    if (itr == _vendorSources.end() || !itr->second.price)
        return false;
    return team == TEAM_HORDE ? itr->second.horde : itr->second.alliance;
}

void Farming::QueryVendorStock(uint32 item, TeamId team, bool& unlimited, uint32& available, uint32& maxStock, std::string& label) const
{
    unlimited = false;
    available = 0;
    maxStock = 0;
    label.clear();

    auto itr = _vendorSources.find(item);
    if (itr == _vendorSources.end() || !itr->second.price)
        return;
    if (team == TEAM_HORDE ? !itr->second.horde : !itr->second.alliance)
        return;

    uint32 friendlyCount = 0;
    std::string firstVendor;
    for (VendorSpawn const& vs : itr->second.spawns)
    {
        if (!IsFriendlyVendorFor(vs.factionTemplate, team))
            continue;
        ++friendlyCount;
        if (firstVendor.empty())
        {
            std::string const zone = GetAreaName(sWorldIndex.GetSpawnZone(vs.spot));
            firstVendor = zone.empty() ? vs.name : Acore::StringFormat("{} ({})", vs.name, zone);
        }
        if (vs.maxCount == 0)
        {
            unlimited = true;
            continue;
        }
        maxStock += vs.maxCount;
        uint32 cur = vs.maxCount;
        if (Map* map = sMapMgr->FindBaseNonInstanceMap(vs.spot.mapId))
        {
            auto range = map->GetCreatureBySpawnIdStore().equal_range(vs.spot.spawnId);
            for (auto cItr = range.first; cItr != range.second; ++cItr)
            {
                if (Creature* c = cItr->second; c && c->IsInWorld())
                {
                    if (VendorItemData const* vlist = c->GetVendorItems())
                    {
                        for (uint32 idx = 0; idx < vlist->GetItemCount(); ++idx)
                        {
                            if (VendorItem const* vi = vlist->GetItem(idx); vi && vi->item == item && !vi->ExtendedCost)
                            {
                                cur = c->GetVendorItemCurrentCount(vi);
                                break;
                            }
                        }
                    }
                    break;
                }
            }
        }
        available += cur;
    }

    if (unlimited)
    {
        available = 0;
        maxStock = 0;
        label = friendlyCount > 2 ? Acore::StringFormat("{} vendors", friendlyCount) : firstVendor;
    }
    else if (friendlyCount > 1 && !firstVendor.empty())
        label = Acore::StringFormat("{} +{} more", firstVendor, friendlyCount - 1);
    else
        label = firstVendor;
}

FarmVendor Farming::FindVendor(Player const* player, BotRuntime const& rt, uint32 item) const
{
    FarmVendor out;
    auto itr = _vendorSources.find(item);
    if (itr == _vendorSources.end())
    {
        out.reason = "no open-world vendor sells this item for gold";
        return out;
    }
    TeamId const team = player->GetTeamId();
    if (team == TEAM_HORDE ? !itr->second.horde : !itr->second.alliance)
    {
        out.reason = "no vendor of your side sells this item";
        return out;
    }
    out.price = itr->second.price;
    out.bundle = itr->second.bundle;

    uint32 const mapId = player->GetMapId();
    Region const here = GetRegion(player);
    float bestDist = std::numeric_limits<float>::max();
    VendorSpawn const* bestLocal = nullptr;
    for (VendorSpawn const& vs : itr->second.spawns)
    {
        if (!IsFriendlyVendorFor(vs.factionTemplate, team))
            continue;
        if (vs.spot.mapId != mapId)
            continue;
        float const dist = player->GetExactDist2d(vs.spot.x, vs.spot.y);
        if (dist > SameLandMassDistance && GetRegionAt(vs.spot.mapId, vs.spot.x, vs.spot.y, vs.spot.z) != here)
            continue;
        if (rt.IsAvoided(vs.spot) || rt.IsInAvoidedArea(vs.spot.mapId, vs.spot.x, vs.spot.y, player->GetLevel()))
            continue;
        if (dist < bestDist)
        {
            bestDist = dist;
            bestLocal = &vs;
        }
    }
    if (bestLocal)
    {
        out.found = true;
        out.spot = bestLocal->spot;
        out.name = bestLocal->name;
        out.distance = bestDist;
        return out;
    }

    // Check vendors on another reachable continent / landmass: the fewest legs first, and one it could walk to from where
    // its ship, zeppelin or portal lands (L15; a few are judged).
    constexpr std::size_t CrossingChecks = 6;
    struct AwayVendor
    {
        uint32 legs = 0;
        VendorSpawn const* vendor = nullptr;
        Region region = Region::None;
    };
    std::vector<AwayVendor> away;
    for (VendorSpawn const& vs : itr->second.spawns)
    {
        if (!IsFriendlyVendorFor(vs.factionTemplate, team))
            continue;
        Region const reg = GetRegionAt(vs.spot.mapId, vs.spot.x, vs.spot.y, vs.spot.z);
        if (reg == Region::None || reg == here)
            continue;
        // Not into content beyond the level cap: Probemage set out for Dealer Rashaad in Outland three times (a region
        // beyond the cap is a route's end, so the Dark Portal led there). Classic content only (the owner, 2026-12-03).
        if (sWorldIndex.IsRegionBeyondCap(reg))
            continue;
        if (out.elsewhere.empty())
            out.elsewhere = ToString(reg);
        int32 const legs = sWorldIndex.CountTravelLegs(here, reg, team);
        if (legs <= 0)
            continue;
        away.push_back({ uint32(legs), &vs, reg });
    }
    std::stable_sort(away.begin(), away.end(), [](AwayVendor const& a, AwayVendor const& b) { return a.legs < b.legs; });
    bool noWayOn = false;
    std::size_t judged = 0;
    for (AwayVendor const& candidate : away)
    {
        if (judged++ >= CrossingChecks)
            break;
        VendorSpawn const& vs = *candidate.vendor;
        if (!sWorldIndex.NextTravelLink(here, candidate.region, team, player->GetMapId(), player->GetPositionX(),
            player->GetPositionY(), vs.spot.mapId, vs.spot.x, vs.spot.y, 0,
            sOrderService.ArrivalCheckFor(player, rt, vs.spot.mapId, vs.spot.x, vs.spot.y, vs.spot.z)))
        {
            noWayOn = true;
            continue;
        }
        out.voyage = true;
        out.voyageSpot = vs.spot;
        out.voyageRegion = candidate.region;
        out.voyageLegs = candidate.legs;
        out.elsewhere = ToString(candidate.region);
        out.name = vs.name;
        break;
    }
    if (out.voyage)
        out.reason = Acore::StringFormat("a vendor selling it lives in {}: travelling there", out.elsewhere);
    else if (noWayOn)
        out.reason = Acore::StringFormat("vendors selling it live in {} (from where the ships and portals of your side land there is "
            "no way on to them)", out.elsewhere);
    else if (!out.elsewhere.empty())
        out.reason = Acore::StringFormat("vendors selling it live in {} (no route for your side)", out.elsewhere);
    else
        out.reason = "no reachable vendor sells this item right now";
    return out;
}

FarmItem Farming::InspectItem(uint32 item, TeamId team, float minChance)
{
    FarmItem info;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    if (!proto)
        return info;
    info.item = proto->ItemId;
    info.name = proto->Name1;
    info.quality = uint8(proto->Quality);
    info.itemLevel = uint16(proto->ItemLevel);
    info.itemClass = uint8(proto->Class);
    info.maxStack = std::max<uint32>(1, proto->GetMaxStackSize());

    if (minChance < 0.0f)
        minChance = ConfMinChance();
    // FQ3: creatures that give it now and then are left out when a better source of it is there.
    float const floorChance = SourceFloor(item, team, minChance);

    uint8 lowestNormal = 255;
    uint8 lowestSkin = 255;
    uint8 lowestElite = 255;
    std::unordered_set<uint32> uniqueKinds;

    for (auto const& [creature, yield] : FarmYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto kind = _grindKinds.find(creature); kind != _grindKinds.end() && IsAttackableBy(kind->second.factionTemplate, team))
        {
            info.hasNormal = true;
            uniqueKinds.insert(creature);
            lowestNormal = std::min(lowestNormal, kind->second.maxLevel);
            info.bestYield = std::max(info.bestYield, yield);
        }
        else if (auto elite = _eliteKinds.find(creature); elite != _eliteKinds.end() && IsAttackableBy(elite->second.factionTemplate, team))
        {
            info.hasElite = true;
            uniqueKinds.insert(creature);
            lowestElite = std::min(lowestElite, elite->second.maxLevel);
            info.bestYield = std::max(info.bestYield, yield);
        }
    }
    for (auto const& [creature, yield] : SkinYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto kind = _grindKinds.find(creature); kind != _grindKinds.end() && IsAttackableBy(kind->second.factionTemplate, team))
        {
            info.hasSkin = true;
            uniqueKinds.insert(creature);
            lowestSkin = std::min(lowestSkin, kind->second.maxLevel);
            info.bestYield = std::max(info.bestYield, yield);
        }
        else if (auto elite = _eliteKinds.find(creature); elite != _eliteKinds.end() && IsAttackableBy(elite->second.factionTemplate, team))
        {
            info.hasSkin = true;
            info.hasElite = true;
            uniqueKinds.insert(creature);
            lowestElite = std::min(lowestElite, elite->second.maxLevel);
            info.bestYield = std::max(info.bestYield, yield);
        }
    }
    info.kinds = uint32(uniqueKinds.size());
    uint8 const lowestAny = std::min({ lowestNormal, lowestSkin, lowestElite });
    info.lowestLevel = lowestAny == 255 ? 0 : lowestAny;

    // Gathering nodes (FA-3): the node of the lowest skill that holds it; by-products count (Arcane Crystal).
    for (auto const& [goEntry, yield] : NodeYields(item))
    {
        if (yield < floorChance)
            continue;
        NodeKind const* kind = NodeKindOf(goEntry);
        if (!kind || !kind->withinCap)
            continue;
        if (!info.hasNode || kind->required < info.nodeRequired)
        {
            info.nodeSkill = kind->skill;
            info.nodeRequired = kind->required;
        }
        info.hasNode = true;
        info.nodeYield = std::max(info.nodeYield, yield);
    }

    // Fishing (FA-4): open water where it is caught (direct or inside a fished container), and schools of fish.
    for (auto const& [areaOrZone, yield] : FishZoneYields(item))
    {
        if (yield < floorChance)
            continue;
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaOrZone);
        if (!area || !IsCapValidOpenWorldArea(areaOrZone))
            continue;
        uint16 const skill = FishSkillFor(areaOrZone, area->zone);
        if (!info.hasFish || skill < info.fishSkill)
            info.fishSkill = skill;
        info.hasFish = true;
        info.fishYield = std::max(info.fishYield, yield);
    }
    for (auto const& [goEntry, yield] : FarmSchoolYields(item))
    {
        if (yield < floorChance)
            continue;
        uint16 const skill = SchoolFishSkill(goEntry);
        if (!skill)
            continue;
        if (!info.hasFish || skill < info.fishSkill)
            info.fishSkill = skill;
        info.hasFish = true;
        info.fishYield = std::max(info.fishYield, yield);
    }

    // Containers (FA-5): what a creature drops or what is fished and holds it (a clam's pearl, a trunk's contents).
    float bestContainer = 0.0f;
    for (auto const& [container, perOpen] : ContainerYields(item))
    {
        if (container == item)
            continue;
        auto considerContainer = [&](float per)
        {
            if (per < floorChance || per <= bestContainer)
                return;
            bestContainer = per;
            info.hasContainer = true;
            info.containerEntry = container;
            if (ItemTemplate const* cProto = sObjectMgr->GetItemTemplate(container))
                info.containerName = cProto->Name1;
        };
        for (auto const& [creature, perKill] : Yields(container))
        {
            bool ok = false;
            if (auto kind = _grindKinds.find(creature); kind != _grindKinds.end() && IsAttackableBy(kind->second.factionTemplate, team))
                ok = true;
            else if (auto elite = _eliteKinds.find(creature); elite != _eliteKinds.end() && IsAttackableBy(elite->second.factionTemplate, team))
                ok = true;
            if (ok)
                considerContainer(perKill * perOpen);
        }
        for (auto const& [goEntry, perCatch] : SchoolYields(container))
            if (SchoolFishSkill(goEntry))
                considerContainer(perCatch * perOpen);
        for (auto const& [areaOrZone, perCatch] : FishZoneYields(container))
            if (IsCapValidOpenWorldArea(areaOrZone))
                considerContainer(perCatch * perOpen);
    }

    if (auto vItr = _vendorSources.find(item); vItr != _vendorSources.end() &&
        (team == TEAM_HORDE ? vItr->second.horde : vItr->second.alliance))
    {
        info.hasVendor = true;
        info.vendorPrice = vItr->second.price;
        info.vendorBundle = vItr->second.bundle;
        QueryVendorStock(item, team, info.vendorUnlimited, info.vendorStock, info.vendorMaxStock, info.vendorLabel);
    }

    if (DungeonSource const ds = FindDungeonSource(item); ds.dungeonId)
    {
        info.dungeonId = ds.dungeonId;
        info.dungeonName = ds.dungeonName;
        info.dungeonRaid = ds.raid;
        info.dungeonSupported = ds.supported;
    }

    FarmYieldEstimate const est = EstimateYields(item, team, minChance);
    info.bestPerHour = std::max({ est.mobPerHour, est.elitePerHour, est.nodePerHour, est.fishPerHour });
    bool const creatures = info.hasNormal || info.hasSkin || info.hasElite;
    float const maxAnyYield = std::max({ info.bestYield, info.nodeYield, info.fishYield });
    // FQ3: no better source, and every open-world source gives it seldom: stays selectable with a warning.
    info.lowYield = (creatures || info.hasNode || info.hasFish) && floorChance <= 0.0f && minChance > 0.0f &&
        maxAnyYield < minChance && !info.hasVendor;
    info.farmable = creatures || info.hasVendor || info.hasNode || info.hasFish;
    // Suggest a 3-bot group when the open-world source is elite-only (e.g. Devilsaur Leather, Eye of Shadow).
    bool const eliteOnlyOpenWorld = info.hasElite && !info.hasNormal && lowestSkin == 255 && !info.hasNode && !info.hasFish;
    info.suggestedBots = eliteOnlyOpenWorld ? 3 : 1;
    return info;
}

std::string Farming::SourceTag(FarmItem const& info)
{
    std::vector<char const*> parts;
    if (info.hasVendor)
        parts.push_back("vendor");
    if (info.hasNormal)
        parts.push_back("mob");
    if (info.hasElite)
        parts.push_back("elite");
    if (info.hasSkin)
        parts.push_back("skin");
    if (info.hasNode)
        parts.push_back(info.nodeSkill == SKILL_HERBALISM ? "herb" : "ore");
    if (info.hasFish)
        parts.push_back("fish");
    if (info.hasContainer)
        parts.push_back("container");
    if (info.dungeonId)
        parts.push_back(info.dungeonRaid ? "raid" : "dungeon");
    std::string out;
    for (char const* p : parts)
    {
        if (!out.empty())
            out += ',';
        out += p;
    }
    return out;
}

char const* Farming::SourceModeToken(FarmSource source)
{
    switch (source)
    {
        case FarmSource::World:  return "world";
        case FarmSource::Vendor: return "vendor";
        case FarmSource::Mobs:   return "mobs";
        case FarmSource::Nodes:  return "nodes";
        case FarmSource::Fish:   return "fish";
        default:                 return "auto";
    }
}

FarmSource Farming::ParseSourceMode(std::string const& text)
{
    std::string const low = Lower(text);
    if (low == "vendor" || low == "buy" || low == "2")
        return FarmSource::Vendor;
    if (low == "mobs" || low == "mob" || low == "creatures" || low == "3")
        return FarmSource::Mobs;
    if (low == "nodes" || low == "node" || low == "ore" || low == "herb" || low == "gather" || low == "4")
        return FarmSource::Nodes;
    if (low == "fish" || low == "fishing" || low == "5")
        return FarmSource::Fish;
    if (low == "world" || low == "1")
        return FarmSource::World;
    return FarmSource::Auto;
}

FarmSource Farming::EffectiveSource(GuildFarmOrder const& order, FarmItem const& info)
{
    bool const hasMobs = info.hasNormal || info.hasSkin || info.hasElite;
    bool const hasWorld = hasMobs || info.hasNode || info.hasFish;
    if (order.source == FarmSource::Vendor)
        return info.hasVendor ? FarmSource::Vendor : (hasWorld ? FarmSource::World : FarmSource::Vendor);
    if (order.source == FarmSource::Mobs)
        return hasMobs ? FarmSource::Mobs : (hasWorld ? FarmSource::World : (info.hasVendor ? FarmSource::Vendor : FarmSource::Mobs));
    if (order.source == FarmSource::Nodes)
        return info.hasNode ? FarmSource::Nodes : (hasWorld ? FarmSource::World : (info.hasVendor ? FarmSource::Vendor : FarmSource::Nodes));
    if (order.source == FarmSource::Fish)
        return info.hasFish ? FarmSource::Fish : (hasWorld ? FarmSource::World : (info.hasVendor ? FarmSource::Vendor : FarmSource::Fish));
    if (order.source == FarmSource::World)
        return hasWorld ? FarmSource::World : (info.hasVendor ? FarmSource::Vendor : FarmSource::World);
    return hasWorld ? FarmSource::World : (info.hasVendor ? FarmSource::Vendor : FarmSource::World);
}

bool Farming::NeedsSkinnerOnly(uint32 item, TeamId team)
{
    FarmItem const info = InspectItem(item, team);
    if (info.hasNode || info.hasFish || info.hasNormal)
        return false;
    float const floorChance = SourceFloor(item, team, ConfMinChance());
    for (auto const& [creature, yield] : FarmYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team))
            return false;
        if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team))
            return false;
    }
    for (auto const& [creature, yield] : SkinYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team))
            return true;
        if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team))
            return true;
    }
    return false;
}

bool Farming::IsEliteOnlyOpenWorld(uint32 item, TeamId team)
{
    FarmItem const info = InspectItem(item, team);
    if (info.hasNode || info.hasFish || info.hasNormal)
        return false;
    float const floorChance = SourceFloor(item, team, ConfMinChance());
    bool hasElite = false;
    for (auto const& [creature, yield] : FarmYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team))
            return false;
        if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team))
            hasElite = true;
    }
    for (auto const& [creature, yield] : SkinYields(item))
    {
        if (yield < floorChance)
            continue;
        if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team))
            return false;
        if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team))
            hasElite = true;
    }
    return hasElite;
}

bool Farming::CheckItem(uint32 item, TeamId team, std::string& error, FarmSource source)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    if (!proto)
    {
        error = "That item is unknown";
        return false;
    }
    FarmItem const info = InspectItem(item, team);
    bool const hasMobs = info.hasNormal || info.hasSkin || info.hasElite;
    bool const hasWorld = hasMobs || info.hasNode || info.hasFish;
    if (source == FarmSource::Vendor)
    {
        if (info.hasVendor)
            return true;
        error = Acore::StringFormat("No open-world vendor of your side sells {} for gold", proto->Name1);
        return false;
    }
    if (source == FarmSource::Mobs)
    {
        if (hasMobs)
            return true;
        error = Acore::StringFormat("No open-world creature of your side drops or skins {}", proto->Name1);
        return false;
    }
    if (source == FarmSource::Nodes)
    {
        if (info.hasNode)
            return true;
        error = Acore::StringFormat("No open-world mining vein or herb holds {}", proto->Name1);
        return false;
    }
    if (source == FarmSource::Fish)
    {
        if (info.hasFish)
            return true;
        error = Acore::StringFormat("No open-world fishing water or school holds {}", proto->Name1);
        return false;
    }
    if (source == FarmSource::World)
    {
        if (hasWorld)
            return true;
        if (info.dungeonId)
        {
            error = Acore::StringFormat("{} only drops in {} ({}): open the Dungeons tab to start a run for it",
                proto->Name1, info.dungeonName, info.dungeonRaid ? "raid" : "dungeon");
            return false;
        }
        error = Acore::StringFormat("No open-world creature, gathering node or fishing water of your side gives {}", proto->Name1);
        return false;
    }
    if (info.farmable)
        return true;
    if (info.dungeonId)
    {
        error = Acore::StringFormat("{} only drops in {} ({}): open the Dungeons tab to start a run for it",
            proto->Name1, info.dungeonName, info.dungeonRaid ? "raid" : "dungeon");
        return false;
    }
    error = Acore::StringFormat("No open-world creature, gathering node, fishing water or vendor of your side provides {}",
        proto->Name1);
    return false;
}

float Farming::NodeSourceDistance(Player const* player, uint32 item, float minChance)
{
    if (!player)
        return -1.0f;
    if (minChance < 0.0f)
        minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    float const floorChance = SourceFloor(item, player->GetTeamId(), minChance);
    std::unordered_set<uint32> validEntries;
    for (auto const& [goEntry, yield] : NodeYields(item))
    {
        if (yield < floorChance)
            continue;
        NodeKind const* kind = NodeKindOf(goEntry);
        if (!kind || !kind->withinCap)
            continue;
        if (player->HasSkill(kind->skill) && player->GetSkillValue(kind->skill) >= kind->required)
            validEntries.insert(goEntry);
    }
    if (validEntries.empty())
        return -1.0f;
    uint8 const level = player->GetLevel();
    float best = -1.0f;
    for (uint32 mapId : OpenWorldMaps)
    {
        if (sWorldIndex.IsRegionBeyondCap(GetRegion(mapId, 0)))
            continue;
        for (NodeSpawn const& node : sProfessions.GetNodeSpawns(mapId))
        {
            if (!validEntries.count(node.spawn.entry))
                continue;
            if (sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(node.spawn)))
                continue;
            ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(sWorldIndex.GetSpawnZone(node.spawn));
            if (zone && zone->minLevel > level)
                continue;
            float const d = mapId == player->GetMapId() ? player->GetExactDist2d(node.spawn.x, node.spawn.y) : OtherMapSourceYards;
            if (best < 0.0f || d < best)
                best = d;
        }
    }
    return best;
}

float Farming::FishSourceDistance(Player const* player, uint32 item, float minChance)
{
    if (!player || !Fishing::CanFish(player))
        return -1.0f;
    if (minChance < 0.0f)
        minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    float const floorChance = SourceFloor(item, player->GetTeamId(), minChance);
    uint8 const level = player->GetLevel();
    uint32 const fishSkill = player->GetSkillValue(SKILL_FISHING);

    std::unordered_set<uint32> validSchools;
    for (auto const& [goEntry, yield] : FarmSchoolYields(item))
        if (yield >= floorChance && SchoolFishSkill(goEntry))
            validSchools.insert(goEntry);

    std::unordered_set<uint32> validZones;
    for (auto const& [areaOrZone, yield] : FishZoneYields(item))
    {
        if (yield < floorChance)
            continue;
        uint32 zone = 0;
        if (!IsCapValidOpenWorldArea(areaOrZone, &zone))
            continue;
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaOrZone);
        if (!area || fishSkill < FishSkillFor(areaOrZone, area->zone))
            continue;
        ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
        if (zt && zt->minLevel > level)
            continue;
        validZones.insert(areaOrZone);
        validZones.insert(zone);
    }

    if (validSchools.empty() && validZones.empty())
        return -1.0f;
    if (validZones.count(player->GetAreaId()) || validZones.count(player->GetZoneId()))
        return 0.0f;

    float best = -1.0f;
    for (uint32 mapId : OpenWorldMaps)
    {
        if (sWorldIndex.IsRegionBeyondCap(GetRegion(mapId, 0)))
            continue;
        for (SpawnPoint const& pool : sProfessions.GetFishingPools(mapId))
        {
            if (sWorldIndex.IsRegionBeyondCap(sWorldIndex.GetSpawnRegion(pool)))
                continue;
            uint32 const zone = sWorldIndex.GetSpawnZone(pool);
            uint32 const area = sWorldIndex.GetSpawnArea(pool);
            bool const matchSchool = validSchools.count(pool.entry) && fishSkill >= FishSkillFor(area, zone);
            bool const matchZone = validZones.count(area) || validZones.count(zone);
            if (!matchSchool && !matchZone)
                continue;
            ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
            if (zt && zt->minLevel > level)
                continue;
            float const d = mapId == player->GetMapId() ? player->GetExactDist2d(pool.x, pool.y) : OtherMapSourceYards;
            if (best < 0.0f || d < best)
                best = d;
        }
    }
    for (uint32 areaOrZone : validZones)
        if (ZoneHub const* hub = sWorldIndex.GetHub(areaOrZone, player->GetTeamId()))
        {
            float const d = hub->mapId == player->GetMapId() ? player->GetExactDist2d(hub->x, hub->y) : OtherMapSourceYards;
            if (best < 0.0f || d < best)
                best = d;
        }
    return best;
}

FarmSource Farming::BestSourceForBot(Player const* player, uint32 item, FarmSource orderSource, uint32 groupSize,
    uint32 groupSkinSkill, float* outPerHour)
{
    if (outPerHour)
        *outPerHour = 0.0f;
    if (!player)
        return FarmSource::Auto;
    TeamId const team = player->GetTeamId();
    float const minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    float const floorChance = SourceFloor(item, team, minChance);

    if (orderSource == FarmSource::Vendor)
        return HasVendorSource(item, team) ? FarmSource::Vendor : FarmSource::Auto;

    bool const allowNodes = orderSource == FarmSource::Auto || orderSource == FarmSource::World || orderSource == FarmSource::Nodes;
    bool const allowFish = orderSource == FarmSource::Auto || orderSource == FarmSource::World || orderSource == FarmSource::Fish;
    bool const allowMobs = orderSource == FarmSource::Auto || orderSource == FarmSource::World || orderSource == FarmSource::Mobs;

    FarmSource best = FarmSource::Auto;
    float bestRate = 0.0f;

    // 1. Gathering nodes (FQ4: bot must already have Mining/Herbalism at the node's required skill, and be able to
    //    enter a zone where a cap-valid node spawns).
    if (allowNodes)
    {
        uint8 const level = player->GetLevel();
        float weighted[2] = { 0.0f, 0.0f };
        float active[2] = { 0.0f, 0.0f };
        for (auto const& [goEntry, yield] : NodeYields(item))
        {
            if (yield < floorChance)
                continue;
            NodeKind const* kind = NodeKindOf(goEntry);
            if (!kind || !kind->withinCap || kind->activeSpawns <= 0.0f)
                continue;
            if (!player->HasSkill(kind->skill) || player->GetSkillValue(kind->skill) < kind->required)
                continue;
            int const idx = kind->skill == SKILL_HERBALISM ? 1 : 0;
            weighted[idx] += yield * kind->activeSpawns;
            active[idx] += kind->activeSpawns;
        }
        float nodeRate = 0.0f;
        for (int idx = 0; idx < 2; ++idx)
            if (active[idx] > 0.0f)
                nodeRate = std::max(nodeRate, (weighted[idx] / active[idx]) * NodeGathersPerHour(active[idx]));
        if (nodeRate > 0.0f && NodeSourceDistance(player, item, minChance) >= 0.0f && nodeRate > bestRate)
        {
            bestRate = nodeRate;
            best = FarmSource::Nodes;
        }
        (void)level;
    }

    // 2. Fishing (FQ4: bot must know Fishing and meet the skill for a cap-valid water or school).
    if (allowFish && Fishing::CanFish(player))
    {
        uint32 const fishSkill = player->GetSkillValue(SKILL_FISHING);
        uint8 const level = player->GetLevel();
        float bestOpen = 0.0f;
        for (auto const& [areaOrZone, yield] : FishZoneYields(item))
        {
            if (yield < floorChance)
                continue;
            uint32 zone = 0;
            if (!IsCapValidOpenWorldArea(areaOrZone, &zone))
                continue;
            AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaOrZone);
            if (!area || fishSkill < FishSkillFor(areaOrZone, area->zone))
                continue;
            ZoneTemplate const* zt = sGuildAdventureMgr.GetZone(zone);
            if (zt && zt->minLevel > level)
                continue;
            float const catchShare = float(Fishing::CatchChance(player, zone, area->zone ? areaOrZone : 0)) / 100.0f;
            bestOpen = std::max(bestOpen, yield * 150.0f * catchShare);
        }
        float schoolWeighted = 0.0f;
        float schoolActive = 0.0f;
        for (auto const& [goEntry, yield] : FarmSchoolYields(item))
        {
            if (yield < floorChance)
                continue;
            uint16 const req = SchoolFishSkill(goEntry);
            if (!req || fishSkill < req)
                continue;
            float const act = _schoolActiveSpawns.count(goEntry) ? _schoolActiveSpawns[goEntry] : 0.0f;
            if (act <= 0.0f)
                continue;
            schoolWeighted += yield * act;
            schoolActive += act;
        }
        float const schoolRate = schoolActive > 0.0f ? (schoolWeighted / schoolActive) * SchoolCatchesPerHour(schoolActive) : 0.0f;
        float const fishRate = std::max(bestOpen, schoolRate);
        if (fishRate > 0.0f && FishSourceDistance(player, item, minChance) >= 0.0f && fishRate > bestRate)
        {
            bestRate = fishRate;
            best = FarmSource::Fish;
        }
    }

    // 3. Creatures (drops, skinning, elites, creature-dropped containers).
    if (allowMobs)
    {
        int32 const level = player->GetLevel();
        int32 const margin = sBotSettings.Get(player, Setting::FarmLevelsBelow);
        int32 const normalLimit = NormalFarmLimit(level, margin);
        uint32 const effGroup = std::max<uint32>(1, groupSize);
        int32 const eliteLimit = effGroup >= 2 ? (level + 2) : (level - std::max<int32>(margin + 6, SoloEliteMarginMin));
        uint32 const skinSkill = groupSkinSkill ? groupSkinSkill : uint32(player->GetSkillValue(SKILL_SKINNING));
        float bestNormal = 0.0f;
        float bestElite = 0.0f;
        for (auto const& [creature, yield] : FarmYields(item))
        {
            if (yield < floorChance)
                continue;
            if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team) &&
                int32(k->second.maxLevel) <= normalLimit)
                bestNormal = std::max(bestNormal, yield);
            else if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team) &&
                int32(e->second.maxLevel) <= eliteLimit)
                bestElite = std::max(bestElite, yield);
        }
        for (auto const& [creature, yield] : SkinYields(item))
        {
            if (yield < floorChance)
                continue;
            if (auto k = _grindKinds.find(creature); k != _grindKinds.end() && IsAttackableBy(k->second.factionTemplate, team) &&
                int32(k->second.maxLevel) <= normalLimit && CanSkinWithSkill(skinSkill, k->second.maxLevel))
                bestNormal = std::max(bestNormal, yield);
            else if (auto e = _eliteKinds.find(creature); e != _eliteKinds.end() && IsAttackableBy(e->second.factionTemplate, team) &&
                int32(e->second.maxLevel) <= eliteLimit && CanSkinWithSkill(skinSkill, e->second.maxLevel))
                bestElite = std::max(bestElite, yield);
        }
        float const mobRate = bestNormal > 0.0f ? (bestNormal * KillsPerHourNormal) : (bestElite * KillsPerHourElite);
        if (mobRate > bestRate)
        {
            bestRate = mobRate;
            best = FarmSource::Mobs;
        }
    }

    if (outPerHour)
        *outPerHour = bestRate;
    return best;
}

FarmSearch Farming::FindGrounds(Player const* player, BotRuntime const& rt, uint32 item, std::size_t limit,
    bool allowElite, bool allowSkin, uint32 groupSize, uint32 groupSkinSkill)
{
    FarmSearch result;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    if (!proto)
    {
        result.problem = FarmProblem::UnknownItem;
        result.reason = Acore::StringFormat("item {} is unknown", item);
        return result;
    }

    std::unordered_map<uint32, float> const& dropYields = FarmYields(item);
    std::unordered_map<uint32, float> const& skinYields = SkinYields(item);
    result.kinds = uint32(dropYields.size() + skinYields.size());
    if (dropYields.empty() && skinYields.empty())
    {
        result.problem = FarmProblem::NoCreatures;
        FarmItem const info = InspectItem(item, player->GetTeamId(),
            float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f);
        if (info.hasNode)
            result.reason = Acore::StringFormat("no creature drops or skins {}: it is gathered from {} nodes (skill {})", proto->Name1,
                info.nodeSkill == SKILL_HERBALISM ? "Herbalism" : "Mining", uint32(info.nodeRequired));
        else if (info.hasFish)
            result.reason = Acore::StringFormat("no creature drops or skins {}: it is fished (Fishing {})", proto->Name1,
                uint32(info.fishSkill));
        else
            result.reason = Acore::StringFormat("no creature drops or skins {}", proto->Name1);
        return result;
    }

    uint8 const level = player->GetLevel();
    int32 const margin = sBotSettings.Get(player, Setting::FarmLevelsBelow);
    float const radius = std::max(10.0f, sBotSettings.GetFloat(player, Setting::FarmGroundRadius));
    uint32 const minSpawns = uint32(std::max(1, sBotSettings.Get(player, Setting::FarmMinSpawns)));
    float const maxDistance = sBotSettings.GetFloat(player, Setting::FarmMaxDistance);
    int32 const normalLimit = NormalFarmLimit(int32(level), margin);
    uint32 const effectiveGroup = std::max<uint32>(1, groupSize);
    int32 const eliteLimit = effectiveGroup >= 2 ? (int32(level) + 2) : (int32(level) - std::max<int32>(margin + 6, SoloEliteMarginMin));
    uint32 const skinSkill = groupSkinSkill ? groupSkinSkill : uint32(player->GetSkillValue(SKILL_SKINNING));
    result.levelLimit = uint8(std::clamp(normalLimit, 0, 255));
    float const minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    float const sourceFloor = SourceFloor(item, player->GetTeamId(), minChance);
    uint32 belowFloor = 0;

    struct ValidInfo
    {
        float yield = 0.0f;
        bool elite = false;
        bool skin = false;
    };
    std::unordered_map<uint32, ValidInfo> validNormal;
    std::unordered_map<uint32, ValidInfo> validElite;
    uint8 lowestNormal = 255;
    std::string lowestNormalName;
    uint8 lowestElite = 255;
    std::string lowestEliteName;
    bool hasSkinSource = false;
    bool skinSkillTooLow = false;

    auto registerKind = [&](uint32 entry, float yield, bool isSkin)
    {
        if (auto kind = _grindKinds.find(entry); kind != _grindKinds.end() &&
            WorldIndex::IsAttackableFaction(kind->second.factionTemplate, player))
        {
            if (isSkin)
            {
                hasSkinSource = true;
                if (!allowSkin || !CanSkinWithSkill(skinSkill, kind->second.maxLevel))
                {
                    skinSkillTooLow = true;
                    return;
                }
            }
            ++result.grindKinds;
            if (kind->second.maxLevel < lowestNormal)
            {
                lowestNormal = kind->second.maxLevel;
                lowestNormalName = kind->second.name;
            }
            if (int32(kind->second.maxLevel) <= normalLimit)
            {
                auto& v = validNormal[entry];
                v.yield += yield;
                v.skin = v.skin || isSkin;
            }
            return;
        }
        if (allowElite)
        {
            if (auto kind = _eliteKinds.find(entry); kind != _eliteKinds.end() &&
                WorldIndex::IsAttackableFaction(kind->second.factionTemplate, player))
            {
                if (isSkin)
                {
                    hasSkinSource = true;
                    if (!allowSkin || !CanSkinWithSkill(skinSkill, kind->second.maxLevel))
                    {
                        skinSkillTooLow = true;
                        return;
                    }
                }
                ++result.grindKinds;
                if (kind->second.maxLevel < lowestElite)
                {
                    lowestElite = kind->second.maxLevel;
                    lowestEliteName = kind->second.name;
                }
                if (int32(kind->second.maxLevel) <= eliteLimit)
                {
                    auto& v = validElite[entry];
                    v.yield += yield;
                    v.elite = true;
                    v.skin = v.skin || isSkin;
                }
            }
        }
    };

    for (auto const& [entry, yield] : dropYields)
    {
        if (yield < sourceFloor)
        {
            ++belowFloor;
            continue;
        }
        registerKind(entry, yield, false);
    }
    for (auto const& [entry, yield] : skinYields)
    {
        if (yield < sourceFloor)
        {
            ++belowFloor;
            continue;
        }
        registerKind(entry, yield, true);
    }

    // Prefer normal non-elite targets if available; fall back to elite targets when only elites are valid (or elite group).
    bool const useElites = validNormal.empty() && !validElite.empty();
    std::unordered_map<uint32, ValidInfo> const& valid = useElites ? validElite : validNormal;
    result.validKinds = uint32(valid.size());
    if (useElites)
        result.levelLimit = uint8(std::clamp(eliteLimit, 0, 255));

    if (lowestNormal < 255)
    {
        result.lowestLevel = lowestNormal;
        result.lowestName = lowestNormalName;
    }
    else if (lowestElite < 255)
    {
        result.lowestLevel = lowestElite;
        result.lowestName = lowestEliteName;
    }

    if (!result.grindKinds)
    {
        result.problem = FarmProblem::NotGrindable;
        if (hasSkinSource && skinSkillTooLow)
            result.reason = Acore::StringFormat("{} requires Skinning (skill too low or no skinner in the group)", proto->Name1);
        else if (belowFloor)
            result.reason = Acore::StringFormat("the creatures that drop {} give it at less than {:g}% per kill; a better source of it "
                "is used", proto->Name1, double(sourceFloor * 100.0f));
        else if (DungeonSource const ds = FindDungeonSource(item); ds.dungeonId)
            result.reason = Acore::StringFormat("{} drops in {} ({}): start a dungeon/raid run for it", proto->Name1, ds.dungeonName,
                ds.raid ? "raid" : "dungeon");
        else
            result.reason = Acore::StringFormat("only elites (needing a group), dungeon creatures or unattackable creatures give {}",
                proto->Name1);
        return result;
    }
    if (valid.empty())
    {
        result.problem = FarmProblem::TooHigh;
        if (lowestNormal == 255 && lowestElite < 255 && effectiveGroup == 1)
        {
            int32 const soloNeed = int32(lowestElite) + std::max<int32>(margin + 6, SoloEliteMarginMin);
            result.reason = Acore::StringFormat("only elite creatures drop/skin {} (lowest: {} level {}); needs level {} solo, or assign "
                "2-3 bots in a guild farm order to hunt elites as a group", proto->Name1, lowestEliteName, uint32(lowestElite), soloNeed);
        }
        else if (lowestNormal == 255 && lowestElite < 255)
        {
            result.reason = Acore::StringFormat("elite creatures for {} are too high (lowest: {} level {}, group limit level {})",
                proto->Name1, lowestEliteName, uint32(lowestElite), std::max(eliteLimit, 0));
        }
        else
        {
            result.reason = Acore::StringFormat("every creature that gives {} is above level {} ({} below its own level {}); the lowest is {} "
                "(level {}), so from level {} on", proto->Name1, std::max(normalLimit, 0), margin, uint32(level), result.lowestName,
                uint32(result.lowestLevel), std::max<uint32>(uint32(result.lowestLevel),
                    std::min<uint32>(uint32(result.lowestLevel) + uint32(std::max(0, margin)),
                        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))));
        }
        return result;
    }

    uint32 const now = getMSTime();
    uint32 const mapId = player->GetMapId();
    Region const here = GetRegion(player);
    std::vector<Target> targets;
    std::vector<Target> allTargets; // every spawn in reach, set aside and emptied ones too: the best ground for the item
    uint32 setAside = 0, emptied = 0, tooFar = 0;
    uint32 firstBack = 0;

    auto collectSpawns = [&](std::vector<MobSpawn> const& list, bool expectElite)
    {
        for (MobSpawn const& mob : list)
        {
            if (expectElite && (mob.patrol || !mob.elite))
                continue;
            auto vItr = valid.find(mob.spawn.entry);
            if (vItr == valid.end())
                continue;
            ++result.validSpawns;
            float const distance = player->GetExactDist2d(mob.spawn.x, mob.spawn.y);
            if (distance > SameLandMassDistance && GetRegionAt(mob.spawn.mapId, mob.spawn.x, mob.spawn.y, mob.spawn.z) != here)
                continue;
            ++result.localSpawns;
            if (maxDistance > 0.0f && distance > maxDistance)
            {
                ++tooFar;
                continue;
            }
            allTargets.push_back({ &mob, vItr->second.yield, distance, vItr->second.elite, vItr->second.skin });
            if (rt.IsAvoided(mob.spawn) || rt.IsInAvoidedArea(mob.spawn.mapId, mob.spawn.x, mob.spawn.y, level))
            {
                ++setAside;
                continue;
            }
            bool wait = false;
            for (BotRuntime::Farm::Emptied const& ground : rt.farm.emptied)
                if (ground.mapId == mapId && now < ground.until &&
                    std::hypot(ground.x - mob.spawn.x, ground.y - mob.spawn.y) <= radius)
                {
                    wait = true;
                    uint32 const left = ground.until - now;
                    firstBack = firstBack ? std::min(firstBack, left) : left;
                    break;
                }
            if (wait)
            {
                ++emptied;
                continue;
            }
            // A spawn whose creature is not there: dead and not back before the bot would be, or a place of a pool that
            // is not in use (of the six Devilsaur spawns of Un'Goro three pools of two keep one each alive; a farm group
            // sent to the other three stood at an empty spawn point and gave the ground up, Treetix's report).
            if (OrderService::IsSpawnDown(player, mob.spawn))
            {
                ++emptied;
                constexpr uint32 DownBackMs = 3 * MINUTE * IN_MILLISECONDS;
                firstBack = firstBack ? std::min(firstBack, DownBackMs) : DownBackMs;
                continue;
            }
            targets.push_back({ &mob, vItr->second.yield, distance, vItr->second.elite, vItr->second.skin });
        }
    };

    if (useElites)
        collectSpawns(sWorldIndex.GetStrongSpawns(mapId), true);
    else
        collectSpawns(sWorldIndex.GetMobSpawns(mapId), false);

    struct CrossContinentChoice
    {
        bool voyage = false;
        SpawnPoint spot;
        Region region = Region::None;
        uint32 spawns = 0;
        uint32 legs = 0;
        float groundYield = 0.0f;
        std::string name;
        std::string elsewhere;
        bool noWayOn = false; // every ground judged over there lies where it could not go on to from a landing (L15)
    };
    auto searchOtherContinents = [&]() -> CrossContinentChoice
    {
        constexpr std::size_t GroundsPerRegion = 3; // grounds per region that lie apart
        constexpr std::size_t CrossingChecks = 6;   // the best ones whose way on from the landing is judged
        struct AwayGround
        {
            float value = 0.0f;
            SpawnPoint spot;
            Region region = Region::None;
            uint32 spawns = 0;
            uint32 legs = 0;
            float groundYield = 0.0f;
        };
        CrossContinentChoice choice;
        std::vector<AwayGround> grounds;
        for (uint32 otherMap : OpenWorldMaps)
        {
            std::vector<Target> away;
            auto const& srcList = useElites ? sWorldIndex.GetStrongSpawns(otherMap) : sWorldIndex.GetMobSpawns(otherMap);
            for (MobSpawn const& mob : srcList)
            {
                if (useElites && (mob.patrol || !mob.elite))
                    continue;
                if (auto vItr = valid.find(mob.spawn.entry); vItr != valid.end())
                    away.push_back({ &mob, vItr->second.yield, 0.0f, vItr->second.elite, vItr->second.skin });
            }
            if (away.empty())
                continue;
            uint32 const neededAway = std::min(useElites ? 1u : minSpawns, std::max<uint32>(RankGrounds(away, radius), 1));
            // Per region the best grounds by rank, a few that lie apart: the best one may lie where the bot could not
            // go on to from a landing, another one of that region not (L15).
            std::vector<std::pair<Target const*, Region>> ranked;
            for (Target const& target : away)
            {
                if (target.spawns < neededAway)
                    continue;
                SpawnPoint const& spot = target.mob->spawn;
                Region const region = GetRegionAt(spot.mapId, spot.x, spot.y, spot.z);
                if (region == Region::None || region == here)
                    continue;
                ranked.emplace_back(&target, region);
            }
            std::stable_sort(ranked.begin(), ranked.end(),
                [](std::pair<Target const*, Region> const& a, std::pair<Target const*, Region> const& b) { return a.first->rank > b.first->rank; });
            std::unordered_map<uint8, std::vector<Target const*>> picksOf;
            for (auto const& [target, region] : ranked)
            {
                SpawnPoint const& spot = target->mob->spawn;
                std::vector<Target const*>& picks = picksOf[uint8(region)];
                if (picks.size() >= GroundsPerRegion)
                    continue;
                bool apart = true;
                for (Target const* pick : picks)
                    if (std::hypot(pick->mob->spawn.x - spot.x, pick->mob->spawn.y - spot.y) < 2.0f * radius)
                        apart = false;
                if (!apart)
                    continue;
                picks.push_back(target);
                if (choice.elsewhere.empty())
                    choice.elsewhere = ToString(region);
                int32 const legs = sWorldIndex.CountTravelLegs(here, region, player->GetTeamId());
                if (legs <= 0)
                    continue;
                AwayGround ground;
                ground.value = target->rank / float(legs);
                ground.spot = spot;
                ground.region = region;
                ground.spawns = target->spawns;
                ground.legs = uint32(legs);
                ground.groundYield = target->groundYield;
                grounds.push_back(ground);
            }
        }
        // The best by value from whose landing it could go on to it (for one leg NextTravelLink judges the arrival); a
        // few are looked at.
        std::stable_sort(grounds.begin(), grounds.end(), [](AwayGround const& a, AwayGround const& b) { return a.value > b.value; });
        std::size_t judged = 0;
        for (AwayGround const& ground : grounds)
        {
            if (judged++ >= CrossingChecks)
                break;
            if (!sWorldIndex.NextTravelLink(here, ground.region, player->GetTeamId(), player->GetMapId(), player->GetPositionX(),
                player->GetPositionY(), ground.spot.mapId, ground.spot.x, ground.spot.y, 0,
                sOrderService.ArrivalCheckFor(player, rt, ground.spot.mapId, ground.spot.x, ground.spot.y, ground.spot.z)))
            {
                choice.noWayOn = true;
                continue;
            }
            choice.voyage = true;
            choice.noWayOn = false;
            choice.spot = ground.spot;
            choice.region = ground.region;
            choice.spawns = ground.spawns;
            choice.legs = ground.legs;
            choice.groundYield = ground.groundYield;
            choice.elsewhere = ToString(ground.region);
            auto const& kindMap = useElites ? _eliteKinds : _grindKinds;
            if (auto kind = kindMap.find(ground.spot.entry); kind != kindMap.end())
                choice.name = kind->second.name;
            break;
        }
        return choice;
    };

    auto applyVoyage = [&](CrossContinentChoice const& choice, std::string const& why)
    {
        result.problem = FarmProblem::Elsewhere;
        result.elsewhere = choice.elsewhere;
        result.voyage = choice.voyage && maxDistance <= 0.0f;
        result.voyageSpot = choice.spot;
        result.voyageRegion = choice.region;
        result.voyageSpawns = choice.spawns;
        result.voyageLegs = choice.legs;
        result.voyageName = choice.name;
        result.reason = why;
    };

    if (!result.localSpawns)
    {
        CrossContinentChoice const choice = searchOtherContinents();
        if (choice.elsewhere.empty())
        {
            result.problem = FarmProblem::NotGrindable;
            result.reason = Acore::StringFormat("the creatures that give {} have no place in the open world", proto->Name1);
            return result;
        }
        applyVoyage(choice,
            (choice.voyage && maxDistance <= 0.0f) ?
            Acore::StringFormat("the creatures it can farm {} from live in {}: it travels there", proto->Name1, choice.elsewhere) :
            maxDistance > 0.0f ?
            Acore::StringFormat("the creatures it could farm {} from live in {}, farther than its farm orders reach ({:.0f} yd)",
                proto->Name1, choice.elsewhere, maxDistance) :
            choice.noWayOn ?
            Acore::StringFormat("the creatures it could farm {} from live in {}, and from where the ships, zeppelins and portals of "
                "its side land it could not go on to them", proto->Name1, choice.elsewhere) :
            Acore::StringFormat("the creatures it could farm {} from live in {}, and no ship, zeppelin or portal for its side leads "
                "there", proto->Name1, choice.elsewhere));
        return result;
    }

    uint32 const biggest = RankGrounds(targets, radius);
    uint32 const needed = std::min(useElites ? 1u : minSpawns, std::max<uint32>(biggest, 1));
    std::vector<uint32> order;
    for (uint32 i = 0; i < targets.size(); ++i)
        if (targets[i].spawns >= needed)
            order.push_back(i);

    // What a ground yields in a round, as the rank counts it, and the best ground for the item on this land mass: grounds
    // set aside or emptied count too. A ground under Farm.PoorGroundShare of it is not chosen: a worker of a guild farm
    // order for Solid Stone, its 3.21-a-round ground set aside after a failed walk, travelled 21 minutes to a ground of
    // 0.0024 a round (a 0.02 % drop) and turned back. With the good ground set aside the bot now waits for it or gives the
    // order back; an item every creature drops rarely (a world drop) still has its best ground.
    auto usefulOf = [](Target const& target)
    {
        return target.spawns ? target.groundYield * std::min(1.0f, UsefulSpawns / float(target.spawns)) : 0.0f;
    };
    bool const someLeftOut = allTargets.size() > targets.size();
    if (someLeftOut)
        RankGrounds(allTargets, radius);
    float bestUseful = 0.0f;
    for (Target const& target : someLeftOut ? allTargets : targets)
        if (target.spawns >= needed)
            bestUseful = std::max(bestUseful, usefulOf(target));
    int32 const poorPercent = std::clamp(sBotSettings.Get(player, Setting::FarmPoorGroundShare), 0, 100);
    float const poorBelow = bestUseful * float(poorPercent) / 100.0f;
    uint32 poor = 0;
    std::sort(order.begin(), order.end(), [&](uint32 a, uint32 b) { return targets[a].rank > targets[b].rank; });

    uint32 const togetherNow = sSquadService.CountTogether(player, 45.0f);
    uint32 const extraTogether = effectiveGroup > togetherNow ? (effectiveGroup - togetherNow) : 0u;
    std::vector<SpawnPoint const*> looked;
    uint32 refused = 0;
    bool found = false;
    for (uint32 index : order)
    {
        if (looked.size() >= MaxJudged || (found && result.grounds.size() >= limit))
            break;
        Target const& target = targets[index];
        SpawnPoint const& spot = target.mob->spawn;
        bool again = false;
        for (SpawnPoint const* other : looked)
            if (std::hypot(other->x - spot.x, other->y - spot.y) <= radius)
            {
                again = true;
                break;
            }
        if (again)
            continue;
        looked.push_back(&spot);

        float const useful = usefulOf(target);
        bool const poorGround = poorBelow > 0.0f && useful < poorBelow;
        ZoneTemplate const* zone = sGuildAdventureMgr.GetZone(sWorldIndex.GetSpawnZone(spot));
        Risk::SpotVerdict verdict;
        bool usable = false;
        if (!poorGround)
        {
            verdict = Risk::JudgeSpot(player, rt, spot, extraTogether);
            usable = verdict.usable && !(zone && zone->minLevel > level);
            // An elite farm group of 2+ bots intentionally hunts elites up to level+2; JudgeSpot adds +3 threat to elites
            // and flags patrolling elites as roamers, so allow elite group spots when not avoided and level-appropriate.
            if (!usable && target.elite && effectiveGroup >= 2 && !rt.IsInAvoidedArea(spot.mapId, spot.x, spot.y, level) &&
                int32(target.mob->maxLevel) <= eliteLimit && !(zone && zone->minLevel > level + 2))
                usable = true;
        }

        FarmGround ground;
        ground.spot = spot;
        ground.spawns = target.spawns;
        ground.yield = target.groundYield;
        ground.distance = target.distance;
        ground.usable = usable;
        ground.elite = target.elite;
        ground.skin = target.skin;
        ground.verdict = usable ? "" : poorGround ?
            Acore::StringFormat("it yields {:.3f} a round there, under {}% of the best ground for the item ({:.2f} a round)", useful,
                poorPercent, bestUseful) :
            !verdict.usable ? verdict.reason : "its zone begins above the bot's level";
        std::map<uint32, uint32> kinds;
        ground.minLevel = 255;
        for (Target const& other : targets)
            if (std::hypot(other.mob->spawn.x - spot.x, other.mob->spawn.y - spot.y) <= radius &&
                std::fabs(other.mob->spawn.z - spot.z) <= radius)
            {
                ++kinds[other.mob->spawn.entry];
                ground.patrol = std::max(ground.patrol, sWorldIndex.GetPatrolExtent(other.mob->spawn.spawnId));
                ground.minLevel = std::min(ground.minLevel, other.mob->minLevel);
                ground.maxLevel = std::max(ground.maxLevel, other.mob->maxLevel);
            }
        ground.kinds = uint32(kinds.size());
        uint32 most = 0;
        auto const& kindMap = target.elite ? _eliteKinds : _grindKinds;
        for (auto const& [entry, count] : kinds)
            if (count > most)
            {
                most = count;
                if (auto kind = kindMap.find(entry); kind != kindMap.end())
                    ground.name = kind->second.name;
            }
        if (poorGround)
            ++poor;
        else if (!usable)
            ++refused;
        if (usable && !found)
            result.grounds.insert(result.grounds.begin(), ground);
        else
            result.grounds.push_back(ground);
        found = found || usable;
    }
    if (result.grounds.size() > limit)
        result.grounds.resize(limit);

    if (!result.grounds.empty() && result.grounds.front().usable)
    {
        // If this continent only has sparse / low-yield spawns (e.g. 6 Felguard Sentries in Blasted Lands vs 140+
        // Satyrs in Felwood/Azshara), travel to a much richer reachable continent instead of idling over 1-2 mobs.
        FarmGround const& bestLocal = result.grounds.front();
        uint32 const sparseCluster = std::max<uint32>(minSpawns, 4);
        uint32 const sparseMap = std::max<uint32>(minSpawns * 2, 10);
        if (maxDistance <= 0.0f && (bestLocal.spawns < sparseCluster || result.localSpawns < sparseMap))
        {
            CrossContinentChoice const choice = searchOtherContinents();
            if (choice.voyage && choice.spawns >= sparseCluster && choice.groundYield >= bestLocal.yield * 2.0f)
            {
                applyVoyage(choice, Acore::StringFormat("much richer hunting grounds for {} live in {} ({} creatures at {} vs {} here): "
                    "it travels there", proto->Name1, choice.elsewhere, choice.spawns, choice.name, bestLocal.spawns));
                return result;
            }
        }
        result.problem = FarmProblem::None;
        return result;
    }
    // No usable ground on this continent right now: if all local spots are refused/avoided (or this continent only
    // had a handful of spawns that are now emptied), check whether another reachable continent has real grounds.
    if (maxDistance <= 0.0f && (!emptied || refused || setAside || result.localSpawns < std::max<uint32>(minSpawns * 2, 10)))
    {
        CrossContinentChoice const choice = searchOtherContinents();
        // Not to a ground over there that yields under the share of the best one here (the bot waits for that one).
        float const choiceUseful = choice.spawns ? choice.groundYield * std::min(1.0f, UsefulSpawns / float(choice.spawns)) : 0.0f;
        if (choice.voyage && (choice.spawns >= minSpawns || !emptied) && !(poorBelow > 0.0f && choiceUseful < poorBelow))
        {
            applyVoyage(choice, Acore::StringFormat("no usable hunting ground for {} is free here; better grounds live in {} ({} creatures at {}): "
                "it travels there", proto->Name1, choice.elsewhere, choice.spawns, choice.name));
            return result;
        }
    }
    if (emptied && !refused && !setAside)
    {
        result.problem = FarmProblem::Waiting;
        result.waitMs = firstBack;
        result.reason = Acore::StringFormat("it has emptied the hunting grounds for {} in its reach and waits for the creatures to come "
            "back", proto->Name1);
        return result;
    }
    result.problem = FarmProblem::Refused;
    if (tooFar && !refused && !setAside)
        result.reason = Acore::StringFormat("the creatures it could farm {} from are farther away than its farm orders reach ({:.0f} yd)",
            proto->Name1, maxDistance);
    else if (poor)
        result.reason = Acore::StringFormat("the good hunting grounds for {} are set aside or refused right now, and the others yield "
            "under {}% of the best one ({} refused, {} spawns at places it has set aside, {} grounds that yield too little)",
            proto->Name1, poorPercent, refused, setAside, poor);
    else
        result.reason = Acore::StringFormat("the risk rules keep it from every place where it could farm {} right now ({} looked at, {} "
            "spawns at places it has set aside)", proto->Name1, refused, setAside);
    return result;
}

std::vector<FarmItem> Farming::Search(std::string const& text, TeamId team, std::size_t limit, float minChance)
{
    EnsureDungeonIndex();
    std::vector<FarmItem> found;
    std::string const needle = Lower(text);
    if (needle.empty())
        return found;
    bool const number = std::all_of(needle.begin(), needle.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    uint32 const wantedId = number ? uint32(std::strtoul(needle.c_str(), nullptr, 10)) : 0;

    auto consider = [&](ItemTemplate const& proto) -> bool
    {
        FarmItem entry = InspectItem(proto.ItemId, team, minChance);
        if (!entry.farmable && !entry.dungeonId)
            return false;
        found.push_back(std::move(entry));
        return true;
    };

    if (number)
    {
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(wantedId))
            consider(*proto);
        return found;
    }

    struct Match
    {
        ItemTemplate const* proto;
        bool prefix;
        std::string name;
    };
    std::vector<Match> matches;
    for (uint32 item : _searchableItems)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!proto)
            continue;
        std::string name = Lower(proto->Name1);
        std::size_t const at = name.find(needle);
        if (at == std::string::npos)
            continue;
        matches.push_back({ proto, at == 0, std::move(name) });
    }
    std::sort(matches.begin(), matches.end(), [](Match const& a, Match const& b)
    {
        if (a.prefix != b.prefix)
            return a.prefix;
        if (a.name != b.name)
            return a.name < b.name;
        return a.proto->ItemId < b.proto->ItemId;
    });
    for (Match const& match : matches)
    {
        if (found.size() >= limit)
            break;
        consider(*match.proto);
    }
    return found;
}

std::vector<std::string> Farming::Describe(Player const* player, BotRuntime const& rt, uint32 item)
{
    std::vector<std::string> lines;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    if (!proto)
    {
        lines.push_back(Acore::StringFormat("item {} is unknown", item));
        return lines;
    }
    float const minChance = float(std::clamp(sBotSettings.Get(player, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
    FarmItem const info = InspectItem(item, player->GetTeamId(), minChance);
    FarmYieldEstimate const est = EstimateYields(item, player->GetTeamId(), minChance);
    lines.push_back(Acore::StringFormat("{} ({}) [{}]: lowest lvl {}, open-world kinds {}, suggested bots {}, best est {:.1f}/hr{}{}",
        proto->Name1, item, SourceTag(info), uint32(info.lowestLevel), info.kinds, uint32(info.suggestedBots), est.mobPerHour || est.elitePerHour || est.nodePerHour || est.fishPerHour ? info.bestPerHour : 0.0f,
        info.hasVendor ? Acore::StringFormat(", vendor {}c/{}", info.vendorPrice, info.vendorBundle) : std::string(),
        info.dungeonId ? Acore::StringFormat(", {}: {} (id {})", info.dungeonRaid ? "raid" : "dungeon", info.dungeonName, info.dungeonId) : std::string()));
    if (info.hasVendor)
    {
        FarmVendor const v = FindVendor(player, rt, item);
        lines.push_back(v.found ? Acore::StringFormat("  vendor: {} ({:.0f} yd away)", v.name, v.distance) : ("  vendor: " + v.reason));
    }
    if (info.hasNormal || info.hasSkin || info.hasElite)
        lines.push_back(Acore::StringFormat("  creatures: best {:.3f}/kill (est {:.1f}/hr normal, {:.1f}/hr elite group)",
            info.bestYield, est.mobPerHour, est.elitePerHour));
    if (info.hasNode)
    {
        float const ndDist = NodeSourceDistance(player, item, minChance);
        lines.push_back(Acore::StringFormat("  nodes: {} skill {}, up to {:.2f}/gather, {:.1f} active of {} spawns (est {:.1f}/hr{})",
            info.nodeSkill == SKILL_HERBALISM ? "Herbalism" : "Mining", uint32(info.nodeRequired), info.nodeYield,
            est.nodeActiveSpawns, est.nodeTotalSpawns, est.nodePerHour,
            ndDist >= 0.0f ? Acore::StringFormat("; {:.0f} yd for {}", ndDist, player->GetName()) :
                Acore::StringFormat("; {} lacks skill ({})", player->GetName(), uint32(player->GetSkillValue(info.nodeSkill)))));
    }
    if (info.hasFish)
    {
        float const fiDist = FishSourceDistance(player, item, minChance);
        lines.push_back(Acore::StringFormat("  fishing: from Fishing skill {}, up to {:.2f}/catch (est {:.1f}/hr: open water {:.1f}/hr, schools {:.1f}/hr across {:.1f} active{})",
            uint32(info.fishSkill), info.fishYield, est.fishPerHour, est.openWaterPerHour, est.schoolPerHour, est.schoolActiveSpawns,
            fiDist >= 0.0f ? Acore::StringFormat("; {:.0f} yd for {}", fiDist, player->GetName()) :
                Acore::StringFormat("; {} lacks Fishing ({})", player->GetName(), uint32(player->GetSkillValue(SKILL_FISHING)))));
    }
    if (info.hasContainer)
        lines.push_back(Acore::StringFormat("  inside: {} ({})", info.containerName, info.containerEntry));
    if (info.lowYield)
        lines.push_back(Acore::StringFormat("  low yield: every open-world source gives less than {:g}% per attempt (Farm.MinDropChance); no better source",
            double(minChance * 100.0f)));
    uint32 const groupSize = sSquadService.CountTogether(player, 60.0f);
    float chosenRate = 0.0f;
    FarmSource const chosen = BestSourceForBot(player, item, FarmSource::World, groupSize, 0, &chosenRate);
    lines.push_back(Acore::StringFormat("  choice for {} (lvl {}): {} ({:.1f}/hr)", player->GetName(), uint32(player->GetLevel()),
        chosen == FarmSource::Auto ? "none (requirements not met)" : SourceModeToken(chosen), chosenRate));
    FarmSearch const search = FindGrounds(player, rt, item, 5, true, true, groupSize);
    lines.push_back(Acore::StringFormat("  grounds for {} (lvl {}, group {}): {} total kinds, {} huntable, {} valid (<= lvl {}), {} map spawns",
        player->GetName(), uint32(player->GetLevel()), groupSize, search.kinds, search.grindKinds, search.validKinds,
        uint32(search.levelLimit), search.validSpawns));
    if (search.problem != FarmProblem::None)
        lines.push_back("  no hunting ground: " + search.reason);
    for (FarmGround const& ground : search.grounds)
        lines.push_back(Acore::StringFormat("  ground{}{} : {} at ({:.0f}, {:.0f}, {:.0f}) in {}, {:.0f} yd away: {} spawns (lvl {}-{}), "
            "{:.2f}/round{}: {}", ground.elite ? " [ELITE]" : "", ground.skin ? " [SKIN]" : "", ground.name, ground.spot.x, ground.spot.y,
            ground.spot.z, GetAreaName(sWorldIndex.GetSpawnZone(ground.spot)), ground.distance, ground.spawns, uint32(ground.minLevel),
            uint32(ground.maxLevel), ground.yield,
            ground.patrol > 0.0f ? Acore::StringFormat(", they patrol up to {:.0f} yd from their spawns", ground.patrol) : std::string(),
            ground.usable ? "usable" : "not usable (" + ground.verdict + ")"));
    return lines;
}

uint32 Farming::ActiveFarmItemOf(ObjectGuid character)
{
    if (GuildFarmOrder const* gfo = sFarming.ActiveOrderFor(character); gfo && gfo->item)
        return gfo->item;
    AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(character);
    GuildBot const* bot = guild ? guild->FindPlanned(character) : nullptr;
    if (bot && bot->order.type == OrderType::Farm && bot->order.zoneId)
        return bot->order.zoneId;
    if (guild)
    {
        ObjectGuid const leader = (bot && bot->order.type == OrderType::Dungeon) ? character : sSquadService.GetLeader(character);
        if (!leader.IsEmpty())
            if (uint32 const runItem = sOrderService.GetRunFarmItem(leader))
                return runItem;
    }
    return 0;
}

bool Farming::IsOrderItem(ObjectGuid character, uint32 item)
{
    return item && ActiveFarmItemOf(character) == item;
}

bool Farming::IsOrderContainer(ObjectGuid character, uint32 containerEntry)
{
    if (!containerEntry)
        return false;
    uint32 const farmItem = ActiveFarmItemOf(character);
    if (!farmItem)
        return false;
    std::unordered_map<uint32, float> const& containers = sFarming.ContainerYields(farmItem);
    return containers.find(containerEntry) != containers.end();
}

// ---------------------------------------------------------------------------------------------------------------
// Guild-wide farm orders
// ---------------------------------------------------------------------------------------------------------------

void Farming::ReleaseOrderWorkers(AdventureGuild& guild, GuildFarmOrder& order)
{
    if (order.eliteGroup || !order.squadLeader.IsEmpty())
        sSquadService.ClearFarmOrder(order.id);
    for (ObjectGuid const& worker : order.workers)
        sOrderService.ClearGuildFarmTask(worker, order.id);
    order.workers.clear();
    order.squadLeader.Clear();
    order.eliteGroup = false;
    (void)guild;
}

bool Farming::AddOrder(AdventureGuild& guild, uint32 item, uint32 targetStock, uint8 botCount,
    std::vector<ObjectGuid> const& assigned, FarmSource source, std::string& code, std::string& text, uint32* newId)
{
    std::string error;
    if (!CheckItem(item, guild.team, error, source))
    {
        code = "FARM_INVALID";
        text = error;
        return false;
    }
    if (assigned.size() > MaxBotsPerOrder)
    {
        code = "FARM_INVALID";
        text = Acore::StringFormat("At most {} bots can be assigned to one guild farm order.", uint32(MaxBotsPerOrder));
        return false;
    }
    std::vector<ObjectGuid> cleanAssigned;
    for (ObjectGuid const& g : assigned)
    {
        if (!guild.FindBot(g))
        {
            code = "UNKNOWN_BOT";
            text = "One of the selected bots does not belong to your guild.";
            return false;
        }
        if (std::find(cleanAssigned.begin(), cleanAssigned.end(), g) == cleanAssigned.end())
            cleanAssigned.push_back(g);
    }

    FarmItem const info = InspectItem(item, guild.team);
    GuildFarmOrder probe;
    probe.source = source;
    bool const vendorMode = EffectiveSource(probe, info) == FarmSource::Vendor;
    std::vector<GuildFarmOrder>& list = _guildOrders[guild.ownerAccount];
    if (list.size() >= MaxGuildOrders)
    {
        code = "FARM_LIMIT";
        text = Acore::StringFormat("You can have at most {} guild farm orders at a time.", MaxGuildOrders);
        return false;
    }
    if (vendorMode && !info.vendorUnlimited)
    {
        // Reserve stock already claimed by other pending vendor-buy orders for the same item.
        uint32 pendingVendor = 0;
        for (GuildFarmOrder const& existing : list)
            if (existing.item == item && EffectiveSource(existing, info) == FarmSource::Vendor && existing.targetStock > existing.progress)
                pendingVendor += existing.targetStock - existing.progress;
        uint32 const remaining = info.vendorStock > pendingVendor ? (info.vendorStock - pendingVendor) : 0u;
        if (!remaining)
        {
            code = "FARM_INVALID";
            text = pendingVendor
                ? Acore::StringFormat("{} already has a pending vendor buy order for all available stock ({}).", info.name, info.vendorStock)
                : Acore::StringFormat("{} is currently sold out at vendors (0 of {} in stock; waiting for restock).",
                    info.name, info.vendorMaxStock);
            return false;
        }
        if (!targetStock || targetStock > remaining)
            targetStock = remaining;
    }
    uint8 const clampedCount = vendorMode ? 1u : std::clamp<uint8>(botCount ? botCount : 1, 1, MaxBotsPerOrder);
    if (vendorMode && cleanAssigned.size() > 1)
        cleanAssigned.resize(1);

    GuildFarmOrder order;
    order.id = _nextOrderId++;
    order.ownerAccount = guild.ownerAccount;
    order.item = item;
    order.targetStock = targetStock;
    order.botCount = clampedCount;
    order.assigned = std::move(cleanAssigned);
    order.source = source;
    order.createdAt = uint32(GameTime::GetGameTime().count());
    if (newId)
        *newId = order.id;
    SaveOrder(order);
    list.push_back(std::move(order));
    _nextOrderTick[guild.ownerAccount] = 0;
    UpdateGuildOrders(guild);
    return true;
}

bool Farming::RemoveOrder(AdventureGuild& guild, uint32 orderId, std::string& text, bool userInitiated)
{
    auto mapItr = _guildOrders.find(guild.ownerAccount);
    if (mapItr == _guildOrders.end())
    {
        text = "No such guild farm order.";
        return false;
    }
    auto& list = mapItr->second;
    for (auto itr = list.begin(); itr != list.end(); ++itr)
    {
        if (itr->id == orderId)
        {
            uint32 const removedItem = itr->item;
            ReleaseOrderWorkers(guild, *itr);
            DeleteOrderRow(orderId);
            list.erase(itr);
            if (userInitiated)
                sCraftOrders.NoteDismissedFarm(guild.ownerAccount, removedItem);
            sGadvProtocol.PushFarmOrders(guild);
            return true;
        }
    }
    text = "No such guild farm order.";
    return false;
}

bool Farming::SetOrderTarget(uint32 owner, uint32 orderId, uint32 targetStock)
{
    auto mapItr = _guildOrders.find(owner);
    if (mapItr == _guildOrders.end())
        return false;
    for (GuildFarmOrder& order : mapItr->second)
    {
        if (order.id != orderId)
            continue;
        if (order.targetStock != targetStock)
        {
            order.targetStock = targetStock;
            SaveOrder(order);
            _nextOrderTick[owner] = 0;
        }
        return true;
    }
    return false;
}

void Farming::GiveBack(AdventureGuild& guild, uint32 orderId, ObjectGuid bot, std::string const& reason)
{
    auto mapItr = _guildOrders.find(guild.ownerAccount);
    if (mapItr == _guildOrders.end())
        return;
    for (GuildFarmOrder& order : mapItr->second)
    {
        if (order.id != orderId)
            continue;
        if (!std::erase(order.workers, bot))
            return;
        uint32 const now = getMSTime();
        _workerBars[BarKey(orderId, bot)] = now + WorkerBarMs;
        if (sSquadService.GetFarmOrder(bot) == orderId)
        {
            std::string err;
            sSquadService.Set(guild, bot, ObjectGuid::Empty, err);
        }
        if (order.squadLeader == bot)
        {
            sSquadService.ClearFarmOrder(order.id);
            order.squadLeader.Clear();
            order.eliteGroup = false;
        }
        if (order.giveBacks < 255)
            ++order.giveBacks;
        order.pickPauseUntil = now + (order.giveBacks >= GiveBacksBeforePause ? PickPauseLongMs : PickPauseShortMs);
        GuildBot const* worker = guild.FindBot(bot);
        std::string const name = worker ? worker->name : std::string("a bot");
        order.giveBackNote = Acore::StringFormat("{} gave it back: {}", name, reason);
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(order.item);
        LOG_INFO(ActivityLog, "activity: {} gives guild farm order #{} for {} back and goes back to its own order: {}; the order "
            "does not take it again for {} min{}", name, orderId, proto ? proto->Name1 : Acore::StringFormat("item {}", order.item),
            reason, WorkerBarMs / (MINUTE * IN_MILLISECONDS), order.giveBacks >= GiveBacksBeforePause ?
            Acore::StringFormat(", and it waits {} min before it takes another bot ({} gave it back without progress)",
                PickPauseLongMs / (MINUTE * IN_MILLISECONDS), uint32(order.giveBacks)) : std::string());
        RecordEvent(guild, "FARM", bot, Acore::StringFormat("{} gave guild farm order #{} for {} back: {}.", name, orderId,
            proto ? proto->Name1 : Acore::StringFormat("item {}", order.item), reason), 0, 0);
        sOrderService.ClearGuildFarmTask(bot, orderId);
        order.statusNote = order.giveBackNote;
        SaveOrderDisplay(guild, order);
        _nextOrderTick[guild.ownerAccount] = 0;
        sGadvProtocol.PushFarmOrders(guild);
        return;
    }
}

bool Farming::IsBarred(uint32 orderId, ObjectGuid bot, uint32 now) const
{
    auto itr = _workerBars.find(BarKey(orderId, bot));
    return itr != _workerBars.end() && now < itr->second;
}

std::vector<Farming::SourceSpot> const& Farming::SourceSpots(uint32 item)
{
    auto cached = _sourceSpots.find(item);
    if (cached != _sourceSpots.end())
        return cached->second;
    std::unordered_map<uint32, float> const& drops = FarmYields(item);
    std::unordered_map<uint32, float> const& skins = SkinYields(item);
    std::vector<SourceSpot>& spots = _sourceSpots[item];
    // Outland and Northrend while the level cap keeps them closed (no bot goes there: WorldIndex::IsRegionBeyondCap).
    bool const outlandClosed = sWorldIndex.IsRegionBeyondCap(Region::Outland);
    bool const northrendClosed = sWorldIndex.IsRegionBeyondCap(Region::Northrend);
    auto closed = [&](uint32 mapId, MobSpawn const& mob)
    {
        Region const region = GetRegionAt(mapId, mob.spawn.x, mob.spawn.y, mob.spawn.z);
        return (region == Region::Outland && outlandClosed) || (region == Region::Northrend && northrendClosed);
    };
    for (uint32 mapId : OpenWorldMaps)
    {
        for (MobSpawn const& mob : sWorldIndex.GetMobSpawns(mapId))
        {
            bool const drop = drops.count(mob.spawn.entry) > 0;
            if (!drop && !skins.count(mob.spawn.entry))
                continue;
            if (closed(mapId, mob))
                continue;
            auto kind = _grindKinds.find(mob.spawn.entry);
            if (kind == _grindKinds.end())
                continue;
            spots.push_back({ mapId, mob.spawn.x, mob.spawn.y, kind->second.maxLevel, kind->second.factionTemplate, false, drop });
        }
        for (MobSpawn const& mob : sWorldIndex.GetStrongSpawns(mapId))
        {
            if (mob.patrol || !mob.elite)
                continue;
            bool const drop = drops.count(mob.spawn.entry) > 0;
            if (!drop && !skins.count(mob.spawn.entry))
                continue;
            if (closed(mapId, mob))
                continue;
            auto kind = _eliteKinds.find(mob.spawn.entry);
            if (kind == _eliteKinds.end())
                continue;
            spots.push_back({ mapId, mob.spawn.x, mob.spawn.y, kind->second.maxLevel, kind->second.factionTemplate, true, drop });
        }
    }
    return spots;
}

float Farming::SourceDistance(Player* player, uint32 item, uint32 groupSize, bool skinWaived)
{
    uint32 const now = getMSTime();
    uint64 const key = (uint64(item) << 32) | uint64(player->GetGUID().GetCounter());
    if (auto cached = _sourceDistances.find(key); cached != _sourceDistances.end() && now < cached->second.until &&
        cached->second.mapId == player->GetMapId() && cached->second.level == player->GetLevel() &&
        cached->second.groupSize == groupSize && cached->second.skinWaived == skinWaived)
        return cached->second.distance;
    if (_sourceDistances.size() > 4096)
        _sourceDistances.clear();
    SourceDistanceEntry& entry = _sourceDistances[key];
    entry.until = now + SourceDistanceCacheMs;
    entry.mapId = player->GetMapId();
    entry.level = uint8(player->GetLevel());
    entry.groupSize = groupSize;
    entry.skinWaived = skinWaived;
    entry.distance = -1.0f;
    std::vector<SourceSpot> const& spots = SourceSpots(item);
    if (spots.empty())
        return -1.0f;
    int32 const level = player->GetLevel();
    int32 const margin = sBotSettings.Get(player, Setting::FarmLevelsBelow);
    int32 const normalLimit = NormalFarmLimit(level, margin);
    int32 const eliteLimit = groupSize >= 2 ? level + 2 : level - std::max<int32>(margin + 6, SoloEliteMarginMin);
    uint32 const skinSkill = player->GetSkillValue(SKILL_SKINNING);
    std::unordered_map<uint32, bool> attackable;
    float bestNormal = -1.0f;
    float bestElite = -1.0f;
    for (SourceSpot const& spot : spots)
    {
        if (int32(spot.maxLevel) > (spot.elite ? eliteLimit : normalLimit))
            continue;
        if (!spot.drop && !skinWaived && !CanSkinWithSkill(skinSkill, spot.maxLevel))
            continue;
        auto [aItr, fresh] = attackable.try_emplace(spot.factionTemplate, false);
        if (fresh)
            aItr->second = WorldIndex::IsAttackableFaction(spot.factionTemplate, player);
        if (!aItr->second)
            continue;
        float const distance = spot.mapId == player->GetMapId() ? player->GetExactDist2d(spot.x, spot.y) : OtherMapSourceYards;
        float& best = spot.elite ? bestElite : bestNormal;
        if (best < 0.0f || distance < best)
            best = distance;
    }
    // FindGrounds hunts elites only when no ordinary creature will do.
    entry.distance = bestNormal >= 0.0f ? bestNormal : bestElite;
    return entry.distance;
}

bool Farming::HasOpenOrder(uint32 owner, uint32 item) const
{
    auto mapItr = _guildOrders.find(owner);
    if (mapItr == _guildOrders.end())
        return false;
    for (GuildFarmOrder const& order : mapItr->second)
        if (order.item == item)
            return true;
    return false;
}

GuildFarmOrder const* Farming::ActiveOrderFor(ObjectGuid bot) const
{
    for (auto const& [owner, list] : _guildOrders)
        for (GuildFarmOrder const& order : list)
            if (std::find(order.workers.begin(), order.workers.end(), bot) != order.workers.end())
                return &order;
    return nullptr;
}

GuildFarmOrder const* Farming::FindOrder(uint32 orderId) const
{
    if (!orderId)
        return nullptr;
    for (auto const& [owner, list] : _guildOrders)
        for (GuildFarmOrder const& order : list)
            if (order.id == orderId)
                return &order;
    return nullptr;
}

void Farming::OnWorkerAcquired(ObjectGuid worker, uint32 item, uint32 count)
{
    if (!count || !item)
        return;
    for (auto& [owner, list] : _guildOrders)
        for (GuildFarmOrder& order : list)
            if (order.item == item && std::find(order.workers.begin(), order.workers.end(), worker) != order.workers.end())
            {
                order.progress += count;
                order.giveBacks = 0;
                CharacterDatabase.Execute("UPDATE ga_guild_farm_order SET progress = {} WHERE id = {}", order.progress, order.id);
                _nextOrderTick[owner] = 0;
                if (AdventureGuild* guild = sGuildAdventureMgr.FindGuild(owner))
                    sGadvProtocol.PushFarmOrders(*guild);
                return;
            }
}

void Farming::ForgetBot(ObjectGuid bot)
{
    for (auto& [owner, list] : _guildOrders)
        for (GuildFarmOrder& order : list)
        {
            std::erase(order.workers, bot);
            if (std::erase(order.assigned, bot) > 0)
                SaveOrder(order);
            if (order.squadLeader == bot)
            {
                sSquadService.ClearFarmOrder(order.id);
                order.squadLeader.Clear();
                order.eliteGroup = false;
            }
        }
}

std::vector<GuildFarmOrderView> Farming::DescribeOrders(AdventureGuild const& guild)
{
    std::vector<GuildFarmOrderView> views;
    auto mapItr = _guildOrders.find(guild.ownerAccount);
    if (mapItr == _guildOrders.end())
        return views;
    for (GuildFarmOrder const& order : mapItr->second)
    {
        GuildFarmOrderView view;
        view.order = order;
        FarmItem const info = InspectItem(order.item, guild.team);
        view.itemName = !info.name.empty() ? info.name : Acore::StringFormat("item {}", order.item);
        view.quality = info.quality;
        view.sourceTag = SourceTag(info);
        view.sourceMode = SourceModeToken(EffectiveSource(order, info));
        view.dungeonId = info.dungeonId;
        view.dungeonName = info.dungeonName;
        view.dungeonRaid = info.dungeonRaid;
        view.have = order.progress;
        for (ObjectGuid const& g : order.workers)
        {
            if (GuildBot const* bot = guild.FindBot(g))
            {
                if (!view.activeNames.empty())
                    view.activeNames += ", ";
                view.activeNames += bot->name;
            }
        }
        for (ObjectGuid const& g : order.assigned)
        {
            if (GuildBot const* bot = guild.FindBot(g))
            {
                if (!view.assignedNames.empty())
                    view.assignedNames += ", ";
                view.assignedNames += bot->name;
            }
        }
        view.note = order.statusNote;
        views.push_back(std::move(view));
    }
    return views;
}

void Farming::UpdateGuildOrders(AdventureGuild& guild)
{
    auto mapItr = _guildOrders.find(guild.ownerAccount);
    if (mapItr == _guildOrders.end() || mapItr->second.empty())
        return;

    uint32 const now = getMSTime();
    uint32& nextTick = _nextOrderTick[guild.ownerAccount];
    if (nextTick && now < nextTick)
        return;
    nextTick = now + GuildFarmTickMs;

    auto& orders = mapItr->second;
    bool changed = false;

    // Collect bots already committed to another guild farm order in this pass.
    auto claimedByOther = [&](ObjectGuid botGuid, uint32 selfOrderId) -> bool
    {
        for (GuildFarmOrder const& o : orders)
            if (o.id != selfOrderId && std::find(o.workers.begin(), o.workers.end(), botGuid) != o.workers.end())
                return true;
        return false;
    };

    auto botAvailable = [&](GuildBot const& bot, GuildFarmOrder const& order, bool explicitPick) -> Player*
    {
        if (bot.state != BotState::Active)
            return nullptr;
        Player* player = sGuildBotHolder.GetPlannedPlayer(bot.guid);
        if (!player || !player->IsInWorld() || player->IsDuringRemoveFromWorld())
            return nullptr;
        if (!sStorageService.HasAccess(player))
            return nullptr;
        if (sOrderService.IsInDungeonRun(guild, bot))
            return nullptr;
        if (claimedByOther(bot.guid, order.id))
            return nullptr;
        // It gave this order back a short while ago (Farming::GiveBack).
        if (IsBarred(order.id, bot.guid, now))
            return nullptr;
        // Must not belong to a permanent or quest-partner squad.
        ObjectGuid const sqLeader = sSquadService.GetLeader(bot.guid);
        if (!sqLeader.IsEmpty() && sSquadService.GetFarmOrder(bot.guid) != order.id)
            return nullptr;
        if (!sSquadService.GetMembers(bot.guid).empty() && sSquadService.GetLedFarmOrder(bot.guid) != order.id)
            return nullptr;

        if (!explicitPick)
        {
            // "Next free bot": AUTO or IDLE bots only.
            if (bot.order.type != OrderType::Auto && bot.order.type != OrderType::Idle)
                return nullptr;
        }
        else
        {
            // Explicitly selected bots pause AUTO/IDLE/LEVEL_ZONE/CRAFT/FARM, never DUNGEON or FOLLOW.
            if (bot.order.type == OrderType::Dungeon || bot.order.type == OrderType::Follow)
                return nullptr;
        }
        return player;
    };

    for (auto itr = orders.begin(); itr != orders.end();)
    {
        GuildFarmOrder& order = *itr;
        std::vector<ObjectGuid> const prevWorkers = order.workers;
        std::string const prevNote = order.statusNote;
        bool const prevGroup = order.eliteGroup;

        // 1. Check per-order completion (independent progress per order, not global guild storage stock).
        if (order.targetStock > 0 && order.progress >= order.targetStock)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(order.item);
            std::string const itemName = proto ? proto->Name1 : Acore::StringFormat("item {}", order.item);
            LOG_INFO(ActivityLog, "activity: guild farm order #{} for {} completed ({} of {})",
                order.id, itemName, order.progress, order.targetStock);
            RecordEvent(guild, "FARM", ObjectGuid::Empty, Acore::StringFormat("Guild farm order completed: {} ({} of {}).",
                itemName, order.progress, order.targetStock), 0, 0);
            ReleaseOrderWorkers(guild, order);
            DeleteOrderRow(order.id);
            itr = orders.erase(itr);
            changed = true;
            continue;
        }

        float const minChance = float(std::clamp(sBotSettings.GetForGuild(guild.ownerAccount, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
        FarmItem const info = InspectItem(order.item, guild.team, minChance);
        FarmSource const effMode = EffectiveSource(order, info);
        bool const vendorMode = effMode == FarmSource::Vendor;
        bool const creaturesAllowed = !vendorMode && (effMode == FarmSource::World || effMode == FarmSource::Auto || effMode == FarmSource::Mobs) &&
            (info.hasNormal || info.hasSkin || info.hasElite);
        bool const eliteOnly = creaturesAllowed && IsEliteOnlyOpenWorld(order.item, guild.team);
        bool const skinOnly = creaturesAllowed && NeedsSkinnerOnly(order.item, guild.team);
        bool const explicitMode = !order.assigned.empty();
        uint32 const want = explicitMode ? (vendorMode ? 1u : uint32(order.assigned.size())) :
            (vendorMode ? 1u : uint32(std::clamp<uint8>(order.botCount, 1, MaxBotsPerOrder)));

        // 2. Prune unavailable workers (or workers no longer in explicit assignment).
        for (auto wItr = order.workers.begin(); wItr != order.workers.end();)
        {
            GuildBot const* bot = guild.FindBot(*wItr);
            bool const stillAssigned = !explicitMode || std::find(order.assigned.begin(), order.assigned.end(), *wItr) != order.assigned.end();
            if (!bot || !stillAssigned || !botAvailable(*bot, order, explicitMode))
            {
                sOrderService.ClearGuildFarmTask(*wItr, order.id);
                if (sSquadService.GetFarmOrder(*wItr) == order.id)
                {
                    std::string err;
                    sSquadService.Set(guild, *wItr, ObjectGuid::Empty, err);
                }
                wItr = order.workers.erase(wItr);
            }
            else
                ++wItr;
        }

        // 3. Fill open worker slots (an auto-picked order waits a little after a worker gave it back).
        if (order.workers.size() < want && (explicitMode || now >= order.pickPauseUntil))
        {
            if (explicitMode)
            {
                for (ObjectGuid const& g : order.assigned)
                {
                    if (order.workers.size() >= want)
                        break;
                    if (std::find(order.workers.begin(), order.workers.end(), g) != order.workers.end())
                        continue;
                    if (GuildBot const* bot = guild.FindBot(g); bot && botAvailable(*bot, order, true))
                        order.workers.push_back(g);
                }
            }
            else
            {
                bool hasTank = false;
                bool hasHealer = false;
                bool hasSkinner = false;
                uint32 groupSkinSkill = 0;
                for (ObjectGuid const& g : order.workers)
                {
                    if (GuildBot const* b = guild.FindBot(g))
                    {
                        DungeonRole const role = sRoleService.EffectiveRole(*b);
                        hasTank = hasTank || role == DungeonRole::Tank;
                        hasHealer = hasHealer || role == DungeonRole::Healer;
                    }
                    if (Player* p = ObjectAccessor::FindConnectedPlayer(g))
                    {
                        groupSkinSkill = std::max<uint32>(groupSkinSkill, p->GetSkillValue(SKILL_SKINNING));
                        if (CanSkinWithSkill(p->GetSkillValue(SKILL_SKINNING), info.lowestLevel))
                            hasSkinner = true;
                    }
                }

                float const levellingReach = float(sBotSettings.GetForGuild(guild.ownerAccount, Setting::FarmGuildLevellingReach));
                while (order.workers.size() < want)
                {
                    ObjectGuid bestGuid;
                    int32 bestScore = std::numeric_limits<int32>::min();
                    for (auto const& [guid, bot] : guild.bots)
                    {
                        if (std::find(order.workers.begin(), order.workers.end(), guid) != order.workers.end())
                            continue;
                        Player* p = botAvailable(bot, order, false);
                        if (!p)
                            continue;
                        uint8 const lvl = p->GetLevel();
                        bool const canSkin = info.hasSkin && CanSkinWithSkill(p->GetSkillValue(SKILL_SKINNING), info.lowestLevel);
                        uint32 const effSkin = (want >= 2 && hasSkinner) ? std::max<uint32>(groupSkinSkill, p->GetSkillValue(SKILL_SKINNING)) :
                            uint32(p->GetSkillValue(SKILL_SKINNING));

                        int32 score = 0;
                        if (vendorMode)
                        {
                            // Vendor buy: always pick the free bot closest to a reachable faction-friendly vendor.
                            // Same-landmass exact distance dominates; small 150 yd tie-breaker prefers IDLE over AUTO.
                            static BotRuntime const emptyRuntime;
                            BotRuntime const* brt = sOrderService.GetRuntime(guid);
                            FarmVendor const v = FindVendor(p, brt ? *brt : emptyRuntime, order.item);
                            if (v.found)
                                score = 1000000 - int32(std::min(v.distance, 500000.0f)) + (bot.order.type == OrderType::Idle ? 150 : 0);
                            else if (v.voyage)
                                score = 100000 - int32(std::min<uint32>(v.voyageLegs, 10)) * 10000 + (bot.order.type == OrderType::Idle ? 150 : 0);
                            else
                                continue;
                        }
                        else
                        {
                            // FA-2 / FQ4: pick the highest-yield source THIS bot actually qualifies for (never teaches
                            // Mining, Herbalism or Fishing for a farm order).
                            float perHour = 0.0f;
                            FarmSource const picked = BestSourceForBot(p, order.item, effMode, want, effSkin, &perHour);
                            if (picked == FarmSource::Auto)
                                continue;
                            float source = -1.0f;
                            if (picked == FarmSource::Nodes)
                                source = NodeSourceDistance(p, order.item, minChance);
                            else if (picked == FarmSource::Fish)
                                source = FishSourceDistance(p, order.item, minChance);
                            else
                            {
                                if (skinOnly && want == 1 && !canSkin)
                                    continue;
                                source = SourceDistance(p, order.item, want, (want >= 2 && hasSkinner) || canSkin);
                            }
                            if (source < 0.0f)
                                continue;
                            bool const levelling = bot.order.type == OrderType::Auto &&
                                p->GetLevel() < sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
                            if (levelling && (levellingReach <= 0.0f || source > levellingReach))
                                continue;
                            if (!levelling)
                                score += 2000;
                            // Prefer the bot whose best source has the highest estimated yield/hr (FA-2).
                            score += int32(std::min(perHour * 40.0f, 40000.0f));
                            score -= int32(std::min(source, OtherMapSourceYards) / 10.0f);
                            if (picked == FarmSource::Mobs)
                            {
                                if (skinOnly && !hasSkinner && canSkin)
                                    score += 5000;
                                else if (info.hasSkin && canSkin)
                                    score += 350;
                                if (eliteOnly && want >= 2)
                                {
                                    DungeonRole const role = sRoleService.EffectiveRole(bot);
                                    if (role == DungeonRole::Tank && !hasTank)
                                        score += 600;
                                    else if (role == DungeonRole::Healer && !hasHealer)
                                        score += 500;
                                }
                            }
                            score += int32(lvl) * 2;
                        }
                        if (score > bestScore)
                        {
                            bestScore = score;
                            bestGuid = guid;
                        }
                    }
                    if (bestGuid.IsEmpty())
                        break;
                    order.workers.push_back(bestGuid);
                    if (GuildBot const* b = guild.FindBot(bestGuid))
                    {
                        DungeonRole const role = sRoleService.EffectiveRole(*b);
                        hasTank = hasTank || role == DungeonRole::Tank;
                        hasHealer = hasHealer || role == DungeonRole::Healer;
                    }
                    if (Player* p = ObjectAccessor::FindConnectedPlayer(bestGuid))
                    {
                        groupSkinSkill = std::max<uint32>(groupSkinSkill, p->GetSkillValue(SKILL_SKINNING));
                        if (CanSkinWithSkill(p->GetSkillValue(SKILL_SKINNING), info.lowestLevel))
                            hasSkinner = true;
                    }
                }
            }
        }

        // 4. Synchronize temporary elite farm squad when hunting elites with 2+ bots (never for node/fish workers).
        bool workersHuntMobs = false;
        if (!vendorMode && order.workers.size() >= 2 && info.hasElite)
        {
            for (ObjectGuid const& g : order.workers)
                if (Player* p = ObjectAccessor::FindConnectedPlayer(g))
                    if (BestSourceForBot(p, order.item, effMode, uint32(order.workers.size()), 0) == FarmSource::Mobs)
                    {
                        workersHuntMobs = true;
                        break;
                    }
        }
        bool const wantsGroup = workersHuntMobs && (eliteOnly || !info.hasNormal);
        if (wantsGroup)
        {
            // Keep existing squad leader if still in workers, else pick Tank first, then highest level.
            ObjectGuid leader = order.squadLeader;
            if (leader.IsEmpty() || std::find(order.workers.begin(), order.workers.end(), leader) == order.workers.end())
            {
                int32 bestLead = -1;
                for (ObjectGuid const& g : order.workers)
                {
                    GuildBot const* b = guild.FindBot(g);
                    Player* p = ObjectAccessor::FindConnectedPlayer(g);
                    int32 score = p ? int32(p->GetLevel()) : (b ? int32(b->snapshot.level) : 0);
                    if (b && sRoleService.EffectiveRole(*b) == DungeonRole::Tank)
                        score += 500;
                    if (score > bestLead)
                    {
                        bestLead = score;
                        leader = g;
                    }
                }
            }
            if (leader != order.squadLeader)
                sSquadService.ClearFarmOrder(order.id);
            order.squadLeader = leader;
            order.eliteGroup = true;
            for (ObjectGuid const& g : order.workers)
            {
                if (g == leader)
                    continue;
                if (sSquadService.GetLeader(g) != leader || sSquadService.GetFarmOrder(g) != order.id)
                {
                    std::string err;
                    sSquadService.Set(guild, g, leader, err, false, 0, order.id);
                }
            }
        }
        else if (order.eliteGroup || !order.squadLeader.IsEmpty())
        {
            sSquadService.ClearFarmOrder(order.id);
            order.squadLeader.Clear();
            order.eliteGroup = false;
        }

        // 5. Build clear status note for the UI (FQ4: name the missing gathering/fishing skill when no bot fits).
        if (order.workers.empty() && !order.giveBackNote.empty() && (now < order.pickPauseUntil || explicitMode))
            order.statusNote = now < order.pickPauseUntil ? Acore::StringFormat("{} (next bot in {} s)", order.giveBackNote,
                (order.pickPauseUntil - now) / IN_MILLISECONDS + 1) : order.giveBackNote;
        else if (order.workers.empty())
        {
            std::string gatherNeed;
            bool const wantNodes = info.hasNode && (effMode == FarmSource::World || effMode == FarmSource::Auto || effMode == FarmSource::Nodes);
            bool const wantFish = info.hasFish && (effMode == FarmSource::World || effMode == FarmSource::Auto || effMode == FarmSource::Fish);
            if (wantNodes)
                gatherNeed = Acore::StringFormat("{} {}+", info.nodeSkill == SKILL_HERBALISM ? "Herbalism" : "Mining", uint32(info.nodeRequired));
            if (wantFish)
                gatherNeed += (gatherNeed.empty() ? "" : " or ") + Acore::StringFormat("Fishing {}+", uint32(info.fishSkill));

            if (explicitMode)
                order.statusNote = "Assigned bot(s) busy or offline";
            else if (vendorMode)
                order.statusNote = "Waiting for a free AUTO/IDLE bot to visit a vendor";
            else if (!creaturesAllowed && !gatherNeed.empty())
                order.statusNote = Acore::StringFormat("Waiting for a free bot with {} (not taught for farm orders)", gatherNeed);
            else if (skinOnly)
                order.statusNote = Acore::StringFormat("Waiting for a free bot with Skinning (lvl {}+)", uint32(info.lowestLevel));
            else if (eliteOnly && want == 1)
                order.statusNote = Acore::StringFormat("Elite source: needs lvl {}+ solo, or set 2-3 bots for a group",
                    uint32(info.lowestLevel) + uint32(SoloEliteMarginMin));
            else if (eliteOnly)
                order.statusNote = Acore::StringFormat("Waiting for free bots (lvl {}+) for elite group",
                    info.lowestLevel > 2 ? uint32(info.lowestLevel - 2) : 1u);
            else
            {
                uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
                int32 const margin = sBotSettings.GetForGuild(guild.ownerAccount, Setting::FarmLevelsBelow);
                uint32 need = uint32(info.lowestLevel) + uint32(std::max(0, margin));
                if (info.lowestLevel <= cap)
                    need = std::min(need, cap);
                order.statusNote = !gatherNeed.empty()
                    ? Acore::StringFormat("Waiting for a free bot with {} or lvl {}+", gatherNeed, need)
                    : Acore::StringFormat("Waiting for a free AUTO/IDLE bot (lvl {}+)", need);
            }
            // FA-1: record a throttled "nothing to farm / no eligible worker" event when an order has no workers.
            if (!explicitMode && !vendorMode)
            {
                uint32& lastNothing = _nothingEvents[order.id];
                if (!lastNothing || getMSTimeDiff(lastNothing, now) >= NothingEventQuietMs)
                {
                    lastNothing = now;
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(order.item);
                    std::string const itemName = proto ? proto->Name1 : Acore::StringFormat("item {}", order.item);
                    RecordEvent(guild, "FARM", ObjectGuid::Empty, Acore::StringFormat("Guild farm order #{} for {}: {}.",
                        order.id, itemName, order.statusNote), 0, 0);
                }
            }
        }
        else if (vendorMode)
        {
            std::string vendorDetail = "Buying from vendor into guild storage";
            if (!order.workers.empty())
            {
                if (Player* wp = ObjectAccessor::FindConnectedPlayer(order.workers.front()); wp && wp->IsInWorld())
                {
                    static BotRuntime const emptyRuntime;
                    BotRuntime const* brt = sOrderService.GetRuntime(wp->GetGUID());
                    FarmVendor const v = FindVendor(wp, brt ? *brt : emptyRuntime, order.item);
                    if (v.found)
                    {
                        std::string const zone = GetAreaName(sWorldIndex.GetSpawnZone(v.spot));
                        vendorDetail = Acore::StringFormat("Buying from {} ({}, {:.0f} yd)",
                            v.name.empty() ? "vendor" : v.name, zone.empty() ? "open world" : zone, v.distance);
                    }
                    else if (v.voyage)
                        vendorDetail = Acore::StringFormat("Travelling to {} for vendor {}",
                            v.elsewhere, v.name.empty() ? "vendor" : v.name);
                    else if (!v.reason.empty())
                        vendorDetail = v.reason;
                }
            }
            order.statusNote = std::move(vendorDetail);
        }
        else if (order.eliteGroup)
        {
            GuildBot const* leadBot = guild.FindBot(order.squadLeader);
            order.statusNote = Acore::StringFormat("Elite farm group ({} bots, leader: {})", order.workers.size(),
                leadBot ? leadBot->name : "?");
        }
        else
        {
            // Name the active source type for clarity in the guild farm UI.
            char const* verb = "Farming";
            if (Player* wp = ObjectAccessor::FindConnectedPlayer(order.workers.front()); wp && wp->IsInWorld())
            {
                FarmSource const ws = BestSourceForBot(wp, order.item, effMode, uint32(order.workers.size()), 0);
                if (ws == FarmSource::Nodes)
                    verb = info.nodeSkill == SKILL_HERBALISM ? "Gathering herbs" : "Mining veins";
                else if (ws == FarmSource::Fish)
                    verb = "Fishing";
            }
            order.statusNote = Acore::StringFormat("{} ({} of {} bot{})", verb, order.workers.size(), want, want == 1 ? "" : "s");
        }

        // A bot that takes the order: an event for the owner, once per bot and order in StartEventQuietMs (FA-1).
        for (ObjectGuid const& g : order.workers)
        {
            if (std::find(prevWorkers.begin(), prevWorkers.end(), g) != prevWorkers.end())
                continue;
            uint32& lastStart = _startEvents[BarKey(order.id, g)];
            if (lastStart && getMSTimeDiff(lastStart, now) < StartEventQuietMs)
                continue;
            lastStart = now;
            GuildBot const* bot = guild.FindBot(g);
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(order.item);
            std::string const itemName = proto ? proto->Name1 : Acore::StringFormat("item {}", order.item);
            std::string const goal = order.targetStock ? Acore::StringFormat(" ({} of {})", order.progress, order.targetStock) : std::string();
            RecordEvent(guild, "FARM", g, Acore::StringFormat("{} takes guild farm order #{}: {}{}{}.", bot ? bot->name : "A bot",
                order.id, itemName, goal, vendorMode ? " from a vendor" : ""), 0, 0);
            LOG_INFO(ActivityLog, "activity: {} takes guild farm order #{} for {}{} ({} of {} bots)", bot ? bot->name : "a bot",
                order.id, itemName, goal, order.workers.size(), want);
        }

        if (order.workers != prevWorkers || order.statusNote != prevNote || order.eliteGroup != prevGroup)
        {
            changed = true;
            // The give-back pause counts down in the note: the database gets it only when more than the count changes.
            if (order.workers != prevWorkers || order.eliteGroup != prevGroup || StableNote(order.statusNote) != StableNote(prevNote))
                SaveOrderDisplay(guild, order);
        }
        ++itr;
    }

    if (changed)
        sGadvProtocol.PushFarmOrders(guild);
}
