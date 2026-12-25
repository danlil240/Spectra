// Undo of inspector property edits (inspector_undo.hpp) and the linear / log
// scale action (axis_scale_actions.hpp).

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "ui/commands/axis_scale_actions.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/inspector_undo.hpp"

using namespace spectra;
using namespace spectra::ui;

namespace
{

std::vector<float> ramp(float from, int n)
{
    std::vector<float> v;
    for (int i = 0; i < n; ++i)
        v.push_back(from + static_cast<float>(i));
    return v;
}

}   // namespace

TEST(InspectorUndo, SeriesStyleIsOneNamedStep)
{
    Figure fig;
    auto&  ax   = fig.subplot(1, 1, 1);
    auto   x    = ramp(0.0f, 4);
    auto&  line = ax.line(x, x);
    line.label("a");

    UndoManager            undo;
    const SeriesStyleState before = capture_series_style(line);
    const float            old_w  = line.width();
    line.width(old_w + 3.0f);
    EXPECT_EQ(push_series_style_undo(&undo, fig, line, before, capture_series_style(line)),
              "Line width");
    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_EQ(undo.undo_description(), "Line width");

    EXPECT_TRUE(undo.undo());
    EXPECT_FLOAT_EQ(line.width(), old_w);
    EXPECT_TRUE(undo.redo());
    EXPECT_FLOAT_EQ(line.width(), old_w + 3.0f);
}

TEST(InspectorUndo, NothingPushedWithoutAChange)
{
    Figure fig;
    auto&  ax   = fig.subplot(1, 1, 1);
    auto   x    = ramp(0.0f, 4);
    auto&  line = ax.line(x, x);

    UndoManager undo;
    const auto  st = capture_series_style(line);
    EXPECT_TRUE(push_series_style_undo(&undo, fig, line, st, st).empty());
    EXPECT_EQ(undo.undo_count(), 0u);
}

TEST(InspectorUndo, SeveralFieldsGetAGenericName)
{
    Figure fig;
    auto&  ax   = fig.subplot(1, 1, 1);
    auto   x    = ramp(0.0f, 4);
    auto&  line = ax.line(x, x);

    const auto before = capture_series_style(line);
    line.width(7.0f);
    line.opacity(0.5f);
    EXPECT_EQ(describe_series_change(before, capture_series_style(line)), "Series style");
}

TEST(InspectorUndo, ColourUndoRestoresThePaletteSlot)
{
    Figure fig;
    auto&  ax   = fig.subplot(1, 1, 1);
    auto   x    = ramp(0.0f, 4);
    auto&  line = ax.line(x, x);
    ASSERT_TRUE(line.has_auto_color());
    const int slot = line.auto_color_index();

    UndoManager undo;
    const auto  before = capture_series_style(line);
    line.set_color(Color{1.0f, 0.0f, 0.0f, 1.0f});
    EXPECT_FALSE(line.has_auto_color());
    EXPECT_EQ(push_series_style_undo(&undo, fig, line, before, capture_series_style(line)),
              "Line colour");
    undo.undo();
    EXPECT_TRUE(line.has_auto_color());
    EXPECT_EQ(line.auto_color_index(), slot);
}

// The series can be removed while its edit is still in the undo history: the
// step must not touch the dead object.
TEST(InspectorUndo, StepIsANoOpOnceTheSeriesIsGone)
{
    Figure fig;
    auto&  ax   = fig.subplot(1, 1, 1);
    auto   x    = ramp(0.0f, 4);
    auto&  line = ax.line(x, x);

    UndoManager undo;
    const auto  before = capture_series_style(line);
    line.opacity(0.25f);
    push_series_style_undo(&undo, fig, line, before, capture_series_style(line));

    ax.clear_series();
    EXPECT_TRUE(undo.undo());   // resolves nothing, changes nothing, does not crash
    EXPECT_TRUE(ax.series().empty());
}

TEST(InspectorUndo, AxesTitleAndLabels)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("old");

    UndoManager undo;
    const auto  before = capture_axes_props(ax);
    ax.title("new");
    EXPECT_EQ(push_axes_props_undo(&undo, fig, ax, before, capture_axes_props(ax)), "Axes title");
    undo.undo();
    EXPECT_EQ(ax.get_title(), "old");
    undo.redo();
    EXPECT_EQ(ax.get_title(), "new");

    const auto before2 = capture_axes_props(ax);
    ax.xlabel("t [s]");
    ax.set_grid_enabled(!ax.grid_enabled());
    EXPECT_EQ(describe_axes_change(before2, capture_axes_props(ax)), "Axes properties");
}

TEST(InspectorUndo, HidingTheAxesIsANamedStep)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    UndoManager undo;
    const auto  before = capture_axes_props(ax);
    ax.show_axes(false);
    EXPECT_EQ(push_axes_props_undo(&undo, fig, ax, before, capture_axes_props(ax)), "Hide axes");
    undo.undo();
    EXPECT_TRUE(ax.axes_visible());
    undo.redo();
    EXPECT_FALSE(ax.axes_visible());
}

TEST(InspectorUndo, FigureLegendPosition)
{
    Figure fig;
    fig.subplot(1, 1, 1);

    UndoManager undo;
    const auto  before    = capture_figure_props(fig);
    fig.legend().position = LegendPosition::BottomLeft;
    EXPECT_EQ(push_figure_props_undo(&undo, fig, before, capture_figure_props(fig)),
              "Legend position");
    undo.undo();
    EXPECT_EQ(fig.legend().position, before.legend.position);
}

// The inspector names the figure of an open edit by Figure::instance_id():
// find_live_figure() matches the live list by that ID, never by address.
TEST(InspectorUndo, FindLiveFigureMatchesByInstanceId)
{
    Figure a;
    Figure b;
    Figure unlisted;   // alive, but not in the list below
    ASSERT_NE(a.instance_id(), 0u);
    ASSERT_NE(b.instance_id(), 0u);
    EXPECT_NE(a.instance_id(), b.instance_id());

    Figure*             listed[] = {&a, &b};
    const LiveFiguresFn live     = [&listed] { return std::vector<Figure*>(listed, listed + 2); };
    EXPECT_EQ(find_live_figure(live, a.instance_id()), &a);
    EXPECT_EQ(find_live_figure(live, b.instance_id()), &b);
    EXPECT_EQ(find_live_figure(live, unlisted.instance_id()), nullptr);
    EXPECT_EQ(find_live_figure(live, 0u), nullptr);
    EXPECT_EQ(find_live_figure(LiveFiguresFn{}, a.instance_id()), nullptr);
}

// ─── Linear / log scale ─────────────────────────────────────────────────────

TEST(AxisScaleAction, LogCountsHiddenPointsAndUndoes)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> y  = {-1.0f, 0.0f, 1.0f, 10.0f, 100.0f};
    ax.line(x, y);

    UndoManager undo;
    const auto  res = set_axis_scale(&undo, &fig, ax, false, ScaleType::Log10);
    EXPECT_TRUE(res.changed);
    EXPECT_EQ(res.non_positive, 2u);
    EXPECT_EQ(ax.yscale(), ScaleType::Log10);
    EXPECT_EQ(ax.xscale(), ScaleType::Linear);
    EXPECT_GT(ax.y_limits().min, 0.0);   // a log axis never reaches zero
    EXPECT_EQ(undo.undo_description(), "Y scale: Log");

    undo.undo();
    EXPECT_EQ(ax.yscale(), ScaleType::Linear);
    undo.redo();
    EXPECT_EQ(ax.yscale(), ScaleType::Log10);

    // x has one non-positive value (0)
    EXPECT_EQ(set_axis_scale(nullptr, &fig, ax, true, ScaleType::Log10).non_positive, 1u);
    EXPECT_EQ(non_positive_message(1, true), "1 point \xE2\x89\xA4 0 hidden on the log X axis");
    EXPECT_TRUE(non_positive_message(0, true).empty());
}

TEST(AxisScaleAction, SameScaleIsNotAnUndoStep)
{
    Figure      fig;
    auto&       ax = fig.subplot(1, 1, 1);
    UndoManager undo;
    EXPECT_FALSE(set_axis_scale(&undo, &fig, ax, true, ScaleType::Linear).changed);
    EXPECT_EQ(undo.undo_count(), 0u);
}

TEST(AxisScaleAction, HiddenSeriesAreNotCounted)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {1.0f, 2.0f};
    std::vector<float> y  = {-5.0f, -6.0f};
    ax.line(x, y).visible(false);
    EXPECT_EQ(count_non_positive(ax, false), 0u);
}
