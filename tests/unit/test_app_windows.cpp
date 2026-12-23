// A C++ app that shows its figures through the backend ends when the windows
// opened for them are closed: the backend tells it, once.  The handlers run
// here as the backend runs them, on a DaemonContext, with the app and a window
// on socket pairs.

#include <gtest/gtest.h>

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

}   // namespace

TEST(AppWindows, AnAppIsToldToEndWhenItsLastWindowCloses)
{
    FakeBackend b;
    const auto  app = b.connect(daemon::ClientType::APP);

    // It has just connected: its first window is still to come.
    daemon::end_apps_without_windows(b.ctx);
    EXPECT_FALSE(has_message(*app));

    b.processes.set_agent_path("spectra-window-that-does-not-exist");
    ipc::StateSnapshotPayload snap;
    snap.figures.resize(1);
    snap.figures[0].figure_id = 100;
    ipc::Message m;
    m.header.type = ipc::MessageType::STATE_SNAPSHOT;
    m.payload     = ipc::encode_state_snapshot(snap);
    daemon::handle_state_snapshot(b.ctx, b.clients[0], m);
    ASSERT_EQ(b.graph.all_window_ids().size(), 1u);

    // The window is starting, or open.
    daemon::end_apps_without_windows(b.ctx);
    EXPECT_FALSE(has_message(*app));

    const auto window      = b.connect(daemon::ClientType::AGENT);
    b.clients[1].window_id = b.graph.all_window_ids()[0];
    m.header.type          = ipc::MessageType::EVT_WINDOW;
    daemon::handle_evt_window(b.ctx, b.clients[1], m);
    daemon::end_apps_without_windows(b.ctx);
    ASSERT_TRUE(has_message(*app));
    const auto told = app->recv();
    ASSERT_TRUE(told);
    EXPECT_EQ(told->header.type, ipc::MessageType::CMD_CLOSE_WINDOW);

    daemon::end_apps_without_windows(b.ctx);
    EXPECT_FALSE(has_message(*app)) << "told twice";
}
