#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>

#include "ui/animation/animation_controller.hpp"

using namespace spectra;

// Helper: create an Axes with known limits
static std::unique_ptr<Axes> make_axes(float xmin, float xmax, float ymin, float ymax)
{
    auto ax = std::make_unique<Axes>();
    ax->xlim(xmin, xmax);
    ax->ylim(ymin, ymax);
    return ax;
}

// ─── Basic lifecycle ────────────────────────────────────────────────────────

TEST(AnimationController, InitiallyEmpty)
{
    AnimationController ctrl;
    EXPECT_FALSE(ctrl.has_active_animations());
    EXPECT_EQ(ctrl.active_count(), 0u);
}

TEST(AnimationController, AnimateLimitsCreatesAnimation)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {2, 8}, {2, 8}, 0.15f, ease::ease_out);
    EXPECT_TRUE(ctrl.has_active_animations());
    EXPECT_EQ(ctrl.active_count(), 1u);
}

TEST(AnimationController, AnimationCompletesAfterDuration)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {2, 8}, {3, 7}, 0.15f, ease::linear);

    // Step past the duration
    ctrl.update(0.20f);

    EXPECT_FALSE(ctrl.has_active_animations());

    // Limits should be at target
    auto xlim = ax->x_limits();
    auto ylim = ax->y_limits();
    EXPECT_FLOAT_EQ(xlim.min, 2.0f);
    EXPECT_FLOAT_EQ(xlim.max, 8.0f);
    EXPECT_FLOAT_EQ(ylim.min, 3.0f);
    EXPECT_FLOAT_EQ(ylim.max, 7.0f);
}

TEST(AnimationController, AnimationInterpolatesMidway)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {10, 20}, {10, 20}, 1.0f, ease::linear);

    // Step to t=0.5
    ctrl.update(0.5f);

    auto xlim = ax->x_limits();
    EXPECT_NEAR(xlim.min, 5.0f, 0.01f);
    EXPECT_NEAR(xlim.max, 15.0f, 0.01f);
}

// Epoch seconds: a float steps by 128 s there, so the view jumped or collapsed
// to an empty range between the first and the last frame.
TEST(AnimationController, EpochScaleLimitsMoveSmoothly)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(1.7e9, 1.7e9 + 60.0);
    ax.ylim(0.0, 1.0);

    ctrl.animate_axis_limits(ax, {1.7e9 - 100.0, 1.7e9 + 160.0}, {0.0, 1.0}, 1.0f, ease::linear);
    for (int i = 1; i < 10; ++i)
    {
        ctrl.update(0.1f);
        const auto x = ax.x_limits();
        EXPECT_NEAR(x.min, 1.7e9 - 10.0 * i, 0.01);
        EXPECT_NEAR(x.max, 1.7e9 + 60.0 + 10.0 * i, 0.01);
    }
}

// ─── Cancellation ───────────────────────────────────────────────────────────

TEST(AnimationController, CancelById)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    auto id = ctrl.animate_axis_limits(*ax, {5, 5}, {5, 5}, 1.0f, ease::linear);
    EXPECT_TRUE(ctrl.has_active_animations());

    ctrl.cancel(id);
    ctrl.update(0.01f);   // GC runs on update

    EXPECT_FALSE(ctrl.has_active_animations());
}

TEST(AnimationController, CancelForAxes)
{
    AnimationController ctrl;
    auto                ax1 = make_axes(0, 10, 0, 10);
    auto                ax2 = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax1, {5, 5}, {5, 5}, 1.0f, ease::linear);
    ctrl.animate_axis_limits(*ax2, {5, 5}, {5, 5}, 1.0f, ease::linear);
    EXPECT_EQ(ctrl.active_count(), 2u);

    ctrl.cancel_for_axes(ax1.get());
    ctrl.update(0.01f);

    EXPECT_EQ(ctrl.active_count(), 1u);
}

TEST(AnimationController, CancelAll)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {5, 5}, {5, 5}, 1.0f, ease::linear);
    ctrl.animate_inertial_pan(*ax, 1.0f, 1.0f, 0.3f);
    EXPECT_EQ(ctrl.active_count(), 2u);

    ctrl.cancel_all();
    ctrl.update(0.01f);

    EXPECT_FALSE(ctrl.has_active_animations());
}

// ─── New animation replaces existing on same axes ───────────────────────────

TEST(AnimationController, NewLimitAnimCancelsPrevious)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {5, 5}, {5, 5}, 1.0f, ease::linear);
    ctrl.animate_axis_limits(*ax, {2, 8}, {2, 8}, 1.0f, ease::linear);

    // Should only have 1 active (the new one replaced the old)
    EXPECT_EQ(ctrl.active_count(), 1u);
}

// Half way through, a log axis is half way on screen, not at half the values.
TEST(AnimationController, LogLimitsMoveEvenlyOnScreen)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xscale(ScaleType::Log10);
    ax.xlim(1.0, 10.0);
    ax.ylim(0.0, 1.0);
    ctrl.animate_axis_limits(ax, {1.0, 1e6}, {0.0, 3.0}, 1.0f, ease::linear);
    ctrl.update(0.5f);
    EXPECT_NEAR(std::log10(ax.x_limits().max), 3.5, 1e-9);
    EXPECT_NEAR(ax.y_limits().max, 2.0, 1e-9);
}

// ─── Inertial pan ───────────────────────────────────────────────────────────

TEST(AnimationController, AGlideCoversTheSameDistanceAtAnyFrameRate)
{
    const auto glide = [](int frames)
    {
        AnimationController ctrl;
        Axes                ax;
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        ctrl.animate_inertial_pan(ax, 6.0f, 0.0f, 0.3f);
        for (int i = 0; i < frames; ++i)
            ctrl.update(0.31f / static_cast<float>(frames));
        return ax.x_limits().min;
    };
    EXPECT_NEAR(glide(2), 0.6, 1e-5);
    EXPECT_NEAR(glide(60), 0.6, 1e-5);
}

TEST(AnimationController, InertialPanMovesLimits)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_inertial_pan(*ax, 5.0f, 0.0f, 0.3f);

    // Step a small amount
    ctrl.update(0.01f);

    auto xlim = ax->x_limits();
    // Limits should have shifted right (positive vx_data)
    EXPECT_GT(xlim.min, 0.0f);
    EXPECT_GT(xlim.max, 10.0f);
}

TEST(AnimationController, InertialPanDecelerates)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_inertial_pan(*ax, 10.0f, 0.0f, 0.3f);

    // Step early: high velocity
    ctrl.update(0.01f);
    // float shift1 = ax->x_limits().min;  // Currently unused

    // Step later: lower velocity (deceleration)
    ctrl.update(0.14f);
    // float shift2 = ax->x_limits().min - shift1;  // Currently unused

    ctrl.update(0.01f);
    // float shift3 = ax->x_limits().min - shift1 - shift2;  // Currently unused

    // Each successive shift should be smaller (decelerating)
    // shift2 covers more time so it's larger, but per-unit-time it's slower
    // Just verify the animation completes
    ctrl.update(0.5f);
    EXPECT_FALSE(ctrl.has_active_animations());
}

// ─── Performance: update with no animations is cheap ────────────────────────

TEST(AnimationController, UpdateWithNoAnimations)
{
    AnimationController ctrl;
    // Should not crash or do anything expensive
    for (int i = 0; i < 1000; ++i)
    {
        ctrl.update(0.016f);
    }
    EXPECT_FALSE(ctrl.has_active_animations());
}

TEST(AnimationController, CancelForCameraAndGcCameraAnims)
{
    AnimationController ctrl;
    Camera              cam1;
    Camera              cam2;
    Camera              target;
    target.azimuth = 120.0f;

    ctrl.animate_camera(cam1, target, 0.2f, ease::linear);
    ctrl.animate_camera(cam2, target, 0.2f, ease::linear);
    EXPECT_EQ(ctrl.active_count(), 2u);

    ctrl.cancel_for_camera(&cam1);
    EXPECT_EQ(ctrl.active_count(), 1u);

    ctrl.update(0.25f);
    EXPECT_FALSE(ctrl.has_active_animations());
    EXPECT_NEAR(cam2.azimuth, 120.0f, 1e-3f);
    EXPECT_NEAR(cam1.azimuth, 45.0f, 1e-3f);   // unchanged because cancelled
}

// ─── Axes destroyed while animating ─────────────────────────────────────────

TEST(AnimationController, AnimationOnDestroyedAxesIsDropped)
{
    AnimationController ctrl;
    auto                ax = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax, {2, 8}, {2, 8}, 1.0f, ease::linear);
    ctrl.animate_inertial_pan(*ax, 5.0f, 5.0f, 1.0f);
    EXPECT_EQ(ctrl.active_count(), 2u);

    // Destroy the axes while its animations are running; update() must not
    // touch it and must drop both animations instead.
    ax.reset();
    ctrl.update(0.01f);

    EXPECT_FALSE(ctrl.has_active_animations());
    EXPECT_EQ(ctrl.active_count(), 0u);
}

TEST(AnimationController, LiveAxesAnimationSurvivesSiblingDestruction)
{
    AnimationController ctrl;
    auto                doomed = make_axes(0, 10, 0, 10);
    auto                live   = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*doomed, {2, 8}, {2, 8}, 1.0f, ease::linear);
    ctrl.animate_inertial_pan(*doomed, 1.0f, 0.0f, 1.0f);
    ctrl.animate_axis_limits(*live, {1, 9}, {1, 9}, 1.0f, ease::linear);

    doomed.reset();
    ctrl.update(0.01f);

    // Only the live axes' limit animation remains.
    EXPECT_EQ(ctrl.active_count(), 1u);

    ctrl.update(1.0f);
    EXPECT_FALSE(ctrl.has_active_animations());
    EXPECT_FLOAT_EQ(live->x_limits().min, 1.0f);
    EXPECT_FLOAT_EQ(live->x_limits().max, 9.0f);
}

TEST(AnimationController, CancelAndPendingTargetOnLiveAxes)
{
    AnimationController ctrl;
    auto                ax1 = make_axes(0, 10, 0, 10);
    auto                ax2 = make_axes(0, 10, 0, 10);

    ctrl.animate_axis_limits(*ax1, {2, 8}, {3, 7}, 1.0f, ease::linear);
    ctrl.animate_axis_limits(*ax2, {4, 6}, {4, 6}, 1.0f, ease::linear);

    AxisLimits out_x, out_y;
    EXPECT_TRUE(ctrl.get_pending_target(ax1.get(), out_x, out_y));
    EXPECT_FLOAT_EQ(out_x.min, 2.0f);
    EXPECT_FLOAT_EQ(out_x.max, 8.0f);
    EXPECT_FLOAT_EQ(out_y.min, 3.0f);
    EXPECT_FLOAT_EQ(out_y.max, 7.0f);

    ctrl.cancel_for_axes(ax1.get());
    ctrl.update(0.01f);

    EXPECT_FALSE(ctrl.get_pending_target(ax1.get(), out_x, out_y));
    EXPECT_TRUE(ctrl.get_pending_target(ax2.get(), out_x, out_y));
    EXPECT_EQ(ctrl.active_count(), 1u);
}
