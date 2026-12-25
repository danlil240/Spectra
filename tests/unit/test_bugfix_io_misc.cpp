// Regression tests for the io-misc bug-fix group:
//   - Camera::deserialize must not throw on malformed input (bug #66)
//   - SVG export must skip hidden series (bug #87)
//   - ffmpeg command quoting / pipe mode helpers (bug #39)

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <spectra/camera.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#ifndef _WIN32
    #include <unistd.h>
#endif

#include "io/ffmpeg_command.hpp"

namespace spectra
{
namespace
{

// ─── Camera::deserialize (bug #66) ──────────────────────────────────────────

TEST(BugfixCameraDeserialize, RoundTripStillWorks)
{
    Camera a;
    a.position  = {1.0f, 2.0f, 3.0f};
    a.target    = {-1.0f, 0.5f, 0.25f};
    a.fov       = 60.0f;
    a.azimuth   = 12.5f;
    a.elevation = -7.0f;
    a.distance  = 9.0f;
    a.up_axis   = Camera::UpAxis::Z;

    Camera b;
    b.deserialize(a.serialize());
    EXPECT_FLOAT_EQ(b.position.x, 1.0f);
    EXPECT_FLOAT_EQ(b.position.y, 2.0f);
    EXPECT_FLOAT_EQ(b.position.z, 3.0f);
    EXPECT_FLOAT_EQ(b.target.x, -1.0f);
    EXPECT_FLOAT_EQ(b.fov, 60.0f);
    EXPECT_FLOAT_EQ(b.azimuth, 12.5f);
    EXPECT_FLOAT_EQ(b.elevation, -7.0f);
    EXPECT_FLOAT_EQ(b.distance, 9.0f);
    EXPECT_EQ(b.up_axis, Camera::UpAxis::Z);
}

TEST(BugfixCameraDeserialize, NullValueDoesNotThrowAndKeepsField)
{
    Camera c;
    c.fov = 33.0f;
    EXPECT_NO_THROW(c.deserialize("{\"fov\":null}"));
    EXPECT_FLOAT_EQ(c.fov, 33.0f);
}

TEST(BugfixCameraDeserialize, TruncatedVectorDoesNotThrowAndKeepsField)
{
    Camera c;
    c.position = {4.0f, 5.0f, 6.0f};
    EXPECT_NO_THROW(c.deserialize("{\"position\":[1.0"));
    EXPECT_FLOAT_EQ(c.position.x, 4.0f);
    EXPECT_FLOAT_EQ(c.position.y, 5.0f);
    EXPECT_FLOAT_EQ(c.position.z, 6.0f);
}

TEST(BugfixCameraDeserialize, GarbageInputDoesNotThrow)
{
    Camera      c;
    const float fov = c.fov;
    EXPECT_NO_THROW(c.deserialize("{\"position\":[a,b,c],\"up_axis\":\"x\",\"distance\":}"));
    EXPECT_NO_THROW(c.deserialize("{\"far_clip\":1e999999,\"projection_mode\":99999999999999}"));
    EXPECT_NO_THROW(c.deserialize("{\"fov\":"));
    EXPECT_NO_THROW(c.deserialize(""));
    EXPECT_FLOAT_EQ(c.fov, fov);
    EXPECT_TRUE(std::isfinite(c.far_clip));
}

TEST(BugfixCameraDeserialize, ValidFieldsAppliedAlongsideInvalidOnes)
{
    Camera c;
    c.deserialize("{\"position\":[1,2],\"fov\":50.0,\"distance\":null}");
    EXPECT_FLOAT_EQ(c.fov, 50.0f);
}

// ─── SVG export hidden series (bug #87) ─────────────────────────────────────

TEST(BugfixSvgExport, HiddenSeriesOmittedFromPlotAndLegend)
{
    Figure fig({.width = 640, .height = 480});
    auto&  ax = fig.subplot(1, 1, 1);

    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {0.0f, 1.0f, 0.5f};
    ax.line(x, y).label("shown-line").color(rgb(1.0f, 0.0f, 0.0f));
    ax.line(x, y).label("hidden-line").color(rgb(0.0f, 1.0f, 0.0f)).visible(false);
    ax.scatter(x, y).label("hidden-points").color(rgb(0.0f, 0.0f, 1.0f)).visible(false);
    fig.compute_layout();

    const std::string svg = SvgExporter::to_string(fig);
    EXPECT_NE(svg.find("shown-line"), std::string::npos);
    EXPECT_EQ(svg.find("hidden-line"), std::string::npos);
    EXPECT_EQ(svg.find("hidden-points"), std::string::npos);
    EXPECT_EQ(svg.find("<circle"), std::string::npos);
}

// ─── ffmpeg command helpers (bug #39) ───────────────────────────────────────

TEST(BugfixFfmpegCommand, WindowsQuoteWrapsInDoubleQuotes)
{
    EXPECT_EQ(detail::windows_quote("libx264"), "\"libx264\"");
    EXPECT_EQ(detail::windows_quote("C:\\My Videos\\out.mp4"), "\"C:\\My Videos\\out.mp4\"");
}

TEST(BugfixFfmpegCommand, WindowsQuoteEscapesQuotesAndTrailingBackslashes)
{
    EXPECT_EQ(detail::windows_quote("a\"b"), "\"a\\\"b\"");
    EXPECT_EQ(detail::windows_quote("a\\\"b"), "\"a\\\\\\\"b\"");
    EXPECT_EQ(detail::windows_quote("dir\\"), "\"dir\\\\\"");
}

TEST(BugfixFfmpegCommand, PlatformQuoteAndPipeMode)
{
#if defined(_WIN32)
    EXPECT_EQ(detail::platform_quote("x y"), "\"x y\"");
    EXPECT_STREQ(detail::ffmpeg_pipe_mode(), "wb");
#else
    EXPECT_EQ(detail::platform_quote("x y"), "'x y'");
    EXPECT_STREQ(detail::ffmpeg_pipe_mode(), "w");
#endif
}

TEST(BugfixFfmpegCommand, OddSizesAreCroppedWhereTheFormatNeedsEvenOnes)
{
    detail::FfmpegCommandConfig cfg{.output_path = "o.mp4", .width = 801, .height = 601};
    std::string                 cmd = detail::build_ffmpeg_command(cfg);
    EXPECT_NE(cmd.find("-s 801x601"), std::string::npos);
    EXPECT_NE(cmd.find("crop=800:600:0:0"), std::string::npos);
    cfg.pix_fmt = "yuv444p";
    EXPECT_EQ(detail::build_ffmpeg_command(cfg).find("crop"), std::string::npos);
    cfg = {.output_path = "o.mp4", .width = 800, .height = 600};
    EXPECT_EQ(detail::build_ffmpeg_command(cfg).find("crop"), std::string::npos);
}

// The codec goes with the ending: H.264 cannot be put into a GIF or WebM file.
TEST(BugfixFfmpegCommand, TheCodecFollowsTheFileEnding)
{
    const auto command = [](const char* path, float fps = 30.0f)
    { return detail::build_ffmpeg_command({.output_path = path, .fps = fps}); };
    const auto has = [](const std::string& cmd, const char* text)
    { return cmd.find(text) != std::string::npos; };

    EXPECT_TRUE(has(command("a.mp4"), "libx264"));
    EXPECT_TRUE(has(command("a.mp4"), "+faststart"));
    EXPECT_TRUE(has(command("a.mkv"), "libx264"));
    EXPECT_FALSE(has(command("a.mkv"), "+faststart"));
    EXPECT_TRUE(has(command("a.webm"), "libvpx-vp9"));
    EXPECT_FALSE(has(command("a.webm"), "libx264"));
    EXPECT_TRUE(has(command("a.GIF"), "palettegen"));
    EXPECT_FALSE(has(command("a.GIF"), "libx264"));
    EXPECT_FALSE(has(command("a.gif"), "fps=50"));
    EXPECT_TRUE(has(command("a.gif", 60.0f), "fps=50"));

    std::string error;
    EXPECT_TRUE(detail::check_video_file_type({.output_path = "a.b/c.Mp4"}, &error));
    EXPECT_TRUE(
        detail::check_video_file_type({.output_path = "a.ogv", .codec = "libtheora"}, &error));
    EXPECT_TRUE(error.empty());
    EXPECT_FALSE(detail::check_video_file_type({.output_path = "a.b/video"}, &error));
    EXPECT_NE(error.find("video"), std::string::npos);
}

// Players take BT.709 for a video that does not say what it is.
TEST(BugfixFfmpegCommand, TheColoursAreConvertedToWhatTheFileSays)
{
    detail::FfmpegCommandConfig cfg{.output_path = "o.mp4", .width = 801, .height = 600};
    std::string                 cmd = detail::build_ffmpeg_command(cfg);
    EXPECT_NE(cmd.find("crop=800:600:0:0,scale=out_color_matrix=bt709:out_range=tv"),
              std::string::npos);
    EXPECT_NE(cmd.find("-colorspace bt709"), std::string::npos);
    EXPECT_NE(cmd.find("-color_range tv"), std::string::npos);
    cfg.codec   = "libx264rgb";
    cfg.pix_fmt = "rgb24";
    EXPECT_EQ(detail::build_ffmpeg_command(cfg).find("bt709"), std::string::npos);
}

#ifdef SPECTRA_USE_FFMPEG
TEST(VideoExport, AFileOfAnUnknownKindIsRefusedAtOnce)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_video_without_ending";
    EXPECT_THROW(VideoExporter({.output_path = path.string()}), std::runtime_error);
}
#endif

#if defined(SPECTRA_USE_FFMPEG) && !defined(_WIN32)
// A stand-in ffmpeg first on PATH.
class VideoExportWithFakeFfmpeg : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = std::filesystem::temp_directory_path()
               / ("spectra_fake_ffmpeg_" + std::to_string(::getpid()));
        std::filesystem::create_directories(dir_);
        old_path_ = std::getenv("PATH") ? std::getenv("PATH") : "";
        ::setenv("PATH", (dir_.string() + ":" + old_path_).c_str(), 1);
    }
    void TearDown() override
    {
        ::setenv("PATH", old_path_.c_str(), 1);
        std::filesystem::remove_all(dir_);
    }
    void ffmpeg_does(const std::string& script)
    {
        const auto file = dir_ / "ffmpeg";
        std::ofstream(file) << "#!/bin/sh\n" << script << "\n";
        std::filesystem::permissions(file, std::filesystem::perms::owner_all);
    }

    std::filesystem::path dir_;
    std::string           old_path_;
};

TEST_F(VideoExportWithFakeFfmpeg, AFailingFfmpegEndsTheRecordingNotTheProgram)
{
    ffmpeg_does("exit 1");
    VideoExporter video({.output_path = (dir_ / "out.mp4").string(), .width = 640, .height = 480});
    ASSERT_TRUE(video.is_open());
    const std::vector<uint8_t> frame(640 * 480 * 4, 128);
    int                        taken = 0;
    while (taken < 100 && video.write_frame(frame.data()))
        ++taken;
    EXPECT_LT(taken, 100);
    EXPECT_FALSE(video.is_open());
    EXPECT_FALSE(video.finish());
}

TEST_F(VideoExportWithFakeFfmpeg, FinishTellsWhetherTheFileIsGood)
{
    const std::vector<uint8_t>  frame(64 * 48 * 4, 128);
    const VideoExporter::Config cfg{.output_path = (dir_ / "out.mp4").string(),
                                    .width       = 64,
                                    .height      = 48};
    ffmpeg_does("cat > /dev/null");
    {
        VideoExporter video(cfg);
        EXPECT_TRUE(video.write_frame(frame.data()));
        EXPECT_TRUE(video.finish());
    }
    ffmpeg_does("cat > /dev/null; exit 1");   // took every frame, could not encode
    {
        VideoExporter video(cfg);
        EXPECT_TRUE(video.write_frame(frame.data()));
        EXPECT_FALSE(video.finish());
    }
}
#endif

}   // namespace
}   // namespace spectra
