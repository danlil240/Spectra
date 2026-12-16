#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "math/expression_engine.hpp"
#include "ui/plot/plot_annotations.hpp"

TEST(PlotAnnotations, HorizontalReferenceLine)
{
    spectra::Axes ax;
    auto&         line = spectra::ui::add_horizontal_reference_line(ax, 0.0f, "y = 0");
    ASSERT_EQ(line.point_count(), 2u);
    EXPECT_FLOAT_EQ(line.y_data()[0], 0.0f);
    EXPECT_FLOAT_EQ(line.y_data()[1], 0.0f);
    EXPECT_FALSE(line.show_in_legend());
    EXPECT_TRUE(line.is_reference_line());
}

TEST(PlotAnnotations, VerticalReferenceLine)
{
    spectra::Axes ax;
    auto&         line = spectra::ui::add_vertical_reference_line(ax, 1.5f);
    ASSERT_EQ(line.point_count(), 2u);
    EXPECT_FLOAT_EQ(line.x_data()[0], 1.5f);
    EXPECT_FLOAT_EQ(line.x_data()[1], 1.5f);
    EXPECT_TRUE(line.is_reference_line());
}

TEST(PlotAnnotations, CopyPreservesLegendAndReferenceFlags)
{
    spectra::Axes ax;
    auto&         src = spectra::ui::add_horizontal_reference_line(ax, 1.0f, "ref");
    src.set_show_in_legend(false);
    src.set_reference_line(true);

    spectra::LineSeries copy = src;
    EXPECT_FALSE(copy.show_in_legend());
    EXPECT_TRUE(copy.is_reference_line());
}

TEST(PlotAnnotations, LegendHiddenDataSeriesIsNotReferenceLine)
{
    float         x[] = {0.0f, 1.0f};
    float         y[] = {0.0f, 1.0f};
    spectra::Axes ax;
    auto&         line = ax.plot(std::span<const float>(x, 2), std::span<const float>(y, 2), "r-");
    line.set_show_in_legend(false);
    EXPECT_FALSE(line.is_reference_line());
}

TEST(PlotAnnotations, FunctionPlotParabola)
{
    spectra::Axes             ax;
    spectra::ExpressionEngine expr;
    spectra::CompileOptions   options;
    options.plain_names = true;
    ASSERT_TRUE(expr.compile("x^2", options).ok);
    auto& line = spectra::ui::add_function_plot(ax, expr, -2.0f, 2.0f, 5, "x^2");
    ASSERT_EQ(line.point_count(), 5u);
    EXPECT_FLOAT_EQ(line.x_data()[0], -2.0f);
    EXPECT_FLOAT_EQ(line.y_data()[0], 4.0f);
    EXPECT_FLOAT_EQ(line.y_data()[2], 0.0f);
}

// QA S2-41: Plot Function offered the padded view range (-24.9995 ..
// 524.98949 for 0..500 data) as its X range.  It now offers the data range.
TEST(PlotAnnotations, FunctionDefaultRangeIsTheDataRange)
{
    spectra::Axes ax;
    double        lo = 0.0, hi = 0.0;
    EXPECT_FALSE(spectra::ui::data_x_range(ax, lo, hi));   // nothing plotted

    std::vector<float> x(501), y(501);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    ax.line(x, y);
    spectra::ui::add_horizontal_reference_line(ax, 3.0);   // spans the view: ignored
    ASSERT_TRUE(spectra::ui::data_x_range(ax, lo, hi));
    EXPECT_DOUBLE_EQ(lo, 0.0);
    EXPECT_DOUBLE_EQ(hi, 500.0);

    // Hidden series do not count; scatter does.
    ax.scatter(std::vector<float>{-10.0f, 600.0f}, std::vector<float>{0.0f, 1.0f}).visible(false);
    ASSERT_TRUE(spectra::ui::data_x_range(ax, lo, hi));
    EXPECT_DOUBLE_EQ(hi, 500.0);
    ax.series().back()->visible(true);
    ASSERT_TRUE(spectra::ui::data_x_range(ax, lo, hi));
    EXPECT_DOUBLE_EQ(lo, -10.0);
    EXPECT_DOUBLE_EQ(hi, 600.0);

    // Float data is offered as typed (499.99, not 499.98999023...).
    spectra::Axes ax2;
    ax2.line(std::vector<float>{0.01f, 499.99f}, std::vector<float>{0.0f, 1.0f});
    ASSERT_TRUE(spectra::ui::data_x_range(ax2, lo, hi));
    EXPECT_DOUBLE_EQ(lo, 0.01);
    EXPECT_DOUBLE_EQ(hi, 499.99);
}
