// Axes3D defaults and view helpers without a GPU: camera reset, auto fit, zoom
// with equal aspect, an empty range.

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

#include <spectra/math3d.hpp>
#include <spectra/series3d.hpp>

#include "core/axes3d.hpp"
#include "ui/camera/camera.hpp"

using namespace spectra;

TEST(Axes3DView, AutoFitWithoutSeriesIsTheUnitBox)
{
    Axes3D axes;
    axes.auto_fit();
    for (const AxisLimits lim : {axes.x_limits(), axes.y_limits(), axes.z_limits()})
    {
        EXPECT_EQ(lim.min, -1.0);
        EXPECT_EQ(lim.max, 1.0);
    }
}

TEST(Axes3DView, BorderToggle)
{
    Axes3D axes;
    EXPECT_TRUE(axes.border_enabled());
    axes.show_border(false);
    EXPECT_FALSE(axes.border_enabled());
    axes.set_border_enabled(true);
    EXPECT_TRUE(axes.border_enabled());
}

TEST(Axes3DView, ZeroWidthRangeIsWidened)
{
    Axes3D axes;
    axes.xlim(0.0, 0.0);
    EXPECT_EQ(axes.x_limits().min, -0.5);
    EXPECT_EQ(axes.x_limits().max, 0.5);
    EXPECT_GT(axes.compute_x_ticks().positions.size(), 1u);
}

TEST(Axes3DView, ResetCameraRestoresTheDefaultView)
{
    Axes3D axes;
    axes.camera().azimuth         = 123.0f;
    axes.camera().elevation       = -40.0f;
    axes.camera().distance        = 3.0f;
    axes.camera().projection_mode = Camera::ProjectionMode::Orthographic;
    axes.reset_camera();

    EXPECT_NEAR(axes.camera().distance, Axes3D::box_half_size() * 2.0f * 2.2f, 1e-3f);
    EXPECT_NEAR(axes.camera().azimuth, 45.0f, 1e-3f);
    EXPECT_NEAR(axes.camera().elevation, 30.0f, 1e-3f);
    EXPECT_EQ(axes.camera().projection_mode, Camera::ProjectionMode::Perspective);
}

TEST(Axes3DView, AutoFitSkipsHiddenSeriesAndMatchesTheOrthoSize)
{
    Axes3D                   axes;
    const std::vector<float> near_points{0.0f, 1.0f};
    const std::vector<float> far_points{0.0f, 1000.0f};
    axes.scatter3d(near_points, near_points, near_points);
    axes.scatter3d(far_points, far_points, far_points).visible(false);
    axes.camera().ortho_size = 999.0f;
    axes.auto_fit();

    EXPECT_LT(axes.x_limits().max, 5.0);
    EXPECT_NEAR(axes.camera().ortho_size, axes.camera().perspective_matched_ortho_size(), 1e-3f);
}

TEST(Axes3DView, ZoomWithEqualAspectKeepsTheRawSpans)
{
    Axes3D axes;
    axes.xlim(0.0, 10.0);
    axes.ylim(0.0, 2.0);
    axes.zlim(0.0, 2.0);
    axes.equal_aspect(true);
    axes.zoom_limits(0.5f);
    axes.equal_aspect(false);
    // Half of the raw span of 2, not of the 10 that equal aspect shows.
    EXPECT_LT(axes.y_limits().max - axes.y_limits().min, 2.0);
}

// 5 % of the data on each side, without the noise of a float.
TEST(Axes3DView, AutomaticLimitsAreRound)
{
    Axes3D                   axes;
    const std::vector<float> v{0.0f, 9.0f};
    axes.line3d(v, v, v);
    EXPECT_DOUBLE_EQ(axes.x_limits().min, -0.45);
    EXPECT_DOUBLE_EQ(axes.y_limits().max, 9.45);
}
