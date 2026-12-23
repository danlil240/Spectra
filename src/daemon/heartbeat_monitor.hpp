#pragma once

#include <chrono>

#include "daemon_server.hpp"

namespace spectra::daemon
{

// Periodically looks for windows that are gone and reaps ended child processes.
//
// A window is gone when its connection ends (the main loop sees that) or, if
// it never connected, when its process ended.  Missing heartbeats say nothing:
// a window that loads a large figure, waits for the graphics driver or is
// stopped in a debugger sends none, and shows its figures again afterwards.
class HeartbeatMonitor
{
   public:
    // @p agent_timeout: how long a window may take to connect when its process
    // is not known.
    explicit HeartbeatMonitor(
        std::chrono::milliseconds agent_timeout  = std::chrono::milliseconds(15000),
        std::chrono::milliseconds check_interval = std::chrono::milliseconds(5000));

    // Run a single tick: check stale agents and reap processes.
    // Call this from the main event loop on each iteration.
    void tick(DaemonContext& ctx);

   private:
    static constexpr auto REAP_INTERVAL = std::chrono::milliseconds(100);

    std::chrono::milliseconds             agent_timeout_;
    std::chrono::milliseconds             check_interval_;
    std::chrono::steady_clock::time_point last_check_;
    std::chrono::steady_clock::time_point last_reap_;
};

}   // namespace spectra::daemon
