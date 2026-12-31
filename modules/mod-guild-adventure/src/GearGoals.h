/*
 * GearGoals: the best gear the guild can craft for its characters at the level cap (docs/orders.md "The best craftable
 * gear by itself"; guild setting Professions.CraftBest).
 *
 * For every place on the body of every such character, and for the dungeon set of a tank or healer: the piece with the
 * best score of all that somebody of the guild knows a recipe for and whose materials the guild can get by itself (the
 * storage, its crafters, vendors, creatures and nodes of the open world; nothing that only a dungeon or raid gives).
 * CraftOrders::ResolveSupply makes craft orders of these goals and orders what they lack.
 *
 * World thread only.
 */

#ifndef MOD_GUILD_ADVENTURE_GEAR_GOALS_H
#define MOD_GUILD_ADVENTURE_GEAR_GOALS_H

#include "Define.h"
#include "GearRanking.h"
#include "ObjectGuid.h"
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

class Player;
class SpellInfo;
struct ItemTemplate;

namespace GuildAdventure
{
    struct AdventureGuild;

    struct GearGoal
    {
        ObjectGuid wearer;
        uint32 item = 0;
        uint32 spell = 0;          // a recipe for it somebody of the guild knows
        uint32 group = 0;          // Gear::SlotGroup
        bool forRole = false;      // for the wearer's dungeon set
        bool bound = false;        // binds when it is made: its wearer makes it itself
        GearRanking::Rank rank;
    };
}

class GearGoals
{
public:
    static GearGoals& Instance();

    // Brings the goals of a guild up to date: a few characters per call are rated anew, all with `all`. `members` are its
    // characters in the world.
    void Update(GuildAdventure::AdventureGuild const& guild, std::vector<Player*> const& members, bool all = false);
    // What is wanted now; without what its wearer has got in the meantime.
    [[nodiscard]] std::vector<GuildAdventure::GearGoal> Of(uint32 owner) const;
    // A character at the cap was not looked at since the start (it is not in the world, or its player plays it by hand).
    [[nodiscard]] bool Incomplete(GuildAdventure::AdventureGuild const& guild) const;
    [[nodiscard]] GuildAdventure::GearGoal const* Find(ObjectGuid wearer, uint32 item) const;
    // A guild farm order the goals need has brought nothing for hours: its material counts as out of reach for a day, so
    // that the next best piece takes the place of what waits for it.
    void NoteFarm(uint32 owner, uint32 orderId, uint32 item, uint32 progress);
    // The setting was switched off.
    void Forget(uint32 owner) { _guilds.erase(owner); }

private:
    GearGoals() = default;

    struct Product
    {
        uint32 item = 0;
        uint32 spell = 0;
        ItemTemplate const* proto = nullptr;
        std::vector<ObjectGuid> makers;
    };

    struct Rated
    {
        uint32 at = 0;                                  // getMSTime of the look, 0 = never
        std::vector<GuildAdventure::GearGoal> choices;  // every piece it would put on, best first
    };

    struct FarmWatch
    {
        uint32 progress = 0;
        uint32 since = 0;
    };

    struct State
    {
        uint32 productsAt = 0;
        std::vector<Product> products;                  // what the guild can make and get the materials for
        std::map<ObjectGuid, Rated> rated;
        std::vector<GuildAdventure::GearGoal> goals;
        std::map<uint32, uint32> barred;                // material -> getMSTime it was given up
        std::map<uint32, FarmWatch> farms;              // guild farm order -> its last progress
    };

    void ListProducts(GuildAdventure::AdventureGuild const& guild, std::vector<Player*> const& members, State& state) const;
    void Rate(Player* player, State& state) const;
    void Choose(GuildAdventure::AdventureGuild const& guild, std::vector<Player*> const& members, State& state) const;

    std::unordered_map<uint32, State> _guilds; // by owner account
};

#define sGearGoals GearGoals::Instance()

#endif
