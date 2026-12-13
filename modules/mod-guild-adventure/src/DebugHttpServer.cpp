/*
 * DebugHttpServer implementation. See DebugHttpServer.h.
 */

#include "DebugHttpServer.h"
#include "BotTelemetry.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "JsonUtil.h"
#include "OrderService.h"
#include "RoadMap.h"
#include "RunTrace.h"
#include "DBCStores.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <future>
#include <optional>
#include <string_view>
#include <vector>

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;

using namespace GuildAdventure;

struct DebugHttpServer::Impl
{
    net::io_context ioc;
    tcp::acceptor acceptor{ ioc };
};

namespace
{
    std::optional<uint32> ParseUInt32(std::string_view sv)
    {
        if (sv.empty())
            return std::nullopt;
        uint32 v = 0;
        auto const res = std::from_chars(sv.data(), sv.data() + sv.size(), v);
        if (res.ec != std::errc() || res.ptr != sv.data() + sv.size())
            return std::nullopt;
        return v;
    }

    std::string LookupZoneName(uint32 zoneId)
    {
        if (AreaTableEntry const* ae = zoneId ? sAreaTableStore.LookupEntry(zoneId) : nullptr)
            if (char const* nm = GuildAdventure::DbcText(ae->area_name); nm[0])
                return nm;
        return "";
    }

    void WriteBotSummary(JsonWriter& w, AdventureGuild const& guild, GuildBot const& bot, Player* player,
        BotRuntime const* rt, bool isLeader, bool detailed)
    {
        w.BeginObject();
        w.FieldUInt("guid", bot.guid.GetCounter());
        w.FieldString("name", player->GetName());
        w.FieldUInt("guildOwner", guild.ownerAccount);
        w.FieldBool("isLeader", isLeader);
        w.FieldUInt("level", player->GetLevel());
        w.FieldUInt("class", player->getClass());
        w.FieldUInt("race", player->getRace());
        w.FieldUInt("map", player->GetMapId());
        w.FieldUInt("zoneId", player->GetZoneId());
        w.FieldString("zoneName", LookupZoneName(player->GetZoneId()));
        w.FieldDouble("x", player->GetPositionX());
        w.FieldDouble("y", player->GetPositionY());
        w.FieldDouble("z", player->GetPositionZ());
        w.FieldDouble("hpPct", player->GetHealthPct());
        w.FieldBool("alive", player->IsAlive());
        w.FieldBool("inCombat", player->IsInCombat());
        w.FieldBool("resting", rt && rt->rest.active);
        w.FieldString("order", ToToken(bot.order.type));
        w.FieldString("task", rt ? ToString(rt->task.kind) : "none");
        w.FieldUInt("questId", rt ? rt->task.questId : 0u);
        w.FieldString("targetName", rt ? rt->task.targetName : "");
        w.FieldString("why", rt ? rt->why : "");
        w.FieldUInt("deaths", bot.deaths);
        w.FieldUInt("kills", bot.kills);
        w.FieldUInt("oscBreaks", rt ? rt->total.oscBreaks : 0u);
        w.FieldUInt("turnBacks", rt ? rt->total.turnBacks : 0u);
        w.FieldDouble("walkedYards", rt ? rt->total.walkedYards : 0.0);
        w.FieldUInt("stoodMs", rt ? rt->total.stoodMs : 0u);
        if (detailed && rt)
        {
            w.FieldUInt("targetZone", rt->targetZone);
            w.FieldBool("ownSteps", rt->task.ownSteps);
            w.FieldBool("routeFound", rt->task.route.found);
            w.FieldUInt("routeIdx", rt->task.routeIndex);
            w.FieldUInt("routeTotal", uint32(rt->task.route.points.size()));
            w.FieldString("routeVia", rt->task.route.via);
            w.FieldBool("escapeActive", rt->escape.active);
        }
        w.EndObject();
    }
}

DebugHttpServer& DebugHttpServer::Instance()
{
    static DebugHttpServer instance;
    return instance;
}

DebugHttpServer::~DebugHttpServer()
{
    Stop();
}

void DebugHttpServer::Start(uint16 port)
{
    if (!port)
        return;
    bool expected = false;
    if (!_running.compare_exchange_strong(expected, true))
        return;
    _port = port;
    _thread = std::thread(&DebugHttpServer::ThreadLoop, this);
}

void DebugHttpServer::Stop()
{
    if (!_running.exchange(false))
        return;

    {
        std::lock_guard<std::mutex> lock(_implMutex);
        if (_impl)
        {
            Impl* impl = _impl;
            net::post(impl->ioc, [impl]()
            {
                beast::error_code ec;
                impl->acceptor.cancel(ec);
                impl->acceptor.close(ec);
                impl->ioc.stop();
            });
        }
    }

    // Drain any queued world tasks so waiting HTTP calls unblock immediately.
    ProcessWorldQueue();

    if (_thread.joinable())
        _thread.join();
}

void DebugHttpServer::ProcessWorldQueue()
{
    std::deque<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lock(_queueMutex);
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
            LOG_ERROR("module", "mod-guild-adventure: DebugHttpServer world task failed: {}", ex.what());
        }
    }
}

DebugHttpServer::Response DebugHttpServer::RunOnWorldThread(std::function<Response()> fn)
{
    if (!_running.load(std::memory_order_acquire))
        return Response{ 503, R"({"error":"shutting_down"})" };

    auto prom = std::make_shared<std::promise<Response>>();
    auto fut = prom->get_future();

    {
        std::lock_guard<std::mutex> lock(_queueMutex);
        _worldQueue.push_back([this, prom, f = std::move(fn)]() mutable
        {
            if (!_running.load(std::memory_order_acquire))
            {
                prom->set_value(Response{ 503, R"({"error":"shutting_down"})" });
                return;
            }
            try
            {
                prom->set_value(f());
            }
            catch (std::exception const& ex)
            {
                JsonWriter ew;
                ew.BeginObject();
                ew.FieldString("error", ex.what());
                ew.EndObject();
                prom->set_value(Response{ 500, ew.Take() });
            }
        });
    }

    if (fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready)
        return fut.get();

    return Response{ 504, R"({"error":"world_thread_timeout"})" };
}

DebugHttpServer::Response DebugHttpServer::Dispatch(std::string const& method, std::string const& target, std::string const& body)
{
    std::string_view path(target);
    std::string_view query;
    if (std::size_t const q = path.find('?'); q != std::string_view::npos)
    {
        query = path.substr(q + 1);
        path = path.substr(0, q);
    }

    if (method == "GET" && path == "/debug/health")
    {
        return RunOnWorldThread([]() -> Response
        {
            uint32 guilds = 0, onlineBots = 0;
            for (auto const& [owner, guild] : sGuildAdventureMgr.GetGuilds())
            {
                ++guilds;
                if (guild.leaderPlanned && sGuildBotHolder.GetPlannedPlayer(guild.leader))
                    ++onlineBots;
                for (auto const& entry : guild.bots)
                    if (sGuildBotHolder.GetPlannedPlayer(entry.second.guid))
                        ++onlineBots;
            }
            JsonWriter w(128);
            w.BeginObject();
            w.FieldBool("ok", true);
            w.FieldUInt("guilds", guilds);
            w.FieldUInt("online_bots", onlineBots);
            w.EndObject();
            return Response{ 200, w.Take() };
        });
    }

    if (method == "GET" && path == "/debug/bots")
    {
        return RunOnWorldThread([]() -> Response
        {
            JsonWriter w(2048);
            w.BeginObject();
            w.Key("bots");
            w.BeginArray();
            for (auto const& [owner, guild] : sGuildAdventureMgr.GetGuilds())
            {
                if (guild.leaderPlanned)
                    if (Player* p = sGuildBotHolder.GetPlannedPlayer(guild.leader))
                        WriteBotSummary(w, guild, guild.leaderPlan, p, sOrderService.GetRuntime(guild.leader), true, false);
                for (auto const& entry : guild.bots)
                    if (Player* p = sGuildBotHolder.GetPlannedPlayer(entry.second.guid))
                        WriteBotSummary(w, guild, entry.second, p, sOrderService.GetRuntime(entry.second.guid), false, false);
            }
            w.EndArray();
            w.EndObject();
            return Response{ 200, w.Take() };
        });
    }

    if (method == "GET" && path == "/debug/incidents")
    {
        std::size_t limit = 20;
        if (std::size_t const pos = query.find("limit="); pos != std::string_view::npos)
        {
            std::string_view val = query.substr(pos + 6);
            if (std::size_t const amp = val.find('&'); amp != std::string_view::npos)
                val = val.substr(0, amp);
            if (auto parsed = ParseUInt32(val))
                limit = std::clamp<std::size_t>(*parsed, 1, 100);
        }
        return RunOnWorldThread([limit]() -> Response
        {
            return Response{ 200, sBotTelemetry.BuildRecentIncidentsJson(limit) };
        });
    }

    if (method == "GET" && path == "/debug/trace")
    {
        return RunOnWorldThread([]() -> Response
        {
            return Response{ 200, sRunTrace.BuildStatusJson() };
        });
    }

    if (method == "POST" && path == "/debug/route")
    {
        auto parsed = ParseJson(body);
        if (!parsed || !parsed->IsObject())
            return Response{ 400, R"({"error":"invalid_json"})" };
        uint32 const mapId = parsed->Get("map") ? parsed->Get("map")->AsUInt32(0) : 0;
        float const fromX = parsed->Get("fromX") ? float(parsed->Get("fromX")->AsDouble()) : 0.0f;
        float const fromY = parsed->Get("fromY") ? float(parsed->Get("fromY")->AsDouble()) : 0.0f;
        float const fromZ = parsed->Get("fromZ") ? float(parsed->Get("fromZ")->AsDouble()) : 0.0f;
        float const toX = parsed->Get("toX") ? float(parsed->Get("toX")->AsDouble()) : 0.0f;
        float const toY = parsed->Get("toY") ? float(parsed->Get("toY")->AsDouble()) : 0.0f;
        float const toZ = parsed->Get("toZ") ? float(parsed->Get("toZ")->AsDouble()) : 0.0f;
        uint8 const level = uint8(std::clamp<uint32>(parsed->Get("level") ? parsed->Get("level")->AsUInt32(20) : 20, 1, 80));
        std::string const teamStr = parsed->Get("team") ? parsed->Get("team")->AsString("alliance") : "alliance";
        TeamId const team = (teamStr == "horde" || teamStr == "HORDE") ? TEAM_HORDE : TEAM_ALLIANCE;

        return RunOnWorldThread([=]() -> Response
        {
            RoadRoute const route = sRoadMap.FindRoute(mapId, fromX, fromY, fromZ, toX, toY, toZ, team, level);
            JsonWriter w(1024);
            w.BeginObject();
            w.FieldBool("found", route.found);
            w.FieldUInt("mapId", route.mapId);
            w.FieldDouble("length", route.length);
            w.FieldDouble("direct", route.direct);
            w.FieldUInt("danger", route.danger);
            w.FieldUInt("dangerBefore", route.dangerBefore);
            w.FieldUInt("crowd", route.crowd);
            w.FieldUInt("crowdLevel", route.crowdLevel);
            w.FieldBool("camp", route.camp);
            w.FieldUInt("nodes", route.nodes);
            w.FieldString("via", route.via);
            w.FieldUInt("pointCount", uint32(route.points.size()));
            w.Key("points");
            w.BeginArray();
            for (RoutePoint const& pt : route.points)
            {
                w.BeginObject();
                w.FieldDouble("x", pt.x);
                w.FieldDouble("y", pt.y);
                w.FieldDouble("z", pt.z);
                w.EndObject();
            }
            w.EndArray();
            w.EndObject();
            return Response{ 200, w.Take() };
        });
    }

    constexpr std::string_view BotPrefix = "/debug/bot/";
    if (method == "GET" && path.rfind(BotPrefix, 0) == 0)
    {
        std::string_view const rest = path.substr(BotPrefix.size());
        std::size_t const slash = rest.find('/');
        std::string_view const guidPart = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        std::string_view const subPart = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash);

        auto guidLow = ParseUInt32(guidPart);
        if (!guidLow || *guidLow == 0)
            return Response{ 400, R"({"error":"invalid_guid"})" };

        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(*guidLow);

        if (subPart.empty())
        {
            return RunOnWorldThread([guid]() -> Response
            {
                Player* player = ObjectAccessor::FindConnectedPlayer(guid);
                AdventureGuild const* guild = player ? sGuildAdventureMgr.FindGuildOfMember(guid) : nullptr;
                GuildBot const* bot = guild ? guild->FindPlanned(guid) : nullptr;
                if (!player || !guild || !bot)
                    return Response{ 404, R"({"error":"bot_not_online"})" };
                JsonWriter w(1024);
                WriteBotSummary(w, *guild, *bot, player, sOrderService.GetRuntime(guid), guild->leader == guid, true);
                return Response{ 200, w.Take() };
            });
        }

        if (subPart == "/blackbox")
        {
            return RunOnWorldThread([guid]() -> Response
            {
                Player* player = ObjectAccessor::FindConnectedPlayer(guid);
                if (!player)
                    return Response{ 404, R"({"error":"bot_not_online"})" };
                return Response{ 200, sBotTelemetry.BuildBlackboxJson(player, sOrderService.GetRuntime(guid), "http_rpc", "", nullptr) };
            });
        }
    }

    return Response{ 404, R"({"error":"not_found"})" };
}

void DebugHttpServer::ThreadLoop()
{
    try
    {
        Impl impl;
        // Strict loopback bind (127.0.0.1 only) — dev/soak testing only, never exposed on public interfaces.
        tcp::endpoint const ep(net::ip::address_v4::loopback(), _port);
        impl.acceptor.open(ep.protocol());
        impl.acceptor.set_option(net::socket_base::reuse_address(true));
        impl.acceptor.bind(ep);
        impl.acceptor.listen(net::socket_base::max_listen_connections);

        {
            std::lock_guard<std::mutex> lock(_implMutex);
            _impl = &impl;
        }

        LOG_INFO("module", "mod-guild-adventure: local debug HTTP RPC listening on 127.0.0.1:{} (dev/test only)", _port);

        std::function<void()> doAccept;
        doAccept = [&]()
        {
            impl.acceptor.async_accept([&](beast::error_code ec, tcp::socket socket)
            {
                if (ec || !_running.load(std::memory_order_acquire))
                    return;

                try
                {
                    beast::tcp_stream stream(std::move(socket));
                    stream.expires_after(std::chrono::seconds(5));

                    beast::flat_buffer buffer;
                    http::request<http::string_body> req;
                    http::read(stream, buffer, req);

                    Response const rpcRes = Dispatch(
                        std::string(req.method_string()),
                        std::string(req.target()),
                        req.body());

                    http::response<http::string_body> res{ http::int_to_status(rpcRes.status), req.version() };
                    res.set(http::field::server, "mod-guild-adventure-debug");
                    res.set(http::field::content_type, "application/json");
                    res.set(http::field::connection, "close");
                    res.body() = rpcRes.body;
                    res.prepare_payload();

                    http::write(stream, res);

                    beast::error_code shutEc;
                    stream.socket().shutdown(tcp::socket::shutdown_send, shutEc);
                }
                catch (std::exception const& ex)
                {
                    LOG_DEBUG("module", "mod-guild-adventure: DebugHttpServer request error: {}", ex.what());
                }

                if (_running.load(std::memory_order_acquire))
                    doAccept();
            });
        };

        doAccept();
        impl.ioc.run();

        {
            std::lock_guard<std::mutex> lock(_implMutex);
            _impl = nullptr;
        }
        LOG_INFO("module", "mod-guild-adventure: local debug HTTP RPC stopped");
    }
    catch (std::exception const& ex)
    {
        {
            std::lock_guard<std::mutex> lock(_implMutex);
            _impl = nullptr;
        }
        _running.store(false, std::memory_order_release);
        LOG_ERROR("module", "mod-guild-adventure: local debug HTTP RPC failed on 127.0.0.1:{}: {}", _port, ex.what());
    }
}
