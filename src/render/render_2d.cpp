// render_2d.cpp — series rendering (module primitives, lines, images, 3D) and selection highlight.
// Split from renderer.cpp for focused module ownership.

#include "renderer.hpp"

#include <cmath>

#include <algorithm>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes3d.hpp>

#include "ui/viewmodel/figure_view_model.hpp"
#include "ui/viewmodel/series_view_model.hpp"
#include "ui/workspace/plugin_guard.hpp"

#include "core/axis_scale.hpp"
#include "data/line_decimation.hpp"
#include "render/line_geometry.hpp"
#include "draw/scatter_marker.hpp"
#include "ui/theme/theme.hpp"

namespace spectra
{

LineDrawRange compute_line_draw_range(std::span<const float> x,
                                      size_t                 n,
                                      bool                   x_sorted,
                                      bool                   cull,
                                      float                  local_x_min,
                                      float                  local_x_max)
{
    // Never reference points beyond what both the x array and the GPU buffer hold.
    n = std::min(n, x.size());

    LineDrawRange r;
    r.pt_count  = static_cast<uint32_t>(n);
    r.seg_count = n > 1 ? static_cast<uint32_t>(n) - 1 : 0;

    if (!cull || !x_sorted || n <= 2 || std::isnan(local_x_min) || std::isnan(local_x_max))
        return r;

    const float* begin = x.data();
    const float* end   = begin + n;
    // Find first point >= x_min (with 1-point margin for segment connectivity)
    auto lo_idx = static_cast<size_t>(std::lower_bound(begin, end, local_x_min) - begin);
    if (lo_idx > 0)
        lo_idx--;   // include one segment before visible range

    // Find first point > x_max
    auto hi_idx = static_cast<size_t>(std::upper_bound(begin, end, local_x_max) - begin);
    if (hi_idx < n)
        hi_idx++;   // include one segment after visible range

    if (lo_idx < hi_idx && hi_idx <= n)
    {
        r.first_seg       = static_cast<uint32_t>(lo_idx);
        auto last_seg_end = static_cast<uint32_t>(hi_idx);
        if (last_seg_end > 0)
            last_seg_end--;   // segments = points - 1
        r.seg_count = (last_seg_end > r.first_seg) ? (last_seg_end - r.first_seg) : 0;

        r.first_pt = static_cast<uint32_t>(lo_idx);
        r.pt_count = static_cast<uint32_t>(hi_idx - lo_idx);
    }
    return r;
}

size_t line_draw_point_limit(size_t point_count, size_t uploaded_count, bool decimated)
{
    return decimated ? point_count : std::min(point_count, uploaded_count);
}

namespace
{

void set_line_dash(SeriesPushConstants& pc, LineStyle style, float width)
{
    if (style == LineStyle::Solid || style == LineStyle::None)
        return;
    const DashPattern dp = get_dash_pattern(style, width);
    for (int i = 0; i < dp.count && i < 8; ++i)
        pc.dash_pattern[i] = dp.segments[i];
    pc.dash_total = dp.total;
    pc.dash_count = dp.count;
}

}   // namespace

// Segment range of a Line2D's ssbo to draw for the visible point range:
// the plain points, the step vertices between the visible data points, or
// every vertex of an M4-decimated line (built for the visible range only).
LineDrawRange Renderer::line_segments_to_draw(const SeriesGpuData& gpu, const LineDrawRange& range)
{
    if (!gpu.line_transformed)
        return range;
    LineDrawRange r = range;
    // Nothing visible (or the line was emptied after the last upload): draw
    // none of the cached vertices.
    if (range.pt_count < 2)
    {
        r.seg_count = 0;
        return r;
    }
    if (gpu.line_decimated)
    {
        r.first_seg = 0;
        r.seg_count = gpu.line_vertex_count > 1 ? gpu.line_vertex_count - 1 : 0;
        return r;
    }
    const auto first =
        static_cast<uint32_t>(data::step_vertex_index(range.first_pt, gpu.line_draw_style));
    const auto last = static_cast<uint32_t>(
        data::step_vertex_index(range.first_pt + range.pt_count - 1, gpu.line_draw_style));
    r.first_seg = first;
    r.seg_count = last > first ? std::min(last, gpu.line_vertex_count - 1) - first : 0;
    return r;
}

// Draws what a series module listed, from the series' uploaded buffers.  `base`
// holds what every primitive shares (offset, opacity); counts are bounded by
// what was uploaded.
void Renderer::draw_series_primitives(SeriesGpuData&                   gpu,
                                      const SeriesPushConstants&       base,
                                      std::span<const SeriesPrimitive> primitives)
{
    using Kind = SeriesPrimitive::Kind;
    for (const SeriesPrimitive& p : primitives)
    {
        const bool   outliers = p.points == SeriesPrimitive::Points::Outliers;
        const size_t uploaded = p.kind == Kind::Fill ? gpu.fill_vertex_count
                                : outliers           ? gpu.outlier_count
                                                     : gpu.uploaded_count;
        if (p.first >= uploaded)
            continue;
        const auto available = static_cast<uint32_t>(uploaded) - p.first;

        SeriesPushConstants pc = base;
        pc.color[0]            = p.color.r;
        pc.color[1]            = p.color.g;
        pc.color[2]            = p.color.b;
        pc.color[3]            = p.color.a;
        switch (p.kind)
        {
            case Kind::Fill:
                if (!gpu.fill_buffer)
                    break;
                cmd().bind_pipeline(stat_fill_pipeline_);
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.fill_buffer, 0);
                cmd().draw(std::min(p.count, available), p.first);
                break;
            case Kind::Polyline:
            {
                const uint32_t count = std::min(p.count, available);
                if (count < 2)
                    break;
                pc.line_width = p.size;
                set_line_dash(pc, p.line, p.size);
                draw_polyline(pc, gpu, p.first, count - 1);
                break;
            }
            case Kind::Markers:
                draw_series_markers(gpu,
                                    pc,
                                    p,
                                    outliers ? gpu.outlier_buffer : gpu.ssbo,
                                    std::min(p.count, (available + p.stride - 1) / p.stride));
                break;
        }
    }
}

void Renderer::draw_series_markers(SeriesGpuData&         gpu,
                                   SeriesPushConstants    pc,
                                   const SeriesPrimitive& p,
                                   BufferHandle           points,
                                   uint32_t               count)
{
    if (count == 0 || !points)
        return;
    // Points with a colormap value are a vec4 buffer (x, y, value, pad) with a
    // vertex shader of its own, which also draws them in one colour.  The
    // fragment shader maps the value, so a new range needs no upload.
    const bool with_values =
        p.points == SeriesPrimitive::Points::Data && gpu.ssbo_stride_floats == 4;
    if (p.colormap && !p.flat && !with_values)
        note_unsupported("colormapped scatter (drawn in one color)");
    const bool colormapped = p.colormap && !p.flat && with_values;

    TextureHandle lut;   // set 2 of scatter_colormap.frag, declared for every draw
    if (with_values)
    {
        lut = p.colormap ? colormap_lut(gpu, *p.colormap) : gpu.lut_texture;
        if (!lut)
            lut = colormap_lut(gpu, Colormap{});
        if (!lut)
            return;
    }
    if (colormapped)
    {
        pc.dash_count      = 1;
        pc.dash_pattern[0] = p.value_min;
        pc.dash_pattern[1] = p.value_max;
        pc._pad2[0]        = 1.0f;
    }
    const ScatterMarkerParams marker =
        resolve_scatter_marker(p.marker, colormapped, plot_colors().bg_canvas.luminance());
    pc.marker_type = marker.marker_type;
    pc._pad2[1]    = marker.edge_mix;
    pc.point_size  = p.size;

    cmd().bind_pipeline(with_values ? scatter_colormap_pipeline_ : scatter_pipeline_);
    if (with_values)
        cmd().bind_texture(lut, 1);
    cmd().push_constants(pc);
    cmd().bind_buffer(points, 0);
    // The first point is the first *instance*: scatter.vert reads
    // points[gl_InstanceIndex] and uses gl_VertexIndex % 6 as the corner.
    if (p.stride == 1)
        cmd().draw_instanced(6, count, 0, p.first);
    else
        for (uint32_t i = 0; i < count; ++i)
            cmd().draw_instanced(6, 1, 0, p.first + i * p.stride);
}

SeriesView Renderer::series_view(const Series& series, const Color& color) const
{
    const auto& bg = plot_colors().bg_canvas;
    SeriesView  view{.series = series, .color = color, .background = Color{bg.r, bg.g, bg.b}};
    view.recolor = [](const void* self, const Color& c)
    { return static_cast<const Renderer*>(self)->series_view_color(c); };
    view.recolor_ctx = this;
    return view;
}

bool Renderer::draw_density_line(const LineSeries&          line,
                                 SeriesGpuData&             gpu,
                                 const SeriesPushConstants& pc,
                                 uint32_t                   first_pt,
                                 uint32_t                   pt_count,
                                 double                     view_cx,
                                 double                     view_cy)
{
    const LineView& v = line_view_;
    if (!v.density_valid || !image2d_pipeline_ || pt_count < 2)
        return false;
    const double ax0 = to_axis_space(v.xscale, v.x_min);
    const double ax1 = to_axis_space(v.xscale, v.x_max);
    const double ay0 = to_axis_space(v.yscale, v.y_min);
    const double ay1 = to_axis_space(v.yscale, v.y_max);
    if (!std::isfinite(ax0) || !std::isfinite(ax1) || !std::isfinite(ay0) || !std::isfinite(ay1)
        || !(ax1 > ax0) || !(ay1 > ay0))
        return false;

    const float               scale = std::max(backend_.pixel_scale(), 1.0f);
    SeriesGpuData::DensityKey key;
    key.generation = line.change_generation();
    key.x_min      = v.x_min;
    key.x_max      = v.x_max;
    key.y_min      = v.y_min;
    key.y_max      = v.y_max;
    key.cols       = v.columns;
    key.rows       = v.rows;
    key.first_pt   = first_pt;
    key.pt_count   = pt_count;
    for (int i = 0; i < 4; ++i)
        key.color[i] = pc.color[i];
    key.half_width = 0.5f * pc.line_width * scale;
    key.xscale     = v.xscale;
    key.yscale     = v.yscale;

    if (!gpu.density_texture || !(gpu.density_key == key))
    {
        const auto   xs   = line.x_data();
        const auto   ys   = line.y_data();
        const size_t n    = std::min({line.point_count(), xs.size(), ys.size()});
        const size_t end  = std::min(n, static_cast<size_t>(first_pt) + pt_count);
        const double xoff = line.x_offset();
        const double yoff = line.y_offset();
        const double sx   = static_cast<double>(v.columns) / (ax1 - ax0);
        const double sy   = static_cast<double>(v.rows) / (ay1 - ay0);
        auto         px   = [&](size_t i)
        { return (to_axis_space(v.xscale, static_cast<double>(xs[i]) + xoff) - ax0) * sx; };
        auto py = [&](size_t i)
        { return (to_axis_space(v.yscale, static_cast<double>(ys[i]) + yoff) - ay0) * sy; };

        density_grid_.reset(v.columns, v.rows);
        if (first_pt < end)
        {
            double x_prev = px(first_pt);
            double y_prev = py(first_pt);
            for (size_t i = static_cast<size_t>(first_pt) + 1; i < end; ++i)
            {
                const double x = px(i);
                const double y = py(i);
                density_grid_.add_segment(x_prev, y_prev, x, y, key.half_width);
                x_prev = x;
                y_prev = y;
            }
        }
        density_grid_.to_rgba(pc.color[0], pc.color[1], pc.color[2], pc.color[3], density_rgba_);

        if (gpu.density_texture)
            backend_.destroy_texture(gpu.density_texture);   // deferred by the backend
        gpu.density_texture = backend_.create_texture(v.columns, v.rows, density_rgba_.data());
        gpu.density_key     = key;
        if (!gpu.density_texture)
            return false;   // e.g. plot area above the device texture limit
    }

    // One straight-alpha RGBA quad over the plot area, texel per pixel
    // (nearest, row 0 at the bottom): see image2d.frag.
    SeriesPushConstants ipc{};
    ipc.color[3]        = 1.0f;
    ipc.opacity         = 1.0f;
    ipc.dash_pattern[0] = static_cast<float>(ax0 - view_cx);
    ipc.dash_pattern[1] = static_cast<float>(ax1 - view_cx);
    ipc.dash_pattern[2] = static_cast<float>(ay0 - view_cy);
    ipc.dash_pattern[3] = static_cast<float>(ay1 - view_cy);
    ipc.dash_count      = 2;   // FLAG_RGBA
    cmd().bind_pipeline(image2d_pipeline_);
    cmd().push_constants(ipc);
    cmd().bind_texture(gpu.density_texture, 0);
    cmd().bind_texture(gpu.density_texture, 1);
    cmd().draw(6);
    return true;
}

void Renderer::draw_polyline(SeriesPushConstants pc,
                             SeriesGpuData&      gpu,
                             uint32_t            first_seg,
                             uint32_t            seg_count)
{
    if (seg_count == 0 || !gpu.ssbo)
        return;
    const BufferHandle phase =
        pc.dash_count > 0 ? prepare_dash_phase_buffer(gpu, pc.dash_total) : BufferHandle{};
    set_line_polyline(pc, first_seg, first_seg + seg_count, static_cast<bool>(phase));
    cmd().bind_pipeline(line_pipeline_);
    cmd().push_constants(pc);
    cmd().bind_buffer(phase ? phase : gpu.ssbo, 0);
    cmd().draw(seg_count * 6, first_seg * 6);
}

void Renderer::render_series(Series&             series,
                             const Rect&         viewport,
                             const VisibleRange* visible,
                             double              view_cx,
                             double              view_cy,
                             int                 shape3d_range,
                             uint32_t            shape3d_first_shape,
                             uint32_t            shape3d_shape_count)
{
    auto it = series_gpu_data_.find(&series);
    if (it == series_gpu_data_.end())
        return;

    auto& gpu = it->second;
    // Custom plugin series keep their buffers in plugin-owned plugin_gpu_state
    // and images their data in textures; the other built-in types need the ssbo.
    if (!gpu.ssbo && gpu.type != SeriesType::Custom && gpu.type != SeriesType::Image2D)
        return;

    SeriesPushConstants pc{};

    // Read color/opacity via SeriesViewModel when available,
    // enabling per-view color/opacity overrides.
    Color eff_color;
    float eff_opacity = NAN;
    if (figure_vm_)
    {
        auto& svm   = figure_vm_->get_or_create_series_vm(&series);
        eff_color   = svm.effective_color();
        eff_opacity = svm.effective_opacity();
    }
    else
    {
        eff_color   = series.color();
        eff_opacity = series.opacity();
    }
    // 'k' / 'w' follow the theme foreground so they stay visible (see theme.hpp).
    eff_color   = series_view_color(ui::adapt_series_color_to_theme(eff_color, plot_colors()));
    pc.color[0] = eff_color.r;
    pc.color[1] = eff_color.g;
    pc.color[2] = eff_color.b;
    pc.color[3] = eff_color.a * eff_opacity;
    if (!dimmed_series_.empty()
        && std::find(dimmed_series_.begin(), dimmed_series_.end(), &series) != dimmed_series_.end())
        pc.color[3] *= DIMMED_SERIES_ALPHA;

    const auto& style = series.plot_style();
    pc.line_style     = static_cast<uint32_t>(style.line_style);
    pc.marker_type    = static_cast<uint32_t>(style.marker_style);
    pc.marker_size    = style.marker_size;
    pc.opacity        = style.opacity;

    // Camera-relative data_offset: bridges the gap between the series'
    // upload origin and the current view center.  Both origin and view_cx/cy
    // are double-precision, so the subtraction is exact; the result is small
    // (within the drift threshold) and converts to float without loss.
    pc.data_offset_x = static_cast<float>(gpu.origin_x - view_cx);
    pc.data_offset_y = static_cast<float>(gpu.origin_y - view_cy);

    // Use cached SeriesType to avoid 6x dynamic_cast per series per frame.
    // Only perform the single targeted static_cast for the known type.
    switch (gpu.type)
    {
        case SeriesType::Line2D:
        {
            auto* line = static_cast<LineSeries*>(&series);
            set_line_dash(pc, style.line_style, line->width());

            // Compute visible segment range via binary search on sorted x_data.
            // For unsorted data, fall back to drawing all segments.  Counts are
            // bounded by the points actually uploaded to the SSBO.
            // Visible range is in absolute coords; x_data is relative to the
            // series x_offset.  Convert in double (exact) then to float.
            const double xoff        = line->x_offset();
            const float  local_x_min = visible ? static_cast<float>(visible->x_min - xoff) : 0.0f;
            const float  local_x_max = visible ? static_cast<float>(visible->x_max - xoff) : 0.0f;
            const auto   range       = compute_line_draw_range(
                line->x_data(),
                line_draw_point_limit(line->point_count(), gpu.uploaded_count, gpu.line_decimated),
                line->x_is_sorted(),
                visible != nullptr,
                local_x_min,
                local_x_max);
            const auto     segs      = line_segments_to_draw(gpu, range);
            const uint32_t first_seg = segs.first_seg;
            const uint32_t seg_count = segs.seg_count;
            const uint32_t first_pt  = range.first_pt;
            const uint32_t pt_count  = range.pt_count;

            // Density mode: every segment translucent, so overlaps build up.
            // Dense enough to overlap, a solid line is drawn as one coverage
            // texture instead (see draw_density_line): hundreds of 8-bit blends
            // per pixel would stall short of the line colour.
            bool drew_density = false;
            if (line->dense_mode() == DenseLineMode::Density && line_view_.valid)
            {
                const float density = data::density_alpha(pt_count, line_view_.columns);
                pc.color[3] *= density;
                if (density < 1.0f && style.has_line() && seg_count > 0
                    && style.line_style == LineStyle::Solid && !gpu.line_transformed)
                {
                    pc.line_width = line->width();
                    drew_density =
                        draw_density_line(*line, gpu, pc, first_pt, pt_count, view_cx, view_cy);
                }
            }
            if (!drew_density && gpu.density_texture)
            {
                backend_.destroy_texture(gpu.density_texture);   // deferred by the backend
                gpu.density_texture = TextureHandle{};
                gpu.density_key     = {};
            }

            if (style.has_line() && seg_count > 0 && !drew_density)
            {
                pc.line_width = line->width();
                draw_polyline(pc, gpu, first_seg, seg_count);
            }
            if (style.has_marker() && pt_count > 0 && (!gpu.line_transformed || gpu.marker_count))
            {
                cmd().bind_pipeline(scatter_pipeline_);
                pc.point_size = style.marker_size;
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                // first_pt is the first *instance*: scatter.vert reads
                // points[gl_InstanceIndex] and uses gl_VertexIndex % 6 as the corner.
                // Step lines keep their data points after the line vertices.
                const uint32_t base = gpu.line_transformed ? gpu.marker_base : 0;
                cmd().draw_instanced(6, pt_count, 0, base + first_pt);
            }
            break;
        }
        case SeriesType::ChunkedLine2D:
        {
            auto* cl = static_cast<ChunkedLineSeries*>(&series);
            if (gpu.uploaded_count < 2)
                break;

            set_line_dash(pc, style.line_style, cl->width());

            uint32_t seg_count = static_cast<uint32_t>(gpu.uploaded_count) - 1;
            auto     pt_count  = static_cast<uint32_t>(gpu.uploaded_count);

            if (style.has_line() && seg_count > 0)
            {
                pc.line_width = cl->width();
                draw_polyline(pc, gpu, 0, seg_count);
            }
            if (style.has_marker() && pt_count > 0)
            {
                cmd().bind_pipeline(scatter_pipeline_);
                pc.point_size = style.marker_size;
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().draw_instanced(6, pt_count, 0);
            }
            break;
        }
        case SeriesType::Module:
            series_draws_.clear();
            gpu.module->build(
                series_view(series, Color{pc.color[0], pc.color[1], pc.color[2], pc.color[3]}),
                series_draws_);
            draw_series_primitives(gpu, pc, series_draws_.items());
            break;
        case SeriesType::Line3D:
        {
            if (!require_pipeline(line3d_pipeline_, "3D line"))
                break;
            auto* line3d = static_cast<LineSeries3D*>(&series);
            if (line3d->point_count() > 1)
            {
                bool is_transparent = (pc.color[3] * pc.opacity) < 0.99f;
                cmd().bind_pipeline(is_transparent ? line3d_transparent_pipeline_
                                                   : line3d_pipeline_);
                pc.line_width = line3d->width();
                // Depth shade strength (line3d.frag).
                pc._pad2[0] = line3d->depth_shade() ? DEPTH_SHADE_STRENGTH : 0.0f;
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                uint32_t segments = static_cast<uint32_t>(line3d->point_count()) - 1;
                cmd().draw(segments * 6);
            }
            break;
        }
        case SeriesType::Scatter3D:
        {
            if (!require_pipeline(scatter3d_pipeline_, "3D scatter"))
                break;
            auto* scatter3d      = static_cast<ScatterSeries3D*>(&series);
            bool  is_transparent = (pc.color[3] * pc.opacity) < 0.99f;
            cmd().bind_pipeline(is_transparent ? scatter3d_transparent_pipeline_
                                               : scatter3d_pipeline_);
            pc.point_size = scatter3d->size();
            // Honour the series' marker style (filled, square, ...); without an
            // explicit style use the same default dot as 2D scatter.
            const ScatterMarkerParams marker =
                resolve_scatter_marker(scatter3d->marker_style(),
                                       scatter3d->has_colormap(),
                                       plot_colors().bg_canvas.luminance());
            pc.marker_type = marker.marker_type;
            pc._pad2[1]    = marker.edge_mix;
            // Per-point colours / sizes: two vec4 per point (render_upload).
            pc._pad2[0] = gpu.ssbo_stride_floats == 8 ? 1.0f : 0.0f;
            // Depth shade strength (scatter3d.frag).
            pc.dash_total = scatter3d->depth_shade() ? DEPTH_SHADE_STRENGTH : 0.0f;
            cmd().push_constants(pc);
            cmd().bind_buffer(gpu.ssbo, 0);
            cmd().draw_instanced(6, static_cast<uint32_t>(scatter3d->point_count()));
            break;
        }
        case SeriesType::Surface3D:
        {
            if (!require_pipeline(surface3d_pipeline_, "3D surface"))
                break;
            auto* surface = static_cast<SurfaceSeries*>(&series);
            if (gpu.index_buffer)
            {
                // A translucent user colormap needs the sorted, no-depth-write pipeline too.
                bool is_transparent = (pc.color[3] * pc.opacity) < 0.99f
                                      || surface->colormap_alpha()
                                      || surface->cmap().has_transparency();
                // Colormap (see surface3d.frag): the lookup table is set 2, bound
                // for every surface draw since the shader always declares it;
                // dash_count = 1 enables it, dash_pattern[0..1] = data value
                // range, dash_pattern[2..4] = colormap alpha on/min/max.  The
                // vertex z is the data value, so the colours follow the data and
                // not the axes limits.
                const TextureHandle lut = colormap_lut(gpu, surface->cmap());
                if (!lut)
                    break;
                pc.dash_count      = surface->cmap().is_none() ? 0 : 1;
                pc.dash_pattern[0] = surface->colormap_min();
                pc.dash_pattern[1] = surface->colormap_max();
                pc.dash_pattern[2] = surface->colormap_alpha() ? 1.0f : 0.0f;
                pc.dash_pattern[3] = surface->colormap_alpha_min();
                pc.dash_pattern[4] = surface->colormap_alpha_max();
                if (surface->wireframe())
                {
                    if (!surface->is_wireframe_mesh_generated())
                        return;
                    cmd().bind_pipeline(is_transparent ? surface_wireframe3d_transparent_pipeline_
                                                       : surface_wireframe3d_pipeline_);
                    cmd().bind_texture(lut, 1);
                    pc._pad2[0] = surface->ambient();
                    pc._pad2[1] = surface->specular();
                    if (surface->shininess() > 0.0f)
                    {
                        pc.marker_size = surface->shininess();
                        pc.marker_type = 0;
                    }
                    cmd().push_constants(pc);
                    cmd().bind_buffer(gpu.ssbo, 0);
                    cmd().bind_index_buffer(gpu.index_buffer);
                    cmd().draw_indexed(
                        static_cast<uint32_t>(surface->wireframe_mesh().indices.size()));
                }
                else
                {
                    if (!surface->is_mesh_generated())
                        return;
                    const auto& surf_mesh = surface->mesh();
                    cmd().bind_pipeline(is_transparent ? surface3d_transparent_pipeline_
                                                       : surface3d_pipeline_);
                    cmd().bind_texture(lut, 1);
                    pc._pad2[0] = surface->ambient();
                    pc._pad2[1] = surface->specular();
                    if (surface->shininess() > 0.0f)
                    {
                        pc.marker_size = surface->shininess();
                        pc.marker_type = 0;
                    }
                    cmd().push_constants(pc);
                    cmd().bind_buffer(gpu.ssbo, 0);
                    cmd().bind_index_buffer(sorted_index_buffer_or(gpu, is_transparent));
                    cmd().draw_indexed(static_cast<uint32_t>(surf_mesh.indices.size()));

                    // Edge lines over the faces, in the edge colour (unlit).
                    if (surface->show_edges() && gpu.aux_index_buffer && gpu.aux_index_count > 0)
                    {
                        SeriesPushConstants epc = pc;
                        const Color&        ec  = surface->edge_color();
                        epc.color[0]            = ec.r;
                        epc.color[1]            = ec.g;
                        epc.color[2]            = ec.b;
                        epc.color[3]            = ec.a * pc.color[3];
                        epc.dash_count          = 0;
                        epc.dash_pattern[2]     = 0.0f;
                        epc.dash_pattern[5]     = 1.0f;
                        const bool edge_blend   = epc.color[3] * epc.opacity < 0.99f;
                        cmd().bind_pipeline(edge_blend ? surface_wireframe3d_transparent_pipeline_
                                                       : surface_wireframe3d_pipeline_);
                        cmd().bind_texture(lut, 1);
                        cmd().push_constants(epc);
                        cmd().bind_buffer(gpu.ssbo, 0);
                        cmd().bind_index_buffer(gpu.aux_index_buffer);
                        cmd().draw_indexed(static_cast<uint32_t>(gpu.aux_index_count));
                    }
                }

                // Contour projection on the floor of the box (colormapped iso-lines).
                if (surface->contour_projection() && gpu.aux_vertex_buffer
                    && gpu.aux_vertex_count > 0)
                {
                    SeriesPushConstants cpc = pc;
                    cpc.dash_pattern[2]     = 0.0f;
                    cpc.dash_pattern[5]     = 2.0f;
                    cpc.dash_pattern[6]     = contour_floor_z_;
                    cpc.color[3]            = 1.0f;
                    cpc.opacity             = 1.0f;
                    cmd().bind_pipeline(surface_wireframe3d_pipeline_);
                    cmd().bind_texture(lut, 1);
                    cmd().push_constants(cpc);
                    cmd().bind_buffer(gpu.aux_vertex_buffer, 0);
                    cmd().draw(static_cast<uint32_t>(gpu.aux_vertex_count));
                }
            }
            break;
        }
        case SeriesType::Mesh3D:
        {
            if (!require_pipeline(mesh3d_pipeline_, "3D mesh"))
                break;
            auto* mesh = static_cast<MeshSeries*>(&series);
            if (mesh->wireframe())
            {
                // Unique triangle edges as depth-tested lines in the series
                // colour: the flat, unlit line mode 3 of surface3d.vert/.frag.
                // Unlike surface edges over faces (mode 1) the lines are not
                // pulled towards the camera, so edges lying on a box face are
                // not clipped by the box discard.  The pipeline layout needs a
                // lookup table bound even though no colormap is applied.
                if (!require_pipeline(surface_wireframe3d_pipeline_, "3D mesh wireframe")
                    || !gpu.aux_index_buffer || gpu.aux_index_count == 0)
                    break;
                const TextureHandle lut = colormap_lut(gpu, Colormap{});
                if (!lut)
                    break;
                SeriesPushConstants wpc = pc;
                wpc.dash_count          = 0;
                wpc.dash_pattern[2]     = 0.0f;
                wpc.dash_pattern[5]     = 3.0f;
                const bool blend        = (wpc.color[3] * wpc.opacity) < 0.99f;
                cmd().bind_pipeline(blend ? surface_wireframe3d_transparent_pipeline_
                                          : surface_wireframe3d_pipeline_);
                cmd().bind_texture(lut, 1);
                cmd().push_constants(wpc);
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().bind_index_buffer(gpu.aux_index_buffer);
                cmd().draw_indexed(static_cast<uint32_t>(gpu.aux_index_count));
                break;
            }
            if (gpu.index_buffer)
            {
                bool is_transparent = (pc.color[3] * pc.opacity) < 0.99f;
                cmd().bind_pipeline(is_transparent ? mesh3d_transparent_pipeline_
                                                   : mesh3d_pipeline_);
                pc._pad2[0] = mesh->ambient();
                pc._pad2[1] = mesh->specular();
                if (mesh->shininess() > 0.0f)
                {
                    pc.marker_size = mesh->shininess();
                    pc.marker_type = 0;
                }
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().bind_index_buffer(sorted_index_buffer_or(gpu, is_transparent));
                cmd().draw_indexed(static_cast<uint32_t>(mesh->indices().size()));
            }
            break;
        }
        case SeriesType::Shape3D:
        {
            if (!require_pipeline(mesh3d_pipeline_, "3D shape"))
                break;
            auto* sh3d = static_cast<ShapeSeries3D*>(&series);
            if (gpu.index_buffer)
            {
                pc._pad2[0] = sh3d->ambient();
                pc._pad2[1] = sh3d->specular();
                if (sh3d->shininess() > 0.0f)
                {
                    pc.marker_size = sh3d->shininess();
                    pc.marker_type = 0;
                }

                // One indexed draw per colour range.  Ranges with the
                // zero-alpha sentinel keep the series colour; explicit
                // per-shape colours replace it.  Opaque ranges are drawn
                // before transparent ones so the latter blend over them.
                // shape3d_range restricts the draw to the opaque ranges or to
                // one range, for the 3D opaque/transparent passes.
                const auto     ranges    = sh3d->draw_ranges();
                const auto     idx_limit = static_cast<uint32_t>(gpu.index_count);
                const int      last_pass = shape3d_range == kShape3DOpaqueRanges ? 1 : 2;
                PipelineHandle bound{};
                for (int pass = 0; pass < last_pass; ++pass)
                {
                    for (size_t ri = 0; ri < ranges.size(); ++ri)
                    {
                        const auto& r = ranges[ri];
                        if (shape3d_range >= 0 && ri != static_cast<size_t>(shape3d_range))
                            continue;
                        // Optionally narrow one range to a run of its shapes.
                        uint32_t first = r.first_index;
                        uint32_t total = r.index_count;
                        if (shape3d_range >= 0 && shape3d_shape_count > 0)
                        {
                            const auto   shapes = sh3d->shape_ranges();
                            const size_t s0 = std::max<size_t>(shape3d_first_shape, r.first_shape);
                            const size_t s1 = std::min<size_t>(
                                {shapes.size(),
                                 static_cast<size_t>(shape3d_first_shape) + shape3d_shape_count,
                                 static_cast<size_t>(r.first_shape) + r.shape_count});
                            if (s0 >= s1)
                                continue;
                            first = shapes[s0].first_index;
                            total = shapes[s1 - 1].first_index + shapes[s1 - 1].index_count - first;
                        }
                        if (first >= idx_limit)
                            continue;
                        const uint32_t      count    = std::min(total, idx_limit - first);
                        SeriesPushConstants range_pc = pc;
                        if (!r.inherits_series_color())
                        {
                            const Color rc    = series_view_color(r.color);
                            range_pc.color[0] = rc.r;
                            range_pc.color[1] = rc.g;
                            range_pc.color[2] = rc.b;
                            range_pc.color[3] = rc.a;
                        }
                        const bool transparent =
                            shape3d_range_transparent(r, pc.color[3], pc.opacity);
                        if (transparent != (pass == 1))
                            continue;
                        const PipelineHandle pipe =
                            transparent ? mesh3d_transparent_pipeline_ : mesh3d_pipeline_;
                        if (pipe.id != bound.id)
                        {
                            cmd().bind_pipeline(pipe);
                            cmd().bind_buffer(gpu.ssbo, 0);
                            // Translucent ranges use this frame's back-to-front
                            // triangle order when one was prepared (3D pass).
                            const int  sorted_slot = gpu.sorted_ready_slot;
                            const bool use_sorted =
                                transparent && sorted_slot >= 0
                                && gpu.sorted_ready_serial == render_pass_serial_
                                && gpu.sorted_index_buffer[sorted_slot];
                            cmd().bind_index_buffer(use_sorted
                                                        ? gpu.sorted_index_buffer[sorted_slot]
                                                        : gpu.index_buffer);
                            bound = pipe;
                        }
                        cmd().push_constants(range_pc);
                        cmd().draw_indexed(count, first, 0);
                    }
                }
            }
            break;
        }
        case SeriesType::Custom:
        {
            if (series_type_registry_)
            {
                auto entry = series_type_registry_->find_shared(gpu.custom_type_name);
                // Series of a disabled plugin's type are not drawn.
                if (entry && !entry->enabled.load(std::memory_order_relaxed))
                    break;
                // Types registered after Renderer::init() (i.e. by plugins) have
                // no pipeline yet: create it lazily here on the render thread.
                if (entry && !entry->pipeline && !entry->pipeline_failed)
                    series_type_registry_->create_pipelines(backend_);
                if (entry && entry->draw_fn && entry->pipeline && !entry->faulted)
                {
                    // Runs in order with the draws around it: at once on the
                    // Backend, at replay when the series draws are recorded.
                    const std::array<float, 4> viewport_xywh{viewport.x,
                                                             viewport.y,
                                                             viewport.w,
                                                             viewport.h};
                    const void*                state = gpu.plugin_gpu_state;
                    cmd().with_backend(
                        [entry, state, viewport_xywh, pc](Backend& b)
                        {
                            if (entry->faulted)
                                return;
                            auto result =
                                plugin_guard_invoke(entry->type_name.c_str(),
                                                    [&]() {
                                                        entry->draw_fn(b,
                                                                       entry->pipeline,
                                                                       state,
                                                                       viewport_xywh.data(),
                                                                       pc);
                                                    });
                            if (result != PluginCallResult::Success)
                                entry->faulted = true;
                        });
                }
            }
            break;
        }
        case SeriesType::Image2D:
        {
            auto* img = static_cast<ImageSeries*>(&series);
            if (img->empty() || !require_pipeline(image2d_pipeline_, "image"))
                break;
            // A CVD preview toggle rebuilds the lookup table (cheap otherwise).
            if (!img->is_rgba() && gpu.lut_cvd != cvd_preview_)
                upload_image_textures(*img, gpu);
            const TextureHandle lut = img->is_rgba() ? gpu.image_texture : gpu.lut_texture;
            if (!gpu.image_texture || !lut)
                break;   // e.g. grid larger than the device texture limit
            // Quad corners in axis space relative to the view centre (the
            // projection is centred there, see render_axes).  On a log axis
            // the corners are mapped; the grid is stretched linearly between.
            const double ax0 = to_axis_space(gpu.upload_xscale, img->x0()) - view_cx;
            const double ax1 = to_axis_space(gpu.upload_xscale, img->x1()) - view_cx;
            const double ay0 = to_axis_space(gpu.upload_yscale, img->y0()) - view_cy;
            const double ay1 = to_axis_space(gpu.upload_yscale, img->y1()) - view_cy;
            if (!std::isfinite(ax0) || !std::isfinite(ax1) || !std::isfinite(ay0)
                || !std::isfinite(ay1))
                break;
            SeriesPushConstants ipc{};
            ipc.color[3]        = eff_opacity;
            ipc.opacity         = eff_opacity;
            ipc.dash_pattern[0] = static_cast<float>(ax0);
            ipc.dash_pattern[1] = static_cast<float>(ax1);
            ipc.dash_pattern[2] = static_cast<float>(ay0);
            ipc.dash_pattern[3] = static_cast<float>(ay1);
            ipc.dash_pattern[4] = img->vmin();
            ipc.dash_pattern[5] = img->vmax();
            // Flags: keep in sync with src/gpu/shaders/image2d.frag.
            int flags = 0;
            if (img->interpolation() == ImageInterpolation::Bilinear)
                flags |= 1;
            if (img->is_rgba())
                flags |= 2;
            if (!img->levels().empty())
                flags |= 4;
            if (img->node_aligned())
                flags |= 8;
            if (img->origin() == ImageOrigin::Upper)
                flags |= 16;
            ipc.dash_count = flags;
            cmd().bind_pipeline(image2d_pipeline_);
            cmd().push_constants(ipc);
            cmd().bind_texture(gpu.image_texture, 0);
            cmd().bind_texture(lut, 1);
            cmd().draw(6);
            break;
        }
        case SeriesType::Unknown:
            break;
    }
}

// Selection highlight.
//
// 2D series get a soft accent halo drawn UNDER the series (render_axes calls
// render_selection_halo() right before the series itself), so the series keeps
// its own colour, width, dashes and markers while it is selected and a style
// edit is visible as it is made.  3D series keep the accent overlay on top.
namespace
{
// Per-point dots only when the visible points are few enough to tell apart.
constexpr uint32_t SELECTION_DOTS_MAX_POINTS = 300;
constexpr float    SELECTION_HALO_EXTRA_PX   = 6.0f;
constexpr float    SELECTION_HALO_ALPHA      = 0.35f;
}   // namespace

void Renderer::render_selection_highlight(AxesBase& axes, const Rect& /*viewport*/)
{
    for (const auto* sel : selected_series_)
    {
        if (!sel)
            continue;

        // Check this series belongs to this axes
        bool found = false;
        for (const auto& sp : axes.series())
        {
            if (sp.get() == sel)
            {
                found = true;
                break;
            }
        }
        if (found)
            render_selection_halo(axes, *sel);
    }
}

bool Renderer::is_series_selected(const Series* series) const
{
    return std::find(selected_series_.begin(), selected_series_.end(), series)
           != selected_series_.end();
}

void Renderer::render_selection_halo(AxesBase& axes, const Series& series)
{
    const auto& accent = plot_colors().accent;
    const auto* sel    = &series;
    {
        auto it = series_gpu_data_.find(sel);
        if (it == series_gpu_data_.end() || !it->second.ssbo)
            return;

        auto& gpu = it->second;

        SeriesPushConstants pc{};
        pc.color[0]     = accent.r;
        pc.color[1]     = accent.g;
        pc.color[2]     = accent.b;
        pc.color[3]     = 0.85f;
        pc.opacity      = 1.0f;
        const bool halo = dynamic_cast<Axes*>(&axes) != nullptr;   // 2D: under the series
        if (halo)
            pc.color[3] = SELECTION_HALO_ALPHA;

        // Camera-relative data_offset for 2D selection highlight
        auto agpu_it = axes_gpu_data_.find(&axes);
        if (agpu_it != axes_gpu_data_.end())
        {
            pc.data_offset_x = static_cast<float>(gpu.origin_x - agpu_it->second.view_center_x);
            pc.data_offset_y = static_cast<float>(gpu.origin_y - agpu_it->second.view_center_y);
        }

        switch (gpu.type)
        {
            case SeriesType::Line2D:
            {
                auto* line = static_cast<const LineSeries*>(sel);
                if (line->point_count() < 2)
                    break;

                // Apply visible-range culling (same as normal render path):
                // same cached per-frame limits, converted to series-local x.
                const bool is_2d       = dynamic_cast<Axes*>(&axes) != nullptr;
                const bool cull        = is_2d && agpu_it != axes_gpu_data_.end();
                float      local_x_min = 0.0f;
                float      local_x_max = 0.0f;
                if (cull)
                {
                    const double xoff = line->x_offset();
                    local_x_min       = static_cast<float>(agpu_it->second.cached_xlim_min - xoff);
                    local_x_max       = static_cast<float>(agpu_it->second.cached_xlim_max - xoff);
                }
                const auto range =
                    compute_line_draw_range(line->x_data(),
                                            line_draw_point_limit(line->point_count(),
                                                                  gpu.uploaded_count,
                                                                  gpu.line_decimated),
                                            line->x_is_sorted(),
                                            cull,
                                            local_x_min,
                                            local_x_max);
                const auto     segs      = line_segments_to_draw(gpu, range);
                const uint32_t first_seg = segs.first_seg;
                const uint32_t seg_count = segs.seg_count;
                const uint32_t first_pt  = range.first_pt;
                const uint32_t pt_count  = range.pt_count;

                const float halo_w = line->width() + SELECTION_HALO_EXTRA_PX;
                // A markers-only series has no line to put a halo under.
                const bool has_line = line->line_style() != LineStyle::None;
                if (seg_count > 0 && has_line)
                {
                    pc.line_width = halo_w;
                    draw_polyline(pc, gpu, first_seg, seg_count);
                }
                // Point dots only where the ssbo holds the data points, and
                // only while they are few enough to be told apart.
                if (pt_count > 0 && (pt_count <= SELECTION_DOTS_MAX_POINTS || !has_line)
                    && !gpu.line_transformed)
                {
                    cmd().bind_pipeline(scatter_pipeline_);
                    pc.point_size  = halo_w + 3.0f;
                    pc.marker_type = static_cast<uint32_t>(MarkerStyle::FilledCircle);
                    cmd().push_constants(pc);
                    cmd().bind_buffer(gpu.ssbo, 0);
                    cmd().draw_instanced(6, pt_count, 0, first_pt);
                }
                break;
            }
            case SeriesType::ChunkedLine2D:
            {
                if (gpu.uploaded_count < 2)
                    break;

                uint32_t seg_count = static_cast<uint32_t>(gpu.uploaded_count) - 1;
                auto     pt_count  = static_cast<uint32_t>(gpu.uploaded_count);

                float halo_w = 2.0f + SELECTION_HALO_EXTRA_PX;
                if (auto* chunked_line = dynamic_cast<const LineSeries*>(sel))
                    halo_w = chunked_line->width() + SELECTION_HALO_EXTRA_PX;
                if (seg_count > 0)
                {
                    pc.line_width = halo_w;
                    draw_polyline(pc, gpu, 0, seg_count);
                }
                if (pt_count > 0 && pt_count <= SELECTION_DOTS_MAX_POINTS)
                {
                    cmd().bind_pipeline(scatter_pipeline_);
                    pc.point_size  = halo_w + 3.0f;
                    pc.marker_type = static_cast<uint32_t>(MarkerStyle::FilledCircle);
                    cmd().push_constants(pc);
                    cmd().bind_buffer(gpu.ssbo, 0);
                    cmd().draw_instanced(6, pt_count, 0);
                }
                break;
            }
            case SeriesType::Module:
                if (!gpu.module->halo)
                    break;
                series_draws_.clear();
                gpu.module->halo(
                    series_view(series, Color{pc.color[0], pc.color[1], pc.color[2], pc.color[3]}),
                    series_draws_);
                draw_series_primitives(gpu, pc, series_draws_.items());
                break;
            case SeriesType::Line3D:
            {
                auto* line3d = static_cast<const LineSeries3D*>(sel);
                if (line3d->point_count() < 2)
                    break;
                cmd().bind_pipeline(line3d_pipeline_);
                pc.line_width = 1.5f;
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                uint32_t segments = static_cast<uint32_t>(line3d->point_count()) - 1;
                cmd().draw(segments * 6);

                if (line3d->point_count() > 0)
                {
                    cmd().bind_pipeline(scatter3d_pipeline_);
                    pc.point_size  = 5.0f;
                    pc.marker_type = static_cast<uint32_t>(MarkerStyle::FilledCircle);
                    cmd().push_constants(pc);
                    cmd().bind_buffer(gpu.ssbo, 0);
                    cmd().draw_instanced(6, static_cast<uint32_t>(line3d->point_count()));
                }
                break;
            }
            case SeriesType::Scatter3D:
            {
                auto* scatter3d = static_cast<const ScatterSeries3D*>(sel);
                if (scatter3d->point_count() == 0)
                    break;
                cmd().bind_pipeline(scatter3d_pipeline_);
                // Per-point colours / sizes pack two vec4 per point
                // (render_upload); 2 = read that layout, grow each point's own
                // size by point_size and keep the accent colour.
                const bool packed = gpu.ssbo_stride_floats == 8;
                pc._pad2[0]       = packed ? 2.0f : 0.0f;
                pc.point_size     = packed ? 3.0f : scatter3d->size() + 3.0f;
                pc.marker_type    = static_cast<uint32_t>(MarkerStyle::Circle);
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().draw_instanced(6, static_cast<uint32_t>(scatter3d->point_count()));
                break;
            }
            default:
                break;
        }
    }
}

}   // namespace spectra
