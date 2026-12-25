// A buffer may be written again while an earlier draw that reads it has not run
// yet: a later draw of the same frame, the previous frame, or a frame of another
// window.  That earlier draw must still see the data it was recorded with.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <memory>
#include <set>
#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "render/backend.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/theme/theme.hpp"
#include "ui/window/window_manager.hpp"

#ifdef __linux__
    #include <dlfcn.h>
    #ifdef SPECTRA_USE_GLFW
        #define GLFW_INCLUDE_NONE
        #include <GLFW/glfw3.h>
    #endif

// Calls the code under test makes into the Vulkan loader.  These definitions
// take precedence over the loader's, count the call and forward it.
static int  g_queue_waits         = 0;
static bool g_replacing_swapchain = false;   // from its creation to its first image
static int  g_resize_waits        = 0;       // queue waits meanwhile
static int  g_destroyed_pipelines = 0;
static int  g_created_attachments = 0;   // depth and MSAA images
static int  g_acquired_images     = 0;
static int  g_live_buffers        = 0;

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice                     device,
                                                         const VkBufferCreateInfo*    info,
                                                         const VkAllocationCallbacks* allocator,
                                                         VkBuffer*                    buffer)
{
    static const auto next =
        reinterpret_cast<PFN_vkCreateBuffer>(dlsym(RTLD_NEXT, "vkCreateBuffer"));
    ++g_live_buffers;
    return next(device, info, allocator, buffer);
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice                     device,
                                                      VkBuffer                     buffer,
                                                      const VkAllocationCallbacks* allocator)
{
    static const auto next =
        reinterpret_cast<PFN_vkDestroyBuffer>(dlsym(RTLD_NEXT, "vkDestroyBuffer"));
    --g_live_buffers;
    next(device, buffer, allocator);
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue queue)
{
    static const auto next =
        reinterpret_cast<PFN_vkQueueWaitIdle>(dlsym(RTLD_NEXT, "vkQueueWaitIdle"));
    ++g_queue_waits;
    g_resize_waits += g_replacing_swapchain ? 1 : 0;
    return next(queue);
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice                     device,
                                                        VkPipeline                   pipeline,
                                                        const VkAllocationCallbacks* allocator)
{
    static const auto next =
        reinterpret_cast<PFN_vkDestroyPipeline>(dlsym(RTLD_NEXT, "vkDestroyPipeline"));
    ++g_destroyed_pipelines;
    next(device, pipeline, allocator);
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice                     device,
                                                        const VkImageCreateInfo*     info,
                                                        const VkAllocationCallbacks* allocator,
                                                        VkImage*                     image)
{
    static const auto next = reinterpret_cast<PFN_vkCreateImage>(dlsym(RTLD_NEXT, "vkCreateImage"));
    const bool        attachment = (info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0
                            || info->samples != VK_SAMPLE_COUNT_1_BIT;
    g_created_attachments += attachment ? 1 : 0;
    return next(device, info, allocator, image);
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSwapchainKHR(VkDevice                        device,
                     const VkSwapchainCreateInfoKHR* info,
                     const VkAllocationCallbacks*    allocator,
                     VkSwapchainKHR*                 swapchain)
{
    static const auto next =
        reinterpret_cast<PFN_vkCreateSwapchainKHR>(dlsym(RTLD_NEXT, "vkCreateSwapchainKHR"));
    g_replacing_swapchain = info->oldSwapchain != VK_NULL_HANDLE;
    return next(device, info, allocator, swapchain);
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice       device,
                                                                VkSwapchainKHR swapchain,
                                                                uint64_t       timeout,
                                                                VkSemaphore    semaphore,
                                                                VkFence        fence,
                                                                uint32_t*      index)
{
    static const auto next =
        reinterpret_cast<PFN_vkAcquireNextImageKHR>(dlsym(RTLD_NEXT, "vkAcquireNextImageKHR"));
    g_replacing_swapchain = false;
    const VkResult result = next(device, swapchain, timeout, semaphore, fence, index);
    g_acquired_images += result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ? 1 : 0;
    return result;
}
#endif

using namespace spectra;

namespace
{

constexpr uint32_t W = 64;
constexpr uint32_t H = 32;

// Two triangles covering x in [x0, x1) over the full height, in pixels.
std::array<float, 12> quad(float x0, float x1)
{
    const float h = static_cast<float>(H);
    return {x0, 0.0f, x1, 0.0f, x1, h, x0, 0.0f, x1, h, x0, h};
}

class InFlightBuffers : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        auto vk = std::make_unique<VulkanBackend>();
        if (!vk->init(true) || !vk->create_offscreen_framebuffer(W, H))
            GTEST_SKIP() << "No Vulkan device";
        pipeline_ = vk->create_pipeline(PipelineType::Overlay);
        ubo_      = vk->create_buffer(BufferUsage::Uniform, sizeof(FrameUBO));
        vk->ensure_pipelines();
        backend_ = std::move(vk);
    }

    void TearDown() override
    {
        if (backend_)
        {
            backend_->wait_idle();
            backend_->shutdown();
        }
    }

    bool begin()
    {
        if (!backend_->begin_frame())
            return false;
        backend_->begin_render_pass(Color(0.0f, 0.0f, 0.0f, 1.0f));
        const float w = static_cast<float>(W);
        const float h = static_cast<float>(H);
        backend_->set_viewport(0.0f, 0.0f, w, h);
        backend_->set_scissor(0, 0, W, H);
        backend_->set_line_width(1.0f);

        FrameUBO ubo{};   // pixels, y down
        ubo.projection[0]  = 2.0f / w;
        ubo.projection[5]  = 2.0f / h;
        ubo.projection[10] = -1.0f;
        ubo.projection[12] = -1.0f;
        ubo.projection[13] = -1.0f;
        ubo.projection[15] = 1.0f;
        for (int i : {0, 5, 10, 15})
            ubo.view[i] = ubo.model[i] = 1.0f;
        ubo.viewport_width  = w;
        ubo.viewport_height = h;
        backend_->upload_buffer(ubo_, &ubo, sizeof(ubo));
        backend_->bind_pipeline(pipeline_);
        backend_->bind_buffer(ubo_, 0);

        SeriesPushConstants pc{};
        for (float& c : pc.color)
            c = 1.0f;
        pc.opacity = 1.0f;
        backend_->push_constants(pc);
        return true;
    }

    void end()
    {
        backend_->end_render_pass();
        backend_->end_frame();
        pixels_.assign(static_cast<size_t>(W) * H * 4, 0);
        ASSERT_TRUE(backend_->readback_framebuffer(pixels_.data(), W, H));
    }

    // Whether the pixel column is covered by a quad.
    bool lit(uint32_t x) const { return pixels_[(static_cast<size_t>(H / 2) * W + x) * 4] > 128; }

    std::unique_ptr<Backend> backend_;
    PipelineHandle           pipeline_;
    BufferHandle             ubo_;
    std::vector<uint8_t>     pixels_;
};

bool has_display()
{
    const char* x11     = std::getenv("DISPLAY");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    return (x11 && *x11) || (wayland && *wayland);
}

}   // namespace

TEST_F(InFlightBuffers, EarlierDrawKeepsItsVertices)
{
    const BufferHandle vb = backend_->create_buffer(BufferUsage::Vertex, sizeof(quad(0, 0)));
    for (int frame = 0; frame < 3; ++frame)
    {
        SCOPED_TRACE(frame);
        ASSERT_TRUE(begin());
        for (float x0 : {0.0f, 16.0f, 32.0f})   // three draws, one buffer
        {
            const auto verts = quad(x0, x0 + 8.0f);
            backend_->upload_buffer(vb, verts.data(), sizeof(verts));
            backend_->bind_buffer(vb, 0);
            backend_->draw(6);
        }
        end();
        EXPECT_TRUE(lit(4));
        EXPECT_FALSE(lit(12));
        EXPECT_TRUE(lit(20));
        EXPECT_FALSE(lit(28));
        EXPECT_TRUE(lit(36));
        EXPECT_FALSE(lit(44));
    }
}

TEST_F(InFlightBuffers, EarlierDrawKeepsItsIndices)
{
    // Vertices of two quads; the index buffer selects one.
    std::vector<float> verts;
    for (float x0 : {0.0f, 32.0f})
    {
        const auto q = quad(x0, x0 + 8.0f);
        verts.insert(verts.end(), q.begin(), q.end());
    }
    const size_t       vert_bytes = verts.size() * sizeof(float);
    const BufferHandle vb         = backend_->create_buffer(BufferUsage::Vertex, vert_bytes);
    backend_->upload_buffer(vb, verts.data(), vert_bytes);

    std::array<uint32_t, 6> indices{};
    const BufferHandle      ib = backend_->create_buffer(BufferUsage::Index, sizeof(indices));

    ASSERT_TRUE(begin());
    backend_->bind_buffer(vb, 0);
    for (uint32_t first : {0u, 6u})
    {
        for (uint32_t i = 0; i < 6; ++i)
            indices[i] = first + i;
        backend_->upload_buffer(ib, indices.data(), sizeof(indices));
        backend_->bind_index_buffer(ib);
        backend_->draw_indexed(6);
    }
    end();
    EXPECT_TRUE(lit(4));
    EXPECT_TRUE(lit(36));
}

TEST_F(InFlightBuffers, EarlierDrawKeepsItsSeriesPoints)
{
    const BufferHandle points  = backend_->create_buffer(BufferUsage::Storage, 2 * sizeof(float));
    const auto         scatter = backend_->create_pipeline(PipelineType::Scatter);

    ASSERT_TRUE(begin());
    backend_->bind_pipeline(scatter);
    SeriesPushConstants pc{};
    for (float& c : pc.color)
        c = 1.0f;
    pc.point_size  = 12.0f;
    pc.marker_size = 12.0f;
    pc.marker_type = static_cast<uint32_t>(MarkerStyle::FilledSquare);
    for (float x : {8.0f, 40.0f})
    {
        const std::array<float, 2> p{x, static_cast<float>(H) / 2};
        backend_->upload_buffer(points, p.data(), sizeof(p));
        backend_->bind_buffer(points, 0);
        backend_->push_constants(pc);
        backend_->draw_instanced(6, 1);
    }
    end();
    EXPECT_TRUE(lit(8));
    EXPECT_FALSE(lit(24));
    EXPECT_TRUE(lit(40));
}

// Writing part of a buffer that is in use keeps the rest of its contents, also
// when the writes alternate between several parts.
TEST_F(InFlightBuffers, PartialWriteKeepsTheRestOfTheBuffer)
{
    constexpr size_t   BYTES = sizeof(quad(0, 0));
    const BufferHandle vb    = backend_->create_buffer(BufferUsage::Vertex, 3 * BYTES);
    // Part i holds a quad in the i-th third of the width, at one of 2 places.
    auto write = [&](size_t part, int place)
    {
        const float x0    = static_cast<float>(part) * 20.0f + static_cast<float>(place) * 10.0f;
        const auto  verts = quad(x0, x0 + 8.0f);
        backend_->upload_buffer(vb, verts.data(), BYTES, part * BYTES);
    };
    std::array<int, 3> place{0, 0, 0};
    for (size_t part = 0; part < 3; ++part)
        write(part, 0);

    // Move one part per step.  Each frame draws the buffer after its last move;
    // the bind before every move makes the memory in use.
    for (int frame = 0; frame < 4; ++frame)
    {
        SCOPED_TRACE(frame);
        ASSERT_TRUE(begin());
        for (size_t part : {size_t{1}, size_t{0}, size_t{2}, size_t{0}, size_t{1}, size_t{1}})
        {
            backend_->bind_buffer(vb, 0);
            place[part] ^= 1;
            write(part, place[part]);
        }
        backend_->bind_buffer(vb, 0);
        backend_->draw(18);
        end();
        for (uint32_t part = 0; part < 3; ++part)
        {
            EXPECT_EQ(lit(part * 20 + 4), place[part] == 0) << "part " << part;
            EXPECT_EQ(lit(part * 20 + 14), place[part] == 1) << "part " << part;
        }
    }
}

// Data that no longer changes is drawn from a copy in the graphics card's memory.
// The next write must reach the draws after it, and leave those before it alone.
TEST_F(InFlightBuffers, StaticDataIsDrawnFromADeviceCopy)
{
    auto& vk = static_cast<VulkanBackend&>(*backend_);
    vk.set_device_copy_budget(1024 * 1024);
    constexpr size_t         BYTES = 200 * 1024;
    const BufferHandle       vb    = backend_->create_buffer(BufferUsage::Vertex, BYTES);
    const std::vector<float> off(BYTES / sizeof(float), -1.0f);
    backend_->upload_buffer(vb, off.data(), BYTES);
    auto write = [&](size_t part, float x0)
    {
        const auto verts = quad(x0, x0 + 8.0f);
        backend_->upload_buffer(vb, verts.data(), sizeof(verts), part * sizeof(verts));
    };
    auto draw = [&]
    {
        backend_->bind_buffer(vb, 0);
        backend_->draw(12);
    };
    write(0, 0.0f);
    write(1, 16.0f);
    for (int round = 0; round < 2; ++round)
    {
        SCOPED_TRACE(round);
        for (int i = 0; i < 40; ++i)
        {
            ASSERT_TRUE(begin());
            draw();
            end();
            ASSERT_TRUE(lit(4) && !lit(12) && lit(20) && !lit(36)) << "frame " << i;
        }
        EXPECT_EQ(vk.device_copy_bytes(), BYTES);

        // Drawn, changed and drawn again, in one frame and over the next ones.
        ASSERT_TRUE(begin());
        draw();
        write(1, 32.0f);
        draw();
        end();
        EXPECT_TRUE(lit(4) && lit(20) && lit(36));
        for (int i = 0; i < 4; ++i)
        {
            ASSERT_TRUE(begin());
            draw();
            end();
            EXPECT_TRUE(lit(4) && !lit(20) && lit(36));
        }
        vk.advance_deferred_deletion();
        EXPECT_EQ(vk.device_copy_bytes(), 0u);
        write(1, 16.0f);
    }

    vk.set_device_copy_budget(BYTES - 1);
    for (int i = 0; i < 40; ++i)
    {
        ASSERT_TRUE(begin());
        draw();
        end();
    }
    vk.advance_deferred_deletion();
    EXPECT_EQ(vk.device_copy_bytes(), 0u) << "over the budget";
}

#ifdef __linux__
// A program that replaces its series in every frame, without a window.
TEST_F(InFlightBuffers, ReplacedBuffersAreFreedWithoutAWindow)
{
    const auto most_live = [&](int frames, size_t bytes)
    {
        const auto verts  = quad(0.0f, 8.0f);
        const int  before = g_live_buffers;
        int        most   = 0;
        for (int i = 0; i < frames; ++i)
        {
            const BufferHandle vb = backend_->create_buffer(BufferUsage::Vertex, bytes);
            backend_->upload_buffer(vb, verts.data(), sizeof(verts));
            EXPECT_TRUE(begin());
            backend_->bind_buffer(vb, 0);
            backend_->draw(6);
            end();
            EXPECT_TRUE(lit(4) && !lit(12));
            backend_->destroy_buffer(vb);
            most = std::max(most, g_live_buffers - before);
        }
        return most;
    };
    EXPECT_LE(most_live(500, 4096), 70);
    EXPECT_LE(most_live(20, 16 * 1024 * 1024), 7) << "large ones";
}
#endif

// Without memory for a buffer the frame goes on, without the draws that need it:
// they must not read the buffer bound before.
TEST_F(InFlightBuffers, DrawsWithoutTheirBufferAreLeftOut)
{
    auto       errors = std::make_shared<int>(0);
    const auto sink   = Logger::instance().add_sink(
        [errors](const Logger::LogEntry& e) { *errors += e.level >= LogLevel::Error ? 1 : 0; });

    constexpr size_t TOO_MUCH = size_t{1} << 50;
    BufferHandle     none;
    for (const BufferUsage usage : {BufferUsage::Storage, BufferUsage::Vertex, BufferUsage::Index})
    {
        ASSERT_NO_THROW(none = backend_->create_buffer(usage, TOO_MUCH));
        EXPECT_FALSE(none);
    }
    EXPECT_EQ(*errors, 1) << "said once, not for every buffer of every frame";
    Logger::instance().remove_sink(sink);

    const auto         verts = quad(0.0f, 8.0f);
    const BufferHandle vb    = backend_->create_buffer(BufferUsage::Vertex, sizeof(verts));
    backend_->upload_buffer(vb, verts.data(), sizeof(verts));
    const std::array<uint32_t, 6> indices{0, 1, 2, 3, 4, 5};
    const BufferHandle            ib = backend_->create_buffer(BufferUsage::Index, sizeof(indices));
    backend_->upload_buffer(ib, indices.data(), sizeof(indices));

    ASSERT_TRUE(begin());
    backend_->bind_buffer(vb, 0);
    backend_->draw(6);

    SeriesPushConstants black{};
    black.color[3] = 1.0f;
    black.opacity  = 1.0f;
    backend_->push_constants(black);
    backend_->bind_index_buffer(none);
    backend_->draw_indexed(6);
    backend_->bind_index_buffer(ib);
    backend_->upload_buffer(none, verts.data(), sizeof(verts));
    backend_->bind_buffer(none, 0);
    backend_->draw(6);
    backend_->draw_instanced(6, 1);
    backend_->draw_indexed(6);
    end();
    EXPECT_TRUE(lit(4)) << "a draw used the buffer bound before";
}

// A plot whose points arrive over many frames ends up as the same picture as one
// that got them all at once.
TEST(StreamedPlot, LooksLikeOneDrawnAtOnce)
{
    constexpr uint32_t WIDTH  = 320;
    constexpr uint32_t HEIGHT = 240;
    constexpr int      LAST   = 400;   // points 0 to LAST - 1; the line starts at FIRST
    constexpr int      FIRST  = 60;

    auto picture = [&](bool streamed) -> std::vector<uint8_t>
    {
        VulkanBackend backend;
        if (!backend.init(true) || !backend.create_offscreen_framebuffer(WIDTH, HEIGHT))
            return {};
        std::vector<uint8_t> pixels(size_t{WIDTH} * HEIGHT * 4);
        {
            ui::ThemeManager theme;
            Renderer         renderer(backend, theme);
            EXPECT_TRUE(renderer.init());
            Figure fig({.width = WIDTH, .height = HEIGHT});
            Axes&  ax = fig.subplot(1, 1, 1);
            ax.xlim(0.0, 400.0);
            ax.ylim(-3.0, 3.0);
            auto& line    = ax.line().color(colors::red);
            auto& scatter = ax.scatter().color(colors::blue);
            auto  add     = [&](int i)
            {
                const float x = static_cast<float>(i);
                line.append(x, 1.0f + std::sin(x * 0.05f));
                scatter.append(x, -1.0f + std::cos(x * 0.05f));
            };
            auto draw = [&]
            {
                fig.compute_layout();
                ASSERT_TRUE(backend.begin_frame());
                renderer.flush_pending_deletions();
                renderer.begin_render_pass();
                renderer.render_figure_content(fig);
                renderer.render_text(static_cast<float>(WIDTH), static_cast<float>(HEIGHT));
                renderer.end_render_pass();
                backend.end_frame();
            };
            for (int i = 0; i < LAST; ++i)
            {
                add(i);
                if (!streamed || i < 10 || i % 7 != 0)
                    continue;
                line.erase_before(static_cast<float>(std::min(i / 3, FIRST)));
                draw();
            }
            line.erase_before(static_cast<float>(FIRST));
            draw();
            EXPECT_TRUE(backend.readback_framebuffer(pixels.data(), WIDTH, HEIGHT));
            backend.wait_idle();
        }
        backend.shutdown();
        return pixels;
    };
    const auto expected = picture(false);
    if (expected.empty())
        GTEST_SKIP() << "No Vulkan device";
    const std::set<uint8_t> levels(expected.begin(), expected.end());
    ASSERT_GT(levels.size(), 10u) << "nothing was drawn";
    EXPECT_TRUE(picture(true) == expected);
}

// Renderers pick per-frame buffers by current_flight_frame(), so a window must
// not have more frames in flight than max_frames_in_flight() promises, however
// many images its swapchain has.
TEST(InFlightFrames, WindowStaysWithinMaxFramesInFlight)
{
    if (!has_display())
        GTEST_SKIP() << "No display (run under xvfb-run)";

    App                      app(AppConfig{.headless = false, .socket_path = ""});
    auto&                    fig = app.figure({.width = 800, .height = 600});
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{0.0f, 1.0f, 0.0f};
    auto&                    line = fig.subplot(1, 1, 1).line(x, y);
    app.init_runtime();
    Backend* backend = app.backend();
    if (!backend || backend->swapchain_width() == 0 || !app.session())
        GTEST_SKIP() << "No windowed Vulkan backend";

    std::set<uint32_t> flights;
    for (int i = 0; i < 30; ++i)
    {
        line.append(3.0f + static_cast<float>(i), 1.0f);
        app.session()->redraw_tracker().mark_dirty("test");
        app.step();
        flights.insert(backend->current_flight_frame());
    }
    EXPECT_GT(flights.size(), 1u) << "no frames were submitted";
    EXPECT_LT(*flights.rbegin(), backend->max_frames_in_flight());
    app.shutdown_runtime();
}

#ifdef __linux__
// A pipeline may be destroyed while a recorded or running frame, possibly of
// another window, still uses it.
TEST_F(InFlightBuffers, PipelineOutlivesTheFrameThatUsesIt)
{
    const PipelineHandle retired = backend_->create_pipeline(PipelineType::Scatter);
    ASSERT_TRUE(begin());
    backend_->bind_pipeline(retired);

    const int before = g_destroyed_pipelines;
    backend_->destroy_pipeline(retired);
    EXPECT_EQ(g_destroyed_pipelines, before) << "destroyed while the frame is being recorded";
    end();
    EXPECT_EQ(g_destroyed_pipelines, before + 1) << "not destroyed after the frame completed";
}

// A colormap, image or glyph atlas may be created in any frame.
TEST_F(InFlightBuffers, CreatingATextureDoesNotWaitForTheGpu)
{
    const std::vector<uint8_t> rgba(64 * 64 * 4, 200);
    const std::vector<float>   values(64 * 64, 0.5f);
    ASSERT_TRUE(begin());
    g_queue_waits = 0;

    const TextureHandle image = backend_->create_texture(64, 64, rgba.data());
    const TextureHandle data  = backend_->create_data_texture(64, 64, values.data());
    EXPECT_TRUE(image);
    EXPECT_TRUE(data);
    backend_->destroy_texture(image);   // while the copy may still be running
    EXPECT_EQ(g_queue_waits, 0);
    EXPECT_FALSE(backend_->update_texture(data, 64, 64, rgba.data())) << "not an RGBA texture";
    end();
}

// Windows share the renderer, but none may wait until the GPU has finished the
// frame of another one: that makes every extra window cost a full GPU frame.
TEST(InFlightFrames, WindowsDoNotWaitForEachOther)
{
    if (!has_display())
        GTEST_SKIP() << "No display (run under xvfb-run)";

    App                      app(AppConfig{.headless = false, .socket_path = ""});
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{0.0f, 1.0f, 0.0f};
    std::vector<LineSeries*> lines;
    for (int i = 0; i < 3; ++i)   // each figure opens in its own window
        lines.push_back(&app.figure({.width = 640, .height = 480}).subplot(1, 1, 1).line(x, y));
    app.init_runtime();
    WindowManager* windows = app.window_manager();
    if (!app.session() || !windows || windows->windows().empty())
        GTEST_SKIP() << "No windowed Vulkan backend";

    ASSERT_NE(windows->create_panel_window(320, 240, "panel", [] {}), nullptr);

    constexpr int STEPS             = 60;
    int           steps_with_a_wait = 0;
    for (int i = 0; i < STEPS; ++i)
    {
        g_queue_waits = 0;
        for (auto* line : lines)
            line->append(3.0f + static_cast<float>(i), 1.0f);
        app.session()->redraw_tracker().mark_dirty("test");
        app.step();
        steps_with_a_wait += g_queue_waits > 0 ? 1 : 0;
    }
    // ImGui waits when it uploads new glyphs, which only a few steps do.
    EXPECT_LT(steps_with_a_wait, STEPS / 2);
    EXPECT_EQ(windows->windows().size(), 4u);
    app.shutdown_runtime();
}

    #ifdef SPECTRA_USE_GLFW
// Every step of a window resize replaces the swapchain.  Waiting for the GPU to
// finish all frames each time makes the drag stutter.
TEST(InFlightFrames, ResizingAWindowDoesNotWaitForTheGpu)
{
    if (!has_display())
        GTEST_SKIP() << "No display (run under xvfb-run)";

    App                      app(AppConfig{.headless = false, .socket_path = ""});
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    app.figure({.width = 640, .height = 480}).subplot(1, 1, 1).line(x, x);
    app.init_runtime();
    WindowManager* windows = app.window_manager();
    if (!app.session() || !windows || windows->windows().empty())
        GTEST_SKIP() << "No windowed Vulkan backend";
    auto* window = static_cast<GLFWwindow*>(windows->windows().front()->glfw_window);
    for (int i = 0; i < 10; ++i)
        app.step();

    const uint32_t first_width = app.backend()->swapchain_width();
    constexpr int  STEPS       = 40;
    g_resize_waits             = 0;
    g_created_attachments      = 0;
    g_acquired_images          = 0;
    for (int i = 0; i < STEPS; ++i)
    {
        glfwSetWindowSize(window, 700 + i * 4, 520 + i * 2);
        app.step();
    }
    EXPECT_LT(g_created_attachments, STEPS / 4) << "new depth and MSAA images for each size";
    EXPECT_LT(g_acquired_images, STEPS * 5 / 4) << "images taken from swapchains that go away";
    for (int i = 0; i < 5; ++i)
        app.step();
    EXPECT_NE(app.backend()->swapchain_width(), first_width);
    // Not counted: the interface waits when it uploads new glyphs.
    EXPECT_LT(g_resize_waits, STEPS / 4);
    app.shutdown_runtime();
}
    #endif
#endif
