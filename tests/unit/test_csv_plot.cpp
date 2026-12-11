// CSV plot helper and Column Picker model (QA 2026-12): both plot routes use
// plot_csv_column(), so offsets, datetime axes and labels cannot diverge.

#include <cmath>
#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include "ui/data/csv_picker_model.hpp"
#include "ui/data/csv_plot.hpp"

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
    EXPECT_TRUE(self->data_binding().empty());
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

TEST(CsvPickerModel, TextColumnsAreNeverSelected)
{
    CsvPickerModel m;
    m.reset(parse("t,v,state\n0,1,OK\n1,2,WARN\n"));
    EXPECT_EQ(m.selected(), (std::vector<int>{1}));
    m.toggle(2);
    m.click(2, false);
    m.select_all_listed();
    EXPECT_EQ(m.selected(), (std::vector<int>{1}));
    // Still listed (drawn greyed), unlike the X column.
    EXPECT_EQ(m.listed(), (std::vector<int>{1, 2}));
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
