#include <chrono>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

#include "daemon/process_manager.hpp"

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
    pid_t pid = pm.spawn_agent();
    EXPECT_EQ(pid, -1);
    EXPECT_EQ(pm.process_count(), 0u);
}

TEST(ProcessManager, SpawnFailsWithBadPath)
{
    ProcessManager pm;
    pm.set_agent_path("/nonexistent/spectra-window-fake");
    pm.set_socket_path("/tmp/test.sock");
    pid_t pid = pm.spawn_agent();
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
static std::vector<pid_t> reap(ProcessManager& pm, size_t count)
{
    std::vector<pid_t> all;
    const auto         deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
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

    pid_t pid = pm.spawn_agent();
    EXPECT_GT(pid, 0);
    EXPECT_EQ(pm.process_count(), 1u);

    auto reaped = reap(pm, 1);
    EXPECT_EQ(reaped.size(), 1u);
    if (!reaped.empty())
    {
        EXPECT_EQ(reaped[0], pid);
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

    pm.spawn_agent();
    pm.spawn_agent();
    EXPECT_EQ(pm.process_count(), 2u);

    auto procs = pm.all_processes();
    EXPECT_EQ(procs.size(), 2u);

    EXPECT_EQ(reap(pm, 2).size(), 2u);
}

#endif   // __linux__ || _WIN32
