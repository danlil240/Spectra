// render_upload.cpp — Series GPU data upload and dirty tracking.
// Split from renderer.cpp for focused module ownership.

#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes3d.hpp>

#include "core/axis_scale.hpp"
#include "core/image_colormap.hpp"
#include "core/series_columns.hpp"
#include "data/line_decimation.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"
#include "core/plugin_guard.hpp"

namespace spectra
{

void Renderer::upload_image_textures(const ImageSeries& image, SeriesGpuData& gpu)
{
    if (image.empty())
        return;
    const auto w = static_cast<uint32_t>(image.cols());
    const auto h = static_cast<uint32_t>(image.rows());

    // Value (or colour) texture: re-uploaded only when the grid changes.
    if (!gpu.image_texture || gpu.data_generation != image.data_generation())
    {
        if (gpu.image_texture)
            backend_.destroy_texture(gpu.image_texture);   // deferred by the backend
        if (image.is_rgba())
        {
            const auto           px = image.data();
            std::vector<uint8_t> rgba8(px.size());
            for (size_t i = 0; i < px.size(); ++i)
                rgba8[i] =
                    static_cast<uint8_t>(std::lround(std::clamp(px[i], 0.0f, 1.0f) * 255.0f));
            gpu.image_texture = backend_.create_texture(w, h, rgba8.data());
        }
        else
        {
            gpu.image_texture = backend_.create_data_texture(w, h, image.data().data());
        }
        gpu.data_generation = image.data_generation();
    }

    // Colormap lookup table: re-uploaded only when the colormap or levels change.
    // The CVD preview (view only) simulates the table too.
    if (!image.is_rgba()
        && (!gpu.lut_texture || gpu.lut_generation != image.lut_generation()
            || gpu.lut_cvd != cvd_preview_))
    {
        if (gpu.lut_texture)
            backend_.destroy_texture(gpu.lut_texture);
        auto lut = image_colormap::build_lut(image.cmap(), image.levels());
        simulate_lut(lut);
        gpu.lut_texture =
            backend_.create_texture(static_cast<uint32_t>(lut.size() / 4), 1, lut.data());
        gpu.lut_generation = image.lut_generation();
        gpu.lut_cvd        = cvd_preview_;
    }
}

template <typename Lut>
void Renderer::simulate_lut(Lut& rgba8) const
{
    if (cvd_preview_ == ui::CVDType::None)
        return;
    for (size_t i = 0; i + 3 < rgba8.size(); i += 4)
    {
        const ui::Color s = ui::simulate_cvd(
            ui::Color(rgba8[i] / 255.0f, rgba8[i + 1] / 255.0f, rgba8[i + 2] / 255.0f, 1.0f),
            cvd_preview_);
        rgba8[i + 0] = static_cast<uint8_t>(std::lround(std::clamp(s.r, 0.0f, 1.0f) * 255.0f));
        rgba8[i + 1] = static_cast<uint8_t>(std::lround(std::clamp(s.g, 0.0f, 1.0f) * 255.0f));
        rgba8[i + 2] = static_cast<uint8_t>(std::lround(std::clamp(s.b, 0.0f, 1.0f) * 255.0f));
    }
}

LineDrawRange Renderer::line_points_in_view(const LineSeries& line, const LineView& view)
{
    const double xoff = line.x_offset();
    return compute_line_draw_range(x_samples(line),
                                   line.point_count(),
                                   true,
                                   true,
                                   view.x_min - xoff,
                                   view.x_max - xoff);
}

namespace
{

// Elements to make a buffer for: those there are, or twice as many once the data
// has `outgrown` a buffer, so that a stream does not need a new one in every frame.
size_t room_for(size_t count, bool outgrown)
{
    return outgrown ? count * 2 : count;
}

// Memory for uploads that is kept for the next one.
constexpr size_t SCRATCH_KEEP_BYTES = 16 * 1024 * 1024;

// Lines whose drawn vertices may be fewer than their points.
bool may_reduce_line(const LineSeries& line)
{
    return line.dense_mode() == DenseLineMode::Auto && line.x_is_sorted()
           && !line.plot_style().has_marker()
           && line.plot_style().line_style == LineStyle::Solid;   // dash phase follows every point
}

// Shorter lines (1 MB of vertices) are uploaded whole, which costs little.
constexpr size_t LINE_WINDOW_MIN_POINTS = size_t{1} << 17;
// Points uploaded on each side of the visible ones: as many as those, so that
// panning by a view needs no upload, but at least this many.
constexpr size_t LINE_WINDOW_MIN_MARGIN = 4096;

}   // namespace

float* Renderer::upload_scratch(size_t floats)
{
    // The arrays grow by doubling, and those of a line hold as much as this one.
    if (floats * sizeof(float) > SCRATCH_KEEP_BYTES / 2)
        upload_scratch_idle_ = 0;
    if (upload_scratch_.size() < floats)
        upload_scratch_.resize(floats);
    return upload_scratch_.data();
}

void Renderer::release_idle_scratch()
{
    constexpr uint32_t IDLE_FRAMES = 60;
    if (upload_scratch_idle_ < IDLE_FRAMES && ++upload_scratch_idle_ < IDLE_FRAMES)
        return;
    const auto release = [](auto&... scratch)
    {
        const auto one = [](auto& v)
        {
            if (v.capacity() * sizeof(v[0]) > SCRATCH_KEEP_BYTES)
                std::decay_t<decltype(v)>().swap(v);
        };
        (one(scratch), ...);
    };
    release(upload_scratch_,
            line_keep_scratch_,
            line_x_scratch_,
            line_y_scratch_,
            step_x_scratch_,
            step_y_scratch_);
}

bool Renderer::line_wants_m4(const LineSeries& line, const LineView& view)
{
    if (!view.valid || view.columns == 0 || !may_reduce_line(line)
        || line.point_count() <= view.columns * data::M4_MIN_POINTS_PER_COLUMN)
        return false;
    return data::should_m4_decimate(line_points_in_view(line, view).pt_count, view.columns);
}

bool Renderer::line_wants_window(const LineSeries& line, const LineView& view)
{
    return view.valid && view.columns > 0 && line.point_count() >= LINE_WINDOW_MIN_POINTS
           && may_reduce_line(line) && !data::is_step_style(line.draw_style())
           && !line_wants_m4(line, view);
}

bool Renderer::line_window_covers(const LineSeries&    line,
                                  const SeriesGpuData& gpu,
                                  const LineView&      view)
{
    const LineDrawRange r = line_points_in_view(line, view);
    return r.first_pt >= gpu.line_window_first
           && r.first_pt + r.pt_count <= gpu.line_window_first + gpu.line_vertex_count;
}

bool Renderer::upload_line_geometry(LineSeries&    line,
                                    SeriesGpuData& gpu,
                                    double         origin_x,
                                    double         origin_y,
                                    ScaleType      xscale,
                                    ScaleType      yscale)
{
    const DrawStyle ds       = line.draw_style();
    const bool      steps    = data::is_step_style(ds);
    const bool      decimate = line_wants_m4(line, line_view_);
    const bool      window   = line_wants_window(line, line_view_);
    gpu.line_window          = false;
    if (!steps && !decimate && !window)
    {
        gpu.line_transformed = false;
        gpu.line_decimated   = false;
        return false;
    }

    const size_t n    = line.point_count();
    const auto   xs   = x_samples(line).first(n);
    const auto   ys   = y_samples(line).first(n);
    const double xoff = line.x_offset();
    const double yoff = line.y_offset();

    // 1. Points the line goes through: all of them, those near the view, or the M4
    //    selection of the visible ones (bucketed by pixel column in axis space).
    std::vector<double>& px = line_x_scratch_;
    std::vector<double>& py = line_y_scratch_;
    px.clear();
    py.clear();
    size_t window_first = 0;
    if (decimate)
    {
        const auto   range = line_points_in_view(line, line_view_);
        const double ax0   = to_axis_space(xscale, line_view_.x_min);
        const double ax1   = to_axis_space(xscale, line_view_.x_max);
        const double col_w =
            (ax1 - ax0) / static_cast<double>(std::max<uint32_t>(1, line_view_.columns));
        const double inv_w = (col_w != 0.0 && std::isfinite(col_w)) ? 1.0 / col_w : 0.0;
        line_keep_scratch_.clear();
        const StreamPosition stream = stream_position(line);
        gpu.line_blocks.follow(stream.edition, stream.first);
        data::m4_decimate_sorted(
            ys,
            range.first_pt,
            static_cast<size_t>(range.first_pt) + range.pt_count,
            line_view_.columns,
            [&](size_t i) { return (to_axis_space(xscale, xs[i] + xoff) - ax0) * inv_w; },
            line_keep_scratch_,
            &gpu.line_blocks);
        for (const uint32_t i : line_keep_scratch_)
        {
            px.push_back(xs[i]);
            py.push_back(ys[i]);
        }
    }
    else
    {
        const auto add_to = [](std::vector<double>& out)
        { return [&out](auto run, size_t) { out.insert(out.end(), run.begin(), run.end()); }; };
        size_t end = n;
        if (window)
        {
            const auto   range  = line_points_in_view(line, line_view_);
            const size_t margin = std::max<size_t>(range.pt_count, LINE_WINDOW_MIN_MARGIN);
            window_first        = range.first_pt - std::min<size_t>(range.first_pt, margin);
            end = std::min(n, static_cast<size_t>(range.first_pt) + range.pt_count + margin);
        }
        xs.for_each_run(window_first, end, add_to(px));
        ys.for_each_run(window_first, end, add_to(py));
    }

    // 2. Step corners, added in data space (as the SVG/PDF export does).
    if (steps)
    {
        step_x_scratch_.clear();
        step_y_scratch_.clear();
        data::expand_steps(std::span<const double>(px),
                           std::span<const double>(py),
                           ds,
                           step_x_scratch_,
                           step_y_scratch_);
        px.swap(step_x_scratch_);
        py.swap(step_y_scratch_);
    }

    // 3. Line vertices, then (steps with markers) the data points for markers.
    const size_t line_count   = std::min(px.size(), py.size());
    const bool   with_markers = steps && !decimate && line.plot_style().has_marker();
    const size_t total        = line_count + (with_markers ? n : 0);
    if (total == 0)
        return false;

    constexpr size_t stride = 2;
    // A decimated line needs far less than the raw data it replaces: do not keep
    // rewriting (and, while the GPU reads it, duplicating) the large buffer.
    const bool oversized = gpu.ssbo_capacity / 16 > total;
    if (!gpu.ssbo || gpu.ssbo_capacity < total || gpu.ssbo_stride_floats != stride || oversized)
    {
        if (gpu.ssbo)
            backend_.destroy_buffer(gpu.ssbo);
        const size_t alloc_count = room_for(total, gpu.ssbo && gpu.ssbo_capacity < total);
        gpu.ssbo =
            backend_.create_buffer(BufferUsage::Storage, alloc_count * stride * sizeof(float));
        gpu.ssbo_capacity      = alloc_count;
        gpu.ssbo_stride_floats = stride;
    }
    float* const scratch = upload_scratch(total * stride);
    auto         put     = [&](size_t slot, double x, double y)
    {
        scratch[slot * 2]     = static_cast<float>(to_axis_space(xscale, x + xoff) - origin_x);
        scratch[slot * 2 + 1] = static_cast<float>(to_axis_space(yscale, y + yoff) - origin_y);
    };
    for (size_t i = 0; i < line_count; ++i)
        put(i, px[i], py[i]);
    if (with_markers)
    {
        for (size_t i = 0; i < n; ++i)
            put(line_count + i, xs[i], ys[i]);
    }
    backend_.upload_buffer(gpu.ssbo, scratch, total * stride * sizeof(float));
    // Dash phases follow the drawn vertices (step corners), not the markers.
    store_line_points(gpu, line, scratch, line_count);

    gpu.uploaded_count    = total;
    gpu.stream            = {};
    gpu.first_slot        = 0;
    gpu.origin_x          = origin_x;
    gpu.origin_y          = origin_y;
    gpu.upload_xscale     = xscale;
    gpu.upload_yscale     = yscale;
    gpu.line_transformed  = true;
    gpu.line_decimated    = decimate;
    gpu.line_window       = window;
    gpu.line_window_first = static_cast<uint32_t>(window_first);
    gpu.line_draw_style   = ds;
    gpu.line_vertex_count = static_cast<uint32_t>(line_count);
    gpu.marker_base       = static_cast<uint32_t>(line_count);
    gpu.marker_count      = with_markers ? static_cast<uint32_t>(n) : 0;
    gpu.decim_x_min       = line_view_.x_min;
    gpu.decim_x_max       = line_view_.x_max;
    gpu.decim_columns     = line_view_.columns;
    line.clear_dirty();
    return true;
}

TextureHandle Renderer::colormap_lut(SeriesGpuData& gpu, const Colormap& cm)
{
    if (gpu.lut_texture && gpu.lut_colormap == cm && gpu.lut_cvd == cvd_preview_)
        return gpu.lut_texture;
    if (gpu.lut_texture)
        backend_.destroy_texture(gpu.lut_texture);   // deferred by the backend
    auto lut = cm.rgba8();
    simulate_lut(lut);
    gpu.lut_texture =
        backend_.create_texture(static_cast<uint32_t>(Colormap::LUT_SIZE), 1, lut.data());
    gpu.lut_colormap = cm;
    gpu.lut_cvd      = cvd_preview_;
    return gpu.lut_texture;
}

namespace
{

// Centroid of the vertices referenced by one ShapeSeries3D index block.  Each
// shape owns a contiguous vertex block, so they are all from the lowest index to
// the highest.
vec3 block_centroid(const Series3DGeometry& g, const ShapeSeries3D::ShapeIndexRange& block)
{
    if (block.index_count == 0)
        return {};
    const auto indices  = g.triangles.subspan(block.first_index, block.index_count);
    const auto [lo, hi] = std::minmax_element(indices.begin(), indices.end());
    float sum[3]        = {};
    for (size_t v = *lo; v <= *hi; ++v)
        for (size_t a = 0; a < 3; ++a)
            sum[a] += g.vertices[v * 6 + a];
    const auto n = static_cast<float>(*hi - *lo + 1);
    return {sum[0] / n, sum[1] / n, sum[2] / n};
}

}   // namespace

void Renderer::upload_series3d(Series& series, SeriesGpuData& gpu)
{
    const Series3DModule& module = *gpu.module3d;
    if (module.prepare)
        module.prepare(series);
    gpu.origin3d             = origin3d_;
    const Series3DGeometry g = module.geometry(series, gpu.origin3d);
    gpu.shape_centroids.clear();
    if (const auto* shapes = dynamic_cast<const ShapeSeries3D*>(&series))
        for (const auto& block : shapes->shape_ranges())
            gpu.shape_centroids.push_back(gpu.origin3d + block_centroid(g, block));

    // Fills a buffer, replacing it by a larger one when the data outgrew it.
    auto fill = [&](BufferHandle& buffer, size_t& capacity, BufferUsage usage, const auto& data)
    {
        const size_t bytes = data.size() * sizeof(data[0]);
        if (bytes == 0)
            return;
        if (!buffer || capacity < bytes)
        {
            if (buffer)
                backend_.destroy_buffer(buffer);
            buffer   = backend_.create_buffer(usage, bytes);
            capacity = buffer ? bytes : 0;
        }
        if (buffer)
            backend_.upload_buffer(buffer, data.data(), bytes);
    };

    ++gpu.geometry_serial;   // invalidates the sorted triangles and the dashes
    gpu.uploaded_count = 0;
    if (!g.x.empty())
    {
        // (x, y, z, 0) per point.  Points with a colour or size of their own take two
        // vec4: (x, y, z, size) and (r, g, b, alpha or -1), see scatter3d.vert.
        const size_t count     = g.x.size();
        const bool   per_point = !g.point_color.empty() || !g.point_size.empty();
        const size_t stride    = per_point ? 8 : 4;
        if (!gpu.ssbo || gpu.ssbo_capacity < count || gpu.ssbo_stride_floats != stride)
        {
            const size_t room = room_for(count, gpu.ssbo && gpu.ssbo_capacity < count);
            if (gpu.ssbo)
                backend_.destroy_buffer(gpu.ssbo);
            gpu.ssbo = backend_.create_buffer(BufferUsage::Storage, room * stride * sizeof(float));
            gpu.ssbo_capacity      = room;
            gpu.ssbo_stride_floats = stride;
        }
        float* const scratch = upload_scratch(count * stride);
        const float  size =
            per_point && g.point_size.empty() ? static_cast<ScatterSeries3D&>(series).size() : 0.0f;
        for (size_t i = 0; i < count; ++i)
        {
            float* p = &scratch[i * stride];
            p[0]     = g.x[i];
            p[1]     = g.y[i];
            p[2]     = g.z[i];
            p[3]     = g.point_size.empty() ? size : g.point_size[i];
            if (per_point)
            {
                const Color c =
                    g.point_color.empty() ? Color{0.0f, 0.0f, 0.0f, -1.0f} : g.point_color[i];
                p[4] = c.r;
                p[5] = c.g;
                p[6] = c.b;
                p[7] = c.a;
            }
        }
        backend_.upload_buffer(gpu.ssbo, scratch, count * stride * sizeof(float));
        gpu.uploaded_count = count;
    }
    else
    {
        fill(gpu.ssbo, gpu.ssbo_capacity, BufferUsage::Vertex, g.vertices);
        fill(gpu.index_buffer, gpu.index_capacity, BufferUsage::Index, g.triangles);
        fill(gpu.aux_index_buffer, gpu.aux_index_capacity, BufferUsage::Index, g.edges);
        const std::vector<float> floor =
            module.floor_lines ? module.floor_lines(series, gpu.origin3d) : std::vector<float>{};
        fill(gpu.aux_vertex_buffer, gpu.aux_vertex_capacity, BufferUsage::Vertex, floor);
        const bool drawn     = gpu.ssbo && !g.vertices.empty();
        gpu.uploaded_count   = g.vertices.size() / 6;
        gpu.index_count      = drawn && gpu.index_buffer ? g.triangles.size() : 0;
        gpu.aux_index_count  = drawn && gpu.aux_index_buffer ? g.edges.size() : 0;
        gpu.aux_vertex_count = gpu.aux_vertex_buffer ? floor.size() / 6 : 0;
    }
    series.clear_dirty();
}

void Renderer::upload_series_data(Series& series)
{
    upload_series_data(series, 0.0, 0.0);
}

void Renderer::upload_series_data(Series&   series,
                                  double    origin_x,
                                  double    origin_y,
                                  ScaleType xscale,
                                  ScaleType yscale)
{
    upload_series_data(series, origin_x, origin_y, xscale, yscale, /*keep_origin=*/false);
}

void Renderer::upload_series_data(Series&   series,
                                  double    origin_x,
                                  double    origin_y,
                                  ScaleType xscale,
                                  ScaleType yscale,
                                  bool      keep_origin)
{
    // Map a logical (offset-applied) data value into axis space relative to
    // the upload origin.  Identity + subtraction on linear axes.
    auto map_x = [&](double x) { return static_cast<float>(to_axis_space(xscale, x) - origin_x); };
    auto map_y = [&](double y) { return static_cast<float>(to_axis_space(yscale, y) - origin_y); };

    // The 2D types draw through their module; lines and images have uploads of
    // their own (steps and fewer points per pixel, textures)
    auto* line = dynamic_cast<LineSeries*>(&series);

    auto* image = dynamic_cast<ImageSeries*>(&series);

    // Try custom plugin series
    auto* custom = dynamic_cast<CustomSeries*>(&series);

    const SeriesModule*   module   = custom ? nullptr : find_series_module(series);
    const Series3DModule* module3d = custom || module ? nullptr : find_series3d_module(series);

    SeriesType detected = SeriesType::Unknown;
    if (module)
        detected = SeriesType::Module;
    else if (module3d)
        detected = SeriesType::Module3D;
    else if (custom)
        detected = SeriesType::Custom;

    auto& gpu = series_gpu_data_[&series];

    // The cache is keyed by address.  A series destroyed without
    // notify_series_removed() (e.g. its figure was closed) can leave an entry
    // that a new series allocated at the same address would inherit -- drawing
    // a line with the old scatter's pipeline.  Retire such stale entries.
    if (gpu.type != SeriesType::Unknown
        && (gpu.type != detected || gpu.module != module || gpu.module3d != module3d
            || (custom && gpu.custom_type_name != custom->type_name())))
    {
        deletion_ring_[deletion_ring_write_].push_back(std::move(gpu));
        gpu = SeriesGpuData{};
    }

    // Tag series type on first encounter (avoids dynamic_cast in render_series)
    if (gpu.type == SeriesType::Unknown)
    {
        gpu.type     = detected;
        gpu.module   = module;
        gpu.module3d = module3d;
        if (custom)
            gpu.custom_type_name = custom->type_name();
    }

    // Before the data is read: a change made meanwhile is uploaded next time.
    gpu.uploaded_generation = series.change_generation();

    // Handle 2D line/scatter and statistical/shape series (vec2 interleaved)
    if (image)
    {
        upload_image_textures(*image, gpu);
        gpu.upload_xscale = xscale;
        gpu.upload_yscale = yscale;
        series.clear_dirty();
        return;
    }

    if (line)
    {
        if (line->point_count() > 0
            && upload_line_geometry(*line, gpu, origin_x, origin_y, xscale, yscale))
            return;
        // Plain points from here on: forget any step / M4 geometry, and stop
        // drawing the previous upload when the line has been emptied.
        gpu.line_transformed  = false;
        gpu.line_decimated    = false;
        gpu.line_window       = false;
        gpu.line_vertex_count = 0;
        gpu.marker_count      = 0;
        if (line->point_count() == 0)
        {
            gpu.uploaded_count = 0;
            line->clear_dirty();
            return;
        }
    }

    if (module)
    {
        if (module->rebuild)
            module->rebuild(series);
        constexpr double     ALL      = std::numeric_limits<double>::infinity();
        const SeriesGeometry geometry = geometry_in_view(*module,
                                                         series,
                                                         line_view_.valid ? line_view_.x_min : -ALL,
                                                         line_view_.valid ? line_view_.x_max : ALL);
        gpu.view_points               = geometry.of_view;
        gpu.view_x_min                = line_view_.x_min;
        gpu.view_x_max                = line_view_.x_max;
        const size_t count            = std::min(geometry.x.size(), geometry.y.size());

        if (count == 0)
        {
            // Emptied (or iso-line levels outside the data): stop drawing the
            // previous upload.
            gpu.uploaded_count    = 0;
            gpu.stream            = {};
            gpu.fill_vertex_count = 0;
            gpu.outlier_count     = 0;
            series.clear_dirty();
            return;
        }

        const bool use_scatter_colormap =
            geometry.values.size() >= count && scatter_colormap_pipeline_;
        const size_t stride_floats = use_scatter_colormap ? 4 : 2;
        const double xoff          = geometry.x_origin(series);
        const double yoff          = geometry.y_origin(series);

        // A stream whose earlier points are in the buffer: add the new ones.
        // (The phases of a dashed line need all points on the CPU.)
        const LineStyle      dash  = series.plot_style().line_style;
        const StreamPosition at    = geometry.stream;
        const bool           grown = gpu.ssbo && at.edition != 0 && at.edition == gpu.stream.edition
                           && stride_floats == 2 && gpu.ssbo_stride_floats == 2
                           && at.first >= gpu.stream.first && at.first <= gpu.stream_end
                           && at.first + count >= gpu.stream_end;
        const bool full   = grown && at.first + count - gpu.stream.first > gpu.ssbo_capacity;
        const bool append = keep_origin && grown && !full && gpu.upload_xscale == xscale
                            && gpu.upload_yscale == yscale && gpu.stream_xoff == xoff
                            && gpu.stream_yoff == yoff
                            && (dash == LineStyle::Solid || dash == LineStyle::None);
        if (append)
        {
            origin_x = gpu.origin_x;
            origin_y = gpu.origin_y;
        }
        else
        {
            gpu.stream      = at;
            gpu.stream_end  = at.first;
            gpu.stream_xoff = xoff;
            gpu.stream_yoff = yoff;
        }
        // Points [done, count) go to the buffer, from slot `slot` on.
        const size_t done = append ? static_cast<size_t>(gpu.stream_end - at.first) : 0;
        const size_t slot = append ? static_cast<size_t>(gpu.stream_end - gpu.stream.first) : 0;
        gpu.first_slot    = append ? static_cast<uint32_t>(at.first - gpu.stream.first) : 0;
        gpu.stream_end    = at.first + count;

        // A stream of the latest points needs room too: a full buffer is written anew.
        const bool outgrown = gpu.ssbo && (gpu.ssbo_capacity < count || full);
        if (!gpu.ssbo || gpu.ssbo_stride_floats != stride_floats
            || (outgrown && gpu.ssbo_capacity < room_for(count, full)))
        {
            if (gpu.ssbo)
                backend_.destroy_buffer(gpu.ssbo);
            // The guard compares against ssbo_capacity (element capacity), not
            // uploaded_count, so the headroom is actually used.
            const size_t alloc_count = room_for(count, outgrown);
            gpu.ssbo                 = backend_.create_buffer(BufferUsage::Storage,
                                              alloc_count * stride_floats * sizeof(float));
            gpu.ssbo_capacity        = alloc_count;
            gpu.ssbo_stride_floats   = stride_floats;
        }

        const size_t floats_needed = (count - done) * stride_floats;
        float* const scratch       = upload_scratch(floats_needed);
        // Camera-relative upload: subtract origin in double precision
        // before converting to float.  Keeps GPU floats small, eliminating
        // catastrophic cancellation at deep zoom.
        // The series offsets (logical x = x_offset + stored float, same for
        // y) fold into the effective origin: uploaded = (x + xoff) - origin_x.
        const auto put = [&](const data::SampleView& samples, size_t component, auto&& map)
        {
            samples.for_each_run(done,
                                 count,
                                 [&](auto run, size_t first)
                                 {
                                     float* out =
                                         scratch + (first - done) * stride_floats + component;
                                     for (size_t i = 0; i < run.size(); ++i)
                                         out[i * stride_floats] = map(static_cast<double>(run[i]));
                                 });
        };
        put(geometry.x, 0, [&](double v) { return map_x(v + xoff); });
        put(geometry.y, 1, [&](double v) { return map_y(v + yoff); });
        if (use_scatter_colormap)
        {
            for (size_t i = 0; i < count; ++i)
            {
                scratch[i * stride_floats + 2] = geometry.values[i];
                scratch[i * stride_floats + 3] = 0.0f;
            }
        }

        if (floats_needed > 0)
            backend_.upload_buffer(gpu.ssbo,
                                   scratch,
                                   floats_needed * sizeof(float),
                                   slot * stride_floats * sizeof(float));
        gpu.uploaded_count = count;
        gpu.origin_x       = origin_x;
        gpu.origin_y       = origin_y;
        gpu.upload_xscale  = xscale;
        gpu.upload_yscale  = yscale;
        if (append)
            std::vector<float>().swap(gpu.line_points);   // of a dashed line before
        else if (stride_floats == 2)
            store_line_points(gpu, series, scratch, count);

        // Upload fill geometry for statistical series (interleaved {x,y,alpha} vertex buffer)
        const std::span<const float> fill_verts = geometry.fill;
        const size_t                 fill_count = fill_verts.size() / 3;
        if (fill_count > 0)
        {
            // 3 floats per vertex: x, y, alpha — apply origin offset
            size_t fill_bytes  = fill_count * 3 * sizeof(float);
            size_t fill_floats = fill_count * 3;
            if (!gpu.fill_buffer || gpu.fill_vertex_capacity < fill_count)
            {
                const size_t fill_alloc = room_for(fill_count, bool(gpu.fill_buffer));
                if (gpu.fill_buffer)
                    backend_.destroy_buffer(gpu.fill_buffer);
                gpu.fill_buffer =
                    backend_.create_buffer(BufferUsage::Vertex, fill_alloc * 3 * sizeof(float));
                gpu.fill_vertex_capacity = fill_alloc;
            }

            if (xoff != origin_x || yoff != origin_y || is_nonlinear_scale(xscale)
                || is_nonlinear_scale(yscale))
            {
                // Re-center fill vertices (stride=3: x, y, alpha)
                float* const centred = upload_scratch(fill_floats);
                const float* fv      = fill_verts.data();
                for (size_t i = 0; i < fill_count; ++i)
                {
                    centred[i * 3]     = map_x(static_cast<double>(fv[i * 3]) + xoff);
                    centred[i * 3 + 1] = map_y(static_cast<double>(fv[i * 3 + 1]) + yoff);
                    centred[i * 3 + 2] = fv[i * 3 + 2];   // alpha unchanged
                }
                backend_.upload_buffer(gpu.fill_buffer, centred, fill_bytes);
            }
            else
            {
                backend_.upload_buffer(gpu.fill_buffer, fill_verts.data(), fill_bytes);
            }
            gpu.fill_vertex_count = fill_count;
        }
        else
        {
            // Fill geometry became empty: stop drawing the stale triangles.
            gpu.fill_vertex_count = 0;
        }

        // Upload outlier points (persistent buffer, avoids in-flight destruction)
        if (const size_t out_count = std::min(geometry.outlier_x.size(), geometry.outlier_y.size());
            out_count > 0)
        {
            size_t out_byte_size = out_count * 2 * sizeof(float);
            if (!gpu.outlier_buffer || gpu.outlier_capacity < out_count)
            {
                const size_t out_alloc = room_for(out_count, bool(gpu.outlier_buffer));
                if (gpu.outlier_buffer)
                    backend_.destroy_buffer(gpu.outlier_buffer);
                gpu.outlier_buffer =
                    backend_.create_buffer(BufferUsage::Storage, out_alloc * 2 * sizeof(float));
                gpu.outlier_capacity = out_alloc;
            }
            float* const points = upload_scratch(out_count * 2);
            const float* ox     = geometry.outlier_x.data();
            const float* oy     = geometry.outlier_y.data();
            for (size_t i = 0; i < out_count; ++i)
            {
                points[i * 2]     = map_x(static_cast<double>(ox[i]) + xoff);
                points[i * 2 + 1] = map_y(static_cast<double>(oy[i]) + yoff);
            }
            backend_.upload_buffer(gpu.outlier_buffer, points, out_byte_size);
            gpu.outlier_count = out_count;
        }
        else
        {
            gpu.outlier_count = 0;
        }

        series.clear_dirty();
    }
    else if (module3d)
        upload_series3d(series, gpu);

    // Custom plugin series upload
    if (custom && series_type_registry_)
    {
        auto entry = series_type_registry_->find_shared(custom->type_name());
        // No type of this name is registered (yet): a series drawn before its
        // plug-in is loaded (or after it was unloaded) keeps its upload pending
        // until one is, instead of being marked clean and never uploaded.
        // State released on unregister is rebuilt the same way.
        if (!entry)
            return;
        gpu.plugin_state_released = false;
        // The owning plugin is disabled: keep the series dirty so its data is
        // uploaded once the plugin is enabled again.
        if (!entry->enabled.load(std::memory_order_relaxed))
            return;
        if (entry->upload_fn && !entry->faulted)
        {
            auto result = plugin_guard_invoke(entry->type_name.c_str(),
                                              [&]() {
                                                  entry->upload_fn(backend_,
                                                                   custom->data(),
                                                                   gpu.plugin_gpu_state,
                                                                   custom->element_count());
                                              });
            if (result != PluginCallResult::Success)
            {
                entry->faulted = true;
            }
        }
        // Data bounds from the plugin, so host features that need the data
        // extent (view.zoom_in/out centring) cover plugin series too.
        if (entry->bounds_fn && !entry->faulted)
        {
            float      b[4]   = {0.0f, 1.0f, 0.0f, 1.0f};
            int        rc     = -1;
            const auto result = plugin_guard_invoke(
                entry->type_name.c_str(),
                [&]() { rc = entry->bounds_fn(custom->data(), custom->element_count(), b); });
            if (result != PluginCallResult::Success)
                entry->faulted = true;
            else if (rc == 0)
                custom->set_bounds(b[0], b[1], b[2], b[3]);
        }
        series.clear_dirty();
    }
}

}   // namespace spectra
