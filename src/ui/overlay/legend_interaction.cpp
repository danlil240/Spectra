#ifdef SPECTRA_USE_IMGUI

    #include "legend_interaction.hpp"
    #include "legend_swatch.hpp"
    #include "visibility_refit.hpp"
    #include "core/bidi.hpp"
    #include "ui/commands/series_ops.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include <span>
    #include <vector>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/chunked_series.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_states.hpp>
    #include <spectra/series_stats.hpp>
    #include <string>

    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/limit_monitor.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/glass_draw.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "core/legend_layout.hpp"
    #include "draw/legend.hpp"
    #include "draw/scatter_marker.hpp"
    #include "draw/state_bands.hpp"
    #include "render/text_fit.hpp"

namespace spectra
{

namespace
{
// Row metrics shared with the figure layout's outside strip (OUTSIDE_SWATCH_W).
constexpr float SWATCH_SIZE = legend_layout::WINDOW_SWATCH_W;
constexpr float FILL_SWATCH =
    legend_swatch_size::FILL;   // square of a fill-type series, centred in the column
constexpr float SWATCH_GAP       = legend_layout::WINDOW_SWATCH_GAP;
constexpr float EYE_WIDTH        = legend_layout::WINDOW_EYE_W;
constexpr float MAX_LABEL_BUDGET = 300.0f;   // legend box label width before ellipsizing
constexpr float MAX_POPUP_LABEL  = 420.0f;   // full legend popup label width
constexpr int   MAX_POPUP_ROWS   = 18;       // visible rows before the popup list scrolls
constexpr float HIDDEN_OPACITY   = 0.50f;    // readable dimming of a hidden series' row

// spectra::Color or ui::Color (theme tokens).
template <typename C>
ImU32 to_u32(const C& c, float alpha_scale = 1.0f)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a * alpha_scale));
}

}   // namespace

// Line and marker samples (legend_swatch.hpp): also drawn by the Inspector's
// Line Style and Marker pickers.

// Horizontal line sample from x0 to x1 in the dash pattern of @p style, without
// the part between gap.x and gap.y.
void draw_line_sample(ImDrawList* dl,
                      float       x0,
                      float       x1,
                      float       y,
                      LineStyle   style,
                      float       w,
                      ImU32       col,
                      ImVec2      gap)
{
    const auto dash = [&](float from, float to)
    {
        const float left  = gap.x < gap.y ? std::min(to, gap.x) : to;
        const float right = std::max(from, gap.y);
        if (from < left)
            dl->AddLine(ImVec2(from, y), ImVec2(left, y), col, w);
        if (left < to && right < to)
            dl->AddLine(ImVec2(right, y), ImVec2(to, y), col, w);
    };
    const DashPattern pattern = legend_dash_pattern(style, x1 - x0);
    if (!(pattern.total > 0.0f))
    {
        dash(x0, x1);
        return;
    }
    float x = x0;
    for (int k = 0; x < x1; k = (k + 1) % pattern.count)
    {
        const float end = std::min(x + pattern.segments[k], x1);
        if (k % 2 == 0)
            dash(x, end);
        x += pattern.segments[k];
    }
}

// Marker glyph of radius @p r centred on @p c.
void draw_marker_sample(ImDrawList* dl, ImVec2 c, float r, MarkerStyle m, ImU32 col)
{
    constexpr float t    = 1.3f;   // outline thickness
    auto            ngon = [&](int sides, float rot, bool filled)
    {
        ImVec2 pts[6];
        for (int i = 0; i < sides; ++i)
        {
            const float a = rot + 6.2831853f * static_cast<float>(i) / static_cast<float>(sides);
            pts[i]        = ImVec2(c.x + r * std::cos(a), c.y + r * std::sin(a));
        }
        if (filled)
            dl->AddConvexPolyFilled(pts, sides, col);
        else
            dl->AddPolyline(pts, sides, col, ImDrawFlags_Closed, t);
    };
    constexpr float up = -1.5707963f;   // first vertex pointing up
    switch (m)
    {
        case MarkerStyle::None:
        case MarkerStyle::FilledCircle:
            dl->AddCircleFilled(c, r, col, 12);
            break;
        case MarkerStyle::Point:
            dl->AddCircleFilled(c, std::max(1.5f, r * 0.5f), col, 8);
            break;
        case MarkerStyle::Circle:
            dl->AddCircle(c, r, col, 12, t);
            break;
        case MarkerStyle::Plus:
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, t);
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col, t);
            break;
        case MarkerStyle::Cross:
        {
            const float d = r * 0.75f;
            dl->AddLine(ImVec2(c.x - d, c.y - d), ImVec2(c.x + d, c.y + d), col, t);
            dl->AddLine(ImVec2(c.x - d, c.y + d), ImVec2(c.x + d, c.y - d), col, t);
            break;
        }
        case MarkerStyle::Star:
            for (int i = 0; i < 3; ++i)
            {
                const float a = up + 3.1415927f * static_cast<float>(i) / 3.0f;
                dl->AddLine(ImVec2(c.x - r * std::cos(a), c.y - r * std::sin(a)),
                            ImVec2(c.x + r * std::cos(a), c.y + r * std::sin(a)),
                            col,
                            t);
            }
            break;
        case MarkerStyle::Square:
            ngon(4, 0.7853982f, false);
            break;
        case MarkerStyle::FilledSquare:
            ngon(4, 0.7853982f, true);
            break;
        case MarkerStyle::Diamond:
            ngon(4, up, false);
            break;
        case MarkerStyle::FilledDiamond:
            ngon(4, up, true);
            break;
        case MarkerStyle::TriangleUp:
            ngon(3, up, false);
            break;
        case MarkerStyle::FilledTriangleUp:
            ngon(3, up, true);
            break;
        case MarkerStyle::TriangleDown:
            ngon(3, -up, false);
            break;
        case MarkerStyle::TriangleLeft:
            ngon(3, 3.1415927f, false);
            break;
        case MarkerStyle::TriangleRight:
            ngon(3, 0.0f, false);
            break;
        case MarkerStyle::Pentagon:
            ngon(5, up, false);
            break;
        case MarkerStyle::Hexagon:
            ngon(6, up, false);
            break;
        case MarkerStyle::HLine:
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, t);
            break;
        case MarkerStyle::VLine:
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col, t);
            break;
    }
}

namespace
{

// The swatch of one legend row, in the SWATCH_SIZE * @p scale wide column
// starting at (@p x, row centre @p cy).
void draw_series_swatch(ImDrawList* dl, const Series& s, float x, float cy, ImU32 col, float scale)
{
    const LegendSwatch swatch = legend_swatch(s);
    const float        cx     = x + SWATCH_SIZE * scale * 0.5f;
    switch (swatch.kind)
    {
        case SwatchKind::Line:
        {
            const float width  = std::max(legend_line_width(swatch), 1.5f) * scale;
            const float radius = std::clamp(swatch.marker_size, 5.0f, 9.0f) * 0.5f * scale;
            // Not through an outlined marker, as in the plot.
            const ImVec2 gap =
                is_outlined(swatch.marker) ? ImVec2(cx - radius, cx + radius) : ImVec2(0.0f, 0.0f);
            draw_line_sample(dl,
                             x,
                             x + SWATCH_SIZE * scale,
                             cy,
                             swatch.line_style,
                             width,
                             col,
                             gap);
            if (swatch.marker != MarkerStyle::None)
                draw_marker_sample(dl, ImVec2(cx, cy), radius, swatch.marker, col);
            break;
        }
        case SwatchKind::Marker:
            draw_marker_sample(dl, ImVec2(cx, cy), 4.0f * scale, swatch.marker, col);
            break;
        case SwatchKind::Stem:
            dl->AddLine(ImVec2(cx, cy + legend_swatch_size::STEM_BELOW * scale),
                        ImVec2(cx, cy - legend_swatch_size::STEM_ABOVE * scale),
                        col,
                        legend_swatch_size::STEM_WIDTH * scale);
            if (swatch.marker != MarkerStyle::None)
                dl->AddCircleFilled(ImVec2(cx, cy - legend_swatch_size::STEM_ABOVE * scale),
                                    legend_swatch_size::STEM_HEAD * 0.5f * scale,
                                    col,
                                    12);
            break;
        case SwatchKind::Fill:
        {
            const float fill = FILL_SWATCH * scale;
            const float sx   = cx - fill * 0.5f;
            dl->AddRectFilled(ImVec2(sx, cy - fill * 0.5f),
                              ImVec2(sx + fill, cy + fill * 0.5f),
                              col,
                              legend_swatch_size::FILL_RADIUS);
            break;
        }
        case SwatchKind::States:
        {
            const auto& canvas = ui::theme().bg_canvas;
            const auto  bands  = state_sample(static_cast<const StateSeries&>(s),
                                            Color{canvas.r, canvas.g, canvas.b});
            const float half   = FILL_SWATCH * scale * 0.5f;
            const float width  = legend_swatch_size::STATES_WIDTH * scale;
            float       left   = cx - width * 0.5f;
            for (const Color& band : bands)
            {
                const float right = left + width / static_cast<float>(bands.size());
                const ImU32 fill  = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(band.r, band.g, band.b, ImGui::ColorConvertU32ToFloat4(col).w));
                dl->AddRectFilled(ImVec2(left, cy - half), ImVec2(right, cy + half), fill);
                left = right;
            }
            break;
        }
    }
}
}   // namespace

void LegendInteraction::set_fonts(ImFont* body, ImFont* icon)
{
    font_body_ = body;
    font_icon_ = icon;
}

// ─── State management ───────────────────────────────────────────────────────

LegendSeriesState& LegendInteraction::get_state(const Series* s)
{
    const std::uint64_t id = s ? s->instance_id() : 0;
    auto                it = series_states_.find(id);
    if (it != series_states_.end())
        return it->second;
    LegendSeriesState state;
    state.user_visible   = s ? s->visible() : true;
    state.opacity        = state.user_visible ? 1.0f : HIDDEN_OPACITY;
    state.target_opacity = state.opacity;
    return series_states_.emplace(id, state).first->second;
}

LegendInteraction::LegendOffset& LegendInteraction::get_offset(uintptr_t figure_id,
                                                               size_t    axes_index)
{
    return legend_offsets_[make_offset_key(figure_id, axes_index)];
}

bool LegendInteraction::drag_offset(uintptr_t figure_id,
                                    size_t    axes_index,
                                    float&    dx,
                                    float&    dy) const
{
    dx      = 0.0f;
    dy      = 0.0f;
    auto it = legend_offsets_.find(make_offset_key(figure_id, axes_index));
    if (it == legend_offsets_.end() || (it->second.dx == 0.0f && it->second.dy == 0.0f))
        return false;
    dx = it->second.dx;
    dy = it->second.dy;
    return true;
}

void LegendInteraction::set_drag_offset(uintptr_t figure_id, size_t axes_index, float dx, float dy)
{
    auto& offset = get_offset(figure_id, axes_index);
    offset.dx    = dx;
    offset.dy    = dy;
}

LegendPosition LegendInteraction::best_corner(uintptr_t figure_id, size_t axes_index) const
{
    const auto it = best_corner_.find(make_offset_key(figure_id, axes_index));
    return it != best_corner_.end() ? it->second : LegendPosition::None;
}

size_t LegendInteraction::window_slot(uintptr_t figure_id, size_t axes_index, bool& fresh)
{
    const OffsetKey key = make_offset_key(figure_id, axes_index);
    auto            it  = window_slots_.find(key);
    fresh               = false;
    if (it != window_slots_.end() && it->second.figure_id == figure_id)
        return it->second.slot;
    size_t slot;
    if (!free_window_slots_.empty())
    {
        slot = free_window_slots_.back();
        free_window_slots_.pop_back();
        fresh = true;   // reused: the ImGui window still holds another legend's state
    }
    else
    {
        slot = next_window_slot_++;
    }
    if (it != window_slots_.end())   // key collision with another figure: replace
        free_window_slots_.push_back(it->second.slot);
    window_slots_[key] = WindowSlot{figure_id, slot};
    return slot;
}

std::string LegendInteraction::window_name(uintptr_t figure_id, size_t axes_index) const
{
    auto it = window_slots_.find(make_offset_key(figure_id, axes_index));
    if (it == window_slots_.end() || it->second.figure_id != figure_id)
        return {};
    return std::format("##legend_{}", it->second.slot);
}

void LegendInteraction::forget_figure(uintptr_t figure_id)
{
    for (auto it = window_slots_.begin(); it != window_slots_.end();)
    {
        if (it->second.figure_id == figure_id)
        {
            const OffsetKey key = it->first;
            free_window_slots_.push_back(it->second.slot);
            legend_offsets_.erase(key);
            best_corner_.erase(key);
            best_corner_moved_at_.erase(key);
            best_corner_inputs_.erase(key);
            streaming_.erase(key);
            overflow_cells_.erase(key);
            scroll_offsets_.erase(key);
            it = window_slots_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

// ─── Update ─────────────────────────────────────────────────────────────────

std::vector<const Series*> LegendInteraction::dimmed_series(const Figure& figure) const
{
    // The hovered series may be gone by now: match by instance ID, not pointer.
    std::vector<const Series*> dimmed;
    const std::uint64_t        hot = hovered_series_id_;
    if (!hot)
        return dimmed;
    auto collect = [&](const AxesBase* axes)
    {
        if (!axes)
            return false;
        const Series* owner = nullptr;
        auto          scan  = [&](const AxesBase* a)
        {
            if (!a)
                return;
            for (const auto& s : a->series())
                if (s && s->instance_id() == hot)
                    owner = s.get();
        };
        scan(axes);
        const Axes* twin = nullptr;
        if (const auto* ax2d = dynamic_cast<const Axes*>(axes))
            twin = ax2d->twin();
        scan(twin);
        if (!owner)
            return false;
        auto add_dimmed = [&](const AxesBase* a)
        {
            if (!a)
                return;
            for (const auto& s : a->series())
                if (s && s.get() != owner && s->visible())
                    dimmed.push_back(s.get());
        };
        if (owner->visible())
        {
            add_dimmed(axes);
            add_dimmed(twin);
        }
        return true;
    };
    for (const auto& ax : figure.all_axes())
        if (collect(ax.get()))
            return dimmed;
    for (const auto& ax : figure.axes())
        if (collect(ax.get()))
            return dimmed;
    return dimmed;
}

void LegendInteraction::update(float dt, Figure& figure)
{
    // The row hovered during the last legend draw emphasises its series.
    hovered_series_id_     = hovered_this_frame_id_;
    hovered_this_frame_id_ = 0;
    corner_due_.reset();

    // Animate opacity for all tracked series
    rows_fading_ = false;
    for (auto& [series_id, state] : series_states_)
    {
        float speed = (toggle_duration_ > 0.0f) ? (1.0f / toggle_duration_) : 100.0f;
        float diff  = state.target_opacity - state.opacity;
        if (std::abs(diff) > 0.001f)
        {
            state.opacity += diff * std::min(1.0f, speed * dt);
            if (std::abs(state.opacity - state.target_opacity) < 0.005f)
            {
                state.opacity = state.target_opacity;
            }
            rows_fading_ = rows_fading_ || state.opacity != state.target_opacity;
        }
    }

    // Prune entries of series that no longer exist.  Pure hygiene: IDs are
    // never reused, so a new series never collides with a stale entry.
    // Only runs when the map is large.
    if (series_states_.size() > 100)
    {
        for (auto it = series_states_.begin(); it != series_states_.end();)
        {
            bool found   = false;
            auto in_axes = [&](const AxesBase* axes)
            {
                if (!axes)
                    return false;
                for (auto& s : axes->series())
                    if (s && s->instance_id() == it->first)
                        return true;
                return false;
            };
            for (auto& axes_ptr : figure.axes())
                if ((found = in_axes(axes_ptr.get())))
                    break;
            if (!found)   // 3D axes have legend entries too
                for (auto& axes_ptr : figure.all_axes())
                    if ((found = in_axes(axes_ptr.get())))
                        break;
            if (!found)
            {
                it = series_states_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

// ─── Queries ────────────────────────────────────────────────────────────────

// ─── Drawing ────────────────────────────────────────────────────────────────

bool LegendInteraction::draw(AxesBase&           axes,
                             const Rect&         viewport,
                             size_t              axes_index,
                             const LegendConfig& config,
                             uintptr_t           figure_id,
                             const FigureStyle*  figure_style)
{
    drawing_axes_ = &axes;   // for double-click solo in draw_entry_row
    // Labeled series not hidden from the legend (same list as the PNG / SVG legends).
    const std::vector<Series*> entries       = legend_layout::legend_entries(axes);
    const int                  labeled_count = static_cast<int>(entries.size());
    if (labeled_count == 0)
        return false;
    if (config.position == LegendPosition::None)
        return false;   // hidden — should have been gated by the caller
    // A Best legend the figure layout moved outside (legend_layout::auto_outside).
    LegendPosition requested = legend_layout::effective_position(axes, config);
    const bool     in_strip  = requested == LegendPosition::OutsideRight;
    if (in_strip && pulled_in_ && drag_figure_ == figure_id && drag_axes_index_ == axes_index)
        requested = LegendPosition::TopLeft;

    // Drawn over the plot surface, so follow its ink (see plot_surface_colors()).
    // The CVD preview (view only) simulates it like the renderer does.
    const ui::ThemeColors theme_colors = ui::simulate_cvd(
        figure_style ? theme_mgr_->plot_surface_colors(*figure_style) : theme_mgr_->colors(),
        theme_mgr_->cvd_preview());
    ImFont* font = font_body_ ? font_body_ : ImGui::GetFont();

    // Font size from LegendConfig; automatic is the body font size, which
    // follows the text scale of the plot (the UI scale in a window) like the
    // tick labels.
    ui_scale_       = axes.text_scale();
    float font_size = (config.font_size > 0.0f ? config.font_size : font->LegacySize) * ui_scale_;

    // Use padding from LegendConfig
    float pad        = config.padding * ui_scale_;
    float pad_x      = pad + 2.0f * ui_scale_;   // slight extra horizontal padding
    float pad_y      = pad;
    float row_height = font_size + 6.0f * ui_scale_;

    // Measure legend size.  Labels are measured at full width but limited
    // to MAX_LABEL_BUDGET; longer ones are ellipsized when drawn and show
    // their full text on hover (audit S04).
    auto text_w = [&](const std::string& t)
    { return font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, t.c_str()).x; };
    auto widest_label = [&]()
    {
        float w = 0.0f;
        for (const Series* s : entries)
            w = std::max(w,
                         std::min(text_w(legend_layout::entry_label(axes, *s)),
                                  MAX_LABEL_BUDGET * ui_scale_));
        return w;
    };
    float max_label_w = widest_label();
    {
        std::vector<std::string> names;
        for (const Series* s : entries)
            names.push_back(legend_layout::entry_label(axes, *s));
        elide_middle_ = legend_layout::labels_start_alike(names);
    }

    // The strip of an outside legend is reserved by the figure layout at the
    // Label size (layout_font_px, 14 px), smaller than the body font
    // (16 px) the window draws with.  An automatic font that does not fit the
    // strip shrinks back towards that size instead of ellipsizing labels.
    const float layout_px = legend_layout::layout_font_px(config, &axes);
    if (config.font_size <= 0.0f && requested == LegendPosition::OutsideRight
        && font_size > layout_px)
    {
        const float strip_w = legend_layout::legend_area(axes, requested).w;
        const float fixed_w = row_reserved_width() + 2.0f * pad_x;
        if (max_label_w > 0.0f && fixed_w + max_label_w > strip_w)
        {
            const float fit = (strip_w - fixed_w) / max_label_w;
            font_size       = std::max(layout_px, std::floor(font_size * fit));
            max_label_w     = widest_label();
            // Text width is not exactly proportional to the font size (glyph
            // advances are rounded), so the estimate can be a pixel too wide
            // and cut the label ("accel..." at 125% UI scale, X4).
            while (font_size > layout_px && fixed_w + max_label_w > strip_w)
            {
                font_size   = std::max(layout_px, font_size - 1.0f);
                max_label_w = widest_label();
            }
            row_height = font_size + 6.0f * ui_scale_;
        }
    }

    // One column = swatch + label (+ visibility eye).  Entries flow into
    // extra columns instead of being cut off.  When even the widest grid that
    // fits the plot cannot hold them all (or an inside legend would cover too
    // much of the plot), the last cell becomes a "+N more" cell (the same
    // legend_layout::compute_legend_grid policy as the PNG and SVG legends):
    // hovering it lists the hidden entries, clicking it opens the full,
    // scrollable legend (draw_overflow_cell), and the mouse wheel over the
    // legend scrolls the visible run of entries.
    constexpr float col_gap    = legend_layout::COL_GAP;
    const float     reserved_w = row_reserved_width();
    float           col_w      = reserved_w + max_label_w;
    // OutsideRight lays out in the strip the figure layout reserved right of the axes.
    const bool outside = requested == LegendPosition::OutsideRight;
    const Rect region  = outside ? legend_layout::legend_area(axes, requested) : viewport;
    const auto grid =
        legend_layout::compute_legend_grid(labeled_count,
                                           col_w,
                                           row_height,
                                           font_size + 2.0f,
                                           text_w(legend_layout::overflow_text(labeled_count)),
                                           pad_x,
                                           pad_y,
                                           col_gap,
                                           region,
                                           requested);
    const OffsetKey key = make_offset_key(figure_id, axes_index);
    if (grid.rows <= 0 || !legend_layout::fits(region, grid.width, grid.height, requested))
    {
        overflow_cells_.erase(key);
        return false;   // not even one row fits this (tiny) axes
    }
    // compute_grid may narrow the column (and use tighter rows) to keep the
    // legend inside the axes.
    row_height             = grid.cell_h;
    col_w                  = legend_layout::column_width(grid, pad_x, col_gap);
    const float label_w    = std::max(0.0f, col_w - reserved_w + 0.5f);   // 0.5: float slack
    const bool  scrollable = grid.scroll;
    float       legend_w   = grid.width;
    float       legend_h   = grid.height;
    if (scrollable)
        legend_w += 8.0f;   // room for scrollbar
    // Not one the user dragged somewhere.
    float dragged_x = 0.0f;
    float dragged_y = 0.0f;
    if (requested == LegendPosition::Best
        && !drag_offset(figure_id, axes_index, dragged_x, dragged_y)
        && legend_layout::on_hover_only(viewport, legend_w, legend_h, label_w, max_label_w)
        && !ImGui::IsMouseHoveringRect(ImVec2(viewport.x, viewport.y),
                                       ImVec2(viewport.x + viewport.w, viewport.y + viewport.h),
                                       false))
    {
        overflow_cells_.erase(key);
        return false;
    }

    // Resolve LegendPosition::Best to the corner with the least data overlap.
    auto                 it       = best_corner_.find(key);
    const LegendPosition prev     = (it != best_corner_.end()) ? it->second : LegendPosition::None;
    LegendPosition       position = requested;
    if (requested == LegendPosition::Best)
    {
        // The corner stays put while the view follows live data or a mouse
        // button is held, and otherwise moves at most once every few seconds.
        const auto* axes2d = dynamic_cast<const Axes*>(&axes);
        const bool  following =
            axes2d && axes2d->has_presented_buffer() && axes2d->is_presented_buffer_following();
        const bool streaming =
            streaming_[key].update(legend_layout::data_generation(axes), ImGui::GetTime());
        const bool mouse_held = ImGui::IsMouseDown(ImGuiMouseButton_Left)
                                || ImGui::IsMouseDown(ImGuiMouseButton_Right)
                                || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        const bool frozen = following || streaming || mouse_held;
        const auto inputs = legend_layout::best_corner_inputs(axes, viewport, legend_w, legend_h);
        position          = legend_layout::hold_best_corner(
            prev,
            [&] {
                return legend_layout::resolve_position(axes,
                                                       viewport,
                                                       legend_w,
                                                       legend_h,
                                                       requested,
                                                       prev);
            },
            frozen,
            ImGui::GetTime(),
            best_corner_moved_at_[key],
            inputs,
            best_corner_inputs_[key]);
        best_corner_[key] = position;
        if (!frozen && best_corner_inputs_[key] != inputs)
        {
            const std::chrono::duration<double> left(best_corner_moved_at_[key]
                                                     + legend_layout::BEST_CORNER_MIN_INTERVAL_S
                                                     - ImGui::GetTime());
            const auto                          due =
                std::chrono::steady_clock::now()
                + std::chrono::duration_cast<std::chrono::steady_clock::duration>(left);
            corner_due_ = corner_due_ ? std::min(*corner_due_, due) : due;
        }
    }

    auto&      offset = get_offset(figure_id, axes_index);
    const Rect box =
        legend_layout::place(region, position, legend_w, legend_h, offset.dx, offset.dy);
    const float lx = box.x;
    const float ly = box.y;
    legend_w       = box.w;   // place() keeps the box inside the viewport
    legend_h       = box.h;

    // A plot scrolled out of its pane has no legend, and one that is partly visible
    // shows the part of the legend inside the pane.
    const Rect area = ui::figure_area(reinterpret_cast<const void*>(figure_id));
    const Rect seen = ui::intersect(box, area);
    const Rect plot = ui::intersect(viewport, area);
    if (!(plot.w > 0.0f && plot.h > 0.0f && seen.w > 0.0f && seen.h > 0.0f))
        return false;

    // Draw legend window — one pooled window name per (figure, axes) so legends
    // of figures shown side by side never share ImGui state (scroll).
    bool              fresh_slot = false;
    const size_t      slot       = window_slot(figure_id, axes_index, fresh_slot);
    const std::string win_id     = std::format("##legend_{}", slot);

    ImGui::SetNextWindowPos(ImVec2(lx, ly));
    ImGui::SetNextWindowSize(ImVec2(legend_w, legend_h));
    if (fresh_slot)
        ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));

    // Use LegendConfig colors; fall back to theme colors when unset (see
    // LegendConfig::uses_bg_color: black RGB without has_bg_color = unset).
    ImVec4 bg_col;
    if (!config.uses_bg_color())
        bg_col = ImVec4(theme_colors.tooltip_bg.r,
                        theme_colors.tooltip_bg.g,
                        theme_colors.tooltip_bg.b,
                        theme_colors.tooltip_bg.a);
    else
        bg_col = ImVec4(config.bg_color.r, config.bg_color.g, config.bg_color.b, config.bg_color.a);

    ImVec4 border_col;
    if (!config.uses_border_color())
        border_col = ImVec4(theme_colors.border_subtle.r,
                            theme_colors.border_subtle.g,
                            theme_colors.border_subtle.b,
                            theme_colors.border_subtle.a);
    else
        border_col = ImVec4(config.border_color.r,
                            config.border_color.g,
                            config.border_color.b,
                            config.border_color.a);

    // Translucent glass card: only honor an explicit user bg_color; otherwise
    // draw a frosted pane manually (see below) and keep the ImGui WindowBg clear.
    const bool user_bg = config.uses_bg_color();

    // Label ink: theme text_secondary, unless a custom background makes it unreadable.
    Color label_ink{theme_colors.text_secondary.r,
                    theme_colors.text_secondary.g,
                    theme_colors.text_secondary.b,
                    1.0f};
    if (user_bg)
        label_ink = legend_layout::label_ink(label_ink,
                                             config.bg_color,
                                             Color{theme_colors.bg_canvas.r,
                                                   theme_colors.bg_canvas.g,
                                                   theme_colors.bg_canvas.b,
                                                   1.0f});

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_LG);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x + 4.0f, pad_y + 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, user_bg ? 0.5f : 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, user_bg ? bg_col : ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, user_bg ? border_col : ImVec4(0, 0, 0, 0));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing;
    if (!scrollable)
    {
        flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }

    // The mouse over the hidden part belongs to what is there instead.
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (!dragging_
        && !(mouse.x >= area.x && mouse.x < area.x + area.w && mouse.y >= area.y
             && mouse.y < area.y + area.h))
        flags |= ImGuiWindowFlags_NoInputs;

    // Allow moving if draggable
    if (!draggable_)
    {
        flags |= ImGuiWindowFlags_NoMove;
    }

    bool consumed = false;

    if (ImGui::Begin(win_id.c_str(), nullptr, flags))
    {
        // Frosted glass card behind the legend content (skip if user set a bg).
        if (!user_bg)
        {
            ImDrawList* wdl = ImGui::GetWindowDrawList();
            ImVec2      wp0 = ImGui::GetWindowPos();
            ImVec2      wsz = ImGui::GetWindowSize();
            // Readable over curves: nearly opaque, fully in High Contrast.
            const bool high_contrast = theme_mgr_
                                       && theme_mgr_->theme_kind(theme_mgr_->current_theme_name())
                                              == ui::ThemeKind::HighContrast;
            const float legend_fill_alpha = high_contrast ? 1.0f : 0.88f;
            ImVec2      wp1               = ImVec2(wp0.x + wsz.x, wp0.y + wsz.y);
            wdl->PushClipRectFullScreen();
            ui::glass_draw::draw_glass_card(wdl,
                                            wp0,
                                            wp1,
                                            ui::tokens::RADIUS_LG,
                                            theme_colors,
                                            legend_fill_alpha,
                                            theme_colors.glow_intensity);
            wdl->PopClipRect();
        }

        // Handle legend dragging (anywhere on the legend card after a 4px drag threshold)
        if (draggable_)
        {
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
            {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    drag_armed_      = true;
                    drag_figure_     = figure_id;
                    drag_press_time_ = ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left];
                    dragging_        = false;
                    drag_axes_index_ = axes_index;
                    drag_start_mx_   = ImGui::GetIO().MousePos.x;
                    drag_start_my_   = ImGui::GetIO().MousePos.y;
                    drag_start_x_    = box.x;
                    drag_start_y_    = box.y;
                    drag_start_ox_   = offset.dx;
                    drag_start_oy_   = offset.dy;
                    pulled_in_       = false;
                }
                if (!ImGui::IsAnyItemHovered() || dragging_)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }

            // This legend's drag, and still the press that started it.
            const bool own_drag =
                drag_armed_ && drag_figure_ == figure_id && drag_axes_index_ == axes_index
                && drag_press_time_ == ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left];
            if (own_drag && ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                const float dmx = ImGui::GetIO().MousePos.x - drag_start_mx_;
                const float dmy = ImGui::GetIO().MousePos.y - drag_start_my_;
                if (!dragging_ && (dmx * dmx + dmy * dmy) >= 16.0f)
                    dragging_ = true;
                if (dragging_)
                {
                    // An entry on its way to another plot leaves the card
                    // where it was; inside its own plot the card follows.
                    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
                    const ImVec2        mouse   = ImGui::GetIO().MousePos;
                    const bool in_plot = mouse.x >= viewport.x && mouse.x <= viewport.x + viewport.w
                                         && mouse.y >= viewport.y
                                         && mouse.y <= viewport.y + viewport.h;
                    const bool entry_leaves =
                        payload && payload->IsDataType(series_ops::SERIES_DRAG_TYPE) && !in_plot;
                    // From where the card rests without an offset, in the plot
                    // or in its strip.
                    pulled_in_                = in_strip && in_plot;
                    const LegendPosition at   = pulled_in_ ? LegendPosition::TopLeft
                                                : in_strip ? LegendPosition::OutsideRight
                                                           : position;
                    const Rect           rest = legend_layout::place(
                        at == LegendPosition::OutsideRight ? legend_layout::legend_area(axes, at)
                                                           : viewport,
                        at,
                        legend_w,
                        legend_h);
                    offset.dx = drag_start_x_ + (entry_leaves ? 0.0f : dmx) - rest.x;
                    offset.dy = drag_start_y_ + (entry_leaves ? 0.0f : dmy) - rest.y;
                    consumed  = true;
                }
            }
            else if (drag_armed_ && drag_figure_ == figure_id && drag_axes_index_ == axes_index)
            {
                // Keep the offset the card stopped at, not how far past the
                // edge the pointer went: the next drag moves it at once.
                if (dragging_)
                {
                    const Rect rest = legend_layout::place(region, position, legend_w, legend_h);
                    offset.dx       = box.x - rest.x;
                    offset.dy       = box.y - rest.y;
                    move_           = Move{axes_index,
                                 drag_start_ox_,
                                 drag_start_oy_,
                                 offset.dx,
                                 offset.dy,
                                 pulled_in_};
                    move_figure_    = figure_id;
                }
                dragging_   = false;
                drag_armed_ = false;
                pulled_in_  = false;
            }
        }

        ImVec2         cursor = ImGui::GetCursorScreenPos();
        const RowStyle row_style{font, font_size, row_height, label_w, label_ink, &theme_colors};

        // A summarised legend scrolls its visible run of entries with the
        // mouse wheel while hovered (legend_layout::scroll_offset).
        int first = 0;
        if (grid.overflow > 0)
        {
            float&      so    = scroll_offsets_[key];
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
            {
                so       = legend_layout::scroll_offset(so, wheel, labeled_count, grid.shown);
                consumed = true;
            }
            else
            {
                so = legend_layout::scroll_offset(so, 0.0f, labeled_count, grid.shown);
            }
            first = legend_layout::scroll_first(so, labeled_count, grid.shown);
        }
        else
        {
            scroll_offsets_.erase(key);
        }

        for (int row = 0; row < grid.shown; ++row)
        {
            // Column-major grid placement (see legend_layout::compute_grid)
            const int         grid_col = grid.rows > 0 ? row / grid.rows : 0;
            const int         grid_row = grid.rows > 0 ? row % grid.rows : row;
            const float       row_y    = cursor.y + static_cast<float>(grid_row) * row_height;
            const float       row_x = cursor.x + static_cast<float>(grid_col) * (col_w + col_gap);
            const std::string id    = std::format("##legend_toggle_{:x}_{}_{}",
                                               static_cast<unsigned long>(figure_id),
                                               axes_index,
                                               first + row);
            consumed |= draw_entry_row(*entries[static_cast<size_t>(first + row)],
                                       ImVec2(row_x, row_y),
                                       col_w,
                                       row_style,
                                       id.c_str());
        }

        // "+N more": the last cell summarises the entries that did not fit.
        if (grid.overflow > 0)
        {
            const int   grid_col = grid.shown / grid.rows;
            const int   grid_row = grid.shown % grid.rows;
            const float row_y    = cursor.y + static_cast<float>(grid_row) * row_height;
            const float row_x    = cursor.x + static_cast<float>(grid_col) * (col_w + col_gap);
            consumed |= draw_overflow_cell(std::span<Series* const>(entries),
                                           first,
                                           grid.shown,
                                           ImVec2(row_x, row_y),
                                           col_w,
                                           row_style,
                                           box,
                                           key);

            // Scroll position hint: a thin thumb in the box's right padding.
            const float track_y0  = box.y + pad_y + 2.0f;
            const float track_h   = std::max(0.0f, box.h - 2.0f * pad_y - 4.0f);
            const int   max_first = legend_layout::max_scroll(labeled_count, grid.shown);
            if (track_h > 8.0f && max_first > 0)
            {
                const float thumb_h = std::max(
                    6.0f,
                    track_h * static_cast<float>(grid.shown) / static_cast<float>(labeled_count));
                const float t       = static_cast<float>(first) / static_cast<float>(max_first);
                const float thumb_y = track_y0 + t * (track_h - thumb_h);
                const float bar_x   = box.x + box.w - 6.0f;
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(bar_x, thumb_y),
                                                          ImVec2(bar_x + 3.0f, thumb_y + thumb_h),
                                                          to_u32(Color{theme_colors.text_tertiary.r,
                                                                       theme_colors.text_tertiary.g,
                                                                       theme_colors.text_tertiary.b,
                                                                       0.6f}),
                                                          1.5f);
            }
        }
        else
        {
            overflow_cells_.erase(key);
        }

        // Reserve the full grid as window content so a scrollable legend
        // can actually scroll to its last entries.
        ImGui::SetCursorScreenPos(cursor);
        ImGui::Dummy(ImVec2(std::max(1.0f, legend_w - 2.0f * pad_x),
                            static_cast<float>(grid.rows) * row_height));
    }
    ui::clip_current_window(area);
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    return consumed;
}

// ─── Rows, "+N more" cell and the full legend popup ─────────────────────────

float LegendInteraction::row_reserved_width() const
{
    return (SWATCH_SIZE + SWATCH_GAP
            + (toggleable_ ? EYE_WIDTH + legend_layout::WINDOW_EYE_GAP : 0.0f))
           * ui_scale_;
}

void LegendInteraction::toggle_series(Series& s)
{
    auto& state          = get_state(&s);
    state.user_visible   = !state.user_visible;
    state.target_opacity = state.user_visible ? 1.0f : HIDDEN_OPACITY;
    // Apply to the series; a view that was auto-fitted re-fits to what is
    // still visible (a zoomed or panned view stays).  The owner makes the
    // change one undoable edit when it has a hook.
    const std::string label  = state.user_visible ? "Show series" : "Hide series";
    auto              change = [&]() { s.visible(state.user_visible); };
    if (visibility_edit_)
        visibility_edit_(drawing_axes_, label, change);
    else
        ui::change_visibility_refit(drawing_axes_, change);
}

Color LegendInteraction::selected_row_fill(const ui::ThemeColors& tc)
{
    return Color{tc.accent_muted.r, tc.accent_muted.g, tc.accent_muted.b, 0.45f};
}

Color LegendInteraction::selected_row_bar(const ui::ThemeColors& tc)
{
    return Color{tc.accent.r, tc.accent.g, tc.accent.b, 1.0f};
}

bool LegendInteraction::draw_entry_row(Series&         s,
                                       const ImVec2&   pos,
                                       float           width,
                                       const RowStyle& style,
                                       const char*     id)
{
    const ui::ThemeColors& tc      = *style.colors;
    ImDrawList*            dl      = ImGui::GetWindowDrawList();
    auto&                  state   = get_state(&s);
    const float            row_x   = pos.x;
    const float            row_y   = pos.y;
    const float            row_h   = style.row_height;
    bool                   clicked = false;

    // Sync legend state with model if visibility was changed externally
    // (e.g. via inspector eye icon). Snap opacity immediately — no fade
    // animation for external changes, since the rendering idle gate would
    // cut the animation short before it completes (only 3 grace frames).
    const bool model_vis = s.visible();
    if (state.user_visible != model_vis)
    {
        state.user_visible   = model_vis;
        state.target_opacity = model_vis ? 1.0f : HIDDEN_OPACITY;
        state.opacity        = state.target_opacity;
    }
    const float vis_alpha = state.opacity;

    // Selected on the canvas: tinted row with an accent bar, under the swatch
    // and label so both stay readable.
    if (is_selected(&s))
    {
        dl->AddRectFilled(ImVec2(row_x - 4.0f, row_y),
                          ImVec2(row_x + width + 4.0f, row_y + row_h),
                          to_u32(selected_row_fill(tc)),
                          3.0f);
        dl->AddRectFilled(ImVec2(row_x - 4.0f, row_y + 2.0f),
                          ImVec2(row_x - 2.0f, row_y + row_h - 2.0f),
                          to_u32(selected_row_bar(tc)));
    }

    // Color swatch
    const Color sc = theme_mgr_->cvd_view_color(
        ui::adapt_series_color_to_theme(legend_layout::swatch_color(s), tc));
    draw_series_swatch(dl, s, row_x, row_y + row_h * 0.5f, to_u32(sc, vis_alpha), ui_scale_);

    // Series label — spec §4.3: use text_secondary for legend labels
    // (on a custom legend background: a contrasting ink, see label_ink).
    // Beyond a limit now: in the colour of the limit.  Earlier: a dot on the swatch.
    const limits::SeriesLog* log    = limits_ ? limits_->of(s) : nullptr;
    const auto               beyond = [&tc](LimitLevel level)
    {
        const ui::Color& c = level == LimitLevel::Alarm ? tc.error : tc.warning;
        return Color{c.r, c.g, c.b, 1.0f};
    };
    if (log && log->worst != LimitLevel::Normal)
    {
        const float  r = 3.0f * ui_scale_;
        const ImVec2 at(row_x + SWATCH_SIZE * ui_scale_ - r, row_y + row_h * 0.5f - r);
        dl->AddCircleFilled(
            at,
            r + 1.0f,
            to_u32(Color{tc.bg_elevated.r, tc.bg_elevated.g, tc.bg_elevated.b, 1.0f}, vis_alpha));
        dl->AddCircleFilled(at, r, to_u32(beyond(log->worst), vis_alpha));
    }
    const ImU32 text_col = to_u32(log && log->now != LimitLevel::Normal
                                      ? beyond(log->now)
                                      : Color{style.ink.r, style.ink.g, style.ink.b, 1.0f},
                                  vis_alpha);
    const float       label_x = row_x + (SWATCH_SIZE + SWATCH_GAP) * ui_scale_;
    const float       label_y = row_y + (row_h - style.font_size) * 0.5f;
    const std::string full =
        drawing_axes_ ? legend_layout::entry_label(*drawing_axes_, s) : s.label();
    auto text_w = [&](const std::string& t, FontSize)
    { return style.font->CalcTextSizeA(style.font_size, FLT_MAX, 0.0f, t.c_str()).x; };
    const FittedText label =
        elide_middle_
            ? to_fitted_text(fit_label_middle(
                  full,
                  style.label_w,
                  LabelFont::Label,
                  [&](const std::string& t, LabelFont) { return text_w(t, FontSize::Label); },
                  "..."))
            : fit_text_to_width(full,
                                style.label_w,
                                FontSize::Label,
                                FontSize::Label,
                                text_w,
                                "...");
    dl->AddText(style.font,
                style.font_size,
                ImVec2(label_x, label_y),
                text_col,
                visual_order(label.text).c_str());
    const std::string went_beyond = log ? limits::counts_text(*log) : std::string();
    if ((label.truncated || !went_beyond.empty())
        && ImGui::IsMouseHoveringRect(ImVec2(row_x, row_y), ImVec2(row_x + width, row_y + row_h))
        && ImGui::IsWindowHovered())
        ImGui::SetTooltip("%s%s%s%s",
                          visual_order(full).c_str(),
                          went_beyond.empty() ? "" : "\n",
                          went_beyond.c_str(),
                          !toggleable_ || !select_series_        ? ""
                          : ImGui::GetIO().ConfigMacOSXBehaviors ? "\nCmd+click: select"
                                                                 : "\nCtrl+click: select");

    // Click-to-toggle: invisible button over the whole row, including the
    // visibility icon slot at its right end.
    if (toggleable_)
    {
        const bool selects = ImGui::GetIO().KeyCtrl && select_series_ && drawing_axes_;
        ImGui::SetCursorScreenPos(ImVec2(row_x, row_y));
        if (ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, width), row_h)))
        {
            if (selects)
            {
                suppress_click_id_ = 0;
                last_toggled_id_   = 0;
                select_series_(*drawing_axes_, s, ImGui::GetIO().KeyShift);
            }
            else if (suppress_click_id_ == s.instance_id())
            {
                suppress_click_id_ = 0;   // release of a double-click: already handled
            }
            else
            {
                toggle_series(s);
                last_toggled_id_ = s.instance_id();
            }
            clicked = true;
        }

        // Drag the entry onto another plot (or pane) to move the series
        // there; the canvas accepts it (ImGuiIntegration::draw_series_drop_target).
        if (drawing_axes_ && series_ops::can_snapshot(s)
            && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoHoldToOpenOthers))
        {
            const series_ops::SeriesDragPayload payload{&s, drawing_axes_};
            ImGui::SetDragDropPayload(series_ops::SERIES_DRAG_TYPE, &payload, sizeof(payload));
            ImGui::TextUnformatted(full.empty() ? "Series" : full.c_str());
            ImGui::TextDisabled("Drop on a plot to move it there (Ctrl: copy)");
            ImGui::EndDragDropSource();
        }

        // Hover highlight
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && !selects && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
            && drawing_axes_)
        {
            // Double-click: solo this series (again: restore).  The first
            // click of the pair toggled it: undo that, so the solo is the one
            // step of the double-click, or take it back in the same change.
            bool take_back     = last_toggled_id_ == s.instance_id();
            last_toggled_id_   = 0;
            suppress_click_id_ = s.instance_id();
            if (take_back && take_back_edit_ && take_back_edit_())
                take_back = false;
            auto change = [&]()
            {
                if (take_back)
                {
                    auto& state          = get_state(&s);
                    state.user_visible   = !state.user_visible;
                    state.target_opacity = state.user_visible ? 1.0f : HIDDEN_OPACITY;
                    s.visible(state.user_visible);
                }
                solo_.toggle(*drawing_axes_, s);
            };
            if (visibility_edit_)
                visibility_edit_(drawing_axes_, "Solo series", change);
            else
                ui::change_visibility_refit(drawing_axes_, change);
            clicked = true;
        }
        if (hovered)
            hovered_this_frame_id_ = s.instance_id();
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && drawing_axes_)
            context_request_ = ContextRequest{&s, drawing_axes_};
        if (hovered)
        {
            dl->AddRectFilled(
                ImVec2(row_x - 4.0f, row_y),
                ImVec2(row_x + width + 4.0f, row_y + row_h),
                to_u32(Color{tc.accent_subtle.r, tc.accent_subtle.g, tc.accent_subtle.b, 0.3f}),
                3.0f);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        // Visibility icon: an eye appears only while the row is hovered, so
        // idle legends stay clean.  A hidden series keeps an eye-slash so it
        // is clear why its row is dimmed.
        ImFont* icon_f = ui::icon_font(ui::tokens::ICON_XS);
        if (icon_f && (hovered || !state.user_visible))
        {
            const char* icon_s =
                ui::icon_str(state.user_visible ? ui::Icon::Eye : ui::Icon::EyeOff);
            const float icon_sz = ui::tokens::ICON_XS * ui_scale_;
            const float eye_x   = row_x + width - EYE_WIDTH * ui_scale_;
            const float eye_y   = row_y + (row_h - icon_sz) * 0.5f;
            dl->AddText(icon_f,
                        icon_sz,
                        ImVec2(eye_x, eye_y),
                        to_u32(hovered ? tc.text_secondary : tc.text_tertiary),
                        icon_s);
        }
    }
    else
    {
        // Still claim the row's space (the popup list lays rows out in sequence).
        ImGui::SetCursorScreenPos(ImVec2(row_x, row_y));
        ImGui::Dummy(ImVec2(std::max(1.0f, width), row_h));
    }
    return clicked;
}

bool LegendInteraction::draw_overflow_cell(std::span<Series* const> entries,
                                           int                      first,
                                           int                      shown,
                                           const ImVec2&            pos,
                                           float                    width,
                                           const RowStyle&          style,
                                           const Rect&              legend_box,
                                           uint64_t                 key)
{
    const ui::ThemeColors& tc       = *style.colors;
    const int              n        = static_cast<int>(entries.size());
    const int              hidden   = n - shown;
    const float            row_h    = style.row_height;
    bool                   consumed = false;

    OverflowCell& oc = overflow_cells_[key];
    oc               = OverflowCell{};
    oc.cell          = Rect{pos.x, pos.y, width, row_h};
    oc.shown         = shown;
    oc.hidden        = hidden;
    oc.first         = first;

    // Entries the cell summarises: those before and after the visible run.
    const std::vector<int> hidden_idx = legend_layout::hidden_entry_indices(n, first, shown);

    const std::string text     = legend_layout::scrolled_overflow_text(n, first, shown);
    oc.text                    = text;
    const std::string popup_id = std::format("##legend_full_{:x}", key);
    const std::string cell_id  = std::format("##legend_more_{:x}", key);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(pos);
    const bool clicked =
        ImGui::InvisibleButton(cell_id.c_str(), ImVec2(std::max(1.0f, width), row_h));
    const bool hovered = ImGui::IsItemHovered();
    if (hovered)
    {
        dl->AddRectFilled(
            ImVec2(pos.x - 4.0f, pos.y),
            ImVec2(pos.x + width + 4.0f, pos.y + row_h),
            to_u32(Color{tc.accent_subtle.r, tc.accent_subtle.g, tc.accent_subtle.b, 0.3f}),
            3.0f);
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    // Link-like ink while hovered, so the cell reads as clickable.
    const ImU32 ink =
        hovered ? to_u32(tc.accent) : to_u32(Color{style.ink.r, style.ink.g, style.ink.b, 1.0f});
    dl->AddText(style.font,
                style.font_size,
                ImVec2(pos.x, pos.y + (row_h - style.font_size) * 0.5f),
                ink,
                visual_order(text).c_str());

    if (clicked)
    {
        ImGui::OpenPopup(popup_id.c_str());
        consumed = true;
    }

    // Hover: the hidden entries with their colour keys (bounded list).
    if (hovered && !ImGui::IsPopupOpen(popup_id.c_str()))
    {
        oc.hovered = true;
        std::vector<std::string> hidden_labels;
        hidden_labels.reserve(hidden_idx.size());
        for (int i : hidden_idx)
            hidden_labels.push_back(entries[static_cast<size_t>(i)]->label());
        oc.tooltip_first = hidden_labels.empty() ? std::string{} : hidden_labels.front();
        const auto lines =
            legend_layout::overflow_tooltip_lines(std::span<const std::string>(hidden_labels), 0);
        const size_t keyed =
            static_cast<int>(lines.size()) == hidden ? lines.size() : lines.size() - 1;
        ImGui::BeginTooltip();
        for (size_t k = 0; k < lines.size(); ++k)
        {
            if (k >= keyed)
            {
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImGui::ColorConvertU32ToFloat4(to_u32(tc.text_tertiary)));
                ImGui::TextUnformatted(lines[k].c_str());
                ImGui::PopStyleColor();
                continue;
            }
            const Series& s  = *entries[static_cast<size_t>(hidden_idx[k])];
            const Color   sc = theme_mgr_->cvd_view_color(
                ui::adapt_series_color_to_theme(legend_layout::swatch_color(s), tc));
            const float  a  = s.visible() ? 1.0f : HIDDEN_OPACITY;
            const ImVec2 p  = ImGui::GetCursorScreenPos();
            const float  lh = ImGui::GetTextLineHeight();
            draw_series_swatch(ImGui::GetWindowDrawList(),
                               s,
                               p.x,
                               p.y + lh * 0.5f,
                               to_u32(sc, a),
                               ui_scale_);
            ImGui::Dummy(ImVec2(SWATCH_SIZE * ui_scale_, lh));
            ImGui::SameLine(0.0f, SWATCH_GAP * ui_scale_);
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImGui::ColorConvertU32ToFloat4(to_u32(tc.text_primary, a)));
            ImGui::TextUnformatted(lines[k].c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::ColorConvertU32ToFloat4(to_u32(tc.text_tertiary)));
        ImGui::Text("Click to show all %d entries", n);
        ImGui::TextUnformatted("Scroll over the legend to page through them");
        ImGui::PopStyleColor();
        ImGui::EndTooltip();
    }

    // Full legend: every entry, scrollable, toggleable like the legend rows.
    if (!ImGui::IsPopupOpen(popup_id.c_str()))
        return consumed;

    auto text_w = [&](const std::string& t)
    { return style.font->CalcTextSizeA(style.font_size, FLT_MAX, 0.0f, t.c_str()).x; };
    float full_label_w = 0.0f;
    for (const Series* s : entries)
        full_label_w =
            std::max(full_label_w, std::min(text_w(s->label()), MAX_POPUP_LABEL * ui_scale_));
    const float  row_w   = row_reserved_width() + full_label_w;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float  max_list =
        std::max(row_h * 4.0f,
                 std::min(display.y * 0.6f, row_h * static_cast<float>(MAX_POPUP_ROWS)));
    const float list_h  = std::min(static_cast<float>(n) * row_h, max_list);
    const float pad     = ui::tokens::SPACE_2;
    const float popup_w = row_w + 2.0f * pad + 8.0f + ImGui::GetStyle().ScrollbarSize;

    // Beside the legend box: right of it if there is room, else left of it.
    float px = legend_box.x + legend_box.w + ui::tokens::SPACE_1;
    if (px + popup_w > display.x)
        px = std::max(0.0f, legend_box.x - ui::tokens::SPACE_1 - popup_w);
    ImGui::SetNextWindowPos(ImVec2(px, std::max(0.0f, legend_box.y)), ImGuiCond_Appearing);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_MD);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    if (ImGui::BeginPopup(popup_id.c_str(), ImGuiWindowFlags_NoSavedSettings))
    {
        oc.popup_open = true;
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::ColorConvertU32ToFloat4(to_u32(tc.text_secondary)));
        ImGui::Text("Legend \xC2\xB7 %d entries", n);
        ImGui::PopStyleColor();
        ImGui::Separator();

        RowStyle list_style = style;
        list_style.label_w  = full_label_w + 0.5f;   // 0.5: float slack
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        if (ImGui::BeginChild("##legend_full_list",
                              ImVec2(row_w + 8.0f + ImGui::GetStyle().ScrollbarSize, list_h),
                              ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground))
        {
            const ImVec2 lp = ImGui::GetWindowPos();
            const ImVec2 ls = ImGui::GetWindowSize();
            oc.popup_list   = Rect{lp.x, lp.y, ls.x, ls.y};
            ImGuiListClipper clipper;
            clipper.Begin(n, row_h);
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const ImVec2      p  = ImGui::GetCursorScreenPos();
                    const std::string id = std::format("##legend_full_row_{}", i);
                    consumed |= draw_entry_row(*entries[static_cast<size_t>(i)],
                                               ImVec2(p.x + 4.0f, p.y),
                                               row_w,
                                               list_style,
                                               id.c_str());
                    ++oc.popup_rows;
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
            consumed = true;
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return consumed;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
