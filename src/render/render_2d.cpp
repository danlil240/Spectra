// render_2d.cpp — series rendering (module primitives, lines, images, 3D) and selection highlight.
// Split from renderer.cpp for focused module ownership.

#include "renderer.hpp"

#include <cmath>

#include <algorithm>
#include <array>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes3d.hpp>

#include "core/plugin_guard.hpp"

#include "core/axis_scale.hpp"
#include "data/line_decimation.hpp"
#include "render/line_geometry.hpp"
#include "draw/limit_draws.hpp"
#include "draw/scatter_marker.hpp"
#include "draw/plot_colors.hpp"
#include "draw/series_look.hpp"

namespace spectra
{

LineDrawRange compute_line_draw_range(const data::SampleView& x,
                                      size_t                  n,
                                      bool                    x_sorted,
                                      bool                    cull,
                                      double                  local_x_min,
                                      double                  local_x_max)
{
    // Never reference points beyond what both the x array and the GPU buffer hold.
    n = std::min(n, x.size());

    LineDrawRange r;
    r.pt_count  = static_cast<uint32_t>(n);
    r.seg_count = n > 1 ? static_cast<uint32_t>(n) - 1 : 0;

    if (!cull || !x_sorted || n <= 2 || std::isnan(local_x_min) || std::isnan(local_x_max))
        return r;

    const data::SampleView points = x.first(n);
    // Find first point >= x_min (with 1-point margin for segment connectivity)
    size_t lo_idx = points.lower_bound(local_x_min);
    if (lo_idx > 0)
        lo_idx--;   // include one segment before visible range

    // Find first point > x_max
    size_t hi_idx = points.upper_bound(local_x_max);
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

size_t line_draw_point_limit(size_t point_count, size_t uploaded_count, bool partial)
{
    return partial ? point_count : std::min(point_count, uploaded_count);
}

namespace
{

// The corners of an image along one axis, and for a log or sqrt axis what
// image2d.frag needs to find the samples between them (extent_fraction()).
struct ImageAxis
{
    double               a0 = 0.0;   // axis space
    double               a1 = 0.0;
    std::array<float, 4> inverse{};
};

ImageAxis image_axis(ScaleType scale, double v0, double v1, AxisLimits view)
{
    ImageAxis out{.a0 = to_axis_space(scale, v0), .a1 = to_axis_space(scale, v1)};
    if (!is_nonlinear_scale(scale))
        return out;
    // The part near the view: an image from 0 up has no end on a log axis.
    view = axis_space_limits(scale, view);
    if (view.min > view.max)
        std::swap(view.min, view.max);
    const double margin = view.max - view.min;
    out.a0              = std::clamp(out.a0, view.min - margin, view.max + margin);
    out.a1              = std::clamp(out.a1, view.min - margin, view.max + margin);

    const double width = v1 - v0;
    const auto   set   = [&](double from, double gain, double c, double d)
    {
        out.inverse = {static_cast<float>(from),
                       static_cast<float>(gain),
                       static_cast<float>(c),
                       static_cast<float>(d)};
    };
    if (is_log_scale(scale))
    {
        const double ref   = std::max(out.a0, out.a1);
        const double value = from_axis_space(scale, ref);
        const double ln    = std::log(log_scale_base(scale));
        set((value - v0) / width, value / width, (out.a0 - ref) * ln, (out.a1 - ref) * ln);
    }
    else
    {
        const double value = from_axis_space(scale, out.a0);
        set((value - v0) / width, 1.0 / width, out.a0, out.a1 - out.a0);
    }
    return out;
}

}   // namespace

// Segment range of a line's ssbo to draw for the visible point range:
// the plain points (or the window of them that is uploaded), the step vertices
// between the visible data points, or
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
    if (gpu.line_window)
    {
        const uint32_t begin = gpu.line_window_first;
        const uint32_t end   = begin + gpu.line_vertex_count;
        const uint32_t from  = std::max(range.first_pt, begin);
        const uint32_t to    = std::min(range.first_pt + range.pt_count, end);
        r.first_seg          = from - begin;
        r.seg_count          = to > from ? to - from - 1 : 0;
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
// what was uploaded.  Samples outside `visible` are left out.  True when a line
// was drawn as its density texture.
bool Renderer::draw_series_primitives(const Series&                    series,
                                      SeriesGpuData&                   gpu,
                                      const SeriesPushConstants&       base,
                                      std::span<const SeriesPrimitive> primitives,
                                      const VisibleRange*              visible,
                                      double                           view_cx,
                                      double                           view_cy)
{
    using Kind = SeriesPrimitive::Kind;

    bool drew_density = false;
    for (const SeriesPrimitive& p : primitives)
    {
        if (p.kind == Kind::Image)
        {
            draw_series_image(*p.image, gpu, p.color.a, view_cx, view_cy);
            continue;
        }
        const bool   outliers = p.points == SeriesPrimitive::Points::Outliers;
        const size_t uploaded = p.kind == Kind::Fill ? gpu.fill_vertex_count
                                : outliers           ? gpu.outlier_count
                                                     : gpu.uploaded_count;
        if (p.first >= uploaded)
            continue;
        const auto available = static_cast<uint32_t>(uploaded) - p.first;

        // Points and segments to draw.  Visible limits are absolute, sorted_x is
        // relative to the series offset.
        LineDrawRange range;
        range.first_pt = p.first;
        range.pt_count = std::min(p.count, (available + p.stride - 1) / p.stride);
        if (p.samples)
        {
            const size_t n =
                line_draw_point_limit(p.count, uploaded, gpu.line_decimated || gpu.line_window);
            const double xoff = series.x_offset();
            range.pt_count    = static_cast<uint32_t>(n);
            if (!p.sorted_x.empty())
                range = compute_line_draw_range(p.sorted_x,
                                                n,
                                                /*x_sorted=*/true,
                                                visible != nullptr,
                                                visible ? visible->x_min - xoff : 0.0,
                                                visible ? visible->x_max - xoff : 0.0);
        }
        if (range.pt_count == 0 || (p.max_in_view > 0 && range.pt_count > p.max_in_view))
            continue;

        SeriesPushConstants pc = base;
        pc.color[0]            = p.color.r;
        pc.color[1]            = p.color.g;
        pc.color[2]            = p.color.b;
        pc.color[3]            = p.color.a;
        const float density    = p.density && line_view_.valid
                                     ? data::density_alpha(range.pt_count, line_view_.columns)
                                     : 1.0f;
        pc.color[3] *= density;
        switch (p.kind)
        {
            case Kind::Fill:
                if (!gpu.fill_buffer)
                    break;
                cmd().bind_pipeline(stat_fill_pipeline_);
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.fill_buffer, 0);
                cmd().draw(range.pt_count, p.first);
                break;
            case Kind::Polyline:
            {
                range.first_seg = range.first_pt;
                range.seg_count = range.pt_count - 1;
                if (p.samples)
                    range = line_segments_to_draw(gpu, range);
                if (range.seg_count == 0)
                    break;
                range.first_seg += gpu.first_slot;
                pc.line_width = p.size;
                // Translucent segments build up where they overlap.  A solid line
                // is drawn as one coverage texture instead: hundreds of 8-bit
                // blends per pixel would stall short of the line colour.
                if (density < 1.0f && p.line == LineStyle::Solid && !gpu.line_transformed
                    && draw_density_line(series,
                                         gpu,
                                         pc,
                                         range.first_pt,
                                         range.pt_count,
                                         view_cx,
                                         view_cy))
                {
                    drew_density = true;
                    break;
                }
                set_line_dash(pc, p.line, p.size);
                draw_polyline(pc, gpu, range.first_seg, range.seg_count);
                break;
            }
            case Kind::Markers:
            {
                uint32_t first = range.first_pt;
                if (p.samples && gpu.line_window)
                {
                    const uint32_t begin = gpu.line_window_first;
                    const uint32_t end =
                        std::min(first + range.pt_count, begin + gpu.line_vertex_count);
                    first = std::max(first, begin);
                    if (first >= end)
                        break;
                    range.pt_count = end - first;
                    first -= begin;
                }
                else if (p.samples && gpu.line_transformed)
                {
                    // Step corners replaced the points; those for markers follow
                    // the line's vertices.
                    if (gpu.marker_count == 0)
                        break;
                    first += gpu.marker_base;
                }
                if (!outliers)
                    first += gpu.first_slot;
                draw_series_markers(gpu,
                                    pc,
                                    p,
                                    outliers ? gpu.outlier_buffer : gpu.ssbo,
                                    first,
                                    range.pt_count);
                break;
            }
            case Kind::Image:
                break;   // drawn above
        }
    }
    return drew_density;
}

void Renderer::draw_series_markers(SeriesGpuData&         gpu,
                                   SeriesPushConstants    pc,
                                   const SeriesPrimitive& p,
                                   BufferHandle           points,
                                   uint32_t               first,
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
    if (p.marker_fill && !colormapped && !transparent_background_)
    {
        pc.dash_pattern[4] = p.marker_fill->r;
        pc.dash_pattern[5] = p.marker_fill->g;
        pc.dash_pattern[6] = p.marker_fill->b;
        pc.dash_pattern[7] = 1.0f;
    }
    // Points apart in the buffer: scatter.vert reads every stride-th one.
    const uint32_t stride = with_values ? 1 : p.stride;
    pc.line_style         = stride == 1 ? 0 : (first % stride) << 16 | stride;

    cmd().bind_pipeline(with_values ? scatter_colormap_pipeline_ : scatter_pipeline_);
    if (with_values)
        cmd().bind_texture(lut, 1);
    cmd().push_constants(pc);
    cmd().bind_buffer(points, 0);
    // The first point is the first *instance*: scatter.vert reads
    // points[gl_InstanceIndex] and uses gl_VertexIndex % 6 as the corner.
    cmd().draw_instanced(6, count, 0, first / stride);
}

void Renderer::draw_series_image(const ImageSeries& image,
                                 SeriesGpuData&     gpu,
                                 float              opacity,
                                 double             view_cx,
                                 double             view_cy)
{
    if (!require_pipeline(image2d_pipeline_, "image"))
        return;
    // A CVD preview toggle rebuilds the lookup table (cheap otherwise).
    if (!image.is_rgba() && gpu.lut_cvd != cvd_preview_)
        upload_image_textures(image, gpu);
    const TextureHandle lut = image.is_rgba() ? gpu.image_texture : gpu.lut_texture;
    if (!gpu.image_texture || !lut)
        return;   // e.g. grid larger than the device texture limit
    // Quad corners in axis space relative to the view centre (the
    // projection is centred there, see render_axes).
    const ImageAxis x =
        image_axis(gpu.upload_xscale, image.x0(), image.x1(), {line_view_.x_min, line_view_.x_max});
    const ImageAxis y =
        image_axis(gpu.upload_yscale, image.y0(), image.y1(), {line_view_.y_min, line_view_.y_max});
    const double ax0 = x.a0 - view_cx;
    const double ax1 = x.a1 - view_cx;
    const double ay0 = y.a0 - view_cy;
    const double ay1 = y.a1 - view_cy;
    if (!std::isfinite(ax0) || !std::isfinite(ax1) || !std::isfinite(ay0) || !std::isfinite(ay1))
        return;
    SeriesPushConstants ipc{};
    ipc.color[3]        = opacity;
    ipc.opacity         = opacity;
    ipc.dash_pattern[0] = static_cast<float>(ax0);
    ipc.dash_pattern[1] = static_cast<float>(ax1);
    ipc.dash_pattern[2] = static_cast<float>(ay0);
    ipc.dash_pattern[3] = static_cast<float>(ay1);
    ipc.dash_pattern[4] = image.vmin();
    ipc.dash_pattern[5] = image.vmax();
    // Flags: keep in sync with src/gpu/shaders/image2d.frag.
    int flags = 0;
    if (image.interpolation() == ImageInterpolation::Bilinear)
        flags |= 1;
    if (image.is_rgba())
        flags |= 2;
    if (!image.levels().empty())
        flags |= 4;
    if (image.node_aligned())
        flags |= 8;
    if (image.origin() == ImageOrigin::Upper)
        flags |= 16;
    if (is_nonlinear_scale(gpu.upload_xscale))
        flags |= is_log_scale(gpu.upload_xscale) ? 32 : 64;
    if (is_nonlinear_scale(gpu.upload_yscale))
        flags |= is_log_scale(gpu.upload_yscale) ? 128 : 256;
    ipc.dash_count = flags;
    if (flags & (32 | 64))
    {
        ipc.line_width    = x.inverse[0];
        ipc.point_size    = x.inverse[1];
        ipc.data_offset_x = x.inverse[2];
        ipc.data_offset_y = x.inverse[3];
    }
    if (flags & (128 | 256))
    {
        ipc.dash_pattern[6] = y.inverse[0];
        ipc.dash_pattern[7] = y.inverse[1];
        ipc._pad2[0]        = y.inverse[2];
        ipc._pad2[1]        = y.inverse[3];
    }
    cmd().bind_pipeline(image2d_pipeline_);
    cmd().push_constants(ipc);
    cmd().bind_texture(gpu.image_texture, 0);
    cmd().bind_texture(lut, 1);
    cmd().draw(6);
}

Color Renderer::drawn_color(const Series& series, float& opacity) const
{
    const SeriesLook look = look_of(series);
    opacity               = look.opacity;
    // 'k' / 'w' follow the theme foreground so they stay visible (see plot_colors.hpp).
    Color color = series_view_color(ui::adapt_series_color_to_theme(look.color, plot_colors()));
    if (is_dimmed(series))
        opacity *= std::clamp(
            DIMMED_SERIES_ALPHA * DIMMED_SERIES_FEW / static_cast<float>(dimmed_series_.size()),
            DIMMED_SERIES_MIN_ALPHA,
            DIMMED_SERIES_ALPHA);
    color.a *= opacity;
    return color;
}

SeriesView Renderer::series_view(const Series& series, const Color& color, float opacity) const
{
    const auto& bg = plot_colors().bg_canvas;
    SeriesView  view{.series     = series,
                     .color      = color,
                     .background = Color{bg.r, bg.g, bg.b},
                     .opacity    = opacity};
    view.recolor = [](const void* self, const Color& c)
    { return static_cast<const Renderer*>(self)->series_view_color(c); };
    view.recolor_ctx = this;
    return view;
}

bool Renderer::draw_density_line(const Series&              line,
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
    key.half_width = 0.5f * pc.line_width * scale * stroke_scale_;
    key.xscale     = v.xscale;
    key.yscale     = v.yscale;

    if (!gpu.density_texture || !(gpu.density_key == key))
    {
        const SeriesGeometry g    = geometry_in_view(*gpu.module, line, v.x_min, v.x_max);
        const auto           xs   = g.x;
        const auto           ys   = g.y;
        const size_t         n    = std::min(xs.size(), ys.size());
        const size_t         end  = std::min(n, static_cast<size_t>(first_pt) + pt_count);
        const double         xoff = g.x_origin(line);
        const double         yoff = g.y_origin(line);
        const double         sx   = static_cast<double>(v.columns) / (ax1 - ax0);
        const double         sy   = static_cast<double>(v.rows) / (ay1 - ay0);
        auto                 px   = [&](size_t i)
        { return (to_axis_space(v.xscale, static_cast<double>(xs[i]) + xoff) - ax0) * sx; };
        auto py = [&](size_t i)
        { return (to_axis_space(v.yscale, static_cast<double>(ys[i]) + yoff) - ay0) * sy; };

        density_grid_.reset(v.columns, v.rows);
        if (first_pt < end)
        {
            double     x_prev = px(first_pt);
            double     y_prev = py(first_pt);
            const auto finite = [](double x, double y)
            { return std::isfinite(x) && std::isfinite(y); };
            bool lone = finite(x_prev, y_prev);   // the first after a gap: no segment yet
            for (size_t i = static_cast<size_t>(first_pt) + 1; i < end; ++i)
            {
                const double x  = px(i);
                const double y  = py(i);
                const bool   ok = finite(x, y);
                if (lone && !ok)   // a dot, as line.vert draws it
                    density_grid_.add_segment(x_prev, y_prev, x_prev, y_prev, key.half_width);
                density_grid_.add_segment(x_prev, y_prev, x, y, key.half_width);
                lone   = ok && !finite(x_prev, y_prev);
                x_prev = x;
                y_prev = y;
            }
            if (lone)
                density_grid_.add_segment(x_prev, y_prev, x_prev, y_prev, key.half_width);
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
        pc.dash_count > 0 ? prepare_dash_phase_buffer(gpu, pc) : BufferHandle{};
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
                             double              view_cy)
{
    auto it = series_gpu_data_.find(&series);
    if (it == series_gpu_data_.end())
        return;

    auto&               gpu = it->second;
    SeriesPushConstants pc{};

    float       opacity = 1.0f;
    const Color color   = drawn_color(series, opacity);
    pc.color[0]         = color.r;
    pc.color[1]         = color.g;
    pc.color[2]         = color.b;
    pc.color[3]         = color.a;

    const auto& style = series.plot_style();
    pc.line_style     = static_cast<uint32_t>(style.line_style);
    pc.marker_type    = static_cast<uint32_t>(style.marker_style);
    pc.marker_size    = style.marker_size;
    // color[3] holds it, but a plugin may read it here (SpectraSeriesPushConst).
    pc.opacity = gpu.type == SeriesType::Custom ? opacity : 1.0f;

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
        case SeriesType::Module:
        {
            series_draws_.clear();
            SeriesView view = series_view(series, color, opacity);
            if (!is_nonlinear_scale(gpu.upload_xscale))
                view.px_per_x = line_px_per_unit_x_;
            if (!is_nonlinear_scale(gpu.upload_yscale))
                view.px_per_y = line_px_per_unit_y_;
            gpu.module->build(view, series_draws_);
            if (limits_map_ && checks_limits(series))
            {
                const auto& theme = plot_colors();
                const auto  shown = [&](const ui::Color& c)
                { return series_view_color(Color{c.r, c.g, c.b, c.a}); };
                split_at_limits(series,
                                limit_colors(shown(theme.warning),
                                             shown(theme.error),
                                             color,
                                             shown(theme.bg_canvas)),
                                series_draws_);
            }
            const bool banded = !series_draws_.items().empty() && series_draws_.items()[0].band;
            const bool drew_density =
                banded ? draw_limit_bands(series, gpu, pc, visible, view_cx, view_cy)
                       : draw_series_primitives(series,
                                                gpu,
                                                pc,
                                                series_draws_.items(),
                                                visible,
                                                view_cx,
                                                view_cy);
            if (!drew_density && gpu.density_texture)
            {
                backend_.destroy_texture(gpu.density_texture);   // deferred by the backend
                gpu.density_texture = TextureHandle{};
                gpu.density_key     = {};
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
        case SeriesType::Module3D:   // render_series3d()
        case SeriesType::Unknown:
            break;
    }
}

bool Renderer::draw_limit_bands(const Series&              series,
                                SeriesGpuData&             gpu,
                                const SeriesPushConstants& base,
                                const VisibleRange*        visible,
                                double                     view_cx,
                                double                     view_cy)
{
    bool drew_density = false;
    for (const SeriesPrimitive& p : series_draws_.items())
    {
        // Whole pixels, the edge two bands share rounded the same way in both.  At
        // the ends of the plot area: all that it touches.
        const BandRows rows = band_rows(*limits_map_, *p.band);
        if (rows.empty())
            continue;
        const double  first  = limits_map_->vp_y;
        const double  last   = first + limits_map_->vp_h;
        const int64_t top    = rows.top <= first ? series_clip_.y : std::lround(rows.top);
        const int64_t bottom = rows.bottom >= last ? int64_t{series_clip_.y} + series_clip_.h
                                                   : std::lround(rows.bottom);
        if (top >= bottom)
            continue;
        const PixelRect part = intersect(series_clip_,
                                         {.x = series_clip_.x,
                                          .y = static_cast<int32_t>(top),
                                          .w = series_clip_.w,
                                          .h = static_cast<uint32_t>(bottom - top)});
        if (part.w == 0 || part.h == 0)
            continue;
        cmd().set_scissor(part.x, part.y, part.w, part.h);
        drew_density |=
            draw_series_primitives(series, gpu, base, std::span(&p, 1), visible, view_cx, view_cy);
    }
    cmd().set_scissor(series_clip_.x, series_clip_.y, series_clip_.w, series_clip_.h);
    return drew_density;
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
constexpr float SELECTION_HALO_ALPHA = 0.35f;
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
        VisibleRange visible{NAN, NAN};   // unknown: nothing is left out
        double       view_cx = 0.0;
        double       view_cy = 0.0;
        auto         agpu_it = axes_gpu_data_.find(&axes);
        if (agpu_it != axes_gpu_data_.end())
        {
            view_cx          = agpu_it->second.view_center_x;
            view_cy          = agpu_it->second.view_center_y;
            pc.data_offset_x = static_cast<float>(gpu.origin_x - view_cx);
            pc.data_offset_y = static_cast<float>(gpu.origin_y - view_cy);
            visible.x_min    = agpu_it->second.cached_xlim_min;
            visible.x_max    = agpu_it->second.cached_xlim_max;
        }

        switch (gpu.type)
        {
            case SeriesType::Module:
                if (!gpu.module->halo)
                    break;
                series_draws_.clear();
                gpu.module->halo(
                    series_view(series,
                                Color{pc.color[0], pc.color[1], pc.color[2], pc.color[3]},
                                1.0f),
                    series_draws_);
                draw_series_primitives(series,
                                       gpu,
                                       pc,
                                       series_draws_.items(),
                                       halo ? &visible : nullptr,
                                       view_cx,
                                       view_cy);
                break;
            case SeriesType::Module3D:
                if (!gpu.module3d->halo)
                    break;
                series3d_draws_.clear();
                gpu.module3d->halo(
                    series_view(series,
                                Color{pc.color[0], pc.color[1], pc.color[2], pc.color[3]},
                                1.0f),
                    series3d_draws_);
                draw_series3d_primitives(gpu, pc, /*overlay=*/true);
                break;
            default:
                break;
        }
    }
}

}   // namespace spectra
