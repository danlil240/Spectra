// Line / scatter / bar / histogram views of a series (S2-38): bin counts,
// type conversion, undo of a conversion, and the .spectra round trip.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <vector>

#include "ui/commands/command_registry.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_picker_model.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/input/selection_context.hpp"
#include "ui/overlay/inspector_undo.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;

namespace
{

struct Fixture
{
    std::map<FigureId, std::unique_ptr<Figure>> figures;
    UndoManager                                 undo;
    series_ops::Host                            host;

    Fixture()
    {
        figures[1] = std::make_unique<Figure>();
        figures[1]->subplot(1, 1, 1);
        host.figure_ids = [this]()
        {
            std::vector<FigureId> ids;
            for (const auto& [id, fig] : figures)
                ids.push_back(id);
            return ids;
        };
        host.figure = [this](FigureId id) -> Figure*
        {
            auto it = figures.find(id);
            return it != figures.end() ? it->second.get() : nullptr;
        };
        host.remove = [](AxesBase* owner, Series* series)
        {
            auto& list = owner->series_mut();
            for (size_t i = 0; i < list.size(); ++i)
                if (list[i].get() == series)
                {
                    owner->remove_series(i);
                    return;
                }
        };
        host.undo = &undo;
        // As the app: structure steps hold figure IDs (a closed figure's do
        // nothing), not pointers.
        OpsUndo::install(undo, OpsUndo::Figures{host.figure_ids, host.figure});
    }

    // As FigureManager::create_figure() and queue_close_for_undo().
    FigureId open()
    {
        const FigureId id = next++;
        figures[id]       = std::make_unique<Figure>();
        return id;
    }
    std::function<void()> close(FigureId id)
    {
        ++closed;
        auto kept = std::make_shared<std::unique_ptr<Figure>>(std::move(figures.at(id)));
        figures.erase(id);
        return [this, id, kept] { figures[id] = std::move(*kept); };
    }
    FigureId next   = 2;
    int      closed = 0;

    Figure&             fig() { return *figures[1]; }
    Axes&               ax() { return *figures[1]->axes_mut()[0]; }
    series_ops::AxesRef ref() { return {1, &ax()}; }
};

std::vector<float> ramp(size_t n, float step = 1.0f)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i) * step;
    return v;
}

// The edges of @p h on the axis.
std::vector<double> edges_of(const Series& h)
{
    std::vector<double> edges;
    for (float e : dynamic_cast<const HistogramSeries&>(h).bin_edges())
        edges.push_back(h.x_offset() + static_cast<double>(e));
    return edges;
}

void expect_equal_edges(const Axes& ax, double lo, double hi)
{
    ASSERT_FALSE(ax.series().empty());
    const auto first = edges_of(*ax.series()[0]);
    EXPECT_NEAR(first.front(), lo, 1e-6);
    EXPECT_NEAR(first.back(), hi, 1e-6);
    for (const auto& s : ax.series())
    {
        const auto edges = edges_of(*s);
        ASSERT_EQ(edges.size(), first.size()) << s->label();
        for (size_t i = 0; i < edges.size(); ++i)
            EXPECT_NEAR(edges[i], first[i], 1e-6) << s->label();
    }
}

}   // namespace

// ─── Bin count ──────────────────────────────────────────────────────────────

TEST(PlotKindBins, FreedmanDiaconisForSpreadData)
{
    // 0..7999: IQR = 3999.5, width = 2 * 3999.5 / 20 = 399.95, range 7999
    // -> 20 bins (Sturges would give 14).
    EXPECT_EQ(histogram_auto_bins(ramp(8000)), 20);
}

TEST(PlotKindBins, SturgesIsTheFloorForSmallSamples)
{
    // 12 values: Freedman-Diaconis asks for 3 bins, Sturges for
    // ceil(log2(12) + 1) = 5.
    EXPECT_EQ(histogram_auto_bins(ramp(12)), 5);
    // 0..999: FD 10, Sturges ceil(10.97) = 11.
    EXPECT_EQ(histogram_auto_bins(ramp(1000)), 11);
}

TEST(PlotKindBins, SqrtWhenTheInterquartileRangeIsZero)
{
    // 100 values, 98 of them equal: IQR 0, so sqrt(100) = 10 bins.
    std::vector<float> v(100, 5.0f);
    v[0]  = 0.0f;
    v[99] = 10.0f;
    EXPECT_EQ(histogram_auto_bins(v), 10);
}

TEST(PlotKindBins, SkipsNonFiniteAndHandlesDegenerateInput)
{
    const float        nan = std::numeric_limits<float>::quiet_NaN();
    const float        inf = std::numeric_limits<float>::infinity();
    std::vector<float> v   = ramp(1000);
    v.push_back(nan);
    v.push_back(inf);
    EXPECT_EQ(histogram_auto_bins(v), 11);
    EXPECT_EQ(histogram_auto_bins({}), 1);
    EXPECT_EQ(histogram_auto_bins(std::vector<float>{3.0f}), 1);
    EXPECT_EQ(histogram_auto_bins(std::vector<float>(50, 2.0f)), 1);
}

TEST(PlotKindBins, ClampedToTheMaximum)
{
    // Two far outliers around a tight cluster: FD asks for millions of bins.
    std::vector<float> v = ramp(1000, 1e-3f);
    v.push_back(-1e6f);
    v.push_back(1e6f);
    EXPECT_EQ(histogram_auto_bins(v), HISTOGRAM_MAX_BINS);
}

// ─── Conversion ─────────────────────────────────────────────────────────────

TEST(PlotKindConvert, LineToScatterKeepsDataLabelColourAndOffsets)
{
    Fixture f;
    auto&   line = f.ax().line(ramp(5), ramp(5, 2.0f));
    line.label("speed").x_offset(1.7e9).y_offset(3.0);
    line.set_auto_color_index(3);
    line.opacity(0.5f);

    const auto snap = snapshot_as(line, PlotKind::Scatter);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->type, SeriesSnapshot::Type::Scatter);
    EXPECT_EQ(snap->label, "speed");
    EXPECT_EQ(snap->auto_color_index, 3);
    EXPECT_FLOAT_EQ(snap->style.opacity, 0.5f);
    EXPECT_DOUBLE_EQ(snap->x_offset, 1.7e9);
    EXPECT_DOUBLE_EQ(snap->y_offset, 3.0);
    EXPECT_EQ(snap->x_data, ramp(5));
    EXPECT_EQ(snap->y_data, ramp(5, 2.0f));
}

TEST(PlotKindConvert, BarIsOneBarPerFiniteSampleFromZero)
{
    Fixture            f;
    std::vector<float> x = {0.0f, 0.5f, 1.0f, 2.0f};
    std::vector<float> y = {1.0f, std::nanf(""), 3.0f, 4.0f};
    auto&              s = f.ax().scatter(x, y);
    s.y_offset(10.0);

    const auto snap = snapshot_as(s, PlotKind::Bar);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->type, SeriesSnapshot::Type::Bar);
    EXPECT_EQ(snap->x_data, (std::vector<float>{0.0f, 1.0f, 2.0f}));
    // The y offset is folded into the heights: bars grow from 0.
    EXPECT_EQ(snap->y_data, (std::vector<float>{11.0f, 13.0f, 14.0f}));
    EXPECT_DOUBLE_EQ(snap->y_offset, 0.0);
    EXPECT_FLOAT_EQ(snap->bar_width, BAR_FILL_FRACTION * 1.0f);   // smallest gap 1
}

TEST(PlotKindConvert, BarRefusesTooManySamples)
{
    Fixture f;
    auto&   many = f.ax().line(ramp(BAR_MAX_POINTS + 1), ramp(BAR_MAX_POINTS + 1));
    EXPECT_FALSE(snapshot_as(many, PlotKind::Bar).has_value());
    EXPECT_NE(plot_as_blocked_reason(many, PlotKind::Bar).find("too many"), std::string::npos);
    auto& ok = f.ax().line(ramp(BAR_MAX_POINTS), ramp(BAR_MAX_POINTS));
    EXPECT_TRUE(plot_as_blocked_reason(ok, PlotKind::Bar).empty());
}

TEST(PlotKindConvert, HistogramCountsFiniteValuesWithAutoBins)
{
    Fixture            f;
    std::vector<float> y = ramp(1000);
    y[10]                = std::nanf("");
    auto& line           = f.ax().line(ramp(1000), y);
    line.y_offset(100.0);

    const auto snap = snapshot_as(line, PlotKind::Histogram);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->type, SeriesSnapshot::Type::Histogram);
    ASSERT_EQ(snap->y_data.size(), 999u);   // the NaN is skipped
    EXPECT_FLOAT_EQ(snap->y_data.front(), 100.0f);
    EXPECT_EQ(snap->hist_bins, histogram_auto_bins(snap->y_data));

    Series* made = SeriesClipboard::paste_to(f.ax(), *snap);
    auto*   hist = dynamic_cast<HistogramSeries*>(made);
    ASSERT_NE(hist, nullptr);
    float total = 0.0f;
    for (float c : hist->bin_counts())
        total += c;
    EXPECT_FLOAT_EQ(total, 999.0f);
    EXPECT_FLOAT_EQ(hist->bin_edges().front(), 100.0f);
}

// Values close together far from zero (a latitude): floats would round them to a
// few steps and fill the bins unevenly.
TEST(PlotKindConvert, HistogramOfValuesFarFromZeroHasEvenBins)
{
    Fixture             f;
    std::vector<double> x(1000);
    std::vector<double> y(1000);
    for (size_t i = 0; i < y.size(); ++i)
    {
        x[i] = static_cast<double>(i);
        y[i] = 47.3977419 + 1e-7 * static_cast<double>(i);
    }
    const auto snap = snapshot_as(f.ax().line(x, y), PlotKind::Histogram);
    ASSERT_TRUE(snap.has_value());
    auto* hist = dynamic_cast<HistogramSeries*>(SeriesClipboard::paste_to(f.ax(), *snap));
    ASSERT_NE(hist, nullptr);
    ASSERT_EQ(hist->bin_counts().size(), 11u);
    for (float count : hist->bin_counts())
        EXPECT_NEAR(count, 91.0f, 1.0f);
    EXPECT_NEAR(hist->x_offset() + hist->bin_edges().front(), y.front(), 1e-10);
    EXPECT_NEAR(hist->x_offset() + hist->bin_edges().back(), y.back(), 1e-10);
}

TEST(PlotKindConvert, BlockedCases)
{
    Fixture f;
    auto&   line = f.ax().line(ramp(3), ramp(3));
    EXPECT_FALSE(plot_as_blocked_reason(line, PlotKind::Line).empty());   // already
    auto& hist = f.ax().histogram(ramp(10), 3);
    EXPECT_FALSE(plot_as_blocked_reason(hist, PlotKind::Line).empty());
    EXPECT_FALSE(plot_as_blocked_reason(hist, PlotKind::Bar).empty());
    std::vector<float> nans(3, std::nanf(""));
    auto&              empty = f.ax().line(ramp(3), nans);
    EXPECT_FALSE(plot_as_blocked_reason(empty, PlotKind::Histogram).empty());
    auto& ref = f.ax().line(ramp(2), ramp(2));
    ref.set_reference_line(true);
    EXPECT_FALSE(plot_kind_of(ref).has_value());
    EXPECT_FALSE(plot_as_blocked_reason(ref, PlotKind::Scatter).empty());
}

// ─── Undoable replacement ───────────────────────────────────────────────────

TEST(PlotKindUndo, ReplaceKeepsTheLegendPlaceAndUndoes)
{
    Fixture f;
    f.ax().line(ramp(3), ramp(3)).label("a");
    auto& b = f.ax().line(ramp(3), ramp(3, 2.0f)).label("b");
    f.ax().line(ramp(3), ramp(3, 3.0f)).label("c");

    const auto snap = snapshot_as(b, PlotKind::Scatter);
    ASSERT_TRUE(snap.has_value());
    const auto made =
        series_ops::replace_series(f.host, {{{f.ref(), &b}, *snap}}, "Plot as Scatter");
    ASSERT_EQ(made.size(), 1u);
    ASSERT_EQ(f.ax().series().size(), 3u);
    EXPECT_EQ(f.ax().series()[1].get(), made[0]);
    EXPECT_NE(dynamic_cast<ScatterSeries*>(f.ax().series()[1].get()), nullptr);
    EXPECT_EQ(f.ax().series()[1]->label(), "b");
    EXPECT_EQ(f.undo.undo_description(), "Plot as Scatter");

    ASSERT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax().series().size(), 3u);
    EXPECT_NE(dynamic_cast<LineSeries*>(f.ax().series()[1].get()), nullptr);
    EXPECT_EQ(f.ax().series()[1]->label(), "b");
    EXPECT_EQ(f.ax().series()[2]->label(), "c");

    ASSERT_TRUE(f.undo.redo());
    EXPECT_NE(dynamic_cast<ScatterSeries*>(f.ax().series()[1].get()), nullptr);
}

TEST(PlotKindUndo, ReplacingSeveralKeepsTheirOrder)
{
    Fixture f;
    auto&   a = f.ax().line(ramp(3), ramp(3)).label("a");
    auto&   b = f.ax().line(ramp(3), ramp(3)).label("b");
    f.ax().line(ramp(3), ramp(3)).label("c");
    series_ops::replace_series(f.host,
                               {{{f.ref(), &a}, *snapshot_as(a, PlotKind::Bar)},
                                {{f.ref(), &b}, *snapshot_as(b, PlotKind::Bar)}},
                               "Plot as Bar");
    ASSERT_EQ(f.ax().series().size(), 3u);
    EXPECT_EQ(f.ax().series()[0]->label(), "a");
    EXPECT_EQ(f.ax().series()[1]->label(), "b");
    EXPECT_NE(dynamic_cast<BarSeries*>(f.ax().series()[0].get()), nullptr);
    EXPECT_NE(dynamic_cast<BarSeries*>(f.ax().series()[1].get()), nullptr);
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax().series()[0]->label(), "a");
    EXPECT_EQ(f.ax().series()[1]->label(), "b");
    EXPECT_EQ(f.ax().series()[2]->label(), "c");
    EXPECT_NE(dynamic_cast<LineSeries*>(f.ax().series()[0].get()), nullptr);
}

TEST(PlotKindUndo, BarsAndHistogramsAreRemovableWithUndo)
{
    Fixture f;
    auto&   bars = f.ax().bar(ramp(4), ramp(4, 2.0f));
    bars.label("bars").bar_width(0.3f);
    auto& hist = f.ax().histogram(ramp(100), 7);
    hist.label("hist").cumulative(true);
    EXPECT_TRUE(series_ops::can_snapshot(bars));
    EXPECT_TRUE(series_ops::can_snapshot(hist));

    EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(), &bars}, {f.ref(), &hist}}, "Delete"),
              2u);
    EXPECT_TRUE(f.ax().series().empty());
    ASSERT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax().series().size(), 2u);
    auto* b2 = dynamic_cast<BarSeries*>(f.ax().series()[0].get());
    auto* h2 = dynamic_cast<HistogramSeries*>(f.ax().series()[1].get());
    ASSERT_NE(b2, nullptr);
    ASSERT_NE(h2, nullptr);
    EXPECT_FLOAT_EQ(b2->bar_width(), 0.3f);
    EXPECT_EQ(b2->bar_heights(), ramp(4, 2.0f));
    EXPECT_EQ(h2->bins(), 7);
    EXPECT_TRUE(h2->cumulative());
    EXPECT_EQ(h2->raw_values().size(), 100u);
}

TEST(PlotKindConvert, ConvertNowKeepsPlaceAndBinding)
{
    Fixture f;
    f.ax().line(ramp(3), ramp(3)).label("a");
    auto& b = f.ax().line(ramp(3), ramp(3)).label("b");
    b.set_data_binding("csv://f.csv?x=t#b");
    Series* made = convert_series_now(f.ax(), b, PlotKind::Scatter);
    ASSERT_NE(made, nullptr);
    ASSERT_EQ(f.ax().series().size(), 2u);
    EXPECT_EQ(f.ax().series()[1].get(), made);
    EXPECT_EQ(made->data_binding(), "csv://f.csv?x=t#b");
}

// ─── Where a histogram goes ─────────────────────────────────────────────────

TEST(PlotKindHistogramAxes, NewSubplotUnlessTheAxesHoldsOnlyHistograms)
{
    Fixture f;
    EXPECT_EQ(histogram_axes(f.fig(), &f.ax()), &f.ax());   // empty axes
    auto& line = f.ax().line(ramp(3), ramp(3));
    // The line being replaced does not count.
    EXPECT_EQ(histogram_axes(f.fig(), &f.ax(), &line), &f.ax());
    f.ax().xaxis_datetime(true);
    Axes* below = histogram_axes(f.fig(), &f.ax());
    ASSERT_NE(below, nullptr);
    EXPECT_NE(below, &f.ax());
    EXPECT_EQ(f.fig().axes().size(), 2u);
    prepare_histogram_axes(*below, "speed");
    EXPECT_FALSE(below->xaxis_datetime());
    EXPECT_EQ(below->xlabel(), "speed");
    EXPECT_EQ(below->ylabel(), "Count");
}

TEST(PlotKindHistogramAxes, NoRoomMeansNewFigure)
{
    Figure shared;
    shared.subplot(2, 1, 1).line(ramp(3), ramp(3));
    shared.subplot(2, 1, 2).line(ramp(3), ramp(3));
    shared.share_x(ShareAxes::All);
    EXPECT_EQ(histogram_axes(shared, shared.axes_mut()[0].get()), nullptr);

    Figure tall;
    for (int i = 1; i <= HISTOGRAM_MAX_ROWS; ++i)
        tall.subplot(HISTOGRAM_MAX_ROWS, 1, i).line(ramp(3), ramp(3));
    EXPECT_EQ(histogram_axes(tall, tall.axes_mut()[0].get()), nullptr);
}

// ─── Undo takes the histogram's subplot or figure away (S2-38 follow-up) ────

namespace
{

size_t live_axes(const Figure& fig)
{
    size_t n = 0;
    for (const auto& ax : fig.axes())
        n += ax ? 1 : 0;
    return n;
}

SeriesSnapshot hist_of(const Series& s)
{
    auto snap = snapshot_as(s, PlotKind::Histogram);
    EXPECT_TRUE(snap.has_value());
    return snap ? *snap : SeriesSnapshot{};
}

}   // namespace

TEST(PlotKindHistogramUndo, UndoRemovesTheSubplotItMade)
{
    Fixture f;
    auto&   line = f.ax().line(ramp(50), ramp(50));
    line.label("speed");
    const auto r =
        plot_histograms(f.host, 1, &f.ax(), {hist_of(line)}, "speed", {}, {}, "Plot as Histogram");
    ASSERT_EQ(r.place, HistogramPlace::NewSubplot);
    ASSERT_EQ(r.made.size(), 1u);
    ASSERT_EQ(live_axes(f.fig()), 2u);
    EXPECT_EQ(f.fig().grid_rows(), 2);
    Axes* hax = f.fig().axes_mut()[1].get();
    EXPECT_EQ(hax->ylabel(), "Count");
    EXPECT_EQ(hax->series().size(), 1u);

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(live_axes(f.fig()), 1u);   // the layout is back
    EXPECT_EQ(f.fig().grid_rows(), 1);
    EXPECT_EQ(f.ax().series().size(), 1u);   // the line stays

    ASSERT_TRUE(f.undo.redo());
    ASSERT_EQ(live_axes(f.fig()), 2u);
    EXPECT_EQ(f.fig().grid_rows(), 2);
    ASSERT_EQ(f.fig().axes()[1]->series().size(), 1u);
    EXPECT_NE(dynamic_cast<HistogramSeries*>(f.fig().axes()[1]->series()[0].get()), nullptr);

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(live_axes(f.fig()), 1u);
    EXPECT_FALSE(f.undo.can_undo());
}

TEST(PlotKindHistogramUndo, OntoHistogramAxesUndoRemovesOnlyTheSeries)
{
    Fixture f;
    f.ax().histogram(ramp(20), 4);
    Figure     other;
    auto&      line = other.subplot(1, 1, 1).line(ramp(30), ramp(30));
    const auto r =
        plot_histograms(f.host, 1, &f.ax(), {hist_of(line)}, "v", {}, {}, "Plot as Histogram");
    ASSERT_EQ(r.place, HistogramPlace::SameAxes);
    ASSERT_EQ(f.ax().series().size(), 2u);
    // Overlaid: the new one is see-through.
    EXPECT_FLOAT_EQ(static_cast<HistogramSeries*>(r.made[0])->fill_style().fill_alpha, 0.5f);
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax().series().size(), 1u);
    EXPECT_EQ(live_axes(f.fig()), 1u);
}

// A second histogram on the axes: both get the same bins, undo gives the first
// its own back.
TEST(PlotKindHistogramUndo, HistogramsOnOneAxesGetTheSameBins)
{
    Fixture f;
    auto&   first = f.ax().histogram(ramp(100, 0.1f), 7);
    first.label("first");
    f.ax().xlabel("first");
    Figure     other;
    auto&      line = other.subplot(1, 1, 1).line(ramp(100), ramp(100));
    const auto r    = plot_histograms(f.host,
                                   1,
                                   &f.ax(),
                                      {*snapshot_as(line, PlotKind::Histogram)},
                                   "second",
                                      {},
                                      {},
                                   "Plot as Histogram");
    ASSERT_EQ(r.made.size(), 1u);
    ASSERT_EQ(f.ax().series().size(), 2u);
    expect_equal_edges(f.ax(), 0.0, 99.0);
    EXPECT_EQ(f.ax().xlabel(), "");

    // The bins go along with a copy.
    const auto copy = SeriesClipboard::snapshot(*f.ax().series()[0]);
    EXPECT_EQ(edges_of(*SeriesClipboard::paste_to(*other.axes_mut()[0], copy)),
              edges_of(*f.ax().series()[0]));

    ASSERT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax().series().size(), 1u);
    EXPECT_EQ(dynamic_cast<const HistogramSeries&>(*f.ax().series()[0]).bins(), 7);
    expect_equal_edges(f.ax(), 0.0, 9.9);
    EXPECT_EQ(f.ax().xlabel(), "first");
    ASSERT_TRUE(f.undo.redo());
    expect_equal_edges(f.ax(), 0.0, 99.0);
}

TEST(PlotKindHistogramUndo, NoRoomOpensAFigureThatUndoCloses)
{
    Fixture f;
    // Subplots sharing one x axis: no room for an unrelated subplot.
    auto& line = f.ax().line(ramp(40), ramp(40));
    f.fig().subplot(2, 1, 2).line(ramp(3), ramp(3));
    f.fig().share_x(ShareAxes::All);
    int        opened = 0;
    const auto open   = [&](const std::function<void(FigureId)>& on_created)
    {
        ++opened;
        on_created(f.open());
    };
    const auto close = [&](FigureId id) { return f.close(id); };
    const auto r =
        plot_histograms(f.host, 1, &f.ax(), {hist_of(line)}, "v", open, close, "Plot as Histogram");
    ASSERT_EQ(r.place, HistogramPlace::NewFigure);
    ASSERT_EQ(r.made.size(), 1u);
    ASSERT_EQ(f.figures.size(), 2u);
    EXPECT_EQ(f.figures[2]->axes()[0]->series().size(), 1u);
    EXPECT_EQ(f.figures[2]->axes()[0]->ylabel(), "Count");

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.closed, 1);
    EXPECT_EQ(f.figures.size(), 1u);   // the figure it opened is gone

    ASSERT_TRUE(f.undo.redo());   // the same figure, the same histogram
    EXPECT_EQ(opened, 1);
    ASSERT_EQ(f.figures.size(), 2u);
    ASSERT_TRUE(f.figures.count(2));
    ASSERT_EQ(f.figures[2]->axes()[0]->series().size(), 1u);
    EXPECT_NE(dynamic_cast<HistogramSeries*>(f.figures[2]->axes()[0]->series()[0].get()), nullptr);

    // Something else was put in that figure since: undo keeps the figure.
    f.figures[2]->axes_mut()[0]->line(ramp(3), ramp(3));
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.closed, 1);
    ASSERT_TRUE(f.figures.count(2));
    EXPECT_EQ(f.figures[2]->axes()[0]->series().size(), 1u);   // only the line
    ASSERT_TRUE(f.undo.redo());
    EXPECT_EQ(opened, 1);   // back in the same figure
    EXPECT_EQ(f.figures[2]->axes()[0]->series().size(), 2u);
}

// ─── Targets ────────────────────────────────────────────────────────────────

TEST(PlotKindTargets, SelectionFirstElseTheOnlySeriesOfThePlot)
{
    Fixture f;
    auto&   a = f.ax().line(ramp(3), ramp(3));
    a.label("speed");
    auto t = resolve_plot_as_targets({}, &f.fig(), nullptr);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_FALSE(t.needs_selection());
    EXPECT_EQ(describe_plot_as_targets(t), "Applies to: speed (the only series)");
    f.ax().line(ramp(3), ramp(3));
    f.ax().histogram(ramp(10), 3);   // never a target
    t = resolve_plot_as_targets({}, &f.fig(), nullptr);
    EXPECT_EQ(t.targets.size(), 2u);
    EXPECT_TRUE(t.needs_selection());
    EXPECT_EQ(describe_plot_as_targets(t), "Applies to: nothing selected - click a series first");

    ui::SelectionContext sel;
    sel.select_series(&f.fig(), &f.ax(), 0, &a, 0);
    t = resolve_plot_as_targets(sel, &f.fig(), nullptr);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_TRUE(t.from_selection);
    EXPECT_EQ(t.targets[0].series, &a);
    EXPECT_EQ(describe_plot_as_targets(t), "Applies to: speed");
}

// ─── Save / load ────────────────────────────────────────────────────────────

TEST(PlotKindSerializer, ConvertedSeriesRoundTrip)
{
    Fixture f;
    auto&   s1 = f.ax().line(ramp(20), ramp(20, 0.5f));
    s1.label("pts");
    auto& s2 = f.ax().line(ramp(20), ramp(20, 2.0f));
    s2.label("bars");
    convert_series_now(f.ax(), s1, PlotKind::Scatter);
    convert_series_now(f.ax(), s2, PlotKind::Bar);
    Axes* hax = histogram_axes(f.fig(), &f.ax());
    ASSERT_NE(hax, nullptr);
    auto& src  = *f.ax().series()[0];
    auto  snap = snapshot_as(src, PlotKind::Histogram);
    ASSERT_TRUE(snap.has_value());
    auto* hist = dynamic_cast<HistogramSeries*>(SeriesClipboard::paste_to(*hax, *snap));
    ASSERT_NE(hist, nullptr);
    hist->bins(6);

    std::stringstream buf;
    ASSERT_TRUE(FigureSerializer::save(buf, f.fig()));
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(buf, loaded));
    ASSERT_EQ(loaded.axes().size(), 2u);
    const auto& top = loaded.axes()[0]->series();
    ASSERT_EQ(top.size(), 2u);
    auto* sc = dynamic_cast<ScatterSeries*>(top[0].get());
    auto* br = dynamic_cast<BarSeries*>(top[1].get());
    ASSERT_NE(sc, nullptr);
    ASSERT_NE(br, nullptr);
    EXPECT_EQ(sc->label(), "pts");
    EXPECT_EQ(br->label(), "bars");
    EXPECT_FLOAT_EQ(br->bar_width(), BAR_FILL_FRACTION);
    EXPECT_EQ(br->bar_heights(), ramp(20, 2.0f));
    ASSERT_EQ(loaded.axes()[1]->series().size(), 1u);
    auto* h2 = dynamic_cast<HistogramSeries*>(loaded.axes()[1]->series()[0].get());
    ASSERT_NE(h2, nullptr);
    EXPECT_EQ(h2->bins(), 6);
    EXPECT_EQ(h2->raw_values().size(), 20u);
}

// ─── Inspector: Bins and Bar Width are undoable edits ───────────────────────

TEST(PlotKindInspector, BinsAndBarWidthAreTrackedAndRestored)
{
    Fixture f;
    auto&   hist   = f.ax().histogram(ramp(100), 10);
    auto    before = ui::capture_series_style(hist);
    hist.bins(25);
    auto after = ui::capture_series_style(hist);
    EXPECT_EQ(ui::describe_series_change(before, after), "Histogram bins");
    ui::apply_series_style(hist, before);
    EXPECT_EQ(hist.bins(), 10);

    auto& bars = f.ax().bar(ramp(3), ramp(3));
    before     = ui::capture_series_style(bars);
    bars.bar_width(0.25f);
    EXPECT_EQ(ui::describe_series_change(before, ui::capture_series_style(bars)), "Bar width");
    ui::apply_series_style(bars, before);
    EXPECT_FLOAT_EQ(bars.bar_width(), 0.8f);
}

// ─── Command palette ────────────────────────────────────────────────────────

TEST(PlotKindPalette, ScatterBarHistFindThePlotAsCommands)
{
    CommandRegistry reg;
    for (PlotKind kind : ALL_PLOT_KINDS)
        reg.register_command(plot_as_command_id(kind), plot_as_command_label(kind), []() {});
    reg.register_command("view.toggle_status_bar", "Toggle Status Bar", []() {});
    reg.register_command("view.toggle_nav_rail", "Toggle Navigation Rail", []() {});
    auto first = [&](const char* query)
    {
        const auto hits = reg.search(query);
        return hits.empty() ? std::string() : hits.front().command->id;
    };
    EXPECT_EQ(first("scatter"), "plot.as_scatter");
    EXPECT_EQ(first("hist"), "plot.as_histogram");
    EXPECT_EQ(first("bar chart"), "plot.as_bar");
    bool bar_found = false;
    for (const auto& hit : reg.search("bar"))
        bar_found = bar_found || hit.command->id == "plot.as_bar";
    EXPECT_TRUE(bar_found);
}

// ─── CSV picker "Plot as" ───────────────────────────────────────────────────

namespace
{

std::shared_ptr<const CsvData> csv(const std::string& text)
{
    return std::make_shared<const CsvData>(parse_csv_text(text));
}

CsvPlotRequest request_for(const std::shared_ptr<const CsvData>& data,
                           std::vector<int>                      y_cols,
                           PlotKind                              kind,
                           CsvPlotLayout                         layout = CsvPlotLayout::SameAxes)
{
    CsvPlotRequest r;
    r.path   = "data.csv";
    r.data   = data;
    r.x_col  = 0;
    r.y_cols = std::move(y_cols);
    r.kind   = kind;
    r.layout = layout;
    return r;
}

}   // namespace

TEST(PlotKindCsv, ScatterPlotsEachColumnAgainstTheXColumn)
{
    const auto data = csv("u,v,w\n3,1,5\n1,2,6\n2,3,7\n");
    Figure     fig;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, request_for(data, {1, 2}, PlotKind::Scatter)), 2u);
    const auto& list = fig.axes()[0]->series();
    ASSERT_EQ(list.size(), 2u);
    auto* sc = dynamic_cast<ScatterSeries*>(list[0].get());
    ASSERT_NE(sc, nullptr);
    EXPECT_EQ(sc->label(), "v");
    EXPECT_FLOAT_EQ(sc->x_data()[0], 3.0f);   // file order, x from column u
    EXPECT_FLOAT_EQ(sc->y_data()[0], 1.0f);
    EXPECT_FALSE(sc->data_binding().empty());
}

TEST(PlotKindCsv, BarIsRefusedForLongFiles)
{
    std::string text = "t,y\n";
    for (size_t i = 0; i <= BAR_MAX_POINTS; ++i)
        text += std::to_string(i) + "," + std::to_string(i % 7) + "\n";
    CsvPickerModel m;
    m.reset(csv(text));
    m.set_x_col(0);
    if (!m.is_selected(1))
    {
        m.toggle(1);
    }
    EXPECT_TRUE(m.can_plot());
    m.set_kind(PlotKind::Bar);
    EXPECT_FALSE(m.can_plot());
    EXPECT_NE(m.blocked_reason().find("too many"), std::string::npos);
    m.set_kind(PlotKind::Histogram);
    EXPECT_TRUE(m.can_plot());
    EXPECT_EQ(m.make_request("f.csv", false).kind, PlotKind::Histogram);
    m.reset(csv(text));
    EXPECT_EQ(m.kind(), PlotKind::Line);   // a new file starts with lines
}

TEST(PlotKindCsv, BarsOnePerRow)
{
    const auto data = csv("t,y\n0,1\n2,4\n4,9\n");
    Figure     fig;
    plot_csv_selection(fig, nullptr, request_for(data, {1}, PlotKind::Bar));
    auto* bars = dynamic_cast<BarSeries*>(fig.axes()[0]->series()[0].get());
    ASSERT_NE(bars, nullptr);
    EXPECT_EQ(bars->bar_heights(), (std::vector<float>{1.0f, 4.0f, 9.0f}));
    EXPECT_FLOAT_EQ(bars->bar_width(), BAR_FILL_FRACTION * 2.0f);
}

TEST(PlotKindCsv, HistogramsOverlayOnPlainCountAxes)
{
    const auto data = csv("t,a,b\n0,1,2\n1,2,3\n2,2,4\n3,,5\n");
    Figure     fig;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, request_for(data, {1, 2}, PlotKind::Histogram)), 2u);
    ASSERT_EQ(fig.axes().size(), 1u);
    const Axes& ax = *fig.axes()[0];
    ASSERT_EQ(ax.series().size(), 2u);
    auto* a = dynamic_cast<HistogramSeries*>(ax.series()[0].get());
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->raw_values().size(), 3u);   // the empty cell is skipped
    EXPECT_FLOAT_EQ(a->fill_alpha(), 0.5f);
    EXPECT_EQ(ax.ylabel(), "Count");
    EXPECT_FALSE(ax.xaxis_datetime());
}

// Bars of different widths cannot be compared by their height.
TEST(PlotKindCsv, HistogramsInOnePlotHaveTheSameBins)
{
    std::string text = "t,north,south,far [m]\n";
    for (int i = 0; i < 200; ++i)
        text += std::to_string(i) + "," + std::to_string(10.0 + 0.01 * i) + ","
                + std::to_string(5.0 + 0.1 * i) + "," + std::to_string(20.0 + 1e-5 * i) + "\n";
    const auto data = csv(text);
    Figure     fig;
    plot_csv_selection(fig, nullptr, request_for(data, {1, 2, 3}, PlotKind::Histogram));
    ASSERT_EQ(fig.axes().size(), 1u);
    const Axes& ax = *fig.axes()[0];
    ASSERT_EQ(ax.series().size(), 3u);
    expect_equal_edges(ax, 5.0, 24.9);
    EXPECT_EQ(ax.xlabel(), "");   // not "north"
    EXPECT_LE(ax.x_limits().min, 5.0);
    EXPECT_GE(ax.x_limits().max, 24.9);

    // One column alone keeps its name and its own bins.
    Figure alone;
    plot_csv_selection(alone, nullptr, request_for(data, {1}, PlotKind::Histogram));
    EXPECT_EQ(alone.axes()[0]->xlabel(), "north");
    expect_equal_edges(*alone.axes()[0], 10.0, 11.99);
}

TEST(PlotKindCsv, HistogramSubplotsDoNotShareX)
{
    const auto data = csv("t,a,b\n0,1,200\n1,2,300\n2,2,400\n");
    Figure     fig;
    plot_csv_selection(fig,
                       nullptr,
                       request_for(data, {1, 2}, PlotKind::Histogram, CsvPlotLayout::Subplots));
    ASSERT_EQ(fig.axes().size(), 2u);
    EXPECT_EQ(fig.share_x(), ShareAxes::None);
    EXPECT_NE(dynamic_cast<HistogramSeries*>(fig.axes()[1]->series()[0].get()), nullptr);
}

TEST(PlotKindCsv, HistogramSubplotsTakeTheNextPaletteColour)
{
    const auto data = csv("t,a,b,c\n0,1,5,2\n1,2,4,3\n2,3,9,1\n");
    Figure     fig;
    plot_csv_selection(fig,
                       nullptr,
                       request_for(data, {1, 2, 3}, PlotKind::Histogram, CsvPlotLayout::Subplots));
    ASSERT_EQ(fig.axes().size(), 3u);
    for (size_t i = 0; i < 3; ++i)
    {
        ASSERT_EQ(fig.axes()[i]->series().size(), 1u);
        const Series& h = *fig.axes()[i]->series()[0];
        EXPECT_NE(dynamic_cast<const HistogramSeries*>(&h), nullptr);
        EXPECT_EQ(h.auto_color_index(), static_cast<int>(i));   // not all slot 0
    }
}

TEST(PlotKindConvert, HistogramOfASeriesKeepsItsColour)
{
    Fixture f;
    f.ax().line(ramp(5), ramp(5));
    auto& b = f.ax().line(ramp(5), ramp(5, 2.0f));
    ASSERT_EQ(b.auto_color_index(), 1);
    const auto r = plot_histograms(f.host,
                                   1,
                                   &f.ax(),
                                   {*snapshot_as(b, PlotKind::Histogram)},
                                   "b",
                                   {},
                                   {},
                                   "Plot as Histogram");
    ASSERT_EQ(r.made.size(), 1u);
    EXPECT_EQ(r.made[0]->auto_color_index(), 1);
}

TEST(PlotKindCsv, HistogramNextToOtherDataGoesBelow)
{
    const auto data = csv("t,a\n0,1\n1,2\n2,3\n");
    Figure     fig;
    plot_csv_selection(fig, nullptr, request_for(data, {1}, PlotKind::Line));
    plot_csv_selection(fig, nullptr, request_for(data, {1}, PlotKind::Histogram));
    ASSERT_EQ(fig.axes().size(), 2u);
    EXPECT_NE(dynamic_cast<LineSeries*>(fig.axes()[0]->series()[0].get()), nullptr);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_NE(dynamic_cast<HistogramSeries*>(fig.axes()[1]->series()[0].get()), nullptr);
}

// The picker's import as one undo step that also takes away the subplots and
// the figure a histogram import made (S2-38 follow-up).
TEST(PlotKindCsv, HistogramImportUndoRemovesItsSubplots)
{
    const auto data = csv("t,a,b\n0,1,5\n1,2,4\n2,3,9\n3,4,1\n");
    Fixture    f;
    plot_csv_selection(f.fig(), nullptr, request_for(data, {1}, PlotKind::Line));
    ASSERT_EQ(live_axes(f.fig()), 1u);

    plot_as_one_step(
        f.host,
        {},
        "Plot CSV columns",
        [&]()
        {
            plot_csv_selection(
                f.fig(),
                nullptr,
                request_for(data, {1, 2}, PlotKind::Histogram, CsvPlotLayout::Subplots));
        });
    ASSERT_EQ(live_axes(f.fig()), 3u);
    EXPECT_EQ(f.fig().grid_rows(), 3);
    EXPECT_EQ(f.undo.undo_count(), 1u);   // one step

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(live_axes(f.fig()), 1u);   // the layout is back
    EXPECT_EQ(f.fig().grid_rows(), 1);
    ASSERT_EQ(f.ax().series().size(), 1u);
    EXPECT_NE(dynamic_cast<LineSeries*>(f.ax().series()[0].get()), nullptr);

    ASSERT_TRUE(f.undo.redo());
    ASSERT_EQ(live_axes(f.fig()), 3u);
    EXPECT_EQ(f.fig().grid_rows(), 3);
    for (size_t i = 1; i < 3; ++i)
    {
        ASSERT_EQ(f.fig().axes()[i]->series().size(), 1u);
        EXPECT_NE(dynamic_cast<HistogramSeries*>(f.fig().axes()[i]->series()[0].get()), nullptr);
    }
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(live_axes(f.fig()), 1u);
}

TEST(PlotKindCsv, HistogramImportUndoClosesTheFigureItOpened)
{
    const auto data = csv("t,a\n0,1\n1,2\n2,3\n3,3\n");
    Fixture    f;
    // The window opens a figure for the import (no room in the active one).
    plot_as_one_step(
        f.host,
        [&](FigureId id) { return f.close(id); },
        "Plot CSV columns",
        [&]()
        {
            plot_csv_selection(*f.figures[f.open()],
                               nullptr,
                               request_for(data, {1}, PlotKind::Histogram));
        });
    ASSERT_EQ(f.figures.size(), 2u);
    ASSERT_TRUE(f.figures.count(2));
    const std::string xlabel = f.figures[2]->axes()[0]->xlabel();

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.closed, 1);
    EXPECT_EQ(f.figures.size(), 1u);
    EXPECT_EQ(f.ax().series().size(), 0u);

    ASSERT_TRUE(f.undo.redo());
    ASSERT_TRUE(f.figures.count(2));
    Axes* ax = f.figures[2]->axes()[0].get();
    ASSERT_NE(ax, nullptr);
    ASSERT_EQ(ax->series().size(), 1u);
    EXPECT_NE(dynamic_cast<HistogramSeries*>(ax->series()[0].get()), nullptr);
    EXPECT_EQ(ax->xlabel(), xlabel);
    EXPECT_EQ(ax->ylabel(), "Count");

    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.closed, 2);
    EXPECT_EQ(f.figures.size(), 1u);
}

// Undo back past the plot that opened the figure, then redo all of it.
TEST(PlotKindCsv, StepsAfterTheFirstPlotAreRedoneToo)
{
    const auto data = csv("t,a,b\n0,1,5\n1,2,4\n2,3,9\n");
    Fixture    f;
    plot_as_one_step(
        f.host,
        [&](FigureId id) { return f.close(id); },
        "Plot CSV columns",
        [&]() {
            plot_csv_selection(*f.figures[f.open()],
                               nullptr,
                               request_for(data, {1}, PlotKind::Line));
        });
    Figure* fig = f.figures.at(2).get();
    {
        const series_ops::AddedSeriesRecorder step(f.host, "Plot from Data panel");
        plot_csv_selection(*fig, nullptr, request_for(data, {2}, PlotKind::Line));
    }
    ASSERT_TRUE(edit(&f.undo,
                     *fig,
                     "Rename series",
                     [&]() { fig->axes()[0]->series()[0]->label("renamed"); }));
    fig->axes_mut()[0]->xlim(0.5, 1.5);
    ASSERT_EQ(f.undo.undo_count(), 3u);

    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(f.undo.undo());
    }
    ASSERT_EQ(f.figures.size(), 1u);
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(f.undo.redo());
    }

    ASSERT_TRUE(f.figures.count(2));
    const Axes& ax = *f.figures[2]->axes()[0];
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(ax.series()[0]->label(), "renamed");
    EXPECT_EQ(ax.series()[1]->label(), "b");
    EXPECT_EQ(ax.xlabel(), "t");
    EXPECT_EQ(ax.x_limits().min, 0.5);   // and the view it had
}

// ─── Data panel "Plot as" ───────────────────────────────────────────────────

namespace
{

class LineProvider final : public ui::data_sidebar::DataProvider
{
   public:
    std::string_view id() const override { return "lines"; }
    std::string_view title() const override { return "Lines"; }
    void             list_sources(std::vector<ui::data_sidebar::DataSource>& out) override
    {
        ui::data_sidebar::DataSource s;
        s.name = "file.csv";
        s.key  = 1;
        ui::data_sidebar::DataField fld;
        fld.name = "speed";
        fld.key  = 0;
        s.fields = {fld};
        out.push_back(s);
    }
    ui::data_sidebar::PlotResult plot_field(uint64_t,
                                            uint64_t,
                                            const ui::data_sidebar::PlotTarget& t) override
    {
        auto& line = t.axes->line(ramp(5), ramp(5, 3.0f));
        line.label("speed");
        return {true, "Plotted speed", &line};
    }
};

}   // namespace

TEST(PlotKindDataPanel, PlotAsConvertsTheNewLine)
{
    Fixture                            f;
    ui::data_sidebar::DataSidebarModel model;
    model.add_provider(std::make_unique<LineProvider>());
    model.set_target_provider([&f]() { return ui::data_sidebar::PlotTarget{&f.ax()}; });
    model.set_plot_as_converter(
        [](Axes* ax, Series* line, PlotKind kind, std::string* why) -> Series*
        {
            *why = plot_as_blocked_reason(*line, kind);
            return why->empty() ? convert_series_now(*ax, *line, kind) : nullptr;
        });
    model.refresh();
    size_t row = 0;
    for (size_t i = 0; i < model.rows().size(); ++i)
        if (model.rows()[i].kind == ui::data_sidebar::RowKind::Field)
            row = i;
    const auto r = model.plot_row_as(row, PlotKind::Bar);
    EXPECT_TRUE(r.ok);
    ASSERT_EQ(f.ax().series().size(), 1u);
    EXPECT_EQ(r.series, f.ax().series()[0].get());
    EXPECT_NE(dynamic_cast<BarSeries*>(r.series), nullptr);
    EXPECT_NE(r.message.find("as Bar"), std::string::npos);
    // A plain Plot is still a line.
    model.plot_row(row);
    EXPECT_NE(dynamic_cast<LineSeries*>(f.ax().series()[1].get()), nullptr);
}

// Points and lines are read from the file again, bars and histograms are not.
TEST(PlotKind, OnlyLinesAndPointsStayWithTheirFile)
{
    const std::string  uri = "csv://run.csv?x=t#v";
    std::vector<float> x   = {0.0f, 1.0f, 2.0f};
    Figure             fig;
    auto&              line = fig.subplot(1, 1, 1).line(x, x);
    line.set_data_binding(uri);
    EXPECT_EQ(snapshot_as(line, PlotKind::Scatter)->file_binding, uri);
    EXPECT_EQ(snapshot_as(line, PlotKind::Bar)->file_binding, "");
    EXPECT_EQ(snapshot_as(line, PlotKind::Histogram)->file_binding, "");
    line.set_computed_from("formula=y&of=1");
    EXPECT_EQ(snapshot_as(line, PlotKind::Scatter)->computed_from, "formula=y&of=1");
    EXPECT_EQ(snapshot_as(line, PlotKind::Bar)->computed_from, "");
    EXPECT_EQ(snapshot_as(line, PlotKind::Histogram)->computed_from, "");

    StateSeries               states;
    const std::vector<double> t{0.0, 1.0};
    states.set_data(t, std::vector<std::string>{"0", "1"}).set_data_binding(uri);
    EXPECT_EQ(snapshot_as(states, PlotKind::Line)->file_binding, uri);
}
