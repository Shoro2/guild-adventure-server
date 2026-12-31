/*
 * GearGoals: see GearGoals.h.
 */

#include "GearGoals.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "CraftOrders.h"
#include "DungeonRoles.h"
#include "Farming.h"
#include "GearPlans.h"
#include "GearUpkeep.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Professions.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Storage/CraftService.h"
#include "Storage/StorageService.h"
#include "Timer.h"
#include "World.h"
#include <algorithm>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    // The guild's recipes and where their materials come from; and a character's gear.
    constexpr uint32 ProductsMs = 10 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 RateMs = 5 * MINUTE * IN_MILLISECONDS;
    constexpr std::size_t RatedPerUpdate = 3;
    // Less than this is not worth its materials.
    constexpr float MinGain = 0.05f;
    // A goal keeps its place against another piece that is only a little better.
    constexpr float KeepFactor = 1.1f;
    // How much is under way at once. The goals beyond wait for their turn, the greatest gain first.
    constexpr std::size_t MaxPieces = 15;
    constexpr std::size_t MaxFarmItems = 6;
    // One piece asks for no more of a farmed material than this, and for no more casts that take a day each.
    constexpr uint32 MaxFarmCount = 60;
    constexpr uint32 MaxLongCasts = 4;
    constexpr uint8 MaxDepth = 5;
    constexpr uint32 NoProgressMs = 2 * HOUR * IN_MILLISECONDS;
    constexpr uint32 BarredMs = DAY * IN_MILLISECONDS;

    enum class Reach : uint8 { Yes, Later, No };

    // Whether the guild can get what a piece takes. What one piece uses up of the storage is gone for the next.
    struct Supply
    {
        AdventureGuild const& guild;
        std::vector<Player*> const& members;
        std::map<uint32, uint32> const& barred;
        std::map<uint32, uint32> stock;
        std::set<uint32> farm;
        std::map<uint32, bool> inWorld;
        std::map<uint32, bool> soldBy;
        uint32 now = getMSTime();

        uint32& StockOf(uint32 entry)
        {
            auto [itr, added] = stock.try_emplace(entry, 0u);
            if (added)
                itr->second = sStorageService.GetAmount(guild.ownerAccount, entry, 0);
            return itr->second;
        }

        void Look(uint32 entry)
        {
            if (inWorld.count(entry))
                return;
            float const minChance = float(std::clamp(sBotSettings.GetForGuild(guild.ownerAccount, Setting::FarmMinDropChance), 0, 100)) / 100.0f;
            FarmItem const info = sFarming.InspectItem(entry, guild.team, minChance);
            auto const given = barred.find(entry);
            inWorld[entry] = (given == barred.end() || getMSTimeDiff(given->second, now) >= BarredMs) &&
                CraftOrders::FarmsInWorld(guild, info, minChance);
            soldBy[entry] = info.hasVendor;
        }

        bool Get(uint32 entry, uint32 count, std::vector<uint32>& path, uint8 depth)
        {
            uint32& have = StockOf(entry);
            uint32 const used = std::min(have, count);
            have -= used;
            count -= used;
            if (!count)
                return true;
            if (depth > MaxDepth || std::find(path.begin(), path.end(), entry) != path.end())
                return false;
            if (sCraftOrders.IsDisenchantProduct(entry))
                return sCraftOrders.IsCommonDisenchantProduct(entry) && CraftOrders::BestEnchanter(guild) != nullptr;
            if (sProfessions.IsPigment(entry))
                return CraftOrders::BestScribe(guild) != nullptr;
            Look(entry);
            path.push_back(entry);
            bool found = false;
            if (entry == CraftOrders::RefinedSalt)
                found = sCraftOrders.SaltShakerUser(guild, members, false) && Get(CraftOrders::RawSalt, count, path, uint8(depth + 1)) &&
                    (sCraftOrders.SaltShakerUser(guild, members) || Get(CraftOrders::SaltShaker, 1, path, uint8(depth + 1)));
            // (No transmute that takes a day for what creatures drop, as the supply of the craft orders has it.)
            for (auto member = members.begin(); !found && member != members.end(); ++member)
                if (SpellInfo const* spell = CraftOrders::KnownRecipe(*member, entry))
                    found = Make(spell, entry, count, inWorld[entry] ? 0 : MaxLongCasts, path, depth);
            path.pop_back();
            if (found)
                return true;
            if (soldBy[entry])
                return true;
            if (!inWorld[entry] || count > MaxFarmCount)
                return false;
            farm.insert(entry);
            return true;
        }

        bool Make(SpellInfo const* spell, uint32 item, uint32 count, uint32 longCasts, std::vector<uint32>& path, uint8 depth)
        {
            uint32 const perCast = std::max<uint32>(1, CraftOrders::CreatedPerCast(spell, item));
            uint32 const casts = (count + perCast - 1) / perCast;
            if ((spell->RecoveryTime >= HOUR * IN_MILLISECONDS || spell->CategoryRecoveryTime >= HOUR * IN_MILLISECONDS) && casts > longCasts)
                return false;
            auto const stockBefore = stock;
            auto const farmBefore = farm;
            for (uint8 r = 0; r < MAX_SPELL_REAGENTS; ++r)
                if (spell->Reagent[r] > 0 && spell->ReagentCount[r] &&
                    !Get(uint32(spell->Reagent[r]), spell->ReagentCount[r] * casts, path, uint8(depth + 1)))
                {
                    stock = stockBefore;
                    farm = farmBefore;
                    return false;
                }
            return true;
        }

        // `Later`: it could, but the guild farms enough for now.
        Reach Take(SpellInfo const* spell, uint32 item, bool limit)
        {
            // It is there and waits for its wearer, or somebody makes it right now out of what the storage no longer has.
            if (uint32& have = StockOf(item))
            {
                --have;
                return Reach::Yes;
            }
            if (sCraftOrders.IsBeingMade(guild.ownerAccount, item))
                return Reach::Yes;
            auto const stockBefore = stock;
            auto const farmBefore = farm;
            std::vector<uint32> path{ item };
            if (!Make(spell, item, 1, MaxLongCasts, path, 0))
                return Reach::No;
            if (!limit || farm.size() <= MaxFarmItems || farm.size() == farmBefore.size())
                return Reach::Yes;
            stock = stockBefore;
            farm = farmBefore;
            return Reach::Later;
        }
    };

    bool AtCap(Player const* player)
    {
        return player->GetLevel() >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    }

    bool HasGot(GearGoal const& goal)
    {
        Player const* wearer = ObjectAccessor::FindPlayer(goal.wearer);
        if (!wearer)
            return false;
        if (goal.rank.planned)
            return GearPlan::PinsMissing(wearer, goal.item) == 0;
        if (wearer->GetItemCount(goal.item, true))
            return true;
        std::vector<RolePiece> const* set = sRoleService.GetStore(goal.wearer);
        return set && std::any_of(set->begin(), set->end(), [&](RolePiece const& piece) { return piece.entry == goal.item; });
    }
}

GearGoals& GearGoals::Instance()
{
    static GearGoals instance;
    return instance;
}

void GearGoals::ListProducts(AdventureGuild const& guild, std::vector<Player*> const& members, State& state) const
{
    std::map<uint32, Product> found;
    for (Player* member : members)
    {
        if (!sBotSettings.IsOn(member, Setting::ProfessionsCraftGear))
            continue;
        for (auto const& [spellId, known] : member->GetSpellMap())
        {
            if (!known || known->State == PLAYERSPELL_REMOVED || !known->Active)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || !CraftService::IsCraftRecipe(info))
                continue;
            uint32 const item = CraftOrders::CreatedItem(info);
            ItemTemplate const* proto = item ? sObjectMgr->GetItemTemplate(item) : nullptr;
            if (!proto || !Gear::SlotGroup(proto) || proto->Quality < ITEM_QUALITY_UNCOMMON ||
                proto->RequiredLevel > sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
                continue;
            Product& product = found[item];
            product.item = item;
            product.proto = proto;
            if (!product.spell)
                product.spell = spellId;
            product.makers.push_back(member->GetGUID());
        }
    }
    state.products.clear();
    Supply supply{ guild, members, state.barred };
    for (auto& [item, product] : found)
    {
        // Each by itself, out of the whole storage: who gets what there is not enough of is settled in Choose.
        supply.stock.clear();
        supply.farm.clear();
        if (supply.Take(sSpellMgr->GetSpellInfo(product.spell), item, false) != Reach::No)
            state.products.push_back(std::move(product));
    }
}

void GearGoals::Rate(Player* player, State& state) const
{
    Rated& rated = state.rated[player->GetGUID()];
    rated.at = std::max<uint32>(getMSTime(), 1);
    rated.choices.clear();

    std::vector<GearGoal> own;
    std::vector<ItemTemplate const*> pieces;
    for (Product const& product : state.products)
    {
        bool const bound = product.proto->Bonding == BIND_WHEN_PICKED_UP;
        if ((bound && std::find(product.makers.begin(), product.makers.end(), player->GetGUID()) == product.makers.end()) ||
            !Professions::CanWear(player, product.proto) || player->GetItemCount(product.item, true))
            continue;
        GearGoal goal;
        goal.wearer = player->GetGUID();
        goal.item = product.item;
        goal.spell = product.spell;
        goal.group = Gear::SlotGroup(product.proto);
        goal.bound = bound;
        goal.rank.itemLevel = product.proto->ItemLevel;
        goal.rank.item = product.item;
        goal.rank.wearer = player->GetGUID().GetCounter();
        own.push_back(goal);
        pieces.push_back(product.proto);
    }
    std::vector<BotDriver::PieceScore> scores;
    BotDriver::PieceScores(player, pieces, scores);
    for (std::size_t i = 0; i < own.size(); ++i)
    {
        GearGoal& goal = own[i];
        // (A trinket worn for its effect scores nothing: any other one would look better, and the weights cannot tell.)
        if (goal.group == INVTYPE_TRINKET && scores[i].worn <= 0.0f && player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_TRINKET1) &&
            player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_TRINKET2))
            continue;
        goal.rank.score = scores[i].piece;
        goal.rank.gain = GearRanking::Gain(scores[i].piece, scores[i].worn);
        // (Its own rating last: that is the dear part. A slot its gear plan fixes says no here.)
        if (goal.rank.score > 0.0f && goal.rank.gain >= MinGain && BotDriver::IsUpgrade(player, goal.item, 0))
            rated.choices.push_back(goal);
        float piece = 0.0f, set = 0.0f;
        if (!sRoleService.IsRoleUpgrade(player, goal.item, 0, &piece, &set))
            continue;
        GearGoal role = goal;
        role.forRole = true;
        role.rank.score = piece;
        role.rank.gain = GearRanking::Gain(piece, set);
        if (role.rank.gain >= MinGain)
            rated.choices.push_back(role);
    }
    std::sort(rated.choices.begin(), rated.choices.end(), [](GearGoal const& a, GearGoal const& b) { return GearRanking::Before(a.rank, b.rank); });
}

void GearGoals::Choose(AdventureGuild const& guild, std::vector<Player*> const& members, State& state) const
{
    // One goal per place at a time (two fingers are one place here): when it is worn the next look finds the next one.
    struct Place
    {
        std::vector<GearGoal> choices;
        std::size_t next = 0;
        bool kept = false;
    };
    std::map<std::tuple<ObjectGuid, bool, uint32>, Place> places;
    for (auto const& [guid, rated] : state.rated)
        for (GearGoal const& choice : rated.choices)
            if (!HasGot(choice))
                places[{ guid, choice.forRole, choice.group }].choices.push_back(choice);
    for (GearGoal const& old : state.goals)
    {
        auto place = places.find({ old.wearer, old.forRole, old.group });
        if (old.rank.planned || place == places.end())
            continue;
        std::vector<GearGoal>& choices = place->second.choices;
        auto same = std::find_if(choices.begin(), choices.end(), [&](GearGoal const& choice) { return choice.item == old.item; });
        if (same == choices.end() || choices.front().rank.score > same->rank.score * KeepFactor)
            continue;
        std::rotate(choices.begin(), same, same + 1);
        place->second.kept = true;
    }
    // (After a restart the open orders tell what was under way.)
    if (state.goals.empty())
        for (auto& [key, place] : places)
        {
            auto const ordered = std::find_if(place.choices.begin(), place.choices.end(),
                [&](GearGoal const& choice) { return sCraftOrders.HasGearOrder(guild.ownerAccount, choice.item); });
            if (ordered == place.choices.end() || place.choices.front().rank.score > ordered->rank.score * KeepFactor)
                continue;
            std::rotate(place.choices.begin(), ordered, ordered + 1);
            place.kept = true;
        }

    // What is under way stays under way, then the greatest gain. What cannot be had gives way to the next best piece.
    std::vector<Place*> open;
    for (auto& [key, place] : places)
        open.push_back(&place);
    auto const before = [](Place const* a, Place const* b)
    {
        if (a->kept != b->kept)
            return a->kept;
        return GearRanking::Before(a->choices[a->next].rank, b->choices[b->next].rank);
    };
    Supply supply{ guild, members, state.barred };
    std::vector<GearGoal> goals;
    std::set<uint32> pieces;
    while (!open.empty())
    {
        auto const first = std::min_element(open.begin(), open.end(), before);
        Place* const place = *first;
        GearGoal const& goal = place->choices[place->next];
        // (What it levels in serves its dungeon set too, until that has something better: one copy is enough.)
        if (std::any_of(goals.begin(), goals.end(), [&](GearGoal const& other) { return other.wearer == goal.wearer && other.item == goal.item; }))
        {
            open.erase(first);
            continue;
        }
        // (What is under way is not put off again: bots had farmed for it already when the storage ran out of something else.)
        bool const fits = place->kept || pieces.count(goal.item) || pieces.size() < MaxPieces;
        Reach const reach = fits ? supply.Take(sSpellMgr->GetSpellInfo(goal.spell), goal.item, !place->kept) : Reach::Later;
        if (reach == Reach::Yes)
        {
            goals.push_back(goal);
            pieces.insert(goal.item);
        }
        if (reach == Reach::No && ++place->next < place->choices.size())
        {
            place->kept = false;
            continue;
        }
        open.erase(first);
    }
    for (GearGoal const& goal : goals)
        if (std::none_of(state.goals.begin(), state.goals.end(), [&](GearGoal const& old)
            { return old.wearer == goal.wearer && old.item == goal.item && old.forRole == goal.forRole; }))
            if (Player const* wearer = ObjectAccessor::FindPlayer(goal.wearer))
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(goal.item);
                LOG_INFO(ActivityLog, "activity: the best the guild can craft for {}{}: {} (item level {}, {})", wearer->GetName(),
                    goal.forRole ? "'s dungeon set" : "", proto->Name1, proto->ItemLevel, GearRanking::BarePlace == goal.rank.gain ?
                    std::string("nothing of worth there now") : Acore::StringFormat("+{:.0f} % by its stat weights", goal.rank.gain * 100.0f));
            }
    state.goals = std::move(goals);
}

void GearGoals::Update(AdventureGuild const& guild, std::vector<Player*> const& members, bool all)
{
    State& state = _guilds[guild.ownerAccount];
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::erase_if(state.barred, [now](auto const& entry) { return getMSTimeDiff(entry.second, now) >= BarredMs; });
    if (all || !state.productsAt || getMSTimeDiff(state.productsAt, now) >= ProductsMs)
    {
        ListProducts(guild, members, state);
        state.productsAt = now;
    }
    // (Who left the guild, or was made to stop levelling below the cap, has no goals.)
    std::erase_if(state.rated, [&](auto const& entry) { return !guild.FindMember(entry.first); });
    std::vector<Player*> due;
    for (Player* member : members)
    {
        if (!AtCap(member) || !BotDriver::GetAI(member) || !sStorageService.HasAccess(member) || !member->IsAlive())
            continue;
        auto const rated = state.rated.find(member->GetGUID());
        if (all || rated == state.rated.end() || getMSTimeDiff(rated->second.at, now) >= RateMs)
            due.push_back(member);
    }
    auto const lookedAt = [&](Player* member)
    {
        auto const rated = state.rated.find(member->GetGUID());
        return rated == state.rated.end() ? uint32(-1) : getMSTimeDiff(rated->second.at, now);
    };
    std::sort(due.begin(), due.end(), [&](Player* a, Player* b) { return lookedAt(a) > lookedAt(b); });
    // (Nothing is chosen before everybody who is there has been looked at once: the first three would take it all.)
    std::size_t const unseen = std::count_if(due.begin(), due.end(), [&](Player* member) { return !state.rated.count(member->GetGUID()); });
    bool const waits = !all && unseen > RatedPerUpdate;
    if (!all && due.size() > RatedPerUpdate)
        due.resize(RatedPerUpdate);
    for (Player* member : due)
        Rate(member, state);
    if (!waits)
        Choose(guild, members, state);
}

std::vector<GearGoal> GearGoals::Of(uint32 owner) const
{
    std::vector<GearGoal> goals;
    if (auto state = _guilds.find(owner); state != _guilds.end())
        std::copy_if(state->second.goals.begin(), state->second.goals.end(), std::back_inserter(goals), [](GearGoal const& goal) { return !HasGot(goal); });
    return goals;
}

bool GearGoals::Incomplete(AdventureGuild const& guild) const
{
    auto const state = _guilds.find(guild.ownerAccount);
    if (state == _guilds.end())
        return true;
    auto const missing = [&](ObjectGuid guid)
    {
        Player const* player = ObjectAccessor::FindPlayer(guid);
        return (!player || AtCap(player)) && !state->second.rated.count(guid);
    };
    return missing(guild.leader) || std::any_of(guild.bots.begin(), guild.bots.end(), [&](auto const& entry) { return missing(entry.first); });
}

GearGoal const* GearGoals::Find(ObjectGuid wearer, uint32 item) const
{
    for (auto const& [owner, state] : _guilds)
        for (GearGoal const& goal : state.goals)
            if (goal.wearer == wearer && goal.item == item)
                return &goal;
    return nullptr;
}

void GearGoals::NoteFarm(uint32 owner, uint32 orderId, uint32 item, uint32 progress)
{
    State& state = _guilds[owner];
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    auto [watch, added] = state.farms.try_emplace(orderId, FarmWatch{ progress, now });
    if (added || watch->second.progress != progress)
    {
        watch->second = { progress, now };
        return;
    }
    if (getMSTimeDiff(watch->second.since, now) < NoProgressMs)
        return;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    LOG_INFO(ActivityLog, "activity: guild farm order #{} for {} brought nothing for {} hours: the gear that waits for it gives way to the next best for a day",
        orderId, proto ? proto->Name1 : "a material", NoProgressMs / (HOUR * IN_MILLISECONDS));
    state.barred[item] = now;
    state.farms.erase(watch);
    state.productsAt = 0;
    for (auto& [guid, rated] : state.rated)
        rated.at = now - RateMs;
}
