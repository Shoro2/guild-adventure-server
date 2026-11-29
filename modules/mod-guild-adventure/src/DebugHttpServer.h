/*
 * DebugHttpServer: local-only (127.0.0.1) Boost.Beast HTTP/1.1 JSON debug & blackbox RPC server
 * for development and unattended soak testing (tools/analysis/watch_bots.py).
 *
 * Disabled by default (GuildAdventure.DebugHttp.Port = 0). Always binds strictly to 127.0.0.1.
 * Every world-state read is marshaled synchronously onto the world thread via ProcessWorldQueue().
 */

#ifndef MOD_GUILD_ADVENTURE_DEBUG_HTTP_SERVER_H
#define MOD_GUILD_ADVENTURE_DEBUG_HTTP_SERVER_H

#include "Define.h"
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace GuildAdventure
{
    class DebugHttpServer
    {
    public:
        static DebugHttpServer& Instance();

        void Start(uint16 port);
        void Stop();

        // Called on every WorldScript::OnUpdate tick to run marshaled HTTP requests on the world thread.
        void ProcessWorldQueue();

        [[nodiscard]] bool IsRunning() const { return _running.load(std::memory_order_relaxed); }
        [[nodiscard]] uint16 GetPort() const { return _port; }

    private:
        DebugHttpServer() = default;
        ~DebugHttpServer();

        struct Response
        {
            int status = 200;
            std::string body;
        };

        void ThreadLoop();
        Response Dispatch(std::string const& method, std::string const& target, std::string const& body);
        Response RunOnWorldThread(std::function<Response()> fn);

        std::atomic<bool> _running{ false };
        uint16 _port = 0;
        std::thread _thread;

        struct Impl;
        std::mutex _implMutex;
        Impl* _impl = nullptr;

        std::mutex _queueMutex;
        std::deque<std::function<void()>> _worldQueue;
    };
}

#define sDebugHttpServer GuildAdventure::DebugHttpServer::Instance()

#endif
