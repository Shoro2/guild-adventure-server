#pragma once
#include "Define.h"
#include "ObjectGuid.h"
#include <vector>

class Player;
class Item;
struct ItemTemplate;
class Roll;

namespace GuildAdventure::GearPlan
{
    void Load();
    void Forget(ObjectGuid bot);
    bool Active(Player const* bot);
    uint32 TargetCopies(Player const* bot, uint32 entry);
    bool KeepCopy(Player* bot, Item const* item);
    bool Protected(Player const* bot, uint32 entry);
    uint32 CopiesForGuild(uint32 owner, uint32 entry);
    // The items the fixed slots of the bot's two plans name (each once), whichever plan is in use now.
    std::vector<uint32> Pins(ObjectGuid bot);
    // How many copies the fixed slots of either plan still wait for: not worn, carried, in the bank or in the role store.
    uint32 PinsMissing(Player const* bot, uint32 entry);
    // A fixed slot of either plan names the item, and the bot has no more copies of it than those slots ask for.
    bool PinsCovered(Player const* bot, uint32 entry);
    // World thread, automatic gear withdrawals only. Explicit owner orders stay independent.
    bool HeldForOther(Player* bot, uint32 owner, uint32 entry);
    // Positive for an outstanding target, negative for a blocked replacement, zero for standard scoring.
    int Priority(Player* bot, ItemTemplate const* proto);
    bool AllowEquip(Player* bot, Item const* item, uint8 slot);
    bool Vote(Player* bot, Roll const* roll);
    void Step(Player* bot, bool run);
    void Equip(Player* bot);
    bool Supply(Player* bot, uint32 owner);
}
