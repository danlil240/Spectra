// Export options dialog back end (ui/app/offscreen_export): a copy of a figure
// is rendered with a headless App at the dialog's size / style / transparency,
// to PNG, SVG, PDF and HTML, plus the preview image.  Needs a Vulkan device
// (lavapipe in CI), so this test carries the "gpu" label.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "computed_curves.hpp"
#include "core/data_binding.hpp"
#include "env_guard.hpp"
#include "render/backend.hpp"
#include "stb_image.h"
#include "table_file_makers.hpp"
#include "ulog_builder.hpp"
#include "ui/app/export_layout.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/app/offscreen_export.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/data/axis_link_state.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/settings/export_settings.hpp"
#include "ui/workspace/binding_resolver.hpp"
#include "ui/workspace/figure_copy.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/layout.hpp"
#include "ui/workspace/workspace.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

using namespace spectra;
namespace fs = std::filesystem;
using ui::settings::ExportFormat;

namespace
{

class OffscreenExportGpu : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path()
               / ("spectra_offscreen_export_"
                  + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
        fs::create_directories(dir_);

        static const std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
        static const std::vector<float> y{0.0f, 2.0f, 1.0f, 3.0f, 2.5f};
        auto&                           ax = fig_.subplot(1, 1, 1);
        ax.line(x, y).label("data");
        ax.title("Offscreen");

        copy_.emplace(fig_);
        job_.figure             = &*copy_;
        job_.app_theme          = "dark";
        job_.size.layout_width  = 400;
        job_.size.layout_height = 300;
        job_.size.pixel_width   = 800;
        job_.size.pixel_height  = 600;
        job_.size.pixel_scale   = 2.0f;
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    static std::string read_all(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    }

    fs::path                  dir_;
    Figure                    fig_;
    std::optional<FigureCopy> copy_;
    OffscreenExportJob        job_;
};

TEST_F(OffscreenExportGpu, PngHasTheScaledSizeAndATransparentBackground)
{
    job_.format      = ExportFormat::Png;
    job_.out_path    = (dir_ / "out.png").string();
    job_.transparent = true;
    std::string error;
    ASSERT_TRUE(run_offscreen_export(job_, &error)) << error;

    int      w = 0, h = 0, n = 0;
    uint8_t* px = stbi_load(job_.out_path.c_str(), &w, &h, &n, 4);
    ASSERT_NE(px, nullptr);
    EXPECT_EQ(w, 800);
    EXPECT_EQ(h, 600);
    // Corner: outside the plot area, so fully transparent.
    EXPECT_EQ(px[3], 0);
    // Something (axes, text, the line) is drawn opaquely.
    bool any_opaque = false;
    for (int i = 0; i < w * h && !any_opaque; ++i)
        any_opaque = px[i * 4 + 3] == 255;
    EXPECT_TRUE(any_opaque);
    stbi_image_free(px);
}

TEST_F(OffscreenExportGpu, OpaquePngKeepsTheBackground)
{
    job_.format   = ExportFormat::Png;
    job_.out_path = (dir_ / "opaque.png").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    int      w = 0, h = 0, n = 0;
    uint8_t* px = stbi_load(job_.out_path.c_str(), &w, &h, &n, 4);
    ASSERT_NE(px, nullptr);
    EXPECT_EQ(px[3], 255);
    stbi_image_free(px);
}

TEST_F(OffscreenExportGpu, SvgAndPdfHonourStyleAndTransparency)
{
    job_.style       = "paper";
    job_.transparent = true;

    job_.format   = ExportFormat::Svg;
    job_.out_path = (dir_ / "out.svg").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    const std::string svg = read_all(job_.out_path);
    EXPECT_NE(svg.find("<svg"), std::string::npos);
    EXPECT_NE(svg.find("width=\"400\""), std::string::npos);

    job_.format   = ExportFormat::Pdf;
    job_.out_path = (dir_ / "out.pdf").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    EXPECT_EQ(read_all(job_.out_path).rfind("%PDF", 0), 0u);
}

// What the window draws over the plot: its notes and data tips.
TEST_F(OffscreenExportGpu, NotesAndDataTipsAreInTheFile)
{
    OverlaySnapshot                  overlay;
    OverlaySnapshot::AnnotationEntry note;
    note.data_x = 1.0;
    note.data_y = 2.0;
    note.text   = "costs 5$ or 6$";
    overlay.annotations.push_back(note);
    OverlaySnapshot::MarkerEntry tip;
    tip.data_x       = 3.0;
    tip.data_y       = 3.0;
    tip.series_label = "pinned";
    tip.series_index = 0;
    tip.readout      = "X: 3   Y: 3";
    overlay.markers.push_back(tip);
    tip.data_x       = 100.0;   // out of view
    tip.series_label = "unseen";
    overlay.markers.push_back(tip);
    const FigureCopy copy(fig_, &overlay);

    job_.figure   = &copy;
    job_.format   = ExportFormat::Svg;
    job_.out_path = (dir_ / "notes.svg").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    const std::string svg = read_all(job_.out_path);
    EXPECT_NE(svg.find("costs 5$ or 6$"), std::string::npos);
    EXPECT_NE(svg.find(">pinned<"), std::string::npos);
    EXPECT_NE(svg.find("X: 3 "), std::string::npos);
    EXPECT_EQ(svg.find("unseen"), std::string::npos);

    job_.notes    = false;
    job_.out_path = (dir_ / "plain.svg").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    const std::string plain = read_all(job_.out_path);
    EXPECT_EQ(plain.find("costs"), std::string::npos);
    EXPECT_EQ(plain.find("pinned"), std::string::npos);
}

// The page draws them itself, at their points, and moves linked plots together.
TEST_F(OffscreenExportGpu, AnHtmlPageHasTheNotesTheDataTipsAndTheLinks)
{
    fig_.subplot(2, 1, 1).twinx().line(std::vector<float>{0.0f, 4.0f}, std::vector<float>{5, 6});
    fig_.subplot(2, 1, 2).line(std::vector<float>{0.0f, 4.0f}, std::vector<float>{1, 2});
    OverlaySnapshot                  overlay;
    OverlaySnapshot::AnnotationEntry note;
    note.data_x = 1.0;
    note.data_y = 2.0;
    note.text   = "first\nsecond </script>";
    overlay.annotations.push_back(note);
    OverlaySnapshot::MarkerEntry tip;
    tip.data_x       = 3.0;
    tip.data_y       = 5.5;
    tip.series_label = "right one";
    // The curves of the right axis count after those of the left one.
    tip.series_index = static_cast<int>(fig_.axes()[0]->series().size());
    tip.readout      = "X: 3\nY: 5.5";
    overlay.markers.push_back(tip);
    overlay.linked_x.push_back({0, 1});
    const FigureCopy copy(fig_, &overlay);

    job_.figure   = &copy;
    job_.format   = ExportFormat::Html;
    job_.out_path = (dir_ / "notes.html").string();
    std::string error;
    ASSERT_TRUE(run_offscreen_export(job_, &error)) << error;
    const std::string page = read_all(job_.out_path);
    EXPECT_EQ(page.rfind("<!DOCTYPE html>", 0), 0u);
    EXPECT_NE(page.find("\"first\",\"second \\u003c/script\\u003e\""), std::string::npos);
    EXPECT_EQ(page.find("second </script>"), std::string::npos);
    EXPECT_NE(page.find("\"right one\",\"X: 3\",\"Y: 5.5\""), std::string::npos);
    EXPECT_NE(page.find("\"right\":1"), std::string::npos);
    // The second plot follows the x axis of the first one.
    EXPECT_NE(page.find("\"slot\":1,\"xg\":0"), std::string::npos);

    job_.notes    = false;
    job_.out_path = (dir_ / "plain.html").string();
    ASSERT_TRUE(run_offscreen_export(job_, &error)) << error;
    EXPECT_EQ(read_all(job_.out_path).find("right one"), std::string::npos);
}

// The window keeps a track to scale (ui/data/xy_plot.hpp), a file has another shape than it.
TEST_F(OffscreenExportGpu, ATrackIsToScaleInThePictureToo)
{
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    LineSeries& track =
        ax.line(std::vector<double>{0, 10, 10, 0, 0}, std::vector<double>{0, 0, 10, 10, 0});
    track.color(Color{1.0f, 0.0f, 0.0f, 1.0f});
    track.set_data_binding("ulog://pos.x?x=pos.y");
    ax.auto_fit();
    const FigureCopy copy(fig);
    job_.figure   = &copy;
    job_.format   = ExportFormat::Png;
    job_.out_path = (dir_ / "track.png").string();
    std::string error;
    ASSERT_TRUE(run_offscreen_export(job_, &error)) << error;

    int      w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load(job_.out_path.c_str(), &w, &h, &n, 4);
    ASSERT_NE(px, nullptr);
    int left = w, right = 0, top = h, bottom = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const stbi_uc* p = px + 4 * (static_cast<size_t>(y) * w + x);
            if (p[0] < 200 || p[1] > 60 || p[2] > 60)
                continue;
            left   = std::min(left, x);
            right  = std::max(right, x);
            top    = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    stbi_image_free(px);
    ASSERT_GT(right - left, 200);
    EXPECT_NEAR(right - left, bottom - top, 4);
}

TEST_F(OffscreenExportGpu, UnknownStyleFails)
{
    job_.style    = "comic-sans";
    job_.out_path = (dir_ / "bad.png").string();
    std::string error;
    EXPECT_FALSE(run_offscreen_export(job_, &error));
    EXPECT_NE(error.find("comic-sans"), std::string::npos);
}

TEST_F(OffscreenExportGpu, PreviewOnAWorkerThreadFitsTheBox)
{
    PreviewImage img;
    std::thread  worker([&] { img = render_offscreen_preview(job_, 200, 200); });
    worker.join();
    ASSERT_FALSE(img.rgba.empty());
    // 400 x 300 layout shrunk to fit 200 x 200.
    EXPECT_EQ(img.width, 200u);
    EXPECT_EQ(img.height, 150u);
}

// The window's export, a copy from the Export dialog and its preview each have
// a thread of their own.
TEST_F(OffscreenExportGpu, ExportsFromTwoThreadsAtOnceComeOutRight)
{
    constexpr int      ROUNDS = 4;
    OffscreenExportJob jobs[2]{job_, job_};
    jobs[0].app_theme         = "light";
    jobs[1].size.pixel_width  = 400;
    jobs[1].size.pixel_height = 300;
    std::string alone[2];
    for (int i = 0; i < 2; ++i)
    {
        jobs[i].out_path = (dir_ / ("alone" + std::to_string(i) + ".png")).string();
        ASSERT_TRUE(run_offscreen_export(jobs[i]));
        alone[i] = read_all(jobs[i].out_path);
    }
    ASSERT_NE(alone[0], alone[1]);

    std::string together[2][ROUNDS];
    const auto  render = [&](int i)
    {
        OffscreenExportJob job = jobs[i];
        job.out_path           = (dir_ / ("together" + std::to_string(i) + ".png")).string();
        for (std::string& png : together[i])
            if (run_offscreen_export(job))
                png = read_all(job.out_path);
    };
    std::thread first(render, 0);
    std::thread second(render, 1);
    first.join();
    second.join();
    for (int i = 0; i < 2; ++i)
        for (const std::string& png : together[i])
            EXPECT_TRUE(png == alone[i]) << "job " << i;
}

#ifdef SPECTRA_USE_IMGUI
// The window builds its UI while a worker renders: its scaled style stays.
TEST_F(OffscreenExportGpu, AnExportLeavesTheStyleOfTheWindowAlone)
{
    ImGui::CreateContext();
    ImGui::GetStyle().ScaleAllSizes(1.5f);
    ImGui::GetStyle().Colors[ImGuiCol_Text] = ImVec4(0.1f, 0.2f, 0.3f, 1.0f);
    const float padding                     = ImGui::GetStyle().WindowPadding.x;
    job_.out_path                           = (dir_ / "style.png").string();
    bool        ok                          = false;
    std::thread worker([&] { ok = run_offscreen_export(job_); });
    worker.join();
    EXPECT_TRUE(ok);
    EXPECT_EQ(ImGui::GetStyle().WindowPadding.x, padding);
    EXPECT_EQ(ImGui::GetStyle().Colors[ImGuiCol_Text].x, 0.1f);
    ImGui::DestroyContext();
}
#endif

#ifndef _WIN32
// A program with its own loop has no handler for Ctrl+C: an image that is being
// rendered must not swallow it.
TEST_F(OffscreenExportGpu, AnExportDoesNotTakeCtrlC)
{
    job_.out_path = (dir_ / "signal.png").string();
    std::atomic<bool> done{false};
    std::thread       worker(
        [&]
        {
            run_offscreen_export(job_);
            done = true;
        });
    bool taken = false;
    while (!done)
    {
        struct sigaction now
        {
        };
        sigaction(SIGINT, nullptr, &now);
        taken = taken || now.sa_handler != SIG_DFL;
    }
    worker.join();
    EXPECT_FALSE(taken);
}
#endif

// Texts used to be drawn after every box, so they showed through all of them.
TEST_F(OffscreenExportGpu, BoxesAndTheLegendCoverTheTextsUnderThem)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    const auto count = [this](const std::string& name, auto&& is)
    {
        int            w = 0, h = 0, n = 0, found = 0;
        unsigned char* px = stbi_load((dir_ / name).string().c_str(), &w, &h, &n, 4);
        EXPECT_NE(px, nullptr) << name;
        for (int i = 0; px && i < w * h; ++i)
            found += is(px[4 * i], px[4 * i + 1], px[4 * i + 2]) ? 1 : 0;
        stbi_image_free(px);
        return found;
    };
    const auto red  = [](int r, int g, int b) { return r > 150 && g < 100 && b < 100; };
    const auto blue = [](int r, int g, int b) { return b > 150 && r < 100 && g < 100; };

    TextAnnotation::Box white;
    white.fill      = colors::white;
    const auto plot = [&](bool covered) -> Figure&
    {
        auto& fig = app.figure({.width = 400, .height = 300});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f})
            .label("a long name in the legend")
            .color(colors::black);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        fig.legend().position = LegendPosition::TopLeft;
        fig.legend().visible  = covered;
        fig.legend().bg_color = colors::white;
        ax.text(0.1f, 0.83f, "under").color(colors::red).font_size(10.0f);
        ax.text(0.5f, 0.3f, "under").color(colors::red).font_size(10.0f);
        ax.text(0.5f, 0.3f, "over it")
            .color(colors::blue)
            .font_size(20.0f)
            .bbox(white)
            .visible(covered);
        return fig;
    };
    ASSERT_TRUE(plot(false).save_png((dir_ / "bare.png").string()));
    ASSERT_TRUE(plot(true).save_png((dir_ / "covered.png").string()));
    app.run();
    EXPECT_GT(count("bare.png", red), 20);
    EXPECT_EQ(count("covered.png", red), 0);
    EXPECT_GT(count("covered.png", blue), 20);
}

// Letters used to be enlarged from bitmaps for the size on screen.
TEST_F(OffscreenExportGpu, TextOfALargePictureHasSharpEdges)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    for (const float size : {13.0f, 18.0f, 36.0f})
    {
        SCOPED_TRACE("size " + std::to_string(size));
        auto& fig = app.figure({.width = 400, .height = 200});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        ax.grid(false);
        ax.text(0.2f, 0.4f, "HHHHH").color(colors::red).font_size(size);
        ExportOptions options;
        options.width  = 1600;
        options.height = 800;
        ASSERT_TRUE(fig.save_png((dir_ / "text.png").string(), options));
        app.run();

        int            w = 0, h = 0, n = 0;
        unsigned char* px = stbi_load((dir_ / "text.png").string().c_str(), &w, &h, &n, 4);
        ASSERT_NE(px, nullptr);
        ASSERT_EQ(w, 1600);
        // Pixels between 10 % and 90 % of the colour, for each side of a stem.
        int partly = 0, sides = 0;
        for (int y = 0; y < h; ++y)
        {
            const auto red = [&](int x)
            { return px[4 * (y * w + x)] - px[4 * (y * w + x) + 1] - 10; };
            for (int x = 1; x < w; ++x)
            {
                partly += red(x) > 25 && red(x) < 220 ? 1 : 0;
                sides += (red(x - 1) < 120) != (red(x) < 120) ? 1 : 0;
            }
        }
        stbi_image_free(px);
        ASSERT_GT(sides, 100);
        EXPECT_LT(static_cast<double>(partly) / sides, 1.5);
    }
}

// The room for letters of other sizes is used again: a program that writes many
// sizes gets the same picture as one that writes only the last one.
TEST_F(OffscreenExportGpu, ManyPictureSizesLeaveSharpTextForTheNextOne)
{
    const std::string letters = "abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789";
    const auto        write   = [&](App& app, uint32_t scale, const std::string& name)
    {
        auto& fig = app.figure({.width = 300, .height = 50});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        ax.text(0.0f, 0.2f, letters).font_size(13.0f);
        ax.text(0.0f, 0.5f, letters).font_size(18.0f);
        ax.text(0.0f, 0.8f, letters).font_size(24.0f);
        // Not in the font of the program: comes from the system, if at all.
        ax.text(0.7f, 0.8f, "\xE6\xB8\xA9\xE5\xBA\xA6");
        ExportOptions options;
        options.width  = 300 * scale;
        options.height = 50 * scale;
        EXPECT_TRUE(fig.save_png((dir_ / name).string(), options));
        app.run();
    };
    AppConfig cfg;
    cfg.headless = true;
    {
        App app(cfg);
        if (!app.ok())
            GTEST_SKIP() << "no Vulkan device";
        write(app, 4, "alone.png");
    }
    App app(cfg);
    ASSERT_TRUE(app.ok());
    for (uint32_t scale = 5; scale < 10; ++scale)
        write(app, scale, "size" + std::to_string(scale) + ".png");
    write(app, 4, "again.png");   // makes room
    write(app, 4, "last.png");
    int            w = 0, h = 0, n = 0;
    unsigned char* a = stbi_load((dir_ / "alone.png").string().c_str(), &w, &h, &n, 4);
    unsigned char* b = stbi_load((dir_ / "last.png").string().c_str(), &w, &h, &n, 4);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    int most = 0;
    for (int i = 0; i < 4 * w * h; ++i)
        most = std::max(most, std::abs(a[i] - b[i]));
    stbi_image_free(a);
    stbi_image_free(b);
    EXPECT_LE(most, 16);   // the letters are at other places in the texture
}

#ifdef SPECTRA_USE_FFMPEG
// It ended the program with an exception, or left an empty file behind.
TEST_F(OffscreenExportGpu, ARecordingThatCannotStartIsReportedAfterTheRun)
{
    AppConfig cfg;
    cfg.headless = true;
    std::ofstream(dir_ / "file") << "not a folder";
    for (const char* name : {"file/video.mp4", "video", "video.txt"})
    {
        SCOPED_TRACE(name);
        App app(cfg);
        if (!app.ok())
            GTEST_SKIP() << "no Vulkan device";
        auto& fig = app.figure({.width = 200, .height = 200});
        fig.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
        ASSERT_TRUE(fig.save_png((dir_ / "beside.png").string()));
        int frames = 0;
        fig.animate()
            .fps(20.0f)
            .duration(1.0f)
            .on_frame([&](Frame&) { ++frames; })
            .record((dir_ / name).string());
        EXPECT_FALSE(app.recording_failed());
        app.run();
        EXPECT_TRUE(app.recording_failed());
        EXPECT_LE(frames, 1);
        EXPECT_FALSE(fs::exists(dir_ / "video"));
        EXPECT_TRUE(fs::remove(dir_ / "beside.png"));
    }
}

// A window follows its display then; a file has none.
TEST_F(OffscreenExportGpu, ARecordingWithoutARateHas60FramesPerSecond)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    auto& fig = app.figure({.width = 200, .height = 200});
    fig.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    int frames = 0;
    fig.animate()
        .duration(0.5f)
        .on_frame([&](Frame&) { ++frames; })
        .record((dir_ / "video.mp4").string());
    app.run();
    if (app.recording_failed())
        GTEST_SKIP() << "no ffmpeg";
    EXPECT_NEAR(frames, 30, 1);
    EXPECT_GT(fs::file_size(dir_ / "video.mp4"), 0u);
}
#endif

// A picture with more pixels shows the same figure: lines were thinner in it, and
// markers kept an edge as wide as on screen.
TEST_F(OffscreenExportGpu, LinesAndMarkersLookTheSameAtEveryPictureSize)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    for (const uint32_t scale : {1u, 2u, 4u})
    {
        SCOPED_TRACE("scale " + std::to_string(scale));
        auto& fig = app.figure({.width = 200, .height = 200});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        ax.grid(false);
        ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.75f, 0.75f})
            .width(2.0f)
            .color(colors::red);
        ax.scatter(std::vector<float>{0.5f}, std::vector<float>{0.25f})
            .marker_style(MarkerStyle::FilledSquare)
            .size(30.0f)
            .color(colors::red);
        ExportOptions options;
        options.width  = 200 * scale;
        options.height = 200 * scale;
        ASSERT_TRUE(fig.save_png((dir_ / "scale.png").string(), options));
        app.run();
        const Rect vp = ax.viewport();

        int            w = 0, h = 0, n = 0;
        unsigned char* px = stbi_load((dir_ / "scale.png").string().c_str(), &w, &h, &n, 4);
        ASSERT_NE(px, nullptr);
        const auto red = [&](int x, int y)
        {
            const unsigned char* p = &px[4 * (y * w + x)];
            return std::clamp((p[0] - 12.0) / (255.0 - 12.0), 0.0, 1.0);
        };
        const int middle = static_cast<int>((vp.x + 0.5f * vp.w) * static_cast<float>(scale));
        const int half   = static_cast<int>((vp.y + 0.5f * vp.h) * static_cast<float>(scale));
        double    width  = 0.0;
        for (int y = static_cast<int>(vp.y + 5.0f) * static_cast<int>(scale); y < half; ++y)
            width += red(middle, y);
        EXPECT_NEAR(width / scale, 3.0, 0.1);   // the line and half a pixel at each side

        const int row    = static_cast<int>((vp.y + 0.75f * vp.h) * static_cast<float>(scale));
        int       partly = 0;
        for (int x = middle - 25 * static_cast<int>(scale); x < middle; ++x)
            partly += red(x, row) > 0.05 && red(x, row) < 0.95 ? 1 : 0;
        EXPECT_LE(partly, 3);
        stbi_image_free(px);
    }
}

// It used to be written with an empty part, and reported as saved.
TEST_F(OffscreenExportGpu, APictureLargerThanTheGpuDrawsIsNotWritten)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    const uint32_t too_wide = app.backend()->max_offscreen_edge() + 8;
    ASSERT_GT(too_wide, 4000u);
    ASSERT_LT(too_wide, 1000000u);

    ExportOptions wide;
    wide.width  = too_wide;
    wide.height = 32;
    ExportOptions normal;
    normal.width  = 300;
    normal.height = 200;
    auto& fig     = app.figure({.width = 300, .height = 200});
    fig.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    EXPECT_TRUE(fig.save_png((dir_ / "wide.png").string(), wide));
    EXPECT_TRUE(fig.save_png((dir_ / "normal.png").string(), normal));
    // A page has no such limit.
    auto& page = app.figure({.width = too_wide, .height = 32});
    page.subplot(1, 1, 1);
    EXPECT_TRUE(page.save_svg((dir_ / "page.svg").string()));
    app.run();
    EXPECT_FALSE(fs::exists(dir_ / "wide.png"));
    EXPECT_TRUE(fs::exists(dir_ / "normal.png"));
    EXPECT_NE(read_all(dir_ / "page.svg").find("width=\"" + std::to_string(too_wide)),
              std::string::npos);

    job_.size.pixel_width = too_wide;
    job_.out_path         = (dir_ / "dialog.png").string();
    std::string error;
    EXPECT_FALSE(run_offscreen_export(job_, &error));
    EXPECT_NE(error.find(std::to_string(too_wide - 8) + " px"), std::string::npos) << error;
}

// ─── spectra --layout dash.spectra --export report.pdf ──────────────────────

class LayoutExport : public OffscreenExportGpu
{
   protected:
    void SetUp() override
    {
        OffscreenExportGpu::SetUp();
        config_.set((dir_ / "config").string());
        write("run.csv", "t,speed,height\n0,1,5\n1,2,6\n2,3,7\n");
        save_layout({"csv://run.csv?x=t#speed", "csv://run.csv?x=t#height"});
    }

    void write(const std::string& name, const std::string& text)
    {
        std::ofstream(dir_ / name) << text;
    }

    // One figure per binding.
    void save_layout(const std::vector<std::string>& bindings, bool one_figure = true)
    {
        std::vector<std::unique_ptr<Figure>> figures;
        for (const std::string& uri : bindings)
        {
            if (figures.empty() || !one_figure)
                figures.push_back(
                    std::make_unique<Figure>(FigureConfig{.width = 400, .height = 300}));
            figures.back()
                ->subplot(1, 1, 1)
                .line()
                .label(uri.substr(uri.find('#') + 1))
                .set_data_binding(uri);
        }
        std::vector<Figure*> all;
        for (const auto& f : figures)
            all.push_back(f.get());
        WorkspaceData data = Workspace::capture(all, 0, "night", true, 300.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    }

    std::string path(const std::string& name) const { return (dir_ / name).string(); }

    // The exit code of: spectra --layout dash.spectra ARGS.  Names of files in
    // the test's folder are those that start with "@".
    int run(std::vector<std::string> args)
    {
        args.insert(args.begin(), {"spectra", "--layout", "@dash.spectra"});
        std::vector<const char*> argv;
        for (std::string& a : args)
        {
            if (a.starts_with("@"))
                a = path(a.substr(1));
            argv.push_back(a.c_str());
        }
        const LaunchArgs parsed = parse_launch_args(static_cast<int>(argv.size()), argv.data());
        EXPECT_EQ(parsed.error, "");
        std::ostringstream out, err;
        const int          code = export_layout(parsed, out, err, addons_);
        out_                    = out.str();
        err_                    = err.str();
        return code;
    }

    // Files in the folder besides the inputs.
    std::vector<std::string> written() const
    {
        std::vector<std::string> names;
        for (const auto& entry : fs::directory_iterator(dir_))
        {
            const std::string name = entry.path().filename().string();
            if (name != "config" && !name.ends_with(".csv") && !name.ends_with(".spectra"))
                names.push_back(name);
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    test::EnvGuard config_{"SPECTRA_CONFIG_DIR"};
    std::string    out_, err_;
    LogFieldsFn    addons_;
};

TEST_F(LayoutExport, WritesEveryFormatWithTheDataOfTheLayout)
{
    ASSERT_EQ(run({"--export",
                   "@a.png",
                   "--export",
                   "@a.svg",
                   "--export",
                   "@a.pdf",
                   "--export",
                   "@a.html"}),
              0)
        << err_;
    EXPECT_EQ(err_, "");
    EXPECT_EQ(written(), (std::vector<std::string>{"a.html", "a.pdf", "a.png", "a.svg"}));
    EXPECT_EQ(
        out_,
        path("a.png") + "\n" + path("a.svg") + "\n" + path("a.pdf") + "\n" + path("a.html") + "\n");
    int w = 0, h = 0, n = 0;
    ASSERT_EQ(stbi_info(path("a.png").c_str(), &w, &h, &n), 1);
    EXPECT_EQ(w, 400);
    EXPECT_EQ(h, 300);
    EXPECT_EQ(read_all(dir_ / "a.pdf").rfind("%PDF", 0), 0u);
    const std::string svg = read_all(dir_ / "a.svg");
    EXPECT_NE(svg.find("speed"), std::string::npos);
    EXPECT_EQ(svg.find("unresolved"), std::string::npos);
    EXPECT_NE(read_all(dir_ / "a.html").find("\"height\""), std::string::npos);
}

TEST_F(LayoutExport, AFileTakesThePlaceOfTheOneInTheLayout)
{
    ASSERT_EQ(run({"--export", "@old.svg"}), 0) << err_;
    fs::create_directories(dir_ / "new");
    write("new/today.csv", "t,speed,height\n0,3,5\n1,2,6\n2,1,7\n");
    ASSERT_EQ(run({"--export", "@new.svg", "@new/today.csv"}), 0) << err_;
    EXPECT_NE(read_all(dir_ / "old.svg"), read_all(dir_ / "new.svg"));
    // The layout's own file is not needed then.
    fs::remove(dir_ / "run.csv");
    ASSERT_EQ(run({"--export", "@alone.svg", "@new/today.csv"}), 0) << err_;
    EXPECT_EQ(read_all(dir_ / "alone.svg"), read_all(dir_ / "new.svg"));
}

// A workbook and an array file do as well as a CSV file with the same numbers.
TEST_F(LayoutExport, OtherTablesTakeThePlaceToo)
{
    write("today.csv", "t,speed,height\n0,3,5\n1,2,6\n2,1,7\n");
    ASSERT_EQ(run({"--export", "@csv.svg", "@today.csv"}), 0) << err_;

    std::string sheet = "<row>";
    for (const char* name : {"t", "speed", "height"})
        sheet += std::string("<c t=\"inlineStr\"><is><t>") + name + "</t></is></c>";
    sheet += "</row>";
    for (const auto& row : {std::array{0, 3, 5}, std::array{1, 2, 6}, std::array{2, 1, 7}})
    {
        sheet += "<row>";
        for (const int v : row)
            sheet += "<c><v>" + std::to_string(v) + "</v></c>";
        sheet += "</row>";
    }
    const auto save = [&](const std::string& name, const std::string& bytes)
    { std::ofstream(dir_ / name, std::ios::binary) << bytes; };
    save("today.xlsx", test::xlsx({{"Run 7", sheet}}));
    ASSERT_EQ(run({"--export", "@xlsx.svg", "@today.xlsx"}), 0) << err_;
    EXPECT_EQ(err_, "");
    EXPECT_EQ(read_all(dir_ / "xlsx.svg"), read_all(dir_ / "csv.svg"));

    const auto column = [](std::vector<double> v)
    { return test::npy("'<f8'", "(3,)", test::bytes_of<double>(v)); };
    save("today.npz",
         test::zip({{"t.npy", column({0, 1, 2})},
                    {"speed.npy", column({3, 2, 1})},
                    {"height.npy", column({5, 6, 7})}}));
    ASSERT_EQ(run({"--export", "@npz.svg", "@today.npz"}), 0) << err_;
    EXPECT_EQ(read_all(dir_ / "npz.svg"), read_all(dir_ / "csv.svg"));
}

TEST_F(LayoutExport, StripsOfStatesComeBackWithTheirWords)
{
    write("run.csv", "t,mode\n0,idle\n1,idle\n2,climb\n3,climb\n");
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1).states().label("mode").set_data_binding("csv://run.csv?x=t#mode");
    WorkspaceData data = Workspace::capture({&fig}, 0, "night", true, 300.0f, false);
    Workspace::make_layout(data);
    ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    ASSERT_EQ(run({"--export", "@a.html", "--export", "@a.svg"}), 0) << err_;
    EXPECT_EQ(err_, "");
    EXPECT_NE(read_all(dir_ / "a.html").find("\"climb\""), std::string::npos);
    EXPECT_NE(read_all(dir_ / "a.svg").find("climb"), std::string::npos);
}

// A layout of one log does not name it in its bindings, one of several logs does.
TEST_F(LayoutExport, LogsAreReadToo)
{
    const auto fly =
        [&](const std::string& name, const std::vector<std::string>& fields, float first)
    {
        ULogBuilder b;
        std::string format = "gps:uint64_t timestamp;";
        for (const std::string& f : fields)
            format += "float " + f + ";";
        b.add_format(format);
        b.add_subscription(0, 1, "gps");
        for (size_t i = 0; i < 4; ++i)
        {
            const std::vector<float> v(fields.size(), first + static_cast<float>(i));
            b.add_data(1,
                       1'000'000 * (i + 1),
                       reinterpret_cast<const uint8_t*>(v.data()),
                       v.size() * sizeof(float));
        }
        b.write_to_file(path(name));
    };
    fly("flight.ulg", {"alt", "speed"}, 10.0f);
    fly("today.ulg", {"alt", "speed"}, 500.0f);
    fly("other.ulg", {"alt"}, 0.0f);
    const auto save = [&](const std::vector<std::string>& bindings, const std::string& shifted = "")
    {
        Figure fig({.width = 400, .height = 300});
        for (const std::string& uri : bindings)
        {
            LineSeries& line = fig.subplot(1, 1, 1).line();
            line.label("curve").set_data_binding(uri);
            line.time_shift(!shifted.empty() && uri.find(shifted) != std::string::npos ? 1.5 : 0.0);
        }
        WorkspaceData data = Workspace::capture({&fig}, 0, "night", true, 300.0f, false);
        Workspace::make_layout(data);
        std::vector<std::string> logs;
        for (const auto& series : data.figures[0].series)
            if (const auto b = parse_data_binding(series.binding);
                b && !b->file.empty() && b->scheme != BindingScheme::Csv)
                logs.push_back(b->file);
        Workspace::set_layout_logs(data, logs, path("dash.spectra"));
        keep_log_files(data, path("dash.spectra"));
        ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    };
    const auto of = [&](const std::string& field, const std::string& file)
    { return "ulog://gps." + field + "?file=" + ui::logs::log_source(path(file)); };
    const auto refused = [&](std::vector<std::string> args, const std::string& why)
    {
        args.insert(args.begin(), {"--export", "@no.svg"});
        EXPECT_EQ(run(args), 1) << why;
        EXPECT_NE(err_.find(why), std::string::npos) << err_;
        EXPECT_FALSE(fs::exists(dir_ / "no.svg"));
    };

    save({of("alt", "flight.ulg"), of("speed", "flight.ulg")});
    ASSERT_EQ(run({"--export", "@own.svg"}), 0) << err_;
    EXPECT_EQ(err_, "");
    EXPECT_NE(read_all(dir_ / "own.svg").find(">11<"), std::string::npos);
    ASSERT_EQ(run({"--export", "@today.svg", "@today.ulg"}), 0) << err_;
    EXPECT_EQ(err_, "");
    EXPECT_NE(read_all(dir_ / "today.svg").find(">501<"), std::string::npos);
    EXPECT_EQ(read_all(dir_ / "today.svg").find(">11<"), std::string::npos);
    refused({"@other.ulg"}, "no gps.speed in other.ulg (curve)");
    refused({"@today.ulg", "@other.ulg"}, "other.ulg: the layout has no ULog left");
    refused({"@run.csv"}, "run.csv has none of the columns");
    refused({"-"}, "standard input");

    // Two logs, one of them moved in time, and a CSV file.
    save({of("alt", "flight.ulg"), of("alt", "other.ulg"), "csv://run.csv?x=t#speed"}, "other");
    ASSERT_EQ(run({"--export", "@two.svg"}), 0) << err_;
    EXPECT_EQ(err_, "");
    ASSERT_EQ(run({"--export", "@two.svg", "@flight.ulg", "@today.ulg"}), 0) << err_;
    EXPECT_NE(err_.find("today.ulg is drawn without the time shift of other.ulg\n"),
              std::string::npos)
        << err_;
    fs::remove(dir_ / "flight.ulg");
    refused({}, "flight.ulg");
    EXPECT_NE(err_.find("not found"), std::string::npos) << err_;

    save({"ulog://gps.alt"});
    refused({}, "does not say which ULog");
    ASSERT_EQ(run({"--export", "@a.svg", "@today.ulg"}), 0) << err_;

    // A figure that was saved with its data.
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1)
        .line(std::vector<float>{0, 1}, std::vector<float>{7, 8})
        .label("alt")
        .time_shift(2.0)
        .set_data_binding(of("alt", "flight.ulg"));
    fig.axes()[0]
        ->line(std::vector<float>{0, 1}, std::vector<float>{7, 8})
        .label("speed")
        .set_data_binding("csv://run.csv?x=t#speed");
    fig.axes()[0]->auto_fit();
    ASSERT_TRUE(FigureSerializer::save(path("dash.spectra"), fig));
    ASSERT_EQ(run({"--export", "@saved.svg", "@today.ulg"}), 0) << err_;
    EXPECT_NE(err_.find("saved with: speed;"), std::string::npos) << err_;
    EXPECT_NE(err_.find("without the time shift of flight.ulg (+2.00)"), std::string::npos) << err_;
    EXPECT_NE(read_all(dir_ / "saved.svg").find(">400<"), std::string::npos);
    refused({"@run.csv", "@other.ulg", "@today.ulg"}, "today.ulg: the layout has no ULog left");
}

// "climb" is not in the log: the add-on computes it from what is.
TEST_F(LayoutExport, WhatAnAddonComputesFromALogIsThere)
{
    ULogBuilder b;
    b.add_format("gps:uint64_t timestamp;float alt;");
    b.add_subscription(0, 1, "gps");
    for (size_t i = 0; i < 4; ++i)
    {
        const float alt = 10.0f + static_cast<float>(i);
        b.add_data(1, 1'000'000 * (i + 1), reinterpret_cast<const uint8_t*>(&alt), sizeof alt);
    }
    b.write_to_file(path("flight.ulg"));
    b.write_to_file(path("today.ulg"));

    struct Addon : UlogBindingProvider
    {
        BindingResult bind_ulog(const std::string&, const std::string& field, Series& s) override
        {
            if (field != "climb")
                return {BindingStatus::Unresolved, "not a field of the add-on"};
            dynamic_cast<LineSeries&>(s)
                .set_x(std::vector<double>{1.0, 4.0})
                .set_y(std::vector<double>{700.0, 703.0});
            return {BindingStatus::Bound, ""};
        }
    };
    std::vector<std::string> asked;
    addons_ = [&asked](const ui::logs::LogBrowserPanel& logs)
    {
        for (const auto& log : logs.files())
            asked.push_back(log.name);
        return std::make_unique<Addon>();
    };
    const auto figure_of = [&](const std::string& field)
    {
        auto fig = std::make_unique<Figure>(FigureConfig{.width = 400, .height = 300});
        fig->subplot(1, 1, 1)
            .line(std::vector<float>{0, 1}, std::vector<float>{7, 8})
            .label("curve")
            .set_data_binding("ulog://gps." + field
                              + "?file=" + ui::logs::log_source(path("flight.ulg")));
        fig->axes()[0]->auto_fit();
        return fig;
    };
    const auto save = [&](const std::string& field)
    {
        const auto    fig  = figure_of(field);
        WorkspaceData data = Workspace::capture({fig.get()}, 0, "night", true, 300.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    };
    save("climb");
    ASSERT_EQ(run({"--export", "@climb.svg"}), 0) << err_;
    EXPECT_EQ(asked, std::vector<std::string>{"flight.ulg"});
    EXPECT_NE(read_all(dir_ / "climb.svg").find(">701<"), std::string::npos);
    save("alt");
    ASSERT_EQ(run({"--export", "@alt.svg"}), 0) << err_;
    EXPECT_NE(read_all(dir_ / "alt.svg").find(">11<"), std::string::npos);
    save("speed");
    EXPECT_EQ(run({"--export", "@no.svg"}), 1);
    EXPECT_NE(err_.find("no gps.speed in flight.ulg (curve)"), std::string::npos) << err_;

    // Saved with its data, which another log takes the place of.
    ASSERT_TRUE(FigureSerializer::save(path("dash.spectra"), *figure_of("climb")));
    ASSERT_EQ(run({"--export", "@today.svg", "@today.ulg"}), 0) << err_;
    EXPECT_EQ(asked.back(), "today.ulg");
    EXPECT_NE(read_all(dir_ / "today.svg").find(">701<"), std::string::npos);

    // No add-on is loaded for a layout of tables.
    asked.clear();
    save_layout({"csv://run.csv?x=t#speed"});
    ASSERT_EQ(run({"--export", "@table.svg"}), 0) << err_;
    EXPECT_TRUE(asked.empty());
}

TEST_F(LayoutExport, SizeResolutionAndTheme)
{
    ASSERT_EQ(
        run({"--export", "@a.png", "--export", "@a.svg", "--size", "3.5x2.5in", "--dpi", "200"}),
        0)
        << err_;
    int w = 0, h = 0, n = 0;
    ASSERT_EQ(stbi_info(path("a.png").c_str(), &w, &h, &n), 1);
    EXPECT_EQ(w, 700);
    EXPECT_EQ(h, 500);
    const std::string light = read_all(dir_ / "a.svg");
    EXPECT_NE(light.find("width=\"336\""), std::string::npos);
    ASSERT_EQ(run({"--export", "@d.svg", "--size", "3.5x2.5in", "--theme", "dark"}), 0) << err_;
    EXPECT_NE(read_all(dir_ / "d.svg"), light);
    ASSERT_EQ(run({"--export", "@b.png", "--dpi", "192"}), 0) << err_;
    ASSERT_EQ(stbi_info(path("b.png").c_str(), &w, &h, &n), 1);
    EXPECT_EQ(w, 800);
}

TEST_F(LayoutExport, SeveralFiguresAreNumbered)
{
    save_layout({"csv://run.csv?x=t#speed", "csv://run.csv?x=t#height"}, false);
    ASSERT_EQ(run({"--export", "@report.svg"}), 0) << err_;
    EXPECT_EQ(written(), (std::vector<std::string>{"report-1.svg", "report-2.svg"}));
    EXPECT_NE(read_all(dir_ / "report-2.svg").find("height"), std::string::npos);
}

// A report with a curve missing is worse than none.
TEST_F(LayoutExport, WhatIsMissingIsAnErrorAndTheOldFileStays)
{
    write("old.svg", "the last good report");
    const auto refused = [&](std::vector<std::string> args, const std::string& why)
    {
        EXPECT_NE(run(args), 0) << why;
        EXPECT_NE(err_.find(why), std::string::npos) << err_;
        EXPECT_EQ(out_, "");
        EXPECT_EQ(std::count(err_.begin(), err_.end(), '\n'), 1) << err_;
        EXPECT_EQ(written(), (std::vector<std::string>{"old.svg"})) << why;
        EXPECT_EQ(read_all(dir_ / "old.svg"), "the last good report");
    };
    refused({"--export", "@old.svg", "@nowhere.csv"}, "file not found");
    write("other.csv", "a,b\n1,2\n");
    refused({"--export", "@old.svg", "@other.csv"}, "other.csv has none of the columns");
    write("none.csv", "t,speed,height\n");
    refused({"--export", "@old.svg", "@none.csv"}, "none.csv: No data rows");
    write("part.csv", "t,speed\n1,2\n");
    refused({"--export", "@old.svg", "@part.csv"},
            "part.csv cannot take the place of run.csv: no column 'height'");
    refused({"--export", "@old.svg", "@dash.spectra"}, "only tables (CSV");
    fs::create_directories(dir_ / "config");
    write("config/photo.bin", "\x89PNG\r\n\x1a\n");
    refused({"--export", "@old.svg", "@config/photo.bin"}, "only tables (CSV");
    refused({"--export", "@old.svg", "--theme", "nice"}, "no theme 'nice' (there are ");
    refused({"--export", "@old.svg", "--export", "@none/b.svg"}, "none does not exist");
    refused({"--export", "@old.svg", "--export", "@a.png", "--size", "90x90in"}, "smaller --size");

    save_layout({"csv://run.csv?x=t#speed", "csv://run.csv?x=t#gone", "topic://imu/x"});
    refused({"--export", "@old.svg"}, "no column 'gone' in run.csv (gone)");
    EXPECT_NE(err_.find("topic"), std::string::npos) << err_;
    fs::remove(dir_ / "run.csv");
    refused({"--export", "@old.svg"}, "file run.csv not found (speed, gone)");
    write("dash.spectra", "{\"version\": 4");
    refused({"--export", "@old.svg"}, "dash.spectra: ");
    write("dash.spectra", "hello");
    refused({"--export", "@old.svg"}, "not a Spectra file");
    write("dash.spectra", "");
    refused({"--export", "@old.svg"}, "dash.spectra: ");
}

// A layout keeps no bars.  It is written all the same, and said.
TEST_F(LayoutExport, CurvesThatALayoutDoesNotBringBackAreNamed)
{
    WorkspaceData data;
    ASSERT_TRUE(Workspace::load(path("dash.spectra"), data));
    auto& bars = data.figures[0].series.emplace_back();
    bars.name  = "sales";
    bars.type  = "bar";
    ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    ASSERT_EQ(run({"--export", "@a.svg"}), 0) << err_;
    EXPECT_NE(err_.find("without sales\n"), std::string::npos) << err_;
    EXPECT_EQ(written(), (std::vector<std::string>{"a.svg"}));
}

TEST_F(LayoutExport, LinkedPlotsStayLinkedInAPage)
{
    Figure fig({.width = 400, .height = 300});
    for (int row = 1; row <= 3; ++row)
        fig.subplot(3, 1, row).line().label("speed").set_data_binding("csv://run.csv?x=t#speed");
    AxisLinkManager links;
    const auto      group = links.create_group("x", LinkAxis::X);
    links.add_to_group(group, fig.axes()[0].get());
    links.add_to_group(group, fig.axes()[2].get());
    WorkspaceData data = Workspace::capture({&fig}, 0, "night", true, 300.0f, false);
    Workspace::make_layout(data);
    data.axis_link_state = capture_axis_links(links, {&fig});
    ASSERT_TRUE(Workspace::save(path("dash.spectra"), data));
    ASSERT_EQ(run({"--export", "@a.html"}), 0) << err_;
    const std::string page = read_all(dir_ / "a.html");
    // The first and the last plot are one group, the middle one has its own.
    std::vector<std::string> groups;
    for (size_t at = page.find("\"xg\":"); at != std::string::npos;
         at        = page.find("\"xg\":", at + 1))
        groups.push_back(page.substr(at + 5, 1));
    ASSERT_EQ(groups.size(), 3u);
    EXPECT_EQ(groups[0], groups[2]);
    EXPECT_NE(groups[0], groups[1]);
}

TEST_F(LayoutExport, AFigureSavedWithItsDataWorksToo)
{
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1)
        .line(std::vector<float>{0, 1, 2}, std::vector<float>{1, 2, 3})
        .label("speed")
        .set_data_binding("csv://run.csv?x=t#speed");
    fig.axes()[0]->line(std::vector<float>{0, 2}, std::vector<float>{1, 3}).label("fit");
    UndoManager undo;
    Axes&       ax = *fig.axes_mut()[0];
    test::add_formula(fig, undo, "speed * 2", ax, *ax.series_mut()[0]);
    fig.axes()[0]
        ->line(std::vector<float>{0, 2}, std::vector<float>{2, 2})
        .set_reference_line(true);
    OverlaySnapshot                  overlay;
    OverlaySnapshot::AnnotationEntry note;
    note.data_x = 1.0;
    note.data_y = 2.0;
    note.text   = "remember this";
    overlay.annotations.push_back(note);
    for (size_t sample : {1, 2})
    {
        OverlaySnapshot::MarkerEntry tip;
        tip.data_x       = static_cast<double>(sample);
        tip.data_y       = tip.data_x + 1.0;
        tip.series_label = "speed";
        tip.point_index  = sample;
        tip.series_index = 0;
        overlay.markers.push_back(tip);
    }
    ASSERT_TRUE(FigureSerializer::save(path("dash.spectra"), fig, &overlay));
    ASSERT_EQ(run({"--export", "@a.html"}), 0) << err_;
    EXPECT_EQ(err_, "");
    const std::string old = read_all(dir_ / "a.html");
    EXPECT_NE(old.find("remember this"), std::string::npos);
    EXPECT_NE(old.find("X: 1   Y: 2"), std::string::npos);
    EXPECT_NE(old.find("X: 2   Y: 3"), std::string::npos);
    // A tip shows the value of its sample now, and goes when there is none.
    write("today.csv", "t,speed\n0,3\n1,7\n");
    ASSERT_EQ(run({"--export", "@b.html", "@today.csv"}), 0) << err_;
    EXPECT_NE(err_.find("saved with: fit\n"), std::string::npos) << err_;
    const std::string now = read_all(dir_ / "b.html");
    EXPECT_NE(now.find("remember this"), std::string::npos);
    EXPECT_NE(now.find("X: 1   Y: 7"), std::string::npos);
    EXPECT_EQ(now.find("X: 1   Y: 2"), std::string::npos);
    EXPECT_EQ(now.find("X: 2   Y: 3"), std::string::npos);
    write("today.csv", "t,height\n0,3\n");
    EXPECT_NE(run({"--export", "@c.svg", "@today.csv"}), 0);
}

// The slope at a sample of a noisy curve is that of what one sees there, as in the
// window, not that between two samples.
TEST_F(LayoutExport, ADataTipHasTheSlopeOfTheWindow)
{
    std::vector<float> x(4001), y(4001);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = 2.0f * x[i] + (i % 4 < 2 ? 50.0f : -50.0f);
    }
    Figure fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1).line(x, y).label("speed");
    OverlaySnapshot              overlay;
    OverlaySnapshot::MarkerEntry tip;
    tip.data_x       = 2000.0;
    tip.data_y       = y[2000];
    tip.series_label = "speed";
    tip.point_index  = 2000;
    tip.series_index = 0;
    overlay.markers.push_back(tip);
    ASSERT_TRUE(FigureSerializer::save(path("dash.spectra"), fig, &overlay));
    ASSERT_EQ(run({"--export", "@a.html"}), 0) << err_;
    const std::string page = read_all(dir_ / "a.html");
    const size_t      at   = page.find("dy/dx: ");
    ASSERT_NE(at, std::string::npos);
    EXPECT_NEAR(std::atof(page.c_str() + at + 7), 2.0, 0.5) << page.substr(at, 40);
}

// Ctrl+C in the program while an image waits: it is still written, not blank.
// (Last: the request stays set for the process.)
TEST_F(OffscreenExportGpu, AnImageIsDrawnAfterAnExitRequest)
{
    job_.size.pixel_width  = job_.size.layout_width;
    job_.size.pixel_height = job_.size.layout_height;
    job_.out_path          = (dir_ / "before.png").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    const std::string before = read_all(job_.out_path);
    App::request_exit();
    job_.out_path = (dir_ / "after.png").string();
    ASSERT_TRUE(run_offscreen_export(job_));
    EXPECT_TRUE(read_all(job_.out_path) == before);
}

}   // namespace
