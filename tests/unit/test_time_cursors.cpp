// The cursors A and B of the Cursors tool: which plots they cross, what the
// series read at them and between them, and how the mouse and the keys move them.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "ui/data/axis_link.hpp"
#include "ui/overlay/time_cursors.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/input/input.hpp"
    #include "ui/overlay/axis_mapping.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/statistics_panel.hpp"
#endif

using namespace spectra;

namespace
{
std::vector<float> ramp(int n, float step = 1.0f)
{
    std::vector<float> v;
    for (int i = 0; i < n; ++i)
        v.push_back(static_cast<float>(i) * step);
    return v;
}

CursorPair pair_at(const Axes& home, double a, double b)
{
    CursorPair p;
    p.a    = TimeCursor{a, {}};
    p.b    = TimeCursor{b, {}};
    p.home = &home;
    return p;
}

bool crosses(const Figure&          fig,
             const CursorPair&      pair,
             const Axes&            ax,
             const AxisLinkManager* links = nullptr)
{
    const auto axes = cursors::crossed_axes(fig, pair, links);
    return std::find(axes.begin(), axes.end(), &ax) != axes.end();
}
}   // namespace

// ─── Which plots ────────────────────────────────────────────────────────────

TEST(TimeCursorPlots, CrossEveryPlotOverTheSameX)
{
    Figure     fig;
    auto&      top    = fig.subplot(4, 1, 1);
    auto&      lower  = fig.subplot(4, 1, 2);
    auto&      time_s = fig.subplot(4, 1, 3);
    auto&      freq   = fig.subplot(4, 1, 4);
    const auto x      = ramp(10);
    for (Axes* ax : {&top, &lower, &time_s, &freq})
        ax->line(x, x);
    top.xlabel("Time (s)");
    time_s.xlabel("time_s");
    freq.xlabel("Frequency (Hz)");

    const CursorPair pair = pair_at(top, 2.0, 5.0);
    EXPECT_TRUE(crosses(fig, pair, top));
    EXPECT_TRUE(crosses(fig, pair, lower));    // no label
    EXPECT_TRUE(crosses(fig, pair, time_s));   // the same unit
    EXPECT_FALSE(crosses(fig, pair, freq));

    // One of them zoomed alone keeps its lines.
    lower.xlim(3.0, 4.0);
    EXPECT_TRUE(crosses(fig, pair, lower));

    // A plot added later has them too.
    auto& late = fig.subplot(5, 1, 5);
    late.line(x, x);
    EXPECT_TRUE(crosses(fig, pair, late));
}

TEST(TimeCursorPlots, NotOnBarsOrDatesUnlessLinked)
{
    Figure     fig;
    auto&      top   = fig.subplot(3, 1, 1);
    auto&      hist  = fig.subplot(3, 1, 2);
    auto&      dates = fig.subplot(3, 1, 3);
    const auto x     = ramp(10);
    top.line(x, x);
    hist.histogram(x, 5);
    dates.line(x, x);
    dates.xaxis_datetime(true);

    const CursorPair pair = pair_at(top, 2.0, 5.0);
    EXPECT_FALSE(crosses(fig, pair, hist));
    EXPECT_FALSE(crosses(fig, pair, dates));

    AxisLinkManager links;
    const auto      group = links.create_group("x", LinkAxis::X);
    links.add_to_group(group, &top);
    links.add_to_group(group, &hist);
    EXPECT_TRUE(crosses(fig, pair, hist, &links));
    EXPECT_FALSE(crosses(fig, pair, dates, &links));
}

TEST(TimeCursorPlots, AFigureLinkedToTheirsShowsThem)
{
    Figure     one;
    Figure     two;
    auto&      a = one.subplot(1, 1, 1);
    auto&      b = two.subplot(1, 1, 1);
    const auto x = ramp(10);
    a.line(x, x);
    b.line(x, x);
    const CursorPair pair = pair_at(a, 2.0, 5.0);
    EXPECT_EQ(cursors::reference_axes(two, pair, nullptr), nullptr);
    AxisLinkManager links;
    const auto      group = links.create_group("x", LinkAxis::X);
    links.add_to_group(group, &a);
    links.add_to_group(group, &b);
    EXPECT_EQ(cursors::reference_axes(two, pair, &links), &b);
}

// ─── The difference ─────────────────────────────────────────────────────────

TEST(TimeCursorDifference, TimeWithItsFrequency)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(10), ramp(10));
    ax.xlabel("Time (s)");
    const auto lines = cursors::difference_lines(ax, 1.0, 3.0);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "\xCE\x94t  2 s");
    EXPECT_EQ(lines[1], "1/\xCE\x94t  0.5 Hz");
    // Backwards: the difference has a sign, the frequency none.
    EXPECT_EQ(cursors::difference_lines(ax, 3.0, 1.0)[0], "\xCE\x94t  -2 s");
    EXPECT_EQ(cursors::difference_lines(ax, 3.0, 1.0)[1], "1/\xCE\x94t  0.5 Hz");

    // As the columns of a file say it, and in another unit.
    ax.xlabel("time_ms");
    EXPECT_EQ(cursors::difference_lines(ax, 0.0, 20.0)[0], "\xCE\x94t  20 ms");
    EXPECT_EQ(cursors::difference_lines(ax, 0.0, 20.0)[1], "1/\xCE\x94t  50 Hz");
    ax.xlabel("index_s");
    EXPECT_EQ(cursors::difference_lines(ax, 0.0, 20.0)[0], "\xCE\x94x  20");

    ax.xlabel("Distance (m)");
    const auto metres = cursors::difference_lines(ax, 1.0, 3.0);
    ASSERT_EQ(metres.size(), 1u);
    EXPECT_EQ(metres[0], "\xCE\x94x  2 m");
}

// ─── Steps ──────────────────────────────────────────────────────────────────

TEST(TimeCursorDifference, DatesAreSecondsApart)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    axes.xlabel("t (ms)");
    EXPECT_EQ(cursors::length_unit(axes), "ms");
    axes.xaxis_datetime(true);
    EXPECT_EQ(cursors::x_unit(axes), "");
    EXPECT_EQ(cursors::length_unit(axes), "s");
}

// 5 µs, not 5e-06 s; numbers that read well stay as they are.
TEST(TimeCursorDifference, VeryShortTimesAndHighFrequenciesHaveAPrefix)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    axes.xlabel("Time (s)");
    const auto lines = [&](double to) { return cursors::difference_lines(axes, 0.0, to); };
    const auto time  = [&](double to) { return lines(to).at(0).substr(5); };
    const auto rate  = [&](double to) { return lines(to).at(1).substr(7); };

    EXPECT_EQ(time(5e-6), "5 \xC2\xB5s");
    EXPECT_EQ(rate(5e-6), "200 kHz");
    EXPECT_EQ(time(-5e-6), "-5 \xC2\xB5s");
    EXPECT_EQ(time(0.0125), "12.5 ms");
    EXPECT_EQ(rate(0.0125), "80 Hz");
    EXPECT_EQ(time(1.23456789e-7), "123.457 ns");
    EXPECT_EQ(rate(1e-9), "1 GHz");
    // To the next prefix once the digits shown say so.
    EXPECT_EQ(time(0.999999999e-3), "1 ms");
    EXPECT_EQ(time(0.0999999999), "0.1 s");

    EXPECT_EQ(time(312.709), "312.709 s");
    EXPECT_EQ(rate(312.709), "0.003198 Hz");
    EXPECT_EQ(time(0.25), "0.25 s");
    EXPECT_EQ(time(0.0), "0 s");
    EXPECT_EQ(time(86400.0), "86400 s");
    EXPECT_EQ(rate(2e-4), "5000 Hz");
    EXPECT_EQ(rate(1e-4), "10 kHz");
    EXPECT_EQ(rate(40000.0), "25 \xC2\xB5Hz");

    // Another unit is not taken apart; the frequency is in Hz all the same.
    axes.xlabel("t (ms)");
    EXPECT_EQ(time(0.005), "0.005 ms");
    EXPECT_EQ(rate(0.005), "200 kHz");
    axes.xlabel("Distance (m)");
    EXPECT_EQ(time(5e-6), "5e-06 m");
}

TEST(TimeCursorStep, SampleBySampleAndToThePeaks)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = ax.line(ramp(7), std::vector<float>{0, 1, 5, 1, -3, 1, 2});
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.0, 1, false).value(), 3.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.0, -1, false).value(), 1.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.0, 10, false).value(), 6.0);
    // Between two samples, the next one in that direction.
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.3, 1, false).value(), 3.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.3, -1, false).value(), 2.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.7, 1, false).value(), 3.0);
    EXPECT_FALSE(cursors::step(s, 6.0, 1, false));
    EXPECT_FALSE(cursors::step(s, 0.0, -1, false));
    EXPECT_DOUBLE_EQ(cursors::step(s, 0.0, 1, true).value(), 2.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 2.0, 1, true).value(), 4.0);
    EXPECT_DOUBLE_EQ(cursors::step(s, 4.0, -1, true).value(), 2.0);
}

// ─── The table ──────────────────────────────────────────────────────────────

TEST(TimeCursorTable, ValuesAtAndBetweenTheCursors)
{
    Figure     fig;
    auto&      top = fig.subplot(2, 1, 1);
    auto&      low = fig.subplot(2, 1, 2);
    const auto x   = ramp(11);
    top.line(x, std::vector<float>{0, 1, 2, 3, 9, 5, 6, 7, 8, 9, 10}).label("speed");
    top.twinx().line(x, ramp(11, -1.0f)).label("load");
    low.line(std::vector<float>{0, 1, 2, 3}, std::vector<float>{4, 4, 4, 4}).label("short");
    low.line(x, x).label("hidden").visible(false);

    const CursorPair pair = pair_at(top, 6.0, 2.0);   // B is left of A
    cursors::Table   table;
    EXPECT_TRUE(table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate));
    EXPECT_FALSE(table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate));
    const auto& rows = table.rows();
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0].name, "speed");
    EXPECT_DOUBLE_EQ(rows[0].at_a.value(), 6.0);
    EXPECT_DOUBLE_EQ(rows[0].at_b.value(), 2.0);
    EXPECT_DOUBLE_EQ(rows[0].change().value(), -4.0);
    EXPECT_EQ(rows[0].samples, 5u);
    EXPECT_DOUBLE_EQ(rows[0].min, 2.0);
    EXPECT_DOUBLE_EQ(rows[0].max, 9.0);
    EXPECT_DOUBLE_EQ(rows[0].mean, 5.0);
    EXPECT_EQ(rows[1].name, "load");
    EXPECT_TRUE(rows[1].right_axis);
    EXPECT_DOUBLE_EQ(rows[1].change().value(), 4.0);
    // No value at A: neither there nor a change.
    EXPECT_EQ(rows[2].name, "short");
    EXPECT_FALSE(rows[2].at_a);
    EXPECT_DOUBLE_EQ(rows[2].at_b.value(), 4.0);
    EXPECT_FALSE(rows[2].change());
    EXPECT_EQ(rows[2].samples, 2u);

    const std::string tsv = table.tsv(&top, pair);
    EXPECT_NE(tsv.find("x\t\t6\t2\t-4\t"), std::string::npos) << tsv;
    EXPECT_NE(tsv.find("speed\tleft\t6\t2\t-4\t2\t9\t5\t2.7386"), std::string::npos) << tsv;
    EXPECT_NE(tsv.find("short\tleft\t\t4\t\t4\t4\t4\t0\t4\t2\n"), std::string::npos) << tsv;
    // As many fields in every line.
    const auto tabs = [](const std::string& line) { return std::ranges::count(line, '\t'); };
    EXPECT_TRUE(tsv.starts_with("series\taxis\tat A\tat B\tchange\tmin\tmax\tmean\tstd\trms\tn\n"))
        << tsv;
    std::istringstream text(tsv);
    for (std::string line; std::getline(text, line);)
        EXPECT_EQ(tabs(line), 10) << line;
}

// The same numbers as in the Statistics window, also far from zero.
TEST(TimeCursorTable, DeviationAndRmsAreThoseOfTheStatistics)
{
    Figure              fig;
    Axes&               ax = fig.subplot(1, 1, 1);
    std::vector<double> x;
    std::vector<double> low;
    std::vector<double> high;
    for (int i = 0; i < 2000; ++i)
    {
        x.push_back(i);
        low.push_back(std::sin(i * 0.1) * 3.0 + 1.0);
        high.push_back(1.0e9 + (i % 2 == 0 ? 0.5 : -0.5));
    }
    low[700] = std::numeric_limits<double>::quiet_NaN();
    ax.line(x, low).label("low");
    ax.line(x, high).label("high");
    cursors::Table table;
    table.refresh(fig, pair_at(ax, 100.0, 1499.0), nullptr, probe::ProbeMode::Interpolate);
    ASSERT_EQ(table.rows().size(), 2u);
    for (const cursors::Row& row : table.rows())
    {
        const SeriesStatistics st = compute_series_statistics(*row.series, XRange{100.0, 1499.0});
        ASSERT_EQ(row.samples, st.y_finite);
        EXPECT_NEAR(row.std, st.y_std, 1e-9 * st.y_std) << row.name;
        EXPECT_NEAR(row.rms, st.y_rms, 1e-12 * st.y_rms) << row.name;
    }
    EXPECT_NEAR(table.rows()[1].std, 0.5, 1e-3);

    // One sample does not deviate.
    table.refresh(fig, pair_at(ax, 7.0, 7.5), nullptr, probe::ProbeMode::Interpolate);
    EXPECT_EQ(table.rows()[0].samples, 1u);
    EXPECT_EQ(table.rows()[0].std, 0.0);
    EXPECT_NEAR(table.rows()[0].rms, std::abs(table.rows()[0].mean), 1e-12);
}

TEST(TimeCursorTable, AStripOfStatesHasNamesAtTheCursors)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(11), ramp(11)).label("speed");
    ax.states(std::vector<double>{0, 3, 5, 8}, std::vector<std::string>{"OK", "WARN", "", "OK"})
        .label("mode");
    const CursorPair pair = pair_at(ax, 4.0, 6.0);
    cursors::Table   table;
    EXPECT_TRUE(table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate));
    ASSERT_EQ(table.rows().size(), 2u);
    const auto& mode = table.rows()[1];
    EXPECT_EQ(mode.name, "mode");
    EXPECT_EQ(mode.state_a, "WARN");
    EXPECT_EQ(mode.state_b, "") << "a gap";
    EXPECT_FALSE(mode.at_a);
    EXPECT_FALSE(mode.change());
    EXPECT_NE(table.tsv(&ax, pair).find("mode\t"), std::string::npos);
    EXPECT_NE(table.tsv(&ax, pair).find("\tWARN\t"), std::string::npos) << table.tsv(&ax, pair);
}

TEST(TimeCursorTable, ManySamplesAreSummedOnceTheCursorsRest)
{
    using namespace std::chrono_literals;
    Figure     fig;
    auto&      ax = fig.subplot(1, 1, 1);
    const auto x  = ramp(400'000);
    ax.line(x, x);
    CursorPair     pair = pair_at(ax, 0.0, 300'000.0);
    cursors::Table table;
    auto           now = cursors::Table::Clock::now();
    table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate, now);
    EXPECT_DOUBLE_EQ(table.rows()[0].max, 300'000.0);
    EXPECT_FALSE(table.waiting());

    // The value at the cursor follows at once, the summary after a rest.
    pair.b->x = 350'000.0;
    now += 16ms;
    table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate, now);
    EXPECT_DOUBLE_EQ(table.rows()[0].at_b.value(), 350'000.0);
    EXPECT_DOUBLE_EQ(table.rows()[0].max, 300'000.0);
    EXPECT_TRUE(table.wants_frame());
    now += 200ms;
    table.refresh(fig, pair, nullptr, probe::ProbeMode::Interpolate, now);
    EXPECT_DOUBLE_EQ(table.rows()[0].max, 350'000.0);
    EXPECT_FALSE(table.waiting());
}

TEST(TimeCursorStatistics, BetweenTheCursorsAndOnlyInTheirPlots)
{
    Figure fig;
    auto&  top  = fig.subplot(2, 1, 1);
    auto&  freq = fig.subplot(2, 1, 2);
    top.xlabel("Time (s)");
    freq.xlabel("Frequency (Hz)");
    top.line(ramp(11), ramp(11)).label("speed");
    freq.line(ramp(11), ramp(11)).label("spectrum");
    const auto between = cursors::between(fig, pair_at(top, 6.0, 2.0), nullptr);
    ASSERT_TRUE(between);
    const auto rows = statistics_rows(fig, {}, false, &*between);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].name, "speed");
    EXPECT_EQ(rows[0].stats.y_finite, 5u);
    EXPECT_DOUBLE_EQ(rows[0].stats.xmin, 2.0);
    EXPECT_DOUBLE_EQ(rows[0].stats.xmax, 6.0);

    CursorPair one = pair_at(top, 6.0, 2.0);
    one.b.reset();
    EXPECT_FALSE(cursors::between(fig, one, nullptr));
}

#ifdef SPECTRA_USE_IMGUI

TEST(TimeCursorStatistics, ThePanelFollowsTheCursors)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(ramp(11), ramp(11));
    ui::StatisticsPanel panel;
    panel.set_range(ui::StatisticsPanel::Range::Cursors);
    const auto now = ui::StatisticsPanel::Clock::now();
    panel.refresh(&fig, {}, now);
    EXPECT_TRUE(panel.rows().empty());

    auto between = cursors::between(fig, pair_at(ax, 2.0, 6.0), nullptr);
    EXPECT_TRUE(panel.refresh(&fig, {}, now, &*between));
    ASSERT_EQ(panel.rows().size(), 1u);
    EXPECT_EQ(panel.rows()[0].stats.y_finite, 5u);
    EXPECT_FALSE(panel.refresh(&fig, {}, now, &*between));
    between->x.hi = 8.0;
    EXPECT_TRUE(panel.refresh(&fig, {}, now, &*between));
    EXPECT_EQ(panel.rows()[0].stats.y_finite, 7u);
    // Cursors that are there change nothing in the other modes.
    panel.set_range(ui::StatisticsPanel::Range::All);
    panel.refresh(&fig, {}, now, &*between);
    EXPECT_EQ(panel.rows()[0].stats.y_finite, 11u);
}

// ─── Mouse and keys ─────────────────────────────────────────────────────────

class CursorTool : public ::testing::Test
{
   protected:
    static constexpr int PRESS   = 1;
    static constexpr int RELEASE = 0;
    static constexpr int ALT     = 0x0004;

    void SetUp() override
    {
        fig_ = std::make_unique<Figure>(FigureConfig{800, 600});
        for (int i = 1; i <= 2; ++i)
        {
            auto& ax = fig_->subplot(2, 1, i);
            ax.line(ramp(11), ramp(11));
            ax.xlim(0.0, 10.0);
            ax.ylim(0.0, 10.0);
        }
        fig_->compute_layout();
        handler_.set_data_interaction(&di_);
        handler_.set_figure(fig_.get());
        handler_.set_tool_mode(ToolMode::Cursors);
    }

    Axes&  top() { return *fig_->axes()[0]; }
    Axes&  low() { return *fig_->axes()[1]; }
    double sx(double x) { return AxisMapping(top()).to_screen_x(x); }
    double sy(Axes& ax, double y) { return AxisMapping(ax).to_screen_y(y); }

    void press(double x, double y, int mods = 0) { handler_.on_mouse_button(0, PRESS, mods, x, y); }
    void release(double x, double y, int mods = 0)
    {
        handler_.on_mouse_button(0, RELEASE, mods, x, y);
    }
    void click(double x, double y, int mods = 0)
    {
        press(x, y, mods);
        release(x, y, mods);
    }

    const CursorPair& pair()
    {
        const CursorPair*       p = di_.cursors_of(*fig_);
        static const CursorPair none;
        return p ? *p : none;
    }

    std::unique_ptr<Figure> fig_;
    DataInteraction         di_;
    InputHandler            handler_;
};

TEST_F(CursorTool, ClicksPlaceAThenBThenMoveTheLast)
{
    click(sx(2.0) + 3.0, sy(top(), 2.0));   // on the curve: the sample
    ASSERT_TRUE(pair().a);
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);
    EXPECT_FALSE(pair().b);
    EXPECT_TRUE(di_.take_cursor_placed());
    EXPECT_FALSE(di_.take_cursor_placed());

    // The second one in another plot of the figure.
    click(sx(6.0), sy(low(), 6.0));
    ASSERT_TRUE(pair().both());
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);
    EXPECT_DOUBLE_EQ(pair().b->x, 6.0);
    EXPECT_EQ(pair().active, CursorId::B);

    click(sx(8.0), sy(top(), 8.0));
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);
    EXPECT_DOUBLE_EQ(pair().b->x, 8.0);
    // Away from every curve, or with Alt, it goes where the pointer is.
    click(sx(7.4), sy(top(), 1.0));
    EXPECT_NEAR(pair().b->x, 7.4, 1e-6);
    click(sx(5.0) + 4.0, sy(top(), 5.0), ALT);
    EXPECT_GT(pair().b->x, 5.0);
}

TEST_F(CursorTool, ALineIsTakenAndDragged)
{
    click(sx(2.0), sy(top(), 2.0));
    click(sx(6.0), sy(top(), 6.0));

    // A click on a line only picks it.
    click(sx(2.0) + 3.0, sy(top(), 9.0));
    EXPECT_EQ(pair().active, CursorId::A);
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);

    press(sx(2.0), sy(top(), 9.0));
    EXPECT_TRUE(di_.is_cursor_dragging());
    handler_.on_mouse_move(sx(3.5), sy(top(), 9.0));
    EXPECT_NEAR(pair().a->x, 3.5, 1e-6);
    // Over the other plot it goes on, and beside the plots it stops at their edge.
    handler_.on_mouse_move(sx(4.5), sy(low(), 1.0));
    EXPECT_NEAR(pair().a->x, 4.5, 1e-6);
    handler_.on_mouse_move(sx(30.0), sy(low(), 1.0));
    EXPECT_NEAR(pair().a->x, 10.0, 1e-6);
    release(sx(4.0), sy(top(), 9.0));
    EXPECT_FALSE(di_.is_cursor_dragging());
    EXPECT_NEAR(pair().a->x, 4.0, 1e-6);
    EXPECT_DOUBLE_EQ(pair().b->x, 6.0);
}

TEST_F(CursorTool, EscPutsADragBackAndThenRemovesThem)
{
    click(sx(2.0), sy(top(), 2.0));
    press(sx(2.0), sy(top(), 9.0));
    handler_.on_mouse_move(sx(5.5), sy(top(), 9.0));
    EXPECT_TRUE(handler_.has_active_gesture());
    EXPECT_TRUE(handler_.cancel_active_gesture());
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);
    EXPECT_FALSE(handler_.is_any_drag_active());
    EXPECT_TRUE(handler_.dismiss_tool_results());
    EXPECT_FALSE(pair().any());
    EXPECT_FALSE(handler_.dismiss_tool_results());
}

TEST_F(CursorTool, TheyStayWithAnotherTool)
{
    click(sx(2.0), sy(top(), 2.0));
    click(sx(6.0), sy(top(), 6.0));
    handler_.set_tool_mode(ToolMode::Pan);
    EXPECT_FALSE(handler_.dismiss_tool_results());
    EXPECT_TRUE(pair().both());
}

TEST_F(CursorTool, KeysStepTheLastOne)
{
    EXPECT_FALSE(di_.step_cursor(*fig_, 1));
    click(sx(2.0), sy(top(), 2.0));
    click(sx(6.0), sy(top(), 6.0));
    EXPECT_TRUE(di_.step_cursor(*fig_, 1));
    EXPECT_DOUBLE_EQ(pair().b->x, 7.0);
    EXPECT_TRUE(di_.step_cursor(*fig_, -2));
    EXPECT_DOUBLE_EQ(pair().b->x, 5.0);
    EXPECT_DOUBLE_EQ(pair().a->x, 2.0);
}

// A click on a row of the Data Table.
TEST_F(CursorTool, ARowOfTheTableMovesA)
{
    const Series* curve = low().series()[0].get();
    di_.put_cursor_a(*fig_, low(), 3.0, curve);
    ASSERT_TRUE(pair().a);
    EXPECT_DOUBLE_EQ(pair().a->x, 3.0);
    EXPECT_FALSE(pair().b);

    click(sx(6.0), sy(top(), 6.0));
    ASSERT_TRUE(pair().both());
    di_.put_cursor_a(*fig_, low(), 4.0, curve);
    EXPECT_DOUBLE_EQ(pair().a->x, 4.0);
    EXPECT_DOUBLE_EQ(pair().b->x, 6.0);
    // The arrow keys go on from there, sample by sample.
    EXPECT_TRUE(di_.step_cursor(*fig_, 1));
    EXPECT_DOUBLE_EQ(pair().a->x, 5.0);

    // In a plot over something else they start again.
    Figure other;
    Axes&  dates = other.subplot(1, 1, 1);
    dates.line(ramp(11), ramp(11));
    di_.put_cursor_a(other, dates, 1.0, nullptr);
    ASSERT_NE(di_.cursors_of(other), nullptr);
    EXPECT_DOUBLE_EQ(di_.cursors_of(other)->a->x, 1.0);
    EXPECT_DOUBLE_EQ(pair().a->x, 5.0);
}

// Typed into the Cursors window.
TEST_F(CursorTool, ATypedPlaceIsExactAndOnEveryPlot)
{
    EXPECT_FALSE(di_.set_cursor(*fig_, CursorId::A, 1.0));
    EXPECT_FALSE(pair().any());
    click(sx(2.0), sy(top(), 2.0));
    click(sx(6.0), sy(top(), 6.0));
    EXPECT_TRUE(di_.set_cursor(*fig_, CursorId::A, 3.21));   // no sample there
    EXPECT_DOUBLE_EQ(pair().a->x, 3.21);
    EXPECT_DOUBLE_EQ(pair().b->x, 6.0);
    EXPECT_EQ(pair().active, CursorId::A);
    EXPECT_TRUE(crosses(*fig_, pair(), low()));
    EXPECT_TRUE(di_.step_cursor(*fig_, 1));
    EXPECT_DOUBLE_EQ(pair().a->x, 4.0);

    // A figure linked to theirs shows the same two.
    Figure other;
    Axes&  linked = other.subplot(1, 1, 1);
    linked.line(ramp(11), ramp(11));
    AxisLinkManager links;
    const auto      group = links.create_group("x", LinkAxis::X);
    links.add_to_group(group, &top());
    links.add_to_group(group, &linked);
    di_.set_axis_link_manager(&links);
    EXPECT_TRUE(di_.set_cursor(other, CursorId::B, 7.77));
    EXPECT_DOUBLE_EQ(pair().b->x, 7.77);
    di_.set_axis_link_manager(nullptr);

    // Not where a logarithmic axis has no place.
    top().xscale(ScaleType::Log10);
    EXPECT_FALSE(di_.set_cursor(*fig_, CursorId::B, -1.0));
    EXPECT_DOUBLE_EQ(pair().b->x, 7.77);
}

TEST_F(CursorTool, ZoomToThemIsOneStepOfTheViewHistory)
{
    handler_.zoom_x({&top(), &low()}, 2.0, 6.0, "Zoom to cursors");
    EXPECT_DOUBLE_EQ(top().x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(low().x_limits().max, 6.0);
    handler_.view_back();
    for (int i = 0; i < 100; ++i)
        handler_.update(0.05f);
    EXPECT_NEAR(top().x_limits().min, 0.0, 1e-6);
    EXPECT_NEAR(low().x_limits().max, 10.0, 1e-6);
}

TEST_F(CursorTool, ACopyOfTheFigureHasThemAndAClosedOneNone)
{
    click(sx(2.0), sy(low(), 2.0));
    click(sx(6.0), sy(low(), 6.0));
    const OverlaySnapshot snap = di_.capture_overlay_snapshot(*fig_);
    Figure                copy;
    copy.subplot(2, 1, 1).line(ramp(11), ramp(11));
    auto& home = copy.subplot(2, 1, 2);
    home.line(ramp(11), ramp(11));
    di_.append_overlay_snapshot(snap, copy);
    const CursorPair* moved = di_.cursors_of(copy);
    ASSERT_NE(moved, nullptr);
    EXPECT_DOUBLE_EQ(moved->a->x, 2.0);
    EXPECT_DOUBLE_EQ(moved->b->x, 6.0);
    EXPECT_EQ(moved->home.get(), &home);

    di_.clear_figure_cache(fig_.get());
    EXPECT_EQ(di_.cursors_of(*fig_), nullptr);
    EXPECT_NE(di_.cursors_of(copy), nullptr);
}

#endif
