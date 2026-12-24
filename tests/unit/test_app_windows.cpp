// A C++ app that shows its figures through the backend ends when none of them is
// in a window any more: the backend tells it, once.  The handlers run here as the
// backend runs them, on a DaemonContext, with the app and its window on socket
// pairs.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <map>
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
#include "daemon/python_message_handler.hpp"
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
        slot.conn = std::make_unique<ipc::Connection>(fds[0]);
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

// Its figure was given to the other window, which did not show it: closing the
// figure from the program then closed that window.
TEST(AppWindows, TheFigureOfAClosedWindowGoesToNoOtherWindow)
{
    FakeBackend b;
    FakeApp     app(b);
    app.sends_its_figure();
    FakeWindow          window(b, FakeApp::FIGURE);
    FakeWindow          python = python_window(b);
    const ipc::WindowId other  = b.clients[python.slot].window_id;

    window.user_closes();
    EXPECT_FALSE(b.graph.any_in_window({FakeApp::FIGURE}));
    EXPECT_EQ(b.graph.figures_for_window(other).size(), 1u);
    EXPECT_FALSE(has_message(*python.conn));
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
    FakeBackend b;
    FakeWindow  window = python_window(b);
    b.graph.claim_pending_agent(b.clients[0].conn->fd());
    daemon::HeartbeatMonitor monitor(std::chrono::milliseconds(1), std::chrono::milliseconds(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));   // and no heartbeat
    monitor.tick(b.ctx);
    ASSERT_EQ(b.clients.size(), 1u);
    EXPECT_TRUE(b.clients[0].conn->is_open());
    EXPECT_FALSE(b.graph.figures_for_window(b.clients[0].window_id).empty());
}

namespace
{
// What @p client is told about a window that closed; empty when nothing.
std::string closed_reason(ipc::Connection& client)
{
    if (!has_message(client))
        return {};
    const auto m = client.recv();
    if (!m || m->header.type != ipc::MessageType::EVT_WINDOW_CLOSED)
        return {};
    const auto evt = ipc::decode_evt_window_closed(m->payload);
    return evt ? evt->reason : std::string{};
}
}   // namespace

// The client waits for its window in show(), and heard of it after 15 s, as if
// the user had closed it.
TEST(AppWindows, AWindowThatCannotStartIsReportedAsThat)
{
#ifdef _WIN32
    GTEST_SKIP() << "needs a program that ends at once whatever its arguments";
#else
    FakeBackend b;
    const auto  python = b.connect(daemon::ClientType::PYTHON);
    b.processes.set_agent_path("false");   // ends with code 1, before it connects
    b.processes.set_socket_path("/tmp/none.sock");
    b.graph.register_figure(7, "f");
    const auto wid = b.graph.add_agent(0, -1);
    b.graph.assign_figure(7, wid);
    ASSERT_GT(b.processes.spawn_agent_for_window(wid), 0);

    daemon::HeartbeatMonitor monitor;
    std::string              reason;
    const auto               end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (reason.empty() && std::chrono::steady_clock::now() < end)
    {
        monitor.tick(b.ctx);
        reason = closed_reason(*python);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(reason, "failed to start: exit code 1");
    EXPECT_TRUE(b.graph.is_empty());
#endif
}

TEST(AppWindows, AWindowLostBeforeItOpenedFailedToStart)
{
    FakeBackend b;
    const auto  python = b.connect(daemon::ClientType::PYTHON);
    {
        FakeWindow window = python_window(b);
        window.crashes();   // no Vulkan driver, say
        EXPECT_EQ(closed_reason(*python).rfind("failed to start", 0), 0u);
    }
    {
        FakeWindow window = python_window(b);
        daemon::handle_heartbeat(b.ctx, b.clients[window.slot], {});
        window.crashes();
        EXPECT_EQ(closed_reason(*python), "agent_lost");
    }
}

// Each window process takes the window it was spawned for.
TEST(AppWindows, AWindowProcessTakesItsOwnWindow)
{
    FakeBackend b;
    for (int i = 0; i < 5; ++i)
        b.graph.add_agent(0, -1);
    for (const ipc::WindowId wid : {3, 1, 5, 2, 4})
    {
        const size_t slot = b.clients.size();
        const auto   conn = b.connect(daemon::ClientType::AGENT);
        ipc::Message hello;
        hello.header.type      = ipc::MessageType::HELLO;
        hello.header.window_id = wid;
        ipc::HelloPayload p;
        p.protocol_major = ipc::PROTOCOL_MAJOR;
        p.protocol_minor = ipc::PROTOCOL_MINOR;
        p.agent_build    = "spectra-window/test";
        hello.payload    = ipc::encode_hello(p);
        daemon::handle_hello(b.ctx, b.clients[slot], hello);
        EXPECT_EQ(b.clients[slot].window_id, wid);
    }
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
        const auto m = test::receive(*window.conn, to_window);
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

namespace
{
// An app with one figure of one line, as App::run() sends it.
struct AppWithFigure : FakeApp
{
    AppWithFigure(FakeBackend& backend, const std::string& title) : FakeApp(backend)
    {
        axes = &figure.subplot(1, 1, 1);
        axes->line(std::vector<float>{0.f, 1.f}, std::vector<float>{2.f, 3.f});
        axes->title(title);
        sends(ipc::document_messages(document(), 1, 0, 1));
        sends_its_figure();
    }

    ipc::FigureDocument document() const { return *ipc::capture_figure_document(figure, FIGURE); }

    // The id the backend gave its figure.
    uint64_t id() const { return b.clients[slot].app_figures.at(0); }

    Figure figure;
    Axes*  axes = nullptr;
};

std::string title_of(FakeBackend& b, uint64_t figure_id)
{
    const Figure* f = b.model.live_figure(figure_id);
    return f && !f->axes().empty() ? f->axes()[0]->title() : "(no axes)";
}
}   // namespace

// Every app numbers its figures from 100.  An app that joined replaced all
// figures the backend had, and every second one got an empty window.
TEST(AppWindows, AppsAndOtherClientsKeepTheirFigures)
{
    FakeBackend    b;
    const uint64_t python = b.model.create_figure("python");
    b.model.add_axes(python);
    AppWithFigure one(b, "one");
    AppWithFigure two(b, "two");
    AppWithFigure three(b, "three");

    EXPECT_TRUE(b.model.has_figure(python));
    ASSERT_EQ(b.model.figure_count(), 4u);
    EXPECT_EQ(title_of(b, one.id()), "one");
    EXPECT_EQ(title_of(b, two.id()), "two");
    EXPECT_EQ(title_of(b, three.id()), "three");

    // Its changes reach its own figure.
    two.axes->title("changed");
    two.sends({ipc::properties_message(two.document(), 1, 0, 1)});
    EXPECT_EQ(title_of(b, two.id()), "changed");
    EXPECT_EQ(title_of(b, one.id()), "one");
}

// A tab, or one window of a process with several, closed by the user.
TEST(AppWindows, AFigureClosedInAWindowThatStaysIsReported)
{
    FakeBackend   b;
    AppWithFigure app(b, "app");
    FakeWindow    window(b, app.id());
    const auto    wid    = b.clients[window.slot].window_id;
    const auto    python = b.connect(daemon::ClientType::PYTHON);
    const auto    tab    = b.model.create_figure("tab");
    b.graph.register_figure(tab, "tab");
    b.graph.assign_figure(tab, wid);

    ipc::Message m;
    m.header.type = ipc::MessageType::REQ_CLOSE_FIGURE;
    m.payload     = ipc::encode_req_close_figure({tab});
    daemon::handle_client_request(b.ctx, b.clients[window.slot], m);

    ASSERT_TRUE(has_message(*python));
    const auto told = python->recv();
    ASSERT_EQ(told->header.type, ipc::MessageType::EVT_WINDOW_CLOSED);
    EXPECT_EQ(ipc::decode_evt_window_closed(told->payload)->figure_id, tab);
    EXPECT_FALSE(has_message(*window.conn)) << "the window is told to close";
    EXPECT_EQ(b.graph.figures_for_window(wid), std::vector<uint64_t>{app.id()});
    EXPECT_TRUE(b.model.has_figure(tab));
}

TEST(AppWindows, AnAppHearsOfItsOwnFigureByItsOwnId)
{
    FakeBackend   b;
    AppWithFigure one(b, "one");
    AppWithFigure two(b, "two");
    FakeWindow    window(b, two.id());

    ipc::StateDiffPayload diff;
    ipc::DiffOp           op;
    op.type         = ipc::DiffOp::Type::SET_ANIM_PLAYBACK;
    op.figure_id    = two.id();
    op.series_index = 1;
    diff.ops.push_back(op);
    ipc::Message m;
    m.header.type = ipc::MessageType::STATE_DIFF;
    m.payload     = ipc::encode_state_diff(diff);
    daemon::handle_state_diff(b.ctx, b.clients[window.slot], m);

    EXPECT_FALSE(has_message(*one.conn));
    ASSERT_TRUE(has_message(*two.conn));
    const auto told = ipc::decode_state_diff(two.conn->recv()->payload);
    ASSERT_TRUE(told);
    ASSERT_EQ(told->ops.size(), 1u);
    EXPECT_EQ(told->ops[0].figure_id, FakeApp::FIGURE);
}

TEST(AppWindows, TheFigureOfAnEndedAppGoesWithItsWindow)
{
    FakeBackend   b;
    AppWithFigure app(b, "app");
    const auto    id = app.id();
    FakeWindow    window(b, id);
    b.clients[app.slot].conn->close();
    daemon::release_client_slot(b.ctx, b.clients[app.slot], "source_disconnected");
    daemon::drop_ended_figures(b.ctx);
    EXPECT_TRUE(b.model.has_figure(id)) << "its window still shows it";
    window.user_closes();
    daemon::drop_ended_figures(b.ctx);
    EXPECT_FALSE(b.model.has_figure(id));
}

// A window that stays after its script or app ended drew at full speed for ever.
TEST(AppWindows, AWindowIsAtRestWhenItsClientIsGone)
{
    FakeBackend   b;
    AppWithFigure app(b, "app");
    FakeWindow    window(b, app.id());
    const auto    python_slot = b.clients.size();
    const auto    python      = b.connect(daemon::ClientType::PYTHON);
    const auto    figure      = b.model.create_figure("live");
    b.graph.register_figure(figure, "live");
    b.graph.assign_figure(figure, b.clients[window.slot].window_id);
    b.clients[python_slot].live_figures.insert(figure);
    daemon::set_live_fps(b.ctx, figure, true, 30.0f);
    daemon::set_live_fps(b.ctx, app.id(), true, 60.0f);

    auto rates = [&]
    {
        std::map<uint64_t, double> fps;
        while (has_message(*window.conn))
        {
            const auto m = window.conn->recv();
            if (!m || m->header.type != ipc::MessageType::STATE_DIFF)
                continue;
            const auto diff = ipc::decode_state_diff(m->payload);
            for (const auto& op : diff->ops)
                if (op.type == ipc::DiffOp::Type::SET_LIVE_FPS)
                    fps[op.figure_id] = op.bool_val ? op.f1 : 0.0;
        }
        return fps;
    };
    using Rates = std::map<uint64_t, double>;
    EXPECT_EQ(rates(), (Rates{{figure, 30.0}, {app.id(), 60.0}}));
    b.clients[python_slot].conn->close();
    daemon::release_client_slot(b.ctx, b.clients[python_slot], "agent_lost");
    EXPECT_EQ(rates(), (Rates{{figure, 0.0}}));
    const auto app_figure = app.id();
    b.clients[app.slot].conn->close();
    daemon::release_client_slot(b.ctx, b.clients[app.slot], "source_disconnected");
    EXPECT_EQ(rates(), (Rates{{app_figure, 0.0}}));
}
