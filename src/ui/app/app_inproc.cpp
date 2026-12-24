// app_inproc.cpp — In-process (single-process) run implementation.
// run_inproc() delegates to init_runtime/step/shutdown_runtime (app_step.cpp).

#include <spectra/app.hpp>
#include <spectra/logger.hpp>

#include "session_runtime.hpp"

namespace spectra
{

std::atomic<bool> App::s_exit_requested_{false};

void App::request_exit()
{
    s_exit_requested_.store(true, std::memory_order_relaxed);
}

void App::run_inproc()
{
    init_runtime();
    if (!runtime_)
        return;
    for (;;)
    {
        if (s_exit_requested_.load(std::memory_order_relaxed))
        {
            SPECTRA_LOG_INFO("app", "Exit requested (signal) — shutting down");
            break;
        }
        auto result = run_frame(SessionRuntime::IDLE_WAIT_S);
        if (result.should_exit)
            break;
    }
    shutdown_runtime();
}

}   // namespace spectra
