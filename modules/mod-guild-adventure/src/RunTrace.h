/*
 * RunTrace: opt-in bt-trace v1 JSONL recorder and per-run summary writer (Paket D).
 *
 * Inspired by TortoiseBots' run-trace design:
 *   - Off until an administrator starts a run via ".ga admin trace start <run_id> ...".
 *   - Zero cost when idle: a single atomic<bool> load per world tick and per bot action.
 *   - Samples scoped bots and their tracked hostiles every RunTrace.IntervalMs (default 500 ms)
 *     on the world thread; disk writes run asynchronously on a dedicated writer thread through
 *     a bounded queue (8192 lines / 4 MiB) so disk I/O never stalls the world tick.
 *   - Writes <LogsDir>/<RunTrace.Dir>/<run_id>.jsonl and <run_id>.summary.json; offline scoring
 *     is performed by tools/trace_score.py (10 oracles).
 */

#ifndef MOD_GUILD_ADVENTURE_RUN_TRACE_H
#define MOD_GUILD_ADVENTURE_RUN_TRACE_H

#include "ObjectGuid.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Player;
class Unit;

namespace GuildAdventure
{
    enum class TraceScopeKind : uint8
    {
        Bot = 0,   // anchor bot + its active party/raid group (if any)
        Guild = 1, // all online bots of the guild owned by anchorOwnerAccount
        Party = 2  // all online bots in anchorGuid's current party/raid group
    };

    char const* ToString(TraceScopeKind kind);

    class RunTrace
    {
    public:
        static RunTrace& Instance();

        // Single atomic check usable from both the world thread and map threads.
        // Opt-in raid extension. Notifications are synchronous and never retain Unit pointers.
        [[nodiscard]] bool RaidEnabled() const noexcept { return _raid.load(std::memory_order_acquire); }
        void RaidEvent(char const* kind, Unit* actor, Unit* target, uint32 spell = 0, uint32 value = 0,
            uint32 extra = 0, uint32 flags = 0, uint32 detail = 0, ObjectGuid actorGuid = {}, ObjectGuid targetGuid = {});
        void RaidNote(ObjectGuid guid, char const* kind, char const* reason, uint32 priority = 0,
            float x = 0, float y = 0, float z = 0, ObjectGuid entryLeader = {});

        [[nodiscard]] bool IsActive() const noexcept
        {
            return _active.load(std::memory_order_acquire);
        }

        // World thread: marks any leftover "running" summaries from a prior crash/shutdown as "incomplete".
        void OnStartup();
        // World thread: samples scoped bots/hostiles at RunTrace.IntervalMs and monitors auto-stop conditions.
        void Update(uint32 diff);
        // World thread: cleanly finishes any active trace before server exit.
        void OnShutdown();

        // Starts a new trace run (world thread). Returns false with a human-readable error message on refusal.
        bool Start(std::string const& runId, TraceScopeKind scopeKind, ObjectGuid anchorGuid,
            uint32 anchorOwnerAccount, std::string const& scopeName, std::string const& requester,
            std::string const& driver, std::string& outError);

        // Stops the active trace (world thread). If expectedRunId is non-empty and differs from the active run,
        // returns false with "other-run" and leaves the trace running.
        bool Stop(std::string const& expectedRunId, char const* reason, std::string& outMessage);

        // Thread-safe action hook invoked from BotDriver (map threads or world thread).
        // outcome: "OK", "FAILED", "VETOED", "BACKOFF".
        void RecordAction(ObjectGuid botGuid, std::string_view actionName, char const* outcome,
            float relevance, std::string_view srcTrigger = {});

        // Human-readable lines for ".ga admin trace status".
        [[nodiscard]] std::vector<std::string> DescribeStatus() const;
        // JSON payload for local debug HTTP endpoint GET /debug/trace.
        [[nodiscard]] std::string BuildStatusJson() const;

        [[nodiscard]] static std::filesystem::path ResolveTraceDir();

    private:
        RunTrace() = default;
        ~RunTrace();
        RunTrace(RunTrace const&) = delete;
        RunTrace& operator=(RunTrace const&) = delete;

        struct BotSeenState
        {
            bool alive = true;
            bool inCombat = false;
            uint32 castSpellId = 0;
            uint64 castRemainEndMs = 0;
            std::string lastStrategies;
            std::string name;
            std::string role;
            std::string className;
            uint8 level = 0;
        };

        struct MobSeenState
        {
            uint32 entry = 0;
            std::string name;
            bool isBoss = false;
            bool seenAlive = false;
            bool killed = false;
            double killedAtSec = -1.0;
        };

        struct PendingAction
        {
            std::string name;
            std::string outcome;
            std::string srcTrigger;
            float rel = 0.0f;
            uint64 firstT = 0;
            uint64 lastT = 0;
            uint32 count = 0;
        };

        struct DeathRecord
        {
            double atSec = 0.0;
            std::string bot;
            std::string role;
            std::string killer;
            float x = 0.0f, y = 0.0f, z = 0.0f;
        };

        struct WipeRecord
        {
            double atSec = 0.0;
            std::string firstRole;
            float x = 0.0f, y = 0.0f, z = 0.0f;
        };

        struct PartyMemberSummary
        {
            std::string guid;
            std::string name;
            std::string className;
            std::string role;
            uint8 level = 0;
        };

        struct BossSummary
        {
            uint32 entry = 0;
            std::string name;
            bool killed = false;
            double killedAtSec = -1.0;
        };

        struct LastRunSnapshot
        {
            bool has = false;
            std::string runId;
            std::string status;
            std::string endReason;
            std::string tracePath;
            std::string summaryPath;
            uint64 durationMs = 0;
            uint64 frames = 0;
            uint64 actions = 0;
            uint64 events = 0;
            uint64 deaths = 0;
            uint64 loops = 0;
            uint64 bytes = 0;
            uint64 dropped = 0;
            std::string summaryError;
        };

        static constexpr std::size_t MaxQueueLines = 8192;
        static constexpr std::size_t MaxQueueBytes = 4 * 1024 * 1024;
        static constexpr std::size_t MaxMobsRegistry = 1024;
        static constexpr std::size_t MaxMobsPerFrame = 24;
        static constexpr std::size_t MaxSummaryEvents = 200;
        static constexpr uint64 ScopeLostTimeoutMs = 10000;

        [[nodiscard]] uint64 ElapsedMs() const;
        void EnqueueLine(std::string line);
        void FlushPendingActionsLocked(uint64 nowT, bool forceAll);
        void FlushPendingActionEntry(ObjectGuid guid, PendingAction const& entry);
        void WriterLoop();
        void DrainWriter();
        void ResolveScopedBots(std::vector<Player*>& outBots) const;
        void UpdateDungeonPlan(uint32 mapId, std::vector<Player*> const& bots);
        bool IsBossEntry(uint32 entry) const;
        bool WriteSummaryFile(char const* status, char const* endReason, bool finalSummary, std::string& outError) const;
        void EmitEvent(uint64 t, char const* ev, std::string_view a, std::string_view b,
            int64 v, bool hasV, std::string_view s, std::string_view s2);

        std::atomic<bool> _active{ false };
        std::atomic<bool> _raid{ false };
        std::unordered_set<uint32> _raidInstances; // protected by _actionMutex
        uint64 _raidEvents = 0;
        uint64 _maxSampleUs = 0;
        uint64 _totalSampleUs = 0;
        uint64 _overTwoMs = 0;
        std::atomic<bool> _writerSizeCapHit{ false };
        std::atomic<bool> _writerIoFailed{ false };

        // Run configuration (immutable while active; written on world thread before _active = true).
        std::string _runId;
        TraceScopeKind _scopeKind = TraceScopeKind::Bot;
        ObjectGuid _anchorGuid;
        uint32 _anchorOwnerAccount = 0;
        std::string _scopeName;
        std::string _requester;
        std::string _driver;
        std::filesystem::path _tracePath;
        std::filesystem::path _summaryPath;
        uint64 _startMs = 0;
        int64 _startUnix = 0;
        int64 _endUnix = 0;
        uint32 _intervalMs = 500;
        uint64 _maxBytes = 64ull * 1024ull * 1024ull;
        uint32 _initialMap = 0;
        uint32 _initialInstance = 0;
        uint32 _dungeonMap = 0;
        uint32 _dungeonInstance = 0;
        uint32 _planId = 0;
        std::string _planName;
        std::string _mode = "observe";
        bool _hasPlanBossList = false;
        std::vector<BossSummary> _planBosses;
        std::unordered_set<uint32> _watchedBossEntries;

        // Sampling state (world thread only).
        uint32 _sampleAccumMs = 0;
        uint64 _scopeEmptySinceMs = 0;
        bool _inWipe = false;
        std::string _firstDeathRoleInWipe;
        std::unordered_map<ObjectGuid, BotSeenState> _botsSeen;
        std::unordered_map<ObjectGuid, MobSeenState> _mobsSeen;
        std::vector<PartyMemberSummary> _partySummary;
        std::vector<DeathRecord> _deathsSummary;
        std::vector<WipeRecord> _wipesSummary;

        // Counters (updated on world thread / writer thread).
        std::atomic<uint64> _frames{ 0 };
        std::atomic<uint64> _events{ 0 };
        std::atomic<uint64> _actions{ 0 };
        std::atomic<uint64> _partyCount{ 0 };
        std::atomic<uint64> _mobCount{ 0 };
        std::atomic<uint64> _deaths{ 0 };
        std::atomic<uint64> _loops{ 0 };
        std::atomic<uint64> _recordsWritten{ 0 };
        std::atomic<uint64> _bytesWritten{ 0 };
        std::atomic<uint64> _dropped{ 0 };
        std::atomic<bool> _truncated{ false };

        // Action coalescing + live action_loop detector (guarded by _actionMutex; accessed from map & world threads).
        mutable std::mutex _actionMutex;
        std::unordered_set<ObjectGuid> _scopedGuids;
        std::unordered_map<ObjectGuid, PendingAction> _pendingActions;
        struct LoopWindow
        {
            std::deque<uint64> failTimes;
            uint64 lastFlaggedT = 0;
            bool flaggedOnce = false;
        };
        std::unordered_map<std::string, LoopWindow> _failWindows;

        // Async disk writer thread.
        mutable std::mutex _queueMutex;
        std::condition_variable _queueCv;
        std::condition_variable _drainCv;
        std::deque<std::string> _queue;
        std::size_t _queuedBytes = 0;
        bool _stopWriter = false;
        bool _writing = false;
        std::ofstream _file;
        std::thread _writer;

        // Last completed run metadata (world thread).
        LastRunSnapshot _lastRun;
    };
}

#define sRunTrace GuildAdventure::RunTrace::Instance()

#endif
