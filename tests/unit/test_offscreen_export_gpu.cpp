// Export options dialog back end (ui/app/offscreen_export): a copy of a figure
// is rendered with a headless App at the dialog's size / style / transparency,
// to PNG, SVG, PDF and HTML, plus the preview image.  Needs a Vulkan device
// (lavapipe in CI), so this test carries the "gpu" label.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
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

#include "env_guard.hpp"
#include "render/backend.hpp"
#include "stb_image.h"
#include "ui/app/offscreen_export.hpp"
#include "ui/settings/export_settings.hpp"
#include "ui/workspace/figure_copy.hpp"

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
