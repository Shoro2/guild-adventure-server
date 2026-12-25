#pragma once
#include "Define.h"
#include "ObjectGuid.h"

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
