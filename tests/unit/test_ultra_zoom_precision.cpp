// Where the renderer puts points at deep zoom: far from zero a float cannot hold
// a position to the pixel, so samples are uploaded relative to the view.

#include <gtest/gtest.h>

#include <cmath>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "render/renderer.hpp"
#include "support/draw_log_backend.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;
using spectra::test::DrawLogBackend;
using spectra::test::LoggedDraw;

namespace
{

class UltraZoomPrecision : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        backend_.log_geometry = true;
        ASSERT_TRUE(renderer_.init());
        axes_.ylim(0.0, 1.0);
    }

    // Draws one frame.  Returns where the vertex shader puts each point of the
    // scatter series, as a fraction of the plot: 0 left, 1 right.
    std::vector<float> drawn_x()
    {
        backend_.draws.clear();
        figure_.compute_layout();
        renderer_.render_figure_content(figure_);
        const std::vector<LoggedDraw> draws = backend_.series_draws();
        EXPECT_EQ(draws.size(), 1u);
        if (draws.size() != 1 || draws[0].pipeline != PipelineType::Scatter)
            return {};
        // As in scatter.vert, in float.
        const LoggedDraw&        d      = draws[0];
        const std::vector<float> points = backend_.floats(d.buffer);
        std::vector<float>       out;
        for (size_t i = 0; i < series_->point_count(); ++i)
        {
            const float p = points.at(i * 2) + d.pc.data_offset_x;
            out.push_back((d.proj[0] * p + d.proj[12]) * 0.5f + 0.5f);
        }
        return out;
    }

    void scatter(const std::vector<double>& x)
    {
        series_ = &axes_.scatter(x, std::vector<double>(x.size(), 0.5));
    }

    static constexpr float PIXEL = 1.0f / 1920.0f;

    DrawLogBackend   backend_;
    ui::ThemeManager theme_;
    Renderer         renderer_{backend_, theme_};
    Figure           figure_{{.width = 1920, .height = 1080}};
    Axes&            axes_   = figure_.subplot(1, 1, 1);
    ScatterSeries*   series_ = nullptr;
};

}   // namespace

TEST_F(UltraZoomPrecision, PointsFarFromZeroAreOnTheirPixel)
{
    // Neighbouring floats at 1e8 are 8 apart.
    scatter({1e8 - 25.0, 1e8 - 1.0, 1e8, 1e8 + 1.0, 1e8 + 25.0});
    axes_.xlim(1e8 - 50.0, 1e8 + 50.0);
    const auto x = drawn_x();
    ASSERT_EQ(x.size(), 5u);
    EXPECT_NEAR(x[0], 0.25f, 0.1f * PIXEL);
    EXPECT_NEAR(x[1], 0.49f, 0.1f * PIXEL);
    EXPECT_NEAR(x[2], 0.50f, 0.1f * PIXEL);
    EXPECT_NEAR(x[3], 0.51f, 0.1f * PIXEL);
    EXPECT_NEAR(x[4], 0.75f, 0.1f * PIXEL);
}

TEST_F(UltraZoomPrecision, ASmallPanKeepsPointsOnTheirPixel)
{
    // 1 ms of a time stamp fills the plot.
    const double t = 1.7e9;
    scatter({t, t + 0.25e-3, t + 10e-3, t + 10.25e-3});
    axes_.xlim(t - 0.5e-3, t + 0.5e-3);
    auto x = drawn_x();
    ASSERT_EQ(x.size(), 4u);
    EXPECT_NEAR(x[0], 0.50f, PIXEL);
    EXPECT_NEAR(x[1], 0.75f, PIXEL);

    axes_.xlim(t + 9.5e-3, t + 10.5e-3);   // ten plots further
    x = drawn_x();
    ASSERT_EQ(x.size(), 4u);
    EXPECT_NEAR(x[2], 0.50f, PIXEL);
    EXPECT_NEAR(x[3], 0.75f, PIXEL);
}

TEST_F(UltraZoomPrecision, AFarPanUploadsThePointsAgain)
{
    // Relative to the first view the last points are 2^23 away, where a float
    // has no half units: the second view needs its own upload.
    const double away = 8388608.0;
    scatter({-1.0, 0.0, 1.0, away, away + 1.0});
    axes_.xlim(-2.0, 2.0);
    auto x = drawn_x();
    ASSERT_EQ(x.size(), 5u);
    EXPECT_NEAR(x[0], 0.25f, 0.1f * PIXEL);
    EXPECT_NEAR(x[2], 0.75f, 0.1f * PIXEL);

    axes_.xlim(away - 1.5, away + 2.5);
    x = drawn_x();
    ASSERT_EQ(x.size(), 5u);
    EXPECT_NEAR(x[3], 0.375f, 0.1f * PIXEL);
    EXPECT_NEAR(x[4], 0.625f, 0.1f * PIXEL);
}

TEST_F(UltraZoomPrecision, AViewNarrowerThanADoubleCanTellIsFinite)
{
    scatter({1e8});
    axes_.xlim(1e8 - 5e-11, 1e8 + 5e-11);
    const auto x = drawn_x();
    ASSERT_EQ(x.size(), 1u);
    EXPECT_TRUE(std::isfinite(x[0]));
}
