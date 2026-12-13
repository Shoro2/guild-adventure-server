/*
 * The GADV part of farm orders (docs/protocol.md section 7.23, Farming.h):
 *   - FARM_SEARCH: searches normal drops, skinning drops, open-world elites, vendors, and dungeon/raid drops;
 *   - GET farmorders / FARM_ORDER_ADD / FARM_ORDER_DEL: guild-wide farm orders.
 */

#include "GadvProtocol.h"
#include "BotSettings.h"
#include "Farming.h"
#include "GuildAdventureMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

using namespace GuildAdventure;
using GuildAdventure::Gadv::Message;

namespace
{
    constexpr std::size_t MaxSearchResults = 30;
    constexpr std::size_t MinSearchLength = 2;

    std::vector<ObjectGuid> ParseGuidList(std::string const& text)
    {
        std::vector<ObjectGuid> out;
        std::stringstream ss(text);
        std::string part;
        while (std::getline(ss, part, ','))
        {
            if (part.empty())
                continue;
            uint32 const low = uint32(std::strtoul(part.c_str(), nullptr, 10));
            if (low)
            {
                ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(low);
                if (std::find(out.begin(), out.end(), guid) == out.end())
                    out.push_back(guid);
            }
        }
        return out;
    }

    std::string JoinGuidCounters(std::vector<ObjectGuid> const& guids)
    {
        std::string out;
        for (ObjectGuid const& g : guids)
        {
            if (!out.empty())
                out += ',';
            out += std::to_string(g.GetCounter());
        }
        return out;
    }
}

void GadvProtocol::OnFarmSearch(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    std::optional<int64> const g = message.GetInt("g");
    std::string const text = message.GetString("q");
    bool const number = !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    if (text.size() < MinSearchLength && !number)
    {
        Error(accountId, r, "BAD_REQUEST", "Type at least two letters of the item's name, or its id.");
        return;
    }

    // The bot the search is for (optional): its level and its own level margin say which items it can farm now.
    ObjectGuid const guid = g ? ObjectGuid::Create<HighGuid::Player>(uint32(*g)) : ObjectGuid::Empty;
    GuildBot const* bot = g ? (guid == guild.leader ? &guild.leaderPlan : guild.FindBot(guid)) : nullptr;
    uint32 level = 0;
    int32 margin = 0;
    Player* player = nullptr;
    if (bot)
    {
        player = ObjectAccessor::FindConnectedPlayer(bot->guid);
        level = player ? player->GetLevel() : bot->snapshot.level;
        margin = sBotSettings.Get(bot->guid, Setting::FarmLevelsBelow);
    }
    // FQ4: a node or a fishing water counts for the bot only with the profession and the skill for it (never taught).
    auto skillOf = [&](uint32 skill) -> uint32
    {
        if (!bot || !skill)
            return 0;
        if (player)
            return player->GetSkillValue(skill);
        std::istringstream in(bot->snapshot.skills);
        std::string part;
        while (std::getline(in, part, ','))
        {
            std::size_t const colon = part.find(':');
            if (colon == std::string::npos || std::strtoul(part.substr(0, colon).c_str(), nullptr, 10) != skill)
                continue;
            return uint32(std::strtoul(part.c_str() + colon + 1, nullptr, 10));
        }
        return 0;
    };
    float const minChance = float(std::clamp(sBotSettings.GetForGuild(accountId, Setting::FarmMinDropChance), 0, 100)) / 100.0f;

    std::vector<Message> records;
    for (FarmItem const& item : sFarming.Search(text, guild.team, MaxSearchResults, minChance))
    {
        bool const creatures = item.hasNormal || item.hasSkin || item.hasElite;
        bool const hasWorld = creatures || item.hasNode || item.hasFish;
        bool const eliteOnly = item.hasElite && !item.hasNormal && item.suggestedBots >= 2;
        uint32 const need = !creatures ? 1u :
            eliteOnly ? (uint32(item.lowestLevel) + uint32(std::max(margin + 6, 10))) :
            (uint32(item.lowestLevel) + uint32(std::max(margin, 0)));
        bool const gatherOk = (item.hasNode && skillOf(item.nodeSkill) > 0 && skillOf(item.nodeSkill) >= item.nodeRequired) ||
            (item.hasFish && skillOf(SKILL_FISHING) > 0 && skillOf(SKILL_FISHING) >= item.fishSkill);
        bool const ok = item.farmable && (!bot || (creatures && level >= need) || gatherOk || (!hasWorld && item.hasVendor));
        records.push_back(Message("FARM_ITEM")
            .Set("item", item.item)
            .Set("n", item.name)
            .Set("q", item.quality)
            .Set("il", item.itemLevel)
            .Set("cls", item.itemClass)
            .Set("ms", item.maxStack)
            .Set("k", item.kinds)
            .Set("lv", item.lowestLevel)
            .Set("need", need)
            .Set("ok", ok)
            .Set("src", Farming::SourceTag(item))
            .Set("mb", item.hasNormal)
            .Set("el", item.hasElite)
            .Set("sk", item.hasSkin)
            .Set("vn", item.hasVendor)
            .Set("vp", item.vendorPrice)
            .Set("vb", item.vendorBundle)
            .Set("vu", item.vendorUnlimited)
            .Set("vs", item.vendorStock)
            .Set("vm", item.vendorMaxStock)
            .Set("vl", item.vendorLabel)
            .Set("di", item.dungeonId)
            .Set("dn", item.dungeonName)
            .Set("dr", item.dungeonRaid)
            .Set("ds", item.dungeonSupported)
            .Set("sb", uint32(item.suggestedBots))
            .Set("nd", item.hasNode)
            .Set("nsk", uint32(item.nodeSkill))
            .Set("nrq", uint32(item.nodeRequired))
            .Set("fi", item.hasFish)
            .Set("fsk", uint32(item.fishSkill))
            .Set("ct", item.containerName)
            .Set("low", item.lowYield)
            .Set("farm", item.farmable));
    }
    SendBlock(accountId, "FARM_ITEMS", records, Message("FARM_ITEMS_BEGIN").Set("q", text).Set("g", g ? uint32(*g) : 0u));
    Ack(accountId, r);
}

void GadvProtocol::SendFarmOrders(uint32 accountId, AdventureGuild const& guild)
{
    std::vector<Message> records;
    for (GuildFarmOrderView const& view : sFarming.DescribeOrders(guild))
        records.push_back(Message("FORDER")
            .Set("id", view.order.id)
            .Set("item", view.order.item)
            .Set("n", view.itemName)
            .Set("q", view.quality)
            .Set("have", view.have)
            .Set("tgt", view.order.targetStock)
            .Set("cnt", uint32(view.order.botCount))
            .Set("asgn", JoinGuidCounters(view.order.assigned))
            .Set("asgnn", view.assignedNames)
            .Set("act", view.activeNames)
            .Set("src", view.sourceTag)
            .Set("mode", view.sourceMode)
            .Set("grp", view.order.eliteGroup)
            .Set("di", view.dungeonId)
            .Set("dn", view.dungeonName)
            .Set("dr", view.dungeonRaid)
            .Set("note", view.note));
    SendBlock(accountId, "FARM_ORDERS", records, Message("FARM_ORDERS_BEGIN"));
}

void GadvProtocol::PushFarmOrders(AdventureGuild const& guild)
{
    if (FindConnectedLink(guild.ownerAccount))
        SendFarmOrders(guild.ownerAccount, guild);
}

void GadvProtocol::OnFarmOrderAdd(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    std::optional<int64> const item = message.GetInt("item");
    if (!item || *item <= 0)
    {
        Error(accountId, r, "BAD_REQUEST", "FARM_ORDER_ADD needs an item id.");
        return;
    }
    uint32 const targetStock = uint32(std::max<int64>(0, message.GetInt("tgt").value_or(0)));
    uint8 const botCount = uint8(std::clamp<int64>(message.GetInt("cnt").value_or(1), 1, Farming::MaxBotsPerOrder));
    std::vector<ObjectGuid> const assigned = ParseGuidList(message.GetString("bots"));
    FarmSource const source = Farming::ParseSourceMode(message.GetString("src"));
    std::string code;
    std::string text;
    if (!sFarming.AddOrder(guild, uint32(*item), targetStock, botCount, assigned, source, code, text))
    {
        Error(accountId, r, code, text);
        return;
    }
    SendFarmOrders(accountId, guild);
    Ack(accountId, r);
}

void GadvProtocol::OnFarmOrderDelete(uint32 accountId, AdventureGuild& guild, Message const& message)
{
    std::optional<int64> const r = message.GetInt("r");
    std::optional<int64> const id = message.GetInt("id");
    std::string text;
    if (!id || *id <= 0 || !sFarming.RemoveOrder(guild, uint32(*id), text))
    {
        Error(accountId, r, "FARM_ORDER_INVALID", text.empty() ? "FARM_ORDER_DEL needs an order id." : text);
        return;
    }
    SendFarmOrders(accountId, guild);
    Ack(accountId, r);
}
