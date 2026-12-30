/*
 * mod-guild-adventure: the ammunition of the guild's characters.
 *
 * The owner, 2026-11-13: [quote left out].
 *
 * What follows from it, for every guild character the AI plays:
 *  - A stock in rounds (Ammo::Stock): a hunter 2000, below level 20 1000, below level 5 200; any other class with a
 *    bow, crossbow or gun one stack. No purchase goes beyond it: the vendor hook refuses mod-playerbots' own purchases
 *    (it would buy a hunter eight stacks and anyone else two) as well as anything else.
 *  - A hunter tops up at a vendor it visits (Ammo::BuyAt); the planner sends it to one in reach of a hub after a
 *    hand-in, and from anywhere below GuildAdventure.Ammo.RestockBelow rounds (OrderService::PlanUpkeep).
 *  - A hunter takes the best ammunition for its weapon out of the guild storage (StorageSupply), and buys none while
 *    the storage holds some for it.
 *  - Ammunition gets into the guild storage only when a guild character made it (StorageService::DepositItem refuses
 *    it otherwise; the loot filter and the bag sweeps never store it).
 *  - What a character carries beyond that is sold at vendor price (Ammo::Trim): what its weapon does not shoot or it
 *    cannot use, and what is over its stock, the worst kind first. Most ammunition below level 40 has no vendor
 *    price: it is deleted.
 */

#ifndef MOD_GUILD_ADVENTURE_AMMUNITION_H
#define MOD_GUILD_ADVENTURE_AMMUNITION_H

#include "Define.h"
#include <string>
#include <vector>

class Creature;
class Player;
struct ItemTemplate;

namespace GuildAdventure::Ammo
{
    // The ammunition a hunter shoots (the owner, 2026-12-08: [quote left out]): the bot settings Ammo.Hunter.Auto, .Profession, .Dungeon and .Raid
    // (docs/storage.md section 9). Their value is an index into PreferenceOptions: 0 the best kind first, 1 the worst
    // kind first (by damage), 2.. a fixed kind (FixedKinds[value - 2]).
    enum class Preference : uint8
    {
        Best,
        Worst,
        Fixed
    };
    // Append-only: a guild's stored value is the index. Keep the two lists in step.
    inline constexpr uint32 FixedKinds[] =
    {
        2512, 2515, 3030, 9399, 10579, 11285, 19316, 18042, 12654, 28053,                      // arrows
        2516, 8067, 2519, 8068, 3033, 8069, 10512, 11284, 10513, 11630, 19317, 15997, 28060, 13377 // bullets
    };
    inline constexpr char const* PreferenceOptions =
        "best=Best first (damage);worst=Worst first (damage);"
        "2512=Rough Arrow (level 1);2515=Sharp Arrow (level 10);3030=Razor Arrow (level 25);"
        "9399=Precision Arrow (level 35);10579=Explosive Arrow (level 37);11285=Jagged Arrow (level 40);"
        "19316=Ice Threaded Arrow (level 51);18042=Thorium Headed Arrow (level 52);12654=Doomshot (level 54);"
        "28053=Wicked Arrow (level 55);"
        "2516=Light Shot (level 1);8067=Crafted Light Shot (level 5);2519=Heavy Shot (level 10);"
        "8068=Crafted Heavy Shot (level 15);3033=Solid Shot (level 25);8069=Crafted Solid Shot (level 30);"
        "10512=Hi-Impact Mithril Slugs (level 37);11284=Accurate Slugs (level 40);10513=Mithril Gyro-Shot (level 44);"
        "11630=Rockshard Pellets (level 47);19317=Ice Threaded Bullet (level 51);15997=Thorium Shells (level 52);"
        "28060=Impact Shot (level 55);13377=Miniature Cannon Balls (level 56)";
    inline constexpr uint32 PreferenceMax = 1 + uint32(sizeof(FixedKinds) / sizeof(FixedKinds[0]));

    // The hunter's mode as its planner sees it (OrderService::UpdateBot, world thread): on a dungeon run (a raid run
    // too, on its way there), in the profession mode, else the autopilot. Inside a raid's or a dungeon's map that map
    // decides by itself.
    void NoteMode(Player const* player, bool dungeonRun, bool professions);
    // The preference that holds for the character now (any thread). `fixed`: the item entry of a fixed kind; a fixed
    // kind its weapon does not shoot or it cannot use yet counts as Best. `mode`: "auto", "profession", "dungeon" or
    // "raid". Every class but a hunter: Best.
    Preference PreferenceOf(Player const* player, uint32* fixed = nullptr, char const** mode = nullptr);

    // What a ranged weapon shoots (the item subclass of the projectile: arrows for a bow or crossbow, bullets for a
    // gun); 0: nothing (thrown, a wand, no weapon). For a character: the weapon in its ranged slot.
    uint32 KindOf(ItemTemplate const* weapon);
    uint32 KindOf(Player const* player);

    // Whether `a` is the better ammunition (damage, then required level, then item level).
    bool Better(ItemTemplate const* a, ItemTemplate const* b);

    // Ammunition the character's ranged weapon shoots and the character can use now.
    bool Fits(Player const* player, ItemTemplate const* proto);

    // Keep a working bow or gun during a raid until the other ammunition is in the bags.
    bool CanSwitchWeapon(Player const* player, ItemTemplate const* weapon);

    // A hunter whose guild prepares for a raid, or who is on a raid run.
    bool ForRaid(Player const* player);

    // Whether a hunter carries three quarters of its stock for a raid: then it makes no trip of its own for the rest.
    bool EnoughForRaid(Player const* player);

    // The rounds the character stocks up to. `proto` (ammunition) gives the stack size for the classes that carry
    // stacks; without it a stack is 1000.
    uint32 Stock(Player const* player, ItemTemplate const* proto = nullptr);

    // The fitting rounds in its bags, and the best kind among them (0: none).
    uint32 Count(Player const* player, uint32* best = nullptr);
    // The fitting rounds in its bags that are no worse than `proto`.
    uint32 CountAtLeast(Player const* player, ItemTemplate const* proto);

    // The best fitting ammunition any vendor of the world sells the character for gold (nullptr: none). What it buys
    // at a vendor that has it; what an engineer makes and what it takes out of the guild storage is never worse.
    ItemTemplate const* VendorBest(Player const* player);

    // The ammunition in the guild storage this hunter would take: usable with its weapon and no worse than the best it
    // carries nor than the best a vendor sells it (0: none; `amount` = how much the storage holds of it). Worst first:
    // the worst fitting kind the storage holds; a fixed kind: that kind when the storage holds it, else as for the best.
    // StorageSupply takes it within a minute.
    uint32 BestInStorage(Player const* player, uint32* amount = nullptr);
    bool InStorage(Player const* player);

    // Whether a purchase of that many rounds is within the rules (the vendor hook's answer for an AI-played character).
    // `vendorEntry` (0: unknown): a hunter on a fixed kind buys no other kind where the vendor sells its own.
    bool MayBuy(Player const* player, ItemTemplate const* proto, uint32 rounds, uint32 vendorEntry = 0);

    // The fitting ammunition a vendor (creature entry) sells for money that the character buys there: its fixed kind
    // when the vendor sells it, else the best (0: none).
    uint32 VendorSells(uint32 vendorEntry, Player const* player);

    // A hunter at a vendor: fills its stock with the best ammunition the vendor sells, with its own money (below the
    // restock threshold and without money: one bundle from the guild's budget). The text for the log, "" for nothing.
    std::string BuyAt(Player* player, Creature* vendor);

    // Parts with what the character must not carry (see above), out of a fight only. Ammunition a guild character
    // made (a kind a recipe makes) and as much of a kind as the character took out of the guild storage (NoteTaken)
    // go back into the storage, with a log line of their own; the rest is sold at vendor price. The text of the sale
    // for the log, "" for none.
    std::string Trim(Player* player);

    // StorageSupply: the character took that much of a kind out of the guild storage.
    void NoteTaken(Player const* player, uint32 entry, uint32 count);

    // The ammo slot shoots the kind its preference picks among what it carries: the best fitting kind, the worst, or
    // the fixed kind while it carries any (else the best).
    void UseBest(Player* player);

    // .ga admin ammo: how the rules judge a character, and (test aid) a purchase at the vendor it stands at.
    std::vector<std::string> Describe(Player* player);
    std::string BuyHere(Player* player);

    // RAII bypass for module-initiated vendor purchases (quest items and profession reagents that happen to carry
    // food/drink SpellCategory 11/59, e.g. Flagon of Mead for Q288 "The Third Fleet"; F-100).
    struct DirectBuyGuard
    {
        DirectBuyGuard();
        ~DirectBuyGuard();
        DirectBuyGuard(DirectBuyGuard const&) = delete;
        DirectBuyGuard& operator=(DirectBuyGuard const&) = delete;
    };
    bool IsDirectBuying();
}

#endif
