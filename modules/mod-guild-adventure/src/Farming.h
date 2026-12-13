/*
 * Farming: where an item can be farmed or bought (per-bot FARM and guild-wide farm orders, docs/orders.md "Farm orders").
 *
 * Supports:
 *   - open-world creature drops (creature_loot_template + reference_loot_template), normal and elite;
 *   - open-world skinning drops (skinning_loot_template + reference_loot_template), normal and elite;
 *   - mining veins and herbs (gameobject_loot_template, by-products such as gems and Arcane Crystal included);
 *   - fishing: open water by zone (fishing_loot_template) and schools of fish (their gameobject loot);
 *   - containers a creature drops (item_loot_template, spell_loot_template of clams): their content counts as a drop;
 *   - open-world vendors selling the item for gold (paid from the guild bank into guild storage);
 *   - dungeon / raid drop discovery (maps items to their DungeonPlan so the UI can jump to the Dungeon Run window);
 *   - guild-wide farm orders (ga_guild_farm_order): auto-assigning N free AUTO/IDLE bots or specific assigned bots,
 *     automatically forming a temporary in-memory farm squad (2..5 bots) for elite open-world sources.
 *
 * World thread only.
 */

#ifndef MOD_GUILD_ADVENTURE_FARMING_H
#define MOD_GUILD_ADVENTURE_FARMING_H

#include "Define.h"
#include "ObjectGuid.h"
#include "SharedDefines.h"
#include "WorldIndex.h"
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Player;
struct ItemTemplate;

namespace GuildAdventure
{
    struct AdventureGuild;
    struct BotRuntime;
    struct GuildBot;

    // Why a bot has no hunting ground for an item.
    enum class FarmProblem : uint8
    {
        None,          // it has one
        UnknownItem,
        NoCreatures,   // no creature drops, skins or holds it in a container (it is gathered, fished, crafted, a quest's)
        NotGrindable,  // only dungeon creatures, elites needing a group/skinner, or unattackable creatures give it
        TooHigh,       // every creature that gives it is above the bot's level limit
        Elsewhere,     // the creatures it can farm it from live on another land mass: it travels there
                       // (FarmSearch::voyage), or cannot (no ship, zeppelin or portal for its side)
        Waiting,       // every ground in reach is emptied: the creatures are not back yet
        Refused        // every ground in reach is set aside or the risk model keeps the bot from it
    };

    // A hunting ground: its middle (a real spawn, so the planner can set it aside), what stands there.
    struct FarmGround
    {
        SpawnPoint spot;
        uint32 spawns = 0;         // targets within the radius
        uint32 kinds = 0;          // kinds of creature among them
        float yield = 0.0f;        // items a round over all of them brings, on average
        float distance = 0.0f;     // from the bot, yards
        uint8 minLevel = 0;        // of the creatures there
        uint8 maxLevel = 0;
        std::string name;          // the kind most of them are
        bool usable = false;       // the risk model lets the bot work there now
        bool elite = false;        // elite creatures (needs a farm group or high level margin)
        bool skin = false;         // obtained by skinning the creatures there
        float patrol = 0.0f;       // the farthest one of them walks from its spawn on its patrol path (0: they stand)
        std::string verdict;       // not usable: why
    };

    // An open-world vendor selling a farmable item for gold.
    struct FarmVendor
    {
        bool found = false;
        SpawnPoint spot;
        std::string name;
        uint32 price = 0;
        uint32 bundle = 1;
        float distance = 0.0f;
        bool voyage = false;
        SpawnPoint voyageSpot;
        Region voyageRegion = Region::None;
        std::string elsewhere;
        uint32 voyageLegs = 0;
        std::string reason;
    };

    struct FarmSearch
    {
        FarmProblem problem = FarmProblem::UnknownItem;
        std::vector<FarmGround> grounds;   // best first; the first one passed the risk model
        uint32 kinds = 0;                  // kinds of creature that give the item at all (drop or skin)
        uint32 grindKinds = 0;             // ... that a bot/group of this side can hunt in the open world
        uint32 validKinds = 0;             // ... at or below the level limit
        uint32 validSpawns = 0;            // their spawns on the bot's map ...
        uint32 localSpawns = 0;            // ... and of those the ones on its land mass
        uint8 levelLimit = 0;              // the bot's level limit for the best matching tier
        uint8 lowestLevel = 0;             // TooHigh: the lowest level of a creature it could hunt for it ...
        std::string lowestName;            // ... and its name
        std::string elsewhere;             // Elsewhere: where ("Kalimdor")
        bool voyage = false;               // Elsewhere: the bot can travel there; the best ground over there:
        SpawnPoint voyageSpot;
        Region voyageRegion = Region::None;
        std::string voyageName;            // the kind of creature at it
        uint32 voyageSpawns = 0;
        uint32 voyageLegs = 0;             // ships, zeppelins and portals on the way
        uint32 waitMs = 0;                 // Waiting: until the first emptied ground counts again
        std::string reason;                // one sentence for the leader ("" when there is a ground)
    };

    // Chosen acquisition method for a guild farm order when an item has multiple sources.
    enum class FarmSource : uint8
    {
        Auto   = 0, // best-yield open-world source a bot can work, else vendor
        World  = 1, // any open-world source (mobs, skinning, elites, nodes, fishing) — best yield/hr
        Vendor = 2, // open-world faction-friendly vendor (nearest free bot buys into guild storage)
        Mobs   = 3, // open-world creatures only (drops, skinning, elites, creature containers)
        Nodes  = 4, // gathering nodes only (Mining veins / Herbalism herbs)
        Fish   = 5  // fishing only (open water and schools of fish)
    };

    // Estimated hourly yields across source types (FA-2, FA-8 ".ga admin farm").
    struct FarmYieldEstimate
    {
        float mobPerHour = 0.0f;       // best normal / skin / creature-container mob source (est. items/hr)
        float elitePerHour = 0.0f;     // best elite-group mob source (est. items/hr)
        float nodePerHour = 0.0f;      // best gathering node source (pool-adjusted est. items/hr)
        float fishPerHour = 0.0f;      // best fishing source: max(openWaterPerHour, schoolPerHour)
        float openWaterPerHour = 0.0f; // open-water fishing only (est. items/hr)
        float schoolPerHour = 0.0f;    // fishing schools only (pool-adjusted est. items/hr)
        uint32 nodeTotalSpawns = 0;    // spawns of matching node kinds within the level cap
        float nodeActiveSpawns = 0.0f; // expected concurrent spawns within cap (pool_template.max_limit)
        float schoolActiveSpawns = 0.0f;
        float bestFishYield = 0.0f;    // best yield per catch (open water or school)
    };

    // A row of the item picker (GADV FARM_ITEMS).
    struct FarmItem
    {
        uint32 item = 0;
        std::string name;
        uint8 quality = 0;
        uint16 itemLevel = 0;
        uint8 itemClass = 0;
        uint32 maxStack = 1;
        uint8 lowestLevel = 0;     // lowest open-world creature level (0 if vendor/dungeon only)
        uint32 kinds = 0;          // open-world creature kinds (normal + skin + elite)
        bool hasNormal = false;    // open-world non-elite direct drop
        bool hasSkin = false;      // open-world skinning drop (normal or elite)
        bool hasElite = false;     // open-world elite creature drop or elite skin
        bool hasVendor = false;    // open-world faction-friendly vendor sells it for gold
        float bestYield = 0.0f;    // the most a kill of one of those open-world kinds gives of it (drops or skins, items per kill)
        uint32 vendorPrice = 0;    // copper per bundle
        uint32 vendorBundle = 1;
        bool vendorUnlimited = false; // true if any friendly open-world vendor sells unlimited stock (maxcount == 0)
        uint32 vendorStock = 0;    // live available items across friendly vendors when !vendorUnlimited
        uint32 vendorMaxStock = 0; // max capacity across friendly vendors when !vendorUnlimited
        std::string vendorLabel;   // primary vendor name + zone (or "Multiple vendors")
        uint32 dungeonId = 0;      // best matching dungeon/raid plan id (0 if none)
        std::string dungeonName;
        bool dungeonRaid = false;
        bool dungeonSupported = false;
        uint8 suggestedBots = 1;   // 3 for elite-only open-world items, else 1
        bool hasNode = false;      // an open-world mining vein or herb holds it
        uint16 nodeSkill = 0;      // SKILL_MINING or SKILL_HERBALISM of the easiest such node
        uint16 nodeRequired = 0;   // the skill that node asks for
        float nodeYield = 0.0f;    // the most one gather of such a node gives of it
        bool hasFish = false;      // fished in open water or from a school of fish
        uint16 fishSkill = 0;      // the least Fishing skill that catches it somewhere (25 % catch chance)
        float fishYield = 0.0f;    // the most one catch (open water or school) gives of it
        bool hasContainer = false; // it lies in a container an open-world creature drops or that is fished
        uint32 containerEntry = 0; // the best such container
        std::string containerName;
        float bestPerHour = 0.0f;  // estimated items/hour of the best open-world source
        bool lowYield = false;     // every source gives it at less than Farm.MinDropChance (FQ3: still offered)
        bool farmable = false;     // true when any of the sources above is there
    };

    // Persistent guild-wide farm order (ga_guild_farm_order) plus live runtime worker tracking.
    struct GuildFarmOrder
    {
        uint32 id = 0;
        uint32 ownerAccount = 0;
        uint32 item = 0;
        uint32 targetStock = 0;            // 0 = continuous until removed; > 0 = items to acquire for THIS order
        uint32 progress = 0;               // items acquired so far by THIS order's workers (persisted)
        uint8 botCount = 1;                // 1..5 when assigned is empty
        std::vector<ObjectGuid> assigned;  // explicit bot guids (empty = auto-pick free AUTO/IDLE bots)
        FarmSource source = FarmSource::Auto;
        uint32 createdAt = 0;

        // Runtime only (not stored in DB).
        std::vector<ObjectGuid> workers;   // bots currently working this order
        ObjectGuid squadLeader;            // leader of temporary elite farm group (empty when not grouped)
        bool eliteGroup = false;           // true while a temporary elite farm squad is active
        std::string statusNote;            // short live status for the UI
        uint8 giveBacks = 0;               // workers that gave it back since its last progress (Farming::GiveBack)
        uint32 pickPauseUntil = 0;         // getMSTime(): no new auto-picked worker before this (after a give-back)
        std::string giveBackNote;          // who gave it back last and why (the UI's note while it waits)
    };

    struct GuildFarmOrderView
    {
        GuildFarmOrder order;
        std::string itemName;
        uint8 quality = 1;
        uint32 have = 0;
        std::string sourceTag;
        std::string sourceMode;    // "world" or "vendor" (effective mode of this order)
        std::string activeNames;
        std::string assignedNames;
        uint32 dungeonId = 0;
        std::string dungeonName;
        bool dungeonRaid = false;
        std::string note;
    };
}

class Farming
{
public:
    static Farming& Instance();

    static constexpr std::size_t MaxGuildOrders = 30;
    static constexpr uint8 MaxBotsPerOrder = 5;

    // Startup and ".ga reload" (world thread, after WorldIndex::Build): loot tables, skins, elites and vendors.
    void Load();
    // Startup and ".ga reload" (world thread, after GuildAdventureMgr::LoadState): ga_guild_farm_order.
    void LoadOrders();

    // Average items per kill from creature_loot_template + reference_loot_template.
    std::unordered_map<uint32, float> const& Yields(uint32 item);
    float YieldOf(uint32 creatureEntry, uint32 item);

    // Average items per skin from skinning_loot_template + reference_loot_template.
    std::unordered_map<uint32, float> const& SkinYields(uint32 item);
    float SkinYieldOf(uint32 creatureEntry, uint32 item);

    // What a kill gives of an item, its drops plus what the containers it drops hold of it (FA-5, a clam's pearl).
    std::unordered_map<uint32, float> const& FarmYields(uint32 item);
    float FarmYieldOf(uint32 creatureEntry, uint32 item);
    // Per opening: container item entry -> items of it inside (item_loot_template and a clam's spell loot).
    std::unordered_map<uint32, float> const& ContainerYields(uint32 item);

    // Gathering nodes (FA-3): gameobject entry -> items of it per gather; only open-world veins and herbs.
    struct NodeKind
    {
        uint16 skill = 0;      // SKILL_MINING or SKILL_HERBALISM
        uint16 required = 0;   // the skill the node asks for
        uint32 lootId = 0;
        bool withinCap = false; // a spawn of it lies within the content of the level cap
        uint32 totalSpawns = 0; // open-world spawns within the level cap
        float activeSpawns = 0.0f; // expected concurrent spawns within cap (accounting for pool_template.max_limit)
    };
    std::unordered_map<uint32, float> const& NodeYields(uint32 item);
    float NodeYieldOf(uint32 goEntry, uint32 item);
    [[nodiscard]] NodeKind const* NodeKindOf(uint32 goEntry) const;
    // Schools of fish (FA-4): gameobject entry of the fishing hole -> items of it per catch (direct only / with containers).
    std::unordered_map<uint32, float> const& SchoolYields(uint32 item);
    std::unordered_map<uint32, float> const& FarmSchoolYields(uint32 item);
    float SchoolYieldOf(uint32 goEntry, uint32 item);
    // Open-water fishing (FA-4): area or zone id -> items of it per catch (direct + fished containers).
    std::unordered_map<uint32, float> const& FishZoneYields(uint32 item);
    // The Fishing skill a school asks for: the lowest over its open-world spawns within the level cap (0: none).
    uint16 SchoolFishSkill(uint32 goEntry);
    // The Fishing skill an area or zone asks for (25 % catch chance; Fishing::CatchChance).
    static uint16 FishSkillOfArea(uint32 areaId, uint32 zoneId);
    // FQ3: a source that gives an item at less than `minChance` per kill/gather/catch is no source when the item has a
    // better one (a vendor, a node, a school, open water, a creature at or above `minChance`); else every source counts (0).
    float SourceFloor(uint32 item, TeamId team, float minChance);
    // Estimated hourly yields across every source of `item` (FA-2, FA-8).
    GuildAdventure::FarmYieldEstimate EstimateYields(uint32 item, TeamId team, float minChance = -1.0f);
    // Best open-world source type for `player` under `orderSource` (Nodes, Fish, Mobs, or Auto when none fits).
    // Respects FQ4 (never picks Nodes/Fish without the bot's real skill) and prefers highest estimated yield/hr.
    GuildAdventure::FarmSource BestSourceForBot(Player const* player, uint32 item, GuildAdventure::FarmSource orderSource,
        uint32 groupSize = 1, uint32 groupSkinSkill = 0, float* outPerHour = nullptr);
    // Straight-line yards from `player` to the nearest cap-valid node / fishing spot it has the skill for (< 0: none).
    float NodeSourceDistance(Player const* player, uint32 item, float minChance = -1.0f);
    float FishSourceDistance(Player const* player, uint32 item, float minChance = -1.0f);

    // Full source inspection for one item (normal, skin, elite, vendor, dungeon/raid).
    // `minChance` < 0: the conf default of Farm.MinDropChance.
    GuildAdventure::FarmItem InspectItem(uint32 item, TeamId team, float minChance = -1.0f);
    // Compact source tag string for protocol/UI (e.g. "mob", "elite,skin", "vendor", "dungeon", "raid").
    static std::string SourceTag(GuildAdventure::FarmItem const& info);
    static char const* SourceModeToken(GuildAdventure::FarmSource source);
    static GuildAdventure::FarmSource ParseSourceMode(std::string const& text);
    static GuildAdventure::FarmSource EffectiveSource(GuildAdventure::GuildFarmOrder const& order, GuildAdventure::FarmItem const& info);

    // Vendor lookup for open-world vendor purchases.
    [[nodiscard]] bool HasVendorSource(uint32 item, TeamId team) const;
    void QueryVendorStock(uint32 item, TeamId team, bool& unlimited, uint32& available, uint32& maxStock, std::string& label) const;
    GuildAdventure::FarmVendor FindVendor(Player const* player, GuildAdventure::BotRuntime const& rt, uint32 item) const;

    // Whether a farm order (personal or guild) can be created for `item` under `source`.
    bool CheckItem(uint32 item, TeamId team, std::string& error, GuildAdventure::FarmSource source = GuildAdventure::FarmSource::Auto);

    // Hunting grounds for one bot (or an elite farm group of `groupSize`, with optional `groupSkinSkill` of the best
    // skinner in the group; 0 uses `player`'s own Skinning skill).
    GuildAdventure::FarmSearch FindGrounds(Player const* player, GuildAdventure::BotRuntime const& rt, uint32 item,
        std::size_t limit = 5, bool allowElite = false, bool allowSkin = true, uint32 groupSize = 1,
        uint32 groupSkinSkill = 0);

    // The item picker: searches normal drops, skinning drops, elite drops, vendor items, and dungeon/raid drops.
    std::vector<GuildAdventure::FarmItem> Search(std::string const& text, TeamId team, std::size_t limit,
        float minChance = -1.0f);

    // For ".ga admin farm": the sources of an item and the grounds of a character, spelled out.
    std::vector<std::string> Describe(Player const* player, GuildAdventure::BotRuntime const& rt, uint32 item);

    // True for a guild character currently farming `item` (personal FARM order, active guild farm order, or dungeon farm).
    static bool IsOrderItem(ObjectGuid character, uint32 item);
    // Item entry currently farmed by `character` (0 when none).
    static uint32 ActiveFarmItemOf(ObjectGuid character);
    // True when `character` is actively farming an item that comes out of `containerEntry` (FA-5).
    static bool IsOrderContainer(ObjectGuid character, uint32 containerEntry);

    // --- Guild-wide farm orders ---
    bool AddOrder(GuildAdventure::AdventureGuild& guild, uint32 item, uint32 targetStock, uint8 botCount,
        std::vector<ObjectGuid> const& assigned, GuildAdventure::FarmSource source, std::string& code, std::string& text,
        uint32* newId = nullptr);
    // userInitiated: the leader took it away (CraftOrders does not make it again); false: the supply resolver did.
    bool RemoveOrder(GuildAdventure::AdventureGuild& guild, uint32 orderId, std::string& text, bool userInitiated = true);
    // The supply resolver keeps its own farm orders at the real remaining demand (CraftOrders::ResolveSupply).
    bool SetOrderTarget(uint32 owner, uint32 orderId, uint32 targetStock);
    // A worker that cannot get on with the order hands it back: it goes back to its own order, and this order does
    // not take it again for WorkerBarMs; the order waits a little before it takes the next free bot.
    void GiveBack(GuildAdventure::AdventureGuild& guild, uint32 orderId, ObjectGuid bot, std::string const& reason);
    std::vector<GuildAdventure::GuildFarmOrderView> DescribeOrders(GuildAdventure::AdventureGuild const& guild);
    [[nodiscard]] GuildAdventure::GuildFarmOrder const* ActiveOrderFor(ObjectGuid bot) const;
    [[nodiscard]] GuildAdventure::GuildFarmOrder const* FindOrder(uint32 orderId) const;
    [[nodiscard]] bool HasOpenOrder(uint32 owner, uint32 item) const;
    [[nodiscard]] bool IsWorkingGuildFarm(ObjectGuid bot) const { return ActiveOrderFor(bot) != nullptr; }
    void OnWorkerAcquired(ObjectGuid worker, uint32 item, uint32 count);
    void UpdateGuildOrders(GuildAdventure::AdventureGuild& guild);
    void ForgetBot(ObjectGuid bot);

private:
    Farming() = default;

    struct LootRow
    {
        uint32 item = 0;
        uint32 reference = 0;      // > 0: a roll on that reference table (item is unused)
        float chance = 0.0f;       // percent; 0 inside a group: an equal share of what the group has left
        uint8 group = 0;
        uint8 minCount = 1;
        uint8 maxCount = 1;
        bool quest = false;        // drops only for a character on the quest
    };
    using LootTable = std::vector<LootRow>;

    struct GrindKind
    {
        uint8 minLevel = 0;
        uint8 maxLevel = 0;
        uint32 factionTemplate = 0;
        std::string name;
    };

    struct VendorSpawn
    {
        GuildAdventure::SpawnPoint spot;
        uint32 factionTemplate = 0;
        std::string name;
        uint32 maxCount = 0; // 0 = unlimited vendor stock, > 0 = limited stock per spawn
    };

    struct VendorInfo
    {
        uint32 price = 0;
        uint32 bundle = 1;
        bool alliance = false;
        bool horde = false;
        std::vector<VendorSpawn> spawns;
    };

    struct DungeonSource
    {
        uint32 dungeonId = 0;
        std::string dungeonName;
        bool raid = false;
        bool supported = false;
        bool boss = false;
    };

    float TableYield(std::unordered_map<uint32, LootTable> const& store, uint32 id, uint32 item, uint8 depth) const;
    static float GroupShare(LootTable const& table, LootRow const& row);
    std::unordered_set<uint32> ReferenceAncestors(uint32 item) const;
    void EnsureDungeonIndex();
    DungeonSource FindDungeonSource(uint32 item);
    bool NeedsSkinnerOnly(uint32 item, TeamId team);
    bool IsEliteOnlyOpenWorld(uint32 item, TeamId team);
    void ReleaseOrderWorkers(GuildAdventure::AdventureGuild& guild, GuildAdventure::GuildFarmOrder& order);
    // The owners (creature, node, school, container) of every loot that holds an item, with the yield per loot.
    void OwnerYields(uint32 item, std::unordered_map<uint32, LootTable> const& store,
        std::unordered_map<uint32, std::vector<uint32>> const& ofItem, std::unordered_map<uint32, std::vector<uint32>> const& ofRef,
        std::unordered_map<uint32, std::vector<uint32>> const& ownersOfLoot, std::unordered_map<uint32, float>& out) const;

    // Where the creatures of an item stand (worker choice of guild farm orders): every open-world spawn of a kind that
    // drops or skins it, with what FindGrounds asks of a kind.
    struct SourceSpot
    {
        uint32 mapId = 0;
        float x = 0.0f;
        float y = 0.0f;
        uint8 maxLevel = 0;
        uint32 factionTemplate = 0;
        bool elite = false;
        bool drop = false;         // the item drops from it (else it is skinned from it)
    };
    std::vector<SourceSpot> const& SourceSpots(uint32 item);
    // Straight-line yards from the bot to the nearest spawn of a kind it could farm the item from at its level (by
    // FindGrounds' level rules; another map counts OtherMapSourceYards). Negative: none on any open-world map.
    float SourceDistance(Player* player, uint32 item, uint32 groupSize, bool skinWaived);
    [[nodiscard]] bool IsBarred(uint32 orderId, ObjectGuid bot, uint32 now) const;
    void SaveOrder(GuildAdventure::GuildFarmOrder const& order) const;
    // Writes the display-only columns (workers, elite_group, status_note) of an order: what a person reading the
    // database or a bug report sees of who works it and what it waits for (FA-1).
    void SaveOrderDisplay(GuildAdventure::AdventureGuild const& guild, GuildAdventure::GuildFarmOrder const& order) const;
    void DeleteOrderRow(uint32 orderId) const;

    std::unordered_map<uint32, LootTable> _creatureLoot;
    std::unordered_map<uint32, LootTable> _skinLoot;
    std::unordered_map<uint32, LootTable> _referenceLoot;
    std::unordered_map<uint32, std::vector<uint32>> _lootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _skinLootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _refsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _lootsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _skinLootsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _refsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _creaturesOfLoot;
    std::unordered_map<uint32, std::vector<uint32>> _creaturesOfSkinLoot;
    std::unordered_map<uint32, GrindKind> _grindKinds;
    std::unordered_map<uint32, GrindKind> _eliteKinds;
    std::unordered_map<uint32, VendorInfo> _vendorSources;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _yields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _skinYields;
    std::unordered_set<uint32> _searchableItems;
    // Gathering nodes, fishing waters/schools and containers (FA-2 to FA-5).
    std::unordered_map<uint32, LootTable> _objectLoot;
    std::unordered_map<uint32, LootTable> _fishLoot;
    std::unordered_map<uint32, LootTable> _itemLoot;
    std::unordered_map<uint32, LootTable> _spellLoot;
    std::unordered_map<uint32, std::vector<uint32>> _objectLootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _objectLootsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _fishLootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _fishLootsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _itemLootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _itemLootsOfRef;
    std::unordered_map<uint32, std::vector<uint32>> _spellLootsOfItem;
    std::unordered_map<uint32, std::vector<uint32>> _spellLootsOfRef;
    std::unordered_map<uint32, NodeKind> _nodeKinds;
    std::unordered_map<uint32, std::vector<uint32>> _nodesOfLoot;
    std::unordered_map<uint32, std::vector<uint32>> _schoolsOfLoot;
    std::unordered_map<uint32, float> _schoolActiveSpawns;
    std::unordered_map<uint32, std::vector<uint32>> _containersOfItemLoot;
    std::unordered_map<uint32, std::vector<uint32>> _containersOfSpellLoot;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _nodeYields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _schoolYields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _farmSchoolYields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _fishZoneYields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _containerYields;
    std::unordered_map<uint32, std::unordered_map<uint32, float>> _farmYields;
    std::unordered_map<uint32, uint16> _schoolFishSkill;

    // Lazy dungeon/raid creature -> DungeonSource mapping (built once sDungeons.GetPlans() is ready).
    bool _dungeonIndexBuilt = false;
    std::unordered_map<uint32, DungeonSource> _creatureDungeon;
    std::unordered_map<uint32, DungeonSource> _itemDungeonCache;

    // Persistent guild-wide farm orders (by owner account) + runtime throttle.
    std::unordered_map<uint32, std::vector<GuildAdventure::GuildFarmOrder>> _guildOrders;
    std::unordered_map<uint32, uint32> _nextOrderTick;
    std::unordered_map<uint32, std::vector<SourceSpot>> _sourceSpots;  // item -> its sources (lazy)
    struct SourceDistanceEntry
    {
        uint32 until = 0;       // getMSTime()
        uint32 mapId = 0;
        uint8 level = 0;
        uint32 groupSize = 0;
        bool skinWaived = false;
        float distance = -1.0f;
    };
    std::unordered_map<uint64, SourceDistanceEntry> _sourceDistances;  // (item << 32 | bot counter) -> SourceDistance
    std::unordered_map<uint64, uint32> _workerBars;  // (order id << 32 | bot counter) -> getMSTime() until it may take the bot again
    std::unordered_map<uint64, uint32> _startEvents; // (order id << 32 | bot counter) -> getMSTime() of its last "takes the order" event
    std::unordered_map<uint32, uint32> _nothingEvents; // order id -> getMSTime() of its last "nothing to farm" event (FA-1)
    uint32 _nextOrderId = 1;
};

#define sFarming Farming::Instance()

#endif
