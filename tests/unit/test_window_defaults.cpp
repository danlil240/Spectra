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

TEST(ZoomLevel, AutoscaledViewIsHundredPercent)
{
    // Data spans 10 units; the padded autoscale view spans 11 (5% each side).
    // This used to read "Zoom: 91%".
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 11.0), 1.0);
    // A tight fit (explicit limits equal to the data extent) is also 100%.
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 10.0), 1.0);
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 10.5), 1.0);
}

TEST(ZoomLevel, ZoomInAndOutOutsideTheFitBand)
{
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 5.0), 2.0);    // zoomed in 2x
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 22.0), 0.5);   // zoomed out 2x
    // Tight autoscale has no padding band.
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 20.0, 0.0), 0.5);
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

TEST(ZoomLevel, DegenerateRangesReportHundredPercent)
{
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(0.0, 10.0), 1.0);
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(10.0, 0.0), 1.0);
    EXPECT_DOUBLE_EQ(zoom_level_for_ranges(-1.0, 10.0), 1.0);
}

// Two files opened one after the other: each has one series in its first axes,
// but the extents of the first are not those of the second.
TEST(WindowDefaults, ZoomExtentsBelongToTheAxesAndDataTheyWereTakenFrom)
{
    Figure a, b;
    Axes&  ax = a.subplot(1, 1, 1);
    Axes&  bx = b.subplot(1, 1, 1);
    auto&  la = ax.line(std::vector<float>{0, 22}, std::vector<float>{0, 1});
    bx.line(std::vector<float>{0, 300}, std::vector<float>{0, 1});
    const auto key = zoom_data_key(ax);
    EXPECT_NE(key, zoom_data_key(bx));
    EXPECT_EQ(key, zoom_data_key(ax));
    la.append(500.0f, 2.0f);
    la.clear_dirty();   // uploaded before the next look at it
    EXPECT_NE(key, zoom_data_key(ax));
}

}   // namespace spectra
