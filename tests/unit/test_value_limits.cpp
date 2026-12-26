// Limits of a series: which samples are beyond them, the list of violations of live and
// long series, and that copies, layouts and the clipboard keep them.

#include <gtest/gtest.h>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "core/data_binding.hpp"
#include "core/value_limits.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/overlay/limit_monitor.hpp"
#include "ui/workspace/document_tracker.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;
using limits::Monitor;
using limits::SeriesLog;

namespace
{

constexpr double INF = std::numeric_limits<double>::infinity();

std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i);
    return v;
}

struct Plot
{
    Figure  figure;
    Axes&   axes = figure.subplot(1, 1, 1);
    Monitor monitor;

    LineSeries& line(const std::vector<float>& y, const ValueLimits& limits)
    {
        auto& s = axes.line(ramp(y.size()), y);
        s.value_limits(limits);
        return s;
    }
    const SeriesLog& read(const Series& s)
    {
        monitor.update({&figure});
        return *monitor.of(s);
    }
};

const ValueLimits HIGH = {.warning_high = 10.0, .alarm_high = 20.0};

}   // namespace

// ─── The rule ───────────────────────────────────────────────────────────────

TEST(ValueLimitsRule, AValueOnALimitIsNotBeyondIt)
{
    const ValueLimits l = {.warning_low  = -10.0,
                           .warning_high = 10.0,
                           .alarm_low    = -20.0,
                           .alarm_high   = 20.0};
    EXPECT_EQ(limit_level(l, 0.0), LimitLevel::Normal);
    EXPECT_EQ(limit_level(l, 10.0), LimitLevel::Normal);
    EXPECT_EQ(limit_level(l, 10.1), LimitLevel::Warning);
    EXPECT_EQ(limit_level(l, 20.0), LimitLevel::Warning);
    EXPECT_EQ(limit_level(l, 20.1), LimitLevel::Alarm);
    EXPECT_EQ(limit_level(l, -10.1), LimitLevel::Warning);
    EXPECT_EQ(limit_level(l, -20.1), LimitLevel::Alarm);
    EXPECT_EQ(limit_level(l, std::numeric_limits<double>::quiet_NaN()), LimitLevel::Normal);
}

TEST(ValueLimitsRule, BandsCoverEveryValueWithTheSameLevels)
{
    const ValueLimits cases[] = {
        {},
        HIGH,
        {.alarm_low = 0.0},
        {.warning_low = -1.0, .warning_high = 1.0, .alarm_low = -2.0, .alarm_high = 2.0},
        {.warning_high = 5.0, .alarm_high = 5.0},     // at one value
        {.warning_high = 20.0, .alarm_high = 10.0},   // the wrong way round
        {.warning_low = 3.0, .warning_high = -3.0},   // nothing is normal
    };
    for (const ValueLimits& l : cases)
    {
        const LimitBands bands = limit_bands(l);
        ASSERT_GE(bands.count, 1u);
        EXPECT_EQ(bands.begin()->lo, -INF);
        EXPECT_EQ((bands.end() - 1)->hi, INF);
        for (const LimitBand* b = bands.begin(); b != bands.end(); ++b)
        {
            if (b != bands.begin())
            {
                EXPECT_EQ(b->lo, (b - 1)->hi);
                EXPECT_NE(b->level, (b - 1)->level);
            }
            const double inside = b->lo == -INF ? (b->hi == INF ? 0.0 : b->hi - 0.1) : b->lo + 0.1;
            EXPECT_EQ(limit_level(l, inside), b->level);
        }
    }
}

// ─── Storage ────────────────────────────────────────────────────────────────

TEST(ValueLimitsStorage, LevelsThatAreNotFiniteAreNone)
{
    LineSeries s;
    s.value_limits({.warning_low = std::numeric_limits<double>::quiet_NaN(), .alarm_high = INF});
    EXPECT_FALSE(s.value_limits().any());
}

TEST(ValueLimitsStorage, CopiesAndPastedSeriesKeepThem)
{
    Plot        p;
    LineSeries& s = p.line({1.0f, 2.0f}, HIGH);
    EXPECT_EQ(LineSeries(s).value_limits(), HIGH);
    LineSeries assigned;
    assigned = s;
    EXPECT_EQ(assigned.value_limits(), HIGH);
    const Series* pasted = SeriesClipboard::paste_to(p.axes, SeriesClipboard::snapshot(s));
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(pasted->value_limits(), HIGH);
}

TEST(ValueLimitsStorage, SettingThemIsAChangeOfTheFigureButNotOfItsData)
{
    Plot        p;
    LineSeries& s      = p.line({1.0f, 2.0f}, {});
    const auto  before = series_properties_fingerprint(s);
    const auto  data   = s.data_revision();
    s.value_limits({.alarm_low = 0.0});
    EXPECT_NE(series_properties_fingerprint(s), before);
    EXPECT_EQ(s.data_revision(), data);
}

TEST(ValueLimitsStorage, ALayoutBringsThemAlong)
{
    Plot        p;
    LineSeries& s = p.line({1.0f, 2.0f}, {.warning_high = 0.1, .alarm_low = -1.25e-7});
    s.set_data_binding(topic_binding_uri("imu/x"));
    p.line({1.0f, 2.0f}, {});
    WorkspaceData data = Workspace::capture({&p.figure}, 0, "dark", false, 0.0f, false);
    Workspace::make_layout(data);
    WorkspaceData back;
    ASSERT_TRUE(Workspace::deserialize_json(Workspace::serialize_json(data), back));
    ASSERT_EQ(back.figures.size(), 1u);
    const auto fig = Workspace::build_layout_figure(back.figures[0]);
    ASSERT_EQ(fig->axes()[0]->series().size(), 2u);
    EXPECT_EQ(fig->axes()[0]->series()[0]->value_limits(), s.value_limits());
    EXPECT_FALSE(fig->axes()[0]->series()[1]->value_limits().any());
}

TEST(ValueLimitsStorage, ASavedFigureBringsThemBack)
{
    Plot p;
    p.line({1.0f, 2.0f}, {.warning_low = 0.1, .alarm_high = 1e300});
    p.line({1.0f, 2.0f}, {});
    std::stringstream file;
    ASSERT_TRUE(FigureSerializer::save(file, p.figure));
    Figure back;
    ASSERT_TRUE(FigureSerializer::load(file, back));
    const auto& series = back.axes()[0]->series();
    ASSERT_EQ(series.size(), 2u);
    EXPECT_EQ(series[0]->value_limits(), p.axes.series()[0]->value_limits());
    EXPECT_FALSE(series[1]->value_limits().any());
}

// ─── The list of violations ─────────────────────────────────────────────────

TEST(LimitMonitor, ListsWhenHowFarAndHowLong)
{
    Plot             p;
    const auto&      s   = p.line({0, 12, 25, 15, 5, 11, 0}, HIGH);
    const SeriesLog& log = p.read(s);
    ASSERT_EQ(log.violations.size(), 2u);
    const auto& first = log.violations[0];
    EXPECT_EQ(first.level, LimitLevel::Alarm);
    EXPECT_TRUE(first.high);
    EXPECT_FALSE(first.active);
    EXPECT_DOUBLE_EQ(first.start, 1.0);
    EXPECT_DOUBLE_EQ(first.end, 4.0);
    EXPECT_DOUBLE_EQ(first.peak, 25.0);
    EXPECT_DOUBLE_EQ(first.peak_x, 2.0);
    EXPECT_EQ(first.samples, 3u);
    EXPECT_EQ(log.violations[1].level, LimitLevel::Warning);
    EXPECT_EQ(log.now, LimitLevel::Normal);
    EXPECT_EQ(log.worst, LimitLevel::Alarm);
    EXPECT_EQ(limits::counts_text(log), "1 alarm, 1 warning");
}

TEST(LimitMonitor, FromAboveToBelowAreTwoViolations)
{
    Plot             p;
    const SeriesLog& log = p.read(p.line({0, 5, -5, 0}, {.alarm_low = -1.0, .alarm_high = 1.0}));
    ASSERT_EQ(log.violations.size(), 2u);
    EXPECT_TRUE(log.violations[0].high);
    EXPECT_FALSE(log.violations[1].high);
    EXPECT_DOUBLE_EQ(log.violations[0].end, 2.0);
    EXPECT_DOUBLE_EQ(log.violations[1].peak, -5.0);
}

TEST(LimitMonitor, ALiveViolationGoesOnFromCallToCall)
{
    Plot        p;
    LineSeries& s = p.line({0, 12}, HIGH);
    EXPECT_TRUE(p.read(s).violations.back().active);
    s.append(2.0f, 13.0f);
    s.append(3.0f, 21.0f);
    const SeriesLog& log = p.read(s);
    ASSERT_EQ(log.violations.size(), 1u);
    EXPECT_TRUE(log.violations[0].active);
    EXPECT_EQ(log.violations[0].samples, 3u);
    EXPECT_EQ(log.now, LimitLevel::Alarm);
    EXPECT_EQ(log.alarms, 1u);
    EXPECT_EQ(log.warnings, 0u);
    s.append(4.0f, 0.0f);
    EXPECT_FALSE(p.read(s).violations[0].active);
    EXPECT_DOUBLE_EQ(p.read(s).violations[0].end, 4.0);
}

// A live plot drops its oldest samples: what they did stays in the list.
TEST(LimitMonitor, ViolationsStayWhenTheirSamplesGo)
{
    Plot        p;
    LineSeries& s = p.line({0, 12, 0, 0, 0}, HIGH);
    ASSERT_EQ(p.read(s).violations.size(), 1u);
    s.erase_before(3.0f);
    ASSERT_LT(s.point_count(), 5u);
    s.append(5.0f, 30.0f);
    const SeriesLog& log = p.read(s);
    ASSERT_EQ(log.violations.size(), 2u);
    EXPECT_DOUBLE_EQ(log.violations[0].start, 1.0);
    EXPECT_DOUBLE_EQ(log.violations[1].start, 5.0);
}

TEST(LimitMonitor, NewDataOrNewLimitsStartTheListAgain)
{
    Plot        p;
    LineSeries& s = p.line({0, 12, 0}, HIGH);
    EXPECT_EQ(p.read(s).violations.size(), 1u);
    s.value_limits({.alarm_high = 11.0});
    EXPECT_EQ(p.read(s).violations[0].level, LimitLevel::Alarm);
    s.set_y(std::vector<float>{0, 0, 0});
    EXPECT_TRUE(p.read(s).violations.empty());
    s.value_limits({});
    p.monitor.update({&p.figure});
    EXPECT_EQ(p.monitor.of(s), nullptr);
}

TEST(LimitMonitor, ChecksTheSeriesOfARightAxis)
{
    Plot  p;
    auto& s = p.axes.twinx().line(ramp(3), std::vector<float>{0, 25, 0});
    s.value_limits(HIGH);
    p.monitor.update({&p.figure});
    ASSERT_NE(p.monitor.of(s), nullptr);
    EXPECT_EQ(p.monitor.of(s)->alarms, 1u);
}

TEST(LimitMonitor, AnOffsetMovesTheViolations)
{
    Plot        p;
    LineSeries& s = p.line({0, 5, 0}, HIGH);
    EXPECT_TRUE(p.read(s).violations.empty());
    s.y_offset(8.0);
    ASSERT_EQ(p.read(s).violations.size(), 1u);
    EXPECT_DOUBLE_EQ(p.read(s).violations[0].peak, 13.0);
    s.x_offset(100.0);
    ASSERT_EQ(p.read(s).violations.size(), 1u);
    EXPECT_DOUBLE_EQ(p.read(s).violations[0].start, 101.0);
}

TEST(LimitMonitor, AFloatOnALimitIsNotBeyondIt)
{
    Plot p;
    // 20.1f is a little more than 20.1.
    EXPECT_TRUE(p.read(p.line({20.1f, 20.1f}, {.alarm_high = 20.1})).violations.empty());
    LineSeries& offset = p.line({0.1f, 0.2f}, {.alarm_high = 1000.1});
    offset.y_offset(1000.0);
    ASSERT_EQ(p.read(offset).violations.size(), 1u);
    EXPECT_NEAR(p.read(offset).violations[0].peak, 1000.2, 1e-6);
}

TEST(LimitMonitor, AGapDoesNotEndAViolation)
{
    const float      nan = std::numeric_limits<float>::quiet_NaN();
    Plot             p;
    const SeriesLog& log = p.read(p.line({0, 12, nan, 13, 0}, HIGH));
    ASSERT_EQ(log.violations.size(), 1u);
    EXPECT_EQ(log.violations[0].samples, 2u);
}

TEST(LimitMonitor, ALongSeriesIsReadInParts)
{
    Plot               p;
    std::vector<float> y(1000, 0.0f);
    y[150] = y[151] = 12.0f;   // over the end of a part
    y[900]          = 25.0f;
    auto& chunked   = p.axes.chunked_line();
    chunked.set_chunk_size(64);
    chunked.set_data(ramp(y.size()), y);
    chunked.value_limits(HIGH);
    int calls = 0;
    do
    {
        p.monitor.update({&p.figure}, 151);
        ++calls;
    } while (p.monitor.behind() && calls < 100);
    EXPECT_EQ(calls, 7);
    const SeriesLog& log = *p.monitor.of(chunked);
    ASSERT_EQ(log.violations.size(), 2u);
    EXPECT_EQ(log.violations[0].samples, 2u);
    EXPECT_DOUBLE_EQ(log.violations[0].start, 150.0);
    EXPECT_DOUBLE_EQ(log.violations[1].start, 900.0);
    EXPECT_DOUBLE_EQ(log.violations[1].peak_x, 900.0);
    EXPECT_DOUBLE_EQ(log.violations[1].end, 901.0);
    EXPECT_TRUE(log.complete);
}

TEST(LimitMonitor, KeepsTheNewestOfVeryMany)
{
    Plot               p;
    std::vector<float> y(3000);
    for (size_t i = 0; i < y.size(); ++i)
        y[i] = i % 2 == 0 ? 0.0f : 12.0f;
    const SeriesLog& log = p.read(p.line(y, HIGH));
    EXPECT_EQ(log.violations.size(), SeriesLog::KEPT);
    EXPECT_EQ(log.warnings, 1500u);
    EXPECT_DOUBLE_EQ(log.violations.back().start, 2999.0);
}

TEST(LimitMonitor, ReferenceLinesAreNotChecked)
{
    Plot  p;
    auto& line = p.axes.hline(100.0);
    line.value_limits(HIGH);
    p.monitor.update({&p.figure});
    EXPECT_EQ(p.monitor.of(line), nullptr);
}

TEST(LimitMonitor, KnowsTheWorstLevelOfATopic)
{
    Plot        p;
    LineSeries& a = p.line({12}, HIGH);
    LineSeries& b = p.line({25}, HIGH);
    a.set_data_binding(topic_binding_uri("motor/temp"));
    b.set_data_binding(topic_binding_uri("motor/temp"));
    p.monitor.update({&p.figure});
    EXPECT_EQ(p.monitor.topic_level("motor/temp"), LimitLevel::Alarm);
    EXPECT_EQ(p.monitor.topic_level("motor"), LimitLevel::Normal);
    p.monitor.update({});
    EXPECT_EQ(p.monitor.topic_level("motor/temp"), LimitLevel::Normal);
}

TEST(LimitMonitor, SaysWhatIsWrongWithLimits)
{
    EXPECT_EQ(limits::problem(HIGH), "");
    EXPECT_NE(limits::problem({.warning_high = 20.0, .alarm_high = 10.0}), "");
    EXPECT_NE(limits::problem({.warning_low = 5.0, .alarm_high = 1.0}), "");
}
