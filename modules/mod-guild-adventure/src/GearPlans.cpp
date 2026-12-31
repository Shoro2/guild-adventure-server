#include "GearPlans.h"
#include "GearPlanRules.h"
#include "Bag.h"
#include "BotDriver.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Farming.h"
#include "Fishing.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Protocol/GadvProtocol.h"
#include "Storage/StorageService.h"
#include "Timer.h"
#include "World.h"
#include <cctype>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

using namespace GuildAdventure;
using namespace GuildAdventure::GearPlan;
using GuildAdventure::Gadv::Message;

namespace
{
    struct Record
    {
        uint32 owner = 0;
        uint8 cls = 0;
        std::string pins, goals;
        Plan plan;
        std::unordered_set<uint32> targets;
    };
    struct Profiles
    {
        std::array<Record, 2> data;
        bool run = false;
        uint32 last = 0;
    };
    using TemplateKey = std::tuple<uint32, uint8, uint8, std::string>;
    std::map<TemplateKey, Record> templates;
    std::unordered_map<uint32, Profiles> profiles;
    std::shared_mutex guard;
    std::map<uint32, std::vector<ItemTemplate const*>> sets;

    uint32 Mask(ItemTemplate const* t)
    {
        if (!t || Fishing::IsPole(t))
            return 0;
        switch (t->InventoryType)
        {
            case INVTYPE_HEAD: return 1 << EQUIPMENT_SLOT_HEAD;
            case INVTYPE_NECK: return 1 << EQUIPMENT_SLOT_NECK;
            case INVTYPE_SHOULDERS: return 1 << EQUIPMENT_SLOT_SHOULDERS;
            case INVTYPE_CHEST: case INVTYPE_ROBE: return 1 << EQUIPMENT_SLOT_CHEST;
            case INVTYPE_WAIST: return 1 << EQUIPMENT_SLOT_WAIST;
            case INVTYPE_LEGS: return 1 << EQUIPMENT_SLOT_LEGS;
            case INVTYPE_FEET: return 1 << EQUIPMENT_SLOT_FEET;
            case INVTYPE_WRISTS: return 1 << EQUIPMENT_SLOT_WRISTS;
            case INVTYPE_HANDS: return 1 << EQUIPMENT_SLOT_HANDS;
            case INVTYPE_FINGER: return 3 << EQUIPMENT_SLOT_FINGER1;
            case INVTYPE_TRINKET: return 3 << EQUIPMENT_SLOT_TRINKET1;
            case INVTYPE_CLOAK: return 1 << EQUIPMENT_SLOT_BACK;
            case INVTYPE_WEAPON: return 3 << EQUIPMENT_SLOT_MAINHAND;
            case INVTYPE_WEAPONMAINHAND: case INVTYPE_2HWEAPON: return 1 << EQUIPMENT_SLOT_MAINHAND;
            case INVTYPE_SHIELD: case INVTYPE_WEAPONOFFHAND: case INVTYPE_HOLDABLE: return 1 << EQUIPMENT_SLOT_OFFHAND;
            case INVTYPE_RANGED: case INVTYPE_RANGEDRIGHT: case INVTYPE_RELIC: case INVTYPE_THROWN: return 1 << EQUIPMENT_SLOT_RANGED;
            default: return 0;
        }
    }

    // Classic ItemSet.dbc IDs. The retired T3 rewards have unreliable class flags
    // on some Wrath databases. Keep the nine original class sets distinct.
    std::string_view Tier(uint32 set)
    {
        if (set >= 181 && set <= 189) return "T0";
        if (set >= 511 && set <= 519) return "T0.5";
        if (set >= 201 && set <= 209) return "T1";
        if (set >= 210 && set <= 218) return "T2";
        if (set == 493 || set == 496 || set == 497 || set == 499 || set == 501 ||
            set == 503 || set == 505 || set == 507 || set == 509) return "T2.5";
        if (set == 521 || (set >= 523 && set <= 530)) return "T3";
        return {};
    }

    bool Fits(ItemTemplate const* t, uint8 cls, uint8 race)
    {
        constexpr uint8 tier3[] = {CLASS_DRUID, 0, CLASS_WARRIOR, CLASS_ROGUE, CLASS_PRIEST,
            CLASS_MAGE, CLASS_SHAMAN, CLASS_PALADIN, CLASS_WARLOCK, CLASS_HUNTER};
        if (t && Tier(t->ItemSet) == "T3" && tier3[t->ItemSet - 521] != cls)
            return false;
        return Mask(t) && t->RequiredLevel <= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) &&
            cls && cls <= 32 && (t->AllowableClass & (1u << (cls - 1))) &&
            (!race || (race <= 32 && (t->AllowableRace & (1u << (race - 1)))));
    }

    uint32 UsableSlots(ItemTemplate const* t, Player const* bot, bool tank)
    {
        uint32 slots = Mask(t);
        if (!bot || !slots)
            return slots;
        if (bot->GetLevel() >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) && t->GetSkill() && !bot->HasSkill(t->GetSkill()))
            return 0;
        if (t->Class == ITEM_CLASS_WEAPON && !bot->CanDualWield())
            slots &= ~(1u << EQUIPMENT_SLOT_OFFHAND);
        if (tank)
        {
            if (bot->getClass() == CLASS_WARRIOR || bot->getClass() == CLASS_PALADIN)
            {
                if (t->InventoryType == INVTYPE_2HWEAPON)
                    return 0;
                if (t->InventoryType != INVTYPE_SHIELD)
                    slots &= ~(1u << EQUIPMENT_SLOT_OFFHAND);
            }
            if (bot->getClass() == CLASS_DEATH_KNIGHT && t->InventoryType != INVTYPE_2HWEAPON)
                slots &= ~(3u << EQUIPMENT_SLOT_MAINHAND);
        }
        return slots;
    }

    bool CanWear(Player const* bot, ItemTemplate const* t)
    {
        return bot->CanUseItem(t) == EQUIP_ERR_OK && (!t->GetSkill() || bot->HasSkill(t->GetSkill()));
    }

    bool Driven(Player const* bot)
    {
        return sGuildBotHolder.IsAIDriven(bot->GetGUID()) || sGuildBotHolder.IsWatched(bot->GetGUID());
    }

    bool Quiet(Player* bot)
    {
        return bot->IsInWorld() && bot->IsAlive() && !bot->IsInCombat() && !bot->IsBeingTeleported() &&
            !bot->IsInFlight() && !bot->IsNonMeleeSpellCast(false) && !bot->GetTradeData() &&
            !Fishing::HasPoleEquipped(bot) && Driven(bot);
    }

    std::vector<Item*> Inventory(Player* bot)
    {
        std::vector<Item*> items;
        auto add = [&](Item* item)
        {
            if (item && !item->IsInTrade() && !item->IsWrapped() && Mask(item->GetTemplate()))
                items.push_back(item);
        };
        for (uint8 slot = 0; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
            if (Bag* bag = bot->GetBagByPos(slot))
                for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                    add(bag->GetItemByPos(uint8(j)));
        return items;
    }

    // Only keep the best ordinary alternative per slot. Missing goals remain choices
    // for the preview and never cause a character to take an item off.
    std::optional<Selection> Resolve(Record const& record, Player* bot, uint32 storage = 0, uint32 offer = 0,
        bool tank = false, bool previewStore = false)
    {
        Options options;
        std::array<Choice, Slots> fallback{};
        auto const& p = record.plan;
        auto const* stored = bot && previewStore ? sRoleService.GetStore(bot->GetGUID()) : nullptr;
        auto add = [&](ItemTemplate const* t, bool available, float score, uint32 instance, uint32 mask)
        {
            for (unsigned s = 0; s < Slots; ++s)
                if (mask & (1u << s))
                {
                    Choice c{t->ItemId, t->ItemSet, available, score, instance, t->InventoryType == INVTYPE_2HWEAPON};
                    if (record.targets.contains(t->ItemId))
                        options[s].push_back(c);
                    else if (available && (!fallback[s].entry || fallback[s].score < score))
                        fallback[s] = c;
                }
        };
        for (uint32 entry : record.targets)
        {
            auto t = sObjectMgr->GetItemTemplate(entry);
            if (!t)
                continue;
            bool available = bot && CanWear(bot, t) && (offer == entry ||
                (storage && sStorageService.GetAmountOfEntry(storage, entry) && !HeldForOther(bot, storage, entry)) ||
                (stored && std::any_of(stored->begin(), stored->end(), [entry](auto const& piece){ return piece.entry == entry; })));
            float score = bot ? BotDriver::ItemScore(bot, entry, 0) : 0;
            add(t, available, score, entry, UsableSlots(t, bot, tank));
        }
        if (bot)
            for (Item* item : Inventory(bot))
            {
                auto t = item->GetTemplate();
                if (!item->IsEquipped() && !CanWear(bot, t))
                    continue;
                uint32 mask = UsableSlots(t, bot, tank);
                if (item->IsEquipped() && !record.targets.contains(t->ItemId))
                    mask &= 1u << item->GetSlot();
                float score = BotDriver::ItemScore(bot, t->ItemId, item->GetItemRandomPropertyId());
                add(t, true, score, t->ItemId, mask);
            }
        for (unsigned slot = 0; slot < Slots; ++slot)
        {
            options[slot].push_back(fallback[slot]);
            if (fallback[slot].entry)
                options[slot].push_back({});
        }
        // For an explicit pair of identical non-unique items count real copies.
        // Leave the missing flag on the empty side when one is already equipped.
        for (uint8 first : {10, 12, 15})
        {
            uint32 entry = p.pins[first];
            if (!entry || entry != p.pins[first + 1])
                continue;
            auto t = sObjectMgr->GetItemTemplate(entry);
            auto const limit = t ? sItemLimitCategoryStore.LookupEntry(t->ItemLimitCategory) : nullptr;
            if (!t || t->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE) || t->MaxCount == 1 || (limit && limit->maxCount == 1) ||
                !(UsableSlots(t, bot, tank) & (1u << (first + 1))))
                return std::nullopt;
            uint64 copies = 0;
            if (bot && CanWear(bot, t))
            {
                copies = bot->GetItemCount(entry) + uint64(offer == entry);
                if (storage)
                    copies += sStorageService.GetAmountOfEntry(storage, entry);
                if (stored)
                    copies += std::count_if(stored->begin(), stored->end(), [entry](auto const& x){ return x.entry == entry; });
            }
            auto right = bot ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, first + 1) : nullptr;
            bool rightFirst = right && right->GetEntry() == entry;
            options[first] = {{entry, t->ItemSet, copies >= (rightFirst ? 2u : 1u), 0, 1}};
            options[first + 1] = {{entry, t->ItemSet, copies >= (rightFirst ? 1u : 2u), 0, 2}};
        }
        return Solve(p, options);
    }

    std::string Prepare(Record& r, uint8 race, Player* player = nullptr, bool tank = false)
    {
        auto plan = Parse(r.pins, r.goals);
        if (!plan)
            return "Check the counts, duplicate sets and overlapping required slots.";
        r.plan = *plan;
        for (unsigned s = 0; s < Slots; ++s)
            if (uint32 id = plan->pins[s])
            {
                auto t = sObjectMgr->GetItemTemplate(id);
                if (!Fits(t, r.cls, race) || !(UsableSlots(t, player, tank) & (1u << s)))
                    return "That item does not fit the slot, class, race or role.";
                if (t->InventoryType == INVTYPE_2HWEAPON && plan->pins[EQUIPMENT_SLOT_OFFHAND])
                    return "A two-handed weapon conflicts with the off-hand slot.";
                r.targets.insert(id);
            }
        for (auto const& goal : plan->goals)
        {
            auto it = sets.find(goal.set);
            if (it == sets.end())
                return "Unknown equipment set.";
            uint32 mask = 0;
            for (auto t : it->second)
                if (Fits(t, r.cls, race))
                {
                    r.targets.insert(t->ItemId);
                    mask |= UsableSlots(t, player, tank);
                }
            if ((goal.required & ~mask) || goal.count > uint32(std::popcount(mask)))
                return "That set cannot cover all the selected slots for this bot.";
        }
        if (!Resolve(r, player, 0, 0, tank))
            return "The sets and fixed items compete for the same slots. Free a slot or lower a target.";
        return {};
    }

    Record Current(Player const* bot)
    {
        std::shared_lock lock(guard);
        auto it = profiles.find(bot->GetGUID().GetCounter());
        return it == profiles.end() ? Record{} : it->second.data[it->second.run];
    }
}

void GearPlan::Load()
{
    std::unique_lock lock(guard);
    sets.clear();
    profiles.clear();
    templates.clear();
    for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
        if (proto.ItemSet && Mask(&proto) && sItemSetStore.LookupEntry(proto.ItemSet))
            sets[proto.ItemSet].push_back(&proto);
    for (auto& [id, pieces] : sets)
        std::sort(pieces.begin(), pieces.end(), [](auto a, auto b) { return a->ItemId < b->ItemId; });
    if (QueryResult rows = CharacterDatabase.Query("SELECT owner_account,bot_guid,profile,class_id,template_name,pins,goals FROM ga_gear_plan"))
        do
        {
            Field* f = rows->Fetch();
            uint32 guid = f[1].Get<uint32>();
            uint8 profile = f[2].Get<uint8>();
            Record r{f[0].Get<uint32>(), f[3].Get<uint8>(), f[5].Get<std::string>(), f[6].Get<std::string>()};
            if (profile > 1 || !Prepare(r, 0).empty())
                continue;
            if (guid)
                profiles[guid].data[profile] = r;
            else
                templates[{r.owner,r.cls,profile,f[4].Get<std::string>()}] = r;
        } while (rows->NextRow());
}

void GearPlan::Forget(ObjectGuid bot)
{
    std::unique_lock lock(guard);
    profiles.erase(bot.GetCounter());
    CharacterDatabase.Execute("DELETE FROM ga_gear_plan WHERE bot_guid = {}", bot.GetCounter());
}

bool GearPlan::Active(Player const* bot)
{
    std::shared_lock lock(guard);
    auto it = profiles.find(bot->GetGUID().GetCounter());
    return it != profiles.end() && !it->second.data[it->second.run].plan.Empty();
}

uint32 GearPlan::TargetCopies(Player const* bot, uint32 entry)
{
    std::shared_lock lock(guard);
    auto it = profiles.find(bot->GetGUID().GetCounter());
    if (it == profiles.end())
        return 0;
    auto const& active = it->second.data[it->second.run];
    return active.targets.contains(entry) ? active.plan.Copies(entry) : 0;
}

bool GearPlan::KeepCopy(Player* bot, Item const* item)
{
    uint32 copies = 0;
    {
        std::shared_lock lock(guard);
        auto it = profiles.find(bot->GetGUID().GetCounter());
        if (it != profiles.end())
            for (auto const& r : it->second.data)
                if (r.targets.contains(item->GetEntry()))
                    copies = std::max(copies, r.plan.Copies(item->GetEntry()));
    }
    if (!copies)
        return false;
    // Keep worn copies first and fill any shortfall in bag order.
    for (auto other : Inventory(bot))
        if (other->GetEntry() == item->GetEntry())
        {
            if (other == item)
                return true;
            if (--copies == 0)
                return false;
        }
    return true;
}

bool GearPlan::Protected(Player const* bot, uint32 entry)
{
    std::shared_lock lock(guard);
    auto it = profiles.find(bot->GetGUID().GetCounter());
    return it != profiles.end() && (it->second.data[0].targets.contains(entry) || it->second.data[1].targets.contains(entry));
}

uint32 GearPlan::CopiesForGuild(uint32 owner, uint32 entry)
{
    uint32 copies = 0;
    std::shared_lock lock(guard);
    for (auto const& [id, data] : profiles)
    {
        uint32 perBot = 0;
        for (auto const& r : data.data)
            if (r.owner == owner && r.targets.contains(entry))
                perBot = std::max(perBot, r.plan.Copies(entry));
        copies += perBot;
    }
    return copies;
}

std::vector<uint32> GearPlan::Pins(ObjectGuid bot)
{
    std::vector<uint32> entries;
    std::shared_lock lock(guard);
    auto it = profiles.find(bot.GetCounter());
    if (it != profiles.end())
        for (auto const& r : it->second.data)
            for (uint32 entry : r.plan.pins)
                if (entry && std::find(entries.begin(), entries.end(), entry) == entries.end())
                    entries.push_back(entry);
    return entries;
}

namespace
{
    // How many copies of an item the fixed slots of the bot's plans ask for (the greater of the two), and how many it has.
    std::pair<uint32, uint32> PinnedAndHeld(Player const* bot, uint32 entry)
    {
        uint32 wanted = 0;
        {
            std::shared_lock lock(guard);
            auto it = profiles.find(bot->GetGUID().GetCounter());
            if (it != profiles.end())
                for (auto const& r : it->second.data)
                    wanted = std::max(wanted, uint32(std::count(r.plan.pins.begin(), r.plan.pins.end(), entry)));
        }
        if (!wanted)
            return {};
        uint32 held = bot->GetItemCount(entry, true);
        if (auto store = sRoleService.GetStore(bot->GetGUID()))
            held += uint32(std::count_if(store->begin(), store->end(), [entry](auto const& piece) { return piece.entry == entry; }));
        return { wanted, held };
    }
}

uint32 GearPlan::PinsMissing(Player const* bot, uint32 entry)
{
    auto const [wanted, held] = PinnedAndHeld(bot, entry);
    return wanted > held ? wanted - held : 0;
}

bool GearPlan::PinsCovered(Player const* bot, uint32 entry)
{
    auto const [wanted, held] = PinnedAndHeld(bot, entry);
    return wanted && held <= wanted;
}

bool GearPlan::HeldForOther(Player* bot, uint32 owner, uint32 entry)
{
    // A faster automatic upgrade must not take the last copy promised to a guildmate.
    // Count only fixed slots. A flexible set goal does not claim every matching item.
    auto guild = sGuildAdventureMgr.FindGuild(owner);
    if (!guild)
        return false;
    std::vector<std::pair<ObjectGuid, uint32>> pins;
    {
        std::shared_lock lock(guard);
        if (profiles.empty())
            return false;
        for (auto const& [guid, member] : guild->bots)
        {
            auto it = profiles.find(guid.GetCounter());
            if (it == profiles.end())
                continue;
            uint32 wanted = 0;
            for (auto const& r : it->second.data)
                if (r.owner == owner && r.targets.contains(entry))
                    wanted = std::max(wanted, uint32(std::count(r.plan.pins.begin(), r.plan.pins.end(), entry)));
            if (wanted)
                pins.emplace_back(guid, wanted);
        }
    }

    uint32 pending = 0;
    for (auto const& [guid, wanted] : pins)
    {
        auto member = ObjectAccessor::FindPlayer(guid);
        uint32 held = member ? member->GetItemCount(entry) : 0;
        if (auto store = sRoleService.GetStore(guid))
            held += uint32(std::count_if(store->begin(), store->end(), [entry](auto const& p) { return p.entry == entry; }));
        if (held >= wanted)
            continue;
        if (guid == bot->GetGUID())
            return false;
        pending += wanted - held;
    }
    return pending && sStorageService.GetAmountOfEntry(owner, entry) <= pending;
}

namespace
{
    // Do not let an ordinary bag upgrade break an achieved goal. GearPlan's own
    // validated multi-slot swaps may temporarily change a count between swaps.
    thread_local Player* fitting = nullptr;
    bool Allows(Player* bot, Plan const& p, ItemTemplate const* t, uint8 slot)
    {
        if (slot >= Slots)
            return true;
        auto worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (worn && worn->GetEntry() == p.pins[slot] && t->ItemId != p.pins[slot])
            return false;
        if (t->ItemId == p.pins[slot])
            return true;
        if (t->InventoryType == INVTYPE_2HWEAPON && p.pins[EQUIPMENT_SLOT_OFFHAND])
            return false;
        for (auto const& goal : p.goals)
        {
            bool before = worn && worn->GetTemplate()->ItemSet == goal.set;
            bool after = t->ItemSet == goal.set;
            if (before == after)
                continue;
            uint32 count = 0;
            for (uint8 s = 0; s < Slots; ++s)
                if (auto item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
                    count += item->GetTemplate()->ItemSet == goal.set;
            if (before && ((goal.required & (1u << slot)) || count <= goal.count))
                return false;
            if (after && goal.exact && count >= goal.count)
                return false;
        }
        return true;
    }
}

bool GearPlan::AllowEquip(Player* bot, Item const* item, uint8 slot)
{
    if (!bot || !item || fitting == bot || !Active(bot) || !Driven(bot) || !Mask(item->GetTemplate()) ||
        Fishing::HasPoleEquipped(bot) || item->GetEntry() == 15138) // temporary Onyxia Scale Cloak
        return true;
    if (slot == NULL_SLOT)
        slot = bot->FindEquipSlot(item->GetTemplate(), NULL_SLOT, true);
    return Allows(bot, Current(bot).plan, item->GetTemplate(), slot);
}

int GearPlan::Priority(Player* bot, ItemTemplate const* t)
{
    if (!Mask(t) || !Active(bot))
        return 0;
    bool const tank = sRoleService.IsDungeonSetOn(bot->GetGUID()) && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank;
    uint32 const slots = UsableSlots(t, bot, tank);
    if (!slots)
        return -1;
    auto r = Current(bot);
    if (r.targets.contains(t->ItemId))
    {
        if (!CanWear(bot, t) || bot->HasItemCount(t->ItemId, r.plan.Copies(t->ItemId), false))
            return -1;
        if (auto result = Resolve(r, bot, 0, t->ItemId, tank))
            for (unsigned s = 0; s < Slots; ++s)
                if (result->items[s] == t->ItemId)
                    return r.plan.pins[s] == t->ItemId ? 3 : 2;
        return -1;
    }
    for (uint8 slot = 0; slot < Slots; ++slot)
        if ((slots & (1u << slot)) && Allows(bot, r.plan, t, slot))
            return 0;
    return -1;
}

bool GearPlan::Vote(Player* bot, Roll const* roll)
{
    if (!roll || !Active(bot) || !bot->GetGroup() || !Driven(bot))
        return false;
    auto it = roll->playerVote.find(bot->GetGUID());
    if (it == roll->playerVote.end() || it->second != NOT_EMITED_YET)
        return false;
    auto t = sObjectMgr->GetItemTemplate(roll->itemid);
    int priority = Priority(bot, t);
    if (!priority)
        return false;
    ItemPosCountVec dest;
    bool need = priority > 0 && (roll->rollVoteMask & (1u << NEED)) &&
        bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, roll->itemid, roll->itemCount) == EQUIP_ERR_OK;
    if (need)
        LOG_INFO("module.ga.activity", "activity: {} needs item {} for a gear plan ({})",
            bot->GetName(), roll->itemid, priority == 3 ? "fixed slot" : "set goal");
    ObjectGuid key = roll->itemGUID;
    bot->GetGroup()->CountRollVote(bot->GetGUID(), key, need ? NEED : PASS);
    return true;
}

void GearPlan::Equip(Player* bot)
{
    if (!Active(bot) || !Quiet(bot))
        return;
    sRoleService.ReleasePlanned(bot);
    auto r = Current(bot);
    bool const tank = sRoleService.IsDungeonSetOn(bot->GetGUID()) && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank;
    auto pick = Resolve(r, bot, 0, 0, tank);
    if (!pick)
        return;
    struct FitScope
    {
        explicit FitScope(Player* b) { fitting = b; }
        ~FitScope() { fitting = nullptr; }
    } scope(bot);
    auto items = Inventory(bot);
    for (uint8 slot = 0; slot < Slots; ++slot)
    {
        uint32 entry = pick->items[slot];
        if (!entry || (pick->missing & (1u << slot)))
            continue;
        auto old = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (old && old->GetEntry() == entry)
            continue;
        // Automatic places still use the standard upgrade logic. A fallback
        // is needed here only to remove surplus pieces of an exact set.
        if (!r.targets.contains(entry) && (!old || !r.targets.contains(old->GetEntry()) ||
            !Allows(bot, r.plan, sObjectMgr->GetItemTemplate(entry), slot)))
            continue;
        if (slot == EQUIPMENT_SLOT_BACK && old && old->GetEntry() == 15138 && bot->GetMapId() == 469)
            continue;
        for (Item* item : items)
            if (item->GetEntry() == entry && (!item->IsEquipped() ||
                (r.plan.pins[slot] == entry && r.plan.pins[item->GetSlot()] != entry)))
            {
                uint16 dest = 0;
                if (bot->CanEquipItem(slot, dest, item, true) == EQUIP_ERR_OK)
                    bot->SwapItem(item->GetPos(), dest);
                break;
            }
    }
}

void GearPlan::Step(Player* bot, bool run)
{
    {
        std::unique_lock lock(guard);
        auto it = profiles.find(bot->GetGUID().GetCounter());
        if (it == profiles.end())
            return;
        auto& state = it->second;
        uint32 now = getMSTime();
        if (state.run == run && state.last && getMSTimeDiff(state.last, now) < 10000)
            return;
        state.run = run;
        state.last = now;
    }
    Equip(bot);
}

bool GearPlan::Supply(Player* bot, uint32 owner)
{
    Profiles plans;
    {
        std::shared_lock lock(guard);
        auto it = profiles.find(bot->GetGUID().GetCounter());
        if (it == profiles.end())
            return false;
        plans = it->second;
    }
    if (!Quiet(bot) || !sStorageService.HasAccess(bot))
        return false;
    uint32 taken = 0;
    auto store = sRoleService.GetStore(bot->GetGUID());
    for (bool run : {plans.run, !plans.run})
    {
        auto const& r = plans.data[run];
        if (r.plan.Empty() || taken >= 2)
            continue;
        bool const tank = run && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank;
        auto pick = Resolve(r, bot, owner, 0, tank, true);
        if (!pick)
            continue;
        for (uint8 s = 0; s < Slots; ++s)
        {
            uint32 entry = pick->items[s];
            if (!entry || !r.targets.contains(entry) || (pick->missing & (1u << s)) ||
                !sStorageService.GetAmountOfEntry(owner, entry))
                continue;
            uint32 held = bot->GetItemCount(entry);
            if (store)
                held += uint32(std::count_if(store->begin(), store->end(), [entry](auto const& piece){ return piece.entry == entry; }));
            if (held >= r.plan.Copies(entry))
                continue;
            std::string error;
            for (auto const& item : sStorageService.List(owner))
                if (item.entry == entry && sStorageService.Withdraw(bot, entry, item.randomProperty, 1, error))
                {
                    ++taken;
                    break;
                }
            if (taken >= 2)
                break;
        }
    }
    if (taken)
        Equip(bot);
    return taken != 0;
}

namespace
{
    std::string Lower(std::string s)
    {
        for (char& ch : s)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    std::string SetName(uint32 id)
    {
        auto row = sItemSetStore.LookupEntry(id);
        std::string name = row && row->name[0] ? row->name[0] : std::to_string(id);
        auto tier = Tier(id);
        return tier.empty() ? name : std::string(tier) + " " + name;
    }

    std::string Bonuses(uint32 id)
    {
        auto row = sItemSetStore.LookupEntry(id);
        if (!row)
            return {};
        uint32 counts = 0;
        for (unsigned i = 0; i < MAX_ITEM_SET_SPELLS; ++i)
        {
            auto n = row->items_to_triggerspell[i];
            if (row->spells[i] && n && n < Slots)
                counts |= 1u << n;
        }
        std::string text;
        for (unsigned n = 1; n < Slots; ++n)
            if (counts & (1u << n))
                text += (text.empty() ? "" : "/") + std::to_string(n);
        return text;
    }

    uint32 SetMask(uint32 id, GuildBot const& bot, Player* player, bool tank)
    {
        uint32 slots = 0;
        auto found = sets.find(id);
        if (found != sets.end())
            for (auto item : found->second)
                if (Fits(item, bot.classId, bot.race))
                    slots |= UsableSlots(item, player, tank);
        return slots;
    }

    std::vector<Message> Search(GuildBot const& bot, Player* player, bool tank, int64 slot, std::string const& query)
    {
        std::vector<Message> rows;
        std::string q = Lower(query);
        Id id = 0;
        if (!Number(q, id))
            id = 0;
        if (slot == -1)
        {
            // Unfiltered search starts with the bot's tier sets.
            for (bool tierOnly : {true, false})
                for (auto const& pair : sets)
                {
                    uint32 key = pair.first;
                    if (Tier(key).empty() == tierOnly)
                        continue;
                    auto name = SetName(key);
                    if (id ? key != id : Lower(name).find(q) == std::string::npos)
                        continue;
                    auto mask = SetMask(key, bot, player, tank);
                    if (mask)
                        rows.push_back(Message("GPHIT").Set("id",key).Set("n",name).Set("mask",mask));
                    if (rows.size() == 24)
                        return rows;
                }
        }
        else if (slot >= 0 && slot < Slots && (id || q.size() >= 2))
        {
            for (auto const& [entry, t] : *sObjectMgr->GetItemTemplateStore())
            {
                if (!Fits(&t, bot.classId, bot.race) || !(UsableSlots(&t, player, tank) & (1u << slot)))
                    continue;
                if (id ? entry != id : Lower(t.Name1).find(q) == std::string::npos)
                    continue;
                rows.push_back(Message("GPHIT").Set("id",entry).Set("n",t.Name1).Set("lv",t.RequiredLevel).Set("set",t.ItemSet));
                if (rows.size() == 24)
                    break;
            }
        }
        return rows;
    }
}

void GadvProtocol::OnGearPlan(uint32 accountId, AdventureGuild& guild, Message const& msg)
{
    auto r = msg.GetInt("r");
    auto fail = [&](std::string const& text) { Error(accountId, r, "GEAR_INVALID", text); };
    int64 guid = msg.GetInt("g").value_or(0), idx = msg.GetInt("p").value_or(-1);
    auto bot = guid > 0 && guid <= UINT32_MAX ? guild.FindBot(ObjectGuid::Create<HighGuid::Player>(uint32(guid))) : nullptr;
    if (!bot || idx < 0 || idx > 1)
        return fail("Select a roster bot and a gear profile.");
    uint8 profile = uint8(idx);
    Player* player = ObjectAccessor::FindPlayer(bot->guid);
    bool const tank = profile && sRoleService.GetRole(bot->guid) == DungeonRole::Tank;
    uint32 owner = guild.ownerAccount;
    std::string action = msg.GetString("a");
    Message meta("GPLAN_BEGIN");
    meta.Set("g",guid).Set("p",profile).Set("a",action).Set("r",r.value_or(0));
    if (action == "search")
    {
        auto text = msg.GetString("q");
        auto slot = msg.GetInt("slot").value_or(-2);
        if (text.size() > 80 || slot < -1 || slot >= Slots)
            return fail("Invalid search.");
        SendBlock(accountId, "GPLAN", Search(*bot, player, tank, slot, text), meta.Set("slot",slot));
        return Ack(accountId, r);
    }
    bool named = action == "template" || action == "delete";
    if (!named && action != "read" && action != "save" && action != "preview")
        return fail("Unknown gear plan request.");
    Record record{owner, bot->classId, msg.GetString("pins"), msg.GetString("goals")};
    std::string name = msg.GetString("name");
    std::vector<Message> rows;
    if (action == "read" || action == "delete")
    {
        record = Record{owner, bot->classId};
        std::shared_lock lock(guard);
        auto it = profiles.find(uint32(guid));
        if (it != profiles.end() && it->second.data[profile].owner == owner)
            record = it->second.data[profile];
    }
    else
    {
        if (!msg.Has("pins") || !msg.Has("goals"))
            return fail("Incomplete plan.");
        if (std::string error = Prepare(record, bot->race, player, tank); !error.empty())
            return fail(error);
    }
    if (named || action == "save")
    {
        if (named && (name.empty() || name.size() > 40 || name.front() == ' ' || name.back() == ' ' ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-") != std::string::npos))
            return fail("Use 1-40 letters, numbers, spaces, hyphens or underscores.");
        if (!named)
            name.clear();
        TemplateKey key{owner,bot->classId,profile,name};
        std::unique_lock lock(guard);
        if (action == "template")
        {
            if (record.plan.Empty())
                return fail("Add an item or set before creating a template.");
            if (templates.contains(key))
                return fail("Choose a new name or delete the old template first.");
            unsigned count = 0;
            for (auto const& [k, t] : templates)
                count += t.owner == owner && t.cls == bot->classId && std::get<2>(k) == profile;
            if (count >= 20)
                return fail("This class already has 20 templates for this profile.");
            templates[key] = record;
        }
        else if (action == "delete")
            templates.erase(key);
        else
        {
            auto& state = profiles[uint32(guid)];
            state.data[profile] = record;
            state.last = 0;
            if (state.data[0].plan.Empty() && state.data[1].plan.Empty())
                profiles.erase(uint32(guid));
        }
        // Only validated decimal rows and restricted template names reach SQL.
        if (action == "delete" || record.plan.Empty())
            CharacterDatabase.Execute("DELETE FROM ga_gear_plan WHERE owner_account={} AND bot_guid={} AND profile={} "
                "AND class_id={} AND template_name='{}'", owner, named ? 0 : guid, profile, bot->classId, name);
        else
            CharacterDatabase.Execute("REPLACE INTO ga_gear_plan (owner_account,bot_guid,profile,class_id,template_name,pins,goals) "
                "VALUES ({},{},{},{},'{}','{}','{}')", owner, named ? 0 : guid, profile, bot->classId, name, record.pins, record.goals);
    }
    {
        std::shared_lock lock(guard);
        for (auto const& [key, t] : templates)
            if (t.owner == owner && t.cls == bot->classId && std::get<2>(key) == profile)
                rows.push_back(Message("GPTPL").Set("n",std::get<3>(key)).Set("pins",t.pins).Set("goals",t.goals));
    }
    for (auto const& goal : record.plan.goals)
        rows.push_back(Message("GPSET").Set("id",goal.set).Set("n",SetName(goal.set)).Set("bonus",Bonuses(goal.set))
            .Set("mask",SetMask(goal.set,*bot,player,tank)));
    uint32 const storage = player && sStorageService.HasAccess(player) ? owner : 0;
    auto selected = Resolve(record, player, storage, 0, tank, true);
    auto store = sRoleService.GetStore(bot->guid);
    for (uint8 s = 0; s < Slots; ++s)
    {
        if (!(Wearable & (1u << s)))
            continue;
        auto worn = player ? player->GetItemByPos(INVENTORY_SLOT_BAG_0, s) : nullptr;
        auto target = selected ? sObjectMgr->GetItemTemplate(selected->items[s]) : nullptr;
        Message row("GPSLOT");
        row.Set("slot",s).Set("w",worn ? worn->GetEntry() : 0u).Set("wn",worn ? worn->GetTemplate()->Name1 : "")
            .Set("ws",worn ? worn->GetTemplate()->ItemSet : 0u);
        if (target && record.targets.contains(target->ItemId))
        {
            auto entry = target->ItemId;
            uint32 ordinal = 1;
            if (player && record.plan.Copies(entry) > 1)
            {
                uint8 first = s == 15 || s == 16 ? 15 : uint8(s & ~1u);
                auto right = player->GetItemByPos(INVENTORY_SLOT_BAG_0, first + 1);
                if ((s == first) == bool(right && right->GetEntry() == entry))
                    ordinal = 2;
            }
            uint32 held = player ? player->GetItemCount(entry) : 0;
            uint32 stored = store ? uint32(std::count_if(store->begin(), store->end(),
                [entry](auto const& piece){ return piece.entry == entry; })) : 0;
            std::string status = !player ? "Offline" : worn && worn->GetEntry() == entry ? "Equipped" :
                !CanWear(player, target) ? "Not usable" : (selected->missing & (1u << s)) ? "Missing" :
                held >= ordinal ? "Owned" : held + stored >= ordinal ? "Role store" :
                sStorageService.HasAccess(player) && sStorageService.GetAmountOfEntry(owner,entry) ? "Storage" : "Missing";
            row.Set("id",entry).Set("n",target->Name1).Set("set",target->ItemSet).Set("status",status);
            if (status == "Missing")
            {
                auto source = sFarming.InspectItem(entry,guild.team);
                row.Set("source",source.dungeonName.empty() ? Farming::SourceTag(source) : source.dungeonName);
                row.Set("farm",source.farmable);
            }
        }
        rows.push_back(std::move(row));
    }
    meta.Set("pins",record.pins).Set("goals",record.goals);
    SendBlock(accountId, "GPLAN", rows, meta);
    Ack(accountId, r);
}
