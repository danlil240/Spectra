#include "heartbeat_monitor.hpp"

#include <spectra/logger.hpp>

namespace spectra::daemon
{

HeartbeatMonitor::HeartbeatMonitor(std::chrono::milliseconds agent_timeout)
    : agent_timeout_(agent_timeout), last_check_(std::chrono::steady_clock::now())
{
}

void HeartbeatMonitor::tick(DaemonContext& ctx)
{
    auto now = std::chrono::steady_clock::now();
    if (now - last_check_ < CHECK_INTERVAL)
        return;
    last_check_ = now;

    // Check for stale agents
    auto stale = ctx.graph.stale_agents(agent_timeout_);
    for (auto wid : stale)
    {
        SPECTRA_LOG_WARN("daemon", "Stale agent detected: window={}", wid);

        auto orphaned = ctx.graph.remove_agent(wid);

        // Close the stale agent's connection. The graph entry is already gone,
        // so detach the slot from the window to avoid a second removal below.
        for (auto& c : ctx.clients)
        {
            if (c.window_id == wid && c.conn)
            {
                send_close_window(*c.conn, wid, ctx.graph.session_id(), "heartbeat_timeout");
                c.conn->close();
                c.window_id = ipc::INVALID_WINDOW;
                break;
            }
        }

        // Notify Python clients about closed figures
        for (auto fid : orphaned)
            notify_python_window_closed(ctx, fid, wid, "heartbeat_timeout");

        // Redistribute orphaned figures
        redistribute_orphaned_figures(ctx, orphaned);
    }

    // Remove closed connections. Release what each closed slot owns first
    // (agent graph entry, published topics) exactly like the main loop does.
    // A release may broadcast and thereby close further connections, so repeat
    // until no closed slot still owns anything.
    auto& clients = ctx.clients;
    for (bool released = true; released;)
    {
        released = false;
        for (auto& c : clients)
        {
            const bool closed = !c.conn || !c.conn->is_open();
            if (closed && (c.window_id != ipc::INVALID_WINDOW || c.client_id != 0))
            {
                release_client_slot(ctx, c, "agent_lost");
                released = true;
            }
        }
    }
    clients.erase(std::remove_if(clients.begin(),
                                 clients.end(),
                                 [](const ClientSlot& c) { return !c.conn || !c.conn->is_open(); }),
                  clients.end());

    // Reap zombie child processes
    auto reaped = ctx.proc_mgr.reap_finished();
    for (auto pid : reaped)
    {
        SPECTRA_LOG_DEBUG("daemon", "Reaped child process pid={}", pid);
        ctx.proc_mgr.remove_process(pid);
    }

    // Auto-spawned daemons exit when the session is empty. Manually started
    // daemons stay up as brokers until signaled.
    if (ctx.idle_exit && ctx.graph.is_empty())
    {
        bool has_keepalive_client = false;
        for (const auto& c : ctx.clients)
        {
            if (!c.conn || !c.conn->is_open())
                continue;
            if (c.client_type == ClientType::PYTHON || c.client_type == ClientType::PUBLISHER
                || c.client_type == ClientType::APP)
            {
                has_keepalive_client = true;
                break;
            }
        }
        if (!has_keepalive_client)
        {
            SPECTRA_LOG_INFO("daemon", "No agents, no Python clients — shutting down");
            ctx.running.store(false, std::memory_order_relaxed);
        }
    }
}

}   // namespace spectra::daemon
