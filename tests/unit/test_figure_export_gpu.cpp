// REQ_EXPORT_FIGURE rendering: a backend figure model (as built from Python
// requests) is written to PNG / SVG offscreen.  Needs a Vulkan device
// (lavapipe in CI), so this test carries the "gpu" label.

#include <gtest/gtest.h>
#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "daemon/figure_export.hpp"
#include "daemon/figure_store.hpp"
#include "env_guard.hpp"
#include "ipc/figure_document.hpp"
#include "support/series_samples.hpp"

#ifdef __linux__
    #include <link.h>
#endif

using namespace spectra;
using spectra::test::samples_of;
namespace fs = std::filesystem;

namespace
{

class FigureExportGpu : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path()
               / ("spectra_export_gpu_"
                  + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
        fs::create_directories(dir_);
        // Keep the user's saved settings out of the export.
        cfg_dir_ = dir_ / "config";
        fs::create_directories(cfg_dir_);
        config_env_.set(cfg_dir_.string());

        fid_          = model_.create_figure("export", 640, 400);
        const auto ax = model_.add_axes(fid_, -0.5, 3.5, 0.0, 10.0);
        uint32_t   s  = 0;
        model_.add_series_with_diff(fid_, "bars", "bar", ax, s);
        const auto bars = samples_of<spectra::BarSeries>(
            [](auto& b)
            {
                const std::vector<float> p{0.f, 1.f, 2.f}, h{2.f, 6.f, 4.f};
                b.set_data(p, h);
            });
        std::string why;
        ASSERT_TRUE(model_.set_series_samples(fid_, s, bars, &why)) << why;
        model_.add_series_with_diff(fid_, "line", "line", ax, s);
        model_.set_series_points(fid_, s, {0.f, 2.f, 1.f, 4.f, 2.f, 3.f, 3.f, 9.f});
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    ipc::FigureDocument document() const { return model_.document(fid_, true).value(); }

    static std::vector<unsigned char> head(const fs::path& p, size_t n)
    {
        std::ifstream              f(p, std::ios::binary);
        std::vector<unsigned char> b(n);
        f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(n));
        b.resize(static_cast<size_t>(f.gcount()));
        return b;
    }

    static size_t temp_files_in(const fs::path& dir)
    {
        size_t n = 0;
        for (const auto& e : fs::directory_iterator(dir))
            n += e.path().filename().string().find(".spectra-") != std::string::npos;
        return n;
    }

    fs::path            dir_;
    fs::path            cfg_dir_;
    test::EnvGuard      config_env_{"SPECTRA_CONFIG_DIR"};
    daemon::FigureStore model_;
    uint64_t            fid_ = 0;
};

}   // namespace

TEST_F(FigureExportGpu, WritesPngAtRequestedSize)
{
    ipc::ReqExportFigurePayload req;
    req.figure_id  = fid_;
    req.path       = (dir_ / "out.png").string();
    req.width      = 320;
    req.height     = 200;
    const auto res = daemon::export_figure(document(), req);
    if (res.code == 503)
        GTEST_SKIP() << "no Vulkan device: " << res.message;
    ASSERT_TRUE(res.ok()) << res.message;

    const auto h = head(req.path, 24);
    ASSERT_EQ(h.size(), 24u);
    const std::vector<unsigned char> magic = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    EXPECT_TRUE(std::equal(magic.begin(), magic.end(), h.begin()));
    // IHDR width / height (big-endian) at bytes 16..23.
    auto be32 = [&](size_t o)
    {
        return (uint32_t(h[o]) << 24) | (uint32_t(h[o + 1]) << 16) | (uint32_t(h[o + 2]) << 8)
               | h[o + 3];
    };
    EXPECT_EQ(be32(16), 320u);
    EXPECT_EQ(be32(20), 200u);
    EXPECT_EQ(temp_files_in(dir_), 0u);
}

TEST_F(FigureExportGpu, WritesSvgFromExtension)
{
    ipc::ReqExportFigurePayload req;
    req.figure_id  = fid_;
    req.path       = (dir_ / "out.svg").string();
    const auto res = daemon::export_figure(document(), req);
    if (res.code == 503)
        GTEST_SKIP() << "no Vulkan device: " << res.message;
    ASSERT_TRUE(res.ok()) << res.message;

    std::ifstream f(req.path);
    std::string   svg((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    EXPECT_NE(svg.find("<svg"), std::string::npos);
    EXPECT_NE(svg.find("bars"), std::string::npos);   // legend entry
    EXPECT_EQ(temp_files_in(dir_), 0u);
}

TEST_F(FigureExportGpu, AnSvgHoldsItsFontWhenTheRequestAsksForIt)
{
    for (const bool embed_font : {true, false})   // also: not left over for the next file
    {
        ipc::ReqExportFigurePayload req;
        req.figure_id  = fid_;
        req.path       = (dir_ / (embed_font ? "font.svg" : "plain.svg")).string();
        req.embed_font = embed_font;
        const auto res = daemon::export_figure(document(), req);
        if (res.code == 503)
            GTEST_SKIP() << "no Vulkan device: " << res.message;
        ASSERT_TRUE(res.ok()) << res.message;
        std::ifstream f(req.path);
        std::string   svg((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        EXPECT_EQ(svg.find("@font-face") != std::string::npos, embed_font);
    }
}

TEST_F(FigureExportGpu, ALargeSeriesIsAPictureUnlessTheRequestAsksForShapes)
{
    std::vector<float> x, y;
    for (int i = 0; i < 120000; ++i)
    {
        x.push_back(static_cast<float>(i % 400));
        y.push_back(static_cast<float>(i / 400));
    }
    Figure fig({.width = 640, .height = 400});
    // See-through markers: none hides another.
    fig.subplot(1, 1, 1).scatter(x, y).opacity(0.2f);
    const auto doc = ipc::capture_figure_document(fig, fid_);
    ASSERT_TRUE(doc);

    for (const bool vectors_only : {false, true})
    {
        ipc::ReqExportFigurePayload req;
        req.figure_id    = fid_;
        req.path         = (dir_ / (vectors_only ? "shapes.svg" : "picture.svg")).string();
        req.vectors_only = vectors_only;
        const auto res   = daemon::export_figure(*doc, req);
        if (res.code == 503)
            GTEST_SKIP() << "no Vulkan device: " << res.message;
        ASSERT_TRUE(res.ok()) << res.message;
        std::ifstream f(req.path);
        std::string   svg((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        EXPECT_EQ(svg.find("series-picture") == std::string::npos, vectors_only);
    }
}

// figsize=(640, 480), meant as pixels, took 12 GB of memory for an empty picture.
TEST_F(FigureExportGpu, AFigureTooLargeForAPictureIsRefused)
{
    const auto                  large = model_.create_figure("large", 64000, 48000);
    ipc::ReqExportFigurePayload req;
    req.figure_id  = large;
    req.path       = (dir_ / "large.png").string();
    const auto doc = model_.document(large, true).value();
    auto       res = daemon::export_figure(doc, req);
    if (res.code == 503)
        GTEST_SKIP() << "no Vulkan device: " << res.message;
    EXPECT_EQ(res.code, 400u);
    EXPECT_NE(res.message.find("64000 x 48000"), std::string::npos) << res.message;
    EXPECT_NE(res.message.find("inches"), std::string::npos) << res.message;
    EXPECT_FALSE(fs::exists(req.path));

    req.width  = 320;
    req.height = 240;
    res        = daemon::export_figure(doc, req);
    EXPECT_TRUE(res.ok()) << res.message;
}

TEST_F(FigureExportGpu, InvalidRequestLeavesExistingFile)
{
    const fs::path existing = dir_ / "keep.png";
    {
        std::ofstream(existing) << "previous";
    }
    ipc::ReqExportFigurePayload req;
    req.figure_id  = fid_;
    req.path       = existing.string();
    req.format     = "bmp";
    const auto res = daemon::export_figure(document(), req);
    EXPECT_EQ(res.code, 400u);
    std::ifstream f(existing);
    std::string   content;
    f >> content;
    EXPECT_EQ(content, "previous");
}

// The file came out in another theme, and only the backend's log said so.
TEST_F(FigureExportGpu, AnUnknownThemeIsRefused)
{
    std::unique_ptr<App>        app;
    ipc::ReqExportFigurePayload req;
    req.figure_id = fid_;
    req.path      = (dir_ / "themed.png").string();
    req.theme     = "nonsense";
    auto res      = daemon::export_figure(document(), req, app);
    if (res.code == 503)
        GTEST_SKIP() << "no Vulkan device: " << res.message;
    EXPECT_EQ(res.code, 400u);
    EXPECT_NE(res.message.find("unknown theme 'nonsense' (known: night, dark, light"),
              std::string::npos)
        << res.message;
    EXPECT_FALSE(fs::exists(req.path));
    EXPECT_EQ(temp_files_in(dir_), 0u);

    // The same App draws the next file.
    req.theme = "Dark";
    res       = daemon::export_figure(document(), req, app);
    EXPECT_TRUE(res.ok()) << res.message;
    EXPECT_TRUE(fs::exists(req.path));
}

// spectra::render_to_file() (the easy API's savefig): the file is on disk when
// the call returns, without a window and without App::run() by the caller.
TEST_F(FigureExportGpu, RenderToFileWritesNow)
{
    {
        AppConfig cfg;
        cfg.headless = true;
        App probe(cfg);
        if (!probe.ok())
            GTEST_SKIP() << "no Vulkan device";
    }
    FigureConfig fcfg;
    fcfg.width  = 480;
    fcfg.height = 320;
    Figure             fig(fcfg);
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    ax.line(x, y).label("squares");
    ax.title("now");

    const fs::path png = dir_ / "now.png";
    ASSERT_TRUE(render_to_file(fig, png.string()));
    const auto sig = head(png, 8);
    ASSERT_EQ(sig.size(), 8u);
    EXPECT_EQ(sig[1], 'P');
    EXPECT_EQ(sig[2], 'N');
    EXPECT_EQ(sig[3], 'G');
    // The figure keeps no pending request: nothing is written again later.
    EXPECT_TRUE(fig.export_req_.png_path.empty());

    const fs::path svg = dir_ / "now.svg";
    ASSERT_TRUE(render_to_file(fig, svg.string()));
    std::ifstream f(svg);
    std::string   text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("<svg"), std::string::npos);
    EXPECT_NE(text.find("squares"), std::string::npos);

    // Another format's name is refused instead of written as PNG.
    const fs::path jpg = dir_ / "now.jpg";
    EXPECT_FALSE(render_to_file(fig, jpg.string()));
    EXPECT_FALSE(fs::exists(jpg));
}

// render_to_file() draws a copy of the figure made through the .spectra
// serializer.  Series types the serializer skipped were missing from the file.
TEST_F(FigureExportGpu, RenderToFileKeepsStemAndShapeSeries)
{
    {
        AppConfig cfg;
        cfg.headless = true;
        App probe(cfg);
        if (!probe.ok())
            GTEST_SKIP() << "no Vulkan device";
    }
    FigureConfig fcfg;
    fcfg.width  = 480;
    fcfg.height = 320;
    Figure             fig(fcfg);
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {1.0f, 3.0f, 2.0f, 4.0f};
    ax.stem(x, y).color(Color{0x12 / 255.0f, 0x34 / 255.0f, 0x56 / 255.0f, 1.0f});
    ax.shapes()
        .rect(0.5f, 0.5f, 1.0f, 1.0f)
        .color(Color{0xab / 255.0f, 0xcd / 255.0f, 0xef / 255.0f, 1.0f});

    const fs::path svg = dir_ / "kinds.svg";
    ASSERT_TRUE(render_to_file(fig, svg.string()));
    std::ifstream f(svg);
    std::string   text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("#123456"), std::string::npos) << "stem series missing from the SVG";
    EXPECT_NE(text.find("#abcdef"), std::string::npos) << "shape series missing from the SVG";
}

// Several save requests on one figure are all written by a headless run.
TEST_F(FigureExportGpu, HeadlessRunWritesEveryQueuedRequest)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
        GTEST_SKIP() << "no Vulkan device";
    FigureConfig fcfg;
    fcfg.width             = 400;
    fcfg.height            = 300;
    auto&              fig = app.figure(fcfg);
    std::vector<float> x   = {0.0f, 1.0f, 2.0f};
    std::vector<float> y   = {1.0f, 0.0f, 1.0f};
    fig.subplot(1, 1, 1).line(x, y);

    const fs::path a = dir_ / "a.png", b = dir_ / "b.png", c = dir_ / "c.svg", d = dir_ / "d.svg";
    ASSERT_TRUE(fig.save_png(a.string()));
    ASSERT_TRUE(fig.save_png(b.string(), 200, 150));
    ASSERT_TRUE(fig.save_svg(c.string()));
    ASSERT_TRUE(fig.save_svg(d.string()));
    app.run();

    for (const auto& p : {a, b, c, d})
    {
        std::error_code ec;
        EXPECT_TRUE(fs::exists(p, ec)) << p;
        EXPECT_GT(fs::file_size(p, ec), 0u) << p;
    }
    // b.png has its own size: bytes 16..23 of a PNG are width and height.
    const auto h = head(b, 24);
    ASSERT_EQ(h.size(), 24u);
    EXPECT_EQ((h[18] << 8) | h[19], 200);
    EXPECT_EQ((h[22] << 8) | h[23], 150);
}

// Starting the GPU for every file took several times longer than drawing it.
TEST_F(FigureExportGpu, TheQueueStartsOneAppForManyFiles)
{
    // What an App of its own writes, to compare with.
    const auto request = [&](const std::string& name, uint32_t width, const std::string& theme)
    {
        ipc::ReqExportFigurePayload req;
        req.figure_id = fid_;
        req.path      = (dir_ / name).string();
        req.width     = name.ends_with(".png") ? width : 0;
        req.height    = name.ends_with(".png") ? width / 2 : 0;
        req.theme     = theme;
        return req;
    };
    const std::vector<ipc::ReqExportFigurePayload> requests = {request("a.png", 640, ""),
                                                               request("b.png", 1500, "light"),
                                                               request("c.svg", 0, ""),
                                                               request("d.png", 320, "")};
    const auto                                     bytes    = [](const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    std::vector<std::string> expected;
    for (const auto& req : requests)
    {
        const auto res = daemon::export_figure(document(), req);
        if (res.code == 503)
            GTEST_SKIP() << "no Vulkan device: " << res.message;
        ASSERT_TRUE(res.ok()) << res.message;
        expected.push_back(bytes(req.path));
        fs::remove(req.path);
    }

    auto       starts = std::make_shared<std::atomic<int>>(0);
    const auto sink   = Logger::instance().add_sink(
        [starts](const Logger::LogEntry& e)
        {
            if (e.message.find("Initializing Vulkan backend") != std::string::npos)
                ++*starts;
        });
    {
        daemon::ExportQueue queue;
        for (const auto& req : requests)
            queue.add({.document = document(), .request = req});
        size_t done = 0;
        for (int i = 0; i < 2000 && done < requests.size(); ++i)
        {
            for (const auto& d : queue.take_done())
            {
                EXPECT_TRUE(d.result.ok()) << d.result.message;
                ++done;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        EXPECT_EQ(done, requests.size());
    }
    Logger::instance().remove_sink(sink);
    EXPECT_EQ(starts->load(), 1);
    for (size_t i = 0; i < requests.size(); ++i)
        EXPECT_TRUE(bytes(requests[i].path) == expected[i]) << requests[i].path;
}

#ifdef __linux__
// Every export used to load the GPU drivers again, which NVIDIA's allows only about 26 times
// in one process: then savefig failed, or went on with another GPU.
TEST_F(FigureExportGpu, TheDriversStayLoadedBetweenExports)
{
    const auto libraries = []
    {
        int n = 0;
        dl_iterate_phdr(
            [](dl_phdr_info*, size_t, void* count)
            {
                ++*static_cast<int*>(count);
                return 0;
            },
            &n);
        return n;
    };
    int while_open = 0;
    {
        AppConfig cfg;
        cfg.headless = true;
        App app(cfg);
        if (!app.ok())
            GTEST_SKIP() << "no Vulkan device";
        while_open = libraries();
    }
    EXPECT_GE(libraries(), while_open);
}
#endif
