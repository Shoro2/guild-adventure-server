/*
 * The GADV part of the raid preparation (docs/protocol.md "Raid preparation", RaidPreparation.h). Members of
 * GadvProtocol, kept apart from GadvProtocol.cpp.
 */

#include "GadvProtocol.h"
#include "Dungeons.h"
#include "GuildAdventureMgr.h"
#include "ObjectMgr.h"
#include "RaidPreparation.h"
#include "StringFormat.h"
#include <algorithm>

using namespace GuildAdventure;
using GuildAdventure::Gadv::Message;

// Block RPREP: what the group needs in a raid, what the guild storage holds of it and what is ordered. RPREP_BEGIN: on
// (the guild prepares), d / dn the dungeon, runs. While nothing is prepared, `dungeon` (0 = none) asks for a look ahead.
void GadvProtocol::SendRaidPreparation(uint32 accountId, AdventureGuild const& guild, uint32 dungeon, uint32 runs, bool force)
{
    bool const active = sRaidPreparation.IsActive(guild.ownerAccount);
    if (active)
    {
        dungeon = sRaidPreparation.DungeonOf(guild.ownerAccount);
        runs = sRaidPreparation.RunsOf(guild.ownerAccount);
    }
    DungeonPlan const* plan = dungeon ? sDungeons.GetPlan(dungeon) : nullptr;
    runs = std::clamp<uint32>(runs, 1, RaidPreparation::MaxRuns);
    std::vector<Message> records;
    std::string text = Acore::StringFormat("{}|{}|{};", active, plan ? dungeon : 0, runs);
    if (plan)
        for (RaidNeed const& need : sRaidPreparation.Needs(guild, dungeon, runs))
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(need.item);
            if (!proto)
                continue;
            records.push_back(Message("RPNEED").Set("e", need.item).Set("n", proto->Name1).Set("q", proto->Quality)
                .Set("want", need.want).Set("have", need.have).Set("ord", need.ordered).Set("note", need.note));
            text += Acore::StringFormat("{}|{}|{}|{}|{};", need.item, need.want, need.have, need.ordered, need.note);
        }
    Link& link = _links[accountId];
    if (!force && link.sentRaidPreparation == text)
        return;
    link.sentRaidPreparation = text;
    SendBlock(accountId, "RPREP", records, Message("RPREP_BEGIN").Set("on", active).Set("d", plan ? dungeon : 0)
        .Set("dn", plan ? plan->name : std::string()).Set("runs", runs));
}

void GadvProtocol::PushRaidPreparation(AdventureGuild const& guild)
{
    if (FindConnectedLink(guild.ownerAccount))
        SendRaidPreparation(guild.ownerAccount, guild, 0, 1, false);
}

// RAID_PREP_START d, runs (1 when it is left out): the guild prepares for the dungeon or raid.
void GadvProtocol::OnRaidPrepStart(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    int64 const dungeon = message.GetInt("d").value_or(0);
    int64 const runs = message.GetInt("runs").value_or(1);
    std::string text;
    if (dungeon <= 0 || dungeon > 100000 || !sRaidPreparation.Start(guild, uint32(dungeon), uint32(std::clamp<int64>(runs, 1, RaidPreparation::MaxRuns)), text))
    {
        Error(accountId, r, "DUNGEON_INVALID", text.empty() ? "Choose the dungeon or raid the guild shall prepare for." : text);
        return;
    }
    SendRaidPreparation(accountId, guild, 0, 1, true);
    Ack(accountId, r);
}

// RAID_PREP_STOP: the preparation ends; its craft orders nobody has begun are taken back.
void GadvProtocol::OnRaidPrepStop(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    uint32 const dungeon = sRaidPreparation.DungeonOf(guild.ownerAccount), runs = sRaidPreparation.RunsOf(guild.ownerAccount);
    std::string text;
    if (!sRaidPreparation.Stop(guild, text))
    {
        Error(accountId, r, "DUNGEON_INVALID", text);
        return;
    }
    SendRaidPreparation(accountId, guild, dungeon, runs, true);
    Ack(accountId, r);
}
