// A C++ app that shows its figures through the backend ends when none of them is
// in a window any more: the backend tells it, once.  The handlers run here as the
// backend runs them, on a DaemonContext, with the app and its window on socket
// pairs.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

#include "daemon/agent_message_handler.hpp"
#include "daemon/daemon_server.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/process_manager.hpp"
#include "daemon/session_graph.hpp"
#include "daemon/topic_registry.hpp"
#include "daemon/window_feed.hpp"
#include "ipc/codec.hpp"
#include "ipc/transport.hpp"
#include "sockets.hpp"

using namespace spectra;

namespace
{

struct FakeBackend
{
    daemon::SessionGraph            graph;
    daemon::FigureStore             model;
    daemon::WindowFeed              feed{model};
    daemon::ProcessManager          processes;
    std::vector<daemon::ClientSlot> clients;
    std::atomic<bool>               running{true};
    daemon::TopicRegistry           topics;
    daemon::DaemonContext
        ctx{graph, model, feed, processes, clients, running, topics, true, nullptr, {}, nullptr};

    FakeBackend() { processes.set_agent_path("spectra-window-that-does-not-exist"); }

    // The other end of a new client.
    std::unique_ptr<ipc::Connection> connect(daemon::ClientType type)
    {
        int fds[2] = {-1, -1};
        EXPECT_TRUE(test::roomy_socketpair(fds));
        daemon::ClientSlot slot;
        slot.conn             = std::make_unique<ipc::Connection>(fds[0]);
        slot.handshake_done   = true;
        slot.client_type      = type;
        slot.is_source_client = type == daemon::ClientType::APP;
        clients.push_back(std::move(slot));
        return std::make_unique<ipc::Connection>(fds[1]);
    }
};

bool has_message(const ipc::Connection& conn)
{
    ipc::PollSocket socket{.fd = conn.fd()};
    return ipc::poll_sockets({&socket, 1}, 0) == 1;
}

// A C++ app with one figure, in a window of its own.
struct FakeApp
{
    explicit FakeApp(FakeBackend& backend) : b(backend), conn(b.connect(daemon::ClientType::APP))
    {
        const size_t slot = b.clients.size() - 1;
        // It has just connected: its first window is still to come.
        daemon::end_apps_without_windows(b.ctx);
        EXPECT_FALSE(has_message(*conn));

        const auto                before = b.graph.all_window_ids();
        ipc::StateSnapshotPayload snap;
        snap.figures.resize(1);
        snap.figures[0].figure_id = 100;
        ipc::Message m;
        m.header.type = ipc::MessageType::STATE_SNAPSHOT;
        m.payload     = ipc::encode_state_snapshot(snap);
        daemon::handle_state_snapshot(b.ctx, b.clients[slot], m);

        // The window is starting.
        daemon::end_apps_without_windows(b.ctx);
        EXPECT_FALSE(has_message(*conn));

        window_conn = b.connect(daemon::ClientType::AGENT);
        window_slot = b.clients.size() - 1;
        for (const auto id : b.graph.all_window_ids())
        {
            if (std::find(before.begin(), before.end(), id) == before.end())
                b.clients[window_slot].window_id = id;
        }
        EXPECT_NE(b.clients[window_slot].window_id, ipc::INVALID_WINDOW);
    }

    void user_closes_window()
    {
        ipc::Message m;
        m.header.type = ipc::MessageType::EVT_WINDOW;
        daemon::handle_evt_window(b.ctx, b.clients[window_slot], m);
        b.clients[window_slot].window_id = ipc::INVALID_WINDOW;
    }

    void window_crashes()
    {
        b.clients[window_slot].conn->close();
        daemon::release_client_slot(b.ctx, b.clients[window_slot], "agent_lost");
    }

    // Whether the backend tells it to end now.
    bool is_told_to_end()
    {
        daemon::end_apps_without_windows(b.ctx);
        if (!has_message(*conn))
            return false;
        const auto told = conn->recv();
        return told && told->header.type == ipc::MessageType::CMD_CLOSE_WINDOW;
    }

    FakeBackend&                     b;
    std::unique_ptr<ipc::Connection> conn;
    std::unique_ptr<ipc::Connection> window_conn;
    size_t                           window_slot = 0;
};

}   // namespace

TEST(AppWindows, AnAppIsToldToEndWhenItsLastWindowCloses)
{
    FakeBackend b;
    FakeApp     app(b);
    EXPECT_FALSE(app.is_told_to_end());

    app.user_closes_window();
    EXPECT_TRUE(app.is_told_to_end());
    EXPECT_FALSE(app.is_told_to_end()) << "told twice";
}

TEST(AppWindows, AnAppLivesOnWhileAnotherWindowShowsItsFigures)
{
    FakeBackend b;
    FakeApp     first(b);
    FakeApp     second(b);

    // The figure of the closed window moves to the other one.
    first.user_closes_window();
    EXPECT_FALSE(first.is_told_to_end());
    EXPECT_FALSE(second.is_told_to_end());

    second.user_closes_window();
    daemon::end_apps_without_windows(b.ctx);
    EXPECT_TRUE(has_message(*first.conn));
    EXPECT_TRUE(has_message(*second.conn));
}

TEST(AppWindows, AnAppEndsWhenItsWindowCrashesThoughAnotherAppHasOne)
{
    FakeBackend b;
    FakeApp     first(b);
    FakeApp     second(b);

    first.window_crashes();
    EXPECT_TRUE(first.is_told_to_end());
    EXPECT_FALSE(second.is_told_to_end());
}
