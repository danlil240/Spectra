// The ROS add-on's video of the window: frames follow the clock, not the
// drawing.  Needs no ROS runtime.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "plugin/ros_video_recording.hpp"
#include "stb_image.h"

using namespace spectra::adapters::ros2;
namespace fs = std::filesystem;

namespace
{

class RosVideoRecordingTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir_ = fs::temp_directory_path() / ("spectra_ros_video_" + std::to_string(stamp));
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    RosVideoRecording::Actions actions()
    {
        return {.size =
                    [this](uint32_t& w, uint32_t& h)
                {
                    w = width_;
                    h = 8;
                    return has_picture_;
                },
                .grab =
                    [this](uint8_t* rgba, uint32_t w, uint32_t h)
                {
                    grabbed_w_ = w;
                    ++grabs_;
                    std::memset(rgba, 0x5A, size_t{w} * h * 4);
                    return can_grab_;
                },
                .done =
                    [this](bool ok, const std::string& text)
                {
                    ++done_;
                    ok_   = ok;
                    text_ = text;
                }};
    }
    RosVideoOptions pictures(double fps, double seconds) const
    {
        return {(dir_ / "frames").string(), RosVideoFormat::Png, fps, seconds};
    }
    size_t files() const
    {
        size_t n = 0;
        for (const auto& e : fs::recursive_directory_iterator(dir_))
            n += e.is_regular_file() ? 1 : 0;
        return n;
    }

    fs::path    dir_;
    uint32_t    width_       = 9;
    bool        has_picture_ = true;
    bool        can_grab_    = true;
    uint32_t    grabbed_w_   = 0;
    int         grabs_       = 0;
    int         done_        = 0;
    bool        ok_          = false;
    std::string text_;
};

}   // namespace

TEST_F(RosVideoRecordingTest, FramesFollowTheClockWithOneGrabPerPass)
{
    RosVideoRecording video(actions());
    std::string       error;
    ASSERT_TRUE(video.start(pictures(60.0, 10.0), error)) << error;
    video.tick(0.05);
    EXPECT_EQ(video.frames(), 3u);
    EXPECT_EQ(grabs_, 1);
    video.tick(0.001);   // nothing due
    EXPECT_EQ(video.frames(), 3u);
    EXPECT_EQ(grabs_, 1);
    video.tick(0.05);
    EXPECT_EQ(video.frames(), 6u);
    EXPECT_EQ(grabs_, 2);
    EXPECT_EQ(grabbed_w_, 8u);   // MP4 needs an even size
}

TEST_F(RosVideoRecordingTest, EndsAtItsLengthAndSaysWhere)
{
    RosVideoRecording     video(actions());
    std::string           error;
    const RosVideoOptions options = pictures(10.0, 0.5);
    ASSERT_TRUE(video.start(options, error)) << error;
    for (int i = 0; i < 20; ++i)
        video.tick(0.1);
    EXPECT_FALSE(video.active());
    EXPECT_EQ(done_, 1);
    EXPECT_TRUE(ok_);
    EXPECT_EQ(text_, options.path);
    EXPECT_EQ(files(), 5u);
}

TEST_F(RosVideoRecordingTest, StopKeepsWhatWasRecorded)
{
    RosVideoRecording video(actions());
    std::string       error;
    ASSERT_TRUE(video.start({(dir_ / "a.gif").string(), RosVideoFormat::Gif, 10.0, 60.0}, error))
        << error;
    std::string second;
    EXPECT_FALSE(video.start(pictures(10.0, 1.0), second));
    EXPECT_FALSE(second.empty());
    video.tick(0.3);
    video.stop();
    EXPECT_FALSE(video.active());
    EXPECT_TRUE(ok_) << text_;
    EXPECT_GT(fs::file_size(dir_ / "a.gif"), 0u);
    video.stop();   // twice is harmless
    EXPECT_EQ(done_, 1);
}

// Its window closes, or the add-on is switched off.
TEST_F(RosVideoRecordingTest, GoingAwayKeepsWhatWasRecorded)
{
    std::string error;
    {
        RosVideoRecording video(actions());
        ASSERT_TRUE(
            video.start({(dir_ / "b.gif").string(), RosVideoFormat::Gif, 10.0, 60.0}, error))
            << error;
        video.tick(0.3);
    }
    ASSERT_TRUE(fs::exists(dir_ / "b.gif"));
    EXPECT_GT(fs::file_size(dir_ / "b.gif"), 0u);
}

// Pressing Record again with the same name in the field.
TEST_F(RosVideoRecordingTest, AnExistingFileIsKept)
{
    const std::string path = (dir_ / "vid.gif").string();
    RosVideoRecording video(actions());
    std::string       error;
    for (int i = 0; i < 2; ++i)
    {
        ASSERT_TRUE(video.start({path, RosVideoFormat::Gif, 10.0, 60.0}, error)) << error;
        video.tick(0.3);
        video.stop();
        EXPECT_TRUE(ok_) << text_;
    }
    EXPECT_EQ(text_, (dir_ / "vid_2.gif").string());
    EXPECT_TRUE(fs::exists(path));
    EXPECT_TRUE(fs::exists(dir_ / "vid_2.gif"));
}

TEST_F(RosVideoRecordingTest, TheEndingFollowsTheFormat)
{
    const auto name = [this](const char* wanted, RosVideoFormat format)
    { return fs::path(free_video_path((dir_ / wanted).string(), format)).filename().string(); };
    EXPECT_EQ(name("vid", RosVideoFormat::Mp4), "vid.mp4");
    EXPECT_EQ(name("vid.mp4", RosVideoFormat::Mp4), "vid.mp4");
    EXPECT_EQ(name("vid.MP4", RosVideoFormat::Gif), "vid.gif");
    EXPECT_EQ(name("vid.gif", RosVideoFormat::Mp4), "vid.mp4");
    EXPECT_EQ(name("run.1", RosVideoFormat::Mp4), "run.1.mp4");
    EXPECT_EQ(name("vid.mp4", RosVideoFormat::Png), "vid");
    EXPECT_TRUE(name("", RosVideoFormat::Gif).starts_with("spectra_"));

    fs::create_directories(dir_ / "vid");
    EXPECT_EQ(name("vid", RosVideoFormat::Png), "vid");   // an empty folder
    std::ofstream(dir_ / "vid" / "frame_0000.png") << "x";
    EXPECT_EQ(name("vid", RosVideoFormat::Png), "vid_2");
}

// A GIF of a large window is recorded at half its size unless the user says so.
TEST_F(RosVideoRecordingTest, HalfSizeIsTheMeanOfFourPixels)
{
    auto a = actions();
    a.size = [](uint32_t& w, uint32_t& h)
    {
        w = 9;
        h = 8;
        return true;
    };
    a.grab = [this](uint8_t* rgba, uint32_t w, uint32_t h)
    {
        grabbed_w_ = w;
        for (uint32_t i = 0; i < w * h; ++i)
        {
            const bool left = i % w < w / 2;
            const bool even = i % 2 == 0;
            rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = left ? (even ? 100 : 200) : 20;
            rgba[4 * i + 3]                                 = 255;
        }
        return true;
    };
    RosVideoRecording video(std::move(a));
    std::string       error;
    ASSERT_TRUE(
        video.start({(dir_ / "half").string(), RosVideoFormat::Png, 10.0, 1.0, true}, error))
        << error;
    video.tick(0.1);
    video.stop();
    EXPECT_EQ(grabbed_w_, 8u);
    int            w = 0, h = 0, n = 0;
    unsigned char* px =
        stbi_load((dir_ / "half" / "frame_0000.png").string().c_str(), &w, &h, &n, 4);
    ASSERT_NE(px, nullptr);
    EXPECT_EQ(w, 4);
    EXPECT_EQ(h, 4);
    EXPECT_EQ(px[0], 150);
    EXPECT_EQ(px[4 * 3], 20);
    EXPECT_EQ(px[3], 255);
    stbi_image_free(px);
}

// "~/..." is what the field suggests.
TEST_F(RosVideoRecordingTest, TildeIsTheHomeFolder)
{
    const char*       env  = std::getenv("HOME");
    const std::string home = env ? env : "";
    ::setenv("HOME", dir_.c_str(), 1);
    RosVideoRecording video(actions());
    std::string       error;
    EXPECT_TRUE(video.start({"~/c.gif", RosVideoFormat::Gif, 10.0, 60.0}, error)) << error;
    video.tick(0.1);
    video.stop();
    ::setenv("HOME", home.c_str(), 1);
    EXPECT_TRUE(fs::exists(dir_ / "c.gif"));
}

TEST_F(RosVideoRecordingTest, SaysWhyItCannotRecord)
{
    RosVideoRecording video(actions());
    std::string       error;
    has_picture_ = false;
    EXPECT_FALSE(video.start(pictures(10.0, 1.0), error));
    EXPECT_FALSE(error.empty());

    has_picture_ = true;
    can_grab_    = false;
    error.clear();
    ASSERT_TRUE(video.start(pictures(10.0, 1.0), error)) << error;
    for (int i = 0; i < 30; ++i)
        video.tick(0.1);
    EXPECT_FALSE(video.active());
    EXPECT_EQ(done_, 1);
    EXPECT_FALSE(ok_);
    EXPECT_FALSE(text_.empty());
}

// The window leaves copies of its frames only while it is recorded, so the first
// one comes a frame later.
TEST_F(RosVideoRecordingTest, TheRecordingStartsWithTheFirstPicture)
{
    RosVideoRecording video(actions());
    std::string       error;
    can_grab_ = false;
    ASSERT_TRUE(video.start(pictures(10.0, 1.0), error)) << error;
    video.tick(0.5);
    EXPECT_TRUE(video.active());
    EXPECT_EQ(video.frames(), 0u);
    can_grab_ = true;
    video.tick(0.1);
    EXPECT_EQ(video.frames(), 1u);
}

// A pass that took long has many frames due.  Encoding each of them would make
// the next pass longer still, until the window hangs.
TEST_F(RosVideoRecordingTest, ALatePassCostsOnePicture)
{
    for (const RosVideoFormat format : {RosVideoFormat::Gif, RosVideoFormat::Png})
    {
        auto     a       = actions();
        uint32_t picture = 0;
        a.size           = [](uint32_t& w, uint32_t& h)
        {
            w = 320;
            h = 200;
            return true;
        };
        a.grab = [&picture](uint8_t* rgba, uint32_t w, uint32_t h)
        {
            ++picture;
            for (uint32_t i = 0; i < w * h * 4; ++i)
                rgba[i] = static_cast<uint8_t>((i * 2654435761u + picture) >> 13);
            return true;
        };
        RosVideoRecording video(std::move(a));
        std::string       error;
        const std::string name = format == RosVideoFormat::Gif ? "late.gif" : "late";
        ASSERT_TRUE(video.start({(dir_ / name).string(), format, 100.0, 60.0}, error)) << error;
        const auto cost = [&video](double dt)
        {
            const auto t0 = std::chrono::steady_clock::now();
            video.tick(dt);
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        };
        cost(0.01);   // the palette
        const double one = std::max(cost(0.01), cost(0.01));
        EXPECT_LT(cost(2.0), 30.0 * one) << name;
        EXPECT_EQ(video.frames(), 203u);
        video.stop();
        EXPECT_TRUE(ok_) << text_;
    }
    EXPECT_EQ(files(), 1u + 203u);
}

// Without the ffmpeg program a GIF is recorded unless the user asks for MP4.
TEST_F(RosVideoRecordingTest, Mp4NeedsTheFfmpegProgram)
{
    const char*       env  = std::getenv("PATH");
    const std::string path = env ? env : "";
    ::setenv("PATH", dir_.c_str(), 1);
    EXPECT_FALSE(mp4_available());
    RosVideoRecording video(actions());
    std::string       error;
    EXPECT_FALSE(video.start({(dir_ / "a.mp4").string(), RosVideoFormat::Mp4, 10.0, 1.0}, error));
    EXPECT_NE(error.find("ffmpeg"), std::string::npos) << error;
#ifdef SPECTRA_USE_FFMPEG
    std::ofstream(dir_ / "ffmpeg") << "x";
    EXPECT_TRUE(mp4_available());
#endif
    ::setenv("PATH", path.c_str(), 1);
}

TEST(RosVideoPath, NamesTheFormat)
{
    EXPECT_TRUE(default_video_path(RosVideoFormat::Mp4).ends_with(".mp4"));
    EXPECT_TRUE(default_video_path(RosVideoFormat::Gif).ends_with(".gif"));
    EXPECT_FALSE(fs::path(default_video_path(RosVideoFormat::Png)).has_extension());
}
