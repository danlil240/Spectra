// CSV plot helper and Column Picker model (QA 2026-12): both plot routes use
// plot_csv_column(), so offsets, datetime axes and labels cannot diverge.

#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include "table_file_makers.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_picker_model.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_runs.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"
#include "core/mathtext.hpp"
#include "core/time_zone.hpp"
#include "core/x_unit.hpp"
#include "draw/legend.hpp"

using namespace spectra;

namespace
{

std::shared_ptr<const CsvData> parse(const std::string& text)
{
    return std::make_shared<const CsvData>(parse_csv_text(text));
}

std::string wide_csv(int channels, int rows)
{
    std::string text = "t";
    for (int c = 0; c < channels; ++c)
        text += ",ch" + std::string(c < 10 ? "0" : "") + std::to_string(c);
    text += "\n";
    for (int r = 0; r < rows; ++r)
    {
        text += std::to_string(r);
        for (int c = 0; c < channels; ++c)
            text += "," + std::to_string((c + 1) * r);
        text += "\n";
    }
    return text;
}

double abs_y(const LineSeries& s, size_t i)
{
    return s.y_offset() + static_cast<double>(s.y_data()[i]);
}

double abs_x(const LineSeries& s, size_t i)
{
    return s.x_offset() + static_cast<double>(s.x_data()[i]);
}

}   // namespace

TEST(CsvPlot, AppliesBothColumnOffsets)
{
    // x crosses 1e6 and y is always above it: both need their base added.
    const auto data = parse("t,volume\n0,2700000\n1000000,4500000\n2000000,3591970\n");
    ASSERT_TRUE(data->error.empty());
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    LineSeries* line = plot_csv_column(ax, *data, "big.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->point_count(), 3u);
    EXPECT_NEAR(abs_x(*line, 0), 0.0, 0.5);
    EXPECT_NEAR(abs_x(*line, 2), 2000000.0, 0.5);
    EXPECT_NEAR(abs_y(*line, 0), 2700000.0, 0.5);
    EXPECT_NEAR(abs_y(*line, 1), 4500000.0, 0.5);
    EXPECT_EQ(line->label(), "volume");
    EXPECT_EQ(ax.xlabel(), "t");
    EXPECT_FALSE(line->data_binding().empty());
    // The view shows the real numbers, not values relative to a base.
    EXPECT_LT(ax.y_limits().min, 2700001.0);
    EXPECT_GT(ax.y_limits().max, 4499999.0);
    EXPECT_GT(ax.y_limits().min, 0.0);
}

TEST(CsvPlot, DatetimeColumnTurnsOnDatetimeAxis)
{
    const auto data = parse("date,price\n2024-01-02T09:30:00,1\n2024-01-03T09:30:00,2\n");
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(ax, *data, "stocks.csv", 0, 1), nullptr);
    EXPECT_TRUE(ax.xaxis_datetime());
    EXPECT_EQ(ax.xlabel(), "date");

    Figure fig2;
    Axes&  plain = fig2.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(plain, *data, "stocks.csv", CSV_ROW_INDEX, 1), nullptr);
    EXPECT_FALSE(plain.xaxis_datetime());
    EXPECT_EQ(plain.xlabel(), "row");
}

// Times that say their zone are shown in the default one; others as they are written.
TEST(CsvPlot, TimesWithAZoneGetTheDefaultZone)
{
    const auto zone_of = [](const char* first, const char* second)
    {
        CsvPickerModel m;
        m.reset(parse(std::string("t,v\n") + first + ",1\n" + second + ",2\n"));
        Figure fig;
        EXPECT_EQ(plot_csv_selection(fig, nullptr, m.make_request("a.csv", false)), 1u);
        EXPECT_TRUE(fig.axes()[0]->xaxis_datetime());
        return fig.time_zone();
    };
    set_default_time_zone("+02:00");
    EXPECT_EQ(zone_of("2024-01-02T09:30:00Z", "2024-01-02T09:31:00Z"), "+02:00");
    EXPECT_EQ(zone_of("2024-01-02T09:30:00+01:00", "2024-01-02T09:31:00+01:00"), "+02:00");
    EXPECT_EQ(zone_of("2024-01-02T09:30:00", "2024-01-02T09:31:00"), "");
    EXPECT_EQ(zone_of("2024-01-02T09:30:00Z", "2024-01-02T09:31:00"), "") << "one says none";
    set_default_time_zone("UTC");
}

TEST(CsvPlot, RefusesTextColumnsAndPlotsSelfAgainstRowIndex)
{
    const auto  data = parse("t,state,v\n0,OK,1\n1,WARN,2\n2,OK,3\n");
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    EXPECT_EQ(plot_csv_column(ax, *data, "f.csv", 0, 1, &error), nullptr);
    EXPECT_NE(error.find("text column"), std::string::npos);
    EXPECT_TRUE(ax.series().empty());

    LineSeries* self = plot_csv_column(ax, *data, "f.csv", 0, 0);
    ASSERT_NE(self, nullptr);
    EXPECT_FLOAT_EQ(self->x_data()[2], 2.0f);
    // Bound to the column against the row number (x column "").
    const auto binding = parse_data_binding(self->data_binding());
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(binding->field, "t");
    EXPECT_EQ(binding->x_field, "");
}

TEST(CsvPlot, MissingCellsStayGapsThroughAutofit)
{
    const auto  data = parse("t,v\n0,1\n1,\n2,3\n");
    Figure      fig;
    Axes&       ax   = fig.subplot(1, 1, 1);
    LineSeries* line = plot_csv_column(ax, *data, "gaps.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    EXPECT_TRUE(std::isnan(line->y_data()[1]));
    EXPECT_TRUE(std::isfinite(ax.y_limits().min));
    EXPECT_TRUE(std::isfinite(ax.y_limits().max));
    EXPECT_LE(ax.y_limits().min, 1.0);
    EXPECT_GE(ax.y_limits().max, 3.0);
}

TEST(CsvPlot, HeaderUnits)
{
    EXPECT_EQ(csv_header_unit("Voltage (V)"), "V");
    EXPECT_EQ(csv_header_unit("Time [ms]"), "ms");
    EXPECT_EQ(csv_header_unit("accel_x"), "");
    EXPECT_EQ(csv_header_unit("(V)"), "");
    EXPECT_EQ(csv_header_unit("f()"), "");
    // The place of a column in an array is no unit.
    EXPECT_EQ(csv_header_unit("q[0]"), "");
    EXPECT_EQ(csv_header_unit("pos(:,1)"), "");
    EXPECT_EQ(csv_header_unit("pos[:,0]"), "");
    EXPECT_EQ(csv_header_unit("rate (1/s)"), "1/s");
}

// Units in the row under the names.
TEST(CsvPlot, AxesShowTheUnitsOfTheFile)
{
    const auto data = parse("TIME,CH1,CH2\n(ms),(V),(V)\n0,1,2\n1,2,3\n");
    EXPECT_EQ(csv_problems(*data), "");
    EXPECT_EQ(csv_column_unit(*data, 1), "V");
    CsvPlotRequest req;
    req.path   = "scope.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {1, 2};
    Figure both;
    ASSERT_EQ(plot_csv_selection(both, nullptr, req), 2u);
    const Axes& ax = *both.axes()[0];
    EXPECT_EQ(ax.xlabel(), "TIME (ms)");
    EXPECT_EQ(ax.ylabel(), "V");
    // Those who read a unit from the label find it.
    EXPECT_EQ(x_label(ax).unit, "ms");
    EXPECT_EQ(shift_unit(ax), "ms");
    EXPECT_EQ(x_time_unit(&ax), SpectrumTimeUnit::Milliseconds);
    // Curves and layouts go by the names.
    EXPECT_EQ(ax.series()[0]->label(), "CH1");
    EXPECT_EQ(ax.series()[0]->data_binding(), "csv://scope.csv?x=TIME#CH1");

    req.y_cols = {1};
    Figure one;
    ASSERT_EQ(plot_csv_selection(one, nullptr, req), 1u);
    EXPECT_EQ(one.axes()[0]->ylabel(), "CH1 (V)");
}

TEST(CsvPlot, AUnitIsWrittenOnce)
{
    const auto labels_of = [](const std::string& text)
    {
        CsvPlotRequest req;
        req.path   = "f.csv";
        req.data   = parse(text);
        req.x_col  = 0;
        req.y_cols = {1};
        Figure fig;
        EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 1u);
        return fig.axes()[0]->xlabel() + "|" + fig.axes()[0]->ylabel();
    };
    EXPECT_EQ(labels_of("Time [s],U (V)\ns,V\n0,1\n1,2\n"), "Time [s]|U (V)");
    EXPECT_EQ(labels_of("t,speed (filtered)\ns,m/s\n0,1\n1,2\n"), "t (s)|speed (filtered) (m/s)");
    // How dates are written is no unit.
    EXPECT_EQ(labels_of("day,v\nyyyy-mm-dd,V\n2024-01-02,1\n2024-01-03,2\n"), "day|v (V)");

    // Two units have no common label, and a computed column has none.
    const auto     data = parse("t,u,i\ns,V,A\n0,1,2\n1,2,3\n");
    CsvPlotRequest req;
    req.path   = "f.csv";
    req.data   = data;
    req.y_cols = {1, 2};
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, req), 2u);
    EXPECT_EQ(fig.axes()[0]->ylabel(), "");
    EXPECT_EQ(csv_column_unit(csv_with_x_formula(*data, "t * 2", ""), 3), "");
}

TEST(CsvPlot, AHistogramShowsTheUnitOfItsValues)
{
    CsvPlotRequest req;
    req.path   = "f.csv";
    req.data   = parse("t,u,i\ns,V,A\n0,1,2\n1,2,3\n");
    req.x_col  = 0;
    req.y_cols = {1};
    req.kind   = PlotKind::Histogram;
    Figure one;
    ASSERT_EQ(plot_csv_selection(one, nullptr, req), 1u);
    Axes& ax = *one.axes_mut()[0];
    EXPECT_EQ(ax.xlabel(), "u (V)");
    // Another column on the same axes: "u (V)" would be wrong for it.
    req.y_cols = {2};
    ASSERT_EQ(plot_csv_selection(one, &ax, req), 1u);
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(ax.xlabel(), "");

    req.y_cols = {1, 2};
    req.layout = CsvPlotLayout::Subplots;
    Figure two;
    ASSERT_EQ(plot_csv_selection(two, nullptr, req), 2u);
    ASSERT_EQ(two.axes().size(), 2u);
    EXPECT_EQ(two.axes()[0]->xlabel(), "u (V)");
    EXPECT_EQ(two.axes()[1]->xlabel(), "i (A)");
}

TEST(CsvPlot, RangesDifferByTenTimes)
{
    const auto data = parse("t,temp,rpm,temp2\n0,20,2200,21\n1,25,3800,24\n");
    EXPECT_TRUE(csv_ranges_differ(*data, {1, 2}));
    EXPECT_FALSE(csv_ranges_differ(*data, {1, 3}));
    EXPECT_FALSE(csv_ranges_differ(*data, {1}));
}

TEST(CsvPlot, SameAxesSetsLabels)
{
    const auto     data = parse("Time [s],U1 (V),U2 (V)\n0,1,2\n1,2,3\n");
    Figure         fig;
    CsvPlotRequest req;
    req.path   = "/tmp/x/volts.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {1, 2};
    req.layout = CsvPlotLayout::SameAxes;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 2u);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 2u);
    EXPECT_EQ(fig.axes()[0]->xlabel(), "Time [s]");
    EXPECT_EQ(fig.axes()[0]->ylabel(), "V");   // shared unit
    EXPECT_FALSE(figure_has_other_data(fig, "volts.csv"));
    EXPECT_TRUE(figure_has_other_data(fig, "other.csv"));
}

// The x column is in memory once, until a series changes its x samples.
TEST(CsvPlot, SeriesOfOneFileShareTheirXSamples)
{
    const auto     data = parse("t,a,b\n1,5,8\n2,6,9\n4,7,7\n");
    Figure         fig;
    CsvPlotRequest req;
    req.path   = "f.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {0, 1, 2};   // t itself goes against the row number
    req.layout = CsvPlotLayout::SameAxes;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, req), 3u);
    const auto line = [&](size_t i) -> LineSeries&
    { return dynamic_cast<LineSeries&>(*fig.axes()[0]->series_mut()[i]); };
    const auto x_of = [&](size_t i) { return detail::StoredSamples::columns(line(i)).first; };
    EXPECT_EQ(x_of(0)[2], 2.0);
    EXPECT_EQ(x_of(1)[2], 4.0);
    EXPECT_EQ(x_of(1).chunk(0).floats.data(), x_of(2).chunk(0).floats.data());

    ASSERT_TRUE(line(1).set_point_x(0, -3.0f));
    EXPECT_EQ(x_of(1)[0], -3.0);
    EXPECT_EQ(x_of(2)[0], 1.0);
    EXPECT_TRUE(line(2).x_is_sorted());
}

TEST(CsvPlot, SubplotsOnePerColumnWithSharedX)
{
    const auto     data = parse("t,temp,rpm,press\n0,20,2200,101\n1,25,3800,102\n");
    Figure         fig;
    CsvPlotRequest req;
    req.path   = "sensors.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {1, 2, 3};
    req.layout = CsvPlotLayout::Subplots;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 3u);
    ASSERT_EQ(fig.axes().size(), 3u);
    EXPECT_EQ(fig.grid_rows(), 3);
    EXPECT_EQ(fig.grid_cols(), 1);
    EXPECT_EQ(fig.share_x(), ShareAxes::All);
    EXPECT_EQ(fig.axes()[0]->ylabel(), "temp");
    EXPECT_EQ(fig.axes()[1]->ylabel(), "rpm");
    EXPECT_EQ(fig.axes()[0]->xlabel(), "");
    EXPECT_EQ(fig.axes()[2]->xlabel(), "t");
    for (const auto& ax : fig.axes())
        EXPECT_EQ(ax->series().size(), 1u);

    // A second file's columns go below the existing subplots.
    req.y_cols = {1, 2};
    EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 2u);
    EXPECT_EQ(fig.axes().size(), 5u);
    EXPECT_EQ(fig.grid_rows(), 5);
}

TEST(CsvPlot, ZColumnMakes3DLines)
{
    const auto     data = parse("x,y,z\n0,0,0\n1,1,2\n2,4,8\n");
    Figure         fig;
    CsvPlotRequest req;
    req.path   = "curve.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {1};
    req.z_col  = 2;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 1u);
    EXPECT_TRUE(fig.axes().empty());
    ASSERT_EQ(fig.all_axes().size(), 1u);
    auto* ax3 = dynamic_cast<Axes3D*>(fig.all_axes()[0].get());
    ASSERT_NE(ax3, nullptr);
    EXPECT_EQ(ax3->series().size(), 1u);
    EXPECT_EQ(ax3->zlabel(), "z");
}

// QA S3-R3: a new figure starts with an empty 2D axes; a 3D plot replaces
// it instead of being drawn over its 0..1 ticks and "No data yet" hint.
TEST(CsvPlot, ZColumnReplacesEmptyPlaceholderAxes)
{
    const auto data = parse("x,y,z\n0,0,0\n1,1,2\n2,4,8\n");
    Figure     fig;
    fig.subplot(1, 1, 1);   // FigureManager::create_figure's placeholder
    CsvPlotRequest req;
    req.path   = "grid3d.csv";
    req.data   = data;
    req.x_col  = 0;
    req.y_cols = {1};
    req.z_col  = 2;
    EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 1u);
    EXPECT_TRUE(fig.axes().empty());
    ASSERT_EQ(fig.all_axes().size(), 1u);
    ASSERT_NE(dynamic_cast<Axes3D*>(fig.all_axes()[0].get()), nullptr);

    // 2D axes that hold data are never removed.
    Figure kept;
    kept.subplot(1, 1, 1).line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    EXPECT_EQ(plot_csv_selection(kept, nullptr, req), 1u);
    EXPECT_EQ(kept.axes().size(), 1u);
}

// A file for a figure whose first plot is 3D was drawn over that plot.
TEST(CsvPlot, AMixedFigureGetsItInItsFirst2DPlot)
{
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        Figure fig;
        fig.subplot3d(1, 2, cell_3d);
        Axes&          in2d = fig.subplot(1, 2, 3 - cell_3d);
        CsvPlotRequest req;
        req.path   = "f.csv";
        req.data   = parse("t,v\n0,1\n1,2\n2,4\n");
        req.x_col  = 0;
        req.y_cols = {1};
        EXPECT_EQ(plot_csv_selection(fig, nullptr, req), 1u);
        EXPECT_EQ(in2d.series().size(), 1u);
        EXPECT_EQ(fig.get_axes(static_cast<size_t>(cell_3d - 1)), nullptr);
    }
}

// ─── Picker model ───────────────────────────────────────────────────────────

TEST(CsvPickerModel, PreselectsOnlySmallFiles)
{
    CsvPickerModel small;
    small.reset(parse(wide_csv(6, 3)));
    EXPECT_EQ(small.x_col(), 0);
    EXPECT_EQ(small.selected().size(), 6u);
    EXPECT_FALSE(small.is_selected(0)) << "the X column is not a Y choice";

    CsvPickerModel wide;
    wide.reset(parse(wide_csv(60, 3)));
    EXPECT_TRUE(wide.selected().empty());
    EXPECT_FALSE(wide.can_plot());
    EXPECT_EQ(wide.blocked_reason(), "Select at least one column to plot");
    EXPECT_EQ(wide.summary(), "Nothing selected");
}

TEST(CsvPickerModel, OneColumnFileUsesRowIndex)
{
    CsvPickerModel m;
    m.reset(parse("v\n1\n2\n3\n"));
    EXPECT_EQ(m.x_col(), CSV_ROW_INDEX);
    ASSERT_EQ(m.selected().size(), 1u);
    EXPECT_EQ(m.selected()[0], 0);
    EXPECT_TRUE(m.can_plot());
}

TEST(CsvPickerModel, TextColumnsAreChosenAsStates)
{
    std::string text = "t,v,state,id,note\n";
    for (int i = 0; i < 70; ++i)
        text += std::format("{},{},{},id{},\n", i, i * 0.5, i < 30 ? "OK" : "WARN", i);
    CsvPickerModel m;
    m.reset(parse(text));
    EXPECT_EQ(m.selected(), (std::vector<int>{1})) << "not by itself";
    m.toggle(2);
    EXPECT_EQ(m.selected(), (std::vector<int>{1, 2}));
    EXPECT_TRUE(m.can_plot());
    // Too many different texts, or none: listed (drawn greyed), but not to be chosen.
    m.toggle(3);
    m.click(4, false);
    m.select_all_listed();
    EXPECT_EQ(m.selected(), (std::vector<int>{1, 2}));
    EXPECT_EQ(m.listed(), (std::vector<int>{1, 2, 3, 4}));

    m.set_kind(PlotKind::Histogram);
    EXPECT_EQ(m.blocked_reason(), "state is a text column: a histogram needs numbers");
    m.set_kind(PlotKind::States);
    EXPECT_EQ(m.blocked_reason(), "v: More than 64 different values, too many to plot as states");
    m.toggle(1);
    EXPECT_TRUE(m.can_plot()) << m.blocked_reason();

    // Only times and words.
    m.reset(parse("t,state,who\n0,OK,a\n1,WARN,b\n"));
    EXPECT_EQ(m.x_col(), 0);
    EXPECT_EQ(m.selected(), (std::vector<int>{1, 2}));
    EXPECT_TRUE(m.can_plot()) << m.blocked_reason();
}

TEST(CsvPickerModel, FilterShiftRangeAndSummary)
{
    CsvPickerModel m;
    m.reset(parse(wide_csv(60, 3)));
    m.set_filter("CH0");
    EXPECT_EQ(m.listed().size(), 10u);   // ch00..ch09, case-insensitive
    m.set_filter("");

    m.click(6, false);    // ch05
    m.click(24, false);   // ch23
    m.click(42, false);   // ch41
    EXPECT_EQ(m.summary(), "3 selected: ch05, ch23, ch41");
    EXPECT_TRUE(m.can_plot());

    m.clear_selection();
    m.click(3, false);
    m.click(7, true);   // shift: 3..7
    EXPECT_EQ(m.selected_in_column_order(), (std::vector<int>{3, 4, 5, 6, 7}));
    m.click(5, true);   // shift-click on a selected row clears 5..7
    EXPECT_EQ(m.selected_in_column_order(), (std::vector<int>{3, 4}));

    m.select_all_listed();
    EXPECT_EQ(m.selected().size(), 60u);
    EXPECT_NE(m.summary().find("+56 more"), std::string::npos) << m.summary();

    // Making a column the X axis removes it from the Y selection and list.
    m.set_x_col(5);
    EXPECT_FALSE(m.is_selected(5));
    const auto listed = m.listed();
    EXPECT_EQ(std::count(listed.begin(), listed.end(), 5), 0);
    EXPECT_EQ(std::count(listed.begin(), listed.end(), 0), 1);
}

TEST(CsvPickerModel, SuggestsLayout)
{
    CsvPickerModel m;
    m.reset(parse("t,temp,rpm\n0,20,2200\n1,25,3800\n"));
    EXPECT_EQ(m.layout(false), CsvPlotLayout::Subplots);
    EXPECT_EQ(m.layout(true), CsvPlotLayout::NewFigure);
    m.toggle(2);   // only temp left
    EXPECT_EQ(m.layout(false), CsvPlotLayout::SameAxes);
    m.choose_layout(CsvPlotLayout::NewFigure);
    EXPECT_EQ(m.layout(false), CsvPlotLayout::NewFigure);

    const CsvPlotRequest req = m.make_request("/data/sensors.csv", false);
    EXPECT_EQ(req.x_col, 0);
    EXPECT_EQ(req.y_cols, (std::vector<int>{1}));
    EXPECT_EQ(req.layout, CsvPlotLayout::NewFigure);
}

// ─── Time axis: date/time <-> seconds from start ────────────────────────────

TEST(TimeAxis, DatetimeAxisTogglesToSecondsFromStartAndBack)
{
    Figure            fig;
    Axes&             ax = fig.subplot(1, 1, 1);
    const std::string csv =
        "date,v\n2024-01-02T09:30:00,1\n2024-01-02T09:30:10,2\n2024-01-02T09:30:20,3\n";
    const auto        data = parse(csv);
    const LineSeries* line = plot_csv_column(ax, *data, "f.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    ASSERT_TRUE(ax.xaxis_datetime());
    const double t0 = abs_x(*line, 0);
    EXPECT_GT(t0, EPOCH_SECONDS_MIN);

    set_x_axis_datetime(ax, false);
    EXPECT_FALSE(ax.xaxis_datetime());
    EXPECT_NEAR(abs_x(*line, 0), 0.0, 1e-6);
    EXPECT_NEAR(abs_x(*line, 2), 20.0, 1e-6);
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), t0);
    EXPECT_NEAR(ax.x_limits().max - ax.x_limits().min, 20.0, 5.0);
    EXPECT_LT(ax.x_limits().max, 100.0);

    set_x_axis_datetime(ax, true);
    EXPECT_TRUE(ax.xaxis_datetime());
    EXPECT_NEAR(abs_x(*line, 0), t0, 1e-6);
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), 0.0);
}

TEST(TimeAxis, SmallTimesOnlyChangeTheirLabels)
{
    Figure      fig;
    Axes&       ax   = fig.subplot(1, 1, 1);
    const auto  data = parse("t,v\n0,1\n1,2\n2,3\n");
    const auto* line = plot_csv_column(ax, *data, "f.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    set_x_axis_datetime(ax, true);
    EXPECT_TRUE(ax.xaxis_datetime());
    set_x_axis_datetime(ax, false);
    EXPECT_DOUBLE_EQ(abs_x(*line, 2), 2.0);
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), 0.0);
}

// Milli-, micro- and nanoseconds since 1970, as pandas, ROS and most loggers write.
TEST(TimeAxis, UnixTimesInSmallerUnitsBecomeTheSameDates)
{
    for (const int zeros : {0, 3, 6, 9})
    {
        const std::string z(static_cast<size_t>(zeros), '0');
        Figure            fig;
        Axes&             ax   = fig.subplot(1, 1, 1);
        const auto        data = parse("t,v,w\n1704326760" + z + ",1,4\n1704326761" + z
                                + ",2,5\n1704326762" + z + ",3,6\n");
        const LineSeries* line = plot_csv_column(ax, *data, "f.csv", 0, 1);
        ASSERT_NE(line, nullptr);
        ax.vline(1704326761.0 * std::pow(10.0, zeros));
        ax.hline(2.0);
        ax.xlim(1704326760.0 * std::pow(10.0, zeros), 1704326761.0 * std::pow(10.0, zeros));

        set_x_axis_datetime(ax, true);
        EXPECT_NEAR(abs_x(*line, 0), 1704326760.0, 1e-5) << zeros;
        EXPECT_NEAR(abs_x(*line, 2), 1704326762.0, 1e-5) << zeros;
        EXPECT_NEAR(ax.x_limits().min, 1704326760.0, 1e-5) << zeros;
        EXPECT_NEAR(ax.x_limits().max, 1704326761.0, 1e-5) << zeros;
        const auto& vline = dynamic_cast<const LineSeries&>(*ax.series()[1]);
        EXPECT_NEAR(abs_x(vline, 0), 1704326761.0, 1e-5) << zeros;
        const auto& hline = dynamic_cast<const LineSeries&>(*ax.series()[2]);
        EXPECT_LT(abs_x(hline, 0), 0.0) << zeros;

        // Another column of the file goes to the same times.
        const LineSeries* later = plot_csv_column(ax, *data, "f.csv", 0, 2);
        ASSERT_NE(later, nullptr);
        EXPECT_NEAR(abs_x(*later, 2), 1704326762.0, 1e-5) << zeros;

        // Also once the axes counts from the first sample.
        set_x_axis_datetime(ax, false);
        EXPECT_NEAR(abs_x(*line, 2), 2.0, 1e-5) << zeros;
        const LineSeries* last = plot_csv_column(ax, *data, "f.csv", 0, 1);
        ASSERT_NE(last, nullptr);
        EXPECT_NEAR(abs_x(*last, 2), 2.0, 1e-5) << zeros;
    }
}

TEST(TimeAxis, LogTimeStartsAtZeroAndLaterSeriesShareTheOrigin)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    // Epoch-scale log time on an empty axes: its first sample is the origin.
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 1.7e9), 1.7e9);
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 2.0f});
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 1.7e9 + 5.0), 1.7e9);
    // On a date/time axes the absolute time is kept.
    set_x_axis_datetime(ax, true);
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 1.7e9 + 5.0), 0.0);

    // Boot-relative time (ULog) is not shifted.
    Figure fig2;
    Axes&  ax2 = fig2.subplot(1, 1, 1);
    EXPECT_DOUBLE_EQ(log_time_shift(ax2, 12.5), 0.0);
}

// QA S1-21: a log in seconds since boot and one in Unix time on the same plot
// both count from their start, whichever came first.
TEST(TimeAxis, LogsOfBothTimeBasesShareOnePlot)
{
    // Boot time first: the other log starts at 0 too, with all its fields.
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 12.5), 0.0);
    ax.line(std::vector<double>{12.5, 60.0}, std::vector<double>{1.0, 2.0});
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 1.7e9), 1.7e9);
    auto& unix_time =
        ax.line(std::vector<double>{1.7e9, 1.7e9 + 50.0}, std::vector<double>{1.0, 2.0});
    // The samples have an offset of their own, for the digits of a float.
    using Stored = spectra::detail::StoredSamples;
    Stored::source_x_offset(unix_time, Stored::source_x_offset(unix_time) - 1.7e9);
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 1.7e9 + 5.0), 1.7e9);
    EXPECT_DOUBLE_EQ(log_time_shift(ax, 20.0), 0.0);

    // Unix time first: boot time is not moved by its origin.
    Figure fig2;
    Axes&  ax2 = fig2.subplot(1, 1, 1);
    EXPECT_DOUBLE_EQ(log_time_shift(ax2, 1.7e9), 1.7e9);
    ax2.line(std::vector<double>{0.0, 50.0}, std::vector<double>{1.0, 2.0});
    EXPECT_DOUBLE_EQ(log_time_shift(ax2, 12.5), 0.0);
    EXPECT_DOUBLE_EQ(log_time_shift(ax2, 1.7e9 + 5.0), 1.7e9);
}

// ─── Add subplot ────────────────────────────────────────────────────────────

TEST(SubplotOps, AddBelowAppendsARowAndKeepsContents)
{
    Figure fig;
    Axes&  first = fig.subplot(1, 1, 1);
    first.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 2.0f});
    Axes* added = add_subplot(fig, &first, false);
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(fig.grid_rows(), 2);
    EXPECT_EQ(fig.grid_cols(), 1);
    EXPECT_EQ(fig.axes()[0].get(), &first);
    EXPECT_EQ(fig.axes()[1].get(), added);
    EXPECT_EQ(first.series().size(), 1u);
    EXPECT_TRUE(added->series().empty());
}

TEST(SubplotOps, AddRightReindexesRowMajorGrid)
{
    Figure fig;
    Axes&  top    = fig.subplot(2, 1, 1);
    Axes&  bottom = fig.subplot(2, 1, 2);
    Axes*  added  = add_subplot(fig, &bottom, true);
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(fig.grid_rows(), 2);
    EXPECT_EQ(fig.grid_cols(), 2);
    ASSERT_EQ(fig.axes().size(), 4u);
    EXPECT_EQ(fig.axes()[0].get(), &top);
    EXPECT_EQ(fig.axes()[1], nullptr);
    EXPECT_EQ(fig.axes()[2].get(), &bottom);
    EXPECT_EQ(fig.axes()[3].get(), added);   // right of the one it was asked for
}

TEST(SubplotOps, EmptyFigureGetsItsFirstAxes)
{
    Figure fig;
    EXPECT_NE(add_subplot(fig, nullptr, true), nullptr);
    EXPECT_EQ(fig.axes().size(), 1u);
}

TEST(SubplotOps, FirstPlotOrNewIsOneUndoStep)
{
    UndoManager undo;
    Figure      fig;
    Axes&       made = first_plot_or_new(&undo, fig);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0].get(), &made);
    EXPECT_EQ(undo.undo_count(), 1u);
    EXPECT_TRUE(undo.undo());
    size_t live = 0;
    for (const auto& ax : fig.axes())
        if (ax)
            ++live;
    EXPECT_EQ(live, 0u);   // undo leaves the figure with no axes

    // A figure that already has axes: the first one comes back, nothing pushed.
    Axes& keep = fig.subplot(1, 1, 1);
    EXPECT_EQ(undo.undo_count(), 0u);
    EXPECT_EQ(&first_plot_or_new(&undo, fig), &keep);
    EXPECT_EQ(undo.undo_count(), 0u);
}

// The first 2D plot of a figure with 3D plots gets a row of its own.
TEST(SubplotOps, TheFirstPlotDoesNotCoverA3DPlot)
{
    UndoManager undo;
    Figure      fig;
    fig.subplot3d(1, 2, 1);
    Axes3D& solid = fig.subplot3d(1, 2, 2);
    Axes&   made  = first_plot_or_new(&undo, fig);
    EXPECT_EQ(fig.grid_rows(), 2);
    EXPECT_EQ(fig.grid_cols(), 2);
    const std::vector<AxesBase*> cells = axes_by_cell(fig);
    ASSERT_EQ(cells.size(), 3u);
    EXPECT_EQ(cells[1], &solid);
    EXPECT_EQ(cells[2], &made);
    EXPECT_EQ(&first_plot_or_new(&undo, fig), &made);
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(fig.grid_rows(), 1);
    ASSERT_EQ(axes_by_cell(fig).size(), 2u);
    EXPECT_EQ(axes_by_cell(fig)[1], &solid) << "the same plot, with its camera";
}

TEST(TimeAxis, SharedXSubplotsSwitchTogether)
{
    Figure            fig;
    const std::string csv =
        "date,a,b\n2024-01-02T09:30:00,1,10\n2024-01-02T09:30:10,2,20\n2024-01-02T09:30:20,3,30\n";
    CsvPlotRequest request;
    request.path   = "f.csv";
    request.data   = parse(csv);
    request.x_col  = 0;
    request.y_cols = {1, 2};
    request.layout = CsvPlotLayout::Subplots;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, request), 2u);
    std::vector<Axes*> axes{fig.axes()[0].get(), fig.axes()[1].get()};

    set_x_axis_datetime(axes, false);
    for (Axes* ax : axes)
    {
        EXPECT_FALSE(ax->xaxis_datetime());
        EXPECT_GT(ax->x_limits().max, 15.0);
        EXPECT_LT(ax->x_limits().max, 100.0);   // moved once, not once per subplot
        EXPECT_GT(ax->x_limits().min, -100.0);
    }
    set_x_axis_datetime(axes, true);
    for (Axes* ax : axes)
        EXPECT_GT(ax->x_limits().min, EPOCH_SECONDS_MIN);
}

TEST(CsvPlot, DropPointPicksTheAxesUnderIt)
{
    Figure fig;
    Axes&  top    = fig.subplot(2, 1, 1);
    Axes&  bottom = fig.subplot(2, 1, 2);
    top.set_viewport(Rect{50.0f, 20.0f, 400.0f, 200.0f});
    bottom.set_viewport(Rect{50.0f, 260.0f, 400.0f, 200.0f});
    EXPECT_EQ(csv_axes_at(fig, 100.0f, 100.0f), &top);
    EXPECT_EQ(csv_axes_at(fig, 100.0f, 300.0f), &bottom);
    EXPECT_EQ(csv_axes_at(fig, 100.0f, 240.0f), nullptr) << "between the subplots";
    EXPECT_EQ(csv_axes_at(fig, 10.0f, 100.0f), nullptr) << "in the margin";

    // A file dropped on the second subplot is plotted there.
    CsvPlotRequest request;
    request.path   = "f.csv";
    request.data   = parse("t,a\n0,1\n1,2\n2,3\n");
    request.x_col  = 0;
    request.y_cols = {1};
    ASSERT_EQ(plot_csv_selection(fig, csv_axes_at(fig, 100.0f, 300.0f), request), 1u);
    EXPECT_TRUE(top.series().empty());
    EXPECT_EQ(bottom.series().size(), 1u);
}

// QA S1-04: plotting another column (Data sidebar, Column Picker) used to
// auto-fit every time, throwing away the range the user had zoomed to.
TEST(CsvPlot, AddingAColumnKeepsAZoomedView)
{
    const auto data = parse("t,a,b\n0,1,10\n100,2,20\n200,3,30\n");
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(ax, *data, "f.csv", 0, 1), nullptr);
    ax.xlim(50.0, 120.0);
    ax.ylim(1.5, 2.5);
    ASSERT_NE(plot_csv_column(ax, *data, "f.csv", 0, 2), nullptr);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 50.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 120.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 1.5);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.5);
}

TEST(CsvPlot, AddingAColumnRefitsAnUnzoomedView)
{
    const auto data = parse("t,a,b\n0,1,10\n100,2,20\n200,3,30\n");
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_column(ax, *data, "f.csv", 0, 1), nullptr);
    // Limits set to exactly the fitted view (as Home / an animated fit
    // leaves them) still count as the auto view.
    AxisLimits fx;
    AxisLimits fy;
    ax.fitted_limits(fx, fy);
    ax.xlim(fx.min, fx.max);
    ax.ylim(fy.min, fy.max);
    ASSERT_NE(plot_csv_column(ax, *data, "f.csv", 0, 2), nullptr);
    EXPECT_GE(ax.y_limits().max, 30.0);
}

// QA S1-36 / S5-19: the same column name from two files was shown as "alt"
// twice in the legend, with nothing to tell which file each came from.
// The axis labels and the legends of pictures read "$...$" as math; the name of a
// column is none.  The user's own text is.
TEST(CsvPlot, DollarSignsInColumnNamesAreDrawn)
{
    const std::string names[] =
        {"cost_$ vs rev_$", "$A_open - $B_close", "Price ($); Fee ($)", "$x$", "Price ($)", "a\\$"};
    for (const std::string& name : names)
    {
        SCOPED_TRACE(name);
        const auto  data = parse(name + ",y_1\n0,1\n1,2\n");
        const auto  same = parse("t," + name + "\n0,1\n1,2\n");
        Figure      fig;
        Axes&       ax   = fig.subplot(1, 1, 1);
        LineSeries* line = plot_csv_column(ax, *data, "a.csv", 0, 1);
        ASSERT_NE(line, nullptr);
        EXPECT_EQ(mathtext::to_plain_text(ax.xlabel()), name);
        LineSeries* first  = plot_csv_column(ax, *same, "a$.csv", 0, 1);
        const auto  legend = [&](const Series& s)
        { return mathtext::to_plain_text(legend_text(ax, s)); };
        EXPECT_EQ(first->label(), name);
        EXPECT_EQ(legend(*first), name);
        LineSeries* second = plot_csv_column(ax, *same, "b$.csv", 0, 1);
        EXPECT_EQ(legend(*first), name + " (a$)");
        EXPECT_EQ(legend(*second), name + " (b$)");
        first->label("$\\alpha$");
        EXPECT_EQ(legend(*first), "\xce\xb1");
    }
}

// Two sheets of one workbook on one plot.
TEST(CsvPlot, SameColumnFromTwoTablesOfAFileIsNamedByTable)
{
    const auto table = [](const char* name)
    {
        CsvData data       = parse_csv_text("t,alt\n0,1\n1,2\n");
        data.options.table = name;
        return data;
    };
    Figure      fig({.width = 640, .height = 480});
    Axes&       ax    = fig.subplot(1, 1, 1);
    LineSeries* first = plot_csv_column(ax, table("Run 1"), "book.xlsx", 0, 1);
    EXPECT_EQ(first->label(), "alt");
    EXPECT_NE(first->data_binding().find("read=table:Run 1"), std::string::npos)
        << first->data_binding();
    LineSeries* second = plot_csv_column(ax, table("Run 2"), "book.xlsx", 0, 1);
    EXPECT_EQ(first->label(), "alt (Run 1)");
    EXPECT_EQ(second->label(), "alt (Run 2)");
    LineSeries* third = plot_csv_column(ax, table("Run 3"), "book.xlsx", 0, 1);
    EXPECT_EQ(first->label(), "alt (Run 1)");
    EXPECT_EQ(third->label(), "alt (Run 3)");
}

TEST(CsvPlot, SameColumnFromTwoFilesIsNamedByFile)
{
    const auto  a = parse("t,alt,speed\n0,1,5\n1,2,6\n");
    const auto  b = parse("t,alt\n0,3\n1,4\n");
    const auto  c = parse("t,alt\n0,7\n1,8\n");
    Figure      fig;
    Axes&       ax      = fig.subplot(1, 1, 1);
    LineSeries* a_alt   = plot_csv_column(ax, *a, "logA_200hz.csv", 0, 1);
    LineSeries* a_speed = plot_csv_column(ax, *a, "logA_200hz.csv", 0, 2);
    ASSERT_NE(a_alt, nullptr);
    EXPECT_EQ(a_alt->label(), "alt") << "no clash yet";

    LineSeries* b_alt = plot_csv_column(ax, *b, "logB_50hz.csv", 0, 1);
    ASSERT_NE(b_alt, nullptr);
    EXPECT_EQ(a_alt->label(), "alt (logA_200hz)");
    EXPECT_EQ(b_alt->label(), "alt (logB_50hz)");
    EXPECT_EQ(a_speed->label(), "speed");

    LineSeries* c_alt = plot_csv_column(ax, *c, "logC.csv", 0, 1);
    ASSERT_NE(c_alt, nullptr);
    EXPECT_EQ(c_alt->label(), "alt (logC)");

    // A name the user gave is kept; the new series is still named by file.
    Figure fig2;
    Axes&  ax2 = fig2.subplot(1, 1, 1);
    plot_csv_column(ax2, *a, "logA_200hz.csv", 0, 1)->label("altitude");
    LineSeries* other = plot_csv_column(ax2, *b, "logB_50hz.csv", 0, 1);
    EXPECT_EQ(ax2.series()[0]->label(), "altitude");
    EXPECT_EQ(other->label(), "alt");

    // On separate axes nothing clashes.
    Figure fig3;
    Axes&  top    = fig3.subplot(2, 1, 1);
    Axes&  bottom = fig3.subplot(2, 1, 2);
    EXPECT_EQ(plot_csv_column(top, *a, "logA_200hz.csv", 0, 1)->label(), "alt");
    EXPECT_EQ(plot_csv_column(bottom, *b, "logB_50hz.csv", 0, 1)->label(), "alt");
}

// Runs in folders of their own, with one fixed file name.
TEST(CsvPlot, FilesOfOneNameAreToldApartByTheirFolder)
{
    const auto  data = parse("t,ax\n0,1\n1,2\n");
    Figure      fig;
    Axes&       ax    = fig.subplot(1, 1, 1);
    LineSeries* first = plot_csv_column(ax, *data, "/logs/run1/imu.csv", 0, 1);
    EXPECT_EQ(first->label(), "ax");
    EXPECT_FALSE(figure_has_other_data(fig, "/logs/run1/imu.csv"));
    EXPECT_TRUE(figure_has_other_data(fig, "/logs/run2/imu.csv"));

    LineSeries* second = plot_csv_column(ax, *data, "/logs/run2/imu.csv", 0, 1);
    EXPECT_EQ(first->label(), "ax (run1/imu.csv)");
    EXPECT_EQ(second->label(), "ax (run2/imu.csv)");
    EXPECT_NE(first->data_binding(), second->data_binding());

    // As many folders as it takes; a file with a name of its own has none.
    LineSeries* third  = plot_csv_column(ax, *data, "/old/run1/imu.csv", 0, 1);
    LineSeries* fourth = plot_csv_column(ax, *data, "/logs/run1/gps.csv", 0, 1);
    EXPECT_EQ(first->label(), "ax (logs/run1/imu.csv)");
    EXPECT_EQ(second->label(), "ax (run2/imu.csv)");
    EXPECT_EQ(third->label(), "ax (old/run1/imu.csv)");
    EXPECT_EQ(fourth->label(), "ax (gps)");
}

// QA S1-10: an x column out of order (unsorted_x.csv) was drawn as a line
// zig-zagging across the plot, with no warning and no way to sort it.
TEST(CsvPickerModel, OffersToSortAnXColumnOutOfOrder)
{
    const auto data = parse("x,y\n2,4\n0,0\n3,9\n,7\n1,1\n");
    ASSERT_TRUE(data->error.empty());
    EXPECT_FALSE(csv_column_increasing(*data, 0));
    EXPECT_TRUE(csv_column_increasing(*parse("t,v\n0,5\n1,\n,3\n2,1\n"), 0)) << "gaps skipped";

    CsvPickerModel picker;
    picker.reset(data);
    EXPECT_EQ(picker.x_col(), 0);
    EXPECT_FALSE(picker.x_in_order());
    EXPECT_FALSE(picker.make_request("u.csv", false).sort_by_x) << "file order by default";
    picker.set_sort_by_x(true);
    CsvPlotRequest request = picker.make_request("u.csv", false);
    EXPECT_TRUE(request.sort_by_x);
    // Against the row number there is nothing to sort.
    picker.set_x_col(CSV_ROW_INDEX);
    EXPECT_TRUE(picker.x_in_order());
    EXPECT_FALSE(picker.make_request("u.csv", false).sort_by_x);

    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, request), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(fig.axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->point_count(), 5u);
    const float want_x[] = {0.0f, 1.0f, 2.0f, 3.0f};
    const float want_y[] = {0.0f, 1.0f, 4.0f, 9.0f};
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_FLOAT_EQ(line->x_data()[i], want_x[i]);
        EXPECT_FLOAT_EQ(line->y_data()[i], want_y[i]);
    }
    EXPECT_TRUE(std::isnan(line->x_data()[4])) << "the row without x goes last";
    EXPECT_FLOAT_EQ(line->y_data()[4], 7.0f);
    // The picker's data is not changed.
    EXPECT_FLOAT_EQ(data->columns[0][0], 2.0f);
}

TEST(CsvPickerModel, XFromSecondsAndNanoseconds)
{
    CsvPickerModel m;
    m.reset(parse("ax,sec,nanosec,gy\n1,100,250000000,5\n2,100,750000000,6\n3,101,0,7\n"));
    ASSERT_EQ(m.x_source(), CsvXSource::Column);
    ASSERT_EQ(m.selected_in_column_order(), (std::vector<int>{1, 2, 3}));

    m.use_seconds_fraction();
    EXPECT_EQ(m.x_source(), CsvXSource::SecondsFraction);
    EXPECT_EQ(m.seconds_fraction(), (CsvSecondsFraction{1, 2, CsvFractionUnit::Nanoseconds}));
    EXPECT_EQ(m.x_error(), "");
    EXPECT_EQ(m.x_name(), "Time (s)");
    EXPECT_DOUBLE_EQ(m.x_at(1), 100.75);
    EXPECT_TRUE(m.x_in_order());
    // What x is made of is no y, unless the user says so.
    EXPECT_EQ(m.selected_in_column_order(), std::vector<int>{3});
    EXPECT_EQ(m.listed(), (std::vector<int>{0, 1, 2, 3}));
    m.toggle(1);
    EXPECT_TRUE(m.is_selected(1));
    m.finish_x_formula();
    EXPECT_TRUE(m.is_selected(1));
    m.toggle(1);

    const CsvPlotRequest request = m.make_request("/data/imu.csv", false);
    EXPECT_EQ(m.data()->num_cols, 4u) << "the file stays as it was read";
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, request), 1u);
    const auto& line = dynamic_cast<const LineSeries&>(*fig.axes()[0]->series()[0]);
    EXPECT_EQ(line.label(), "gy");
    EXPECT_DOUBLE_EQ(abs_x(line, 0), 100.25);
    EXPECT_DOUBLE_EQ(abs_x(line, 2), 101.0);
    EXPECT_EQ(fig.axes()[0]->xlabel(), "Time (s)");

    // Another unit, and another column.
    m.set_seconds_fraction({1, 0, CsvFractionUnit::Milliseconds});
    EXPECT_DOUBLE_EQ(m.x_at(1), 100.002);

    m.set_x_col(1);
    EXPECT_EQ(m.x_source(), CsvXSource::Column);
    EXPECT_EQ(m.make_request("/data/imu.csv", false).data, m.shared_data());
    EXPECT_EQ(m.make_request("/data/imu.csv", false).x_col, 1);
}

TEST(CsvPickerModel, XFromAFormula)
{
    CsvPickerModel m;
    m.reset(parse("t_ms,s,sec,v,w\n1000,1,7,1,10\n2000,2,7,2,20\n"));
    m.use_x_formula();
    EXPECT_EQ(m.x_source(), CsvXSource::Formula);
    EXPECT_EQ(m.x_formula(), "t_ms") << "no pair: from the column that was x";
    EXPECT_EQ(m.x_error(), "");
    ASSERT_EQ(m.selected().size(), 4u);

    // On the way to "sec" the text names another column.
    m.edit_x_formula("s");
    m.edit_x_formula("se");
    EXPECT_NE(m.x_error().find("'se'"), std::string::npos) << m.x_error();
    EXPECT_FALSE(m.can_plot());
    m.finish_x_formula();
    m.edit_x_formula("sec + t_ms / 1e3");
    EXPECT_EQ(m.x_error(), "");
    EXPECT_TRUE(m.can_plot());
    EXPECT_EQ(m.selected().size(), 4u);
    m.finish_x_formula();
    EXPECT_EQ(m.selected_in_column_order(), (std::vector<int>{1, 3, 4}));
    EXPECT_EQ(m.x_name(), "sec + t_ms / 1e3");

    const CsvPlotRequest request = m.make_request("a.csv", false);
    EXPECT_EQ(request.data->x_formula, "sec + t_ms / 1e3");
    EXPECT_EQ(request.data->columns.at(static_cast<size_t>(request.x_col)),
              (std::vector<double>{8.0, 9.0}));

    // z is no longer the column that x reads.
    m.set_z_col(4);
    m.edit_x_formula("w");
    m.finish_x_formula();
    EXPECT_EQ(m.z_col(), -1);

    m.edit_x_formula("sqrt(-w)");
    m.finish_x_formula();
    EXPECT_NE(m.x_error(), "") << "a number in no row";
    EXPECT_FALSE(m.can_plot());

    // Another file starts anew.
    m.reset(parse("a,b\n1,2\n"));
    EXPECT_EQ(m.x_source(), CsvXSource::Column);
    EXPECT_TRUE(m.can_plot());
}

TEST(CsvPickerModel, XWhereAStateIsReached)
{
    CsvPickerModel m;
    m.reset(parse("t,state,v\n0,RAMP,1\n1,STABLE,2\n2,STABLE,3\n"));
    m.use_x_formula();
    m.edit_x_formula("state == \"STABEL\" ? t : nan");
    m.finish_x_formula();
    EXPECT_EQ(m.x_error(), "state is never \"STABEL\". It has RAMP, STABLE");
    EXPECT_FALSE(m.can_plot());

    const std::string formula = "state == \"STABLE\" ? t : nan";
    m.edit_x_formula(formula);
    m.finish_x_formula();
    EXPECT_EQ(m.x_error(), "");
    ASSERT_TRUE(m.can_plot()) << m.blocked_reason();
    EXPECT_EQ(m.selected_in_column_order(), std::vector<int>{2});
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, m.make_request("oven.csv", false)), 1u);
    const auto& line = dynamic_cast<const LineSeries&>(*fig.axes()[0]->series()[0]);
    EXPECT_TRUE(std::isnan(line.x_at(0)));
    EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(1), 1.0);
    EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(2), 2.0);
    const auto binding = parse_data_binding(line.data_binding());
    ASSERT_TRUE(binding) << line.data_binding();
    EXPECT_EQ(binding->x_formula, formula);
    EXPECT_EQ(format_data_binding(*binding), line.data_binding());
}

TEST(CsvPickerModel, TheFormulaStartsWithTheChosenPair)
{
    CsvPickerModel m;
    m.reset(parse("v,stamp.sec,stamp.nanosec\n1,2,3\n"));
    m.use_x_formula();
    EXPECT_EQ(m.x_formula(), "stamp_sec + stamp_nanosec / 1e9");
    m.use_seconds_fraction();
    m.set_seconds_fraction({1, 0, CsvFractionUnit::Seconds});
    m.use_x_formula();
    EXPECT_EQ(m.x_formula(), "stamp_sec + v");

    // Without names to go by: x and the column after it.
    m.reset(parse("v,a,b\n1,2,500\n"));
    m.set_x_col(1);
    m.use_seconds_fraction();
    EXPECT_EQ(m.seconds_fraction(), (CsvSecondsFraction{1, 2, CsvFractionUnit::Milliseconds}));
    m.reset(parse("v,name\n1,x\n"));
    EXPECT_FALSE(m.has_two_numbers()) << "nothing to add up";
}

TEST(CsvPickerModel, AComputedXCanBeOutOfOrder)
{
    CsvPickerModel m;
    m.reset(parse("sec,nanosec,v\n2,0,3\n1,500000000,2\n1,0,1\n"));
    m.use_seconds_fraction();
    EXPECT_FALSE(m.x_in_order());
    // While another formula is typed that is not known.
    m.use_x_formula();
    EXPECT_FALSE(m.x_in_order());
    m.edit_x_formula("-sec");
    EXPECT_TRUE(m.x_in_order());
    m.edit_x_formula("sec + nanosec / 1e9");
    m.finish_x_formula();
    EXPECT_FALSE(m.x_in_order());

    // What was found for the formula does not hold for a column.
    m.set_x_col(0);
    EXPECT_FALSE(m.x_in_order());
    m.use_x_formula();
    m.edit_x_formula("-sec");
    m.finish_x_formula();
    EXPECT_TRUE(m.x_in_order());
    m.set_x_col(0);
    EXPECT_FALSE(m.x_in_order());
    m.use_seconds_fraction();

    m.set_sort_by_x(true);
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, m.make_request("a.csv", false)), 1u);
    const auto& line = dynamic_cast<const LineSeries&>(*fig.axes()[0]->series()[0]);
    EXPECT_DOUBLE_EQ(abs_x(line, 0), 1.0);
    EXPECT_DOUBLE_EQ(abs_x(line, 1), 1.5);
    EXPECT_DOUBLE_EQ(abs_y(line, 2), 3.0);
}

TEST(CsvPickerModel, DatesInAFormula)
{
    CsvPickerModel m;
    m.reset(parse("day,ms,v\n01/02/2024,500,1\n02/02/2024,0,2\n"));
    m.use_x_formula();
    m.edit_x_formula("day + ms / 1e3");
    m.finish_x_formula();
    ASSERT_TRUE(m.x_date_ambiguous());
    EXPECT_EQ(m.x_date_order(), CsvDateOrder::MonthFirst);
    m.set_x_date_order(CsvDateOrder::DayFirst);
    EXPECT_EQ(m.x_date_order(), CsvDateOrder::DayFirst);
    EXPECT_DOUBLE_EQ(m.x_at(0), 1706745600.5) << "1 February";

    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, m.make_request("a.csv", false)), 1u);
    EXPECT_TRUE(fig.axes()[0]->xaxis_datetime());
    EXPECT_DOUBLE_EQ(abs_x(dynamic_cast<const LineSeries&>(*fig.axes()[0]->series()[0]), 0),
                     1706745600.5);
}

TEST(CsvPickerModel, DatesInAFormulaHaveOneOrder)
{
    CsvPickerModel m;
    m.reset(parse("start,end,v\n01/02/2024,02/02/2024,1\n"
                  "02/02/2024,02/02/2024,2\n01/03/2024,02/03/2024,3\n"));
    m.use_x_formula();
    m.edit_x_formula("end - start");
    m.finish_x_formula();
    EXPECT_EQ(m.x_date_order(), CsvDateOrder::DayFirst);
    EXPECT_DOUBLE_EQ(m.x_at(2), 86400.0);
    m.set_x_date_order(CsvDateOrder::MonthFirst);
    EXPECT_EQ(m.data()->date_order(0), CsvDateOrder::MonthFirst);
    EXPECT_EQ(m.data()->date_order(1), CsvDateOrder::MonthFirst);
}

TEST(CsvPickerModel, AComputedXIn3D)
{
    CsvPickerModel m;
    m.reset(parse("sec,nanosec,v,w\n1,0,3,4\n1,500000000,5,6\n"));
    m.use_seconds_fraction();
    m.set_z_col(3);
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, m.make_request("a.csv", false)), 1u);
    const auto* ax = dynamic_cast<const Axes3D*>(fig.all_axes().back().get());
    ASSERT_NE(ax, nullptr);
    EXPECT_EQ(ax->xlabel(), "Time (s)");
}

// ─── Precision and dates ────────────────────────────────────────────────────

TEST(CsvPlot, EveryValueReachesTheSeriesAsWritten)
{
    std::string text = "t,lat\n";
    for (int i = 0; i < 100; ++i)
        text += std::format("{:.6f},{:.7f}\n", 1.7e9 + i * 1e-3, 47.3977419 + i * 1e-7);
    const auto  data = parse(text);
    Axes        ax;
    LineSeries* line = plot_csv_column(ax, *data, "log.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    for (size_t i = 0; i < 100; ++i)
    {
        EXPECT_DOUBLE_EQ(line->x_offset() + line->x_at(i), data->columns[0][i]);
        EXPECT_DOUBLE_EQ(line->y_offset() + line->y_at(i), data->columns[1][i]);
    }
}

// Floats step by 0.4 m at that latitude and by half a metre at that northing.
TEST(CsvPlot, A3dPlotKeepsLargeCoordinates)
{
    std::string text = "lat,north,h\n";
    for (int i = 0; i < 100; ++i)
        text += std::format("{:.7f},{:.2f},{}\n", 47.3977 + i * 1e-6, 5250000.0 + i * 0.01, i);
    CsvPlotRequest req;
    req.path   = "log.csv";
    req.data   = parse(text);
    req.x_col  = 0;
    req.y_cols = {1};
    req.z_col  = 2;
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, req), 1u);
    auto& ax = fig.subplot3d(1, 1, 1);
    EXPECT_EQ(ax.xlabel(), "lat");
    EXPECT_EQ(ax.ylabel(), "north");
    const auto* s = dynamic_cast<const LineSeries3D*>(ax.series()[0].get());
    ASSERT_NE(s, nullptr);
    for (size_t i = 0; i < 100; ++i)
    {
        EXPECT_EQ(s->x_samples()[i], req.data->columns[0][i]);
        EXPECT_EQ(s->y_samples()[i], req.data->columns[1][i]);
        EXPECT_EQ(s->z_samples()[i], req.data->columns[2][i]);
    }
    EXPECT_LT(ax.y_limits().max - ax.y_limits().min, 1.5);
}

TEST(CsvPicker, TheUserSeesAndChangesAnAmbiguousDateOrder)
{
    CsvPickerModel m;
    m.reset(parse("day,v\n01/02/2024,1\n02/02/2024,2\n"));
    ASSERT_TRUE(m.x_date_ambiguous());
    EXPECT_EQ(m.x_date_order(), CsvDateOrder::MonthFirst);
    const double before = m.data()->columns[0][0];
    m.set_x_date_order(CsvDateOrder::DayFirst);
    EXPECT_TRUE(m.x_date_ambiguous());                           // still shown, still a choice
    EXPECT_EQ(m.data()->columns[0][0] - before, 30 * 86400.0);   // 1 February, not 2 January
    EXPECT_EQ(m.make_request("a.csv", false).data, m.shared_data());

    // A saved layout remembers the choice.
    EXPECT_EQ(csv_column_binding(*m.data(), "a.csv", 0, 1), "csv://a.csv?x=day&dates=dmy#v");

    m.reset(parse("day,v\n01/02/2024,1\n13/02/2024,2\n"));
    EXPECT_FALSE(m.x_date_ambiguous());
}

// ─── Several files with the same columns ────────────────────────────────────

namespace
{

// Three runs, their columns not the same length; `kind` and `layout` as asked.
CsvPlotRequest three_runs(CsvPlotLayout layout)
{
    CsvPlotRequest r;
    r.path   = "/data/run1.csv";
    r.data   = parse("t,speed,alt\n0,1,10\n1,2,20\n");
    r.y_cols = {1, 2};
    r.layout = layout;
    r.more   = {{"/data/run2.csv", parse("t,speed,alt\n0,3,30\n1,4,40\n2,5,50\n")},
                {"/data/run3.csv", parse("t,speed,alt\n0,6,60\n1,7,70\n")}};
    return r;
}

std::vector<std::string> labels(const Axes& ax)
{
    std::vector<std::string> out;
    for (const auto& s : ax.series())
        out.push_back(s->label());
    return out;
}

}   // namespace

TEST(CsvRuns, OneSubplotPerColumnWithALinePerFile)
{
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, three_runs(CsvPlotLayout::Subplots)), 6u);
    ASSERT_EQ(fig.axes().size(), 2u);
    const Axes& speed = *fig.axes()[0];
    const Axes& alt   = *fig.axes()[1];
    EXPECT_EQ(labels(speed),
              (std::vector<std::string>{"speed (run1)", "speed (run2)", "speed (run3)"}));
    EXPECT_EQ(labels(alt), (std::vector<std::string>{"alt (run1)", "alt (run2)", "alt (run3)"}));
    EXPECT_EQ(speed.ylabel(), "speed");
    EXPECT_EQ(alt.ylabel(), "alt");
    for (size_t i = 0; i < 3; ++i)
        EXPECT_EQ(speed.series()[i]->auto_color_index(), alt.series()[i]->auto_color_index());
    EXPECT_NE(speed.series()[0]->auto_color_index(), speed.series()[1]->auto_color_index());
    // The longest file is in view.
    EXPECT_GE(alt.x_limits().max, 2.0);
    EXPECT_GE(alt.y_limits().max, 70.0);
    const auto binding = parse_data_binding(alt.series()[1]->data_binding());
    ASSERT_TRUE(binding);
    EXPECT_EQ(binding->source, "/data/run2.csv");
    EXPECT_EQ(binding->field, "alt");
}

TEST(CsvRuns, ARowOfUnitsInEveryFileIsNoProblem)
{
    const auto run = [](int v)
    {
        return parse(std::format("zeit;temp\ns;\xC2\xB0"
                                 "C\n0,0;{},5\n0,1;{},6\n",
                                 v,
                                 v));
    };
    CsvPlotRequest r;
    r.path   = "/data/run1.csv";
    r.data   = run(20);
    r.x_col  = 0;
    r.y_cols = {1};
    r.more   = {{"/data/run2.csv", run(21)}, {"/data/run3.csv", run(22)}};
    for (const CsvPlotRun& more : r.more)
        EXPECT_EQ(csv_run_problems(r, more), "");
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, r), 3u);
    EXPECT_EQ(fig.axes()[0]->xlabel(), "zeit (s)");
    EXPECT_EQ(fig.axes()[0]->ylabel(),
              "temp (\xC2\xB0"
              "C)");
    EXPECT_EQ(labels(*fig.axes()[0]),
              (std::vector<std::string>{"temp (run1)", "temp (run2)", "temp (run3)"}));
}

TEST(CsvRuns, AColumnThatIsTextInOneFileLeavesTheColoursAlone)
{
    CsvPlotRequest r = three_runs(CsvPlotLayout::Subplots);
    r.more[0].data   = parse("t,speed,alt\n0,3,high\n1,4,low\n");
    EXPECT_EQ(csv_run_problems(r, r.more[0]), "alt is a text column");
    EXPECT_EQ(csv_run_problems(r, r.more[1]), "");

    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, r), 5u);
    const Axes& speed = *fig.axes()[0];
    const Axes& alt   = *fig.axes()[1];
    EXPECT_EQ(labels(alt), (std::vector<std::string>{"alt (run1)", "alt (run3)"}));
    EXPECT_EQ(alt.series()[1]->auto_color_index(), speed.series()[2]->auto_color_index());
}

TEST(CsvRuns, OneColumnGoesOnOneAxes)
{
    CsvPlotRequest r = three_runs(CsvPlotLayout::SameAxes);
    r.y_cols         = {2};
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, r), 3u);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->ylabel(), "alt");
    EXPECT_EQ(labels(*fig.axes()[0]),
              (std::vector<std::string>{"alt (run1)", "alt (run2)", "alt (run3)"}));
}

TEST(CsvRuns, HistogramsOfTheFilesShareTheirBins)
{
    CsvPlotRequest r = three_runs(CsvPlotLayout::Subplots);
    r.kind           = PlotKind::Histogram;
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, r), 6u);
    ASSERT_EQ(fig.axes().size(), 2u);
    const Axes& alt = *fig.axes()[1];
    ASSERT_EQ(labels(alt), (std::vector<std::string>{"alt (run1)", "alt (run2)", "alt (run3)"}));
    EXPECT_EQ(alt.xlabel(), "alt");
    EXPECT_EQ(alt.series()[2]->auto_color_index(), fig.axes()[0]->series()[2]->auto_color_index());
    EXPECT_NE(alt.series()[0]->auto_color_index(), alt.series()[2]->auto_color_index());
}

TEST(CsvRuns, ALaterFileGoesOnThePlotsWithItsColumns)
{
    CsvPlotRequest first = three_runs(CsvPlotLayout::Subplots);
    first.more.clear();
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, first), 2u);
    // speed was zoomed by the user, alt was not.
    fig.axes_mut()[0]->ylim(0.0, 1.0);

    CsvPlotRequest later = three_runs(CsvPlotLayout::MatchByName);
    later.path           = "/data/run4.csv";
    later.data           = parse("t,alt,speed\n0,100,8\n5,200,9\n");
    later.more.clear();
    ASSERT_EQ(plot_csv_selection(fig, nullptr, later), 2u);
    ASSERT_EQ(fig.axes().size(), 2u);
    const Axes& speed = *fig.axes()[0];
    const Axes& alt   = *fig.axes()[1];
    EXPECT_EQ(labels(speed), (std::vector<std::string>{"speed (run1)", "speed (run4)"}));
    EXPECT_EQ(labels(alt), (std::vector<std::string>{"alt (run1)", "alt (run4)"}));
    EXPECT_EQ(speed.series()[1]->auto_color_index(), alt.series()[1]->auto_color_index());
    EXPECT_NE(speed.series()[1]->auto_color_index(), speed.series()[0]->auto_color_index());
    EXPECT_NE(alt.series()[1]->auto_color_index(), alt.series()[0]->auto_color_index());
    EXPECT_DOUBLE_EQ(speed.y_limits().max, 1.0);
    EXPECT_GE(alt.y_limits().max, 200.0);

    // Against another x, or without a plot for one of the columns: not at all.
    later.x_col  = 2;
    later.y_cols = {1};
    EXPECT_EQ(csv_axes_with_columns(fig, later), std::vector<Axes*>{nullptr});
    EXPECT_EQ(plot_csv_selection(fig, nullptr, later), 0u);
    later.data    = parse("t,alt,rpm\n0,1,2\n1,2,3\n");
    later.x_col   = 0;
    later.y_cols  = {1, 2};
    const auto on = csv_axes_with_columns(fig, later);
    ASSERT_EQ(on.size(), 2u);
    EXPECT_EQ(on[0], fig.axes()[1].get());
    EXPECT_EQ(on[1], nullptr);
    EXPECT_EQ(plot_csv_selection(fig, nullptr, later), 0u);
}

TEST(CsvRuns, XIsMadeAsInTheFirstFile)
{
    // By the same formula.
    CsvPickerModel m;
    m.reset(parse("sec,nanosec,ax\n5,500000000,1\n6,0,2\n"));
    m.use_seconds_fraction();
    const auto  first = m.plot_data();
    const int   x     = m.plot_x_col();
    std::string error;
    auto        run = csv_with_x_like(*first, x, parse("sec,nanosec,ax\n8,250000000,1\n"), &error);
    ASSERT_TRUE(run) << error;
    ASSERT_EQ(run->num_cols, 4u);
    EXPECT_DOUBLE_EQ(run->columns[3][0], 8.25);
    EXPECT_EQ(run->x_formula, first->x_formula);

    // Dates that read both ways are read in the order chosen for the first.
    CsvPickerModel dates;
    dates.reset(parse("day,v\n01/02/2024,1\n03/04/2024,2\n"));
    dates.set_x_date_order(CsvDateOrder::MonthFirst);
    const auto other = parse("day,v\n05/06/2024,1\n07/08/2024,2\n");
    run              = csv_with_x_like(*dates.plot_data(), 0, other, &error);
    ASSERT_TRUE(run);
    EXPECT_EQ(run->date_order(0), CsvDateOrder::MonthFirst);
    dates.set_x_date_order(CsvDateOrder::DayFirst);
    run = csv_with_x_like(*dates.plot_data(), 0, other, &error);
    ASSERT_TRUE(run);
    EXPECT_EQ(run->date_order(0), CsvDateOrder::DayFirst);

    // No numbers to plot against.
    EXPECT_FALSE(csv_with_x_like(*parse("t,v\n0,1\n1,2\n"), 0, parse("t,v\na,1\nb,2\n"), &error));
    EXPECT_EQ(error, "t is a text column");
}

// A run without a fault has no such word.
TEST(CsvRuns, AFormulaMayNameAStateThatARunDoesNotReach)
{
    const auto  first = parse("t,state,v\n0,RAMP,1\n1,STABLE,2\n2,FAULT,3\n");
    const auto  other = parse("t,state,v\n0,RAMP,1\n1,RAMP,2\n");
    std::string error;
    auto        with = csv_with_x_formula(*first, "state != \"FAULT\" ? t : nan", "", &error);
    ASSERT_EQ(error, "");
    const auto run = csv_with_x_like(with, 3, other, &error);
    ASSERT_TRUE(run) << error;
    EXPECT_EQ(run->columns.at(3), (std::vector<double>{0, 1}));
    // It has no x at all: say why.
    with = csv_with_x_formula(*first, "state == \"STABLE\" ? t : nan", "", &error);
    ASSERT_EQ(error, "");
    EXPECT_FALSE(csv_with_x_like(with, 3, other, &error));
    EXPECT_EQ(error, "state is never \"STABLE\". It has RAMP");
}

TEST(CsvRuns, RowsAreSortedInEveryFile)
{
    CsvPlotRequest r;
    r.path   = "/data/run1.csv";
    r.data   = parse("t,v\n0,1\n1,2\n");
    r.y_cols = {1};
    r.more   = {{"/data/run2.csv", parse("t,v\n2,5\n0,3\n1,4\n")}};
    EXPECT_EQ(csv_run_problems(r, r.more[0]), "t is not in increasing order");
    r.sort_by_x = true;
    EXPECT_EQ(csv_run_problems(r, r.more[0]), "");
    Figure fig;
    ASSERT_EQ(plot_csv_selection(fig, nullptr, r), 2u);
    const auto& line = dynamic_cast<const LineSeries&>(*fig.axes()[0]->series()[1]);
    EXPECT_DOUBLE_EQ(abs_y(line, 0), 3.0);
    EXPECT_DOUBLE_EQ(abs_x(line, 2), 2.0);
}

TEST(CsvRuns, ColumnsOfAFileComeFromItsFirstRows)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_csv_runs_head.csv";
    {
        std::ofstream out(path);
        out << "units;in SI\nt;v\n";
        for (int i = 0; i < 60000; ++i)
            out << i << ";" << i << "\n";
    }
    CsvOptions options;
    options.header_line = 2;
    EXPECT_EQ(csv_file_columns(path.string(), options), (std::vector<std::string>{"t", "v"}));
    std::filesystem::remove(path);
    EXPECT_TRUE(csv_file_columns(path.string(), options).empty());

    // Of any table: the runs of a test saved with numpy.savez.
    const std::string     values = test::npy("'<f8'", "(2,)", std::string(16, '\0'));
    const test::TableFile npz("run.npz", test::zip({{"v.npy", values}, {"t.npy", values}}));
    EXPECT_EQ(csv_file_columns(npz.path(), {}), (std::vector<std::string>{"t", "v"}));
}

TEST(CsvRuns, AFileIsHiddenInEveryPlotAsOneStep)
{
    Figure fig;
    plot_csv_selection(fig, nullptr, three_runs(CsvPlotLayout::Subplots));
    UndoManager      undo;
    series_ops::Host host;
    host.undo = &undo;
    std::string name;
    const auto  run3 = csv_curves_of_file(fig, *fig.axes()[0]->series()[2], &name);
    EXPECT_EQ(name, "run3.csv");
    ASSERT_EQ(run3.size(), 2u);
    const double before = fig.axes()[1]->y_limits().max;
    series_ops::set_visible(host, fig, run3, false, "Hide run3.csv");
    for (const auto& ax : fig.axes())
    {
        EXPECT_TRUE(ax->series()[0]->visible());
        EXPECT_TRUE(ax->series()[1]->visible());
        EXPECT_FALSE(ax->series()[2]->visible());
    }
    EXPECT_LT(fig.axes()[1]->y_limits().max, before) << "the other plot fits what is left, too";
    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(undo.can_undo());
    EXPECT_TRUE(fig.axes()[0]->series()[2]->visible());
    EXPECT_TRUE(fig.axes()[1]->series()[2]->visible());

    // Files of one name in folders of their own.
    CsvPlotRequest folders = three_runs(CsvPlotLayout::Subplots);
    folders.path           = "/run1/imu.csv";
    folders.more[0].path   = "/run2/imu.csv";
    folders.more[1].path   = "/run3/imu.csv";
    Figure same_name;
    plot_csv_selection(same_name, nullptr, folders);
    EXPECT_EQ(same_name.axes()[0]->series()[1]->label(), "speed (run2/imu.csv)");
    csv_curves_of_file(same_name, *same_name.axes()[0]->series()[1], &name);
    EXPECT_EQ(name, "run2/imu.csv");

    // One file alone is compared with nothing.
    CsvPlotRequest alone = three_runs(CsvPlotLayout::Subplots);
    alone.more.clear();
    Figure single;
    plot_csv_selection(single, nullptr, alone);
    EXPECT_TRUE(csv_curves_of_file(single, *single.axes()[0]->series()[0]).empty());
}

TEST(CsvPickerModel, SuggestsALayoutForSeveralFiles)
{
    CsvPickerModel m;
    m.reset(parse("t,a,b\n0,1,2\n1,2,3\n"));
    EXPECT_EQ(m.layout(false), CsvPlotLayout::SameAxes);
    m.set_more_files(4);
    EXPECT_EQ(m.layout(false), CsvPlotLayout::Subplots);
    EXPECT_EQ(m.layout(true), CsvPlotLayout::NewFigure);
    m.toggle(2);
    EXPECT_EQ(m.layout(false), CsvPlotLayout::SameAxes);
}

// ─── Columns of words ────────────────────────────────────────────────────────

namespace
{

std::vector<std::string> names_of(const Series& s)
{
    std::vector<std::string> out;
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        for (size_t i = 0; i < states->point_count(); ++i)
            out.push_back(states->name_at(i));
    return out;
}

}   // namespace

TEST(CsvPlotStates, AColumnOfWordsBecomesAStrip)
{
    const auto data = parse("time,state,v\n"
                            "2026-03-15T20:47:00Z,OK,1\n"
                            "2026-03-15T20:47:01Z,WARN,2\n"
                            "2026-03-15T20:47:02Z,,3\n"
                            "2026-03-15T20:47:03Z,OK,4\n");
    Figure     fig;
    Axes&      ax = fig.subplot(1, 1, 1);
    ASSERT_NE(plot_csv_signal(ax, *data, "/d/run.csv", 0, 2), nullptr);
    const AxisLimits y = ax.y_limits();
    std::string      error;
    Series* const    states = plot_csv_signal(ax, *data, "/d/run.csv", 0, 1, &error);
    ASSERT_NE(states, nullptr) << error;
    EXPECT_EQ(names_of(*states), (std::vector<std::string>{"OK", "WARN", "", "OK"}));
    EXPECT_EQ(states->label(), "state");
    EXPECT_TRUE(ax.xaxis_datetime());
    const auto& strip = dynamic_cast<const StateSeries&>(*states);
    EXPECT_DOUBLE_EQ(strip.x_offset() + strip.x_at(3) - strip.x_offset() - strip.x_at(0), 3.0);
    EXPECT_LT(ax.y_limits().min, y.min) << "room for the strip";
    EXPECT_DOUBLE_EQ(ax.y_limits().max, y.max);
    const auto binding = parse_data_binding(states->data_binding());
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(binding->field, "state");

    // Drawn as numbers it is refused, with a reason.
    EXPECT_EQ(plot_csv_column(ax, *data, "/d/run.csv", 0, 1, &error), nullptr);
    EXPECT_EQ(error, "state is a text column");
}

TEST(CsvPlotStates, ASelectionMixesCurvesAndStrips)
{
    CsvPlotRequest request;
    request.data   = parse("t,v,state,mode\n0,1,OK,3\n1,2,WARN,4\n2,3,OK,4\n");
    request.path   = "/d/run.csv";
    request.x_col  = 0;
    request.y_cols = {1, 2};
    {
        Figure fig;
        EXPECT_EQ(plot_csv_selection(fig, nullptr, request), 2u);
        ASSERT_EQ(fig.axes().size(), 1u);
        EXPECT_EQ(fig.axes()[0]->ylabel(), "v") << "the only one with a y";
        EXPECT_EQ(names_of(*fig.axes()[0]->series()[1]),
                  (std::vector<std::string>{"OK", "WARN", "OK"}));
    }
    // Numbers as states.
    request.y_cols = {3, 2};
    request.kind   = PlotKind::States;
    {
        Figure fig;
        EXPECT_EQ(plot_csv_selection(fig, nullptr, request), 2u);
        EXPECT_EQ(names_of(*fig.axes()[0]->series()[0]), (std::vector<std::string>{"3", "4", "4"}));
        EXPECT_FALSE(fig.axes()[0]->series()[0]->data_binding().empty());
    }
    // A histogram has no use for words.
    request.kind = PlotKind::Histogram;
    {
        Figure fig;
        EXPECT_EQ(plot_csv_selection(fig, nullptr, request), 1u);
    }
}

TEST(PlotKindStates, ALineAndBack)
{
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    LineSeries& line =
        ax.line(std::vector<double>{1.8e9, 1.8e9 + 1, 1.8e9 + 2, 1.8e9 + 3},
                std::vector<double>{2, 2, std::numeric_limits<double>::quiet_NaN(), 0.5});
    line.label("mode").set_data_binding("csv://f.csv?x=t#mode");
    EXPECT_EQ(plot_as_blocked_reason(line, PlotKind::States), "");
    Series* const states = convert_series_now(ax, line, PlotKind::States);
    ASSERT_NE(states, nullptr);
    EXPECT_EQ(names_of(*states), (std::vector<std::string>{"2", "2", "", "0.5"}));
    EXPECT_EQ(states->label(), "mode");
    EXPECT_EQ(states->data_binding(), "csv://f.csv?x=t#mode");
    const auto& strip = dynamic_cast<const StateSeries&>(*states);
    EXPECT_EQ(strip.x_offset() + strip.x_at(3), 1.8e9 + 3);

    Series* const back = convert_series_now(ax, *states, PlotKind::Line);
    ASSERT_NE(back, nullptr);
    const auto& again = dynamic_cast<const LineSeries&>(*back);
    EXPECT_EQ(again.y_offset() + again.y_at(0), 2.0);
    EXPECT_TRUE(std::isnan(again.y_at(2)));
    EXPECT_EQ(again.y_offset() + again.y_at(3), 0.5);
    EXPECT_EQ(again.draw_style(), DrawStyle::StepsPost);
    EXPECT_EQ(ax.series().size(), 1u);

    // Words have no numbers to go back to.
    StateSeries& words = ax.states(std::vector<double>{0, 1}, std::vector<std::string>{"1", "RUN"});
    EXPECT_EQ(plot_as_blocked_reason(words, PlotKind::Line), "The states are words, not numbers");
    EXPECT_EQ(convert_series_now(ax, words, PlotKind::Line), nullptr);

    // A signal with many values is no series of states.
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 100; ++i)
    {
        x.push_back(i);
        y.push_back(std::sin(i));
    }
    LineSeries& wave = ax.line(x, y);
    EXPECT_EQ(plot_as_blocked_reason(wave, PlotKind::States),
              "More than 64 different values, too many to plot as states");
    // The answer follows the data.
    wave.set_y(std::vector<double>(100, 1.0));
    EXPECT_EQ(plot_as_blocked_reason(wave, PlotKind::States), "");
}
