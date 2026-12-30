// render_3d.cpp — what a 3D axes draws: grid, box, ticks, arrows and its series.
// Split from renderer.cpp for focused module ownership.

#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/logger.hpp>

#include "core/axis_text_style.hpp"
#include "draw/axes3d_frame.hpp"
#include "draw/axes3d_view.hpp"
#include "draw/scatter_marker.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"
#include "render/line_geometry.hpp"

namespace spectra
{

// Conditional sRGB-to-linear for themes with linearize_colors enabled.
static bool should_linearize_3d(const ui::PlotTheme& tm)
{
    return tm.linear_colors();
}

static float srgb_chan_to_linear_3d(float c)
{
    return (c <= 0.04045f) ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static void set_pc_color_3d(float dst[4], const ui::Color& src, const ui::PlotTheme& tm)
{
    if (should_linearize_3d(tm))
    {
        dst[0] = srgb_chan_to_linear_3d(src.r);
        dst[1] = srgb_chan_to_linear_3d(src.g);
        dst[2] = srgb_chan_to_linear_3d(src.b);
    }
    else
    {
        dst[0] = src.r;
        dst[1] = src.g;
        dst[2] = src.b;
    }
    dst[3] = src.a;
}

void Renderer::render_axes3d_frame(Axes3D&           axes,
                                   const Axes3DView& view,
                                   const Rect&       cell,
                                   const FrameUBO&   ubo)
{
    const float opacity = frame_opacity(axes);
    if (!axes.axes_visible() || !(opacity > 0.0f))
        return;
    auto&          gpu  = axes_gpu_data_[&axes];
    const uint32_t slot = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;

    std::optional<Axes3DTicks> ticks;   // only placed when lines are made from them
    auto                       axis_ticks = [&]() -> const Axes3DTicks&
    {
        if (!ticks)
            ticks = axes3d_ticks(axes);
        return *ticks;
    };
    // `make` lists the lines when the ones in this slot's buffer are out of date.
    auto draw = [&](AxesGpuData::Lines3D& lines,
                    int                   selection,
                    PipelineHandle        pipeline,
                    const ui::Color&      color,
                    float                 width,
                    auto&&                make)
    {
        AxesGpuData::Lines3D::Key key;
        std::copy_n(view.lo, 3, key.lo);
        std::copy_n(view.hi, 3, key.hi);
        key.faces     = view.faces;
        key.selection = selection;
        if (lines.key[slot] != key)
        {
            grid_scratch_.clear();
            for (const Line3D& l : make())
                for (const vec3& v : {l.from, l.to})
                    for (int a = 0; a < 3; ++a)
                        grid_scratch_.push_back(static_cast<float>(v[a] - view.origin[a]));
            const size_t bytes = grid_scratch_.size() * sizeof(float);
            if (bytes > 0)
            {
                if (!lines.buffer[slot] || lines.capacity[slot] < bytes)
                {
                    if (lines.buffer[slot])
                        backend_.destroy_buffer(lines.buffer[slot]);
                    lines.buffer[slot]   = backend_.create_buffer(BufferUsage::Vertex, bytes * 2);
                    lines.capacity[slot] = bytes * 2;
                }
                backend_.upload_buffer(lines.buffer[slot], grid_scratch_.data(), bytes);
            }
            lines.vertex_count[slot] = static_cast<uint32_t>(grid_scratch_.size() / 3);
            lines.key[slot]          = key;
        }
        if (!lines.buffer[slot] || lines.vertex_count[slot] == 0)
            return;
        backend_.bind_pipeline(pipeline);
        SeriesPushConstants pc{};
        set_pc_color_3d(pc.color, color, theme_);
        pc.color[3] *= opacity;
        pc.line_width = width;
        backend_.push_constants(pc);
        backend_.bind_buffer(lines.buffer[slot], 0);
        backend_.draw(lines.vertex_count[slot]);
    };

    const auto&      colors = plot_colors();
    const ui::Color& grid   = colors.grid_major;
    const Color&     own    = axes.axis_style().grid_color;
    // The grid does not write depth: anything in front of the back faces covers it.
    if (axes.grid_enabled())
        draw(gpu.grid3d,
             static_cast<int>(axes.grid_planes()),
             grid_overlay3d_pipeline_,
             axis_color_is_set(own) ? ui::Color(own.r, own.g, own.b, own.a)
                                    : ui::Color(grid.r * 0.7f + 0.3f,
                                                grid.g * 0.7f + 0.3f,
                                                grid.b * 0.7f + 0.3f,
                                                0.35f),
             1.0f,
             [&] { return grid_lines(axes, view, axis_ticks()); });
    draw(gpu.box3d,
         static_cast<int>(axes.box_style()),
         grid3d_pipeline_,
         colors.axis_line,
         1.5f,
         [&] { return box_lines(axes, view); });
    draw(gpu.ticks3d,
         0,
         grid3d_pipeline_,
         ui::Color(grid.r * 0.8f, grid.g * 0.8f, grid.b * 0.8f, grid.a),
         1.5f,
         [&] { return tick_marks(view, axis_ticks()); });
    render_arrows(axes, view, cell, ubo);
}

void Renderer::render_arrows(Axes3D&           axes,
                             const Axes3DView& view,
                             const Rect&       cell,
                             const FrameUBO&   ubo)
{
    auto&                        gpu    = axes_gpu_data_[&axes];
    const std::vector<AxisArrow> arrows = axis_arrows(axes, view, cell);

    // In normalized space, box_half_size is the reference for arrow thickness.
    float hs = spectra::Axes3D::box_half_size();

    // Geometry parameters for solid lit 3D arrows
    constexpr int   SEGMENTS    = 16;
    constexpr float SHAFT_FRAC  = 0.018f;   // shaft radius as fraction of box half-size
    constexpr float CONE_FRAC   = 0.048f;   // cone radius as fraction of box half-size
    constexpr float CONE_LENGTH = 0.09f;    // cone length as fraction of box half-size
    constexpr float PI          = 3.14159265358979f;

    float shaft_r = hs * SHAFT_FRAC;
    float cone_r  = hs * CONE_FRAC;

    // Vertex layout: {px, py, pz, nx, ny, nz} = 6 floats per vertex
    arrow_tri_scratch_.clear();

    // Helper: push one vertex (position + normal) into scratch buffer
    auto push_vert = [&](vec3 pos, vec3 n)
    {
        arrow_tri_scratch_.push_back(pos.x);
        arrow_tri_scratch_.push_back(pos.y);
        arrow_tri_scratch_.push_back(pos.z);
        arrow_tri_scratch_.push_back(n.x);
        arrow_tri_scratch_.push_back(n.y);
        arrow_tri_scratch_.push_back(n.z);
    };

    // Helper: build an orthonormal basis (u, v) perpendicular to direction d
    auto make_basis = [](vec3 d, vec3& u, vec3& v)
    {
        float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len < 1e-8f)
            return;
        d.x /= len;
        d.y /= len;
        d.z /= len;
        vec3 ref = (std::abs(d.y) < 0.9f) ? vec3{0, 1, 0} : vec3{1, 0, 0};
        u = {d.y * ref.z - d.z * ref.y, d.z * ref.x - d.x * ref.z, d.x * ref.y - d.y * ref.x};
        float ul = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
        if (ul < 1e-8f)
            return;
        u.x /= ul;
        u.y /= ul;
        u.z /= ul;
        v = {d.y * u.z - d.z * u.y, d.z * u.x - d.x * u.z, d.x * u.y - d.y * u.x};
    };

    // Emit a full lit 3D arrow: cylinder shaft + cone arrowhead with normals.
    auto emit_arrow_3d = [&](vec3 start, vec3 end)
    {
        vec3  dir       = {end.x - start.x, end.y - start.y, end.z - start.z};
        float total_len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (total_len < 1e-6f)
            return;
        vec3 d = {dir.x / total_len, dir.y / total_len, dir.z / total_len};

        vec3 u{};
        vec3 v{};
        make_basis(d, u, v);

        // A shortened arrow keeps the shape of its head.
        float cone_len  = std::min(hs * CONE_LENGTH, total_len * 0.7f);
        float shaft_len = total_len - cone_len;

        vec3 shaft_end = {
            start.x + d.x * shaft_len,
            start.y + d.y * shaft_len,
            start.z + d.z * shaft_len,
        };

        // Precompute circle offsets
        float cos_table[SEGMENTS];
        float sin_table[SEGMENTS];
        for (int i = 0; i < SEGMENTS; ++i)
        {
            float angle  = 2.0f * PI * static_cast<float>(i) / static_cast<float>(SEGMENTS);
            cos_table[i] = std::cos(angle);
            sin_table[i] = std::sin(angle);
        }

        // Point on circle at center c with radius r
        auto circle_pt = [&](vec3 c, float r, int seg) -> vec3
        {
            float cs = cos_table[seg];
            float sn = sin_table[seg];
            return {c.x + (u.x * cs + v.x * sn) * r,
                    c.y + (u.y * cs + v.y * sn) * r,
                    c.z + (u.z * cs + v.z * sn) * r};
        };

        // Outward-pointing radial normal at segment index
        auto radial_normal = [&](int seg) -> vec3
        {
            float cs = cos_table[seg];
            float sn = sin_table[seg];
            return {u.x * cs + v.x * sn, u.y * cs + v.y * sn, u.z * cs + v.z * sn};
        };

        // Negative axis direction (for back-facing caps)
        vec3 neg_d = {-d.x, -d.y, -d.z};

        // ── Cylinder shaft body ──
        // Normals point radially outward from the cylinder axis.
        for (int i = 0; i < SEGMENTS; ++i)
        {
            int  next = (i + 1) % SEGMENTS;
            vec3 b0   = circle_pt(start, shaft_r, i);
            vec3 b1   = circle_pt(start, shaft_r, next);
            vec3 t0   = circle_pt(shaft_end, shaft_r, i);
            vec3 t1   = circle_pt(shaft_end, shaft_r, next);
            vec3 n0   = radial_normal(i);
            vec3 n1   = radial_normal(next);
            // Two triangles per quad
            push_vert(b0, n0);
            push_vert(t0, n0);
            push_vert(b1, n1);
            push_vert(b1, n1);
            push_vert(t0, n0);
            push_vert(t1, n1);
        }

        // ── Shaft start cap (disc) — normal points backward ──
        for (int i = 0; i < SEGMENTS; ++i)
        {
            int  next = (i + 1) % SEGMENTS;
            vec3 p0   = circle_pt(start, shaft_r, i);
            vec3 p1   = circle_pt(start, shaft_r, next);
            push_vert(start, neg_d);
            push_vert(p1, neg_d);
            push_vert(p0, neg_d);
        }

        // ── Cone side ──
        // Cone normal: for a cone with tip at 'end' and base at 'shaft_end',
        // the surface normal tilts outward from the axis. The tilt angle depends
        // on the cone_r / cone_len ratio.
        float cone_slope  = cone_len / std::sqrt(cone_r * cone_r + cone_len * cone_len);
        float cone_radial = cone_r / std::sqrt(cone_r * cone_r + cone_len * cone_len);
        // cone_normal(seg) = radial_normal(seg) * cone_slope + d * cone_radial
        // (tilted outward from axis by the cone half-angle)
        auto cone_normal = [&](int seg) -> vec3
        {
            vec3 rn = radial_normal(seg);
            return {rn.x * cone_slope + d.x * cone_radial,
                    rn.y * cone_slope + d.y * cone_radial,
                    rn.z * cone_slope + d.z * cone_radial};
        };

        for (int i = 0; i < SEGMENTS; ++i)
        {
            int  next = (i + 1) % SEGMENTS;
            vec3 c0   = circle_pt(shaft_end, cone_r, i);
            vec3 c1   = circle_pt(shaft_end, cone_r, next);
            vec3 cn0  = cone_normal(i);
            vec3 cn1  = cone_normal(next);
            // Average normal at tip for smooth shading
            vec3 cn_avg = {(cn0.x + cn1.x) * 0.5f, (cn0.y + cn1.y) * 0.5f, (cn0.z + cn1.z) * 0.5f};
            push_vert(end, cn_avg);
            push_vert(c0, cn0);
            push_vert(c1, cn1);
        }

        // ── Cone base cap (disc) — normal points backward ──
        for (int i = 0; i < SEGMENTS; ++i)
        {
            int  next = (i + 1) % SEGMENTS;
            vec3 c0   = circle_pt(shaft_end, cone_r, i);
            vec3 c1   = circle_pt(shaft_end, cone_r, next);
            push_vert(shaft_end, neg_d);
            push_vert(c1, neg_d);
            push_vert(c0, neg_d);
        }
    };

    // The shafts are round in box space, not in data space with its own scale per
    // axis: build them there.
    for (const AxisArrow& a : arrows)
        emit_arrow_3d(view.to_box(a.line.from), view.to_box(a.line.to));

    // Triangles per arrow: shaft body (SEGMENTS*2) + shaft cap (SEGMENTS)
    //                     + cone body (SEGMENTS) + cone cap (SEGMENTS)
    //                     = SEGMENTS * 5
    constexpr uint32_t TRIS_PER_ARROW  = SEGMENTS * 5;
    constexpr uint32_t VERTS_PER_ARROW = TRIS_PER_ARROW * 3;
    // 6 floats per vertex (pos + normal)
    constexpr uint32_t FLOATS_PER_ARROW = VERTS_PER_ARROW * 6;

    // Upload and draw all arrow geometry (Arrow3D pipeline — lit, depth tested).
    // Geometry is in normalized space, so we temporarily set the UBO model matrix
    // to identity (the vertex shader must not re-apply the non-uniform data scale).
    auto     total_floats   = static_cast<uint32_t>(arrow_tri_scratch_.size());
    uint32_t tri_vert_count = total_floats / 6;
    if (tri_vert_count > 0)
    {
        // Per-slot buffer: re-uploaded every frame, so the previous in-flight
        // frame must keep reading its own copy.
        const uint32_t slot      = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
        size_t         tri_bytes = arrow_tri_scratch_.size() * sizeof(float);
        if (!gpu.arrow_tri_buffer[slot] || gpu.arrow_tri_capacity[slot] < tri_bytes)
        {
            if (gpu.arrow_tri_buffer[slot])
                backend_.destroy_buffer(gpu.arrow_tri_buffer[slot]);
            gpu.arrow_tri_buffer[slot] = backend_.create_buffer(BufferUsage::Vertex, tri_bytes * 2);
            gpu.arrow_tri_capacity[slot] = tri_bytes * 2;
        }
        backend_.upload_buffer(gpu.arrow_tri_buffer[slot], arrow_tri_scratch_.data(), tri_bytes);

        // The arrows are in box space: identity model matrix, and a headlight is
        // simply the direction towards the camera.
        FrameUBO   arrow_ubo = ubo;
        const mat4 identity  = mat4_identity();
        std::memcpy(arrow_ubo.model, identity.m, sizeof(arrow_ubo.model));
        const vec3 to_cam = view.camera.position - view.camera.target;
        if (axes.lighting_enabled() && axes.light_mode() == LightMode::Headlight
            && vec3_length_sq(to_cam) > 1e-12)
        {
            const vec3 ld          = vec3_normalize(to_cam);
            arrow_ubo.light_dir[0] = static_cast<float>(ld.x);
            arrow_ubo.light_dir[1] = static_cast<float>(ld.y);
            arrow_ubo.light_dir[2] = static_cast<float>(ld.z);
        }

        backend_.upload_buffer(frame_ubo_buffer_, &arrow_ubo, sizeof(FrameUBO));
        backend_.bind_buffer(frame_ubo_buffer_, 0);

        backend_.bind_pipeline(arrow3d_pipeline_);

        constexpr float kHoverBrighten = 1.55f;

        const Axes3D::AxisArrowHover hover = axes.hovered_axis_arrow();

        backend_.bind_buffer(gpu.arrow_tri_buffer[slot], 0);
        uint32_t num_arrows = total_floats / FLOATS_PER_ARROW;
        for (uint32_t i = 0; i < num_arrows && i < 3; ++i)
        {
            const bool is_hovered = (i == 0 && hover == Axes3D::AxisArrowHover::X)
                                    || (i == 1 && hover == Axes3D::AxisArrowHover::Y)
                                    || (i == 2 && hover == Axes3D::AxisArrowHover::Z);
            const float brighten = is_hovered ? kHoverBrighten : 1.0f;

            SeriesPushConstants pc{};
            pc.color[0] = std::min(arrows[i].color.r * brighten, 1.0f);
            pc.color[1] = std::min(arrows[i].color.g * brighten, 1.0f);
            pc.color[2] = std::min(arrows[i].color.b * brighten, 1.0f);
            pc.color[3] = (is_hovered ? 1.0f : arrows[i].color.a) * frame_opacity(axes);
            pc.opacity  = 1.0f;
            backend_.push_constants(pc);
            backend_.draw(VERTS_PER_ARROW, i * VERTS_PER_ARROW);
        }

        // Back to data space for the series.
        backend_.upload_buffer(frame_ubo_buffer_, &ubo, sizeof(FrameUBO));
        backend_.bind_buffer(frame_ubo_buffer_, 0);
    }
}

void Renderer::render_series3d(Series&             series,
                               SeriesGpuData&      gpu,
                               const Series3DPart& part,
                               const Axes3DView&   axes_view)
{
    float       opacity = 1.0f;
    const Color color   = drawn_color(series, opacity);
    const auto& style   = series.plot_style();

    SeriesPushConstants pc{};
    pc.line_style  = static_cast<uint32_t>(style.line_style);
    pc.marker_type = static_cast<uint32_t>(style.marker_style);
    pc.marker_size = style.marker_size;
    pc.opacity     = 1.0f;   // color[3] holds it

    SeriesView view = series_view(series, color, opacity);
    view.part       = part.part;
    series3d_draws_.clear();
    gpu.module3d->build(view, series3d_draws_);
    if (part.opaque_only)
        std::erase_if(series3d_draws_, [](const Series3DPrimitive& p) { return p.translucent(); });
    if (part.count > 0 && !series3d_draws_.empty())
    {
        series3d_draws_.front().first = part.first;
        series3d_draws_.front().count = part.count;
    }
    BufferHandle dash_phases;
    for (const Series3DPrimitive& p : series3d_draws_)
        if (const DashPattern dashes = get_dash_pattern(p.line, p.size); dashes.count > 0)
            dash_phases = prepare_dash_phase_buffer_3d(series, gpu, axes_view, dashes.total);
    draw_series3d_primitives(gpu, pc, /*overlay=*/false, part.pass, dash_phases);
}

void Renderer::draw_series3d_primitives(SeriesGpuData&             gpu,
                                        const SeriesPushConstants& base,
                                        bool                       overlay,
                                        Series3DPart::Pass         pass,
                                        BufferHandle               dash_phases)
{
    using Kind = Series3DPrimitive::Kind;

    PipelineHandle mesh_bound{};   // no other kind is drawn between shapes
    for (const Series3DPrimitive& p : series3d_draws_)
    {
        const size_t uploaded = p.kind == Kind::Triangles    ? gpu.index_count
                                : p.kind == Kind::Edges      ? gpu.aux_index_count
                                : p.kind == Kind::FloorLines ? gpu.aux_vertex_count
                                                             : gpu.uploaded_count;
        if (!gpu.ssbo || p.first >= uploaded)
            continue;
        const auto available = static_cast<uint32_t>(uploaded) - p.first;
        const auto count = p.kind == Kind::FloorLines ? available : std::min(p.count, available);
        // The edge pass blends too, so it uses the pipelines without depth writes.
        const bool edge  = pass == Series3DPart::Pass::Edge;
        const bool blend = (p.translucent() || edge) && !overlay;

        SeriesPushConstants pc = base;
        pc.color[0]            = p.color.r;
        pc.color[1]            = p.color.g;
        pc.color[2]            = p.color.b;
        pc.color[3]            = p.color.a;
        if (p.lit)
        {
            pc._pad2[0]    = p.material.ambient;
            pc._pad2[1]    = p.material.specular;
            pc.marker_size = p.material.shininess;
            pc.marker_type = 0;
        }
        switch (p.kind)
        {
            case Kind::Polyline:
                if (count < 2 || !require_pipeline(line3d_pipeline_, "3D line"))
                    break;
                pc.line_width  = p.size;
                pc.marker_size = p.lift;          // line3d.vert
                pc._pad2[0]    = p.depth_shade;   // line3d.frag
                pc._pad2[1]    = static_cast<float>(pass);
                pc.line_style  = p.first;   // line3d.vert: the points it joins
                pc.marker_type = p.first + count - 1;
                if (dash_phases)
                    set_line_dash(pc, p.line, p.size);
                cmd().bind_pipeline(blend ? line3d_transparent_pipeline_ : line3d_pipeline_);
                cmd().push_constants(pc);
                cmd().bind_buffer(pc.dash_count > 0 ? dash_phases : gpu.ssbo, 0);
                cmd().draw((count - 1) * 6, p.first * 6);
                break;
            case Kind::Markers:
            {
                if (!require_pipeline(scatter3d_pipeline_, "3D scatter"))
                    break;
                const ScatterMarkerParams marker =
                    resolve_scatter_marker(p.marker,
                                           p.colormap != nullptr,
                                           plot_colors().bg_canvas.luminance());
                // scatter3d.vert: 1 reads each point's own colour and size; 2 only
                // its size, and adds point_size to it.
                const bool per_point = gpu.ssbo_stride_floats == 8;
                pc.marker_type       = marker.marker_type;
                pc._pad2[0]          = !per_point ? 0.0f : p.flat ? 2.0f : 1.0f;
                pc._pad2[1]          = marker.edge_mix;
                pc.point_size        = per_point && p.flat ? p.grow : p.size + p.grow;
                pc.marker_size       = p.lift;   // scatter3d.vert
                pc.dash_total        = p.depth_shade;
                pc.dash_count        = static_cast<int32_t>(pass);   // scatter3d.frag
                cmd().bind_pipeline(blend ? scatter3d_transparent_pipeline_ : scatter3d_pipeline_);
                cmd().push_constants(pc);
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().draw_instanced(6, count, 0, p.first);
                break;
            }
            case Kind::Triangles:
            case Kind::Edges:
            case Kind::FloorLines:
            {
                const bool faces = p.kind == Kind::Triangles;
                if (faces && !p.colormap)
                {
                    if (!require_pipeline(mesh3d_pipeline_, "3D mesh"))
                        break;
                    const PipelineHandle pipeline =
                        blend ? mesh3d_transparent_pipeline_ : mesh3d_pipeline_;
                    // Shapes of many colours: the buffers are the same for all.
                    if (pipeline.id != mesh_bound.id)
                    {
                        mesh_bound = pipeline;
                        cmd().bind_pipeline(pipeline);
                        cmd().bind_buffer(gpu.ssbo, 0);
                        cmd().bind_index_buffer(sorted_index_buffer_or(gpu, blend));
                    }
                    cmd().push_constants(pc);
                    cmd().draw_indexed(count, p.first, 0);
                    break;
                }
                else
                {
                    // surface3d.vert / .frag.  They always declare the lookup table.
                    if (!require_pipeline(surface3d_pipeline_, "3D surface")
                        || !require_pipeline(surface_wireframe3d_pipeline_, "3D wireframe"))
                        break;
                    // Without a colormap any will do: keep the series' own.
                    const TextureHandle lut =
                        p.colormap || !gpu.lut_texture
                            ? colormap_lut(gpu, p.colormap ? *p.colormap : Colormap{})
                            : gpu.lut_texture;
                    if (!lut)
                        break;
                    pc.dash_count      = p.colormap && !p.colormap->is_none() ? 1 : 0;
                    pc.dash_pattern[0] = static_cast<float>(p.value_min - gpu.origin3d.z);
                    pc.dash_pattern[1] = static_cast<float>(p.value_max - gpu.origin3d.z);
                    pc.dash_pattern[2] = p.value_alpha ? 1.0f : 0.0f;
                    pc.dash_pattern[3] = p.alpha_min;
                    pc.dash_pattern[4] = p.alpha_max;
                    // Unlit lines: on the faces (pulled towards the camera, so they win
                    // the depth test), on the floor, or without faces.
                    pc.dash_pattern[5] = p.kind == Kind::FloorLines ? 2.0f
                                         : faces || p.lit           ? 0.0f
                                         : p.over_faces             ? 1.0f
                                                                    : 3.0f;
                    if (p.kind == Kind::FloorLines)
                        pc.dash_pattern[6] = contour_floor_z_;
                    if (faces)
                        cmd().bind_pipeline(blend ? surface3d_transparent_pipeline_
                                                  : surface3d_pipeline_);
                    else
                        cmd().bind_pipeline(blend && p.kind == Kind::Edges
                                                ? surface_wireframe3d_transparent_pipeline_
                                                : surface_wireframe3d_pipeline_);
                    cmd().bind_texture(lut, 1);
                }
                cmd().push_constants(pc);
                if (p.kind == Kind::FloorLines)
                {
                    cmd().bind_buffer(gpu.aux_vertex_buffer, 0);
                    cmd().draw(count, p.first);
                    break;
                }
                cmd().bind_buffer(gpu.ssbo, 0);
                cmd().bind_index_buffer(faces ? sorted_index_buffer_or(gpu, blend)
                                              : gpu.aux_index_buffer);
                cmd().draw_indexed(count, p.first, 0);
                break;
            }
        }
    }
}

}   // namespace spectra
