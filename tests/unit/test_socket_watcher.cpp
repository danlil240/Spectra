// SocketWatcher: ends the rest of an idle window process when the backend sends
// something, once per arm(), without reading from the socket.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "agent/socket_watcher.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"
#include "sockets.hpp"

using namespace spectra;
using Clock = std::chrono::steady_clock;

namespace
{

class SocketWatcherTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.listen(ipc::default_socket_path()));
        window_ = ipc::Client::connect(ipc::default_socket_path());
        ASSERT_NE(window_, nullptr);
        backend_ = server_.accept();
        ASSERT_NE(backend_, nullptr);
    }
    void TearDown() override { server_.close(); }

    void send()
    {
        ipc::Message m;
        m.header.type = ipc::MessageType::EVT_HEARTBEAT;
        m.payload     = {1, 2, 3};
        ASSERT_TRUE(backend_->send(m));
    }
    bool wait_for_wakes(int n, std::chrono::milliseconds limit = std::chrono::seconds(5)) const
    {
        for (const auto end = Clock::now() + limit; Clock::now() < end;)
        {
            if (wakes_ >= n)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return wakes_ >= n;
    }

    test::ScopedRuntimeDir           runtime_dir_;
    ipc::Server                      server_;
    std::unique_ptr<ipc::Connection> window_, backend_;
    std::atomic<int>                 wakes_{0};
};

}   // namespace

TEST_F(SocketWatcherTest, WakesOncePerArmAndLeavesTheMessage)
{
    agent::SocketWatcher watcher(window_->fd(), [this]() { ++wakes_; });
    watcher.arm();
    EXPECT_FALSE(wait_for_wakes(1, std::chrono::milliseconds(150))) << "nothing was sent";
    send();
    ASSERT_TRUE(wait_for_wakes(1));

    // Unread data must not keep waking (that would spin a busy loop).
    EXPECT_FALSE(wait_for_wakes(2, std::chrono::milliseconds(150)));
    const auto msg = window_->recv();
    ASSERT_TRUE(msg.has_value());
    EXPECT_EQ(msg->payload.size(), 3u);

    watcher.arm();
    send();
    EXPECT_TRUE(wait_for_wakes(2));

    // Armed with a message still there: that one counts.
    watcher.arm();
    EXPECT_TRUE(wait_for_wakes(3));
}

TEST_F(SocketWatcherTest, WakesWhenTheBackendGoesAway)
{
    agent::SocketWatcher watcher(window_->fd(), [this]() { ++wakes_; });
    watcher.arm();
    backend_.reset();
    EXPECT_TRUE(wait_for_wakes(1));
}

TEST_F(SocketWatcherTest, StopsWhileWaiting)
{
    const auto start = Clock::now();
    {
        agent::SocketWatcher watcher(window_->fd(), [this]() { ++wakes_; });
        watcher.arm();
        agent::SocketWatcher never_armed(window_->fd(), [this]() { ++wakes_; });
    }
    EXPECT_LT(Clock::now() - start, std::chrono::seconds(5));
    EXPECT_EQ(wakes_, 0);
}
