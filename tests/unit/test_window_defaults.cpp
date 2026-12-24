// Shared window defaults: the in-process app and the multi-process window agent
// (plus the backend daemon and IPC payloads) must open figures with the same
// size and tab naming, and report the same zoom level for an autoscaled view.

#include <gtest/gtest.h>
#include <spectra/figure.hpp>
#include <spectra/window_defaults.hpp>

#include "daemon/figure_store.hpp"
#include "ipc/message.hpp"
#include "ui/app/zoom_level.hpp"
#include "ui/figures/figure_manager.hpp"

namespace spectra
{

TEST(WindowDefaults, SizeIsSharedByEveryRuntimePath)
{
    EXPECT_EQ(DEFAULT_WINDOW_WIDTH, 1500u);
    EXPECT_EQ(DEFAULT_WINDOW_HEIGHT, 900u);

    // In-process: FigureConfig defaults.
    FigureConfig cfg;
    EXPECT_EQ(cfg.width, DEFAULT_WINDOW_WIDTH);
    EXPECT_EQ(cfg.height, DEFAULT_WINDOW_HEIGHT);

    // Multi-process: IPC payload defaults (Python REQ_CREATE_FIGURE).
    ipc::ReqCreateFigurePayload req;
    EXPECT_EQ(req.width, DEFAULT_WINDOW_WIDTH);
    EXPECT_EQ(req.height, DEFAULT_WINDOW_HEIGHT);
}

TEST(WindowDefaults, DaemonFigureStoreUsesSharedSize)
{
    daemon::FigureStore model;
    const auto          id  = model.create_figure();
    const auto*         fig = model.live_figure(id);
    ASSERT_NE(fig, nullptr);
    EXPECT_EQ(fig->width(), DEFAULT_WINDOW_WIDTH);
    EXPECT_EQ(fig->height(), DEFAULT_WINDOW_HEIGHT);
}

TEST(WindowDefaults, FigureTitlesAreNumbered)
{
    EXPECT_EQ(default_figure_title(1), "Figure 1");
    EXPECT_EQ(default_figure_title(12), "Figure 12");
    // The in-process tab naming goes through the same helper.
    EXPECT_EQ(FigureManager::default_title(1), default_figure_title(1));
    EXPECT_EQ(FigureManager::default_title(3), "Figure 3");
}

// QA S3-17: the chip names the axis that is zoomed; a Y-only zoom (Ctrl+wheel)
// shows a chip instead of none.
TEST(ZoomLevel, ChipShowsXAndYZoom)
{
    EXPECT_EQ(zoom_chip_label(1.0, 1.0), "");
    EXPECT_EQ(zoom_chip_label(1.0, 3.0), "Zoom Y 3\u00d7");
    EXPECT_EQ(zoom_chip_label(3.5, 1.0), "Zoom X 3.5\u00d7");
    EXPECT_EQ(zoom_chip_label(3.5, 2.0), "Zoom X 3.5\u00d7  Y 2\u00d7");
    EXPECT_EQ(zoom_chip_label(4.0, 4.04), "Zoom 4\u00d7");
    EXPECT_EQ(zoom_chip_label(25.0, 0.5), "Zoom X 25\u00d7  Y 0.5\u00d7");
}

TEST(ZoomLevel, MeasuredOnScreenFromTheFirstView)
{
    constexpr auto LIN = ScaleType::Linear;
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {0.0, 5.0}, {0.0, 10.0}), 2.0);
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {-5.0, 15.0}, {0.0, 10.0}), 0.5);
    // Two of four decades.
    EXPECT_DOUBLE_EQ(view_zoom_level(ScaleType::Log10, {1.0, 100.0}, {1.0, 1e4}), 2.0);
    // A minute of an hour at epoch times.
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {1.7e9, 1.7e9 + 60.0}, {1.7e9, 1.7e9 + 3600.0}), 60.0);
    // Nothing to compare with: no zoom.
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {0.0, 0.0}, {0.0, 10.0}), 1.0);
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {0.0, 1.0}, {0.0, 0.0}), 1.0);
    EXPECT_DOUBLE_EQ(view_zoom_level(LIN, {0.0, 1.0}, {-1e12, 1e12}), 1.0);
}

}   // namespace spectra
