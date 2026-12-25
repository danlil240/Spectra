// test_bugfix_render_draw.cpp — Regression tests for render-draw fixes that are
// testable without a GPU: polyline draw-range culling and the custom series
// type registry (owned descriptor storage, retired pipelines).

#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "core/figure_layout.hpp"
#include "render/renderer.hpp"
#include "render/series_type_registry.hpp"

using namespace spectra;

// ─── compute_line_draw_range ─────────────────────────────────────────────────

namespace
{

std::vector<float> iota_floats(size_t n, float start = 0.0f)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = start + static_cast<float>(i);
    return v;
}

void expect_within(const LineDrawRange& r, size_t n)
{
    EXPECT_LE(static_cast<size_t>(r.first_pt) + r.pt_count, n);
    if (r.seg_count > 0)
    {
        EXPECT_LE(static_cast<size_t>(r.first_seg) + r.seg_count + 1, n);
    }
}

}   // namespace

TEST(BugfixRenderDraw, NoCullDrawsEverything)
{
    auto x = iota_floats(10);
    auto r = compute_line_draw_range(x, x.size(), true, false, 0.0f, 0.0f);
    EXPECT_EQ(r.first_pt, 0u);
    EXPECT_EQ(r.pt_count, 10u);
    EXPECT_EQ(r.first_seg, 0u);
    EXPECT_EQ(r.seg_count, 9u);
}

TEST(BugfixRenderDraw, UnsortedDrawsEverything)
{
    std::vector<float> x = {3, 1, 2, 0, 5};
    auto               r = compute_line_draw_range(x, x.size(), false, true, 1.0f, 2.0f);
    EXPECT_EQ(r.pt_count, 5u);
    EXPECT_EQ(r.seg_count, 4u);
}

TEST(BugfixRenderDraw, SortedCullsToVisibleWindowWithMargin)
{
    auto x = iota_floats(1000);
    auto r = compute_line_draw_range(x, x.size(), true, true, 100.0f, 200.0f);
    // One point of margin on either side.
    EXPECT_EQ(r.first_pt, 99u);
    EXPECT_EQ(r.pt_count, 103u);   // indices 99..201
    EXPECT_EQ(r.first_seg, 99u);
    EXPECT_EQ(r.seg_count, 102u);
    expect_within(r, x.size());
}

// Bug #48: x longer than y — only point_count() points are uploaded, so the
// draw range must never exceed n even though x has more elements.
TEST(BugfixRenderDraw, RangeClampedToUploadedCountWhenXLonger)
{
    auto         x = iota_floats(3000);
    const size_t n = 500;   // min(x.size(), y.size())

    auto all = compute_line_draw_range(x, n, true, true, -1.0f, 5000.0f);
    EXPECT_EQ(all.first_pt, 0u);
    EXPECT_EQ(all.pt_count, n);
    EXPECT_EQ(all.seg_count, n - 1);
    expect_within(all, n);

    auto tail = compute_line_draw_range(x, n, true, true, 2000.0f, 2500.0f);
    expect_within(tail, n);

    auto nocull = compute_line_draw_range(x, n, true, false, 0.0f, 0.0f);
    EXPECT_EQ(nocull.pt_count, n);
    EXPECT_EQ(nocull.seg_count, n - 1);
}

TEST(BugfixRenderDraw, RangeClampedToXSizeWhenNLarger)
{
    auto x = iota_floats(10);
    auto r = compute_line_draw_range(x, 100, true, false, 0.0f, 0.0f);
    EXPECT_EQ(r.pt_count, 10u);
    EXPECT_EQ(r.seg_count, 9u);
}

// Bug #50: callers pass series-local bounds (absolute - x_offset).  With a
// large offset, the local window must select the matching local indices.
TEST(BugfixRenderDraw, LocalBoundsWithLargeOffset)
{
    auto         x       = iota_floats(1000);   // local x in [0, 999]
    const double xoff    = 1.7e9;
    const double abs_min = xoff + 0.0;
    const double abs_max = xoff + 999.0;
    auto         r       = compute_line_draw_range(x,
                                     x.size(),
                                     true,
                                     true,
                                     static_cast<float>(abs_min - xoff),
                                     static_cast<float>(abs_max - xoff));
    EXPECT_EQ(r.first_pt, 0u);
    EXPECT_EQ(r.pt_count, 1000u);
    EXPECT_EQ(r.seg_count, 999u);
}

TEST(BugfixRenderDraw, NanBoundsDisableCulling)
{
    auto        x   = iota_floats(50);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    auto        r   = compute_line_draw_range(x, x.size(), true, true, nan, 10.0f);
    EXPECT_EQ(r.pt_count, 50u);
    EXPECT_EQ(r.seg_count, 49u);
}

TEST(BugfixRenderDraw, EmptyAndTinyInputs)
{
    std::vector<float> empty;
    auto               r0 = compute_line_draw_range(empty, 0, true, true, 0.0f, 1.0f);
    EXPECT_EQ(r0.pt_count, 0u);
    EXPECT_EQ(r0.seg_count, 0u);

    std::vector<float> one = {1.0f};
    auto               r1  = compute_line_draw_range(one, 1, true, true, 0.0f, 1.0f);
    EXPECT_EQ(r1.pt_count, 1u);
    EXPECT_EQ(r1.seg_count, 0u);
}

// A plain line draws from its uploaded points, so the range stays bounded by
// the upload (bug #48 above).
TEST(BugfixRenderDraw, PlainLineLimitIsUploadedCount)
{
    EXPECT_EQ(line_draw_point_limit(3000, 500, false), 500u);
    EXPECT_EQ(line_draw_point_limit(500, 3000, false), 500u);
}

// An M4-decimated line uploads only its kept vertices (a few per pixel
// column), but the visible range is searched among its data points.  Bounding
// that search by the vertex count found nothing visible once the view started
// past the first few thousand points, so zoomed views of large lines (e.g. a
// 20 min flight log at 1 kHz) drew no line at all.
TEST(BugfixRenderDraw, DecimatedLineLimitIsPointCount)
{
    const size_t points   = 1'200'000;   // 1200 s at 1 kHz
    const size_t vertices = 3'200;       // M4 output for an 800-column view
    EXPECT_EQ(line_draw_point_limit(points, vertices, true), points);

    std::vector<float> x(points);
    for (size_t i = 0; i < points; ++i)
        x[i] = static_cast<float>(i) * 1e-3f;
    const auto r = compute_line_draw_range(x,
                                           line_draw_point_limit(points, vertices, true),
                                           true,
                                           true,
                                           297.5f,
                                           312.5f);
    EXPECT_GE(r.pt_count, 15'000u);   // ~15 s of 1 kHz samples are visible
    EXPECT_GE(r.first_pt, 297'000u);
    expect_within(r, points);
}

// ─── SeriesTypeRegistry ──────────────────────────────────────────────────────

namespace
{

const uint8_t kStubSpirv[] = {
    0x03, 0x02, 0x23, 0x07, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

void register_with_stack_layout(SeriesTypeRegistry& reg, const char* name)
{
    CustomPipelineDesc::VertexBinding   bindings[1]   = {{0, 8, 0}};
    CustomPipelineDesc::VertexAttribute attributes[2] = {{0, 0, 103, 0}, {1, 0, 100, 4}};

    CustomPipelineDesc pd;
    pd.vert_spirv             = kStubSpirv;
    pd.vert_spirv_size        = sizeof(kStubSpirv);
    pd.frag_spirv             = kStubSpirv;
    pd.frag_spirv_size        = sizeof(kStubSpirv);
    pd.vertex_bindings        = bindings;
    pd.vertex_binding_count   = 1;
    pd.vertex_attributes      = attributes;
    pd.vertex_attribute_count = 2;

    // Upload/cleanup lambdas taking gpu_state by value must still be accepted
    // (source compatibility with the by-reference slot signature).
    reg.register_type(
        name,
        pd,
        [](Backend&, const void*, void*, size_t) -> int { return 0; },
        [](Backend&, PipelineHandle, const void*, const float*, const SeriesPushConstants&) -> int
        { return 0; },
        [](const void*, size_t, float*) -> int { return 0; },
        [](Backend&, void*) {});

    // Scribble over the plugin's stack arrays to emulate them going out of scope.
    bindings[0]   = {99, 99, 99};
    attributes[0] = {99, 99, 99, 99};
    attributes[1] = {99, 99, 99, 99};
}

}   // namespace

// Bug #57: the vertex layout must be deep-copied at registration.
TEST(BugfixRenderDraw, RegistryCopiesVertexLayout)
{
    SeriesTypeRegistry reg;
    register_with_stack_layout(reg, "layout_a");
    // Register more types to force the internal vector to reallocate.
    for (int i = 0; i < 16; ++i)
        register_with_stack_layout(reg, ("filler_" + std::to_string(i)).c_str());

    const auto* entry = reg.find("layout_a");
    ASSERT_NE(entry, nullptr);
    const auto& d = entry->pipeline_desc;
    ASSERT_EQ(d.vertex_binding_count, 1u);
    ASSERT_EQ(d.vertex_attribute_count, 2u);
    ASSERT_NE(d.vertex_bindings, nullptr);
    ASSERT_NE(d.vertex_attributes, nullptr);
    EXPECT_EQ(d.vertex_bindings, entry->vertex_binding_storage.data());
    EXPECT_EQ(d.vertex_attributes, entry->vertex_attribute_storage.data());
    EXPECT_EQ(d.vertex_bindings[0].stride, 8u);
    EXPECT_EQ(d.vertex_bindings[0].binding, 0u);
    EXPECT_EQ(d.vertex_attributes[0].format, 103u);
    EXPECT_EQ(d.vertex_attributes[1].location, 1u);
    EXPECT_EQ(d.vertex_attributes[1].offset, 4u);
    EXPECT_EQ(d.vert_spirv, entry->vert_spirv_storage.data());
    EXPECT_EQ(d.frag_spirv, entry->frag_spirv_storage.data());
}

TEST(BugfixRenderDraw, RegistryWithoutVertexLayoutHasNullPointers)
{
    SeriesTypeRegistry reg;
    CustomPipelineDesc pd;
    pd.vert_spirv      = kStubSpirv;
    pd.vert_spirv_size = sizeof(kStubSpirv);
    pd.frag_spirv      = kStubSpirv;
    pd.frag_spirv_size = sizeof(kStubSpirv);
    reg.register_type("ssbo_only", pd, {}, {}, {});
    const auto* entry = reg.find("ssbo_only");
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->pipeline_desc.vertex_bindings, nullptr);
    EXPECT_EQ(entry->pipeline_desc.vertex_binding_count, 0u);
    EXPECT_EQ(entry->pipeline_desc.vertex_attributes, nullptr);
    EXPECT_EQ(entry->pipeline_desc.vertex_attribute_count, 0u);
}

// Bug #108: unregistering a type must hand its pipeline over for deferred
// destruction instead of dropping the handle.
TEST(BugfixRenderDraw, UnregisterRetiresPipeline)
{
    SeriesTypeRegistry reg;
    register_with_stack_layout(reg, "retire_me");
    register_with_stack_layout(reg, "keep_me");

    auto* entry = reg.find_mut("retire_me");
    ASSERT_NE(entry, nullptr);
    entry->pipeline.id                   = 42;
    reg.find_mut("keep_me")->pipeline.id = 7;

    EXPECT_TRUE(reg.take_retired_pipelines().empty());

    reg.unregister_type("retire_me");
    EXPECT_EQ(reg.find("retire_me"), nullptr);

    auto retired = reg.take_retired_pipelines();
    ASSERT_EQ(retired.size(), 1u);
    EXPECT_EQ(retired[0].id, 42u);
    EXPECT_TRUE(reg.take_retired_pipelines().empty());

    // The surviving entry keeps its pipeline and owned layout.
    const auto* kept = reg.find("keep_me");
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(kept->pipeline.id, 7u);
    EXPECT_EQ(kept->pipeline_desc.vertex_bindings, kept->vertex_binding_storage.data());
}

TEST(BugfixRenderDraw, UnregisterWithoutPipelineRetiresNothing)
{
    SeriesTypeRegistry reg;
    register_with_stack_layout(reg, "no_pipeline");
    reg.unregister_type("no_pipeline");
    EXPECT_TRUE(reg.take_retired_pipelines().empty());
}

// ─── Renderer::figure_background_region ──────────────────────────────────────
// A figure that overrides its background paints this region; it must cover the
// figure's canvas (axes plus margins) and never spill past the figure.

TEST(FigureBackgroundRegion, CoversAxesPlusMarginsWithinFigure)
{
    Figure fig({800, 600});
    fig.subplot(2, 2, 1);
    fig.subplot(2, 2, 4);

    const Rect r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.x, 0.0f);
    EXPECT_FLOAT_EQ(r.y, 0.0f);
    EXPECT_FLOAT_EQ(r.w, 800.0f);
    EXPECT_FLOAT_EQ(r.h, 600.0f);
}

TEST(FigureBackgroundRegion, FollowsCanvasOffsetAndClamps)
{
    Figure fig({1000, 800});
    auto&  ax = fig.subplot(1, 1, 1);
    // Window layout: canvas at (100, 50) of size 600x400 with the default margins.
    const auto& st = fig.style();
    ax.set_viewport(Rect{100.0f + st.margin_left,
                         50.0f + st.margin_top,
                         600.0f - st.margin_left - st.margin_right,
                         400.0f - st.margin_top - st.margin_bottom});

    Rect r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.x, 100.0f);
    EXPECT_FLOAT_EQ(r.y, 50.0f);
    EXPECT_FLOAT_EQ(r.w, 600.0f);
    EXPECT_FLOAT_EQ(r.h, 400.0f);

    // Scrolled content above the figure is clamped to the framebuffer.
    ax.set_viewport(Rect{10.0f, -300.0f, 500.0f, 900.0f});
    r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.x, 0.0f);
    EXPECT_FLOAT_EQ(r.y, 0.0f);
    EXPECT_FLOAT_EQ(r.h, 600.0f + st.margin_bottom);
}

// The window lays the axes out with more room at the right than the figure's own margin.
TEST(FigureBackgroundRegion, FillsThePageOfTheLayout)
{
    Figure fig({1000, 800});
    fig.subplot(2, 1, 1);
    fig.subplot(2, 1, 2);
    const auto&   st = fig.style();
    const Margins wide{st.margin_left, st.margin_right + 40.0f, st.margin_bottom, st.margin_top};
    layout_figure(fig, Rect{100.0f, 50.0f, 600.0f, 400.0f}, wide);
    Rect r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.x, 100.0f);
    EXPECT_FLOAT_EQ(r.y, 50.0f);
    EXPECT_FLOAT_EQ(r.w, 600.0f);
    EXPECT_FLOAT_EQ(r.h, 400.0f);

    // Higher than the window and scrolled: down to the end of what shows.
    layout_figure(fig, Rect{100.0f, -200.0f, 600.0f, 400.0f}, wide, 600.0f);
    r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.y, 0.0f);
    EXPECT_FLOAT_EQ(r.h, 800.0f);
}

TEST(FigureBackgroundRegion, NoAxesCoversWholeFigure)
{
    Figure     fig({320, 240});
    const Rect r = Renderer::figure_background_region(fig);
    EXPECT_FLOAT_EQ(r.w, 320.0f);
    EXPECT_FLOAT_EQ(r.h, 240.0f);
}
