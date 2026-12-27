// GPU pixel tests for the colour vision deficiency preview (view only): the
// theme canvas clear and a figure's background override are simulated like
// the series and ink drawn on them, so the whole plot surface is previewed.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/app.hpp>
#include <spectra/spectra.hpp>
#include <vector>

#include "render/backend.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;

namespace
{

constexpr uint32_t kW = 320;
constexpr uint32_t kH = 240;

struct Rgb
{
    int r = 0, g = 0, b = 0;
};

class CvdPreviewGpuTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        AppConfig config;
        config.headless = true;
        app_            = std::make_unique<App>(config);
    }
    void TearDown() override { app_.reset(); }

    // The App registers its theme manager as the current one.
    ui::ThemeManager& theme() { return ui::ThemeManager::instance(); }

    std::vector<uint8_t> render()
    {
        app_->run();
        std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 4);
        auto*                backend = app_->backend();
        if (!backend || !backend->readback_framebuffer(px.data(), kW, kH))
            ADD_FAILURE() << "readback failed";
        return px;
    }

    static Rgb at(const std::vector<uint8_t>& px, uint32_t x, uint32_t y)
    {
        const size_t i = (static_cast<size_t>(y) * kW + x) * 4;
        return {px[i + 0], px[i + 1], px[i + 2]};
    }

    static int count_red(const std::vector<uint8_t>& px)
    {
        int n = 0;
        for (size_t i = 0; i + 3 < px.size(); i += 4)
            if (px[i] > 200 && px[i + 1] < 60 && px[i + 2] < 60)
                ++n;
        return n;
    }

    static bool grey(const Rgb& c, int tol = 2)
    {
        return std::abs(c.r - c.g) <= tol && std::abs(c.g - c.b) <= tol;
    }

    std::unique_ptr<App> app_;
};

}   // namespace

TEST_F(CvdPreviewGpuTest, ThemeCanvasClearIsSimulated)
{
    auto& fig = app_->figure({.width = kW, .height = kH});
    fig.subplot(1, 1, 1);
    ASSERT_EQ(theme().current_theme_name(), "night");

    // The night canvas is a clearly blue-tinted near-black.
    const Rgb plain = at(render(), 1, 1);
    EXPECT_GE(plain.b - plain.r, 8) << plain.r << "," << plain.g << "," << plain.b;

    theme().set_cvd_preview(ui::CVDType::Achromatopsia);
    const Rgb sim = at(render(), 1, 1);
    EXPECT_TRUE(grey(sim)) << sim.r << "," << sim.g << "," << sim.b;
}

TEST_F(CvdPreviewGpuTest, FigureBackgroundOverrideIsSimulated)
{
    auto& fig                       = app_->figure({.width = kW, .height = kH});
    fig.style().background          = Color{1.0f, 0.0f, 0.0f, 1.0f};
    fig.style().background_override = true;
    fig.subplot(1, 1, 1);

    ASSERT_GT(count_red(render()), 1000) << "red background override not drawn";

    theme().set_cvd_preview(ui::CVDType::Achromatopsia);
    const std::vector<uint8_t> px = render();
    EXPECT_EQ(count_red(px), 0) << "background override drawn without the preview";
    EXPECT_TRUE(grey(at(px, kW / 2, kH / 2)));
}

TEST_F(CvdPreviewGpuTest, ColormappedImageAndColorbarAreSimulated)
{
    auto&              fig = app_->figure({.width = kW, .height = kH});
    auto&              ax  = fig.subplot(1, 1, 1);
    constexpr size_t   n   = 32;
    std::vector<float> z(n * n);
    for (size_t r = 0; r < n; ++r)
        for (size_t c = 0; c < n; ++c)
            z[r * n + c] = static_cast<float>(c) / static_cast<float>(n - 1);
    ax.imshow(z, n, n).colormap(ColormapType::Jet);

    // Pixels with a clear hue (jet is saturated almost everywhere).
    auto chromatic = [](const std::vector<uint8_t>& px)
    {
        int count = 0;
        for (size_t i = 0; i + 3 < px.size(); i += 4)
        {
            const int hi = std::max({px[i], px[i + 1], px[i + 2]});
            const int lo = std::min({px[i], px[i + 1], px[i + 2]});
            if (hi - lo > 60)
                ++count;
        }
        return count;
    };
    ASSERT_GT(chromatic(render()), 5000) << "colormapped image not drawn";

    theme().set_cvd_preview(ui::CVDType::Achromatopsia);
    EXPECT_EQ(chromatic(render()), 0) << "colormap drawn without the preview";

    // Back to the real colours (the lookup table is rebuilt again).
    theme().set_cvd_preview(ui::CVDType::None);
    EXPECT_GT(chromatic(render()), 5000);
}

TEST_F(CvdPreviewGpuTest, MarkedRangesAreBandsBehindTheDataAndSimulated)
{
    auto& fig = app_->figure({.width = kW, .height = kH});
    auto& ax  = fig.subplot(1, 1, 1);
    ax.grid(false);
    ax.xlim(0.0, 10.0);
    ax.ylim(0.0, 1.0);
    // Red data in the lower half, from side to side.
    const std::vector<float> x = {0.0f, 10.0f}, base = {0.0f, 0.0f}, top = {0.5f, 0.5f};
    ax.band(x, base, top).fill_opacity(1.0f).color(Color{1.0f, 0.0f, 0.0f, 1.0f});
    MarkedRange band;
    band.start = 4.0;
    band.end   = 6.0;
    band.color = Color{0.0f, 1.0f, 0.0f, 1.0f};
    ax.marked_ranges({band});

    std::vector<uint8_t> px    = render();
    const Rect           vp    = ax.viewport();
    const auto           pixel = [&](double fx, double fy)
    {
        return at(px,
                  static_cast<uint32_t>(vp.x + vp.w * fx),
                  static_cast<uint32_t>(vp.y + vp.h * (1.0 - fy)));
    };
    const Rgb inside = pixel(0.5, 0.75), outside = pixel(0.2, 0.75);
    EXPECT_GT(inside.g, outside.g + 15) << "no band";
    EXPECT_LE(std::abs(inside.r - outside.r), 12);
    const Rgb data = pixel(0.5, 0.25), data_outside = pixel(0.2, 0.25);
    EXPECT_LE(std::abs(data.g - data_outside.g), 2) << "the band is over the data";
    // A line at each end.
    EXPECT_GT(at(px, static_cast<uint32_t>(vp.x + vp.w * 0.4f), static_cast<uint32_t>(vp.y + 20)).g,
              inside.g + 40);

    theme().set_cvd_preview(ui::CVDType::Achromatopsia);
    px = render();
    EXPECT_TRUE(grey(pixel(0.5, 0.75), 12)) << "drawn without the preview";

    theme().set_cvd_preview(ui::CVDType::None);
    ax.marked_ranges({});
    px = render();
    EXPECT_EQ(pixel(0.5, 0.75).g, pixel(0.2, 0.75).g);
}
