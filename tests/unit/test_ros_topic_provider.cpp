// Live ROS topics in the main app: the Data sidebar's "ROS 2 topics" provider
// and the live plots it feeds (one RosLivePlots per window over the process's
// RosCore).
//
// Needs a ROS 2 runtime: the tests create nodes, publish and subscribe.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <set>
#include <rclcpp/rclcpp.hpp>
#include <geometry_msgs/msg/point_stamped.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <std_msgs/msg/float64.hpp>
#include <string>
#include <thread>
#include <vector>

#include "bag_player.hpp"
#include "plugin/ros_bag_transport.hpp"
#include "plugin/ros_expressions.hpp"
#include "plugin/ros_live_plots.hpp"
#include "plugin/ros_plots_panel.hpp"
#include "plugin/ros_recording.hpp"
#include "plugin/ros_topic_provider.hpp"
#include "ros_core.hpp"
#include "topic_subscription_hub.hpp"
#ifdef SPECTRA_ROS2_BAG
    #include "float64_test_bag.hpp"
#endif
#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

using namespace spectra;
using namespace spectra::adapters::ros2;
using spectra::ui::data_sidebar::DataSource;

namespace
{

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = std::chrono::seconds(5))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return pred();
}

int64_t node_now_ns(RosCore& core)
{
    return core.bridge()->node()->now().nanoseconds();
}

class RosTopicProviderTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        RosCoreConfig cfg;
        cfg.node_name = "ros_topic_provider_test";
        core_         = std::make_unique<RosCore>(cfg);
        ASSERT_TRUE(core_->init(0, nullptr));
        ASSERT_TRUE(core_->start());
        origin_ns_ = node_now_ns(*core_);
        pub_node_  = rclcpp::Node::make_shared("ros_topic_provider_pub");
    }
    void TearDown() override
    {
        pub_node_.reset();
        core_->shutdown();
        core_.reset();
    }

    // A Float64 publisher, once discovery knows its topic (and the core has
    // passed the event on).
    template <class Msg = std_msgs::msg::Float64>
    typename rclcpp::Publisher<Msg>::SharedPtr publisher(const std::string& topic)
    {
        auto pub = pub_node_->create_publisher<Msg>(topic, 100);
        EXPECT_TRUE(wait_for(
            [&]
            {
                core_->discovery()->refresh();
                return !core_->topic_type(topic).empty();
            }));
        core_->poll();
        return pub;
    }
    void publish(rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr& pub, double v)
    {
        std_msgs::msg::Float64 msg;
        msg.data = v;
        pub->publish(msg);
    }
    // Tell the core about a topic as discovery would.
    void known(const std::string& topic, const std::string& type)
    {
        RosTopicEvent ev;
        ev.info.name  = topic;
        ev.info.types = {type};
        ev.added      = true;
        core_->queue_topic_event(ev);
        core_->poll();
    }
    // Wait until the subscription is matched with the test's publisher.
    void wait_matched(rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr& pub)
    {
        ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() > 0; }));
    }
    // Tick until the line has `n` points.
    bool tick_until(RosLivePlots& plots, Figure& fig, LineSeries& line, size_t n)
    {
        Figure* shown[] = {&fig};
        return wait_for(
            [&]
            {
                plots.tick(shown);
                return line.point_count() >= n;
            });
    }

    std::unique_ptr<RosCore> core_;
    int64_t                  origin_ns_ = 0;
    rclcpp::Node::SharedPtr  pub_node_;
};

const DataSource* find_source(const std::vector<DataSource>& sources, const std::string& name)
{
    for (const auto& s : sources)
        if (s.name == name)
            return &s;
    return nullptr;
}

}   // namespace

TEST_F(RosTopicProviderTest, ListsDiscoveredTopicsWithNumericFields)
{
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    EXPECT_EQ(provider.id(), "ros_topics");
    EXPECT_EQ(provider.title(), "ROS 2 topics");

    known("/tp/twist", "geometry_msgs/msg/Twist");
    std::vector<DataSource> sources;
    provider.list_sources(sources);
    const DataSource* src = find_source(sources, "/tp/twist");
    ASSERT_NE(src, nullptr);
    EXPECT_EQ(src->detail, "geometry_msgs/msg/Twist");
    EXPECT_EQ(src->state, DataSource::State::Stopped);
    ASSERT_EQ(src->fields.size(), 6u);
    std::vector<std::string> paths;
    for (const auto& f : src->fields)
        paths.push_back(f.group + "." + f.name);
    EXPECT_EQ(paths,
              (std::vector<std::string>{"linear.x",
                                        "linear.y",
                                        "linear.z",
                                        "angular.x",
                                        "angular.y",
                                        "angular.z"}));
    EXPECT_EQ(src->key, RosTopicProvider::key_for("/tp/twist"));
}

// A live plot in a figure the window does not show (another tab) keeps
// recording; only a shown figure that grew asks for a redraw.
TEST_F(RosTopicProviderTest, HiddenFigureKeepsRecording)
{
    auto             pub = publisher("/tp/hidden");
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    Figure           plotted;
    Figure           other;
    Axes&            ax = plotted.subplot(1, 1, 1);
    other.subplot(1, 1, 1);

    ui::data_sidebar::PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider.plot_topic_field("/tp/hidden", "data", target).ok);
    auto* line = dynamic_cast<LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);

    wait_matched(pub);
    for (double v : {1.0, 2.0, 3.0})
        publish(pub, v);
    Figure* shown[] = {&other};
    Figure* all[]   = {&plotted, &other};
    bool    redraw  = false;
    EXPECT_TRUE(wait_for(
        [&]
        {
            redraw = redraw || plots.tick(shown, all);
            return line->point_count() >= 3;
        }));
    EXPECT_EQ(line->point_count(), 3u);
    EXPECT_FALSE(redraw);
}

// A window at rest looks for data only now and then: a message for a plot on screen wakes it,
// once until it has looked.  A plot in another tab does not.
TEST_F(RosTopicProviderTest, AMessageForAShownPlotWakesTheWindow)
{
    auto             pub = publisher("/tp/wake");
    std::atomic<int> woken{0};
    RosLivePlots     plots(*core_, origin_ns_);
    plots.set_wake([&] { ++woken; });
    RosTopicProvider provider(*core_, plots);
    Figure           plotted;
    Figure           other;
    Axes&            ax = plotted.subplot(1, 1, 1);
    other.subplot(1, 1, 1);
    ui::data_sidebar::PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider.plot_topic_field("/tp/wake", "data", target).ok);
    auto* line = dynamic_cast<LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    wait_matched(pub);

    Figure* all[]     = {&plotted, &other};
    Figure* hidden[]  = {&other};
    Figure* visible[] = {&plotted};
    plots.tick(hidden, all);
    publish(pub, 1.0);
    ASSERT_TRUE(wait_for(
        [&]
        {
            plots.tick(hidden, all);
            return line->point_count() == 1;
        }));
    EXPECT_EQ(woken, 0);

    plots.tick(visible, all);
    for (double v : {2.0, 3.0, 4.0})
        publish(pub, v);
    EXPECT_TRUE(wait_for([&] { return woken > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(woken, 1);

    plots.tick(visible, all);
    EXPECT_EQ(line->point_count(), 4u);
    publish(pub, 5.0);
    EXPECT_TRUE(wait_for([&] { return woken == 2; }));
}

TEST_F(RosTopicProviderTest, PlotAppendsReceivedSamples)
{
    auto             pub = publisher("/tp/f");
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    Figure           fig;
    Axes&            ax = fig.subplot(1, 1, 1);

    ui::data_sidebar::PlotTarget target;
    target.axes    = &ax;
    const auto res = provider.plot_field(RosTopicProvider::key_for("/tp/f"),
                                         RosTopicProvider::key_for("data"),
                                         target);
    ASSERT_TRUE(res.ok) << res.message;
    ASSERT_EQ(ax.series().size(), 1u);
    auto* line = dynamic_cast<LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    EXPECT_TRUE(ax.has_presented_buffer());

    wait_matched(pub);
    for (double v : {1.0, 2.0, 3.0})
    {
        publish(pub, v);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(tick_until(plots, fig, *line, 3));
    ASSERT_EQ(line->point_count(), 3u);
    const auto y = line->y_data();
    EXPECT_FLOAT_EQ(y[0], 1.0f);
    EXPECT_FLOAT_EQ(y[1], 2.0f);
    EXPECT_FLOAT_EQ(y[2], 3.0f);
    const auto x = line->x_data();
    EXPECT_GE(line->x_offset() + x[0], 0.0);
    EXPECT_LT(x[0], x[1]);
    EXPECT_LT(x[1], x[2]);

    std::vector<DataSource> sources;
    provider.list_sources(sources);
    const DataSource* src = find_source(sources, "/tp/f");
    ASSERT_NE(src, nullptr);
    EXPECT_EQ(src->state, DataSource::State::Running);
}

TEST_F(RosTopicProviderTest, NoAxesAsksForAFigure)
{
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    known("/tp/none", "std_msgs/msg/Float64");
    const auto res = provider.plot_field(RosTopicProvider::key_for("/tp/none"),
                                         RosTopicProvider::key_for("data"),
                                         ui::data_sidebar::PlotTarget{});
    EXPECT_FALSE(res.ok);
    EXPECT_EQ(res.message, "Open or create a figure first");
    EXPECT_EQ(plots.feed_count(), 0u);
}

TEST_F(RosTopicProviderTest, GapInsertsNaNAndSilenceIsFaulted)
{
    auto         pub = publisher("/tp/gap");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax = fig.subplot(1, 1, 1);
    std::string  error;
    LineSeries*  line = plots.plot("/tp/gap", "data", ax, error);
    ASSERT_NE(line, nullptr) << error;
    wait_matched(pub);

    auto run = [&](int n)
    {
        for (int i = 0; i < n; ++i)
        {
            publish(pub, 1.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));   // 50 Hz
        }
    };
    run(25);
    ASSERT_TRUE(tick_until(plots, fig, *line, 25));
    EXPECT_EQ(plots.state("/tp/gap", plots.now_s()), RosLivePlots::State::Running);

    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    EXPECT_EQ(plots.state("/tp/gap", plots.now_s()), RosLivePlots::State::Faulted);

    run(25);
    ASSERT_TRUE(tick_until(plots, fig, *line, 51));
    const auto y   = line->y_data();
    const auto nan = std::count_if(y.begin(), y.end(), [](float v) { return std::isnan(v); });
    EXPECT_EQ(nan, 1);
    EXPECT_EQ(plots.state("/tp/gap", plots.now_s()), RosLivePlots::State::Running);
}

// The picture of a dead node stood still as that of a constant value does.
TEST_F(RosTopicProviderTest, TheWindowGoesOnWhileTheTopicIsSilent)
{
    auto         pub   = publisher("/tp/dead");
    auto         other = publisher("/tp/alive");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax = fig.subplot(2, 1, 1);
    Axes&        bx = fig.subplot(2, 1, 2);
    std::string  error;
    LineSeries*  line  = plots.plot("/tp/dead", "data", ax, error);
    LineSeries*  alive = plots.plot("/tp/alive", "data", bx, error);
    ASSERT_NE(line, nullptr) << error;
    ASSERT_NE(alive, nullptr) << error;
    wait_matched(pub);
    wait_matched(other);
    auto run = [&](bool dead, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            if (!dead)
                publish(pub, 1.0);
            publish(other, 1.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    };
    run(false, 25);
    ASSERT_TRUE(tick_until(plots, fig, *line, 25));
    const double last = line->x_offset() + line->x_at(24);
    EXPECT_NEAR(ax.x_limits().max, last, 1e-6);

    run(true, 75);   // 1.5 s
    Figure* shown[] = {&fig};
    EXPECT_TRUE(plots.tick(shown));
    EXPECT_NEAR(ax.x_limits().max, plots.now_s(), 0.1);
    EXPECT_GT(ax.x_limits().max, last + 1.4);
    EXPECT_GT(ax.presented_buffer_silence(), 1.4);
    EXPECT_EQ(bx.presented_buffer_silence(), 0.0);
    EXPECT_EQ(line->point_count(), 25u);

    // A paused view stays where it is.
    ax.xlim(0.0, 1.0);
    plots.tick(shown);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 1.0);
    ax.resume_follow();
    plots.tick(shown);

    run(false, 5);
    ASSERT_TRUE(tick_until(plots, fig, *line, 31));   // with the break
    EXPECT_EQ(ax.presented_buffer_silence(), 0.0);
    EXPECT_NEAR(ax.x_limits().max, line->x_offset() + line->x_at(line->point_count() - 1), 1e-6);
}

// Every sample got the same time: a vertical line.
TEST_F(RosTopicProviderTest, SamplesWaitForSimulatedTime)
{
    RosCoreConfig cfg;
    cfg.node_name    = "ros_topic_provider_sim";
    cfg.use_sim_time = true;
    RosCore sim(cfg);
    ASSERT_TRUE(sim.init(0, nullptr));
    ASSERT_TRUE(sim.start());
    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>("/tp/sim", 100);
    ASSERT_TRUE(wait_for(
        [&]
        {
            sim.discovery()->refresh();
            return !sim.topic_type("/tp/sim").empty();
        }));
    sim.poll();
    RosLivePlots plots(sim, 0);
    Figure       fig;
    Figure*      shown[] = {&fig};
    Axes&        ax      = fig.subplot(1, 1, 1);
    std::string  error;
    LineSeries*  line = plots.plot("/tp/sim", "data", ax, error);
    ASSERT_NE(line, nullptr) << error;
    wait_matched(pub);

    auto run = [&](int n, rclcpp::Publisher<rosgraph_msgs::msg::Clock>* clock, int from_ms)
    {
        for (int i = 0; i < n; ++i)
        {
            if (clock)
            {
                rosgraph_msgs::msg::Clock msg;
                msg.clock.sec     = 100 + (from_ms + i * 20) / 1000;
                msg.clock.nanosec = static_cast<uint32_t>((from_ms + i * 20) % 1000) * 1'000'000u;
                clock->publish(msg);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            publish(pub, 1.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            plots.tick(shown);
        }
    };
    run(20, nullptr, 0);
    EXPECT_TRUE(plots.clock_stands());
    EXPECT_EQ(line->point_count(), 0u);
    EXPECT_EQ(plots.note(ax), "Waiting for /clock: simulated time stands still");

    auto clock =
        pub_node_->create_publisher<rosgraph_msgs::msg::Clock>("/clock",
                                                               rclcpp::QoS(1).best_effort());
    ASSERT_TRUE(wait_for([&] { return clock->get_subscription_count() > 0; }));
    run(30, clock.get(), 0);
    EXPECT_FALSE(plots.clock_stands());
    EXPECT_EQ(plots.note(ax), "");
    ASSERT_TRUE(tick_until(plots, fig, *line, 25));
    EXPECT_GE(line->x_offset() + line->x_at(0), 100.0);

    // The simulation is paused, its nodes go on publishing.
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    plots.tick(shown);
    EXPECT_TRUE(plots.clock_stands());
    const size_t count = line->point_count();
    run(20, nullptr, 0);
    EXPECT_EQ(line->point_count(), count);
    run(20, clock.get(), 2000);
    EXPECT_GT(line->point_count(), count);
    sim.shutdown();
}

TEST_F(RosTopicProviderTest, TwoWindowsShareOneSubscription)
{
    auto        pub = publisher("/tp/s");
    auto        a   = std::make_unique<RosLivePlots>(*core_, origin_ns_);
    auto        b   = std::make_unique<RosLivePlots>(*core_, origin_ns_);
    Figure      fa, fb;
    Axes&       axa = fa.subplot(1, 1, 1);
    Axes&       axb = fb.subplot(1, 1, 1);
    std::string error;
    LineSeries* la = a->plot("/tp/s", "data", axa, error);
    LineSeries* lb = b->plot("/tp/s", "data", axb, error);
    ASSERT_NE(la, nullptr);
    ASSERT_NE(lb, nullptr);
    EXPECT_EQ(core_->bridge()->hub()->subscription_count(), 1u);

    wait_matched(pub);
    publish(pub, 5.0);
    ASSERT_TRUE(tick_until(*a, fa, *la, 1));
    ASSERT_TRUE(tick_until(*b, fb, *lb, 1));

    a.reset();
    publish(pub, 6.0);
    ASSERT_TRUE(tick_until(*b, fb, *lb, 2));
    EXPECT_FLOAT_EQ(lb->y_data()[1], 6.0f);
    EXPECT_EQ(core_->bridge()->hub()->subscription_count(), 1u);
}

TEST_F(RosTopicProviderTest, RemovedSeriesStopsItsFeed)
{
    auto         pub = publisher("/tp/r");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax = fig.subplot(1, 1, 1);
    std::string  error;
    ASSERT_NE(plots.plot("/tp/r", "data", ax, error), nullptr);
    EXPECT_EQ(plots.feed_count(), 1u);
    wait_matched(pub);

    ASSERT_TRUE(ax.remove_series(0));
    Figure* shown[] = {&fig};
    plots.tick(shown);
    EXPECT_EQ(plots.feed_count(), 0u);
    // Nothing plots the topic any more: its subscription goes.
    EXPECT_TRUE(wait_for([&] { return core_->bridge()->hub()->subscription_count() == 0; }));

    // A new series at the same place is not fed by the old feed.
    LineSeries& other = ax.line();
    publish(pub, 1.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    plots.tick(shown);
    EXPECT_EQ(other.point_count(), 0u);
}

TEST_F(RosTopicProviderTest, PlotOfAnUnknownTopicWaitsForIt)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax      = fig.subplot(1, 1, 1);
    Figure*      shown[] = {&fig};
    std::string  error;

    // plot() refuses it; plot_when_ready() adds the empty line at once.
    EXPECT_EQ(plots.plot("/tp/later", "data", ax, error), nullptr);
    EXPECT_NE(error, "");
    error.clear();
    LineSeries* named   = plots.plot_when_ready("/tp/later", "data", ax, error);
    LineSeries* unnamed = plots.plot_when_ready("/tp/later", "", ax, error);
    ASSERT_NE(named, nullptr) << error;
    ASSERT_NE(unnamed, nullptr) << error;
    EXPECT_EQ(named->label(), "/tp/later/data");
    EXPECT_EQ(unnamed->label(), "/tp/later");
    EXPECT_EQ(plots.waiting().size(), 2u);
    plots.tick(shown);
    EXPECT_EQ(plots.waiting().size(), 2u);
    EXPECT_EQ(plots.note(ax), "Waiting for /tp/later");

    auto pub = publisher("/tp/later");
    plots.tick(shown);
    EXPECT_TRUE(plots.waiting().empty());
    EXPECT_TRUE(wait_for([&] { return plots.note(ax) == "No message on /tp/later yet"; }));
    EXPECT_EQ(unnamed->label(), "/tp/later/data");
    wait_matched(pub);
    publish(pub, 1.0);
    publish(pub, 2.0);
    EXPECT_TRUE(tick_until(plots, fig, *named, 2));
    EXPECT_TRUE(tick_until(plots, fig, *unnamed, 2));
    EXPECT_EQ(plots.take_error(), "");
    EXPECT_EQ(plots.note(ax), "");
}

// A topic whose package is not installed here is listed, and says why it has no fields.
TEST_F(RosTopicProviderTest, AMissingTypeSaysSo)
{
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    known("/tp/foreign", "no_such_msgs/msg/Thing");
    std::vector<DataSource> sources;
    provider.list_sources(sources);
    const DataSource* src = find_source(sources, "/tp/foreign");
    ASSERT_NE(src, nullptr);
    EXPECT_EQ(src->detail, "no_such_msgs/msg/Thing (not installed here)");
}

// The same field twice gave two lines with one name, one on the other.
TEST_F(RosTopicProviderTest, AFieldIsOnAPlotOnce)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax    = fig.subplot(2, 1, 1);
    Axes&        other = fig.subplot(2, 1, 2);
    std::string  error;
    LineSeries*  line = plots.plot_when_ready("/twice", "data", ax, error);
    ASSERT_NE(line, nullptr) << error;
    line->visible(false);
    EXPECT_EQ(plots.plot_when_ready("/twice", "data", ax, error), line);
    EXPECT_TRUE(line->visible());
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_NE(plots.plot_when_ready("/twice", "data", other, error), nullptr);
    EXPECT_NE(plots.plot_when_ready({.topic = "/twice", .field = "data", .scale = 2.0}, ax, error),
              line);
    EXPECT_EQ(ax.series().size(), 2u);
}

TEST_F(RosTopicProviderTest, WaitingPlotWithAWrongFieldSaysSo)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Figure*      shown[] = {&fig};
    std::string  error;
    ASSERT_NE(plots.plot_when_ready("/tp/wrong", "nope", fig.subplot(1, 1, 1), error), nullptr);
    auto pub = publisher("/tp/wrong");
    plots.tick(shown);
    EXPECT_TRUE(plots.waiting().empty());
    EXPECT_EQ(plots.feed_count(), 0u);
    EXPECT_EQ(plots.note(fig.subplot(1, 1, 1)), "No numeric field nope in /tp/wrong");
    EXPECT_EQ(plots.losses().late, 0u);
    EXPECT_EQ(plots.take_error(), "No numeric field nope in /tp/wrong");
    EXPECT_EQ(plots.take_error(), "");
}

TEST_F(RosTopicProviderTest, RemovedWaitingLineIsForgotten)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax      = fig.subplot(1, 1, 1);
    Figure*      shown[] = {&fig};
    std::string  error;
    ASSERT_NE(plots.plot_when_ready("/tp/never", "x", ax, error), nullptr);
    ax.clear_series();
    plots.tick(shown);
    EXPECT_TRUE(plots.waiting().empty());
}

TEST_F(RosTopicProviderTest, NewLiveAxesFollowTheChosenWindow)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        ax = fig.subplot(1, 1, 1);
    std::string  error;
    plots.set_view_seconds(5.0);
    ASSERT_NE(plots.plot_when_ready("/tp/view", "x", ax, error), nullptr);
    EXPECT_FLOAT_EQ(ax.presented_buffer_seconds(), 5.0f);
    plots.set_view_seconds(0.0);
    EXPECT_EQ(plots.view_seconds(), 1.0);
}

TEST_F(RosTopicProviderTest, TimeWindowChangeReachesTheLiveAxes)
{
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Axes&        live  = fig.subplot(2, 1, 1);
    Axes&        other = fig.subplot(2, 1, 2);
    other.line();
    other.presented_buffer(3.0f);
    Figure*     all[] = {&fig};
    std::string error;
    ASSERT_NE(plots.plot_when_ready("/tp/view2", "x", live, error), nullptr);
    plots.set_view_seconds(12.0, all);
    EXPECT_FLOAT_EQ(live.presented_buffer_seconds(), 12.0f);
    EXPECT_FLOAT_EQ(other.presented_buffer_seconds(), 3.0f);   // not a ROS plot
}

TEST_F(RosTopicProviderTest, ScaleAppliesToOldAndNewSamples)
{
    auto         pub = publisher("/tp/scale");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Figure*      all[] = {&fig};
    std::string  error;
    LineSeries*  line = plots.plot("/tp/scale", "data", fig.subplot(1, 1, 1), error);
    ASSERT_NE(line, nullptr) << error;
    wait_matched(pub);
    publish(pub, 10.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 1));

    EXPECT_FALSE(plots.set_scale(*line, 0.0, 1.0));
    ASSERT_TRUE(plots.set_scale(*line, 2.0, 1.0));
    EXPECT_EQ(line->label(), "/tp/scale/data x 2 + 1");
    publish(pub, 20.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 2));
    EXPECT_DOUBLE_EQ(line->y_offset() + line->y_at(0), 21.0);
    EXPECT_DOUBLE_EQ(line->y_offset() + line->y_at(1), 41.0);

    // Back to the raw values; a name the user gave stays.
    line->label("speed");
    ASSERT_TRUE(plots.set_scale(*line, 1.0, 0.0));
    EXPECT_EQ(line->label(), "speed");
    EXPECT_DOUBLE_EQ(line->y_offset() + line->y_at(0), 10.0);

    const auto listed = plots.plots(all);
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0].series, line);
    EXPECT_EQ(listed[0].spec.topic, "/tp/scale");
    EXPECT_FALSE(listed[0].waiting);
    LineSeries& plain = fig.subplot(1, 1, 1).line();
    EXPECT_FALSE(plots.set_scale(plain, 2.0, 0.0));
}

TEST_F(RosTopicProviderTest, HeaderStampPlacesSamples)
{
    auto         pub = publisher<geometry_msgs::msg::PointStamped>("/tp/stamp");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Figure*      all[] = {&fig};
    std::string  error;
    LineSeries*  line = plots.plot("/tp/stamp", "point.x", fig.subplot(1, 1, 1), error);
    ASSERT_NE(line, nullptr) << error;
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() > 0; }));

    // Stamped 100 s before the plots' start.
    const auto send = [&](double offset_s, double x)
    {
        geometry_msgs::msg::PointStamped msg;
        const int64_t                    ns = origin_ns_ + static_cast<int64_t>(offset_s * 1e9);
        msg.header.stamp.sec                = static_cast<int32_t>(ns / 1'000'000'000);
        msg.header.stamp.nanosec            = static_cast<uint32_t>(ns % 1'000'000'000);
        msg.point.x                         = x;
        pub->publish(msg);
    };
    send(-100.0, 1.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 1));
    EXPECT_GE(line->x_offset() + line->x_at(0), 0.0);   // by arrival

    // The other clock: the line starts again, on the stamps.
    plots.set_time_source(TimeSource::HeaderStamp, all);
    EXPECT_EQ(line->point_count(), 0u);
    send(-99.0, 2.0);
    send(-98.9, 3.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 2));
    EXPECT_NEAR(line->x_offset() + line->x_at(0), -99.0, 1e-3);
    EXPECT_NEAR(line->x_offset() + line->x_at(1), -98.9, 1e-3);

    // Too far from the clock: "if near" falls back to the arrival.
    plots.set_time_source(TimeSource::Auto, all);
    send(-98.0, 4.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 1));
    EXPECT_GE(line->x_offset() + line->x_at(0), 0.0);
}

// Stamps that begin again (a looping bag, a restarted simulation) start plain
// and computed lines again; one late message does not.
TEST_F(RosTopicProviderTest, LinesStartAgainWhenTheStampsDo)
{
    auto         pub = publisher<geometry_msgs::msg::PointStamped>("/tp/loop");
    RosLivePlots plots(*core_, origin_ns_);
    Figure       fig;
    Figure*      shown[] = {&fig};
    std::string  error;
    LineSeries*  plain =
        plots.plot({.topic = "/tp/loop", .field = "point.x", .time = TimeSource::HeaderStamp},
                   fig.subplot(1, 2, 1),
                   error);
    ASSERT_NE(plain, nullptr) << error;
    LineSeries* computed = plots.plot({.time       = TimeSource::HeaderStamp,
                                       .expression = "$x * 2",
                                       .inputs     = {{"$x", "/tp/loop", "point.x", ""}}},
                                      fig.subplot(1, 2, 2),
                                      error);
    ASSERT_NE(computed, nullptr) << error;
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() > 0; }));

    const auto send = [&](double t)
    {
        geometry_msgs::msg::PointStamped msg;
        msg.header.stamp.sec     = static_cast<int32_t>(t);
        msg.header.stamp.nanosec = static_cast<uint32_t>((t - std::floor(t)) * 1e9);
        msg.point.x              = t;
        pub->publish(msg);
    };
    const auto last = [](const LineSeries& s)
    { return s.point_count() ? s.y_offset() + s.y_at(s.point_count() - 1) : 0.0; };
    const auto wait_last = [&](double x)
    {
        return wait_for(
            [&]
            {
                plots.tick(shown);
                return std::abs(last(*plain) - x) < 1e-6
                       && std::abs(last(*computed) - 2 * x) < 1e-6;
            });
    };

    for (int i = 0; i < 20; ++i)
        send(100.0 + i);
    ASSERT_TRUE(wait_last(119.0));
    send(50.0);   // late
    send(120.0);
    ASSERT_TRUE(wait_last(120.0));
    EXPECT_EQ(plain->point_count(), 21u);
    EXPECT_EQ(computed->point_count(), 21u);
    EXPECT_EQ(plots.losses().late, 2u);   // on both lines

    for (int i = 0; i < 10; ++i)
        send(100.0 + i);
    EXPECT_TRUE(wait_last(109.0));
    EXPECT_LE(plain->point_count(), 10u);
    EXPECT_GE(plain->point_count(), 8u);
    EXPECT_LE(computed->point_count(), 10u);
    EXPECT_GE(computed->point_count(), 8u);
}

TEST_F(RosTopicProviderTest, XyPairsTheFieldsOfOneMessage)
{
    auto              pub = publisher<geometry_msgs::msg::PointStamped>("/tp/xy");
    RosLivePlots      plots(*core_, origin_ns_);
    Figure            fig;
    Axes&             ax = fig.subplot(1, 2, 1);
    std::string       error;
    const RosPlotSpec spec{.topic = "/tp/xy", .field = "point.y", .x_field = "point.x"};
    LineSeries*       line = plots.plot(spec, ax, error);
    ASSERT_NE(line, nullptr) << error;
    EXPECT_EQ(line->label(), "/tp/xy/point.y vs point.x");
    EXPECT_EQ(ax.xlabel(), "point.x");
    EXPECT_FALSE(ax.has_presented_buffer());
    // Time and XY do not share a plot.
    EXPECT_EQ(plots.plot("/tp/xy", "point.x", ax, error), nullptr);
    EXPECT_NE(error, "");

    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() > 0; }));
    for (int i = 0; i < 4; ++i)
    {
        geometry_msgs::msg::PointStamped msg;
        msg.point.x = 3.0 - i;   // X may go back
        msg.point.y = 10.0 * i;
        pub->publish(msg);
    }
    ASSERT_TRUE(tick_until(plots, fig, *line, 4));
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_NEAR(line->x_offset() + line->x_at(i), 3.0 - static_cast<double>(i), 1e-6);
        EXPECT_NEAR(line->y_offset() + line->y_at(i), 10.0 * static_cast<double>(i), 1e-6);
    }
}

TEST_F(RosTopicProviderTest, ExpressionOverTwoTopics)
{
    auto           pa = publisher("/tp/ea");
    auto           pb = publisher("/tp/eb");
    RosLivePlots   plots(*core_, origin_ns_);
    RosExpressions expressions(*core_, {});
    std::string    error;
    EXPECT_FALSE(expressions.resolve("1 + 2", error).has_value());
    EXPECT_FALSE(expressions.resolve("$/tp/none.data", error).has_value());
    EXPECT_NE(error.find("$/tp/none.data"), std::string::npos);
    EXPECT_NE(expressions.bind({"b", "/tp/eb", "nope", ""}), "");
    EXPECT_EQ(expressions.bind({"b", "/tp/eb", "data", ""}), "");

    const auto spec = expressions.resolve("$/tp/ea.data * 10 + $b", error);
    ASSERT_TRUE(spec.has_value()) << error;
    EXPECT_EQ(spec->topics(), (std::vector<std::string>{"/tp/ea", "/tp/eb"}));

    Figure      fig;
    LineSeries* line = plots.plot(*spec, fig.subplot(1, 1, 1), error);
    ASSERT_NE(line, nullptr) << error;
    EXPECT_EQ(line->label(), "$/tp/ea.data * 10 + $b");
    wait_matched(pa);
    wait_matched(pb);
    publish(pb, 5.0);
    Figure* shown[] = {&fig};
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    plots.tick(shown);
    EXPECT_EQ(line->point_count(), 0u);   // the first variable drives it
    publish(pa, 1.0);
    ASSERT_TRUE(tick_until(plots, fig, *line, 1));
    EXPECT_DOUBLE_EQ(line->y_offset() + line->y_at(0), 15.0);

    // Without the line, both topics are let go.
    fig.subplot(1, 1, 1).clear_series();
    plots.tick(shown);
    EXPECT_EQ(plots.state("/tp/ea", 0.0), RosLivePlots::State::Stopped);
    EXPECT_EQ(plots.state("/tp/eb", 0.0), RosLivePlots::State::Stopped);
}

TEST_F(RosTopicProviderTest, HistoryEndsAtTheLimitUnlessOnScreen)
{
    auto         pub = publisher("/tp/hist");
    RosLivePlots plots(*core_, origin_ns_);
    plots.set_view_seconds(1.0);
    plots.set_history_seconds(1.0);
    Figure      fig;
    Axes&       following = fig.subplot(3, 1, 1);
    Axes&       paused    = fig.subplot(3, 1, 2);
    std::string error;
    LineSeries* cut  = plots.plot("/tp/hist", "data", following, error);
    LineSeries* kept = plots.plot("/tp/hist", "data", paused, error);
    ASSERT_TRUE(cut && kept) << error;
    paused.xlim(0.0, 100.0);
    ASSERT_FALSE(paused.is_presented_buffer_following());

    wait_matched(pub);
    publish(pub, 1.0);
    ASSERT_TRUE(tick_until(plots, fig, *cut, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    publish(pub, 2.0);
    ASSERT_TRUE(tick_until(plots, fig, *kept, 2));
    ASSERT_EQ(cut->point_count(), 1u);
    EXPECT_DOUBLE_EQ(cut->y_offset() + cut->y_at(0), 2.0);
    EXPECT_EQ(kept->point_count(), 2u);

    plots.set_history_seconds(0.0);   // no limit
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    publish(pub, 3.0);
    EXPECT_TRUE(tick_until(plots, fig, *cut, 2));
}

#ifdef SPECTRA_ROS2_BAG
TEST_F(RosTopicProviderTest, RecordingBecomesABagOnePerProcess)
{
    namespace fs     = std::filesystem;
    const fs::path d = fs::temp_directory_path() / "spectra_recording_test";
    fs::remove_all(d);
    auto         pub = publisher("/tp/rec");
    RosRecording recording(*core_);
    EXPECT_FALSE(recording.active());

    std::string               error;
    const RosRecordingOptions options{.path = d.string(), .topics = {"/tp/rec"}};
    ASSERT_TRUE(recording.start(options, error)) << error;
    EXPECT_TRUE(recording.active());
    EXPECT_EQ(recording.topic_count(), 1u);
    EXPECT_FALSE(recording.start(options, error));   // one at a time
    EXPECT_NE(error.find("Already recording"), std::string::npos);

    wait_matched(pub);
    for (double v : {1.0, 2.0, 3.0})
        publish(pub, v);
    EXPECT_TRUE(wait_for([&] { return recording.messages() >= 3; }));
    recording.stop();
    EXPECT_FALSE(recording.active());
    EXPECT_TRUE(wait_for([&] { return !recording.saving(); }));
    EXPECT_TRUE(recording.take_finished());
    EXPECT_FALSE(recording.take_finished());   // once
    EXPECT_EQ(recording.path(), d.string());
    EXPECT_EQ(recording.take_error(), "");

    BagPlayer player;
    ASSERT_TRUE(player.open(d.string())) << player.last_error();
    ASSERT_EQ(player.metadata().topics.size(), 1u);
    EXPECT_EQ(player.metadata().topics[0].name, "/tp/rec");
    player.close();

    // An existing folder is never written into.
    EXPECT_FALSE(recording.start(options, error));
    EXPECT_NE(error.find("exists already"), std::string::npos);
    fs::remove_all(d);
}

// As "ros2 bag record -a": Lyrical has a hidden copy of every image and cloud.
TEST_F(RosTopicProviderTest, AllTopicsLeavesTheHiddenOnesOut)
{
    namespace fs     = std::filesystem;
    const fs::path d = fs::temp_directory_path() / "spectra_recording_hidden_test";
    fs::remove_all(d);
    auto shown  = publisher("/tp/seen");
    auto hidden = publisher("/tp/seen/_copy");
    ASSERT_TRUE(wait_for(
        [&]
        {
            const auto topics = core_->discovery()->topics();
            const auto has    = [&](const char* name)
            { return std::ranges::find(topics, name, &TopicInfo::name) != topics.end(); };
            return has("/tp/seen") && has("/tp/seen/_copy");
        }));

    RosRecording recording(*core_);
    const auto   recorded = [&](RosRecordingOptions options)
    {
        options.path = d.string();
        std::string           error;
        std::set<std::string> names;
        EXPECT_TRUE(recording.start(options, error)) << error;
        for (const RecordedTopic& topic : recording.topics())
            names.insert(topic.name);
        recording.stop();
        EXPECT_TRUE(wait_for([&] { return !recording.saving(); }));
        fs::remove_all(d);
        return names;
    };
    std::set<std::string> names = recorded({});
    EXPECT_TRUE(names.contains("/tp/seen"));
    EXPECT_FALSE(names.contains("/tp/seen/_copy"));
    EXPECT_TRUE(recorded({.hidden = true}).contains("/tp/seen/_copy"));
    EXPECT_EQ(recorded({.topics = {"/tp/seen/_copy"}}).size(), 1u);
}

TEST_F(RosTopicProviderTest, BagKeysPlayAndStep)
{
    using Action = RosBagTransport::Action;
    EXPECT_EQ(RosBagTransport::action_for("anim.toggle_play"), Action::PlayPause);
    EXPECT_EQ(RosBagTransport::action_for("view.home"), Action::Start);
    EXPECT_EQ(RosBagTransport::action_for("view.follow_live"), Action::End);
    EXPECT_EQ(RosBagTransport::action_for("view.pan_left"), Action::StepBack);
    EXPECT_EQ(RosBagTransport::action_for("view.pan_right"), Action::StepForward);
    EXPECT_EQ(RosBagTransport::action_for("file.save"), Action::None);

    // 11 messages, 1 s apart: 10 s.
    const auto bag = float64_test_bag::write("transport",
                                             "/b/x",
                                             std::vector<double>(11, 1.0),
                                             1'000'000'000'000,
                                             1'000'000'000);
    ASSERT_FALSE(bag.storage.empty());
    BagPlayer player;
    ASSERT_TRUE(player.open(bag.storage)) << player.last_error();
    ASSERT_NEAR(player.duration_sec(), 10.0, 1e-6);

    Figure fig;
    Axes&  other = fig.subplot(2, 1, 1);
    Axes&  shown = fig.subplot(2, 1, 2);
    other.xlim(0.0, 1000.0);
    shown.xlim(2.0, 6.0);
    shown.set_viewport({0.0f, 0.0f, 400.0f, 100.0f});
    Figure*         figures[] = {&fig};
    RosBagTransport transport([&](const Axes& ax) { return &ax == &shown; });

    // The keys belong to the figure in use when it has data of its own.
    Figure own, unused;
    own.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    unused.subplot(1, 1, 1);
    EXPECT_FALSE(transport.takes_keys(&own));
    EXPECT_TRUE(transport.takes_keys(&unused));
    EXPECT_TRUE(transport.takes_keys(nullptr));

    // The values at the playhead: the last sample up to it, none in a gap.
    Figure      values;
    Axes&       plot = values.subplot(1, 1, 1);
    const float gap  = std::numeric_limits<float>::quiet_NaN();
    plot.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{5.0f, 6.0f, gap}).label("a");
    LineSeries& far = plot.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{7.0f, 8.0f});
    far.x_offset(1.0);
    far.y_offset(100.0);
    plot.line(std::vector<float>{0.0f}, std::vector<float>{1.0f}).visible(false);
    auto at = RosBagTransport::values_at(plot, 1.5);
    ASSERT_EQ(at.size(), 2u);
    EXPECT_EQ(at[0].label, "a");
    EXPECT_TRUE(at[0].known);
    EXPECT_DOUBLE_EQ(at[0].value, 6.0);
    EXPECT_DOUBLE_EQ(at[1].value, 107.0);
    at = RosBagTransport::values_at(plot, 2.0);
    EXPECT_FALSE(at[0].known);
    EXPECT_DOUBLE_EQ(at[1].value, 108.0);
    EXPECT_FALSE(RosBagTransport::values_at(plot, 0.5)[1].known);

    transport.run(Action::PlayPause, player, figures);
    EXPECT_TRUE(player.is_playing());
    transport.run(Action::PlayPause, player, figures);
    EXPECT_FALSE(player.is_playing());
    transport.run(Action::End, player, figures);
    EXPECT_NEAR(player.playhead_sec(), 10.0, 1e-6);
    transport.run(Action::Start, player, figures);
    EXPECT_NEAR(player.playhead_sec(), 0.0, 1e-6);
    transport.run(Action::StepForward, player, figures);   // 1 % of the 4 s on screen
    EXPECT_NEAR(player.playhead_sec(), 0.04, 1e-6);
    transport.run(Action::StepForward, player, {});   // no plot: 1 % of the bag
    EXPECT_NEAR(player.playhead_sec(), 0.14, 1e-6);
    transport.run(Action::StepBack, player, figures);
    EXPECT_NEAR(player.playhead_sec(), 0.10, 1e-6);
}
#endif

TEST_F(RosTopicProviderTest, StartFromTheSidebarSubscribesWithoutPlotting)
{
    auto             pub = publisher("/tp/run");
    RosLivePlots     plots(*core_, origin_ns_);
    RosTopicProvider provider(*core_, plots);
    const uint64_t   key = RosTopicProvider::key_for("/tp/run");
    ASSERT_TRUE(provider.set_source_running(key, true));
    EXPECT_EQ(core_->bridge()->hub()->subscription_count(), 1u);
    wait_matched(pub);
    publish(pub, 1.0);
    EXPECT_TRUE(wait_for(
        [&] { return plots.state("/tp/run", plots.now_s()) == RosLivePlots::State::Running; }));

    ASSERT_TRUE(provider.set_source_running(key, false));
    EXPECT_EQ(plots.state("/tp/run", plots.now_s()), RosLivePlots::State::Stopped);
    EXPECT_TRUE(wait_for([&] { return core_->bridge()->hub()->subscription_count() == 0; }));
}

TEST_F(RosTopicProviderTest, WindowGoneWhilePublishing)
{
    auto              pub = publisher("/tp/busy");
    std::atomic<bool> stop{false};
    std::thread       publisher_thread(
        [&]
        {
            while (!stop.load())
            {
                publish(pub, 1.0);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    for (int i = 0; i < 50; ++i)
    {
        RosLivePlots plots(*core_, origin_ns_);
        Figure       fig;
        Axes&        ax = fig.subplot(1, 1, 1);
        std::string  error;
        ASSERT_NE(plots.plot("/tp/busy", "data", ax, error), nullptr) << error;
        Figure* shown[] = {&fig};
        plots.tick(shown);
    }
    stop.store(true);
    publisher_thread.join();
    EXPECT_TRUE(wait_for([&] { return core_->bridge()->hub()->subscription_count() == 0; }));
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    rclcpp::init(argc, argv);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}

#ifdef SPECTRA_USE_IMGUI
// The number fields of the Live Plots panel: a value applies when the user is
// done with it, not digit by digit.
TEST_F(RosTopicProviderTest, LivePlotsPanelAppliesATypedTimeWindow)
{
    RosLivePlots  plots(*core_, origin_ns_);
    int           changes = 0;
    RosPlotsPanel panel(*core_,
                        plots,
                        {.figures         = [] { return std::vector<Figure*>{}; },
                         .set_time_source = [](TimeSource) {},
                         .plot            = [](const RosPlotSpec&) {},
                         .changed         = [&] { ++changes; }});

    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    const auto frame = [&]
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(500.0f, 500.0f));
        panel.draw(nullptr);
        ImGui::Render();
    };
    frame();
    frame();
    // The first field, right below the title bar.
    const ImGuiStyle& style = ImGui::GetStyle();
    io.AddMousePosEvent(style.WindowPadding.x + 20.0f,
                        ImGui::GetFrameHeight() * 1.5f + style.WindowPadding.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    EXPECT_TRUE(io.WantTextInput);
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    frame();
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame();
    const double before = plots.view_seconds();
    io.AddInputCharactersUTF8("12");
    for (int i = 0; i < 4; ++i)
        frame();
    EXPECT_DOUBLE_EQ(plots.view_seconds(), before);
    EXPECT_EQ(changes, 0);
    io.AddKeyEvent(ImGuiKey_Enter, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Enter, false);
    frame();
    frame();
    EXPECT_DOUBLE_EQ(plots.view_seconds(), 12.0);
    EXPECT_EQ(changes, 1);
    ImGui::DestroyContext();
}
#endif
