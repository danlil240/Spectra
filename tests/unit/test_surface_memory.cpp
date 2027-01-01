// What a surface keeps in memory once it is drawn.  Its mesh has about ten times the bytes
// of its grid: it may be made for an upload, but nobody may keep it afterwards.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <map>
#include <new>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>
#include <vector>

#include "render/renderer.hpp"
#include "support/draw_log_backend.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;

// Bytes the program holds, by a header in front of each block.
namespace
{

std::size_t           g_live = 0;
constexpr std::size_t HEADER = alignof(std::max_align_t);

// Not inlined: GCC would see free() on a pointer from operator new and warn.
#if defined(_MSC_VER)
    #define NOT_INLINED __declspec(noinline)
#else
    #define NOT_INLINED __attribute__((noinline))
#endif

NOT_INLINED void* take(std::size_t n) noexcept
{
    auto* p = static_cast<unsigned char*>(std::malloc(n + HEADER));
    if (!p)
        return nullptr;
    *reinterpret_cast<std::size_t*>(p) = n;
    g_live += n;
    return p + HEADER;
}

NOT_INLINED void give(void* p) noexcept
{
    if (!p)
        return;
    auto* block = static_cast<unsigned char*>(p) - HEADER;
    g_live -= *reinterpret_cast<std::size_t*>(block);
    std::free(block);
}

}   // namespace

NOT_INLINED void* operator new(std::size_t n)
{
    if (void* p = take(n))
        return p;
    throw std::bad_alloc();
}
NOT_INLINED void* operator new[](std::size_t n)
{
    return ::operator new(n);
}
NOT_INLINED void* operator new(std::size_t n, const std::nothrow_t&) noexcept
{
    return take(n);
}
NOT_INLINED void* operator new[](std::size_t n, const std::nothrow_t&) noexcept
{
    return take(n);
}
NOT_INLINED void operator delete(void* p) noexcept
{
    give(p);
}
NOT_INLINED void operator delete[](void* p) noexcept
{
    give(p);
}
NOT_INLINED void operator delete(void* p, std::size_t) noexcept
{
    give(p);
}
NOT_INLINED void operator delete[](void* p, std::size_t) noexcept
{
    give(p);
}

namespace
{

// Counts the bytes of the buffers on the GPU instead of keeping them.
class SizeBackend : public test::DrawLogBackend
{
   public:
    BufferHandle create_buffer(BufferUsage usage, size_t size) override
    {
        const BufferHandle handle = DrawLogBackend::create_buffer(usage, size);
        sizes_[handle.id]         = size;
        return handle;
    }
    void destroy_buffer(BufferHandle handle) override
    {
        sizes_.erase(handle.id);
        DrawLogBackend::destroy_buffer(handle);
    }
    void upload_buffer(BufferHandle, const void* data, size_t size, size_t) override
    {
        if (size == index_bytes)
        {
            const auto* first = static_cast<const uint32_t*>(data);
            last_indices.assign(first, first + size / sizeof(uint32_t));
        }
    }
    size_t                index_bytes = 0;   // the upload of this size is kept
    std::vector<uint32_t> last_indices;

    size_t bytes() const
    {
        size_t total = 0;
        for (const auto& [id, size] : sizes_)
            total += size;
        return total;
    }

   private:
    std::map<uint64_t, size_t> sizes_;
};

struct PerPoint
{
    double ram = 0.0;
    double gpu = 0.0;
};

// Bytes for each point of a grid, its own samples included, after it was drawn.
template <class Style>
PerPoint drawn(Style style)
{
    constexpr int      N = 400;
    std::vector<float> axis(N), z(N * N);
    for (int i = 0; i < N; ++i)
        axis[i] = static_cast<float>(i) * 0.01f;
    for (int i = 0; i < N * N; ++i)
        z[i] = static_cast<float>(i % 97) * 0.01f;

    SizeBackend      backend;
    ui::ThemeManager theme;
    theme.ensure_initialized();
    Renderer     renderer(backend, theme);
    Figure       fig({.width = 800, .height = 600});
    auto&        ax  = fig.subplot3d(1, 1, 1);
    const size_t ram = g_live;
    const size_t gpu = backend.bytes();
    auto&        s   = ax.surface(axis, axis, z);
    style(s);
    fig.compute_layout();
    for (int frame = 0; frame < 4; ++frame)   // every buffer of the frames in flight
    {
        backend.draws.clear();
        renderer.render_figure_content(fig);
    }
    EXPECT_FALSE(backend.series_draws().empty() && backend.draws.empty());
    EXPECT_FALSE(s.is_mesh_generated());
    EXPECT_FALSE(s.is_wireframe_mesh_generated());
    return {static_cast<double>(g_live - ram) / (N * N),
            static_cast<double>(backend.bytes() - gpu) / (N * N)};
}

}   // namespace

TEST(SurfaceMemory, KeepsItsGridOnly)
{
    const PerPoint solid = drawn([](SurfaceSeries&) {});
    EXPECT_LT(solid.ram, 6.0) << "the grid takes 4";
    EXPECT_GT(solid.gpu, 47.0) << "a vertex of 24 and two triangles are drawn from there";

    EXPECT_LT(drawn([](SurfaceSeries& s) { s.show_edges(true); }).ram, 6.0);
    EXPECT_LT(drawn([](SurfaceSeries& s) { s.wireframe(true); }).ram, 6.0);

    // Sorted again for each view: it keeps its triangles, their middles and their order.
    EXPECT_LT(drawn([](SurfaceSeries& s) { s.opacity(0.5f); }).ram, 130.0);
}

// The triangles a translucent surface keeps are sorted again when the view turns, in the
// order they have when it is drawn from there at once.
TEST(SurfaceMemory, ATranslucentSurfaceIsSortedForEachView)
{
    constexpr int      N = 20;
    std::vector<float> axis(N), z(N * N);
    for (int i = 0; i < N; ++i)
        axis[i] = static_cast<float>(i) * 0.1f;
    for (int i = 0; i < N * N; ++i)
        z[i] = static_cast<float>(i % 7) * 0.01f;

    const auto order = [&](const std::vector<float>& azimuths)
    {
        SizeBackend backend;
        backend.index_bytes = static_cast<size_t>((N - 1) * (N - 1) * 6) * sizeof(uint32_t);
        ui::ThemeManager theme;
        theme.ensure_initialized();
        Renderer renderer(backend, theme);
        Figure   fig({.width = 800, .height = 600});
        auto&    ax = fig.subplot3d(1, 1, 1);
        ax.surface(axis, axis, z).opacity(0.5f);
        fig.compute_layout();
        for (const float azimuth : azimuths)
        {
            ax.camera().set_azimuth(azimuth);
            for (int frame = 0; frame < 4; ++frame)
                renderer.render_figure_content(fig);
        }
        return backend.last_indices;
    };
    const auto turned = order({30.0f, 210.0f});
    ASSERT_EQ(turned.size(), static_cast<size_t>((N - 1) * (N - 1) * 6));
    EXPECT_NE(turned, order({30.0f}));
    EXPECT_EQ(turned, order({210.0f}));
}
