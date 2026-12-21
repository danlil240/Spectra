// Axes and series are found by their process-unique instance_id() (src/core/
// figure_lookup.hpp): 2D axes, twinx() twins and 3D axes of a figure with
// empty subplot slots, series removal, IDs of another figure, 0 and wrong
// types.

#include <gtest/gtest.h>

#include <cstdint>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <vector>

#include "core/figure_lookup.hpp"

using namespace spectra;

TEST(FigureLookup, InstanceIdsAreUniqueAndNonzero)
{
    Figure  fig;
    Axes&   ax   = fig.subplot(2, 2, 1);
    Axes&   twin = ax.twinx();
    Axes3D& ax3  = fig.subplot3d(2, 2, 4);

    std::vector<std::uint64_t> ids{ax.instance_id(), twin.instance_id(), ax3.instance_id()};
    for (std::uint64_t id : ids)
    {
        EXPECT_NE(id, 0u);
    }
    EXPECT_NE(ids[0], ids[1]);
    EXPECT_NE(ids[0], ids[2]);
    EXPECT_NE(ids[1], ids[2]);
}

TEST(FigureLookup, FindsAxesAndSeriesOfEveryKind)
{
    Figure  fig;
    Axes&   ax   = fig.subplot(2, 2, 1);
    Axes&   twin = ax.twinx();
    Axes3D& ax3  = fig.subplot3d(2, 2, 4);   // slots 2 and 3 stay empty

    LineSeries&   s2d   = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    LineSeries&   sTwin = twin.line(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 4.f});
    LineSeries3D& s3d   = ax3.line3d(std::vector<float>{0.f, 1.f},
                                   std::vector<float>{0.f, 1.f},
                                   std::vector<float>{0.f, 2.f});

    EXPECT_EQ(find_axes(fig, ax.instance_id()), &ax);
    EXPECT_EQ(find_axes(fig, twin.instance_id()), &twin);
    EXPECT_EQ(find_axes(fig, ax3.instance_id()), static_cast<AxesBase*>(&ax3));
    EXPECT_EQ(find_axes2d(fig, ax.instance_id()), &ax);
    EXPECT_EQ(find_axes2d(fig, twin.instance_id()), &twin);
    EXPECT_EQ(find_axes3d(fig, ax3.instance_id()), &ax3);
    // Wrong type: a 2D axes' ID finds no Axes3D and vice versa.
    EXPECT_EQ(find_axes3d(fig, ax.instance_id()), nullptr);
    EXPECT_EQ(find_axes2d(fig, ax3.instance_id()), nullptr);

    EXPECT_EQ(find_series(fig, s2d.instance_id()), static_cast<Series*>(&s2d));
    EXPECT_EQ(find_series_owner(fig, s2d.instance_id()), &ax);
    EXPECT_EQ(find_series(fig, sTwin.instance_id()), static_cast<Series*>(&sTwin));
    EXPECT_EQ(find_series_owner(fig, sTwin.instance_id()), &twin);
    EXPECT_EQ(find_series(fig, s3d.instance_id()), static_cast<Series*>(&s3d));
    EXPECT_EQ(find_series_owner(fig, s3d.instance_id()), static_cast<AxesBase*>(&ax3));
}

TEST(FigureLookup, RemovedSeriesIsNotFound)
{
    Figure        fig;
    Axes&         ax = fig.subplot(1, 1, 1);
    LineSeries&   s  = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    std::uint64_t id = s.instance_id();

    ASSERT_TRUE(ax.remove_series(0));
    EXPECT_EQ(find_series(fig, id), nullptr);
    EXPECT_EQ(find_series_owner(fig, id), nullptr);
}

TEST(FigureLookup, OtherFigureIdsAndZeroAreNotFound)
{
    Figure      fig;
    Figure      fig2;
    Axes&       ax  = fig.subplot(1, 1, 1);
    Axes&       ax2 = fig2.subplot(1, 1, 1);
    LineSeries& s2  = ax2.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});

    EXPECT_EQ(find_axes(fig, ax2.instance_id()), nullptr);
    EXPECT_EQ(find_axes2d(fig, ax2.instance_id()), nullptr);
    EXPECT_EQ(find_series(fig, s2.instance_id()), nullptr);
    EXPECT_EQ(find_series_owner(fig, s2.instance_id()), nullptr);
    EXPECT_NE(find_axes(fig2, ax2.instance_id()), nullptr);

    EXPECT_EQ(find_axes(fig, 0), nullptr);
    EXPECT_EQ(find_axes2d(fig, 0), nullptr);
    EXPECT_EQ(find_axes3d(fig, 0), nullptr);
    EXPECT_EQ(find_series(fig, 0), nullptr);
    EXPECT_EQ(find_series_owner(fig, 0), nullptr);
}