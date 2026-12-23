#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

#include "daemon/process_manager.hpp"
#include "platform/win32_process.hpp"

using namespace spectra::daemon;
using namespace spectra::ipc;

TEST(ProcessManager, DefaultState)
{
    ProcessManager pm;
    EXPECT_EQ(pm.process_count(), 0u);
    EXPECT_TRUE(pm.all_processes().empty());
    EXPECT_TRUE(pm.agent_path().empty());
}

TEST(ProcessManager, SetAgentPath)
{
    ProcessManager pm;
    pm.set_agent_path("/usr/bin/spectra-window");
    EXPECT_EQ(pm.agent_path(), "/usr/bin/spectra-window");
}

TEST(ProcessManager, SpawnFailsWithoutPaths)
{
    ProcessManager pm;
    // No agent_path or socket_path set
    pid_t pid = pm.spawn_agent_for_window(1);
    EXPECT_EQ(pid, -1);
    EXPECT_EQ(pm.process_count(), 0u);
}

TEST(ProcessManager, SpawnFailsWithBadPath)
{
    ProcessManager pm;
    pm.set_agent_path("/nonexistent/spectra-window-fake");
    pm.set_socket_path("/tmp/test.sock");
    pid_t pid = pm.spawn_agent_for_window(1);
    EXPECT_EQ(pid, -1);
    EXPECT_EQ(pm.process_count(), 0u);
}

TEST(ProcessManager, SetWindowId)
{
    ProcessManager pm;
    // Can't set window ID for non-existent process — should not crash
    pm.set_window_id(12345, 42);
    EXPECT_EQ(pm.pid_for_window(42), 0);
}

TEST(ProcessManager, PidForWindowNotFound)
{
    ProcessManager pm;
    EXPECT_EQ(pm.pid_for_window(999), 0);
}

TEST(ProcessManager, RemoveNonexistentProcess)
{
    ProcessManager pm;
    pm.remove_process(12345);   // Should not crash
    EXPECT_EQ(pm.process_count(), 0u);
}

TEST(ProcessManager, ReapFinishedEmpty)
{
    ProcessManager pm;
    auto           reaped = pm.reap_finished();
    EXPECT_TRUE(reaped.empty());
}

#if defined(__linux__) || defined(_WIN32)

    #ifdef _WIN32
// Ends at once: it does not know the arguments.
static const char* const QUICK_PROGRAM = "C:/Windows/System32/whoami.exe";
    #else
static const char* const QUICK_PROGRAM = "/bin/true";
    #endif

// Reaps until @p count processes ended, for at most five seconds.
static std::vector<ProcessManager::Ended> reap(ProcessManager& pm, size_t count)
{
    std::vector<ProcessManager::Ended> all;
    const auto                         deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (all.size() < count && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto some = pm.reap_finished();
        all.insert(all.end(), some.begin(), some.end());
    }
    return all;
}

TEST(ProcessManager, SpawnRealProcess)
{
    ProcessManager pm;
    pm.set_agent_path(QUICK_PROGRAM);
    pm.set_socket_path("/tmp/test-dummy.sock");

    pid_t pid = pm.spawn_agent_for_window(1);
    EXPECT_GT(pid, 0);
    EXPECT_EQ(pm.process_count(), 1u);

    auto reaped = reap(pm, 1);
    EXPECT_EQ(reaped.size(), 1u);
    if (!reaped.empty())
    {
        EXPECT_EQ(reaped[0].pid, pid);
        EXPECT_EQ(reaped[0].window_id, 1u);
        EXPECT_EQ(reaped[0].how.rfind("exit code ", 0), 0u) << reaped[0].how;
    }
    EXPECT_EQ(pm.process_count(), 0u);
}

TEST(ProcessManager, SpawnForWindow)
{
    ProcessManager pm;
    pm.set_agent_path(QUICK_PROGRAM);
    pm.set_socket_path("/tmp/test-dummy.sock");

    pid_t pid = pm.spawn_agent_for_window(42);
    EXPECT_GT(pid, 0);
    EXPECT_EQ(pm.pid_for_window(42), pid);

    EXPECT_EQ(reap(pm, 1).size(), 1u);
}

TEST(ProcessManager, AllProcesses)
{
    ProcessManager pm;
    pm.set_agent_path(QUICK_PROGRAM);
    pm.set_socket_path("/tmp/test-dummy.sock");

    pm.spawn_agent_for_window(1);
    pm.spawn_agent_for_window(2);
    EXPECT_EQ(pm.process_count(), 2u);

    auto procs = pm.all_processes();
    EXPECT_EQ(procs.size(), 2u);

    EXPECT_EQ(reap(pm, 2).size(), 2u);
}

#endif   // __linux__ || _WIN32

#ifdef _WIN32
TEST(Win32Process, QuotesArgumentsForTheCRuntime)
{
    // (No raw strings: MSVC fails on their quotes in a macro's arguments.)
    using spectra::platform::quoted_argument;
    EXPECT_EQ(quoted_argument(L"plain"), L"\"plain\"");
    EXPECT_EQ(quoted_argument(L"C:\\with space\\a.sock"), L"\"C:\\with space\\a.sock\"");
    EXPECT_EQ(quoted_argument(L"ends with \\"), L"\"ends with \\\\\"");
    EXPECT_EQ(quoted_argument(L"say \"hi\""), L"\"say \\\"hi\\\"\"");
    EXPECT_EQ(quoted_argument(L"a\\\"b"), L"\"a\\\\\\\"b\"");
}

TEST(Win32Process, AChildKeepsNoFileOfTheParentOpen)
{
    const auto path = std::filesystem::temp_directory_path()
                      / ("spectra-inherit-" + std::to_string(::_getpid()) + ".txt");
    std::ofstream     file(path);
    const std::string args[] = {"-n", "30", "127.0.0.1"};
    const auto child = spectra::platform::start_program("C:/Windows/System32/ping.exe", args);
    ASSERT_TRUE(child);
    EXPECT_FALSE(spectra::platform::has_ended(child));
    file.close();
    std::error_code ec;
    EXPECT_TRUE(std::filesystem::remove(path, ec)) << ec.message();

    spectra::platform::end_program(child);
    EXPECT_EQ(spectra::platform::wait_for_exit(child), 1);
    EXPECT_TRUE(spectra::platform::has_ended(child));
}
#endif
