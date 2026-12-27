#include <cmath>
#include <gtest/gtest.h>
#include <spectra/axes3d.hpp>

#include "ui/input/input.hpp"

using namespace spectra;

// Helper: create a figure with one axes and known limits/viewport
class InputHandlerTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        fig_     = std::make_unique<Figure>(FigureConfig{800, 600});
        auto& ax = fig_->subplot(1, 1, 1);
        ax.xlim(0.0f, 10.0f);
        ax.ylim(0.0f, 10.0f);
        fig_->compute_layout();

        handler_.set_figure(fig_.get());
        handler_.set_active_axes(&ax);
        auto& vp = ax.viewport();
        handler_.set_viewport(vp.x, vp.y, vp.w, vp.h);
    }

    Axes& axes() { return *fig_->axes()[0]; }

    std::unique_ptr<Figure> fig_;
    InputHandler            handler_;
};

// ─── screen_to_data ─────────────────────────────────────────────────────────

TEST_F(InputHandlerTest, ScreenToDataCenter)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;

    double dx, dy;
    handler_.screen_to_data(cx, cy, dx, dy);

    EXPECT_NEAR(dx, 5.0, 0.1);
    EXPECT_NEAR(dy, 5.0, 0.1);
}

TEST_F(InputHandlerTest, ScreenToDataTopLeft)
{
    auto& vp = axes().viewport();

    double dx, dy;
    handler_.screen_to_data(vp.x, vp.y, dx, dy);

    // Top-left of viewport = data (xmin, ymax) because screen Y is inverted
    EXPECT_NEAR(dx, 0.0, 0.1);
    EXPECT_NEAR(dy, 10.0, 0.1);
}

TEST_F(InputHandlerTest, ScreenToDataBottomRight)
{
    auto& vp = axes().viewport();

    double dx, dy;
    handler_.screen_to_data(vp.x + vp.w, vp.y + vp.h, dx, dy);

    EXPECT_NEAR(dx, 10.0, 0.1);
    EXPECT_NEAR(dy, 0.0, 0.1);
}

// ─── Pan ────────────────────────────────────────────────────────────────────

TEST_F(InputHandlerTest, PanIgnoredOutsideViewport)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;

    handler_.set_tool_mode(ToolMode::Pan);
    handler_.set_active_axes(&axes());

    auto xlim_before = axes().x_limits();

    // Press in the top margin gutter (title area), not inside the data viewport.
    handler_.on_mouse_button(0, 1, 0, cx, vp.y - 10.0f);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);
    EXPECT_EQ(axes().x_limits().min, xlim_before.min);
    EXPECT_EQ(axes().x_limits().max, xlim_before.max);
}

TEST_F(InputHandlerTest, ScrollIgnoredOutsideViewport)
{
    auto& vp          = axes().viewport();
    auto  xlim_before = axes().x_limits();

    handler_.set_active_axes(&axes());
    handler_.on_scroll(0.0, 1.0, vp.x + vp.w * 0.5f, vp.y - 10.0f);

    EXPECT_EQ(axes().x_limits().min, xlim_before.min);
    EXPECT_EQ(axes().x_limits().max, xlim_before.max);
}

TEST_F(InputHandlerTest, PanMovesLimits)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;

    // Set pan tool mode
    handler_.set_tool_mode(ToolMode::Pan);

    // Press left button at center
    handler_.on_mouse_button(0, 1, 0, cx, cy);
    EXPECT_EQ(handler_.mode(), InteractionMode::Dragging);

    // Drag right by 10% of viewport width
    float drag_x = cx + vp.w * 0.1f;
    handler_.on_mouse_move(drag_x, cy);

    // Release
    handler_.on_mouse_button(0, 0, 0, drag_x, cy);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);

    // X limits should have shifted left (dragging right = panning left in data space)
    auto xlim = axes().x_limits();
    EXPECT_LT(xlim.min, 0.0f);
    EXPECT_LT(xlim.max, 10.0f);

    // Y limits should be unchanged
    auto ylim = axes().y_limits();
    EXPECT_NEAR(ylim.min, 0.0f, 0.01f);
    EXPECT_NEAR(ylim.max, 10.0f, 0.01f);
}

// ─── Scroll zoom ────────────────────────────────────────────────────────────

TEST_F(InputHandlerTest, ScrollZoomIn)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;

    auto xlim_before = axes().x_limits();
    // auto ylim_before = axes().y_limits();  // Currently unused

    // Scroll up = zoom in
    handler_.on_scroll(0.0, 1.0, cx, cy);

    // Advance smoothing to settle (exponential decay needs several frames)
    for (int i = 0; i < 30; ++i)
        handler_.update(1.0f / 60.0f);

    auto xlim_after = axes().x_limits();
    // auto ylim_after = axes().y_limits();  // Currently unused

    // Range should shrink
    float range_before = xlim_before.max - xlim_before.min;
    float range_after  = xlim_after.max - xlim_after.min;
    EXPECT_LT(range_after, range_before);
}

// Wider tick labels narrow the plot after a step.  The next ones must not
// multiply those pixels: the event zoomed in on would leave the view.
TEST_F(InputHandlerTest, ScrollStaysAboutTheSamePointWhenThePlotGetsNarrower)
{
    const Rect vp = axes().viewport();
    const auto cx = vp.x + vp.w * 0.25;
    const auto cy = vp.y + vp.h * 0.5;
    double     at_x, at_y;
    handler_.screen_to_data(cx, cy, at_x, at_y);

    handler_.on_scroll(0.0, 1.0, cx, cy);
    axes().set_viewport(Rect{vp.x + 4.0f, vp.y, vp.w - 4.0f, vp.h});
    handler_.set_viewport(vp.x + 4.0f, vp.y, vp.w - 4.0f, vp.h);
    for (int step = 0; step < 14; ++step)
        handler_.on_scroll(0.0, 1.0, cx, cy);
    double x, y;
    handler_.screen_to_data(cx, cy, x, y);
    const AxisLimits l = axes().x_limits();
    EXPECT_LT(std::abs(x - at_x) / (l.max - l.min) * vp.w, 4.0);

    // The view was moved: about what is there now.
    axes().xlim(100.0, 110.0);
    handler_.screen_to_data(cx, cy, at_x, at_y);
    handler_.on_scroll(0.0, 1.0, cx, cy);
    handler_.screen_to_data(cx, cy, x, y);
    EXPECT_NEAR(x, at_x, 1e-6);
}

TEST_F(InputHandlerTest, ScrollZoomOut)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;

    auto xlim_before = axes().x_limits();

    // Scroll down = zoom out
    handler_.on_scroll(0.0, -1.0, cx, cy);

    // Advance smoothing to settle (exponential decay needs several frames)
    for (int i = 0; i < 30; ++i)
        handler_.update(1.0f / 60.0f);

    auto xlim_after = axes().x_limits();

    float range_before = xlim_before.max - xlim_before.min;
    float range_after  = xlim_after.max - xlim_after.min;
    EXPECT_GT(range_after, range_before);
}

TEST_F(InputHandlerTest, RightDragExtendsPresentedBuffer)
{
    auto& line = axes().line();
    for (int i = 0; i <= 200; ++i)
    {
        float x = static_cast<float>(i) * 0.1f;
        line.append(x, std::sin(x));
    }

    axes().presented_buffer(5.0f);
    EXPECT_TRUE(axes().has_presented_buffer());
    float before_seconds = axes().presented_buffer_seconds();

    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    // Right-drag left should expand zoom range (increase buffer duration)
    handler_.on_mouse_button(1, 1, 0, cx, cy);
    handler_.on_mouse_move(cx - 40.0, cy);
    handler_.on_mouse_button(1, 0, 0, cx - 40.0, cy);

    EXPECT_TRUE(axes().has_presented_buffer());
    EXPECT_GT(axes().presented_buffer_seconds(), before_seconds);
}

TEST_F(InputHandlerTest, RightDragZoomStableAtEpochScaleLimits)
{
    // Regression: with epoch-scale x limits (~1.78e9), the drag-start anchor
    // must be captured in double precision.  A float anchor quantizes to
    // ~128 s steps, flinging the view on the first zoom step.
    constexpr double epoch = 1783350621.752999;
    axes().xlim(epoch, epoch + 0.04);
    axes().ylim(0.0f, 10.0f);

    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    const double anchor_expected = epoch + 0.02;   // data x at viewport center

    // Right-drag right along X → zoom in around the anchor
    handler_.on_mouse_button(1, 1, 0, cx, cy);
    handler_.on_mouse_move(cx + 40.0, cy);
    handler_.on_mouse_button(1, 0, 0, cx + 40.0, cy);

    auto xlim = axes().x_limits();
    // Range must shrink (zoom in) and stay sub-second
    EXPECT_LT(xlim.max - xlim.min, 0.04);
    EXPECT_GT(xlim.max - xlim.min, 0.0);
    // Anchor must remain inside the new limits (no view fling)
    EXPECT_GT(anchor_expected, xlim.min);
    EXPECT_LT(anchor_expected, xlim.max);
    // Limits stay in the immediate neighborhood of the anchor
    EXPECT_NEAR(xlim.min, anchor_expected, 0.05);
    EXPECT_NEAR(xlim.max, anchor_expected, 0.05);
}

TEST_F(InputHandlerTest, ScrollZoomStableAtEpochScaleLimits)
{
    // Same regression for wheel zoom: cursor anchor in double precision.
    constexpr double epoch = 1783350621.752999;
    axes().xlim(epoch, epoch + 0.04);
    axes().ylim(0.0f, 10.0f);

    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    const double anchor_expected = epoch + 0.02;

    handler_.on_scroll(0.0, 1.0, cx, cy);
    for (int i = 0; i < 30; ++i)
        handler_.update(1.0f / 60.0f);

    auto xlim = axes().x_limits();
    EXPECT_LT(xlim.max - xlim.min, 0.04);
    EXPECT_GT(anchor_expected, xlim.min);
    EXPECT_LT(anchor_expected, xlim.max);
}

TEST_F(InputHandlerTest, ScrollAdjustsPresentedBufferWithoutPausingFollow)
{
    auto& line = axes().line();
    for (int i = 0; i <= 200; ++i)
    {
        float x = static_cast<float>(i) * 0.1f;
        line.append(x, std::sin(x));
    }

    axes().presented_buffer(5.0f);
    float before_seconds = axes().presented_buffer_seconds();

    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    handler_.on_scroll(0.0, 1.0, cx, cy);

    EXPECT_TRUE(axes().is_presented_buffer_following());
    EXPECT_LT(axes().presented_buffer_seconds(), before_seconds);
}

// A file that is followed: its x may be rows, days or microseconds.
TEST_F(InputHandlerTest, ScrollKeepsToTheXOfAFollowedFile)
{
    auto& line = axes().line();
    line.set_data_binding("csv://log.csv#v");
    line.append(0.0f, 0.0f);
    line.append(1000000.0f, 1.0f);
    const auto& vp     = axes().viewport();
    const auto  scroll = [&](double steps)
    {
        handler_.on_scroll(0.0, steps, vp.x + vp.w * 0.5f, vp.y + vp.h * 0.5f);
        for (int i = 0; i < 60; ++i)
            handler_.update(1.0f / 60.0f);
        return axes().presented_buffer_seconds();
    };
    axes().presented_buffer(1000000.0f);
    const float in = scroll(1.0);
    EXPECT_LT(in, 1000000.0f);
    EXPECT_GT(in, 500000.0f) << "more than a day, if x were seconds";
    EXPECT_GT(scroll(-1.0), in);
    EXPECT_GE(scroll(-20.0), 1000000.0f);
    EXPECT_LT(scroll(-20.0), 2000000.0f);

    line.set_x(std::vector<float>{0.0f, 0.02f}).set_y(std::vector<float>{0.0f, 1.0f});
    axes().presented_buffer(0.02f);
    const float small = scroll(1.0);
    EXPECT_LT(small, 0.02f);
    EXPECT_GT(small, 0.005f) << "less than a tenth of a second";
}

TEST_F(InputHandlerTest, PresentedBufferCanFollowExplicitClock)
{
    axes().presented_buffer(5.0f);
    axes().set_presented_buffer_right_edge(42.0);

    auto xlim = axes().x_limits();
    EXPECT_DOUBLE_EQ(xlim.min, 37.0);
    EXPECT_DOUBLE_EQ(xlim.max, 42.0);
}

TEST_F(InputHandlerTest, RightDragTwentyDegreesIsMostlyX)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    auto  xlim_before   = axes().x_limits();
    auto  ylim_before   = axes().y_limits();
    float xrange_before = xlim_before.max - xlim_before.min;
    float yrange_before = ylim_before.max - ylim_before.min;

    // ~20 degrees from horizontal: both axes zoom, but X should change more than Y.
    handler_.on_mouse_button(1, 1, 0, cx, cy);
    handler_.on_mouse_move(cx - 50.0, cy + 18.0);
    handler_.on_mouse_button(1, 0, 0, cx - 50.0, cy + 18.0);

    auto  xlim_after   = axes().x_limits();
    auto  ylim_after   = axes().y_limits();
    float xrange_after = xlim_after.max - xlim_after.min;
    float yrange_after = ylim_after.max - ylim_after.min;

    float dx_range = xrange_after - xrange_before;
    float dy_range = yrange_after - yrange_before;
    EXPECT_GT(dx_range, 0.0f);
    EXPECT_GT(dy_range, 0.0f);
    EXPECT_GT(dx_range, dy_range);
}

TEST_F(InputHandlerTest, RightDragSeventyDegreesIsMostlyY)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w * 0.5f;
    float cy = vp.y + vp.h * 0.5f;

    auto  xlim_before   = axes().x_limits();
    auto  ylim_before   = axes().y_limits();
    float xrange_before = xlim_before.max - xlim_before.min;
    float yrange_before = ylim_before.max - ylim_before.min;

    // ~70 degrees from horizontal: both axes zoom, but Y should change more than X.
    handler_.on_mouse_button(1, 1, 0, cx, cy);
    handler_.on_mouse_move(cx - 18.0, cy + 50.0);
    handler_.on_mouse_button(1, 0, 0, cx - 18.0, cy + 50.0);

    auto  xlim_after   = axes().x_limits();
    auto  ylim_after   = axes().y_limits();
    float xrange_after = xlim_after.max - xlim_after.min;
    float yrange_after = ylim_after.max - ylim_after.min;

    float dx_range = xrange_after - xrange_before;
    float dy_range = yrange_after - yrange_before;
    EXPECT_GT(dx_range, 0.0f);
    EXPECT_GT(dy_range, 0.0f);
    EXPECT_GT(dy_range, dx_range);
}

TEST_F(InputHandlerTest, RightDragIgnoredFromLeftGutter)
{
    auto& vp      = axes().viewport();
    float press_x = vp.x - 24.0f;
    float press_y = vp.y + vp.h * 0.5f;

    auto ylim_before = axes().y_limits();

    handler_.set_active_axes(&axes());
    handler_.on_mouse_button(1, 1, 0, press_x, press_y);
    handler_.on_mouse_move(press_x, press_y + 50.0f);
    handler_.on_mouse_button(1, 0, 0, press_x, press_y + 50.0f);

    EXPECT_EQ(axes().y_limits().min, ylim_before.min);
    EXPECT_EQ(axes().y_limits().max, ylim_before.max);
}

// ─── Box zoom ───────────────────────────────────────────────────────────────

TEST_F(InputHandlerTest, BoxZoomSetsLimits)
{
    auto& vp = axes().viewport();

    // Set box zoom tool mode
    handler_.set_tool_mode(ToolMode::BoxZoom);

    // Right-click press at 25% from top-left
    double x0 = vp.x + vp.w * 0.25;
    double y0 = vp.y + vp.h * 0.25;
    handler_.on_mouse_button(0, 1, 0, x0, y0);
    EXPECT_EQ(handler_.mode(), InteractionMode::Dragging);

    // Drag to 75% from top-left
    double x1 = vp.x + vp.w * 0.75;
    double y1 = vp.y + vp.h * 0.75;
    handler_.on_mouse_move(x1, y1);

    // Release
    handler_.on_mouse_button(0, 0, 0, x1, y1);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);

    // Limits should now be approximately [2.5, 7.5] × [2.5, 7.5]
    auto xlim = axes().x_limits();
    auto ylim = axes().y_limits();
    EXPECT_NEAR(xlim.min, 2.5f, 0.5f);
    EXPECT_NEAR(xlim.max, 7.5f, 0.5f);
    EXPECT_NEAR(ylim.min, 2.5f, 0.5f);
    EXPECT_NEAR(ylim.max, 7.5f, 0.5f);
}

TEST_F(InputHandlerTest, BoxZoomCancelledByEscape)
{
    auto& vp = axes().viewport();

    // Set box zoom tool mode
    handler_.set_tool_mode(ToolMode::BoxZoom);

    double x0 = vp.x + vp.w * 0.25;
    double y0 = vp.y + vp.h * 0.25;
    handler_.on_mouse_button(0, 1, 0, x0, y0);
    EXPECT_EQ(handler_.mode(), InteractionMode::Dragging);

    // Press Escape
    handler_.on_key(256, 1, 0);   // KEY_ESCAPE = 256
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);

    // Limits should be unchanged
    auto xlim = axes().x_limits();
    EXPECT_NEAR(xlim.min, 0.0f, 0.01f);
    EXPECT_NEAR(xlim.max, 10.0f, 0.01f);
}

TEST_F(InputHandlerTest, BoxZoomTooSmallIgnored)
{
    auto& vp = axes().viewport();
    handler_.set_tool_mode(ToolMode::BoxZoom);

    // Left-click press in BoxZoom mode
    double x0 = vp.x + vp.w * 0.5;
    double y0 = vp.y + vp.h * 0.5;
    handler_.on_mouse_button(0, 1, 0, x0, y0);

    // Drag only 2 pixels (below MIN_SELECTION_PIXELS threshold)
    handler_.on_mouse_move(x0 + 2.0, y0 + 2.0);
    handler_.on_mouse_button(0, 0, 0, x0 + 2.0, y0 + 2.0);

    // Limits should be unchanged
    auto xlim = axes().x_limits();
    EXPECT_NEAR(xlim.min, 0.0f, 0.01f);
    EXPECT_NEAR(xlim.max, 10.0f, 0.01f);
}

// ─── Keyboard shortcuts ─────────────────────────────────────────────────────

TEST_F(InputHandlerTest, ResetViewAutoFits)
{
    // Zoom in first
    axes().xlim(3.0f, 7.0f);
    axes().ylim(3.0f, 7.0f);

    // Press 'r' (KEY_R = 82)
    handler_.on_key(82, 1, 0);

    // auto_fit() clears manual limits; with no series data, falls back to
    // default extent [0,1] + 5% padding = [-0.05, 1.05]. Verify limits
    // changed from the zoomed [3,7] state.
    auto xlim = axes().x_limits();
    EXPECT_NE(xlim.min, 3.0f);
    EXPECT_NE(xlim.max, 7.0f);
}

TEST_F(InputHandlerTest, ToggleGrid)
{
    EXPECT_TRUE(axes().grid_enabled());

    // Press 'g' (KEY_G = 71)
    handler_.on_key(71, 1, 0);
    EXPECT_FALSE(axes().grid_enabled());

    handler_.on_key(71, 1, 0);
    EXPECT_TRUE(axes().grid_enabled());
}

// ─── Cursor readout ─────────────────────────────────────────────────────────

TEST_F(InputHandlerTest, CursorReadoutUpdatesOnMove)
{
    auto& vp = axes().viewport();
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;

    handler_.on_mouse_move(cx, cy);

    auto& readout = handler_.cursor_readout();
    EXPECT_TRUE(readout.valid);
    EXPECT_NEAR(readout.data_x, 5.0f, 0.5f);
    EXPECT_NEAR(readout.data_y, 5.0f, 0.5f);
}

TEST_F(InputHandlerTest, CursorReadoutInvalidOutsideViewport)
{
    // Move cursor way outside the viewport
    handler_.on_mouse_move(-100.0, -100.0);

    auto& readout = handler_.cursor_readout();
    EXPECT_FALSE(readout.valid);
}

// QA S2-31: after hovering a plot, Ctrl+T showed "X: 238.8811 Y: 43.773" from
// the old figure on the new, empty one.  Switching figures clears the readout.
TEST_F(InputHandlerTest, CursorReadoutClearedWhenTheFigureChanges)
{
    axes().xlim(0.0f, 500.0f);
    const auto& vp = axes().viewport();
    handler_.on_mouse_move(vp.x + vp.w / 2.0f, vp.y + vp.h / 2.0f);
    ASSERT_TRUE(handler_.cursor_readout().valid);

    // New figure (what the window does on Ctrl+T), pointer not moved yet.
    Figure fresh(FigureConfig{800, 600});
    auto&  fresh_ax = fresh.subplot(1, 1, 1);
    fresh.compute_layout();
    handler_.set_figure(&fresh);
    handler_.set_active_axes(&fresh_ax);
    handler_.refresh_cursor_readout();
    EXPECT_FALSE(handler_.cursor_readout().valid);

    // The pointer moves over the new axes: a fresh readout.
    const auto& fvp = fresh_ax.viewport();
    handler_.on_mouse_move(fvp.x + fvp.w / 2.0f, fvp.y + fvp.h / 2.0f);
    EXPECT_TRUE(handler_.cursor_readout().valid);
    EXPECT_LE(handler_.cursor_readout().data_x, 1.0);
}

// ─── What a click or a drag does to automatic limits ────────────────────────

// A click (a press and release that hardly moves) changes no limits: the plot
// keeps scaling to new data.
TEST_F(InputHandlerTest, ClickKeepsAutomaticLimits)
{
    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y = {0.0f, 1.0f, 2.0f};
    axes().line(x, y);
    axes().auto_fit();
    const auto   vp = axes().viewport();
    const double cx = vp.x + vp.w * 0.5;
    const double cy = vp.y + vp.h * 0.5;

    handler_.set_tool_mode(ToolMode::Pan);
    handler_.on_mouse_button(0, 1, 0, cx, cy);
    handler_.on_mouse_move(cx + 2.0, cy + 1.0);
    EXPECT_FALSE(axes().explicit_xlim().has_value());   // no jitter either
    handler_.on_mouse_button(0, 0, 0, cx + 2.0, cy + 1.0);

    EXPECT_FALSE(axes().explicit_xlim().has_value());
    EXPECT_FALSE(axes().explicit_ylim().has_value());
}

// The button goes up while another tool is chosen: the pan ends there, and the
// new tool works at once.
TEST_F(InputHandlerTest, ToolChangeDuringADragEndsIt)
{
    const auto   vp = axes().viewport();
    const double cx = vp.x + vp.w * 0.5;
    const double cy = vp.y + vp.h * 0.5;

    handler_.set_tool_mode(ToolMode::Pan);
    handler_.on_mouse_button(0, 1, 0, cx, cy);
    handler_.on_mouse_move(cx + 40.0, cy);
    handler_.set_tool_mode(ToolMode::Select);
    EXPECT_FALSE(handler_.is_any_drag_active());
    handler_.on_mouse_button(0, 0, 0, cx + 40.0, cy);
    handler_.set_tool_mode(ToolMode::Pan);

    const auto before = axes().x_limits();
    handler_.on_mouse_move(cx - 60.0, cy);
    EXPECT_EQ(axes().x_limits().min, before.min);
    EXPECT_EQ(axes().x_limits().max, before.max);
}

// ─── Multi-axes hit-testing ─────────────────────────────────────────────────

// The Measure tool snaps to a series on the right Y axis and reads it there; a
// free end is read on the axis of the other one.
TEST_F(InputHandlerTest, MeasureReadsARightAxisSeriesInItsUnits)
{
    Axes& left  = axes();
    Axes& right = left.twinx();
    left.xlim(0.0, 50.0);
    left.ylim(0.0, 1000.0);
    right.ylim(0.0, 1.0);
    right.line(std::vector<float>{0.0f, 12.5f, 37.5f, 50.0f},
               std::vector<float>{0.5f, 0.9f, 0.1f, 0.5f});
    const Rect& vp = left.viewport();
    const auto  sx = [&](double x) { return vp.x + vp.w * x / 50.0; };
    const auto  sy = [&](double y) { return vp.y + vp.h * (1.0 - y); };

    handler_.set_tool_mode(ToolMode::Measure);
    handler_.on_mouse_button(0, 1, 0, sx(12.5) + 3.0, sy(0.9) + 3.0);
    handler_.on_mouse_move(sx(37.5) + 3.0, sy(0.1) - 3.0);
    handler_.on_mouse_button(0, 0, 0, sx(37.5) + 3.0, sy(0.1) - 3.0);
    EXPECT_TRUE(handler_.measure_start_snapped());
    EXPECT_TRUE(handler_.measure_end_snapped());
    EXPECT_NEAR(handler_.measure_start_data_x(), 12.5, 1e-9);
    EXPECT_NEAR(handler_.measure_start_data_y(), 0.9, 1e-6);
    EXPECT_NEAR(handler_.measure_end_data_x(), 37.5, 1e-9);
    EXPECT_NEAR(handler_.measure_end_data_y(), 0.1, 1e-6);

    // From a free point to the trough, and from the peak to a free point.
    handler_.on_mouse_button(0, 1, 0, sx(5.0), sy(0.25));
    handler_.on_mouse_move(sx(37.5), sy(0.1));
    handler_.on_mouse_button(0, 0, 0, sx(37.5), sy(0.1));
    EXPECT_FALSE(handler_.measure_start_snapped());
    EXPECT_NEAR(handler_.measure_start_data_y(), 0.25, 1e-3);
    handler_.on_mouse_button(0, 1, 0, sx(12.5), sy(0.9));
    handler_.on_mouse_move(sx(20.0), sy(0.95));
    EXPECT_NEAR(handler_.measure_end_data_y(), 0.95, 1e-3);
    handler_.on_mouse_button(0, 0, 0, sx(20.0), sy(0.95));

    // Two free points: the left axis.
    handler_.on_mouse_button(0, 1, 0, sx(5.0), sy(0.25));
    handler_.on_mouse_move(sx(20.0), sy(0.95));
    EXPECT_NEAR(handler_.measure_start_data_y(), 250.0, 1.0);
    EXPECT_NEAR(handler_.measure_end_data_y(), 950.0, 1.0);
    handler_.on_mouse_button(0, 0, 0, sx(20.0), sy(0.95));
}

class MultiAxesInputTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        fig_      = std::make_unique<Figure>(FigureConfig{800, 600});
        auto& ax1 = fig_->subplot(1, 2, 1);
        auto& ax2 = fig_->subplot(1, 2, 2);
        ax1.xlim(0.0f, 10.0f);
        ax1.ylim(0.0f, 10.0f);
        ax2.xlim(100.0f, 200.0f);
        ax2.ylim(100.0f, 200.0f);
        fig_->compute_layout();

        handler_.set_figure(fig_.get());
    }

    std::unique_ptr<Figure> fig_;
    InputHandler            handler_;
};

TEST_F(MultiAxesInputTest, ClickSelectsCorrectAxes)
{
    auto& ax1 = *fig_->axes()[0];
    auto& ax2 = *fig_->axes()[1];
    auto& vp1 = ax1.viewport();
    auto& vp2 = ax2.viewport();

    // Click in center of first axes
    handler_.on_mouse_button(0, 1, 0, vp1.x + vp1.w / 2.0, vp1.y + vp1.h / 2.0);
    EXPECT_EQ(handler_.active_axes(), &ax1);
    handler_.on_mouse_button(0, 0, 0, vp1.x + vp1.w / 2.0, vp1.y + vp1.h / 2.0);

    // Click in center of second axes
    handler_.on_mouse_button(0, 1, 0, vp2.x + vp2.w / 2.0, vp2.y + vp2.h / 2.0);
    EXPECT_EQ(handler_.active_axes(), &ax2);
    handler_.on_mouse_button(0, 0, 0, vp2.x + vp2.w / 2.0, vp2.y + vp2.h / 2.0);
}

// The window sets the handler's viewport to the first subplot every frame and
// refreshes the readout: over another subplot it must stay that subplot's.
TEST_F(MultiAxesInputTest, CursorReadoutUsesTheHoveredSubplot)
{
    const auto& vp1 = fig_->axes()[0]->viewport();
    const auto& vp2 = fig_->axes()[1]->viewport();
    handler_.on_mouse_move(vp2.x + vp2.w * 0.25, vp2.y + vp2.h * 0.5);
    handler_.set_viewport(vp1.x, vp1.y, vp1.w, vp1.h);
    handler_.refresh_cursor_readout();

    ASSERT_TRUE(handler_.cursor_readout().valid);
    EXPECT_NEAR(handler_.cursor_readout().data_x, 125.0, 0.01);
    EXPECT_NEAR(handler_.cursor_readout().data_y, 150.0, 0.01);
}

TEST_F(MultiAxesInputTest, ScrollZoomsCorrectAxes)
{
    auto& ax1 = *fig_->axes()[0];
    auto& ax2 = *fig_->axes()[1];
    auto& vp2 = ax2.viewport();

    auto xlim1_before = ax1.x_limits();
    auto xlim2_before = ax2.x_limits();

    // Scroll over second axes
    handler_.on_scroll(0.0, 1.0, vp2.x + vp2.w / 2.0, vp2.y + vp2.h / 2.0);

    // Advance smoothing to settle (exponential decay needs several frames)
    for (int i = 0; i < 30; ++i)
        handler_.update(1.0f / 60.0f);

    auto xlim1_after = ax1.x_limits();
    auto xlim2_after = ax2.x_limits();

    // First axes should be unchanged
    EXPECT_FLOAT_EQ(xlim1_after.min, xlim1_before.min);
    EXPECT_FLOAT_EQ(xlim1_after.max, xlim1_before.max);

    // Second axes should have zoomed
    float range_before = xlim2_before.max - xlim2_before.min;
    float range_after  = xlim2_after.max - xlim2_after.min;
    EXPECT_LT(range_after, range_before);
}

TEST(InputHandler3DTest, CursorReadoutValidOverSubplot3d)
{
    Figure fig(FigureConfig{800, 600});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.xlim(-1.0, 1.0);
    ax.ylim(-1.0, 1.0);
    ax.zlim(-1.0, 1.0);
    fig.compute_layout();

    InputHandler handler;
    handler.set_figure(&fig);

    const auto& vp = ax.viewport();
    handler.on_mouse_move(vp.x + vp.w * 0.5, vp.y + vp.h * 0.5);

    const auto& readout = handler.cursor_readout();
    EXPECT_TRUE(readout.valid);
    EXPECT_DOUBLE_EQ(readout.screen_x, vp.x + vp.w * 0.5);
    EXPECT_DOUBLE_EQ(readout.screen_y, vp.y + vp.h * 0.5);
}

TEST_F(MultiAxesInputTest, SelectMarqueeReleaseOutsideViewportEndsDrag)
{
    auto& ax1 = *fig_->axes()[0];
    auto& vp1 = ax1.viewport();

    handler_.set_tool_mode(ToolMode::Select);
    handler_.on_mouse_button(0, 1, 0, vp1.x + 10.0, vp1.y + 10.0);
    EXPECT_TRUE(handler_.is_select_rect_active());
    EXPECT_TRUE(handler_.is_any_drag_active());

    // Release outside the axes viewport (margin / panel area).
    handler_.on_mouse_button(0, 0, 0, 2.0, 2.0);
    EXPECT_FALSE(handler_.is_select_rect_active());
    EXPECT_FALSE(handler_.is_any_drag_active());
}

// The natural start of a box around everything is the margin beside the plots.
TEST_F(MultiAxesInputTest, SelectBoxCanStartBesideThePlots)
{
    const auto& vp = fig_->axes()[0]->viewport();
    handler_.set_tool_mode(ToolMode::Select);
    handler_.on_mouse_move(vp.x + 40.0, 3.0);
    handler_.on_mouse_button(0, 1, 0, vp.x + 40.0, 3.0);
    ASSERT_TRUE(handler_.is_select_rect_active());
    handler_.on_mouse_move(vp.x + 90.0, vp.y + 50.0);
    EXPECT_DOUBLE_EQ(handler_.select_rect().y0, 3.0);
    EXPECT_DOUBLE_EQ(handler_.select_rect().x1, vp.x + 90.0);
    handler_.on_mouse_move(vp.x + 90.0, 4.0);
    EXPECT_DOUBLE_EQ(handler_.select_rect().y1, 4.0);
    handler_.on_mouse_button(0, 0, 0, vp.x + 90.0, 4.0);
    EXPECT_FALSE(handler_.is_any_drag_active());

    // Tick labels still pan their axis.
    handler_.on_mouse_button(0, 1, 0, vp.x + 40.0, vp.y + vp.h + 8.0);
    EXPECT_FALSE(handler_.is_select_rect_active());
}

// In the gap below a plot without X tick labels the wheel scrolls the page of subplots.
TEST_F(MultiAxesInputTest, TheWheelScrollsThePageBetweenPlotsThatShareX)
{
    auto&        ax = *fig_->axes()[0];
    const auto&  vp = ax.viewport();
    const double x = vp.x + 40.0, y = vp.y + vp.h + 8.0;
    fig_->set_content_height(1000.0f);
    handler_.set_visible_height(600.0f);
    const auto width = [&] { return ax.x_limits().max - ax.x_limits().min; };

    handler_.on_scroll(0.0, -1.0, x, y);   // over tick labels: zooms X
    EXPECT_GT(width(), 10.5);
    EXPECT_FLOAT_EQ(fig_->scroll_offset_y(), 0.0f);

    ax.set_tick_labels_visible(false, true);
    const double before = width();
    handler_.on_scroll(0.0, -1.0, x, y);
    EXPECT_DOUBLE_EQ(width(), before);
    EXPECT_FLOAT_EQ(fig_->scroll_offset_y(), 40.0f);

    // It goes on when a plot comes under the pointer, until the pointer moves.
    const double in_plot = vp.y + vp.h - 8.0;
    fig_->set_scroll_offset_y(0.0f);
    handler_.on_scroll(0.0, -1.0, x + 20.0, y);
    ax.set_viewport({vp.x, vp.y + 40.0f, vp.w, vp.h});
    handler_.on_scroll(0.0, -100.0, x + 20.0, y);
    EXPECT_FLOAT_EQ(fig_->scroll_offset_y(), 400.0f);
    EXPECT_DOUBLE_EQ(width(), before);
    handler_.on_scroll(0.0, -1.0, x + 20.0, in_plot - 20.0);
    EXPECT_GT(width(), before);
    EXPECT_FLOAT_EQ(fig_->scroll_offset_y(), 400.0f);
}

TEST_F(MultiAxesInputTest, FocusLostCancelsActiveDrag)
{
    auto& ax1 = *fig_->axes()[0];
    auto& vp1 = ax1.viewport();

    handler_.set_tool_mode(ToolMode::Select);
    handler_.on_mouse_button(0, 1, 0, vp1.x + 10.0, vp1.y + 10.0);
    EXPECT_TRUE(handler_.is_any_drag_active());

    handler_.on_focus_lost();
    EXPECT_FALSE(handler_.is_select_rect_active());
    EXPECT_FALSE(handler_.is_any_drag_active());
}

// ─── Destroyed axes ─────────────────────────────────────────────────────────

// The axes members are LivePtr: axes destroyed while the handler still names
// them (no forget_axes() call) resolve to nullptr, and events must not touch them.
TEST_F(InputHandlerTest, DestroyedAxesResolveToNullptrAndEventsSurvive)
{
    {
        auto gone = std::move(fig_->axes_mut()[0]);
    }   // the figure's only axes is destroyed here

    EXPECT_EQ(handler_.active_axes(), nullptr);
    EXPECT_EQ(handler_.active_axes_base(), nullptr);

    // Mouse, scroll and key events with the axes gone must not crash.
    handler_.on_mouse_move(100.0, 100.0);
    handler_.on_mouse_button(0, 1, 0, 100.0, 100.0);
    handler_.on_mouse_button(0, 0, 0, 120.0, 120.0);
    handler_.on_scroll(0.0, 1.0, 100.0, 100.0);
    handler_.on_key(256, 1, 0);   // KEY_ESCAPE
    handler_.update(0.016f);

    EXPECT_EQ(handler_.active_axes(), nullptr);
    EXPECT_EQ(handler_.active_axes_base(), nullptr);
}

// A gesture whose axes is destroyed between events (no forget_axes() call):
// the next event drops the dead targets, ends the gesture and shows the
// figure's first axes.
TEST_F(MultiAxesInputTest, ActiveAxesDestroyedMidGestureEndsItAndShowsFirst)
{
    auto& ax1 = *fig_->axes()[0];
    auto& ax2 = *fig_->axes()[1];
    auto& vp1 = ax1.viewport();
    auto& vp2 = ax2.viewport();

    // Start a pan drag on the second axes.
    handler_.on_mouse_button(0, 1, 0, vp2.x + vp2.w / 2.0, vp2.y + vp2.h / 2.0);
    ASSERT_EQ(handler_.mode(), InteractionMode::Dragging);
    ASSERT_EQ(handler_.active_axes(), &ax2);

    // The second axes is destroyed with no forget_axes() call.
    {
        auto gone = std::move(fig_->axes_mut()[1]);
    }

    // The next event must not touch the dead axes: the gesture ends, and the
    // frame (window runtime) shows the live figure's first axes.
    handler_.on_mouse_move(vp1.x + vp1.w / 2.0, vp1.y + vp1.h / 2.0);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);
    handler_.show_first_axes_after_loss(*fig_);
    EXPECT_EQ(handler_.active_axes(), &ax1);
}

// A middle-button pan whose axes is destroyed between events must not write
// the dead axes' saved start limits into the figure's first axes (the
// fallback active axes): the gesture ends like a focus loss does.
TEST_F(MultiAxesInputTest, MiddlePanAxesDestroyedMidGestureKeepsFirstAxesLimits)
{
    auto&         ax1                 = *fig_->axes()[0];
    auto&         ax2                 = *fig_->axes()[1];
    auto&         vp1                 = ax1.viewport();
    auto&         vp2                 = ax2.viewport();
    constexpr int MOUSE_BUTTON_MIDDLE = 2;

    // Start a middle-button pan on the second axes and move once.
    handler_.on_mouse_button(MOUSE_BUTTON_MIDDLE, 1, 0, vp2.x + vp2.w / 2.0, vp2.y + vp2.h / 2.0);
    ASSERT_TRUE(handler_.is_middle_pan_dragging());
    ASSERT_TRUE(handler_.is_any_drag_active());
    handler_.on_mouse_move(vp2.x + vp2.w / 2.0 + 10.0, vp2.y + vp2.h / 2.0 + 10.0);

    auto xlim1_before = ax1.x_limits();
    auto ylim1_before = ax1.y_limits();

    // The second axes is destroyed with no forget_axes() call.
    {
        auto gone = std::move(fig_->axes_mut()[1]);
    }

    // The next event drops the dead targets, ends the pan and shows the
    // figure's first axes; it must not pan that axes with the dead one's
    // saved start limits.
    handler_.on_mouse_move(vp1.x + vp1.w / 2.0, vp1.y + vp1.h / 2.0);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);
    EXPECT_FALSE(handler_.is_any_drag_active());
    EXPECT_FLOAT_EQ(ax1.x_limits().min, xlim1_before.min);
    EXPECT_FLOAT_EQ(ax1.x_limits().max, xlim1_before.max);
    EXPECT_FLOAT_EQ(ax1.y_limits().min, ylim1_before.min);
    EXPECT_FLOAT_EQ(ax1.y_limits().max, ylim1_before.max);

    // Releasing the button afterwards must not crash or change the limits.
    handler_.on_mouse_button(MOUSE_BUTTON_MIDDLE, 0, 0, vp1.x + vp1.w / 2.0, vp1.y + vp1.h / 2.0);
    EXPECT_FLOAT_EQ(ax1.x_limits().min, xlim1_before.min);
    EXPECT_FLOAT_EQ(ax1.x_limits().max, xlim1_before.max);
}

TEST(InputHandlerDeadAxesTest, DestroyedAxes3DEndsOrbitDrag)
{
    Figure fig(FigureConfig{800, 600});
    auto&  ax = fig.subplot3d(1, 1, 1);
    fig.compute_layout();

    InputHandler handler;
    handler.set_figure(&fig);

    const auto&  vp = ax.viewport();
    const double cx = vp.x + vp.w * 0.5;
    const double cy = vp.y + vp.h * 0.5;

    // Start an orbit drag on the 3D axes.
    handler.on_mouse_button(0, 1, 0, cx, cy);
    ASSERT_TRUE(handler.is_any_drag_active());

    // The 3D axes is destroyed with no forget_axes() call.
    {
        auto gone = std::move(fig.all_axes_mut()[0]);
    }

    // The next event ends the orbit drag without touching the dead axes.
    handler.on_mouse_move(cx, cy);
    EXPECT_FALSE(handler.is_any_drag_active());
    EXPECT_EQ(handler.mode(), InteractionMode::Idle);
}
