// What the ROS add-on stores of its plots and settings: binding URIs, session
// entries and the text of files.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "plugin/ros_plot_spec.hpp"
#include "plugin/ros_saved_state.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;

namespace
{
RosPlotSpec expression_spec()
{
    RosPlotSpec spec;
    spec.expression = "sqrt($a^2 + $/b.x)";
    spec.inputs     = {{"$a", "/a", "data", ""}, {"$/b.x", "/b", "x", ""}};
    return spec;
}

void expect_same(const RosPlotSpec& a, const RosPlotSpec& b)
{
    EXPECT_EQ(a.topic, b.topic);
    EXPECT_EQ(a.field, b.field);
    EXPECT_EQ(a.x_field, b.x_field);
    EXPECT_EQ(a.time, b.time);
    EXPECT_EQ(a.scale, b.scale);
    EXPECT_EQ(a.offset, b.offset);
    EXPECT_EQ(a.expression, b.expression);
    ASSERT_EQ(a.inputs.size(), b.inputs.size());
    for (size_t i = 0; i < a.inputs.size(); ++i)
    {
        EXPECT_EQ(a.inputs[i].variable, b.inputs[i].variable);
        EXPECT_EQ(a.inputs[i].topic, b.inputs[i].topic);
        EXPECT_EQ(a.inputs[i].field_path, b.inputs[i].field_path);
    }
}

// Builds `session` in `fig` and returns the specs of the lines, in order.
std::vector<RosPlotSpec> build(const RosSession& session, Figure& fig)
{
    std::vector<RosPlotSpec> specs;
    build_plots(session,
                fig,
                [&](const RosPlotSpec& spec, Axes& ax)
                {
                    specs.push_back(spec);
                    LineSeries& line = ax.line();
                    line.label(plot_label(spec));
                    return &line;
                });
    return specs;
}
}   // namespace

TEST(RosPlotBinding, RoundTrip)
{
    RosPlotSpec field;
    field.topic  = "/imu";
    field.field  = "linear_acceleration.x";
    field.time   = TimeSource::HeaderStamp;
    field.scale  = 0.1;
    field.offset = -1.0 / 3.0;
    RosPlotSpec xy;
    xy.topic   = "/pose";
    xy.x_field = "position[0]";
    xy.field   = "position[1]";
    RosPlotSpec topic_only;
    topic_only.topic = "/later";
    for (const RosPlotSpec& spec : {field, xy, topic_only, expression_spec()})
    {
        const std::string uri  = plot_binding(spec);
        const auto        back = parse_plot_binding(uri);
        ASSERT_TRUE(back) << uri;
        expect_same(*back, spec);
    }
    EXPECT_EQ(plot_binding(xy), "ros:///pose?x=position[0]#position[1]");
}

TEST(RosPlotBinding, WrongUrisAreRefused)
{
    for (const char* uri : {"",
                            "topic://imu",
                            "ros:///imu",
                            "ros://#",
                            "ros://#sin(1)",
                            "ros:///imu?scale=0#x",
                            "ros:///imu?scale=2x#x",
                            "ros:///imu?x#y",
                            "ros:///imu%2#x",
                            "ros://?$a=/a#$a",
                            "ros:///imu?$a=/a:b#x"})
        EXPECT_FALSE(parse_plot_binding(uri)) << uri;
    EXPECT_TRUE(parse_plot_binding("ros:///imu?newer=1#x"));
}

TEST(RosSavedStateTest, PlotsComeBackWithTheirLook)
{
    RosPlotSpec scaled;
    scaled.topic = "/a";
    scaled.field = "data";
    scaled.scale = 2.0;
    RosPlotSpec xy;
    xy.topic   = "/p";
    xy.field   = "y";
    xy.x_field = "x";
    xy.time    = TimeSource::Auto;

    Figure      fig;
    LineSeries& a = fig.subplot(2, 2, 1).line();
    a.label(plot_label(scaled)).color(Color(1.0f, 0.5f, 0.25f, 1.0f)).width(3.5f);
    a.line_style(LineStyle::Dashed);
    LineSeries& b = fig.subplot(2, 2, 3).line();
    b.label("track");
    b.visible(false);
    fig.subplot(2, 2, 3).ylim(-2.0, 5.0);
    fig.subplot(2, 2, 4).line().label("not a ROS line");
    LineSeries&       c        = fig.subplot(2, 2, 4).line();
    const RosPlotSpec computed = expression_spec();
    c.label("speed");

    RosSavedState state;
    ASSERT_TRUE(capture_plots(
        fig,
        [&](const LineSeries& s) -> const RosPlotSpec* {
            return &s == &a ? &scaled : &s == &b ? &xy : &s == &c ? &computed : nullptr;
        },
        state.session));
    state.time_source = TimeSource::HeaderStamp;
    state.history_s   = 0.0;
    state.more_figures.emplace_back();
    state.more_figures[0].subscriptions.emplace_back().topic = "/second";

    RosSavedState read;
    std::string   error;
    ASSERT_TRUE(from_text(to_text(state), read, error)) << error;
    EXPECT_EQ(read.time_source, TimeSource::HeaderStamp);
    EXPECT_EQ(read.history_s, 0.0);
    ASSERT_EQ(read.more_figures.size(), 1u);
    EXPECT_EQ(read.more_figures[0].subscriptions.at(0).topic, "/second");

    Figure     again;
    const auto specs = build(read.session, again);
    ASSERT_EQ(specs.size(), 3u);
    expect_same(specs[0], scaled);
    expect_same(specs[1], xy);
    expect_same(specs[2], computed);
    ASSERT_EQ(again.axes().size(), 4u);
    const auto& a2 = dynamic_cast<const LineSeries&>(*again.axes()[0]->series().at(0));
    EXPECT_EQ(a2.label(), "/a/data x 2");
    EXPECT_FLOAT_EQ(a2.color().g, 0.5f);
    EXPECT_FLOAT_EQ(a2.width(), 3.5f);
    EXPECT_EQ(a2.line_style(), LineStyle::Dashed);
    const auto& b2 = dynamic_cast<const LineSeries&>(*again.axes()[2]->series().at(0));
    EXPECT_EQ(b2.label(), "track");
    EXPECT_FALSE(b2.visible());
    ASSERT_TRUE(again.axes()[2]->explicit_ylim());
    EXPECT_DOUBLE_EQ(again.axes()[2]->explicit_ylim()->min, -2.0);
    ASSERT_EQ(again.axes()[3]->series().size(), 1u);
    EXPECT_EQ(again.axes()[3]->series()[0]->label(), "speed");
}

TEST(RosSavedStateTest, LinesOnTheRightAxisComeBackThere)
{
    const RosPlotSpec left{.topic = "/l", .field = "data"};
    const RosPlotSpec right{.topic = "/r", .field = "data"};
    const RosPlotSpec computed = expression_spec();
    Figure            fig;
    Axes&             ax = fig.subplot(1, 2, 2);
    LineSeries&       a  = ax.line();
    LineSeries&       b  = ax.twinx().line();
    LineSeries&       c  = ax.twinx().line();
    ax.twinx().ylim(-3.0, 3.0);

    RosSavedState state;
    ASSERT_TRUE(capture_plots(
        fig,
        [&](const LineSeries& s) -> const RosPlotSpec* {
            return &s == &a ? &left : &s == &b ? &right : &s == &c ? &computed : nullptr;
        },
        state.session));
    RosSavedState read;
    std::string   error;
    ASSERT_TRUE(from_text(to_text(state), read, error)) << error;

    Figure     again;
    const auto specs = build(read.session, again);
    ASSERT_EQ(specs.size(), 3u);
    const Axes& host = *again.axes().at(1);
    EXPECT_EQ(host.series().size(), 1u);
    ASSERT_NE(host.twin(), nullptr);
    EXPECT_EQ(host.twin()->series().size(), 2u);
    ASSERT_TRUE(host.twin()->explicit_ylim());
    EXPECT_DOUBLE_EQ(host.twin()->explicit_ylim()->max, 3.0);
    EXPECT_FALSE(host.explicit_ylim());
}

// Files spectra-ros wrote: version 1, and a grid smaller than its plots.
TEST(RosSavedStateTest, SessionsOfSpectraRosOpen)
{
    RosSavedState state;
    std::string   error;
    ASSERT_TRUE(from_text(R"({
      "version": 1, "node_name": "old", "layout": "rviz-plot", "fixed_frame": "map",
      "subplot_rows": 1, "subplot_cols": 2,
      "subscriptions": [
        {"topic":"/cmd","field_path":"linear.x","type_name":"t","subplot_slot":4},
        {"topic":"/own","field_path":"data","type_name":"t","subplot_slot":0}],
      "displays": [{"type_id":"grid","topic":"","enabled":true,"config_blob":""}]})",
                          state,
                          error))
        << error;
    EXPECT_FALSE(state.time_source);
    EXPECT_FALSE(state.history_s);
    EXPECT_EQ(state.session.fixed_frame, "map");
    EXPECT_EQ(state.session.displays.size(), 1u);

    Figure fig;
    EXPECT_EQ(build(state.session, fig).size(), 2u);
    EXPECT_EQ(fig.grid_rows(), 2);
    ASSERT_EQ(fig.axes().size(), 4u);
    EXPECT_EQ(fig.axes()[3]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);

    EXPECT_FALSE(from_text("not a session", state, error));
    EXPECT_FALSE(from_text(R"({"version": 99})", state, error));
    EXPECT_NE(error, "");
}
