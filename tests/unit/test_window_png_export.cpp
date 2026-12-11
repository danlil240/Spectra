// fit_rgba_image(): scaling a captured window frame to an explicitly
// requested export size (R08 — explicit sizes scale instead of cropping).
// service_window_exports(): the per-frame export handling shared by the
// inproc App::step() and the multiproc window agent.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "ui/app/window_png_export.hpp"

using spectra::fit_rgba_image;

namespace
{

std::vector<uint8_t> solid(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < px.size(); i += 4)
    {
        px[i + 0] = r;
        px[i + 1] = g;
        px[i + 2] = b;
        px[i + 3] = 255;
    }
    return px;
}

const uint8_t* at(const std::vector<uint8_t>& px, uint32_t w, uint32_t x, uint32_t y)
{
    return px.data() + (static_cast<size_t>(y) * w + x) * 4;
}

}   // namespace

TEST(FitRgbaImage, SameSizeCopiesExactly)
{
    std::vector<uint8_t> src(4 * 3 * 4);
    for (size_t i = 0; i < src.size(); ++i)
        src[i] = static_cast<uint8_t>(i * 7);
    std::vector<uint8_t> dst(src.size(), 1);
    fit_rgba_image(src.data(), 4, 3, dst.data(), 4, 3);
    EXPECT_EQ(dst, src);
}

TEST(FitRgbaImage, HalvingAveragesBlocks)
{
    // 4x2 source: left half black, right half white -> 2x1 = black, white.
    std::vector<uint8_t> src = solid(4, 2, 0, 0, 0);
    for (uint32_t y = 0; y < 2; ++y)
        for (uint32_t x = 2; x < 4; ++x)
        {
            auto* p = src.data() + (y * 4 + x) * 4;
            p[0] = p[1] = p[2] = 255;
        }
    std::vector<uint8_t> dst(2 * 1 * 4);
    fit_rgba_image(src.data(), 4, 2, dst.data(), 2, 1);
    EXPECT_EQ(at(dst, 2, 0, 0)[0], 0);
    EXPECT_EQ(at(dst, 2, 1, 0)[0], 255);
    EXPECT_EQ(at(dst, 2, 1, 0)[3], 255);
}

TEST(FitRgbaImage, BottomRowsSurviveDownscale)
{
    // A frame whose only content is a red band in the bottom rows (like an
    // xlabel) keeps that band after being fit to a smaller export.
    const uint32_t       W = 80, H = 68;
    std::vector<uint8_t> src = solid(W, H, 255, 255, 255);
    for (uint32_t y = H - 8; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
        {
            auto* p = src.data() + (y * W + x) * 4;
            p[1] = p[2] = 0;
        }
    std::vector<uint8_t> dst(40 * 34 * 4);
    fit_rgba_image(src.data(), W, H, dst.data(), 40, 34);
    EXPECT_EQ(at(dst, 40, 20, 33)[1], 0);    // bottom row still red
    EXPECT_EQ(at(dst, 40, 20, 0)[1], 255);   // top still white
}

TEST(FitRgbaImage, AspectMismatchLetterboxesTransparent)
{
    // 4x2 into 4x4: content scaled 1x into rows 1..2, rows 0 and 3 transparent.
    std::vector<uint8_t> src = solid(4, 2, 10, 20, 30);
    std::vector<uint8_t> dst(4 * 4 * 4, 99);
    fit_rgba_image(src.data(), 4, 2, dst.data(), 4, 4);
    for (uint32_t x = 0; x < 4; ++x)
    {
        EXPECT_EQ(at(dst, 4, x, 0)[3], 0);
        EXPECT_EQ(at(dst, 4, x, 3)[3], 0);
        EXPECT_EQ(at(dst, 4, x, 1)[0], 10);
        EXPECT_EQ(at(dst, 4, x, 2)[2], 30);
        EXPECT_EQ(at(dst, 4, x, 2)[3], 255);
    }
}

TEST(FitRgbaImage, UpscaleKeepsSolidColour)
{
    std::vector<uint8_t> src = solid(3, 2, 40, 80, 120);
    std::vector<uint8_t> dst(9 * 6 * 4);
    fit_rgba_image(src.data(), 3, 2, dst.data(), 9, 6);
    for (uint32_t y = 0; y < 6; ++y)
        for (uint32_t x = 0; x < 9; ++x)
        {
            EXPECT_EQ(at(dst, 9, x, y)[0], 40);
            EXPECT_EQ(at(dst, 9, x, y)[2], 120);
            EXPECT_EQ(at(dst, 9, x, y)[3], 255);
        }
}

TEST(FitRgbaImage, NullOrEmptySourceGivesTransparent)
{
    std::vector<uint8_t> dst(2 * 2 * 4, 7);
    fit_rgba_image(nullptr, 0, 0, dst.data(), 2, 2);
    for (uint8_t v : dst)
        EXPECT_EQ(v, 0);
}

namespace
{

namespace fs = std::filesystem;

spectra::FigureId add_figure(spectra::FigureRegistry& registry, const char* title)
{
    auto fig =
        std::make_unique<spectra::Figure>(spectra::FigureConfig{.width = 320, .height = 240});
    auto&                    ax = fig->subplot(1, 1, 1);
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{0.0f, 1.0f, 0.0f};
    ax.line(x, y);
    ax.title(title);
    return registry.register_figure(std::move(fig));
}

std::string slurp(const fs::path& p)
{
    // Binary: compressed PDF streams can hold 0x1A, which ends a text-mode read on Windows.
    std::ifstream      in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

class ServiceWindowExports : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path() / "spectra_service_window_exports";
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path dir_;
};

}   // namespace

TEST_F(ServiceWindowExports, WritesEverySvgRequestImmediately)
{
    spectra::FigureRegistry registry;
    const auto              a = add_figure(registry, "first figure");
    const auto              b = add_figure(registry, "second figure");
    ASSERT_TRUE(registry.get(a)->save_svg((dir_ / "a.svg").string()));
    ASSERT_TRUE(registry.get(b)->save_svg((dir_ / "b.svg").string()));

    spectra::WindowPngExport png;
    EXPECT_FALSE(spectra::service_window_exports(png, registry, a, nullptr, nullptr, nullptr));

    // Both figures (active or not) are written in the same frame, and the
    // requests are consumed so the next frame does not write them again.
    ASSERT_TRUE(fs::exists(dir_ / "a.svg"));
    ASSERT_TRUE(fs::exists(dir_ / "b.svg"));
    EXPECT_NE(slurp(dir_ / "a.svg").find("first figure"), std::string::npos);
    EXPECT_NE(slurp(dir_ / "b.svg").find("second figure"), std::string::npos);
    EXPECT_TRUE(registry.get(a)->export_req_.svg_path.empty());
    EXPECT_TRUE(registry.get(b)->export_req_.svg_path.empty());

    fs::remove(dir_ / "a.svg");
    spectra::service_window_exports(png, registry, a, nullptr, nullptr, nullptr);
    EXPECT_FALSE(fs::exists(dir_ / "a.svg"));
}

TEST_F(ServiceWindowExports, WritesPdfRequestsImmediately)
{
    spectra::FigureRegistry registry;
    const auto              a = add_figure(registry, "pdf figure");
    ASSERT_TRUE(registry.get(a)->save_pdf((dir_ / "a.pdf").string()));

    spectra::WindowPngExport png;
    EXPECT_FALSE(spectra::service_window_exports(png, registry, a, nullptr, nullptr, nullptr));

    ASSERT_TRUE(fs::exists(dir_ / "a.pdf"));
    const std::string pdf = slurp(dir_ / "a.pdf");
    EXPECT_EQ(pdf.rfind("%PDF-1.4", 0), 0u);
    EXPECT_NE(pdf.find("%%EOF"), std::string::npos);
    EXPECT_TRUE(registry.get(a)->export_req_.pdf_path.empty());
}

// PNG requests are written by the offscreen figure render, for every figure
// (shown or not), before service_window_exports() returns.  Where no render
// device exists the request is turned into a window screenshot instead.
namespace
{
// True when the request of @p fig was written to @p path by the figure render.
bool written_offscreen(const spectra::Figure& fig, const fs::path& path)
{
    return fs::exists(path) && fs::file_size(path) > 0 && fig.export_req_.png_path.empty();
}
}   // namespace

TEST_F(ServiceWindowExports, PngRequestsOfEveryFigureAreWrittenOffscreen)
{
    spectra::FigureRegistry registry;
    const auto              active = add_figure(registry, "active");
    const auto              other  = add_figure(registry, "other");
    ASSERT_TRUE(registry.get(active)->save_png((dir_ / "active.png").string()));
    ASSERT_TRUE(registry.get(other)->save_png((dir_ / "other.png").string(), 320, 240));

    spectra::WindowPngExport png;
    EXPECT_FALSE(spectra::service_window_exports(png, registry, active, nullptr, nullptr, nullptr));
    EXPECT_FALSE(png.active());
    // The active figure's request never stays pending.
    EXPECT_TRUE(registry.get(active)->export_req_.png_path.empty());
    if (written_offscreen(*registry.get(other), dir_ / "other.png"))
    {
        EXPECT_TRUE(written_offscreen(*registry.get(active), dir_ / "active.png"));
        const std::string bytes = slurp(dir_ / "other.png");
        ASSERT_GT(bytes.size(), 24u);
        EXPECT_EQ(bytes.compare(1, 3, "PNG"), 0);
        // IHDR width / height: the requested size, not a window's.
        auto be32 = [&](size_t at)
        {
            return (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at])) << 24)
                   | (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16)
                   | (static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8)
                   | static_cast<uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
        };
        EXPECT_EQ(be32(16), 320u);
        EXPECT_EQ(be32(20), 240u);
    }
    else
    {
        // No render device: the hidden figure waits for a window screenshot.
        EXPECT_FALSE(registry.get(other)->export_req_.png_path.empty());
        EXPECT_TRUE(registry.get(other)->export_req_.png_window_capture);
    }
}

// A request for a window screenshot (Tools > Screenshot (Window)) is never
// served by the figure render: it waits until its figure is on screen.
TEST_F(ServiceWindowExports, WindowScreenshotRequestWaitsForItsWindow)
{
    spectra::FigureRegistry registry;
    const auto              id = add_figure(registry, "fig");
    ASSERT_TRUE(registry.get(id)->save_png((dir_ / "fig.png").string()));
    registry.get(id)->export_req_.png_window_capture = true;

    spectra::WindowPngExport png;
    EXPECT_FALSE(spectra::service_window_exports(png,
                                                 registry,
                                                 spectra::INVALID_FIGURE_ID,
                                                 nullptr,
                                                 nullptr,
                                                 nullptr));
    EXPECT_FALSE(registry.get(id)->export_req_.png_path.empty());
    EXPECT_FALSE(fs::exists(dir_ / "fig.png"));
}
