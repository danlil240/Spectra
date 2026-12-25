#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>

#include "io/ffmpeg_command.hpp"
#include "stb_image.h"
#include "ui/animation/recording_export.hpp"

using namespace spectra;

// ─── Helper: dummy render callback ──────────────────────────────────────────

static bool fill_solid_color(uint32_t /*frame*/,
                             float /*time*/,
                             uint8_t* rgba,
                             uint32_t w,
                             uint32_t h)
{
    size_t pixels = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < pixels; ++i)
    {
        rgba[i * 4 + 0] = 128;   // R
        rgba[i * 4 + 1] = 64;    // G
        rgba[i * 4 + 2] = 32;    // B
        rgba[i * 4 + 3] = 255;   // A
    }
    return true;
}

static bool fill_gradient(uint32_t frame, float /*time*/, uint8_t* rgba, uint32_t w, uint32_t h)
{
    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            size_t idx    = (static_cast<size_t>(y) * w + x) * 4;
            rgba[idx + 0] = static_cast<uint8_t>((x * 255) / w);
            rgba[idx + 1] = static_cast<uint8_t>((y * 255) / h);
            rgba[idx + 2] = static_cast<uint8_t>((frame * 10) % 256);
            rgba[idx + 3] = 255;
        }
    }
    return true;
}

static bool fail_render(uint32_t /*frame*/,
                        float /*time*/,
                        uint8_t* /*rgba*/,
                        uint32_t /*w*/,
                        uint32_t /*h*/)
{
    return false;
}

// ─── Construction ────────────────────────────────────────────────────────────

TEST(RecordingSessionConstruction, DefaultState)
{
    RecordingSession rs;
    EXPECT_EQ(rs.state(), RecordingState::Idle);
    EXPECT_FALSE(rs.is_active());
    EXPECT_FALSE(rs.is_finished());
    EXPECT_EQ(rs.total_frames(), 0u);
    EXPECT_EQ(rs.current_frame(), 0u);
    EXPECT_TRUE(rs.error().empty());
}

// ─── Config Validation ───────────────────────────────────────────────────────

TEST(RecordingSessionValidation, EmptyPath)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "";
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    EXPECT_FALSE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
    EXPECT_FALSE(rs.error().empty());
}

TEST(RecordingSessionValidation, ZeroDimensions)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_rec";
    cfg.width       = 0;
    cfg.height      = 0;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    EXPECT_FALSE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
}

TEST(RecordingSessionValidation, ZeroFPS)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_rec";
    cfg.fps         = 0.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    EXPECT_FALSE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
}

TEST(RecordingSessionValidation, InvalidTimeRange)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_rec";
    cfg.start_time  = 5.0f;
    cfg.end_time    = 2.0f;

    EXPECT_FALSE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
}

TEST(RecordingSessionValidation, NullCallback)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_rec";
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    EXPECT_FALSE(rs.begin(cfg, nullptr));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
}

#if !defined(_WIN32)   // POSIX single-quote quoting; Windows uses cmd.exe double quotes
TEST(FfmpegCommand, QuotesShellSensitiveArguments)
{
    const detail::FfmpegCommandConfig cfg{
        .output_path = "/tmp/recordings/clip 'final'.mp4",
        .width       = 1920,
        .height      = 1080,
        .fps         = 30.25f,
        .codec       = "libx264",
        .pix_fmt     = "yuv420p",
        .crf         = 18,
    };

    const std::string cmd = detail::build_ffmpeg_command(cfg);
    EXPECT_NE(cmd.find("-hide_banner -loglevel error -nostats"), std::string::npos);
    EXPECT_NE(cmd.find("-r 30.250000"), std::string::npos);
    EXPECT_NE(cmd.find("-c:v 'libx264'"), std::string::npos);
    EXPECT_NE(cmd.find("-pix_fmt 'yuv420p'"), std::string::npos);
    EXPECT_NE(cmd.find("'/tmp/recordings/clip '\"'\"'final'\"'\"'.mp4'"), std::string::npos);
}
#endif

TEST(FfmpegCommand, CreatesOutputParentDirectory)
{
    namespace fs = std::filesystem;

    const fs::path dir = fs::path("/tmp") / "spectra_ffmpeg_parent" / "nested";
    const fs::path out = dir / "clip.mp4";
    fs::remove_all(dir.parent_path());

    std::string error;
    EXPECT_TRUE(detail::ensure_ffmpeg_output_parent(out.string(), &error));
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(fs::exists(dir));

    fs::remove_all(dir.parent_path());
}

#ifndef SPECTRA_USE_FFMPEG
TEST(RecordingSessionValidation, MP4WithoutFFmpeg)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test.mp4";
    cfg.format      = RecordingFormat::MP4;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    EXPECT_FALSE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Failed);
}
#endif

// ─── Frame Computation ───────────────────────────────────────────────────────

TEST(RecordingSessionFrames, FrameCount)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_frames";
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 2.0f;

    EXPECT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.total_frames(), 20u);
}

TEST(RecordingSessionFrames, FrameTime)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_ftime";
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 1.0f;
    cfg.end_time    = 3.0f;

    EXPECT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_NEAR(rs.frame_time(0), 1.0f, 0.001f);
    EXPECT_NEAR(rs.frame_time(10), 2.0f, 0.001f);
}

// ─── PNG Sequence Export ─────────────────────────────────────────────────────

TEST(RecordingSessionPNG, BasicExport)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_png_export";

    // Clean up
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 16;
    cfg.height      = 16;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.state(), RecordingState::Recording);
    EXPECT_EQ(rs.total_frames(), 5u);

    // Advance all frames
    while (rs.advance())
    {
    }

    EXPECT_TRUE(rs.finish());
    EXPECT_EQ(rs.state(), RecordingState::Finished);
    EXPECT_TRUE(rs.is_finished());

    // Verify PNG files exist
    EXPECT_TRUE(fs::exists(dir + "/frame_0000.png"));
    EXPECT_TRUE(fs::exists(dir + "/frame_0004.png"));
    EXPECT_FALSE(fs::exists(dir + "/frame_0005.png"));

    // Clean up
    fs::remove_all(dir);
}

TEST(RecordingSessionPNG, RunAll)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_png_runall";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.5f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_TRUE(rs.run_all());
    EXPECT_TRUE(rs.is_finished());

    EXPECT_TRUE(fs::exists(dir + "/frame_0000.png"));
    EXPECT_TRUE(fs::exists(dir + "/frame_0004.png"));

    fs::remove_all(dir);
}

// ─── Progress Tracking ───────────────────────────────────────────────────────

TEST(RecordingSessionProgress, ProgressCallback)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_progress";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    int   progress_calls = 0;
    float last_percent   = 0.0f;
    rs.set_on_progress(
        [&](const RecordingProgress& p)
        {
            progress_calls++;
            last_percent = p.percent;
            EXPECT_LE(p.current_frame, p.total_frames);
        });

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    rs.run_all();

    EXPECT_EQ(progress_calls, 5);
    EXPECT_NEAR(last_percent, 100.0f, 0.1f);

    fs::remove_all(dir);
}

TEST(RecordingSessionProgress, CompletionCallback)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_complete";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.4f;

    bool completed   = false;
    bool success_val = false;
    rs.set_on_complete(
        [&](bool success)
        {
            completed   = true;
            success_val = success;
        });

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    rs.run_all();

    EXPECT_TRUE(completed);
    EXPECT_TRUE(success_val);

    fs::remove_all(dir);
}

TEST(RecordingSessionProgress, ProgressState)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_pstate";
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    auto p = rs.progress();
    EXPECT_EQ(p.current_frame, 0u);
    EXPECT_EQ(p.total_frames, 0u);
    EXPECT_FLOAT_EQ(p.percent, 0.0f);
}

// ─── Cancel ──────────────────────────────────────────────────────────────────

TEST(RecordingSessionCancel, CancelDuringRecording)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_cancel";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 5.0f;

    bool completed   = false;
    bool success_val = true;
    rs.set_on_complete(
        [&](bool s)
        {
            completed   = true;
            success_val = s;
        });

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));

    // Advance a few frames then cancel
    rs.advance();
    rs.advance();
    rs.cancel();

    EXPECT_EQ(rs.state(), RecordingState::Cancelled);
    EXPECT_TRUE(completed);
    EXPECT_FALSE(success_val);

    fs::remove_all(dir);
}

TEST(RecordingSessionCancel, CancelWhileIdle)
{
    RecordingSession rs;
    rs.cancel();   // Should not crash
    EXPECT_EQ(rs.state(), RecordingState::Idle);
}

// ─── Error Handling ──────────────────────────────────────────────────────────

TEST(RecordingSessionErrors, RenderFailure)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_renderfail";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 1.0f;

    ASSERT_TRUE(rs.begin(cfg, fail_render));

    bool more = rs.advance();
    EXPECT_FALSE(more);
    EXPECT_EQ(rs.state(), RecordingState::Failed);
    EXPECT_FALSE(rs.error().empty());

    fs::remove_all(dir);
}

TEST(RecordingSessionErrors, AdvanceAfterFinish)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_advfinish";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.2f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    rs.run_all();

    bool more = rs.advance();
    EXPECT_FALSE(more);

    fs::remove_all(dir);
}

TEST(RecordingSessionErrors, DoubleFinish)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_dblfinish";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.2f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    rs.run_all();

    // Second finish should return true (already finished)
    EXPECT_TRUE(rs.finish());

    fs::remove_all(dir);
}

// ─── GIF Utilities ───────────────────────────────────────────────────────────

TEST(RecordingGifUtils, MedianCutBasic)
{
    // 4 pixels: red, green, blue, white
    uint8_t rgba[] = {
        255,
        0,
        0,
        255,
        0,
        255,
        0,
        255,
        0,
        0,
        255,
        255,
        255,
        255,
        255,
        255,
    };

    auto palette = RecordingSession::median_cut(rgba, 4, 4);
    EXPECT_EQ(palette.size(), 4u);
}

TEST(RecordingGifUtils, MedianCutReduces)
{
    // 4 pixels but request only 2 colors
    uint8_t rgba[] = {
        255,
        0,
        0,
        255,
        250,
        5,
        5,
        255,
        0,
        0,
        255,
        255,
        5,
        5,
        250,
        255,
    };

    auto palette = RecordingSession::median_cut(rgba, 4, 2);
    EXPECT_LE(palette.size(), 2u);
}

TEST(RecordingGifUtils, MedianCutEmpty)
{
    auto palette = RecordingSession::median_cut(nullptr, 0, 256);
    EXPECT_TRUE(palette.empty());
}

TEST(RecordingGifUtils, NearestPaletteIndex)
{
    std::vector<Color> palette = {
        Color{1.0f, 0.0f, 0.0f},   // Red
        Color{0.0f, 1.0f, 0.0f},   // Green
        Color{0.0f, 0.0f, 1.0f},   // Blue
    };

    EXPECT_EQ(RecordingSession::nearest_palette_index(palette, 255, 0, 0), 0);
    EXPECT_EQ(RecordingSession::nearest_palette_index(palette, 0, 255, 0), 1);
    EXPECT_EQ(RecordingSession::nearest_palette_index(palette, 0, 0, 255), 2);
    EXPECT_EQ(RecordingSession::nearest_palette_index(palette, 200, 30, 30), 0);
}

TEST(RecordingGifUtils, NearestPaletteIndexEmpty)
{
    std::vector<Color> empty;
    EXPECT_EQ(RecordingSession::nearest_palette_index(empty, 128, 128, 128), 0);
}

TEST(RecordingGifUtils, QuantizeFrame)
{
    // 4x2 gradient image
    uint8_t rgba[4 * 2 * 4];
    for (int i = 0; i < 8; ++i)
    {
        rgba[i * 4 + 0] = static_cast<uint8_t>(i * 32);
        rgba[i * 4 + 1] = static_cast<uint8_t>(i * 16);
        rgba[i * 4 + 2] = static_cast<uint8_t>(i * 8);
        rgba[i * 4 + 3] = 255;
    }

    std::vector<uint8_t> palette, indexed;
    RecordingSession::quantize_frame(rgba, 4, 2, 4, palette, indexed);

    EXPECT_EQ(indexed.size(), 8u);
    EXPECT_LE(palette.size(), 4u * 3);
    // Each index should be valid
    uint32_t num_colors = static_cast<uint32_t>(palette.size() / 3);
    for (uint8_t idx : indexed)
    {
        EXPECT_LT(idx, num_colors);
    }
}

// ─── GIF Export ──────────────────────────────────────────────────────────────

TEST(RecordingSessionGIF, BasicGifExport)
{
    namespace fs     = std::filesystem;
    std::string path = "/tmp/spectra_test_export.gif";
    fs::remove(path);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path      = path;
    cfg.format           = RecordingFormat::GIF;
    cfg.width            = 16;
    cfg.height           = 16;
    cfg.fps              = 5.0f;
    cfg.start_time       = 0.0f;
    cfg.end_time         = 0.6f;
    cfg.gif_palette_size = 16;

    ASSERT_TRUE(rs.begin(cfg, fill_gradient));
    EXPECT_TRUE(rs.run_all());
    EXPECT_TRUE(rs.is_finished());

    // Verify GIF file exists and has content
    EXPECT_TRUE(fs::exists(path));
    EXPECT_GT(fs::file_size(path), 0u);

    // Verify GIF header
    FILE* fp = std::fopen(path.c_str(), "rb");
    ASSERT_NE(fp, nullptr);
    char header[6];
    ASSERT_EQ(std::fread(header, 1, 6, fp), 6u);
    std::fclose(fp);
    EXPECT_EQ(std::string(header, 6), "GIF89a");

    fs::remove(path);
}

// How long each picture of the file is shown, in 10 ms.
static std::vector<int> gif_delays(const std::string& path)
{
    std::ifstream        in(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    std::vector<int>     delays;
    for (size_t i = 0; i + 7 < bytes.size(); ++i)
        if (bytes[i] == 0x21 && bytes[i + 1] == 0xF9 && bytes[i + 2] == 0x04)
            delays.push_back(bytes[i + 4] | bytes[i + 5] << 8);
    return delays;
}

// Each picture has another colour.
static bool fill_with_frame_number(uint32_t frame, float, uint8_t* rgba, uint32_t w, uint32_t h)
{
    std::memset(rgba, static_cast<int>(frame % 200), size_t{w} * h * 4);
    return true;
}

// A GIF counts in 10 ms: 30 pictures per second were shown for 30 ms each, which is
// 10 % too fast, and 60 for 20 ms, which is 20 % too slow.
TEST(RecordingSessionGIF, PlaysAtTheSpeedOfTheRecording)
{
    namespace fs           = std::filesystem;
    const std::string path = (fs::temp_directory_path() / "spectra_test_speed.gif").string();
    for (const float fps : {15.0f, 30.0f, 60.0f, 120.0f})
    {
        SCOPED_TRACE(fps);
        RecordingSession rs;
        RecordingConfig  cfg;
        cfg.output_path = path;
        cfg.format      = RecordingFormat::GIF;
        cfg.width       = 8;
        cfg.height      = 8;
        cfg.fps         = fps;
        cfg.end_time    = 1.0f;
        ASSERT_TRUE(rs.begin(cfg, fill_with_frame_number));
        ASSERT_TRUE(rs.run_all());
        int total = 0;
        for (const int delay : gif_delays(path))
        {
            total += delay;
            EXPECT_GE(delay, 2);   // viewers show shorter ones for 100 ms
        }
        EXPECT_NEAR(total, 100, 1);
    }
    fs::remove(path);
}

// Every picture was kept in memory until the end: 2 MB each in full HD.
TEST(RecordingSessionGIF, PicturesGoToTheFileAsTheyCome)
{
    namespace fs           = std::filesystem;
    const std::string path = (fs::temp_directory_path() / "spectra_test_stream.gif").string();
    RecordingSession  rs;
    RecordingConfig   cfg;
    cfg.output_path = path;
    cfg.format      = RecordingFormat::GIF;
    cfg.width       = 64;
    cfg.height      = 64;
    cfg.fps         = 10.0f;
    cfg.end_time    = 10.0f;
    ASSERT_TRUE(rs.begin(cfg, fill_gradient));
    const auto at_start = fs::file_size(path);
    for (int i = 0; i < 5; ++i)
        rs.advance();
    const auto after_five = fs::file_size(path);
    EXPECT_GT(after_five, at_start);
    rs.advance();
    EXPECT_GT(fs::file_size(path), after_five);
    rs.cancel();
    EXPECT_FALSE(fs::exists(path));
}

// The whole recording ran before the error came.
TEST(RecordingSessionGIF, AFileThatCannotBeWrittenIsAnErrorAtOnce)
{
    namespace fs        = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "spectra_test_not_a_folder";
    std::ofstream(file) << "x";
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = (file / "a.gif").string();
    cfg.format      = RecordingFormat::GIF;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.end_time    = 1.0f;
    EXPECT_FALSE(rs.begin(cfg, fill_gradient));
    EXPECT_NE(rs.error().find("a.gif"), std::string::npos) << rs.error();
    fs::remove(file);
}

#ifdef __linux__
TEST(RecordingSessionGIF, AFullDiskIsAnError)
{
    namespace fs         = std::filesystem;
    const fs::path dir   = fs::temp_directory_path() / "spectra_test_full_disk";
    const auto     error = [&](RecordingFormat format, const std::string& name)
    {
        RecordingSession rs;
        RecordingConfig  cfg;
        cfg.output_path = (dir / name).string();
        cfg.format      = format;
        cfg.width       = 8;
        cfg.height      = 8;
        cfg.fps         = 10.0f;
        cfg.end_time    = 0.1f;
        EXPECT_TRUE(rs.begin(cfg, fill_gradient));
        EXPECT_FALSE(rs.run_all());
        return rs.error();
    };
    fs::remove_all(dir);
    fs::create_directories(dir / "frames");
    fs::create_symlink("/dev/full", dir / "a.gif");
    fs::create_symlink("/dev/full", dir / "frames" / "frame_0000.png");
    EXPECT_NE(error(RecordingFormat::GIF, "a.gif").find("a.gif"), std::string::npos);
    EXPECT_NE(error(RecordingFormat::PNG_Sequence, "frames").find("frame_0000"), std::string::npos);
    fs::remove_all(dir);
}
#endif

// A picture that repeats is stored once and shown longer.
TEST(RecordingSessionGIF, ARepeatedPictureIsShownLonger)
{
    namespace fs           = std::filesystem;
    const std::string path = (fs::temp_directory_path() / "spectra_test_repeats.gif").string();

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = path;
    cfg.format      = RecordingFormat::GIF;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.end_time    = 0.6f;
    // Frames 0 to 3 are the same, 4 and 5 differ.
    ASSERT_TRUE(
        rs.begin(cfg,
                 [](uint32_t frame, float, uint8_t* rgba, uint32_t w, uint32_t h)
                 {
                     std::memset(rgba, frame < 4 ? 40 : 40 * static_cast<int>(frame), w * h * 4);
                     return true;
                 }));
    ASSERT_TRUE(rs.run_all());

    EXPECT_EQ(gif_delays(path), (std::vector<int>{40, 10, 10}));
    fs::remove(path);
}

// ─── GIF pictures read back ──────────────────────────────────────────────────

// Records pictures of up to 256 colours, given as colour numbers, and returns the file.
static std::vector<uint8_t> record_gif(const std::vector<std::vector<uint8_t>>& pictures,
                                       uint32_t                                 width,
                                       uint32_t                                 height)
{
    namespace fs           = std::filesystem;
    const std::string path = (fs::temp_directory_path() / "spectra_test_read_back.gif").string();

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = path;
    cfg.format      = RecordingFormat::GIF;
    cfg.width       = width;
    cfg.height      = height;
    cfg.fps         = 10.0f;
    cfg.end_time    = (static_cast<float>(pictures.size()) - 0.5f) / cfg.fps;
    cfg.gif_dither  = false;
    const auto draw = [&](uint32_t frame, float, uint8_t* rgba, uint32_t, uint32_t)
    {
        for (const uint8_t colour : pictures[frame])
        {
            *rgba++ = colour;
            *rgba++ = static_cast<uint8_t>(255 - colour);
            *rgba++ = static_cast<uint8_t>(37 * colour);
            *rgba++ = 255;
        }
        return true;
    };
    EXPECT_TRUE(rs.begin(cfg, draw));
    EXPECT_TRUE(rs.run_all());

    std::ifstream        in(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    in.close();
    fs::remove(path);
    return bytes;
}

// Decodes the file with stb_image and counts the pixels that have another colour.
static size_t wrong_gif_pixels(const std::vector<uint8_t>&              gif,
                               const std::vector<std::vector<uint8_t>>& pictures)
{
    int      w = 0, h = 0, count = 0, channels = 0;
    int*     delays = nullptr;
    stbi_uc* rgba   = stbi_load_gif_from_memory(gif.data(),
                                              static_cast<int>(gif.size()),
                                              &delays,
                                              &w,
                                              &h,
                                              &count,
                                              &channels,
                                              4);
    size_t   wrong  = 0;
    for (size_t frame = 0; frame < pictures.size(); ++frame)
    {
        const auto& picture = pictures[frame];
        if (!rgba || frame >= static_cast<size_t>(count)
            || static_cast<size_t>(w) * static_cast<size_t>(h) != picture.size())
        {
            wrong += picture.size();
            continue;
        }
        for (size_t i = 0; i < picture.size(); ++i)
        {
            // The palette may be off by one, which is less than the step between two colours.
            const stbi_uc* pixel = rgba + (frame * picture.size() + i) * 4;
            const int      blue  = static_cast<uint8_t>(37 * picture[i]);
            if (std::abs(pixel[0] - picture[i]) > 1 || std::abs(pixel[1] - (255 - picture[i])) > 1
                || std::abs(pixel[2] - blue) > 1)
                ++wrong;
        }
    }
    stbi_image_free(rgba);
    stbi_image_free(delays);
    return wrong;
}

// Reads the codes of the first picture as the standard says. True if the end code closes it.
static bool gif_picture_has_end_code(const std::vector<uint8_t>& gif)
{
    // Header, loop extension, delay extension, picture header with its palette.
    size_t pos = 13 + 19 + 8 + 10 + 3 * (size_t{2} << (gif[49] & 7));

    const uint32_t       min_code_size = gif[pos++];
    std::vector<uint8_t> data;
    for (; gif[pos] != 0; pos += gif[pos] + size_t{1})
        data.insert(data.end(), &gif[pos + 1], &gif[pos + 1] + gif[pos]);

    const uint32_t clear_code = 1u << min_code_size;
    uint32_t       code_size  = min_code_size + 1;
    uint32_t       next_code  = clear_code + 1;   // the first code after a clear adds no entry
    size_t         bit        = 0;
    while (bit + code_size <= data.size() * 8)
    {
        uint32_t code = 0;
        for (uint32_t i = 0; i < code_size; ++i, ++bit)
            code |= ((data[bit / 8] >> (bit % 8)) & 1u) << i;
        if (code == clear_code + 1)
            return data.size() * 8 - bit < 8;
        if (code == clear_code)
        {
            code_size = min_code_size + 1;
            next_code = clear_code + 1;
        }
        else if (next_code < 4096 && ++next_code == (1u << code_size) && code_size < 12)
        {
            ++code_size;
        }
    }
    return false;
}

// Noise in 256 colours fills the code table several times in every picture.
TEST(RecordingSessionGIF, PicturesOfManyColoursReadBackTheSame)
{
    constexpr uint32_t                kSide = 160;
    std::mt19937                      rng(1);
    std::vector<std::vector<uint8_t>> pictures(4, std::vector<uint8_t>(kSide * kSide));
    // Every colour equally often.
    for (size_t i = 0; i < pictures[0].size(); ++i)
    {
        pictures[0][i] = static_cast<uint8_t>(i);
        std::swap(pictures[0][i], pictures[0][rng() % (i + 1)]);
    }
    for (size_t frame = 1; frame < pictures.size(); ++frame)
    {
        for (uint8_t& colour : pictures[frame])
            colour = static_cast<uint8_t>(rng());
    }

    const auto gif = record_gif(pictures, kSide, kSide);
    EXPECT_EQ(wrong_gif_pixels(gif, pictures), 0u);
    EXPECT_TRUE(gif_picture_has_end_code(gif));
}

// The colours of the first picture were used for all of them.
TEST(RecordingSessionGIF, EachPictureHasItsOwnColours)
{
    const std::vector<std::vector<uint8_t>> pictures{std::vector<uint8_t>(64, 10),
                                                     std::vector<uint8_t>(64, 200),
                                                     std::vector<uint8_t>(64, 90)};
    EXPECT_EQ(wrong_gif_pixels(record_gif(pictures, 8, 8), pictures), 0u);
}

// Also when the last code of a picture is the one after which the codes get a bit longer.
TEST(RecordingSessionGIF, PicturesOfAnyLengthReadBackTheSame)
{
    std::mt19937         rng(1);
    std::vector<uint8_t> picture;
    for (uint32_t width = 1; width <= 400; ++width)
    {
        picture.push_back(static_cast<uint8_t>(rng() % 8 * 30));
        const auto gif = record_gif({picture}, width, 1);
        ASSERT_EQ(wrong_gif_pixels(gif, {picture}), 0u) << "width " << width;
        ASSERT_TRUE(gif_picture_has_end_code(gif)) << "width " << width;
    }
}

// ─── Edge Cases ──────────────────────────────────────────────────────────────

TEST(RecordingSessionEdgeCases, SingleFrame)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_single";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 8;
    cfg.height      = 8;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.05f;   // ~0.5 frames, rounds up to 1

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_GE(rs.total_frames(), 1u);

    rs.run_all();
    EXPECT_TRUE(rs.is_finished());

    fs::remove_all(dir);
}

TEST(RecordingSessionEdgeCases, SmallDimensions)
{
    namespace fs    = std::filesystem;
    std::string dir = "/tmp/spectra_test_small";
    fs::remove_all(dir);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = dir;
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 1;
    cfg.height      = 1;
    cfg.fps         = 5.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.2f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    rs.run_all();
    EXPECT_TRUE(rs.is_finished());

    fs::remove_all(dir);
}

TEST(RecordingSessionEdgeCases, HighFPS)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_highfps";
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 4;
    cfg.height      = 4;
    cfg.fps         = 240.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.1f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.total_frames(), 24u);

    // Don't actually run all — just verify frame count
    rs.cancel();

    std::filesystem::remove_all("/tmp/spectra_test_highfps");
}

TEST(RecordingSessionEdgeCases, NonZeroStartTime)
{
    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = "/tmp/spectra_test_offset";
    cfg.format      = RecordingFormat::PNG_Sequence;
    cfg.width       = 4;
    cfg.height      = 4;
    cfg.fps         = 10.0f;
    cfg.start_time  = 5.0f;
    cfg.end_time    = 6.0f;

    ASSERT_TRUE(rs.begin(cfg, fill_solid_color));
    EXPECT_EQ(rs.total_frames(), 10u);
    EXPECT_NEAR(rs.frame_time(0), 5.0f, 0.001f);
    EXPECT_NEAR(rs.frame_time(5), 5.5f, 0.001f);

    rs.cancel();
    std::filesystem::remove_all("/tmp/spectra_test_offset");
}

TEST(RecordingSessionGifQA, MultiFrameGlobalPaletteAndLzwHeader)
{
    const std::string gif_path = "/tmp/spectra_test_gif_qa.gif";
    std::filesystem::remove(gif_path);

    RecordingSession rs;
    RecordingConfig  cfg;
    cfg.output_path = gif_path;
    cfg.format      = RecordingFormat::GIF;
    cfg.width       = 16;
    cfg.height      = 16;
    cfg.fps         = 10.0f;
    cfg.start_time  = 0.0f;
    cfg.end_time    = 0.3f;   // 3 frames
    cfg.gif_dither  = true;

    // Frame 0 has red+blue; Frame 1 is solid blue; Frame 2 is solid red.
    auto render = [](uint32_t frame_idx, float /*t*/, uint8_t* rgba, uint32_t w, uint32_t h) -> bool
    {
        for (uint32_t i = 0; i < w * h; ++i)
        {
            const bool red  = (frame_idx == 0) ? (i < (w * h) / 2) : (frame_idx == 2);
            rgba[i * 4 + 0] = red ? 240 : 20;
            rgba[i * 4 + 1] = 20;
            rgba[i * 4 + 2] = red ? 20 : 240;
            rgba[i * 4 + 3] = 255;
        }
        return true;
    };

    ASSERT_TRUE(rs.begin(cfg, render));
    ASSERT_TRUE(rs.run_all());
    ASSERT_TRUE(std::filesystem::exists(gif_path));

    // Verify valid GIF89a header & trailer and reasonable compressed size
    std::vector<uint8_t> bytes;
    {
        std::ifstream ifs(gif_path, std::ios::binary);
        ASSERT_TRUE(ifs.good());
        bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    ASSERT_GT(bytes.size(), 32u);
    EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 6), "GIF89a");
    EXPECT_EQ(bytes.back(), 0x3Bu);

    std::error_code ec;
    std::filesystem::remove(gif_path, ec);
}
