/*
 * StatWeightsService: guild-level per-spec and per-bot gear stat-weight overrides on top of
 * GA_world.ga_stat_weight (patched into mod-playerbots StatsWeightCalculator via patch 0002).
 *
 * Resolution cascade per stat (thread-safe via std::shared_mutex):
 *   1. Per-character override (ga_character_stat_weight, keyed by character_guid + tab + variant + stat)
 *   2. Guild spec override    (ga_guild_stat_weight, keyed by owner_account + class + tab + variant + phase + stat)
 *   3. Server default         (GA_world.ga_stat_weight)
 *   4. Stock mod-playerbots weight (negative anti-stat penalties preserved; unlisted positive stats zeroed)
 *
 * Writes run on the world thread, persist immediately to GA_characters, increment Version() to invalidate
 * StorageSupply / LootService caches, and trigger EquipUpgrades on affected online out-of-combat bots.
 */

#ifndef MOD_GUILD_ADVENTURE_STAT_WEIGHTS_H
#define MOD_GUILD_ADVENTURE_STAT_WEIGHTS_H

#include "Define.h"
#include "ObjectGuid.h"
#include <atomic>
#include <map>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

class Player;

namespace GuildAdventure
{
    struct StatWeightDef
    {
        uint8 statId = 0;         // StatsType from mod-playerbots StatsCollector.h
        char const* key = "";     // DB/CLI token ("SPELL_POWER", ...)
        char const* label = "";   // UI display label ("Spell Power", ...)
        char const* group = "";   // UI section ("Primary", "Offensive", "Caster & Healer", "Defensive")
        char const* help = "";    // UI tooltip
    };

    struct StatWeightRow
    {
        uint8 statId = 0;
        bool hasDefault = false;
        float defaultWeight = 0.0f;
        bool hasGuild = false;
        float guildWeight = 0.0f;
        bool hasBot = false;
        float botWeight = 0.0f;
        float effective = 0.0f;
        char const* source = "default"; // "default", "guild", "own"
    };

    struct StatWeightSummaryEntry
    {
        uint8 classId = 0;
        uint8 tab = 0;
        uint8 variant = 0;
        uint8 phase = 0;
        uint32 count = 0;
    };

    constexpr float StatWeightMin = -5.0f;
    constexpr float StatWeightMax = 20.0f;
    constexpr int32 StatWeightScale = 100;
    constexpr int32 StatWeightMinInt = -500;
    constexpr int32 StatWeightMaxInt = 2000;
    constexpr uint8 StatWeightPreraidLevel = 60;
}

class StatWeightsService
{
public:
    static StatWeightsService& Instance();

    static std::vector<GuildAdventure::StatWeightDef> const& Defs();
    static GuildAdventure::StatWeightDef const* FindDef(uint8 statId);
    static GuildAdventure::StatWeightDef const* FindDef(std::string const& key);
    static bool IsValidSpec(uint8 classId, uint8 tab, uint8 variant);
    static uint8 PhaseForLevel(uint8 level);

    // Startup (world thread): loads GA_world.ga_stat_weight + GA_characters overrides and registers patch-0002 hook.
    void Load();

    bool IsEnabled() const { return _enabled.load(std::memory_order_relaxed); }
    uint64 Version() const { return _version.load(std::memory_order_relaxed); }

    // Role mode (1 tank, 2 healer, 0 solo) — switches hybrid tank trees (Blood DK, Feral Druid) to variant 1.
    void SetRoleMode(ObjectGuid bot, uint8 role);
    uint8 GetRoleMode(ObjectGuid bot) const;
    uint8 VariantForBot(Player const* bot) const;

    // Applies resolved stat weights onto `weights` (size STATS_TYPE_MAX). Thread-safe (world and map threads).
    bool Apply(uint32 ownerAccount, ObjectGuid botGuid, uint8 classId, uint8 tab, uint8 variant, uint8 level, float* weights) const;

    // Snapshot of all 19 managed stats for UI / CLI inspection (botGuid empty = guild spec view).
    std::vector<GuildAdventure::StatWeightRow> Inspect(uint32 ownerAccount, ObjectGuid botGuid, uint8 classId, uint8 tab,
        uint8 variant, uint8 phase) const;

    // Summary of customized guild specs and bots for an owner.
    std::vector<GuildAdventure::StatWeightSummaryEntry> GuildSummary(uint32 ownerAccount) const;
    std::map<ObjectGuid, uint32> BotSummary(uint32 ownerAccount) const;

    // Writes (world thread). Persist to DB, update in-memory state, bump Version(), clear caches, refresh bots.
    void SetGuild(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase, uint8 statId, float weight);
    void ClearGuild(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase, uint8 statId);
    void ClearGuildSpec(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase);
    void ClearAllGuild(uint32 ownerAccount);

    void SetBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant, uint8 statId, float weight);
    void ClearBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant, uint8 statId);
    void ClearAllBot(uint32 ownerAccount, ObjectGuid botGuid, uint8 tab, uint8 variant);
    void ForgetBot(ObjectGuid botGuid);

    // Invalidates gear/loot caches and triggers EquipUpgrades on affected online out-of-combat bots.
    void NotifyChanged(uint32 ownerAccount, ObjectGuid botGuid = ObjectGuid::Empty);

private:
    StatWeightsService() = default;

    struct DefaultProfile
    {
        float weight[32] = {};
        bool has[32] = {};
    };

    static uint32 SpecPhaseKey(uint8 classId, uint8 tab, uint8 variant, uint8 phase);
    static uint64 GuildSpecKey(uint32 ownerAccount, uint8 classId, uint8 tab, uint8 variant, uint8 phase);
    static uint64 BotSpecKey(ObjectGuid::LowType lowGuid, uint8 tab, uint8 variant);

    mutable std::shared_mutex _lock;
    std::unordered_map<uint32, DefaultProfile> _defaults;                         // SpecPhaseKey -> world defaults
    std::unordered_map<uint64, std::map<uint8, float>> _guildOverrides;           // GuildSpecKey -> (statId -> weight)
    std::unordered_map<uint64, std::map<uint8, float>> _botOverrides;             // BotSpecKey   -> (statId -> weight)
    std::unordered_map<ObjectGuid::LowType, uint32> _botOwners;                   // lowGuid -> ownerAccount (for BotSummary)
    std::unordered_map<ObjectGuid::LowType, uint8> _roleModes;                    // lowGuid -> dungeon role (1 tank, 2 heal)

    std::atomic<bool> _enabled{ false };
    std::atomic<uint64> _version{ 1 };
};

#define sStatWeights StatWeightsService::Instance()

#endif
