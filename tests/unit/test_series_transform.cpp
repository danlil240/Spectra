#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <cctype>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <vector>

#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"
#include "math/data_transform.hpp"
#include "ui/commands/filter_transform.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_combine.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/transform_commands.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/input/selection_context.hpp"
#include "ui/settings/settings_store.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "computed_curves.hpp"
    #include "imgui.h"
    #include "imgui_internal.h"
    #include "ui/overlay/custom_transform_dialog.hpp"
    #include "ui/overlay/filter_dialog.hpp"
    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;

namespace
{

const std::string kDot = " \xC2\xB7 ";   // separator between name and suffix

std::vector<float> to_vec(std::span<const float> s)
{
    return {s.begin(), s.end()};
}

LineSeries& add_line(Axes& ax, const std::string& name, std::vector<float> x, std::vector<float> y)
{
    auto& s = ax.line(x, y);
    s.label(name);
    return s;
}

// Two plots: top has "speed" (y = 2x) and "accel" (y = x^2), bottom has "temp".
struct TwoPlots
{
    Figure      fig;
    Axes*       top    = nullptr;
    Axes*       bottom = nullptr;
    LineSeries* speed  = nullptr;
    LineSeries* accel  = nullptr;
    LineSeries* temp   = nullptr;

    TwoPlots()
    {
        top    = &fig.subplot(2, 1, 1);
        bottom = &fig.subplot(2, 1, 2);
        speed  = &add_line(*top, "speed", {0, 1, 2, 3}, {0, 2, 4, 6});
        accel  = &add_line(*top, "accel", {0, 1, 2, 3}, {0, 1, 4, 9});
        temp   = &add_line(*bottom, "temp", {0, 1, 2, 3}, {5, 5, 6, 6});
        top->ylabel("Speed (m/s)");
    }
};

SeriesTransformHooks hooks_for(Figure& fig)
{
    SeriesTransformHooks hooks;
    hooks.figure_of = [&fig](Axes*) -> Figure* { return &fig; };
    return hooks;
}

std::vector<float> y_of(const Series& s)
{
    const auto* l = dynamic_cast<const LineSeries*>(&s);
    return l ? to_vec(l->y_data()) : std::vector<float>{};
}

SeriesTransformSpec registry_spec(const std::string& name)
{
    SeriesTransformSpec spec;
    EXPECT_TRUE(make_registry_transform_spec(name, spec));
    return spec;
}

}   // namespace

// ─── Targeting ──────────────────────────────────────────────────────────────

TEST(SeriesTransformTargets, SelectionWins)
{
    TwoPlots             p;
    ui::SelectionContext sel;
    sel.select_series(&p.fig, p.top, 0, p.accel, 1);

    auto t = resolve_transform_targets(sel, &p.fig, p.bottom);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_TRUE(t.from_selection);
    EXPECT_EQ(t.targets[0].series, p.accel);
    EXPECT_EQ(t.targets[0].axes, p.top);
    EXPECT_EQ(describe_transform_targets(t), "Applies to: 1 selected series");

    sel.add_series(&p.fig, p.bottom, p.bottom, 1, p.temp, 0);
    t = resolve_transform_targets(sel, &p.fig, nullptr);
    EXPECT_EQ(t.targets.size(), 2u);
    EXPECT_EQ(describe_transform_targets(t), "Applies to: 2 selected series");
}

TEST(SeriesTransformTargets, NoSelectionUsesVisibleSeriesOfActiveAxesOnly)
{
    TwoPlots p;
    p.accel->visible(false);
    ui::SelectionContext sel;

    auto t = resolve_transform_targets(sel, &p.fig, p.top);
    ASSERT_EQ(t.targets.size(), 1u);   // accel hidden, bottom plot untouched
    EXPECT_FALSE(t.from_selection);
    EXPECT_EQ(t.targets[0].series, p.speed);
    EXPECT_FALSE(t.needs_selection());
    EXPECT_EQ(describe_transform_targets(t), "Applies to: the only series in current plot");

    p.bottom->title("Pressure");
    t = resolve_transform_targets(sel, &p.fig, p.bottom);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_EQ(t.targets[0].series, p.temp);
    EXPECT_EQ(t.plot, p.bottom);
    EXPECT_EQ(describe_transform_targets(t),
              "Applies to: the only series in current plot (Pressure)");
}

// S2-08: with nothing selected and several series in the plot, the menu does
// not apply to all of them; it asks for a selection.
TEST(SeriesTransformTargets, SeveralSeriesWithoutSelectionNeedASelection)
{
    TwoPlots             p;
    ui::SelectionContext sel;
    auto                 t = resolve_transform_targets(sel, &p.fig, p.top);
    EXPECT_EQ(t.targets.size(), 2u);
    EXPECT_TRUE(t.needs_selection());
    EXPECT_EQ(describe_transform_targets(t), "Applies to: nothing selected - click a series first");

    sel.add_series(&p.fig, p.top, p.top, 0, p.speed, 0);
    sel.add_series(&p.fig, p.top, p.top, 0, p.accel, 1);
    t = resolve_transform_targets(sel, &p.fig, p.top);
    EXPECT_FALSE(t.needs_selection());   // both selected on purpose
    EXPECT_EQ(t.targets.size(), 2u);
}

// S5-18: PX4 flight-mode / event markers (reference lines) and empty series
// are never transformed, selected or not.
TEST(SeriesTransformTargets, ReferenceLinesAndEmptySeriesAreSkipped)
{
    TwoPlots p;
    auto&    marker = p.bottom->vline(1.5, "--");
    marker.label("Armed");
    marker.set_reference_line(true);
    auto& empty = p.bottom->line();
    empty.label("Altitude");

    ui::SelectionContext sel;
    auto                 t = resolve_transform_targets(sel, &p.fig, p.bottom);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_EQ(t.targets[0].series, p.temp);
    EXPECT_FALSE(t.needs_selection());

    sel.select_series(&p.fig, p.bottom, 1, &marker, 1);
    t = resolve_transform_targets(sel, &p.fig, p.bottom);
    ASSERT_EQ(t.targets.size(), 1u);   // the marker is no target: falls back to the plot
    EXPECT_FALSE(t.from_selection);
    EXPECT_EQ(t.targets[0].series, p.temp);
}

// A series on the right Y axis is a target like the others: with it selected
// the menu took the only series of the left axis instead.
TEST(SeriesTransformTargets, ASeriesOnTheRightYAxisIsATarget)
{
    TwoPlots p;
    Axes&    right = p.bottom->twinx();
    auto&    volts = add_line(right, "volts", {0, 1, 2, 3}, {12, 12, 11, 11});

    ui::SelectionContext sel;
    sel.select_series(&p.fig, &right, 1, &volts, 0);
    auto t = resolve_transform_targets(sel, &p.fig, p.bottom);
    EXPECT_TRUE(t.from_selection);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_EQ(t.targets[0].series, &volts);
    EXPECT_EQ(t.targets[0].axes, &right);

    // Nothing selected: the plot has two series, one on each side.
    sel.clear();
    t = resolve_transform_targets(sel, &p.fig, p.bottom);
    EXPECT_EQ(t.targets.size(), 2u);
    EXPECT_TRUE(t.needs_selection());
}

// The copy goes next to its source on the right axis, in a colour that no
// series of the plot has, on either side.
TEST(SeriesTransformApply, ACopyOnTheRightYAxisHasItsOwnColour)
{
    TwoPlots p;
    Axes&    right = p.top->twinx();
    auto&    volts = add_line(right, "volts", {0, 1, 2, 3}, {12, 12, 11, 11});

    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    SeriesTransformHooks hooks;
    hooks.figure_of = [&](Axes*) -> Figure* { return &p.fig; };
    const auto r    = apply_series_transform({{&right, &volts}},
                                          registry_spec("Negate"),
                                          SeriesTransformMode::Copy,
                                          &undo,
                                          hooks);
    ASSERT_EQ(right.series().size(), 2u);
    ASSERT_EQ(r.created.size(), 1u);
    for (const Axes* ax : {p.top, &right})
        for (const auto& s : ax->series())
            if (s.get() != r.created[0])
            {
                EXPECT_NE(s->auto_color_index(), r.created[0]->auto_color_index()) << s->label();
            }
    // A copy of a left series does not take a colour of the right ones.
    const auto l = apply_series_transform({{p.top, p.speed}},
                                          registry_spec("Negate"),
                                          SeriesTransformMode::Copy,
                                          &undo,
                                          hooks);
    ASSERT_EQ(l.created.size(), 1u);
    for (const auto& s : right.series())
        EXPECT_NE(s->auto_color_index(), l.created[0]->auto_color_index()) << s->label();

    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(right.series().size(), 1u);
    EXPECT_EQ(p.top->series().size(), 2u);
}

TEST(SeriesTransformTargets, FallsBackToFirstAxesAndIgnoresForeignSelection)
{
    TwoPlots             p;
    TwoPlots             other;
    ui::SelectionContext sel;
    sel.select_series(&other.fig, other.top, 0, other.speed, 0);

    // Selection of another figure and an active axes of another figure are ignored.
    auto t = resolve_transform_targets(sel, &p.fig, other.bottom);
    EXPECT_FALSE(t.from_selection);
    ASSERT_EQ(t.targets.size(), 2u);
    EXPECT_EQ(t.targets[0].axes, p.top);

    // A selected axes is the current plot.
    sel.select_axes(&p.fig, p.bottom, 1);
    t = resolve_transform_targets(sel, &p.fig, p.top);
    ASSERT_EQ(t.targets.size(), 1u);
    EXPECT_EQ(t.targets[0].series, p.temp);

    EXPECT_TRUE(resolve_transform_targets(sel, nullptr, nullptr).targets.empty());
}

// ─── Copy vs overwrite ──────────────────────────────────────────────────────

TEST(SeriesTransformApply, CopyAddsSeriesNextToSourceAndKeepsSource)
{
    TwoPlots  p;
    const int slot = p.speed->auto_color_index();
    auto      r    = apply_series_transform({{p.top, p.speed}},
                                    registry_spec("Derivative"),
                                    SeriesTransformMode::Copy,
                                    nullptr);
    EXPECT_EQ(r.applied, 1u);
    ASSERT_EQ(r.created.size(), 1u);

    ASSERT_EQ(p.top->series().size(), 3u);
    EXPECT_EQ(p.top->series()[0].get(), p.speed);
    auto* copy = dynamic_cast<LineSeries*>(p.top->series()[1].get());
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy, r.created[0]);
    EXPECT_EQ(p.top->series()[2].get(), p.accel);

    EXPECT_EQ(copy->label(), "speed" + kDot + "d/dt");
    // S5-04: a palette colour no series of the plot has, and dashed.
    EXPECT_NE(copy->auto_color_index(), slot);
    EXPECT_NE(copy->auto_color_index(), p.accel->auto_color_index());
    EXPECT_GE(copy->auto_color_index(), 0);
    EXPECT_EQ(copy->line_style(), LineStyle::Dashed);
    for (float v : copy->y_data())
        EXPECT_FLOAT_EQ(v, 2.0f);

    // Source untouched; copy mode never changes the y label.
    EXPECT_EQ(p.speed->label(), "speed");
    EXPECT_EQ(to_vec(p.speed->y_data()), (std::vector<float>{0, 2, 4, 6}));
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)");
    EXPECT_TRUE(r.relabeled.empty());
}

TEST(SeriesTransformApply, OverwriteReplacesDataAndRenames)
{
    TwoPlots p;
    auto     r = apply_series_transform({{p.top, p.accel}},
                                    registry_spec("Negate"),
                                    SeriesTransformMode::Overwrite,
                                    nullptr);
    EXPECT_EQ(r.applied, 1u);
    EXPECT_TRUE(r.created.empty());
    ASSERT_EQ(p.top->series().size(), 2u);
    EXPECT_EQ(p.accel->label(), "accel" + kDot + "neg");
    EXPECT_EQ(to_vec(p.accel->y_data()), (std::vector<float>{0, -1, -4, -9}));
    EXPECT_EQ(to_vec(p.speed->y_data()), (std::vector<float>{0, 2, 4, 6}));
}

TEST(SeriesTransformApply, UnnamedSeriesGetsPositionalName)
{
    EXPECT_EQ(transformed_series_name("", "FFT", 2), "series 3" + kDot + "FFT");
    EXPECT_EQ(transformed_series_name("speed", "d/dt", 0), "speed" + kDot + "d/dt");

    // A formula of y names the result with the source in the place of y.
    const auto named = [](const std::string& name, const std::string& formula)
    { return transformed_series_name(name, "S", 0, formula); };
    EXPECT_EQ(named("a", "y * -3"), "a * -3");
    EXPECT_EQ(named("a * -3", "y + 10.5"), "a * -3 + 10.5");
    EXPECT_EQ(named("a + 10.5", "y * 2"), "(a + 10.5) * 2");
    EXPECT_EQ(named("a" + kDot + "neg", "y * 2"), "(a" + kDot + "neg) * 2");
    EXPECT_EQ(named("a - b", "2 * y"), "2 * (a - b)");
    EXPECT_EQ(named("a - b", "lowpass(y, 5)"), "lowpass(a - b, 5)");
    EXPECT_EQ(named("Temp [degC]", "y * 1.8 + 32"), "Temp [degC] * 1.8 + 32");
    EXPECT_EQ(named("", "y * 2"), "series 1 * 2");
    // No single y to replace, or too long: the formula's own name as before.
    EXPECT_EQ(named("a", "y * y"), "a" + kDot + "S");
    EXPECT_EQ(named("a", "s0_y * 2"), "a" + kDot + "S");
    EXPECT_EQ(named("a", "clamp(y, -1.23456789, 1.23456789) * 1000000"), "a" + kDot + "S");

    // A long chain keeps its source and its last step.
    std::string chain = "a * -3 + 10.5";
    for (const char* step : {"Clamp [5, 5]", "neg", "|y|", "d/dt"})
        chain = transformed_series_name(chain, step, 0);
    EXPECT_EQ(chain, "a * -3 + 10.5" + kDot + "\xE2\x80\xA6" + kDot + "d/dt");
    // The user's own long name is not cut.
    const std::string own(60, 'x');
    EXPECT_EQ(transformed_series_name(own, "neg", 0), own + kDot + "neg");
    EXPECT_EQ(transform_suffix("Derivative"), "d/dt");
    EXPECT_EQ(transform_suffix("my_custom"), "my_custom");
}

TEST(SeriesTransformApply, ALongFormulaIsAShortName)
{
    const std::string dots = "\xE2\x80\xA6";
    EXPECT_EQ(short_formula_name("speed - accel"), "speed - accel");
    EXPECT_EQ(short_formula_name(std::string(32, 'a')), std::string(32, 'a'));
    EXPECT_EQ(short_formula_name(std::string(33, 'a')), std::string(31, 'a') + dots);
    EXPECT_EQ(short_formula_name("speed - accel", 7), "speed" + dots) << "no space before it";

    // Characters are counted, and none is cut.
    std::string degrees;
    for (int i = 0; i < 32; ++i)
        degrees += "\xC2\xB0";
    EXPECT_EQ(short_formula_name(degrees), degrees);
    EXPECT_EQ(short_formula_name(degrees + "C"), degrees.substr(0, 62) + dots);
}

TEST(SeriesTransformApply, ACopyCanGoIntoAnotherPlot)
{
    TwoPlots    p;
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    p.top->xlim(10.0, 20.0);   // the source is not in this view
    p.top->ylim(0.0, 1.0);
    SeriesTransformSpec spec = registry_spec("Negate");
    spec.put_in              = p.bottom;
    const auto result        = apply_series_transform({{p.top, p.accel}, {p.bottom, p.temp}},
                                               spec,
                                               SeriesTransformMode::Copy,
                                               &undo,
                                               hooks_for(p.fig));
    EXPECT_EQ(result.applied, 2u);
    EXPECT_EQ(p.top->series().size(), 2u);
    ASSERT_EQ(p.bottom->series().size(), 3u);
    EXPECT_EQ(p.bottom->series()[1]->label(), "temp" + kDot + "neg") << "beside its source";
    EXPECT_EQ(p.bottom->series()[2]->label(), "accel" + kDot + "neg");
    EXPECT_EQ(y_of(*p.bottom->series()[2]), (std::vector<float>{0, -1, -4, -9}));
    EXPECT_NE(p.bottom->series()[2]->auto_color_index(), p.temp->auto_color_index());

    // The plot that gets it shows it; the source's keeps its view.
    EXPECT_LE(p.bottom->y_limits().min, -9.0);
    EXPECT_EQ(p.top->x_limits().min, 10.0);
    EXPECT_EQ(p.top->y_limits().max, 1.0);
    EXPECT_EQ(result.rescaled, std::vector<Axes*>{p.bottom});

    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(p.bottom->series().size(), 1u);
    EXPECT_GT(p.bottom->y_limits().min, 0.0);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.bottom->series().size(), 3u);
    EXPECT_LE(p.bottom->y_limits().min, -9.0);
}

TEST(SeriesTransformApply, AnEmptyPlotShowsTheCopyItGets)
{
    Figure fig;
    Axes&  from = fig.subplot(2, 1, 1);
    Axes&  to   = fig.subplot(2, 1, 2);
    auto&  s    = add_line(from, "a", {100, 200}, {1000, 3000});

    SeriesTransformSpec spec = registry_spec("Negate");
    spec.put_in              = &to;
    apply_series_transform({{&from, &s}}, spec, SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(to.series().size(), 1u);
    EXPECT_LE(to.x_limits().min, 100.0);
    EXPECT_GE(to.x_limits().max, 200.0);
    EXPECT_LE(to.y_limits().min, -3000.0);
    EXPECT_LT(to.y_limits().max, 0.0);
}

// An empty plot that is linked in x with others shows what they show: only its y is fitted.
TEST(SeriesTransformApply, AnEmptyLinkedPlotKeepsTheZoom)
{
    Figure fig;
    Axes&  from = fig.subplot(2, 1, 1);
    Axes&  to   = fig.subplot(2, 1, 2);
    auto&  s    = add_line(from, "a", {100, 125, 200}, {1000, 2000, 3000});
    to.sharex(from);
    from.xlim(120.0, 150.0);

    SeriesTransformSpec spec = registry_spec("Negate");
    spec.put_in              = &to;
    apply_series_transform({{&from, &s}}, spec, SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(to.series().size(), 1u);
    for (const Axes* axes : {&from, &to})
    {
        EXPECT_DOUBLE_EQ(axes->x_limits().min, 120.0);
        EXPECT_DOUBLE_EQ(axes->x_limits().max, 150.0);
    }
    EXPECT_LE(to.y_limits().min, -2000.0);
    EXPECT_GE(to.y_limits().max, -2000.0);
}

TEST(SeriesTransformApply, YLabelSuffixOnlyWhenWholeAxesOverwritten)
{
    TwoPlots p;
    // Only one of two series: label stays.
    apply_series_transform({{p.top, p.speed}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Overwrite,
                           nullptr);
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)");

    // Unit-preserving transform on the whole axes: label stays.
    apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                           registry_spec("Negate"),
                           SeriesTransformMode::Overwrite,
                           nullptr);
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)");

    // Unit-changing transform on the whole axes: suffix added.
    auto r = apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                                    registry_spec("Derivative"),
                                    SeriesTransformMode::Overwrite,
                                    nullptr);
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)" + kDot + "d/dt");
    ASSERT_EQ(r.relabeled.size(), 1u);
}

TEST(SeriesTransformApply, UsesLogicalYWithOffset)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = add_line(ax, "p", {0, 1}, {0, 90});
    s.y_offset(10.0);   // logical y = {10, 100}
    apply_series_transform({{&ax, &s}},
                           registry_spec("Log10"),
                           SeriesTransformMode::Overwrite,
                           nullptr);
    EXPECT_DOUBLE_EQ(s.y_offset(), 0.0);
    ASSERT_EQ(s.y_data().size(), 2u);
    EXPECT_NEAR(s.y_data()[0], 1.0f, 1e-5);
    EXPECT_NEAR(s.y_data()[1], 2.0f, 1e-5);
}

// Steps of 0.01 Pa on 101325 Pa: as floats they came out as stairs of 0.0078.
TEST(SeriesTransformApply, SmallChangesOfALargeValueKeepTheirShape)
{
    std::vector<double> t;
    std::vector<double> p;
    for (int i = 0; i < 100; ++i)
    {
        t.push_back(i);
        p.push_back(101325.0 + 0.001 * i);
    }
    const auto run = [&](const char* name)
    {
        Figure      fig;
        auto&       ax = fig.subplot(1, 1, 1);
        LineSeries& s  = ax.line(std::span<const double>(t), std::span<const double>(p));
        apply_series_transform({{&ax, &s}},
                               registry_spec(name),
                               SeriesTransformMode::Copy,
                               nullptr);
        std::vector<double> out;
        const auto*         made = dynamic_cast<const LineSeries*>(ax.series().back().get());
        for (size_t i = 0; made && i < made->point_count(); ++i)
            out.push_back(made->y_offset() + made->y_at(i));
        return out;
    };
    const auto slope = run("Derivative");
    ASSERT_GE(slope.size(), 99u);
    for (double v : slope)
        EXPECT_NEAR(v, 0.001, 1e-6);
    const auto unit = run("Normalize");
    ASSERT_EQ(unit.size(), 100u);
    const auto negated = run("Negate");
    ASSERT_EQ(negated.size(), 100u);
    for (size_t i = 0; i < 100; ++i)
    {
        EXPECT_NEAR(unit[i], static_cast<double>(i) / 99.0, 1e-5);
        EXPECT_NEAR(negated[i], -p[i], 1e-7);
    }
}

// S5-22: Log10 of values <= 0 leaves gaps at their own x and says how many.
TEST(SeriesTransformApply, Log10CountsTheGapsItLeaves)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = add_line(ax, "sig", {0, 1, 2, 3}, {-1, 0, 1, 10});
    auto   r  = apply_series_transform({{&ax, &s}},
                                    registry_spec("Log10"),
                                    SeriesTransformMode::Copy,
                                    nullptr);
    ASSERT_EQ(r.created.size(), 1u);
    const auto* copy = dynamic_cast<const LineSeries*>(r.created.front());
    ASSERT_NE(copy, nullptr);
    ASSERT_EQ(copy->y_data().size(), 4u);
    EXPECT_TRUE(std::isnan(copy->y_data()[0]));
    EXPECT_TRUE(std::isnan(copy->y_data()[1]));
    EXPECT_NEAR(copy->y_data()[3], 1.0f, 1e-6f);
    EXPECT_EQ(r.gaps, 2u);
    EXPECT_EQ(r.samples, 4u);
    EXPECT_EQ(transform_gaps_message(r, "Log10"),
              "2 of 4 samples (values <= 0) have no value and are left as gaps");

    // Nothing lost: no message.
    r = apply_series_transform({{&ax, &s}},
                               registry_spec("Abs"),
                               SeriesTransformMode::Copy,
                               nullptr);
    EXPECT_EQ(r.gaps, 0u);
    EXPECT_TRUE(transform_gaps_message(r, "Abs").empty());
}

TEST(SeriesTransformApply, AutoscalesOnlyWhenRangeChangesALot)
{
    TwoPlots p;
    p.top->xlim(0.0, 3.0);
    p.top->ylim(-1.0, 10.0);

    // Normalize keeps data inside the view but shrinks it to < 1/4: fit.
    auto r = apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                                    registry_spec("Normalize"),
                                    SeriesTransformMode::Overwrite,
                                    nullptr);
    ASSERT_EQ(r.rescaled.size(), 1u);

    // Small change inside the current view: no fit, the user's zoom stays.
    p.bottom->xlim(0.0, 3.0);
    p.bottom->ylim(4.0, 7.0);
    r = apply_series_transform({{p.bottom, p.temp}},
                               registry_spec("Abs"),
                               SeriesTransformMode::Overwrite,
                               nullptr);
    EXPECT_TRUE(r.rescaled.empty());
    EXPECT_DOUBLE_EQ(p.bottom->y_limits().max, 7.0);
}

// While zoomed in, the samples outside the view are no reason to leave it.
TEST(SeriesTransformApply, AZoomedViewStaysWhereItIs)
{
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(1000);
    std::vector<float> y(1000);
    std::vector<float> small(1000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i]     = 0.01f * static_cast<float>(i);
        y[i]     = std::sin(x[i]);
        small[i] = 0.01f * y[i];
    }
    auto& s = add_line(ax, "b", x, y);
    ax.xlim(1.0, 2.0);
    ax.ylim(0.5, 1.1);

    // |b| is b here: the view shows it as it is.
    auto r = apply_series_transform({{&ax, &s}},
                                    registry_spec("Abs"),
                                    SeriesTransformMode::Copy,
                                    nullptr);
    EXPECT_TRUE(r.rescaled.empty());
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 0.5);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 1.1);

    // -b is below the view: y shows it too, x stays.
    r = apply_series_transform({{&ax, &s}},
                               registry_spec("Negate"),
                               SeriesTransformMode::Copy,
                               nullptr);
    EXPECT_EQ(r.rescaled.size(), 1u);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.0);
    EXPECT_LT(ax.y_limits().min, -1.0);
    EXPECT_GT(ax.y_limits().max, 1.0);

    // A line that was as flat before keeps the view of the others.
    auto& flat = add_line(ax, "small", x, small);
    ax.ylim(-1.0, 1.0);
    r = apply_series_transform({{&ax, &flat}},
                               registry_spec("Abs"),
                               SeriesTransformMode::Copy,
                               nullptr);
    EXPECT_TRUE(r.rescaled.empty());
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 1.0);
}

// ─── Undo / redo ────────────────────────────────────────────────────────────

TEST(SeriesTransformUndo, OverwriteUndoRestoresDataNamesLabelAndView)
{
    TwoPlots    p;
    UndoManager undo;
    p.top->xlim(0.0, 3.0);
    p.top->ylim(-1.0, 10.0);

    apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Overwrite,
                           &undo);
    ASSERT_EQ(undo.undo_count(), 1u);   // one action for the whole apply
    EXPECT_EQ(undo.undo_description(), "Transform: Derivative");
    EXPECT_EQ(p.speed->y_data().size(), 3u);

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(to_vec(p.speed->x_data()), (std::vector<float>{0, 1, 2, 3}));
    EXPECT_EQ(to_vec(p.speed->y_data()), (std::vector<float>{0, 2, 4, 6}));
    EXPECT_EQ(to_vec(p.accel->y_data()), (std::vector<float>{0, 1, 4, 9}));
    EXPECT_EQ(p.speed->label(), "speed");
    EXPECT_EQ(p.accel->label(), "accel");
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)");
    EXPECT_DOUBLE_EQ(p.top->y_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(p.top->y_limits().max, 10.0);

    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(p.speed->label(), "speed" + kDot + "d/dt");
    EXPECT_EQ(p.speed->y_data().size(), 3u);
    for (float v : p.speed->y_data())
        EXPECT_FLOAT_EQ(v, 2.0f);
    EXPECT_EQ(p.top->ylabel(), "Speed (m/s)" + kDot + "d/dt");
}

TEST(SeriesTransformUndo, CopyUndoRemovesCopiesAndRedoRecreatesThem)
{
    TwoPlots    p;
    UndoManager undo;
    apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Copy,
                           &undo);
    ASSERT_EQ(p.top->series().size(), 4u);
    EXPECT_EQ(p.top->series()[1]->label(), "speed" + kDot + "d/dt");
    EXPECT_EQ(p.top->series()[3]->label(), "accel" + kDot + "d/dt");
    ASSERT_EQ(undo.undo_count(), 1u);

    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(p.top->series().size(), 2u);
    EXPECT_EQ(p.top->series()[0].get(), p.speed);
    EXPECT_EQ(p.top->series()[1].get(), p.accel);
    EXPECT_EQ(to_vec(p.speed->y_data()), (std::vector<float>{0, 2, 4, 6}));

    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.top->series().size(), 4u);
    EXPECT_EQ(p.top->series()[1]->label(), "speed" + kDot + "d/dt");
    EXPECT_EQ(p.top->series()[3]->label(), "accel" + kDot + "d/dt");

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.top->series().size(), 2u);
}

// The by-ops path the app uses: the figure is named by hooks.figure_of, the
// step holds node IDs (OpsUndo), no pointers.

TEST(SeriesTransformUndo, OverwriteByNodeIdUndoesAndRedoes)
{
    TwoPlots    p;
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    SeriesTransformHooks hooks;
    hooks.figure_of = [&](Axes*) -> Figure* { return &p.fig; };
    p.top->xlim(0.0, 3.0);
    p.top->ylim(-1.0, 10.0);

    apply_series_transform({{p.top, p.speed}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Overwrite,
                           &undo,
                           hooks);
    ASSERT_EQ(undo.undo_count(), 1u);   // one step by node ID

    ASSERT_TRUE(undo.undo());
    // Undo restores the samples in place (OverwriteUndoesAndRedoesInPlace
    // checks the object); found by index here.
    ASSERT_EQ(p.top->series().size(), 2u);
    const auto* speed = dynamic_cast<const LineSeries*>(p.top->series()[0].get());
    ASSERT_NE(speed, nullptr);
    EXPECT_EQ(speed->label(), "speed");
    EXPECT_EQ(to_vec(speed->x_data()), (std::vector<float>{0, 1, 2, 3}));
    EXPECT_EQ(to_vec(speed->y_data()), (std::vector<float>{0, 2, 4, 6}));
    const auto* accel = dynamic_cast<const LineSeries*>(p.top->series()[1].get());
    ASSERT_NE(accel, nullptr);
    EXPECT_EQ(to_vec(accel->y_data()), (std::vector<float>{0, 1, 4, 9}));

    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.top->series().size(), 2u);
    const auto* speed2 = dynamic_cast<const LineSeries*>(p.top->series()[0].get());
    ASSERT_NE(speed2, nullptr);
    EXPECT_EQ(speed2->label(), "speed" + kDot + "d/dt");
    ASSERT_EQ(speed2->y_data().size(), 3u);
    for (float v : speed2->y_data())
        EXPECT_FLOAT_EQ(v, 2.0f);
}

// B2: an overwrite's undo step restores the samples in place: the series
// keeps its object (same pointer) and node ID through undo and redo.
TEST(SeriesTransformUndo, OverwriteUndoesAndRedoesInPlace)
{
    TwoPlots    p;
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    SeriesTransformHooks hooks;
    hooks.figure_of = [&](Axes*) -> Figure* { return &p.fig; };

    LineSeries* const src = p.speed;
    const auto        x0  = to_vec(src->x_data());
    const auto        y0  = to_vec(src->y_data());
    const auto        n0  = src->x_data().size();

    apply_series_transform({{p.top, src}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Overwrite,
                           &undo,
                           hooks);
    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_EQ(p.top->series().size(), 2u);      // overwrite: no series made
    ASSERT_EQ(p.top->series()[0].get(), src);   // still its own object
    const auto x1 = to_vec(src->x_data());
    const auto y1 = to_vec(src->y_data());
    EXPECT_NE(y1, y0);               // the transform changed y
    ASSERT_NE(src->node_id(), 0u);   // named by the edit
    const auto id = src->node_id();

    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(p.top->series().size(), 2u);
    ASSERT_EQ(p.top->series()[0].get(), src);   // same pointer, not made again
    EXPECT_EQ(src->node_id(), id);
    EXPECT_EQ(to_vec(src->x_data()), x0);
    EXPECT_EQ(to_vec(src->y_data()), y0);
    EXPECT_EQ(src->y_data().size(), n0);

    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.top->series().size(), 2u);
    ASSERT_EQ(p.top->series()[0].get(), src);
    EXPECT_EQ(src->node_id(), id);
    EXPECT_EQ(to_vec(src->x_data()), x1);
    EXPECT_EQ(to_vec(src->y_data()), y1);
}

TEST(SeriesTransformUndo, CopyByNodeIdUndoesAndRedoes)
{
    TwoPlots    p;
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    SeriesTransformHooks hooks;
    hooks.figure_of = [&](Axes*) -> Figure* { return &p.fig; };

    apply_series_transform({{p.top, p.speed}},
                           registry_spec("Derivative"),
                           SeriesTransformMode::Copy,
                           &undo,
                           hooks);
    ASSERT_EQ(p.top->series().size(), 3u);   // the copy added next to the source
    ASSERT_EQ(undo.undo_count(), 1u);

    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(p.top->series().size(), 2u);   // the copy taken out again

    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.top->series().size(), 3u);
    const LineSeries* copy = nullptr;
    for (const auto& s : p.top->series())
        if (s->label() == "speed" + kDot + "d/dt")
            copy = dynamic_cast<const LineSeries*>(s.get());
    ASSERT_NE(copy, nullptr);
    ASSERT_EQ(copy->y_data().size(), 3u);
    for (float v : copy->y_data())
        EXPECT_FLOAT_EQ(v, 2.0f);
}

TEST(SeriesTransformUndo, CopyUndoUsesRemovalHook)
{
    TwoPlots                                   p;
    UndoManager                                undo;
    std::vector<std::pair<AxesBase*, Series*>> removed;
    SeriesTransformHooks                       hooks;
    hooks.remove_series = [&](AxesBase* ax, Series* s) { removed.emplace_back(ax, s); };

    auto r = apply_series_transform({{p.bottom, p.temp}},
                                    registry_spec("Abs"),
                                    SeriesTransformMode::Copy,
                                    &undo,
                                    hooks);
    ASSERT_EQ(r.created.size(), 1u);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0].first, p.bottom);
    EXPECT_EQ(removed[0].second, r.created[0]);
}

TEST(SeriesTransformUndo, SkipsSeriesRemovedSinceApply)
{
    TwoPlots    p;
    UndoManager undo;
    apply_series_transform({{p.top, p.accel}},
                           registry_spec("Negate"),
                           SeriesTransformMode::Overwrite,
                           &undo);
    p.top->remove_series(1);    // accel deleted afterwards
    EXPECT_TRUE(undo.undo());   // must not touch the dead pointer
    EXPECT_TRUE(undo.redo());
    EXPECT_EQ(p.top->series().size(), 1u);
}

TEST(SeriesTransformApply, NothingToDoPushesNoUndo)
{
    TwoPlots    p;
    UndoManager undo;
    auto r = apply_series_transform({}, registry_spec("Abs"), SeriesTransformMode::Copy, &undo);
    EXPECT_EQ(r.applied, 0u);
    EXPECT_EQ(undo.undo_count(), 0u);
    SeriesTransformSpec unknown;
    EXPECT_FALSE(make_registry_transform_spec("no-such-transform", unknown));
}

// ─── New subplot ────────────────────────────────────────────────────────────

TEST(SeriesTransformSubplot, HoldsAllResultsAndLeavesTheSource)
{
    TwoPlots p;
    p.top->xlabel("Time (s)");
    p.top->xlim(1.0, 2.0);
    p.top->ylim(1.0, 2.0);
    p.speed->x_offset(100.0);

    const auto result = apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                                               registry_spec("Derivative"),
                                               SeriesTransformMode::NewSubplot,
                                               nullptr,
                                               hooks_for(p.fig));
    EXPECT_EQ(result.applied, 2u);
    ASSERT_EQ(p.fig.axes().size(), 3u);
    Axes* made = p.fig.axes()[2].get();
    EXPECT_EQ(result.subplot, made);
    ASSERT_EQ(made->series().size(), 2u);
    EXPECT_EQ(made->series()[0]->label(), "speed" + kDot + "d/dt");
    EXPECT_EQ(made->series()[0]->x_offset(), 100.0);
    EXPECT_EQ(y_of(*made->series()[0]), (std::vector<float>{2, 2, 2}));
    EXPECT_EQ(made->series()[1]->label(), "accel" + kDot + "d/dt");
    EXPECT_EQ(made->xlabel(), "Time (s)");
    EXPECT_EQ(made->ylabel(), "Speed (m/s)" + kDot + "d/dt");

    EXPECT_EQ(p.top->series().size(), 2u);
    EXPECT_EQ(p.speed->label(), "speed");
    EXPECT_EQ(p.top->x_limits().min, 1.0);   // the source plot keeps its view
    EXPECT_EQ(p.top->x_limits().max, 2.0);
}

// The result is over the time of its source: both zoom together, as with "Move to".
TEST(SeriesTransformSubplot, IsLinkedInXWithItsSource)
{
    TwoPlots p;
    p.top->xlim(1.0, 2.0);
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    const auto result = apply_series_transform({{p.top, p.speed}},
                                               registry_spec("Negate"),
                                               SeriesTransformMode::NewSubplot,
                                               &undo,
                                               hooks_for(p.fig));
    ASSERT_NE(result.subplot, nullptr);
    for (const Axes* axes : {result.subplot, p.top})   // the view stays
    {
        EXPECT_DOUBLE_EQ(axes->x_limits().min, 1.0);
        EXPECT_DOUBLE_EQ(axes->x_limits().max, 2.0);
    }
    p.top->xlim(0.5, 1.5);
    EXPECT_DOUBLE_EQ(result.subplot->x_limits().min, 0.5);

    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(p.fig.axes()[0]->x_shared());
    EXPECT_DOUBLE_EQ(p.fig.axes()[0]->x_limits().min, 0.5);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.fig.axes().size(), 3u);
    p.fig.axes_mut()[0]->xlim(0.25, 0.75);
    EXPECT_DOUBLE_EQ(p.fig.axes()[2]->x_limits().min, 0.25);
}

// A spectrum has an x of its own, and two plots that are not linked may show two times.
TEST(SeriesTransformSubplot, IsNotLinkedWhenTheXIsAnother)
{
    TwoPlots p;
    auto     other_x   = registry_spec("Negate");
    other_x.x_absolute = true;
    const auto own     = apply_series_transform({{p.top, p.speed}},
                                            other_x,
                                            SeriesTransformMode::NewSubplot,
                                            nullptr,
                                            hooks_for(p.fig));
    ASSERT_NE(own.subplot, nullptr);
    EXPECT_FALSE(own.subplot->x_shared());

    Series&    below = *p.bottom->series().front();
    const auto two   = apply_series_transform({{p.top, p.speed}, {p.bottom, &below}},
                                            registry_spec("Negate"),
                                            SeriesTransformMode::NewSubplot,
                                            nullptr,
                                            hooks_for(p.fig));
    ASSERT_NE(two.subplot, nullptr);
    EXPECT_FALSE(two.subplot->x_shared());
    EXPECT_FALSE(p.top->x_shared());
}

// A formula, a saved preset or a plugin that computes x: linked, the zoom of the source would
// hide the result.
TEST(SeriesTransformSubplot, IsNotLinkedWhenTheXIsComputed)
{
    const auto check = [](TwoPlots& p, const char* what, double last)
    {
        SCOPED_TRACE(what);
        ASSERT_EQ(p.fig.axes().size(), 3u);
        const Axes& made = *p.fig.axes()[2];
        EXPECT_FALSE(made.x_shared());
        EXPECT_FALSE(p.top->x_shared());
        EXPECT_GE(made.x_limits().max, last);
        EXPECT_DOUBLE_EQ(p.top->x_limits().min, 1.0);
        EXPECT_DOUBLE_EQ(p.top->x_limits().max, 2.0);
    };
    {
        TwoPlots p;
        p.top->xlim(1.0, 2.0);
        ui::CustomTransformDialog dlg;
        SeriesTransformMode       output = SeriesTransformMode::NewSubplot;
        dlg.set_series_transform_hooks(hooks_for(p.fig));
        dlg.set_output_binding([&]() { return output; },
                               [&](SeriesTransformMode m) { output = m; });
        dlg.open(&p.fig);
        dlg.set_formula("x * 1000");
        dlg.set_computes_x(true);
        ASSERT_TRUE(dlg.apply());
        check(p, "dialog", 3000.0);
    }
    const auto from_menu = [](TwoPlots& p, const std::string& name)
    {
        p.top->xlim(1.0, 2.0);
        return apply_series_transform({{p.top, p.speed}},
                                      registry_spec(name),
                                      SeriesTransformMode::NewSubplot,
                                      nullptr,
                                      hooks_for(p.fig));
    };
    const std::string name = "ComputesX_test";
    {
        TwoPlots p;
        ASSERT_TRUE(ui::register_formula_preset(name, "x * 1000", true, &p.fig));
        from_menu(p, name);
        check(p, "preset", 3000.0);
    }
    {
        TwoPlots p;
        ASSERT_TRUE(ui::register_formula_preset(name, "y * 2", false, &p.fig));
        const auto result = from_menu(p, name);
        ASSERT_NE(result.subplot, nullptr);
        EXPECT_TRUE(result.subplot->x_shared()) << "a preset that computes y";
        clear_origin_transform(name);
    }
    for (const float factor : {1000.0f, 1.0f})
    {
        TwoPlots p;
        TransformRegistry::instance().register_xy_transform(
            name,
            [factor](std::span<const float> x,
                     std::span<const float> y,
                     std::vector<float>&    rx,
                     std::vector<float>&    ry)
            {
                rx.assign(x.begin(), x.end());
                for (float& v : rx)
                    v *= factor;
                ry.assign(y.begin(), y.end());
            },
            "");
        const auto result = from_menu(p, name);
        ASSERT_NE(result.subplot, nullptr);
        if (factor == 1.0f)
            EXPECT_TRUE(result.subplot->x_shared()) << "a plugin that keeps x";
        else
            check(p, "plugin", 3000.0);
    }
    TransformRegistry::instance().unregister_transform(name);
}

TEST(SeriesTransformSubplot, IsOneUndoStep)
{
    TwoPlots    p;
    UndoManager undo;
    OpsUndo::install(
        undo,
        OpsUndo::Figures{[] { return std::vector<FigureId>{1}; },
                         [&](FigureId id) -> Figure* { return id == 1 ? &p.fig : nullptr; }});
    apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                           registry_spec("Negate"),
                           SeriesTransformMode::NewSubplot,
                           &undo,
                           hooks_for(p.fig));
    ASSERT_EQ(p.fig.axes().size(), 3u);
    ASSERT_EQ(undo.undo_count(), 1u);

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.fig.axes().size(), 2u);
    EXPECT_EQ(p.fig.grid_rows(), 2);
    EXPECT_EQ(p.fig.axes()[0]->series().size(), 2u);

    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(p.fig.axes().size(), 3u);
    ASSERT_EQ(p.fig.axes()[2]->series().size(), 2u);
    EXPECT_EQ(y_of(*p.fig.axes()[2]->series()[0]), (std::vector<float>{0, -2, -4, -6}));
}

// The figure's subplots share their axes: the result shows the same time, and
// the zoom of the source stays.
TEST(SeriesTransformSubplot, KeepsTheViewOfSharedAxes)
{
    TwoPlots p;
    p.fig.share_x(ShareAxes::All);
    p.fig.share_y(ShareAxes::All);
    p.top->xlim(1.0, 2.0);
    p.top->ylim(1.0, 3.0);
    const auto result = apply_series_transform({{p.top, p.speed}},
                                               registry_spec("Negate"),
                                               SeriesTransformMode::NewSubplot,
                                               nullptr,
                                               hooks_for(p.fig));
    ASSERT_NE(result.subplot, nullptr);
    EXPECT_EQ(p.top->x_limits().min, 1.0);
    EXPECT_EQ(p.top->x_limits().max, 2.0);
    EXPECT_EQ(p.top->y_limits().min, 1.0);
    EXPECT_EQ(p.top->y_limits().max, 3.0);
    EXPECT_TRUE(result.subplot->x_shared());
    EXPECT_EQ(result.subplot->x_limits().max, 2.0);
}

// Values in other units, and frequencies on x, do not belong on shared axes.
TEST(SeriesTransformSubplot, OtherUnitsLeaveTheSharedAxes)
{
    TwoPlots p;
    p.fig.share_x(ShareAxes::All);
    p.fig.share_y(ShareAxes::All);
    p.top->xlim(1.0, 2.0);
    p.top->ylim(1.0, 3.0);
    SeriesTransformSpec spec;
    spec.suffix        = "FFT";
    spec.x_absolute    = true;
    spec.changes_units = true;
    spec.fn            = [](std::span<const double>,
                 std::span<const double>,
                 std::vector<double>& x,
                 std::vector<double>& y)
    {
        x = {0, 50, 100};
        y = {0, 500, 1000};
    };
    const auto result = apply_series_transform({{p.top, p.speed}},
                                               spec,
                                               SeriesTransformMode::NewSubplot,
                                               nullptr,
                                               hooks_for(p.fig));
    ASSERT_NE(result.subplot, nullptr);
    EXPECT_FALSE(result.subplot->x_shared());
    EXPECT_FALSE(result.subplot->y_shared());
    EXPECT_GE(result.subplot->x_limits().max, 100.0);
    EXPECT_GE(result.subplot->y_limits().max, 1000.0);
    EXPECT_TRUE(p.top->x_shared()) << "the others still share theirs";
    EXPECT_EQ(p.top->x_limits().max, 2.0);
    EXPECT_EQ(p.top->y_limits().max, 3.0);
}

// The new subplot is in the column of the source, and the grid keeps its columns.
TEST(SeriesTransformSubplot, KeepsTheGridColumn)
{
    Figure fig;
    add_line(fig.subplot(1, 2, 1), "left", {0, 1}, {0, 1});
    Axes& right = fig.subplot(1, 2, 2);
    auto& s     = add_line(right, "right", {0, 1}, {0, 1});
    apply_series_transform({{&right, &s}},
                           registry_spec("Negate"),
                           SeriesTransformMode::NewSubplot,
                           nullptr,
                           hooks_for(fig));
    EXPECT_EQ(fig.grid_cols(), 2);
    EXPECT_EQ(fig.grid_rows(), 2);
    ASSERT_EQ(fig.axes().size(), 4u);
    ASSERT_NE(fig.axes()[3], nullptr);
    EXPECT_EQ(fig.axes()[3]->series().size(), 1u);
}

TEST(SeriesTransformSubplot, NothingIsAppliedWithoutAFigure)
{
    TwoPlots   p;
    const auto result = apply_series_transform({{p.top, p.speed}},
                                               registry_spec("Negate"),
                                               SeriesTransformMode::NewSubplot,
                                               nullptr);
    EXPECT_EQ(result.applied, 0u);
    EXPECT_EQ(p.top->series().size(), 2u);
}

// ─── Small changes of a large value ─────────────────────────────────────────

// Air pressure with a ripple of 1 cPa: floats of the whole value have steps of
// 0.0078 Pa and turn the result into stairs.
TEST(SeriesTransformPrecision, EveryTransformKeepsSmallChangesOfALargeValue)
{
    constexpr int       N = 256;
    std::vector<double> x(N);
    std::vector<double> y(N);
    for (int i = 0; i < N; ++i)
    {
        x[i] = 0.01 * i;
        y[i] = 101325.0 + 0.01 * std::sin(2.0 * 3.14159265358979 * 8.0 * i / N);
    }
    const auto value = [](const Series& s, std::size_t i)
    { return s.y_offset() + detail::stored_y(s)[i]; };

    const std::vector<std::pair<std::string, std::function<double(double)>>> cases = {
        {"Log10", [](double v) { return std::log10(v); }},
        {"Ln", [](double v) { return std::log(v); }},
        {"Abs", [](double v) { return std::abs(v); }},
        {"Negate", [](double v) { return -v; }},
    };
    for (const auto& [name, expected] : cases)
    {
        Figure      fig;
        Axes&       ax     = fig.subplot(1, 1, 1);
        LineSeries& line   = ax.line(std::span<const double>(x), std::span<const double>(y));
        const auto  result = apply_series_transform({{&ax, &line}},
                                                   registry_spec(name),
                                                   SeriesTransformMode::Copy,
                                                   nullptr);
        ASSERT_EQ(result.created.size(), 1u);
        for (int i = 0; i < N; ++i)
            EXPECT_NEAR(value(*result.created[0], i), expected(y[i]), 1e-10) << name << " " << i;
    }

    Figure      fig;
    Axes&       ax   = fig.subplot(1, 1, 1);
    LineSeries& line = ax.line(std::span<const double>(x), std::span<const double>(y));
    const auto  of   = [&](const char* name) -> const Series&
    {
        return *apply_series_transform({{&ax, &line}},
                                       registry_spec(name),
                                       SeriesTransformMode::Copy,
                                       nullptr)
                    .created.at(0);
    };
    const Series& sum     = of("CumulativeSum");
    double        running = 0.0;
    for (int i = 0; i < N; ++i)
        EXPECT_NEAR(value(sum, i), running += y[i], 1e-6) << i;

    // The 8 cycles are one line of the spectrum; the others are empty.
    const Series& spectrum = of("FFT");
    EXPECT_NEAR(value(spectrum, 0), 101325.0, 1e-6);
    for (int i = 1; i < N / 2; ++i)
        EXPECT_NEAR(value(spectrum, i), i == 8 ? 0.01 : 0.0, 1e-7) << i;

    ASSERT_TRUE(ui::register_formula_preset("Test twice", "y * 2", false, &fig));
    const Series& twice = of("Test twice");
    TransformRegistry::instance().unregister_transform("Test twice");
    for (int i = 0; i < N; ++i)
        EXPECT_NEAR(value(twice, i), 2.0 * y[i], 1e-9) << i;
}

// ─── Combine ────────────────────────────────────────────────────────────────

namespace
{

// The combined series, added last to the first target's plot.
const Series* combine_in_plot(const std::vector<SeriesTransformTarget>& targets,
                              SeriesCombineOp                           op,
                              SeriesTransformMode    mode   = SeriesTransformMode::Copy,
                              SeriesTransformResult* result = nullptr)
{
    SeriesTransformSpec spec;
    if (!make_combine_spec(targets, op, spec))
        return nullptr;
    const auto r = apply_series_transform(targets, spec, mode, nullptr);
    if (result)
        *result = r;
    return r.created.size() == 1 ? r.created[0] : nullptr;
}

}   // namespace

TEST(SeriesCombine, EveryOperation)
{
    struct Case
    {
        SeriesCombineOp    op;
        std::string        name;
        std::vector<float> y;
    };
    const float             root = std::sqrt(2.0f);
    const std::vector<Case> cases{
        {SeriesCombineOp::Difference, "speed - accel", {0, 1, 0, -3}},
        {SeriesCombineOp::ReverseDifference, "accel - speed", {0, -1, 0, 3}},
        {SeriesCombineOp::Sum, "speed + accel", {0, 3, 8, 15}},
        {SeriesCombineOp::Mean, "mean(speed, accel)", {0, 1.5f, 4, 7.5f}},
        {SeriesCombineOp::Min, "min(speed, accel)", {0, 1, 4, 6}},
        {SeriesCombineOp::Max, "max(speed, accel)", {0, 2, 4, 9}},
        {SeriesCombineOp::Product, "speed * accel", {0, 2, 16, 54}},
        {SeriesCombineOp::Magnitude,
         "magnitude(speed, accel)",
         {0, std::sqrt(5.0f), 4 * root, std::sqrt(117.0f)}},
    };
    for (const auto& c : cases)
    {
        TwoPlots      p;
        const Series* out = combine_in_plot({{p.top, p.speed}, {p.top, p.accel}}, c.op);
        ASSERT_NE(out, nullptr) << c.name;
        EXPECT_EQ(out->label(), c.name);
        ASSERT_EQ(p.top->series().size(), 3u);
        EXPECT_EQ(p.top->series()[2].get(), out) << "added last";
        const auto y = y_of(*out);
        ASSERT_EQ(y.size(), 4u) << c.name;
        for (size_t i = 0; i < 4; ++i)
            EXPECT_NEAR(y[i], c.y[i], 1e-5f) << c.name << " sample " << i;
    }
}

TEST(SeriesCombine, RatioLeavesAGapWhereTheSecondIsZero)
{
    TwoPlots              p;
    SeriesTransformResult result;
    const Series*         out = combine_in_plot({{p.top, p.speed}, {p.top, p.accel}},
                                        SeriesCombineOp::Ratio,
                                        SeriesTransformMode::Copy,
                                        &result);
    ASSERT_NE(out, nullptr);
    const auto y = y_of(*out);
    EXPECT_TRUE(std::isnan(y[0]));
    EXPECT_FLOAT_EQ(y[1], 2.0f);
    EXPECT_EQ(result.gaps, 1u);
}

TEST(SeriesCombine, TheResultKnowsTheCurvesItWasComputedFrom)
{
    TwoPlots                                 p;
    UndoManager                              undo;
    SeriesTransformSpec                      spec;
    const std::vector<SeriesTransformTarget> targets{{p.top, p.accel}, {p.top, p.speed}};
    ASSERT_TRUE(make_combine_spec(targets, SeriesCombineOp::Mean, spec));
    const auto done =
        apply_series_transform(targets, spec, SeriesTransformMode::Copy, &undo, hooks_for(p.fig));
    ASSERT_EQ(done.created.size(), 1u);
    const auto from = parse_computed_from(done.created[0]->computed_from());
    ASSERT_TRUE(from) << done.created[0]->computed_from();
    EXPECT_EQ(from->combine, "mean");
    EXPECT_EQ(from->target, p.accel->node_id());
    EXPECT_EQ(from->inputs,
              (std::vector<ComputedFrom::Input>{{0, p.accel->node_id(), "accel"},
                                                {1, p.speed->node_id(), "speed"}}));
}

TEST(ComputedFromText, IsReadAsItWasWritten)
{
    ComputedFrom from;
    from.formula       = "`a&b=1%` - y * 2";
    from.to_x          = true;
    from.seconds_per_x = 1e-9;
    from.target        = 12;
    from.inputs        = {{3, 15, "a&b=1%"}, {0, 7, ""}};
    from.figure        = 4;
    from.process       = ComputedFrom::session();
    EXPECT_EQ(parse_computed_from(computed_from_text(from)), from);

    from         = {};
    from.combine = "mean";
    from.target  = 1;
    EXPECT_EQ(parse_computed_from(computed_from_text(from)), from);
    const auto in_ms = parse_computed_from(computed_from_scaled(computed_from_text(from), 1e-3));
    ASSERT_TRUE(in_ms);
    EXPECT_DOUBLE_EQ(in_ms->seconds_per_x, 1000.0);

    for (const char* text : {"",
                             "formula=y",
                             "of=12",
                             "formula=y&combine=mean&of=12",
                             "formula=y&of=0",
                             "formula=y&of=twelve",
                             "formula=y&seconds=0&of=12",
                             "formula=y&seconds=nan&of=12",
                             "formula=y&of=12&s0=7",
                             "formula=y&of=12&s0=0:a",
                             "formula=y&of=12&s99999999=7:a",
                             "formula=%zz&of=12",
                             "formula=y&of=12&later=1"})
        EXPECT_FALSE(parse_computed_from(text)) << text;
}

// A replaced source would lose one of the series the result came from.
TEST(SeriesCombine, NeverReplacesASource)
{
    TwoPlots p;
    ASSERT_NE(combine_in_plot({{p.top, p.speed}, {p.top, p.accel}},
                              SeriesCombineOp::Sum,
                              SeriesTransformMode::Overwrite),
              nullptr);
    EXPECT_EQ(p.top->series().size(), 3u);
    EXPECT_EQ(to_vec(p.speed->y_data()), (std::vector<float>{0, 2, 4, 6}));
}

// Different rates, a datetime-sized x offset, a y offset and a partial
// overlap: matched on absolute time, a gap where one has no data.
TEST(SeriesCombine, MatchesByAbsoluteTime)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    auto&  a  = add_line(ax, "a", {0, 1, 2, 3, 4}, {0, 1, 2, 3, 4});
    auto&  b  = add_line(ax, "b", {0, 2}, {10, 12});
    a.x_offset(1.7e9);
    b.x_offset(1.7e9 + 1.0);   // 1 s .. 3 s of a
    b.y_offset(5.0);
    SeriesTransformResult result;
    const Series*         out = combine_in_plot({{&ax, &a}, {&ax, &b}},
                                        SeriesCombineOp::ReverseDifference,
                                        SeriesTransformMode::Copy,
                                        &result);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->x_offset(), 1.7e9);
    const auto y = y_of(*out);
    ASSERT_EQ(y.size(), 5u);
    EXPECT_TRUE(std::isnan(y[0]));
    EXPECT_FLOAT_EQ(y[1], 14.0f);
    EXPECT_FLOAT_EQ(y[2], 14.0f);
    EXPECT_FLOAT_EQ(y[3], 14.0f);
    EXPECT_TRUE(std::isnan(y[4]));
    EXPECT_EQ(transform_gaps_message(result, "Combine"),
              "2 of 5 samples (not every series has a value there) have no value and are left as "
              "gaps");
}

// Every sample of both series counts, whichever was selected first.
TEST(SeriesCombine, HasTheTimesOfEverySeries)
{
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    auto&       a  = add_line(ax, "a", {0, 1}, {10, 20});
    auto&       b  = add_line(ax, "b", {0, 0.25f, 1}, {4, 5, 8});
    const auto* ab = dynamic_cast<const LineSeries*>(
        combine_in_plot({{&ax, &a}, {&ax, &b}}, SeriesCombineOp::Difference));
    const auto* ba = dynamic_cast<const LineSeries*>(
        combine_in_plot({{&ax, &b}, {&ax, &a}}, SeriesCombineOp::Difference));
    ASSERT_NE(ab, nullptr);
    ASSERT_NE(ba, nullptr);
    EXPECT_EQ(to_vec(ab->x_data()), (std::vector<float>{0, 0.25f, 1}));
    EXPECT_EQ(to_vec(ab->y_data()), (std::vector<float>{6, 7.5f, 12}));
    EXPECT_EQ(to_vec(ba->x_data()), to_vec(ab->x_data()));
    EXPECT_EQ(to_vec(ba->y_data()), (std::vector<float>{-6, -7.5f, -12}));
}

// b stops from 20 s to 60 s: nothing is known about a - b there.
TEST(SeriesCombine, ALongDropoutIsAGap)
{
    std::vector<float> at, bt;
    for (int k = 0; k <= 80; ++k)
    {
        at.push_back(static_cast<float>(k));
        if (k <= 20 || k >= 60)
            bt.push_back(static_cast<float>(k));
    }
    Figure                fig;
    Axes&                 ax = fig.subplot(1, 1, 1);
    auto&                 a  = add_line(ax, "a", at, at);
    auto&                 b  = add_line(ax, "b", bt, bt);
    SeriesTransformResult result;
    const Series*         out = combine_in_plot({{&ax, &b}, {&ax, &a}},
                                        SeriesCombineOp::Difference,
                                        SeriesTransformMode::Copy,
                                        &result);
    ASSERT_NE(out, nullptr);
    const auto y = y_of(*out);
    ASSERT_EQ(y.size(), 81u);
    for (size_t i = 0; i < y.size(); ++i)
        EXPECT_EQ(std::isnan(y[i]), i > 20 && i < 60) << i;
    EXPECT_EQ(result.gaps, 39u);
    EXPECT_EQ(result.samples, 81u);
}

TEST(SeriesCombine, MinOfAMissingValueIsAGap)
{
    Figure      fig;
    Axes&       ax  = fig.subplot(1, 1, 1);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    auto&       a   = add_line(ax, "a", {0, 1}, {1, 1});
    auto&       b   = add_line(ax, "b", {0, 1}, {nan, 0});
    const auto* out = combine_in_plot({{&ax, &a}, {&ax, &b}}, SeriesCombineOp::Min);
    ASSERT_NE(out, nullptr);
    EXPECT_TRUE(std::isnan(y_of(*out)[0]));
    EXPECT_FLOAT_EQ(y_of(*out)[1], 0.0f);
}

TEST(SeriesCombine, NamesStayReadable)
{
    Figure                             fig;
    Axes&                              ax = fig.subplot(1, 1, 1);
    std::vector<SeriesTransformTarget> t;
    for (const char* name : {"a + b", "", "c", "d"})
        t.push_back({&ax, &add_line(ax, name, {0, 1}, {1, 2})});
    SeriesTransformSpec spec;
    ASSERT_TRUE(make_combine_spec({t[0], t[1]}, SeriesCombineOp::Difference, spec));
    EXPECT_EQ(spec.series_name, "(a + b) - series 2");
    ASSERT_TRUE(make_combine_spec(t, SeriesCombineOp::Sum, spec));
    EXPECT_EQ(spec.series_name, "sum of 4 series");
}

TEST(SeriesCombine, MenuNeedsTheRightNumberOfSeries)
{
    TwoPlots                           p;
    std::vector<SeriesTransformTarget> t{{p.top, p.speed}};
    for (const auto& e : combine_menu_entries(t))
        EXPECT_FALSE(e.enabled) << e.label;

    t.push_back({p.top, p.accel});
    auto entries = combine_menu_entries(t);
    for (const auto& e : entries)
        EXPECT_TRUE(e.enabled) << e.label;
    EXPECT_EQ(entries[0].label, "speed - accel");
    EXPECT_EQ(entries[1].label, "accel - speed");

    t.push_back({p.bottom, p.temp});
    entries = combine_menu_entries(t);
    EXPECT_FALSE(entries[0].enabled);
    EXPECT_NE(entries[0].tooltip.find("exactly two"), std::string::npos);
    EXPECT_TRUE(entries[3].enabled) << entries[3].label;
    SeriesTransformSpec spec;
    EXPECT_FALSE(make_combine_spec(t, SeriesCombineOp::Difference, spec));
}

// ─── Persisted mode ─────────────────────────────────────────────────────────

TEST(SeriesTransformSetting, DefaultsToCopyAndRoundTrips)
{
    using ui::settings::SettingsStore;
    EXPECT_EQ(ui::settings::SettingsData{}.transform_output, SeriesTransformMode::Copy);

    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_transform_setting_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    {
        SettingsStore store;
        store.data_mut().transform_output = SeriesTransformMode::NewSubplot;
        ASSERT_TRUE(store.save(path.string()));
    }
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().transform_output, SeriesTransformMode::NewSubplot);
    std::filesystem::remove(path);
}

// A settings file of an older version: "Overwrite current series" was on.
TEST(SeriesTransformSetting, ReadsTheOldOverwriteKey)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_transform_old_setting_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    std::ofstream(path) << "{\"ui\": {\"transform_overwrite\": true}}";
    ui::settings::SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    std::filesystem::remove(path);
    EXPECT_EQ(loaded.data().transform_output, SeriesTransformMode::Overwrite);
}

// ─── Custom formula dialog ──────────────────────────────────────────────────

#ifdef SPECTRA_USE_IMGUI
TEST(SeriesTransformDialog, FormulaAppliesToPreselectedSeriesWithUndo)
{
    TwoPlots                  p;
    UndoManager               undo;
    ui::CustomTransformDialog dlg;
    SeriesTransformMode       output = SeriesTransformMode::Copy;
    dlg.set_undo_manager(&undo);
    dlg.set_output_binding([&]() { return output; }, [&](SeriesTransformMode m) { output = m; });
    dlg.open(&p.fig);

    ui::SelectionContext sel;
    sel.select_series(&p.fig, p.bottom, 1, p.temp, 0);
    dlg.preselect(resolve_transform_targets(sel, &p.fig, nullptr));
    auto targets = dlg.current_targets();
    ASSERT_EQ(targets.size(), 1u);
    EXPECT_EQ(targets[0].series, p.temp);

    dlg.set_formula("y * 2");
    ASSERT_TRUE(dlg.formula_valid());
    ASSERT_TRUE(dlg.apply());   // copy mode
    ASSERT_EQ(p.bottom->series().size(), 2u);
    EXPECT_EQ(p.bottom->series()[1]->label(), "temp * 2");
    EXPECT_EQ(to_vec(p.temp->y_data()), (std::vector<float>{5, 5, 6, 6}));
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.bottom->series().size(), 1u);

    output = SeriesTransformMode::Overwrite;
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(to_vec(p.temp->y_data()), (std::vector<float>{10, 10, 12, 12}));
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(to_vec(p.temp->y_data()), (std::vector<float>{5, 5, 6, 6}));
    EXPECT_EQ(p.temp->label(), "temp");
}

// S5-01: a name the formula cannot be given is an error, not an all-NaN series.
TEST(SeriesTransformDialog, UnknownNameIsRejectedWithTheValidNames)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);

    dlg.set_formula("yy * 2");
    EXPECT_FALSE(dlg.formula_valid());
    EXPECT_NE(dlg.validation_error().find("'yy'"), std::string::npos) << dlg.validation_error();
    EXPECT_NE(dlg.validation_error().find("s0_y ... s2_y"), std::string::npos)
        << dlg.validation_error();
    EXPECT_FALSE(dlg.apply());
    EXPECT_EQ(p.bottom->series().size(), 1u);

    // S5-16: a series name is a variable too.
    dlg.set_formula("temp * 2");
    EXPECT_TRUE(dlg.formula_valid()) << dlg.validation_error();

    // Past the last series.
    dlg.set_formula("s3_y");
    EXPECT_FALSE(dlg.formula_valid());

    dlg.set_formula("y * 2 + s2_y");
    EXPECT_TRUE(dlg.formula_valid());
    EXPECT_TRUE(dlg.validation_error().empty());
}

// S5-28: a parse error says at which column; a valid formula that has no
// value at some samples (sqrt of a negative) says how many became gaps.
TEST(SeriesTransformDialog, ErrorColumnAndGapsAreReported)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);

    dlg.set_formula("y +* 2");
    EXPECT_FALSE(dlg.formula_valid());
    EXPECT_NE(dlg.validation_error().find("(column 4)"), std::string::npos)
        << dlg.validation_error();

    ui::SelectionContext sel;
    sel.select_series(&p.fig, p.bottom, 1, p.temp, 0);
    dlg.preselect(resolve_transform_targets(sel, &p.fig, nullptr));
    dlg.set_formula("sqrt(-1) + y");
    ASSERT_TRUE(dlg.formula_valid()) << dlg.validation_error();
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(dlg.apply_gaps(), "4 of 4 samples have no value and are left as gaps");

    dlg.set_formula("y * 2");
    ASSERT_TRUE(dlg.apply());
    EXPECT_TRUE(dlg.apply_gaps().empty());
}

// S5-17: series recorded at different rates are combined by time.
TEST(SeriesTransformDialog, SeriesAtDifferentRatesAreMatchedByTime)
{
    // a = 1 + t at 4 samples per second over 0..2 s, b = t at 1 sample per second.
    std::vector<float> at, ay, bt, by;
    for (int k = 0; k <= 8; ++k)
    {
        at.push_back(0.25f * static_cast<float>(k));
        ay.push_back(1.0f + 0.25f * static_cast<float>(k));
    }
    for (int k = 0; k <= 2; ++k)
    {
        bt.push_back(static_cast<float>(k));
        by.push_back(static_cast<float>(k));
    }
    {
        Figure fig;
        Axes&  ax = fig.subplot(1, 1, 1);
        add_line(ax, "a", at, ay);
        add_line(ax, "b", bt, by);
        ui::CustomTransformDialog dlg;
        dlg.open(&fig);
        dlg.set_formula("s0_y - s1_y");
        ASSERT_TRUE(dlg.formula_valid());
        ASSERT_TRUE(dlg.apply());   // one result; b has no time that a has not
        ASSERT_EQ(ax.series().size(), 3u);
        const auto* out = dynamic_cast<const LineSeries*>(ax.series()[2].get());
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(out->label(), "s0_y - s1_y");
        ASSERT_EQ(out->y_data().size(), at.size());
        for (size_t i = 0; i < out->y_data().size(); ++i)
            EXPECT_NEAR(out->y_data()[i], 1.0f, 1e-6f) << "point " << i;
    }

    // An x offset is part of the time: b shifted by +1 s is (t - 1) and covers
    // 1..3 s, a 0..2 s.  The result has the times of both, 3 s included.
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    auto&  a  = add_line(ax, "a", at, ay);
    add_line(ax, "b", bt, by).x_offset(1.0);
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    ui::SelectionContext sel;
    sel.select_series(&fig, &ax, 0, &a, 0);
    dlg.preselect(resolve_transform_targets(sel, &fig, nullptr));
    dlg.set_formula("s0_y - s1_y");
    ASSERT_TRUE(dlg.formula_valid());
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(ax.series().size(), 3u);
    const auto* out = dynamic_cast<const LineSeries*>(ax.series()[2].get());
    ASSERT_NE(out, nullptr);
    ASSERT_EQ(out->y_data().size(), 10u);
    EXPECT_FLOAT_EQ(out->x_data()[9], 3.0f);
    EXPECT_TRUE(std::isnan(out->y_data()[9]));
    for (size_t i = 0; i < 4; ++i)
        EXPECT_TRUE(std::isnan(out->y_data()[i])) << i;
    for (size_t i = 4; i < 9; ++i)
        EXPECT_NEAR(out->y_data()[i], 2.0f, 1e-6f) << i;
}

TEST(SeriesTransformDialog, PreselectAxesWhenNoSelection)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    ui::SelectionContext sel;
    dlg.preselect(resolve_transform_targets(sel, &p.fig, p.bottom));
    auto targets = dlg.current_targets();
    ASSERT_EQ(targets.size(), 1u);
    EXPECT_EQ(targets[0].series, p.temp);
}

// QA S5-R4: what Save Preset did is in sight, also in a low window where the
// name is below the part that is shown.
TEST(SeriesTransformDialog, TheResultOfSavePresetIsInSight)
{
    ui::ThemeManager theme;
    ui::ThemeManager::set_current(&theme);
    theme.ensure_initialized();
    ImGui::CreateContext();
    theme.apply_to_imgui();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 500.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        TwoPlots                  p;
        ui::CustomTransformDialog dlg;
        dlg.open(&p.fig);
        dlg.set_formula("y * 2");
        dlg.set_name("double");
        // The texts that are drawn: those scrolled out of sight are not.
        const auto shown = [&]
        {
            ImGui::NewFrame();
            ImGui::LogToBuffer();
            ImGui::GetCurrentContext()->ItemUnclipByLog = false;
            dlg.draw();
            const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
            ImGui::LogFinish();
            ImGui::Render();
            return text;
        };
        for (int i = 0; i < 5; ++i)
            shown();
        EXPECT_NE(shown().find("Save Preset"), std::string::npos);
        EXPECT_EQ(shown().find("Saved preset"), std::string::npos);
        dlg.save_preset();
        shown();
        const std::string text = shown();
        EXPECT_NE(text.find("Saved preset 'double'"), std::string::npos) << text;
        dlg.delete_preset("double");
    }
    ImGui::DestroyContext();
    ui::ThemeManager::set_current(nullptr);
}

// S5-16: a formula names series by their labels, spaces and units included.
TEST(SeriesTransformDialog, SeriesAreNamedByLabel)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    add_line(ax, "Temp [degC]", {0, 1, 2}, {10, 20, 30});
    auto&                     rate = add_line(ax, "rate", {0, 1, 2}, {1, 1, 1});
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    ui::SelectionContext sel;
    sel.select_series(&fig, &ax, 0, &rate, 1);
    dlg.preselect(resolve_transform_targets(sel, &fig, nullptr));
    dlg.set_formula("Temp_degC * 1.8 + 32");
    ASSERT_TRUE(dlg.formula_valid()) << dlg.validation_error();
    ASSERT_TRUE(dlg.apply());
    const auto* out = dynamic_cast<const LineSeries*>(ax.series()[2].get());
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(to_vec(out->y_data()), (std::vector<float>{50, 68, 86}));
}

TEST(SeriesTransformDialog, AFormulaOfOtherSeriesGivesOneResult)
{
    TwoPlots                  p;
    UndoManager               undo;
    ui::CustomTransformDialog dlg;
    SeriesTransformMode       output = SeriesTransformMode::Overwrite;
    dlg.set_undo_manager(&undo);
    dlg.set_series_transform_hooks(hooks_for(p.fig));
    dlg.set_output_binding([&]() { return output; }, [&](SeriesTransformMode m) { output = m; });
    dlg.open(&p.fig);   // speed and accel are chosen

    dlg.set_formula("speed - accel");
    ASSERT_TRUE(dlg.gives_one_result());
    ASSERT_EQ(dlg.current_targets().size(), 1u);
    EXPECT_EQ(dlg.current_targets()[0].series, p.speed);
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(p.top->series().size(), 3u);
    EXPECT_EQ(p.top->series()[2]->label(), "speed - accel");
    EXPECT_EQ(y_of(*p.top->series()[2]), (std::vector<float>{0, 1, 0, -3}));
    EXPECT_EQ(p.speed->label(), "speed") << "never replaces a source";

    // In a new subplot, with the name typed for it.
    output = SeriesTransformMode::NewSubplot;
    dlg.set_name("error");
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(p.fig.axes().size(), 3u);
    ASSERT_EQ(p.fig.axes()[2]->series().size(), 1u);
    EXPECT_EQ(p.fig.axes()[2]->series()[0]->label(), "error");
    EXPECT_TRUE(p.fig.axes()[2]->ylabel().empty()) << "the units are not known";
}

TEST(SeriesTransformDialog, AResultKnowsTheCurvesItWasComputedFrom)
{
    TwoPlots    p;
    UndoManager undo;
    Series&     error = test::add_formula(p.fig, undo, "speed - s2_y", *p.top, *p.speed);
    const auto  from  = parse_computed_from(error.computed_from());
    ASSERT_TRUE(from) << error.computed_from();
    EXPECT_EQ(from->formula, "speed - s2_y");
    EXPECT_EQ(from->target, p.speed->node_id());
    EXPECT_EQ(from->inputs,
              (std::vector<ComputedFrom::Input>{{0, p.speed->node_id(), "speed"},
                                                {2, p.temp->node_id(), "temp"}}));
    EXPECT_EQ(error.data_binding(), "") << "it is not from a file";

    Series&    twice = test::add_formula(p.fig, undo, "y * 2", *p.top, *p.accel);
    const auto of_y  = parse_computed_from(twice.computed_from());
    ASSERT_TRUE(of_y) << twice.computed_from();
    EXPECT_EQ(of_y->target, p.accel->node_id());
    EXPECT_TRUE(of_y->inputs.empty());

    Series& apart = test::add_formula(p.fig,
                                      undo,
                                      "speed + 1",
                                      *p.top,
                                      *p.speed,
                                      SeriesTransformMode::NewSubplot);
    EXPECT_TRUE(parse_computed_from(apart.computed_from())) << "in a new subplot";
}

// The legend gets a short name, the formula stays whole: the result is computed again,
// and so is one that reads it by its short name.
TEST(SeriesTransformDialog, AResultWithAShortNameIsComputedAgain)
{
    TwoPlots          p;
    UndoManager       undo;
    const std::string formula = "speed * 1.0 + accel * 2.0 - speed * 3.0 + accel * 4.0";
    Series&           sum     = test::add_formula(p.fig, undo, formula, *p.top, *p.speed);
    const std::string name    = "speed * 1.0 + accel * 2.0 - spe\xE2\x80\xA6";
    EXPECT_EQ(sum.label(), name);
    const auto from = parse_computed_from(sum.computed_from());
    ASSERT_TRUE(from) << sum.computed_from();
    EXPECT_EQ(from->formula, formula);

    // Another one with the same start has the same name; a formula tells them apart.
    Series& other = test::add_formula(p.fig, undo, formula + " + 1", *p.top, *p.speed);
    EXPECT_EQ(other.label(), name);
    EXPECT_NE(other.auto_color_index(), sum.auto_color_index());
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    EXPECT_EQ(dlg.insert_name(2), "speed_1_0_accel_2_0_spe");
    EXPECT_EQ(dlg.insert_name(3), "s3_y");

    Series& twice = test::add_formula(p.fig, undo, dlg.insert_name(2) + " * 2", *p.top, *p.speed);
    EXPECT_EQ(twice.label(), "speed_1_0_accel_2_0_spe * 2");

    p.accel->set_y(std::vector<float>{1, 1, 1, 1});
    Figure*    figures[] = {&p.fig};
    const auto again     = curves_to_compute(computed_curves(figures), {p.accel});
    ASSERT_EQ(again.size(), 3u);
    for (const auto& curve : again)
    {
        const auto inputs = computed_inputs(curve);
        set_computed(*curve.series, inputs, compute_samples(inputs));
    }
    // 6 - 2 * speed
    EXPECT_EQ(y_of(sum), (std::vector<float>{6, 2, -2, -6}));
    EXPECT_EQ(y_of(twice), (std::vector<float>{12, 4, -4, -12}));
}

TEST(SeriesTransformDialog, ATypedNameIsNotShortened)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    const std::string typed = "The difference of the speed and the acceleration";
    dlg.set_name(typed);
    dlg.set_formula("speed - accel");
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(p.top->series().back()->label(), typed);

    dlg.preselect({.targets = {{p.bottom, p.temp}}});
    dlg.set_formula("y * 2");
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(p.bottom->series().back()->label(), "temp" + kDot + typed);
}

// "Same plot" can be another one of the figure, until the dialog opens again.
TEST(SeriesTransformDialog, TheResultCanGoIntoAnotherPlot)
{
    TwoPlots                  p;
    UndoManager               undo;
    ui::CustomTransformDialog dlg;
    SeriesTransformMode       output = SeriesTransformMode::Copy;
    dlg.set_undo_manager(&undo);
    dlg.set_series_transform_hooks(hooks_for(p.fig));
    dlg.set_output_binding([&]() { return output; }, [&](SeriesTransformMode m) { output = m; });
    dlg.open(&p.fig);
    dlg.set_formula("speed - accel");
    EXPECT_EQ(dlg.result_plot(), nullptr) << "the plot of the source";

    dlg.put_result_in_plot(1);
    EXPECT_EQ(dlg.result_plot(), p.bottom);
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(p.top->series().size(), 2u);
    ASSERT_EQ(p.bottom->series().size(), 2u);
    const Series& made = *p.bottom->series()[1];
    EXPECT_EQ(made.label(), "speed - accel");
    EXPECT_EQ(y_of(made), (std::vector<float>{0, 1, 0, -3}));
    const auto from = parse_computed_from(made.computed_from());
    ASSERT_TRUE(from) << made.computed_from();
    EXPECT_EQ(from->target, p.speed->node_id());
    Figure* figures[] = {&p.fig};
    EXPECT_EQ(computed_curves(figures).size(), 1u);
    EXPECT_LE(p.bottom->y_limits().min, -3.0);
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.bottom->series().size(), 1u);

    // A new subplot is a new subplot.
    output = SeriesTransformMode::NewSubplot;
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(p.fig.axes().size(), 3u);
    EXPECT_EQ(p.bottom->series().size(), 1u);

    output = SeriesTransformMode::Copy;
    dlg.open(&p.fig);
    dlg.set_formula("speed - accel");
    EXPECT_EQ(dlg.result_plot(), nullptr) << "opened again";

    // Not where x counts the time in another way.
    dlg.put_result_in_plot(1);
    p.bottom->xaxis_datetime(true);
    EXPECT_EQ(dlg.result_plot(), nullptr);
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(p.top->series().size(), 3u);
    EXPECT_EQ(p.bottom->series().size(), 1u);
}

TEST(SeriesTransformDialog, AnotherTransformOfAResultIsNotTheFormula)
{
    TwoPlots    p;
    UndoManager undo;
    Series&     error = test::add_formula(p.fig, undo, "speed - accel", *p.top, *p.speed);
    const auto  was   = error.computed_from();
    ASSERT_NE(was, "");
    const auto negate = [&](SeriesTransformMode mode)
    {
        return apply_series_transform({{p.top, &error}},
                                      registry_spec("Negate"),
                                      mode,
                                      &undo,
                                      hooks_for(p.fig));
    };
    const auto copy = negate(SeriesTransformMode::Copy);
    ASSERT_EQ(copy.created.size(), 1u);
    EXPECT_EQ(copy.created[0]->computed_from(), "");
    EXPECT_EQ(error.computed_from(), was);

    negate(SeriesTransformMode::Overwrite);
    EXPECT_EQ(error.computed_from(), "");
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(error.computed_from(), was);
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(error.computed_from(), "");
}

TEST(SeriesTransformDialog, AFormulaComparesASeriesOfStatesWithAName)
{
    TwoPlots     p;
    StateSeries& mode =
        p.top->states(std::vector<double>{0, 1, 3}, std::vector<std::string>{"OK", "FAULT", "OK"});
    mode.label("mode");
    UndoManager               undo;
    ui::CustomTransformDialog dlg;
    SeriesTransformMode       output = SeriesTransformMode::Copy;
    dlg.set_undo_manager(&undo);
    dlg.set_series_transform_hooks(hooks_for(p.fig));
    dlg.set_output_binding([&]() { return output; }, [&](SeriesTransformMode m) { output = m; });
    dlg.open(&p.fig);
    EXPECT_EQ(dlg.current_targets().size(), 2u) << "only the lines are chosen";

    // Alone it gives a line at its own times, which holds each value.
    dlg.set_formula("mode == \"FAULT\"");
    ASSERT_TRUE(dlg.formula_valid()) << dlg.validation_error();
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(p.top->series().size(), 4u);
    const auto* fault = dynamic_cast<const LineSeries*>(p.top->series()[3].get());
    ASSERT_NE(fault, nullptr);
    EXPECT_EQ(y_of(*fault), (std::vector<float>{0, 1, 0}));
    EXPECT_EQ(fault->draw_style(), DrawStyle::StepsPost);
    EXPECT_EQ(fault->label(), "mode == \"FAULT\"");
    EXPECT_EQ(mode.name_at(1), "FAULT") << "never replaces a source";

    // With a line, at the times of the line.
    dlg.set_formula("mode == \"FAULT\" ? speed : 0");
    ASSERT_TRUE(dlg.formula_valid()) << dlg.validation_error();
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(p.top->series().size(), 5u);
    EXPECT_EQ(y_of(*p.top->series()[4]), (std::vector<float>{0, 2, 4, 0}));

    // The error lists the names it has.
    dlg.set_formula("mode == \"FAILED\"");
    EXPECT_FALSE(dlg.formula_valid());
    EXPECT_EQ(dlg.validation_error(), "mode is never \"FAILED\". It has OK, FAULT");
    dlg.set_formula("mode + 1");
    EXPECT_FALSE(dlg.formula_valid());
    EXPECT_FALSE(dlg.apply());
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.top->series().size(), 4u);
}

TEST(SeriesTransformDialog, AFormulaOfYRunsOnEachChosenSeries)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    dlg.set_formula("y - accel");
    EXPECT_FALSE(dlg.gives_one_result());
    EXPECT_EQ(dlg.current_targets().size(), 2u);
    dlg.set_formula("sin(x)");
    EXPECT_FALSE(dlg.gives_one_result()) << "names no series";
}

// The series of the right Y axis can be named and chosen like the others.
TEST(SeriesTransformDialog, OffersTheSeriesOnTheRightYAxis)
{
    TwoPlots                  p;
    Axes&                     right = p.top->twinx();
    auto&                     volts = add_line(right, "volts", {0, 1, 2, 3}, {12, 12, 11, 11});
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);

    ui::SelectionContext sel;
    sel.select_series(&p.fig, &right, 1, &volts, 0);
    dlg.preselect(resolve_transform_targets(sel, &p.fig, nullptr));
    ASSERT_EQ(dlg.current_targets().size(), 1u);
    EXPECT_EQ(dlg.current_targets()[0].series, &volts);
    EXPECT_EQ(dlg.current_targets()[0].axes, &right);
    dlg.set_formula("y * 2");
    ASSERT_TRUE(dlg.apply());
    ASSERT_EQ(right.series().size(), 2u);
    EXPECT_EQ(y_of(*right.series()[1]), (std::vector<float>{24, 24, 22, 22}));

    dlg.set_formula("speed - volts");
    ASSERT_TRUE(dlg.formula_valid()) << dlg.validation_error();
    ASSERT_TRUE(dlg.apply());
    EXPECT_EQ(y_of(*p.top->series().back()), (std::vector<float>{-12, -10, -7, -5}));
}

// x in milliseconds, as its axis label says: deriv, integ and lowpass read
// seconds.  The cutoff of 5 Hz let everything through.
TEST(SeriesTransformDialog, FunctionsOfTimeReadTheUnitOfTheXAxis)
{
    Figure              fig;
    Axes&               ax = fig.subplot(1, 1, 1);
    std::vector<double> ms(400);
    std::vector<double> y(400);
    for (size_t i = 0; i < ms.size(); ++i)
    {
        ms[i] = 5.0 * static_cast<double>(i);   // 200 Hz
        y[i]  = std::sin(2.0 * 3.14159265358979 * 40.0 * 1e-3 * ms[i]);
    }
    ax.line(ms, y).label("sig");
    ax.xlabel("t_ms");
    const auto range = [&](const char* formula)
    {
        ui::CustomTransformDialog dlg;
        dlg.open(&fig);
        dlg.set_formula(formula);
        EXPECT_TRUE(dlg.formula_valid()) << dlg.validation_error();
        const auto p = dlg.preview();
        EXPECT_TRUE(dlg.apply());
        double lo = 0.0;
        double hi = 0.0;
        for (const float v : y_of(*ax.series().back()))
        {
            lo = std::min(lo, static_cast<double>(v));
            hi = std::max(hi, static_cast<double>(v));
        }
        EXPECT_NEAR(p.hi, hi, 1e-3 * std::abs(hi)) << "the preview";
        ax.remove_series(ax.series().size() - 1);
        return hi - lo;
    };
    EXPECT_LT(range("lowpass(y, 5)"), 0.6);
    EXPECT_LT(range("integ(y)"), 0.02);    // 2 / (2 pi 40), in seconds
    EXPECT_GT(range("deriv(y)"), 300.0);   // 2 pi 40 per second
    ax.xlabel("Time [s]");
    EXPECT_GT(range("lowpass(y, 5)"), 1.8);
}

TEST(SeriesTransformApply, FftReadsTheUnitOfTheXAxis)
{
    Figure              fig;
    Axes&               ax = fig.subplot(1, 1, 1);
    std::vector<double> ms(400);
    std::vector<double> y(400);
    for (size_t i = 0; i < ms.size(); ++i)
    {
        ms[i] = 1.7e12 + 5.0 * static_cast<double>(i);   // 200 Hz
        y[i]  = std::sin(2.0 * 3.14159265358979 * 12.5 * 5e-3 * static_cast<double>(i));
    }
    auto& s = ax.line(ms, y);
    ax.xlabel("Time (ms)");
    const auto r = apply_series_transform({{&ax, &s}},
                                          registry_spec("FFT"),
                                          SeriesTransformMode::NewSubplot,
                                          nullptr,
                                          hooks_for(fig));
    ASSERT_EQ(r.created.size(), 1u);
    const auto*  out  = dynamic_cast<const LineSeries*>(r.created[0]);
    const auto   mag  = out->y_data();
    const auto   peak = std::max_element(mag.begin(), mag.end()) - mag.begin();
    const double hz   = out->x_offset() + detail::stored_x(*out)[static_cast<size_t>(peak)];
    EXPECT_NEAR(hz, 12.5, 0.5);
}

// x in a formula is the x of the sample, not one relative to an origin the
// series is stored with (dates, any large x).
TEST(SeriesTransformDialog, XIsTheXOfTheSample)
{
    Figure                    fig;
    Axes&                     ax   = fig.subplot(1, 1, 1);
    const std::vector<double> time = {1735776000.0, 1735862400.0, 1735948800.0};
    auto&                     s    = ax.line(time, std::vector<double>{10, 20, 30});
    s.label("price");
    ASSERT_NE(s.x_offset(), 0.0) << "stored as it is: this tests nothing";
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    for (const char* formula : {"y * 0 + x", "y * 0 + s0_x"})
    {
        dlg.set_formula(formula);
        ASSERT_TRUE(dlg.apply()) << formula;
        const Series& out = *ax.series()[1];
        ASSERT_EQ(detail::stored_y(out).size(), 3u);
        for (size_t i = 0; i < 3; ++i)
            EXPECT_DOUBLE_EQ(out.y_offset() + detail::stored_y(out)[i], time[i]) << formula;
        ax.remove_series(1);
    }

    // A formula that computes x: one hour later.
    dlg.set_formula("x + 3600");
    dlg.set_computes_x(true);
    ASSERT_TRUE(dlg.apply());
    const Series& later = *ax.series()[1];
    for (size_t i = 0; i < 3; ++i)
        EXPECT_DOUBLE_EQ(later.x_offset() + detail::stored_x(later)[i], time[i] + 3600.0);
}

// A result too large for a float is no gap.
TEST(SeriesTransformApply, ALargeResultOfFloatsKeepsItsValue)
{
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    auto&      s  = add_line(ax, "a", {0, 1, 2}, {1, 50, 100});
    const auto r  = apply_series_transform({{&ax, &s}},
                                          registry_spec("exp"),
                                          SeriesTransformMode::Copy,
                                          nullptr);
    EXPECT_EQ(r.gaps, 0u);
    ASSERT_EQ(r.created.size(), 1u);
    const Series& out = *r.created[0];
    EXPECT_DOUBLE_EQ(out.y_offset() + detail::stored_y(out)[2], std::exp(100.0));
}

// Two of three selected: the dialog used to fall back to the whole plot.
TEST(SeriesTransformDialog, PreselectKeepsExactlyTheSelectedSeries)
{
    TwoPlots p;
    add_line(*p.top, "third", {0, 1}, {0, 1});
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    ui::SelectionContext sel;
    sel.select_series(&p.fig, p.top, 0, p.accel, 1);
    sel.add_series(&p.fig, p.bottom, p.bottom, 1, p.temp, 0);
    dlg.preselect(resolve_transform_targets(sel, &p.fig, nullptr));
    const auto targets = dlg.current_targets();
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].series, p.accel);
    EXPECT_EQ(targets[1].series, p.temp);
    EXPECT_EQ(dlg.starters().front(), "accel - temp");
}

// What a series button inserts always means that series.
TEST(SeriesTransformDialog, InsertedNamesMeanTheirSeries)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    const std::vector<std::string>
        labels{"speed", "", "x", "pi", "speed", "[deg]", "s0_y", "2nd run", "\xC2\xB0", "sin"};
    for (size_t k = 0; k < labels.size(); ++k)
        add_line(ax, labels[k], {0, 1}, {static_cast<float>(k), static_cast<float>(k)});
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    EXPECT_EQ(dlg.insert_name(0), "speed");
    EXPECT_EQ(dlg.insert_name(1), "s1_y");
    EXPECT_EQ(dlg.insert_name(4), "s4_y") << "the first series has this name";
    EXPECT_EQ(dlg.insert_name(5), "deg");
    for (size_t k = 0; k < labels.size(); ++k)
    {
        dlg.set_formula(dlg.insert_name(k));
        ASSERT_TRUE(dlg.formula_valid()) << dlg.insert_name(k) << ": " << dlg.validation_error();
        const auto p = dlg.preview();
        ASSERT_EQ(p.y.size(), 2u);
        EXPECT_FLOAT_EQ(p.y[0], static_cast<float>(k)) << dlg.insert_name(k);
    }
}

TEST(SeriesTransformDialog, TextIsInsertedAtTheCursor)
{
    auto insert = [](std::string f, size_t begin, size_t end, const std::string& text)
    {
        const size_t at = ui::insert_into_formula(f, begin, end, text);
        return f.substr(0, at) + "|" + f.substr(at);
    };
    EXPECT_EQ(insert("", 0, 0, "a"), "a|");
    EXPECT_EQ(insert("a - ", 4, 4, "b"), "a - b|");
    EXPECT_EQ(insert("a", 1, 1, "b"), "a + b|");
    EXPECT_EQ(insert("a ", 2, 2, "b"), "a + b|");
    EXPECT_EQ(insert("abs()", 4, 4, "a"), "abs(a|)");
    EXPECT_EQ(insert("max(, 1)", 4, 4, "a"), "max(a|, 1)");
    EXPECT_EQ(insert("a - b", 0, 1, "c"), "c| - b") << "replaces the selection";
    EXPECT_EQ(insert("b", 0, 0, "a"), "a| + b");
    EXPECT_EQ(insert("y > 0 ? y : 0", 8, 9, "a"), "y > 0 ? a| : 0");
    EXPECT_EQ(insert("a", 9, 12, "b"), "a + b|") << "past the end";

    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    dlg.set_formula("abs()");
    dlg.set_cursor(4, 4);
    dlg.insert_at_cursor("speed");
    dlg.insert_at_cursor("accel");
    EXPECT_EQ(dlg.formula(), "abs(speed + accel)");
}

TEST(SeriesTransformDialog, PreviewIsWhatApplyGives)
{
    TwoPlots p;
    p.speed->x_offset(1.7e9);
    p.speed->y_offset(1.0);
    p.accel->visible(false);
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    dlg.set_formula("sqrt(y - 3) + x");
    const auto preview = dlg.preview();
    EXPECT_EQ(preview.source, "speed");
    EXPECT_EQ(preview.samples, 4u);
    EXPECT_EQ(preview.gaps, 1u);
    ASSERT_TRUE(dlg.apply());
    const Series& out     = *p.top->series()[1];
    const auto    applied = detail::stored_y(out);
    ASSERT_EQ(applied.size(), preview.y.size());
    EXPECT_TRUE(std::isnan(applied[0]) && std::isnan(preview.y[0]));
    for (size_t i = 1; i < applied.size(); ++i)
        EXPECT_NEAR(out.y_offset() + applied[i], preview.y[i], 1e-6);
}

// Two values of a parameter can give the same range: the RMS tells which is better.
TEST(SeriesTransformDialog, ThePreviewSaysTheRmsOfTheResult)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    dlg.set_formula("speed - accel");   // 0, 1, 0, -3
    EXPECT_DOUBLE_EQ(dlg.preview().rms, std::sqrt(2.5));
    EXPECT_EQ(ui::formula_preview_text(dlg.preview(), true), "Result: -3 to 1, RMS 1.581");

    dlg.set_formula("sqrt(speed - 2.5)");   // two gaps, then the roots of 1.5 and 3.5
    EXPECT_NEAR(dlg.preview().rms, std::sqrt(2.5), 1e-12);
    EXPECT_EQ(ui::formula_preview_text(dlg.preview(), true),
              "Result: 1.225 to 1.871, RMS 1.581, with 2 of 4 samples left as gaps");

    dlg.set_formula("speed * 0");
    EXPECT_EQ(dlg.preview().rms, 0.0);
    // Their squares are no doubles.
    dlg.set_formula("speed * 0 - 3e200");
    EXPECT_NEAR(dlg.preview().rms / 3e200, 1.0, 1e-12);
    dlg.set_formula("speed * 0 + 3e-200");
    EXPECT_NEAR(dlg.preview().rms / 3e-200, 1.0, 1e-12);

    dlg.set_formula("y * 2");
    EXPECT_TRUE(
        ui::formula_preview_text(dlg.preview(), false).starts_with("Result for speed: 0 to"))
        << ui::formula_preview_text(dlg.preview(), false);
    dlg.set_formula("speed * 0 + sqrt(-1)");
    EXPECT_EQ(ui::formula_preview_text(dlg.preview(), true), "No sample of speed has a value");
}

// A formula of named series has the times of all of them, in the preview and
// as a preset too; one of y keeps the times of the series it transforms.
TEST(SeriesTransformDialog, OneResultHasTheTimesOfEverySeriesItNames)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    auto&  a  = add_line(ax, "a", {0, 1}, {10, 20});
    add_line(ax, "b", {0, 0.25f, 1}, {4, 5, 8});
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    dlg.set_formula("a - b");
    const auto preview = dlg.preview();
    EXPECT_EQ(preview.samples, 3u);
    EXPECT_EQ(preview.x, (std::vector<double>{0, 0.25, 1}));
    EXPECT_EQ(preview.y, (std::vector<double>{6, 7.5, 12}));
    ASSERT_TRUE(dlg.apply());
    const auto* out = dynamic_cast<const LineSeries*>(ax.series().back().get());
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(to_vec(out->x_data()), (std::vector<float>(preview.x.begin(), preview.x.end())));
    EXPECT_EQ(to_vec(out->y_data()), (std::vector<float>(preview.y.begin(), preview.y.end())));

    const std::string name = "MergedPreset_test";
    ASSERT_TRUE(ui::register_formula_preset(name, "a - b", false, &fig));
    apply_series_transform({{&ax, &a}}, registry_spec(name), SeriesTransformMode::Copy, nullptr);
    EXPECT_EQ(y_of(*ax.series().back()), (std::vector<float>(preview.y.begin(), preview.y.end())));
    TransformRegistry::instance().unregister_transform(name);
    clear_origin_transform(name);

    ui::SelectionContext sel;
    sel.select_series(&fig, &ax, 0, &a, 0);
    dlg.preselect(resolve_transform_targets(sel, &fig, nullptr));
    dlg.set_formula("y - b");
    EXPECT_EQ(dlg.preview().y, (std::vector<double>{6, 12}));
}

// Data replaced by as many samples (an animation) is new data; it is computed
// again at most four times a second.
TEST(SeriesTransformDialog, ShownPreviewFollowsTheData)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    dlg.set_formula("speed * 2");
    EXPECT_EQ(dlg.shown_preview(10.0).y, (std::vector<double>{0, 4, 8, 12}));
    dynamic_cast<LineSeries*>(p.speed)->set_y(std::vector<float>{1, 1, 1, 1});
    EXPECT_EQ(dlg.shown_preview(10.1).y, (std::vector<double>{0, 4, 8, 12}));
    EXPECT_EQ(dlg.shown_preview(10.5).y, (std::vector<double>{2, 2, 2, 2}));
    p.speed->y_offset(3.0);
    EXPECT_EQ(dlg.shown_preview(11.0).y, (std::vector<double>{8, 8, 8, 8}));
    dlg.set_formula("speed * 3");
    EXPECT_EQ(dlg.shown_preview(11.0).y, (std::vector<double>{12, 12, 12, 12}));
}

TEST(SeriesTransformDialog, PreviewOfALongSeriesIsBounded)
{
    Figure             fig;
    std::vector<float> x(ui::FormulaPreview::MAX_SAMPLES + 5000);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(i);
    add_line(fig.subplot(1, 1, 1), "long", x, x);
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    dlg.set_formula("long * 2");
    const auto preview = dlg.preview();
    EXPECT_EQ(preview.samples, x.size());
    EXPECT_EQ(preview.y.size(), ui::FormulaPreview::MAX_SAMPLES);
    EXPECT_EQ(preview.gaps, 0u);
}

TEST(SeriesTransformDialog, ReferenceLinesAndEmptySeriesAreNotOffered)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.line().label("empty");
    ui::CustomTransformDialog dlg;
    dlg.open(&fig);
    dlg.set_formula("y * 2");
    EXPECT_TRUE(dlg.current_targets().empty());
    EXPECT_FALSE(dlg.apply());
    dlg.set_formula("empty * 2");
    EXPECT_TRUE(dlg.formula_valid());
    EXPECT_FALSE(dlg.apply());
    EXPECT_EQ(ax.series().size(), 1u);
}

// A preset of other series, run from the menu on two selected series, made
// the same series twice.
TEST(SeriesTransformDialog, OneResultPresetGivesOneSeriesFromTheMenu)
{
    const std::string name = "OneResultPreset_test";
    TwoPlots          p;
    ASSERT_TRUE(ui::register_formula_preset(name, "speed - accel", false, &p.fig));
    const auto result = apply_series_transform({{p.top, p.speed}, {p.top, p.accel}},
                                               registry_spec(name),
                                               SeriesTransformMode::Copy,
                                               nullptr);
    EXPECT_EQ(result.applied, 1u);
    EXPECT_EQ(p.top->series().back()->label(), name);
    TransformRegistry::instance().unregister_transform(name);
    clear_origin_transform(name);
}

// A saved cross-series preset applied from the Transforms menu matched s0 by
// time but without the target's x offset, so on a datetime series (offset in
// the 1e9 range) every sample was out of range and the result was NaN.
TEST(SeriesTransformDialog, SavedCrossSeriesPresetKeepsTheTimeOrigin)
{
    const std::string name = "CrossPresetOrigin_test";
    Figure            fig;
    Axes&             ax = fig.subplot(1, 1, 1);
    auto&             s  = add_line(ax, "alt", {0, 1, 2}, {10, 20, 30});
    s.x_offset(1.7e9);
    ASSERT_TRUE(ui::register_formula_preset(name, "s0_y * 2", false, &fig));

    apply_series_transform({{&ax, &s}}, registry_spec(name), SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(ax.series().size(), 2u);
    const auto* out = dynamic_cast<const LineSeries*>(ax.series()[1].get());
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(to_vec(out->y_data()), (std::vector<float>{20, 40, 60}));

    TransformRegistry::instance().unregister_transform(name);
    clear_origin_transform(name);
}

// A pressure is stored as small numbers relative to its y offset, which the
// preset's copy of the series dropped: "pressure_pa - 101325" gave -101325.
TEST(SeriesTransformDialog, APresetOfANamedSeriesGivesWhatApplyGives)
{
    const std::string         name     = "PresetOffset_test";
    const std::vector<double> time     = {1.7e9, 1.7e9 + 1, 1.7e9 + 2, 1.7e9 + 3};
    const std::vector<double> pressure = {101325.125, 101325.5, 101325.75, 101326.125};
    for (const char* formula : {"pressure_pa - 101325", "s0_y - 101325", "y + pressure_pa"})
    {
        SCOPED_TRACE(formula);
        Figure fig;
        Axes&  ax = fig.subplot(1, 1, 1);
        auto&  s  = ax.line(time, pressure);
        s.label("pressure_pa");
        ASSERT_NE(s.x_offset(), 0.0);
        ASSERT_NE(s.y_offset(), 0.0) << "stored as they are: this tests nothing";

        ui::CustomTransformDialog dlg;
        dlg.open(&fig);
        dlg.set_formula(formula);
        ASSERT_TRUE(dlg.apply());
        ASSERT_EQ(ax.series().size(), 2u);
        const Series& applied = *ax.series()[1];

        ASSERT_TRUE(ui::register_formula_preset(name, formula, false, &fig));
        const auto result = apply_series_transform({{&ax, &s}},
                                                   registry_spec(name),
                                                   SeriesTransformMode::Copy,
                                                   nullptr);
        TransformRegistry::instance().unregister_transform(name);
        clear_origin_transform(name);
        ASSERT_EQ(result.created.size(), 1u);
        const Series& preset = *result.created[0];

        ASSERT_EQ(detail::stored_y(applied).size(), 4u);
        ASSERT_EQ(detail::stored_y(preset).size(), 4u);
        for (size_t i = 0; i < 4; ++i)
        {
            const double expected = formula[0] == 'y' ? 2.0 * pressure[i] : pressure[i] - 101325.0;
            EXPECT_DOUBLE_EQ(applied.y_offset() + detail::stored_y(applied)[i], expected);
            EXPECT_DOUBLE_EQ(preset.y_offset() + detail::stored_y(preset)[i], expected);
            EXPECT_DOUBLE_EQ(preset.x_offset() + detail::stored_x(preset)[i], time[i]);
        }
    }
}

// The preset keeps a copy of the series: it works after they are gone.
TEST(SeriesTransformDialog, APresetOfANamedSeriesOutlivesTheSeries)
{
    const std::string name = "PresetCopy_test";
    {
        Figure fig;
        add_line(fig.subplot(1, 1, 1), "base", {0, 1, 2}, {1, 2, 3}).y_offset(100.0);
        ASSERT_TRUE(ui::register_formula_preset(name, "y - base", false, &fig));
    }
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    auto&  s  = add_line(ax, "other", {0, 1, 2}, {111, 122, 133});
    apply_series_transform({{&ax, &s}}, registry_spec(name), SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(y_of(*ax.series().back()), (std::vector<float>{10, 20, 30}));
    TransformRegistry::instance().unregister_transform(name);
    clear_origin_transform(name);
}

// S5-33: Save Preset keeps the preset in the settings (so it is back after a
// restart), Delete removes it, and a saved preset is registered again from the
// settings.
TEST(SeriesTransformDialog, PresetsAreSavedAndDeleted)
{
    using ui::settings::SettingsStore;
    const std::string name = "ToFahrenheit_test_s5_33";
    TwoPlots          p;
    SettingsStore     store;
    int               saves = 0;
    store.set_on_change([&]() { ++saves; });

    ui::CustomTransformDialog dlg;
    dlg.set_settings_store(&store);
    dlg.open(&p.fig);
    dlg.set_name(name);
    dlg.set_formula("y * 1.8 + 32");
    ASSERT_TRUE(dlg.formula_valid());
    dlg.save_preset();
    ASSERT_EQ(store.data().formula_presets.size(), 1u);
    EXPECT_EQ(store.data().formula_presets[0].name, name);
    EXPECT_EQ(store.data().formula_presets[0].formula, "y * 1.8 + 32");
    EXPECT_EQ(saves, 1);
    EXPECT_NE(dlg.preset_status().find("Transforms menu"), std::string::npos);

    // Saving under the same name replaces it (edit).
    dlg.set_formula("(y - 32) / 1.8");
    dlg.save_preset();
    ASSERT_EQ(store.data().formula_presets.size(), 1u);
    EXPECT_EQ(store.data().formula_presets[0].formula, "(y - 32) / 1.8");

    // A preset that reads other series is for this session only.
    dlg.set_name(name + "_cross");
    dlg.set_formula("y - s0_y");
    dlg.save_preset();
    EXPECT_EQ(store.data().formula_presets.size(), 1u);
    TransformRegistry::instance().unregister_transform(name + "_cross");

    // Round trip through the settings file, then register it as at start-up.
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_formula_presets_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    std::filesystem::remove(path);
    ASSERT_EQ(loaded.data().formula_presets, store.data().formula_presets);

    dlg.delete_preset(name);
    EXPECT_TRUE(store.data().formula_presets.empty());
    DataTransform xform;
    EXPECT_FALSE(TransformRegistry::instance().get_transform(name, xform));

    const auto& preset = loaded.data().formula_presets[0];
    ASSERT_TRUE(ui::register_formula_preset(preset.name, preset.formula, preset.to_x));
    ASSERT_TRUE(TransformRegistry::instance().get_transform(name, xform));
    std::vector<float> xs{0.0f}, ys{212.0f}, rx, ry;
    xform.apply_y(xs, ys, rx, ry);
    ASSERT_EQ(ry.size(), 1u);
    EXPECT_NEAR(ry[0], 100.0f, 1e-4f);
    TransformRegistry::instance().unregister_transform(name);
}

// An axes added or removed while the dialog is open (an undo, another
// window's ops) changes the layout its indices name; draw() closes on it.
// draw() itself needs an ImGui context (it calls ImGui first), so only the
// detection is checked here.
TEST(SeriesTransformDialog, DetectsAnAxesRemovedWhileOpen)
{
    TwoPlots                  p;
    ui::CustomTransformDialog dlg;
    dlg.open(&p.fig);
    EXPECT_FALSE(dlg.layout_changed());

    p.fig.axes_mut().pop_back();
    EXPECT_TRUE(dlg.layout_changed());
}

TEST(SeriesTransformSetting, PluginScanDirsRoundTrip)
{
    using ui::settings::SettingsStore;
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_plugin_dirs_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    {
        SettingsStore store;
        store.data_mut().plugin_scan_dirs = {"/opt/my plugins", "C:\\plugins"};
        ASSERT_TRUE(store.save(path.string()));
    }
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    std::filesystem::remove(path);
    EXPECT_EQ(loaded.data().plugin_scan_dirs,
              (std::vector<std::string>{"/opt/my plugins", "C:\\plugins"}));
}
#endif

// S5-23: the Transforms menu groups its items, names them consistently and
// says what each does; Identity is not in it, plugin transforms come last.
TEST(SeriesTransformMenu, GroupsAndNamesTheTransforms)
{
    auto& reg = TransformRegistry::instance();
    reg.register_transform("Zz Test Smooth", [](float v) { return v; }, "test plugin item");
    const auto groups = transform_menu_groups(reg.available_transforms());
    reg.unregister_transform("Zz Test Smooth");

    std::vector<std::string> headings;
    for (const auto& g : groups)
        headings.push_back(g.heading);
    ASSERT_EQ(headings,
              (std::vector<std::string>{"Math", "Scale", "Calculus", "Signal", "Plugins"}));

    auto find = [&](const std::string& name) -> std::pair<std::string, TransformMenuEntry>
    {
        for (const auto& g : groups)
            for (const auto& e : g.entries)
                if (e.name == name)
                    return {g.heading, e};
        return {"<none>", {}};
    };
    EXPECT_EQ(find("Identity").first, "<none>");
    EXPECT_EQ(find("sin").first, "Math");
    EXPECT_EQ(find("sin").second.label, "Sin");
    EXPECT_FALSE(find("sin").second.tooltip.empty());
    EXPECT_EQ(find("CumulativeSum").first, "Calculus");
    EXPECT_EQ(find("CumulativeSum").second.label, "Cumulative Sum");
    EXPECT_EQ(find("Normalize").second.label, "Normalize 0-1");
    EXPECT_EQ(find("Scale").second.label, "Scale...");
    EXPECT_TRUE(find("Scale").second.asks_parameters);
    EXPECT_EQ(find("FFT").first, "Signal");
    EXPECT_EQ(find("Zz Test Smooth").first, "Plugins");
    EXPECT_EQ(find("Zz Test Smooth").second.tooltip, "test plugin item");
    // Math starts with the everyday ones, whatever order the registry has.
    EXPECT_EQ(groups.front().entries.front().name, "Abs");
}

// QA S2-09: one naming style, the app's menu style (Title Case, as in
// "Custom Formula..." above them): "Square root" and "Cumulative sum" were
// sentence case next to "Custom Formula...".
TEST(TransformMenu, BuiltInLabelsAreTitleCase)
{
    const auto groups = transform_menu_groups(TransformRegistry::instance().available_transforms());
    int        checked = 0;
    for (const auto& g : groups)
    {
        if (g.heading == "Plugins")
            continue;   // named by their authors
        for (const auto& e : g.entries)
        {
            size_t start = 0;
            while (start < e.label.size())
            {
                const size_t end = e.label.find(' ', start);
                const auto   word =
                    e.label.substr(start,
                                   end == std::string::npos ? std::string::npos : end - start);
                if (!word.empty() && std::isalpha(static_cast<unsigned char>(word[0])))
                {
                    EXPECT_TRUE(std::isupper(static_cast<unsigned char>(word[0])))
                        << "\"" << e.label << "\"";
                }
                if (end == std::string::npos)
                    break;
                start = end + 1;
            }
            ++checked;
        }
    }
    EXPECT_GT(checked, 15);
}

// ─── Transforms as commands ──────────────────────────────────────────────────

TEST(TransformCommands, IdsAreStable)
{
    // Shortcuts are saved by these.
    EXPECT_EQ(transform_command_id("Derivative"), "transform.derivative");
    EXPECT_EQ(transform_command_id("CumulativeSum"), "transform.cumulative_sum");
    EXPECT_EQ(transform_command_id("FFT"), "transform.fft");
    EXPECT_EQ(transform_command_id("Log10"), "transform.log10");
    EXPECT_EQ(transform_command_id("sqrt"), "transform.sqrt");
    EXPECT_EQ(transform_command_id("My filter"), "transform.custom.My filter");
    EXPECT_EQ(combine_command_id(SeriesCombineOp::ReverseDifference),
              "transform.combine.reverse_difference");
}

TEST(TransformCommands, OneForEachTransformAndGoneWithIt)
{
    CommandRegistry          reg;
    std::vector<std::string> applied;
    std::string              reason = "Select a series first";
    TransformCommandActions  actions;
    actions.apply               = [&](const std::string& name) { applied.push_back(name); };
    actions.apply_unavailable   = [&]() { return reason; };
    actions.combine             = [&](SeriesCombineOp) { applied.emplace_back("combine"); };
    actions.combine_unavailable = [](SeriesCombineOp) { return std::string(); };
    actions.filter = [&](data::FilterKind kind) { applied.emplace_back(filter_info(kind).name); };
    actions.custom_formula     = [] {};
    actions.dialog_unavailable = []() { return std::string(); };

    sync_transform_commands(reg, {"Identity", "Scale", "Derivative", "My filter"}, actions);
    EXPECT_EQ(reg.find("transform.identity"), nullptr);
    ASSERT_NE(reg.find("transform.scale"), nullptr);
    EXPECT_EQ(reg.find("transform.scale")->label, "Transform: Scale...");
    EXPECT_EQ(reg.find("transform.scale")->category, "Transforms");
    ASSERT_NE(reg.find("transform.custom.My filter"), nullptr);

    EXPECT_TRUE(reg.execute("transform.derivative"));
    EXPECT_TRUE(applied.empty()) << "nothing to apply it to";
    reason.clear();
    EXPECT_TRUE(reg.execute("transform.derivative"));
    EXPECT_TRUE(reg.execute("transform.custom.My filter"));
    EXPECT_TRUE(reg.execute("transform.low_pass"));
    EXPECT_TRUE(reg.execute("transform.combine.sum"));
    EXPECT_EQ(applied,
              (std::vector<std::string>{"Derivative", "My filter", "Low-pass", "combine"}));

    // Each filter, those that ask for something with three dots.
    ASSERT_NE(reg.find("transform.moving_average"), nullptr);
    EXPECT_EQ(reg.find("transform.moving_average")->label, "Transform: Moving Average Filter...");
    ASSERT_NE(reg.find("transform.detrend"), nullptr);
    EXPECT_EQ(reg.find("transform.detrend")->label, "Transform: Detrend");

    sync_transform_commands(reg, {"Scale", "Derivative"}, actions);
    EXPECT_EQ(reg.find("transform.custom.My filter"), nullptr);
    EXPECT_NE(reg.find("transform.derivative"), nullptr);
    EXPECT_NE(reg.find("transform.combine.sum"), nullptr);
}

// ─── Filters ─────────────────────────────────────────────────────────────────

namespace
{

data::FilterSettings window_filter(data::FilterKind kind, double window, bool in_samples)
{
    data::FilterSettings f;
    f.kind       = kind;
    f.window     = window;
    f.in_samples = in_samples;
    return f;
}

SeriesTransformSpec filter_spec(const data::FilterSettings&    f,
                                std::shared_ptr<FilterRefusal> refusal = nullptr)
{
    return filter_transform_spec(f, refusal ? refusal : std::make_shared<FilterRefusal>());
}

}   // namespace

TEST(FilterTransform, StepsReadBackTheSame)
{
    for (const FilterInfo& info : filter_infos())
        for (const bool in_samples : {true, false})
            for (const bool zero_phase : {true, false})
            {
                data::FilterSettings f;
                f.kind       = info.kind;
                f.window     = 0.1 + 0.2;   // not a short number
                f.in_samples = in_samples;
                f.frequency  = 1.0 / 3.0;
                f.width      = 0.07;
                f.zero_phase = zero_phase;

                data::FilterSettings read;
                double               unit = 0.0;
                const std::string    step = filter_step(f, 1e-3);
                ASSERT_TRUE(parse_filter_step(step, read, unit)) << step;
                // What the filter does not have is not in the step.
                if (!data::filter_has_window(f.kind))
                {
                    f.window     = data::FilterSettings{}.window;
                    f.in_samples = data::FilterSettings{}.in_samples;
                }
                if (!data::filter_has_frequency(f.kind))
                {
                    f.frequency  = data::FilterSettings{}.frequency;
                    f.zero_phase = data::FilterSettings{}.zero_phase;
                }
                if (f.kind != data::FilterKind::BandStop)
                    f.width = data::FilterSettings{}.width;
                EXPECT_EQ(read, f) << step;
                const bool by_time = data::filter_has_frequency(f.kind)
                                     || (data::filter_has_window(f.kind) && !in_samples);
                EXPECT_EQ(unit, by_time ? 1e-3 : 1.0) << step;
            }
    data::FilterSettings f;
    double               unit = 0.0;
    for (const char* bad : {"Filter",
                            "Filter:Other",
                            "Filter:Median",
                            "Filter:Median:x:samples",
                            "Filter:LowPass:5",
                            "Filter:LowPass:5:1:twice",
                            "Filter:Detrend:1",
                            "Scale:2"})
        EXPECT_FALSE(parse_filter_step(bad, f, unit)) << bad;
}

TEST(FilterTransform, CopiesEachSeriesOnItsOwnAxisAndUndoes)
{
    Figure fig;
    Axes&  ax    = fig.subplot(1, 1, 1);
    Axes&  right = ax.twinx();
    ax.line(std::vector<float>{0, 1, 2, 3, 4}, std::vector<float>{0, 0, 9, 0, 0}).label("a");
    right.line(std::vector<float>{0, 1, 2, 3, 4}, std::vector<float>{0, 0, 90, 0, 0}).label("b");
    Series& a = *ax.series()[0];
    Series& b = *right.series()[0];

    UndoManager          undo;
    SeriesTransformHooks hooks;
    hooks.figure_of   = [&](Axes*) { return &fig; };
    const auto result = apply_series_transform(
        {{&ax, &a}, {&right, &b}},
        filter_spec(window_filter(data::FilterKind::MovingAverage, 3.0, true)),
        SeriesTransformMode::Copy,
        &undo,
        hooks);
    EXPECT_EQ(result.applied, 2u);
    ASSERT_EQ(ax.series().size(), 2u);
    ASSERT_EQ(right.series().size(), 2u);
    const auto& made = dynamic_cast<const LineSeries&>(*right.series()[1]);
    EXPECT_EQ(made.label(), "b \xC2\xB7 moving average 3");
    EXPECT_FLOAT_EQ(static_cast<float>(detail::stored_y(made)[1] + made.y_offset()), 30.0f);
    EXPECT_TRUE(undo.undo());
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(right.series().size(), 1u);
}

// One of the series cannot be filtered: none is, and it is said which.
TEST(FilterTransform, RefusesAllWhenItDoesNotFitOne)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0, 1, 2}, std::vector<float>{1, 2, 3}).label("a");
    ax.line(std::vector<float>{0, 2, 1}, std::vector<float>{1, 2, 3}).label("back");
    UndoManager undo;
    const auto  refusal = std::make_shared<FilterRefusal>();
    const auto  result  = apply_series_transform(
        {{&ax, ax.series()[0].get()}, {&ax, ax.series()[1].get()}},
        filter_spec(window_filter(data::FilterKind::Median, 2.0, false), refusal),
        SeriesTransformMode::Overwrite,
        &undo);
    EXPECT_EQ(result.applied, 0u);
    EXPECT_EQ(ax.series().size(), 2u);
    EXPECT_FALSE(undo.can_undo());
    EXPECT_EQ(refusal->applied, 1u);
    EXPECT_EQ(refusal->why, "x goes back at sample 3. Use a window in samples");
}

// A window of 0.2 s on an axis in milliseconds, and what the layout applies to
// the same column again.
TEST(FilterTransform, TheStepGivesTheSameSamples)
{
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x;
    std::vector<float> y;
    for (int i = 0; i < 500; ++i)
    {
        x.push_back(static_cast<float>(i * 10));
        y.push_back(std::sin(0.05f * static_cast<float>(i)) + (i % 7 == 0 ? 1.0f : 0.0f));
    }
    ax.line(x, y).label("a");
    ax.xlabel("Time (ms)");
    ax.series()[0]->set_data_binding("csv://log.csv?x=t#a");

    data::FilterSettings low;
    low.kind      = data::FilterKind::LowPass;
    low.frequency = 3.0;
    for (const data::FilterSettings& f : {window_filter(data::FilterKind::Gaussian, 0.2, false),
                                          window_filter(data::FilterKind::Median, 5.0, true),
                                          low})
    {
        const auto result = apply_series_transform({{&ax, ax.series()[0].get()}},
                                                   filter_spec(f),
                                                   SeriesTransformMode::Copy,
                                                   nullptr);
        ASSERT_EQ(result.created.size(), 1u);
        const auto binding = parse_data_binding(result.created[0]->data_binding());
        ASSERT_TRUE(binding) << result.created[0]->data_binding();
        EXPECT_EQ(binding->steps, filter_step(f, 1e-3));

        std::vector<double> again_x(x.begin(), x.end());
        std::vector<double> again_y(y.begin(), y.end());
        std::string         error;
        ASSERT_TRUE(apply_steps(binding->steps, again_x, again_y, error)) << error;
        const auto made = detail::stored_y(*result.created[0]);
        ASSERT_EQ(made.size(), again_y.size());
        for (std::size_t i = 0; i < made.size(); ++i)
            ASSERT_NEAR(made[i] + result.created[0]->y_offset(), again_y[i], 1e-6) << i;
    }

    // The file has another rate now: the filter says so.
    std::vector<double> slow_x{0.0, 1000.0, 2000.0};
    std::vector<double> slow_y{1.0, 2.0, 3.0};
    std::string         error;
    EXPECT_FALSE(apply_steps(filter_step(low, 1e-3), slow_x, slow_y, error));
    EXPECT_EQ(error, "low-pass 3 Hz: 3 Hz is too high for 1 samples per second: at most 0.45 Hz");
}

#ifdef SPECTRA_USE_IMGUI

// The preview is the filter itself on what the plot shows.
TEST(FilterDialog, ACutoffIsNoFrequencyToTakeOut)
{
    FilterDialog dialog;
    dialog.open(data::FilterKind::LowPass);
    data::FilterSettings settings;
    settings.kind      = data::FilterKind::LowPass;
    settings.frequency = 1.0;
    dialog.set_settings(settings);
    // 1000 samples per second: the hum of the mains.
    dialog.open(data::FilterKind::BandStop);
    dialog.choose_defaults(0.001);
    EXPECT_EQ(dialog.settings().frequency, 50.0);
    EXPECT_EQ(dialog.settings().width, 5.0);
    dialog.open(data::FilterKind::HighPass);
    dialog.choose_defaults(0.001);
    EXPECT_EQ(dialog.settings().frequency, 1.0);
    // Too high for this one.
    dialog.choose_defaults(1.0);
    EXPECT_EQ(dialog.settings().frequency, 0.1);
}

TEST(FilterDialog, ThePreviewIsWhatApplyGives)
{
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x;
    std::vector<float> y;
    for (int i = 0; i < 400; ++i)
    {
        x.push_back(static_cast<float>(i) * 0.25f);
        y.push_back(static_cast<float>((i * 37) % 11));
    }
    LineSeries& line = add_line(ax, "a", x, y);
    ax.xlim(25.0, 50.0);

    data::FilterSettings applied;
    std::string          answer;
    FilterDialog         dialog;
    FilterDialog::Host   host;
    host.targets = [&]() { return SeriesTransformTargets{{{&ax, &line}}, true, &ax}; };
    host.apply   = [&](const auto&, const data::FilterSettings& s)
    {
        applied = s;
        return answer;
    };
    dialog.set_host(host);
    dialog.open(data::FilterKind::Median);
    data::FilterSettings settings;
    settings.kind   = data::FilterKind::Median;
    settings.window = 6.0;   // as many before a sample as after it: 7
    dialog.set_settings(settings);

    const auto& p = dialog.shown_preview({&ax, &line}, 0.0);
    EXPECT_EQ(p.problem, "");
    EXPECT_NEAR(p.step, 0.25, 1e-9);
    ASSERT_EQ(p.x.size(), 101u);
    ASSERT_EQ(p.result.size(), 101u);
    std::vector<double> whole;
    std::string         error;
    ASSERT_TRUE(
        data::apply_filter(dialog.settings(), 1.0, line.x_data(), line.y_data(), whole, error));
    for (std::size_t i = 0; i < p.result.size(); ++i)
        ASSERT_EQ(p.result[i], whole[100 + i]) << i;

    EXPECT_TRUE(dialog.apply());
    EXPECT_EQ(applied.window, 7.0);
    answer = "no";
    EXPECT_FALSE(dialog.apply());

    settings.kind      = data::FilterKind::LowPass;
    settings.frequency = 3.0;   // 4 samples per second
    dialog.set_settings(settings);
    const auto& q = dialog.shown_preview({&ax, &line}, 1.0);
    EXPECT_NE(q.problem, "");
    EXPECT_TRUE(q.result.empty());
}

#endif
