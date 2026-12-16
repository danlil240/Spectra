#include <gtest/gtest.h>

#include "ros_session.hpp"

using namespace spectra::adapters::ros2;

namespace
{
SubscriptionEntry subscription(const std::string& topic, const std::string& field, int slot)
{
    SubscriptionEntry e;
    e.topic        = topic;
    e.field_path   = field;
    e.subplot_slot = slot;
    return e;
}
}   // namespace

TEST(RosSessionMerge, SkipsDuplicateSubscriptions)
{
    RosSession base;
    base.subscriptions.push_back(subscription("/cmd_vel", "linear.x", 1));

    RosSession incoming;
    incoming.subscriptions.push_back(subscription("/cmd_vel", "linear.x", 1));
    incoming.subscriptions.push_back(subscription("/cmd_vel", "linear.y", 1));

    const RosSession merged = merge_sessions(base, incoming);
    ASSERT_EQ(merged.subscriptions.size(), 2u);
    EXPECT_EQ(merged.subscriptions[1].field_path, "linear.y");
}

TEST(RosSessionMerge, KeepsBaseLayoutPanels)
{
    RosSession base;
    base.panels.set_visible("ros.plot_area", true);
    base.panels.set_visible("ros.topic_echo", false);
    base.time_window_s = 45.0;

    RosSession incoming;
    incoming.panels.set_visible("ros.plot_area", false);
    incoming.panels.set_visible("ros.topic_echo", true);
    incoming.time_window_s = 10.0;

    const RosSession merged = merge_sessions(base, incoming);
    EXPECT_TRUE(merged.panels.visible("ros.plot_area"));
    EXPECT_FALSE(merged.panels.visible("ros.topic_echo"));
    EXPECT_DOUBLE_EQ(merged.time_window_s, 45.0);
}
