// Unit tests for ExpressionSeries (a computed series evaluated once per message)
// and for the variable name resolver.
//
// No ROS2 runtime required.  Registered in tests/CMakeLists.txt with gtest_main.

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "expression_series.hpp"
#include "math/expression_points.hpp"

using namespace spectra::adapters::ros2;

namespace
{

std::vector<ExpressionPoint> run(ExpressionSeries& series)
{
    std::vector<ExpressionPoint> out;
    series.evaluate_pending(out);
    return out;
}

}   // namespace

// ---------------------------------------------------------------------------
// resolve_expression_variable
// ---------------------------------------------------------------------------

TEST(ExpressionResolve, TopicWithDotAndWithSlash)
{
    const std::vector<std::string> topics = {"/imu", "/odom"};

    auto a = resolve_expression_variable("$/imu.linear_acceleration.x", topics);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->topic, "/imu");
    EXPECT_EQ(a->field_path, "linear_acceleration.x");

    auto b = resolve_expression_variable("$/imu/linear_acceleration.x", topics);
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->topic, "/imu");
    EXPECT_EQ(b->field_path, "linear_acceleration.x");
}

TEST(ExpressionResolve, LeadingSlashMayBeLeftOut)
{
    const auto r = resolve_expression_variable("$odom.pose.pose.position.x", {"/odom"});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->topic, "/odom");
    EXPECT_EQ(r->field_path, "pose.pose.position.x");
}

TEST(ExpressionResolve, SlashBetweenFieldSegmentsReadsAsDot)
{
    const auto r = resolve_expression_variable("$/odom/twist/twist/linear/x", {"/odom"});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->field_path, "twist.twist.linear.x");
}

TEST(ExpressionResolve, LongestTopicWins)
{
    const std::vector<std::string> topics = {"/a", "/a/b"};
    const auto                     r      = resolve_expression_variable("$/a/b.x", topics);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->topic, "/a/b");
    EXPECT_EQ(r->field_path, "x");
}

TEST(ExpressionResolve, FieldCheckPicksAnotherTopicWhenTheLongestHasNoSuchField)
{
    const std::vector<std::string> topics = {"/a", "/a/b"};
    const auto ok = [](const std::string& topic, const std::string&) { return topic == "/a"; };
    const auto r  = resolve_expression_variable("$/a/b.x", topics, ok);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->topic, "/a");
    EXPECT_EQ(r->field_path, "b.x");
}

TEST(ExpressionResolve, IndexedFieldIsKept)
{
    const auto r = resolve_expression_variable("$/joint_states.position[3]", {"/joint_states"});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->field_path, "position[3]");
}

TEST(ExpressionResolve, UnknownTopicOrBadNameGivesNothing)
{
    EXPECT_FALSE(resolve_expression_variable("$/nope.x", {"/imu"}).has_value());
    EXPECT_FALSE(resolve_expression_variable("$/imu", {"/imu"}).has_value());      // no field
    EXPECT_FALSE(resolve_expression_variable("$/imu.", {"/imu"}).has_value());     // empty field
    EXPECT_FALSE(resolve_expression_variable("/imu.x", {"/imu"}).has_value());     // no '$'
    EXPECT_FALSE(resolve_expression_variable("$/imux.y", {"/imu"}).has_value());   // not a prefix
}

// ---------------------------------------------------------------------------
// ExpressionSeries: the driving rule
// ---------------------------------------------------------------------------

TEST(ExpressionSeries, OnePointPerSampleOfTheFirstVariable)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a * 2").ok);
    ASSERT_EQ(s.variables().size(), 1u);
    s.push(0, 1.0, 1.0);
    s.push(0, 2.0, 2.0);
    s.push(0, 3.0, 3.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_DOUBLE_EQ(out[0].t, 1.0);
    EXPECT_DOUBLE_EQ(out[0].value, 2.0);
    EXPECT_DOUBLE_EQ(out[2].t, 3.0);
    EXPECT_DOUBLE_EQ(out[2].value, 6.0);
    EXPECT_EQ(s.pending_count(), 0u);
}

TEST(ExpressionSeries, OtherVariablesAreHeld)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);   // $a drives
    s.push(1, 0.5, 100.0);                  // $b first
    s.push(0, 1.0, 1.0);
    s.push(0, 2.0, 2.0);
    s.push(1, 2.5, 200.0);   // does not make a point: $b is not driving
    s.push(0, 3.0, 3.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_DOUBLE_EQ(out[0].value, 101.0);
    EXPECT_DOUBLE_EQ(out[1].value, 102.0);
    EXPECT_DOUBLE_EQ(out[2].value, 203.0);   // the held $b is the one from 2.5
    EXPECT_DOUBLE_EQ(out[2].t, 3.0);
}

TEST(ExpressionSeries, NoPointUntilEveryVariableHasASample)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a - $b").ok);
    s.push(0, 1.0, 5.0);
    s.push(0, 2.0, 6.0);
    EXPECT_TRUE(run(s).empty());
    s.push(1, 2.5, 1.0);
    s.push(0, 3.0, 7.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].t, 3.0);
    EXPECT_DOUBLE_EQ(out[0].value, 6.0);
}

TEST(ExpressionSeries, SamplesOfOneTimeAreAppliedTogether)
{
    // Two fields of the same message carry the same time: the point mixes no
    // two messages, whatever order the samples were queued in.
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a - $b").ok);
    s.push(0, 1.0, 10.0);
    s.push(1, 1.0, 4.0);
    s.push(1, 2.0, 5.0);   // queued before $a of t=2
    s.push(0, 2.0, 20.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].value, 6.0);
    EXPECT_DOUBLE_EQ(out[1].value, 15.0);
}

TEST(ExpressionSeries, SamplesAreEvaluatedInTimeOrder)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a").ok);
    s.push(0, 3.0, 30.0);
    s.push(0, 1.0, 10.0);
    s.push(0, 2.0, 20.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_DOUBLE_EQ(out[0].t, 1.0);
    EXPECT_DOUBLE_EQ(out[1].t, 2.0);
    EXPECT_DOUBLE_EQ(out[2].t, 3.0);
}

TEST(ExpressionSeries, NonFiniteResultsBreakTheLineOnce)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("1 / $a").ok);
    s.push(0, 1.0, 0.0);   // division by zero, with no line before it to break
    s.push(0, 2.0, 4.0);
    s.push(0, std::nan(""), 1.0);   // bad time
    s.push(7, 4.0, 1.0);            // no such variable
    s.push(0, 5.0, 0.0);
    s.push(0, 6.0, std::nan(""));
    auto out = run(s);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].t, 2.0);
    EXPECT_DOUBLE_EQ(out[0].value, 0.25);
    EXPECT_DOUBLE_EQ(out[1].t, 5.0);
    EXPECT_TRUE(std::isnan(out[1].value));

    s.push(0, 7.0, 0.0);   // the same break, in the next batch
    s.push(0, 8.0, 2.0);
    out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].t, 8.0);
}

// "cond ? nan : $v" hides samples: the line must not run through them.
TEST(ExpressionSeries, NanHidesSamples)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("($v >= 2) * ($v <= 5) ? nan : $v").ok);
    for (int i = 0; i < 10; ++i)
        s.push(0, i, i);
    std::string shown;
    for (const ExpressionPoint& p : run(s))
        shown += std::isnan(p.value) ? "| " : std::to_string(static_cast<int>(p.value)) + " ";
    EXPECT_EQ(shown, "0 1 | 6 7 8 9 ");
}

// The last good reading of a sensor that turned invalid is no reading.
TEST(ExpressionSeries, ANanInputIsNotReplacedByAnOldValue)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);
    s.push(1, 0.0, 10.0);
    s.push(0, 1.0, 1.0);
    s.push(1, 1.5, std::nan(""));
    s.push(0, 2.0, 2.0);
    s.push(1, 2.5, 20.0);
    s.push(0, 3.0, 3.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_DOUBLE_EQ(out[0].value, 11.0);
    EXPECT_TRUE(std::isnan(out[1].value));
    EXPECT_DOUBLE_EQ(out[2].value, 23.0);
}

TEST(ExpressionSeries, StreamingInPiecesEqualsOneBatch)
{
    ExpressionSeries piecewise;
    ExpressionSeries batch;
    ASSERT_TRUE(piecewise.compile("deriv($a) + $b").ok);
    ASSERT_TRUE(batch.compile("deriv($a) + $b").ok);

    std::vector<ExpressionPoint> streamed;
    for (int i = 0; i < 20; ++i)
    {
        const double t = 0.1 * i;
        piecewise.push(0, t, t * t);
        piecewise.push(1, t, 1.0);
        if (i % 3 == 2)
            piecewise.evaluate_pending(streamed);
    }
    piecewise.evaluate_pending(streamed);

    std::vector<double> ta, va, tb, vb;
    for (int i = 0; i < 20; ++i)
    {
        const double t = 0.1 * i;
        ta.push_back(t);
        va.push_back(t * t);
        tb.push_back(t);
        vb.push_back(1.0);
    }
    const ExpressionSeries::InputSeries inputs[] = {{ta, va}, {tb, vb}};
    std::vector<ExpressionPoint>        whole;
    batch.evaluate_series(inputs, whole);

    ASSERT_EQ(streamed.size(), whole.size());
    ASSERT_FALSE(whole.empty());
    for (size_t i = 0; i < whole.size(); ++i)
    {
        EXPECT_DOUBLE_EQ(streamed[i].t, whole[i].t);
        EXPECT_NEAR(streamed[i].value, whole[i].value, 1e-12);
    }
}

TEST(ExpressionSeries, ALateDrivingSampleMeetsTheValuesOfItsOwnTime)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a - $b").ok);
    s.push(0, 0.0, 0.0);
    s.push(1, 0.0, 0.0);
    s.push(1, 2.0, 20.0);
    ASSERT_EQ(run(s).size(), 1u);

    s.push(0, 1.0, 10.0);   // arrives a poll later than $b of t=2
    s.push(0, 2.0, 30.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].value, 10.0);   // with $b of t=0
    EXPECT_DOUBLE_EQ(out[1].value, 10.0);   // with $b of t=2
}

TEST(ExpressionSeries, NoPointBeforeTheFirstSampleOfAnInputWhateverTheBatches)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);
    s.push(1, 2.0, 5.0);
    EXPECT_TRUE(run(s).empty());
    s.push(0, 1.0, 1.0);
    EXPECT_TRUE(run(s).empty());
    s.push(0, 2.0, 1.0);
    ASSERT_EQ(run(s).size(), 1u);
}

TEST(ExpressionSeries, AnInputOnAnotherClockIsHeldAtItsNewestValue)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);
    s.push(1, 1.0e9, 100.0);   // receive time, while $a carries a header stamp
    run(s);
    s.push(0, 1.0, 1.0);
    auto out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].value, 101.0);

    s.push(1, 1.0e9 + 1.0, 200.0);
    run(s);
    s.push(0, 2.0, 1.0);
    out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].value, 201.0);
}

TEST(ExpressionSeries, AHeldValueSurvivesARestartOfTheDrivingClock)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);
    s.push(1, 99.0, 5.0);   // sent once
    s.push(0, 100.0, 1.0);
    ASSERT_EQ(run(s).size(), 1u);
    for (double t = 0.0; t < 120.0; t += 1.0)
        s.push(0, t, 1.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 120u);
    EXPECT_DOUBLE_EQ(out[95].value, 6.0);
}

TEST(ExpressionSeries, EvaluateSeriesMatchesAHandComputedBag)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("norm($x, $y)").ok);
    const std::vector<double>           tx       = {0.0, 1.0, 2.0};
    const std::vector<double>           vx       = {3.0, 6.0, 0.0};
    const std::vector<double>           ty       = {0.0, 1.0, 2.0};
    const std::vector<double>           vy       = {4.0, 8.0, 5.0};
    const ExpressionSeries::InputSeries inputs[] = {{tx, vx}, {ty, vy}};
    std::vector<ExpressionPoint>        out;
    s.evaluate_series(inputs, out);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_DOUBLE_EQ(out[0].value, 5.0);
    EXPECT_DOUBLE_EQ(out[1].value, 10.0);
    EXPECT_DOUBLE_EQ(out[2].value, 5.0);
}

// ---------------------------------------------------------------------------
// ExpressionSeries: state
// ---------------------------------------------------------------------------

TEST(ExpressionSeries, DerivNeedsTheMessageTime)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("deriv($a)").ok);
    s.push(0, 0.0, 0.0);
    s.push(0, 0.5, 1.0);
    s.push(0, 1.0, 3.0);
    const auto out = run(s);
    // The first sample has no derivative and so no point.
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].t, 0.5);
    EXPECT_DOUBLE_EQ(out[0].value, 2.0);
    EXPECT_DOUBLE_EQ(out[1].value, 4.0);
}

// A live topic, which comes in pieces, gives what the same samples in a plot of a
// file give.
TEST(ExpressionSeries, FunctionsOverTimeGiveTheSameLiveAsForAFile)
{
    std::vector<double> t;
    std::vector<double> y;
    for (int i = 0; i < 600; ++i)
    {
        if (i > 200 && i < 260)
            continue;   // nothing came
        t.push_back(50.0 + i * 0.01 + (i % 3) * 0.002);
        y.push_back(std::sin(0.13 * i) + 0.2 * std::cos(1.7 * i));
    }
    for (const char* function : {"mean(%, 0.25)",
                                 "median(%, 0.25)",
                                 "rmin(%, 0.25)",
                                 "rmax(%, 0.25)",
                                 "rstd(%, 0.25)",
                                 "delay(%, 0.25)",
                                 "cummax(%)",
                                 "cummin(%)",
                                 "hold(% > 0 ? % : nan)",
                                 "since(% > 0.5)",
                                 "highpass(%, 2)",
                                 "bandstop(%, 10, 4)"})
    {
        const auto with = [&](const std::string& name)
        {
            std::string out;
            for (const char* c = function; *c; ++c)
                out += *c == '%' ? name : std::string(1, *c);
            return out;
        };
        ExpressionSeries live;
        ASSERT_TRUE(live.compile(with("$/imu.a")).ok) << function;
        std::vector<ExpressionPoint> points;
        for (size_t i = 0; i < t.size(); ++i)
        {
            live.push(0, t[i], y[i]);
            if (i % 7 == 0)
                live.evaluate_pending(points);
        }
        live.evaluate_pending(points);

        // The file: x from its first sample, in milliseconds.
        std::vector<double> ms;
        for (double v : t)
            ms.push_back((v - t[0]) * 1000.0);
        spectra::ExpressionEngine engine;
        ASSERT_TRUE(engine.compile(with("y"), {.plain_names = true}).ok) << function;
        spectra::ExpressionPoints file(engine);
        file.set_seconds_per_x(1e-3);
        size_t p = 0;
        for (size_t i = 0; i < t.size(); ++i)
        {
            const double want = file.evaluate(ms[i], y[i], i, t.size());
            if (!std::isfinite(want))
                continue;
            while (p < points.size() && points[p].t < t[i])
                ++p;
            ASSERT_LT(p, points.size()) << function;
            ASSERT_EQ(points[p].t, t[i]) << function;
            ASSERT_NEAR(points[p].value, want, 1e-7) << function << " at " << t[i];
        }
    }
}

TEST(ExpressionSeries, ResetForgetsHistoryAndHeldValues)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a + $b").ok);
    s.push(1, 0.0, 1.0);
    s.push(0, 1.0, 1.0);
    ASSERT_EQ(run(s).size(), 1u);

    s.reset();
    s.push(0, 2.0, 1.0);   // $b has not been seen since the reset
    EXPECT_TRUE(run(s).empty());
    s.push(1, 2.5, 5.0);
    s.push(0, 3.0, 1.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].value, 6.0);
}

TEST(ExpressionSeries, ClockGoingBackwardsRestartsTheHistory)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("integ($a)").ok);
    s.push(0, 10.0, 1.0);
    s.push(0, 11.0, 1.0);
    auto out = run(s);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[1].value, 1.0);

    // The driving clock restarts (a bag seek back): the integral starts over.
    s.push(0, 1.0, 1.0);
    s.push(0, 2.0, 1.0);
    out = run(s);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].value, 0.0);
    EXPECT_DOUBLE_EQ(out[1].value, 1.0);
}

TEST(ExpressionSeries, CompileFailureLeavesNothingToEvaluate)
{
    ExpressionSeries s;
    EXPECT_FALSE(s.compile("$a +").ok);
    EXPECT_FALSE(s.compiled());
    s.push(0, 1.0, 1.0);
    EXPECT_TRUE(run(s).empty());
}

TEST(ExpressionSeries, RecompileStartsFromScratch)
{
    ExpressionSeries s;
    ASSERT_TRUE(s.compile("$a").ok);
    s.push(0, 1.0, 1.0);
    ASSERT_TRUE(s.compile("$a * 10").ok);
    EXPECT_EQ(s.pending_count(), 0u);
    s.push(0, 2.0, 2.0);
    const auto out = run(s);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_DOUBLE_EQ(out[0].value, 20.0);
}
