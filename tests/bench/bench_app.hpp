// Shared App for GPU benchmarks.
//
// A benchmark must never report the time of a failed start: App::run()
// returns at once when App::ok() is false, which looks like a very fast frame.
// Every benchmark that builds an App checks it with app_failed().
//
// On Linux with the NVIDIA driver, a process can only create a limited number
// of VkInstances one after another (see the App class documentation): from
// the 27th, vkCreateInstance fails, or, when other Vulkan drivers such as
// Mesa's are installed, later Apps come up on another device (llvmpipe) after
// about 10.  app_failed() also catches that second case.
//
// So benchmarks that time rendering share one process-wide App instead of
// making one per iteration, and App start-up is timed in bench_startup only.
// The shared App is never deleted, like the one in the golden tests.

#pragma once

#include <benchmark/benchmark.h>
#include <spectra/spectra.hpp>
#include <string>
#include <vulkan/vulkan.h>

#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"

namespace spectra::bench
{

// Name of the Vulkan device the App renders on; empty for other backends.
inline std::string device_name(App& app)
{
    auto* vk = dynamic_cast<VulkanBackend*>(app.backend());
    if (!vk || vk->physical_device() == VK_NULL_HANDLE)
        return {};
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vk->physical_device(), &props);
    return props.deviceName;
}

// True (and the benchmark is marked as failed) when the App did not start, or
// started on a different device than the first App of this process.  Call it
// before the timing loop, or inside it followed by `break`.
inline bool app_failed(benchmark::State& state, App& app)
{
    if (!app.ok())
    {
        state.SkipWithError("spectra::App failed to start (App::ok() is false); see the log");
        return true;
    }
    static const std::string first_device = device_name(app);
    const std::string        device       = device_name(app);
    if (device != first_device)
    {
        state.SkipWithError("spectra::App started on '" + device + "', not on '" + first_device
                            + "' like the first App of this process");
        return true;
    }
    return false;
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
