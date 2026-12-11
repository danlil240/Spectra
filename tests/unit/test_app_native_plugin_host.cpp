// The app's NativePluginHost: redraw requests may come from any thread (a
// plugin's executor or I/O thread); the main loop takes them on its own.

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "adapters/data_source_registry.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "ui/app/app_native_plugin_host.hpp"
#include "ui/app/file_open_handlers.hpp"

using namespace spectra;

TEST(AppNativePluginHost, RedrawFromManyThreads)
{
    logs::LogReaderRegistry logs;
    DataSourceRegistry      sources;
    FileOpenHandlers        files;
    std::atomic<int>        wakes{0};
    AppNativePluginHost     host(logs, sources, files, [&] { wakes.fetch_add(1); });

    EXPECT_FALSE(host.take_redraw_request().has_value());

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back(
            [&]
            {
                for (int i = 0; i < 1000; ++i)
                    host.request_redraw("t");
            });
    for (auto& th : threads)
        th.join();

    EXPECT_GT(wakes.load(), 0);
    const auto reason = host.take_redraw_request();
    ASSERT_TRUE(reason.has_value());
    EXPECT_EQ(*reason, "t");
    EXPECT_FALSE(host.take_redraw_request().has_value());
}

TEST(AppNativePluginHost, NullReasonAndNoWakeFunction)
{
    logs::LogReaderRegistry logs;
    DataSourceRegistry      sources;
    FileOpenHandlers        files;
    AppNativePluginHost     host(logs, sources, files, {});
    host.request_redraw(nullptr);
    const auto reason = host.take_redraw_request();
    ASSERT_TRUE(reason.has_value());
    EXPECT_EQ(*reason, "native plugin");
}
