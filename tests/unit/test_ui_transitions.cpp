#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/animator.hpp>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>

#include "ui/animation/animation_controller.hpp"
#include "ui/layout/layout_manager.hpp"

using namespace spectra;

// ─── Transition convergence (layout animations) ─────────────────────────────

TEST(UiTransitions, InspectorOpenConvergesWithinBudget)
{
    LayoutManager lm;
    lm.set_inspector_visible(true);
    lm.update(1280.0f, 720.0f, 0.0f);   // snap open

    lm.set_inspector_visible(false);

    int frames = 0;
    while (lm.is_animating() && frames < 120)
    {
        lm.update(1280.0f, 720.0f, 1.0f / 60.0f);
        ++frames;
    }

    EXPECT_FALSE(lm.is_animating());
    EXPECT_NEAR(lm.inspector_animated_width(), 0.0f, 1.0f);
    EXPECT_LT(frames, 120);
}

TEST(UiTransitions, NavRailExpandConverges)
{
    LayoutManager lm;
    lm.set_nav_rail_expanded(true);

    int frames = 0;
    while (lm.is_animating() && frames < 120)
    {
        lm.update(1280.0f, 720.0f, 1.0f / 60.0f);
        ++frames;
    }

    auto nr = lm.nav_rail_rect();
    EXPECT_NEAR(nr.w, LayoutManager::NAV_RAIL_EXPANDED_WIDTH, 0.5f);
}

TEST(UiTransitions, NavRailCollapseConverges)
{
    LayoutManager lm;
    lm.set_nav_rail_expanded(true);
    lm.update(1280.0f, 720.0f, 0.0f);

    lm.set_nav_rail_expanded(false);

    int frames = 0;
    while (lm.is_animating() && frames < 120)
    {
        lm.update(1280.0f, 720.0f, 1.0f / 60.0f);
        ++frames;
    }

    EXPECT_FALSE(lm.is_animating());
    EXPECT_NEAR(lm.nav_rail_animated_width(), LayoutManager::NAV_RAIL_COLLAPSED_WIDTH, 0.5f);
}

// ─── Axis limit animation convergence ────────────────────────────────────────

TEST(UiTransitions, AxisLimitAnimConverges)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(0.0f, 10.0f);
    ax.ylim(0.0f, 10.0f);

    ctrl.animate_axis_limits(ax, {2.0f, 8.0f}, {1.0f, 9.0f}, 0.15f, ease::ease_out);

    for (int i = 0; i < 20; ++i)
    {
        ctrl.update(0.016f);
    }

    EXPECT_FALSE(ctrl.has_active_animations());
    auto xlim = ax.x_limits();
    auto ylim = ax.y_limits();
    EXPECT_FLOAT_EQ(xlim.min, 2.0f);
    EXPECT_FLOAT_EQ(xlim.max, 8.0f);
    EXPECT_FLOAT_EQ(ylim.min, 1.0f);
    EXPECT_FLOAT_EQ(ylim.max, 9.0f);
}

TEST(UiTransitions, InertialPanConverges)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(0.0f, 100.0f);
    ax.ylim(0.0f, 100.0f);

    ctrl.animate_inertial_pan(ax, 50.0f, -25.0f, 0.3f);

    for (int i = 0; i < 30; ++i)
    {
        ctrl.update(0.016f);
    }

    EXPECT_FALSE(ctrl.has_active_animations());
    EXPECT_GT(ax.x_limits().min, 0.0f);
}

// ─── Multiple simultaneous animations ────────────────────────────────────────

TEST(UiTransitions, MultipleAxesAnimateIndependently)
{
    AnimationController ctrl;
    Axes                ax1, ax2;
    ax1.xlim(0, 10);
    ax1.ylim(0, 10);
    ax2.xlim(0, 10);
    ax2.ylim(0, 10);

    ctrl.animate_axis_limits(ax1, {4, 6}, {4, 6}, 0.1f, ease::linear);
    ctrl.animate_axis_limits(ax2, {-5, 15}, {-5, 15}, 0.2f, ease::linear);
    EXPECT_EQ(ctrl.active_count(), 2u);

    ctrl.update(0.15f);
    EXPECT_EQ(ctrl.active_count(), 1u);

    auto x1 = ax1.x_limits();
    EXPECT_FLOAT_EQ(x1.min, 4.0f);
    EXPECT_FLOAT_EQ(x1.max, 6.0f);

    ctrl.update(0.1f);
    EXPECT_FALSE(ctrl.has_active_animations());

    auto x2 = ax2.x_limits();
    EXPECT_FLOAT_EQ(x2.min, -5.0f);
    EXPECT_FLOAT_EQ(x2.max, 15.0f);
}

TEST(UiTransitions, CancelDoesNotAffectOtherAxes)
{
    AnimationController ctrl;
    Axes                ax1, ax2;
    ax1.xlim(0, 10);
    ax1.ylim(0, 10);
    ax2.xlim(0, 10);
    ax2.ylim(0, 10);

    ctrl.animate_axis_limits(ax1, {5, 5}, {5, 5}, 1.0f, ease::linear);
    auto id2 = ctrl.animate_axis_limits(ax2, {5, 5}, {5, 5}, 1.0f, ease::linear);

    ctrl.cancel(id2);
    ctrl.update(0.01f);

    EXPECT_EQ(ctrl.active_count(), 1u);
}

// ─── Get pending target ──────────────────────────────────────────────────────

TEST(UiTransitions, GetPendingTargetDuringAnimation)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(0, 10);
    ax.ylim(0, 10);

    ctrl.animate_axis_limits(ax, {2, 8}, {3, 7}, 1.0f, ease::linear);

    AxisLimits out_x, out_y;
    bool       found = ctrl.get_pending_target(&ax, out_x, out_y);
    EXPECT_TRUE(found);
    EXPECT_FLOAT_EQ(out_x.min, 2.0f);
    EXPECT_FLOAT_EQ(out_x.max, 8.0f);
    EXPECT_FLOAT_EQ(out_y.min, 3.0f);
    EXPECT_FLOAT_EQ(out_y.max, 7.0f);
}

TEST(UiTransitions, GetPendingTargetNoAnimation)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(0, 10);
    ax.ylim(0, 10);

    AxisLimits out_x, out_y;
    EXPECT_FALSE(ctrl.get_pending_target(&ax, out_x, out_y));
}

// ─── Easing function properties for transitions ─────────────────────────────

TEST(UiTransitions, AllEasingFunctionsHaveCorrectEndpoints)
{
    EasingFn fns[] = {ease::linear,
                      ease::ease_in,
                      ease::ease_out,
                      ease::ease_in_out,
                      ease::bounce,
                      ease::elastic,
                      ease::spring,
                      ease::decelerate};
    for (auto fn : fns)
    {
        EXPECT_NEAR(fn(0.0f), 0.0f, 0.01f);
        EXPECT_NEAR(fn(1.0f), 1.0f, 0.01f);
    }
}

TEST(UiTransitions, EasingOutputBoundedForMonotonicFunctions)
{
    EasingFn monotonic[] = {ease::linear,
                            ease::ease_in,
                            ease::ease_out,
                            ease::ease_in_out,
                            ease::decelerate};
    for (auto fn : monotonic)
    {
        for (float t = 0.0f; t <= 1.0f; t += 0.01f)
        {
            float v = fn(t);
            EXPECT_GE(v, -0.01f) << "at t=" << t;
            EXPECT_LE(v, 1.01f) << "at t=" << t;
        }
    }
}

// ─── Layout + animation interaction ──────────────────────────────────────────

TEST(UiTransitions, LayoutAnimationDoesNotOversizeWindow)
{
    LayoutManager lm;
    lm.set_inspector_visible(true);
    lm.set_nav_rail_expanded(true);

    for (int i = 0; i < 60; ++i)
    {
        lm.update(1280.0f, 720.0f, 1.0f / 60.0f);

        auto cv = lm.canvas_rect();
        // auto nr = lm.nav_rail_rect();  // Currently unused
        auto insp = lm.inspector_rect();

        float total = lm.nav_rail_animated_width() + cv.w + insp.w;
        EXPECT_LE(total, 1280.0f + 1.0f) << "frame " << i;
        EXPECT_GE(cv.w, 0.0f) << "frame " << i;
        EXPECT_GE(cv.h, 0.0f) << "frame " << i;
    }
}

TEST(UiTransitions, RapidToggleDoesNotCrash)
{
    LayoutManager lm;
    for (int i = 0; i < 100; ++i)
    {
        lm.set_inspector_visible(i % 2 == 0);
        lm.update(1280.0f, 720.0f, 0.008f);
    }
    auto cv = lm.canvas_rect();
    EXPECT_GE(cv.w, 0.0f);
    EXPECT_GE(cv.h, 0.0f);
}

// ─── Performance ─────────────────────────────────────────────────────────────

TEST(UiTransitions, AnimationUpdatePerformance)
{
    AnimationController ctrl;
    Axes                axes[50];
    for (int i = 0; i < 50; ++i)
    {
        axes[i].xlim(0, 10);
        axes[i].ylim(0, 10);
        ctrl.animate_axis_limits(axes[i],
                                 {static_cast<float>(i), static_cast<float>(10 + i)},
                                 {static_cast<float>(i), static_cast<float>(10 + i)},
                                 0.5f,
                                 ease::ease_out);
    }
    EXPECT_EQ(ctrl.active_count(), 50u);

    auto start = std::chrono::high_resolution_clock::now();
    for (int frame = 0; frame < 100; ++frame)
    {
        ctrl.update(0.016f);
    }
    auto   end = std::chrono::high_resolution_clock::now();
    double ms  = std::chrono::duration<double, std::milli>(end - start).count();
    EXPECT_LT(ms, 50.0) << "Animation update too slow: " << ms << "ms for 100 frames";
}

TEST(UiTransitions, LayoutUpdatePerformance)
{
    LayoutManager lm;
    lm.set_inspector_visible(true);
    lm.set_nav_rail_expanded(true);
    lm.set_tab_bar_visible(true);

    auto start = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < 1000; ++i)
    {
        lm.update(1920.0f, 1080.0f, 0.016f);
    }
    auto   end = std::chrono::high_resolution_clock::now();
    double ms  = std::chrono::duration<double, std::milli>(end - start).count();
    EXPECT_LT(ms, 50.0) << "Layout update too slow: " << ms << "ms for 1000 updates";
}
