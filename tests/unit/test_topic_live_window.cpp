// The live time window of topic plots: a topic opens with its latest seconds
// in view and follows new samples, the Topics panel sets the length and pauses,
// and topics whose x is not time show all their data.

#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "app/inproc_topic_server.hpp"
#include "core/time_zone.hpp"
#include "daemon/daemon_server.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/process_manager.hpp"
#include "daemon/session_graph.hpp"
#include "daemon/topic_message_handler.hpp"
#include "daemon/topic_registry.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "sockets.hpp"
#include "ui/overlay/live_status.hpp"
#include "ui/topics/topic_window.hpp"
#include "ui/topics/topics_panel.hpp"

using namespace spectra;

namespace
{

constexpr uint64_t PUBLISHER = 77;

// ─── In-process app: the panel, the server and one figure ──────────────────

class TopicPlot : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        auto fig = std::make_unique<Figure>();
        fig_     = fig.get();
        ax_      = &fig->subplot(1, 1, 1);
        fig_id_  = figures_.register_figure(std::move(fig));
        server_.wire_topics_panel(panel_, &figures_);
    }

    void publish(const std::string& topic, double x, double y, uint64_t owner = PUBLISHER)
    {
        daemon::TopicIngestBatch b;
        b.owner_id = owner;
        b.fields.push_back({topic, x, y});
        ASSERT_TRUE(server_.push(std::move(b)));
    }

    // Samples at 10 Hz from @p from up to and with @p to.
    void run(const std::string& topic, double from, double to, uint64_t owner = PUBLISHER)
    {
        const int n = static_cast<int>((to - from) * 10.0 + 0.5);
        for (int i = 0; i <= n; ++i)
            publish(topic, from + i * 0.1, static_cast<double>(i % 7), owner);
    }

    void plot(const std::string& topic) { ASSERT_TRUE(panel_.submit_subscribe(topic, fig_id_, 0)); }

    // What the main loop does each frame.
    void frame()
    {
        server_.drain_pending();
        for (const auto& s : ax_->series())
            s->commit_pending();
        if (ax_->topic_auto_zoom())
            ax_->topic_auto_zoom_tick();
    }

    void expect_x(double min, double max)
    {
        const AxisLimits x = ax_->x_limits();
        EXPECT_NEAR(x.min, min, 1e-6);
        EXPECT_NEAR(x.max, max, 1e-6);
    }

    FigureRegistry          figures_;
    InprocTopicServer       server_;
    ui::topics::TopicsPanel panel_;
    Figure*                 fig_    = nullptr;
    Axes*                   ax_     = nullptr;
    uint64_t                fig_id_ = 0;
};

}   // namespace

TEST_F(TopicPlot, OpensWithTheLatestTenSecondsAndFollows)
{
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    EXPECT_TRUE(ax_->is_presented_buffer_following());
    expect_x(20.0, 30.0);

    run("a", 30.1, 35.0);
    frame();
    expect_x(25.0, 35.0);
}

// A topic with Unix times opens with dates, in the default time zone; other times
// stay seconds.
TEST_F(TopicPlot, UnixTimesStartADateAxis)
{
    constexpr double T = 1766750000.0;
    set_default_time_zone("+02:00");
    run("a", T, T + 30.0);
    plot("a");
    frame();
    set_default_time_zone("UTC");
    EXPECT_TRUE(ax_->xaxis_datetime());
    EXPECT_EQ(fig_->time_zone(), "+02:00");
    expect_x(T + 20.0, T + 30.0);

    // Switched off by the user: later topics leave it off.
    ax_->xaxis_datetime(false);
    run("b", T, T + 31.0);
    plot("b");
    frame();
    EXPECT_FALSE(ax_->xaxis_datetime());
}

TEST_F(TopicPlot, OtherTimesAreNoDates)
{
    run("since_start", 0.0, 30.0);
    plot("since_start");
    frame();
    EXPECT_FALSE(ax_->xaxis_datetime());
    // Milliseconds are no Unix time in seconds.
    fig_->subplot(2, 1, 2);
    publish("ms", 1766750000000.0, 1.0);
    ASSERT_TRUE(panel_.submit_subscribe("ms", fig_id_, 1));
    frame();
    EXPECT_FALSE(fig_->axes()[1]->xaxis_datetime());
    EXPECT_EQ(fig_->time_zone(), "");
}

// A plot with data keeps its axis: its x may be anything.
TEST_F(TopicPlot, APlotWithDataKeepsItsAxis)
{
    ax_->line(std::vector<float>{0.0f, 9.0f}, std::vector<float>{0.0f, 1.0f});
    run("a", 1766750000.0, 1766750001.0);
    plot("a");
    frame();
    EXPECT_FALSE(ax_->xaxis_datetime());
}

TEST_F(TopicPlot, ReplacesTheFixedLimitsOfAPlot)
{
    std::vector<float> x{0.0f, 9.95f}, y{0.0f, 1.0f};
    ax_->line(x, y);
    ax_->xlim(0.0, 10.0);
    ax_->ylim(-1.5, 1.5);
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    expect_x(20.0, 30.0);
    EXPECT_GT(ax_->y_limits().max, 5.9) << "samples up to 6 are in view";
}

// The plot's own y limits stay when they show the topic: a curve with spikes
// would stretch an automatic range and flatten the topic.
TEST_F(TopicPlot, KeepsYLimitsThatShowTheTopic)
{
    std::vector<float> x{0.0f, 25.0f}, y{0.0f, 900.0f};
    ax_->line(x, y);
    ax_->ylim(-1.0, 8.0);
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    expect_x(20.0, 30.0);
    EXPECT_DOUBLE_EQ(ax_->y_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(ax_->y_limits().max, 8.0);
}

TEST_F(TopicPlot, KeepsTheWindowAPlotAlreadyHas)
{
    ax_->presented_buffer(3.0f);
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    EXPECT_FLOAT_EQ(ax_->presented_buffer_seconds(), 3.0f);
    expect_x(27.0, 30.0);
}

TEST_F(TopicPlot, OpensWithTheWindowChosenInThePanel)
{
    panel_.choose_window(30.0f, nullptr);
    run("a", 0.0, 60.0);
    plot("a");
    frame();
    expect_x(30.0, 60.0);
}

TEST_F(TopicPlot, AllDataChosenInThePanelFitsEverySample)
{
    panel_.choose_window(0.0f, nullptr);
    run("a", 0.0, 60.0);
    plot("a");
    frame();
    EXPECT_FALSE(ax_->has_presented_buffer());
    EXPECT_LE(ax_->x_limits().min, 0.0);
    EXPECT_GE(ax_->x_limits().max, 60.0);
}

// x goes round, as on an XY path: no time window.
TEST_F(TopicPlot, APathShowsAllItsData)
{
    for (int i = 0; i <= 200; ++i)
        publish("path", 50.0 * std::cos(i * 0.1), 50.0 * std::sin(i * 0.1));
    plot("path");
    frame();
    EXPECT_FALSE(ax_->has_presented_buffer());
    EXPECT_LE(ax_->x_limits().min, -49.0);
    EXPECT_GE(ax_->x_limits().max, 49.0);
}

TEST_F(TopicPlot, APathThatTurnsBackLaterShowsAllItsData)
{
    run("path", 0.0, 30.0);
    plot("path");
    frame();
    ASSERT_TRUE(ax_->has_presented_buffer());
    for (int i = 1; i <= 200; ++i)
        publish("path", 30.0 - i * 0.1, 1.0);
    frame();
    EXPECT_FALSE(ax_->has_presented_buffer());
    EXPECT_LE(ax_->x_limits().min, 10.0);
    EXPECT_GE(ax_->x_limits().max, 30.0);

    // Chosen by hand afterwards, a window stays.
    panel_.choose_window(5.0f, fig_);
    publish("path", 9.0, 1.0);
    frame();
    EXPECT_TRUE(ax_->has_presented_buffer());
}

TEST_F(TopicPlot, ALateSampleKeepsTheWindow)
{
    run("a", 0.0, 30.0);
    plot("a");
    publish("a", 29.5, 1.0);
    frame();
    EXPECT_TRUE(ax_->is_presented_buffer_following());
    expect_x(20.0, 30.0);
}

// A publisher that starts again counts x from 0: the window goes with it.
TEST_F(TopicPlot, FollowsAPublisherThatStartedAgain)
{
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    server_.mark_owner_offline(PUBLISHER);
    run("a", 0.0, 4.0, PUBLISHER + 1);
    frame();
    EXPECT_TRUE(ax_->is_presented_buffer_following());
    expect_x(-6.0, 4.0);
}

// A static curve that reaches further right must not hold the window back.
TEST_F(TopicPlot, FollowsTheTopicNotAStaticCurve)
{
    std::vector<float> x{0.0f, 1000.0f}, y{0.0f, 1.0f};
    ax_->line(x, y);
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    expect_x(20.0, 30.0);
    run("a", 30.1, 31.0);
    frame();
    expect_x(21.0, 31.0);
}

// Nor must the topic of a deleted line, whose publisher went further and stopped.
TEST_F(TopicPlot, ADeletedLineDoesNotHoldTheWindow)
{
    std::vector<float> x{0.0f, 1000.0f}, y{0.0f, 1.0f};
    ax_->line(x, y);
    run("a", 0.0, 500.0);
    plot("a");
    frame();
    ASSERT_TRUE(ax_->remove_series(1));
    frame();

    run("b", 0.0, 30.0, PUBLISHER + 1);
    plot("b");
    frame();
    expect_x(20.0, 30.0);
}

// Plots that share x share the right edge: the one whose topic is behind must
// not pull the others back.
TEST_F(TopicPlot, SharedXFollowsTheNewestTopicOfAllPlots)
{
    Axes& other = fig_->subplot(2, 1, 2);
    other.sharex(*ax_);
    run("fast", 0.0, 100.0);
    run("slow", 0.0, 10.0);
    ASSERT_TRUE(panel_.submit_subscribe("fast", fig_id_, 0));
    ASSERT_TRUE(panel_.submit_subscribe("slow", fig_id_, 1));
    frame();
    expect_x(90.0, 100.0);

    run("fast", 100.1, 101.0);
    run("slow", 10.1, 11.0);
    frame();
    expect_x(91.0, 101.0);
    EXPECT_NEAR(other.x_limits().max, 101.0, 1e-6);
}

TEST_F(TopicPlot, PausedPlotStaysStillWhileSamplesArrive)
{
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    ASSERT_TRUE(ui::toggle_live_follow(*fig_));
    run("a", 30.1, 42.0);
    frame();
    expect_x(20.0, 30.0);
    const auto st = ui::live_status(*fig_);
    EXPECT_TRUE(st.live);
    EXPECT_FALSE(st.following);
    EXPECT_NEAR(st.behind_seconds, 12.0, 1e-6);

    ASSERT_TRUE(ui::toggle_live_follow(*fig_));
    EXPECT_TRUE(ui::live_status(*fig_).following);
    expect_x(32.0, 42.0);
}

// A layout may be saved while its plot was paused: opened, it follows again.
TEST_F(TopicPlot, ALayoutWithAWindowOpensFollowing)
{
    ax_->presented_buffer(5.0f);
    ax_->xlim(100.0, 105.0);
    ax_->set_presented_buffer_right_edge(105.0);
    LineSeries& line = ax_->line();
    server_.bind_topic("a", fig_id_, 0, line);
    run("a", 0.0, 30.0);
    frame();
    EXPECT_FLOAT_EQ(ax_->presented_buffer_seconds(), 5.0f);
    expect_x(25.0, 30.0);
}

// ─── The panel's window setting ─────────────────────────────────────────────

TEST_F(TopicPlot, ChoosingAWindowChangesTheFigureAtOnce)
{
    run("a", 0.0, 60.0);
    plot("a");
    frame();
    EXPECT_EQ(ui::topics::topic_window(*fig_), 10.0f);

    panel_.choose_window(30.0f, fig_);
    EXPECT_EQ(ui::topics::topic_window(*fig_), 30.0f);
    expect_x(30.0, 60.0);

    panel_.choose_window(0.0f, fig_);
    EXPECT_EQ(ui::topics::topic_window(*fig_), 0.0f);
    EXPECT_LE(ax_->x_limits().min, 0.0);
    run("a", 60.1, 70.0);
    frame();
    EXPECT_GE(ax_->x_limits().max, 70.0) << "new data stays in view";

    panel_.choose_window(5.0f, fig_);
    expect_x(65.0, 70.0);
}

TEST_F(TopicPlot, ChoosingAWindowKeepsAPausedPlotPaused)
{
    run("a", 0.0, 60.0);
    plot("a");
    frame();
    ui::toggle_live_follow(*fig_);
    run("a", 60.1, 70.0);
    frame();
    panel_.choose_window(30.0f, fig_);
    EXPECT_FALSE(ax_->is_presented_buffer_following());
    expect_x(30.0, 60.0);
}

TEST_F(TopicPlot, ChoosingAWindowLeavesOtherPlotsAlone)
{
    Axes&              other = fig_->subplot(1, 2, 2);
    std::vector<float> x{0.0f, 100.0f}, y{0.0f, 1.0f};
    other.line(x, y);
    run("a", 0.0, 30.0);
    plot("a");
    frame();
    panel_.choose_window(5.0f, fig_);
    EXPECT_FALSE(other.has_presented_buffer());
}

TEST(TopicWindow, AFigureWithoutTopicsHasNone)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{0.f, 1.f});
    EXPECT_FALSE(ui::topics::topic_window(fig).has_value());
    EXPECT_FALSE(ui::live_status(fig).live);
    EXPECT_FALSE(ui::toggle_live_follow(fig));
}

TEST(TopicWindow, Labels)
{
    using ui::topics::window_label;
    EXPECT_EQ(window_label(5.0f), "5 s");
    EXPECT_EQ(window_label(7.25f), "7.2 s");
    EXPECT_EQ(window_label(60.0f), "1 min");
    EXPECT_EQ(window_label(300.0f), "5 min");
    EXPECT_EQ(window_label(95.0f), "95 s");
    EXPECT_EQ(window_label(7200.0f), "2 h");
    EXPECT_EQ(window_label(0.0f), "All data");
}

// ─── Topics of the backend (spectra-backend) ────────────────────────────────

namespace
{

struct FakeBackend
{
    daemon::SessionGraph            graph;
    daemon::FigureStore             store;
    daemon::WindowFeed              feed{store};
    daemon::ProcessManager          processes;
    std::vector<daemon::ClientSlot> clients;
    std::atomic<bool>               running{true};
    daemon::TopicRegistry           topics;
    daemon::DaemonContext
        ctx{graph, store, feed, processes, clients, running, topics, false, nullptr, {}, nullptr};
    std::unique_ptr<ipc::Connection> client;
    uint64_t                         figure = 0;

    FakeBackend()
    {
        int fds[2] = {-1, -1};
        EXPECT_TRUE(spectra::test::roomy_socketpair(fds));
        client = std::make_unique<ipc::Connection>(fds[1]);
        daemon::ClientSlot slot;
        slot.conn           = std::make_unique<ipc::Connection>(fds[0]);
        slot.handshake_done = true;
        slot.client_type    = daemon::ClientType::PYTHON;
        slot.client_id      = PUBLISHER;
        clients.push_back(std::move(slot));
        figure = store.create_figure("f");
        store.add_axes(figure);
        graph.register_figure(figure, "f");
        topics.declare("a", ipc::TopicKind::Scalar2D, "s", 4096, PUBLISHER);
    }

    void run(double from, double to, const std::string& topic = "a")
    {
        ipc::ReqPublishTopicSamplesPayload p;
        p.name = topic;
        for (int i = 0; i <= static_cast<int>((to - from) * 10.0 + 0.5); ++i)
            p.samples.insert(p.samples.end(), {from + i * 0.1, 1.0 * (i % 7)});
        ipc::Message m;
        m.header.type = ipc::MessageType::REQ_PUBLISH_TOPIC_SAMPLES;
        m.payload     = ipc::encode_req_publish_topic_samples(p);
        daemon::handle_req_publish_topic_samples(ctx, clients[0], m);
    }

    void subscribe(float live_window, const std::string& topic = "a", uint32_t axes = 0)
    {
        ipc::ReqSubscribeTopicPayload p;
        p.name        = topic;
        p.figure_id   = figure;
        p.axes_index  = axes;
        p.live_window = live_window;
        ipc::Message m;
        m.header.type = ipc::MessageType::REQ_SUBSCRIBE_TOPIC;
        m.payload     = ipc::encode_req_subscribe_topic(p);
        daemon::handle_req_subscribe_topic(ctx, clients[0], m);
    }

    // A second axes that shares x with the first, and a topic "slow" for it.
    void link_second_plot()
    {
        ASSERT_EQ(store.add_axes(figure, 2, 1, 2, false), 1u);
        const_cast<Figure*>(store.live_figure(figure))->share_x(ShareAxes::All);
        topics.declare("slow", ipc::TopicKind::Scalar2D, "s", 4096, PUBLISHER);
    }

    AxisLimits x() const
    {
        double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        EXPECT_TRUE(store.get_axis_limits(figure, 0, x0, x1, y0, y1));
        return {x0, x1};
    }
};

}   // namespace

TEST(BackendTopicWindow, TheRequestCarriesTheWindow)
{
    ipc::ReqSubscribeTopicPayload p;
    p.name        = "a";
    p.live_window = 12.5f;
    const auto d  = ipc::decode_req_subscribe_topic(ipc::encode_req_subscribe_topic(p));
    ASSERT_TRUE(d);
    EXPECT_FLOAT_EQ(d->live_window, 12.5f);
}

TEST(BackendTopicWindow, ShowsTheLatestSecondsAndFollows)
{
    FakeBackend b;
    b.run(0.0, 30.0);
    b.subscribe(10.0f);
    EXPECT_NEAR(b.x().min, 20.0, 1e-6);
    EXPECT_NEAR(b.x().max, 30.0, 1e-6);
    b.run(30.1, 35.0);
    EXPECT_NEAR(b.x().min, 25.0, 1e-6);
    EXPECT_NEAR(b.x().max, 35.0, 1e-6);
}

TEST(BackendTopicWindow, UnixTimesStartADateAxis)
{
    FakeBackend b;
    b.run(1766750000.0, 1766750030.0);
    b.subscribe(10.0f);
    const Figure* fig = b.store.live_figure(b.figure);
    ASSERT_NE(fig, nullptr);
    EXPECT_TRUE(fig->axes()[0]->xaxis_datetime());
    EXPECT_EQ(fig->time_zone(), "UTC");
}

TEST(BackendTopicWindow, TheFirstSampleOfAWaitingTopicStartsADateAxis)
{
    FakeBackend b;
    b.subscribe(10.0f);
    const Figure* fig = b.store.live_figure(b.figure);
    ASSERT_NE(fig, nullptr);
    EXPECT_FALSE(fig->axes()[0]->xaxis_datetime());
    b.run(1766750000.0, 1766750003.0);
    EXPECT_TRUE(fig->axes()[0]->xaxis_datetime());
}

TEST(BackendTopicWindow, WithoutAWindowTheAxesFitsAllData)
{
    FakeBackend b;
    b.run(0.0, 30.0);
    b.subscribe(0.0f);
    b.run(30.1, 35.0);
    EXPECT_LE(b.x().min, 0.0);
    EXPECT_GE(b.x().max, 35.0);
}

TEST(BackendTopicWindow, FollowsAPublisherThatStartedAgain)
{
    FakeBackend b;
    b.run(0.0, 30.0);
    b.subscribe(10.0f);
    b.topics.on_client_disconnect(PUBLISHER);
    b.topics.declare("a", ipc::TopicKind::Scalar2D, "s", 4096, PUBLISHER + 1);
    b.clients[0].client_id = PUBLISHER + 1;
    b.run(0.0, 4.0);
    EXPECT_NEAR(b.x().min, -6.0, 1e-6);
    EXPECT_NEAR(b.x().max, 4.0, 1e-6);
}

TEST(BackendTopicWindow, APathThatTurnsBackShowsAllItsData)
{
    FakeBackend b;
    b.run(0.0, 30.0);
    b.subscribe(10.0f);
    b.run(5.0, 6.0);
    EXPECT_LE(b.x().min, 0.0);
    EXPECT_GE(b.x().max, 30.0);
}

TEST(BackendTopicWindow, KeepsYLimitsThatShowTheTopic)
{
    for (const double top : {8.0, 3.0})
    {
        FakeBackend b;
        b.run(0.0, 30.0);   // y from 0 to 6
        b.store.set_axis_limits(b.figure, 0, 0.0, 1.0, -1.0, top);
        b.subscribe(10.0f);
        double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        ASSERT_TRUE(b.store.get_axis_limits(b.figure, 0, x0, x1, y0, y1));
        EXPECT_NEAR(x1, 30.0, 1e-6);
        if (top == 8.0)
            EXPECT_DOUBLE_EQ(y1, 8.0);
        else
            EXPECT_GT(y1, 5.9);
    }
}

// A window sets its own length on an axes that fitted all data: the backend
// stops fitting it, which would end the window with the next sample.
TEST(BackendTopicWindow, AWindowSetLaterEndsTheFit)
{
    FakeBackend b;
    b.run(0.0, 30.0);
    b.subscribe(0.0f);
    ASSERT_TRUE(b.store.follows_data(b.figure, 0));

    Axes chosen;
    chosen.presented_buffer(5.0f);
    const uint16_t prop = static_cast<uint16_t>(doc::AxesProp::LiveWindow);
    std::string    why;
    ASSERT_TRUE(b.store.set_properties(b.figure,
                                       ipc::PropertyNode::Axes,
                                       0,
                                       0,
                                       std::span(&prop, 1),
                                       doc::encode(doc::capture(chosen)),
                                       &why))
        << why;
    EXPECT_FALSE(b.store.follows_data(b.figure, 0));
}

// The panel finds the topic plots of a window by their series' data source.
TEST(BackendTopicWindow, TheSeriesNamesItsTopic)
{
    FakeBackend b;
    b.run(0.0, 1.0);
    b.subscribe(10.0f);
    EXPECT_EQ(b.store.series_data_binding(b.figure, 0), "topic://a");
}

// Plots that share x share the window: the topic that is behind must not pull
// the others back.
TEST(BackendTopicWindow, SharedXFollowsTheNewestTopicOfAllPlots)
{
    FakeBackend b;
    b.link_second_plot();
    b.run(0.0, 100.0);
    b.run(0.0, 10.0, "slow");
    b.subscribe(10.0f);
    b.subscribe(10.0f, "slow", 1);
    EXPECT_NEAR(b.x().max, 100.0, 1e-6);
    b.run(100.1, 101.0);
    b.run(10.1, 11.0, "slow");
    EXPECT_NEAR(b.x().min, 91.0, 1e-6);
    EXPECT_NEAR(b.x().max, 101.0, 1e-6);
}

// A plot that fitted all its data must not set the limits of the window that a
// linked plot turned on: that would pause it.
TEST(BackendTopicWindow, SharedXWindowIsNotPausedByAFittedPlot)
{
    FakeBackend b;
    b.link_second_plot();
    b.run(0.0, 100.0);
    b.run(0.0, 10.0, "slow");
    b.subscribe(0.0f, "slow", 1);
    b.subscribe(10.0f);
    b.run(10.1, 11.0, "slow");
    b.run(100.1, 101.0);
    EXPECT_NEAR(b.x().min, 91.0, 1e-6);
    EXPECT_NEAR(b.x().max, 101.0, 1e-6);
}
