/*
 * mod-guild-adventure: craft orders of a guild (docs/orders.md "Craft orders").
 *
 * The owner, 2026-11-13: the guild leader sees to it that the storage holds what the bots need (wands for the casters),
 * and has items made on purpose: he picks an item and a count, a bot that knows a recipe for it makes it on its next
 * town trip from the guild storage's materials, and the result goes into the guild storage.
 *
 * An order is "make <count> x <item>" of a guild. A bot on a town trip (a vendor visit, a hand-in at a hub; also in
 * profession mode) that knows a recipe for an open order starts on it when the materials are there (its bags and the
 * guild storage), the tool the recipe asks for too (it makes the tool first when it can), and what a vendor sells of
 * the missing materials is bought at a vendor visit, within the guild's budget. What it made leaves its bags for the
 * guild storage when the crafting ends.
 *
 * The owner, 2026-11-13, later: [quote left out]. Whatever a character the AI plays
 * makes with a recipe (crafting for skill at a hub, the profession mode, the Crafting sub-tab, a quest item for
 * another member) leaves its bags for the guild storage when its crafting has ended; what stays with it: a tool, an
 * item an open quest of its own asks for, and a piece of gear it puts on. And: [quote left out] (DisenchantStored, on by default for craft orders).
 *
 * World thread only, except OnCreated (the map thread of the character that made something).
 */

#ifndef MOD_GUILD_ADVENTURE_CRAFT_ORDERS_H
#define MOD_GUILD_ADVENTURE_CRAFT_ORDERS_H

#include "Define.h"
#include "ObjectGuid.h"
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

class Creature;
class Player;
class SpellInfo;

namespace GuildAdventure
{
    struct AdventureGuild;
    struct FarmItem;
    struct GuildBot;

    struct CraftOrder
    {
        uint32 id = 0;
        uint32 item = 0;
        uint32 amount = 0;         // how many the leader asked for
        uint32 made = 0;           // how many went into the storage for it
        uint32 createdAt = 0;      // unix time
    };

    // An order as the addon and the commands show it.
    struct CraftOrderView
    {
        CraftOrder order;
        std::string itemName;
        std::string note;          // who makes it, or what it waits for
    };

    // An item characters of the guild that are in the world can make.
    struct Craftable
    {
        uint32 item = 0;
        std::string name;
        uint32 itemLevel = 0;
        uint32 itemClass = 0;
        uint32 itemSubClass = 0;
        std::string crafters;      // "Priestholy, Magefrost"
    };

    // What CraftOrders::DisenchantStored did.
    struct DisenchantResult
    {
        uint32 done = 0;                       // how many items were disenchanted
        ObjectGuid enchanter;                  // who did it (empty: nobody could)
        std::string enchanterName;
        std::map<uint32, uint32> materials;    // what went into the guild storage for them: item -> count
        std::string text;                      // a line for the chat: what came of it, or why nothing did
    };
}

class CraftOrders
{
public:
    static CraftOrders& Instance();

    // Reads the orders (startup).
    void Load();

    // "Make count x item" for the guild. False with a code (CRAFT_ORDER_INVALID, CRAFT_ORDER_LIMIT) and a text.
    bool Add(GuildAdventure::AdventureGuild const& guild, uint32 item, uint32 count, std::string& code, std::string& text);
    // Automatic non-user-initiated craft order for a missing quest item (respects dismissed items and open orders).
    bool AddAutoQuestOrder(GuildAdventure::AdventureGuild& guild, uint32 item, uint32 count);
    // An order of the guild's raid preparation (RaidPreparation): added to an open one for the same item. False when the guild
    // leader took such an order back, or nobody has a recipe.
    bool AddForPreparation(GuildAdventure::AdventureGuild& guild, uint32 item, uint32 count);
    // Whether the guild can come by everything `item` is made of: a character in the world has a recipe, and each material lies
    // in the storage, is sold, gathered, dropped or disenchanted where the guild gets to, or is made of such itself. (An
    // Onslaught Elixir is of item level 60 and takes herbs of Outland.)
    [[nodiscard]] bool CanSupply(GuildAdventure::AdventureGuild const& guild, uint32 item) const;
    bool Remove(GuildAdventure::AdventureGuild const& guild, uint32 id, std::string& text);
    // The guild has an order of the item that is not made yet.
    [[nodiscard]] bool HasOpen(uint32 owner, uint32 item) const;

    // How many of a material the guild's open orders still ask for, with what their intermediates are made of (as the last
    // ResolveSupply counted it). The auction house gets nothing of it.
    [[nodiscard]] uint32 OpenNeed(uint32 owner, uint32 item) const;

    // The guild's orders with who makes them or what they wait for.
    [[nodiscard]] std::vector<GuildAdventure::CraftOrderView> Describe(GuildAdventure::AdventureGuild const& guild) const;
    // What the guild's characters that are in the world can make (the recipes they know that create an item).
    [[nodiscard]] std::vector<GuildAdventure::Craftable> Craftables(GuildAdventure::AdventureGuild const& guild) const;

    // A town trip: the bot starts on an open order it knows a recipe for (the tool first when it lacks it). True when
    // a craft was started; `text` says what.
    bool Work(GuildAdventure::AdventureGuild& guild, Player* player, std::string& text);
    // An anvil, forge or fire this character should go to for an open order: it knows the recipe and has all it takes, but
    // for the place. 0 when there is no such order. `item` gets what the order is for.
    [[nodiscard]] uint32 FocusWanted(GuildAdventure::AdventureGuild const& guild, Player* player, uint32& item) const;
    // Every planner step: what the bot made (for an order, or for anything else) leaves its bags for the guild
    // storage once its crafting ends.
    void Step(GuildAdventure::AdventureGuild& guild, Player* player);
    // A character made `count` x `item` with a spell (PlayerScript::OnPlayerCreateItem; any thread).
    void OnCreated(Player* player, uint32 item, uint32 count);

    // Disenchants up to `count` of a kind of item that lies in the guild storage: `enchanter` (a guild character in
    // the world with the enchanting skill the item asks for; nullptr = the guild's best, BestEnchanter) does it, the
    // materials go into the guild storage, and every item leaves a line in the activity log that names `purpose`
    // ("for a craft order", "on the leader's word"). The result says how many, by whom and what it gave, or (text)
    // why nothing was done. No "would somebody wear it" check and no line in the storage's loot log: both are the
    // caller's.
    GuildAdventure::DisenchantResult DisenchantStored(GuildAdventure::AdventureGuild const& guild, uint32 item, int32 randomProperty,
        uint32 count, char const* purpose, Player* enchanter = nullptr);
    // Whether the item can be disenchanted at all (weapons and armour with a disenchant table), and the Enchanting
    // skill that takes (0 for an item that cannot be).
    static bool CanDisenchant(uint32 item);
    static uint32 DisenchantSkill(uint32 item);
    // The guild's character in the world with the highest Enchanting / Inscription skill (nullptr if none); `skill` gets its skill.
    static Player* BestEnchanter(GuildAdventure::AdventureGuild const& guild, uint32* skill = nullptr);
    static Player* BestScribe(GuildAdventure::AdventureGuild const& guild, uint32* skill = nullptr);
    // Whether disenchanting the item can give `material` (the world's disenchant tables, read at startup), and
    // whether disenchanting gives the material at all.
    [[nodiscard]] bool DisenchantGives(uint32 item, uint32 material) const;
    // ... and how likely, in percent (0: never).
    [[nodiscard]] float DisenchantChance(uint32 item, uint32 material) const;
    [[nodiscard]] bool IsDisenchantProduct(uint32 material) const { return _disenchantProducts.count(material) != 0; }
    // A dust, essence, shard or crystal that only gear of a continent beyond the level cap is disenchanted into (Arcane Dust at 60).
    [[nodiscard]] static bool IsDisenchantBeyondCap(uint32 material);
    // Bot setting Professions.DisenchantForOrders: `player`, an enchanter, turns unused weapons and armour of the
    // guild storage into their materials, when disenchanting them can give one of `wanted` (green/blue, plus spare
    // non-upgrade epics keeping at least 1 copy when a crystal is needed). `purpose` goes into each log line.
    uint32 DisenchantForMaterials(GuildAdventure::AdventureGuild const& guild, Player* player, std::vector<uint32> const& wanted,
        char const* purpose);
    uint32 DisenchantForMaterials(GuildAdventure::AdventureGuild const& guild, Player* player, std::map<uint32, uint32> const& targetAmounts,
        char const* purpose, uint32 maxItems = 3);
    // Resolves missing materials across all open craft orders of `guild`: disenchants on demand via the guild's
    // enchanters, mills stored herbs via scribes, creates sub-craft orders for craftable reagents, adds vendor-only
    // reagents to the shopping list, and creates guild farm orders for non-craftable farmable items. Throttled to
    // once every 30 s per guild unless `force` is true.
    // Beside the open orders it sees to what a fixed slot of a bot's gear plan waits for, when somebody of the guild can
    // make it (guild setting Professions.CraftPlanned; PlannedNeeds). With Professions.CraftBest it also makes craft
    // orders of the best gear the guild can craft for its characters at the level cap (GearGoals).
    void ResolveSupply(GuildAdventure::AdventureGuild& guild, bool force = false);
    // User explicitly removed an order: do not auto-recreate it until a new craft order is added.
    void NoteDismissedCraft(uint32 owner, uint32 item);
    void NoteDismissedFarm(uint32 owner, uint32 item);
    [[nodiscard]] bool WasDismissed(uint32 owner, uint32 item) const;
    // Surplus crafted gear (the owner, 2026-11-13: [quote left out]). How many copies of a kind of item in the guild storage
    // an enchanter may disenchant as surplus, and why: a weapon or armour piece a profession recipe makes
    // - that nobody of `members` (the guild's characters in the world) can put on: every copy, rank 2;
    // - that lies there more often than members would wear it: the copies beyond that, one always stays, rank 1.
    // Rank 0 and no copy otherwise (not crafted, not to be disenchanted, the only copy of something wearable).
    struct Surplus
    {
        uint32 rank = 0;
        uint32 copies = 0;
    };
    static Surplus SurplusOf(std::vector<Player*> const& members, uint32 item, int32 randomProperty, uint32 amount);
    // Bot setting Professions.DisenchantSurplus: `player`, an enchanter, disenchants surplus green and blue pieces of
    // the guild storage its skill is enough for, rank 2 first, at most three per call (each in the activity log).
    uint32 DisenchantSurplus(GuildAdventure::AdventureGuild const& guild, Player* player);
    // At a vendor: the materials open orders lack that this vendor sells are bought (the guild's budget). The text for
    // the activity log, empty when nothing was bought.
    std::string BuyAt(GuildAdventure::AdventureGuild const& guild, Player* player, Creature* vendor);

    // A caster (mage, priest, warlock) with nothing in its ranged slot.
    static bool LacksWand(Player const* player);
    // "<crafter> can make <wand>" for the best wand a guild character in the world can make that `caster` could
    // use at its level; empty when nobody can.
    [[nodiscard]] std::string WandMaker(GuildAdventure::AdventureGuild const& guild, Player const* caster) const;

    // What `player` would make as gear for the guild, best first (Professions::RankGear), for ".ga admin craftorder gear".
    [[nodiscard]] std::vector<std::string> GearLines(GuildAdventure::AdventureGuild const& guild, Player* player) const;
    // The recipe for `item` this character knows, nullptr when none.
    static SpellInfo const* KnownRecipe(Player const* player, uint32 item);
    // What one cast of the recipe makes: the item, and how many of `item`.
    static uint32 CreatedItem(SpellInfo const* spell);
    static uint32 CreatedPerCast(SpellInfo const* spell, uint32 item);
    // Creatures of the open world drop it (or their skin gives it) at `minChance` at least, or a bot of the guild has the
    // skill for a node or the fishing that does.
    static bool FarmsInWorld(GuildAdventure::AdventureGuild const& guild, GuildAdventure::FarmItem const& info, float minChance);
    // A disenchanted green or blue piece gives it (not only an epic one).
    [[nodiscard]] bool IsCommonDisenchantProduct(uint32 material) const { return _commonDisenchantProducts.count(material) != 0; }
    // Refined Deeprock Salt has no recipe: the Salt Shaker, a tool engineers make, turns Deeprock Salt into it for a
    // leatherworker. nullptr without such a leatherworker or without a shaker in its bags or the guild storage.
    static constexpr uint32 RawSalt = 8150;
    static constexpr uint32 RefinedSalt = 15409;
    static constexpr uint32 SaltShaker = 15846;
    Player* SaltShakerUser(GuildAdventure::AdventureGuild const& guild, std::vector<Player*> const& members, bool withShaker = true) const;
    // An open craft order for the best craftable gear asks for it.
    [[nodiscard]] bool HasGearOrder(uint32 owner, uint32 item) const;
    // Somebody is making it for a craft order right now.
    [[nodiscard]] bool IsBeingMade(uint32 owner, uint32 item) const;

    // Lines for ".ga craftorders".
    [[nodiscard]] std::vector<std::string> Lines(GuildAdventure::AdventureGuild const& guild) const;

private:
    CraftOrders() = default;

    struct Job
    {
        uint32 orderId = 0;        // 0: a tool the bot makes for itself
        uint32 item = 0;
        uint32 before = 0;         // how many of the item the bot had when it began
    };

    struct Created
    {
        ObjectGuid crafter;
        uint32 item = 0;
        uint32 count = 0;
        time_t at = 0;
    };

    // The job of a crafter whose crafting has ended: an order's items into the storage. Returns the job's item.
    uint32 FinishJob(GuildAdventure::AdventureGuild& guild, Player* player);
    // What the character made beside its job leaves its bags for the guild storage.
    void StoreCrafted(GuildAdventure::AdventureGuild& guild, Player* player, uint32 jobItem);
    // Once a minute (`now`: at once): weapons, armour and jewellery the character made itself and carries in its bags
    // without wearing them go into the guild storage, after it has put on what it wants of them. Of a tool it made,
    // one stays.
    void StoreUnworn(GuildAdventure::AdventureGuild& guild, Player* player, bool now);
    void Save(uint32 owner, GuildAdventure::CraftOrder const& order) const;
    void Erase(uint32 id) const;
    [[nodiscard]] bool InWork(uint32 orderId) const;
    // The characters of the guild that are in the world (the leader and the roster bots).
    static std::vector<Player*> Members(GuildAdventure::AdventureGuild const& guild);
    // A piece the fixed slots of the guild's gear plans wait for and a character of `members` can make.
    struct PlannedNeed
    {
        uint32 item = 0;
        uint32 count = 0;
        SpellInfo const* spell = nullptr;
        Player* crafter = nullptr; // who makes it (what binds to that one is in its bags)
    };
    // `unknown` is set when somebody who could change the answer is not in the world: a bot with a plan (what it holds
    // is not known), or a bot that may know a recipe nobody here knows.
    static std::vector<PlannedNeed> PlannedNeeds(GuildAdventure::AdventureGuild const& guild, std::vector<Player*> const& members, bool& unknown);
    // What the recipe lacks for one cast ("1 x Simple Wood, 1 x Lesser Magic Essence"), empty when nothing.
    static std::string MissingMaterials(Player* player, SpellInfo const* spell);
    // The tool (a totem item or a totem category) the recipe asks for and the character lacks: its name, empty when
    // it has what it needs. `toolRecipe` gets a recipe the character knows that makes such a tool, if any.
    static std::string MissingTool(Player* player, SpellInfo const* spell, SpellInfo const** toolRecipe);
    // Bot setting Professions.DisenchantForOrders: the guild's enchanter turns eligible weapons and armour of the guild
    // storage into their materials when an order's recipe lacks dust, essences, shards or crystals.
    bool DisenchantForOrder(GuildAdventure::AdventureGuild const& guild, Player* player, SpellInfo const* spell);
    // Milling on demand via the guild's scribe when an order's recipe lacks inscription pigments.
    bool MillForOrder(GuildAdventure::AdventureGuild const& guild, Player* player, SpellInfo const* spell);
    bool AddInternal(GuildAdventure::AdventureGuild const& guild, uint32 item, uint32 count, bool userInitiated,
        std::string& code, std::string& text);

    std::map<uint32, std::vector<GuildAdventure::CraftOrder>> _orders; // by owner account
    std::unordered_map<ObjectGuid, Job> _jobs;                          // by crafter
    std::map<uint32, std::map<uint32, float>> _disenchantGives;        // disenchant table -> its materials and their chances
    std::set<uint32> _commonDisenchantProducts;                         // ... of those what green and blue pieces give
    std::set<uint32> _disenchantProducts;                               // every material a disenchant table holds
    std::mutex _createdLock;
    std::vector<Created> _created;                                      // what characters made, until their next step
    std::unordered_map<ObjectGuid, time_t> _unwornLook;                 // by character: its next look at self-made gear in its bags
    std::unordered_map<uint32, uint32> _nextSupplyCheck;                // owner -> next ResolveSupply ms
    std::unordered_map<uint32, std::map<uint32, uint32>> _openNeed;     // owner -> material -> what open orders ask for
    std::unordered_map<uint32, std::set<uint32>> _dismissedCraft;       // owner -> user-removed craft items
    std::unordered_map<uint32, std::set<uint32>> _dismissedFarm;        // owner -> user-removed farm items
    // The orders ResolveSupply made (ga_supply_order): owner -> craft order ids / guild farm order ids. Only these are
    // kept at the remaining demand of the guild's own orders and taken away when it is met.
    std::unordered_map<uint32, std::set<uint32>> _supplyCraft;
    std::unordered_map<uint32, std::set<uint32>> _supplyFarm;
    std::unordered_map<uint32, std::set<uint32>> _supplyGear;
    void MarkSupply(uint32 owner, uint8 kind, uint32 orderId, uint32 item);
    void UnmarkSupply(uint32 owner, uint8 kind, uint32 orderId);
    // Takes a supply craft order away without marking its item as dismissed by the leader.
    // The supply resolver's mark on a craft order: 1 a material, 3 a piece of gear (GearGoals); 0 the leader's own.
    [[nodiscard]] uint8 SupplyKind(uint32 owner, uint32 orderId) const;
    // The craft orders of the best craftable gear follow the goals (guild setting Professions.CraftBest). What binds when
    // it is made gets none: `bound` gets those goals.
    bool OrderGoals(GuildAdventure::AdventureGuild& guild, std::vector<Player*> const& members, std::vector<PlannedNeed>& bound, bool& unknown, bool force);
    void RemoveSupplyCraft(uint32 owner, uint32 orderId);
    uint32 _nextId = 1;
};

#define sCraftOrders CraftOrders::Instance()

void AddGuildAdventureCraftOrderScripts();

#endif
