/*
 * BugReportService implementation. See BugReportService.h and BugReportArchive.h.
 */

#include "BugReportService.h"
#include "BugReportArchive.h"
#include "BotSettings.h"
#include "BotTelemetry.h"
#include "ControlSwapService.h"
#include "CraftOrders.h"
#include "DungeonRoles.h"
#include "Dungeons.h"
#include "FightProfiles.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "JsonUtil.h"
#include "OrderService.h"
#include "PathProbe.h"
#include "PerkService.h"
#include "ProgressionService.h"
#include "Readiness.h"
#include "RosterService.h"
#include "ShoppingList.h"
#include "SpecService.h"
#include "Squads.h"
#include "StorageService.h"

#include "CharacterCache.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GitRevision.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "StringFormat.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
using namespace GuildAdventure;

namespace
{
    constexpr char const* ModuleVersionStr = "0.2.0";
    constexpr std::size_t MaxLogBytesGuildAdventure = 6 * 1024 * 1024;
    constexpr std::size_t MaxLogBytesServer = 4 * 1024 * 1024;
    constexpr std::size_t MaxLogBytesErrors = 2 * 1024 * 1024;
    constexpr std::size_t MaxLogBytesPlayerbots = 2 * 1024 * 1024;
    constexpr std::size_t MaxGroupBlackboxes = 8;

    bool IsLocalAddress(std::string const& addr)
    {
        return addr == "127.0.0.1" || addr == "::1" || addr == "::ffff:127.0.0.1" || addr == "localhost";
    }

    std::string LookupAreaName(uint32 id)
    {
        if (AreaTableEntry const* ae = id ? sAreaTableStore.LookupEntry(id) : nullptr)
            if (ae->area_name[0] && ae->area_name[0][0])
                return ae->area_name[0];
        return "";
    }

    std::string FormatTeleportCmd(uint32 mapId, float x, float y, float z)
    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), ".go xyz %.2f %.2f %.2f %u", x, y, z, mapId);
        return buf;
    }

    bool ValidDateYmd(std::string_view s)
    {
        if (s.size() != 10 || s[4] != '-' || s[7] != '-')
            return false;
        for (std::size_t i = 0; i < 10; ++i)
        {
            if (i == 4 || i == 7)
                continue;
            if (s[i] < '0' || s[i] > '9')
                return false;
        }
        return true;
    }

    // Converts local "YYYY-MM-DD" + [startSec, endSec] to Unix epoch range.
    std::pair<int64, int64> DateWindowToEpochs(std::string_view dateYmd, int startSec, int endSec)
    {
        if (!ValidDateYmd(dateYmd))
        {
            int64 const now = static_cast<int64>(std::time(nullptr));
            return { now - 86400, now };
        }
        std::tm t{};
        t.tm_year = std::stoi(std::string(dateYmd.substr(0, 4))) - 1900;
        t.tm_mon = std::stoi(std::string(dateYmd.substr(5, 2))) - 1;
        t.tm_mday = std::stoi(std::string(dateYmd.substr(8, 2)));
        t.tm_hour = 0;
        t.tm_min = 0;
        t.tm_sec = 0;
        t.tm_isdst = -1;
        std::time_t const dayStart = std::mktime(&t);
        if (dayStart <= 0)
        {
            int64 const now = static_cast<int64>(std::time(nullptr));
            return { now - 86400, now };
        }
        return { static_cast<int64>(dayStart) + startSec, static_cast<int64>(dayStart) + endSec };
    }

    std::string QueryDbHistoryJson(uint32 ownerAccount, int64 fromEpoch, int64 toEpoch, uint64 selectedIncidentId,
        std::string& outSelectedIncidentSummary)
    {
        JsonWriter w(4096);
        w.BeginObject();
        w.FieldInt("fromEpoch", fromEpoch);
        w.FieldInt("toEpoch", toEpoch);

        // Selected historical blackbox (if the user picked a specific incident).
        if (selectedIncidentId > 0)
        {
            if (QueryResult res = CharacterDatabase.Query(
                "SELECT id, guid, bot_name, bot_level, kind, auto_tag, map_id, zone_id, zone_name, "
                "pos_x, pos_y, pos_z, killer_entry, killer_name, summary, created_at, blackbox_json "
                "FROM ga_bot_incident WHERE id = {} AND guild_owner = {} LIMIT 1",
                selectedIncidentId, ownerAccount))
            {
                Field* f = res->Fetch();
                w.Key("selectedIncident");
                w.BeginObject();
                w.FieldUInt("id", f[0].Get<uint64>());
                w.FieldUInt("guid", f[1].Get<uint32>());
                std::string const botName = f[2].Get<std::string>();
                uint8 const lvl = f[3].Get<uint8>();
                std::string const kind = f[4].Get<std::string>();
                std::string const tag = f[5].Get<std::string>();
                uint32 const mapId = f[6].Get<uint32>();
                std::string const zoneName = f[8].Get<std::string>();
                float const x = f[9].Get<float>();
                float const y = f[10].Get<float>();
                float const z = f[11].Get<float>();
                std::string const summary = f[14].Get<std::string>();
                int64 const ts = f[15].Get<int64>();
                w.FieldString("botName", botName);
                w.FieldUInt("level", lvl);
                w.FieldString("kind", kind);
                w.FieldString("autoTag", tag);
                w.FieldUInt("map", mapId);
                w.FieldUInt("zoneId", f[7].Get<uint32>());
                w.FieldString("zoneName", zoneName);
                w.FieldDouble("x", x);
                w.FieldDouble("y", y);
                w.FieldDouble("z", z);
                w.FieldString("teleportCmd", FormatTeleportCmd(mapId, x, y, z));
                w.FieldUInt("killerEntry", f[12].Get<uint32>());
                w.FieldString("killerName", f[13].Get<std::string>());
                w.FieldString("summary", summary);
                w.FieldInt("createdAt", ts);
                w.FieldString("createdAtLocal", BugArchive::FormatLocalDateTime(static_cast<std::time_t>(ts)));
                std::string const bb = f[16].Get<std::string>();
                if (!bb.empty() && bb.front() == '{')
                    w.FieldRaw("blackbox", bb);
                w.EndObject();

                outSelectedIncidentSummary = Acore::StringFormat("#{} {} {} (lv{} in {}, {}): {} [{}]",
                    selectedIncidentId, BugArchive::FormatLocalDateTime(static_cast<std::time_t>(ts)),
                    botName, uint32(lvl), zoneName, tag.empty() ? kind : tag, summary,
                    FormatTeleportCmd(mapId, x, y, z));
            }
        }

        // Incidents within time window (up to 25).
        w.Key("incidents");
        w.BeginArray();
        if (QueryResult res = CharacterDatabase.Query(
            "SELECT id, guid, bot_name, bot_level, kind, auto_tag, map_id, zone_id, zone_name, "
            "pos_x, pos_y, pos_z, killer_entry, killer_name, summary, created_at "
            "FROM ga_bot_incident WHERE guild_owner = {} AND created_at BETWEEN {} AND {} "
            "ORDER BY created_at DESC LIMIT 25",
            ownerAccount, fromEpoch, toEpoch))
        {
            do
            {
                Field* f = res->Fetch();
                int64 const ts = f[15].Get<int64>();
                w.BeginObject();
                w.FieldUInt("id", f[0].Get<uint64>());
                w.FieldUInt("guid", f[1].Get<uint32>());
                w.FieldString("botName", f[2].Get<std::string>());
                w.FieldUInt("level", f[3].Get<uint8>());
                w.FieldString("kind", f[4].Get<std::string>());
                w.FieldString("autoTag", f[5].Get<std::string>());
                w.FieldUInt("map", f[6].Get<uint32>());
                w.FieldUInt("zoneId", f[7].Get<uint32>());
                w.FieldString("zoneName", f[8].Get<std::string>());
                w.FieldDouble("x", f[9].Get<float>());
                w.FieldDouble("y", f[10].Get<float>());
                w.FieldDouble("z", f[11].Get<float>());
                w.FieldUInt("killerEntry", f[12].Get<uint32>());
                w.FieldString("killerName", f[13].Get<std::string>());
                w.FieldString("summary", f[14].Get<std::string>());
                w.FieldInt("createdAt", ts);
                w.FieldString("createdAtLocal", BugArchive::FormatLocalDateTime(static_cast<std::time_t>(ts)));
                w.EndObject();
            } while (res->NextRow());
        }
        w.EndArray();

        // Guild events within time window (up to 100).
        w.Key("events");
        w.BeginArray();
        if (QueryResult res = CharacterDatabase.Query(
            "SELECT id, bot_guid, event_type, message, level, zone_id, points, created_at "
            "FROM ga_event_log WHERE owner_account = {} AND created_at BETWEEN {} AND {} "
            "ORDER BY id DESC LIMIT 100",
            ownerAccount, fromEpoch, toEpoch))
        {
            do
            {
                Field* f = res->Fetch();
                uint32 const ts = f[7].Get<uint32>();
                w.BeginObject();
                w.FieldUInt("id", f[0].Get<uint32>());
                w.FieldUInt("botGuid", f[1].Get<uint32>());
                w.FieldString("type", f[2].Get<std::string>());
                w.FieldString("message", f[3].Get<std::string>());
                w.FieldUInt("level", f[4].Get<uint8>());
                w.FieldUInt("zoneId", f[5].Get<uint32>());
                w.FieldInt("points", f[6].Get<int32>());
                w.FieldUInt("createdAt", ts);
                w.FieldString("createdAtLocal", BugArchive::FormatLocalDateTime(static_cast<std::time_t>(ts)));
                w.EndObject();
            } while (res->NextRow());
        }
        w.EndArray();

        w.EndObject();
        return w.Take();
    }

    std::vector<BugIncidentItem> QueryRecentIncidentList(uint32 ownerAccount)
    {
        std::vector<BugIncidentItem> out;
        int64 const cutoff = static_cast<int64>(std::time(nullptr)) - int64(14) * int64(DAY);
        if (QueryResult res = CharacterDatabase.Query(
            "SELECT id, created_at, guid, bot_name, kind, auto_tag, zone_name, summary "
            "FROM ga_bot_incident WHERE guild_owner = {} AND created_at >= {} "
            "ORDER BY created_at DESC LIMIT 40",
            ownerAccount, cutoff))
        {
            do
            {
                Field* f = res->Fetch();
                BugIncidentItem item;
                item.id = f[0].Get<uint64>();
                item.createdAt = f[1].Get<int64>();
                item.guid = f[2].Get<uint32>();
                item.botName = f[3].Get<std::string>();
                item.kind = f[4].Get<std::string>();
                item.autoTag = f[5].Get<std::string>();
                item.zoneName = f[6].Get<std::string>();
                item.summary = f[7].Get<std::string>();
                out.push_back(std::move(item));
            } while (res->NextRow());
        }
        return out;
    }

    void WriteNonDefaultBotSettings(JsonWriter& w, uint32 ownerAccount, ObjectGuid character)
    {
        w.BeginObject();
        SettingValues const values = character.IsEmpty()
            ? sBotSettings.GuildValues(ownerAccount)
            : sBotSettings.CharacterValues(character);
        for (auto const& [id, val] : values)
        {
            if (SettingDef const* def = sBotSettings.Find(uint32(id)))
            {
                if (val != BotSettings::Default(*def))
                    w.FieldString(def->key, BotSettings::Format(*def, val));
            }
        }
        w.EndObject();
    }

    void WriteStringLinesArray(JsonWriter& w, std::vector<std::string> const& lines)
    {
        w.BeginArray();
        for (std::string const& l : lines)
            w.String(l);
        w.EndArray();
    }

    void WriteSplitLinesArray(JsonWriter& w, std::string_view text)
    {
        w.BeginArray();
        std::size_t pos = 0;
        while (pos < text.size())
        {
            std::size_t const nl = text.find('\n', pos);
            std::string_view const line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
            if (!line.empty())
                w.String(BugArchive::RedactSensitive(line));
            if (nl == std::string_view::npos)
                break;
            pos = nl + 1;
        }
        w.EndArray();
    }

    std::string BuildSummaryMarkdown(
        std::string const& reportId,
        std::time_t createdAt,
        BugReportSubmission const& sub,
        std::string const& summaryLocationLine,
        std::string const& teleportCmd,
        std::string const& summaryBotLine,
        std::string const& summaryTargetLine,
        std::string const& summaryDungeonLine,
        std::string const& selectedIncidentSummary,
        std::string const& attachedScreenshotFile,
        std::vector<std::pair<std::string, BugArchive::LogSliceResult>> const& logSlices)
    {
        std::ostringstream md;
        md << "# Guild Adventure Bug Report — " << reportId << "\n\n";
        md << "- **Created:** " << BugArchive::FormatLocalDateTime(createdAt) << "\n";
        md << "- **Category:** `" << sub.category << "` / `" << sub.subcategory << "`\n";
        md << "- **Timing:** `" << sub.timing << "`";
        if (sub.timing == "past")
        {
            md << " (Date: `" << sub.targetDay << "`";
            if (!sub.timeSlot.empty())
                md << ", Window: `" << sub.timeSlot << "`";
            md << ")";
        }
        else
            md << " (Live snapshot + last " << GetSettings().bugReportRecentMinutes << " min logs)";
        md << "\n";
        if (!sub.frequency.empty())
            md << "- **Frequency:** `" << sub.frequency << "`\n";
        if (!sub.tags.empty())
            md << "- **Tags:** `" << sub.tags << "`\n";
        md << "- **Server:** Guild Adventure `v" << ModuleVersionStr << "` (core `"
           << GitRevision::GetHash() << "` " << GitRevision::GetBranch() << ")\n";
        if (!sub.clientBuild.empty())
            md << "- **Client:** `" << BugArchive::RedactSensitive(sub.clientBuild) << "`\n";
        if (!attachedScreenshotFile.empty())
            md << "- **Screenshot:** attached in archive as `" << attachedScreenshotFile << "`\n";
        else if (sub.includeScreenshot && !sub.screenshotNote.empty())
            md << "- **Screenshot:** " << BugArchive::RedactSensitive(sub.screenshotNote) << "\n";

        md << "\n## Player Description\n\n";
        md << (sub.description.empty() ? "_(empty)_" : BugArchive::RedactSensitive(sub.description)) << "\n";

        if (!sub.expected.empty())
        {
            md << "\n### Expected Behavior\n\n";
            md << BugArchive::RedactSensitive(sub.expected) << "\n";
        }

        md << "\n## Quick Triage Context\n\n";
        if (!summaryLocationLine.empty())
            md << "- **Location:** " << summaryLocationLine << "\n";
        if (!teleportCmd.empty())
            md << "- **Teleport:** `" << teleportCmd << "`\n";
        if (!summaryBotLine.empty())
            md << "- **Affected Bot:** " << summaryBotLine << "\n";
        if (!summaryTargetLine.empty())
            md << "- **Target:** " << summaryTargetLine << "\n";
        if (!summaryDungeonLine.empty())
            md << "- **Active Dungeon Run:** " << summaryDungeonLine << "\n";
        if (sub.questId > 0)
            md << "- **Selected Quest ID:** `" << sub.questId << "`\n";
        if (sub.itemEntry > 0)
            md << "- **Selected Item Entry:** `" << sub.itemEntry << "`\n";
        if (sub.dungeonId > 0)
            md << "- **Selected Dungeon ID:** `" << sub.dungeonId << "`\n";
        if (!selectedIncidentSummary.empty())
            md << "- **Selected Historical Incident:** " << selectedIncidentSummary << "\n";
        if (!sub.clientUi.empty())
            md << "- **Client UI:** `" << BugArchive::RedactSensitive(sub.clientUi) << "`\n";

        if (!sub.clientLuaErrors.empty())
        {
            md << "\n## Captured Lua Errors\n\n```\n" << BugArchive::RedactSensitive(sub.clientLuaErrors) << "\n```\n";
        }

        md << "\n## Attached Files\n\n";
        md << "- `report.json` — full structured telemetry (blackbox, planner, gear, talents, fight profile, path probe, guild settings, DB history)\n";
        if (!attachedScreenshotFile.empty())
            md << "- `" << attachedScreenshotFile << "` — automatic screenshot captured when opening the bug reporter\n";
        for (auto const& [name, slice] : logSlices)
        {
            md << "- `logs/" << name << "` — " << slice.linesIncluded << " lines";
            if (slice.truncated)
                md << " (trimmed, " << slice.linesDropped << " lower-priority lines omitted)";
            md << "\n";
        }
        return md.str();
    }
}

BugReportService& BugReportService::Instance()
{
    static BugReportService instance;
    return instance;
}

fs::path BugReportService::ResolveLogsDir()
{
    std::string cfg = sConfigMgr->GetOption<std::string>("LogsDir", "");
    if (cfg.empty())
        return fs::current_path() / "logs";
    fs::path p(cfg);
    return p.is_absolute() ? p : (fs::current_path() / p);
}

fs::path BugReportService::ResolveReportsDir()
{
    std::string const custom = GetSettings().bugReportDir;
    if (!custom.empty())
    {
        fs::path p(custom);
        return p.is_absolute() ? p : (fs::current_path() / p);
    }

    fs::path logsDir = ResolveLogsDir().lexically_normal();
    // Strip trailing empty path component if LogsDir ended with a slash.
    if (logsDir.filename().empty() && logsDir.has_parent_path())
        logsDir = logsDir.parent_path();

    std::string leaf = logsDir.filename().string();
    std::transform(leaf.begin(), leaf.end(), leaf.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (leaf == "logs" && logsDir.has_parent_path())
        return logsDir.parent_path() / "bugreports";
    return logsDir / "bugreports";
}

fs::path BugReportService::ResolveScreenshotsDir()
{
    std::string const custom = GetSettings().bugReportScreenshotsDir;
    if (custom.empty())
        return {};
    fs::path p(custom);
    return (p.is_absolute() ? p : (fs::current_path() / p)).lexically_normal();
}

void BugReportService::DiscardScreenshot(uint32 /*accountId*/, Player* player, int64 takenAtEpoch)
{
    if (takenAtEpoch <= 0 || !player || !player->GetSession())
        return;
    if (!IsLocalAddress(player->GetSession()->GetRemoteAddress()))
        return;
    fs::path const shotsDir = ResolveScreenshotsDir();
    if (shotsDir.empty())
        return;

    auto doneFlag = std::make_shared<std::atomic<bool>>(false);
    std::thread worker([shotsDir, takenAtEpoch, doneFlag]()
    {
        try
        {
            if (BugArchive::DeleteRecentScreenshot(shotsDir, static_cast<std::time_t>(takenAtEpoch)))
                LOG_INFO("module", "mod-guild-adventure: discarded unchecked bug-report screenshot in {}", shotsDir.string());
        }
        catch (...)
        {
        }
        doneFlag->store(true, std::memory_order_release);
    });
    _workers.push_back(WorkerSlot{ std::move(worker), std::move(doneFlag) });
}

void BugReportService::PostToWorld(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lock(_worldQueueLock);
    _worldQueue.push_back(std::move(fn));
}

void BugReportService::ReapFinishedWorkers()
{
    for (auto it = _workers.begin(); it != _workers.end();)
    {
        if (it->done && it->done->load(std::memory_order_acquire))
        {
            if (it->thread.joinable())
                it->thread.join();
            it = _workers.erase(it);
        }
        else
            ++it;
    }
}

void BugReportService::Update()
{
    std::deque<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lock(_worldQueueLock);
        batch.swap(_worldQueue);
    }
    for (auto& fn : batch)
    {
        try
        {
            fn();
        }
        catch (std::exception const& ex)
        {
            LOG_ERROR("module", "mod-guild-adventure: BugReportService world callback failed: {}", ex.what());
        }
    }
    ReapFinishedWorkers();

    // Expire snapshots older than 30 minutes to keep memory tidy.
    std::time_t const now = std::time(nullptr);
    for (auto it = _snapshots.begin(); it != _snapshots.end();)
    {
        if (now - it->second.capturedAt > 1800)
            it = _snapshots.erase(it);
        else
            ++it;
    }
}

void BugReportService::Shutdown()
{
    for (WorkerSlot& slot : _workers)
        if (slot.thread.joinable())
            slot.thread.join();
    _workers.clear();
    std::lock_guard<std::mutex> lock(_worldQueueLock);
    _worldQueue.clear();
}

std::string BugReportService::BuildBotDeepJson(AdventureGuild& guild, ObjectGuid botGuid, bool includePathProbe) const
{
    GuildBot const* bot = guild.FindMember(botGuid);
    Player* player = ObjectAccessor::FindConnectedPlayer(botGuid);
    if (player && (!player->IsInWorld() || player->IsDuringRemoveFromWorld()))
        player = nullptr;
    BotRuntime const* rt = sOrderService.GetRuntime(botGuid);

    JsonWriter w(8192);
    w.BeginObject();
    w.FieldUInt("guid", botGuid.GetCounter());
    w.FieldBool("isLeader", botGuid == guild.leader);
    w.FieldBool("online", player != nullptr);
    if (bot)
    {
        w.FieldString("name", bot->name);
        w.FieldUInt("class", bot->classId);
        w.FieldUInt("race", bot->race);
        w.FieldString("state", player ? (sGuildBotHolder.IsAIDriven(botGuid) ? "active" : "controlled") : "offline");
        w.FieldBool("watched", sGuildBotHolder.IsWatched(botGuid));
        w.FieldString("order", ToToken(bot->order.type));
        w.FieldUInt("orderZone", bot->order.zoneId);
        w.FieldBool("autoAdvance", bot->autoAdvance);
        w.FieldUInt("farmTarget", bot->order.farmTarget);
        w.FieldUInt("orderTimeoutMin", bot->order.timeoutMin);

        w.Key("orderQueue");
        w.BeginArray();
        for (BotOrder const& step : bot->orderQueue)
        {
            w.BeginObject();
            w.FieldString("order", ToToken(step.type));
            w.FieldUInt("zone", step.zoneId);
            w.FieldUInt("farmTarget", step.farmTarget);
            w.FieldUInt("timeoutMin", step.timeoutMin);
            w.EndObject();
        }
        w.EndArray();

        w.Key("questBlocks");
        w.BeginArray();
        for (auto const& [qid, qb] : bot->questBlocks)
        {
            w.BeginObject();
            w.FieldUInt("questId", qid);
            w.FieldUInt("failures", qb.failures);
            w.FieldBool("blocked", qb.blocked);
            w.FieldString("reason", qb.reason);
            w.EndObject();
        }
        w.EndArray();
    }

    // Non-default per-bot behaviour settings
    w.Key("settingsOverrides");
    WriteNonDefaultBotSettings(w, guild.ownerAccount, botGuid);

    // Talent template + dungeon role
    {
        uint8 const cls = player ? player->getClass() : (bot ? bot->classId : 0);
        SpecTemplate const* spec = cls ? sSpecService.GetEffective(botGuid, cls) : nullptr;
        w.FieldString("specTemplate", spec ? spec->name : "");
        w.FieldString("talents", player ? SpecService::CurrentSummary(player) : "");
        w.FieldString("dungeonRole", ToToken(sRoleService.GetRole(botGuid)));
        w.FieldBool("dungeonSetOn", sRoleService.IsDungeonSetOn(botGuid));
        w.FieldUInt("squadLeader", sSquadService.GetLeader(botGuid).GetCounter());
    }

    // Planner Describe & DescribeNext lines
    w.Key("planDescribe");
    WriteStringLinesArray(w, sOrderService.Describe(botGuid));
    w.Key("planNext");
    w.BeginArray();
    for (auto const& [kind, text] : sOrderService.DescribeNext(botGuid))
    {
        w.BeginObject();
        w.FieldString("kind", kind);
        w.FieldString("text", text);
        w.EndObject();
    }
    w.EndArray();

    if (player)
    {
        w.FieldString("teleportCmd", FormatTeleportCmd(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ()));
        w.FieldUInt("instanceId", player->GetInstanceId());
        w.FieldUInt("phaseMask", player->GetPhaseMask());

        // Full 90-second BotTelemetry black box
        w.FieldRaw("blackbox", sBotTelemetry.BuildBlackboxJson(player, rt, "bug_report", "", nullptr));

        // Active fight profile summary
        w.Key("fightProfile");
        WriteStringLinesArray(w, FightProfiles::DescribeBot(player));

        // Active quest log with objective counts
        w.Key("questLog");
        w.BeginArray();
        for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const qid = player->GetQuestSlotQuestId(slot);
            if (!qid)
                continue;
            Quest const* q = sObjectMgr->GetQuestTemplate(qid);
            auto const& qMap = player->getQuestStatusMap();
            auto qit = qMap.find(qid);
            w.BeginObject();
            w.FieldUInt("id", qid);
            w.FieldString("title", q ? q->GetTitle() : "");
            w.FieldUInt("status", qit != qMap.end() ? uint32(qit->second.Status) : 0u);
            if (q && qit != qMap.end())
            {
                w.Key("objectives");
                w.BeginArray();
                for (int i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                {
                    if (q->RequiredNpcOrGo[i] != 0 && q->RequiredNpcOrGoCount[i] > 0)
                    {
                        w.BeginObject();
                        w.FieldInt("npcOrGo", q->RequiredNpcOrGo[i]);
                        w.FieldUInt("have", qit->second.CreatureOrGOCount[i]);
                        w.FieldUInt("need", q->RequiredNpcOrGoCount[i]);
                        w.EndObject();
                    }
                }
                for (int i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                {
                    if (q->RequiredItemId[i] != 0 && q->RequiredItemCount[i] > 0)
                    {
                        w.BeginObject();
                        w.FieldUInt("itemId", q->RequiredItemId[i]);
                        w.FieldUInt("have", player->GetItemCount(q->RequiredItemId[i]));
                        w.FieldUInt("need", q->RequiredItemCount[i]);
                        w.EndObject();
                    }
                }
                w.EndArray();
            }
            w.EndObject();
        }
        w.EndArray();

        // Equipped gear
        w.Key("equipment");
        w.BeginArray();
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it)
                continue;
            ItemTemplate const* proto = it->GetTemplate();
            if (!proto)
                continue;
            uint32 const maxD = it->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            uint32 const curD = it->GetUInt32Value(ITEM_FIELD_DURABILITY);
            w.BeginObject();
            w.FieldUInt("slot", slot);
            w.FieldUInt("entry", proto->ItemId);
            w.FieldString("name", proto->Name1);
            w.FieldUInt("iLvl", proto->ItemLevel);
            w.FieldUInt("quality", proto->Quality);
            if (maxD > 0)
                w.FieldUInt("durPct", (curD * 100) / maxD);
            w.EndObject();
        }
        w.EndArray();

        // Ground height & PathProbe check when bot has an active route waypoint
        if (includePathProbe && player->GetMap())
        {
            w.Key("navCheck");
            w.BeginObject();
            float const px = player->GetPositionX();
            float const py = player->GetPositionY();
            float const pz = player->GetPositionZ();
            float const groundZ = player->GetMap()->GetHeight(player->GetPhaseMask(), px, py, pz + 2.0f, true, 50.0f);
            w.FieldDouble("posZ", pz);
            w.FieldDouble("groundZ", std::isfinite(groundZ) ? double(groundZ) : 0.0);
            w.FieldDouble("zAboveGround", std::isfinite(groundZ) ? double(pz - groundZ) : 0.0);
            if (rt && rt->task.route.found && rt->task.routeIndex < rt->task.route.points.size() &&
                rt->task.route.mapId == player->GetMapId())
            {
                RoutePoint const& wp = rt->task.route.points[rt->task.routeIndex];
                PathReport const pr = ProbePath(player, px, py, pz, wp.x, wp.y, wp.z);
                w.Key("nextWaypointProbe");
                w.BeginObject();
                w.FieldDouble("destX", wp.x);
                w.FieldDouble("destY", wp.y);
                w.FieldDouble("destZ", wp.z);
                w.FieldBool("valid", pr.valid);
                w.FieldString("pathType", DescribePathType(pr.type));
                w.FieldUInt("points", uint32(pr.points));
                w.FieldDouble("length", pr.length);
                w.FieldDouble("straight", pr.straight);
                w.FieldDouble("offGround", pr.offGround);
                w.FieldDouble("throughSolid", pr.throughSolid);
                w.FieldBool("leavesGround", pr.LeavesTheGround());
                w.FieldBool("straightLine", pr.straightLine);
                w.EndObject();
            }
            w.EndObject();
        }
    }

    w.EndObject();
    return w.Take();
}

std::string BugReportService::BuildSubjectDetailsJson(AdventureGuild& guild, Player* player, BugReportSubmission const& sub) const
{
    JsonWriter w(2048);
    w.BeginObject();

    if (sub.questId > 0)
    {
        w.Key("quest");
        w.BeginObject();
        w.FieldUInt("id", sub.questId);
        if (Quest const* q = sObjectMgr->GetQuestTemplate(sub.questId))
        {
            w.FieldString("title", q->GetTitle());
            w.FieldUInt("minLevel", q->GetMinLevel());
            w.FieldInt("questLevel", q->GetQuestLevel());
            w.FieldUInt("type", q->GetType());
            w.FieldInt("zoneOrSort", q->GetZoneOrSort());
            w.FieldUInt("flags", q->GetFlags());
        }
        else
            w.FieldBool("notFound", true);
        w.EndObject();
    }

    if (sub.itemEntry > 0)
    {
        w.Key("item");
        w.BeginObject();
        w.FieldUInt("entry", sub.itemEntry);
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(sub.itemEntry))
        {
            w.FieldString("name", proto->Name1);
            w.FieldUInt("class", proto->Class);
            w.FieldUInt("subClass", proto->SubClass);
            w.FieldUInt("quality", proto->Quality);
            w.FieldUInt("iLvl", proto->ItemLevel);
            w.FieldUInt("reqLevel", proto->RequiredLevel);
            w.FieldUInt("displayId", proto->DisplayInfoID);
            w.FieldUInt("inventoryType", proto->InventoryType);
            w.FieldUInt("bonding", proto->Bonding);
            w.FieldUInt("sellPrice", proto->SellPrice);
            w.FieldUInt("storageCount", sStorageService.GetStoredOfEntry(guild.ownerAccount, sub.itemEntry));
            if (char const* ref = StorageService::RefuseReason(proto))
                w.FieldString("storageRefuseReason", ref);
        }
        else
            w.FieldBool("notFound", true);
        w.EndObject();
    }

    if (sub.dungeonId > 0)
    {
        w.Key("dungeon");
        w.BeginObject();
        w.FieldUInt("id", sub.dungeonId);
        if (DungeonPlan const* plan = sDungeons.GetPlan(sub.dungeonId))
        {
            w.FieldString("name", plan->name);
            w.FieldUInt("map", plan->mapId);
            w.FieldUInt("bossCount", uint32(plan->bosses.size()));
            w.FieldUInt("guildFinished", sOrderService.GetDungeonsFinished(guild, sub.dungeonId));
            std::string need;
            w.FieldBool("unlocked", sOrderService.IsDungeonUnlocked(guild, sub.dungeonId, &need));
            if (!need.empty())
                w.FieldString("needsDungeon", need);
            w.Key("describe");
            WriteStringLinesArray(w, sDungeons.Describe(sub.dungeonId));
        }
        else
            w.FieldBool("notFound", true);
        w.EndObject();
    }

    // If reporting an NPC issue and player currently targets a unit, also refresh live target state.
    if (player && player->IsInWorld())
    {
        if (Unit* target = player->GetSelectedUnit())
        {
            w.Key("liveTargetAtSubmit");
            w.BeginObject();
            w.FieldUInt("entry", target->GetEntry());
            w.FieldString("name", target->GetName());
            w.FieldUInt("level", target->GetLevel());
            w.FieldDouble("hpPct", target->GetHealthPct());
            w.FieldBool("inCombat", target->IsInCombat());
            if (Creature* c = target->ToCreature())
            {
                w.FieldUInt("spawnId", c->GetSpawnId());
                w.FieldBool("evading", c->IsEvadingAttacks());
            }
            w.EndObject();
        }
    }

    w.EndObject();
    return w.Take();
}

BugReportService::FrozenSnapshot BugReportService::BuildWorldSnapshot(
    uint32 accountId, Player* player, AdventureGuild& guild,
    BugClientSnapshotMeta const* clientMeta, uint32 overrideBotGuid) const
{
    FrozenSnapshot snap;
    snap.capturedAt = std::time(nullptr);
    snap.accountId = accountId;
    if (player && player->GetSession())
        snap.isLocalhost = IsLocalAddress(player->GetSession()->GetRemoteAddress());

    // 1. Environment & server rates/settings
    {
        Settings const& cfg = GetSettings();
        JsonWriter w(1024);
        w.BeginObject();
        w.FieldString("moduleVersion", ModuleVersionStr);
        w.FieldInt("protocolVersion", 1);
        w.FieldString("coreGitHash", GitRevision::GetHash());
        w.FieldString("coreGitBranch", GitRevision::GetBranch());
        w.FieldString("coreGitDate", GitRevision::GetDate());
        w.FieldInt("serverUptimeSecs", GameTime::GetUptime().count());
        w.FieldUInt("maxPlayerLevel", sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
        w.Key("rates");
        w.BeginObject();
        w.FieldDouble("xpKill", sConfigMgr->GetOption<float>("Rate.XP.Kill", 1.0f));
        w.FieldDouble("xpQuest", sConfigMgr->GetOption<float>("Rate.XP.Quest", 1.0f));
        w.FieldDouble("dropUncommon", sConfigMgr->GetOption<float>("Rate.Drop.Item.Uncommon", 1.0f));
        w.FieldDouble("dropRare", sConfigMgr->GetOption<float>("Rate.Drop.Item.Rare", 1.0f));
        w.FieldDouble("dropMoney", sConfigMgr->GetOption<float>("Rate.Drop.Money", 1.0f));
        w.FieldDouble("renown", cfg.renownRate);
        w.FieldDouble("balanceDamageMult", cfg.balanceDamageMult);
        w.FieldDouble("balanceHealMult", cfg.balanceHealMult);
        w.EndObject();
        w.Key("flags");
        w.BeginObject();
        w.FieldBool("allFlightPaths", sConfigMgr->GetOption<bool>("AllFlightPaths", false));
        w.FieldBool("instantFlightPaths", sConfigMgr->GetOption<bool>("InstantFlightPaths", false));
        w.FieldInt("preventAfkLogout", sConfigMgr->GetOption<int32>("PreventAFKLogout", 0));
        w.FieldString("swapPath", sConfigMgr->GetOption<std::string>("GuildAdventure.Swap.Path", "relog"));
        w.FieldBool("debug", cfg.debug);
        w.EndObject();
        w.EndObject();
        snap.environmentJson = w.Take();
    }

    // 2. Reporter & selected target
    ObjectGuid selectedGuildMember;
    {
        JsonWriter w(1024);
        w.BeginObject();
        if (player && player->IsInWorld())
        {
            uint32 const mapId = player->GetMapId();
            uint32 const zoneId = player->GetZoneId();
            uint32 const areaId = player->GetAreaId();
            std::string const zoneName = LookupAreaName(zoneId);
            std::string const areaName = LookupAreaName(areaId);
            snap.teleportCmd = FormatTeleportCmd(mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
            snap.summaryLocationLine = Acore::StringFormat("{} / {} (map {}, {:.1f}, {:.1f}, {:.1f})",
                zoneName.empty() ? std::to_string(zoneId) : zoneName,
                areaName.empty() ? std::to_string(areaId) : areaName,
                mapId, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());

            w.FieldUInt("guid", player->GetGUID().GetCounter());
            w.FieldString("name", player->GetName());
            w.FieldUInt("level", player->GetLevel());
            w.FieldUInt("class", player->getClass());
            w.FieldUInt("race", player->getRace());
            w.FieldUInt("map", mapId);
            w.FieldUInt("instanceId", player->GetInstanceId());
            w.FieldUInt("zoneId", zoneId);
            w.FieldString("zoneName", zoneName);
            w.FieldUInt("areaId", areaId);
            w.FieldString("areaName", areaName);
            w.FieldDouble("x", player->GetPositionX());
            w.FieldDouble("y", player->GetPositionY());
            w.FieldDouble("z", player->GetPositionZ());
            w.FieldDouble("yaw", player->GetOrientation());
            w.FieldString("teleportCmd", snap.teleportCmd);
            w.FieldBool("isControllingBot", player->GetGUID() != guild.leader);
            w.FieldBool("isWatching", sGuildBotHolder.IsWatched(player->GetGUID()));
            if (auto phase = sControlSwapService.GetSwapPhase(accountId))
                w.FieldString("swapPhase", ToString(*phase));
            if (clientMeta && !clientMeta->activeTab.empty())
                w.FieldString("activeTab", clientMeta->activeTab);

            // Authoritative server target unit
            if (Unit* target = player->GetSelectedUnit())
            {
                JsonWriter tw(1024);
                tw.BeginObject();
                snap.targetName = target->GetName();
                tw.FieldString("kind", target->IsPlayer() ? "player" : "creature");
                tw.FieldUInt("guidLow", target->GetGUID().GetCounter());
                tw.FieldUInt("entry", target->GetEntry());
                tw.FieldString("name", target->GetName());
                tw.FieldUInt("level", target->GetLevel());
                tw.FieldDouble("hpPct", target->GetHealthPct());
                tw.FieldBool("alive", target->IsAlive());
                tw.FieldBool("inCombat", target->IsInCombat());
                tw.FieldUInt("map", target->GetMapId());
                tw.FieldUInt("instanceId", target->GetInstanceId());
                tw.FieldDouble("x", target->GetPositionX());
                tw.FieldDouble("y", target->GetPositionY());
                tw.FieldDouble("z", target->GetPositionZ());
                tw.FieldDouble("distToReporter", player->GetDistance(target));
                tw.FieldUInt("unitFlags", target->GetUInt32Value(UNIT_FIELD_FLAGS));
                tw.FieldUInt("unitFlags2", target->GetUInt32Value(UNIT_FIELD_FLAGS_2));
                tw.FieldUInt("npcFlags", target->GetUInt32Value(UNIT_NPC_FLAGS));
                if (target->GetMotionMaster())
                    tw.FieldUInt("motionGenType", uint32(target->GetMotionMaster()->GetCurrentMovementGeneratorType()));
                if (target->GetMap())
                {
                    float const gz = target->GetMap()->GetHeight(target->GetPhaseMask(),
                        target->GetPositionX(), target->GetPositionY(), target->GetPositionZ() + 2.0f, true, 50.0f);
                    if (std::isfinite(gz))
                        tw.FieldDouble("groundZ", gz);
                }
                if (Creature* c = target->ToCreature())
                {
                    snap.targetEntry = c->GetEntry();
                    tw.FieldUInt("spawnId", c->GetSpawnId());
                    tw.FieldUInt("rank", c->GetCreatureTemplate() ? c->GetCreatureTemplate()->rank : 0u);
                    tw.FieldBool("evadeMode", c->IsInEvadeMode());
                    tw.FieldBool("evadingAttacks", c->IsEvadingAttacks());
                    float hx = 0.0f, hy = 0.0f, hz = 0.0f, ho = 0.0f;
                    c->GetHomePosition(hx, hy, hz, ho);
                    tw.FieldDouble("homeX", hx);
                    tw.FieldDouble("homeY", hy);
                    tw.FieldDouble("homeZ", hz);
                    snap.summaryTargetLine = Acore::StringFormat("{} (entry {}, spawnId {}, lv{}, HP {:.0f}%{})",
                        c->GetName(), c->GetEntry(), c->GetSpawnId(), uint32(c->GetLevel()), c->GetHealthPct(),
                        c->IsEvadingAttacks() ? ", EVADING" : "");
                }
                else if (Player* tp = target->ToPlayer())
                {
                    if (guild.FindMember(tp->GetGUID()))
                    {
                        selectedGuildMember = tp->GetGUID();
                        snap.targetBotGuid = tp->GetGUID().GetCounter();
                    }
                    snap.summaryTargetLine = Acore::StringFormat("Player {} (lv{}, HP {:.0f}%)",
                        tp->GetName(), uint32(tp->GetLevel()), tp->GetHealthPct());
                }
                tw.EndObject();
                snap.targetEntityJson = tw.Take();
            }
        }
        w.EndObject();
        snap.reporterJson = w.Take();
    }

    // 3. Determine primary bot (explicit override -> targeted guild bot -> controlled/watched bot -> leader)
    ObjectGuid primaryGuid;
    if (overrideBotGuid > 0)
    {
        ObjectGuid const cand = ObjectGuid::Create<HighGuid::Player>(overrideBotGuid);
        if (guild.FindMember(cand))
            primaryGuid = cand;
    }
    if (primaryGuid.IsEmpty() && !selectedGuildMember.IsEmpty())
        primaryGuid = selectedGuildMember;
    if (primaryGuid.IsEmpty() && clientMeta && clientMeta->targetBotGuid > 0)
    {
        ObjectGuid const cand = ObjectGuid::Create<HighGuid::Player>(clientMeta->targetBotGuid);
        if (guild.FindMember(cand))
            primaryGuid = cand;
    }
    if (primaryGuid.IsEmpty() && player && guild.FindMember(player->GetGUID()))
        primaryGuid = player->GetGUID();
    if (primaryGuid.IsEmpty())
        primaryGuid = guild.leader;

    if (!primaryGuid.IsEmpty())
    {
        snap.primaryBotGuid = primaryGuid.GetCounter();
        if (GuildBot const* bot = guild.FindMember(primaryGuid))
            snap.primaryBotName = bot->name;
        else if (Player* bp = ObjectAccessor::FindConnectedPlayer(primaryGuid))
            snap.primaryBotName = bp->GetName();

        snap.primaryBotJson = BuildBotDeepJson(guild, primaryGuid, true);

        std::string const why = sOrderService.GetWhy(primaryGuid);
        Player* bp = ObjectAccessor::FindConnectedPlayer(primaryGuid);
        uint8 const lvl = bp ? bp->GetLevel() : (guild.FindMember(primaryGuid) ? guild.FindMember(primaryGuid)->snapshot.level : 0);
        snap.summaryBotLine = Acore::StringFormat("{} (guid {}, lv{}, why='{}')",
            snap.primaryBotName, snap.primaryBotGuid, uint32(lvl), why);
    }

    // 4. Squad / dungeon group peers + active dungeon runs
    auto const runs = sOrderService.GetDungeonRunStatus(guild);
    std::set<ObjectGuid> groupPeers;
    if (!primaryGuid.IsEmpty())
    {
        ObjectGuid squadLead = sSquadService.GetLeader(primaryGuid);
        if (squadLead.IsEmpty())
            squadLead = primaryGuid;
        if (squadLead != primaryGuid)
            groupPeers.insert(squadLead);
        for (ObjectGuid m : sSquadService.GetMembers(squadLead))
            if (m != primaryGuid)
                groupPeers.insert(m);
    }
    for (OrderService::DungeonRunStatus const& run : runs)
    {
        bool involvesPrimary = (run.leader == primaryGuid);
        for (ObjectGuid m : run.members)
            if (m == primaryGuid)
                involvesPrimary = true;
        if (involvesPrimary || snap.activeDungeonId == 0)
        {
            snap.activeDungeonId = run.dungeon;
            snap.activeDungeonName = run.name;
            snap.summaryDungeonLine = Acore::StringFormat("{} (id {}, phase {}, bosses {}/{}, next='{}', wipes {}, runsLeft {}, why='{}')",
                run.name, run.dungeon, uint32(run.phase), uint32(run.bossesDown), uint32(run.bosses),
                run.nextBoss, uint32(run.wipes), run.runsLeft, run.why);
            if (involvesPrimary)
            {
                if (run.leader != primaryGuid)
                    groupPeers.insert(run.leader);
                for (ObjectGuid m : run.members)
                    if (m != primaryGuid)
                        groupPeers.insert(m);
            }
        }
    }

    {
        JsonWriter gw(4096);
        gw.BeginArray();
        std::size_t count = 0;
        for (ObjectGuid peer : groupPeers)
        {
            if (count >= MaxGroupBlackboxes)
                break;
            gw.RawJson(BuildBotDeepJson(guild, peer, false));
            ++count;
        }
        gw.EndArray();
        snap.groupBotsJson = gw.Take();
    }

    // 5. Guild summary (renown, bank, unlocks, settings overrides, dungeon runs, attention inbox, storage, craft/shop, recent events)
    {
        JsonWriter w(4096);
        w.BeginObject();
        std::string guildName;
        uint64 bankCopper = 0;
        if (Guild* wg = guild.guildId ? sGuildMgr->GetGuildById(guild.guildId) : nullptr)
        {
            guildName = wg->GetName();
            bankCopper = wg->GetTotalBankMoney();
        }
        w.FieldString("name", guildName);
        w.FieldString("faction", guild.team == TEAM_HORDE ? "Horde" : "Alliance");
        w.FieldUInt("renownLevel", guild.renownLevel);
        w.FieldUInt("renownTotal", guild.renownTotal);
        w.FieldUInt("slotsUnlocked", guild.unlockedSlots);
        w.FieldUInt("botsCount", uint32(guild.bots.size()));
        w.FieldUInt("offlineWindowMin", guild.offlineWindowMin);
        w.FieldUInt("guildBankCopper", bankCopper);
        auto const [storageKinds, storageItems] = sStorageService.GetTotals(guild.ownerAccount);
        w.FieldUInt("storageKinds", storageKinds);
        w.FieldUInt("storageItems", storageItems);

        w.Key("features");
        WriteStringLinesArray(w, sProgressionService.GetFeatures(guild));

        w.Key("guildSettingsOverrides");
        WriteNonDefaultBotSettings(w, guild.ownerAccount, ObjectGuid::Empty);

        w.Key("activeDungeonRuns");
        w.BeginArray();
        for (OrderService::DungeonRunStatus const& run : runs)
        {
            w.BeginObject();
            w.FieldUInt("dungeonId", run.dungeon);
            w.FieldString("name", run.name);
            w.FieldUInt("leaderGuid", run.leader.GetCounter());
            w.FieldUInt("phase", run.phase);
            w.FieldUInt("bossesDown", run.bossesDown);
            w.FieldUInt("bossesTotal", run.bosses);
            w.FieldString("nextBoss", run.nextBoss);
            w.FieldUInt("wipes", run.wipes);
            w.FieldUInt("runsLeft", run.runsLeft);
            w.FieldUInt("runsDone", run.runsDone);
            w.FieldUInt("minutes", run.minutes);
            w.FieldString("why", run.why);
            w.Key("memberInstances");
            w.BeginArray();
            auto emitMember = [&](ObjectGuid mg)
            {
                Player* mp = ObjectAccessor::FindConnectedPlayer(mg);
                w.BeginObject();
                w.FieldUInt("guid", mg.GetCounter());
                w.FieldString("name", mp ? mp->GetName() : "");
                w.FieldUInt("map", mp ? mp->GetMapId() : 0u);
                w.FieldUInt("instanceId", mp ? mp->GetInstanceId() : 0u);
                w.FieldBool("alive", mp && mp->IsAlive());
                w.EndObject();
            };
            emitMember(run.leader);
            for (ObjectGuid mg : run.members)
                emitMember(mg);
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();

        w.Key("attentionInbox");
        w.BeginArray();
        for (OrderService::AttentionItem const& att : sOrderService.CollectAttention(guild))
        {
            w.BeginObject();
            w.FieldString("kind", att.kind);
            w.FieldUInt("severity", att.severity);
            w.FieldUInt("botGuid", att.bot.GetCounter());
            w.FieldString("botName", att.botName);
            w.FieldString("message", att.message);
            w.FieldUInt("refId", att.refId);
            w.EndObject();
        }
        w.EndArray();

        w.Key("craftOrders");
        w.BeginArray();
        for (CraftOrderView const& co : sCraftOrders.Describe(guild))
        {
            w.BeginObject();
            w.FieldUInt("id", co.order.id);
            w.FieldUInt("item", co.order.item);
            w.FieldString("name", co.itemName);
            w.FieldUInt("amount", co.order.amount);
            w.FieldUInt("made", co.order.made);
            w.FieldString("note", co.note);
            w.EndObject();
        }
        w.EndArray();

        w.Key("shoppingListCount");
        w.UInt(uint64(sShoppingList.Get(guild.ownerAccount).size()));

        w.Key("recentEvents");
        w.BeginArray();
        for (GuildEvent const& ev : guild.recentEvents)
        {
            w.BeginObject();
            w.FieldUInt("id", ev.id);
            w.FieldUInt("time", ev.time);
            w.FieldString("type", ev.type);
            w.FieldUInt("botGuid", ev.bot.GetCounter());
            w.FieldString("message", ev.message);
            w.EndObject();
        }
        w.EndArray();

        w.Key("rosterSummary");
        w.BeginArray();
        for (auto const& [guid, b] : guild.bots)
        {
            Player* bp = sRosterService.GetBotPlayer(guid);
            w.BeginObject();
            w.FieldUInt("guid", guid.GetCounter());
            w.FieldString("name", b.name);
            w.FieldUInt("lvl", bp ? bp->GetLevel() : b.snapshot.level);
            w.FieldUInt("class", b.classId);
            w.FieldString("order", ToToken(b.order.type));
            w.FieldBool("online", bp != nullptr);
            w.FieldUInt("map", bp ? bp->GetMapId() : b.snapshot.mapId);
            w.FieldUInt("zoneId", bp ? bp->GetZoneId() : b.snapshot.zoneId);
            w.FieldString("why", sOrderService.GetWhy(guid));
            w.EndObject();
        }
        w.EndArray();

        w.EndObject();
        snap.guildSummaryJson = w.Take();
    }

    // 6. Performance counters
    {
        uint32 onlineBots = 0;
        for (auto const& [_, g] : sGuildAdventureMgr.GetGuilds())
        {
            if (g.leaderPlanned && sGuildBotHolder.GetPlannedPlayer(g.leader))
                ++onlineBots;
            for (auto const& [bg, _b] : g.bots)
                if (sGuildBotHolder.GetPlannedPlayer(bg))
                    ++onlineBots;
        }
        JsonWriter pw(1024);
        pw.BeginObject();
        pw.FieldUInt("guildCount", uint32(sGuildAdventureMgr.GetGuilds().size()));
        pw.FieldUInt("onlineAiBots", onlineBots);
        pw.Key("plannerPerf");
        WriteStringLinesArray(pw, sOrderService.DescribePerf());
        pw.EndObject();
        snap.perfJson = pw.Take();
    }

    return snap;
}

void BugReportService::CaptureSnapshot(uint32 accountId, Player* player, AdventureGuild& guild,
    BugClientSnapshotMeta const& clientMeta, std::function<void(BugSnapshotReply)> onReady)
{
    FrozenSnapshot snap = BuildWorldSnapshot(accountId, player, guild, &clientMeta, 0);
    snap.id = _nextSnapshotId++;
    _snapshots[accountId] = snap;

    // Tiny indexed DB lookup for the last 40 incidents of this guild (fast on world thread).
    std::vector<BugIncidentItem> incidents = QueryRecentIncidentList(accountId);

    BugSnapshotReply reply;
    reply.snapshotId = snap.id;
    reply.capturedAt = static_cast<int64>(snap.capturedAt);
    reply.primaryBotGuid = snap.primaryBotGuid;
    reply.primaryBotName = snap.primaryBotName;
    reply.targetName = snap.targetName;
    reply.targetEntry = snap.targetEntry;
    reply.targetBotGuid = snap.targetBotGuid;
    reply.activeDungeonId = snap.activeDungeonId;
    reply.activeDungeonName = snap.activeDungeonName;
    reply.isLocalhost = snap.isLocalhost;
    reply.recentIncidents = std::move(incidents);

    // Scan log directory dates on a worker thread so file I/O never touches the world tick.
    fs::path const logsDir = ResolveLogsDir();
    auto doneFlag = std::make_shared<std::atomic<bool>>(false);
    std::thread worker([this, logsDir, reply = std::move(reply), onReady = std::move(onReady), doneFlag]() mutable
    {
        try
        {
            reply.availableDays = BugArchive::ScanAvailableLogDates(logsDir, 14);
            std::string const today = BugArchive::FormatLocalDate(std::time(nullptr));
            if (std::find(reply.availableDays.begin(), reply.availableDays.end(), today) == reply.availableDays.end())
                reply.availableDays.insert(reply.availableDays.begin(), today);
        }
        catch (...)
        {
            reply.availableDays.push_back(BugArchive::FormatLocalDate(std::time(nullptr)));
        }

        PostToWorld([reply = std::move(reply), onReady = std::move(onReady)]() mutable
        {
            if (onReady)
                onReady(std::move(reply));
        });
        doneFlag->store(true, std::memory_order_release);
    });
    _workers.push_back(WorkerSlot{ std::move(worker), std::move(doneFlag) });
}

namespace
{
    struct ReportBuildJob
    {
        std::time_t nowEpoch = 0;
        std::time_t capturedAt = 0;
        uint32 recentMinutes = 10;
        std::size_t maxFiles = 50;
        fs::path logsDir;
        fs::path reportsDir;
        fs::path screenshotsDir;
        bool isLocalhost = false;
        BugReportSubmission sub;
        std::string environmentJson;
        std::string reporterJson;
        std::string targetEntityJson;
        std::string primaryBotJson;
        std::string groupBotsJson;
        std::string guildSummaryJson;
        std::string perfJson;
        std::string subjectDetailsJson;
        std::string dbHistoryJson;
        std::string summaryBotLine;
        std::string summaryLocationLine;
        std::string summaryTargetLine;
        std::string summaryDungeonLine;
        std::string teleportCmd;
        std::string priorityBotName;
        std::string selectedIncidentSummary;
    };

    BugReportSavedResult ExecuteReportJob(ReportBuildJob const& job)
    {
        BugReportSavedResult res;
        res.isLocalhost = job.isLocalhost;

        std::string const stamp = BugArchive::FormatFileStamp(job.nowEpoch);
        std::string const catTok = BugArchive::SanitizeFilenameToken(job.sub.category.empty() ? "other" : job.sub.category, 14);
        std::string const subTok = BugArchive::SanitizeFilenameToken(job.sub.subcategory.empty() ? "other" : job.sub.subcategory, 18);
        std::string const botTok = job.priorityBotName.empty() ? std::string() : ("-" + BugArchive::SanitizeFilenameToken(job.priorityBotName, 16));
        res.reportId = "GA-Bug-" + stamp + "-" + catTok + "-" + subTok + botTok;
        res.fileName = res.reportId + ".zip";

        // 1. Slice logs according to timing ("now" vs "past")
        std::vector<std::pair<std::string, BugArchive::LogSliceResult>> logSlices;
        bool const isPast = (job.sub.timing == "past" && ValidDateYmd(job.sub.targetDay));
        int startSec = 0, endSec = 86400;
        if (isPast)
            BugArchive::ResolveTimeSlot(job.sub.timeSlot, startSec, endSec);

        auto addLog = [&](char const* name, std::size_t maxBytes, bool includeForPast)
        {
            if (isPast && !includeForPast)
                return;
            BugArchive::LogSliceResult slice = isPast
                ? BugArchive::SliceDateWindow(job.logsDir, name, job.sub.targetDay, startSec, endSec, maxBytes, job.priorityBotName)
                : BugArchive::SliceRecentMinutes(job.logsDir, name, job.nowEpoch, job.recentMinutes, maxBytes, job.priorityBotName);
            if (!slice.content.empty())
            {
                res.logLines += static_cast<uint32>(slice.linesIncluded);
                logSlices.emplace_back(name, std::move(slice));
            }
        };

        addLog("GuildAdventure.log", MaxLogBytesGuildAdventure, true);
        addLog("Server.log", MaxLogBytesServer, true);
        addLog("Errors.log", MaxLogBytesErrors, true);
        // Playerbots.log is overwritten on server restart ("w"), so only attach for live/acute reports.
        addLog("Playerbots.log", MaxLogBytesPlayerbots, false);

        // 1b. Handle local auto-screenshot: pack into .zip when included, or delete when unchecked/discarded.
        std::string attachedScreenshotFile;
        std::string attachedScreenshotBytes;
        if (job.isLocalhost && !job.screenshotsDir.empty())
        {
            std::time_t const shotAnchor = job.sub.screenshotTakenAt > 0
                ? static_cast<std::time_t>(job.sub.screenshotTakenAt)
                : (job.capturedAt > 0 ? job.capturedAt : job.nowEpoch);
            if (job.sub.includeScreenshot)
            {
                if (auto const shotPath = BugArchive::FindRecentScreenshot(job.screenshotsDir, shotAnchor))
                {
                    constexpr std::size_t MaxShotBytes = 25u * 1024u * 1024u;
                    if (BugArchive::ReadFileBytes(*shotPath, MaxShotBytes, attachedScreenshotBytes))
                    {
                        std::string ext = shotPath->extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(),
                            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (ext.empty())
                            ext = ".jpg";
                        attachedScreenshotFile = "screenshot" + ext;
                        res.screenshotIncluded = true;
                    }
                }
            }
            else if (job.sub.discardScreenshot && job.sub.screenshotTakenAt > 0)
            {
                res.screenshotDeleted = BugArchive::DeleteRecentScreenshot(job.screenshotsDir, shotAnchor);
            }
        }

        // 2. Assemble report.json
        JsonWriter w(16384);
        w.BeginObject();
        w.FieldInt("schemaVersion", 1);

        w.Key("report");
        w.BeginObject();
        w.FieldString("id", res.reportId);
        w.FieldInt("createdAtEpoch", static_cast<int64>(job.nowEpoch));
        w.FieldString("createdAtLocal", BugArchive::FormatLocalDateTime(job.nowEpoch));
        w.FieldString("category", job.sub.category);
        w.FieldString("subcategory", job.sub.subcategory);
        w.FieldString("timing", isPast ? "past" : "now");
        if (isPast)
        {
            w.FieldString("targetDay", job.sub.targetDay);
            w.FieldString("timeSlot", job.sub.timeSlot.empty() ? "all" : job.sub.timeSlot);
        }
        else
            w.FieldUInt("recentLogMinutes", job.recentMinutes);
        if (job.sub.incidentId > 0)
            w.FieldUInt("selectedIncidentId", job.sub.incidentId);
        w.FieldUInt("selectedBotGuid", job.sub.botGuid);
        w.FieldUInt("selectedQuestId", job.sub.questId);
        w.FieldUInt("selectedItemEntry", job.sub.itemEntry);
        w.FieldUInt("selectedDungeonId", job.sub.dungeonId);
        if (!job.sub.frequency.empty())
            w.FieldString("frequency", job.sub.frequency);
        if (!job.sub.tags.empty())
            w.FieldString("tags", job.sub.tags);
        w.FieldString("description", BugArchive::RedactSensitive(job.sub.description));
        if (!job.sub.expected.empty())
            w.FieldString("expected", BugArchive::RedactSensitive(job.sub.expected));
        w.FieldBool("screenshotIncluded", res.screenshotIncluded);
        if (!attachedScreenshotFile.empty())
            w.FieldString("screenshotFile", attachedScreenshotFile);
        else if (job.sub.includeScreenshot && !job.sub.screenshotNote.empty())
            w.FieldString("screenshotNote", BugArchive::RedactSensitive(job.sub.screenshotNote));
        w.EndObject();

        w.FieldRaw("environment", job.environmentJson.empty() ? "{}" : job.environmentJson);
        w.FieldRaw("reporter", job.reporterJson.empty() ? "{}" : job.reporterJson);
        if (!job.targetEntityJson.empty())
            w.FieldRaw("targetEntity", job.targetEntityJson);
        if (!job.primaryBotJson.empty())
            w.FieldRaw("primaryBot", job.primaryBotJson);
        if (!job.groupBotsJson.empty())
            w.FieldRaw("groupOrSquadBots", job.groupBotsJson);
        if (!job.guildSummaryJson.empty())
            w.FieldRaw("guildSummary", job.guildSummaryJson);
        if (!job.subjectDetailsJson.empty())
            w.FieldRaw("subjectDetails", job.subjectDetailsJson);
        if (!job.perfJson.empty())
            w.FieldRaw("perf", job.perfJson);
        if (!job.dbHistoryJson.empty())
            w.FieldRaw("dbHistory", job.dbHistoryJson);

        w.Key("clientTelemetry");
        w.BeginObject();
        w.FieldString("clientBuild", BugArchive::RedactSensitive(job.sub.clientBuild));
        w.FieldString("ui", BugArchive::RedactSensitive(job.sub.clientUi));
        w.FieldString("targetInfo", BugArchive::RedactSensitive(job.sub.clientTargetInfo));
        w.FieldString("enabledAddons", BugArchive::RedactSensitive(job.sub.clientAddons));
        w.Key("luaErrors");
        WriteSplitLinesArray(w, job.sub.clientLuaErrors);
        w.Key("recentMessages");
        WriteSplitLinesArray(w, job.sub.clientMessages);
        w.EndObject();

        w.Key("attachedLogs");
        w.BeginArray();
        for (auto const& [name, slice] : logSlices)
        {
            w.BeginObject();
            w.FieldString("file", "logs/" + name);
            w.FieldUInt("lines", uint64(slice.linesIncluded));
            w.FieldUInt("droppedLines", uint64(slice.linesDropped));
            w.FieldBool("truncated", slice.truncated);
            w.Key("sources");
            WriteStringLinesArray(w, slice.sourceFiles);
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();

        std::string const reportJson = w.Take();
        std::string const summaryMd = BuildSummaryMarkdown(
            res.reportId, job.nowEpoch, job.sub,
            job.summaryLocationLine, job.teleportCmd, job.summaryBotLine,
            job.summaryTargetLine, job.summaryDungeonLine, job.selectedIncidentSummary,
            attachedScreenshotFile, logSlices);

        // 3. Pack everything into one compressed .zip file
        BugArchive::ZipWriter zip;
        zip.AddFile("SUMMARY.md", summaryMd, job.nowEpoch);
        zip.AddFile("report.json", reportJson, job.nowEpoch);
        if (!attachedScreenshotFile.empty() && !attachedScreenshotBytes.empty())
            zip.AddFile(attachedScreenshotFile, attachedScreenshotBytes, job.nowEpoch);
        for (auto const& [name, slice] : logSlices)
            zip.AddFile("logs/" + name, slice.content, job.nowEpoch);

        fs::path const outPath = job.reportsDir / res.fileName;
        std::string writeErr;
        if (!zip.WriteToFile(outPath, writeErr))
        {
            res.ok = false;
            res.error = writeErr;
            return res;
        }

        std::error_code szEc;
        auto const fileSize = fs::file_size(outPath, szEc);
        res.sizeKb = szEc ? 0u : static_cast<uint32>(std::max<uintmax_t>(1, (fileSize + 1023) / 1024));
        res.fullPath = job.isLocalhost ? outPath.string() : res.fileName;
        res.ok = true;

        BugArchive::PruneOldReports(job.reportsDir, job.maxFiles);
        return res;
    }
}

bool BugReportService::SubmitReport(uint32 accountId, Player* player, AdventureGuild& guild,
    BugReportSubmission const& sub, std::string& outError,
    std::function<void(BugReportSavedResult)> onSaved)
{
    Settings const& cfg = GetSettings();
    if (!cfg.bugReportEnable)
    {
        outError = "In-game bug reports are disabled on this server.";
        return false;
    }
    if (sub.category.empty() || sub.description.empty())
    {
        outError = "Category and description are required.";
        return false;
    }

    std::time_t const now = std::time(nullptr);
    if (cfg.bugReportCooldownSeconds > 0)
    {
        auto it = _lastSubmitAt.find(accountId);
        if (it != _lastSubmitAt.end() && (now - it->second) < static_cast<std::time_t>(cfg.bugReportCooldownSeconds))
        {
            outError = Acore::StringFormat("Please wait {} seconds between bug reports.", cfg.bugReportCooldownSeconds);
            return false;
        }
    }
    _lastSubmitAt[accountId] = now;

    // Use the frozen snapshot if it matches, else take a fresh one right now.
    FrozenSnapshot snap;
    auto sit = _snapshots.find(accountId);
    if (sub.snapshotId > 0 && sit != _snapshots.end() && sit->second.id == sub.snapshotId)
        snap = sit->second;
    else
        snap = BuildWorldSnapshot(accountId, player, guild, nullptr, sub.botGuid);

    // If the player explicitly picked a different bot than the frozen snapshot's primary bot, refresh bot details for it.
    if (sub.botGuid > 0 && sub.botGuid != snap.primaryBotGuid)
    {
        ObjectGuid const picked = ObjectGuid::Create<HighGuid::Player>(sub.botGuid);
        if (GuildBot const* bot = guild.FindMember(picked))
        {
            snap.primaryBotGuid = sub.botGuid;
            snap.primaryBotName = bot->name;
            snap.primaryBotJson = BuildBotDeepJson(guild, picked, true);
            Player* bp = ObjectAccessor::FindConnectedPlayer(picked);
            snap.summaryBotLine = Acore::StringFormat("{} (guid {}, lv{}, why='{}')",
                bot->name, sub.botGuid, uint32(bp ? bp->GetLevel() : bot->snapshot.level), sOrderService.GetWhy(picked));
        }
    }

    // Build subject details & DB history on the world thread (fast indexed queries).
    std::string subjectJson = BuildSubjectDetailsJson(guild, player, sub);

    int64 fromEpoch = static_cast<int64>(now) - int64(cfg.bugReportRecentMinutes) * 60;
    int64 toEpoch = static_cast<int64>(now) + 60;
    if (sub.timing == "past" && ValidDateYmd(sub.targetDay))
    {
        int startSec = 0, endSec = 86400;
        BugArchive::ResolveTimeSlot(sub.timeSlot, startSec, endSec);
        std::tie(fromEpoch, toEpoch) = DateWindowToEpochs(sub.targetDay, startSec, endSec);
    }
    std::string selectedIncidentSummary;
    std::string dbHistoryJson = QueryDbHistoryJson(accountId, fromEpoch, toEpoch, sub.incidentId, selectedIncidentSummary);

    ReportBuildJob job;
    job.nowEpoch = now;
    job.capturedAt = snap.capturedAt;
    job.recentMinutes = cfg.bugReportRecentMinutes;
    job.maxFiles = cfg.bugReportMaxFiles;
    job.logsDir = ResolveLogsDir();
    job.reportsDir = ResolveReportsDir();
    job.screenshotsDir = ResolveScreenshotsDir();
    job.isLocalhost = snap.isLocalhost;
    job.sub = sub;
    job.environmentJson = std::move(snap.environmentJson);
    job.reporterJson = std::move(snap.reporterJson);
    job.targetEntityJson = std::move(snap.targetEntityJson);
    job.primaryBotJson = std::move(snap.primaryBotJson);
    job.groupBotsJson = std::move(snap.groupBotsJson);
    job.guildSummaryJson = std::move(snap.guildSummaryJson);
    job.perfJson = std::move(snap.perfJson);
    job.subjectDetailsJson = std::move(subjectJson);
    job.dbHistoryJson = std::move(dbHistoryJson);
    job.summaryBotLine = std::move(snap.summaryBotLine);
    job.summaryLocationLine = std::move(snap.summaryLocationLine);
    job.summaryTargetLine = std::move(snap.summaryTargetLine);
    job.summaryDungeonLine = std::move(snap.summaryDungeonLine);
    job.teleportCmd = std::move(snap.teleportCmd);
    job.priorityBotName = snap.primaryBotName;
    job.selectedIncidentSummary = std::move(selectedIncidentSummary);

    auto doneFlag = std::make_shared<std::atomic<bool>>(false);
    std::thread worker([this, job = std::move(job), onSaved = std::move(onSaved), doneFlag]() mutable
    {
        BugReportSavedResult res;
        try
        {
            res = ExecuteReportJob(job);
        }
        catch (std::exception const& ex)
        {
            res.ok = false;
            res.error = ex.what();
        }
        catch (...)
        {
            res.ok = false;
            res.error = "Unknown error while creating bug report archive.";
        }

        if (res.ok)
            LOG_INFO("module", "mod-guild-adventure: bug report saved ({}, {} KB, {} log lines) -> {}",
                res.reportId, res.sizeKb, res.logLines, res.fullPath);
        else
            LOG_ERROR("module", "mod-guild-adventure: bug report save failed: {}", res.error);

        PostToWorld([res = std::move(res), onSaved = std::move(onSaved)]() mutable
        {
            if (onSaved)
                onSaved(std::move(res));
        });
        doneFlag->store(true, std::memory_order_release);
    });
    _workers.push_back(WorkerSlot{ std::move(worker), std::move(doneFlag) });
    return true;
}

BugReportSavedResult BugReportService::CreateReportSync(uint32 accountId, Player* player, AdventureGuild& guild,
    BugReportSubmission const& sub)
{
    Settings const& cfg = GetSettings();
    std::time_t const now = std::time(nullptr);
    FrozenSnapshot snap = BuildWorldSnapshot(accountId, player, guild, nullptr, sub.botGuid);
    snap.isLocalhost = true;

    std::string subjectJson = BuildSubjectDetailsJson(guild, player, sub);
    int64 fromEpoch = static_cast<int64>(now) - int64(cfg.bugReportRecentMinutes) * 60;
    int64 toEpoch = static_cast<int64>(now) + 60;
    if (sub.timing == "past" && ValidDateYmd(sub.targetDay))
    {
        int startSec = 0, endSec = 86400;
        BugArchive::ResolveTimeSlot(sub.timeSlot, startSec, endSec);
        std::tie(fromEpoch, toEpoch) = DateWindowToEpochs(sub.targetDay, startSec, endSec);
    }
    std::string selectedIncidentSummary;
    std::string dbHistoryJson = QueryDbHistoryJson(accountId, fromEpoch, toEpoch, sub.incidentId, selectedIncidentSummary);

    ReportBuildJob job;
    job.nowEpoch = now;
    job.capturedAt = snap.capturedAt;
    job.recentMinutes = cfg.bugReportRecentMinutes;
    job.maxFiles = cfg.bugReportMaxFiles;
    job.logsDir = ResolveLogsDir();
    job.reportsDir = ResolveReportsDir();
    job.screenshotsDir = ResolveScreenshotsDir();
    job.isLocalhost = true;
    job.sub = sub;
    job.environmentJson = std::move(snap.environmentJson);
    job.reporterJson = std::move(snap.reporterJson);
    job.targetEntityJson = std::move(snap.targetEntityJson);
    job.primaryBotJson = std::move(snap.primaryBotJson);
    job.groupBotsJson = std::move(snap.groupBotsJson);
    job.guildSummaryJson = std::move(snap.guildSummaryJson);
    job.perfJson = std::move(snap.perfJson);
    job.subjectDetailsJson = std::move(subjectJson);
    job.dbHistoryJson = std::move(dbHistoryJson);
    job.summaryBotLine = std::move(snap.summaryBotLine);
    job.summaryLocationLine = std::move(snap.summaryLocationLine);
    job.summaryTargetLine = std::move(snap.summaryTargetLine);
    job.summaryDungeonLine = std::move(snap.summaryDungeonLine);
    job.teleportCmd = std::move(snap.teleportCmd);
    job.priorityBotName = snap.primaryBotName;
    job.selectedIncidentSummary = std::move(selectedIncidentSummary);

    return ExecuteReportJob(job);
}
