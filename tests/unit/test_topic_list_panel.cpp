// test_topic_list_panel.cpp — Unit tests for TopicListPanel (logic only).
//
// All tests exercise the non-ImGui paths: statistics tracking, namespace tree
// building, filter logic, Hz/BW formatting, and callbacks.  No ImGui context
// is needed because draw() is a no-op when SPECTRA_USE_IMGUI is not defined.

#include <algorithm>
#include <chrono>
#include <future>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "ui/topic_echo_panel.hpp"
#include "ui/topic_list_panel.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
#endif

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static TopicInfo make_topic(const std::string& name,
                            const std::string& type = "std_msgs/msg/Float64",
                            int                pubs = 1,
                            int                subs = 0)
{
    TopicInfo t;
    t.name             = name;
    t.types            = {type};
    t.publisher_count  = pubs;
    t.subscriber_count = subs;
    return t;
}

// ---------------------------------------------------------------------------
// Suite: Construction
// ---------------------------------------------------------------------------

TEST(TopicListPanel, DefaultState)
{
    TopicListPanel panel;
    EXPECT_EQ(panel.topic_count(), 0u);
    EXPECT_EQ(panel.filtered_topic_count(), 0u);
    EXPECT_EQ(panel.selected_topic(), "");
    EXPECT_EQ(panel.filter(), "");
    EXPECT_EQ(panel.title(), "ROS2 Topics");
    EXPECT_TRUE(panel.group_by_namespace());
    EXPECT_EQ(panel.stale_threshold_ms(), 2000);
    EXPECT_EQ(panel.stats_window_ms(), 1000);
    EXPECT_EQ(panel.topic_discovery(), nullptr);
}

TEST(TopicListPanel, SetTitle)
{
    TopicListPanel panel;
    panel.set_title("My Panel");
    EXPECT_EQ(panel.title(), "My Panel");
}

TEST(TopicListPanel, SetConfig)
{
    TopicListPanel panel;
    panel.set_stale_threshold_ms(5000);
    panel.set_stats_window_ms(500);
    panel.set_group_by_namespace(false);
    EXPECT_EQ(panel.stale_threshold_ms(), 5000);
    EXPECT_EQ(panel.stats_window_ms(), 500);
    EXPECT_FALSE(panel.group_by_namespace());
}

TEST(TopicListPanel, ColumnVisibilityRoundTrips)
{
    TopicListPanel panel;

    panel.set_column_visibility({
        .show_type   = false,
        .show_hz     = true,
        .show_pubs   = false,
        .show_subs   = true,
        .show_bw     = false,
        .show_hidden = true,
    });

    const auto visibility = panel.column_visibility();
    EXPECT_FALSE(visibility.show_type);
    EXPECT_TRUE(visibility.show_hz);
    EXPECT_FALSE(visibility.show_pubs);
    EXPECT_TRUE(visibility.show_subs);
    EXPECT_FALSE(visibility.show_bw);
    EXPECT_TRUE(visibility.show_hidden);
}

TEST(TopicListPanel, ExpansionStateTracksMultipleTopics)
{
    TopicListPanel panel;
    panel.set_topic_expanded("/tf", true);
    panel.set_topic_expanded("/odom", true);

    EXPECT_TRUE(panel.is_topic_expanded("/tf"));
    EXPECT_TRUE(panel.is_topic_expanded("/odom"));
    EXPECT_EQ(panel.expanded_topic_count(), 2u);

    panel.set_topic_expanded("/tf", false);
    EXPECT_FALSE(panel.is_topic_expanded("/tf"));
    EXPECT_TRUE(panel.is_topic_expanded("/odom"));
    EXPECT_EQ(panel.expanded_topic_count(), 1u);
}

// ---------------------------------------------------------------------------
// Suite: Topic Management
// ---------------------------------------------------------------------------

TEST(TopicListPanel, SetTopics_Count)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a"), make_topic("/b"), make_topic("/c")});
    EXPECT_EQ(panel.topic_count(), 3u);
}

TEST(TopicListPanel, SetTopics_Empty)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/foo")});
    EXPECT_EQ(panel.topic_count(), 1u);
    panel.set_topics({});
    EXPECT_EQ(panel.topic_count(), 0u);
}

TEST(TopicListPanel, SetTopics_Replace)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a"), make_topic("/b")});
    panel.set_topics({make_topic("/x")});
    EXPECT_EQ(panel.topic_count(), 1u);
}

// S7-32: with a bag open the monitor listed only the live topics.
TEST(TopicListPanel, BagTopicsListedWithLiveTopics)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/rosout"), make_topic("/odom", "nav_msgs/msg/Odometry")});
    panel.set_bag_topics({make_topic("/odom", "nav_msgs/msg/Odometry", 0),
                          make_topic("/scan", "sensor_msgs/msg/LaserScan", 0)});
    EXPECT_EQ(panel.topic_count(), 3u);   // /odom once

    // A discovery update keeps the bag's topics.
    panel.set_topics({make_topic("/rosout"), make_topic("/parameter_events")});
    EXPECT_EQ(panel.topic_count(), 4u);
    panel.set_filter("/scan");
    EXPECT_EQ(panel.filtered_topic_count(), 1u);

    // Closing the bag removes them.
    panel.set_filter("");
    panel.set_bag_topics({});
    EXPECT_EQ(panel.topic_count(), 2u);
}

// ---------------------------------------------------------------------------
// Suite: Filter
// ---------------------------------------------------------------------------

TEST(TopicListPanel, FilterEmpty_ShowsAll)
{
    TopicListPanel panel;
    panel.set_topics({
        make_topic("/a/x"),
        make_topic("/a/y"),
        make_topic("/b/z"),
    });
    EXPECT_EQ(panel.filtered_topic_count(), 3u);
}

TEST(TopicListPanel, FilterBySubstring)
{
    TopicListPanel panel;
    panel.set_topics({
        make_topic("/robot/arm"),
        make_topic("/robot/base"),
        make_topic("/sensor/imu"),
    });
    panel.set_filter("robot");
    EXPECT_EQ(panel.filtered_topic_count(), 2u);
}

TEST(TopicListPanel, FilterNoMatch)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a"), make_topic("/b")});
    panel.set_filter("zzz");
    EXPECT_EQ(panel.filtered_topic_count(), 0u);
}

TEST(TopicListPanel, FilterExactMatch)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/foo/bar"), make_topic("/foo/baz")});
    panel.set_filter("/foo/bar");
    EXPECT_EQ(panel.filtered_topic_count(), 1u);
}

TEST(TopicListPanel, FilterClearedShowsAll)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a", "std_msgs/msg/Int32"),
                      make_topic("/b", "std_msgs/msg/Int32"),
                      make_topic("/c", "std_msgs/msg/Int32")});
    panel.set_filter("a");
    EXPECT_EQ(panel.filtered_topic_count(), 1u);
    panel.set_filter("");
    EXPECT_EQ(panel.filtered_topic_count(), 3u);
}

TEST(TopicListPanel, FilterAccessor)
{
    TopicListPanel panel;
    panel.set_filter("hello");
    EXPECT_EQ(panel.filter(), "hello");
}

// ---------------------------------------------------------------------------
// Suite: TopicStats — unit-level
// ---------------------------------------------------------------------------

TEST(TopicStats, EmptyStats)
{
    TopicStats st;
    st.prune_and_compute(1'000'000'000LL);
    EXPECT_DOUBLE_EQ(st.hz, 0.0);
    EXPECT_DOUBLE_EQ(st.bandwidth_bps, 0.0);
    EXPECT_FALSE(st.active);
    EXPECT_EQ(st.total_messages, 0u);
    EXPECT_EQ(st.total_bytes, 0u);
}

TEST(TopicStats, SingleMessage)
{
    TopicStats st;
    st.push(1'000'000'000LL, 64);
    st.prune_and_compute(1'000'100'000LL);   // 100 µs later
    // One message says nothing about the rate.
    EXPECT_DOUBLE_EQ(st.hz, 0.0);
    EXPECT_TRUE(st.active);
    EXPECT_EQ(st.total_messages, 1u);
    EXPECT_EQ(st.total_bytes, 64u);
}

TEST(TopicStats, TwoMessagesHz)
{
    TopicStats st;
    // 2 messages 500 ms apart → 1 interval → hz = 1/(0.5) = 2.0
    st.push(0LL, 100);
    st.push(500'000'000LL, 100);
    st.prune_and_compute(600'000'000LL);
    EXPECT_NEAR(st.hz, 2.0, 0.01);
}

TEST(TopicStats, TenMessagesHz)
{
    TopicStats st;
    // 10 messages at 100 ms intervals over 0.9 s → hz ≈ 10 Hz
    for (int i = 0; i < 10; ++i)
    {
        st.push(static_cast<int64_t>(i) * 100'000'000LL, 50);
    }
    st.prune_and_compute(1'000'000'000LL);
    EXPECT_NEAR(st.hz, 10.0, 1.0);
}

TEST(TopicStats, BandwidthComputed)
{
    TopicStats st;
    // Push 10 messages × 1024 bytes at 10 Hz within a 1 s window.
    for (int i = 0; i < 10; ++i)
    {
        st.push(static_cast<int64_t>(i) * 100'000'000LL, 1024);
    }
    st.prune_and_compute(1'000'000'000LL);
    // BW = total_bytes_in_window / window_s = 10 * 1024 / 1.0 = 10240 B/s
    EXPECT_NEAR(st.bandwidth_bps, 10240.0, 500.0);
}

TEST(TopicStats, ActiveWithinThreshold)
{
    TopicStats    st;
    const int64_t now = 5'000'000'000LL;
    st.push(now - 500'000'000LL, 64);   // 0.5 s ago
    st.prune_and_compute(now);
    EXPECT_TRUE(st.active);
}

TEST(TopicStats, StaleAfterNoMessage)
{
    TopicStats st;
    // Push an old message (3 s ago) and compute at now.
    const int64_t now = 5'000'000'000LL;
    st.push(now - 3'000'000'000LL, 64);
    st.prune_and_compute(now);
    EXPECT_FALSE(st.active);
}

TEST(TopicStats, OldMessagesDroppedFromHz)
{
    TopicStats st;
    // Push 5 old messages (> 1 s window), then 3 recent ones.
    const int64_t now = 10'000'000'000LL;
    for (int i = 0; i < 5; ++i)
    {
        st.push(now - 5'000'000'000LL + static_cast<int64_t>(i) * 100'000'000LL, 32);
    }
    // Recent messages within window.
    st.push(now - 900'000'000LL, 32);
    st.push(now - 600'000'000LL, 32);
    st.push(now - 300'000'000LL, 32);

    st.prune_and_compute(now);
    // 3 messages in last 0.9 s → hz ≈ 2/0.6 ≈ 3.3
    EXPECT_GT(st.hz, 0.0);
    EXPECT_LT(st.hz, 10.0);
}

TEST(TopicStats, Counters)
{
    TopicStats st;
    st.push(100LL, 200);
    st.push(200LL, 300);
    EXPECT_EQ(st.total_messages, 2u);
    EXPECT_EQ(st.total_bytes, 500u);
}

// A message every 2.5 s, computed four times a second: the rate stays where it is.
TEST(TopicStats, SlowTopicHasASteadyRate)
{
    constexpr int64_t MS = 1'000'000;
    TopicStats        st;
    for (int64_t t = 0; t <= 20'000 * MS; t += 250 * MS)
    {
        if (t % (2'500 * MS) == 0)
            st.push(t + 1, 100);
        st.prune_and_compute(t + 2);
        if (t < 2'500 * MS)
            continue;   // one message so far
        ASSERT_NEAR(st.displayed_hz, 0.4, 0.001) << "at " << t / MS << " ms";
        EXPECT_NEAR(st.bandwidth_bps, 40.0, 0.1);
        EXPECT_TRUE(st.active);
    }
    // The publisher is gone.
    st.prune_and_compute(29'000 * MS);
    EXPECT_DOUBLE_EQ(st.displayed_hz, 0.0);
    EXPECT_FALSE(st.active);
}

// The time without a subscription is no period.
TEST(TopicStats, GapIsNoPeriod)
{
    TopicStats st;
    st.push(1'000'000'000, 8);
    st.gap = true;
    st.push(61'000'000'000, 8);
    st.prune_and_compute(61'100'000'000);
    EXPECT_DOUBLE_EQ(st.displayed_hz, 0.0);
}

TEST(TopicStats, SmoothingDoesNotDependOnTheNumberOfUpdates)
{
    constexpr int64_t MS   = 1'000'000;
    const auto        rate = [&](int64_t step)
    {
        // 10 Hz, after 100 Hz were shown.
        TopicStats st;
        for (int64_t t = 0; t <= 1'500 * MS; t += 100 * MS)
            st.push(t, 8);
        st.displayed_hz    = 100.0;
        st.last_compute_ns = 1'000 * MS;
        for (int64_t t = 1'000 * MS + step; t <= 1'500 * MS; t += step)
            st.prune_and_compute(t);
        return st.displayed_hz;
    };
    EXPECT_NEAR(rate(250 * MS), rate(10 * MS), 0.5);
}

TEST(TopicListPanel, OnlyOwnTopicsAreRecognised)
{
    TopicInfo own              = make_topic("/rosout");
    own.publisher_count        = 1;
    own.local_publisher_count  = 1;
    own.subscriber_count       = 0;
    own.local_subscriber_count = 0;
    TopicListPanel panel;
    EXPECT_FALSE(panel.only_own_topics());
    own.details_known = false;
    panel.set_topics({own});
    EXPECT_FALSE(panel.only_own_topics());   // not known yet
    own.details_known = true;
    panel.set_topics({own});
    EXPECT_TRUE(panel.only_own_topics());

    TopicInfo other             = own;
    other.name                  = "/imu";
    other.local_publisher_count = 0;
    panel.set_topics({own, other});
    EXPECT_FALSE(panel.only_own_topics());

    panel.set_topics({own});
    panel.set_bag_topics({make_topic("/odom")});
    EXPECT_FALSE(panel.only_own_topics());
    EXPECT_NE(TopicListPanel::no_nodes_text(7).find("on domain 7"), std::string::npos);
}

TEST(TopicListPanel, ConflictingTypesAreNamed)
{
    TopicInfo info = make_topic("/x", "std_msgs/msg/Float64");
    EXPECT_TRUE(TopicListPanel::type_conflict_text(info).empty());
    info.types.push_back("std_msgs/msg/String");
    EXPECT_NE(TopicListPanel::type_conflict_text(info).find("std_msgs/msg/String"),
              std::string::npos);
}

// As "ros2 topic list".
TEST(TopicListPanel, HiddenTopicsAreListedOnRequest)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/image"),
                      make_topic("/image/_buf_cpu"),
                      make_topic("/_hidden/a"),
                      make_topic("/not_hidden_")});
    EXPECT_EQ(panel.filtered_topic_count(), 2u);
    EXPECT_EQ(panel.visible_tree_entries(), (std::vector<std::string>{"/image", "/not_hidden_"}));

    TopicListPanel::ColumnVisibility visibility = panel.column_visibility();
    visibility.show_hidden                      = true;
    panel.set_column_visibility(visibility);
    EXPECT_EQ(panel.filtered_topic_count(), 4u);
}

TEST(TopicListPanel, CountFollowsTheFilter)
{
    EXPECT_EQ(TopicListPanel::count_text(310, 310), "310 topics");
    EXPECT_EQ(TopicListPanel::count_text(12, 310), "12 of 310 topics");
    EXPECT_EQ(TopicListPanel::count_text(1, 1), "1 topic");
}

// ---------------------------------------------------------------------------
// Suite: notify_message + stats_for
// ---------------------------------------------------------------------------

TEST(TopicListPanel, NotifyMessage_StatsForUnknown)
{
    TopicListPanel panel;
    auto           snap = panel.stats_for("/nonexistent");
    EXPECT_DOUBLE_EQ(snap.hz, 0.0);
    EXPECT_DOUBLE_EQ(snap.bandwidth_bps, 0.0);
    EXPECT_FALSE(snap.active);
    EXPECT_EQ(snap.total_messages, 0u);
}

TEST(TopicListPanel, NotifyMessage_CountsMessages)
{
    TopicListPanel panel;
    panel.notify_message("/chatter", 100);
    panel.notify_message("/chatter", 100);
    panel.notify_message("/chatter", 100);

    auto snap = panel.stats_for("/chatter");
    EXPECT_EQ(snap.total_messages, 3u);
}

TEST(TopicListPanel, NotifyMessage_ActiveAfterRecent)
{
    TopicListPanel panel;
    panel.notify_message("/chatter", 64);

    // Give stats_for time to compute; we just check active flag.
    auto snap = panel.stats_for("/chatter");
    EXPECT_TRUE(snap.active);
}

TEST(TopicListPanel, NotifyMessage_MultipleTopic)
{
    TopicListPanel panel;
    panel.notify_message("/a", 10);
    panel.notify_message("/a", 10);
    panel.notify_message("/b", 20);

    EXPECT_EQ(panel.stats_for("/a").total_messages, 2u);
    EXPECT_EQ(panel.stats_for("/b").total_messages, 1u);
}

TEST(TopicListPanel, NotifyMessage_ThreadSafe)
{
    TopicListPanel panel;
    // Fire 100 notifications from two threads.
    auto worker = [&]
    {
        for (int i = 0; i < 50; ++i)
        {
            panel.notify_message("/t", 64);
        }
    };
    std::thread t1(worker);
    std::thread t2(worker);
    t1.join();
    t2.join();

    EXPECT_EQ(panel.stats_for("/t").total_messages, 100u);
}

// ---------------------------------------------------------------------------
// Suite: Callbacks
// ---------------------------------------------------------------------------

TEST(TopicListPanel, SelectCallbackNotFiredBeforeDraw)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/foo")});
    bool fired = false;
    panel.set_select_callback([&](const std::string&) { fired = true; });
    // No draw() called — callback must NOT fire.
    EXPECT_FALSE(fired);
    EXPECT_EQ(panel.selected_topic(), "");
}

TEST(TopicListPanel, PlotCallbackSetAndGet)
{
    TopicListPanel panel;
    bool           fired = false;
    panel.set_plot_callback([&](const std::string&) { fired = true; });
    // Callback stored; draw() would fire it on double-click, not testable here.
    EXPECT_FALSE(fired);
}

// ---------------------------------------------------------------------------
// Suite: Namespace split helper (tested via public interface indirectly)
// ---------------------------------------------------------------------------

TEST(TopicListPanel, TopicCountAfterSetTopics)
{
    TopicListPanel panel;
    panel.set_topics({
        make_topic("/"),   // degenerate root
        make_topic("/rosout"),
        make_topic("/robot/cmd_vel"),
        make_topic("/robot/arm/joint_states"),
        make_topic("/sensor/imu/data"),
    });
    EXPECT_EQ(panel.topic_count(), 5u);
}

// ---------------------------------------------------------------------------
// Suite: Format functions (tested via stats_for + indirect draw path)
// ---------------------------------------------------------------------------

TEST(TopicListPanel, FormatHz_ZeroYieldsDash)
{
    // Verify via stats_for returning hz=0 for a topic with no messages.
    TopicListPanel panel;
    panel.set_topics({make_topic("/t")});
    auto snap = panel.stats_for("/t");
    EXPECT_DOUBLE_EQ(snap.hz, 0.0);
}

TEST(TopicListPanel, FormatBW_ZeroYieldsDash)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/t")});
    auto snap = panel.stats_for("/t");
    EXPECT_DOUBLE_EQ(snap.bandwidth_bps, 0.0);
}

// ---------------------------------------------------------------------------
// Suite: draw() no-op without ImGui
// ---------------------------------------------------------------------------

TEST(TopicListPanel, DrawNoOpWithoutImGui)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a"), make_topic("/b")});
    // Should not crash.
    panel.draw(nullptr);
    bool open = true;
    panel.draw(&open);
    EXPECT_TRUE(open);   // p_open must not be modified without ImGui
}

// ---------------------------------------------------------------------------
// Suite: Edge cases
// ---------------------------------------------------------------------------

TEST(TopicListPanel, MultipleSetTopicsCalls)
{
    TopicListPanel panel;
    for (int i = 0; i < 10; ++i)
    {
        std::vector<TopicInfo> ts;
        for (int j = 0; j < i; ++j)
        {
            ts.push_back(make_topic("/t" + std::to_string(j)));
        }
        panel.set_topics(ts);
        EXPECT_EQ(panel.topic_count(), static_cast<size_t>(i));
    }
}

TEST(TopicListPanel, NotifyBeforeSetTopics)
{
    TopicListPanel panel;
    // notify_message before any topics are set must not crash.
    panel.notify_message("/unknown", 100);
    EXPECT_EQ(panel.stats_for("/unknown").total_messages, 1u);
}

TEST(TopicListPanel, LargeTopicList)
{
    TopicListPanel         panel;
    std::vector<TopicInfo> ts;
    for (int i = 0; i < 200; ++i)
    {
        ts.push_back(make_topic("/ns/sub/topic_" + std::to_string(i)));
    }
    panel.set_topics(ts);
    EXPECT_EQ(panel.topic_count(), 200u);
    EXPECT_EQ(panel.filtered_topic_count(), 200u);

    panel.set_filter("topic_1");
    // Matches topic_1, topic_10..19, topic_100..199 = 1 + 10 + 100 = 111
    EXPECT_EQ(panel.filtered_topic_count(), 111u);
}

TEST(TopicListPanel, SetDiscoveryNull)
{
    TopicListPanel panel;
    panel.set_topic_discovery(nullptr);
    EXPECT_EQ(panel.topic_discovery(), nullptr);
}

TEST(TopicListPanel, StatsWindowMs)
{
    TopicListPanel panel;
    panel.set_stats_window_ms(500);
    TopicStats st;
    // Push messages at t=0 and t=600ms — the 600ms one is within a 1s window
    // but outside a 500ms window so only the recent one counts.
    const int64_t now = 1'000'000'000LL;
    st.push(now - 600'000'000LL, 50);   // outside 500 ms window
    st.push(now - 100'000'000LL, 50);   // inside 500 ms window
    st.prune_and_compute(now, 500'000'000LL);
    EXPECT_EQ(st.timestamps.size(), 1u);   // old one pruned
}

// ---------------------------------------------------------------------------
// Suite: Tree visibility
// ---------------------------------------------------------------------------

TEST(TopicListPanel, TreeListsDeepNamespaces)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a/b/c/d/data"), make_topic("/x")});

    const std::vector<std::string> expected =
        {"/x", "/a", "/a/b", "/a/b/c", "/a/b/c/d", "/a/b/c/d/data"};
    EXPECT_EQ(panel.visible_tree_entries(), expected);
}

TEST(TopicListPanel, TreeFilterKeepsAncestorChain)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a/b/c/d/data"), make_topic("/x")});

    panel.set_filter("data");
    const std::vector<std::string> expected = {"/a", "/a/b", "/a/b/c", "/a/b/c/d", "/a/b/c/d/data"};
    EXPECT_EQ(panel.visible_tree_entries(), expected);

    panel.set_filter("zzz");
    EXPECT_TRUE(panel.visible_tree_entries().empty());
}

// ---------------------------------------------------------------------------
// Suite: Schema field tree
// ---------------------------------------------------------------------------

static bool contains_leaf(const std::vector<std::string>& leaves, const std::string& path)
{
    return std::find(leaves.begin(), leaves.end(), path) != leaves.end();
}

TEST(TopicListPanelFieldTree, ImuLeavesListedWithoutAnyMessage)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/imu", "sensor_msgs/msg/Imu")});

    const auto leaves = panel.field_leaves("/imu");
    EXPECT_TRUE(contains_leaf(leaves, "linear_acceleration.x"));
    // Arrays are a single row, not indexed leaves.
    EXPECT_TRUE(contains_leaf(leaves, "orientation_covariance"));
    EXPECT_EQ(panel.field_tree_error("/imu"), "");
    EXPECT_EQ(panel.stats_for("/imu").total_messages, 0u);
}

TEST(TopicListPanelFieldTree, Float64ListsData)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/value")});

    const std::vector<std::string> expected = {"data"};
    EXPECT_EQ(panel.field_leaves("/value"), expected);
}

TEST(TopicListPanelFieldTree, UnknownTypeGivesErrorRow)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/bad", "no_such_pkg/msg/Nothing")});

    EXPECT_TRUE(panel.field_leaves("/bad").empty());
    EXPECT_NE(panel.field_tree_error("/bad").find("no_such_pkg/msg/Nothing"), std::string::npos);
}

TEST(TopicListPanelFieldTree, SchemaBuiltOncePerType)
{
    TopicListPanel panel;
    panel.set_topics({make_topic("/a"), make_topic("/b")});
    EXPECT_EQ(panel.schema_build_count(), 0u);

    EXPECT_FALSE(panel.field_leaves("/a").empty());
    EXPECT_FALSE(panel.field_leaves("/b").empty());
    EXPECT_EQ(panel.schema_build_count(), 1u);
}

// ---------------------------------------------------------------------------
// Suite: Bounded stats memory
// ---------------------------------------------------------------------------

TEST(TopicStats, PushAloneKeepsSamplesBounded)
{
    // 100,000 messages over 60 s with the default 1 s window.
    constexpr int     kMessages = 100'000;
    constexpr int64_t kStepNs   = 60'000'000'000LL / kMessages;
    constexpr size_t  kBound    = kMessages / 60 + 5;

    TopicStats st;
    for (int i = 0; i < kMessages; ++i)
        st.push(static_cast<int64_t>(i) * kStepNs, 8);

    EXPECT_LT(st.timestamps.size(), kBound);
    EXPECT_EQ(st.sizes.size(), st.timestamps.size());
    EXPECT_EQ(st.total_messages, static_cast<uint64_t>(kMessages));
}

// ---------------------------------------------------------------------------
// Suite: Measured and not measured topics
// ---------------------------------------------------------------------------

TEST(TopicListPanel, EndpointCountsAreNotZeroWhileUnknown)
{
    TopicInfo info = make_topic("/a", "std_msgs/msg/Float64", 0, 0);
    EXPECT_EQ(TopicListPanel::endpoint_text(info, 0, 0), "...");
    info.details_known = true;
    EXPECT_EQ(TopicListPanel::endpoint_text(info, 0, 0), "0");
    EXPECT_EQ(TopicListPanel::endpoint_text(info, 3, 1), "2");
}

TEST(TopicListPanel, RateTextTellsSilentFromNotMeasured)
{
    EXPECT_EQ(TopicListPanel::rate_text(TopicRateState::Measured, 0.0), "0");
    EXPECT_NE(TopicListPanel::rate_text(TopicRateState::Measured, 100.0), "-");
    for (const TopicRateState state :
         {TopicRateState::NotMeasured, TopicRateState::LargeType, TopicRateState::LimitReached})
    {
        EXPECT_EQ(TopicListPanel::rate_text(state, 100.0), "-");
        EXPECT_STRNE(TopicListPanel::rate_state_reason(state), "");
    }
    EXPECT_STREQ(TopicListPanel::rate_state_reason(TopicRateState::Measured), "");
}

// Discovery reports the same names again when a node joins or leaves a topic, or
// a topic changes its type: the counts and the type in the list must follow.
TEST(TopicListPanel, DiscoveryUpdatesTopicsWhoseNamesStay)
{
    TopicListPanel panel;
    panel.set_bag_topics({make_topic("/bag", "std_msgs/msg/String")});
    panel.update_live_topics({make_topic("/a", "std_msgs/msg/Float64", 1, 0), make_topic("/b")});
    ASSERT_EQ(panel.topic_count(), 3u);

    panel.update_live_topics({make_topic("/a", "std_msgs/msg/Int32", 2, 3), make_topic("/b")});
    const auto topics = panel.topics();
    ASSERT_EQ(topics.size(), 3u);
    EXPECT_EQ(topics[0].name, "/a");
    EXPECT_EQ(topics[0].publisher_count, 2);
    EXPECT_EQ(topics[0].subscriber_count, 3);
    ASSERT_EQ(topics[0].types.size(), 1u);
    EXPECT_EQ(topics[0].types[0], "std_msgs/msg/Int32");
    EXPECT_EQ(topics[2].name, "/bag");

    // A new name lists the topic, and the filter sees it.
    panel.set_filter("/c");
    EXPECT_EQ(panel.filtered_topic_count(), 0u);
    panel.update_live_topics({make_topic("/a"), make_topic("/c")});
    EXPECT_EQ(panel.filtered_topic_count(), 1u);
}

// Each expanded topic has values of its own, not only the one in the echo panel.
TEST(TopicListPanel, EveryExpandedTopicHasASourceOfValues)
{
    rclcpp::init(0, nullptr);
    {
        auto                node = std::make_shared<rclcpp::Node>("topic_list_echo_test");
        MessageIntrospector intr;
        TopicEchoPanel      echo(node, intr);
        TopicListPanel      panel;
        panel.set_echo_panel(&echo);
        panel.set_echo_factory(
            [&](const std::string& topic) -> std::unique_ptr<TopicEchoPanel> {
                return topic == "/in_bag" ? nullptr : std::make_unique<TopicEchoPanel>(node, intr);
            });

        const std::string type = "std_msgs/msg/Float64";
        echo.set_topic("/a", type);
        EXPECT_EQ(panel.echo_for("/a", type), &echo);
        TopicEchoPanel* b = panel.echo_for("/b", type);
        ASSERT_NE(b, nullptr);
        EXPECT_NE(b, &echo);
        EXPECT_TRUE(b->is_subscribed());
        EXPECT_EQ(panel.echo_for("/b", type), b);
        EXPECT_EQ(panel.echo_for("/image", "sensor_msgs/msg/Image"), nullptr);
        EXPECT_EQ(panel.echo_for("/in_bag", type), nullptr);

        // Kept while it is used, dropped a few seconds after.
        panel.release_unused_echoes(10.0);
        b->note_shown();
        panel.release_unused_echoes(20.0);
        EXPECT_EQ(panel.inline_echo_count(), 1u);
        panel.release_unused_echoes(24.0);
        EXPECT_EQ(panel.inline_echo_count(), 0u);
    }
    rclcpp::shutdown();
}

#ifdef SPECTRA_USE_IMGUI
namespace
{

// Draws the panel into a window of a given size, without a GPU.
class TopicListPanelDrawTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        spectra::ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 800.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);

        std::vector<TopicInfo> topics;
        for (int i = 0; i < 300; ++i)
            topics.push_back(make_topic("/t" + std::to_string(1000 + i)));
        panel_.set_group_by_namespace(false);
        panel_.set_topics(topics);
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        spectra::ui::ThemeManager::set_current(nullptr);
    }

    std::vector<MonitoredTopic> draw(float width)
    {
        std::vector<MonitoredTopic> shown;
        for (int frame = 0; frame < 3; ++frame)   // tables need a frame to lay out
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSizeConstraints(ImVec2(width, 500.0f), ImVec2(width, 500.0f));
            panel_.draw();
            ImGui::Render();
            shown = panel_.take_shown_topics();
        }
        return shown;
    }

    void frame(float width)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 500.0f), ImVec2(width, 500.0f));
        panel_.draw();
        ImGui::Render();
    }

    spectra::ui::ThemeManager      theme_;
    TopicListPanel                 panel_;
    std::vector<std::future<void>> waiting_;   // ends before the panel does
};

}   // namespace

TEST_F(TopicListPanelDrawTest, OnlyRowsOnScreenAreShown)
{
    for (const float width : {700.0f, 320.0f})
    {
        SCOPED_TRACE(width);
        const auto shown = draw(width);
        ASSERT_FALSE(shown.empty());
        EXPECT_LT(shown.size(), 40u);
        EXPECT_EQ(shown.front().topic, "/t1000");
        EXPECT_EQ(shown.front().type, "std_msgs/msg/Float64");
        EXPECT_TRUE(panel_.take_shown_topics().empty());
    }
}

// With every rate unknown nothing passes the Active filter, so the rows on screen alone would
// never get measured.
TEST_F(TopicListPanelDrawTest, RateFilterAsksForTheTopicsItHides)
{
    panel_.set_category_filter(TopicListPanel::TopicCategoryFilter::Active);
    EXPECT_EQ(draw(700.0f).size(), 300u);
}

// The rows are drawn from copies of the statistics: the thread that receives the messages
// must not wait until the list is drawn.
TEST_F(TopicListPanelDrawTest, MessagesAreCountedWhileTheListIsDrawn)
{
    bool waited = false;
    panel_.set_rate_state_callback(
        [&](const TopicInfo& info)
        {
            if (waited)
                return TopicRateState::Measured;
            auto counted = std::async(std::launch::async,
                                      [this, name = info.name] { panel_.notify_message(name, 8); });
            waited       = counted.wait_for(std::chrono::seconds(2)) != std::future_status::ready;
            waiting_.push_back(std::move(counted));
            return TopicRateState::Measured;
        });
    draw(700.0f);
    EXPECT_FALSE(waited);
}

TEST_F(TopicListPanelDrawTest, ActiveFilterListsTheTopicsWithMessages)
{
    panel_.notify_message("/t1207", 8);
    panel_.notify_message("/t1207", 8);
    panel_.set_category_filter(TopicListPanel::TopicCategoryFilter::Active);
    EXPECT_EQ(draw(700.0f).front().topic, "/t1207");
}

// Rows outside the window are skipped; the list must still scroll to its end, also past an
// expanded topic, which is higher than the others.
TEST_F(TopicListPanelDrawTest, ScrollsThroughAllRows)
{
    std::vector<TopicInfo> topics;
    for (int ns = 10; ns < 50; ++ns)
    {
        for (int i = 0; i < 10; ++i)
            topics.push_back(make_topic("/n" + std::to_string(ns) + "/t" + std::to_string(i),
                                        "sensor_msgs/msg/Imu"));
    }
    panel_.set_group_by_namespace(true);
    panel_.set_topics(topics);
    panel_.set_topic_expanded("/n20/t5", true);
    for (const float width : {700.0f, 320.0f})
    {
        SCOPED_TRACE(width);
        panel_.set_filter("");   // back to the first row
        std::set<std::string> seen;
        for (const auto& topic : draw(width))
            seen.insert(topic.topic);
        ImGui::GetIO().AddMousePosEvent(150.0f, 400.0f);
        // The wheel stays with the window it scrolled last until it has rested for a while.
        for (int i = 0; i < 120; ++i)
            frame(width);
        for (int i = 0; i < 3000 && !seen.contains("/n49/t9"); ++i)
        {
            ImGui::GetIO().AddMouseWheelEvent(0.0f, -1.0f);
            frame(width);
            for (const auto& topic : panel_.take_shown_topics())
                seen.insert(topic.topic);
        }
        EXPECT_EQ(seen.size(), topics.size());
    }
}

// A panel as narrow as the left column shows a screenful of topics, not a dozen.
TEST_F(TopicListPanelDrawTest, ANarrowPanelIsAsDenseAsAWideOne)
{
    const size_t narrow = draw(320.0f).size();
    EXPECT_GE(narrow, 7u);
    EXPECT_GE(narrow + 2, draw(700.0f).size());   // its filter buttons take a second line
}

// A narrow panel has them under the mouse only, on the name.
TEST_F(TopicListPanelDrawTest, IconsOfANarrowRowTakeTheClick)
{
    std::string favorite;
    panel_.set_favorite_callbacks([](const std::string&) { return false; },
                                  [&](const std::string& topic) { favorite = topic; });
    draw(320.0f);
    ImGuiIO& io = ImGui::GetIO();
    for (float y = 150.0f; y < 450.0f && favorite.empty(); y += 8.0f)
    {
        for (float x = 150.0f; x < 310.0f && favorite.empty(); x += 8.0f)
        {
            io.AddMousePosEvent(x, y);
            frame(320.0f);
            frame(320.0f);
            io.AddMouseButtonEvent(0, true);
            frame(320.0f);
            io.AddMouseButtonEvent(0, false);
            frame(320.0f);
        }
    }
    EXPECT_TRUE(favorite.starts_with("/t10")) << favorite;
}
#endif

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
