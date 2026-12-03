#include <gtest/gtest.h>

#include "adapters/ros2/plot_area_visibility.hpp"

using spectra::adapters::ros2::plot_figure_should_draw;

TEST(PlotAreaVisibility, DrawsOnlyWhenPanelIsOpenAndWindowShowsContent)
{
    EXPECT_TRUE(plot_figure_should_draw(true, true));
}

TEST(PlotAreaVisibility, HiddenBehindAnotherDockTabDoesNotDraw)
{
    // Panel is open (the tab exists) but ImGui::Begin() returned false.
    EXPECT_FALSE(plot_figure_should_draw(true, false));
}

TEST(PlotAreaVisibility, ClosedPanelDoesNotDraw)
{
    EXPECT_FALSE(plot_figure_should_draw(false, false));
    EXPECT_FALSE(plot_figure_should_draw(false, true));
}
