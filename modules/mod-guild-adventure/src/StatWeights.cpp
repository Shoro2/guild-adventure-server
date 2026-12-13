/*
 * StatWeightsService implementation + chat commands:
 *   .ga statweights [character]
 *   .ga admin statweight <character> <stat|all> <value|default>
 *   .ga admin botstatweight <character> <stat|all> <value|default>
 *   .ga admin itemscore <character> <itemEntry>
 */

#include "StatWeights.h"
#include "AiFactory.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Protocol/GadvProtocol.h"
#include "ScriptMgr.h"
#include "StatsWeightCalculator.h"
#include "Storage/LootService.h"
#include "StringFormat.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace Acore::ChatCommands;
using namespace GuildAdventure;

namespace
{
    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    }

    std::string Upper(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        return text;
    }

    bool IsDefaultWord(std::string const& text)
    {
        std::string const word = Lower(text);
        return word == "default" || word == "reset" || word == "-";
    }

    // Hook registered with mod-playerbots StatsWeightCalculator::SetBasicWeightsHook (patch 0002).
    // Runs on both world and map threads; must stay strictly read-locked and avoid world-thread-only singletons.
    [[maybe_unused]] void FillGuildStatWeightsHook(Player* player, float* weights)
    {
        if (!player || !weights)
            return;
        uint32 const owner = sBotSettings.GetOwner(player->GetGUID());
        uint8 const tab = AiFactory::GetPlayerSpecTab(player);
        uint8 const variant = sStatWeights.VariantForBot(player);
        sStatWeights.Apply(owner, player->GetGUID(), player->getClass(), tab, variant, player->GetLevel(), weights);
    }

    // Exact 19 stats managed by ga_stat_weight & the configurable Stat Weights UI (order = UI display order).
    std::vector<StatWeightDef> BuildDefs()
    {
        return {
            { STATS_TYPE_STRENGTH,          "STRENGTH",          "Strength",           "Primary",         "Melee attack power (Warrior, Paladin, DK, Druid) and shield block value." },
            { STATS_TYPE_AGILITY,           "AGILITY",           "Agility",            "Primary",         "Melee/ranged crit, dodge, armor, and attack power for Hunters, Rogues, Druids, Enhancement Shamans." },
            { STATS_TYPE_STAMINA,           "STAMINA",           "Stamina",            "Primary",         "Maximum health (+10 HP per point)." },
            { STATS_TYPE_INTELLECT,         "INTELLECT",         "Intellect",          "Primary",         "Maximum mana (+15 mana per point) and spell critical strike chance." },
            { STATS_TYPE_SPIRIT,            "SPIRIT",            "Spirit",             "Primary",         "Health/mana regeneration and talent conversions (Priest, Druid, Mage, Warlock)." },

            { STATS_TYPE_ATTACK_POWER,      "ATTACK_POWER",      "Attack Power",       "Offensive",       "Increases melee and ranged weapon damage." },
            { STATS_TYPE_HIT,               "HIT",               "Hit Rating",         "Offensive",       "Reduces chance to miss melee, ranged, and spell attacks." },
            { STATS_TYPE_CRIT,              "CRIT",              "Critical Strike",    "Offensive",       "Increases melee, ranged, and spell critical strike chance." },
            { STATS_TYPE_HASTE,             "HASTE",             "Haste Rating",       "Offensive",       "Increases attack speed and reduces spell cast time / global cooldown." },
            { STATS_TYPE_EXPERTISE,         "EXPERTISE",         "Expertise Rating",   "Offensive",       "Reduces target dodge and parry chance on melee attacks." },
            { STATS_TYPE_ARMOR_PENETRATION, "ARMOR_PENETRATION", "Armor Penetration",  "Offensive",       "Ignores a percentage of enemy armor on physical attacks." },

            { STATS_TYPE_SPELL_POWER,       "SPELL_POWER",       "Spell Power",        "Caster & Healer", "Increases damage and healing of all spells." },
            { STATS_TYPE_HEAL_POWER,        "HEAL_POWER",        "Healing Power",      "Caster & Healer", "Spell power evaluated specifically for healing roles." },
            { STATS_TYPE_MANA_REGENERATION, "MANA_REGENERATION", "Mana per 5s (MP5)",  "Caster & Healer", "Flat mana restored every 5 seconds, including in combat." },

            { STATS_TYPE_DEFENSE,           "DEFENSE",           "Defense Rating",     "Defensive",       "Reduces chance to be critically hit and adds dodge, parry, block, and miss." },
            { STATS_TYPE_DODGE,             "DODGE",             "Dodge Rating",       "Defensive",       "Increases chance to dodge incoming melee attacks." },
            { STATS_TYPE_PARRY,             "PARRY",             "Parry Rating",       "Defensive",       "Increases chance to parry incoming melee attacks (weapon classes)." },
            { STATS_TYPE_BLOCK_RATING,      "BLOCK_RATING",      "Block Rating",       "Defensive",       "Increases chance to block incoming melee attacks with a shield." },
            { STATS_TYPE_BLOCK_VALUE,       "BLOCK_VALUE",       "Block Value",        "Defensive",       "Increases flat damage absorbed on each shield block (and Shield Slam damage)." },
        };
    }
}

StatWeightsService& StatWeightsService::Instance()
{
    static StatWeightsService instance;
    return instance;
}

std::vector<StatWeightDef> const& StatWeightsService::Defs()
{
    static std::vector<StatWeightDef> const defs = BuildDefs();
    return defs;
}

StatWeightDef const* StatWeightsService::FindDef(uint8 statId)
{
    for (StatWeightDef const& def : Defs())
        if (def.statId == statId)
            return &def;
    return nullptr;
}

StatWeightDef const* StatWeightsService::FindDef(std::string const& key)
{
    std::string const upper = Upper(key);
    for (StatWeightDef const& def : Defs())
        if (upper == def.key || Lower(def.label) == Lower(key))
            return &def;
    // Convenient short aliases for CLI users.
    if (upper == "SP" || upper == "SPELLPOWER")
        return FindDef(uint8(STATS_TYPE_SPELL_POWER));
    if (upper == "HP" || upper == "HEAL" || upper == "HEALPOWER")
        return FindDef(uint8(STATS_TYPE_HEAL_POWER));
    if (upper == "AP" || upper == "ATTACKPOWER")
        return FindDef(uint8(STATS_TYPE_ATTACK_POWER));
    if (upper == "MP5" || upper == "MANAREGEN")
        return FindDef(uint8(STATS_TYPE_MANA_REGENERATION));
    if (upper == "ARP" || upper == "ARMORPEN")
        return FindDef(uint8(STATS_TYPE_ARMOR_PENETRATION));
    if (upper == "AGI")
        return FindDef(uint8(STATS_TYPE_AGILITY));
    if (upper == "STR")
        return FindDef(uint8(STATS_TYPE_STRENGTH));
    if (upper == "INT")
        return FindDef(uint8(STATS_TYPE_INTELLECT));
    if (upper == "SPI")
        return FindDef(uint8(STATS_TYPE_SPIRIT));
    if (upper == "STA" || upper == "STAM")
        return FindDef(uint8(STATS_TYPE_STAMINA));
    if (upper == "DEF")
        return FindDef(uint8(STATS_TYPE_DEFENSE));
    if (upper == "EXP")
        return FindDef(uint8(STATS_TYPE_EXPERTISE));
    return nullptr;
}

bool StatWeightsService::IsValidSpec(uint8 classId, uint8 tab, uint8 variant)
{
    if (tab > 2)
        return false;
    switch (classId)
    {
        case CLASS_WARRIOR:
        case CLASS_PALADIN:
        case CLASS_HUNTER:
        case CLASS_ROGUE:
        case CLASS_PRIEST:
        case CLASS_SHAMAN:
        case CLASS_MAGE:
        case CLASS_WARLOCK:
            return variant == 0;
        case CLASS_DEATH_KNIGHT:
            return variant == 0 || (tab == 0 && variant == 1);
        case CLASS_DRUID:
            return variant == 0 || (tab == 1 && variant == 1);
        default:
            return false;
    }
}

uint8 StatWeightsService::PhaseForLevel(uint8 level)
{
    return level >= StatWeightPreraidLevel ? 1 : 0;
}

uint32 StatWeightsService::SpecPhaseKey(uint8 classId, uint8 tab, uint8 variant, uint8 phase)
{
    return (uint32(classId) << 24) | (uint32(tab) << 16) | (uint32(variant) << 8) | uint32(phase);
}

uint64 StatWeightsService::GuildSpecKey(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase)
{
    return (uint64(ownerAccount) << 32) | uint64(SpecPhaseKey(classId, tab, variant, phase));
}

uint64 StatWeightsService::BotSpecKey(ObjectGuid::LowType lowGuid, uint8 tab, uint8 variant)
{
    return (uint64(lowGuid) << 16) | (uint64(tab) << 8) | uint64(variant);
}

void StatWeightsService::Load()
{
    // Ensure character override tables exist even on fresh or mid-upgrade databases.
    CharacterDatabase.DirectExecute(
        "CREATE TABLE IF NOT EXISTS `ga_guild_stat_weight` ("
        "`owner_account` INT UNSIGNED NOT NULL, "
        "`class` TINYINT UNSIGNED NOT NULL, "
        "`tab` TINYINT UNSIGNED NOT NULL, "
        "`variant` TINYINT UNSIGNED NOT NULL DEFAULT 0, "
        "`phase` TINYINT UNSIGNED NOT NULL DEFAULT 0, "
        "`stat` VARCHAR(32) NOT NULL, "
        "`weight` FLOAT NOT NULL, "
        "`updated_at` INT UNSIGNED NOT NULL DEFAULT 0, "
        "PRIMARY KEY (`owner_account`, `class`, `tab`, `variant`, `phase`, `stat`)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
    CharacterDatabase.DirectExecute(
        "CREATE TABLE IF NOT EXISTS `ga_character_stat_weight` ("
        "`character_guid` INT UNSIGNED NOT NULL, "
        "`owner_account` INT UNSIGNED NOT NULL, "
        "`tab` TINYINT UNSIGNED NOT NULL DEFAULT 0, "
        "`variant` TINYINT UNSIGNED NOT NULL DEFAULT 0, "
        "`stat` VARCHAR(32) NOT NULL, "
        "`weight` FLOAT NOT NULL, "
        "`updated_at` INT UNSIGNED NOT NULL DEFAULT 0, "
        "PRIMARY KEY (`character_guid`, `tab`, `variant`, `stat`), "
        "KEY `idx_owner` (`owner_account`)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

    std::unordered_map<uint32, DefaultProfile> defaults;
    uint32 worldRows = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT class, tab, variant, phase, stat, weight FROM ga_stat_weight"))
    {
        do
        {
            Field* fields = result->Fetch();
            StatWeightDef const* def = FindDef(fields[4].Get<std::string>());
            if (!def)
            {
                LOG_ERROR("module", "mod-guild-adventure: ga_stat_weight: unknown stat {}", fields[4].Get<std::string>());
                continue;
            }
            DefaultProfile& profile = defaults[SpecPhaseKey(fields[0].Get<uint8>(), fields[1].Get<uint8>(),
                fields[2].Get<uint8>(), fields[3].Get<uint8>())];
            profile.weight[def->statId] = fields[5].Get<float>();
            profile.has[def->statId] = true;
            ++worldRows;
        } while (result->NextRow());
    }

    std::unordered_map<uint64, std::map<uint8, float>> guildOverrides;
    uint32 guildRows = 0;
    if (QueryResult result = CharacterDatabase.Query(
        "SELECT owner_account, class, tab, variant, phase, stat, weight FROM ga_guild_stat_weight"))
    {
        do
        {
            Field* fields = result->Fetch();
            StatWeightDef const* def = FindDef(fields[5].Get<std::string>());
            if (!def)
                continue;
            uint8 const cls = fields[1].Get<uint8>();
            uint8 const tab = fields[2].Get<uint8>();
            uint8 const variant = fields[3].Get<uint8>();
            uint8 const phase = fields[4].Get<uint8>();
            if (!IsValidSpec(cls, tab, variant) || phase > 2)
                continue;
            float const w = std::clamp(fields[6].Get<float>(), StatWeightMin, StatWeightMax);
            guildOverrides[GuildSpecKey(fields[0].Get<uint32>(), cls, tab, variant, phase)][def->statId] = w;
            ++guildRows;
        } while (result->NextRow());
    }

    std::unordered_map<uint64, std::map<uint8, float>> botOverrides;
    std::unordered_map<ObjectGuid::LowType, uint32> botOwners;
    uint32 botRows = 0;
    if (QueryResult result = CharacterDatabase.Query(
        "SELECT character_guid, owner_account, tab, variant, stat, weight FROM ga_character_stat_weight"))
    {
        do
        {
            Field* fields = result->Fetch();
            StatWeightDef const* def = FindDef(fields[4].Get<std::string>());
            if (!def)
                continue;
            ObjectGuid::LowType const low = fields[0].Get<uint32>();
            uint32 const owner = fields[1].Get<uint32>();
            uint8 const tab = fields[2].Get<uint8>();
            uint8 const variant = fields[3].Get<uint8>();
            if (tab > 2 || variant > 1)
                continue;
            float const w = std::clamp(fields[5].Get<float>(), StatWeightMin, StatWeightMax);
            botOverrides[BotSpecKey(low, tab, variant)][def->statId] = w;
            botOwners[low] = owner;
            ++botRows;
        } while (result->NextRow());
    }

    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _defaults = std::move(defaults);
        _guildOverrides = std::move(guildOverrides);
        _botOverrides = std::move(botOverrides);
        _botOwners = std::move(botOwners);
    }

    bool const on = GuildAdventure::GetSettings().statWeightsEnable && !_defaults.empty();
#ifdef PLAYERBOTS_STAT_WEIGHTS_HOOK
    StatsWeightCalculator::SetBasicWeightsHook(on ? &FillGuildStatWeightsHook : nullptr);
    _enabled.store(on, std::memory_order_relaxed);
    LOG_INFO("module", "mod-guild-adventure: stat weights: {} default profiles ({} weights), {} guild overrides, {} bot overrides{}",
        _defaults.size(), worldRows, guildRows, botRows, on ? "" : " (off: mod-playerbots' own weights)");
#else
    _enabled.store(false, std::memory_order_relaxed);
    LOG_WARN("module", "mod-guild-adventure: stat weights: mod-playerbots has no stat weights hook (patch 0002): "
        "its own weights stay ({} profiles loaded, not used)", _defaults.size());
#endif
    _version.fetch_add(1, std::memory_order_relaxed);
}

void StatWeightsService::SetRoleMode(ObjectGuid bot, uint8 role)
{
    std::unique_lock<std::shared_mutex> lock(_lock);
    if (role)
        _roleModes[bot.GetCounter()] = role;
    else
        _roleModes.erase(bot.GetCounter());
}

uint8 StatWeightsService::GetRoleMode(ObjectGuid bot) const
{
    std::shared_lock<std::shared_mutex> lock(_lock);
    auto itr = _roleModes.find(bot.GetCounter());
    return itr == _roleModes.end() ? 0 : itr->second;
}

uint8 StatWeightsService::VariantForBot(Player const* bot) const
{
    if (!bot)
        return 0;
    uint8 const cls = bot->getClass();
    if (cls != CLASS_DEATH_KNIGHT && cls != CLASS_DRUID)
        return 0;
    uint8 const tab = AiFactory::GetPlayerSpecTab(const_cast<Player*>(bot));
    if ((cls == CLASS_DEATH_KNIGHT && tab != 0) || (cls == CLASS_DRUID && tab != 1))
        return 0;
    return GetRoleMode(bot->GetGUID()) == 1 ? 1 : 0;
}

bool StatWeightsService::Apply(uint32 ownerAccount, ObjectGuid botGuid, uint8 classId, uint8 tab, uint8 variant, uint8 level,
    float* weights) const
{
    if (!_enabled.load(std::memory_order_relaxed) || !weights)
        return false;
    uint8 const phase = PhaseForLevel(level);
    std::shared_lock<std::shared_mutex> lock(_lock);

    auto defItr = _defaults.find(SpecPhaseKey(classId, tab, variant, phase));
    uint8 effVariant = variant;
    if (defItr == _defaults.end() && variant)
    {
        defItr = _defaults.find(SpecPhaseKey(classId, tab, 0, phase));
        effVariant = 0;
    }

    std::map<uint8, float> const* guildMap = nullptr;
    if (ownerAccount)
    {
        auto gItr = _guildOverrides.find(GuildSpecKey(ownerAccount, classId, tab, effVariant, phase));
        if (gItr != _guildOverrides.end())
            guildMap = &gItr->second;
    }

    std::map<uint8, float> const* botMap = nullptr;
    if (!botGuid.IsEmpty())
    {
        auto bItr = _botOverrides.find(BotSpecKey(botGuid.GetCounter(), tab, effVariant));
        if (bItr != _botOverrides.end())
            botMap = &bItr->second;
    }

    if (defItr == _defaults.end() && !guildMap && !botMap)
        return false;

    for (StatWeightDef const& def : Defs())
    {
        uint8 const st = def.statId;
        if (botMap)
        {
            auto it = botMap->find(st);
            if (it != botMap->end())
            {
                weights[st] = it->second;
                continue;
            }
        }
        if (guildMap)
        {
            auto it = guildMap->find(st);
            if (it != guildMap->end())
            {
                weights[st] = it->second;
                continue;
            }
        }
        if (defItr != _defaults.end())
        {
            if (defItr->second.has[st])
                weights[st] = defItr->second.weight[st];
            else if (weights[st] > 0.0f)
                weights[st] = 0.0f;
        }
    }
    return true;
}

std::vector<StatWeightRow> StatWeightsService::Inspect(uint32 ownerAccount, ObjectGuid botGuid, uint8 classId, uint8 tab,
    uint8 variant, uint8 phase) const
{
    std::vector<StatWeightRow> rows;
    rows.reserve(Defs().size());
    std::shared_lock<std::shared_mutex> lock(_lock);

    auto defItr = _defaults.find(SpecPhaseKey(classId, tab, variant, phase));
    if (defItr == _defaults.end() && variant)
        defItr = _defaults.find(SpecPhaseKey(classId, tab, 0, phase));

    std::map<uint8, float> const* guildMap = nullptr;
    if (ownerAccount)
    {
        auto gItr = _guildOverrides.find(GuildSpecKey(ownerAccount, classId, tab, variant, phase));
        if (gItr != _guildOverrides.end())
            guildMap = &gItr->second;
    }

    std::map<uint8, float> const* botMap = nullptr;
    if (!botGuid.IsEmpty())
    {
        auto bItr = _botOverrides.find(BotSpecKey(botGuid.GetCounter(), tab, variant));
        if (bItr != _botOverrides.end())
            botMap = &bItr->second;
    }

    for (StatWeightDef const& def : Defs())
    {
        uint8 const st = def.statId;
        StatWeightRow row;
        row.statId = st;
        if (defItr != _defaults.end() && defItr->second.has[st])
        {
            row.hasDefault = true;
            row.defaultWeight = defItr->second.weight[st];
        }
        if (guildMap)
        {
            auto it = guildMap->find(st);
            if (it != guildMap->end())
            {
                row.hasGuild = true;
                row.guildWeight = it->second;
            }
        }
        if (botMap)
        {
            auto it = botMap->find(st);
            if (it != botMap->end())
            {
                row.hasBot = true;
                row.botWeight = it->second;
            }
        }
        if (row.hasBot)
        {
            row.effective = row.botWeight;
            row.source = "own";
        }
        else if (row.hasGuild)
        {
            row.effective = row.guildWeight;
            row.source = "guild";
        }
        else
        {
            row.effective = row.defaultWeight;
            row.source = "default";
        }
        rows.push_back(row);
    }
    return rows;
}

std::vector<StatWeightSummaryEntry> StatWeightsService::GuildSummary(uint32 ownerAccount) const
{
    std::vector<StatWeightSummaryEntry> out;
    std::shared_lock<std::shared_mutex> lock(_lock);
    for (auto const& [key, map] : _guildOverrides)
    {
        if (uint32(key >> 32) != ownerAccount || map.empty())
            continue;
        uint32 const sp = uint32(key & 0xFFFFFFFFu);
        StatWeightSummaryEntry entry;
        entry.classId = uint8((sp >> 24) & 0xFF);
        entry.tab = uint8((sp >> 16) & 0xFF);
        entry.variant = uint8((sp >> 8) & 0xFF);
        entry.phase = uint8(sp & 0xFF);
        entry.count = uint32(map.size());
        out.push_back(entry);
    }
    return out;
}

std::map<ObjectGuid, uint32> StatWeightsService::BotSummary(uint32 ownerAccount) const
{
    std::map<ObjectGuid, uint32> out;
    std::shared_lock<std::shared_mutex> lock(_lock);
    for (auto const& [key, map] : _botOverrides)
    {
        if (map.empty())
            continue;
        ObjectGuid::LowType const low = ObjectGuid::LowType(key >> 16);
        auto oItr = _botOwners.find(low);
        if (oItr != _botOwners.end() && oItr->second == ownerAccount)
            out[ObjectGuid::Create<HighGuid::Player>(low)] += uint32(map.size());
    }
    return out;
}

void StatWeightsService::SetGuild(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase, uint8 statId,
    float weight)
{
    StatWeightDef const* def = FindDef(statId);
    if (!def || !IsValidSpec(classId, tab, variant) || phase > 2)
        return;
    weight = std::clamp(std::round(weight * 100.0f) / 100.0f, StatWeightMin, StatWeightMax);
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _guildOverrides[GuildSpecKey(ownerAccount, classId, tab, variant, phase)][statId] = weight;
    }
    uint32 const now = uint32(GameTime::GetGameTime().count());
    CharacterDatabase.Execute(
        "REPLACE INTO ga_guild_stat_weight (owner_account, class, tab, variant, phase, stat, weight, updated_at) "
        "VALUES ({}, {}, {}, {}, {}, '{}', {}, {})",
        ownerAccount, uint32(classId), uint32(tab), uint32(variant), uint32(phase), def->key, weight, now);
    NotifyChanged(ownerAccount);
}

void StatWeightsService::ClearGuild(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase, uint8 statId)
{
    StatWeightDef const* def = FindDef(statId);
    if (!def)
        return;
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        auto itr = _guildOverrides.find(GuildSpecKey(ownerAccount, classId, tab, variant, phase));
        if (itr != _guildOverrides.end())
        {
            itr->second.erase(statId);
            if (itr->second.empty())
                _guildOverrides.erase(itr);
        }
    }
    CharacterDatabase.Execute(
        "DELETE FROM ga_guild_stat_weight WHERE owner_account = {} AND class = {} AND tab = {} AND variant = {} AND phase = {} AND stat = '{}'",
        ownerAccount, uint32(classId), uint32(tab), uint32(variant), uint32(phase), def->key);
    NotifyChanged(ownerAccount);
}

void StatWeightsService::ClearGuildSpec(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase)
{
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _guildOverrides.erase(GuildSpecKey(ownerAccount, classId, tab, variant, phase));
    }
    CharacterDatabase.Execute(
        "DELETE FROM ga_guild_stat_weight WHERE owner_account = {} AND class = {} AND tab = {} AND variant = {} AND phase = {}",
        ownerAccount, uint32(classId), uint32(tab), uint32(variant), uint32(phase));
    NotifyChanged(ownerAccount);
}

void StatWeightsService::ClearAllGuild(uint32 ownerAccount)
{
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        std::erase_if(_guildOverrides, [ownerAccount](auto const& item) { return uint32(item.first >> 32) == ownerAccount; });
    }
    CharacterDatabase.Execute("DELETE FROM ga_guild_stat_weight WHERE owner_account = {}", ownerAccount);
    NotifyChanged(ownerAccount);
}

void StatWeightsService::SetBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant, uint8 statId, float weight)
{
    StatWeightDef const* def = FindDef(statId);
    if (!def || botGuid.IsEmpty() || tab > 2 || variant > 1)
        return;
    weight = std::clamp(std::round(weight * 100.0f) / 100.0f, StatWeightMin, StatWeightMax);
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _botOverrides[BotSpecKey(botGuid.GetCounter(), tab, variant)][statId] = weight;
        _botOwners[botGuid.GetCounter()] = ownerAccount;
    }
    uint32 const now = uint32(GameTime::GetGameTime().count());
    CharacterDatabase.Execute(
        "REPLACE INTO ga_character_stat_weight (character_guid, owner_account, tab, variant, stat, weight, updated_at) "
        "VALUES ({}, {}, {}, {}, '{}', {}, {})",
        botGuid.GetCounter(), ownerAccount, uint32(tab), uint32(variant), def->key, weight, now);
    NotifyChanged(ownerAccount, botGuid);
}

void StatWeightsService::ClearBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant, uint8 statId)
{
    StatWeightDef const* def = FindDef(statId);
    if (!def || botGuid.IsEmpty())
        return;
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        auto itr = _botOverrides.find(BotSpecKey(botGuid.GetCounter(), tab, variant));
        if (itr != _botOverrides.end())
        {
            itr->second.erase(statId);
            if (itr->second.empty())
                _botOverrides.erase(itr);
        }
    }
    CharacterDatabase.Execute(
        "DELETE FROM ga_character_stat_weight WHERE character_guid = {} AND tab = {} AND variant = {} AND stat = '{}'",
        botGuid.GetCounter(), uint32(tab), uint32(variant), def->key);
    NotifyChanged(ownerAccount, botGuid);
}

void StatWeightsService::ClearAllBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant)
{
    if (botGuid.IsEmpty())
        return;
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _botOverrides.erase(BotSpecKey(botGuid.GetCounter(), tab, variant));
    }
    CharacterDatabase.Execute(
        "DELETE FROM ga_character_stat_weight WHERE character_guid = {} AND tab = {} AND variant = {}",
        botGuid.GetCounter(), uint32(tab), uint32(variant));
    NotifyChanged(ownerAccount, botGuid);
}

void StatWeightsService::ForgetBot(ObjectGuid botGuid)
{
    if (botGuid.IsEmpty())
        return;
    ObjectGuid::LowType const low = botGuid.GetCounter();
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        std::erase_if(_botOverrides, [low](auto const& item) { return ObjectGuid::LowType(item.first >> 16) == low; });
        _botOwners.erase(low);
        _roleModes.erase(low);
    }
    CharacterDatabase.Execute("DELETE FROM ga_character_stat_weight WHERE character_guid = {}", low);
}

void StatWeightsService::NotifyChanged(uint32 ownerAccount, ObjectGuid botGuid)
{
    _version.fetch_add(1, std::memory_order_relaxed);
    sLootService.ClearWornCache();

    // Prompt affected online out-of-combat AI bots to re-evaluate bag upgrades immediately.
    auto refreshBot = [](ObjectGuid guid)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat())
            return;
        if (!sGuildBotHolder.IsAIPlayed(guid))
            return;
        BotDriver::EquipUpgrades(bot);
    };

    if (!botGuid.IsEmpty())
    {
        refreshBot(botGuid);
        return;
    }
    if (AdventureGuild* guild = sGuildAdventureMgr.FindGuild(ownerAccount))
    {
        refreshBot(guild->leader);
        for (auto const& [guid, bot] : guild->bots)
            refreshBot(guid);
    }
}

namespace
{
    bool SwEnabled(ChatHandler* handler)
    {
        if (IsModuleEnabled())
            return true;
        handler->SendErrorMessage("Guild Adventure is disabled (GuildAdventure.Enable = 0).", false);
        return false;
    }

    AdventureGuild* SwGuildOf(ChatHandler* handler, PlayerIdentifier const& target)
    {
        AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(target.GetGUID());
        if (!guild)
            handler->SendErrorMessage(Acore::StringFormat("{} is neither a guild leader nor a guild bot.", target.GetName()), false);
        return guild;
    }

    bool ResolveCharSpec(AdventureGuild const& guild, ObjectGuid guid, uint8& cls, uint8& tab, uint8& variant, uint8& phase)
    {
        if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
        {
            if (player->IsInWorld())
            {
                cls = player->getClass();
                tab = BotDriver::SpecTab(player);
                variant = sStatWeights.VariantForBot(player);
                phase = StatWeightsService::PhaseForLevel(player->GetLevel());
                return true;
            }
        }
        GuildBot const* member = guild.FindMember(guid);
        if (!member)
            return false;
        cls = member->classId;
        tab = 0;
        variant = 0;
        phase = StatWeightsService::PhaseForLevel(member->snapshot.level);
        return true;
    }

    bool ParseWeight(std::string const& text, float& out)
    {
        char* stop = nullptr;
        double const v = std::strtod(text.c_str(), &stop);
        if (stop == text.c_str() || *stop != '\0' || !std::isfinite(v))
            return false;
        if (v < StatWeightMin || v > StatWeightMax)
            return false;
        out = float(std::round(v * 100.0) / 100.0);
        return true;
    }
}

class GuildAdventureStatWeightsCommandScript : public CommandScript
{
public:
    GuildAdventureStatWeightsCommandScript() : CommandScript("GuildAdventureStatWeightsCommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable adminTable =
        {
            { "statweight",    HandleAdminGuildWeight, SEC_ADMINISTRATOR, Console::Yes },
            { "botstatweight", HandleAdminBotWeight,   SEC_ADMINISTRATOR, Console::Yes },
            { "itemscore",     HandleAdminItemScore,   SEC_ADMINISTRATOR, Console::Yes },
        };
        static ChatCommandTable gaTable =
        {
            { "statweights", HandleShow, SEC_GAMEMASTER, Console::Yes },
            { "admin",       adminTable },
        };
        static ChatCommandTable commandTable =
        {
            { "ga", gaTable }
        };
        return commandTable;
    }

    static bool HandleShow(ChatHandler* handler, Optional<PlayerIdentifier> target)
    {
        if (!SwEnabled(handler))
            return false;
        if (!target)
            target = PlayerIdentifier::FromTargetOrSelf(handler);
        if (!target)
        {
            handler->SendErrorMessage("Usage: .ga statweights <character>", false);
            return false;
        }
        AdventureGuild* guild = SwGuildOf(handler, *target);
        if (!guild)
            return false;
        uint8 cls = 0, tab = 0, variant = 0, phase = 0;
        if (!ResolveCharSpec(*guild, target->GetGUID(), cls, tab, variant, phase))
            return false;
        handler->PSendSysMessage("Stat weights for {} (class {}, tab {}, variant {}, phase {}, hook {}):",
            target->GetName(), uint32(cls), uint32(tab), uint32(variant),
            phase ? "Level 60+" : "Leveling (<60)", sStatWeights.IsEnabled() ? "on" : "off");
        for (StatWeightRow const& row : sStatWeights.Inspect(guild->ownerAccount, target->GetGUID(), cls, tab, variant, phase))
        {
            if (!row.hasDefault && !row.hasGuild && !row.hasBot && row.effective == 0.0f)
                continue;
            StatWeightDef const* def = StatWeightsService::FindDef(row.statId);
            handler->PSendSysMessage("  {:20s} = {:6.2f} [{}] (default {:.2f})",
                def ? def->key : "?", row.effective, row.source, row.defaultWeight);
        }
        return true;
    }

    static bool HandleAdminWeight(ChatHandler* handler, PlayerIdentifier target, std::string statKey, std::string valueText,
        bool perBot)
    {
        if (!SwEnabled(handler))
            return false;
        AdventureGuild* guild = SwGuildOf(handler, target);
        if (!guild)
            return false;
        uint8 cls = 0, tab = 0, variant = 0, phase = 0;
        if (!ResolveCharSpec(*guild, target.GetGUID(), cls, tab, variant, phase))
            return false;

        if (Lower(statKey) == "all")
        {
            if (!IsDefaultWord(valueText))
            {
                handler->SendErrorMessage("\"all\" only accepts \"default\".", false);
                return false;
            }
            if (perBot)
                sStatWeights.ClearAllBot(guild->ownerAccount, target.GetGUID(), tab, variant);
            else
                sStatWeights.ClearGuildSpec(guild->ownerAccount, cls, tab, variant, phase);
            sGadvProtocol.PushStatWeights(guild->ownerAccount, perBot ? target.GetGUID() : ObjectGuid::Empty, cls, tab, variant, phase);
            handler->PSendSysMessage("Reset all {} stat weights for {} (class {}, tab {}, variant {}, phase {}).",
                perBot ? "bot" : "guild spec", target.GetName(), uint32(cls), uint32(tab), uint32(variant), uint32(phase));
            return true;
        }

        StatWeightDef const* def = StatWeightsService::FindDef(statKey);
        if (!def)
        {
            handler->SendErrorMessage(Acore::StringFormat("Unknown stat \"{}\".", statKey), false);
            return false;
        }
        if (IsDefaultWord(valueText))
        {
            if (perBot)
                sStatWeights.ClearBot(guild->ownerAccount, target.GetGUID(), tab, variant, def->statId);
            else
                sStatWeights.ClearGuild(guild->ownerAccount, cls, tab, variant, phase, def->statId);
            sGadvProtocol.PushStatWeights(guild->ownerAccount, perBot ? target.GetGUID() : ObjectGuid::Empty, cls, tab, variant, phase);
            handler->PSendSysMessage("{} ({}) reset to default.", def->key, perBot ? target.GetName() : "guild spec");
            return true;
        }

        float weight = 0.0f;
        if (!ParseWeight(valueText, weight))
        {
            handler->SendErrorMessage(Acore::StringFormat("Weight must be a number between {:.2f} and {:.2f}.",
                StatWeightMin, StatWeightMax), false);
            return false;
        }
        if (perBot)
            sStatWeights.SetBot(guild->ownerAccount, target.GetGUID(), tab, variant, def->statId, weight);
        else
            sStatWeights.SetGuild(guild->ownerAccount, cls, tab, variant, phase, def->statId, weight);
        sGadvProtocol.PushStatWeights(guild->ownerAccount, perBot ? target.GetGUID() : ObjectGuid::Empty, cls, tab, variant, phase);
        handler->PSendSysMessage("{} ({}, class {} tab {} var {} phase {}): {:.2f}",
            def->key, perBot ? target.GetName() : "guild spec", uint32(cls), uint32(tab), uint32(variant), uint32(phase), weight);
        return true;
    }

    static bool HandleAdminGuildWeight(ChatHandler* handler, PlayerIdentifier target, std::string statKey, std::string valueText)
    {
        return HandleAdminWeight(handler, target, std::move(statKey), std::move(valueText), false);
    }

    static bool HandleAdminBotWeight(ChatHandler* handler, PlayerIdentifier target, std::string statKey, std::string valueText)
    {
        return HandleAdminWeight(handler, target, std::move(statKey), std::move(valueText), true);
    }

    static bool HandleAdminItemScore(ChatHandler* handler, PlayerIdentifier target, uint32 itemEntry)
    {
        if (!SwEnabled(handler))
            return false;
        Player* bot = ObjectAccessor::FindConnectedPlayer(target.GetGUID());
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage(Acore::StringFormat("{} is not in the world.", target.GetName()), false);
            return false;
        }
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
        if (!proto)
        {
            handler->SendErrorMessage(Acore::StringFormat("Unknown item {}.", itemEntry), false);
            return false;
        }
        float const score = BotDriver::ItemScore(bot, itemEntry, 0);
        handler->PSendSysMessage("ItemScore({}) for {} [{}]: {:.2f}",
            itemEntry, bot->GetName(), proto->Name1, score);
        return true;
    }
};

void AddGuildAdventureStatWeightsScripts()
{
    new GuildAdventureStatWeightsCommandScript();
}
