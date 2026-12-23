// A C++ app that shows its figures through the backend ends when none of them is
// in a window any more: the backend tells it, once.  The handlers run here as the
// backend runs them, on a DaemonContext, with the app and its window on socket
// pairs.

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

// A window that shows one figure.
struct FakeWindow
{
    // Takes the window of @p figure_id, which is starting.
    FakeWindow(FakeBackend& backend, uint64_t figure_id)
        : b(backend), slot(b.clients.size()), conn(b.connect(daemon::ClientType::AGENT))
    {
        for (const auto id : b.graph.all_window_ids())
        {
            if (b.graph.figures_for_window(id) == std::vector<uint64_t>{figure_id})
                b.clients[slot].window_id = id;
        }
        EXPECT_NE(b.clients[slot].window_id, ipc::INVALID_WINDOW);
    }

    void user_closes()
    {
        ipc::Message m;
        m.header.type = ipc::MessageType::EVT_WINDOW;
        daemon::handle_evt_window(b.ctx, b.clients[slot], m);
        b.clients[slot].window_id = ipc::INVALID_WINDOW;
    }

    void crashes()
    {
        b.clients[slot].conn->close();
        daemon::release_client_slot(b.ctx, b.clients[slot], "agent_lost");
    }

    FakeBackend&                     b;
    size_t                           slot;
    std::unique_ptr<ipc::Connection> conn;
};

// A C++ app that sends one figure.
struct FakeApp
{
    static constexpr uint64_t FIGURE = 100;

    explicit FakeApp(FakeBackend& backend)
        : b(backend), slot(b.clients.size()), conn(b.connect(daemon::ClientType::APP))
    {
    }

    void sends_its_figure()
    {
        ipc::StateSnapshotPayload snap;
        snap.figures.resize(1);
        snap.figures[0].figure_id = FIGURE;
        ipc::Message m;
        m.header.type = ipc::MessageType::STATE_SNAPSHOT;
        m.payload     = ipc::encode_state_snapshot(snap);
        daemon::handle_state_snapshot(b.ctx, b.clients[slot], m);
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
    size_t                           slot;
    std::unique_ptr<ipc::Connection> conn;
};

// The window of a Python session that uses the same backend.
FakeWindow python_window(FakeBackend& b)
{
    constexpr uint64_t FIGURE = 200;
    b.graph.register_figure(FIGURE, "Python");
    EXPECT_TRUE(b.graph.assign_figure(FIGURE, b.graph.add_agent(0, -1)));
    return {b, FIGURE};
}

}   // namespace

TEST(AppWindows, AnAppIsToldToEndWhenItsLastWindowCloses)
{
    FakeBackend b;
    FakeApp     app(b);
    EXPECT_FALSE(app.is_told_to_end()) << "its first window is still to come";
    app.sends_its_figure();
    EXPECT_FALSE(app.is_told_to_end()) << "its window is starting";
    FakeWindow window(b, FakeApp::FIGURE);
    EXPECT_FALSE(app.is_told_to_end());

    window.user_closes();
    EXPECT_TRUE(app.is_told_to_end());
    EXPECT_FALSE(app.is_told_to_end()) << "told twice";
}

TEST(AppWindows, AnAppLivesOnWhileAnotherWindowShowsItsFigure)
{
    FakeBackend b;
    FakeApp     app(b);
    app.sends_its_figure();
    FakeWindow window(b, FakeApp::FIGURE);
    FakeWindow python = python_window(b);

    window.user_closes();   // its figure moves to the other window
    EXPECT_FALSE(app.is_told_to_end());
    python.user_closes();
    EXPECT_TRUE(app.is_told_to_end());
}

TEST(AppWindows, AnAppEndsWhenItsWindowCrashesBesideAnotherWindow)
{
    FakeBackend b;
    FakeApp     app(b);
    app.sends_its_figure();
    FakeWindow window(b, FakeApp::FIGURE);
    FakeWindow python = python_window(b);

    window.crashes();
    EXPECT_TRUE(app.is_told_to_end());
}
