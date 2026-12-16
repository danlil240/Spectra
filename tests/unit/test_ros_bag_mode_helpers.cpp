// Pure helpers behind the bag-mode behaviour of spectra-ros: the default field
// a topic plots, the value shown at the playhead, the bag size on disk, the
// status-bar text and the playhead grab area.  No window, no ROS runtime.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "adapters/ros2/bag_disk_size.hpp"
#include "adapters/ros2/bag_playhead.hpp"
#include "adapters/ros2/bag_status_text.hpp"
#include "adapters/ros2/default_plot_field.hpp"
#include "adapters/ros2/series_value_at.hpp"

using namespace spectra::adapters::ros2;

namespace fs = std::filesystem;

namespace
{

std::vector<PlotFieldCandidate> candidates(
    std::initializer_list<std::pair<const char*, bool>> fields)
{
    std::vector<PlotFieldCandidate> out;
    for (const auto& [path, floating] : fields)
        out.push_back({path, floating});
    return out;
}

struct TempDir
{
    fs::path path;
    explicit TempDir(const std::string& name)
    {
        path = fs::temp_directory_path() / ("spectra_bag_helpers_" + name);
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_bytes(const fs::path& p, std::size_t n)
{
    std::ofstream out(p, std::ios::binary);
    out << std::string(n, 'x');
}

}   // namespace

// ---------------------------------------------------------------------------
// Default plot field
// ---------------------------------------------------------------------------

TEST(DefaultPlotField, ImuPrefersAccelerationOverZeroOrientation)
{
    const auto c = candidates({{"header.stamp.sec", false},
                               {"orientation.x", true},
                               {"orientation.y", true},
                               {"orientation_covariance[0]", true},
                               {"angular_velocity.x", true},
                               {"linear_acceleration.x", true}});
    EXPECT_EQ(pick_default_plot_field(c), "linear_acceleration.x");
}

TEST(DefaultPlotField, TwistAndOdometryUseTheLinearPart)
{
    EXPECT_EQ(pick_default_plot_field(candidates({{"linear.x", true}, {"angular.z", true}})),
              "linear.x");
    EXPECT_EQ(pick_default_plot_field(candidates({{"header.stamp.sec", false},
                                                  {"pose.pose.position.x", true},
                                                  {"pose.pose.orientation.x", true},
                                                  {"twist.twist.linear.x", true}})),
              "twist.twist.linear.x");
}

TEST(DefaultPlotField, SkipsHeaderAndStampForUnknownTypes)
{
    const auto c = candidates({{"header.stamp.sec", false},
                               {"header.stamp.nanosec", false},
                               {"count", false},
                               {"value", true}});
    EXPECT_EQ(pick_default_plot_field(c), "value");
}

TEST(DefaultPlotField, OrientationIsTheLastResortAmongRealFields)
{
    EXPECT_EQ(pick_default_plot_field(candidates({{"orientation.x", true}, {"pitch", true}})),
              "pitch");
    EXPECT_EQ(
        pick_default_plot_field(candidates({{"orientation.x", true}, {"orientation.y", true}})),
        "orientation.x");
}

TEST(DefaultPlotField, FallsBackToFirstIntegerThenFirstAnything)
{
    EXPECT_EQ(pick_default_plot_field(candidates({{"header.stamp.sec", false}, {"count", false}})),
              "count");
    EXPECT_EQ(pick_default_plot_field(candidates({{"header.stamp.sec", false}})),
              "header.stamp.sec");
    EXPECT_EQ(pick_default_plot_field({}), "");
}

TEST(DefaultPlotField, IsDeterministic)
{
    const auto c = candidates({{"a", true}, {"b", true}});
    EXPECT_EQ(pick_default_plot_field(c), pick_default_plot_field(c));
    EXPECT_EQ(pick_default_plot_field(c), "a");
}

// ---------------------------------------------------------------------------
// Value at the playhead
// ---------------------------------------------------------------------------

TEST(SeriesValueAt, HoldsTheLastSampleAtOrBeforeTheTime)
{
    const std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f};
    const std::vector<float> y{10.0f, 11.0f, 12.0f, 13.0f};
    EXPECT_FLOAT_EQ(*series_value_at(x, y, 1.0), 11.0f);
    EXPECT_FLOAT_EQ(*series_value_at(x, y, 1.9), 11.0f);
    EXPECT_FLOAT_EQ(*series_value_at(x, y, 2.0), 12.0f);
}

TEST(SeriesValueAt, ClampsToTheEnds)
{
    const std::vector<float> x{1.0f, 2.0f};
    const std::vector<float> y{5.0f, 6.0f};
    EXPECT_FLOAT_EQ(*series_value_at(x, y, -3.0), 5.0f);
    EXPECT_FLOAT_EQ(*series_value_at(x, y, 99.0), 6.0f);
}

TEST(SeriesValueAt, PlayheadReadoutNeedsABagAndATimeAxis)
{
    EXPECT_TRUE(playhead_readout_applies(true, true, true));
    // A custom X field is not time: the playhead cannot be looked up in it.
    EXPECT_FALSE(playhead_readout_applies(true, true, false));
    EXPECT_FALSE(playhead_readout_applies(false, true, true));
    EXPECT_FALSE(playhead_readout_applies(true, false, true));
}

TEST(SeriesValueAt, EmptyOrMismatchedDataHasNoValue)
{
    const std::vector<float> none;
    const std::vector<float> one{1.0f};
    const std::vector<float> two{1.0f, 2.0f};
    EXPECT_FALSE(series_value_at(none, none, 0.0).has_value());
    EXPECT_FALSE(series_value_at(one, two, 0.0).has_value());
}

// ---------------------------------------------------------------------------
// Bag size on disk
// ---------------------------------------------------------------------------

TEST(BagDiskSize, MissingPathIsZero)
{
    EXPECT_EQ(bag_size_on_disk(""), 0u);
    EXPECT_EQ(bag_size_on_disk("/definitely/not/a/bag.db3"), 0u);
}

TEST(BagDiskSize, SingleFileIsItsSize)
{
    TempDir dir("single");
    write_bytes(dir.path / "run.mcap", 1234);
    EXPECT_EQ(bag_size_on_disk((dir.path / "run.mcap").string()), 1234u);
}

TEST(BagDiskSize, BagFolderSumsStorageFilesOnly)
{
    TempDir dir("folder");
    write_bytes(dir.path / "metadata.yaml", 500);
    write_bytes(dir.path / "bag_0.db3", 1000);
    write_bytes(dir.path / "bag_1.db3", 2000);
    write_bytes(dir.path / "notes.txt", 7);
    EXPECT_EQ(bag_size_on_disk(dir.path.string()), 3000u);
    // A storage file of a bag folder counts with its siblings.
    EXPECT_EQ(bag_size_on_disk((dir.path / "bag_0.db3").string()), 3000u);
}

// ---------------------------------------------------------------------------
// Status bar text
// ---------------------------------------------------------------------------

TEST(BagStatusText, NamesTheBagFileOrFolder)
{
    TempDir dir("names");
    write_bytes(dir.path / "run60_0.db3", 10);
    EXPECT_EQ(bag_display_name((dir.path / "run60_0.db3").string()), "run60_0.db3");

    TempDir folder("named_bag");
    write_bytes(folder.path / "metadata.yaml", 10);
    write_bytes(folder.path / "named_bag_0.db3", 10);
    EXPECT_EQ(bag_display_name(folder.path.string()), folder.path.filename().string());
    EXPECT_EQ(bag_display_name((folder.path / "named_bag_0.db3").string()),
              folder.path.filename().string());
    EXPECT_EQ(bag_display_name(""), "");
}

TEST(BagStatusText, PositionShowsPlayheadAndLength)
{
    EXPECT_EQ(bag_position_text(29.94, 60.0), "t=29.94 / 60.00 s");
}

// ---------------------------------------------------------------------------
// Playhead grab area
// ---------------------------------------------------------------------------

TEST(PlayheadGrab, PressNearTheLineGrabsItAndFarDoesNot)
{
    PlotXAxis axis;
    axis.left_px   = 100.0;
    axis.width_px  = 600.0;
    axis.x_min     = 0.0;
    axis.x_max     = 60.0;
    const double x = playhead_pixel_x(axis, 30.0);   // 400 px

    EXPECT_TRUE(playhead_hit(axis, 30.0, x));
    EXPECT_TRUE(playhead_hit(axis, 30.0, x + 7.0));
    EXPECT_TRUE(playhead_hit(axis, 30.0, x - 7.0));
    EXPECT_FALSE(playhead_hit(axis, 30.0, x + 20.0));
    EXPECT_FALSE(playhead_hit(axis, 90.0, x));   // off the visible range
}

// QA S7-35: the status bar said "1 plots" and counted only live messages.
TEST(BagStatusText, PlotAndMessageCountsUseTheRightPlural)
{
    EXPECT_EQ(plot_message_count_text(1, 1), "1 plot \xC2\xB7 1 msg");
    EXPECT_EQ(plot_message_count_text(2, 126), "2 plots \xC2\xB7 126 msgs");
    EXPECT_EQ(plot_message_count_text(0, 0), "0 plots \xC2\xB7 0 msgs");
}
