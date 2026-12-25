// ROS fields plotted in the main app while a bag is open: the window's plot
// requests (Bag Info's Plot, the Topic Monitor, field drops, the Data sidebar)
// read the whole recording from the bag instead of subscribing to live DDS
// data, and go back to live data once the bag is closed.
//
// Needs a ROS 2 runtime and rosbag2: the tests write bags, open them in the
// plugin's bag and publish on the same topics.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <rclcpp/rclcpp.hpp>
#include <regex>
#include <sstream>
#include <std_msgs/msg/float64.hpp>
#include <string>
#include <thread>
#include <vector>

#include "bag_player.hpp"
#include "float64_test_bag.hpp"
#include "slow_file.hpp"
#include "plugin/ros_bag_plots.hpp"
#include "plugin/ros_live_plots.hpp"
#include "plugin/ros_plugin_bag.hpp"
#include "plugin/ros_topic_provider.hpp"
#include "ros_core.hpp"
#include "topic_discovery.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;
using spectra::ui::data_sidebar::PlotResult;
using spectra::ui::data_sidebar::PlotTarget;

namespace
{

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = std::chrono::seconds(10))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return pred();
}

std::vector<double> xs(const LineSeries& s)
{
    std::vector<double> out;
    for (const float v : s.x_data())
        out.push_back(s.x_offset() + static_cast<double>(v));
    return out;
}

std::vector<double> ys(const LineSeries& s)
{
    std::vector<double> out;
    for (const float v : s.y_data())
        out.push_back(s.y_offset() + static_cast<double>(v));
    return out;
}

class RosBagPlotsTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        RosCoreConfig cfg;
        cfg.node_name = "ros_bag_plots_test";
        core_         = std::make_unique<RosCore>(cfg);
        ASSERT_TRUE(core_->init(0, nullptr));
        ASSERT_TRUE(core_->start());
        bag_       = std::make_unique<RosPluginBag>(*core_);
        plots_     = std::make_unique<RosLivePlots>(*core_, 0);
        bag_plots_ = std::make_unique<RosBagPlots>(*core_, *bag_);
        provider_  = std::make_unique<RosTopicProvider>(*core_, *plots_, bag_plots_.get());
        pub_node_  = rclcpp::Node::make_shared("ros_bag_plots_pub");
    }
    void TearDown() override
    {
        pub_node_.reset();
        provider_.reset();
        bag_plots_.reset();
        plots_.reset();
        bag_.reset();
        core_->shutdown();
        core_.reset();
    }

    void open_bag(const float64_test_bag::Bag& bag)
    {
        ASSERT_FALSE(bag.storage.empty());
        std::string error;
        ASSERT_TRUE(bag_->open(bag.folder, error)) << error;
    }

    // A Float64 publisher, once discovery knows its topic.
    rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr publisher(const std::string& topic)
    {
        auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 100);
        EXPECT_TRUE(wait_for(
            [&]
            {
                core_->discovery()->refresh();
                return !core_->topic_type(topic).empty();
            }));
        return pub;
    }

    // Ticks both kinds of plots, as the window does once per frame, until the
    // bag plots have read everything they were asked for.
    bool load(std::vector<Figure*> figures)
    {
        return wait_for(
            [&]
            {
                plots_->tick(figures, figures);
                bag_plots_->tick(figures);
                return !bag_plots_->busy() && bag_plots_->pending_count() == 0;
            });
    }

    std::unique_ptr<RosCore>          core_;
    std::unique_ptr<RosPluginBag>     bag_;
    std::unique_ptr<RosLivePlots>     plots_;
    std::unique_ptr<RosBagPlots>      bag_plots_;
    std::unique_ptr<RosTopicProvider> provider_;
    std::shared_ptr<rclcpp::Node>     pub_node_;
};

}   // namespace

TEST_F(RosBagPlotsTest, ExpressionAndXyReadTheirFieldsFromTheBag)
{
    const auto bag = float64_test_bag::write("bag_plots_spec", "/bag_plots/s", {1, 2, 3});
    open_bag(bag);
    Figure            fig;
    std::string       error;
    const RosPlotSpec sum{
        .scale      = 2.0,
        .expression = "$a + $b",
        .inputs     = {{"$a", "/bag_plots/s", "data", ""}, {"$b", "/bag_plots/s", "data", ""}}};
    const RosPlotSpec xy{.topic = "/bag_plots/s", .field = "data", .x_field = "data"};
    EXPECT_TRUE(bag_plots_->has(sum));
    EXPECT_FALSE(bag_plots_->has({.topic = "/other", .field = "data"}));
    LineSeries* a = bag_plots_->plot(sum, fig.subplot(1, 2, 1), error);
    LineSeries* b = bag_plots_->plot(xy, fig.subplot(1, 2, 2), error);
    ASSERT_NE(a, nullptr) << error;
    ASSERT_NE(b, nullptr) << error;
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(ys(*a), (std::vector<double>{4, 8, 12}));
    EXPECT_EQ(xs(*b), (std::vector<double>{1, 2, 3}));
    EXPECT_EQ(ys(*b), (std::vector<double>{1, 2, 3}));
    EXPECT_TRUE(bag_plots_->shows_bag(fig.subplot(1, 2, 1)));
    EXPECT_FALSE(bag_plots_->shows_bag(fig.subplot(1, 2, 2)));   // X is not time

    // A field that cannot be read leaves no line behind.
    EXPECT_EQ(
        bag_plots_->plot({.topic = "/bag_plots/s", .field = "nope"}, fig.subplot(1, 2, 1), error),
        nullptr);
    EXPECT_EQ(fig.subplot(1, 2, 1).series().size(), 1u);
}

// The Data panel offers what the open bag has, also when nobody publishes it.
TEST_F(RosBagPlotsTest, TheDataPanelListsTheTopicsOfTheBag)
{
    const auto listed = [&](const std::string& name)
    {
        std::vector<ui::data_sidebar::DataSource> sources;
        provider_->list_sources(sources);
        const auto it = std::ranges::find(sources, name, &ui::data_sidebar::DataSource::name);
        return it == sources.end() ? std::nullopt : std::optional(*it);
    };
    EXPECT_FALSE(listed("/bag_plots/listed"));
    EXPECT_TRUE(provider_->fields("/bag_plots/listed").empty());

    open_bag(float64_test_bag::write("bag_plots_listed", "/bag_plots/listed", {4, 5}));
    const auto source = listed("/bag_plots/listed");
    ASSERT_TRUE(source);
    EXPECT_EQ(source->detail, "std_msgs/msg/Float64 in the open bag");
    EXPECT_EQ(source->state, ui::data_sidebar::DataSource::State::Static);
    ASSERT_EQ(source->fields.size(), 1u);
    Figure     fig;
    const auto plotted =
        provider_->plot_field(source->key, source->fields[0].key, {.axes = &fig.subplot(1, 1, 1)});
    EXPECT_TRUE(plotted.ok) << plotted.message;
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(ys(dynamic_cast<LineSeries&>(*fig.subplot(1, 1, 1).series()[0])),
              (std::vector<double>{4, 5}));

    bag_->close();
    EXPECT_FALSE(listed("/bag_plots/listed"));
}

// Once for the bag, not for every line of it.
TEST_F(RosBagPlotsTest, MissingMessagesAreReportedOnce)
{
    const auto bag = float64_test_bag::write("bag_plots_missing", "/bag_plots/m", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    const std::filesystem::path metadata = std::filesystem::path(bag.folder) / "metadata.yaml";
    std::stringstream           text;
    text << std::ifstream(metadata).rdbuf();
    const std::string more =
        std::regex_replace(text.str(), std::regex("message_count: 3\n"), "message_count: 600\n");
    std::ofstream(metadata) << more;
    open_bag(bag);
    EXPECT_EQ(bag_->take_warning(), "");
    Figure            fig;
    std::string       error;
    const RosPlotSpec spec{.topic = "/bag_plots/m", .field = "data"};
    ASSERT_NE(bag_plots_->plot(spec, fig.subplot(1, 1, 1), error), nullptr) << error;
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(bag_->take_warning(),
              "Only 3 of 600 messages of /bag_plots/m could be read: the bag is damaged");
    ASSERT_NE(bag_plots_->plot(spec, fig.subplot(1, 1, 1), error), nullptr) << error;
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(bag_->take_warning(), "");
}

#ifdef SPECTRA_ROSBAG2_RECV_TIMESTAMP   // before Jazzy, bags have no hashes
TEST_F(RosBagPlotsTest, ATypeWithAnotherDefinitionIsReported)
{
    const std::string installed = bag_compat::installed_type_hash("std_msgs/msg/Float64");
    ASSERT_TRUE(installed.starts_with("RIHS01_")) << installed;
    open_bag(float64_test_bag::write("bag_plots_same",
                                     "/bag_plots/h",
                                     {1, 2},
                                     1000LL * 1000000000LL,
                                     100000000LL,
                                     0,
                                     0,
                                     installed));
    EXPECT_EQ(bag_->take_warning(), "");

    open_bag(float64_test_bag::write("bag_plots_other",
                                     "/bag_plots/h",
                                     {1, 2},
                                     1000LL * 1000000000LL,
                                     100000000LL,
                                     0,
                                     0,
                                     "RIHS01_" + std::string(64, '0')));
    EXPECT_EQ(bag_->take_warning(),
              "Recorded with another definition of std_msgs/msg/Float64 than the installed one. "
              "Its values can be wrong.");
    EXPECT_EQ(bag_->take_warning(), "");
}
#endif

// As a live line: nothing was measured there.
TEST_F(RosBagPlotsTest, NanAndSilenceBreakTheLine)
{
    constexpr double    nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> values;
    for (int i = 0; i < 30; ++i)
        values.push_back(i >= 5 && i < 10 ? nan : i);
    open_bag(float64_test_bag::write("bag_plots_gaps",
                                     "/bag_plots/g",
                                     values,
                                     1000LL * 1000000000LL,
                                     100000000LL,
                                     /*silence_ns=*/5000000000LL,
                                     /*silence_before=*/20));
    Figure            fig;
    std::string       error;
    const RosPlotSpec plain{.topic = "/bag_plots/g", .field = "data"};
    const RosPlotSpec doubled{.expression = "2 * $a",
                              .inputs     = {{"$a", "/bag_plots/g", "data", ""}}};
    for (const RosPlotSpec& spec : {plain, doubled})
    {
        LineSeries* line = bag_plots_->plot(spec, fig.subplot(1, 1, 1), error);
        ASSERT_NE(line, nullptr) << error;
        ASSERT_TRUE(load({&fig}));
        const std::vector<double> x = xs(*line);
        const std::vector<double> y = ys(*line);
        std::vector<double>       breaks;
        for (size_t i = 0; i < y.size(); ++i)
        {
            if (std::isnan(y[i]))
                breaks.push_back(x[i]);
        }
        ASSERT_EQ(breaks.size(), 2u);
        EXPECT_NEAR(breaks[0], 0.5, 1e-6);
        EXPECT_NEAR(breaks[1], 0.5 * (1.9 + 7.0), 1e-6);
        EXPECT_EQ(y.size(), 25u + 2u);
    }
}

// Bag Info's Plot sends the topic alone (its type is only in the bag): the
// default field of the recording is plotted, every message of it at once.
// A tab dragged to another window: its lines are still the open bag's there.
TEST_F(RosBagPlotsTest, AnotherWindowKnowsTheLinesOfTheBag)
{
    open_bag(float64_test_bag::write("bag_plots_moved", "/bag_plots/m", {1, 2, 3}));
    Figure      fig;
    std::string error;
    LineSeries* line =
        bag_plots_->plot({.topic = "/bag_plots/m", .field = "data"}, fig.subplot(1, 1, 1), error);
    ASSERT_NE(line, nullptr) << error;
    ASSERT_TRUE(load({&fig}));

    RosBagPlots other(*core_, *bag_);
    ASSERT_NE(other.spec_of(*line), nullptr);
    EXPECT_EQ(other.spec_of(*line)->topic, "/bag_plots/m");
    EXPECT_TRUE(other.shows_bag(fig.subplot(1, 1, 1)));
    bag_->close();
    EXPECT_EQ(other.spec_of(*line), nullptr);
}

TEST_F(RosBagPlotsTest, BagTopicPlotsTheWholeRecording)
{
    const auto bag = float64_test_bag::write("bag_plots_whole", "/bag_plots/a", {1, 2, 3, 4});
    open_bag(bag);

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes          = &ax;
    const PlotResult res = provider_->plot_topic("/bag_plots/a", "", "", target);
    ASSERT_TRUE(res.ok) << res.message;
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(plots_->feed_count(), 0u);

    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(ys(*line), (std::vector<double>{1, 2, 3, 4}));
    const std::vector<double> x = xs(*line);
    ASSERT_EQ(x.size(), 4u);
    for (size_t i = 0; i < x.size(); ++i)
        EXPECT_NEAR(x[i], 0.1 * static_cast<double>(i), 1e-6);
    // The whole recording is on screen, not a following window of live data.
    EXPECT_FALSE(ax.is_presented_buffer_following());
    EXPECT_LE(ax.x_limits().min, 0.0);
    EXPECT_GE(ax.x_limits().max, 0.3);
    EXPECT_EQ(plots_->feed_count(), 0u);
}

// A live publisher on a topic the bag also has does not reach the bag's plot.
TEST_F(RosBagPlotsTest, LivePublisherOnABagTopicDoesNotFeedThePlot)
{
    const auto bag = float64_test_bag::write("bag_plots_live", "/bag_plots/b", {5, 6, 7});
    auto       pub = publisher("/bag_plots/b");
    open_bag(bag);

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider_->plot_topic_field("/bag_plots/b", "data", target).ok);
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);

    const std::vector<Figure*> figs{&fig};
    for (int i = 0; i < 20; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = 99.0;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        plots_->tick(figs, figs);
        bag_plots_->tick(figs);
    }
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(ys(*line), (std::vector<double>{5, 6, 7}));
    EXPECT_EQ(plots_->feed_count(), 0u);
}

// Without a bag, and once it is closed, the same request plots live data.
TEST_F(RosBagPlotsTest, WithoutABagTheTopicPlotsLive)
{
    const auto bag = float64_test_bag::write("bag_plots_closed", "/bag_plots/c", {1, 2});
    auto       pub = publisher("/bag_plots/c");

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/c", "data", "", target).ok);
    EXPECT_EQ(plots_->feed_count(), 1u);
    EXPECT_EQ(bag_plots_->pending_count(), 0u);

    open_bag(bag);
    bag_->close();
    target.axes = &fig.subplot(2, 1, 2);
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/c", "", "", target).ok);
    EXPECT_EQ(plots_->feed_count(), 2u);
    EXPECT_EQ(bag_plots_->pending_count(), 0u);
}

// A bag on a slow disk: the open one plays on until the new one is there.
TEST_F(RosBagPlotsTest, ABagIsOpenedInTheBackground)
{
    if (!ros_reads_mcap())
        GTEST_SKIP() << "rosbag2_storage_mcap is not installed";
    const auto first  = float64_test_bag::write("bag_plots_first", "/bag_plots/one", {1, 2});
    const auto second = float64_test_bag::write("bag_plots_second", "/bag_plots/two", {3, 4});
    open_bag(first);
    SlowFile slow(first.folder + "_slow.mcap");
    ASSERT_TRUE(slow.ok());

    int  slow_done = 0;
    auto start     = std::chrono::steady_clock::now();
    bag_->start_open(slow.path(), [&](bool, const std::string&) { ++slow_done; });
    int after = 0;
    bag_->when_opened([&] { ++after; });
    for (int i = 0; i < 20; ++i)
    {
        bag_->advance(0.01);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
    EXPECT_TRUE(bag_->is_opening());
    EXPECT_EQ(bag_->opening_path(), slow.path());
    EXPECT_GT(bag_->opening_seconds(), 0.1);
    EXPECT_EQ(bag_->path(), first.folder);
    EXPECT_EQ(after, 0);

    // Another one is wanted instead.
    std::string error  = "not called";
    bool        opened = false;
    bag_->start_open(second.folder,
                     [&](bool ok, const std::string& e)
                     {
                         opened = ok;
                         error  = e;
                         EXPECT_EQ(after, 0);
                     });
    slow.release();
    ASSERT_TRUE(wait_for(
        [&]
        {
            bag_->advance(0.01);
            return !bag_->is_opening();
        }));
    EXPECT_TRUE(opened) << error;
    EXPECT_EQ(bag_->path(), second.folder);
    EXPECT_EQ(bag_->topic_type("/bag_plots/two"), "std_msgs/msg/Float64");
    EXPECT_EQ(after, 1);
    EXPECT_EQ(slow_done, 0);

    // Not a bag: the open one stays.
    bag_->start_open(slow.path(), [&](bool ok, const std::string& e) { opened = ok, error = e; });
    ASSERT_TRUE(wait_for(
        [&]
        {
            bag_->advance(0.01);
            return !bag_->is_opening();
        }));
    EXPECT_FALSE(opened);
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(bag_->path(), second.folder);
}

TEST_F(RosBagPlotsTest, APlotSaysThatItIsLoading)
{
    open_bag(float64_test_bag::write("bag_plots_text", "/bag_plots/l", {3, 4}));
    Figure     fig;
    Axes&      ax    = fig.subplot(1, 2, 1);
    Axes&      other = fig.subplot(1, 2, 2);
    PlotTarget target;
    target.axes = &ax;
    EXPECT_EQ(bag_plots_->loading_text(ax), "");
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/l", "data", "", target).ok);
    EXPECT_EQ(bag_plots_->loading_text(ax).rfind("Loading ", 0), 0u);
    EXPECT_EQ(bag_plots_->loading_text(other), "");
    ASSERT_TRUE(load({&fig}));
    EXPECT_EQ(bag_plots_->loading_text(ax), "");
}

// A topic the open bag does not have stays live.
TEST_F(RosBagPlotsTest, TopicNotInTheBagPlotsLive)
{
    const auto bag = float64_test_bag::write("bag_plots_other", "/bag_plots/d", {1, 2});
    auto       pub = publisher("/bag_plots/e");
    open_bag(bag);

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/e", "", "", target).ok);
    EXPECT_EQ(plots_->feed_count(), 1u);
    EXPECT_EQ(bag_plots_->pending_count(), 0u);
}

// Two plots of one field both get the recording.
TEST_F(RosBagPlotsTest, TwoPlotsOfOneFieldBothFill)
{
    const auto bag = float64_test_bag::write("bag_plots_twice", "/bag_plots/f", {3, 4});
    open_bag(bag);

    Figure     fig;
    Axes*      cells[] = {&fig.subplot(2, 1, 1), &fig.subplot(2, 1, 2)};
    PlotTarget target;
    for (Axes* ax : cells)
    {
        target.axes = ax;
        ASSERT_TRUE(provider_->plot_topic("/bag_plots/f", "data", "", target).ok);
        // Again in the same plot: it is there already.
        ASSERT_TRUE(provider_->plot_topic("/bag_plots/f", "data", "", target).ok);
        ASSERT_EQ(ax->series().size(), 1u);
    }
    ASSERT_TRUE(load({&fig}));
    for (Axes* ax : cells)
    {
        const auto* line = dynamic_cast<const LineSeries*>(ax->series()[0].get());
        ASSERT_NE(line, nullptr);
        EXPECT_EQ(ys(*line), (std::vector<double>{3, 4}));
    }
}

// The figure goes before the recording is read: nothing is written anywhere.
TEST_F(RosBagPlotsTest, FigureClosedBeforeTheDataArrives)
{
    const auto bag = float64_test_bag::write("bag_plots_gone", "/bag_plots/g", {1, 2, 3});
    open_bag(bag);

    auto       fig = std::make_unique<Figure>();
    PlotTarget target;
    target.axes = &fig->subplot(1, 1, 1);
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/g", "data", "", target).ok);
    EXPECT_EQ(bag_plots_->pending_count(), 1u);
    fig.reset();

    Figure other;
    other.subplot(1, 1, 1);
    ASSERT_TRUE(load({&other}));
    EXPECT_TRUE(other.axes()[0]->series().empty());
}

// Its tab went to another window before the data arrived, or this window's
// plots went first (the window closed, the add-on was switched off).
TEST_F(RosBagPlotsTest, LineTakenByAnotherWindowWhileItIsRead)
{
    open_bag(float64_test_bag::write("bag_plots_taken", "/bag_plots/t", {5, 6, 7}));
    for (const bool closed : {false, true})
    {
        SCOPED_TRACE(closed);
        Figure      fig;
        std::string error;
        LineSeries* line = bag_plots_->plot({.topic = "/bag_plots/t", .field = "data"},
                                            fig.subplot(1, 1, 1),
                                            error);
        ASSERT_NE(line, nullptr) << error;
        if (closed)
            bag_plots_ = std::make_unique<RosBagPlots>(*core_, *bag_);
        else
            ASSERT_TRUE(load({}));
        EXPECT_EQ(line->point_count(), 0u);

        RosBagPlots   other(*core_, *bag_);
        Figure* const figures[] = {&fig};
        bool          filled    = false;   // tick() says so once
        EXPECT_TRUE(wait_for([&] { return filled = filled || other.tick(figures); }));
        EXPECT_EQ(ys(*line), (std::vector<double>{5, 6, 7}));
    }
}

// Another bag opened while the first is read: the first bag's data never
// lands in the plot.
TEST_F(RosBagPlotsTest, BagReplacedBeforeTheDataArrives)
{
    const auto first  = float64_test_bag::write("bag_plots_first", "/bag_plots/h", {1, 2});
    const auto second = float64_test_bag::write("bag_plots_second", "/bag_plots/h", {8, 9});
    open_bag(first);

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/h", "data", "", target).ok);
    open_bag(second);
    ASSERT_TRUE(load({&fig}));
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_TRUE(ys(*line).empty());
}

// A field the bag's type does not have is refused, and nothing is added.
TEST_F(RosBagPlotsTest, UnknownFieldIsRefused)
{
    const auto bag = float64_test_bag::write("bag_plots_field", "/bag_plots/i", {1});
    open_bag(bag);

    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes          = &ax;
    const PlotResult res = provider_->plot_topic_field("/bag_plots/i", "nope", target);
    EXPECT_FALSE(res.ok);
    EXPECT_TRUE(ax.series().empty());
    EXPECT_EQ(plots_->feed_count(), 0u);
}

// Playback, seeks and steps move the playhead; the plots stay as they are.
TEST_F(RosBagPlotsTest, PlaybackNeverChangesTheSamples)
{
    const auto bag = float64_test_bag::write("bag_plots_play", "/bag_plots/p", {1, 2, 3, 4, 5});
    open_bag(bag);
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget target;
    target.axes = &ax;
    ASSERT_TRUE(provider_->plot_topic("/bag_plots/p", "", "", target).ok);
    ASSERT_TRUE(load({&fig}));
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    const std::vector<double> before = ys(*line);
    ASSERT_EQ(before.size(), 5u);

    BagPlayer* player = core_->bag_player();
    ASSERT_NE(player, nullptr);
    player->play();
    for (int i = 0; i < 5; ++i)
        bag_->advance(0.05);
    EXPECT_NEAR(player->playhead_sec(), 0.25, 1e-6);
    player->pause();
    player->seek(0.1);
    ASSERT_TRUE(load({&fig}));
    EXPECT_NEAR(player->playhead_sec(), 0.1, 1e-6);
    EXPECT_EQ(ys(*line), before);
}

// The TF tree shows the frames of the live graph or of the bag, never both.
TEST_F(RosBagPlotsTest, BagSwitchesTheSharedTfBetweenLiveAndBag)
{
    const auto bag = float64_test_bag::write("bag_plots_tf", "/bag_plots/t", {1, 2});
    ASSERT_TRUE(core_->tf().is_started());
    TransformStamp frame;
    frame.parent_frame = "world";
    frame.child_frame  = "live_link";
    frame.stamp_ns     = 1;
    core_->tf().buffer().inject_transform(frame);
    ASSERT_TRUE(core_->tf().buffer().has_frame("live_link"));

    open_bag(bag);
    EXPECT_FALSE(core_->tf().is_started());
    EXPECT_FALSE(core_->tf().buffer().has_frame("live_link"));
    frame.child_frame = "bag_link";
    core_->tf().buffer().inject_transform(frame);

    bag_->close();
    EXPECT_TRUE(core_->tf().is_started());
    EXPECT_FALSE(core_->tf().buffer().has_frame("bag_link"));
}

TEST_F(RosBagPlotsTest, AMissingBagKeepsTheOpenOneAndASecondReplacesIt)
{
    const auto  a = float64_test_bag::write("bag_plots_first", "/bag_plots/1", {1, 2});
    const auto  b = float64_test_bag::write("bag_plots_second", "/bag_plots/2", {1, 2});
    std::string error;
    EXPECT_FALSE(bag_->open(a.folder + "_missing", error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(bag_->is_open());

    open_bag(a);
    EXPECT_FALSE(bag_->open(a.folder + "_missing", error));
    EXPECT_EQ(core_->bag_player()->bag_path(), a.folder);
    open_bag(b);
    EXPECT_EQ(core_->bag_player()->bag_path(), b.folder);
    EXPECT_TRUE(bag_->topic_type("/bag_plots/1").empty());
    EXPECT_FALSE(bag_->topic_type("/bag_plots/2").empty());
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    rclcpp::init(argc, argv);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}
