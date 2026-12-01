/*
 * BugReportService: captures instant server-side snapshots when a player opens "Report a Bug",
 * enriches reports with BotTelemetry blackboxes, planner plans, equipment/talents/fight profiles,
 * PathProbe checks, dungeon run status, guild settings/events/storage summaries, DB incidents,
 * and sliced server logs, and writes a self-contained .zip archive asynchronously off the world thread.
 */

#ifndef MOD_GUILD_ADVENTURE_BUG_REPORT_SERVICE_H
#define MOD_GUILD_ADVENTURE_BUG_REPORT_SERVICE_H

#include "Define.h"
#include "ObjectGuid.h"
#include <atomic>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class Player;

namespace GuildAdventure
{
    struct AdventureGuild;

    struct BugClientSnapshotMeta
    {
        uint32 targetBotGuid = 0;
        std::string targetName;
        std::string targetGuidHex;
        std::string mouseoverName;
        std::string mouseoverGuidHex;
        std::string activeTab;
    };

    struct BugIncidentItem
    {
        uint64 id = 0;
        int64 createdAt = 0;
        uint32 guid = 0;
        std::string botName;
        std::string kind;
        std::string autoTag;
        std::string zoneName;
        std::string summary;
    };

    struct BugSnapshotReply
    {
        uint32 snapshotId = 0;
        int64 capturedAt = 0;
        uint32 primaryBotGuid = 0;
        std::string primaryBotName;
        std::string targetName;
        uint32 targetEntry = 0;
        uint32 targetBotGuid = 0;
        uint32 activeDungeonId = 0;
        std::string activeDungeonName;
        bool isLocalhost = false;
        std::vector<std::string> availableDays;
        std::vector<BugIncidentItem> recentIncidents;
    };

    struct BugReportSubmission
    {
        uint32 snapshotId = 0;
        std::string category;
        std::string subcategory;
        std::string timing;       // "now" or "past"
        std::string targetDay;    // "YYYY-MM-DD" when timing == "past"
        std::string timeSlot;     // "all", "morning", "afternoon", "evening", "night", or "HH:MM"
        uint64 incidentId = 0;
        uint32 botGuid = 0;
        uint32 questId = 0;
        uint32 itemEntry = 0;
        uint32 dungeonId = 0;
        std::string frequency;    // "", "once", "sometimes", "always"
        std::string tags;         // comma-separated optional tags
        std::string description;
        std::string expected;
        std::string screenshotNote;
        bool includeScreenshot = true;
        bool discardScreenshot = false;
        int64 screenshotTakenAt = 0;
        std::string clientBuild;
        std::string clientUi;
        std::string clientAddons;
        std::string clientTargetInfo;
        std::string clientLuaErrors;
        std::string clientMessages;
    };

    struct BugReportSavedResult
    {
        bool ok = false;
        std::string reportId;
        std::string fileName;
        std::string fullPath;
        uint32 sizeKb = 0;
        uint32 logLines = 0;
        bool isLocalhost = false;
        bool screenshotIncluded = false;
        bool screenshotDeleted = false;
        std::string error;
    };

    class BugReportService
    {
    public:
        static BugReportService& Instance();

        // World thread: drains completed background work and delivers callbacks.
        void Update();
        // World thread shutdown: waits cleanly for any in-flight archive threads.
        void Shutdown();

        // Resolves configured output directory for bug-report zip files.
        [[nodiscard]] static std::filesystem::path ResolveReportsDir();
        [[nodiscard]] static std::filesystem::path ResolveLogsDir();
        [[nodiscard]] static std::filesystem::path ResolveScreenshotsDir();

        // World thread: deletes a local auto-screenshot taken around `takenAtEpoch` when the player unchecked
        // "Include screenshot" and closed the dialog without submitting.
        void DiscardScreenshot(uint32 accountId, Player* player, int64 takenAtEpoch);

        // World thread: freezes an instant server snapshot and asynchronously loads available log dates + recent DB incidents.
        void CaptureSnapshot(uint32 accountId, Player* player, AdventureGuild& guild,
            BugClientSnapshotMeta const& clientMeta,
            std::function<void(BugSnapshotReply)> onReady);

        // World thread: validates cooldown, gathers any extra live context for the chosen subject, and builds the .zip
        // on a background thread. Returns false (with outError) if rejected synchronously (disabled, rate-limited, bad input).
        bool SubmitReport(uint32 accountId, Player* player, AdventureGuild& guild,
            BugReportSubmission const& sub,
            std::string& outError,
            std::function<void(BugReportSavedResult)> onSaved);

        // Synchronous helper for console/GM testing (".ga admin bugreport"): builds and saves immediately on caller thread.
        BugReportSavedResult CreateReportSync(uint32 accountId, Player* player, AdventureGuild& guild,
            BugReportSubmission const& sub);

    private:
        BugReportService() = default;

        struct FrozenSnapshot
        {
            uint32 id = 0;
            std::time_t capturedAt = 0;
            uint32 accountId = 0;
            bool isLocalhost = false;
            uint32 primaryBotGuid = 0;
            std::string primaryBotName;
            uint32 targetEntry = 0;
            uint32 targetBotGuid = 0;
            std::string targetName;
            uint32 activeDungeonId = 0;
            std::string activeDungeonName;
            std::string teleportCmd;

            // Pre-serialized JSON fragments captured on the world thread (zero live-pointer access off-thread).
            std::string environmentJson;
            std::string reporterJson;
            std::string targetEntityJson;
            std::string primaryBotJson;
            std::string groupBotsJson;
            std::string guildSummaryJson;
            std::string perfJson;
            std::string summaryBotLine;
            std::string summaryLocationLine;
            std::string summaryTargetLine;
            std::string summaryDungeonLine;
        };

        FrozenSnapshot BuildWorldSnapshot(uint32 accountId, Player* player, AdventureGuild& guild,
            BugClientSnapshotMeta const* clientMeta, uint32 overrideBotGuid) const;

        std::string BuildBotDeepJson(AdventureGuild& guild, ObjectGuid botGuid, bool includePathProbe) const;
        std::string BuildSubjectDetailsJson(AdventureGuild& guild, Player* player, BugReportSubmission const& sub) const;

        void PostToWorld(std::function<void()> fn);
        void ReapFinishedWorkers();

        std::unordered_map<uint32, FrozenSnapshot> _snapshots; // accountId -> latest frozen snapshot
        std::unordered_map<uint32, std::time_t> _lastSubmitAt; // accountId -> cooldown tracker
        uint32 _nextSnapshotId = 1;

        std::mutex _worldQueueLock;
        std::deque<std::function<void()>> _worldQueue;

        struct WorkerSlot
        {
            std::thread thread;
            std::shared_ptr<std::atomic<bool>> done;
        };
        std::vector<WorkerSlot> _workers;
    };
}

#define sBugReportService GuildAdventure::BugReportService::Instance()

#endif
