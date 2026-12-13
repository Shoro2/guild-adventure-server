/*
 * GADV protocol handlers for configurable gear stat weights (StatWeights.h, docs/protocol.md).
 *
 *   GET^what=swsummary                                          -> SWSUM block (SWS per spec, SWB per bot)
 *   GET^what=swvals^g^cls^tab^var^ph                            -> SWVALS block (19 SW records)
 *   SW_SET^g^cls^tab^var^ph^v=<st:x100,...>^del=<st,...>^all    -> validates, saves, replies with SWVALS + SWSUM + ACK
 */

#include "BotDriver.h"
#include "GadvProtocol.h"
#include "GuildAdventureMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StatWeights.h"
#include "StringFormat.h"
#include <cmath>
#include <cstdlib>
#include <vector>

using namespace GuildAdventure;
using GuildAdventure::Gadv::Message;

namespace
{
    int32 ToScaled(float value)
    {
        return int32(std::lround(value * float(StatWeightScale)));
    }

    bool DecodeWeightPairs(std::string const& text, std::vector<std::pair<int64, int64>>& out)
    {
        std::size_t start = 0;
        while (start < text.size())
        {
            std::size_t end = text.find(',', start);
            if (end == std::string::npos)
                end = text.size();
            std::string const item = text.substr(start, end - start);
            std::size_t const colon = item.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 >= item.size())
                return false;
            char* stop = nullptr;
            long long const st = std::strtoll(item.c_str(), &stop, 10);
            if (stop != item.c_str() + colon)
                return false;
            long long const val = std::strtoll(item.c_str() + colon + 1, &stop, 10);
            if (stop != item.c_str() + item.size())
                return false;
            out.emplace_back(st, val);
            start = end + 1;
        }
        return true;
    }

    bool ResolveRequestSpec(AdventureGuild const& guild, Message const& message, ObjectGuid& botGuid,
        uint8& cls, uint8& tab, uint8& variant, uint8& phase, std::string& error)
    {
        int64 const g = message.GetInt("g").value_or(0);
        botGuid = g > 0 ? ObjectGuid::Create<HighGuid::Player>(uint32(g)) : ObjectGuid::Empty;
        if (!botGuid.IsEmpty())
        {
            GuildBot const* member = guild.FindMember(botGuid);
            if (!member)
            {
                error = "That character is not in your guild.";
                return false;
            }
            Player* player = ObjectAccessor::FindConnectedPlayer(botGuid);
            cls = (player && player->IsInWorld()) ? player->getClass() : member->classId;
            uint8 const liveTab = (player && player->IsInWorld()) ? BotDriver::SpecTab(player) : 0;
            uint8 const liveVar = (player && player->IsInWorld()) ? sStatWeights.VariantForBot(player) : 0;
            uint8 const livePhase = StatWeightsService::PhaseForLevel((player && player->IsInWorld()) ? player->GetLevel() : member->snapshot.level);
            tab = uint8(message.GetInt("tab").value_or(liveTab));
            variant = uint8(message.GetInt("var").value_or(liveVar));
            phase = uint8(message.GetInt("ph").value_or(livePhase));
            if (!StatWeightsService::IsValidSpec(cls, tab, variant) || phase > 1)
            {
                tab = liveTab;
                variant = liveVar;
                phase = livePhase;
            }
            return true;
        }

        int64 const c = message.GetInt("cls").value_or(0);
        int64 const t = message.GetInt("tab").value_or(0);
        int64 const v = message.GetInt("var").value_or(0);
        int64 const p = message.GetInt("ph").value_or(0);
        if (c <= 0 || c >= MAX_CLASSES || t < 0 || t > 2 || v < 0 || v > 1 || p < 0 || p > 1 ||
            !StatWeightsService::IsValidSpec(uint8(c), uint8(t), uint8(v)))
        {
            error = "Unknown class, talent tree, variant, or phase.";
            return false;
        }
        cls = uint8(c);
        tab = uint8(t);
        variant = uint8(v);
        phase = uint8(p);
        return true;
    }
}

void GadvProtocol::SendStatWeightsSummary(uint32 accountId, AdventureGuild const& guild)
{
    std::vector<Message> records;
    for (StatWeightSummaryEntry const& entry : sStatWeights.GuildSummary(guild.ownerAccount))
    {
        records.push_back(Message("SWS")
            .Set("cls", uint32(entry.classId))
            .Set("tab", uint32(entry.tab))
            .Set("var", uint32(entry.variant))
            .Set("ph", uint32(entry.phase))
            .Set("n", entry.count));
    }
    for (auto const& [guid, count] : sStatWeights.BotSummary(guild.ownerAccount))
    {
        records.push_back(Message("SWB")
            .Set("g", guid.GetCounter())
            .Set("n", count));
    }
    SendBlock(accountId, "SWSUM", records, Message("SWSUM_BEGIN").Set("on", sStatWeights.IsEnabled()));
}

void GadvProtocol::SendStatWeights(uint32 accountId, AdventureGuild const& guild, ObjectGuid botGuid, uint8 cls, uint8 tab,
    uint8 variant, uint8 phase)
{
    std::vector<Message> records;
    for (StatWeightRow const& row : sStatWeights.Inspect(guild.ownerAccount, botGuid, cls, tab, variant, phase))
    {
        StatWeightDef const* def = StatWeightsService::FindDef(row.statId);
        if (!def)
            continue;
        Message rec("SW");
        rec.Set("st", uint32(row.statId))
           .Set("k", std::string(def->key))
           .Set("n", std::string(def->label))
           .Set("grp", std::string(def->group))
           .Set("h", std::string(def->help))
           .Set("def", ToScaled(row.defaultWeight))
           .Set("hasd", row.hasDefault)
           .Set("hasg", row.hasGuild)
           .Set("hasb", row.hasBot)
           .Set("eff", ToScaled(row.effective))
           .Set("src", std::string(row.source));
        if (row.hasGuild)
            rec.Set("gv", ToScaled(row.guildWeight));
        if (row.hasBot)
            rec.Set("bv", ToScaled(row.botWeight));
        records.push_back(std::move(rec));
    }
    Message begin("SWVALS_BEGIN");
    begin.Set("g", botGuid.IsEmpty() ? 0u : botGuid.GetCounter())
         .Set("cls", uint32(cls))
         .Set("tab", uint32(tab))
         .Set("var", uint32(variant))
         .Set("ph", uint32(phase))
         .Set("on", sStatWeights.IsEnabled());
    SendBlock(accountId, "SWVALS", records, begin);
}

void GadvProtocol::PushStatWeights(uint32 ownerAccount, ObjectGuid botGuid, uint8 cls, uint8 tab, uint8 variant, uint8 phase)
{
    if (!FindConnectedLink(ownerAccount))
        return;
    AdventureGuild const* guild = sGuildAdventureMgr.FindGuild(ownerAccount);
    if (!guild)
        return;
    SendStatWeightsSummary(ownerAccount, *guild);
    SendStatWeights(ownerAccount, *guild, botGuid, cls, tab, variant, phase);
}

void GadvProtocol::OnStatWeightSet(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    ObjectGuid botGuid;
    uint8 cls = 0, tab = 0, variant = 0, phase = 0;
    std::string err;
    if (!ResolveRequestSpec(guild, message, botGuid, cls, tab, variant, phase, err))
    {
        Error(accountId, r, "SW_INVALID", err);
        return;
    }

    std::vector<std::pair<int64, int64>> sets;
    if (!DecodeWeightPairs(message.GetString("v"), sets))
    {
        Error(accountId, r, "BAD_REQUEST", "SW_SET: v must be statId:scaledValue pairs.");
        return;
    }
    std::vector<int64> clears;
    if (message.Has("del"))
    {
        std::optional<std::vector<int64>> list = message.GetIntList("del");
        if (!list)
        {
            Error(accountId, r, "BAD_REQUEST", "SW_SET: del must be a list of stat ids.");
            return;
        }
        clears = *list;
    }
    bool const all = message.GetBool("all").value_or(false);
    bool const allGuild = message.GetBool("allguild").value_or(false);

    // Validate all inputs before mutating anything.
    for (auto const& [st, scaled] : sets)
    {
        if (st < 0 || st > 255 || !StatWeightsService::FindDef(uint8(st)))
        {
            Error(accountId, r, "SW_INVALID", "Unknown stat id.");
            return;
        }
        if (scaled < StatWeightMinInt || scaled > StatWeightMaxInt)
        {
            Error(accountId, r, "SW_INVALID", Acore::StringFormat("Weight must be between {:.2f} and {:.2f}.",
                StatWeightMin, StatWeightMax));
            return;
        }
    }
    for (int64 st : clears)
    {
        if (st < 0 || st > 255 || !StatWeightsService::FindDef(uint8(st)))
        {
            Error(accountId, r, "SW_INVALID", "Unknown stat id.");
            return;
        }
    }

    if (botGuid.IsEmpty())
    {
        if (allGuild)
            sStatWeights.ClearAllGuild(guild.ownerAccount);
        else if (all)
            sStatWeights.ClearGuildSpec(guild.ownerAccount, cls, tab, variant, phase);
        for (int64 st : clears)
            sStatWeights.ClearGuild(guild.ownerAccount, cls, tab, variant, phase, uint8(st));
        for (auto const& [st, scaled] : sets)
            sStatWeights.SetGuild(guild.ownerAccount, cls, tab, variant, phase, uint8(st),
                float(scaled) / float(StatWeightScale));
    }
    else
    {
        if (all)
            sStatWeights.ClearAllBot(guild.ownerAccount, botGuid, tab, variant);
        for (int64 st : clears)
            sStatWeights.ClearBot(guild.ownerAccount, botGuid, tab, variant, uint8(st));
        for (auto const& [st, scaled] : sets)
            sStatWeights.SetBot(guild.ownerAccount, botGuid, tab, variant, uint8(st),
                float(scaled) / float(StatWeightScale));
    }

    SendStatWeightsSummary(accountId, guild);
    SendStatWeights(accountId, guild, botGuid, cls, tab, variant, phase);
    Ack(accountId, r);
}
