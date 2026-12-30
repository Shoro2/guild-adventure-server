#include "RaidPreparation.h"
#include "Ammunition.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Chat.h"
#include "CommandScript.h"
#include "CraftOrders.h"
#include "DatabaseEnv.h"
#include "DungeonRoles.h"
#include "DungeonSupplies.h"
#include "Dungeons.h"
#include "GameTime.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildEvents.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "OrderService.h"
#include "Player.h"
#include "Professions.h"
#include "Protocol/GadvProtocol.h"
#include "ScriptMgr.h"
#include "SpellMgr.h"
#include "Storage/CraftService.h"
#include "Storage/StorageService.h"
#include "Timer.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

using namespace GuildAdventure;
using namespace Acore::ChatCommands;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 StepMs = MINUTE * IN_MILLISECONDS;
    // As for the guild's consumables (Professions::ConsumablesForGuild): nothing more than this many item levels below the
    // guild's highest level.
    constexpr uint32 LevelsBelow = 15;
    // What one character drinks in one run of a raid (a group of five: a third of it).
    constexpr uint32 HealingPotions = 5, ManaPotionsHealer = 10, ManaPotionsCaster = 5, ArmourPotionsTank = 5;
    // A crafter that was sent into the profession mode is not sent again for this long: the mode hands back when it finds
    // nothing to do.
    constexpr uint32 SendAgainMs = 10 * MINUTE * IN_MILLISECONDS;

    std::unordered_map<ObjectGuid, uint32> sSentAt;

    // The protection potions the raid steps drink (OrderDungeons.cpp: DrinkProtection), by map: item, how many per member.
    std::vector<std::pair<uint32, uint32>> ProtectionFor(uint32 mapId)
    {
        constexpr uint32 GreaterFrost = 13456, GreaterNature = 13458, GreaterShadow = 13459;
        switch (mapId)
        {
            case 531: return { { GreaterNature, 2 }, { GreaterShadow, 1 } }; // Viscidus and Huhuran, Vek'lor
            case 533: return { { GreaterFrost, 1 }, { GreaterShadow, 1 } };  // Sapphiron, Loatheb
            default: return {};
        }
    }

    enum class PotionKind : uint8 { None, Healing, Mana, Armour };

    PotionKind KindOfPotion(ItemTemplate const* proto)
    {
        if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || proto->SubClass != ITEM_SUBCLASS_POTION || proto->Spells[0].SpellId <= 0)
            return PotionKind::None;
        SpellInfo const* drink = sSpellMgr->GetSpellInfo(uint32(proto->Spells[0].SpellId));
        if (!drink)
            return PotionKind::None;
        // (A rejuvenation potion gives both and costs three times as much: drunk when there is one, not ordered.)
        bool const heals = drink->HasEffect(SPELL_EFFECT_HEAL), energizes = drink->HasEffect(SPELL_EFFECT_ENERGIZE);
        if (heals && energizes)
            return PotionKind::None;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (drink->Effects[i].Effect == SPELL_EFFECT_HEAL)
                return PotionKind::Healing;
            if (drink->Effects[i].Effect == SPELL_EFFECT_ENERGIZE && drink->Effects[i].MiscValue == POWER_MANA)
                return PotionKind::Mana;
            if (drink->Effects[i].ApplyAuraName == SPELL_AURA_MOD_RESISTANCE && drink->Effects[i].MiscValue == SPELL_SCHOOL_MASK_NORMAL)
                return PotionKind::Armour;
        }
        return PotionKind::None;
    }

    // The guild's characters that are in the world, with their dungeon roles.
    struct Member
    {
        Player* player = nullptr;
        int8 role = 0;             // 0 damage, 1 tank, 2 healer
    };

    std::vector<Member> MembersOf(AdventureGuild const& guild)
    {
        std::vector<Member> members;
        for (auto const& [guid, bot] : guild.bots)
            if (Player* player = ObjectAccessor::FindConnectedPlayer(guid); player && player->IsInWorld() && bot.state != BotState::Benched)
                members.push_back({ player, int8(sRoleService.EffectiveRole(bot)) });
        if (Player* leader = ObjectAccessor::FindConnectedPlayer(guild.leader); leader && leader->IsInWorld())
            members.push_back({ leader, int8(sRoleService.EffectiveRole(guild.leaderPlan)) });
        return members;
    }

    // What the guild could use of an item: made by a recipe a character in the world knows, or in the storage.
    struct Candidate
    {
        ItemTemplate const* proto = nullptr;
        SupplyKind kind = SupplyKind::None;
        SpellInfo const* use = nullptr;
        bool craftable = false;
    };

    bool Stack(SpellInfo const* a, SpellInfo const* b)
    {
        return a->Id == b->Id || sSpellMgr->CheckSpellGroupStackRules(a, b) == SPELL_GROUP_STACK_RULE_DEFAULT;
    }
}

RaidPreparation& RaidPreparation::Instance()
{
    static RaidPreparation instance;
    return instance;
}

void RaidPreparation::Load()
{
    _preparations.clear();
    if (QueryResult result = CharacterDatabase.Query("SELECT owner_account, dungeon_id, runs, started_at FROM ga_raid_preparation"))
        do
        {
            Field const* f = result->Fetch();
            Preparation& preparation = _preparations[f[0].Get<uint32>()];
            preparation.dungeon = f[1].Get<uint32>();
            preparation.runs = std::clamp<uint32>(f[2].Get<uint8>(), 1, MaxRuns);
            preparation.startedAt = f[3].Get<uint32>();
        } while (result->NextRow());
    if (QueryResult result = CharacterDatabase.Query("SELECT owner_account, item_entry, ordered FROM ga_raid_preparation_order"))
        do
        {
            Field const* f = result->Fetch();
            if (auto itr = _preparations.find(f[0].Get<uint32>()); itr != _preparations.end())
                itr->second.orders[f[1].Get<uint32>()] = f[2].Get<uint32>();
        } while (result->NextRow());
}

void RaidPreparation::Save(uint32 owner, Preparation const& preparation) const
{
    CharacterDatabase.Execute("REPLACE INTO ga_raid_preparation (owner_account, dungeon_id, runs, started_at) VALUES ({}, {}, {}, {})",
        owner, preparation.dungeon, preparation.runs, preparation.startedAt);
    for (auto const& [item, ordered] : preparation.orders)
        CharacterDatabase.Execute("REPLACE INTO ga_raid_preparation_order (owner_account, item_entry, ordered) VALUES ({}, {}, {})",
            owner, item, ordered);
}

uint32 RaidPreparation::DungeonOf(uint32 owner) const
{
    auto itr = _preparations.find(owner);
    return itr == _preparations.end() ? 0 : itr->second.dungeon;
}

bool RaidPreparation::IsForRaid(Player const* player) const
{
    if (_preparations.empty() || !player)
        return false;
    AdventureGuild const* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID());
    uint32 const dungeon = guild ? DungeonOf(guild->ownerAccount) : 0;
    DungeonPlan const* plan = dungeon ? sDungeons.GetPlan(dungeon) : nullptr;
    return plan && plan->raid;
}

uint32 RaidPreparation::RunsOf(uint32 owner) const
{
    auto const itr = _preparations.find(owner);
    return itr != _preparations.end() ? itr->second.runs : 1;
}

bool RaidPreparation::Start(AdventureGuild& guild, uint32 dungeon, uint32 runs, std::string& text)
{
    DungeonPlan const* plan = sDungeons.GetPlan(dungeon);
    if (!plan)
    {
        text = "Unknown dungeon.";
        return false;
    }
    Preparation& preparation = _preparations[guild.ownerAccount];
    if (preparation.dungeon != dungeon || !preparation.startedAt)
        preparation.startedAt = uint32(GameTime::GetGameTime().count());
    preparation.dungeon = dungeon;
    preparation.runs = std::clamp<uint32>(runs, 1, MaxRuns);
    preparation.nextStep = 0;
    Save(guild.ownerAccount, preparation);
    text = Acore::StringFormat("The guild prepares for {} ({} run{}).", plan->name, preparation.runs, preparation.runs == 1 ? "" : "s");
    LOG_INFO(ActivityLog, "activity: the guild of account {} prepares for {} ({} runs)", guild.ownerAccount, plan->name, preparation.runs);
    return true;
}

bool RaidPreparation::Stop(AdventureGuild& guild, std::string& text)
{
    auto itr = _preparations.find(guild.ownerAccount);
    if (itr == _preparations.end())
    {
        text = "The guild prepares for nothing.";
        return false;
    }
    // Its orders that nobody has begun go; what is partly made is finished.
    uint32 taken = 0;
    for (CraftOrderView const& view : sCraftOrders.Describe(guild))
        if (itr->second.orders.count(view.order.item) && !view.order.made)
        {
            std::string ignored;
            taken += sCraftOrders.Remove(guild, view.order.id, ignored) ? 1 : 0;
        }
    _preparations.erase(itr);
    CharacterDatabase.Execute("DELETE FROM ga_raid_preparation WHERE owner_account = {}", guild.ownerAccount);
    CharacterDatabase.Execute("DELETE FROM ga_raid_preparation_order WHERE owner_account = {}", guild.ownerAccount);
    text = Acore::StringFormat("The preparation has ended; {} craft order{} taken back.", taken, taken == 1 ? "" : "s");
    LOG_INFO(ActivityLog, "activity: the guild of account {} ends its preparation: {} craft orders taken back", guild.ownerAccount, taken);
    return true;
}

std::vector<RaidNeed> RaidPreparation::Needs(AdventureGuild const& guild, uint32 dungeon, uint32 runs) const
{
    std::vector<RaidNeed> needs;
    DungeonPlan const* plan = sDungeons.GetPlan(dungeon);
    std::vector<Member> const members = MembersOf(guild);
    if (!plan || members.empty())
        return needs;
    uint32 const owner = guild.ownerAccount;
    uint32 top = 1;
    for (Member const& member : members)
        top = std::max<uint32>(top, member.player->GetLevel());

    // Everything the guild could use, by item.
    std::map<uint32, Candidate> candidates;
    auto const consider = [&](uint32 entry, bool craftable)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || proto->ItemLevel > top || proto->ItemLevel + LevelsBelow < top ||
            proto->RequiredLevel > top || proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_QUEST_ITEM)
            return;
        // (A flask takes a Black Lotus, of which a guild finds one now and then: never ordered, used when there is one.)
        if (craftable && (proto->SubClass == ITEM_SUBCLASS_FLASK || !sCraftOrders.CanSupply(guild, entry)))
            craftable = false;
        if (!craftable && !sStorageService.GetAmount(owner, entry, 0))
            return;
        Candidate& candidate = candidates[entry];
        candidate.proto = proto;
        candidate.craftable = candidate.craftable || craftable;
        candidate.kind = DungeonSupplies::Classify(proto, &candidate.use);
    };
    for (Craftable const& craftable : sCraftOrders.Craftables(guild))
        consider(craftable.item, true);
    for (StorageItem const& stored : sStorageService.List(owner))
        if (stored.amount && !stored.randomProperty)
            consider(stored.entry, false);

    // The long buffs the members give each other (Arcane Brilliance, Prayer of Fortitude, Gift of the Wild): a scroll that does
    // not go with one of them is never read.
    std::vector<SpellInfo const*> groupBuffs;
    for (Member const& member : members)
        for (auto const& [spellId, state] : member.player->GetSpellMap())
        {
            if (!state || state->State == PLAYERSPELL_REMOVED || !state->Active)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            constexpr int32 LongBuffMs = 25 * MINUTE * IN_MILLISECONDS;
            if (!info || info->IsPassive() || !info->IsPositive() || info->GetMaxDuration() < LongBuffMs || !info->HasAura(SPELL_AURA_MOD_STAT) ||
                info->Effects[EFFECT_0].TargetA.GetTarget() == TARGET_UNIT_CASTER)
                continue;
            groupBuffs.push_back(info);
        }

    std::map<uint32, uint32> want;
    // Elixirs, scrolls and coats: what rates best for each member, once at the start of a run and once after a wipe. A raid
    // renews the elixirs before its hard bosses too: they last an hour, the Temple of Ahn'Qiraj takes two and Naxxramas
    // close to three.
    constexpr uint32 RoundsPerRun = 2, MoltenCore = 409, BlackwingLair = 469, AhnQirajTemple = 531, Naxxramas = 533;
    uint32 const elixirsPerRun = plan->mapId == AhnQirajTemple || plan->mapId == Naxxramas ? 4 :
        plan->mapId == MoltenCore || plan->mapId == BlackwingLair ? 3 : RoundsPerRun;
    for (Member const& member : members)
    {
        struct Rated
        {
            Candidate const* candidate;
            float score;
        };
        std::vector<Rated> rated;
        for (auto const& [entry, candidate] : candidates)
        {
            if (!candidate.use || (candidate.kind != SupplyKind::Elixir && candidate.kind != SupplyKind::Scroll) ||
                (!candidate.craftable && sStorageService.GetAmount(owner, entry, 0) < RoundsPerRun) ||
                !DungeonSupplies::Helps(member.player, candidate.use))
                continue;
            if (float const score = BotDriver::BuffScore(member.player, member.role, entry, candidate.use); score > 0.0f)
                rated.push_back({ &candidate, score });
        }
        std::stable_sort(rated.begin(), rated.end(), [](Rated const& a, Rated const& b) { return a.score > b.score; });
        bool battle = false, guardian = false, scroll = false;
        std::vector<SpellInfo const*> buffs;
        for (Rated const& next : rated)
        {
            SpellInfo const* use = next.candidate->use;
            if (std::any_of(buffs.begin(), buffs.end(), [&](SpellInfo const* earlier) { return !Stack(use, earlier); }))
                continue;
            if (next.candidate->kind == SupplyKind::Scroll)
            {
                if (scroll || std::any_of(groupBuffs.begin(), groupBuffs.end(), [&](SpellInfo const* buff) { return !Stack(use, buff); }))
                    continue;
                scroll = true;
            }
            else
            {
                bool const isBattle = sSpellMgr->IsSpellMemberOfSpellGroup(use->Id, SPELL_GROUP_ELIXIR_BATTLE);
                bool const isGuardian = sSpellMgr->IsSpellMemberOfSpellGroup(use->Id, SPELL_GROUP_ELIXIR_GUARDIAN);
                if ((isBattle && battle) || (isGuardian && guardian) || (!isBattle && !isGuardian))
                    continue;
                battle = battle || isBattle;
                guardian = guardian || isGuardian;
            }
            buffs.push_back(use);
            want[next.candidate->proto->ItemId] += (next.candidate->kind == SupplyKind::Elixir ? elixirsPerRun : RoundsPerRun) * runs;
        }
        // The coats of its weapons: the strongest that fits each hand.
        for (uint8 hand : { uint8(EQUIPMENT_SLOT_MAINHAND), uint8(EQUIPMENT_SLOT_OFFHAND) })
        {
            Item const* weapon = member.player->GetItemByPos(INVENTORY_SLOT_BAG_0, hand);
            if (!weapon || weapon->GetTemplate()->Class != ITEM_CLASS_WEAPON)
                continue;
            Candidate const* best = nullptr;
            for (auto const& [entry, candidate] : candidates)
                if (candidate.kind == SupplyKind::WeaponCoat && candidate.use && weapon->IsFitToSpellRequirements(candidate.use) &&
                    DungeonSupplies::CoatHelps(member.player, candidate.use) && (!best || candidate.proto->ItemLevel > best->proto->ItemLevel))
                    best = &candidate;
            if (best)
                want[best->proto->ItemId] += RoundsPerRun * runs;
        }
    }

    // Potions: the best of each kind that a recipe of the guild makes (or that lies in the storage).
    std::map<PotionKind, Candidate const*> potions;
    for (auto const& [entry, candidate] : candidates)
        if (PotionKind const kind = KindOfPotion(candidate.proto); kind != PotionKind::None)
        {
            Candidate const*& best = potions[kind];
            if (!best || (candidate.craftable && !best->craftable) ||
                (candidate.craftable == best->craftable && candidate.proto->ItemLevel > best->proto->ItemLevel))
                best = &candidate;
        }
    uint32 healing = 0, mana = 0, armour = 0;
    for (Member const& member : members)
    {
        bool const caster = member.player->getPowerType() == POWER_MANA && member.player->getClass() != CLASS_HUNTER &&
            !BotDriver::FightsInMelee(member.player);
        healing += HealingPotions;
        mana += member.role == 2 ? ManaPotionsHealer : member.role == 0 && caster ? ManaPotionsCaster : 0;
        armour += member.role == 1 ? ArmourPotionsTank : 0;
    }
    uint32 const share = plan->raid ? 1 : 3;
    auto const addPotion = [&](PotionKind kind, uint32 count)
    {
        if (auto itr = potions.find(kind); itr != potions.end() && count)
            want[itr->second->proto->ItemId] += (count * runs + share - 1) / share;
    };
    addPotion(PotionKind::Healing, healing);
    addPotion(PotionKind::Mana, mana);
    addPotion(PotionKind::Armour, armour);
    for (auto const& [item, each] : ProtectionFor(plan->mapId))
        want[item] += each * uint32(members.size()) * runs;

    // The signets for the shoulders: each member that can get one fetches its own (OrderEnchants.cpp).
    std::map<uint32, uint32> signets;
    if (plan->raid)
        for (auto const& [guid, bot] : guild.bots)
            if (bot.state == BotState::Active && (bot.order.type == OrderType::Auto || bot.order.type == OrderType::Craft))
                if (Player* player = ObjectAccessor::FindConnectedPlayer(guid); player && player->IsInWorld())
                    if (uint32 const signet = sOrderService.SignetFor(player))
                        ++signets[signet];
    for (auto const& [item, count] : signets)
    {
        RaidNeed need;
        need.item = item;
        need.want = need.ordered = count;
        needs.push_back(std::move(need));
    }

    // The hunters' rounds: each buys its own, or takes what the guild storage holds.
    std::map<uint32, std::pair<uint32, uint32>> rounds; // kind -> wanted, carried
    if (plan->raid)
        for (Member const& member : members)
            if (member.player->getClass() == CLASS_HUNTER)
                if (ItemTemplate const* proto = Ammo::VendorBest(member.player))
                {
                    uint32 const stock = sBotSettings.For(member.player).ammoHunterStockRaid;
                    auto& [wanted, carried] = rounds[proto->ItemId];
                    wanted += stock;
                    carried += Ammo::EnoughForRaid(member.player) ? stock : std::min(stock, Ammo::Count(member.player));
                }
    for (auto const& [item, count] : rounds)
    {
        RaidNeed need;
        need.item = item;
        need.want = count.first;
        need.have = count.second;
        need.ordered = count.first - count.second;
        needs.push_back(std::move(need));
    }

    std::map<uint32, uint32> ordered;
    for (CraftOrderView const& view : sCraftOrders.Describe(guild))
        if (view.order.amount > view.order.made)
            ordered[view.order.item] += view.order.amount - view.order.made;
    for (auto const& [item, count] : want)
    {
        RaidNeed need;
        need.item = item;
        need.want = count;
        need.have = sStorageService.GetAmount(owner, item, 0);
        need.ordered = ordered.count(item) ? ordered[item] : 0;
        auto const known = candidates.find(item);
        if (need.have + need.ordered < need.want && (known == candidates.end() || !known->second.craftable))
            need.note = "nobody of the guild in the world knows its recipe";
        else if (need.have + need.ordered < need.want && sCraftOrders.WasDismissed(owner, item))
            need.note = "its craft order was taken back by the guild leader";
        needs.push_back(std::move(need));
    }
    return needs;
}

bool RaidPreparation::OrderGreens(AdventureGuild& guild, Preparation& preparation) const
{
    constexpr float GoodChance = 40.0f;    // percent: a piece that gives the material rarely is no way to it
    constexpr float PerPiece = 1.5f;       // of the material, when it gives it
    constexpr uint32 AtOnce = 20;
    std::vector<Player*> members;
    uint32 enchanting = 0;
    for (Member const& member : MembersOf(guild))
    {
        members.push_back(member.player);
        enchanting = std::max<uint32>(enchanting, member.player->GetSkillValue(SKILL_ENCHANTING));
    }
    if (!enchanting)
        return false;
    uint32 const owner = guild.ownerAccount;
    std::vector<Craftable> const craftables = sCraftOrders.Craftables(guild);
    std::map<uint32, uint32> ordered;
    for (CraftOrderView const& view : sCraftOrders.Describe(guild))
        if (view.order.amount > view.order.made)
            ordered[view.order.item] += view.order.amount - view.order.made;
    bool open = false;
    for (auto const& [material, count] : sProfessions.EnchantMaterials(owner, members))
    {
        uint32 const have = sStorageService.GetAmount(owner, material, 0);
        if (have >= count)
            continue;
        // What the green pieces in the storage and in the open orders give already.
        float coming = 0.0f;
        for (StorageItem const& stored : sStorageService.List(owner))
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(stored.entry); proto && proto->Quality == ITEM_QUALITY_UNCOMMON &&
                CraftOrders::CanDisenchant(stored.entry))
                coming += float(stored.amount) * sCraftOrders.DisenchantChance(stored.entry, material) / 100.0f * PerPiece;
        uint32 best = 0;
        float bestChance = GoodChance;
        for (Craftable const& craftable : craftables)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(craftable.item);
            float const chance = proto && CraftOrders::CanDisenchant(craftable.item) ? sCraftOrders.DisenchantChance(craftable.item, material) : 0.0f;
            if (chance <= 0.0f || proto->Quality != ITEM_QUALITY_UNCOMMON || CraftOrders::DisenchantSkill(craftable.item) > enchanting)
                continue;
            if (auto const itr = ordered.find(craftable.item); itr != ordered.end())
            {
                coming += float(itr->second) * chance / 100.0f * PerPiece;
                open = true;
            }
            // (The lowest piece of those that give it as well: its materials cost least.)
            if (chance > bestChance || (best && chance == bestChance && proto->ItemLevel < sObjectMgr->GetItemTemplate(best)->ItemLevel))
                if (!sCraftOrders.WasDismissed(owner, craftable.item))
                {
                    best = craftable.item;
                    bestChance = chance;
                }
        }
        float const missing = float(count - have) - coming;
        if (missing <= 0.0f || !best || ordered.count(best) || !sCraftOrders.CanSupply(guild, best))
            continue;
        uint32 const pieces = std::clamp<uint32>(uint32(std::ceil(missing / (bestChance / 100.0f * PerPiece))), 1, AtOnce);
        if (!sCraftOrders.AddForPreparation(guild, best, pieces))
            continue;
        ordered[best] += pieces;
        preparation.orders[best] += pieces;
        open = true;
        ItemTemplate const* materialProto = sObjectMgr->GetItemTemplate(material);
        LOG_INFO(ActivityLog, "activity: the guild's preparation orders {} x {} to disenchant: its enchantments lack {} x {}", pieces,
            sObjectMgr->GetItemTemplate(best)->Name1, count - have, materialProto ? materialProto->Name1 : "?");
    }
    return open;
}

uint32 RaidPreparation::SendCrafters(AdventureGuild& guild) const
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    uint32 enchanters = 0;
    std::set<ObjectGuid> taken;
    auto const send = [&](GuildBot& maker, std::string const& why)
    {
        taken.insert(maker.guid);
        sSentAt[maker.guid] = now;
        maker.order.type = OrderType::Craft;
        maker.order.zoneId = 0;
        sGuildAdventureMgr.SaveOrder(maker);
        sOrderService.OnOrderChanged(guild, maker);
        LOG_INFO(ActivityLog, "activity: {} goes into the profession mode for the guild's preparation: {}", maker.name, why);
    };
    auto const maySend = [&](GuildBot const& bot)
    {
        auto const itr = sSentAt.find(bot.guid);
        return bot.order.type == OrderType::Auto && !taken.count(bot.guid) && !sOrderService.IsInDungeonRun(guild, bot) &&
            !sOrderService.IsOnSignetTrip(bot.guid) &&
            (itr == sSentAt.end() || getMSTimeDiff(itr->second, now) > SendAgainMs);
    };
    // An enchanter that can write a scroll for the guild's gear.
    std::vector<Player*> wearers;
    for (Member const& member : MembersOf(guild))
        wearers.push_back(member.player);
    for (auto& [guid, bot] : guild.bots)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player || !player->IsInWorld() || !player->IsAlive() || bot.state != BotState::Active || !BotDriver::GetAI(player) ||
            !player->HasSkill(SKILL_ENCHANTING) || !sStorageService.HasAccess(player))
            continue;
        bool const toSend = maySend(bot);
        if (!toSend && bot.order.type != OrderType::Craft)
            continue;
        std::string what;
        uint32 lackVellum = 0, disenchanted = 0;
        if (!sProfessions.EnchantScrollForGuild(player, wearers, what, lackVellum, false, &disenchanted))
            continue;
        ++enchanters;
        if (toSend)
            send(bot, what);
    }
    for (CraftOrderView const& view : sCraftOrders.Describe(guild))
    {
        if (view.order.made >= view.order.amount)
            continue;
        GuildBot* maker = nullptr;
        bool working = false;
        for (auto& [guid, bot] : guild.bots)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(guid);
            if (!player || !player->IsInWorld() || !player->IsAlive() || bot.state != BotState::Active || !BotDriver::GetAI(player) ||
                !sStorageService.HasAccess(player))
                continue;
            bool canMake = false;
            for (uint32 spellId : sProfessions.RecipesFor(view.order.item))
                if (player->HasSpell(spellId) && !player->HasSpellCooldown(spellId))
                    if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId); spell && Professions::CarriesToolsOf(player, spell) &&
                        CraftService::CraftableCount(player, spell))
                        canMake = true;
            if (!canMake)
                continue;
            if (bot.order.type == OrderType::Craft)
                working = true;
            else if (!maker && maySend(bot))
                maker = &bot;
        }
        if (!working && maker)
            send(*maker, Acore::StringFormat("{} ({} of {} made)", view.itemName, view.order.made, view.order.amount));
    }
    return enchanters;
}

void RaidPreparation::Step(AdventureGuild& guild)
{
    auto itr = _preparations.find(guild.ownerAccount);
    if (itr == _preparations.end())
        return;
    Preparation& preparation = itr->second;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (preparation.nextStep && static_cast<int32>(preparation.nextStep - now) > 0)
        return;
    preparation.nextStep = now + StepMs;
    // Not while the guild is still on its way into the world (after a start of the server nobody is there, so nothing was
    // wanted, and the preparation ended as "ready") nor while it is offline.
    uint32 active = 0, there = 0;
    for (auto const& [guid, bot] : guild.bots)
        if (bot.state != BotState::Benched)
        {
            ++active;
            if (Player* player = ObjectAccessor::FindConnectedPlayer(guid); player && player->IsInWorld())
                ++there;
        }
    if (!there || there * 5 < active * 4)
        return;

    bool open = false, changed = false;
    std::string unmade;
    for (RaidNeed const& need : Needs(guild, preparation.dungeon, preparation.runs))
    {
        if (need.have >= need.want)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(need.item);
        // (A hunter that finds no vendor or has no money does not keep the preparation open for good.)
        constexpr uint32 RoundsWaitSeconds = 2 * HOUR;
        if (proto && proto->Class == ITEM_CLASS_PROJECTILE &&
            uint32(GameTime::GetGameTime().count()) > preparation.startedAt + RoundsWaitSeconds)
            continue;
        if (!need.note.empty())
        {
            unmade += (unmade.empty() ? "" : ", ") + std::string(proto ? proto->Name1 : "?");
            continue;
        }
        open = true;
        if (need.have + need.ordered >= need.want)
            continue;
        uint32 const missing = need.want - need.have - need.ordered;
        if (!sCraftOrders.AddForPreparation(guild, need.item, missing))
            continue;
        preparation.orders[need.item] += missing;
        changed = true;
        LOG_INFO(ActivityLog, "activity: the guild's preparation orders {} x {} ({} wanted, {} in the storage, {} ordered before)", missing,
            proto ? proto->Name1 : "?", need.want, need.have, need.ordered);
    }
    open = OrderGreens(guild, preparation) || open;
    if (changed || open)
        Save(guild.ownerAccount, preparation);
    // (Not whether anybody was sent at all: the guild's other craft orders never run out, and the preparation of a guild that
    // had everything never ended, 2026-12-30.)
    if (SendCrafters(guild) || open)
    {
        sGadvProtocol.PushRaidPreparation(guild);
        return;
    }
    DungeonPlan const* plan = sDungeons.GetPlan(preparation.dungeon);
    std::string const line = Acore::StringFormat("The guild is ready for {}{}.", plan ? plan->name : "its raid",
        unmade.empty() ? std::string() : " (nobody can make: " + unmade + ")");
    LOG_INFO(ActivityLog, "activity: {}", line);
    RecordEvent(guild, "INFO", ObjectGuid::Empty, line);
    CharacterDatabase.Execute("DELETE FROM ga_raid_preparation WHERE owner_account = {}", guild.ownerAccount);
    CharacterDatabase.Execute("DELETE FROM ga_raid_preparation_order WHERE owner_account = {}", guild.ownerAccount);
    _preparations.erase(itr);
    sGadvProtocol.PushRaidPreparation(guild);
}

std::vector<std::string> RaidPreparation::Lines(AdventureGuild const& guild) const
{
    std::vector<std::string> lines;
    auto itr = _preparations.find(guild.ownerAccount);
    if (itr == _preparations.end())
        return { "The guild prepares for nothing." };
    DungeonPlan const* plan = sDungeons.GetPlan(itr->second.dungeon);
    lines.push_back(Acore::StringFormat("Preparing for {} ({} run{}):", plan ? plan->name : "?", itr->second.runs, itr->second.runs == 1 ? "" : "s"));
    for (RaidNeed const& need : Needs(guild, itr->second.dungeon, itr->second.runs))
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(need.item);
        lines.push_back(Acore::StringFormat("  {}: {} of {}{}{}", proto ? proto->Name1 : "?", need.have, need.want,
            need.ordered ? Acore::StringFormat(", {} ordered", need.ordered) : std::string(), need.note.empty() ? std::string() : ", " + need.note));
    }
    return lines;
}

namespace
{
    class GuildAdventureRaidPreparationCommandScript : public CommandScript
    {
    public:
        GuildAdventureRaidPreparationCommandScript() : CommandScript("GuildAdventureRaidPreparationCommandScript") { }

        ChatCommandTable GetCommands() const override
        {
            static ChatCommandTable prepTable =
            {
                { "start", HandleStart, SEC_ADMINISTRATOR, Console::Yes },
                { "stop", HandleStop, SEC_ADMINISTRATOR, Console::Yes },
                { "show", HandleShow, SEC_GAMEMASTER, Console::Yes }
            };
            static ChatCommandTable gaTable = { { "raidprep", prepTable } };
            static ChatCommandTable commandTable = { { "ga", gaTable } };
            return commandTable;
        }

        static AdventureGuild* GuildOf(ChatHandler* handler, PlayerIdentifier const& target)
        {
            AdventureGuild* guild = IsModuleEnabled() ? sGuildAdventureMgr.FindGuildOfMember(target.GetGUID()) : nullptr;
            if (!guild)
                handler->SendErrorMessage(Acore::StringFormat("{} is neither the leader nor a bot of an adventure guild.", target.GetName()), false);
            return guild;
        }

        static bool HandleStart(ChatHandler* handler, PlayerIdentifier target, uint32 dungeon, Optional<uint32> runs)
        {
            AdventureGuild* guild = GuildOf(handler, target);
            if (!guild)
                return false;
            std::string text;
            bool const ok = sRaidPreparation.Start(*guild, dungeon, runs.value_or(1), text);
            handler->SendSysMessage(text);
            return ok;
        }

        static bool HandleStop(ChatHandler* handler, PlayerIdentifier target)
        {
            AdventureGuild* guild = GuildOf(handler, target);
            if (!guild)
                return false;
            std::string text;
            bool const ok = sRaidPreparation.Stop(*guild, text);
            handler->SendSysMessage(text);
            return ok;
        }

        static bool HandleShow(ChatHandler* handler, PlayerIdentifier target)
        {
            AdventureGuild* guild = GuildOf(handler, target);
            if (!guild)
                return false;
            for (std::string const& line : sRaidPreparation.Lines(*guild))
                handler->SendSysMessage(line);
            return true;
        }
    };
}

namespace
{
    class GuildAdventureRaidPreparationWorldScript : public WorldScript
    {
    public:
        GuildAdventureRaidPreparationWorldScript() : WorldScript("GuildAdventureRaidPreparationWorldScript", { WORLDHOOK_ON_STARTUP }) { }

        void OnStartup() override
        {
            if (IsModuleEnabled())
                sRaidPreparation.Load();
        }
    };
}

void AddGuildAdventureRaidPreparationScripts()
{
    new GuildAdventureRaidPreparationWorldScript();
    new GuildAdventureRaidPreparationCommandScript();
}
