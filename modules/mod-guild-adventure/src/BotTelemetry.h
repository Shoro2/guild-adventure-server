/*
 * BotTelemetry: per-bot Black Box flight recorder, automatic death triage, DB incident &
 * level-milestone persistence (ga_bot_incident / ga_bot_level_milestone), and JSON snapshot builder.
 *
 * World thread only (OrderService::UpdateBot, StartTask, ClearTask, OnDied, UpdateStuck, OnLevelUp,
 * ".ga admin blackbox", and DebugHttpServer marshaled callbacks).
 */

#ifndef MOD_GUILD_ADVENTURE_BOT_TELEMETRY_H
#define MOD_GUILD_ADVENTURE_BOT_TELEMETRY_H

#include "Define.h"
#include "ObjectGuid.h"
#include "OrderService.h"
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Creature;
class Player;

namespace GuildAdventure
{
    struct GuildBot;

    class BotTelemetry
    {
    public:
        static BotTelemetry& Instance();

        // Called once per OrderService::UpdateBot tick (about 1 Hz): records task/why transitions,
        // CC/impairment changes, newly aggroed attackers, and 1-second position + move-writer breadcrumbs.
        void SampleTick(Player* player, BotRuntime const& rt, uint32 nowMs);

        // Appends a decision/planner transition event to the bot's ring buffer.
        void RecordEvent(ObjectGuid guid, uint32 nowMs, std::string const& kind, std::string const& detail);

        // Appends a combat event (aggro, cc, escape, potion, etc.) to the bot's ring buffer.
        void RecordCombat(ObjectGuid guid, uint32 nowMs, std::string const& kind, uint32 spellOrEntry,
            std::string const& actor, int32 amount, uint8 hpPct, std::string const& note = "");

        // Classifies a death into a triage tag (e.g. fair_1v1, overpulled_pack_3plus, died_with_potion_ready,
        // died_while_resting, died_while_retreating_adds, died_to_red_mob_travelling, died_environmental).
        [[nodiscard]] std::string ClassifyDeathAutoTag(Player* player, BotRuntime const& rt, Creature* killer) const;

        // Builds the complete JSON black-box dump (meta, killer, decision, survival, professions, 60-yd radar,
        // risk state, and 90-second flight recorder).
        [[nodiscard]] std::string BuildBlackboxJson(Player* player, BotRuntime const* rt,
            char const* triggerKind = "manual", char const* autoTag = "", Creature* killer = nullptr) const;

        // Persists an incident row + blackbox JSON into ga_bot_incident (async execute) and appends a summary
        // to the in-memory recent incident ring. Always records every death; rate-limits other kinds per cooldownMs.
        void RecordIncident(Player* player, BotRuntime const& rt, std::string const& kind,
            std::string const& autoTag, std::string const& summary, Creature* killer = nullptr,
            uint32 cooldownMs = 60000);

        // Persists a level-up progression scorecard row into ga_bot_level_milestone.
        void RecordLevelMilestone(Player* player, GuildBot const& bot, BotRuntime const& rt, uint8 oldLevel);

        // Compact human-readable summary lines for ".ga admin blackbox <bot>".
        [[nodiscard]] std::vector<std::string> DescribeSummary(Player* player, BotRuntime const* rt) const;

        // Recent in-memory incidents as JSON (for local DebugHttpServer /debug/incidents).
        [[nodiscard]] std::string BuildRecentIncidentsJson(std::size_t limit = 20) const;

        // Deletes ga_bot_incident rows older than keepDays (0 = keep all).
        void PruneOldIncidents(uint32 keepDays);

        // Releases per-bot ring buffer when a bot logs out.
        void Forget(ObjectGuid guid);

    private:
        BotTelemetry() = default;

        struct PosSample
        {
            uint32 ms = 0;
            uint32 map = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f;
            uint8 hpPct = 0;
            uint8 powerPct = 0;
            uint8 flags = 0; // bit 0 combat, bit 1 moving, bit 2 resting, bit 3 cc, bit 4 water
            std::string writer;
        };

        struct DecisionEvent
        {
            uint32 ms = 0;
            std::string kind;
            std::string detail;
        };

        struct CombatEvent
        {
            uint32 ms = 0;
            std::string kind;
            uint32 spellOrEntry = 0;
            std::string actor;
            int32 amount = 0;
            uint8 hpPct = 0;
            std::string note;
        };

        struct Buffer
        {
            std::deque<PosSample> positions;
            std::deque<DecisionEvent> events;
            std::deque<CombatEvent> combat;
            std::unordered_set<uint64> seenAttackers;
            uint32 lastSampleMs = 0;
            uint32 lastImpairedMask = 0;
            TaskKind lastTaskKind = TaskKind::None;
            uint32 lastTaskQuest = 0;
            std::string lastTaskTarget;
            std::string lastWhy;
            int64 levelEnteredEpoch = 0;
            uint32 deathsAtLastLevel = 0;
            std::unordered_map<std::string, uint32> lastIncidentMsByKind;
        };

        struct IncidentSummary
        {
            uint64 seq = 0;
            int64 createdAt = 0;
            uint32 guid = 0;
            uint32 guildOwner = 0;
            std::string botName;
            uint8 level = 0;
            std::string kind;
            std::string autoTag;
            uint32 mapId = 0;
            uint32 zoneId = 0;
            std::string zoneName;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            std::string summary;
        };

        Buffer& Touch(ObjectGuid guid);

        std::unordered_map<ObjectGuid, Buffer> _buffers;
        std::deque<IncidentSummary> _recentIncidents;
        uint64 _nextSeq = 1;
    };
}

#define sBotTelemetry GuildAdventure::BotTelemetry::Instance()

#endif
