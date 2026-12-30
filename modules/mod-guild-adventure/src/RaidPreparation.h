/*
 * mod-guild-adventure: the guild gets ready for a raid by itself (docs/orders.md "Prepare a raid").
 *
 * The guild leader starts it for a dungeon or raid. Once a minute the service works out what the group would use there and
 * what the guild storage lacks of it:
 *   - for every character the best battle and guardian elixir, the best scroll and the coats of its weapons that the
 *     guild's recipes make, rated for its role as a run rates them (DungeonSupplies);
 *   - healing and mana potions, armour potions for the tanks, protection potions of the raid's school;
 *   - the materials of the enchantments the guild's gear still lacks;
 *   - the rounds its hunters lack for a raid, which they buy themselves (Ammunition.h).
 * Every shortfall is a craft order of the guild; its materials follow from the craft orders' own supply chain (CraftOrders::
 * ResolveSupply: disenchanting, sub-orders, the shopping list, farm orders). Crafters whose order can be made now go into
 * the profession mode, several at once, and come back to the autopilot by themselves. When nothing is short any more the
 * preparation ends with an event. Nothing is given for free: all of it is gathered, bought and crafted by the bots.
 *
 * World thread only.
 */

#ifndef MOD_GUILD_ADVENTURE_RAID_PREPARATION_H
#define MOD_GUILD_ADVENTURE_RAID_PREPARATION_H

#include "Define.h"
#include <map>
#include <string>
#include <vector>

class Player;

namespace GuildAdventure
{
    struct AdventureGuild;

    // One kind of item the raid uses.
    struct RaidNeed
    {
        uint32 item = 0;
        uint32 want = 0;           // what the group uses in the runs the preparation is for
        uint32 have = 0;           // in the guild storage
        uint32 ordered = 0;        // still to be made for the guild's craft orders
        std::string note;          // why it stays short ("nobody of the guild knows a recipe"), empty otherwise
    };
}

class RaidPreparation
{
public:
    static RaidPreparation& Instance();
    static constexpr uint32 MaxRuns = 5;

    // Reads the open preparations (startup).
    void Load();

    // Prepares the guild for `runs` runs of the dungeon. False with a text when that dungeon is unknown.
    bool Start(GuildAdventure::AdventureGuild& guild, uint32 dungeon, uint32 runs, std::string& text);
    // Ends it; the craft orders it made and nobody has worked on are taken back.
    bool Stop(GuildAdventure::AdventureGuild& guild, std::string& text);
    [[nodiscard]] bool IsActive(uint32 owner) const { return _preparations.count(owner) != 0; }
    [[nodiscard]] uint32 DungeonOf(uint32 owner) const;
    [[nodiscard]] uint32 RunsOf(uint32 owner) const;

    // Whether the character's guild prepares for a raid.
    [[nodiscard]] bool IsForRaid(Player const* player) const;

    // Once a minute per guild (OrderService::StepGuild).
    void Step(GuildAdventure::AdventureGuild& guild);

    // What the group of the preparation needs, has and has ordered.
    [[nodiscard]] std::vector<GuildAdventure::RaidNeed> Needs(GuildAdventure::AdventureGuild const& guild, uint32 dungeon, uint32 runs) const;
    // Lines for ".ga raidprep".
    [[nodiscard]] std::vector<std::string> Lines(GuildAdventure::AdventureGuild const& guild) const;

private:
    RaidPreparation() = default;

    struct Preparation
    {
        uint32 dungeon = 0;
        uint32 runs = 1;
        uint32 startedAt = 0;                 // unix time
        std::map<uint32, uint32> orders;      // item -> how many this preparation has ordered
        uint32 nextStep = 0;                  // getMSTime()
    };

    void Save(uint32 owner, Preparation const& preparation) const;
    // Craft orders for green pieces that give the dust and shards the guild's enchantments lack. True while some are open.
    bool OrderGreens(GuildAdventure::AdventureGuild& guild, Preparation& preparation) const;
    // Crafters that are on the autopilot and can make something for an open craft order now: into the profession mode.
    // Returns how many enchanters have an enchantment for the guild's gear left to write.
    uint32 SendCrafters(GuildAdventure::AdventureGuild& guild) const;

    std::map<uint32, Preparation> _preparations; // by owner account
};

#define sRaidPreparation RaidPreparation::Instance()

void AddGuildAdventureRaidPreparationScripts();

#endif
