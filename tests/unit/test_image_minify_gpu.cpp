// Images with more samples than pixels: each pixel shows the mean of its
// samples, so nothing flickers while panning and no sample is lost.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_image.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "render/backend.hpp"

using namespace spectra;

namespace
{

constexpr uint32_t W = 640;
constexpr uint32_t H = 480;

// Red of the pixels in the middle row of the plot, for values drawn in gray.
// The view shows 90 % of the image, from `pan` pixels right of its left edge.
std::vector<int> middle_row(const std::vector<float>& values, size_t cols, size_t rows, double pan)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        return {};
    auto& fig = app.figure({.width = W, .height = H});
    auto& ax  = fig.subplot(1, 1, 1);
    ax.grid(false);
    ax.imshow(values, cols, rows)
        .extent(0.0, 1.0, 0.0, 1.0)
        .colormap("gray")
        .colormap_range(0.0f, 1.0f);
    ax.ylim(0.0, 1.0);
    ax.xlim(0.0, 0.9);
    fig.compute_layout();
    const double shift = pan * 0.9 / ax.viewport().w;
    ax.xlim(0.02 + shift, 0.92 + shift);
    app.run();

    std::vector<uint8_t> px(size_t{W} * H * 4);
    if (!app.backend()->readback_framebuffer(px.data(), W, H))
        return {};
    fig.compute_layout();
    const Rect       vp = ax.viewport();
    std::vector<int> out;
    const auto       y = static_cast<size_t>(vp.y + vp.h / 2.0f);
    for (auto x = static_cast<size_t>(vp.x + 4.0f); x < static_cast<size_t>(vp.x + vp.w - 4.0f);
         ++x)
        out.push_back(px[(y * W + x) * 4]);
    return out;
}

}   // namespace

TEST(ImageMinifyGpu, AFinePatternIsItsMean)
{
    // Columns of 0 and 1, about 3.4 of them to a pixel.
    constexpr size_t   kCols = 2000;
    std::vector<float> values(kCols * 2);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = static_cast<float>(i % kCols % 2);
    const auto row = middle_row(values, kCols, 2, 0.0);
    ASSERT_GT(row.size(), 300u);
    const auto [low, high] = std::minmax_element(row.begin(), row.end());
    EXPECT_GT(*low, 80);
    EXPECT_LT(*high, 180);
}

TEST(ImageMinifyGpu, ANarrowPeakStaysWhilePanning)
{
    constexpr size_t   kCols = 2000;
    std::vector<float> values(kCols * 2, 0.0f);
    values[1000] = values[kCols + 1000] = 1.0f;
    for (const double pan : {0.0, 0.25, 0.5, 0.75})
    {
        const auto row = middle_row(values, kCols, 2, pan);
        ASSERT_GT(row.size(), 300u);
        int sum = 0;
        for (const int v : row)
            sum += v;
        // One sample of about 3.4 in a pixel, or its parts in two.
        EXPECT_NEAR(sum, 255.0 * static_cast<double>(row.size() + 8) / (0.9 * kCols), 12.0)
            << "pan " << pan;
    }
}
