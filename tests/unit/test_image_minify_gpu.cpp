// Images with more samples than pixels: each pixel shows the mean of its
// samples, so nothing flickers while panning and no sample is lost.  Images on log
// and sqrt axes: every cell where its values are.  And smooth colour images: they
// fade into the plot, whatever colour their invisible pixels have.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_image.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/axis_scale.hpp"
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

namespace
{

struct UnevenCase
{
    const char* name;
    ScaleType   scale;
    double      from, to;     // extent
    double      low, high;    // view
    bool        upper;        // origin
    bool        horizontal;   // the uneven axis is x
};

}   // namespace

// 100 rows (or columns) of which one is bright.  The two corners of the image
// were mapped and the rows spread evenly between them, so on a log axis the one
// of 101 to 111 was drawn at 2, and a spectrogram from 0 Hz was one flat colour.
TEST(ImageUnevenAxisGpu, EveryCellIsAtItsValues)
{
    const UnevenCase cases[] = {
        {"log10", ScaleType::Log10, 1.0, 1001.0, 1.0, 1001.0, false, false},
        {"log10 origin upper", ScaleType::Log10, 1.0, 1001.0, 1.0, 1001.0, true, false},
        {"log10 x", ScaleType::Log10, 1.0, 1001.0, 1.0, 1001.0, false, true},
        {"log10 from zero", ScaleType::Log10, 0.0, 1000.0, 40.0, 500.0, false, false},
        {"log2 from zero", ScaleType::Log2, 0.0, 1000.0, 40.0, 500.0, false, false},
        {"log10 far up",
         ScaleType::Log10,
         1e9,
         1e9 + 1000.0,
         1e9 + 50.0,
         1e9 + 300.0,
         false,
         false},
        {"reversed view", ScaleType::Log10, 1.0, 1001.0, 1001.0, 1.0, false, false},
        {"sqrt", ScaleType::Sqrt, 0.0, 1000.0, 0.0, 1000.0, false, false},
        {"sqrt through zero", ScaleType::Sqrt, -300.0, 700.0, -250.0, 50.0, false, false},
    };
    for (const UnevenCase& k : cases)
    {
        SCOPED_TRACE(k.name);
        constexpr size_t   kCells = 100;
        constexpr size_t   kLit   = 10;
        std::vector<float> values(kCells * 2, 0.0f);
        for (size_t i = 0; i < 2; ++i)
        {
            const size_t row = k.upper ? kCells - 1 - kLit : kLit;
            values[k.horizontal ? i * kCells + kLit : row * 2 + i] = 1.0f;
        }
        const double step = (k.to - k.from) / kCells;
        const double lit0 = k.from + step * kLit;
        const double lit1 = lit0 + step;

        App app({.headless = true, .socket_path = ""});
        ASSERT_TRUE(app.ok());
        auto& fig   = app.figure({.width = W, .height = H});
        auto& ax    = fig.subplot(1, 1, 1);
        auto& image = ax.imshow(values, k.horizontal ? kCells : 2, k.horizontal ? 2 : kCells);
        image.colormap("gray").colormap_range(0.0f, 1.0f);
        image.origin(k.upper ? ImageOrigin::Upper : ImageOrigin::Lower);
        ax.grid(false);
        if (k.horizontal)
        {
            image.extent(k.from, k.to, 0.0, 1.0);
            ax.xscale(k.scale);
            ax.xlim(k.low, k.high);
            ax.ylim(0.0, 1.0);
        }
        else
        {
            image.extent(0.0, 1.0, k.from, k.to);
            ax.yscale(k.scale);
            ax.ylim(k.low, k.high);
            ax.xlim(0.0, 1.0);
        }
        app.run();
        std::vector<uint8_t> px(size_t{W} * H * 4);
        ASSERT_TRUE(app.backend()->readback_framebuffer(px.data(), W, H));
        fig.compute_layout();
        const Rect       vp   = ax.viewport();
        const AxisLimits view = axis_space_limits(k.scale, {k.low, k.high});
        const auto       at   = [&](double value)   // screen position along the axis
        {
            const double f = (to_axis_space(k.scale, value) - view.min) / (view.max - view.min);
            return k.horizontal ? vp.x + f * vp.w : vp.y + (1.0 - f) * vp.h;
        };
        const double first = std::min(at(lit0), at(lit1));
        const double last  = std::max(at(lit0), at(lit1));
        const auto   begin = static_cast<int>(k.horizontal ? vp.x : vp.y) + 3;
        const auto   end   = static_cast<int>(k.horizontal ? vp.x + vp.w : vp.y + vp.h) - 3;
        ASSERT_GT(last - first, 3.0) << "the bright cell can be seen";
        for (int i = begin; i < end; ++i)
        {
            const auto   x   = static_cast<size_t>(k.horizontal ? i : vp.x + vp.w * 0.5f);
            const auto   y   = static_cast<size_t>(k.horizontal ? vp.y + vp.h * 0.5f : i);
            const int    red = px[(y * W + x) * 4];
            const double mid = i + 0.5;
            if (mid > first + 1.0 && mid < last - 1.0)
            {
                ASSERT_GT(red, 250) << "pixel " << i;
            }
            else if (mid < first - 1.0 || mid > last + 1.0)
            {
                ASSERT_LT(red, 5) << "pixel " << i;
            }
        }
    }
}

// From opaque yellow to an invisible black pixel: the black must not show.
TEST(ImageAlphaGpu, SmoothColoursFadeWithoutADarkEdge)
{
    const std::vector<float> pixels = {1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    App                      app({.headless = true, .socket_path = ""});
    ASSERT_TRUE(app.ok());
    auto& fig = app.figure({.width = W, .height = H});
    auto& ax  = fig.subplot(1, 1, 1);
    ax.grid(false);
    ax.imshow(std::vector<float>{0.0f, 0.0f}, 2, 1)
        .set_rgba(pixels, 2, 1)
        .extent(0.0, 1.0, 0.0, 1.0)
        .interpolation(ImageInterpolation::Bilinear);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);
    app.run();
    std::vector<uint8_t> px(size_t{W} * H * 4);
    ASSERT_TRUE(app.backend()->readback_framebuffer(px.data(), W, H));
    fig.compute_layout();
    const Rect vp = ax.viewport();
    const auto at = [&](double x, int channel)
    {
        const auto col = static_cast<size_t>(vp.x + x * vp.w);
        const auto row = static_cast<size_t>(vp.y + vp.h * 0.5f);
        return static_cast<int>(px[(row * W + col) * 4 + static_cast<size_t>(channel)]);
    };
    for (int channel = 0; channel < 3; ++channel)
    {
        const int yellow = at(0.1, channel);
        const int canvas = at(0.9, channel);
        EXPECT_NEAR(at(0.5, channel), (yellow + canvas) / 2, 2) << "channel " << channel;
    }
    EXPECT_GT(at(0.1, 0), 250);
}
