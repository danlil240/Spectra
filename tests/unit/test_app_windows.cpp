// A C++ app that shows its figures through the backend ends when none of them is
// in a window any more: the backend tells it, once.  The handlers run here as the
// backend runs them, on a DaemonContext, with the app and its window on socket
// pairs.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <thread>
#include <vector>

#include "daemon/agent_message_handler.hpp"
#include "daemon/daemon_server.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/heartbeat_monitor.hpp"
#include "daemon/process_manager.hpp"
#include "daemon/session_graph.hpp"
#include "daemon/topic_registry.hpp"
#include "daemon/window_feed.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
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
        slot.conn->set_buffered_send({});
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

    void sends(const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
            daemon::handle_document_message(b.ctx, b.clients[slot], m);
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

TEST(AppWindows, ABusyWindowIsNotClosed)
{
    FakeBackend              b;
    FakeWindow               window = python_window(b);
    b.graph.claim_pending_agent(b.clients[0].conn->fd());
    daemon::HeartbeatMonitor monitor(std::chrono::milliseconds(1), std::chrono::milliseconds(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));   // and no heartbeat
    monitor.tick(b.ctx);
    ASSERT_EQ(b.clients.size(), 1u);
    EXPECT_TRUE(b.clients[0].conn->is_open());
    EXPECT_FALSE(b.graph.figures_for_window(b.clients[0].window_id).empty());
}

// An app draws faster than its window reads: what the window did not read does
// not pile up, and it ends with the app's figure as it is.
TEST(AppWindows, AWindowThatDoesNotReadGetsTheAppsNewestFigure)
{
    FakeBackend        b;
    FakeApp            app(b);
    Figure             figure;
    auto&              axes = figure.subplot(1, 1, 1);
    std::vector<float> values(200'000, 0.f);
    auto&              line = axes.line(values, values);
    app.sends(
        ipc::document_messages(*ipc::capture_figure_document(figure, FakeApp::FIGURE), 1, 0, 1));
    app.sends_its_figure();
    FakeWindow window(b, FakeApp::FIGURE);

    auto draws_frame = [&](int i)
    {
        values.assign(values.size(), float(i));
        line.set_y(values);
        axes.title("frame " + std::to_string(i));
        app.sends({ipc::properties_message(*ipc::capture_figure_document(figure, FakeApp::FIGURE),
                                           1,
                                           0,
                                           1)});
        for (const auto& block : ipc::series_samples(line, 0))
            app.sends({ipc::samples_message(FakeApp::FIGURE, block, 1, 0)});
        daemon::flush_due(b.ctx);
    };
    auto& to_window = *b.clients[window.slot].conn;
    int   frame     = 0;
    while (frame < 200)   // 160 MB
        draws_frame(++frame);
    EXPECT_FALSE(b.ctx.held_app_changes.empty());
    EXPECT_LE(to_window.unsent(), 2'000'000u) << "at most the frame under way";

    ipc::FigureDocument   shown;
    ipc::DocumentReceiver receiver;
    ipc::FigureSamples    samples;
    while (has_message(*window.conn) || to_window.unsent() > 0 || !b.ctx.held_app_changes.empty())
    {
        to_window.flush();
        daemon::flush_due(b.ctx);
        if (!has_message(*window.conn))
            continue;
        const auto m = window.conn->recv();
        ASSERT_TRUE(m);
        auto event = receiver.receive(*m);
        if (event && event->kind == ipc::DocumentReceiver::Event::Kind::Properties)
            shown.doc = event->document.doc;
        else if (event && event->kind == ipc::DocumentReceiver::Event::Kind::Samples)
            samples = event->samples;
    }
    EXPECT_EQ(shown.doc, ipc::encode_figure_doc(figure));
    Figure copy;
    auto&  copied = copy.subplot(1, 1, 1).line(values, std::vector<float>(values.size(), 0.f));
    samples.series_index = 0;
    ASSERT_TRUE(ipc::apply_figure_samples(copy, samples));
    EXPECT_EQ(copied.y_data().back(), 200.f);
}
