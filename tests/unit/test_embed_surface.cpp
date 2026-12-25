#include <gtest/gtest.h>
#include <spectra/axes3d.hpp>
#include <spectra/embed.hpp>
#include <spectra/spectra_embed_c.h>

#include <spectra/figure_registry.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace spectra;

namespace
{
struct ScreenPoint
{
    float x;
    float y;
};

ScreenPoint data_to_screen(const Axes& ax, double data_x, double data_y)
{
    const auto vp   = ax.viewport();
    const auto xlim = ax.x_limits();
    const auto ylim = ax.y_limits();
    const auto xr   = (xlim.max - xlim.min) != 0.0 ? (xlim.max - xlim.min) : 1.0;
    const auto yr   = (ylim.max - ylim.min) != 0.0 ? (ylim.max - ylim.min) : 1.0;
    const auto nx   = (data_x - xlim.min) / xr;
    const auto ny   = (data_y - ylim.min) / yr;
    return {static_cast<float>(vp.x + nx * vp.w), static_cast<float>(vp.y + (1.0 - ny) * vp.h)};
}
}   // namespace

// ─── Construction ───────────────────────────────────────────────────────────

TEST(EmbedSurface, DefaultConstruction)
{
    EmbedSurface surface;
    EXPECT_TRUE(surface.is_valid());
    EXPECT_EQ(surface.width(), 800u);
    EXPECT_EQ(surface.height(), 600u);
}

TEST(EmbedSurface, CustomDimensions)
{
    EmbedConfig cfg;
    cfg.width  = 1920;
    cfg.height = 1080;
    EmbedSurface surface(cfg);
    EXPECT_TRUE(surface.is_valid());
    EXPECT_EQ(surface.width(), 1920u);
    EXPECT_EQ(surface.height(), 1080u);
}

TEST(EmbedSurface, MoveConstruction)
{
    EmbedSurface a({.width = 400, .height = 300});
    ASSERT_TRUE(a.is_valid());
    EmbedSurface b(std::move(a));
    EXPECT_TRUE(b.is_valid());
    EXPECT_EQ(b.width(), 400u);
    EXPECT_EQ(b.height(), 300u);
}

// ─── Figure Management ──────────────────────────────────────────────────────

TEST(EmbedSurface, CreateFigure)
{
    EmbedSurface surface;
    ASSERT_TRUE(surface.is_valid());

    auto& fig = surface.figure();
    EXPECT_NE(surface.active_figure(), nullptr);
    EXPECT_EQ(surface.active_figure(), &fig);
}

TEST(EmbedSurface, MultipleFigures)
{
    EmbedSurface surface;
    auto&        fig1 = surface.figure();
    auto&        fig2 = surface.figure();

    // First figure auto-activated
    EXPECT_EQ(surface.active_figure(), &fig1);

    // Switch to second
    surface.set_active_figure(&fig2);
    EXPECT_EQ(surface.active_figure(), &fig2);
}

TEST(EmbedSurface, FigureWithSubplot)
{
    EmbedSurface surface;
    auto&        fig = surface.figure();
    auto&        ax  = fig.subplot(1, 1, 1);

    std::vector<float> x = {0, 1, 2, 3, 4};
    std::vector<float> y = {0, 1, 4, 9, 16};
    ax.line(x, y);

    EXPECT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(ax.series().size(), 1u);
}

TEST(EmbedSurface, FigureRegistry)
{
    EmbedSurface surface;
    EXPECT_EQ(surface.figure_registry().count(), 0u);

    surface.figure();
    EXPECT_EQ(surface.figure_registry().count(), 1u);

    surface.figure();
    EXPECT_EQ(surface.figure_registry().count(), 2u);
}

// ─── Rendering ──────────────────────────────────────────────────────────────

TEST(EmbedSurface, RenderToBufferEmpty)
{
    EmbedConfig cfg;
    cfg.width  = 64;
    cfg.height = 64;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();
    fig.subplot(1, 1, 1);

    std::vector<uint8_t> pixels(64 * 64 * 4, 0);
    EXPECT_TRUE(surface.render_to_buffer(pixels.data()));

    // Buffer should have been written to (not all zeros)
    bool any_nonzero = false;
    for (auto p : pixels)
    {
        if (p != 0)
        {
            any_nonzero = true;
            break;
        }
    }
    EXPECT_TRUE(any_nonzero);
}

TEST(EmbedSurface, RenderToBufferWithData)
{
    EmbedConfig cfg;
    cfg.width  = 128;
    cfg.height = 128;
    EmbedSurface       surface(cfg);
    auto&              fig = surface.figure();
    auto&              ax  = fig.subplot(1, 1, 1);
    std::vector<float> x   = {0, 1, 2, 3, 4, 5};
    std::vector<float> y   = {0, 1, 4, 9, 16, 25};
    ax.line(x, y);

    std::vector<uint8_t> pixels(128 * 128 * 4, 0);
    EXPECT_TRUE(surface.render_to_buffer(pixels.data()));

    // Should have non-trivial content
    size_t nonzero = 0;
    for (auto p : pixels)
    {
        if (p != 0)
            nonzero++;
    }
    EXPECT_GT(nonzero, 100u);
}

TEST(EmbedSurface, RenderToBufferNullptr)
{
    EmbedSurface surface;
    surface.figure().subplot(1, 1, 1);
    EXPECT_FALSE(surface.render_to_buffer(nullptr));
}

TEST(EmbedSurface, RenderToBufferNoFigure)
{
    EmbedSurface         surface;
    std::vector<uint8_t> pixels(800 * 600 * 4, 0);
    // No figure created — should fail gracefully
    EXPECT_FALSE(surface.render_to_buffer(pixels.data()));
}

TEST(EmbedSurface, MultipleRenders)
{
    EmbedConfig cfg;
    cfg.width  = 64;
    cfg.height = 64;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();
    fig.subplot(1, 1, 1);

    std::vector<uint8_t> pixels(64 * 64 * 4, 0);

    // Render multiple times without issues
    for (int i = 0; i < 5; i++)
    {
        EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
    }
}

// The msaa option smooths what the shaders do not: the outline of a 3D mesh.
// Also with the ImGui chrome, which draws in the same render pass, and after a
// resize.
TEST(EmbedSurface, MsaaSmoothsMeshEdges)
{
    constexpr uint32_t W = 240, H = 180;
    const auto         render = [](uint32_t msaa, bool chrome)
    {
        EmbedConfig cfg;
        cfg.width             = 100;
        cfg.height            = 100;
        cfg.msaa              = msaa;
        cfg.show_imgui_chrome = chrome;
        EmbedSurface surface(cfg);
        EXPECT_TRUE(surface.is_valid());
        // One triangle: x, y, z, nx, ny, nz per vertex.
        const std::vector<float>
            vertices{0, 0, 0, 0, 0, 1, 1, 0.3f, 0, 0, 0, 1, 0.4f, 1, 0, 0, 0, 1};
        const std::vector<uint32_t> indices{0, 1, 2};
        surface.figure().subplot3d(1, 1, 1).mesh(vertices, indices);
        std::vector<uint8_t> first(100 * 100 * 4, 0);
        EXPECT_TRUE(surface.render_to_buffer(first.data()));
        EXPECT_TRUE(surface.resize(W, H));
        std::vector<uint8_t> pixels(size_t{W} * H * 4, 0);
        EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
        return pixels;
    };
    for (const bool chrome : {false, true})
    {
        const auto plain  = render(1, chrome);
        const auto smooth = render(4, chrome);
        size_t     differ = 0;
        for (size_t i = 0; i < plain.size(); i += 4)
            differ += std::memcmp(&plain[i], &smooth[i], 4) != 0 ? 1 : 0;
        EXPECT_GT(differ, 50u) << "chrome " << chrome;
        EXPECT_LT(differ, size_t{W} * H / 5) << "only edges change; chrome " << chrome;
        // A count no device has falls back to one it has.
        EXPECT_EQ(render(5, chrome), smooth) << "chrome " << chrome;
    }
}

// A 2D figure with text, a legend and markers, scaled for HiDPI, draws with msaa
// as it does without: its shaders smooth their own edges.
TEST(EmbedSurface, MsaaKeepsAScaled2DFigure)
{
    const auto render = [](uint32_t msaa)
    {
        EmbedConfig cfg;
        cfg.width     = 640;
        cfg.height    = 480;
        cfg.dpi_scale = 2.0f;
        cfg.msaa      = msaa;
        EmbedSurface             surface(cfg);
        auto&                    ax = surface.figure().subplot(1, 1, 1);
        const std::vector<float> x{0, 1, 2, 3, 4, 5};
        const std::vector<float> y{0, 1, 4, 9, 16, 25};
        ax.line(x, y).label("line");
        ax.scatter(x, y).label("points");
        ax.title("Title");
        std::vector<uint8_t> pixels(640 * 480 * 4, 0);
        EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
        return pixels;
    };
    const auto plain  = render(1);
    const auto smooth = render(4);
    size_t     far    = 0;
    size_t     drawn  = 0;
    for (size_t i = 0; i < plain.size(); i += 4)
    {
        far += std::abs(int{plain[i]} - int{smooth[i]}) > 64 ? 1 : 0;
        drawn += std::memcmp(&smooth[i], &smooth[0], 4) != 0 ? 1 : 0;
    }
    EXPECT_GT(drawn, 1000u);
    EXPECT_LT(far, plain.size() / 4 / 100) << "pixels that differ clearly";
}

// Unchanged data must not be re-uploaded every frame (render_figure_content
// uploads only dirty series), and data changes must still reach the GPU.
TEST(EmbedSurface, StaticRerenderIsStable)
{
    EmbedConfig cfg;
    cfg.width  = 320;
    cfg.height = 200;
    EmbedSurface       surface(cfg);
    auto&              ax   = surface.figure().subplot(1, 1, 1);
    std::vector<float> x    = {0, 1, 2, 3, 4, 5};
    std::vector<float> y    = {0, 1, 4, 9, 16, 25};
    auto&              line = ax.line(x, y);

    std::vector<uint8_t> first(320 * 200 * 4, 0);
    std::vector<uint8_t> again(320 * 200 * 4, 0);
    ASSERT_TRUE(surface.render_to_buffer(first.data()));
    EXPECT_FALSE(line.is_dirty());
    ASSERT_TRUE(surface.render_to_buffer(again.data()));
    EXPECT_FALSE(line.is_dirty());
    EXPECT_EQ(first, again);
}

TEST(EmbedSurface, DataChangeReachesGpu)
{
    EmbedConfig cfg;
    cfg.width  = 320;
    cfg.height = 200;
    EmbedSurface       surface(cfg);
    auto&              ax   = surface.figure().subplot(1, 1, 1);
    std::vector<float> x    = {0, 1, 2, 3, 4, 5};
    std::vector<float> up   = {0, 1, 2, 3, 4, 5};
    std::vector<float> down = {5, 4, 3, 2, 1, 0};
    auto&              line = ax.line(x, up);
    ax.xlim(0.0f, 5.0f);
    ax.ylim(0.0f, 5.0f);

    std::vector<uint8_t> before(320 * 200 * 4, 0);
    std::vector<uint8_t> changed(320 * 200 * 4, 0);
    std::vector<uint8_t> restored(320 * 200 * 4, 0);
    ASSERT_TRUE(surface.render_to_buffer(before.data()));

    line.set_y(down);
    ASSERT_TRUE(surface.render_to_buffer(changed.data()));
    EXPECT_NE(before, changed);

    line.set_y(up);
    ASSERT_TRUE(surface.render_to_buffer(restored.data()));
    EXPECT_EQ(before, restored);
}

// ─── Resize ─────────────────────────────────────────────────────────────────

TEST(EmbedSurface, Resize)
{
    EmbedConfig cfg;
    cfg.width  = 100;
    cfg.height = 100;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();
    fig.subplot(1, 1, 1);

    EXPECT_TRUE(surface.resize(200, 150));
    EXPECT_EQ(surface.width(), 200u);
    EXPECT_EQ(surface.height(), 150u);

    std::vector<uint8_t> pixels(200 * 150 * 4, 0);
    EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
}

TEST(EmbedSurface, ResizeToZero)
{
    EmbedSurface surface;
    EXPECT_FALSE(surface.resize(0, 0));
    EXPECT_FALSE(surface.resize(100, 0));
    EXPECT_FALSE(surface.resize(0, 100));
    // Original dimensions preserved
    EXPECT_EQ(surface.width(), 800u);
    EXPECT_EQ(surface.height(), 600u);
}

TEST(EmbedSurface, ResizeSameDimensions)
{
    EmbedConfig cfg;
    cfg.width  = 400;
    cfg.height = 300;
    EmbedSurface surface(cfg);
    // Same size = no-op, returns true
    EXPECT_TRUE(surface.resize(400, 300));
}

TEST(EmbedSurface, ResizeThenRender)
{
    EmbedConfig cfg;
    cfg.width  = 64;
    cfg.height = 64;
    EmbedSurface       surface(cfg);
    auto&              fig = surface.figure();
    auto&              ax  = fig.subplot(1, 1, 1);
    std::vector<float> x   = {0, 1, 2, 3};
    std::vector<float> y   = {0, 1, 4, 9};
    ax.line(x, y);

    // Render at original size
    std::vector<uint8_t> pixels1(64 * 64 * 4);
    EXPECT_TRUE(surface.render_to_buffer(pixels1.data()));

    // Resize up
    EXPECT_TRUE(surface.resize(128, 96));

    // Render at new size
    std::vector<uint8_t> pixels2(128 * 96 * 4);
    EXPECT_TRUE(surface.render_to_buffer(pixels2.data()));
}

// ─── Input Forwarding ───────────────────────────────────────────────────────

TEST(EmbedSurface, InjectMouseMove)
{
    EmbedConfig cfg;
    cfg.width  = 200;
    cfg.height = 200;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();
    fig.subplot(1, 1, 1);

    // Should not crash
    surface.inject_mouse_move(100.0f, 100.0f);
    surface.inject_mouse_move(150.0f, 50.0f);
}

TEST(EmbedSurface, InjectMouseButton)
{
    EmbedConfig cfg;
    cfg.width  = 200;
    cfg.height = 200;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();
    fig.subplot(1, 1, 1);

    // Simulate left press + release
    surface.inject_mouse_button(embed::MOUSE_BUTTON_LEFT, embed::ACTION_PRESS, 0, 100.0f, 100.0f);
    surface.inject_mouse_move(120.0f, 110.0f);
    surface.inject_mouse_button(embed::MOUSE_BUTTON_LEFT, embed::ACTION_RELEASE, 0, 120.0f, 110.0f);
}

TEST(EmbedSurface, InjectScroll)
{
    EmbedConfig cfg;
    cfg.width  = 200;
    cfg.height = 200;
    EmbedSurface       surface(cfg);
    auto&              fig = surface.figure();
    auto&              ax  = fig.subplot(1, 1, 1);
    std::vector<float> x   = {0, 1, 2, 3, 4};
    std::vector<float> y   = {0, 1, 4, 9, 16};
    ax.line(x, y);

    // Scroll to zoom — should not crash
    surface.inject_scroll(0.0f, 1.0f, 100.0f, 100.0f);
    surface.inject_scroll(0.0f, -1.0f, 100.0f, 100.0f);
}

TEST(EmbedSurface, InjectKey)
{
    EmbedSurface surface;
    surface.figure().subplot(1, 1, 1);

    // Key press/release — should not crash
    surface.inject_key(embed::KEY_R, embed::ACTION_PRESS, 0);
    surface.inject_key(embed::KEY_R, embed::ACTION_RELEASE, 0);
}

TEST(EmbedSurface, InjectChar)
{
    EmbedSurface surface;
    surface.figure().subplot(1, 1, 1);
    // Should not crash (currently a no-op)
    surface.inject_char('a');
    surface.inject_char(0x00E9);   // é
}

TEST(EmbedSurface, Update)
{
    EmbedSurface surface;
    surface.figure().subplot(1, 1, 1);
    // Advance animations — should not crash
    surface.update(0.016f);
    surface.update(0.016f);
    surface.update(0.016f);
}

// ─── Properties ─────────────────────────────────────────────────────────────

TEST(EmbedSurface, DpiScale)
{
    EmbedConfig cfg;
    cfg.dpi_scale = 2.0f;
    EmbedSurface surface(cfg);
    EXPECT_FLOAT_EQ(surface.dpi_scale(), 2.0f);

    surface.set_dpi_scale(1.5f);
    EXPECT_FLOAT_EQ(surface.dpi_scale(), 1.5f);
}

// dpi_scale is framebuffer pixels per logical pixel: an 800x600 surface at 2x
// lays the figure out like a 400x300 one and draws it twice as large, so text
// and margins keep their apparent size (HiDPI, e.g. a notebook on Retina).
TEST(EmbedSurface, DpiScaleLaysOutInLogicalPixels)
{
    const std::vector<float> x = {0, 1, 2, 3};
    const std::vector<float> y = {0, 1, 4, 9};

    EmbedConfig lo;
    lo.width  = 400;
    lo.height = 300;
    EmbedSurface s1(lo);
    auto&        ax1 = s1.figure().subplot(1, 1, 1);
    ax1.line(x, y);
    std::vector<uint8_t> px1(400 * 300 * 4);
    ASSERT_TRUE(s1.render_to_buffer(px1.data()));

    EmbedConfig hi;
    hi.width     = 800;
    hi.height    = 600;
    hi.dpi_scale = 2.0f;
    EmbedSurface s2(hi);
    auto&        fig2 = s2.figure();
    auto&        ax2  = fig2.subplot(1, 1, 1);
    ax2.line(x, y);
    std::vector<uint8_t> px2(800 * 600 * 4);
    ASSERT_TRUE(s2.render_to_buffer(px2.data()));

    EXPECT_EQ(fig2.width(), 400u);
    EXPECT_EQ(fig2.height(), 300u);
    EXPECT_NEAR(ax2.viewport().x, ax1.viewport().x, 0.5f);
    EXPECT_NEAR(ax2.viewport().y, ax1.viewport().y, 0.5f);
    EXPECT_NEAR(ax2.viewport().w, ax1.viewport().w, 0.5f);
    EXPECT_NEAR(ax2.viewport().h, ax1.viewport().h, 0.5f);

    // Drawn at 2x, the plot area reaches across the whole framebuffer.
    const auto vp       = ax2.viewport();
    const int  right_px = static_cast<int>((vp.x + vp.w) * 2.0f);
    EXPECT_LE(right_px, 800);
    EXPECT_GT(right_px, 600);   // a 1x layout would end near x = 400

    // Changing the scale at run time re-lays out at the next render.
    s2.set_dpi_scale(1.0f);
    ASSERT_TRUE(s2.render_to_buffer(px2.data()));
    EXPECT_EQ(fig2.width(), 800u);
}

TEST(EmbedSurface, CursorDataMapsFramebufferPixelsAtDpiScale)
{
    EmbedConfig cfg;
    cfg.width     = 800;
    cfg.height    = 600;
    cfg.dpi_scale = 2.0f;
    EmbedSurface surface(cfg);
    auto&        ax = surface.figure().subplot(1, 1, 1);
    ax.line(std::vector<float>{0, 1, 2, 3}, std::vector<float>{0, 1, 4, 9});
    ax.xlim(0.0, 3.0);
    ax.ylim(0.0, 9.0);
    std::vector<uint8_t> px(800 * 600 * 4);
    ASSERT_TRUE(surface.render_to_buffer(px.data()));

    double dx = 0.0;
    double dy = 0.0;
    surface.inject_mouse_move(1.0f, 1.0f);   // top-left corner: outside the axes
    EXPECT_FALSE(surface.cursor_data(dx, dy));

    // Input arrives in framebuffer pixels: twice the logical position.
    const ScreenPoint p = data_to_screen(ax, 1.5, 6.0);
    surface.inject_mouse_move(p.x * 2.0f, p.y * 2.0f);
    ASSERT_TRUE(surface.cursor_data(dx, dy));
    EXPECT_NEAR(dx, 1.5, 0.05);
    EXPECT_NEAR(dy, 6.0, 0.1);
}

TEST(EmbedCApi, CursorData)
{
    SpectraEmbed* s = spectra_embed_create(400, 300);
    ASSERT_NE(s, nullptr);
    double x = 0.0;
    double y = 0.0;
    EXPECT_EQ(spectra_embed_get_cursor_data(nullptr, &x, &y), 0);
    EXPECT_EQ(spectra_embed_get_cursor_data(s, nullptr, &y), 0);
    SpectraFigure* fig  = spectra_embed_figure(s);
    SpectraAxes*   ax   = spectra_figure_subplot(fig, 1, 1, 1);
    const float    xs[] = {0.0f, 10.0f};
    const float    ys[] = {0.0f, 10.0f};
    spectra_axes_line(ax, xs, ys, 2, "l");
    std::vector<uint8_t> px(400 * 300 * 4);
    ASSERT_EQ(spectra_embed_render(s, px.data()), 1);
    spectra_embed_mouse_move(s, 200.0f, 150.0f);   // centre: inside the axes
    EXPECT_EQ(spectra_embed_get_cursor_data(s, &x, &y), 1);
    EXPECT_GT(x, 0.0);
    EXPECT_LT(x, 10.0);
    spectra_embed_destroy(s);
}

TEST(EmbedSurface, BackgroundAlpha)
{
    EmbedConfig cfg;
    cfg.background_alpha = 0.0f;
    EmbedSurface surface(cfg);
    EXPECT_FLOAT_EQ(surface.background_alpha(), 0.0f);

    surface.set_background_alpha(0.5f);
    EXPECT_FLOAT_EQ(surface.background_alpha(), 0.5f);
}

// The background is as transparent as asked for, with straight colour; the
// plot itself stays opaque.
TEST(EmbedSurface, BackgroundAlphaReachesThePixels)
{
    EmbedConfig cfg;
    cfg.width  = 320;
    cfg.height = 240;
    EmbedSurface surface(cfg);
    if (!surface.is_valid())
        GTEST_SKIP() << "No Vulkan device";
    auto&                    fig = surface.figure();
    const std::vector<float> x   = {0.0f, 1.0f};
    const std::vector<float> y   = {0.5f, 0.5f};
    auto&                    ax  = fig.subplot(1, 1, 1);
    ax.line(x, y).color(rgb(1.0f, 0.0f, 0.0f)).width(9.0f);
    ax.xlim(0.0f, 1.0f);
    ax.ylim(0.0f, 1.0f);

    std::vector<uint8_t> pixels(320 * 240 * 4);
    const auto           render = [&](float alpha)
    {
        surface.set_background_alpha(alpha);
        EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
    };
    const auto near = [](int a, int b) { return std::abs(a - b) <= 2; };
    render(1.0f);
    const uint8_t opaque[4] = {pixels[0], pixels[1], pixels[2], pixels[3]};
    EXPECT_EQ(opaque[3], 255);

    render(0.0f);
    EXPECT_EQ(pixels[3], 0);
    const auto   vp = ax.viewport();
    const size_t mid =
        (static_cast<size_t>(vp.y + vp.h * 0.5f) * 320 + static_cast<size_t>(vp.x + vp.w * 0.45f))
        * 4;
    EXPECT_GT(pixels[mid + 3], 250);
    EXPECT_GT(pixels[mid], 250);
    EXPECT_LT(pixels[mid + 1], 5);

    render(0.5f);
    EXPECT_NEAR(pixels[3], 128, 1);
    for (int c = 0; c < 3; ++c)
        EXPECT_TRUE(near(pixels[c], opaque[c])) << "channel " << c;
    EXPECT_GT(pixels[mid + 3], 250);

    render(1.0f);
    EXPECT_EQ(pixels[3], 255);
    EXPECT_EQ(pixels[0], opaque[0]);
}

// ─── Vulkan Interop ─────────────────────────────────────────────────────────

TEST(EmbedSurface, RenderToImageNotEnabled)
{
    EmbedSurface surface;
    surface.figure().subplot(1, 1, 1);

    VulkanInteropInfo interop;
    // Should fail — interop not enabled
    EXPECT_FALSE(surface.render_to_image(interop));
}

// ─── Callbacks ──────────────────────────────────────────────────────────────

TEST(EmbedSurface, RedrawCallback)
{
    EmbedConfig cfg;
    cfg.width  = 400;
    cfg.height = 300;
    EmbedSurface surface(cfg);
    if (!surface.is_valid())
        GTEST_SKIP() << "No Vulkan device";
    auto& ax = surface.figure().subplot(1, 1, 1);
    ax.xlim(0.0f, 1.0f);
    ax.ylim(0.0f, 1.0f);
    std::vector<uint8_t> pixels(400 * 300 * 4);
    ASSERT_TRUE(surface.render_to_buffer(pixels.data()));

    int calls = 0;
    surface.set_redraw_callback([&]() { ++calls; });
    const auto asked = [&] { return std::exchange(calls, 0) > 0; };
    EXPECT_FALSE(asked());

    // Nothing in a plot without the UI follows the bare pointer.
    surface.inject_mouse_move(200.0f, 150.0f);
    surface.update(0.016f);
    EXPECT_FALSE(asked());

    surface.inject_scroll(0.0f, 1.0f, 200.0f, 150.0f);
    EXPECT_TRUE(asked());
    // The zoom ends, and the host is left alone.
    for (int i = 0; i < 300; ++i)
        surface.update(0.016f);
    calls = 0;
    surface.update(0.016f);
    EXPECT_FALSE(asked());

    surface.inject_mouse_button(embed::MOUSE_BUTTON_LEFT, embed::ACTION_PRESS, 0, 200.0f, 150.0f);
    calls = 0;
    surface.inject_mouse_move(230.0f, 160.0f);
    EXPECT_TRUE(asked()) << "a drag moves the plot";
    surface.inject_mouse_button(embed::MOUSE_BUTTON_LEFT, embed::ACTION_RELEASE, 0, 230.0f, 160.0f);
    calls = 0;

    surface.set_theme("light");
    EXPECT_TRUE(asked());
    surface.set_background_alpha(0.5f);
    EXPECT_TRUE(asked());
    surface.set_show_legend(false);
    EXPECT_TRUE(asked());
    ASSERT_TRUE(surface.resize(200, 150));
    EXPECT_TRUE(asked());
    surface.set_frame_callback([](float, float) {});
    surface.update(0.016f);
    EXPECT_TRUE(asked());

    // A host that draws inside the callback.
    surface.set_redraw_callback(
        [&]()
        {
            ++calls;
            EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
            surface.update(0.016f);   // the frame callback asks again
        });
    surface.set_theme("dark");
    EXPECT_EQ(calls, 2);   // reported once more, and not for ever
}

TEST(EmbedSurface, AnAnimationEndsInAHostThatPaintsInsideTheCallback)
{
    EmbedConfig cfg;
    cfg.width             = 900;
    cfg.height            = 600;
    cfg.show_imgui_chrome = true;
    cfg.show_inspector    = false;
    EmbedSurface surface(cfg);
    if (!surface.is_valid())
        GTEST_SKIP() << "No Vulkan device";
    surface.figure().subplot(1, 1, 1);
    std::vector<uint8_t> pixels(900 * 600 * 4);
    for (int i = 0; i < 60; ++i)
        ASSERT_TRUE(surface.render_to_buffer(pixels.data()));

    int calls = 0;
    int depth = 0;
    surface.set_redraw_callback(
        [&]()
        {
            EXPECT_EQ(++depth, 1);
            ++calls;
            EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
            surface.update(0.016f);
            --depth;
        });
    surface.set_show_inspector(true);   // the panel slides in
    EXPECT_GT(calls, 2);
    EXPECT_LT(calls, 1000);

    // It is over, and the last picture shows its end.
    calls = 0;
    for (int i = 0; i < 10; ++i)
        surface.update(0.016f);
    EXPECT_EQ(calls, 0);
    std::vector<uint8_t> after(pixels.size());
    ASSERT_TRUE(surface.render_to_buffer(after.data()));
    EXPECT_TRUE(after == pixels);
}

// The panels slide to their places over the first pictures.
TEST(EmbedSurface, TheUiMovesByTheTimeOfTheHost)
{
    const auto pictures_until_still = [](float dt)
    {
        EmbedConfig cfg;
        cfg.width             = 400;
        cfg.height            = 300;
        cfg.show_imgui_chrome = true;
        EmbedSurface surface(cfg);
        if (!surface.is_valid())
            return 0;
        surface.figure().subplot(1, 1, 1);
        std::vector<uint8_t> pixels(400 * 300 * 4);
        bool                 asked = false;
        surface.set_redraw_callback([&]() { asked = true; });
        int pictures = 0;
        do
        {
            asked = false;
            surface.update(dt);
            EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
            surface.update(0.0f);
        } while (asked && ++pictures < 1000);
        return pictures;
    };
    const int at_30 = pictures_until_still(1.0f / 30.0f);
    if (at_30 == 0)
        GTEST_SKIP() << "No Vulkan device, or nothing moves";
    const int at_120 = pictures_until_still(1.0f / 120.0f);
    EXPECT_GT(at_120, 2 * at_30) << at_30 << " pictures at 30 fps";
}

TEST(EmbedSurface, TooltipCallback)
{
    EmbedConfig cfg;
    cfg.width             = 400;
    cfg.height            = 300;
    cfg.show_imgui_chrome = true;
    EmbedSurface surface(cfg);
    if (!surface.is_valid())
        GTEST_SKIP() << "No Vulkan device";
    const std::vector<float> x  = {1.0f, 2.0f, 3.0f};
    const std::vector<float> y  = {2.0f, 4.0f, 3.0f};
    auto&                    ax = surface.figure().subplot(1, 1, 1);
    ax.line(x, y).label("speed");
    ax.xlim(0.0f, 4.0f);
    ax.ylim(0.0f, 6.0f);
    std::string text = "unset";
    float       tx   = 0.0f;
    surface.set_tooltip_callback(
        [&](const std::string& t, float px, float)
        {
            text = t;
            tx   = px;
        });
    std::vector<uint8_t> pixels(400 * 300 * 4);
    // The panels slide to their places over the first frames: a host that draws
    // when asked to draws them all.
    bool asked = false;
    surface.set_redraw_callback([&]() { asked = true; });
    int frames = 0;
    do
    {
        asked = false;
        ASSERT_TRUE(surface.render_to_buffer(pixels.data()));
        surface.update(0.016f);
    } while (asked && ++frames < 1000);
    EXPECT_GT(frames, 1);
    EXPECT_LT(frames, 1000);
    const ScreenPoint at = data_to_screen(ax, 2.0, 4.0);
    surface.inject_mouse_move(at.x, at.y);
    ASSERT_TRUE(surface.render_to_buffer(pixels.data()));
    EXPECT_EQ(text.rfind("speed\n", 0), 0u) << text;
    EXPECT_NE(text.find(": 4"), std::string::npos) << text;
    EXPECT_NEAR(tx, at.x, 1.5f);
    const ScreenPoint away = data_to_screen(ax, 2.0, 1.0);
    surface.inject_mouse_move(away.x, away.y);
    ASSERT_TRUE(surface.render_to_buffer(pixels.data()));
    EXPECT_EQ(text, "");
}

TEST(EmbedSurface, CursorChangeCallback)
{
    EmbedSurface surface;
    CursorShape  last_shape = CursorShape::Arrow;
    surface.set_cursor_change_callback([&](CursorShape s) { last_shape = s; });
    // Callback stored — cursor changes happen during input handling
    EXPECT_EQ(last_shape, CursorShape::Arrow);
}

TEST(EmbedSurface, InteractiveCallbacksViaDeterministicInputSimulation)
{
    int point_calls  = 0;
    int series_calls = 0;
    int hover_calls  = 0;
    int view_calls   = 0;

    bool                       point_hit  = false;
    bool                       series_hit = false;
    bool                       hover_hit  = false;
    std::optional<size_t>      hover_pi;
    std::optional<double>      hover_x;
    std::optional<double>      hover_y;
    std::optional<ScreenPoint> hovered_screen;

    EmbedConfig cfg;
    cfg.width             = 400;
    cfg.height            = 300;
    cfg.show_imgui_chrome = true;

    auto* surface = new EmbedSurface(cfg);
    ASSERT_TRUE(surface->is_valid());
    auto&              fig = surface->figure();
    auto&              ax  = fig.subplot(1, 1, 1);
    std::vector<float> x   = {1.0f, 2.0f, 3.0f};
    std::vector<float> y   = {2.0f, 3.0f, 6.0f};
    ax.line(x, y);
    ax.xlim(1.0f, 3.0f);
    ax.ylim(2.0f, 6.0f);

    surface->set_on_point_selected(
        [&](int ai, int si, std::size_t pi, double, double)
        {
            (void)ai;
            (void)si;
            ++point_calls;
            point_hit = hover_pi.has_value() && pi == *hover_pi;
        });
    surface->set_on_series_selected(
        [&](int ai, int si)
        {
            (void)ai;
            (void)si;
            ++series_calls;
            series_hit = true;
        });
    surface->set_on_hover(
        [&](int /* ai */, int /* si */, std::size_t pi, double hx, double hy)
        {
            ++hover_calls;
            if (pi != 0u || hx != 0.0 || hy != 0.0)
            {
                hover_hit = true;
                hover_pi  = pi;
                hover_x   = hx;
                hover_y   = hy;
            }
        });
    surface->set_on_view_changed([&](double, double, double, double) { ++view_calls; });

    std::vector<uint8_t> pixels(cfg.width * cfg.height * 4, 0);
    ASSERT_TRUE(surface->render_to_buffer(pixels.data()));
    EXPECT_GE(view_calls, 1);

    const auto        vp = ax.viewport();
    const ScreenPoint probe{
        static_cast<float>(vp.x + vp.w * 0.5f),
        static_cast<float>(vp.y + vp.h * 0.5f),
    };
    surface->inject_mouse_move(probe.x, probe.y);
    ASSERT_TRUE(surface->render_to_buffer(pixels.data()));
    EXPECT_GE(hover_calls, 1);
    EXPECT_TRUE(hover_hit);
    ASSERT_TRUE(hover_x.has_value());
    ASSERT_TRUE(hover_y.has_value());
    hovered_screen = data_to_screen(ax, *hover_x, *hover_y);
    surface->inject_mouse_button(embed::MOUSE_BUTTON_LEFT,
                                 embed::ACTION_PRESS,
                                 0,
                                 hovered_screen->x,
                                 hovered_screen->y);
    surface->inject_mouse_button(embed::MOUSE_BUTTON_LEFT,
                                 embed::ACTION_RELEASE,
                                 0,
                                 hovered_screen->x,
                                 hovered_screen->y);
    EXPECT_GE(point_calls, 1);
    EXPECT_GE(series_calls, 1);
    EXPECT_TRUE(point_hit);
    EXPECT_TRUE(series_hit);

    const int view_calls_before_zoom = view_calls;
    surface->inject_scroll(0.0f, 1.0f, probe.x, probe.y);
    ASSERT_TRUE(surface->render_to_buffer(pixels.data()));
    EXPECT_GT(view_calls, view_calls_before_zoom);
}

// ─── Advanced ───────────────────────────────────────────────────────────────

TEST(EmbedSurface, BackendAccess)
{
    EmbedSurface surface;
    EXPECT_NE(surface.backend(), nullptr);
    EXPECT_NE(surface.renderer(), nullptr);
}

// ─── Edge Cases ─────────────────────────────────────────────────────────────

TEST(EmbedSurface, InputOnUninitializedSurface)
{
    EmbedSurface surface;
    // No figure, no axes — input calls should not crash
    surface.inject_mouse_move(50.0f, 50.0f);
    surface.inject_mouse_button(0, 1, 0, 50.0f, 50.0f);
    surface.inject_scroll(0, 1, 50, 50);
    surface.inject_key(embed::KEY_A, embed::ACTION_PRESS, 0);
    surface.inject_char('x');
    surface.update(0.016f);
}

TEST(EmbedSurface, RenderAfterSetActiveNull)
{
    EmbedConfig cfg;
    cfg.width  = 64;
    cfg.height = 64;
    EmbedSurface surface(cfg);
    surface.figure().subplot(1, 1, 1);

    surface.set_active_figure(nullptr);
    std::vector<uint8_t> pixels(64 * 64 * 4);
    // No active figure — render should fail gracefully
    EXPECT_FALSE(surface.render_to_buffer(pixels.data()));
}

TEST(EmbedSurface, RenderWith3DSubplot)
{
    EmbedConfig cfg;
    cfg.width  = 64;
    cfg.height = 64;
    EmbedSurface surface(cfg);
    auto&        fig  = surface.figure();
    auto&        ax3d = fig.subplot3d(1, 1, 1);

    std::vector<float> x = {0, 1, 2};
    std::vector<float> y = {0, 1, 2};
    std::vector<float> z = {0, 1, 4};
    ax3d.scatter3d(x, y, z);

    std::vector<uint8_t> pixels(64 * 64 * 4, 0);
    EXPECT_TRUE(surface.render_to_buffer(pixels.data()));
}

// ─── C API ──────────────────────────────────────────────────────────────────

TEST(EmbedCApi, CreateDestroy)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(spectra_embed_is_valid(s), 1);
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, HandlesRemainStableWhenPoolsGrow)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);

    SpectraFigure* first_figure = spectra_embed_figure(s);
    ASSERT_NE(first_figure, nullptr);
    for (int i = 0; i < 1024; ++i)
        ASSERT_NE(spectra_embed_figure(s), nullptr);

    SpectraAxes* first_axes = spectra_figure_subplot(first_figure, 1, 1, 1);
    ASSERT_NE(first_axes, nullptr);
    for (int i = 0; i < 1024; ++i)
        ASSERT_NE(spectra_figure_subplot(first_figure, 1, 1, 1), nullptr);

    const std::vector<float> x  = {0.0f, 1.0f};
    const std::vector<float> y  = {0.0f, 1.0f};
    SpectraSeries* first_series = spectra_axes_line(first_axes, x.data(), y.data(), 2, nullptr);
    ASSERT_NE(first_series, nullptr);
    for (int i = 0; i < 1024; ++i)
        ASSERT_NE(spectra_axes_line(first_axes, x.data(), y.data(), 2, nullptr), nullptr);

    spectra_series_set_opacity(first_series, 0.5f);
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, CapacityHandlesMismatchedCoordinates)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);
    SpectraFigure* figure = spectra_embed_figure(s);
    ASSERT_NE(figure, nullptr);
    SpectraAxes* axes = spectra_figure_subplot(figure, 1, 1, 1);
    ASSERT_NE(axes, nullptr);

    const std::vector<float> initial = {0.0f};
    SpectraSeries* series = spectra_axes_line(axes, initial.data(), initial.data(), 1, nullptr);
    ASSERT_NE(series, nullptr);

    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    spectra_series_set_x(series, x.data(), static_cast<uint32_t>(x.size()));
    spectra_series_set_capacity(series, 2);

    spectra_embed_destroy(s);
}

TEST(EmbedCApi, CreateExWithTheme)
{
    SpectraEmbed* s = spectra_embed_create_ex(64, 64, "dark", 1.0f, 1, 1.0f);
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(spectra_embed_is_valid(s), 1);
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, CreateExNullTheme)
{
    SpectraEmbed* s = spectra_embed_create_ex(64, 64, nullptr, 1.0f, 1, 1.0f);
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(spectra_embed_is_valid(s), 1);
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, BackgroundAlpha)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);
    spectra_embed_set_background_alpha(s, 0.5f);
    EXPECT_FLOAT_EQ(spectra_embed_get_background_alpha(s), 0.5f);
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, HistogramSeries)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);

    SpectraFigure* fig = spectra_embed_figure(s);
    ASSERT_NE(fig, nullptr);
    SpectraAxes* ax = spectra_figure_subplot(fig, 1, 1, 1);
    ASSERT_NE(ax, nullptr);

    std::vector<float> values = {1, 2, 2, 3, 3, 3, 4, 4, 5};
    SpectraSeries*     series =
        spectra_axes_histogram(ax, values.data(), static_cast<uint32_t>(values.size()), 5, "hist");
    EXPECT_NE(series, nullptr);

    spectra_embed_destroy(s);
}

TEST(EmbedCApi, BarSeries)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);

    SpectraFigure* fig = spectra_embed_figure(s);
    ASSERT_NE(fig, nullptr);
    SpectraAxes* ax = spectra_figure_subplot(fig, 1, 1, 1);
    ASSERT_NE(ax, nullptr);

    std::vector<float> pos     = {1, 2, 3, 4};
    std::vector<float> heights = {10, 20, 15, 25};
    SpectraSeries*     series =
        spectra_axes_bar(ax, pos.data(), heights.data(), static_cast<uint32_t>(pos.size()), "bar");
    EXPECT_NE(series, nullptr);

    spectra_embed_destroy(s);
}

TEST(EmbedCApi, AutoFit)
{
    SpectraEmbed* s = spectra_embed_create(64, 64);
    ASSERT_NE(s, nullptr);

    SpectraFigure* fig = spectra_embed_figure(s);
    ASSERT_NE(fig, nullptr);
    SpectraAxes* ax = spectra_figure_subplot(fig, 1, 1, 1);
    ASSERT_NE(ax, nullptr);

    std::vector<float> x = {0, 1, 2};
    std::vector<float> y = {0, 1, 4};
    spectra_axes_line(ax, x.data(), y.data(), static_cast<uint32_t>(x.size()), nullptr);
    spectra_axes_auto_fit(ax);   // Must not crash

    spectra_embed_destroy(s);
}

// ─── Subplot title placement (issue #105) ──────────────────────────────────

namespace
{
// First row (from the top) in columns [x0, x1) whose pixels differ from the
// background colour, or -1 if the column band is empty.
int first_ink_row(const std::vector<uint8_t>& px, int w, int h, int x0, int x1)
{
    const uint8_t* bg = px.data();   // top-left pixel is plain figure background
    for (int y = 0; y < h; ++y)
    {
        for (int x = std::max(0, x0); x < std::min(w, x1); ++x)
        {
            const uint8_t* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
            const int d = std::abs(p[0] - bg[0]) + std::abs(p[1] - bg[1]) + std::abs(p[2] - bg[2]);
            if (d > 60)
                return y;
        }
    }
    return -1;
}
}   // namespace

TEST(EmbedSurface, TitlesOf2DAnd3DSubplotsShareARow)
{
    constexpr int W = 800;
    constexpr int H = 400;
    EmbedConfig   cfg;
    cfg.width  = W;
    cfg.height = H;
    EmbedSurface surface(cfg);
    auto&        fig = surface.figure();

    std::vector<float> x = {0, 1, 2, 3}, y = {0, 1, 0, 1}, z = {1, 0, 1, 0};
    auto&              ax2 = fig.subplot(1, 2, 1);
    ax2.line(x, y);
    ax2.title("Title");
    auto& ax3 = fig.subplot3d(1, 2, 2);
    ax3.line3d(x, y, z);
    ax3.title("Title");

    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4, 0);
    ASSERT_TRUE(surface.render_to_buffer(px.data()));

    // Narrow band around each subplot's centre: only the title is drawn above
    // the plot box there.
    const auto vp2 = ax2.viewport();
    const auto vp3 = ax3.viewport();
    const int  c2  = static_cast<int>(vp2.x + vp2.w * 0.5f);
    const int  c3  = static_cast<int>(vp3.x + vp3.w * 0.5f);
    const int  t2  = first_ink_row(px, W, H, c2 - 15, c2 + 15);
    const int  t3  = first_ink_row(px, W, H, c3 - 15, c3 + 15);
    ASSERT_GE(t2, 0);
    ASSERT_GE(t3, 0);
    // Both titles sit above their viewport, on the same row.
    EXPECT_LT(t2, static_cast<int>(vp2.y));
    EXPECT_LT(t3, static_cast<int>(vp3.y));
    EXPECT_LE(std::abs(t2 - t3), 2) << "2D title top " << t2 << ", 3D title top " << t3;
}

namespace
{
struct CSurface
{
    SpectraEmbed*  embed  = spectra_embed_create(400, 300);
    SpectraFigure* figure = spectra_embed_figure(embed);
    SpectraAxes*   axes   = spectra_figure_subplot(figure, 1, 1, 1);
    ~CSurface() { spectra_embed_destroy(embed); }

    std::vector<uint8_t> picture() const
    {
        std::vector<uint8_t> pixels(400 * 300 * 4);
        EXPECT_EQ(spectra_embed_render(embed, pixels.data()), 1);
        return pixels;
    }
};
}   // namespace

TEST(EmbedCApi, UnixTimesKeepTheirSeconds)
{
    const double              t0 = 1766480523.0;
    const std::vector<double> x  = {t0, t0 + 0.5, t0 + 1.0, t0 + 1.5};
    const std::vector<double> y  = {1.0, 2.0, 3.0, 4.0};
    for (const bool scatter : {false, true})
    {
        CSurface       s;
        SpectraSeries* series = scatter
                                    ? spectra_axes_scatter_f64(s.axes, x.data(), y.data(), 4, "a")
                                    : spectra_axes_line_f64(s.axes, x.data(), y.data(), 4, "a");
        ASSERT_NE(series, nullptr);
        double lo = 0.0, hi = 0.0;
        ASSERT_EQ(spectra_axes_get_xlim(s.axes, &lo, &hi), 1);
        EXPECT_NEAR(lo, t0, 0.5);
        EXPECT_NEAR(hi, t0 + 1.5, 0.5);

        // A live series: only the newest points stay.
        spectra_series_set_capacity(series, 3);
        spectra_series_append_xy_f64(series, t0 + 100.0, 5.0);
        const std::vector<double> more = {t0 + 101.0, t0 + 102.0};
        spectra_series_append_data_f64(series, more.data(), y.data(), 2);
        ASSERT_EQ(spectra_axes_get_xlim(s.axes, &lo, &hi), 1);
        EXPECT_NEAR(lo, t0 + 100.0, 0.5);
        EXPECT_NEAR(hi, t0 + 102.0, 0.5);

        // New data in float, after a series of doubles, is absolute too.
        const std::vector<float> xf = {1.0f, 2.0f};
        spectra_series_set_data(series, xf.data(), xf.data(), 2);
        spectra_series_append_xy(series, 3.0f, 3.0f);
        ASSERT_EQ(spectra_axes_get_xlim(s.axes, &lo, &hi), 1);
        EXPECT_NEAR(lo, 1.0, 0.5);
        EXPECT_NEAR(hi, 3.0, 0.5);

        spectra_series_set_data_f64(series, x.data(), y.data(), 4);
        ASSERT_EQ(spectra_axes_get_xlim(s.axes, &lo, &hi), 1);
        EXPECT_NEAR(lo, t0, 0.5);
        spectra_axes_set_xlim_f64(s.axes, t0 + 0.25, t0 + 0.75);
        ASSERT_EQ(spectra_axes_get_xlim(s.axes, &lo, &hi), 1);
        EXPECT_EQ(lo, t0 + 0.25);
        EXPECT_EQ(hi, t0 + 0.75);
    }
}

TEST(EmbedCApi, WrongArgumentsLeaveAMessage)
{
    CSurface    s;
    const float v = 1.0f;
    EXPECT_EQ(spectra_axes_line(nullptr, &v, &v, 1, nullptr), nullptr);
    EXPECT_STRNE(spectra_last_error(), "");

    EXPECT_NE(spectra_axes_line(s.axes, &v, &v, 1, nullptr), nullptr);
    EXPECT_STREQ(spectra_last_error(), "");

    SpectraAxes* cube = spectra_figure_subplot3d(s.figure, 1, 2, 2);
    ASSERT_NE(cube, nullptr);
    spectra_axes_set_xscale(cube, SPECTRA_SCALE_LOG10);   // a 2D call
    EXPECT_STRNE(spectra_last_error(), "");
}

// Calls that cannot do anything say why, and change nothing.
TEST(EmbedCApi, CallsWithoutAnEffectLeaveAMessage)
{
    CSurface    s;
    const float v[] = {1.0f, 2.0f};
    const float nan = std::numeric_limits<float>::quiet_NaN();

    SpectraSeries* line    = spectra_axes_line(s.axes, v, v, 2, "line");
    SpectraSeries* scatter = spectra_axes_scatter(s.axes, v, v, 2, "scatter");
    SpectraSeries* bars    = spectra_axes_bar(s.axes, v, v, 2, "bars");
    ASSERT_TRUE(line && scatter && bars);
    spectra_axes_set_xlim(s.axes, 0.0f, 3.0f);
    const auto before = s.picture();

    const std::vector<std::pair<const char*, std::function<void()>>> calls = {
        {"bar width of a line", [&] { spectra_series_set_bar_width(line, 1.0f); }},
        {"histogram bins of a line", [&] { spectra_series_set_histogram_bins(line, 5); }},
        {"scatter colormap of a line",
         [&] { spectra_series_set_scatter_colormap(line, SPECTRA_CMAP_JET); }},
        {"surface colormap of a line",
         [&] { spectra_series_set_colormap(line, SPECTRA_CMAP_JET); }},
        {"reversed colormap of a line", [&] { spectra_series_set_colormap_reversed(line, 1); }},
        {"named colormap of a line", [&] { spectra_series_set_colormap_name(line, "jet"); }},
        {"unknown name", [&] { spectra_series_set_colormap_name(scatter, "nope"); }},
        {"z of a line", [&] { spectra_series_set_z(line, v, 2); }},
        {"points of bars", [&] { spectra_series_append_xy(bars, 1.0f, 1.0f); }},
        {"marker style", [&] { spectra_series_set_marker_style(line, 99); }},
        {"line style", [&] { spectra_series_set_line_style(line, -1); }},
        {"colormap", [&] { spectra_series_set_scatter_colormap(scatter, 99); }},
        {"scale", [&] { spectra_axes_set_xscale(s.axes, 9); }},
        {"legend position", [&] { spectra_axes_set_legend_position(s.axes, 42); }},
        {"limit", [&] { spectra_axes_set_xlim(s.axes, nan, 1.0f); }},
        {"annotation", [&] { spectra_axes_annotation_set_color(s.axes, 77, 1, 0, 0, 1); }},
        {"theme", [&] { spectra_embed_set_theme(s.embed, "nope"); }},
        {"DPI scale", [&] { spectra_embed_set_dpi_scale(s.embed, nan); }},
        {"picture path", [&] { spectra_embed_render_png(s.embed, "/nonexistent/x.png"); }},
        {"size", [&] { spectra_embed_resize(s.embed, 0, 10); }},
        {"null series", [&] { spectra_series_set_opacity(nullptr, 1.0f); }},
        {"null label", [&] { spectra_series_set_label(line, nullptr); }},
        {"null surface", [&] { spectra_embed_mouse_move(nullptr, 1.0f, 1.0f); }},
    };
    for (const auto& [what, call] : calls)
    {
        spectra_clear_last_error();
        call();
        EXPECT_STRNE(spectra_last_error(), "") << what;
    }
    EXPECT_TRUE(s.picture() == before);
    EXPECT_STREQ(spectra_last_error(), "");
}

TEST(EmbedCApi, ScatterColoursAreChecked)
{
    CSurface       s;
    const float    v[]     = {1.0f, 2.0f, 3.0f};
    SpectraSeries* scatter = spectra_axes_scatter(s.axes, v, v, 3, nullptr);
    ASSERT_NE(scatter, nullptr);
    spectra_series_set_scatter_colormap(scatter, SPECTRA_CMAP_JET);
    const auto plain = s.picture();

    spectra_series_set_scatter_colors(scatter, nullptr, 3);
    EXPECT_STRNE(spectra_last_error(), "");
    spectra_series_set_scatter_colors(scatter, v, 2);
    EXPECT_STRNE(spectra_last_error(), "") << "2 colours for 3 points";

    spectra_series_set_scatter_colors(scatter, v, 3);
    EXPECT_STREQ(spectra_last_error(), "");
    EXPECT_TRUE(s.picture() != plain);
    spectra_series_set_scatter_colors(scatter, nullptr, 0);
    EXPECT_STREQ(spectra_last_error(), "");
    EXPECT_TRUE(s.picture() == plain) << "0 values take the colours away";
}

TEST(EmbedCApi, WrongSurfaceConfigurationsAreRefused)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(spectra_embed_create(0, 0), nullptr);
    EXPECT_NE(std::string(spectra_last_error()).find("width"), std::string::npos);
    EXPECT_EQ(spectra_embed_create_ex(64, 64, nullptr, nan, 1, 1.0f), nullptr);
    EXPECT_NE(std::string(spectra_last_error()).find("DPI"), std::string::npos);

    SpectraEmbed* s = spectra_embed_create_ex(64, 64, "nope", 1.0f, 3, 1.0f);
    EXPECT_NE(std::string(spectra_last_error()).find("nope"), std::string::npos);
    ASSERT_NE(s, nullptr);
    spectra_figure_subplot(spectra_embed_figure(s), 1, 1, 1);
    std::vector<uint8_t> pixels(64 * 64 * 4);
    EXPECT_EQ(spectra_embed_render(s, pixels.data()), 1) << "3 samples are lowered to 2 or 1";
    spectra_embed_destroy(s);
}

TEST(EmbedCApi, AFailedResizeKeepsTheSurface)
{
    CSurface s;
    spectra_axes_set_title(s.axes, "Title");
    const auto before = s.picture();
    ASSERT_EQ(spectra_embed_resize(s.embed, 100'000, 100'000), 0) << "larger than any GPU has";
    EXPECT_STRNE(spectra_last_error(), "");
    EXPECT_EQ(spectra_embed_is_valid(s.embed), 1);
    EXPECT_EQ(spectra_embed_width(s.embed), 400u);
    EXPECT_TRUE(s.picture() == before);
    EXPECT_EQ(spectra_embed_resize(s.embed, 200, 150), 1);
    std::vector<uint8_t> small(200 * 150 * 4);
    EXPECT_EQ(spectra_embed_render(s.embed, small.data()), 1);
}

TEST(EmbedCApi, AnotherFigureCanBeShown)
{
    CSurface       s;
    const auto     first  = s.picture();
    SpectraFigure* second = spectra_embed_figure(s.embed);
    ASSERT_NE(second, nullptr);
    spectra_axes_set_title(spectra_figure_subplot(second, 1, 1, 1), "Second");
    EXPECT_EQ(spectra_embed_active_figure(s.embed), s.figure);
    EXPECT_EQ(spectra_embed_set_active_figure(s.embed, second), 1);
    EXPECT_EQ(spectra_embed_active_figure(s.embed), second);
    EXPECT_TRUE(s.picture() != first);
    EXPECT_EQ(spectra_embed_set_active_figure(s.embed, s.figure), 1);
    EXPECT_TRUE(s.picture() == first);

    CSurface other;
    EXPECT_EQ(spectra_embed_set_active_figure(s.embed, other.figure), 0);
    EXPECT_STRNE(spectra_last_error(), "");
    EXPECT_EQ(spectra_embed_set_active_figure(s.embed, nullptr), 0);
    EXPECT_EQ(spectra_embed_active_figure(s.embed), s.figure);
}

// Title, labels, limits and grid of 3D axes too.
TEST(EmbedCApi, AxesSettersReach3DAxes)
{
    CSurface     s;
    SpectraAxes* cube = spectra_figure_subplot3d(s.figure, 1, 1, 1);
    ASSERT_NE(cube, nullptr);
    const std::vector<std::function<void()>> calls = {
        [&] { spectra_axes_set_title(cube, "Title"); },
        [&] { spectra_axes_set_xlabel(cube, "x label"); },
        [&] { spectra_axes_set_ylabel(cube, "y label"); },
        [&] { spectra_axes_set_xlim(cube, -7.0f, 7.0f); },
    };
    for (std::size_t i = 0; i < calls.size(); ++i)
    {
        const auto before = s.picture();
        calls[i]();
        EXPECT_STREQ(spectra_last_error(), "") << i;
        EXPECT_TRUE(s.picture() != before) << i;
    }
    double lo = 0.0;
    double hi = 0.0;
    EXPECT_EQ(spectra_axes_get_xlim(cube, &lo, &hi), 1);
    EXPECT_EQ(lo, -7.0);
    EXPECT_EQ(hi, 7.0);
}

// 1 cm steps at a northing of 5250 km are lost in floats.
TEST(EmbedCApi, ThreeDimensionalDoublesAreDrawnAsTheyAre)
{
    const std::vector<double> x       = {0.0, 0.01, 0.02, 0.03};
    const std::vector<double> n       = {5250000.00, 5250000.01, 5250000.02, 5250000.03};
    const auto                picture = [&](auto&& add) -> std::vector<uint8_t>
    {
        SpectraEmbed*        e = spectra_embed_create(400, 300);
        std::vector<uint8_t> pixels(400 * 300 * 4);
        if (spectra_embed_is_valid(e) == 0
            || !add(spectra_figure_subplot3d(spectra_embed_figure(e), 1, 1, 1))
            || spectra_embed_render(e, pixels.data()) == 0)
            pixels.clear();
        spectra_embed_destroy(e);
        return pixels;
    };
    const std::vector<float> xf(x.begin(), x.end()), nf(n.begin(), n.end());
    const auto               exact = picture(
        [&](SpectraAxes* ax)
        { return spectra_axes3d_line_f64(ax, x.data(), n.data(), x.data(), 4, "a") != nullptr; });
    if (exact.empty())
        GTEST_SKIP() << "No Vulkan device";
    const auto rounded = picture(
        [&](SpectraAxes* ax)
        { return spectra_axes3d_line(ax, xf.data(), nf.data(), xf.data(), 4, "a") != nullptr; });
    EXPECT_TRUE(exact != rounded);

    CSurface     s;
    SpectraAxes* ax = spectra_figure_subplot3d(s.figure, 1, 1, 1);
    EXPECT_EQ(spectra_axes3d_scatter_f64(ax, x.data(), nullptr, x.data(), 4, "a"), nullptr);
    SpectraSeries* dots = spectra_axes3d_scatter_f64(ax, x.data(), n.data(), x.data(), 4, "a");
    ASSERT_NE(dots, nullptr);
    const auto before = s.picture();
    spectra_series_set_z_f64(dots, n.data(), 4);
    EXPECT_TRUE(s.picture() != before);
    const std::vector<double> z(16, 0.5);
    EXPECT_NE(spectra_axes3d_surf_f64(ax, x.data(), 4, n.data(), 4, z.data(), "s"), nullptr);
}

TEST(EmbedCApi, TheFigureTitleIsShownOnce)
{
    CSurface titled_after;
    spectra_figure_set_title(titled_after.figure, "Title");

    SpectraEmbed* e = spectra_embed_create(400, 300);
    ASSERT_NE(e, nullptr);
    if (spectra_embed_is_valid(e) == 0)
        GTEST_SKIP() << "No Vulkan device";
    SpectraFigure* figure = spectra_embed_figure(e);
    spectra_figure_set_title(figure, "Title");
    spectra_figure_subplot(figure, 1, 1, 1);
    std::vector<uint8_t> titled_before(400 * 300 * 4);
    ASSERT_EQ(spectra_embed_render(e, titled_before.data()), 1);
    spectra_embed_destroy(e);

    EXPECT_TRUE(titled_after.picture() == titled_before);
}
