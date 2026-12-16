// Shared App for GPU benchmarks.
//
// A benchmark must never report the time of a failed start: App::run()
// returns at once when App::ok() is false, which looks like a very fast frame.
// Every benchmark that builds an App checks it with app_failed().
//
// Benchmarks that time rendering share one process-wide App instead of making
// one per iteration.  With the NVIDIA driver on glibc 2.39 (Ubuntu 24.04) and
// Vulkan loader 1.3.275, vkCreateInstance fails with
// VK_ERROR_INCOMPATIBLE_DRIVER from about the 27th instance in a process (see
// the App class documentation), and a benchmark that creates an App per
// iteration reaches that within one run.  App start-up is timed in
// bench_startup only.
//
// The shared App is never deleted, like the one in the golden tests.

#pragma once

#include <benchmark/benchmark.h>
#include <spectra/spectra.hpp>

#include "render/renderer.hpp"

namespace spectra::bench
{

// True (and the benchmark is marked as failed) when the App did not start.
// Call it before the timing loop, or inside it followed by `break`.
inline bool app_failed(benchmark::State& state, const App& app)
{
    if (app.ok())
        return false;
    state.SkipWithError("spectra::App failed to start (App::ok() is false); see the log");
    return true;
}

// One headless App for the whole benchmark binary.
inline App& shared_app()
{
    static App* app = new App({.headless = true, .socket_path = ""});
    return *app;
}

// Remove a figure from the shared App after an iteration, so the next one
// starts from the same state.  The renderer drops its GPU data for the
// figure's axes and series before the figure is destroyed.
inline void remove_figure(App& app, Figure& fig)
{
    const FigureId id = app.figure_registry().find_id(&fig);
    if (id == INVALID_FIGURE_ID)
        return;
    if (auto* r = app.renderer())
    {
        for (auto& axes_ptr : fig.all_axes())
        {
            for (auto& ser_ptr : axes_ptr->series())
                r->notify_series_removed(ser_ptr.get());
            r->notify_axes_removed(axes_ptr.get());
        }
        r->notify_figure_removed(&fig);
    }
    app.figure_registry().unregister_figure(id);
}

}   // namespace spectra::bench
