// The outlines of 3D meshes and filled shapes are smooth in an App's pictures.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes.hpp>

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <set>
#include <vector>

#include "render/backend.hpp"
#include "render/msaa_setting.hpp"
#include "render/renderer.hpp"

#ifdef __linux__
    #include <dlfcn.h>
    #include <vulkan/vulkan.h>

// Takes precedence over the loader's function: no memory for MSAA images on demand.
static bool g_no_msaa_images = false;

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice                     device,
                                                        const VkImageCreateInfo*     info,
                                                        const VkAllocationCallbacks* allocator,
                                                        VkImage*                     image)
{
    static const auto next = reinterpret_cast<PFN_vkCreateImage>(dlsym(RTLD_NEXT, "vkCreateImage"));
    if (g_no_msaa_images && info->samples != VK_SAMPLE_COUNT_1_BIT)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return next(device, info, allocator, image);
}
#endif

using namespace spectra;

namespace
{

constexpr uint32_t W = 320;
constexpr uint32_t H = 240;

// How many colours the picture has.
size_t colours(const AppConfig& config, const std::function<void(Figure&)>& fill)
{
    App app(config);
    if (!app.ok())
        return 0;
    auto& fig            = app.figure({.width = W, .height = H});
    fig.legend().visible = false;
    fill(fig);
    app.run();
    std::vector<uint32_t> px(size_t{W} * H);
    if (!app.backend()->readback_framebuffer(reinterpret_cast<uint8_t*>(px.data()), W, H))
        return 0;
    return std::set<uint32_t>(px.begin(), px.end()).size();
}

void mesh(Figure& fig)
{
    const std::vector<float> v{0, 0, 0, 0, 0, 1, 1, 0.3f, 0, 0, 0, 1, 0.4f, 1, 0, 0, 0, 1};
    auto&                    ax = fig.subplot3d(1, 1, 1);
    ax.mesh(v, std::vector<uint32_t>{0, 1, 2});
}

void triangle(Figure& fig)
{
    fig.subplot(1, 1, 1).shapes().polygon(std::vector<float>{0.0f, 1.0f, 0.4f},
                                          std::vector<float>{0.0f, 0.3f, 1.0f});
}

}   // namespace

TEST(MsaaGpu, OutlinesOfFilledTrianglesAreSmooth)
{
    for (const auto& scene : {mesh, triangle})
    {
        const size_t rough  = colours({.headless = true, .socket_path = "", .msaa = 1}, scene);
        const size_t smooth = colours({.headless = true, .socket_path = ""}, scene);
        ASSERT_GT(rough, 1u);
        // Three more steps between the shape and what is behind it.
        EXPECT_GE(smooth, rough + 3) << (scene == mesh ? "mesh" : "2D triangle");
    }
}

#ifdef __linux__
// A picture too large for MSAA is drawn without it, also when the App has drawn
// with it before.
TEST(MsaaGpu, PicturesWithoutMemoryForMsaaAreStillDrawn)
{
    const auto draw = [](uint32_t msaa, bool memory_runs_out) -> std::vector<uint8_t>
    {
        App app({.headless = true, .socket_path = "", .msaa = msaa});
        if (!app.ok())
            return {};
        auto& fig            = app.figure({.width = W, .height = H});
        fig.legend().visible = false;
        mesh(fig);
        app.run();
        g_no_msaa_images = memory_runs_out;
        std::vector<uint8_t> px(size_t{2 * W} * 2 * H * 4);
        const bool           ok = app.backend()->create_offscreen_framebuffer(2 * W, 2 * H);
        g_no_msaa_images        = false;
        EXPECT_TRUE(ok);
        EXPECT_EQ(app.backend()->msaa_samples(), memory_runs_out ? 1u : msaa);
        fig.compute_layout();
        EXPECT_TRUE(app.backend()->begin_frame());
        app.renderer()->render_figure(fig);
        app.backend()->end_frame();
        EXPECT_TRUE(app.backend()->readback_framebuffer(px.data(), 2 * W, 2 * H));
        return px;
    };
    const auto plain = draw(1, false);
    ASSERT_FALSE(plain.empty());
    EXPECT_TRUE(draw(4, true) == plain);
    EXPECT_FALSE(draw(4, false) == plain);
}
#endif

TEST(MsaaSetting, TheEnvironmentOverridesTheConfig)
{
    const auto set = [](const char* value)
    {
#ifdef _WIN32
        _putenv_s("SPECTRA_MSAA", value);
#else
        setenv("SPECTRA_MSAA", value, 1);
#endif
    };
    set("");
    EXPECT_EQ(msaa_setting(), 4u);
    EXPECT_EQ(msaa_setting(2), 2u);
    // Windows without a GPU are drawn with 1 sample, unless more are asked for.
    EXPECT_EQ(msaa_setting(0, true), 1u);
    EXPECT_EQ(msaa_setting(4, true), 4u);
    set("1");
    EXPECT_EQ(msaa_setting(8), 1u);
    set("many");
    EXPECT_EQ(msaa_setting(8), 8u);
    set("4");
    EXPECT_EQ(msaa_setting(0, true), 4u);
    set("");
}
