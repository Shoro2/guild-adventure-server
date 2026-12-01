/*
 * The GADV protocol handlers for the in-game bug reporter (docs/protocol.md "Bug reports").
 * Members of GadvProtocol, kept apart from GadvProtocol.cpp.
 */

#include "GadvProtocol.h"
#include "BugReportService.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "Player.h"
#include <algorithm>
#include <string>
#include <vector>

using namespace GuildAdventure;
using GuildAdventure::Gadv::Message;

namespace
{
    std::string JoinStrings(std::vector<std::string> const& items, char sep)
    {
        std::string out;
        for (std::string const& s : items)
        {
            if (!out.empty())
                out.push_back(sep);
            out += s;
        }
        return out;
    }

    std::string ClampStr(std::string s, std::size_t maxLen)
    {
        if (s.size() > maxLen)
            s.resize(maxLen);
        return s;
    }
}

void GadvProtocol::OnBugSnapshot(uint32 accountId, Player* player, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    if (!GetSettings().bugReportEnable)
    {
        Error(accountId, r, "BUG_DISABLED", "In-game bug reports are disabled on this server.");
        return;
    }

    BugClientSnapshotMeta meta;
    meta.targetBotGuid = uint32(std::max<int64>(message.GetInt("tg").value_or(0), 0));
    meta.targetName = ClampStr(message.GetString("tn"), 80);
    meta.targetGuidHex = ClampStr(message.GetString("tguid"), 32);
    meta.mouseoverName = ClampStr(message.GetString("mn"), 80);
    meta.mouseoverGuidHex = ClampStr(message.GetString("mguid"), 32);
    meta.activeTab = ClampStr(message.GetString("tab"), 32);

    sBugReportService.CaptureSnapshot(accountId, player, guild, meta,
        [this, accountId, r](BugSnapshotReply const& reply)
        {
            if (!FindConnectedLink(accountId))
                return;

            Message snap("BUG_SNAP");
            snap.Set("id", reply.snapshotId)
                .Set("at", reply.capturedAt)
                .Set("bot", reply.primaryBotGuid)
                .Set("bn", reply.primaryBotName)
                .Set("tn", reply.targetName)
                .Set("te", reply.targetEntry)
                .Set("tg", reply.targetBotGuid)
                .Set("d", reply.activeDungeonId)
                .Set("dn", reply.activeDungeonName)
                .Set("local", reply.isLocalhost)
                .Set("days", JoinStrings(reply.availableDays, ','));
            Send(accountId, snap);

            std::vector<Message> incRecords;
            incRecords.reserve(reply.recentIncidents.size());
            for (BugIncidentItem const& inc : reply.recentIncidents)
            {
                incRecords.push_back(Message("BUG_INC")
                    .Set("id", inc.id)
                    .Set("t", inc.createdAt)
                    .Set("g", inc.guid)
                    .Set("bn", inc.botName)
                    .Set("k", inc.kind)
                    .Set("tag", inc.autoTag)
                    .Set("zn", inc.zoneName)
                    .Set("sum", ClampStr(inc.summary, 140)));
            }
            SendBlock(accountId, "BUG_INCIDENTS", incRecords, Message("BUG_INCIDENTS_BEGIN"));
            Ack(accountId, r);
        });
}

void GadvProtocol::OnBugReport(uint32 accountId, Player* player, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");

    BugReportSubmission sub;
    sub.snapshotId = uint32(std::max<int64>(message.GetInt("sid").value_or(0), 0));
    sub.category = ClampStr(message.GetString("cat"), 24);
    sub.subcategory = ClampStr(message.GetString("sub", "other"), 32);
    sub.timing = message.GetString("when", "now") == "past" ? "past" : "now";
    sub.targetDay = ClampStr(message.GetString("day"), 16);
    sub.timeSlot = ClampStr(message.GetString("slot", "all"), 16);
    sub.incidentId = uint64(std::max<int64>(message.GetInt("inc").value_or(0), 0));
    sub.botGuid = uint32(std::max<int64>(message.GetInt("bot").value_or(0), 0));
    sub.questId = uint32(std::max<int64>(message.GetInt("q").value_or(0), 0));
    sub.itemEntry = uint32(std::max<int64>(message.GetInt("it").value_or(0), 0));
    sub.dungeonId = uint32(std::max<int64>(message.GetInt("d").value_or(0), 0));
    sub.frequency = ClampStr(message.GetString("freq"), 16);
    sub.tags = ClampStr(message.GetString("tags"), 128);
    sub.description = ClampStr(message.GetString("desc"), 2000);
    sub.expected = ClampStr(message.GetString("exp"), 800);
    sub.screenshotNote = ClampStr(message.GetString("shot"), 128);
    sub.includeScreenshot = message.GetBool("incshot").value_or(!sub.screenshotNote.empty());
    sub.discardScreenshot = message.GetBool("delshot").value_or(false);
    sub.screenshotTakenAt = std::max<int64>(message.GetInt("shotAt").value_or(0), 0);
    if (!sub.includeScreenshot)
        sub.screenshotNote.clear();
    sub.clientBuild = ClampStr(message.GetString("cb"), 128);
    sub.clientUi = ClampStr(message.GetString("ui"), 256);
    sub.clientAddons = ClampStr(message.GetString("addons"), 600);
    sub.clientTargetInfo = ClampStr(message.GetString("tinfo"), 256);
    sub.clientLuaErrors = ClampStr(message.GetString("errs"), 4000);
    sub.clientMessages = ClampStr(message.GetString("msgs"), 2000);

    std::string error;
    bool const accepted = sBugReportService.SubmitReport(accountId, player, guild, sub, error,
        [this, accountId](BugReportSavedResult const& res)
        {
            if (!FindConnectedLink(accountId))
                return;
            Message reply("BUG_SAVED");
            reply.Set("ok", res.ok)
                .Set("id", res.reportId)
                .Set("file", res.fileName)
                .Set("path", res.fullPath)
                .Set("kb", res.sizeKb)
                .Set("logs", res.logLines)
                .Set("local", res.isLocalhost)
                .Set("shotInc", res.screenshotIncluded)
                .Set("shotDel", res.screenshotDeleted)
                .Set("err", res.error);
            Send(accountId, reply);
        });

    if (!accepted)
    {
        Error(accountId, r, "BUG_REFUSED", error);
        return;
    }

    // Acknowledge immediately so the client knows the report is being archived on the worker thread;
    // BUG_SAVED follows as soon as the .zip file is finalized on disk.
    Ack(accountId, r);
}

void GadvProtocol::OnBugDiscardShot(uint32 accountId, Player* player, AdventureGuild& /*guild*/, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    if (!GetSettings().bugReportEnable)
    {
        Ack(accountId, r);
        return;
    }
    int64 const takenAt = std::max<int64>(message.GetInt("shotAt").value_or(0), 0);
    if (takenAt > 0)
        sBugReportService.DiscardScreenshot(accountId, player, takenAt);
    Ack(accountId, r);
}
