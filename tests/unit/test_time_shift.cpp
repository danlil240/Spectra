// Moving curves in time: the shift of a series, of all curves of a file, what finds it (a
// value passed, the first sample, the best match, cursors, data tips), and that copies,
// layouts and saved figures keep it.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <limits>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/bidi.hpp"
#include "core/data_binding.hpp"
#include "core/legend_layout.hpp"
#include "core/x_unit.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/time_align.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/overlay/measure_math.hpp"
#include "ui/overlay/time_shift_finder.hpp"
#include "ui/overlay/time_shift_panel.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/document_tracker.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{

using Values = std::vector<double>;
using Texts  = std::vector<std::string>;

constexpr double NaN = std::numeric_limits<double>::quiet_NaN();

std::vector<double> times(size_t n, double step, double from = 0.0)
{
    std::vector<double> t(n);
    for (size_t i = 0; i < n; ++i)
        t[i] = from + static_cast<double>(i) * step;
    return t;
}

// A motor that starts at @p start, with a dip after 3 s: not the same shape anywhere else.
double motor(double t, double start)
{
    const double since = t - start;
    if (since < 0.0)
        return 0.0;
    const double dip = std::exp(-(since - 3.0) * (since - 3.0) / 0.1);
    return 100.0 * (1.0 - std::exp(-since)) - 30.0 * dip;
}

std::vector<double> motor(const std::vector<double>& t, double start)
{
    std::vector<double> y(t.size());
    for (size_t i = 0; i < t.size(); ++i)
        y[i] = motor(t[i], start);
    return y;
}

// Three plots of two files and a curve from none.
struct Runs
{
    Figure               figure;
    Figure               second;
    Axes&                speed   = figure.subplot(2, 1, 1);
    Axes&                current = figure.subplot(2, 1, 2);
    Axes&                other   = second.subplot(1, 1, 1);
    std::vector<Figure*> figures{&figure, &second};
    LineSeries*          a1  = nullptr;
    LineSeries*          b1  = nullptr;
    LineSeries*          b2  = nullptr;
    LineSeries*          b3  = nullptr;
    LineSeries*          own = nullptr;
    UndoManager          undo;

    Runs()
    {
        a1  = &add(speed, "speed", "/runs/run1.csv", 6.0);
        b1  = &add(speed, "speed", "/runs/run2.csv", 7.7);
        b2  = &add(current, "current", "/runs/run2.csv", 7.7);
        b3  = &add(other, "speed", "/runs/run2.csv", 7.7);
        own = &current.line(Values{0.0, 1.0}, Values{0.0, 1.0});
        for (Axes* axes : {&speed, &current, &other})
        {
            axes->xlabel("time (s)");
            axes->auto_fit();
        }
    }

    static LineSeries& add(Axes& axes, const char* column, const char* file, double start)
    {
        const auto  t = times(2000, 0.01);
        LineSeries& s = axes.line(t, motor(t, start));
        s.label(column);
        s.set_data_binding(csv_binding_uri(file, "time", column));
        return s;
    }
};

}   // namespace

// ─── The property ───────────────────────────────────────────────────────────

TEST(TimeShift, MovesWhatIsShownAndNoSample)
{
    LineSeries s;
    s.set_x(std::vector<double>{1.7e9, 1.7e9 + 0.25});
    s.set_y(std::vector<double>{1.0, 2.0});
    const double offset   = s.x_offset();
    const auto   stored   = std::vector<float>(s.x_data().begin(), s.x_data().end());
    const auto   revision = s.data_revision();
    s.time_shift(-0.1);
    EXPECT_EQ(s.x_offset(), offset - 0.1);
    EXPECT_EQ(std::vector<float>(s.x_data().begin(), s.x_data().end()), stored);
    EXPECT_EQ(s.data_revision(), revision);
    s.time_shift(0.0);
    EXPECT_EQ(s.x_offset(), offset);
    s.time_shift(NaN);
    EXPECT_EQ(s.time_shift(), 0.0);
}

TEST(TimeShift, StaysWhenNewSamplesOfTheSourceCome)
{
    LineSeries s;
    s.set_x(std::vector<double>{0.0, 1.0});
    s.set_y(std::vector<double>{0.0, 1.0});
    s.time_shift(5.0);
    s.append(2.0, 2.0);
    ASSERT_EQ(s.point_count(), 3u);
    double x = 0.0;
    double y = 0.0;
    ASSERT_TRUE(measure::point_at(s, 2, x, y));
    EXPECT_DOUBLE_EQ(x, 7.0);
    s.set_x(std::vector<double>{1.7e9, 1.7e9 + 1.0, 1.7e9 + 2.0});
    ASSERT_TRUE(measure::point_at(s, 0, x, y));
    EXPECT_DOUBLE_EQ(x, 1.7e9 + 5.0);
}

TEST(TimeShift, OfALongChunkedLineMovesWhatIsFound)
{
    ChunkedLineSeries s;
    for (const float v : {0.0f, 1.0f, 2.0f, 3.0f})
        s.append(v, v);
    s.time_shift(10.0);
    EXPECT_EQ(s.x_offset(), 10.0);
    EXPECT_EQ(align::first_x(s), std::optional(10.0));
}

TEST(TimeShift, CopiesAndPastedSeriesKeepIt)
{
    Figure      figure;
    Axes&       axes = figure.subplot(1, 1, 1);
    LineSeries& s    = axes.line(Values{0.0, 1.0}, Values{0.0, 1.0});
    s.time_shift(1.5);
    EXPECT_EQ(LineSeries(s).time_shift(), 1.5);
    EXPECT_EQ(LineSeries(s).x_offset(), 1.5);
    LineSeries assigned;
    assigned = s;
    EXPECT_EQ(assigned.x_offset(), 1.5);
    const Series* pasted = SeriesClipboard::paste_to(axes, SeriesClipboard::snapshot(s));
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(pasted->time_shift(), 1.5);
    EXPECT_EQ(pasted->x_offset(), 1.5);
}

TEST(TimeShift, ALayoutBringsItAlong)
{
    Runs runs;
    runs.b1->time_shift(-1.7);
    WorkspaceData data = Workspace::capture({&runs.figure}, 0, "dark", false, 0.0f, false);
    Workspace::make_layout(data);
    const std::string text = Workspace::serialize_json(data);
    WorkspaceData     back;
    ASSERT_TRUE(Workspace::deserialize_json(text, back));
    ASSERT_EQ(back.figures.size(), 1u);
    const auto  fig    = Workspace::build_layout_figure(back.figures[0]);
    const auto& series = fig->axes()[0]->series();
    ASSERT_EQ(series.size(), 2u);
    EXPECT_EQ(series[0]->time_shift(), 0.0);
    EXPECT_EQ(series[1]->time_shift(), -1.7);
    // Only where there is one: other versions read the rest.
    EXPECT_EQ(text.find("time_shift"), text.rfind("time_shift"));
}

TEST(TimeShift, ASavedFigureBringsItBack)
{
    Figure      figure;
    Axes&       axes = figure.subplot(1, 1, 1);
    LineSeries& s    = axes.line(Values{1.7e9, 1.7e9 + 1.0}, Values{0.0, 1.0});
    s.label("speed");
    const auto before = series_properties_fingerprint(s);
    s.time_shift(-1.25);
    EXPECT_NE(series_properties_fingerprint(s), before);

    std::ostringstream out;
    FigureSerializer::save(out, figure);
    std::istringstream in(out.str());
    Figure             loaded;
    ASSERT_TRUE(FigureSerializer::load(in, loaded));
    const Series& back = *loaded.axes().front()->series().front();
    EXPECT_EQ(back.time_shift(), -1.25);
    EXPECT_EQ(back.x_offset(), s.x_offset());
}

// ─── The curves of a file ───────────────────────────────────────────────────

TEST(TimeShiftOfAFile, MovesAllOfItsCurvesInOneUndoStep)
{
    Runs             runs;
    const ShiftGroup group = shift_group(runs.figures, *runs.b2);
    EXPECT_EQ(group.name, "run2.csv");
    EXPECT_TRUE(group.is_file);
    EXPECT_EQ(group.figures, 2u);
    ASSERT_EQ(group.curves.size(), 3u);
    EXPECT_EQ(group.curves.front().series, runs.b2);

    ASSERT_TRUE(set_time_shift(&runs.undo, group, -1.7));
    for (const LineSeries* s : {runs.b1, runs.b2, runs.b3})
        EXPECT_EQ(s->time_shift(), -1.7);
    EXPECT_EQ(runs.a1->time_shift(), 0.0);
    EXPECT_EQ(runs.own->time_shift(), 0.0);
    EXPECT_FALSE(set_time_shift(&runs.undo, group, -1.7));

    EXPECT_EQ(runs.undo.undo_count(), 1u);
    EXPECT_EQ(runs.undo.undo_description(), "Shift run2.csv by -1.70 s");
    runs.undo.undo();
    for (const LineSeries* s : {runs.b1, runs.b2, runs.b3})
        EXPECT_EQ(s->x_offset(), 0.0);
    runs.undo.redo();
    for (const LineSeries* s : {runs.b1, runs.b2, runs.b3})
        EXPECT_EQ(s->time_shift(), -1.7);
}

TEST(TimeShiftOfAFile, IsNotThatOfACurveOverAnotherColumnOrOfASpectrum)
{
    Runs runs;
    runs.b2->set_data_binding(csv_binding_uri("/runs/run2.csv", "distance", "current"));
    runs.b3->set_data_binding("csv:///runs/run2.csv?x=time&steps=FFT#speed");
    EXPECT_EQ(shift_group(runs.figures, *runs.b1).curves.size(), 1u);
    EXPECT_FALSE(shift_group(runs.figures, *runs.b3).is_file);
}

TEST(TimeShiftOfAFile, IsFoundByThePathOfTheFile)
{
    Runs runs;
    EXPECT_EQ(shift_group_of_file(runs.figures, "/runs/run2.csv").curves.size(), 3u);
    EXPECT_EQ(shift_group_of_file(runs.figures, "/runs/run1.csv").curves.size(), 1u);
    EXPECT_FALSE(shift_group_of_file(runs.figures, "/runs/run3.csv"));
}

TEST(TimeShiftOfAFile, ACurveFromNoFileMovesAlone)
{
    Runs             runs;
    const ShiftGroup group = shift_group(runs.figures, *runs.own);
    EXPECT_FALSE(group.is_file);
    ASSERT_TRUE(set_time_shift(&runs.undo, group, 2.0));
    EXPECT_EQ(runs.own->time_shift(), 2.0);
    EXPECT_EQ(runs.b2->time_shift(), 0.0);
}

TEST(TimeShiftOfAFile, IsTakenByACurveThatIsPlottedLater)
{
    Runs runs;
    set_time_shift(nullptr, shift_group(runs.figures, *runs.b1), 3.0);
    LineSeries& late  = Runs::add(runs.current, "voltage", "/runs/run2.csv", 7.7);
    LineSeries& other = Runs::add(runs.current, "voltage", "/runs/run1.csv", 6.0);
    take_shift_of_file(runs.figures, runs.current, late);
    take_shift_of_file(runs.figures, runs.current, other);
    EXPECT_EQ(late.time_shift(), 3.0);
    EXPECT_EQ(other.time_shift(), 0.0);
}

TEST(TimeShiftOfAFile, KeepsAViewThatWasZoomedAndFitsTheOthersAgain)
{
    Runs runs;
    runs.speed.xlim(5.0, 8.0);
    const auto fitted = runs.current.x_limits();
    set_time_shift(nullptr, shift_group(runs.figures, *runs.b1), 100.0);
    EXPECT_EQ(runs.speed.x_limits().min, 5.0);
    EXPECT_EQ(runs.speed.x_limits().max, 8.0);
    EXPECT_GT(runs.current.x_limits().max, fitted.max + 50.0);
}

// A view that somebody set wider than the curves, as for the logs of a comparison.
TEST(TimeShiftOfAFile, KeepsACurveInViewThatWasSoAsAWhole)
{
    Runs runs;   // from 0 to 19.99
    for (Axes* axes : {&runs.speed, &runs.current})
        axes->xlim(-1.0, 21.0);
    runs.other.xlim(-1.0, 40.0);
    const ShiftGroup group = shift_group(runs.figures, *runs.b2);
    set_time_shift(&runs.undo, group, 4.0);
    for (const Axes* axes : {&runs.speed, &runs.current})
    {
        EXPECT_EQ(axes->x_limits().min, -1.0);
        EXPECT_EQ(axes->x_limits().max, 25.0);
    }
    EXPECT_EQ(runs.other.x_limits().max, 40.0);   // it is in view there as it is
    set_time_shift(&runs.undo, group, -3.0);
    EXPECT_EQ(runs.speed.x_limits().min, -8.0);
    EXPECT_EQ(runs.speed.x_limits().max, 25.0);
    runs.undo.undo();
    runs.undo.undo();
    EXPECT_EQ(runs.speed.x_limits().min, -1.0);
    EXPECT_EQ(runs.current.x_limits().max, 21.0);
}

// Linked plots show one range, also those that the file is not in.
TEST(TimeShiftOfAFile, GivesPlotsOfOneRangeOneRange)
{
    Runs  runs;
    Axes& alone = runs.figure.subplot(3, 1, 3);
    Runs::add(alone, "speed", "/runs/run1.csv", 6.0);
    runs.b2->set_x(times(1000, 0.01));   // ends before the others
    runs.b2->set_y(std::vector<double>(1000, 1.0));
    for (Axes* axes : {&runs.speed, &runs.current, &alone})
        axes->xlim(0.0, 20.0);
    set_time_shift(nullptr, shift_group(runs.figures, *runs.b1), 5.0);
    for (const Axes* axes : {&runs.speed, &runs.current, &alone})
        EXPECT_EQ(axes->x_limits().max, 25.0);
}

TEST(TimeShiftOfAFile, IsInMillisecondsWhereThePlotIs)
{
    Runs       runs;
    const auto seconds = times(10, 1.0, 1.7e9);
    const auto ms      = times(10, 1000.0, 1.7e12);
    runs.b1->set_x(seconds);
    runs.b1->set_y(std::vector<double>(10, 1.0));
    runs.b2->set_x(ms);
    runs.b2->set_y(std::vector<double>(10, 1.0));
    runs.b3->set_x(seconds);
    runs.b3->set_y(std::vector<double>(10, 1.0));
    set_time_shift(nullptr, shift_group(runs.figures, *runs.b1), 1.5);
    EXPECT_DOUBLE_EQ(runs.b1->time_shift(), 1.5);
    EXPECT_DOUBLE_EQ(runs.b2->time_shift(), 1500.0);
}

TEST(TimeShiftOfAFile, MovesItsStripsOfStatesToo)
{
    Runs         runs;
    StateSeries& mode = runs.current.states(Values{0.0, 7.7, 19.0}, Texts{"IDLE", "RUN", "IDLE"});
    mode.set_data_binding(csv_binding_uri("/runs/run2.csv", "time", "mode"));
    ASSERT_TRUE(set_time_shift(&runs.undo, shift_group(runs.figures, *runs.b1), -1.7));
    EXPECT_EQ(mode.time_shift(), -1.7);
    ASSERT_NE(mode.run_at(6.5), nullptr);
    EXPECT_EQ(mode.state_names().at(static_cast<size_t>(mode.run_at(6.5)->state)), "RUN");
    EXPECT_LE(runs.current.x_limits().min, -1.7) << "the view was fitted, and is again";
    // New samples come with the times of the file.
    mode.append_state(20.0, "FAULT");
    EXPECT_DOUBLE_EQ(mode.x_offset() + mode.x_at(3), 18.3);
    runs.undo.undo();
    EXPECT_EQ(mode.time_shift(), 0.0);

    // One that is plotted later is where the others are.
    set_time_shift(nullptr, shift_group(runs.figures, *runs.b1), 2.0);
    StateSeries& later = runs.other.states(Values{0.0, 1.0}, Texts{"OFF", "ON"});
    later.set_data_binding(csv_binding_uri("/runs/run2.csv", "time", "light"));
    take_shift_of_file(runs.figures, runs.other, later);
    EXPECT_EQ(later.time_shift(), 2.0);
    // The curves have values to line up by.
    EXPECT_EQ(align::curves_of(runs.figures).size(), 5u);
}

// Drawn another way, a curve still moves with the others of its file, and back.
TEST(TimeShiftOfAFile, StaysWithACurveThatIsPlottedAsAnotherKind)
{
    Runs        runs;
    LineSeries& gear = runs.current.line(Values{0.0, 7.7, 19.0}, Values{0.0, 1.0, 0.0});
    gear.set_data_binding(csv_binding_uri("/runs/run2.csv", "time", "gear"));
    const auto group = [&] { return shift_group(runs.figures, *runs.b1); };
    ASSERT_TRUE(set_time_shift(nullptr, group(), -1.7));
    Series* curve = &gear;
    for (const PlotKind kind :
         {PlotKind::States, PlotKind::Line, PlotKind::Scatter, PlotKind::States, PlotKind::Line})
    {
        curve = convert_series_now(runs.current, *curve, kind);
        ASSERT_NE(curve, nullptr) << plot_kind_name(kind);
        EXPECT_EQ(curve->time_shift(), -1.7) << plot_kind_name(kind);
        EXPECT_DOUBLE_EQ(curve->x_offset(), runs.b1->x_offset()) << plot_kind_name(kind);
    }
    ASSERT_TRUE(set_time_shift(nullptr, group(), 0.0));
    EXPECT_EQ(curve->time_shift(), 0.0);
    EXPECT_DOUBLE_EQ(curve->x_offset(), runs.b1->x_offset());
}

TEST(TimeShiftOfAFile, OfStatesAloneGoesByTheirTimes)
{
    Figure       figure;
    Axes&        axes = figure.subplot(1, 1, 1);
    LineSeries&  line = axes.line(Values{0.0, 1.0, 2.0}, Values{0.0, 1.0, 5.0});
    StateSeries& mode = axes.states(Values{4.0, 5.0}, Texts{"IDLE", "RUN"});
    mode.set_data_binding(csv_binding_uri("/runs/run2.csv", "time", "mode"));
    Figure*    figures[] = {&figure};
    const auto all       = align::curves_of(figures);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(align::curve_to_move(all, figures), &line);
    const ShiftGroup group = shift_group(figures, mode);
    ASSERT_TRUE(group);
    align::Question q{.by = align::By::Rise, .moving = &mode, .fixed = &line, .group = &group};
    EXPECT_EQ(align::find_shift(q).why_not, align::NO_VALUES);
    q.by = align::By::Start;
    EXPECT_EQ(align::find_shift(q).add, std::optional(-4.0));
    EXPECT_TRUE(align::partners(all, shift_group(figures, line), nullptr).empty());
}

TEST(TimeShiftOfAFile, GoesWithTheUnitOfATimeAxis)
{
    Figure       figure;
    Axes&        axes = figure.subplot(1, 1, 1);
    LineSeries&  line = axes.line(Values{1.7e12, 1.7e12 + 1000.0}, Values{0.0, 1.0});
    StateSeries& mode = axes.states(Values{1.7e12, 1.7e12 + 1000.0}, Texts{"IDLE", "RUN"});
    line.time_shift(500.0);
    mode.time_shift(500.0);
    set_x_axis_datetime(axes, true);
    EXPECT_DOUBLE_EQ(line.time_shift(), 0.5);
    EXPECT_DOUBLE_EQ(mode.time_shift(), 0.5);
    EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(1), 1.7e9 + 1.5);
    EXPECT_DOUBLE_EQ(mode.x_offset() + mode.x_at(1), 1.7e9 + 1.5);
}

TEST(TimeShiftOfAFile, IsInTheLegend)
{
    Runs runs;
    EXPECT_EQ(legend_layout::entry_label(runs.speed, *runs.b1), "speed");
    runs.b1->time_shift(1.7);
    EXPECT_EQ(legend_layout::entry_label(runs.speed, *runs.b1), "speed, +1.70 s");
    runs.speed.xlabel("time_ms");
    EXPECT_EQ(legend_layout::entry_label(runs.speed, *runs.b1), "speed, +1.70 ms");
    runs.speed.xlabel("");
    EXPECT_EQ(legend_layout::entry_label(runs.speed, *runs.b1), "speed, +1.70");
    runs.speed.xaxis_datetime(true);
    EXPECT_EQ(legend_layout::entry_label(runs.speed, *runs.b1), "speed, +1.70 s");
}

TEST(TimeShiftText, HasTheDigitsThatMatter)
{
    EXPECT_EQ(time_shift_text(1.7, "s"), "+1.70 s");
    EXPECT_EQ(time_shift_text(-0.125, "s"), "-0.125 s");
    EXPECT_EQ(time_shift_text(-12.0, ""), "-12.00");
    EXPECT_EQ(time_shift_text(0.000125, "s"), "+0.000125 s");
    EXPECT_EQ(time_shift_text(86400.0, "s"), "+86400 s");
    EXPECT_EQ(time_shift_text(1.23456, "s"), "+1.235 s");
}

// ─── Other ways to change the x ─────────────────────────────────────────────

TEST(TimeShiftAndTransforms, KeepTheShiftAndTheTimesOfTheSource)
{
    Figure      figure;
    Axes&       axes = figure.subplot(1, 1, 1);
    LineSeries& s    = axes.line(Values{0.0, 1.0, 2.0}, Values{0.0, 1.0, 4.0});
    s.time_shift(10.0);
    SeriesTransformSpec spec;
    ASSERT_TRUE(make_registry_transform_spec("Derivative", spec));
    const auto copy =
        apply_series_transform({{&axes, &s}}, spec, SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(copy.created.size(), 1u);
    EXPECT_EQ(copy.created.front()->time_shift(), 10.0);
    EXPECT_EQ(copy.created.front()->x_offset(), s.x_offset());
    UndoManager undo;
    ASSERT_EQ(
        apply_series_transform({{&axes, &s}}, spec, SeriesTransformMode::Overwrite, &undo).applied,
        1u);
    EXPECT_EQ(s.time_shift(), 10.0);
    double x = 0.0;
    double y = 0.0;
    ASSERT_TRUE(measure::point_at(s, 0, x, y));
    EXPECT_GE(x, 10.0);
    EXPECT_LE(x, 12.0);
    s.time_shift(0.0);
    ASSERT_TRUE(measure::point_at(s, 0, x, y));
    EXPECT_LE(x, 2.0);
    s.time_shift(10.0);
    undo.undo();
    s.time_shift(0.0);
    ASSERT_TRUE(measure::point_at(s, 0, x, y));
    EXPECT_EQ(x, 0.0);
}

// ─── Finding the shift ──────────────────────────────────────────────────────

TEST(FirstCrossing, LiesBetweenTheSamplesOfALine)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    auto&  s    = axes.line(Values{0.0, 1.0, 2.0, 3.0}, Values{0.0, 0.0, 10.0, 0.0});
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Rise), std::optional(1.5));
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Fall), std::optional(2.5));
    EXPECT_FALSE(align::first_crossing(s, 11.0, align::Edge::Rise));
    // It was at the value from the start: it never got there.
    EXPECT_FALSE(align::first_crossing(s, -1.0, align::Edge::Rise));
    s.time_shift(100.0);
    s.y_offset(1000.0);
    EXPECT_EQ(align::first_crossing(s, 1005.0, align::Edge::Rise), std::optional(101.5));
}

TEST(FirstCrossing, OfAStepIsWhereTheStepIsDrawn)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    auto&  s    = axes.line(Values{0.0, 1.0, 2.0}, Values{0.0, 0.0, 10.0});
    s.draw_style(DrawStyle::StepsPost);
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Rise), std::optional(2.0));
    s.draw_style(DrawStyle::StepsPre);
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Rise), std::optional(1.0));
}

TEST(FirstCrossing, AfterAGapIsTheFirstSample)
{
    Figure figure;
    auto& s = figure.subplot(1, 1, 1).line(Values{0.0, 1.0, 2.0, 3.0}, Values{0.0, NaN, NaN, 10.0});
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Rise), std::optional(3.0));
}

TEST(FirstCrossing, GoesByTheTimeWhateverTheOrderOfTheRows)
{
    Figure figure;
    auto& s = figure.subplot(1, 1, 1).line(Values{3.0, 1.0, 2.0, 0.0}, Values{0.0, 0.0, 10.0, 0.0});
    EXPECT_EQ(align::first_crossing(s, 5.0, align::Edge::Rise), std::optional(1.5));
    EXPECT_EQ(align::first_x(s), std::optional(0.0));
}

TEST(FirstCrossing, OfNothingIsNothing)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    EXPECT_FALSE(align::is_curve(axes.line()));
    EXPECT_FALSE(align::first_x(axes.line()));
    auto& one = axes.line(Values{1.0}, Values{2.0});
    EXPECT_FALSE(align::first_crossing(one, 1.0, align::Edge::Rise));
    EXPECT_EQ(align::first_x(one), std::optional(1.0));
    EXPECT_FALSE(align::first_x(axes.line(Values{1.0, 2.0}, Values{NaN, NaN})));
}

TEST(BestMatch, FindsTheShiftOfTheSameShape)
{
    Figure     figure;
    Axes&      axes = figure.subplot(1, 1, 1);
    const auto t    = times(2000, 0.01);
    auto&      a    = axes.line(t, motor(t, 8.4));
    auto&      b    = axes.line(t, motor(t, 6.7));
    const auto m    = align::best_match(align::read_curves(a, b));
    ASSERT_TRUE(m);
    EXPECT_NEAR(m->shift, -1.7, 0.003);
    EXPECT_GT(m->quality, 0.99);
    EXPECT_FALSE(m->other);
    EXPECT_FALSE(m->vague);
    // With a shift there already, what is left.
    a.time_shift(-1.0);
    EXPECT_NEAR(align::best_match(align::read_curves(a, b))->shift, -0.7, 0.003);
}

TEST(BestMatch, DoesNotCareForRatesSizesGapsOrDates)
{
    Figure     figure;
    Axes&      axes  = figure.subplot(1, 1, 1);
    const auto fast  = times(20000, 0.001, 1.8e9);
    const auto slow  = times(170, 0.093, 1.8e9 + 3600.0);
    auto       big   = motor(fast, 1.8e9 + 8.4);
    auto       small = motor(slow, 1.8e9 + 3600.0 + 5.0);
    for (double& y : small)
        y = 3.0 + 0.01 * y;
    for (size_t i = 2000; i < 4000; ++i)
        big[i] = NaN;
    auto&      a = axes.line(fast, big);
    auto&      b = axes.line(slow, small);
    const auto m = align::best_match(align::read_curves(a, b));
    ASSERT_TRUE(m);
    EXPECT_NEAR(m->shift, 3600.0 - 3.4, 0.03);
    EXPECT_GT(m->quality, 0.98);
}

TEST(BestMatch, IsFineOnLongCurves)
{
    Figure              figure;
    Axes&               axes = figure.subplot(1, 1, 1);
    constexpr size_t    N    = 600000;
    const auto          t    = times(N, 0.001);
    std::vector<double> a(N);
    std::vector<double> b(N);
    std::uint32_t       seed = 1;
    std::vector<double> noise(N + 5000);
    double              walk = 0.0;
    for (double& v : noise)
    {
        seed = seed * 1664525u + 1013904223u;
        walk += static_cast<double>(seed >> 16) / 65536.0 - 0.5;
        v = walk;
    }
    for (size_t i = 0; i < N; ++i)
    {
        a[i] = noise[i];
        b[i] = noise[i + 4321];
    }
    const auto m = align::best_match(align::read_curves(axes.line(t, a), axes.line(t, b)));
    ASSERT_TRUE(m);
    EXPECT_NEAR(m->shift, -4.321, 0.0005);
}

TEST(BestMatch, SaysWhenAnotherShiftFitsAsWell)
{
    Figure              figure;
    Axes&               axes = figure.subplot(1, 1, 1);
    const auto          t    = times(1000, 0.01);
    std::vector<double> y(t.size());
    for (size_t i = 0; i < t.size(); ++i)
        y[i] = std::sin(2.0 * 3.14159265358979 * t[i]);
    const auto m = align::best_match(align::read_curves(axes.line(t, y), axes.line(t, y)));
    ASSERT_TRUE(m);
    EXPECT_NEAR(m->shift, 0.0, 1e-3);
    ASSERT_TRUE(m->other);
    EXPECT_NEAR(std::abs(*m->other), 1.0, 0.05);
    EXPECT_FALSE(align::match_warning(*m, 0.0, "s").empty());
}

TEST(BestMatch, OfFlatOrMissingCurvesIsNone)
{
    Figure     figure;
    Axes&      axes = figure.subplot(1, 1, 1);
    const auto t    = times(100, 0.01);
    auto&      good = axes.line(t, motor(t, 0.2));
    auto&      flat = axes.line(t, std::vector<double>(100, 7.0));
    auto&      one  = axes.line(Values{1.0}, Values{1.0});
    EXPECT_FALSE(align::best_match(align::read_curves(good, flat)));
    EXPECT_FALSE(align::best_match(align::read_curves(one, good)));
    EXPECT_FALSE(align::best_match(align::read_curves(good, axes.line())));
    const std::atomic<bool> cancel{true};
    EXPECT_FALSE(align::best_match(align::read_curves(good, good), &cancel));
}

TEST(BestMatch, OfUnlikeCurvesSaysSo)
{
    const align::Match poor{.shift = 1.0, .quality = 0.4};
    EXPECT_NE(align::match_warning(poor, 1.0, "s").find("not much alike"), std::string::npos);
    const align::Match good{.shift = 1.0, .quality = 0.98};
    EXPECT_EQ(align::match_warning(good, 1.0, "s"), "");
}

// ─── What the window offers ─────────────────────────────────────────────────

TEST(ShiftFinder, OffersTheSameSignalOfTheOtherFileFirst)
{
    Runs       runs;
    const auto all = align::curves_of(runs.figures);
    ASSERT_EQ(all.size(), 5u);
    EXPECT_EQ(all[0].name, "speed (run1.csv)");
    EXPECT_EQ(align::curve_to_move(all, runs.figures), runs.b1);
    const auto with = align::partners(all, shift_group(runs.figures, *runs.b2), nullptr);
    ASSERT_EQ(with.size(), 2u);
    EXPECT_EQ(with[0].series, runs.own);   // on the same plot
    const auto speed = align::partners(all, shift_group(runs.figures, *runs.b1), nullptr);
    ASSERT_EQ(speed.size(), 2u);
    EXPECT_EQ(speed[0].series, runs.a1);
    // Another kind of x: no curve to line up with.
    runs.speed.xlabel("distance (m)");
    EXPECT_EQ(align::partners(all, shift_group(runs.figures, *runs.b2), nullptr).size(), 1u);
}

TEST(ShiftFinder, LinesUpAtTheValueTheStartAndZero)
{
    Runs            runs;
    align::Question q{.by = align::By::Rise, .moving = runs.b1, .fixed = runs.a1};
    q.level = *align::shared_level(*runs.b1, runs.a1);
    EXPECT_NEAR(align::find_shift(q).add.value_or(0.0), -1.7, 1e-3);
    q.by = align::By::Start;
    EXPECT_NEAR(align::find_shift(q).add.value_or(1.0), 0.0, 1e-12);
    q.by      = align::By::Rise;
    q.to_zero = true;
    EXPECT_NEAR(align::find_shift(q).add.value_or(0.0), -8.35, 0.1);
    q.level = 1e6;
    EXPECT_EQ(align::find_shift(q).why_not, "The curve never rises through that value.");
    q.to_zero = false;
    q.fixed   = nullptr;
    EXPECT_FALSE(align::find_shift(q).add);
}

// It is there to be read and changed.
TEST(ShiftFinder, SuggestsAValueOfFewDigits)
{
    const auto suggested = [](double low, double high)
    {
        LineSeries line;
        line.set_x(Values{0.0, 1.0}).set_y(Values{low, high});
        return align::shared_level(line, nullptr).value_or(NaN);
    };
    EXPECT_EQ(suggested(-1.0283172, 0.4455241), -0.29);
    EXPECT_EQ(suggested(-18.31, 5456.47), 2720.0);
    EXPECT_EQ(suggested(1'000'000.0, 1'000'000.5), 1'000'000.25);
    EXPECT_NEAR(suggested(2.0e-7, 9.1e-7), 5.55e-7, 6e-9);
    EXPECT_EQ(suggested(3.25, 3.25), 3.25);
    EXPECT_FALSE(std::signbit(suggested(-5.02, 5.0)));
}

TEST(ShiftFinder, TakesTheCursorOnTheMovingCurveToTheOther)
{
    Runs             runs;
    const ShiftGroup group = shift_group(runs.figures, *runs.b1);
    CursorPair       pair;
    align::Question  q{.by = align::By::Cursors, .moving = runs.b1, .group = &group};
    q.cursors = &pair;
    EXPECT_FALSE(align::find_shift(q).add);
    pair.a = TimeCursor{8.0, {}};
    EXPECT_FALSE(align::find_shift(q).add);
    pair.b = TimeCursor{6.5, {}};
    EXPECT_EQ(align::find_shift(q).add, std::optional(-1.5));
    // B is on the curve that moves.
    pair.b->series = runs.b1;
    pair.a->series = runs.a1;
    EXPECT_EQ(align::find_shift(q).add, std::optional(1.5));
    EXPECT_TRUE(align::find_shift(q).b_to_a);
}

TEST(ShiftFinder, TakesTheDataTipOnTheMovingFileToTheOther)
{
    Runs                    runs;
    const ShiftGroup        group = shift_group(runs.figures, *runs.b1);
    std::vector<DataMarker> tips(2);
    tips[0].series = runs.a1;
    tips[0].data_x = 6.0;
    tips[1].series = runs.b2;   // of the same file as b1
    tips[1].data_x = 7.7;
    align::Question q{.by = align::By::DataTips, .moving = runs.b1, .group = &group};
    EXPECT_FALSE(align::find_shift(q).add);
    q.tips = tips;
    EXPECT_NEAR(align::find_shift(q).add.value_or(0.0), -1.7, 1e-12);
}

// ─── The window ─────────────────────────────────────────────────────────────

namespace
{

// The window on no screen, used with a mouse.
struct Window
{
    ui::ThemeManager            theme;
    ui::TimeShiftPanel          panel;
    ui::TimeShiftPanel::Context context;

    Window()
    {
        ui::ThemeManager::set_current(&theme);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1280.0f, 800.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char* pixels = nullptr;
        int            width  = 0;
        int            height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }
    ~Window()
    {
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }
    Window(const Window&)            = delete;
    Window& operator=(const Window&) = delete;

    void draw(int frames = 3)
    {
        for (int i = 0; i < frames; ++i)
        {
            ImGui::NewFrame();
            panel.draw(context);
            ImGui::Render();
        }
    }

    // All texts of the next frame as they are drawn.
    std::string texts()
    {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        panel.draw(context);
        std::string text = GImGui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return text;
    }

    // Clicks the item @p id of @p window; false when it is not there.
    bool click(const char* window, ImGuiID id)
    {
        draw();
        const ImGuiWindow* in = ImGui::FindWindowByName(window);
        ImGuiIO&           io = ImGui::GetIO();
        if (!in || !in->WasActive)
            return false;
        const ImVec2 from = in->Pos;
        const ImVec2 size = in->Size;
        for (float y = from.y; y < from.y + size.y; y += 6.0f)
            for (float x = from.x + 4.0f; x < from.x + size.x; x += 30.0f)
            {
                io.AddMousePosEvent(x, y);
                draw(1);
                if (GImGui->HoveredId != id)
                    continue;
                io.AddMouseButtonEvent(0, true);
                draw(2);
                io.AddMouseButtonEvent(0, false);
                draw(2);
                return true;
            }
        return false;
    }
    bool click(const char* item)
    {
        draw();
        ImGuiWindow* in = ImGui::FindWindowByName(ui::TimeShiftPanel::TITLE);
        return in && click(in->Name, ImHashStr(item, 0, in->GetID("##shift_table")));
    }
    bool choose(const char* list, const char* entry)
    {
        if (!click(list))
            return false;
        ImGuiWindow* in = ImGui::FindWindowByName("##Combo_00");
        return in && click(in->Name, in->GetID(entry));
    }
};

}   // namespace

TEST(TimeShiftWindow, ShiftsOnceByTheCursors)
{
    Runs       runs;
    CursorPair pair;
    pair.a = TimeCursor{8.0, {}};
    pair.b = TimeCursor{6.5, {}};
    Window window;
    window.context = {.figure  = &runs.figure,
                      .figures = runs.figures,
                      .cursors = &pair,
                      .undo    = &runs.undo};
    window.panel.open(runs.b1);
    ASSERT_TRUE(window.choose("##by", "Cursors A and B"));
    ASSERT_TRUE(window.click("Apply"));
    EXPECT_EQ(runs.b1->time_shift(), -1.5);
    EXPECT_EQ(runs.b3->time_shift(), -1.5);
    // A is no longer where the curve was: that is no other answer, also a while later.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    EXPECT_FALSE(window.click("Apply"));
    EXPECT_EQ(runs.b1->time_shift(), -1.5);
    runs.undo.undo();
    EXPECT_EQ(runs.b1->time_shift(), 0.0);
    ASSERT_TRUE(window.click("Apply"));
    EXPECT_EQ(runs.b1->time_shift(), -1.5);
    ASSERT_TRUE(window.click("Reset"));
    EXPECT_EQ(runs.b1->time_shift(), 0.0);
}

// From the menu with nothing selected: what moves is in the figure that is shown.
TEST(TimeShiftWindow, OpenedOnNoCurveTakesOneOfTheFigureShown)
{
    Runs   runs;
    Window window;
    window.context = {.figure = &runs.figure, .figures = runs.figures};
    window.panel.open(runs.a1);
    window.draw();
    window.panel.set_open(false);
    window.draw();

    // The last one while its figure is shown.
    window.panel.open(nullptr);
    std::string text = window.texts();
    EXPECT_NE(text.find("1 curve of run1.csv moves."), std::string::npos) << text;
    window.panel.set_open(false);
    window.draw();

    window.context.figure = &runs.second;
    window.panel.open(nullptr);
    text = window.texts();
    EXPECT_EQ(text.find("run1.csv moves"), std::string::npos) << text;
    EXPECT_NE(text.find("curves of run2.csv move"), std::string::npos) << text;

    // None to move there: still not the one of the other figure.
    runs.other.clear_series();
    window.panel.open(runs.a1);
    window.draw();
    window.panel.open(nullptr);
    window.draw();
    text = window.texts();
    EXPECT_NE(text.find("Plot a line or a scatter to move it."), std::string::npos) << text;
}

// It stays on its curve when another tab is shown, and says which one that is.
TEST(TimeShiftWindow, NamesTheCurveOfAFigureThatIsNotShown)
{
    Runs   runs;
    Window window;
    window.context = {.figure = &runs.figure, .figures = runs.figures};
    window.panel.open(runs.a1);
    window.draw();
    window.context.figure = &runs.second;
    window.draw();
    std::string text = window.texts();
    EXPECT_NE(text.find("1 curve of run1.csv moves."), std::string::npos) << text;

    window.panel.open(runs.own);   // without a label
    window.draw();
    text = window.texts();
    EXPECT_NE(text.find("Unnamed curve"), std::string::npos) << text;
}

// Dear ImGui draws letters from left to right, and nothing from "##" on.
TEST(TimeShiftWindow, ShowsNamesAsTheyAreRead)
{
    Runs              runs;
    const std::string height = "\xd7\x92\xd7\x95\xd7\x91\xd7\x94";   // Hebrew
    const std::string flight = "\xd7\x98\xd7\x99\xd7\xa1\xd7\x94";
    runs.a1->label(height);
    runs.b1->label(height);
    runs.b1->set_data_binding(csv_binding_uri("/runs/" + flight + ".csv", "time", height));
    runs.b2->label("motor##2");
    Window window;
    window.context = {.figure = &runs.figure, .figures = runs.figures};
    window.panel.open(runs.b1);
    ASSERT_TRUE(window.click("##curve"));   // the list with every name
    const std::string all = window.texts();
    EXPECT_NE(all.find(visual_order(height)), std::string::npos) << all;
    EXPECT_NE(all.find(visual_order("1 curve of " + flight + ".csv moves.")), std::string::npos)
        << all;
    EXPECT_NE(all.find("motor# #2"), std::string::npos) << all;
    EXPECT_EQ(all.find(height), std::string::npos) << all;
    EXPECT_EQ(all.find(flight), std::string::npos) << all;
}

TEST(TimeShiftWindow, OutlivesTheCurveItWasOpenedOn)
{
    Runs   runs;
    Figure empty;
    Window window;
    window.context = {.figure = &runs.figure, .figures = runs.figures};
    window.panel.open(runs.b1);
    window.draw();
    runs.speed.clear_series();
    window.draw();
    EXPECT_TRUE(window.panel.is_open());
    Figure* alone[] = {&empty};
    window.context  = {.figure = &empty, .figures = alone};
    window.draw();
    EXPECT_FALSE(window.click("Apply"));
}
