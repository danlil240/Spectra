#include "heartbeat_monitor.hpp"

#include <spectra/logger.hpp>

namespace spectra::daemon
{

HeartbeatMonitor::HeartbeatMonitor(std::chrono::milliseconds agent_timeout,
                                   std::chrono::milliseconds check_interval)
    : agent_timeout_(agent_timeout),
      check_interval_(check_interval),
      last_check_(std::chrono::steady_clock::now())
{
}

void HeartbeatMonitor::tick(DaemonContext& ctx)
{
    auto now = std::chrono::steady_clock::now();

    // A window whose process ended before it connected (no display, a library
    // missing) closes now: a client may wait for it in show().
    if (now - last_reap_ >= REAP_INTERVAL)
    {
        last_reap_ = now;
        for (const auto& ended : ctx.proc_mgr.reap_finished())
        {
            const AgentEntry* window = ctx.graph.agent(ended.window_id);
            if (!window || window->connection_fd != -1)
                continue;
            SPECTRA_LOG_WARN("daemon", "Window {} ended early: {}", ended.window_id, ended.how);
            ctx.closing_windows.erase(ended.window_id);
            for (auto fid : ctx.graph.remove_agent(ended.window_id))
                notify_python_window_closed(ctx,
                                            fid,
                                            ended.window_id,
                                            failed_to_start(ended.how));
        }
    }

    if (now - last_check_ < check_interval_)
        return;
    last_check_ = now;

    // Windows that did not connect
    for (auto wid : ctx.graph.stale_agents(agent_timeout_))
    {
        if (ctx.proc_mgr.pid_for_window(wid) != 0)
            continue;   // its process runs: a slow start
        SPECTRA_LOG_WARN("daemon", "Window {} did not connect", wid);

        auto orphaned = ctx.graph.remove_agent(wid);

        // Notify Python clients about closed figures
        for (auto fid : orphaned)
            notify_python_window_closed(ctx, fid, wid, failed_to_start("it did not connect"));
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
