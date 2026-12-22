#include "ui/app/app_native_plugin_host.hpp"

#include <utility>

#include "core/config_paths.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/workspace/host_build_id.hpp"

namespace spectra
{

AppNativePluginHost::AppNativePluginHost(logs::LogReaderRegistry& logs,
                                         DataSourceRegistry&      sources,
                                         FileOpenHandlers&        files,
                                         std::function<void()>    wake)
    : logs_(logs), sources_(sources), files_(files), wake_(std::move(wake))
{
}

std::string AppNativePluginHost::config_dir() const
{
    return user_config_dir().string();
}

std::string_view AppNativePluginHost::build_id() const
{
    return spectra_host_build_id();
}

std::optional<std::vector<std::string>> AppNativePluginHost::launch_args(
    std::string_view plugin_name) const
{
    if (launch_args_.empty() || !same_addon_name(launch_args_.front(), plugin_name))
        return std::nullopt;
    return std::vector<std::string>(launch_args_.begin() + 1, launch_args_.end());
}

void AppNativePluginHost::request_redraw(const char* reason)
{
    // Only the first request since the main loop last looked keeps its reason
    // and wakes the loop: a plugin may ask thousands of times a second.
    if (!pending_.exchange(true, std::memory_order_acq_rel))
    {
        {
            std::lock_guard lock(reason_mutex_);
            reason_ = reason ? reason : "native plugin";
        }
        if (wake_)
            wake_();
    }
}

std::optional<std::string> AppNativePluginHost::take_redraw_request()
{
    if (!pending_.load(std::memory_order_acquire))
        return std::nullopt;
    std::string reason;
    {
        std::lock_guard lock(reason_mutex_);
        reason = reason_.empty() ? std::string("native plugin") : std::move(reason_);
        reason_.clear();
        // Cleared under the lock: a request racing with this one either sets
        // its reason after we took ours (and stays pending) or before.
        pending_.store(false, std::memory_order_release);
    }
    return reason;
}

}   // namespace spectra
