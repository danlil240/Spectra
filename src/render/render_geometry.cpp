// render_geometry.cpp — Grid, border, tick marks, screen-space overlay, plot text.
// Split from renderer.cpp for focused module ownership.

#include "core/colorbar_layout.hpp"
#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>

#include "core/axes3d.hpp"
#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"
#include "core/figure_layout.hpp"
#include "core/image_colormap.hpp"
#include "core/label_layout.hpp"
#include "draw/axes3d_labels.hpp"
#include "draw/axes_frame.hpp"
#include "draw/axes_labels.hpp"
#include "draw/image_labels.hpp"
#include "draw/marked_ranges.hpp"
#include "text_fit.hpp"
#include "core/annotation_layout.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"
#include "render/pixel_scale.hpp"

namespace spectra
{

// Screen-space ortho projection (pixels, Y-down: 0=top, h=bottom) with identity
// view/model.  Vulkan clip space has Y-down (positive m[5]), WebGPU has Y-up.
static FrameUBO screen_space_ubo(float fw, float fh, bool clip_y_down)
{
    FrameUBO ubo{};   // Value-initializes all members to zero
    float    y_sign     = clip_y_down ? 1.0f : -1.0f;
    ubo.projection[0]   = 2.0f / fw;            // X: [0, fw] → [-1, +1]
    ubo.projection[5]   = y_sign * 2.0f / fh;   // Y: flip for WebGPU
    ubo.projection[10]  = -1.0f;
    ubo.projection[12]  = -1.0f;
    ubo.projection[13]  = y_sign * -1.0f;
    ubo.projection[15]  = 1.0f;
    ubo.view[0]         = 1.0f;
    ubo.view[5]         = 1.0f;
    ubo.view[10]        = 1.0f;
    ubo.view[15]        = 1.0f;
    ubo.model[0]        = 1.0f;
    ubo.model[5]        = 1.0f;
    ubo.model[10]       = 1.0f;
    ubo.model[15]       = 1.0f;
    ubo.viewport_width  = fw;
    ubo.viewport_height = fh;
    return ubo;
}

// Conditional sRGB-to-linear for themes with linearize_colors enabled.
static bool should_linearize_geom(const ui::PlotTheme& tm)
{
    return tm.linear_colors();
}

static float srgb_chan_to_linear_geom(float c)
{
    return (c <= 0.04045f) ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static void set_pc_color_geom(float dst[4], const ui::Color& src, const ui::PlotTheme& tm)
{
    if (should_linearize_geom(tm))
    {
        dst[0] = srgb_chan_to_linear_geom(src.r);
        dst[1] = srgb_chan_to_linear_geom(src.g);
        dst[2] = srgb_chan_to_linear_geom(src.b);
    }
    else
    {
        dst[0] = src.r;
        dst[1] = src.g;
        dst[2] = src.b;
    }
    dst[3] = src.a;
}

// `rgba` (alpha in the high byte) with its alpha times `opacity`.
static uint32_t faded(uint32_t rgba, float opacity)
{
    return (rgba & 0x00FFFFFFu)
           | (static_cast<uint32_t>(static_cast<float>(rgba >> 24) * opacity) << 24);
}

// Whether the parts of an axes that do not fade are drawn while its frame does.
static bool mostly_shown(float frame_opacity)
{
    return frame_opacity >= 0.5f;
}

// Font of a text inside the plot area: as the caller set it (<= 0: Label), times the
// text scale of its axes (AxesBase::text_scale()).
static TextRenderer::ScaledFont annotation_font(float font_size,
                                                float text_scale,
                                                bool  bold = false)
{
    TextRenderer::ScaledFont font = TextRenderer::scaled_font(font_size, bold);
    font.scale *= text_scale;
    return font;
}

void Renderer::render_plot_text(Figure& figure)
{
    annotation_text_start_.clear();
    if (!text_renderer_.is_initialized())
        return;

    const auto& colors = plot_colors();

    auto color_to_rgba = [this](const ui::Color& c) -> uint32_t
    {
        float cr = c.r;
        float cg = c.g;
        float cb = c.b;
        if (should_linearize_geom(theme_))
        {
            cr = srgb_chan_to_linear_geom(cr);
            cg = srgb_chan_to_linear_geom(cg);
            cb = srgb_chan_to_linear_geom(cb);
        }
        auto r = static_cast<uint8_t>(cr * 255);
        auto g = static_cast<uint8_t>(cg * 255);
        auto b = static_cast<uint8_t>(cb * 255);
        auto a = static_cast<uint8_t>(c.a * 255);
        return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8)
               | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
    };

    auto to_ui_color = [](const Color& c) { return ui::Color(c.r, c.g, c.b, c.a); };

    uint32_t tick_col  = color_to_rgba(colors.tick_label);
    uint32_t label_col = color_to_rgba(colors.text_secondary);
    uint32_t title_col = color_to_rgba(colors.text_primary);

    constexpr float tick_padding = 5.0f;

    // uint32_t fig_w = figure.width();
    uint32_t fig_h = figure.height();

    // Plot labels (title, axis labels, 3D title) are fitted by the rules shared with the
    // SVG exporter (core/label_layout): shrunk where allowed, then ellipsized.  Each
    // axes measures them at its own AxisStyle sizes (axes_label_measure below).
    const std::string_view label_ellipsis =
        text_renderer_.has_glyph(0x2026, FontSize::Label) ? LABEL_ELLIPSIS : "...";

    // ── Figure suptitle, centred above the subplot grid (rect from the layout) ──
    if (!figure.suptitle().empty())
    {
        // Scaled with the axes text (UI scale on screen), like the layout's band.
        const Rect& r   = figure.suptitle_rect();
        const float s   = SUPTITLE_SCALE * figure_text_scale(figure);
        const auto  ext = text_renderer_.measure_text(figure.suptitle(), FontSize::Title, s);
        if (r.w > 0.0f && r.y + ext.height >= 0.0f && r.y <= static_cast<float>(fig_h))
        {
            text_renderer_.draw_text(figure.suptitle(),
                                     r.x + r.w * 0.5f,
                                     r.y,
                                     FontSize::Title,
                                     title_col,
                                     TextAlign::Center,
                                     TextVAlign::Top,
                                     s);
        }
    }

    // ── 2D Axes: tick labels, axis labels, title ──
    // A twinx() twin follows its host, with its y axis text on the right.
    for (Axes* axes_ptr : axes_with_twins(figure))
    {
        auto&       axes    = *axes_ptr;
        const auto& vp      = axes.viewport();
        const bool  right_y = axes.is_twin();
        const float ts      = axes.text_scale();

        // Skip axes entirely outside the framebuffer (scrolled off-screen)
        if (vp.y + vp.h < 0.0f || vp.y > static_cast<float>(fig_h))
            continue;
        const float shown = frame_opacity(axes);
        if (!(shown > 0.0f))
            continue;

        const DataMap2D map = axes_data_map(axes);
        auto data_to_px_x   = [&map](double x) { return static_cast<float>(map.map_x(x)); };
        auto data_to_px_y   = [&map](double y) { return static_cast<float>(map.map_y(y)); };

        // AxisStyle font sizes / colours (unset → theme) and the axes' text
        // scale (UI scale on screen), shared with the layout and the SVG/PDF
        // exporter (core/axis_text_style).
        const auto&           as          = axes.axis_style();
        const AxisTextMetrics tm          = axis_text_metrics(axes);
        const float           tl          = tm.tick_length;
        const float           pad         = tm.px(tick_padding);
        const auto            tf          = TextRenderer::scaled_font(tm.tick_px);
        const uint32_t        ax_tick_col = faded(
            axis_color_is_set(as.tick_color) ? color_to_rgba(to_ui_color(as.tick_color)) : tick_col,
            shown);
        const uint32_t ax_label_col =
            faded(axis_color_is_set(as.label_color) ? color_to_rgba(to_ui_color(as.label_color))
                                                    : label_col,
                  shown);
        const uint32_t     ax_title_col       = faded(title_col, shown);
        const LabelWidthFn axes_label_measure = [&](const std::string& t, LabelFont f)
        {
            const auto sf = TextRenderer::scaled_font(tm.font_px(f));
            return text_renderer_.measure_text(t, sf.preset, sf.scale).width;
        };
        // The title is fitted at sizes no larger than its own (AxisTextMetrics::title_font_px).
        const LabelWidthFn title_measure = [&](const std::string& t, LabelFont f)
        {
            const auto sf = TextRenderer::scaled_font(tm.title_font_px(f), as.title_bold);
            return text_renderer_.measure_text(t, sf.preset, sf.scale).width;
        };

        // Tick labels and their shared offsets.
        const TickLabels tick_text =
            tick_labels(axes,
                        map,
                        axes_ticks(axes),
                        {[&](const std::string& t)
                         { return text_renderer_.measure_text(t, tf.preset, tf.scale).width; },
                         text_renderer_.measure_text("0", tf.preset, tf.scale).height});
        // Placed from the pixel its tick is drawn on (see append_line).
        const float px_scale = backend_.pixel_scale();
        for (const PlacedText& t : tick_text.texts)
            text_renderer_.draw_text(t.text,
                                     pixel_centre(t.x, px_scale),
                                     pixel_centre(t.y, px_scale),
                                     tf.preset,
                                     ax_tick_col,
                                     static_cast<TextAlign>(t.halign),
                                     static_cast<TextVAlign>(t.valign),
                                     tf.scale);

        // A fitted label's font: its tier's AxisStyle size times the fit's shrink factor.
        auto label_font = [&](const FittedLabel& fit)
        {
            auto sf = TextRenderer::scaled_font(tm.font_px(fit.font));
            sf.scale *= fit.scale;
            return sf;
        };

        // X axis label (ellipsized to the axes width left of the X offset)
        if (axes_shown(axes) && !axes.get_xlabel().empty())
        {
            const CenteredLabelSlot slot =
                centered_label_slot(vp.x, vp.w, 0.0f, tick_text.x_offset_reserve);
            const FittedLabel fit = fit_axes_xlabel(axes.get_xlabel(),
                                                    vp.w,
                                                    tick_text.x_offset_reserve,
                                                    axes_label_measure,
                                                    label_ellipsis);
            const auto        sf  = label_font(fit);
            const auto        ext = text_renderer_.measure_text(fit.text, sf.preset, sf.scale);
            float             cx  = centered_label_x(vp.x, vp.w, slot, ext.width);
            float             py  = tick_text.x_label_row;
            text_renderer_.draw_text(fit.text,
                                     cx,
                                     py,
                                     sf.preset,
                                     ax_label_col,
                                     TextAlign::Center,
                                     TextVAlign::Top,
                                     sf.scale);
            if (shown >= 1.0f)
                plot_label_regions_.push_back(
                    {Rect{cx - ext.width * 0.5f, py, ext.width, ext.height},
                     &axes,
                     PlotLabelKind::XLabel});
            if (fit.truncated)
            {
                truncated_text_regions_.push_back(
                    {Rect{cx - ext.width * 0.5f, py, ext.width, ext.height}, axes.get_xlabel()});
            }
        }

        // Y axis label (rotated -90°)
        if (axes_shown(axes) && !axes.get_ylabel().empty())
        {
            // Rotated: the label runs along the axes height, so fit it to that.
            const FittedLabel fit =
                fit_axes_ylabel(axes.get_ylabel(), vp.h, axes_label_measure, label_ellipsis);
            const auto  sf        = label_font(fit);
            const auto  label_ext = text_renderer_.measure_text(fit.text, sf.preset, sf.scale);
            const float label_gap = tm.px(6.0f);   // gap between widest tick label and axis label
            const float out =
                tl + pad + tick_text.y_labels_width + label_gap + label_ext.height * 0.5f;
            float           center_x   = right_y ? vp.x + vp.w + out : vp.x - out;
            float           center_y   = vp.y + vp.h * 0.5f;
            constexpr float neg_90_deg = -1.5707963f;   // -π/2
            text_renderer_.draw_text_rotated(fit.text,
                                             center_x,
                                             center_y,
                                             neg_90_deg,
                                             sf.preset,
                                             ax_label_col,
                                             TextAlign::Center,
                                             TextVAlign::Middle,
                                             sf.scale);
            if (shown >= 1.0f)
                plot_label_regions_.push_back({Rect{center_x - label_ext.height * 0.5f,
                                                    center_y - label_ext.width * 0.5f,
                                                    label_ext.height,
                                                    label_ext.width},
                                               &axes,
                                               PlotLabelKind::YLabel});
            if (fit.truncated)
            {
                truncated_text_regions_.push_back({Rect{center_x - label_ext.height * 0.5f,
                                                        center_y - label_ext.width * 0.5f,
                                                        label_ext.height,
                                                        label_ext.width},
                                                   axes.get_ylabel()});
            }
        }

        // Title
        if (!axes.get_title().empty())
        {
            // Long titles shrink smoothly to the label size, then get ellipsized, so they
            // never spill into neighbouring subplots or past the window edge.
            // The Y offset sits at the top-left on the title's row: fit beside it.
            const CenteredLabelSlot slot =
                centered_label_slot(vp.x, vp.w, tick_text.y_offset_reserve, 0.0f);
            const FittedLabel fit = fit_axes_title(axes.get_title(),
                                                   vp.w,
                                                   tick_text.y_offset_reserve,
                                                   title_measure,
                                                   label_ellipsis);
            auto sf = TextRenderer::scaled_font(tm.title_font_px(fit.font), as.title_bold);
            sf.scale *= fit.scale;
            auto  ext = text_renderer_.measure_text(fit.text, sf.preset, sf.scale);
            float cx  = centered_label_x(vp.x, vp.w, slot, ext.width);
            float py  = vp.y - ext.height - pad;
            // Only clamp if the title would go off the top of the figure.
            // The previous clamp (py < vp.y + 2) always fired and placed the
            // title inside the axes viewport where it competed with grid/series
            // rendering, contributing to flicker in split-view panes.
            if (py < 2.0f)
                py = 2.0f;
            text_renderer_.draw_text(fit.text,
                                     cx,
                                     py,
                                     sf.preset,
                                     ax_title_col,
                                     TextAlign::Center,
                                     TextVAlign::Top,
                                     sf.scale);
            if (shown >= 1.0f)
                plot_label_regions_.push_back(
                    {Rect{cx - ext.width * 0.5f, py, ext.width, ext.height},
                     &axes,
                     PlotLabelKind::Title});
            if (fit.truncated)
            {
                truncated_text_regions_.push_back(
                    {Rect{cx - ext.width * 0.5f, py, ext.width, ext.height}, axes.get_title()});
            }
        }

        // ── Heatmap cell values (ImageSeries::show_values), clipped to the plot area ──
        if (vp.w > 0.0f && vp.h > 0.0f)
        {
            bool              clipped = false;
            const TextMeasure font{
                [&](const std::string& t)
                { return text_renderer_.measure_text(t, FontSize::Tick, ts).width; },
                text_renderer_.measure_text("0", FontSize::Tick, ts).height};
            for (const auto& sp : axes.series())
            {
                const auto* img = dynamic_cast<const ImageSeries*>(sp.get());
                if (!img || !img->visible())
                    continue;
                const float cell_w = image_cell_px(img->x0(), img->x1(), img->cols(), data_to_px_x);
                const float cell_h = image_cell_px(img->y0(), img->y1(), img->rows(), data_to_px_y);
                if (!image_cell_labels_fit(*img, cell_w, cell_h, font))
                    continue;
                if (!clipped)
                {
                    text_renderer_.set_clip_rect(vp.x, vp.y, vp.x + vp.w, vp.y + vp.h);
                    clipped = true;
                }
                const auto lut  = image_colormap::build_lut(img->cmap(), img->levels());
                const auto vals = img->data();
                for (size_t r = 0; r < img->rows(); ++r)
                {
                    for (size_t c = 0; c < img->cols(); ++c)
                    {
                        const float v = vals[r * img->cols() + c];
                        if (!std::isfinite(v))
                            continue;
                        double cx = 0.0;
                        double cy = 0.0;
                        img->cell_center(c, r, cx, cy);
                        const float px = data_to_px_x(cx);
                        const float py = data_to_px_y(cy);
                        if (!(px >= vp.x && px <= vp.x + vp.w && py >= vp.y && py <= vp.y + vp.h))
                            continue;
                        const std::string text = std::format("{:.{}f}", v, img->value_decimals());
                        // Dark text on light cells, light text on dark cells.
                        const float t = image_colormap::normalized(v, img->vmin(), img->vmax());
                        const Color cc =
                            image_colormap::lut_color(lut,
                                                      image_colormap::lut_index(t, lut.size() / 4));
                        const float    lum   = 0.2126f * cc.r + 0.7152f * cc.g + 0.0722f * cc.b;
                        const uint32_t trgba = lum > 0.5f ? 0xFF1A1A1Au : 0xFFFFFFFFu;
                        text_renderer_.draw_text(text,
                                                 px,
                                                 py,
                                                 FontSize::Tick,
                                                 trgba,
                                                 TextAlign::Center,
                                                 TextVAlign::Middle,
                                                 ts);
                    }
                }
            }
            if (clipped)
                text_renderer_.clear_clip_rect();
        }

        // Texts at a place in the data end at the plot's edge.
        const bool shows_data = vp.w > 0.0f && vp.h > 0.0f;
        if (shows_data)
            text_renderer_.set_clip_rect(vp.x, vp.y, vp.x + vp.w, vp.y + vp.h);

        // ── Names of the marked ranges, readable on the data ──
        if (shows_data && !axes.marked_ranges().empty())
        {
            const auto measure = [&](const std::string& t)
            { return text_renderer_.measure_text(t, tf.preset, tf.scale); };
            const float halo = 2.0f * ts;
            for (const MarkedBand& band : marked_bands(
                     axes,
                     map,
                     {},
                     {[&](const std::string& t) { return measure(t).width; }, measure("0").height}))
            {
                if (band.name.text.empty())
                    continue;
                const auto draw = [&](float dx, float dy, uint32_t color)
                {
                    text_renderer_.draw_text(band.name.text,
                                             pixel_centre(band.name.x, px_scale) + dx,
                                             pixel_centre(band.name.y, px_scale) + dy,
                                             tf.preset,
                                             color,
                                             TextAlign::Left,
                                             TextVAlign::Top,
                                             tf.scale);
                };
                const uint32_t around = color_to_rgba(colors.bg_canvas);
                for (int k = 0; k < annotation_layout::HALO_COPIES; ++k)
                    draw(annotation_layout::HALO_DIR_X[k] * halo,
                         annotation_layout::HALO_DIR_Y[k] * halo,
                         around);
                draw(0.0f, 0.0f, ax_title_col);
            }
        }

        // ── ShapeSeries text annotations (data-space text labels) ──
        for (const auto& sp : axes.series())
        {
            auto* shape = dynamic_cast<const ShapeSeries*>(sp.get());
            if (!shows_data || !shape || !shape->visible() || shape->text_annotations().empty())
                continue;

            const auto& sc = shape->color();
            for (const auto& ann : shape->text_annotations())
            {
                float px = data_to_px_x(shape->x_offset() + ann.x);
                float py = data_to_px_y(shape->y_offset() + ann.y);
                if (!std::isfinite(px) || !std::isfinite(py))
                    continue;

                // Determine text color: use annotation color if set, else series color
                Color    tc        = (ann.text_color.a > 0.01f) ? ann.text_color : sc;
                auto     tr        = static_cast<uint8_t>(tc.r * 255);
                auto     tg        = static_cast<uint8_t>(tc.g * 255);
                auto     tb        = static_cast<uint8_t>(tc.b * 255);
                auto     ta        = static_cast<uint8_t>(tc.a * shape->opacity() * 255);
                uint32_t text_rgba = static_cast<uint32_t>(tr) | (static_cast<uint32_t>(tg) << 8)
                                     | (static_cast<uint32_t>(tb) << 16)
                                     | (static_cast<uint32_t>(ta) << 24);

                // Explicit sizes are drawn at exactly that pixel size; 0 = Label.
                const auto sf        = annotation_font(ann.font_size, ts);
                auto       ta_align  = static_cast<TextAlign>(std::clamp(ann.align, 0, 2));
                auto       ta_valign = static_cast<TextVAlign>(std::clamp(ann.valign, 0, 2));

                text_renderer_.draw_text(ann.content,
                                         px,
                                         py,
                                         sf.preset,
                                         text_rgba,
                                         ta_align,
                                         ta_valign,
                                         sf.scale);
            }
        }

        // ── Axes text annotations (Axes::text / Axes::annotate) ──
        if (!axes.annotations().empty() && shows_data)
        {
            const uint32_t default_rgba = color_to_rgba(colors.text_primary);
            for (const auto& ann : axes.annotations())
            {
                if (!ann || !ann->visible())
                    continue;
                annotation_text_start_[ann.get()] = text_renderer_.queued();
                if (ann->clip())
                    text_renderer_.set_clip_rect(vp.x, vp.y, vp.x + vp.w, vp.y + vp.h);
                else
                    text_renderer_.clear_clip_rect();
                if (ann->text().empty())
                    continue;
                float px = data_to_px_x(ann->x());
                float py = data_to_px_y(ann->y());
                if (!std::isfinite(px) || !std::isfinite(py))
                    continue;

                uint32_t rgba = default_rgba;
                if (ann->color())
                {
                    const Color& c = *ann->color();
                    rgba           = static_cast<uint32_t>(c.r * 255.0f)
                           | (static_cast<uint32_t>(c.g * 255.0f) << 8)
                           | (static_cast<uint32_t>(c.b * 255.0f) << 16)
                           | (static_cast<uint32_t>(c.a * 255.0f) << 24);
                }
                // Drawn at exactly font_size() pixels (a baked preset scaled), not
                // snapped to the nearest preset; 0 keeps the Label preset.
                const auto sf     = annotation_font(ann->font_size(), ts, ann->bold());
                const auto halign = static_cast<TextAlign>(ann->halign());
                const auto valign = static_cast<TextVAlign>(ann->valign());
                // Rotation is counter-clockwise; the text renderer turns clockwise.
                const float angle = -ann->rotation() * 3.14159265358979f / 180.0f;
                auto        draw  = [&](float x, float y, uint32_t c)
                {
                    if (ann->rotation() == 0.0f)
                        text_renderer_
                            .draw_text(ann->text(), x, y, sf.preset, c, halign, valign, sf.scale);
                    else
                        text_renderer_.draw_text_rotated(ann->text(),
                                                         x,
                                                         y,
                                                         angle,
                                                         sf.preset,
                                                         c,
                                                         halign,
                                                         valign,
                                                         sf.scale);
                };
                // Halo: copies of the text in the halo colour around it, under the text.
                if (ann->halo() && ann->halo_width() > 0.0f)
                {
                    uint32_t halo_rgba = color_to_rgba(colors.bg_canvas);
                    if (const auto& hc = ann->halo_color())
                        halo_rgba = static_cast<uint32_t>(hc->r * 255.0f)
                                    | (static_cast<uint32_t>(hc->g * 255.0f) << 8)
                                    | (static_cast<uint32_t>(hc->b * 255.0f) << 16)
                                    | (static_cast<uint32_t>(hc->a * 255.0f) << 24);
                    const float halo = ann->halo_width() * ts;
                    for (int k = 0; k < annotation_layout::HALO_COPIES; ++k)
                        draw(px + annotation_layout::HALO_DIR_X[k] * halo,
                             py + annotation_layout::HALO_DIR_Y[k] * halo,
                             halo_rgba);
                }
                draw(px, py, rgba);
            }
        }
        text_renderer_.clear_clip_rect();
    }

    // ── 3D Axes: billboarded tick labels, axis labels, title ──
    for (auto& axes_ptr : figure.all_axes())
    {
        if (!axes_ptr)
            continue;
        auto* axes3d = dynamic_cast<Axes3D*>(axes_ptr.get());
        if (!axes3d)
            continue;

        // AxisStyle sizes / tick colour and the UI text scale, as for 2D axes.
        const AxisTextMetrics tm3   = axis_text_metrics(*axes3d);
        const auto            tf3   = TextRenderer::scaled_font(tm3.tick_px);
        const auto            lf3   = TextRenderer::scaled_font(tm3.label_px);
        const float           shown = frame_opacity(*axes3d);
        if (!(shown > 0.0f))
            continue;
        const uint32_t tick_col3 =
            faded(axis_color_is_set(axes3d->axis_style().tick_color)
                      ? color_to_rgba(to_ui_color(axes3d->axis_style().tick_color))
                      : tick_col,
                  shown);
        auto measure = [&](const std::string& t, const TextRenderer::ScaledFont& f) -> TextSize
        {
            const auto ext = text_renderer_.measure_text(t, f.preset, f.scale);
            return {ext.width, ext.height};
        };
        const auto title_font3 = [&](LabelFont f) {
            return TextRenderer::scaled_font(tm3.title_font_px(f), axes3d->axis_style().title_bold);
        };
        const Axes3DView view = axes3d_view(*axes3d);
        // Labels may use the margins of this subplot's cell, like 2D tick labels.
        const Rect         cell = axes3d_cell_rect(view.viewport,
                                           figure.style(),
                                           static_cast<float>(figure.width()),
                                           static_cast<float>(figure.height()),
                                           tm3.scale);
        const Axes3DLabels text = axes3d_labels(
            *axes3d,
            view,
            axes3d_ticks(*axes3d),
            cell,
            {[&](const std::string& t) { return measure(t, tf3); },
             [&](const std::string& t) { return measure(t, lf3); },
             [&](const std::string& t, LabelFont f) { return measure(t, title_font3(f)); },
             label_ellipsis});

        // Tick and arrow labels are covered by what is in front of them.
        auto draw_depth =
            [&](const PlacedText3D& t, const TextRenderer::ScaledFont& f, uint32_t color)
        {
            text_renderer_.draw_text_depth(t.text,
                                           t.x,
                                           t.y,
                                           t.depth,
                                           f.preset,
                                           color,
                                           static_cast<TextAlign>(t.halign),
                                           static_cast<TextVAlign>(t.valign),
                                           f.scale);
        };
        const auto axis_color = [](const Color& c)
        {
            auto byte = [](float v) { return static_cast<uint32_t>(v * 255.0f + 0.5f); };
            return byte(c.r) | byte(c.g) << 8 | byte(c.b) << 16 | byte(c.a) << 24;
        };
        for (const auto& t : text.ticks)
            draw_depth(t, tf3, t.color ? faded(axis_color(*t.color), shown) : tick_col3);
        for (const auto& t : text.arrows)
            draw_depth(t, lf3, faded(axis_color(t.color), shown));

        if (!text.title.text.empty())
        {
            const auto sf = title_font3(text.title.font);
            text_renderer_.draw_text(text.title.text,
                                     text.title_rect.x + text.title_rect.w * 0.5f,
                                     text.title_rect.y,
                                     sf.preset,
                                     faded(title_col, shown),
                                     TextAlign::Center,
                                     TextVAlign::Top,
                                     sf.scale * text.title.scale);
            if (text.title.truncated)
                truncated_text_regions_.push_back({text.title_rect, axes3d->get_title()});
        }
    }
}

void Renderer::bind_screen_space_ubo(float fw, float fh)
{
    // Screen coordinates are Y-down (0=top, h=bottom).
    FrameUBO ubo    = screen_space_ubo(fw, fh, backend_.clip_y_down());
    ubo.pixel_scale = backend_.pixel_scale();
    backend_.set_viewport(0, 0, fw, fh);
    backend_.set_scissor(0, 0, static_cast<uint32_t>(fw), static_cast<uint32_t>(fh));
    backend_.upload_buffer(frame_ubo_buffer_, &ubo, sizeof(FrameUBO));
    backend_.bind_buffer(frame_ubo_buffer_, 0);
}

Rect Renderer::figure_background_region(const Figure& figure)
{
    const auto  fw    = static_cast<float>(figure.width());
    const auto  fh    = static_cast<float>(figure.height());
    const auto& style = figure.style();

    // The page the layout used; its margins can be wider than the figure's own.
    if (const Rect& page = figure.layout_area(); page.w > 0.0f && page.h > 0.0f)
    {
        const float x = std::clamp(page.x, 0.0f, fw);
        const float y = std::clamp(page.y, 0.0f, fh);
        return Rect{x,
                    y,
                    std::clamp(page.x + page.w, x, fw) - x,
                    std::clamp(page.y + page.h, y, fh) - y};
    }

    // Placed without a layout: the axes and the margins around them.
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float scale = 1.0f;   // margins are scaled with the axes text (UI scale)
    bool  any   = false;
    auto  add   = [&](const auto& axes_list)
    {
        for (const auto& ax : axes_list)
        {
            if (!ax)
                continue;
            scale            = std::max(scale, ax->text_scale());
            const Rect& plot = ax->viewport();
            if (!(plot.w > 0.0f) || !(plot.h > 0.0f))
                continue;
            // The axes' whole layout cell: the plot area plus the strips
            // carved out of it for a colorbar and an outside legend.  Without
            // them the legend / colorbar would sit on the theme canvas next to
            // an overridden (e.g. white "paper") plot background.
            Rect vp = plot;
            if (colorbar_layout::wants_colorbar(*ax))
                vp.w += std::min(colorbar_layout::RESERVED_WIDTH * ax->text_scale(),
                                 plot.w * colorbar_layout::MAX_RESERVED_FRACTION
                                     / (1.0f - colorbar_layout::MAX_RESERVED_FRACTION));
            if (const Rect& lg = ax->outside_legend_area(); lg.w > 0.0f && lg.h > 0.0f)
                vp.w = std::max(vp.x + vp.w, lg.x + lg.w) - vp.x;
            if (!any)
            {
                x0  = vp.x;
                y0  = vp.y;
                x1  = vp.x + vp.w;
                y1  = vp.y + vp.h;
                any = true;
                continue;
            }
            x0 = std::min(x0, vp.x);
            y0 = std::min(y0, vp.y);
            x1 = std::max(x1, vp.x + vp.w);
            y1 = std::max(y1, vp.y + vp.h);
        }
    };
    add(figure.axes());
    add(figure.all_axes());
    if (!any)
        return Rect{0.0f, 0.0f, fw, fh};

    y0 -= style.margin_top * scale;
    if (figure.suptitle_rect().h > 0.0f)
        y0 = std::min(y0, figure.suptitle_rect().y);
    x0 = std::clamp(x0 - style.margin_left * scale, 0.0f, fw);
    y0 = std::clamp(y0, 0.0f, fh);
    x1 = std::clamp(x1 + style.margin_right * scale, 0.0f, fw);
    y1 = std::clamp(y1 + style.margin_bottom * scale, 0.0f, fh);
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

void Renderer::render_figure_background(Figure& figure)
{
    const auto& style = figure.style();
    if (!style.background_override || !overlay_pipeline_ || transparent_background_)
        return;

    const Rect r = figure_background_region(figure);
    if (!(r.w >= 1.0f) || !(r.h >= 1.0f))
        return;

    const auto fw = static_cast<float>(figure.width());
    const auto fh = static_cast<float>(figure.height());

    const float verts[12] = {r.x,
                             r.y,
                             r.x + r.w,
                             r.y,
                             r.x + r.w,
                             r.y + r.h,
                             r.x,
                             r.y,
                             r.x + r.w,
                             r.y + r.h,
                             r.x,
                             r.y + r.h};

    // Per-figure, per-slot buffer: split-view figures share one command buffer
    // and the previous in-flight frame may still read the other slot.
    const uint32_t slot    = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    FigureGpuData& fig_gpu = figure_gpu_data_[&figure];
    if (!fig_gpu.background_buffer[slot])
        fig_gpu.background_buffer[slot] =
            backend_.create_buffer(BufferUsage::Vertex, sizeof(verts));
    backend_.upload_buffer(fig_gpu.background_buffer[slot], verts, sizeof(verts));

    FrameUBO ubo = screen_space_ubo(fw, fh, backend_.clip_y_down());
    backend_.upload_buffer(frame_ubo_buffer_, &ubo, sizeof(FrameUBO));
    backend_.bind_buffer(frame_ubo_buffer_, 0);

    backend_.bind_pipeline(overlay_pipeline_);
    // Same colour space as the theme canvas clear, so an override equal to the
    // theme colour is indistinguishable from "auto" (with or without the
    // colour vision deficiency preview, which both go through).
    const Color         bg = series_view_color(style.background);
    SeriesPushConstants pc{};
    pc.color[0] = bg.r;
    pc.color[1] = bg.g;
    pc.color[2] = bg.b;
    pc.color[3] = bg.a;
    backend_.push_constants(pc);
    backend_.bind_buffer(fig_gpu.background_buffer[slot], 0);
    backend_.draw(6);
}

// Each on the centre of a row or column of pixels, which is where the tick
// labels are placed too: they all move together, a pixel at a time.
static void append_line(std::vector<float>& out,
                        float               x0,
                        float               y0,
                        float               x1,
                        float               y1,
                        float               scale)
{
    if (x0 == x1)
        x0 = x1 = pixel_centre(x0, scale);
    if (y0 == y1)
        y0 = y1 = pixel_centre(y0, scale);
    out.insert(out.end(), {x0, y0, x1, y1});
}

static void append_lines(std::vector<float>& out, const std::vector<FrameLine>& lines, float scale)
{
    out.reserve(out.size() + lines.size() * 4);
    for (const FrameLine& l : lines)
        append_line(out,
                    static_cast<float>(l.x0),
                    static_cast<float>(l.y0),
                    static_cast<float>(l.x1),
                    static_cast<float>(l.y1),
                    scale);
}

void Renderer::render_marked_ranges(Figure& figure)
{
    const float    fw     = static_cast<float>(figure.width());
    const float    fh     = static_cast<float>(figure.height());
    const uint32_t slot   = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    const auto&    accent = plot_colors().accent;
    bool           bound  = false;
    for (const auto& axes : figure.axes())
    {
        if (!axes || axes->marked_ranges().empty() || !stat_fill_pipeline_
            || !mostly_shown(frame_opacity(*axes)))
            continue;
        const Rect& vp = axes->viewport();
        const float x0 = std::max(0.0f, vp.x), x1 = std::min(fw, vp.x + vp.w);
        const float y0 = std::max(0.0f, vp.y), y1 = std::min(fh, vp.y + vp.h);
        if (!(x1 > x0) || !(y1 > y0))
            continue;
        const Color usual{accent.r, accent.g, accent.b, accent.a};
        const auto  bands = marked_bands(*axes, axes_data_map(*axes), usual, {});
        if (bands.empty())
            continue;

        // For each band its area, then the lines at its ends: vertices x, y, alpha.
        grid_scratch_.clear();
        const auto quad = [&](float left, float right)
        {
            const float top = vp.y, bottom = vp.y + vp.h;
            for (const auto& [x, y] : {std::pair{left, top},
                                       std::pair{right, top},
                                       std::pair{right, bottom},
                                       std::pair{left, top},
                                       std::pair{right, bottom},
                                       std::pair{left, bottom}})
                grid_scratch_.insert(grid_scratch_.end(), {x, y, 1.0f});
        };
        const float px   = 1.0f / backend_.pixel_scale();
        const float half = 0.5f * std::max(px, std::round(axes->text_scale() / px) * px);
        for (const MarkedBand& band : bands)
        {
            quad(band.x0, band.x1);
            for (const float at : {band.x0, band.x1})
            {
                const float x = pixel_centre(at, backend_.pixel_scale());
                quad(x - half, x + half);
            }
        }
        const size_t bytes = grid_scratch_.size() * sizeof(float);
        watch_axes(*axes);
        auto& gpu = axes_gpu_data_[axes.get()];
        if (!gpu.marked_buffer[slot] || gpu.marked_capacity[slot] < bytes)
        {
            if (gpu.marked_buffer[slot])
                backend_.destroy_buffer(gpu.marked_buffer[slot]);
            gpu.marked_buffer[slot]   = backend_.create_buffer(BufferUsage::Vertex, bytes * 2);
            gpu.marked_capacity[slot] = bytes * 2;
        }
        backend_.upload_buffer(gpu.marked_buffer[slot], grid_scratch_.data(), bytes);

        if (!std::exchange(bound, true))
            bind_screen_space_ubo(fw, fh);
        const PixelRect clip = covering_pixels(x0, y0, x1, y1);
        backend_.set_scissor(clip.x, clip.y, clip.w, clip.h);
        backend_.bind_pipeline(stat_fill_pipeline_);
        backend_.bind_buffer(gpu.marked_buffer[slot], 0);
        for (uint32_t i = 0; i < bands.size(); ++i)
        {
            const MarkedBand&   band  = bands[i];
            const Color         shown = axes->marked_ranges()[band.index].color
                                            ? series_view_color(band.color)
                                            : band.color;
            SeriesPushConstants pc{};
            set_pc_color_geom(pc.color, ui::Color(shown.r, shown.g, shown.b, shown.a), theme_);
            pc.line_width     = 1.0f;
            const float alpha = pc.color[3];
            pc.color[3]       = alpha * MarkedBand::FILL_OPACITY;
            backend_.push_constants(pc);
            backend_.draw(6, i * 18);
            pc.color[3] = alpha * MarkedBand::EDGE_OPACITY;
            backend_.push_constants(pc);
            if (band.starts)
                backend_.draw(6, i * 18 + 6);
            if (band.ends && band.x1 > band.x0)
                backend_.draw(6, i * 18 + 12);
        }
    }
    if (bound)
        backend_.set_scissor(0, 0, figure.width(), figure.height());
}

// 2D grid lines of every axes in screen space, scissored to each viewport.
// Drawn after the figure background and before any series so plotted data
// (opaque bars, heatmaps, fills, plugin series) always covers the grid
// instead of the grid being stroked on top of it.
void Renderer::render_grid_2d(Figure& figure)
{
    const float    fw     = static_cast<float>(figure.width());
    const float    fh     = static_cast<float>(figure.height());
    const uint32_t slot   = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    const auto&    colors = plot_colors();

    bind_screen_space_ubo(fw, fh);

    // ── Draw 2D grid lines per-axes (screen-space, scissored to viewport) ──
    // Rendered in screen-space to avoid the same GPU buffer race that
    // affected the border (shared host-visible buffers overwritten while
    // previous flight frames still reference them during fast zoom).
    for (auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr)
            continue;
        auto* axes2d = dynamic_cast<Axes*>(axes_ptr.get());
        if (!axes2d || !axes2d->grid_enabled())
            continue;
        const float opacity = frame_opacity(*axes2d);
        if (!(opacity > 0.0f))
            continue;

        const auto& vp = axes2d->viewport();

        // Skip axes entirely outside the framebuffer (scrolled off-screen) and
        // compute a scissor clamped to framebuffer bounds: Vulkan requires
        // non-negative scissor offsets (VUID-vkCmdSetScissor-x-00595).
        if (vp.x + vp.w <= 0.0f || vp.y + vp.h <= 0.0f || vp.x >= fw || vp.y >= fh)
            continue;
        const float sc_x0 = std::max(0.0f, vp.x);
        const float sc_y0 = std::max(0.0f, vp.y);
        const float sc_x1 = std::min(fw, vp.x + vp.w);
        const float sc_y1 = std::min(fh, vp.y + vp.h);
        if (!(sc_x1 > sc_x0) || !(sc_y1 > sc_y0))
            continue;

        const GridLines grid = grid_lines(*axes2d, axes_data_map(*axes2d), axes_ticks(*axes2d));
        if (grid.major.empty() && grid.minor.empty())
            continue;
        const auto& as = axes2d->axis_style();
        watch_axes(*axes2d);
        auto& gpu = axes_gpu_data_[axes2d];

        // Scissor to axes viewport so grid lines don't bleed outside
        const PixelRect clip = covering_pixels(sc_x0, sc_y0, sc_x1, sc_y1);
        backend_.set_scissor(clip.x, clip.y, clip.w, clip.h);
        backend_.bind_pipeline(grid_pipeline_);

        auto draw_lines = [&](const std::vector<FrameLine>& lines,
                              BufferHandle&                 buffer,
                              size_t&                       capacity,
                              const Color&                  color,
                              float                         width)
        {
            if (lines.empty())
                return;
            grid_scratch_.clear();
            append_lines(grid_scratch_, lines, backend_.pixel_scale());
            const size_t bytes = grid_scratch_.size() * sizeof(float);
            if (!buffer || capacity < bytes)
            {
                if (buffer)
                    backend_.destroy_buffer(buffer);
                buffer   = backend_.create_buffer(BufferUsage::Vertex, bytes * 2);
                capacity = bytes * 2;
            }
            backend_.upload_buffer(buffer, grid_scratch_.data(), bytes);

            SeriesPushConstants pc{};
            pc.color[0]   = color.r;
            pc.color[1]   = color.g;
            pc.color[2]   = color.b;
            pc.color[3]   = color.a * opacity;
            pc.line_width = width;
            backend_.push_constants(pc);
            backend_.set_line_width(std::max(1.0f, width) * stroke_scale_);
            backend_.bind_buffer(buffer, 0);
            backend_.draw(static_cast<uint32_t>(lines.size() * 2));
            backend_.set_line_width(stroke_scale_);
        };
        auto to_color = [](const ui::Color& c) { return Color{c.r, c.g, c.b, c.a}; };
        draw_lines(grid.major,
                   gpu.grid_buffer[slot],
                   gpu.grid_capacity[slot],
                   as.grid_color.a > 0.0f ? as.grid_color : to_color(colors.grid_major),
                   as.grid_width);
        draw_lines(grid.minor,
                   gpu.minor_grid_buffer[slot],
                   gpu.minor_grid_capacity[slot],
                   to_color(colors.grid_minor),
                   std::max(1.0f, as.grid_width * 0.5f));
    }

    // Restore the full-figure scissor for the series that follow.
    backend_.set_scissor(0, 0, figure.width(), figure.height());
}

void Renderer::render_plot_geometry(Figure& figure)
{
    uint32_t fig_w = figure.width();
    uint32_t fig_h = figure.height();
    auto     fw    = static_cast<float>(fig_w);
    auto     fh    = static_cast<float>(fig_h);

    // Select the buffer slot for this frame so that the previous in-flight
    // frame's GPU commands still read from the other slot while we write this one.
    const uint32_t slot = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;

    const auto& colors = plot_colors();

    overlay_line_scratch_.clear();
    // The lines of axes with the same opacity are one draw.
    struct Lines
    {
        float    opacity = 1.0f;
        uint32_t end     = 0;   // vertices
    };
    std::vector<Lines> line_draws;

    // ── 2D Axes: border and tick mark lines ──
    // A twinx() twin draws only its y tick marks, on the right edge (plus that
    // edge when its host is despined).
    for (Axes* axes_ptr : axes_with_twins(figure))
    {
        const auto& axes = *axes_ptr;
        const auto& vp   = axes.viewport();

        // Skip axes entirely outside the framebuffer (scrolled off-screen)
        if (vp.y + vp.h < 0.0f || vp.y > fh)
            continue;
        const float opacity = frame_opacity(axes);
        if (!(opacity > 0.0f))
            continue;

        // Screen-space lines: a data-space border vertex buffer shared across
        // in-flight frames was misaligned during fast zoom.
        const AxesFrame frame    = axes_frame(axes, axes_data_map(axes), axes_ticks(axes));
        const float     x0       = vp.x;
        const float     y0       = vp.y;
        const float     x1       = vp.x + vp.w;
        const float     y1       = vp.y + vp.h;
        const float     px_scale = backend_.pixel_scale();
        auto            line     = [this, px_scale](float ax, float ay, float bx, float by)
        { append_line(overlay_line_scratch_, ax, ay, bx, by, px_scale); };
        if (frame.right_edge)
            line(x1, y0, x1, y1);
        if (frame.border != BorderKind::None)
        {
            line(x0, y1, x1, y1);
            if (frame.border == BorderKind::Box)
                line(x0, y0, x1, y0);
            line(x0, y0, x0, y1);
            if (frame.border == BorderKind::Box)
                line(x1, y0, x1, y1);
        }
        append_lines(overlay_line_scratch_, frame.ticks, px_scale);
        if (line_draws.empty() || line_draws.back().opacity != opacity)
            line_draws.push_back({opacity, 0});
        line_draws.back().end = static_cast<uint32_t>(overlay_line_scratch_.size() / 2);
    }

    // NOTE: 3D axis arrows are now rendered by render_arrows() inside render_axes()
    // with depth testing, so they are properly occluded by 3D geometry.

    // ── Set up screen-space ortho projection in UBO ──
    bind_screen_space_ubo(fw, fh);

    // ── Text-annotation arrows (screen-space triangles, scissored to the plot area) ──
    {
        for (Axes* axes_ptr : axes_with_twins(figure))
            if (mostly_shown(frame_opacity(*axes_ptr)))
                render_annotation_arrows(*axes_ptr, slot, fw, fh);
    }

    // Restore full-figure scissor for border + tick overlay
    backend_.set_scissor(0, 0, fig_w, fig_h);

    // ── Draw 2D border + tick mark lines ──
    // Use a per-figure buffer so that split-view figures each have independent
    // GPU storage.  A single shared buffer is unsafe: all figures render inside
    // ONE render pass / command buffer, so figure N's upload overwrites the
    // data that figure N-1's draw command already recorded a reference to.
    auto line_vert_count = static_cast<uint32_t>(overlay_line_scratch_.size() / 2);
    if (line_vert_count > 0)
    {
        size_t         line_bytes = overlay_line_scratch_.size() * sizeof(float);
        FigureGpuData& fig_gpu    = figure_gpu_data_[&figure];
        if (!fig_gpu.overlay_line_buffer[slot] || fig_gpu.overlay_line_capacity[slot] < line_bytes)
        {
            if (fig_gpu.overlay_line_buffer[slot])
                backend_.destroy_buffer(fig_gpu.overlay_line_buffer[slot]);
            fig_gpu.overlay_line_buffer[slot] =
                backend_.create_buffer(BufferUsage::Vertex, line_bytes * 2);
            fig_gpu.overlay_line_capacity[slot] = line_bytes * 2;
        }
        backend_.upload_buffer(fig_gpu.overlay_line_buffer[slot],
                               overlay_line_scratch_.data(),
                               line_bytes);

        backend_.bind_pipeline(grid_pipeline_);

        backend_.bind_buffer(fig_gpu.overlay_line_buffer[slot], 0);
        uint32_t first = 0;
        for (const Lines& lines : line_draws)
        {
            SeriesPushConstants pc{};
            set_pc_color_geom(pc.color, colors.axis_line, theme_);
            pc.color[3] *= lines.opacity;
            pc.line_width = 1.0f;
            backend_.push_constants(pc);
            if (lines.end > first)
                backend_.draw(lines.end - first, first);
            first = lines.end;
        }
    }
}

// Append a convex polygon (screen px, `n` xy pairs) as {x, y, alpha} triangles
// for the stat_fill pipeline: an opaque fan plus a fringe of `fringe` px fading to
// zero alpha, which anti-aliases the edges without MSAA.
static void append_aa_convex_polygon(std::vector<float>& out, const float* pts, int n, float fringe)
{
    constexpr int max_n = 8;
    if (n < 3 || n > max_n)
        return;

    float area2 = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        int j = (i + 1) % n;
        area2 += pts[2 * i] * pts[2 * j + 1] - pts[2 * j] * pts[2 * i + 1];
    }
    if (std::fabs(area2) < 1e-6f)
        return;
    const float orient = area2 > 0.0f ? 1.0f : -1.0f;

    // Outward edge normals, then mitred outer vertices.
    float enx[max_n];
    float eny[max_n];
    for (int i = 0; i < n; ++i)
    {
        int   j   = (i + 1) % n;
        float dx  = pts[2 * j] - pts[2 * i];
        float dy  = pts[2 * j + 1] - pts[2 * i + 1];
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-6f)
            len = 1.0f;
        enx[i] = orient * dy / len;
        eny[i] = -orient * dx / len;
    }
    float ox[max_n];
    float oy[max_n];
    for (int i = 0; i < n; ++i)
    {
        int   p     = (i + n - 1) % n;
        float mx    = enx[p] + enx[i];
        float my    = eny[p] + eny[i];
        float denom = std::max(0.25f, 1.0f + enx[p] * enx[i] + eny[p] * eny[i]);
        ox[i]       = pts[2 * i] + mx / denom * fringe;
        oy[i]       = pts[2 * i + 1] + my / denom * fringe;
    }

    auto push = [&out](float x, float y, float a)
    {
        out.push_back(x);
        out.push_back(y);
        out.push_back(a);
    };
    for (int i = 1; i + 1 < n; ++i)
    {
        push(pts[0], pts[1], 1.0f);
        push(pts[2 * i], pts[2 * i + 1], 1.0f);
        push(pts[2 * (i + 1)], pts[2 * (i + 1) + 1], 1.0f);
    }
    for (int i = 0; i < n; ++i)
    {
        int j = (i + 1) % n;
        push(pts[2 * i], pts[2 * i + 1], 1.0f);
        push(pts[2 * j], pts[2 * j + 1], 1.0f);
        push(ox[j], oy[j], 0.0f);
        push(pts[2 * i], pts[2 * i + 1], 1.0f);
        push(ox[j], oy[j], 0.0f);
        push(ox[i], oy[i], 0.0f);
    }
}

void Renderer::render_annotation_arrows(Axes& axes, uint32_t slot, float fw, float fh)
{
    const auto& vp = axes.viewport();
    if (axes.annotations().empty() || vp.x + vp.w <= 0.0f || vp.y + vp.h <= 0.0f || vp.x >= fw
        || vp.y >= fh)
        return;

    const DataMap2D map          = axes_data_map(axes);
    auto            data_to_px_x = [&map](double x) { return static_cast<float>(map.map_x(x)); };
    auto            data_to_px_y = [&map](double y) { return static_cast<float>(map.map_y(y)); };

    // At text scale 1 a line is a 1 px core + 1 px anti-aliased fringe; the fringe is a
    // good part of its width, so it grows too.
    const float ts           = axes.text_scale();
    const float shaft_half_w = 0.5f * ts;

    annotation_tri_scratch_.clear();
    annotation_arrow_draws_.clear();
    const auto& colors = plot_colors();
    auto        rgba_of =
        [&](const std::optional<Color>& c, const ui::Color& theme_c, float theme_a, float out[4])
    {
        if (c)
        {
            out[0] = c->r;
            out[1] = c->g;
            out[2] = c->b;
            out[3] = c->a;
        }
        else
        {
            set_pc_color_geom(out, theme_c, theme_);
            out[3] = theme_a;
        }
    };
    size_t text_before = 0;
    bool   clipped     = true;
    auto   push_draw   = [&](uint32_t first, const float color[4])
    {
        AnnotationArrowDraw d{};
        d.text_before = text_before;
        d.clipped     = clipped;
        d.first       = first;
        d.count       = static_cast<uint32_t>(annotation_tri_scratch_.size() / 3) - first;
        std::copy(color, color + 4, d.color);
        if (d.count > 0)
            annotation_arrow_draws_.push_back(d);
    };

    for (const auto& ann : axes.annotations())
    {
        if (!ann || !ann->visible() || (!ann->has_arrow() && !ann->bbox()))
            continue;

        const float ax = data_to_px_x(ann->x());
        const float ay = data_to_px_y(ann->y());
        if (!std::isfinite(ax) || !std::isfinite(ay))
            continue;
        const auto start = annotation_text_start_.find(ann.get());
        text_before      = start != annotation_text_start_.end() ? start->second : 0;
        clipped          = ann->clip();

        float w = 0.0f;
        float h = 0.0f;
        if (text_renderer_.is_initialized() && !ann->text().empty())
        {
            const auto sf  = annotation_font(ann->font_size(), ts, ann->bold());
            auto       ext = text_renderer_.measure_text(ann->text(), sf.preset, sf.scale);
            w              = ext.width;
            h              = ext.height;
        }

        // Background box (and its border) behind the text.
        if (ann->bbox() && !ann->text().empty())
        {
            const auto& bb  = *ann->bbox();
            const auto  box = annotation_layout::padded(
                annotation_layout::text_box(ax, ay, w, h, ann->halign(), ann->valign()),
                bb.pad * ts);
            const auto  q      = annotation_layout::rotate_box(box, ax, ay, ann->rotation());
            const float quad[] = {q.x[0], q.y[0], q.x[1], q.y[1], q.x[2], q.y[2], q.x[3], q.y[3]};
            float       fill[4];
            rgba_of(bb.fill, colors.bg_canvas, 0.9f, fill);
            auto first = static_cast<uint32_t>(annotation_tri_scratch_.size() / 3);
            append_aa_convex_polygon(annotation_tri_scratch_, quad, 4, ts);
            push_draw(first, fill);

            if (bb.edge_width > 0.0f)
            {
                float edge[4];
                rgba_of(bb.edge, colors.axis_line, 0.5f, edge);
                first = static_cast<uint32_t>(annotation_tri_scratch_.size() / 3);
                // Each side as a thin quad centred on the box edge.
                for (int i = 0; i < 4; ++i)
                {
                    const int   j   = (i + 1) % 4;
                    const float dx  = q.x[j] - q.x[i];
                    const float dy  = q.y[j] - q.y[i];
                    const float len = std::sqrt(dx * dx + dy * dy);
                    if (!(len > 0.0f))
                        continue;
                    // Like the arrow shaft: half width plus the AA fringe added by
                    // append_aa_convex_polygon.
                    const float hw     = bb.edge_width * 0.5f * ts;
                    const float nx     = -dy / len * hw;
                    const float ny     = dx / len * hw;
                    const float side[] = {q.x[i] + nx,
                                          q.y[i] + ny,
                                          q.x[j] + nx,
                                          q.y[j] + ny,
                                          q.x[j] - nx,
                                          q.y[j] - ny,
                                          q.x[i] - nx,
                                          q.y[i] - ny};
                    append_aa_convex_polygon(annotation_tri_scratch_, side, 4, ts);
                }
                push_draw(first, edge);
            }
        }

        if (!ann->has_arrow())
            continue;
        const float tx = data_to_px_x(ann->arrow_x());
        const float ty = data_to_px_y(ann->arrow_y());
        if (!std::isfinite(tx) || !std::isfinite(ty))
            continue;

        const auto               box = annotation_layout::annotation_extent(*ann, ax, ay, w, h, ts);
        annotation_layout::Arrow g;
        if (!annotation_layout::arrow_geometry(box, tx, ty, g, ts))
            continue;

        const auto  first   = static_cast<uint32_t>(annotation_tri_scratch_.size() / 3);
        const float hw      = shaft_half_w;
        const float shaft[] = {g.sx + g.nx * hw,
                               g.sy + g.ny * hw,
                               g.ex + g.nx * hw,
                               g.ey + g.ny * hw,
                               g.ex - g.nx * hw,
                               g.ey - g.ny * hw,
                               g.sx - g.nx * hw,
                               g.sy - g.ny * hw};
        const float head[]  = {g.tx, g.ty, g.lx, g.ly, g.rx, g.ry};
        append_aa_convex_polygon(annotation_tri_scratch_, shaft, 4, ts);
        append_aa_convex_polygon(annotation_tri_scratch_, head, 3, ts);

        float col[4];
        rgba_of(ann->color(), colors.text_primary, colors.text_primary.a, col);
        push_draw(first, col);
    }
    if (annotation_arrow_draws_.empty())
        return;

    if (!stat_fill_pipeline_)
        return;
    const size_t bytes = annotation_tri_scratch_.size() * sizeof(float);
    auto&        gpu   = axes_gpu_data_[&axes];
    if (!gpu.annotation_buffer[slot] || gpu.annotation_capacity[slot] < bytes)
    {
        if (gpu.annotation_buffer[slot])
            backend_.destroy_buffer(gpu.annotation_buffer[slot]);
        gpu.annotation_buffer[slot]   = backend_.create_buffer(BufferUsage::Vertex, bytes * 2);
        gpu.annotation_capacity[slot] = bytes * 2;
    }
    backend_.upload_buffer(gpu.annotation_buffer[slot], annotation_tri_scratch_.data(), bytes);

    const float sc_x0 = std::max(0.0f, vp.x);
    const float sc_y0 = std::max(0.0f, vp.y);
    const float sc_x1 = std::min(fw, vp.x + vp.w);
    const float sc_y1 = std::min(fh, vp.y + vp.h);
    if (!(sc_x1 > sc_x0) || !(sc_y1 > sc_y0))
        return;
    const PixelRect plot = covering_pixels(sc_x0, sc_y0, sc_x1, sc_y1);
    const PixelRect all  = covering_pixels(0.0f, 0.0f, fw, fh);
    bool            bind = true;
    for (const auto& d : annotation_arrow_draws_)
    {
        // The texts under this box or arrow come first.
        if (text_renderer_.draw_until(backend_, d.text_before, frame_ubo_buffer_, fw, fh) || bind)
        {
            bind = false;
            backend_.bind_pipeline(stat_fill_pipeline_);
            backend_.bind_buffer(frame_ubo_buffer_, 0);
            backend_.bind_buffer(gpu.annotation_buffer[slot], 0);
        }
        const PixelRect& clip = d.clipped ? plot : all;
        backend_.set_scissor(clip.x, clip.y, clip.w, clip.h);
        SeriesPushConstants pc{};
        std::copy(std::begin(d.color), std::end(d.color), pc.color);
        pc.line_width = 1.0f;
        backend_.push_constants(pc);
        backend_.draw(d.count, d.first);
    }
}

}   // namespace spectra
