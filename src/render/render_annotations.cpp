// render_annotations.cpp — screen-space legend and colorbar.
//
// The interactive window draws its legend with the ImGui LegendInteraction
// overlay (drag, click-to-toggle).  Headless export, canvas-only embeds and
// any other path without that overlay get the legend from here instead
// (see Renderer::set_legend_overlay_active), built from quads, SDF line /
// marker swatches and TextRenderer text.  Placement uses the same
// legend_layout helpers as the ImGui legend so window and export agree.
//
// Colorbars (AxesBase::show_colorbar) have no overlay version and are always
// drawn here, in the strip that AxesBase::set_viewport reserves for them.

#include <algorithm>
#include <cmath>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "core/colorbar_layout.hpp"
#include "core/label_layout.hpp"
#include "renderer.hpp"
#include "draw/legend.hpp"
#include "draw/state_bands.hpp"
#include "core/legend_layout.hpp"
#include "core/mathtext.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"

namespace spectra
{

namespace
{

constexpr float CORNER_RADIUS = 4.0f;
constexpr float HIDDEN_ALPHA  = 0.15f;   // same dimming as the ImGui legend

float srgb_to_linear(float c)
{
    return (c <= 0.04045f) ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// Theme colours go through the same optional linearisation as the rest of
// the plot chrome (ThemeColors::linearize_colors).
Color theme_color(const ui::Color& c, const ui::PlotTheme& tm, float alpha_scale = 1.0f)
{
    if (tm.linear_colors())
        return {srgb_to_linear(c.r), srgb_to_linear(c.g), srgb_to_linear(c.b), c.a * alpha_scale};
    return {c.r, c.g, c.b, c.a * alpha_scale};
}

uint32_t pack_rgba(const Color& c)
{
    auto ch = [](float v)
    { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return ch(c.r) | (ch(c.g) << 8) | (ch(c.b) << 16) | (ch(c.a) << 24);
}

// Legend text size.  An explicit LegendConfig::font_size is drawn at exactly
// that pixel size (a baked preset scaled by TextRenderer) with rows of
// font_size + 6 px, the same metrics as the window legend
// (LegendInteraction) and the SVG exporter.  Unset (0) keeps the historical
// Label preset with rows sized from its line height (golden baselines).
struct LegendFont
{
    FontSize preset   = FontSize::Label;
    float    scale    = 1.0f;
    float    pixel_px = 0.0f;   // requested size; 0 = auto
};

LegendFont legend_font(float font_size)
{
    if (!(font_size > 0.0f))
        return {};
    const auto sf = TextRenderer::scaled_font(font_size);
    return {sf.preset, sf.scale, font_size};
}

}   // namespace

void Renderer::render_annotations(Figure& figure)
{
    annotation_draws_.clear();
    annotation_vertex_scratch_.clear();
    annotation_point_scratch_.clear();
    legend_overflow_cells_.clear();

    const float fh    = static_cast<float>(figure.height());
    annotation_fig_w_ = static_cast<float>(figure.width());
    annotation_fig_h_ = fh;

    // Colorbars: figure.axes() holds the 2D axes, figure.all_axes() the 3D ones.
    auto colorbar_for = [&](AxesBase* axes)
    {
        if (!axes)
            return;
        const Rect& vp = axes->viewport();
        if (vp.y + vp.h < 0.0f || vp.y > fh || frame_opacity(*axes) < 0.5f)
            return;   // scrolled off-screen, or it gives way to another axes
        build_colorbar(*axes);
    };
    for (auto& axes_ptr : figure.axes())
        colorbar_for(axes_ptr.get());
    for (auto& axes_ptr : figure.all_axes())
        colorbar_for(axes_ptr.get());

    const size_t        plot_text = text_renderer_.queued();
    const LegendConfig& legend    = figure.legend();
    if (!legend_overlay_active_ && legend.visible && legend.position != LegendPosition::None)
    {
        for (auto& axes_ptr : figure.axes())
        {
            if (!axes_ptr || frame_opacity(*axes_ptr) < 0.5f)
                continue;
            const Rect& vp = axes_ptr->viewport();
            if (vp.y + vp.h < 0.0f || vp.y > fh)
                continue;
            build_legend(*axes_ptr, legend);
        }
        // 3D axes live in all_axes() (same order as the SVG exporter).
        for (auto& axes_ptr : figure.all_axes())
        {
            if (!axes_ptr || frame_opacity(*axes_ptr) < 0.5f)
                continue;
            const Rect& vp = axes_ptr->viewport();
            if (vp.y + vp.h < 0.0f || vp.y > fh)
                continue;
            build_legend(*axes_ptr, legend);
        }
    }

    if (annotation_draws_.empty())
        return;

    // ── Upload this figure's annotation geometry (per-figure, per-slot) ──
    const uint32_t slot    = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    FigureGpuData& fig_gpu = figure_gpu_data_[&figure];
    auto           upload =
        [this](BufferHandle& buf, size_t& cap, BufferUsage usage, const std::vector<float>& data)
    {
        if (data.empty())
            return;
        const size_t bytes = data.size() * sizeof(float);
        if (!buf || cap < bytes)
        {
            if (buf)
                backend_.destroy_buffer(buf);
            buf = backend_.create_buffer(usage, bytes * 2);
            cap = bytes * 2;
        }
        backend_.upload_buffer(buf, data.data(), bytes);
    };
    upload(fig_gpu.annotation_vertex_buffer[slot],
           fig_gpu.annotation_vertex_capacity[slot],
           BufferUsage::Vertex,
           annotation_vertex_scratch_);
    upload(fig_gpu.annotation_point_buffer[slot],
           fig_gpu.annotation_point_capacity[slot],
           BufferUsage::Storage,
           annotation_point_scratch_);

    // The legend covers the texts of the plot too.
    if (plot_text < text_renderer_.queued())
        text_renderer_.flush_depth(backend_, annotation_fig_w_, fh);
    bind_screen_space_ubo(annotation_fig_w_, fh);
    if (plot_text < text_renderer_.queued())
        text_renderer_.draw_until(backend_, plot_text, frame_ubo_buffer_, annotation_fig_w_, fh);

    for (const auto& d : annotation_draws_)
    {
        switch (d.kind)
        {
            case AnnotationDraw::Kind::Triangles:
            case AnnotationDraw::Kind::Lines:
                backend_.bind_pipeline(d.kind == AnnotationDraw::Kind::Triangles ? overlay_pipeline_
                                                                                 : grid_pipeline_);
                backend_.push_constants(d.pc);
                backend_.bind_buffer(fig_gpu.annotation_vertex_buffer[slot], 0);
                backend_.draw(d.count, d.first);
                break;
            case AnnotationDraw::Kind::Segment:
                backend_.bind_pipeline(line_pipeline_);
                backend_.push_constants(d.pc);
                backend_.bind_buffer(fig_gpu.annotation_point_buffer[slot], 0);
                backend_.draw(6, d.first * 6);
                break;
            case AnnotationDraw::Kind::Marker:
                backend_.bind_pipeline(scatter_pipeline_);
                backend_.push_constants(d.pc);
                backend_.bind_buffer(fig_gpu.annotation_point_buffer[slot], 0);
                backend_.draw_instanced(6, 1, 0, d.first);
                break;
        }
    }
}

namespace
{

// Small builders appending vec2 geometry and recording the matching draw.
struct AnnotationBuilder
{
    std::vector<float>& verts;
    std::vector<float>& points;

    uint32_t vertex_count() const { return static_cast<uint32_t>(verts.size() / 2); }
    uint32_t point_count() const { return static_cast<uint32_t>(points.size() / 2); }

    void quad(float x0, float y0, float x1, float y1)
    {
        const float v[] = {x0, y0, x1, y0, x0, y1, x0, y1, x1, y0, x1, y1};
        verts.insert(verts.end(), std::begin(v), std::end(v));
    }

    // Closed rounded-rectangle outline (clockwise in screen space).
    static std::vector<std::pair<float, float>> rounded_outline(const Rect& r, float radius)
    {
        constexpr int SEGS  = 4;   // per quarter circle
        radius              = std::max(0.0f, std::min({radius, r.w * 0.5f, r.h * 0.5f}));
        const float cx[]    = {r.x + r.w - radius, r.x + r.w - radius, r.x + radius, r.x + radius};
        const float cy[]    = {r.y + radius, r.y + r.h - radius, r.y + r.h - radius, r.y + radius};
        const float start[] = {-0.5f, 0.0f, 0.5f, 1.0f};   // in units of pi
        std::vector<std::pair<float, float>> pts;
        for (int c = 0; c < 4; ++c)
        {
            for (int i = 0; i <= SEGS; ++i)
            {
                const float a =
                    (start[c] + 0.5f * static_cast<float>(i) / SEGS) * 3.14159265358979f;
                pts.emplace_back(cx[c] + radius * std::cos(a), cy[c] + radius * std::sin(a));
            }
        }
        return pts;
    }

    void rounded_fill(const Rect& r, float radius)
    {
        const auto  pts = rounded_outline(r, radius);
        const float mx  = r.x + r.w * 0.5f;
        const float my  = r.y + r.h * 0.5f;
        for (size_t i = 0; i < pts.size(); ++i)
        {
            const auto& a   = pts[i];
            const auto& b   = pts[(i + 1) % pts.size()];
            const float v[] = {mx, my, a.first, a.second, b.first, b.second};
            verts.insert(verts.end(), std::begin(v), std::end(v));
        }
    }

    void rounded_stroke(const Rect& r, float radius)
    {
        const auto pts = rounded_outline(r, radius);
        for (size_t i = 0; i < pts.size(); ++i)
        {
            const auto& a   = pts[i];
            const auto& b   = pts[(i + 1) % pts.size()];
            const float v[] = {a.first, a.second, b.first, b.second};
            verts.insert(verts.end(), std::begin(v), std::end(v));
        }
    }

    void line(float x0, float y0, float x1, float y1)
    {
        const float v[] = {x0, y0, x1, y1};
        verts.insert(verts.end(), std::begin(v), std::end(v));
    }

    uint32_t point(float x, float y)
    {
        const uint32_t idx = point_count();
        points.push_back(x);
        points.push_back(y);
        return idx;
    }

    // Append a line-pipeline segment A→B and return its segment index.  The
    // annotation draws leave the polyline range unset, so line.vert treats
    // every segment as isolated and its dash pattern starts with a full dash
    // at A.
    uint32_t segment(float ax, float ay, float bx, float by)
    {
        const uint32_t idx = point(ax, ay);
        point(bx, by);
        return idx;
    }
};

void set_color(SeriesPushConstants& pc, const Color& c)
{
    pc.color[0] = c.r;
    pc.color[1] = c.g;
    pc.color[2] = c.b;
    pc.color[3] = c.a;
}

}   // namespace

void Renderer::build_legend(AxesBase& axes, const LegendConfig& config)
{
    if (!text_renderer_.is_initialized())
        return;

    const std::vector<Series*> entries = legend_layout::legend_entries(axes);
    if (entries.empty())
        return;

    const auto&              tc = plot_colors();
    std::vector<std::string> labels;
    labels.reserve(entries.size());
    for (const Series* s : entries)
        labels.push_back(legend_text(axes, *s));

    // Only the automatic size may fall back to the smaller tick font before
    // entries are summarised; an explicit font_size is always honoured.
    std::vector<LegendFont> fonts{legend_font(config.font_size)};
    if (fonts[0].pixel_px <= 0.0f)
        fonts.push_back(LegendFont{FontSize::Tick, 1.0f, 0.0f});
    std::vector<TextMeasure> measures;
    for (const LegendFont& f : fonts)
    {
        float line_height = f.pixel_px;
        if (line_height <= 0.0f)
            for (const auto& label : labels)
                line_height =
                    std::max(line_height,
                             text_renderer_.measure_text(label, f.preset, f.scale).height);
        measures.push_back({[this, f](const std::string& t)
                            { return text_renderer_.measure_text(t, f.preset, f.scale).width; },
                            line_height});
    }
    const auto prev   = legend_best_corner_.find(&axes);
    const auto legend = layout_static_legend(
        axes,
        config,
        labels,
        measures,
        prev != legend_best_corner_.end() ? prev->second : LegendPosition::None);
    if (!legend)
        return;
    if (config.position == LegendPosition::Best && legend->corner != LegendPosition::OutsideRight)
        legend_best_corner_[&axes] = legend->corner;
    const FontSize font       = fonts[legend->font].preset;
    const float    font_scale = fonts[legend->font].scale;
    const auto&    grid       = legend->grid;
    const float    row_h      = grid.cell_h;
    const Rect&    box        = legend->box;

    const char* ellipsis = text_renderer_.has_glyph(0x2026, font) ? "\xE2\x80\xA6" : "...";
    auto        measure  = [this, font_scale](const std::string& t, FontSize fs)
    { return text_renderer_.measure_text(t, fs, font_scale).width; };

    const bool cut_middle = legend_layout::labels_start_alike(labels);

    AnnotationBuilder b{annotation_vertex_scratch_, annotation_point_scratch_};
    auto              add = [this](AnnotationDraw::Kind       k,
                      uint32_t                   first,
                      uint32_t                   count,
                      const SeriesPushConstants& pc)
    { annotation_draws_.push_back({k, first, count, pc}); };

    // ── Box: background + border ──
    // LegendConfig::uses_*_color: black RGB without the has_* flag = theme colour.
    const Color bg =
        config.uses_bg_color() ? config.bg_color : theme_color(tc.tooltip_bg, theme_, 0.9f);
    {
        const Color         border = config.uses_border_color() ? config.border_color
                                                                : theme_color(tc.border_subtle, theme_);
        SeriesPushConstants pc{};
        set_color(pc, bg);
        uint32_t first = b.vertex_count();
        b.rounded_fill(box, CORNER_RADIUS);
        add(AnnotationDraw::Kind::Triangles, first, b.vertex_count() - first, pc);

        set_color(pc, border);
        pc.line_width = 1.0f;
        first         = b.vertex_count();
        b.rounded_stroke(box, CORNER_RADIUS);
        add(AnnotationDraw::Kind::Lines, first, b.vertex_count() - first, pc);
    }

    // ── Entries (column-major, like LegendInteraction) ──
    Color text_base = theme_color(tc.text_secondary, theme_);
    if (config.uses_bg_color())   // custom box fill: keep labels readable on it
        text_base =
            legend_layout::label_ink(text_base, config.bg_color, theme_color(tc.bg_canvas, theme_));
    for (size_t i = 0; i < static_cast<size_t>(grid.shown); ++i)
    {
        const Series& s    = *entries[i];
        const auto [x, cy] = legend->cell(static_cast<int>(i));

        const float vis_alpha = s.visible() ? 1.0f : HIDDEN_ALPHA;
        Color       sc        = ui::adapt_series_color_to_theme(legend_layout::swatch_color(s), tc);
        sc                    = series_view_color(sc);
        sc.a *= s.opacity() * vis_alpha;

        using namespace legend_swatch_size;
        const LegendSwatch  swatch = legend_swatch(s);
        const float         cx     = x + WIDTH * 0.5f;
        SeriesPushConstants pc{};
        set_color(pc, sc);
        pc.opacity  = 1.0f;
        auto marker = [&](MarkerStyle style, float my, float size)
        {
            SeriesPushConstants mpc{};
            set_color(mpc, sc);
            mpc.opacity     = 1.0f;
            mpc.marker_type = static_cast<uint32_t>(style);
            mpc.point_size  = size;
            mpc.marker_size = size;
            if (swatch.kind == SwatchKind::Line)   // clear of the line, as in the plot
            {
                mpc.dash_pattern[4] = bg.r;
                mpc.dash_pattern[5] = bg.g;
                mpc.dash_pattern[6] = bg.b;
                mpc.dash_pattern[7] = 1.0f;
            }
            add(AnnotationDraw::Kind::Marker, b.point(cx, my), 1, mpc);
        };

        switch (swatch.kind)
        {
            case SwatchKind::Line:
            {
                pc.line_width        = legend_line_width(swatch);
                pc.line_style        = static_cast<uint32_t>(swatch.line_style);
                const DashPattern dp = legend_dash_pattern(swatch.line_style, WIDTH);
                for (int k = 0; k < dp.count && k < 8; ++k)
                    pc.dash_pattern[k] = dp.segments[k];
                pc.dash_total = dp.total;
                pc.dash_count = dp.count;
                add(AnnotationDraw::Kind::Segment, b.segment(x, cy, x + WIDTH, cy), 2, pc);
                if (swatch.marker != MarkerStyle::None)
                    marker(swatch.marker, cy, std::clamp(swatch.marker_size, 4.0f, 10.0f));
                break;
            }
            case SwatchKind::Marker:
                marker(swatch.marker, cy, std::clamp(swatch.marker_size, 5.0f, 10.0f));
                break;
            case SwatchKind::Stem:
                pc.line_width = STEM_WIDTH;
                add(AnnotationDraw::Kind::Segment,
                    b.segment(cx, cy + STEM_BELOW, cx, cy - STEM_ABOVE),
                    2,
                    pc);
                if (swatch.marker != MarkerStyle::None)
                    marker(swatch.marker, cy - STEM_ABOVE, STEM_HEAD);
                break;
            case SwatchKind::Fill:
            {
                const uint32_t first = b.vertex_count();
                b.rounded_fill(Rect{cx - FILL * 0.5f, cy - FILL * 0.5f, FILL, FILL}, FILL_RADIUS);
                add(AnnotationDraw::Kind::Triangles, first, b.vertex_count() - first, pc);
                break;
            }
            case SwatchKind::States:
            {
                const auto  bands = state_sample(static_cast<const StateSeries&>(s), bg);
                const float w     = STATES_WIDTH / static_cast<float>(bands.size());
                float       left  = cx - STATES_WIDTH * 0.5f;
                for (const Color& band : bands)
                {
                    Color fill = series_view_color(band);
                    fill.a     = sc.a;
                    set_color(pc, fill);
                    const uint32_t first = b.vertex_count();
                    b.rounded_fill(Rect{left, cy - FILL * 0.5f, w, FILL}, 0.0f);
                    add(AnnotationDraw::Kind::Triangles, first, b.vertex_count() - first, pc);
                    left += w;
                }
                break;
            }
        }

        Color text = text_base;
        text.a *= vis_alpha;
        const FittedText label =
            cut_middle && !mathtext::is_math_text(labels[i])
                ? to_fitted_text(fit_label_middle(
                      labels[i],
                      legend->label_width,
                      static_cast<LabelFont>(font),
                      [&](const std::string& t, LabelFont) { return measure(t, font); },
                      ellipsis))
                : fit_text_to_width(labels[i], legend->label_width, font, font, measure, ellipsis);
        text_renderer_.draw_text(label.text,
                                 x + WIDTH + GAP,
                                 cy,
                                 font,
                                 pack_rgba(text),
                                 TextAlign::Left,
                                 TextVAlign::Middle,
                                 font_scale);
    }

    // ── Overflow indicator: the last cell reports entries that did not fit ──
    if (grid.overflow > 0)
    {
        const auto [x, cy]     = legend->cell(grid.shown);
        const std::string text = legend_layout::overflow_text(grid.overflow);
        text_renderer_.draw_text(text,
                                 x,
                                 cy,
                                 font,
                                 pack_rgba(text_base),
                                 TextAlign::Left,
                                 TextVAlign::Middle,
                                 font_scale);

        // Hover target: the whole cell (at least as wide as its text).
        LegendOverflowCell cell;
        cell.axes = &axes;
        cell.cell = Rect{x, cy - row_h * 0.5f, std::max(grid.cell_w, measure(text, font)), row_h};
        cell.hidden =
            legend_layout::overflow_tooltip_lines(std::span<const std::string>(labels), grid.shown);
        const size_t hidden_total = entries.size() - static_cast<size_t>(grid.shown);
        const size_t keyed =
            cell.hidden.size() == hidden_total ? hidden_total : cell.hidden.size() - 1;
        cell.colors.reserve(keyed);
        for (size_t k = 0; k < keyed; ++k)
        {
            const Series& s = *entries[static_cast<size_t>(grid.shown) + k];
            Color         c = series_view_color(
                ui::adapt_series_color_to_theme(legend_layout::swatch_color(s), tc));
            c.a *= s.opacity() * (s.visible() ? 1.0f : HIDDEN_ALPHA);
            cell.colors.push_back(c);
        }
        cell.hovered = pointer_valid_ && pointer_x_ >= cell.cell.x
                       && pointer_x_ <= cell.cell.x + cell.cell.w && pointer_y_ >= cell.cell.y
                       && pointer_y_ <= cell.cell.y + cell.cell.h;
        if (cell.hovered)
            build_overflow_tooltip(cell, box, font, font_scale, row_h);
        legend_overflow_cells_.push_back(std::move(cell));
    }
}

// Tooltip card listing the entries a hovered "+N more" cell summarises.  It is
// placed beside the legend box (left, else right, else over it) so the legend
// text, which the text pass draws above all annotation geometry, does not
// show through it, and kept inside the figure.
void Renderer::build_overflow_tooltip(const LegendOverflowCell& cell,
                                      const Rect&               legend_box,
                                      FontSize                  font,
                                      float                     font_scale,
                                      float                     row_h)
{
    if (cell.hidden.empty())
        return;
    const auto& tc   = plot_colors();
    const char* ell  = text_renderer_.has_glyph(0x2026, font) ? nullptr : "...";
    auto        line = [&](const std::string& s)
    {
        // "\xE2\x80\xA6 and K more" falls back to ASCII without an ellipsis glyph.
        if (ell && s.rfind("\xE2\x80\xA6", 0) == 0)
            return std::string(ell) + s.substr(3);
        return s;
    };
    constexpr float PAD    = 8.0f;
    constexpr float GAP    = 6.0f;
    constexpr float KEY    = 10.0f;   // colour key square, as the window legend swatch
    const float     text_x = cell.colors.empty() ? 0.0f : KEY + legend_swatch_size::GAP;
    float           tw     = 0.0f;
    for (const auto& s : cell.hidden)
        tw = std::max(tw, text_renderer_.measure_text(line(s), font, font_scale).width);
    tw += text_x;
    const float w  = std::min(tw + 2.0f * PAD, std::max(1.0f, annotation_fig_w_));
    const float h  = std::min(static_cast<float>(cell.hidden.size()) * row_h + 2.0f * PAD,
                             std::max(1.0f, annotation_fig_h_));
    const float fw = annotation_fig_w_;
    const float fh = annotation_fig_h_;

    float x = legend_box.x - GAP - w;   // left of the legend
    if (x < 0.0f)
        x = legend_box.x + legend_box.w + GAP;   // else right of it
    if (x + w > fw)
        x = std::max(0.0f, fw - w);   // else over it, inside the figure
    float y = std::clamp(cell.cell.y + cell.cell.h * 0.5f - h * 0.5f, 0.0f, std::max(0.0f, fh - h));
    const Rect card{x, y, w, h};

    AnnotationBuilder   b{annotation_vertex_scratch_, annotation_point_scratch_};
    SeriesPushConstants pc{};
    set_color(pc, theme_color(tc.tooltip_bg, theme_, 1.0f));
    uint32_t first = b.vertex_count();
    b.rounded_fill(card, CORNER_RADIUS);
    annotation_draws_.push_back(
        {AnnotationDraw::Kind::Triangles, first, b.vertex_count() - first, pc});
    set_color(pc, theme_color(tc.border_subtle, theme_));
    pc.line_width = 1.0f;
    first         = b.vertex_count();
    b.rounded_stroke(card, CORNER_RADIUS);
    annotation_draws_.push_back({AnnotationDraw::Kind::Lines, first, b.vertex_count() - first, pc});

    const uint32_t text_col = pack_rgba(theme_color(tc.text_primary, theme_));
    for (size_t i = 0; i < cell.hidden.size(); ++i)
    {
        const float cy = y + PAD + (static_cast<float>(i) + 0.5f) * row_h;
        if (cy > y + h)
            break;
        if (i < cell.colors.size())
        {
            SeriesPushConstants kpc{};
            set_color(kpc, cell.colors[i]);
            kpc.opacity       = 1.0f;
            const uint32_t k0 = b.vertex_count();
            b.rounded_fill(Rect{x + PAD, cy - KEY * 0.5f, KEY, KEY}, 2.0f);
            annotation_draws_.push_back(
                {AnnotationDraw::Kind::Triangles, k0, b.vertex_count() - k0, kpc});
        }
        text_renderer_.draw_text(line(cell.hidden[i]),
                                 x + PAD + text_x,
                                 cy,
                                 font,
                                 text_col,
                                 TextAlign::Left,
                                 TextVAlign::Middle,
                                 font_scale);
    }
}

void Renderer::build_colorbar(AxesBase& axes)
{
    const auto colorbar = colorbar_layout::layout(axes);
    if (!colorbar)
        return;
    const Rect& bar = colorbar->bar;
    const auto& tc  = plot_colors();
    const float ts  = axes.text_scale();

    AnnotationBuilder b{annotation_vertex_scratch_, annotation_point_scratch_};

    // ── Gradient: one solid band per ~2 px (each band its own push constant) ──
    const int   bands  = std::clamp(static_cast<int>(bar.h / 2.0f), 16, 256);
    const float band_h = bar.h / static_cast<float>(bands);
    for (int i = 0; i < bands; ++i)
    {
        // Band 0 is at the bottom (vmin); sample at the band centre.
        const float         t  = (static_cast<float>(i) + 0.5f) / static_cast<float>(bands);
        const float         y1 = bar.y + bar.h - band_h * static_cast<float>(i);
        const float         y0 = (i == bands - 1) ? bar.y : y1 - band_h;
        SeriesPushConstants pc{};
        set_color(pc, series_view_color(colorbar_layout::sample_source(colorbar->source, t)));
        const uint32_t first = b.vertex_count();
        b.quad(bar.x, y0, bar.x + bar.w, y1);
        annotation_draws_.push_back({AnnotationDraw::Kind::Triangles, first, 6, pc});
    }

    // ── Outline + tick marks + tick labels ──
    const uint32_t first = b.vertex_count();
    b.line(bar.x, bar.y, bar.x + bar.w, bar.y);
    b.line(bar.x + bar.w, bar.y, bar.x + bar.w, bar.y + bar.h);
    b.line(bar.x + bar.w, bar.y + bar.h, bar.x, bar.y + bar.h);
    b.line(bar.x, bar.y + bar.h, bar.x, bar.y);
    const uint32_t tick_col = pack_rgba(theme_color(tc.tick_label, theme_));
    const float    x        = bar.x + bar.w;
    for (const auto& tick : colorbar->ticks)
    {
        const float y = static_cast<float>(tick.y);
        b.line(x, y, x + colorbar_layout::TICK_LENGTH * ts, y);
        if (text_renderer_.is_initialized())
            text_renderer_.draw_text(
                tick.label,
                x + (colorbar_layout::TICK_LENGTH + colorbar_layout::LABEL_GAP) * ts,
                y,
                FontSize::Tick,
                tick_col,
                TextAlign::Left,
                TextVAlign::Middle,
                ts);
    }
    if (!colorbar->shared_label.empty() && text_renderer_.is_initialized())
        text_renderer_.draw_text(colorbar->shared_label,
                                 bar.x,
                                 bar.y - colorbar_layout::LABEL_GAP * ts,
                                 FontSize::Tick,
                                 tick_col,
                                 TextAlign::Left,
                                 TextVAlign::Bottom,
                                 ts);
    if (!axes.colorbar_label().empty() && text_renderer_.is_initialized())
    {
        float cx = 0.0f;
        float cy = 0.0f;
        colorbar_layout::label_center(bar, cx, cy, ts);
        constexpr float neg_90_deg = -1.5707963f;   // reads upwards, like a y label
        text_renderer_.draw_text_rotated(axes.colorbar_label(),
                                         cx,
                                         cy,
                                         neg_90_deg,
                                         FontSize::Label,
                                         pack_rgba(theme_color(tc.text_primary, theme_)),
                                         TextAlign::Center,
                                         TextVAlign::Middle,
                                         ts);
    }
    SeriesPushConstants pc{};
    set_color(pc, theme_color(tc.axis_line, theme_));
    pc.line_width = 1.0f;
    annotation_draws_.push_back({AnnotationDraw::Kind::Lines, first, b.vertex_count() - first, pc});
}

}   // namespace spectra
