#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/workspace/native_plugin.hpp"

namespace spectra
{

// What a native plugin sees of the app process (see native_plugin.hpp).
//
// request_redraw() may come from any thread (a plugin's executor or I/O
// thread): it only raises a flag and wakes the event loop.  The main loop
// takes the request with take_redraw_request() and marks its windows dirty
// on its own thread.
class AppNativePluginHost final : public NativePluginHost
{
   public:
    // `wake` interrupts the event loop's wait; it must be callable from any
    // thread (glfwPostEmptyEvent, SDL_PushEvent).  May be empty.
    AppNativePluginHost(logs::LogReaderRegistry& logs,
                        DataSourceRegistry&      sources,
                        FileOpenHandlers&        files,
                        std::function<void()>    wake);

    logs::LogReaderRegistry& log_readers() override { return logs_; }
    DataSourceRegistry&      data_sources() override { return sources_; }
    FileOpenHandlers&        file_open_handlers() override { return files_; }
    std::string              config_dir() const override;
    std::string_view         build_id() const override;
    void                     request_redraw(const char* reason) override;

    // The add-on the program was started for: its name, then its arguments
    // (AppConfig::addon_args).
    void set_launch_args(std::vector<std::string> args) { launch_args_ = std::move(args); }
    std::optional<std::vector<std::string>> launch_args(
        std::string_view plugin_name) const override;

    // Main thread: the reason of the first request since the last call, or
    // nullopt when there was none.
    std::optional<std::string> take_redraw_request();

   private:
    logs::LogReaderRegistry& logs_;
    DataSourceRegistry&      sources_;
    FileOpenHandlers&        files_;
    std::function<void()>    wake_;
    std::vector<std::string> launch_args_;

    std::atomic<bool> pending_{false};
    std::mutex        reason_mutex_;
    std::string       reason_;
};

}   // namespace spectra
