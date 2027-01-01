// Find Events: conditions over the curves of a figure, crossings, peaks and gaps, on the
// data that logs have: missing samples, dates, offsets, several plots, live signals.

#include <cmath>
#include <format>
#include <gtest/gtest.h>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <thread>
#include <vector>

#include "ui/overlay/event_search.hpp"

using namespace spectra;
using events::find;
using events::Finder;
using events::Found;
using events::Kind;
using events::Query;

namespace
{

constexpr double GAP = std::numeric_limits<double>::quiet_NaN();

std::vector<double> ramp(std::size_t n, double step = 1.0, double from = 0.0)
{
    std::vector<double> v(n);
    for (std::size_t i = 0; i < n; ++i)
        v[i] = from + step * static_cast<double>(i);
    return v;
}

struct Plot
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);

    LineSeries& line(const std::string& name, const std::vector<double>& y)
    {
        return line(name, ramp(y.size()), y);
    }
    LineSeries& line(const std::string&         name,
                     const std::vector<double>& x,
                     const std::vector<double>& y)
    {
        auto& s = axes.line(x, y);
        s.label(name);
        return s;
    }
};

Query condition(std::string text)
{
    Query q;
    q.condition = std::move(text);
    return q;
}

Query of(Kind                  kind,
         std::string           curve,
         std::optional<double> value,
         std::optional<double> ignore = {})
{
    Query q;
    q.kind   = kind;
    q.curve  = std::move(curve);
    q.value  = value;
    q.ignore = ignore;
    return q;
}

// "2-4 (9)": from, to and peak of each hit; "+" when it did not end.
std::string text(const Found& found)
{
    std::string out = found.problem;
    for (const Interval& i : found.hits)
        out += std::format("{}{:g}-{:g}{} ({:g})",
                           out.empty() ? "" : " ",
                           i.start,
                           i.end,
                           i.active ? "+" : "",
                           i.peak);
    return out;
}

}   // namespace

// ─── Conditions ─────────────────────────────────────────────────────────────

TEST(FindEvents, AConditionOverOneCurve)
{
    Plot p;
    p.line("current_a", {1, 9, 12, 3, 1, 10, 1});
    const Found f = find(p.figure, condition("current_a > 8"));
    EXPECT_EQ(text(f), "1-3 (12) 5-6 (10)");
    EXPECT_TRUE(f.asked);
    EXPECT_EQ(f.measured, "current_a");
    EXPECT_EQ(f.x_axes, p.axes.instance_id());
    EXPECT_EQ(f.hits[0].peak_x, 2.0);
    EXPECT_EQ(f.hits[0].samples, 2u);
    EXPECT_FALSE(f.lowest);
}

TEST(FindEvents, AConditionOverTwoCurvesWithTheirOwnTimes)
{
    Plot p;
    p.line("speed", ramp(11), {0, 0, 1500, 1500, 1500, 1500, 1500, 1500, 0, 0, 0});
    // Every 2 s, 0.5 s late.
    p.line("current_a", {0.5, 2.5, 4.5, 6.5, 8.5}, {9, 9, 1, 1, 9});
    const Found f = find(p.figure, condition("speed > 1400 && current_a < 2"));
    // Between its samples current_a is on the line from one to the next.
    EXPECT_EQ(text(f), "4.5-7 (1500)");
}

TEST(FindEvents, TheLowestValueIsThePeakOfALowCondition)
{
    Plot p;
    p.line("volt", {14, 14, 10, 9, 14, 8, 14});
    const Found f = find(p.figure, condition("volt < 11"));
    EXPECT_TRUE(f.lowest);
    EXPECT_EQ(text(f), "2-4 (9) 5-6 (8)");
}

// What an expression is compared with a number is the size of the hit, not its first curve.
TEST(FindEvents, AComparedExpressionIsWhatIsMeasured)
{
    Plot p;
    p.line("setpoint", {60, 60, 60, 60, 60, 60, 60});
    p.line("temp", {60, 58, 55, 60, 60, 63, 60});
    Found f = find(p.figure, condition("abs(setpoint - temp) > 1"));
    EXPECT_EQ(text(f), "1-3 (5) 5-6 (3)");
    EXPECT_EQ(f.measured, "abs(setpoint - temp)");
    EXPECT_FALSE(f.lowest);
    EXPECT_EQ(f.hits[0].peak_x, 2.0);
    EXPECT_EQ(f.y_axes, 0u) << "the difference is not on the axis of the curves";

    // The other way round, and the lowest.
    f = find(p.figure, condition("1 < abs(setpoint - temp)"));
    EXPECT_EQ(text(f), "1-3 (5) 5-6 (3)");
    EXPECT_EQ(f.measured, "abs(setpoint - temp)");
    f = find(p.figure, condition("temp - setpoint < -1"));
    EXPECT_EQ(text(f), "1-3 (-5)");
    EXPECT_EQ(f.measured, "temp - setpoint");
    EXPECT_TRUE(f.lowest);
    // Also when the samples begin in a hit, or another comparison begins it.
    EXPECT_TRUE(find(p.figure, condition("temp - setpoint < 1")).lowest);
    f = find(p.figure, condition("abs(setpoint - temp) > 1 && x > 1"));
    EXPECT_EQ(text(f), "2-3 (5) 5-6 (3)");
    EXPECT_FALSE(f.lowest);
}

TEST(FindEvents, TheFirstComparisonOfACurveIsMeasured)
{
    Plot p;
    p.line("Temp [degC]", {1, 9, 7, 1});
    p.line("limit", {5, 5, 5, 5});
    const auto measured = [&](const char* text)
    { return find(p.figure, condition(text)).measured; };
    // A curve alone keeps its label, also next to an expression of another curve.
    EXPECT_EQ(measured("Temp_degC > 5"), "Temp [degC]");
    EXPECT_EQ(measured("(Temp_degC) > 5"), "Temp [degC]");
    EXPECT_EQ(measured("Temp_degC > limit + 1"), "Temp [degC]");
    EXPECT_EQ(measured("Temp_degC > 5 && limit - Temp_degC < 0"), "Temp [degC]");
    EXPECT_EQ(measured("Temp_degC - limit > 1 && Temp_degC > 5"), "Temp_degC - limit");
    // With curves on both sides the left one counts.
    EXPECT_EQ(measured("Temp_degC * 2 > limit + 1"), "Temp_degC * 2");
    // The x values are no curve.
    EXPECT_EQ(measured("x * 2 > 1 && Temp_degC - limit > 1"), "Temp_degC - limit");
    // No comparison to take a side of.
    EXPECT_EQ(measured("Temp_degC - limit"), "Temp [degC]");
    EXPECT_EQ(measured("(Temp_degC - limit > 1) == 1"), "Temp [degC]");
    EXPECT_EQ(text(find(p.figure, condition("Temp_degC > limit + 1"))), "1-3 (9)");
}

TEST(FindEvents, AnExpressionWithMemorySeesEverySample)
{
    Plot p;
    p.line("a", ramp(7, 0.5), {0, 1, 1, 1, 5, 5, 5});
    const Found f = find(p.figure, condition("deriv(a) * 2 > 3"));
    EXPECT_EQ(text(f), "0.5-1 (4) 2-2.5 (16)");
    EXPECT_EQ(f.measured, "deriv(a) * 2");
}

TEST(FindEvents, AMissingSampleNeitherEndsNorStartsAHit)
{
    Plot p;
    p.line("a", {1, 9, GAP, 9, 1, GAP, 1});
    EXPECT_EQ(text(find(p.figure, condition("a > 8"))), "1-4 (9)");
    // Also when the condition is true for the other values.
    EXPECT_EQ(text(find(p.figure, condition("a < 8"))), "0-1 (1) 4-6+ (1)");
}

TEST(FindEvents, MissingSamplesCanBeLookedFor)
{
    Plot p;
    p.line("a", {1, 9, GAP, GAP, 1});
    const Found f = find(p.figure, condition("a != a"));
    ASSERT_EQ(f.hits.size(), 1u);
    EXPECT_EQ(f.hits[0].start, 2.0);
    EXPECT_EQ(f.hits[0].end, 4.0);
}

TEST(FindEvents, WhereOneCurveHasNoDataTheConditionIsUnknown)
{
    Plot p;
    p.line("a", ramp(10), std::vector<double>(10, 9.0));
    p.line("b", ramp(4), std::vector<double>(4, 1.0));
    // b ends at 3.
    const Found f = find(p.figure, condition("a > 8 && b < 2"));
    ASSERT_EQ(f.hits.size(), 1u);
    EXPECT_EQ(f.hits[0].start, 0.0);
    EXPECT_EQ(f.hits[0].end, 3.0);
    EXPECT_TRUE(f.hits[0].active);
}

TEST(FindEvents, ShortHitsGoAndCloseOnesAreJoined)
{
    Plot p;
    p.line("a", {0, 9, 0, 9, 9, 9, 0, 0, 0, 0, 9, 0});
    Query q    = condition("a > 8");
    q.shortest = 2.0;
    EXPECT_EQ(text(find(p.figure, q)), "3-6 (9)");
    q.join = 2.0;
    // 1-2 and 3-6 are 1 apart, 10 is 4 away: joined first, then the short ones go.
    EXPECT_EQ(text(find(p.figure, q)), "1-6 (9)");
}

TEST(FindEvents, HitsThatNoiseCutUpCanBeJoinedInOneGo)
{
    // From 1 on it goes back and forth over 0.5, and once more at the end.
    std::vector<float> x, y;
    for (int i = 0; i < 100; ++i)
    {
        x.push_back(static_cast<float>(i) * 0.25f);
        y.push_back((i > 10 && i < 30 && i % 2 == 0) || i == 80 ? 1.0f : 0.0f);
    }
    Figure figure;
    figure.subplot(1, 1, 1).line(x, y).label("v");
    Query query = condition("v > 0.5");
    Found found = find(figure, query, nullptr);
    EXPECT_EQ(found.hits.size(), 10u);
    ASSERT_TRUE(found.join_at.has_value());
    EXPECT_DOUBLE_EQ(*found.join_at, 2.5);
    query.join = *found.join_at;
    found      = find(figure, query, nullptr);
    ASSERT_EQ(found.hits.size(), 2u);
    EXPECT_EQ(found.hits[0].start, 3.0);
    EXPECT_EQ(found.hits[0].end, 7.25);
    EXPECT_FALSE(found.join_at.has_value());

    // Nothing to join: far from each other.
    y.assign(y.size(), 0.0f);
    y[10] = y[30] = y[50] = y[70] = 1.0f;
    Figure apart;
    apart.subplot(1, 1, 1).line(x, y).label("v");
    found = find(apart, condition("v > 0.5"), nullptr);
    EXPECT_EQ(found.hits.size(), 4u);
    EXPECT_FALSE(found.join_at.has_value());
}

TEST(FindEvents, TheEndOfTheDataIsNotTheEndOfAHit)
{
    Plot p;
    p.line("a", {0, 9, 10});
    EXPECT_EQ(text(find(p.figure, condition("a > 8"))), "1-2+ (10)");
}

TEST(FindEvents, DatesAndOffsetsKeepTheirPlaces)
{
    Plot                p;
    std::vector<double> x = ramp(6, 0.25, 1'800'000'000.0);
    auto&               s = p.line("a", x, {100, 100, 109, 109, 100, 100});
    p.axes.xaxis_datetime(true);
    ASSERT_NE(s.x_offset(), 0.0) << "the test needs a stored origin";
    const Found f = find(p.figure, condition("a > 108"));
    ASSERT_EQ(f.hits.size(), 1u);
    EXPECT_EQ(f.hits[0].start, 1'800'000'000.5);
    EXPECT_EQ(f.hits[0].end, 1'800'000'001.0);
    EXPECT_EQ(f.hits[0].peak, 109.0);
}

TEST(FindEvents, AShiftedCurveIsReadWithItsShift)
{
    Plot  p;
    auto& s = p.line("a", {1, 9, 1, 1});
    s.y_offset(100.0);
    EXPECT_EQ(text(find(p.figure, condition("a > 108"))), "1-2 (109)");
    EXPECT_EQ(text(find(p.figure, of(Kind::Rises, "a", 105.0))), "1-2 (109)");
    EXPECT_EQ(text(find(p.figure, of(Kind::Peaks, "a", 105.0))), "1-2 (109)");
}

TEST(FindEvents, TheRightYAxisAndHiddenCurvesCanBeRead)
{
    Plot p;
    p.line("a", {1, 1, 1, 1});
    auto& twin = p.axes.twinx();
    auto& b    = twin.line(ramp(4), std::vector<double>{0, 5, 0, 0});
    b.label("b").visible(false);
    const Found f = find(p.figure, condition("b > 3"));
    EXPECT_EQ(text(f), "1-2 (5)");
    EXPECT_EQ(f.x_axes, p.axes.instance_id()) << "the plot, whose x axis it has";
    EXPECT_EQ(f.y_axes, twin.instance_id());
}

TEST(FindEvents, AChunkedSeriesCanBeSearched)
{
    Plot  p;
    auto& s = p.axes.chunked_line();
    s.label("a");
    const std::vector<float> x = {0, 1, 2, 3}, y = {0, 9, 0, 0};
    s.append_batch(x, y);
    EXPECT_EQ(text(find(p.figure, condition("a > 3"))), "1-2 (9)");
    EXPECT_EQ(text(find(p.figure, of(Kind::Rises, "a", 3.0))), "1-2 (9)");
}

TEST(FindEvents, AStateIsFoundByItsName)
{
    Plot p;
    // OK, FAULT from 2 to 4, a gap at 5, OK, FAULT at the end.
    p.axes.states()
        .set_data(ramp(8),
                  std::vector<double>{0, 0, 1, 1, 0, GAP, 0, 1},
                  std::vector<std::string>{"OK", "FAULT"})
        .label("state");
    p.line("speed", {1, 2, 3, 9, 5, 6, 7, 8});

    Found f = find(p.figure, condition("state == \"FAULT\""));
    EXPECT_EQ(f.problem, "");
    EXPECT_EQ(f.measured, "");   // a name has no highest value
    ASSERT_EQ(f.hits.size(), 2u);
    EXPECT_EQ(f.hits[0].start, 2.0);
    EXPECT_EQ(f.hits[0].end, 4.0);
    EXPECT_EQ(f.hits[1].start, 7.0);
    EXPECT_TRUE(f.hits[1].active);

    // With a curve: the peak is that of the curve.
    f = find(p.figure, condition("state == \"FAULT\" && speed > 2"));
    EXPECT_EQ(f.measured, "speed");
    EXPECT_EQ(text(f), "2-4 (9) 7-7+ (8)");

    EXPECT_EQ(find(p.figure, condition("state == \"BROKEN\"")).problem,
              "state is never \"BROKEN\". It has OK, FAULT.");
    EXPECT_NE(find(p.figure, condition("state > 1")).problem, "");
    EXPECT_NE(find(p.figure, of(Kind::Rises, "state", 0.5)).problem, "");
    // "y" is the only curve with values.
    EXPECT_EQ(text(find(p.figure, condition("y > 8"))), "3-4 (9)");
}

TEST(FindEvents, NothingToSearchIsSaidInPlainWords)
{
    Plot p;
    p.line("a", {1, 2, 3});
    p.line("b", {1, 2, 3});
    EXPECT_FALSE(find(p.figure, condition("  ")).asked);
    EXPECT_FALSE(find(p.figure, of(Kind::Rises, "a", {})).asked);
    EXPECT_EQ(find(p.figure, condition("c > 1")).problem, "No curve of this figure is called c.");
    EXPECT_EQ(find(p.figure, condition("a = 1")).problem, "Write == to compare two values.");
    EXPECT_EQ(find(p.figure, condition("1 > 0")).problem,
              "Name a curve of the figure in the condition.");
    EXPECT_NE(find(p.figure, condition("y > 0")).problem, "");
    EXPECT_NE(find(p.figure, condition("a >")).problem, "");
    EXPECT_TRUE(find(p.figure, condition("a >")).hits.empty());
}

TEST(FindEvents, YIsTheCurveOfAFigureThatHasOne)
{
    Plot p;
    p.line("Temp [degC]", {1, 9, 1});
    EXPECT_EQ(text(find(p.figure, condition("y > 8"))), "1-2 (9)");
    EXPECT_EQ(text(find(p.figure, condition("Temp_degC > 8"))), "1-2 (9)");
}

TEST(FindEvents, CurvesOverDifferentAxesAreNotCompared)
{
    Figure figure;
    Axes&  time     = figure.subplot(2, 1, 1);
    Axes&  distance = figure.subplot(2, 1, 2);
    time.xlabel("time (s)");
    distance.xlabel("distance (m)");
    time.line(ramp(3), ramp(3)).label("a");
    distance.line(ramp(3), ramp(3)).label("b");
    EXPECT_EQ(find(figure, condition("a > 1 && b > 1")).problem,
              "a and b are not over the same x axis.");
    distance.xlabel("time (s)");
    EXPECT_EQ(text(find(figure, condition("a > 1 && b > 1"))), "2-2+ (2)");
}

TEST(FindEvents, NoDataOneSampleAndAnEmptyFigure)
{
    Plot p;
    EXPECT_NE(find(p.figure, condition("a > 1")).problem, "");
    p.line("a", {});
    EXPECT_EQ(text(find(p.figure, condition("a > 1"))), "");
    for (const Kind kind : {Kind::Rises, Kind::Falls, Kind::Peaks, Kind::Gaps})
        EXPECT_EQ(text(find(p.figure, of(kind, "a", 1.0))), "");
    p.line("b", {5});
    EXPECT_EQ(text(find(p.figure, condition("b > 1"))), "0-0+ (5)");
    for (const Kind kind : {Kind::Rises, Kind::Falls, Kind::Peaks, Kind::Gaps})
        EXPECT_EQ(text(find(p.figure, of(kind, "b", 1.0))), "");
}

// ─── Through a value ────────────────────────────────────────────────────────

TEST(FindEvents, RisingThroughAValueNeedsToHaveBeenBelow)
{
    Plot p;
    p.line("a", {9, 9, 1, 5, 7, 1, 1, 6});
    // It starts above 5: it did not go through it there.
    EXPECT_EQ(text(find(p.figure, of(Kind::Rises, "a", 5.0, 0.0))), "3-5 (7) 7-7+ (6)");
}

TEST(FindEvents, FallingThroughAValueIsTheMirror)
{
    Plot p;
    p.line("a", {1, 9, 9, 4, 3, 9, 5});
    EXPECT_EQ(text(find(p.figure, of(Kind::Falls, "a", 5.0, 0.0))), "3-5 (3) 6-6+ (5)");
}

TEST(FindEvents, NoiseAtTheValueIsOneCrossing)
{
    Plot p;
    // Up through 10, with +-0.4 of noise around it.
    std::vector<double> y;
    for (int i = 0; i < 400; ++i)
        y.push_back(0.05 * i + (i % 2 == 0 ? 0.4 : -0.4) * (i % 3 == 0 ? 1.0 : 0.6));
    p.line("a", y);
    EXPECT_GT(find(p.figure, of(Kind::Rises, "a", 10.0, 0.0)).hits.size(), 3u);
    const Found f = find(p.figure, of(Kind::Rises, "a", 10.0));
    EXPECT_EQ(f.hits.size(), 1u);
    ASSERT_TRUE(f.chosen);
    EXPECT_GT(*f.chosen, 0.8);
    EXPECT_LE(*f.chosen, 0.1 * 21.0);
}

TEST(FindEvents, AValueThatIsAFloatIsReached)
{
    Plot                     p;
    const std::vector<float> x = {0, 1, 2}, y = {0.0f, 0.7f, 0.0f};
    p.axes.line(x, y).label("a");
    // 0.7f is a little less than 0.7.
    EXPECT_EQ(find(p.figure, of(Kind::Rises, "a", 0.7, 0.0)).hits.size(), 1u);
}

TEST(FindEvents, SmoothAndSquareCurvesHaveNoNoise)
{
    std::vector<double> sine, square;
    for (int i = 0; i < 1000; ++i)
    {
        sine.push_back(std::sin(0.01 * i));
        square.push_back(i / 100 % 2);
    }
    data::Column a, b;
    a.append(std::span<const double>(sine));
    b.append(std::span<const double>(square));
    EXPECT_LT(events::noise_level(a), 0.001);
    EXPECT_EQ(events::noise_level(b), 0.0);
    EXPECT_EQ(events::noise_level({}), 0.0);
}

// ─── Peaks ──────────────────────────────────────────────────────────────────

TEST(FindEvents, PeaksAboveAValue)
{
    Plot p;
    p.line("a", {0, 3, 0, 8, 12, 7, 0, 9, 0});
    const Found f = find(p.figure, of(Kind::Peaks, "a", 5.0, 1.0));
    EXPECT_EQ(text(f), "3-6 (12) 7-8 (9)");
    EXPECT_EQ(f.hits[0].peak_x, 4.0);
    EXPECT_EQ(f.hits[0].samples, 3u);
}

TEST(FindEvents, TwoPeaksWithoutGoingBelowTheValueMeetInTheValley)
{
    Plot p;
    p.line("a", {0, 10, 6, 11, 0});
    EXPECT_EQ(text(find(p.figure, of(Kind::Peaks, "a", 5.0, 2.0))), "1-2 (10) 2-4 (11)");
    // The dip is less than what is ignored: one peak.
    EXPECT_EQ(text(find(p.figure, of(Kind::Peaks, "a", 5.0, 5.0))), "1-4 (11)");
}

TEST(FindEvents, TheEndsOfTheDataAreNoPeaks)
{
    Plot p;
    p.line("a", {10, 8, 0, 8, 10});
    EXPECT_EQ(text(find(p.figure, of(Kind::Peaks, "a", 5.0, 1.0))), "");
    p.line("b", {0, 10, 8});
    EXPECT_EQ(text(find(p.figure, of(Kind::Peaks, "b", 5.0, 1.0))), "1-2+ (10)");
}

// ─── Gaps ───────────────────────────────────────────────────────────────────

TEST(FindEvents, GapsInTimeAndMissingValues)
{
    Plot p;
    p.line("a", {0, 1, 2, 7, 8, 9, 10, 11}, {1, 1, 1, 1, GAP, GAP, 1, 1});
    const Found f = find(p.figure, of(Kind::Gaps, "a", 2.0));
    EXPECT_EQ(f.measured, "");
    ASSERT_EQ(f.hits.size(), 2u);
    EXPECT_EQ(f.hits[0].start, 2.0);
    EXPECT_EQ(f.hits[0].end, 7.0);
    EXPECT_EQ(f.hits[1].start, 7.0);
    EXPECT_EQ(f.hits[1].end, 10.0);
    EXPECT_EQ(find(p.figure, of(Kind::Gaps, "a", 5.0)).hits.size(), 0u)
        << "longer than, not as long";
}

TEST(FindEvents, AGapOfTenSamplesWithoutALengthGiven)
{
    Plot                p;
    std::vector<double> x = ramp(50, 0.1);
    for (double t : {8.0, 8.1, 8.2, 8.5, 8.6})
        x.push_back(t);
    p.line("a", x, std::vector<double>(x.size(), 1.0));
    const Found f = find(p.figure, of(Kind::Gaps, "a", {}));
    ASSERT_TRUE(f.chosen);
    EXPECT_NEAR(*f.chosen, 1.0, 1e-9);
    ASSERT_EQ(f.hits.size(), 1u);
    EXPECT_NEAR(f.hits[0].start, 4.9, 1e-9);
    EXPECT_NEAR(f.hits[0].end, 8.0, 1e-9);
}

TEST(FindEvents, MissingValuesAtTheEndsAreAGap)
{
    Plot p;
    p.line("a", {GAP, GAP, GAP, 1, 1, GAP, GAP, GAP});
    const Found f = find(p.figure, of(Kind::Gaps, "a", 2.0));
    ASSERT_EQ(f.hits.size(), 2u);
    EXPECT_EQ(f.hits[0].start, 0.0);
    EXPECT_EQ(f.hits[0].end, 3.0);
    EXPECT_EQ(f.hits[1].start, 4.0);
    EXPECT_TRUE(f.hits[1].active);
}

TEST(FindEvents, ACurveThatIsNotOverTimeHasNoGaps)
{
    Plot                p;
    std::vector<double> x, y;
    for (int i = 0; i < 100; ++i)
    {
        x.push_back(std::cos(0.1 * i));
        y.push_back(std::sin(0.1 * i));
    }
    p.line("a", x, y);
    EXPECT_NE(find(p.figure, of(Kind::Gaps, "a", 0.01)).problem, "");
    // A condition holds along the curve all the same.
    EXPECT_EQ(find(p.figure, condition("a > 0.5")).hits.size(), 2u);
}

// ─── Many, live and gone ────────────────────────────────────────────────────

TEST(FindEvents, StopsAtTheMostHits)
{
    Plot                p;
    std::vector<double> y(2 * Found::MOST + 100);
    for (std::size_t i = 0; i < y.size(); ++i)
        y[i] = static_cast<double>(i % 2);
    p.line("a", y);
    const Found f = find(p.figure, condition("a > 0.5"));
    EXPECT_TRUE(f.more);
    EXPECT_EQ(f.hits.size(), Found::MOST);
}

TEST(FindEventsFinder, SearchesAgainWhenTheDataOrTheQueryChanges)
{
    Plot   p;
    auto&  s = p.line("a", {0, 9, 0});
    Finder finder;
    auto   now = Finder::Clock::now();
    finder.update(p.figure, condition("a > 5"), nullptr, now);
    EXPECT_EQ(text(finder.found()), "1-2 (9)");

    // New samples wait a little, a new query does not.
    s.append(3.0f, 8.0f);
    finder.update(p.figure, condition("a > 5"), nullptr, now);
    EXPECT_EQ(finder.found().hits.size(), 1u);
    EXPECT_TRUE(finder.wants_frame());
    finder.update(p.figure, condition("a > 8.5"), nullptr, now);
    EXPECT_EQ(finder.found().hits.size(), 1u);
    finder.update(p.figure, condition("a > 5"), nullptr, now);
    EXPECT_EQ(text(finder.found()), "1-2 (9) 3-3+ (8)");
    s.append(4.0f, 0.0f);
    finder.update(p.figure, condition("a > 5"), nullptr, now + std::chrono::hours(1));
    EXPECT_EQ(text(finder.found()), "1-2 (9) 3-4 (8)");
    EXPECT_FALSE(finder.wants_frame());
}

TEST(FindEventsFinder, AnotherFigureHasItsOwnHits)
{
    Plot p, other;
    p.line("a", {0, 9, 0});
    other.line("b", {0, 9, 0});
    Finder finder;
    finder.update(p.figure, condition("a > 5"), nullptr);
    finder.update(other.figure, condition("a > 5"), nullptr);
    EXPECT_TRUE(finder.found().hits.empty());
    EXPECT_NE(finder.found().problem, "");
}

TEST(FindEventsFinder, OnAWorkerTheFigureCanChangeAndGo)
{
    std::atomic<int> woken{0};
    Finder           finder;
    finder.set_background([&woken]() { ++woken; });
    const auto wait = [&](const Figure& figure, const Query& q)
    {
        for (int i = 0; i < 2000 && (i == 0 || finder.searching()); ++i)
        {
            finder.update(figure, q, nullptr, Finder::Clock::now() + std::chrono::hours(i));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    {
        auto                p = std::make_unique<Plot>();
        std::vector<double> y(300'000, 0.0);
        y[200'000] = 9.0;
        auto& s    = p->line("a", y);
        finder.update(p->figure, condition("a > 5"), nullptr);
        s.append(300'000.0f, 0.0f);   // while it reads
        wait(p->figure, condition("a > 5"));
        EXPECT_EQ(text(finder.found()), "200000-200001 (9)");
        EXPECT_GT(woken.load(), 0);
        finder.update(p->figure, condition("a > 6"), nullptr);
        // The figure goes while it reads.
    }
    Plot other;
    other.line("a", {0, 9, 0});
    wait(other.figure, condition("a > 5"));
    EXPECT_EQ(text(finder.found()), "1-2 (9)");
}
