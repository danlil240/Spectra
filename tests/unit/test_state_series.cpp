// StateSeries: samples and bands, colours, the strips' place in a plot, and their part in
// limits, ticks and layout.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <vector>

#include "core/figure_layout.hpp"
#include "core/layout.hpp"
#include "core/legend_layout.hpp"
#include "core/state_slots.hpp"
#include "core/state_strips.hpp"
#include "doc/doc_state.hpp"
#include "draw/axes_frame.hpp"
#include "draw/data_palette.hpp"
#include "draw/state_bands.hpp"

using namespace spectra;

namespace
{

constexpr double NONE = std::numeric_limits<double>::quiet_NaN();

std::vector<double> xs(std::initializer_list<double> values)
{
    return values;
}

std::vector<std::string> names(std::initializer_list<const char*> values)
{
    return {values.begin(), values.end()};
}

// "OK 0..2, FAULT 2..3" with x_offset() included.
std::string text_of(const StateSeries& s)
{
    std::string out;
    for (const StateRun& r : s.runs())
    {
        if (!out.empty())
            out += ", ";
        const auto number = [&](double v)
        {
            std::string t = std::to_string(v + s.x_offset());
            t.erase(t.find_last_not_of('0') + 1);
            if (t.ends_with('.'))
                t.pop_back();
            return t;
        };
        out += s.state_names()[static_cast<size_t>(r.state)] + " " + number(r.begin) + ".."
               + number(r.end);
    }
    return out;
}

Figure& laid_out(Figure& fig, float w = 1000.0f, float h = 600.0f)
{
    layout_figure(fig, Rect{0.0f, 0.0f, w, h}, Margins{}, 0.0f, 1.0f);
    return fig;
}

}   // namespace

// ─── Samples and bands ──────────────────────────────────────────────────────

TEST(StateSeries, EqualValuesInARowAreOneBand)
{
    StateSeries s(xs({0, 1, 2, 3, 4, 5}), names({"OK", "OK", "WARN", "FAULT", "FAULT", "OK"}));
    EXPECT_EQ(text_of(s), "OK 0..2, WARN 2..3, FAULT 3..5, OK 5..5");
    EXPECT_EQ(s.state_names(), names({"OK", "WARN", "FAULT"}));
    EXPECT_EQ(s.name_at(3), "FAULT");
}

TEST(StateSeries, EmptyValuesAreGaps)
{
    StateSeries s(xs({0, 1, 2, 3, 4}), names({"", "OK", "", "", "OK"}));
    EXPECT_EQ(text_of(s), "OK 1..2, OK 4..4");
    EXPECT_EQ(s.state_at(0), StateSeries::NO_STATE);
    EXPECT_EQ(s.name_at(0), "");
    EXPECT_EQ(s.run_at(2.5), nullptr);
    ASSERT_NE(s.run_at(1.5), nullptr);
    EXPECT_EQ(s.run_at(2.0), nullptr);   // the gap begins there
}

TEST(StateSeries, NoSamplesAndOneSample)
{
    StateSeries none;
    EXPECT_TRUE(none.runs().empty());
    EXPECT_EQ(none.run_at(0.0), nullptr);

    StateSeries one(xs({7}), names({"RUN"}));
    EXPECT_EQ(text_of(one), "RUN 7..7");
    ASSERT_NE(one.run_at(7.0), nullptr);
    EXPECT_EQ(one.run_at(7.1), nullptr);
}

TEST(StateSeries, TheLastSampleBelongsToTheBandItEnds)
{
    StateSeries s(xs({0, 1, 2}), names({"A", "B", "B"}));
    ASSERT_NE(s.run_at(1.0), nullptr);
    EXPECT_EQ(s.run_at(1.0)->state, 1);
    ASSERT_NE(s.run_at(2.0), nullptr);
    EXPECT_EQ(s.run_at(2.0)->state, 1);
}

TEST(StateSeries, UnsortedXIsReadInOrderOfX)
{
    StateSeries s(xs({3, 0, NONE, 2, 1}), names({"B", "A", "A", "B", "A"}));
    EXPECT_EQ(text_of(s), "A 0..2, B 2..3");
}

TEST(StateSeries, TimeStampsKeepTheirMilliseconds)
{
    const double t0 = 1.7e9;
    StateSeries  s(xs({t0, t0 + 0.001, t0 + 0.002}), names({"A", "B", "B"}));
    EXPECT_NE(s.x_offset(), 0.0);
    ASSERT_NE(s.run_at(t0 + 0.0015), nullptr);
    EXPECT_EQ(s.run_at(t0 + 0.0015)->state, 1);
    EXPECT_NEAR(s.runs()[0].end + s.x_offset(), t0 + 0.001, 1e-6);
}

TEST(StateSeries, IndicesOutsideTheNamesAreNoState)
{
    StateSeries s;
    s.set_data(xs({0, 1, 2, 3, 4}), xs({0, 5, -1, 0.5, 1}), names({"A", "B"}));
    EXPECT_EQ(text_of(s), "A 0..1, B 4..4");
}

TEST(StateSeries, AppendedSamplesGrowTheLastBand)
{
    StateSeries s;
    s.append_state(1.7e9, "IDLE");
    EXPECT_EQ(text_of(s), "IDLE 1700000000..1700000000");
    s.append_state(1.7e9 + 1, "IDLE");
    EXPECT_EQ(text_of(s), "IDLE 1700000000..1700000001");
    s.append_state(1.7e9 + 2, "RUN");
    s.append_state(1.7e9 + 3, "");
    s.append_state(1.7e9 + 4, "RUN");
    EXPECT_EQ(text_of(s),
              "IDLE 1700000000..1700000002, RUN 1700000002..1700000003, "
              "RUN 1700000004..1700000004");
    EXPECT_EQ(s.erase_before(1.7e9 + 1.5), 2u);
    EXPECT_EQ(text_of(s), "RUN 1700000002..1700000003, RUN 1700000004..1700000004");
}

TEST(StateSeries, TrimmedSamplesShortenTheFirstBand)
{
    StateSeries s;
    for (int i = 0; i < 100; ++i)
    {
        s.append_state(i, i < 50 ? "A" : "B");
        s.trim_to_max_points(10);
        // Read in between: the bands follow without starting anew.
        ASSERT_FALSE(s.runs().empty());
        EXPECT_EQ(s.runs().front().begin, std::max(0, i - 9)) << i;
        EXPECT_EQ(s.runs().back().end, i);
    }
    EXPECT_EQ(text_of(s), "B 90..99");
}

TEST(StateSeries, NumbersAreCalledAsWritten)
{
    StateSeries s;
    s.append(0.0f, 3.0f);
    s.append(1.0f, 2.5f);
    s.append(2.0f, std::numeric_limits<float>::quiet_NaN());
    s.append(3.0f, -1.0f);
    EXPECT_EQ(text_of(s), "3 0..1, 2.5 1..2, -1 3..3");
    EXPECT_EQ(detail::number_state_name(1e15), "1000000000000000");
}

TEST(StateSeries, ACopyIsASeriesOfItsOwn)
{
    StateSeries a(xs({0, 1}), names({"A", "B"}));
    a.label("state");
    StateSeries b(a);
    b.append_state(2, "C");
    EXPECT_EQ(text_of(a), "A 0..1, B 1..1");
    EXPECT_EQ(text_of(b), "A 0..1, B 1..2, C 2..2");
    EXPECT_EQ(b.label(), "state");
    a = b;
    EXPECT_EQ(text_of(a), "A 0..1, B 1..2, C 2..2");
}

// ─── In files and other processes ───────────────────────────────────────────

TEST(StateSeries, SamplesAreReadBackAsTheyWere)
{
    const double t0 = 1.7e9;
    StateSeries  in(xs({t0, t0 + 0.001, t0 + 2, t0 + 3}), names({"OK", "FAULT", "", "OK"}));
    const doc::SamplesCopy                 copy(in);
    std::vector<std::vector<std::uint8_t>> buffers;
    ASSERT_TRUE(copy.write(
        [&](std::span<const std::uint8_t> b)
        {
            buffers.emplace_back(b.begin(), b.end());
            return true;
        }));
    ASSERT_EQ(buffers.size(), 1u);
    EXPECT_EQ(buffers, doc::encode_samples(in));

    StateSeries out;
    ASSERT_TRUE(doc::apply_samples(buffers[0], out));
    EXPECT_EQ(out.state_names(), in.state_names());
    EXPECT_EQ(out.x_offset(), in.x_offset());
    EXPECT_TRUE(std::ranges::equal(out.runs(), in.runs()));
    EXPECT_TRUE(std::ranges::equal(out.state_slots(), in.state_slots()));

    LineSeries line;
    EXPECT_FALSE(doc::apply_samples(buffers[0], line));

    StateSeries none;
    ASSERT_EQ(doc::encode_samples(none).size(), 1u);
    EXPECT_TRUE(doc::apply_samples(doc::encode_samples(none)[0], out));
    EXPECT_EQ(out.point_count(), 0u);
}

TEST(StateSeries, SamplesOfTwoLengthsAreRefused)
{
    flatbuffers::FlatBufferBuilder b;
    const std::vector<float>       x{0, 1, 2};
    const std::vector<int32_t>     states{0, 1};
    const auto data = doc::fb::CreateStatesDataDirect(b, &x, nullptr, &states, nullptr, nullptr);
    b.Finish(doc::fb::CreateSeriesData(b, 0, 0, doc::fb::SeriesSamples::StatesData, data.Union()));
    StateSeries s;
    EXPECT_FALSE(doc::apply_samples({b.GetBufferPointer(), b.GetSize()}, s));

    // Indices without names are no states.
    flatbuffers::FlatBufferBuilder c;
    const std::vector<int32_t>     three{0, 70000, -5};
    const auto more = doc::fb::CreateStatesDataDirect(c, &x, nullptr, &three, nullptr, nullptr);
    c.Finish(doc::fb::CreateSeriesData(c, 0, 0, doc::fb::SeriesSamples::StatesData, more.Union()));
    ASSERT_TRUE(doc::apply_samples({c.GetBufferPointer(), c.GetSize()}, s));
    EXPECT_EQ(s.point_count(), 3u);
    EXPECT_TRUE(s.runs().empty());
}

// ─── Colours ────────────────────────────────────────────────────────────────

TEST(StateSeries, TheSameNameHasTheSameColourEverywhere)
{
    Figure fig;
    auto&  one = fig.subplot(2, 1, 1).states(xs({0, 1}), names({"slot-x", "slot-y"}));
    auto&  two = fig.subplot(2, 1, 2).states(xs({0, 1}), names({"slot-y", "slot-z"}));
    EXPECT_EQ(one.state_slots()[1], two.state_slots()[0]);
    EXPECT_NE(one.state_slots()[0], one.state_slots()[1]);

    ui::resolve_auto_series_colors(fig, ui::DataPalette{}, true);
    const Color a = one.state_color(1);
    const Color b = two.state_color(0);
    EXPECT_EQ(a.r, b.r);
    EXPECT_EQ(a.g, b.g);
    EXPECT_EQ(a.b, b.b);
}

TEST(StateSeries, ASlotFromAFileIsKeptWhenItIsFree)
{
    const std::uint32_t mine = detail::state_slot("claim-a");
    EXPECT_EQ(detail::claim_state_slot("claim-b", 4321), 4321u);
    EXPECT_EQ(detail::state_slot("claim-b"), 4321u);
    EXPECT_EQ(detail::claim_state_slot("claim-a", 4000), mine);            // has one here
    EXPECT_NE(detail::claim_state_slot("claim-c", 4321), 4321u);           // taken
    EXPECT_LT(detail::claim_state_slot("claim-d", 0xFFFFFFFF), 0xFFFFu);   // from a broken file
}

TEST(StateSeries, StripsTakeNoColourFromTheLines)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> v{0, 1};
    auto&                    first = ax.line(v, v);
    ax.states(xs({0, 1}), names({"A", "B"}));
    auto& second = ax.line(v, v);
    EXPECT_EQ(first.auto_color_index(), 0);
    EXPECT_EQ(second.auto_color_index(), 1);
}

// ─── Place in the plot ──────────────────────────────────────────────────────

TEST(StateStrips, StandUnderTheDataOneRowPerSeries)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> v{0, 1, 2};
    ax.line(v, v);
    ax.states(xs({0, 1}), names({"A", "B"}));
    ax.states(xs({0, 1}), names({"C", "D"}));
    laid_out(fig);

    const auto strips = state_strips(ax);
    ASSERT_EQ(strips.size(), 2u);
    const Rect& vp = ax.viewport();
    EXPECT_LT(strips[0].row.y + strips[0].row.h, strips[1].row.y);
    EXPECT_LE(strips[1].row.y + strips[1].row.h, vp.y + vp.h);
    EXPECT_GT(strips[0].row.y, vp.y + vp.h * 0.8f);

    // The line ends above them.
    const DataMap2D map = axes_data_map(ax);
    EXPECT_LE(map.map_y(0.0), strips[0].row.y);
    EXPECT_NEAR(ax.y_limits().max, 2.1, 0.05);
}

TEST(StateStrips, LimitsOfThePlotStayWithoutThem)
{
    Figure                   a;
    Figure                   b;
    const std::vector<float> x{0, 1, 2};
    const std::vector<float> y{5, 7, 6};
    a.subplot(1, 1, 1).line(x, y);
    b.subplot(1, 1, 1).line(x, y);
    auto& s = b.subplot(1, 1, 1).states(xs({0, 1, 5}), names({"A", "B", "B"}));
    laid_out(a);
    laid_out(b);
    EXPECT_LT(b.axes()[0]->y_limits().min, a.axes()[0]->y_limits().min);
    EXPECT_GT(b.axes()[0]->x_limits().max, a.axes()[0]->x_limits().max);
    s.visible(false);
    laid_out(b);
    EXPECT_EQ(b.axes()[0]->y_limits().min, a.axes()[0]->y_limits().min);
    EXPECT_EQ(b.axes()[0]->x_limits().max, a.axes()[0]->x_limits().max);
}

TEST(StateStrips, LeaveRoomOnALogAxisToo)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> x{0, 1, 2};
    const std::vector<float> y{1, 10, 1000};
    ax.line(x, y);
    ax.yscale(ScaleType::Log10);
    ax.states(xs({0, 1}), names({"A", "B"}));
    laid_out(fig);
    EXPECT_GT(ax.y_limits().min, 0.0);
    EXPECT_LE(axes_data_map(ax).map_y(1.0), state_strips(ax)[0].row.y + 0.5);
}

// The range that keeps to what x shows is remembered, the height of the plot is not.
TEST(StateStrips, LeaveRoomInAPlotThatChangesItsHeight)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> v{0, 1, 2};
    ax.line(v, v);
    ax.states(xs({0, 1}), names({"A", "B"}));
    ax.keep_y_fitted(true);
    laid_out(fig);
    for (const float height : {600.0f, 120.0f, 400.0f})
    {
        ax.set_viewport({50.0f, 50.0f, 300.0f, height});
        EXPECT_NEAR(axes_data_map(ax).map_y(-0.1), state_strips(ax)[0].row.y, 0.01) << height;
    }
    // The right axis brings one more.
    ax.twinx().states(xs({0, 1}), names({"C", "D"}));
    EXPECT_NEAR(axes_data_map(ax).map_y(-0.1), state_strips(*ax.twin())[0].row.y, 0.01);
}

// Two plots with one y range: the strips of the one with little data are as high as ever.
TEST(StateStrips, LeaveRoomInTheRangeThatPlotsShare)
{
    Figure                   fig;
    auto&                    a = fig.subplot(1, 2, 1);
    auto&                    b = fig.subplot(1, 2, 2);
    const std::vector<float> x{0, 1};
    a.line(x, std::vector<float>{10, 100});
    b.line(x, std::vector<float>{0, 1});
    for (int i = 0; i < 4; ++i)
        b.states(xs({0, 1}), names({"A", "B"}));
    b.sharey(a);
    laid_out(fig);
    const auto free = [&]
    { return axes_data_map(b).map_y(0.0) <= state_strips(b)[0].row.y + 0.01; };
    EXPECT_TRUE(free());
    a.keep_y_fitted(true);
    EXPECT_TRUE(free());
    EXPECT_GE(a.y_limits().max, 100.0);
    EXPECT_DOUBLE_EQ(b.y_limits().min, a.y_limits().min);
}

TEST(StateStrips, ManyRowsLeaveMostOfThePlotToTheData)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> v{0, 1, 2};
    ax.line(v, v);
    for (int i = 0; i < 30; ++i)
        ax.states(xs({0, 1}), names({"A", "B"}));
    laid_out(fig);
    const auto strips = state_strips(ax);
    ASSERT_EQ(strips.size(), 30u);
    EXPECT_GT(strips[0].row.y, ax.viewport().y + ax.viewport().h * 0.55f);
    EXPECT_GT(strips[0].row.h, 0.0f);
}

TEST(StateStrips, ARightAxisStacksItsStripsAboveTheOthers)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> v{0, 1, 2};
    ax.line(v, v);
    ax.states(xs({0, 1}), names({"A", "B"}));
    ax.twinx().states(xs({0, 1}), names({"C", "D"}));
    laid_out(fig);
    const auto left  = state_strips(ax);
    const auto right = state_strips(*ax.twin());
    ASSERT_EQ(left.size(), 1u);
    ASSERT_EQ(right.size(), 1u);
    EXPECT_LE(right[0].row.y + right[0].row.h, left[0].row.y);
}

TEST(StateStrips, APlotWithNothingElseNamesThemOnItsAxis)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.states(xs({0, 1}), names({"A", "B"})).label("mode");
    ax.states(xs({0, 1}), names({"C", "D"})).label("status");
    laid_out(fig);
    const TickResult ticks = ax.compute_y_ticks();
    ASSERT_EQ(ticks.labels, names({"mode", "status"}));
    const auto      strips = state_strips(ax);
    const DataMap2D map    = axes_data_map(ax);
    for (size_t i = 0; i < 2; ++i)
        EXPECT_NEAR(map.map_y(ticks.positions[i]), strips[i].row.y + strips[i].row.h * 0.5f, 0.01);
    EXPECT_TRUE(legend_layout::legend_entries(ax).empty());
}

TEST(StateStrips, ASubplotOfStripsIsThin)
{
    Figure                   fig;
    const std::vector<float> v{0, 1, 2};
    fig.subplot(3, 1, 1).line(v, v);
    fig.subplot(3, 1, 2).line(v, v);
    auto& ax = fig.subplot(3, 1, 3);
    ax.states(xs({0, 1}), names({"A", "B"})).label("mode");
    laid_out(fig);
    const Rect& strip = ax.viewport();
    EXPECT_GT(strip.h, 20.0f);
    EXPECT_LT(strip.h, 60.0f);
    EXPECT_NEAR(fig.axes()[0]->viewport().h, fig.axes()[1]->viewport().h, 0.5f);
    EXPECT_GT(fig.axes()[0]->viewport().h, 150.0f);

    // A figure of nothing but strips is shared like any other.
    Figure only;
    only.subplot(2, 1, 1).states(xs({0, 1}), names({"A", "B"}));
    only.subplot(2, 1, 2).states(xs({0, 1}), names({"A", "B"}));
    laid_out(only);
    EXPECT_GT(only.axes()[0]->viewport().h, 150.0f);
}

TEST(StateStrips, RowsOfAGridCanHaveTheirOwnHeight)
{
    GridSpacing sp;
    sp.outer       = Margins{0, 0, 0, 0};
    sp.row_gaps    = {10.0f, 10.0f};
    sp.row_heights = {0.0f, 40.0f, 0.0f};
    float      all = 0.0f;
    const auto r   = compute_grid_layout(100.0f, 460.0f, 3, 1, sp, 0.0f, 0.0f, 0.0f, &all);
    EXPECT_FLOAT_EQ(r[0].h, 200.0f);
    EXPECT_FLOAT_EQ(r[1].h, 40.0f);
    EXPECT_FLOAT_EQ(r[1].y, 210.0f);
    EXPECT_FLOAT_EQ(r[2].y, 260.0f);
    EXPECT_FLOAT_EQ(r[2].h, 200.0f);
    EXPECT_FLOAT_EQ(all, 460.0f);
}

// ─── Bands on screen ────────────────────────────────────────────────────────

namespace
{
StateStrip strip_of(const StateSeries& s, float x, float w)
{
    return {&s, Rect{x, 10.0f, w, 20.0f}};
}
DataMap2D map_of(double lo, double hi, float x, float w)
{
    return {x, 0.0f, w, 100.0f, lo, hi, 0.0, 1.0};
}
}   // namespace

TEST(StateBands, FollowTheAxis)
{
    StateSeries s(xs({0, 2, 5, 10}), names({"A", "B", "", "A"}));
    const auto  bands = state_bands(strip_of(s, 100, 200), map_of(0, 10, 100, 200), true);
    ASSERT_EQ(bands.size(), 3u);
    EXPECT_FLOAT_EQ(bands[0].box.x, 100.0f);
    EXPECT_FLOAT_EQ(bands[0].box.w, 40.0f);
    EXPECT_FLOAT_EQ(bands[1].box.x, 140.0f);
    EXPECT_FLOAT_EQ(bands[1].box.w, 60.0f);
    // The last sample has no length; it is still seen, inside the plot.
    EXPECT_FLOAT_EQ(bands[2].box.x, 298.0f);
    EXPECT_FLOAT_EQ(bands[2].box.w, 2.0f);

    // Reversed axis: the same picture mirrored.
    const auto back = state_bands(strip_of(s, 100, 200), map_of(10, 0, 100, 200), true);
    ASSERT_EQ(back.size(), 3u);
    EXPECT_FLOAT_EQ(back[0].box.x, 260.0f);
    EXPECT_FLOAT_EQ(back[0].box.w, 40.0f);

    // Out of view on either side.
    EXPECT_TRUE(state_bands(strip_of(s, 100, 200), map_of(20, 30, 100, 200), true).empty());
    EXPECT_TRUE(state_bands(strip_of(s, 100, 200), map_of(-9, -1, 100, 200), true).empty());
}

TEST(StateBands, AShortStateBetweenLongOnesIsSeen)
{
    StateSeries s(xs({0, 500, 500.001, 1000}), names({"OK", "FAULT", "OK", "OK"}));
    const auto  bands = state_bands(strip_of(s, 0, 100), map_of(0, 1000, 0, 100), true);
    ASSERT_EQ(bands.size(), 3u);
    EXPECT_EQ(bands[1].state, 1);
    EXPECT_GE(bands[1].box.w, 1.0f);
}

TEST(StateBands, MillionsOfChangesTakeOneBandPerPixelAtMost)
{
    const size_t        n = 2'000'000;
    std::vector<double> x(n);
    std::vector<double> state(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i]     = static_cast<double>(i);
        state[i] = static_cast<double>(i % 2);
    }
    StateSeries s;
    s.set_data(x, state, names({"A", "B"}));
    EXPECT_EQ(s.runs().size(), n);
    const auto bands = state_bands(strip_of(s, 0, 1000), map_of(0, double(n), 0, 1000), true);
    EXPECT_LE(bands.size(), 501u);
    ASSERT_FALSE(bands.empty());
    EXPECT_GE(bands.back().box.x + bands.back().box.w, 998.0f);
}

TEST(StateBands, NamesAreReadableOnEveryFill)
{
    for (const Color& background : {Color{1, 1, 1}, Color{0.07f, 0.08f, 0.1f}})
        for (const Color& c : palette::default_cycle)
        {
            const Color fill = state_fill(c, background);
            const Color text =
                background.r > 0.5f ? Color{0.1f, 0.1f, 0.1f} : Color{0.9f, 0.9f, 0.9f};
            EXPECT_GE(legend_layout::wcag_contrast(state_ink(fill, text), fill), 4.5f);
        }
}
