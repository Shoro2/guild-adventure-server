/*
 * RunTrace implementation. See RunTrace.h.
 */

#include "RunTrace.h"
#include "GameObject.h"
#include "InstanceScript.h"
#include "RazorgoreGate.h"
#include "FightProfiles.h"
#include "GitRevision.h"
#include "Config.h"
#include "Item.h"
#include "Pet.h"
#include "ScriptMgr.h"
#include "SpellAuras.h"
#if __has_include("GuildAdventureCombatLog.h")
#include "GuildAdventureCombatLog.h"
#endif
#include "BotDriver.h"
#include "BugReportService.h"
#include "Creature.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildBotHolder.h"
#include "JsonUtil.h"
#include "Log.h"
#include "Map.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "OrderService.h"
#include "Perf.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "ThreatManager.h"
#include "Unit.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace fs = std::filesystem;
using namespace GuildAdventure;

namespace
{
    constexpr double Pi = 3.14159265358979323846;

    std::string FormatGuidHex(ObjectGuid guid)
    {
        return Acore::StringFormat("0x{:x}", guid.GetRawValue());
    }

    int64 CurrentUnixSeconds()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::string FormatIsoUtc(int64 unixSec)
    {
        std::time_t const tt = static_cast<std::time_t>(unixSec);
        std::tm tmUtc{};
#ifdef _WIN32
        gmtime_s(&tmUtc, &tt);
#else
        gmtime_r(&tt, &tmUtc);
#endif
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
            tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
            tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
        return std::string(buf);
    }

    bool IsValidRunId(std::string_view id)
    {
        if (id.empty() || id.size() > 64 || id.front() == '.')
            return false;
        for (unsigned char c : id)
        {
            bool const ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok)
                return false;
        }
        return true;
    }

    bool IsValidDriverTag(std::string_view tag)
    {
        if (tag.empty() || tag.size() > 96)
            return false;
        for (unsigned char c : tag)
        {
            bool const ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ':' || c == '+';
            if (!ok)
                return false;
        }
        return true;
    }

    char const* ClassNameOf(uint8 classId)
    {
        switch (classId)
        {
            case CLASS_WARRIOR:      return "warrior";
            case CLASS_PALADIN:      return "paladin";
            case CLASS_HUNTER:       return "hunter";
            case CLASS_ROGUE:        return "rogue";
            case CLASS_PRIEST:       return "priest";
            case CLASS_DEATH_KNIGHT: return "deathknight";
            case CLASS_SHAMAN:       return "shaman";
            case CLASS_MAGE:         return "mage";
            case CLASS_WARLOCK:      return "warlock";
            case CLASS_DRUID:        return "druid";
            default:                 return "unknown";
        }
    }

    char const* RoleNameOf(Player* bot)
    {
        if (!bot)
            return "dps";
        switch (sRoleService.GetRole(bot->GetGUID()))
        {
            case DungeonRole::Tank:   return "tank";
            case DungeonRole::Healer: return "heal";
            default: break;
        }
        switch (BotDriver::SoloRole(bot))
        {
            case 1:  return "tank";
            case 2:  return "heal";
            default: return "dps";
        }
    }

    double FacingDegrees(Unit const* from, Unit const* to)
    {
        double const dx = double(to->GetPositionX()) - double(from->GetPositionX());
        double const dy = double(to->GetPositionY()) - double(from->GetPositionY());
        if (dx * dx + dy * dy < 1e-6)
            return 0.0;
        double diff = std::atan2(dy, dx) - double(from->GetOrientation());
        while (diff > Pi)
            diff -= 2.0 * Pi;
        while (diff < -Pi)
            diff += 2.0 * Pi;
        return std::clamp(std::fabs(diff) * (180.0 / Pi), 0.0, 180.0);
    }

    uint32 CurrentCastSpell(Unit const* unit, uint32* outRemainMs = nullptr)
    {
        if (outRemainMs)
            *outRemainMs = 0;
        if (!unit)
            return 0;
        Spell* spell = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell)
            spell = unit->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!spell || !spell->GetSpellInfo())
            return 0;
        if (outRemainMs)
            *outRemainMs = uint32(std::max<int32>(0, spell->GetCastTimeRemaining()));
        return spell->GetSpellInfo()->Id;
    }

    double Round1(double v)
    {
        return std::round(v * 10.0) / 10.0;
    }

    double Round2(double v)
    {
        return std::round(v * 100.0) / 100.0;
    }

    void WriteCastDetails(JsonWriter& w, Unit const* u)
    {
        Spell* spell = u->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell)
            spell = u->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!spell)
            return;
        w.FieldUInt("left_ms", uint32(std::max<int32>(0, spell->GetCastTimeRemaining())));
        if (ObjectGuid guid = spell->m_targets.GetUnitTargetGUID())
            w.FieldString("cast_target", FormatGuidHex(guid));
    }

    void WriteCommonHeader(JsonWriter& w, char const* kind, std::string_view runId, uint64 tMs)
    {
        w.BeginObject();
        w.FieldUInt("v", 1);
        w.FieldString("k", kind);
        w.FieldString("run", runId);
        w.FieldString("src", "server");
        w.FieldUInt("t", tMs);
    }

    bool RewriteRunningSummaryIncomplete(fs::path const& path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        static constexpr std::string_view Needle = "\"status\":\"running\"";
        std::size_t const pos = content.find(Needle);
        if (pos == std::string::npos)
            return false;
        content.replace(pos, Needle.size(), "\"status\":\"incomplete\"");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(content.data(), std::streamsize(content.size()));
        out.flush();
        return out.good();
    }
}

char const* GuildAdventure::ToString(TraceScopeKind kind)
{
    switch (kind)
    {
        case TraceScopeKind::Bot:   return "bot";
        case TraceScopeKind::Guild: return "guild";
        case TraceScopeKind::Party: return "party";
    }
    return "bot";
}

RunTrace& RunTrace::Instance()
{
    static RunTrace instance;
    return instance;
}

RunTrace::~RunTrace()
{
    if (_active.load(std::memory_order_acquire) || _writer.joinable())
    {
        std::string ignored;
        Stop("", "shutdown", ignored);
    }
}

fs::path RunTrace::ResolveTraceDir()
{
    std::string const& cfg = GetSettings().runTraceDir;
    fs::path p(cfg.empty() ? std::string("traces") : cfg);
    if (p.is_absolute())
        return p.lexically_normal();
    return (BugReportService::ResolveLogsDir() / p).lexically_normal();
}

void RunTrace::OnStartup()
{
    std::error_code ec;
    fs::path const dir = ResolveTraceDir();
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec))
        return;

    uint32 marked = 0;
    for (fs::directory_entry const& entry : fs::directory_iterator(dir, ec))
    {
        if (ec || !entry.is_regular_file())
            continue;
        std::string const fname = entry.path().filename().string();
        if (fname.size() <= 13 || fname.compare(fname.size() - 13, 13, ".summary.json") != 0)
            continue;
        if (RewriteRunningSummaryIncomplete(entry.path()))
            ++marked;
    }
    if (marked > 0)
        LOG_INFO("module", "mod-guild-adventure: marked {} leftover running trace summary file(s) as incomplete in {}",
            marked, dir.string());
}

void RunTrace::OnShutdown()
{
    if (!_active.load(std::memory_order_acquire))
        return;
    std::string reply;
    Stop("", "shutdown", reply);
    LOG_INFO("module", "mod-guild-adventure: RunTrace shutdown: {}", reply);
}

uint64 RunTrace::ElapsedMs() const
{
    uint64 const now = Perf::NowMs();
    return now >= _startMs ? (now - _startMs) : 0;
}

void RunTrace::ResolveScopedBots(std::vector<Player*>& outBots) const
{
    outBots.clear();
    std::unordered_set<ObjectGuid> seen;
    auto pushBot = [&](Player* p)
    {
        if (!p || !p->IsInWorld() || p->IsDuringRemoveFromWorld())
            return;
        if (!seen.insert(p->GetGUID()).second)
            return;
        outBots.push_back(p);
    };

    switch (_scopeKind)
    {
        case TraceScopeKind::Bot:
        {
            Player* anchor = ObjectAccessor::FindConnectedPlayer(_anchorGuid);
            if (!anchor || !anchor->IsInWorld())
                return;
            pushBot(anchor);
            if (Group* group = anchor->GetGroup())
            {
                for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                    if (Player* m = ref->GetSource(); m && m != anchor && sGuildBotHolder.GetPlannedPlayer(m->GetGUID()))
                        pushBot(m);
            }
            break;
        }
        case TraceScopeKind::Guild:
        {
            AdventureGuild* guild = sGuildAdventureMgr.FindGuild(_anchorOwnerAccount);
            if (!guild)
                return;
            if (guild->leaderPlanned)
                if (Player* leader = sGuildBotHolder.GetPlannedPlayer(guild->leader))
                    pushBot(leader);
            for (auto const& [guid, bot] : guild->bots)
                if (Player* p = sGuildBotHolder.GetPlannedPlayer(guid))
                    pushBot(p);
            break;
        }
        case TraceScopeKind::Party:
        {
            Player* anchor = ObjectAccessor::FindConnectedPlayer(_anchorGuid);
            if (!anchor || !anchor->IsInWorld())
                return;
            if (Group* group = anchor->GetGroup())
            {
                for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                    if (Player* m = ref->GetSource(); m && sGuildBotHolder.GetPlannedPlayer(m->GetGUID()))
                        pushBot(m);
            }
            else if (sGuildBotHolder.GetPlannedPlayer(anchor->GetGUID()))
            {
                pushBot(anchor);
            }
            break;
        }
    }
}

void RunTrace::UpdateDungeonPlan(uint32 mapId, std::vector<Player*> const& bots)
{
    if (!mapId)
        return;

    // Check if any bot in scope is actively running a DungeonRun plan first.
    uint32 activeRunId = 0;
    for (Player* bot : bots)
    {
        if (BotRuntime const* rt = sOrderService.GetRuntime(bot->GetGUID()))
            if (rt->dungeon.id != 0)
            {
                activeRunId = rt->dungeon.id;
                _mode = "dungeon_run";
                break;
            }
    }

    if (activeRunId != 0 && activeRunId != _planId)
    {
        if (DungeonPlan const* plan = sDungeons.GetPlan(activeRunId))
        {
            _planId = plan->id;
            _planName = plan->name;
            _hasPlanBossList = !plan->bosses.empty();
            _planBosses.clear();
            _watchedBossEntries.clear();
            for (DungeonBoss const& b : plan->bosses)
            {
                if (b.entry == 0)
                    continue;
                _watchedBossEntries.insert(b.entry);
                _planBosses.push_back(BossSummary{ b.entry, b.name, false, -1.0 });
            }
            return;
        }
    }

    if (_planId != 0)
        return;

    // Otherwise check all GA dungeon plans on this instance map: if exactly one plan matches, use its boss list;
    // if multiple wings share the map, watch all their bosses without declaring a single clear list.
    std::vector<DungeonPlan const*> mapPlans;
    for (DungeonPlan const& plan : sDungeons.GetPlans())
    {
        if (plan.mapId == mapId)
            mapPlans.push_back(&plan);
    }
    if (mapPlans.size() == 1)
    {
        DungeonPlan const* plan = mapPlans.front();
        _planId = plan->id;
        _planName = plan->name;
        _hasPlanBossList = !plan->bosses.empty();
        _planBosses.clear();
        _watchedBossEntries.clear();
        for (DungeonBoss const& b : plan->bosses)
        {
            if (b.entry == 0)
                continue;
            _watchedBossEntries.insert(b.entry);
            _planBosses.push_back(BossSummary{ b.entry, b.name, false, -1.0 });
        }
    }
    else if (mapPlans.size() > 1)
    {
        for (DungeonPlan const* plan : mapPlans)
            for (DungeonBoss const& b : plan->bosses)
                if (b.entry != 0)
                    _watchedBossEntries.insert(b.entry);
    }
}

bool RunTrace::IsBossEntry(uint32 entry) const
{
    return entry != 0 && _watchedBossEntries.count(entry) > 0;
}

bool RunTrace::Start(std::string const& runId, TraceScopeKind scopeKind, ObjectGuid anchorGuid,
    uint32 anchorOwnerAccount, std::string const& scopeName, std::string const& requester,
    std::string const& driver, std::string& outError)
{
    if (_active.load(std::memory_order_acquire) || _writer.joinable())
    {
        outError = Acore::StringFormat("A trace is already running ('{}'). Stop it first.", _runId);
        return false;
    }
    if (!IsValidRunId(runId))
    {
        outError = "Invalid run_id: use 1-64 characters of [A-Za-z0-9._-] and do not start with '.'.";
        return false;
    }
    if (!driver.empty() && !IsValidDriverTag(driver))
    {
        outError = "Invalid driver tag: use 1-96 characters of [A-Za-z0-9._-:+].";
        return false;
    }

    // Configure scope fields temporarily to verify at least one online bot is currently in scope.
    _scopeKind = scopeKind;
    _anchorGuid = anchorGuid;
    _anchorOwnerAccount = anchorOwnerAccount;
    std::vector<Player*> initialBots;
    ResolveScopedBots(initialBots);
    if (initialBots.empty())
    {
        outError = Acore::StringFormat("No online bots found in scope {} '{}'.", ToString(scopeKind), scopeName);
        return false;
    }

    fs::path const dir = ResolveTraceDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        outError = Acore::StringFormat("Failed to create trace directory '{}': {}", dir.string(), ec.message());
        return false;
    }

    fs::path const tracePath = dir / (runId + ".jsonl");
    fs::path const summaryPath = dir / (runId + ".summary.json");
    if (fs::exists(tracePath, ec))
    {
        outError = Acore::StringFormat("Trace file '{}' already exists; choose a new run_id.", tracePath.string());
        return false;
    }

    _file.open(tracePath, std::ios::binary | std::ios::trunc);
    if (!_file.is_open())
    {
        outError = Acore::StringFormat("Failed to open '{}' for writing.", tracePath.string());
        return false;
    }

    Settings const& settings = GetSettings();
    _runId = runId;
    _scopeName = scopeName;
    _requester = requester;
    _driver = driver.empty() ? std::string("human") : driver;
    _tracePath = tracePath;
    _summaryPath = summaryPath;
    _startMs = Perf::NowMs();
    _startUnix = CurrentUnixSeconds();
    _endUnix = 0;
    bool const raid = _driver == "raid" || _driver.rfind("raid-", 0) == 0;
    _intervalMs = raid ? 250 : settings.runTraceIntervalMs;
    _maxSampleUs = 0;
    _totalSampleUs = 0;
    _overTwoMs = 0;
    _maxBytes = uint64(settings.runTraceMaxFileMb) * 1024ull * 1024ull;
    _initialMap = initialBots.front()->GetMapId();
    _initialInstance = initialBots.front()->GetInstanceId();
    _dungeonMap = 0;
    _dungeonInstance = 0;
    _planId = 0;
    _planName.clear();
    _mode = "observe";
    _hasPlanBossList = false;
    _planBosses.clear();
    _watchedBossEntries.clear();

    if (initialBots.front()->GetMap() && initialBots.front()->GetMap()->IsDungeon())
    {
        _dungeonMap = _initialMap;
        _dungeonInstance = _initialInstance;
        UpdateDungeonPlan(_dungeonMap, initialBots);
    }

    _sampleAccumMs = _intervalMs; // sample immediately on the next tick
    _scopeEmptySinceMs = 0;
    _inWipe = false;
    _firstDeathRoleInWipe.clear();
    _botsSeen.clear();
    _mobsSeen.clear();
    _partySummary.clear();
    _deathsSummary.clear();
    _wipesSummary.clear();

    _frames.store(0, std::memory_order_relaxed);
    _events.store(0, std::memory_order_relaxed);
    _actions.store(0, std::memory_order_relaxed);
    _partyCount.store(0, std::memory_order_relaxed);
    _mobCount.store(0, std::memory_order_relaxed);
    _deaths.store(0, std::memory_order_relaxed);
    _loops.store(0, std::memory_order_relaxed);
    _recordsWritten.store(0, std::memory_order_relaxed);
    _bytesWritten.store(0, std::memory_order_relaxed);
    _dropped.store(0, std::memory_order_relaxed);
    _truncated.store(false, std::memory_order_relaxed);
    _writerSizeCapHit.store(false, std::memory_order_relaxed);
    _writerIoFailed.store(false, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(_actionMutex);
        _scopedGuids.clear();
        _raidInstances.clear();
        _raidEvents = 0;
        for (Player* p : initialBots)
        {
            _scopedGuids.insert(p->GetGUID());
            if (raid && p->GetInstanceId() && p->GetMap()->IsRaid())
                _raidInstances.insert(p->GetInstanceId());
        }
        _pendingActions.clear();
        _failWindows.clear();
    }

    {
        std::lock_guard<std::mutex> lock(_queueMutex);
        _queue.clear();
        _queuedBytes = 0;
        _stopWriter = false;
    }

    _writer = std::thread(&RunTrace::WriterLoop, this);

    // Emit bt-trace v1 header line.
    JsonWriter hw(512);
    WriteCommonHeader(hw, "header", _runId, 0);
    hw.FieldString("schema", "bt-trace");
    hw.FieldString("scope", ToString(_scopeKind));
    hw.FieldString("scope_name", _scopeName);
    hw.FieldString("requester", _requester);
    hw.FieldString("ga_version", "mod-guild-adventure");
    hw.FieldInt("start_unix", _startUnix);
    hw.FieldUInt("interval_ms", _intervalMs);
    hw.FieldString("driver", _driver);
    hw.FieldString("core", GitRevision::GetHash());
    if (raid)
    {
        std::string const cheats = sConfigMgr->GetOption<std::string>("Playerbots.BotCheats", "unknown", false);
        hw.FieldString("bot_cheats", cheats == "unknown" ? "unknown" : cheats.empty() ? "empty" : "configured");
    }
    hw.FieldUInt("max_bytes", _maxBytes);
    hw.FieldUInt("map", _initialMap);
    hw.FieldUInt("instance", _initialInstance);
    hw.Key("caps");
    hw.BeginArray();
    hw.String("facing");
    hw.String("moving");
    hw.String("interrupts");
    hw.String("in_fire");
    if (raid)
    {
        hw.String("raid_events_v1");
#ifdef GUILD_ADVENTURE_COMBAT_LOG_H
        hw.String("cp16");
#endif
    }
    hw.EndArray();
    hw.EndObject();
    EnqueueLine(hw.Take());

    std::string sumErr;
    if (!WriteSummaryFile("running", "", false, sumErr))
        LOG_WARN("module", "mod-guild-adventure: RunTrace failed to write initial summary '{}': {}",
            _summaryPath.string(), sumErr);

    _active.store(true, std::memory_order_release);
    _raid.store(raid, std::memory_order_release);
#ifdef GUILD_ADVENTURE_COMBAT_LOG_H
    if (raid)
        GACombatLog::observer.store([](char const* kind, Unit* a, Unit* b, uint32 spell, uint32 n,
            uint32 extra, uint32 flags, uint32 detail)
        {
            sRunTrace.RaidEvent(kind, a, b, spell, n, extra, flags, detail);
        }, std::memory_order_release);
#endif
    LOG_INFO("module", "mod-guild-adventure: RunTrace started '{}' (scope={} '{}', {} bot(s), interval={}ms, cap={}MiB) -> {}",
        _runId, ToString(_scopeKind), _scopeName, initialBots.size(), _intervalMs, settings.runTraceMaxFileMb, _tracePath.string());
    return true;
}

void RunTrace::EnqueueLine(std::string line)
{
    line.push_back('\n');
    std::lock_guard<std::mutex> lock(_queueMutex);
    if (_stopWriter || _queue.size() >= MaxQueueLines || _queuedBytes + line.size() > MaxQueueBytes)
    {
        _dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    _queuedBytes += line.size();
    _queue.push_back(std::move(line));
    _queueCv.notify_one();
}

void RunTrace::WriterLoop()
{
    while (true)
    {
        std::string line;
        {
            std::unique_lock<std::mutex> lock(_queueMutex);
            _queueCv.wait(lock, [this]() { return _stopWriter || !_queue.empty(); });
            if (_queue.empty())
            {
                if (_stopWriter)
                    break;
                continue;
            }
            _writing = true;
            line = std::move(_queue.front());
            _queue.pop_front();
            _queuedBytes -= line.size();
        }

        uint64 const writtenSoFar = _bytesWritten.load(std::memory_order_relaxed);
        bool const trailer = line.find("\"k\":\"end\"") != std::string::npos;
        if ((!trailer && _writerSizeCapHit.load(std::memory_order_relaxed)) || _writerIoFailed.load(std::memory_order_relaxed))
        {
            _dropped.fetch_add(1, std::memory_order_relaxed);
        }
        else if (writtenSoFar + line.size() > _maxBytes && !trailer)
        {
            _truncated.store(true, std::memory_order_relaxed);
            _writerSizeCapHit.store(true, std::memory_order_release);
            _dropped.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            _file.write(line.data(), std::streamsize(line.size()));
            if (!_file.good())
            {
                _writerIoFailed.store(true, std::memory_order_release);
                _dropped.fetch_add(1, std::memory_order_relaxed);
            }
            else
            {
                _recordsWritten.fetch_add(1, std::memory_order_relaxed);
                _bytesWritten.fetch_add(line.size(), std::memory_order_relaxed);
            }
        }

        std::lock_guard<std::mutex> lock(_queueMutex);
        _writing = false;
        if (_queue.empty())
            _drainCv.notify_all();
    }

    if (_file.is_open())
    {
        _file.flush();
        if (!_file.good())
            _writerIoFailed.store(true, std::memory_order_release);
        _file.close();
    }
}

void RunTrace::DrainWriter()
{
    std::unique_lock<std::mutex> lock(_queueMutex);
    _drainCv.wait(lock, [this]() { return _queue.empty() && !_writing; });
}

void RunTrace::FlushPendingActionEntry(ObjectGuid guid, PendingAction const& entry)
{
    JsonWriter w(256);
    WriteCommonHeader(w, "action", _runId, entry.firstT);
    w.FieldString("g", FormatGuidHex(guid));
    w.FieldString("name", entry.name);
    w.FieldString("res", entry.outcome);
    w.FieldDouble("rel", Round2(entry.rel));
    if (!entry.srcTrigger.empty())
        w.FieldString("src_trigger", entry.srcTrigger);
    if (entry.count > 1)
    {
        w.FieldUInt("n", entry.count);
        w.FieldUInt("tl", entry.lastT);
    }
    w.EndObject();
    _actions.fetch_add(1, std::memory_order_relaxed);
    EnqueueLine(w.Take());
}

void RunTrace::FlushPendingActionsLocked(uint64 nowT, bool forceAll)
{
    for (auto it = _pendingActions.begin(); it != _pendingActions.end();)
    {
        if (forceAll || (nowT >= it->second.firstT && nowT - it->second.firstT >= 1000))
        {
            FlushPendingActionEntry(it->first, it->second);
            it = _pendingActions.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void RunTrace::EmitEvent(uint64 t, char const* ev, std::string_view a, std::string_view b,
    int64 v, bool hasV, std::string_view s, std::string_view s2)
{
    JsonWriter w(256);
    WriteCommonHeader(w, "event", _runId, t);
    w.FieldString("ev", ev);
    if (!a.empty())
        w.FieldString("a", a);
    if (!b.empty())
        w.FieldString("b", b);
    if (hasV)
        w.FieldInt("value", v);
    if (!s.empty())
        w.FieldString("s", s);
    if (!s2.empty())
        w.FieldString("s2", s2);
    w.EndObject();
    _events.fetch_add(1, std::memory_order_relaxed);
    EnqueueLine(w.Take());
}

void RunTrace::RecordAction(ObjectGuid botGuid, std::string_view actionName, char const* outcome,
    float relevance, std::string_view srcTrigger)
{
    if (!_active.load(std::memory_order_acquire) || actionName.empty() || !outcome)
        return;

    bool emitLoopEvent = false;
    uint32 loopCount = 0;

    {
        std::lock_guard<std::mutex> lock(_actionMutex);
        if (!IsActive() || _scopedGuids.find(botGuid) == _scopedGuids.end())
            return;

        uint64 const t = ElapsedMs();
        auto it = _pendingActions.find(botGuid);
        if (!RaidEnabled() && it != _pendingActions.end() &&
            it->second.name == actionName &&
            it->second.outcome == outcome &&
            it->second.srcTrigger == srcTrigger &&
            t >= it->second.firstT && (t - it->second.firstT) <= 1000)
        {
            ++it->second.count;
            it->second.lastT = t;
            it->second.rel = relevance;
        }
        else
        {
            if (it != _pendingActions.end())
                FlushPendingActionEntry(botGuid, it->second);
            _pendingActions[botGuid] = PendingAction{
                std::string(actionName),
                std::string(outcome),
                std::string(srcTrigger),
                relevance,
                t,
                t,
                1
            };
        }

        if (RaidEnabled())
        {
            FlushPendingActionEntry(botGuid, _pendingActions.at(botGuid));
            _pendingActions.erase(botGuid);
        }

        // Live action_loop detector: same action failing > 8 times in 10 s for the same bot.
        if (std::string_view(outcome) == "FAILED")
        {
            std::string const key = Acore::StringFormat("{}:{}", botGuid.GetRawValue(), actionName);
            LoopWindow& win = _failWindows[key];
            win.failTimes.push_back(t);
            while (!win.failTimes.empty() && t > win.failTimes.front() && (t - win.failTimes.front()) > 10000)
                win.failTimes.pop_front();
            if (win.failTimes.size() > 8 && (!win.flaggedOnce || (t >= win.lastFlaggedT && t - win.lastFlaggedT >= 10000)))
            {
                win.flaggedOnce = true;
                win.lastFlaggedT = t;
                emitLoopEvent = true;
                loopCount = uint32(win.failTimes.size());
                _loops.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (emitLoopEvent)
            EmitEvent(t, "action_loop", FormatGuidHex(botGuid), "", int64(loopCount), true, actionName, "");
    }
}

void RunTrace::RaidEvent(char const* kind, Unit* actor, Unit* target, uint32 spell, uint32 value,
    uint32 extra, uint32 flags, uint32 detail, ObjectGuid actorGuid, ObjectGuid targetGuid)
{
    if (!RaidEnabled())
        return;
    if (actor)
        actorGuid = actor->GetGUID();
    if (target)
        targetGuid = target->GetGUID();
    Unit* where = target && target->IsInWorld() ? target : actor;
    if (!where || !where->IsInWorld() || !where->FindMap())
        return;
    ObjectGuid const owner = actor ? actor->GetOwnerGUID() : ObjectGuid::Empty;
    std::lock_guard<std::mutex> lock(_actionMutex);
    if (!RaidEnabled() || (!_scopedGuids.count(actorGuid) && !_scopedGuids.count(targetGuid) &&
        !_scopedGuids.count(owner) && !_raidInstances.count(where->GetInstanceId())))
        return;
    JsonWriter w(256);
    WriteCommonHeader(w, "raid", _runId, ElapsedMs());
    w.FieldUInt("seq", ++_raidEvents);
    w.FieldString("ev", kind);
    w.FieldUInt("map", where->GetMapId());
    w.FieldUInt("instance", where->GetInstanceId());
    if (actorGuid)
        w.FieldString("a", FormatGuidHex(actorGuid));
    if (targetGuid)
        w.FieldString("b", FormatGuidHex(targetGuid));
    if (owner)
        w.FieldString("owner", FormatGuidHex(owner));
    if (actor && actor->IsCreature())
        w.FieldUInt("ae", actor->GetEntry());
    if (target && target->IsCreature())
        w.FieldUInt("be", target->GetEntry());
    w.FieldUInt("spell", spell);
    w.FieldUInt("n", value);
    if (extra)
        w.FieldUInt("extra", extra);
    if (flags)
        w.FieldUInt("flags", flags);
    if (detail)
        w.FieldUInt("detail", detail);
    w.EndObject();
    EnqueueLine(w.Take());
}

void RunTrace::RaidNote(ObjectGuid guid, char const* kind, char const* reason, uint32 priority, float x, float y, float z,
    ObjectGuid entryLeader)
{
    if (!RaidEnabled())
        return;
    std::lock_guard<std::mutex> lock(_actionMutex);
    // A watched leader leaves the world for a loading screen. An empty
    // sample then clears the GUID set just before the followers enter.
    // Accept the explicit entry leader of this trace during that gap.
    bool const entryForAnchor = !entryLeader.IsEmpty() && entryLeader == _anchorGuid &&
        (_scopeKind == TraceScopeKind::Bot || _scopeKind == TraceScopeKind::Party);
    if (!RaidEnabled() || (!_scopedGuids.count(guid) &&
        !entryForAnchor && (entryLeader.IsEmpty() || !_scopedGuids.count(entryLeader))))
        return;
    JsonWriter w(224);
    WriteCommonHeader(w, "raid", _runId, ElapsedMs());
    w.FieldUInt("seq", ++_raidEvents);
    w.FieldString("a", FormatGuidHex(guid));
    w.FieldString("ev", kind);
    w.FieldString("why", reason);
    if (!entryLeader.IsEmpty())
        w.FieldString("b", FormatGuidHex(entryLeader));
    w.FieldUInt("n", priority);
    if (std::string_view(kind) == "move")
    {
        w.FieldDouble("x", Round1(x));
        w.FieldDouble("y", Round1(y));
        w.FieldDouble("z", Round1(z));
    }
    w.EndObject();
    EnqueueLine(w.Take());
}

namespace
{
    class RaidUnitObserver final : public UnitScript
    {
    public:
        RaidUnitObserver() : UnitScript("ga_raid_unit_observer", true, { UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE,
            UNITHOOK_ON_UNIT_ENTER_COMBAT, UNITHOOK_ON_UNIT_ENTER_EVADE_MODE, UNITHOOK_ON_UNIT_DEATH }) { }
        void OnUnitEnterCombat(Unit* u, Unit* victim) override { sRunTrace.RaidEvent("engage", u, victim); }
        void OnUnitEnterEvadeMode(Unit* u, uint8 why) override { sRunTrace.RaidEvent("evade", u, nullptr, 0, why); }
        void OnUnitDeath(Unit* u, Unit* killer) override { sRunTrace.RaidEvent("unit_death", killer, u); }
        void OnAuraApply(Unit* u, Aura* aura) override
        {
            if (sRunTrace.RaidEnabled() && aura)
                sRunTrace.RaidEvent("aura", nullptr, u, aura->GetId(), aura->GetStackAmount(),
                    uint32(std::max(0, aura->GetDuration())), 0, 0, aura->GetCasterGUID());
        }
        void OnAuraRemove(Unit* u, AuraApplication* app, AuraRemoveMode mode) override
        {
            if (sRunTrace.RaidEnabled() && app && app->GetBase())
            {
                auto* aura = app->GetBase();
                sRunTrace.RaidEvent("aura_end", nullptr, u, aura->GetId(), uint32(mode),
                    aura->GetStackAmount(), 0, 0, aura->GetCasterGUID());
            }
        }
    };

    class RaidSpellObserver final : public AllSpellScript
    {
        static void Observe(char const* kind, Spell* spell, Unit* caster, SpellInfo const* info, bool flag = false)
        {
            if (sRunTrace.RaidEnabled() && spell && caster && info)
                sRunTrace.RaidEvent(kind, caster, nullptr, info->Id, uint32(std::max(0, spell->GetCastTime())),
                    spell->IsTriggered(), flag, 0, {}, spell->m_targets.GetUnitTargetGUID());
        }
    public:
        RaidSpellObserver() : AllSpellScript("ga_raid_spell_observer", { ALLSPELLHOOK_ON_CAST_CANCEL,
            ALLSPELLHOOK_ON_CAST, ALLSPELLHOOK_ON_PREPARE }) { }
        void OnSpellPrepare(Spell* s, Unit* u, SpellInfo const* i) override { Observe("prepare", s, u, i); }
        void OnSpellCast(Spell* s, Unit* u, SpellInfo const* i, bool skip) override { Observe("cast", s, u, i, skip); }
        void OnSpellCastCancel(Spell* s, Unit* u, SpellInfo const* i, bool self) override { Observe("cancel", s, u, i, self); }
    };
}

void AddGuildAdventureRaidTraceScripts()
{
    new RaidUnitObserver();
    new RaidSpellObserver();
}

void RunTrace::Update(uint32 diff)
{
    if (!_active.load(std::memory_order_acquire))
        return;

    if (_writerIoFailed.load(std::memory_order_acquire))
    {
        std::string ignored;
        Stop("", "write_failed", ignored);
        return;
    }
    if (_writerSizeCapHit.load(std::memory_order_acquire))
    {
        std::string ignored;
        Stop("", "size_cap", ignored);
        return;
    }

    _sampleAccumMs += diff;
    if (_sampleAccumMs < _intervalMs)
        return;
    _sampleAccumMs %= _intervalMs;
    bool const raid = RaidEnabled();
    auto const sampleStart = raid ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    uint64 const nowMs = Perf::NowMs();
    uint64 const t = ElapsedMs();

    std::vector<Player*> bots;
    ResolveScopedBots(bots);

    {
        std::lock_guard<std::mutex> lock(_actionMutex);
        _scopedGuids.clear();
        _raidInstances.clear();
        for (Player* p : bots)
        {
            _scopedGuids.insert(p->GetGUID());
            if (raid && p->GetInstanceId() && p->GetMap()->IsRaid())
                _raidInstances.insert(p->GetInstanceId());
        }
        FlushPendingActionsLocked(t, false);
    }

    if (bots.empty())
    {
        if (_scopeEmptySinceMs == 0)
            _scopeEmptySinceMs = nowMs;
        else if (nowMs - _scopeEmptySinceMs >= ScopeLostTimeoutMs)
        {
            std::string ignored;
            Stop("", "scope_lost", ignored);
        }
        return;
    }
    _scopeEmptySinceMs = 0;

    // Update instance / dungeon plan metadata if any bot is inside a dungeon/raid.
    for (Player* bot : bots)
    {
        if (bot->GetMap() && bot->GetMap()->IsDungeon())
        {
            _dungeonMap = bot->GetMapId();
            _dungeonInstance = bot->GetInstanceId();
            UpdateDungeonPlan(_dungeonMap, bots);
            break;
        }
    }

    // 1. Emit `party` records for any newly seen bot in scope.
    for (Player* bot : bots)
    {
        ObjectGuid const guid = bot->GetGUID();
        if (_botsSeen.find(guid) != _botsSeen.end())
            continue;
        std::string const guidHex = FormatGuidHex(guid);
        std::string const role = RoleNameOf(bot);
        std::string const cls = ClassNameOf(bot->getClass());
        uint8 const lvl = bot->GetLevel();

        BotSeenState st;
        st.alive = bot->IsAlive();
        st.inCombat = bot->IsInCombat();
        st.name = bot->GetName();
        st.role = role;
        st.className = cls;
        st.level = lvl;
        _botsSeen.emplace(guid, st);

        _partySummary.push_back(PartyMemberSummary{ guidHex, bot->GetName(), cls, role, lvl });
        _partyCount.fetch_add(1, std::memory_order_relaxed);

        JsonWriter pw(256);
        WriteCommonHeader(pw, "party", _runId, t);
        pw.FieldString("g", guidHex);
        pw.FieldString("name", bot->GetName());
        pw.FieldString("class", cls);
        pw.FieldString("role", role);
        pw.FieldUInt("level", lvl);
        if (raid)
        {
            pw.FieldUInt("spec_slot", bot->GetActiveSpec());
            pw.Key("gear");
            pw.BeginArray();
            for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
            {
                Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
                pw.UInt(item ? item->GetEntry() : 0);
            }
            pw.EndArray();
            pw.Key("glyphs");
            pw.BeginArray();
            for (uint8 i = 0; i < MAX_GLYPH_SLOT_INDEX; ++i)
                pw.UInt(bot->GetGlyph(i));
            pw.EndArray();
        }
        pw.EndObject();
        EnqueueLine(pw.Take());
    }

    // 2. Gather deduplicated hostiles tracked by scoped bots (targets + attackers, max 24 per frame).
    std::vector<Unit*> hostiles;
    size_t const mobLimit = raid ? 128 : MaxMobsPerFrame;
    bool overflow = false;
    hostiles.reserve(mobLimit);
    std::unordered_set<ObjectGuid> hostileSet;
    auto addHostile = [&](Unit* u, Player* observer)
    {
        if (!u || !u->IsInWorld() || u->IsDuringRemoveFromWorld() || !observer->IsHostileTo(u))
            return;
        if (hostiles.size() >= mobLimit)
        {
            overflow |= !hostileSet.count(u->GetGUID());
            return;
        }
        if (!hostileSet.insert(u->GetGUID()).second)
            return;
        hostiles.push_back(u);
    };

    for (Player* bot : bots)
    {
        if (Unit* sel = bot->GetSelectedUnit(); sel && sel->IsAlive())
            addHostile(sel, bot);
        if (Unit* intended = BotDriver::IntendedTarget(bot); intended && intended->IsAlive())
            addHostile(intended, bot);
        for (Unit* attacker : bot->getAttackers())
            addHostile(attacker, bot);
    }

    // Emit `mobs` registry lines for newly seen hostiles (up to 1024 per run).
    for (Unit* u : hostiles)
    {
        ObjectGuid const mguid = u->GetGUID();
        auto it = _mobsSeen.find(mguid);
        Creature const* cr = u->ToCreature();
        if (it == _mobsSeen.end() && _mobsSeen.size() >= MaxMobsRegistry)
            overflow = true;
        if (it == _mobsSeen.end() && _mobsSeen.size() < MaxMobsRegistry)
        {
            uint32 const entry = u->GetEntry();
            uint32 const rank = (cr && cr->GetCreatureTemplate()) ? cr->GetCreatureTemplate()->rank : 0u;
            bool const boss = cr && (cr->IsDungeonBoss() || cr->isWorldBoss() || IsBossEntry(entry));

            MobSeenState ms;
            ms.entry = entry;
            ms.name = u->GetName();
            ms.isBoss = boss;
            ms.seenAlive = u->IsAlive();
            _mobsSeen.emplace(mguid, ms);
            _mobCount.fetch_add(1, std::memory_order_relaxed);

            JsonWriter mw(256);
            WriteCommonHeader(mw, "mobs", _runId, t);
            mw.FieldString("g", FormatGuidHex(mguid));
            mw.FieldUInt("entry", entry);
            mw.FieldString("name", u->GetName());
            mw.FieldUInt("level", u->GetLevel());
            mw.FieldUInt("rank", rank);
            mw.FieldBool("boss", boss);
            mw.EndObject();
            EnqueueLine(mw.Take());
        }
        else if (it != _mobsSeen.end() && u->IsAlive())
        {
            it->second.seenAlive = true;
        }
    }

    // 3. Check boss kills across all previously-seen bosses on the bots' map.
    for (auto& [mguid, ms] : _mobsSeen)
    {
        if (!ms.isBoss || !ms.seenAlive || ms.killed)
            continue;
        for (Player* bot : bots)
        {
            if (Creature* cr = ObjectAccessor::GetCreature(*bot, mguid))
            {
                if (!cr->IsAlive())
                {
                    ms.killed = true;
                    ms.killedAtSec = Round1(double(t) / 1000.0);
                    EmitEvent(t, "boss_kill", FormatGuidHex(mguid), "", int64(ms.entry), true, ms.name, "");
                    for (BossSummary& bs : _planBosses)
                        if (bs.entry == ms.entry && !bs.killed)
                        {
                            bs.killed = true;
                            bs.killedAtSec = ms.killedAtSec;
                        }
                }
                break;
            }
        }
    }

    // 4. Detect bot edge events (`death`, `combat_on`, `combat_off`, `cast_interrupted`) + wipe tracking.
    bool allDead = bots.size() >= 2;
    for (Player* bot : bots)
    {
        ObjectGuid const guid = bot->GetGUID();
        std::string const guidHex = FormatGuidHex(guid);
        BotSeenState& st = _botsSeen[guid];

        bool const alive = bot->IsAlive() && !bot->HasSpiritOfRedemptionAura() && !bot->HasAura(27827);
        bool const inCombat = bot->IsInCombat();
        bool const moving = bot->isMoving() || (bot->movespline && !bot->movespline->Finalized());
        uint32 castRemainMs = 0;
        uint32 const castSpell = CurrentCastSpell(bot, &castRemainMs);

        if (alive)
            allDead = false;

        if (st.alive && !alive)
        {
            std::string killerGuidHex;
            std::string killerName;
            for (Unit* h : hostiles)
            {
                if (h && h->GetVictim() == bot)
                {
                    killerGuidHex = FormatGuidHex(h->GetGUID());
                    killerName = h->GetName();
                    break;
                }
            }
            EmitEvent(t, "death", guidHex, killerGuidHex, 0, false, bot->GetName(), killerName);
            _deaths.fetch_add(1, std::memory_order_relaxed);
            if (_deathsSummary.size() < MaxSummaryEvents)
                _deathsSummary.push_back(DeathRecord{
                    Round1(double(t) / 1000.0), bot->GetName(), st.role, killerName,
                    bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()
                });
            if (_firstDeathRoleInWipe.empty())
                _firstDeathRoleInWipe = st.role;
        }

        if (!st.inCombat && inCombat)
            EmitEvent(t, "combat_on", guidHex, "", 0, false, bot->GetName(), "");
        else if (st.inCombat && !inCombat)
            EmitEvent(t, "combat_off", guidHex, "", 0, false, bot->GetName(), "");

        // Cast interrupted detection: bot was casting spell X with > 600 ms left, now not casting X well before its end.
        if (alive && st.castSpellId != 0 && castSpell != st.castSpellId &&
            st.castRemainEndMs > nowMs + 300)
        {
            EmitEvent(t, "cast_interrupted", guidHex, "", int64(st.castSpellId), true, moving ? "moving" : "other", "");
        }

        st.alive = alive;
        st.inCombat = inCombat;
        st.castSpellId = castSpell;
        st.castRemainEndMs = castSpell ? (nowMs + castRemainMs) : 0;
    }

    if (allDead && !_inWipe)
    {
        _inWipe = true;
        if (_wipesSummary.size() < MaxSummaryEvents)
        {
            Player* refBot = bots.front();
            _wipesSummary.push_back(WipeRecord{
                Round1(double(t) / 1000.0),
                _firstDeathRoleInWipe.empty() ? std::string("unknown") : _firstDeathRoleInWipe,
                refBot->GetPositionX(), refBot->GetPositionY(), refBot->GetPositionZ()
            });
        }
    }
    else if (!allDead)
    {
        _inWipe = false;
        _firstDeathRoleInWipe.clear();
    }

    // 5. Emit `frame` record.
    JsonWriter fw(2048);
    WriteCommonHeader(fw, "frame", _runId, t);

    BotRuntime::DungeonRun const* plan = nullptr;
    if (raid)
    {
        fw.FieldBool("overflow", overflow);
        for (Player* p : bots)
        {
            BotRuntime const* rt = sOrderService.GetRuntime(p->GetGUID());
            if (!rt || !rt->dungeon.id)
                continue;
            plan = &rt->dungeon;
            fw.FieldUInt("history", plan->historyRunId);
            fw.FieldUInt("plan", plan->id);
            fw.FieldUInt("boss_index", plan->boss);
            if (p->GetMapId() == 469 && p->IsInWorld() && plan->boss <= 1)
                if (auto* script = p->GetInstanceScript())
                {
                    fw.FieldBool("razorgore_done", script->GetBossState(RazorgoreGate::Encounter) == DONE);
                    if (GameObject* gate = p->FindNearestGameObject(RazorgoreGate::Entry, 140.0f, true))
                        fw.FieldBool("razorgore_gate_open", gate->GetGoState() != GO_STATE_READY);
                }
            if (plan->raidMainTank)
                fw.FieldString("swap_tank", FormatGuidHex(plan->raidMainTank));
            if (plan->onyxiaBreathSpell)
                fw.FieldUInt("breath", plan->onyxiaBreathSpell);
            if (plan->razorUses)
                fw.FieldUInt("eggs", plan->razorEggs);
            fw.FieldBool("engaged", plan->bossEngagedThisAttempt && plan->bossEngagedIndex == plan->boss);
            fw.FieldString("why", rt->why);
            break;
        }
    }
    fw.Key("bots");
    fw.BeginArray();
    for (Player* bot : bots)
    {
        ObjectGuid const guid = bot->GetGUID();
        BotSeenState& st = _botsSeen[guid];
        Powers const ptype = bot->getPowerType();
        bool const moving = bot->isMoving() || (bot->movespline && !bot->movespline->Finalized());
        uint32 const castSpell = CurrentCastSpell(bot);
        uint32 const fireSpell = BotDriver::GroundEffectSpellId(bot);
        std::string const lastAct = BotDriver::LastAction(bot);
        std::string const strats = BotDriver::CurrentStrategies(bot);
        char const engineChar[2] = { BotDriver::EngineStateChar(bot), '\0' };

        Unit* target = bot->GetSelectedUnit();
        if (!target)
            target = BotDriver::IntendedTarget(bot);

        fw.BeginObject();
        fw.FieldString("g", FormatGuidHex(guid));
        fw.FieldBool("al", raid ? st.alive : bot->IsAlive());
        fw.FieldBool("cb", bot->IsInCombat());
        fw.FieldString("st", engineChar);
        fw.FieldUInt("hp", bot->GetHealth());
        fw.FieldUInt("mhp", bot->GetMaxHealth());
        fw.FieldUInt("pw", bot->GetPower(ptype));
        fw.FieldUInt("mpw", bot->GetMaxPower(ptype));
        fw.FieldUInt("pt", uint32(ptype));
        fw.FieldDouble("x", Round1(bot->GetPositionX()));
        fw.FieldDouble("y", Round1(bot->GetPositionY()));
        fw.FieldDouble("z", Round1(bot->GetPositionZ()));
        fw.FieldBool("mv", moving);
        if (raid)
        {
            fw.FieldBool("mounted", bot->IsMounted());
            fw.FieldDouble("run_speed", Round1(bot->GetSpeed(MOVE_RUN)));
            fw.FieldUInt("map", bot->GetMapId());
            fw.FieldUInt("instance", bot->GetInstanceId());
            fw.FieldDouble("o", Round2(bot->GetOrientation()));
            fw.FieldUInt("cp", bot->GetComboPoints());
            fw.FieldUInt("cheats", BotDriver::TraceCheatMask(bot));
            // Expensive ray casts only for injured players. Absence of a sample means unknown.
            if (st.alive && st.inCombat && bot->GetHealthPct() <= 40.0f)
            {
                fw.Key("healer_view");
                fw.BeginArray();
                for (Player* healer : bots)
                {
                    auto const& hs = _botsSeen.at(healer->GetGUID());
                    if (hs.role != "heal" || !hs.alive || !healer->IsInMap(bot))
                        continue;
                    float const range = healer->GetDistance(bot);
                    fw.BeginObject();
                    fw.FieldString("g", FormatGuidHex(healer->GetGUID()));
                    fw.FieldDouble("distance", Round1(range));
                    if (range <= 45.0f)
                        fw.FieldBool("los", healer == bot || healer->IsWithinLOSInMap(bot));
                    fw.EndObject();
                }
                fw.EndArray();
            }
            if (bot->getClass() == CLASS_DEATH_KNIGHT)
            {
                fw.Key("runes");
                fw.BeginArray();
                for (uint8 i = 0; i < MAX_RUNES; ++i)
                    fw.UInt(bot->GetRuneCooldown(i));
                fw.EndArray();
            }
            if (auto* active = FightProfiles::Active(bot, 0))
            {
                fw.FieldUInt("profile", active->profileId);
                fw.FieldUInt("revision", active->revision);
            }
            if (Pet* pet = bot->GetPet(); pet && pet->IsInWorld())
            {
                fw.Key("pet");
                fw.BeginObject();
                fw.FieldString("g", FormatGuidHex(pet->GetGUID()));
                fw.FieldUInt("entry", pet->GetEntry());
                fw.FieldUInt("hp", pet->GetHealth());
                fw.FieldDouble("x", Round1(pet->GetPositionX()));
                fw.FieldDouble("y", Round1(pet->GetPositionY()));
                if (Unit* victim = pet->GetVictim())
                    fw.FieldString("tg", FormatGuidHex(victim->GetGUID()));
                fw.EndObject();
            }
            if (plan)
            {
                if (auto it = plan->twinSide.find(guid); it != plan->twinSide.end())
                {
                    fw.FieldUInt("side", it->second.first);
                    fw.FieldUInt("job", it->second.second);
                }
                if (auto it = plan->cthunSlot.find(guid); it != plan->cthunSlot.end())
                {
                    fw.FieldDouble("radius", Round1(it->second.first));
                    fw.FieldDouble("angle", Round2(it->second.second));
                }
            }
        }

        if (target && target->IsInWorld())
        {
            fw.FieldString("tg", FormatGuidHex(target->GetGUID()));
            if (raid && bot->IsInMap(target))
            {
                fw.FieldDouble("distance", Round1(bot->GetDistance(target)));
                fw.FieldBool("los", bot->IsWithinLOSInMap(target));
            }
            if (bot->IsHostileTo(target))
                fw.FieldDouble("fa", Round1(FacingDegrees(bot, target)));
        }
        if (castSpell != 0)
        {
            fw.FieldUInt("cs", castSpell);
            if (raid)
                WriteCastDetails(fw, bot);
        }
        if (fireSpell != 0)
            fw.FieldUInt("fr", fireSpell);
        if (!lastAct.empty())
            fw.FieldString("act", lastAct);
        if (!strats.empty() && strats != st.lastStrategies)
        {
            st.lastStrategies = strats;
            fw.FieldString("strat", strats);
        }
        fw.EndObject();
    }
    fw.EndArray();

    fw.Key("mobs");
    fw.BeginArray();
    for (Unit* u : hostiles)
    {
        Creature const* cr = u->ToCreature();
        uint32 const castSpell = CurrentCastSpell(u);
        bool const evading = cr && cr->IsInEvadeMode();
        bool const cc = u->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING | UNIT_STATE_ROOT);

        fw.BeginObject();
        fw.FieldString("g", FormatGuidHex(u->GetGUID()));
        fw.FieldDouble("hp", Round1(u->GetHealthPct()));
        fw.FieldDouble("x", Round1(u->GetPositionX()));
        fw.FieldDouble("y", Round1(u->GetPositionY()));
        fw.FieldDouble("z", Round1(u->GetPositionZ()));
        fw.FieldBool("cb", u->IsInCombat());
        if (raid)
        {
            fw.FieldDouble("o", Round2(u->GetOrientation()));
            fw.FieldUInt("health", u->GetHealth());
            fw.FieldUInt("instance", u->GetInstanceId());
            if (cr && cr->GetEntry() == 15340) // Moam can erupt as soon as the bar fills.
            {
                fw.FieldUInt("mana", u->GetPower(POWER_MANA));
                fw.FieldUInt("max_mana", u->GetMaxPower(POWER_MANA));
            }
        }
        if (Unit* victim = u->GetVictim(); victim && victim->IsInWorld())
            fw.FieldString("tg", FormatGuidHex(victim->GetGUID()));
        if (castSpell != 0)
        {
            fw.FieldUInt("cs", castSpell);
            if (raid)
                WriteCastDetails(fw, u);
        }
        if (evading)
            fw.FieldBool("ev", true);
        if (cc)
            fw.FieldBool("cc", true);

        if (cr && cr->CanHaveThreatList() && !cr->GetThreatMgr().IsThreatListEmpty())
        {
            struct ThrEntry { ObjectGuid g; float threat; };
            std::vector<ThrEntry> top;
            top.reserve(3);
            for (ThreatReference const* ref : cr->GetThreatMgr().GetSortedThreatList())
            {
                if (!ref || !ref->IsAvailable() || !ref->GetVictim())
                    continue;
                top.push_back({ ref->GetVictim()->GetGUID(), ref->GetThreat() });
                if (top.size() >= 3)
                    break;
            }
            if (!top.empty())
            {
                float const maxThr = std::max(top.front().threat, 1e-4f);
                fw.Key("thr");
                fw.BeginArray();
                for (ThrEntry const& te : top)
                {
                    fw.BeginObject();
                    fw.FieldString("g", FormatGuidHex(te.g));
                    if (raid)
                        fw.FieldDouble("raw", Round2(te.threat));
                    fw.FieldDouble("s", Round2(double(te.threat) / double(maxThr)));
                    fw.EndObject();
                }
                fw.EndArray();
            }
        }
        fw.EndObject();
    }
    fw.EndArray();

    fw.EndObject();
    _frames.fetch_add(1, std::memory_order_relaxed);
    EnqueueLine(fw.Take());
    if (raid)
    {
        auto cost = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - sampleStart);
        _maxSampleUs = std::max(_maxSampleUs, uint64(cost.count()));
        _totalSampleUs += uint64(cost.count());
        if (cost.count() > 2000)
            ++_overTwoMs;
    }
}

bool RunTrace::WriteSummaryFile(char const* status, char const* endReason, bool finalSummary, std::string& outError) const
{
    uint64 const durationMs = ElapsedMs();
    JsonWriter w(2048);
    w.BeginObject();
    w.FieldUInt("v", 1);
    w.FieldString("schema", "bt-trace");
    w.FieldString("run", _runId);
    w.FieldString("src", "server");
    w.FieldString("status", status);
    if (finalSummary && endReason && endReason[0])
    {
        w.FieldString("end_reason", endReason);
        w.FieldString("stop_reason", endReason);
    }
    w.FieldString("scope", ToString(_scopeKind));
    w.FieldString("scope_name", _scopeName);
    w.FieldString("requester", _requester);
    w.FieldString("mode", _mode);
    w.FieldString("driver", _driver);
    w.FieldString("ga_version", "mod-guild-adventure");
    w.FieldString("trace_file", _runId + ".jsonl");
    w.FieldString("started", FormatIsoUtc(_startUnix));
    w.FieldInt("start_unix", _startUnix);
    if (finalSummary)
    {
        w.FieldString("ended", FormatIsoUtc(_endUnix));
        w.FieldInt("end_unix", _endUnix);
        w.FieldUInt("duration_ms", durationMs);
    }
    w.FieldUInt("interval_ms", _intervalMs);
    w.FieldUInt("map", _dungeonMap ? _dungeonMap : _initialMap);
    w.FieldUInt("instance", _dungeonMap ? _dungeonInstance : _initialInstance);

    if (!_planName.empty())
        w.FieldString("plan", _planName);
    if (_dungeonMap != 0)
    {
        w.Key("dungeon");
        w.BeginObject();
        w.FieldUInt("map", _dungeonMap);
        w.FieldUInt("instance", _dungeonInstance);
        w.EndObject();
    }

    w.Key("party");
    w.BeginArray();
    for (PartyMemberSummary const& pm : _partySummary)
    {
        w.BeginObject();
        w.FieldString("g", pm.guid);
        w.FieldString("name", pm.name);
        w.FieldString("class", pm.className);
        w.FieldString("role", pm.role);
        w.FieldUInt("level", pm.level);
        w.EndObject();
    }
    w.EndArray();

    w.Key("deaths");
    w.BeginArray();
    for (DeathRecord const& d : _deathsSummary)
    {
        w.BeginObject();
        w.FieldDouble("t_s", d.atSec);
        w.FieldString("bot", d.bot);
        w.FieldString("role", d.role);
        if (!d.killer.empty())
            w.FieldString("killer", d.killer);
        w.FieldDouble("x", Round1(d.x));
        w.FieldDouble("y", Round1(d.y));
        w.FieldDouble("z", Round1(d.z));
        w.EndObject();
    }
    w.EndArray();

    w.Key("wipes");
    w.BeginArray();
    for (WipeRecord const& wr : _wipesSummary)
    {
        w.BeginObject();
        w.FieldDouble("t_s", wr.atSec);
        w.FieldString("first_role", wr.firstRole);
        w.FieldDouble("x", Round1(wr.x));
        w.FieldDouble("y", Round1(wr.y));
        w.FieldDouble("z", Round1(wr.z));
        w.EndObject();
    }
    w.EndArray();

    if (finalSummary)
    {
        bool const hasBossActivity = _dungeonMap != 0 || !_planBosses.empty() ||
            std::any_of(_mobsSeen.begin(), _mobsSeen.end(), [](auto const& kv) { return kv.second.isBoss; });

        if (hasBossActivity)
        {
            uint32 totalListed = 0;
            uint32 killedListed = 0;
            double lastKillSec = 0.0;

            w.Key("bosses");
            w.BeginArray();
            if (_hasPlanBossList)
            {
                for (BossSummary const& bs : _planBosses)
                {
                    ++totalListed;
                    if (bs.killed)
                    {
                        ++killedListed;
                        lastKillSec = std::max(lastKillSec, bs.killedAtSec);
                    }
                    w.BeginObject();
                    w.FieldUInt("entry", bs.entry);
                    w.FieldString("name", bs.name);
                    if (bs.killed)
                        w.FieldDouble("killed_at_s", bs.killedAtSec);
                    else
                        w.FieldNull("killed_at_s");
                    w.EndObject();
                }
            }
            else
            {
                for (auto const& [mguid, ms] : _mobsSeen)
                {
                    if (!ms.isBoss)
                        continue;
                    if (ms.killed)
                        lastKillSec = std::max(lastKillSec, ms.killedAtSec);
                    w.BeginObject();
                    w.FieldUInt("entry", ms.entry);
                    w.FieldString("name", ms.name);
                    if (ms.killed)
                        w.FieldDouble("killed_at_s", ms.killedAtSec);
                    else
                        w.FieldNull("killed_at_s");
                    w.EndObject();
                }
            }
            w.EndArray();

            char const* outcome = "stopped";
            bool const manualStop = endReason && std::string_view(endReason) == "stop";
            if (_hasPlanBossList && totalListed > 0 && killedListed == totalListed)
            {
                outcome = "cleared";
                w.FieldDouble("clear_s", lastKillSec);
            }
            else if (_inWipe)
                outcome = "wiped_out";
            else if (_hasPlanBossList && killedListed > 0)
                outcome = "partial";
            else if (_hasPlanBossList && !manualStop)
                outcome = "abandoned";
            else
                outcome = "stopped";
            w.FieldString("outcome", outcome);
        }

        w.Key("counters");
        w.BeginObject();
        w.FieldUInt("frames", _frames.load(std::memory_order_relaxed));
        w.FieldUInt("events", _events.load(std::memory_order_relaxed));
        w.FieldUInt("actions", _actions.load(std::memory_order_relaxed));
        w.FieldUInt("party", _partyCount.load(std::memory_order_relaxed));
        w.FieldUInt("mobs", _mobCount.load(std::memory_order_relaxed));
        w.FieldUInt("deaths", _deaths.load(std::memory_order_relaxed));
        w.FieldUInt("loops", _loops.load(std::memory_order_relaxed));
        w.FieldUInt("records", _recordsWritten.load(std::memory_order_relaxed));
        w.FieldUInt("bytes", _bytesWritten.load(std::memory_order_relaxed));
        w.FieldUInt("dropped", _dropped.load(std::memory_order_relaxed));
        w.FieldBool("truncated", _truncated.load(std::memory_order_relaxed));
        w.EndObject();
    }

    w.EndObject();
    std::string const json = w.Take();

    std::ofstream out(_summaryPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
    {
        outError = "could not open summary file for writing";
        return false;
    }
    out.write(json.data(), std::streamsize(json.size()));
    out.put('\n');
    out.flush();
    if (!out.good())
    {
        outError = "write/flush failed";
        return false;
    }
    return true;
}

bool RunTrace::Stop(std::string const& expectedRunId, char const* reason, std::string& outMessage)
{
    if (!_active.load(std::memory_order_acquire) && !_writer.joinable())
    {
        outMessage = "No trace is currently running.";
        return false;
    }
    if (!expectedRunId.empty() && expectedRunId != _runId)
    {
        outMessage = Acore::StringFormat("other-run: active trace is '{}', not '{}'.", _runId, expectedRunId);
        return false;
    }

    _raid.store(false, std::memory_order_release);
#ifdef GUILD_ADVENTURE_COMBAT_LOG_H
    GACombatLog::observer.store(nullptr, std::memory_order_release);
#endif
    _active.store(false, std::memory_order_release);
    uint64 const endT = ElapsedMs();
    _endUnix = CurrentUnixSeconds();

    // Flush any pending coalesced actions before draining the writer queue.
    {
        std::lock_guard<std::mutex> lock(_actionMutex);
        FlushPendingActionsLocked(endT, true);
        _scopedGuids.clear();
        _failWindows.clear();
    }

    // Drain everything written prior to the `end` record so counters reflect every preceding line.
    DrainWriter();

    char const* endReason = (reason && reason[0]) ? reason : "stop";
    JsonWriter ew(512);
    WriteCommonHeader(ew, "end", _runId, endT);
    ew.FieldString("reason", endReason);
    ew.Key("counters");
    ew.BeginObject();
    ew.FieldUInt("raid_events", _raidEvents);
    ew.FieldUInt("max_sample_us", _maxSampleUs);
    ew.FieldUInt("total_sample_us", _totalSampleUs);
    ew.FieldUInt("samples_over_2ms", _overTwoMs);
    ew.FieldUInt("frames", _frames.load(std::memory_order_relaxed));
    ew.FieldUInt("events", _events.load(std::memory_order_relaxed));
    ew.FieldUInt("actions", _actions.load(std::memory_order_relaxed));
    ew.FieldUInt("party", _partyCount.load(std::memory_order_relaxed));
    ew.FieldUInt("mobs", _mobCount.load(std::memory_order_relaxed));
    ew.FieldUInt("deaths", _deaths.load(std::memory_order_relaxed));
    ew.FieldUInt("loops", _loops.load(std::memory_order_relaxed));
    ew.FieldUInt("records", _recordsWritten.load(std::memory_order_relaxed));
    ew.FieldUInt("bytes", _bytesWritten.load(std::memory_order_relaxed));
    ew.FieldUInt("dropped", _dropped.load(std::memory_order_relaxed));
    ew.FieldBool("truncated", _truncated.load(std::memory_order_relaxed));
    ew.EndObject();
    ew.EndObject();
    EnqueueLine(ew.Take());

    {
        std::lock_guard<std::mutex> lock(_queueMutex);
        _stopWriter = true;
    }
    _queueCv.notify_all();
    if (_writer.joinable())
        _writer.join();

    char const* finalStatus = _writerIoFailed.load(std::memory_order_acquire) ? "aborted" : "complete";
    std::string sumErr;
    if (!WriteSummaryFile(finalStatus, endReason, true, sumErr))
        LOG_ERROR("module", "mod-guild-adventure: RunTrace failed to write final summary '{}': {}",
            _summaryPath.string(), sumErr);

    _lastRun = LastRunSnapshot{
        true,
        _runId,
        finalStatus,
        endReason,
        _tracePath.string(),
        _summaryPath.string(),
        endT,
        _frames.load(std::memory_order_relaxed),
        _actions.load(std::memory_order_relaxed),
        _events.load(std::memory_order_relaxed),
        _deaths.load(std::memory_order_relaxed),
        _loops.load(std::memory_order_relaxed),
        _bytesWritten.load(std::memory_order_relaxed),
        _dropped.load(std::memory_order_relaxed),
        sumErr
    };

    outMessage = Acore::StringFormat(
        "Trace '{}' stopped ({}, {:.1f} s): {} frames, {} actions, {} events, {} deaths, {} loops, {:.1f} KiB ({} dropped) -> {}",
        _runId, endReason, double(endT) / 1000.0, _lastRun.frames, _lastRun.actions, _lastRun.events,
        _lastRun.deaths, _lastRun.loops, double(_lastRun.bytes) / 1024.0, _lastRun.dropped, _lastRun.tracePath);
    LOG_INFO("module", "mod-guild-adventure: {}", outMessage);
    return true;
}

std::vector<std::string> RunTrace::DescribeStatus() const
{
    std::vector<std::string> lines;
    if (_active.load(std::memory_order_acquire))
    {
        double const sec = double(ElapsedMs()) / 1000.0;
        lines.push_back(Acore::StringFormat("RunTrace: ACTIVE '{}' (scope={} '{}', requester={}, driver={}, {:.1f} s)",
            _runId, ToString(_scopeKind), _scopeName, _requester, _driver, sec));
        lines.push_back(Acore::StringFormat("  Counters: {} frames, {} actions, {} events, {} party, {} mobs, {} deaths, {} loops, {:.1f} KiB ({} dropped)",
            _frames.load(std::memory_order_relaxed), _actions.load(std::memory_order_relaxed),
            _events.load(std::memory_order_relaxed), _partyCount.load(std::memory_order_relaxed),
            _mobCount.load(std::memory_order_relaxed), _deaths.load(std::memory_order_relaxed),
            _loops.load(std::memory_order_relaxed), double(_bytesWritten.load(std::memory_order_relaxed)) / 1024.0,
            _dropped.load(std::memory_order_relaxed)));
        lines.push_back(Acore::StringFormat("  File: {}", _tracePath.string()));
        return lines;
    }

    lines.push_back(Acore::StringFormat("RunTrace: IDLE (dir={}, interval={} ms, max={} MiB)",
        ResolveTraceDir().string(), GetSettings().runTraceIntervalMs, GetSettings().runTraceMaxFileMb));
    if (_lastRun.has)
    {
        lines.push_back(Acore::StringFormat("  Last run '{}': {} ({}, {:.1f} s) — {} frames, {} actions, {} events, {} deaths, {} loops, {:.1f} KiB ({} dropped)",
            _lastRun.runId, _lastRun.status, _lastRun.endReason, double(_lastRun.durationMs) / 1000.0,
            _lastRun.frames, _lastRun.actions, _lastRun.events, _lastRun.deaths, _lastRun.loops,
            double(_lastRun.bytes) / 1024.0, _lastRun.dropped));
        lines.push_back(Acore::StringFormat("  Last file: {}", _lastRun.tracePath));
        if (!_lastRun.summaryError.empty())
            lines.push_back(Acore::StringFormat("  Summary write warning: {}", _lastRun.summaryError));
    }
    return lines;
}

std::string RunTrace::BuildStatusJson() const
{
    JsonWriter w(512);
    w.BeginObject();
    bool const active = _active.load(std::memory_order_acquire);
    w.FieldBool("active", active);
    w.FieldString("dir", ResolveTraceDir().string());
    w.FieldUInt("interval_ms", GetSettings().runTraceIntervalMs);
    w.FieldUInt("max_file_mb", GetSettings().runTraceMaxFileMb);
    if (active)
    {
        w.FieldString("run", _runId);
        w.FieldString("scope", ToString(_scopeKind));
        w.FieldString("scope_name", _scopeName);
        w.FieldString("requester", _requester);
        w.FieldString("driver", _driver);
        w.FieldUInt("duration_ms", ElapsedMs());
        w.FieldString("trace_path", _tracePath.string());
        w.FieldString("summary_path", _summaryPath.string());
        w.Key("counters");
        w.BeginObject();
        w.FieldUInt("frames", _frames.load(std::memory_order_relaxed));
        w.FieldUInt("events", _events.load(std::memory_order_relaxed));
        w.FieldUInt("actions", _actions.load(std::memory_order_relaxed));
        w.FieldUInt("party", _partyCount.load(std::memory_order_relaxed));
        w.FieldUInt("mobs", _mobCount.load(std::memory_order_relaxed));
        w.FieldUInt("deaths", _deaths.load(std::memory_order_relaxed));
        w.FieldUInt("loops", _loops.load(std::memory_order_relaxed));
        w.FieldUInt("records", _recordsWritten.load(std::memory_order_relaxed));
        w.FieldUInt("bytes", _bytesWritten.load(std::memory_order_relaxed));
        w.FieldUInt("dropped", _dropped.load(std::memory_order_relaxed));
        w.FieldBool("truncated", _truncated.load(std::memory_order_relaxed));
        w.EndObject();
    }
    else if (_lastRun.has)
    {
        w.Key("last_run");
        w.BeginObject();
        w.FieldString("run", _lastRun.runId);
        w.FieldString("status", _lastRun.status);
        w.FieldString("end_reason", _lastRun.endReason);
        w.FieldUInt("duration_ms", _lastRun.durationMs);
        w.FieldString("trace_path", _lastRun.tracePath);
        w.FieldString("summary_path", _lastRun.summaryPath);
        w.FieldUInt("frames", _lastRun.frames);
        w.FieldUInt("actions", _lastRun.actions);
        w.FieldUInt("events", _lastRun.events);
        w.FieldUInt("deaths", _lastRun.deaths);
        w.FieldUInt("loops", _lastRun.loops);
        w.FieldUInt("bytes", _lastRun.bytes);
        w.FieldUInt("dropped", _lastRun.dropped);
        w.EndObject();
    }
    w.EndObject();
    return w.Take();
}
