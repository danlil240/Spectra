#ifdef SPECTRA_USE_IMGUI

    #include "data_interaction.hpp"

    #include <algorithm>
    #include <cmath>
    #include <imgui.h>
    #include <limits>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>
    #include <optional>
    #include <spectra/chunked_series.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_image.hpp>
    #include <spectra/series_stats.hpp>

    #include "core/axes3d_box.hpp"
    #include "core/axis_scale.hpp"
    #include "core/figure_layout.hpp"
    #include "axes3d_pick.hpp"
    #include "crosshair_mapping.hpp"
    #include "doc/doc_state.hpp"
    #include "series_probe.hpp"
    #include "marker_actions.hpp"
    #include "measure_math.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

namespace
{
constexpr int SHIFT_MOD = 0x0001;   // GLFW_MOD_SHIFT
}   // namespace

void DataInteraction::set_fonts(ImFont* body, ImFont* heading, ImFont* icon)
{
    tooltip_.set_fonts(body, heading);
    compare_.set_fonts(body);
    region_.set_fonts(body, heading);
    legend_.set_fonts(body, icon);
    annotations_.set_fonts(body, heading);
}

void DataInteraction::set_theme_manager(ui::ThemeManager* tm)
{
    theme_mgr_ = tm;
    crosshair_.set_theme_manager(tm);
    compare_.set_theme_manager(tm);
    tooltip_.set_theme_manager(tm);
    markers_.set_theme_manager(tm);
    annotations_.set_theme_manager(tm);
    region_.set_theme_manager(tm);
    legend_.set_theme_manager(tm);
}

bool DataInteraction::select_point(const Series* series, size_t point_index)
{
    if (!series)
        return false;

    const float* x_data = nullptr;
    const float* y_data = nullptr;
    size_t       count  = 0;

    if (auto* ls = dynamic_cast<const LineSeries*>(series))
    {
        x_data = ls->x_data().data();
        y_data = ls->y_data().data();
        count  = ls->point_count();
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(series))
    {
        x_data = sc->x_data().data();
        y_data = sc->y_data().data();
        count  = sc->point_count();
    }
    else
    {
        // Point highlighting currently supports 2D series only.
        return false;
    }

    if (!x_data || !y_data || point_index >= count)
        return false;

    // Find the axes that owns this series
    const Axes* target_axes = nullptr;
    if (last_figure_)
    {
        for (Axes* axes_ptr : axes_with_twins(*last_figure_))
        {
            for (auto& s : axes_ptr->series())
            {
                if (s.get() == series)
                {
                    target_axes = axes_ptr;
                    break;
                }
            }
            if (target_axes)
                break;
        }
    }

    // dy/dx at the selected point (line series with monotonic x only).
    // Absolute x/y = series x_offset/y_offset + stored relative float.
    const double abs_x = static_cast<double>(x_data[point_index]) + series->x_offset();
    float        dy_dx = 0.0f;
    const bool   dy_dx_valid =
        measure::point_derivative(*series,
                                  point_index,
                                  dy_dx,
                                  measure::slope_half_window(target_axes, abs_x));
    const double abs_y = static_cast<double>(y_data[point_index]) + series->y_offset();

    markers_.clear();
    markers_.add(abs_x, abs_y, series, point_index, target_axes, dy_dx, dy_dx_valid);

    // Keep nearest cache coherent so tooltip/cursor feedback remains aligned.
    nearest_.found       = true;
    nearest_.series      = series;
    nearest_.point_index = point_index;
    nearest_.data_x      = abs_x;
    nearest_.data_y      = abs_y;

    return true;
}

void DataInteraction::set_transition_engine(TransitionEngine* te)
{
    region_.set_transition_engine(te);
    legend_.set_transition_engine(te);
}

// Objects can die between frames (undo, another window's ops): drop the state
// that names them, so DataInteraction keeps working with live objects only,
// without the caller having to notify_series_removed / forget_axes.
void DataInteraction::drop_dead_targets()
{
    const size_t marker_count_before = markers_.count();
    markers_.prune();
    if (markers_.count() != marker_count_before)
        drag_marker_ = -1;   // indices shifted
    annotations_.prune();
    if (nearest_.found
        && ((nearest_.series.id() != 0 && !nearest_.series)
            || (nearest_.axes.id() != 0 && !nearest_.axes)
            || (nearest_.axes3d.id() != 0 && !nearest_.axes3d)))
        nearest_ = {};
    if (region_axes_.id() != 0 && !region_axes_)
    {
        region_axes_ = nullptr;
        region_.set_target_axes(nullptr);
    }
    if (active_axes_.id() != 0 && !active_axes_)
        active_axes_ = nullptr;
    if (active_axes3d_.id() != 0 && !active_axes3d_)
        active_axes3d_ = nullptr;
}

void DataInteraction::update(const CursorReadout& pointer, Figure& figure)
{
    drop_dead_targets();
    CursorReadout cursor = pointer;
    if (hover_suppressed_)
    {
        cursor.valid   = false;
        cursor.over_3d = false;
    }
    last_cursor_ = cursor;
    last_figure_ = &figure;

    // Keep live marker coordinates, labels, colors, and derivatives synced with data edits.
    markers_.refresh_from_series();

    // Update legend animation state
    float dt = 0.016f;   // fallback
    #ifdef SPECTRA_USE_IMGUI
    dt = ImGui::GetIO().DeltaTime;
    #endif
    legend_.update(dt, figure);

    // Determine which axes the cursor is over by hit-testing viewports (2D then 3D)
    active_axes_      = nullptr;
    active_axes3d_    = nullptr;
    auto sx           = static_cast<float>(cursor.screen_x);
    auto sy           = static_cast<float>(cursor.screen_y);
    auto try_axes_hit = [&](AxesBase* axes_base) -> bool
    {
        if (!axes_base || !cursor.valid)
            return false;
        const auto& vp = axes_base->viewport();
        if (sx < vp.x || sx > vp.x + vp.w || sy < vp.y || sy > vp.y + vp.h)
            return false;
        active_viewport_ = vp;
        if (auto* axes2d = dynamic_cast<Axes*>(axes_base))
        {
            active_axes_ = axes2d;
            auto xl      = axes2d->x_limits();
            auto yl      = axes2d->y_limits();
            xlim_min_    = xl.min;
            xlim_max_    = xl.max;
            ylim_min_    = yl.min;
            ylim_max_    = yl.max;
        }
        else if (auto* axes3d = dynamic_cast<Axes3D*>(axes_base))
        {
            active_axes3d_ = axes3d;
        }
        return true;
    };

    for (auto& axes_ptr : figure.axes())
    {
        if (try_axes_hit(axes_ptr.get()))
            break;
    }
    if (!active_axes_ && !active_axes3d_)
    {
        for (auto& axes_ptr : figure.all_axes())
        {
            if (try_axes_hit(axes_ptr.get()))
                break;
        }
    }

    // Broadcast shared cursor to linked axes
    if (axis_link_mgr_ && active_axes_ && cursor.valid)
    {
        SharedCursor sc;
        sc.valid       = true;
        sc.data_x      = crosshair_mapping::screen_to_data_x(*active_axes_, cursor.screen_x);
        sc.data_y      = crosshair_mapping::screen_to_data_y(*active_axes_, cursor.screen_y);
        sc.screen_x    = cursor.screen_x;
        sc.screen_y    = cursor.screen_y;
        sc.source_axes = active_axes_;
        axis_link_mgr_->update_shared_cursor(sc);
    }
    else if (axis_link_mgr_)
    {
        axis_link_mgr_->clear_shared_cursor();
    }

    // Run nearest-point query (skip when pointer is outside the plot/window)
    if (!cursor.valid)
        nearest_ = {};
    else
        nearest_ = find_nearest(cursor, figure);
}

bool DataInteraction::refresh_pointer_state(double screen_x, double screen_y)
{
    if (!last_figure_)
        return false;

    CursorReadout cursor;
    cursor.screen_x = screen_x;
    cursor.screen_y = screen_y;

    active_axes_   = nullptr;
    active_axes3d_ = nullptr;
    const auto sx  = static_cast<float>(screen_x);
    const auto sy  = static_cast<float>(screen_y);

    auto try_refresh_hit = [&](AxesBase* axes_base) -> bool
    {
        if (!axes_base)
            return false;
        const auto& vp = axes_base->viewport();
        if (vp.w <= 0.0f || vp.h <= 0.0f)
            return false;
        if (sx < vp.x || sx > vp.x + vp.w || sy < vp.y || sy > vp.y + vp.h)
            return false;

        active_viewport_ = vp;
        cursor.valid     = true;
        cursor.screen_x  = screen_x;
        cursor.screen_y  = screen_y;

        if (auto* axes2d = dynamic_cast<Axes*>(axes_base))
        {
            active_axes_ = axes2d;
            auto xl      = axes2d->x_limits();
            auto yl      = axes2d->y_limits();
            xlim_min_    = xl.min;
            xlim_max_    = xl.max;
            ylim_min_    = yl.min;
            ylim_max_    = yl.max;

            cursor.data_x = crosshair_mapping::screen_to_data_x(*axes2d, screen_x);
            cursor.data_y = crosshair_mapping::screen_to_data_y(*axes2d, screen_y);
        }
        else if (auto* axes3d = dynamic_cast<Axes3D*>(axes_base))
        {
            active_axes3d_ = axes3d;
        }
        return true;
    };

    for (auto& axes_ptr : last_figure_->axes())
    {
        if (try_refresh_hit(axes_ptr.get()))
            break;
    }
    if (!active_axes_ && !active_axes3d_)
    {
        for (auto& axes_ptr : last_figure_->all_axes())
        {
            if (try_refresh_hit(axes_ptr.get()))
                break;
        }
    }

    last_cursor_ = cursor;
    nearest_     = find_nearest(cursor, *last_figure_);
    return cursor.valid;
}

void DataInteraction::draw_legend_for_figure(Figure& figure)
{
    const auto& config = figure.legend();
    if (!config.visible)
        return;
    if (config.position == LegendPosition::None)
        return;

    auto   fig_id = reinterpret_cast<uintptr_t>(&figure);
    size_t idx    = 0;
    for (auto& axes_ptr : figure.axes_mut())
    {
        if (axes_ptr)
        {
            legend_.draw(*axes_ptr, axes_ptr->viewport(), idx, config, fig_id, &figure.style());
        }
        ++idx;
    }
    // 3D axes (all_axes()) get a legend too; their indices continue after the
    // 2D ones so drag offsets and ImGui ids stay distinct.
    for (auto& axes_ptr : figure.all_axes())
    {
        if (axes_ptr)
        {
            legend_.draw(*axes_ptr, axes_ptr->viewport(), idx, config, fig_id, &figure.style());
        }
        ++idx;
    }
}

void DataInteraction::draw_overlays(float       window_width,
                                    float       window_height,
                                    Figure*     current_figure,
                                    ImDrawList* dl)
{
    Figure* overlay_figure = current_figure ? current_figure : last_figure_;
    if (current_figure)
        last_figure_ = current_figure;

    // Draw legend interaction for each axes (gated on figure legend visibility)
    if (overlay_figure)
    {
        draw_legend_for_figure(*overlay_figure);
        offview_hints_drawn_ = draw_offview_hints(*overlay_figure, dl);
    }

    // Draw markers (data tips) — always visible, even when cursor is outside the figure.
    // Each marker is drawn using its owning axes' viewport and limits so that
    // markers stay in their correct subplot regardless of cursor position.
    if (overlay_figure && !markers_.markers().empty())
    {
        for (Axes* axes_ptr : axes_with_twins(*overlay_figure))
            markers_.draw(AxisMapping(*axes_ptr), 1.0f, axes_ptr, dl);
        for (auto& axes_ptr : overlay_figure->all_axes())
        {
            if (!axes_ptr)
                continue;
            if (auto* axes3d = dynamic_cast<Axes3D*>(axes_ptr.get()))
                markers_.draw_3d(*axes3d, 1.0f, dl);
        }
        draw_marker_deltas(*overlay_figure, dl);
    }

    // 3D spike lines under the tooltip and data tips' readouts.
    spikes3d_drawn_ = draw_spikes_3d(dl);

    // Draw region selection overlay — use the axes where the ROI was started
    // so it stays in the correct subplot when the cursor moves.
    Axes* roi_axes = region_axes_ ? region_axes_ : active_axes_;
    if (roi_axes && (region_.is_dragging() || region_.has_selection()))
    {
        region_.draw(AxisMapping(*roi_axes), window_width, window_height);
    }

    // Draw crosshair: use multi-axes mode if figure has multiple axes
    const CursorReadout cross = crosshair_cursor();
    if (overlay_figure && overlay_figure->axes().size() > 1)
    {
        crosshair_.draw_all_axes(cross, *overlay_figure, axis_link_mgr_, dl);
    }
    else if (active_axes_)
    {
        crosshair_.draw(cross,
                        active_viewport_,
                        xlim_min_,
                        xlim_max_,
                        ylim_min_,
                        ylim_max_,
                        dl,
                        active_axes_);
    }

    // Draw annotations
    if (overlay_figure)
    {
        for (auto& axes_ptr : overlay_figure->axes())
        {
            if (!axes_ptr)
                continue;
            annotations_.draw(AxisMapping(*axes_ptr), 1.0f, axes_ptr.get(), dl);
        }
    }

    // Compare-at-X readout with the crosshair: one tooltip listing every
    // series at the cursor X.  Hidden (like the tooltip) under an open popup.
    compare_drawn_ = false;
    if (crosshair_.enabled() && compare_.enabled() && !compare_suppressed_ && active_axes_
        && last_cursor_.valid && overlay_figure
        && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    {
        compare_drawn_ = compare_.draw(last_cursor_,
                                       *overlay_figure,
                                       *active_axes_,
                                       axis_link_mgr_,
                                       crosshair_.opacity(),
                                       window_width,
                                       window_height,
                                       dl);
    }

    // Draw tooltip last (on top); the compare readout already lists the series.
    if (!compare_drawn_)
    {
        // Keep the tooltip inside the pane's plot area: the top of the
        // highest subplot is the limit, so it flips below the point instead
        // of covering the tab strip.
        float top = 0.0f;
        if (overlay_figure)
        {
            bool any = false;
            for (const auto& a : overlay_figure->all_axes())
            {
                if (!a || a->viewport().h <= 0.0f)
                    continue;
                top = any ? std::min(top, a->viewport().y) : a->viewport().y;
                any = true;
            }
            for (const auto& a : overlay_figure->axes())
            {
                if (!a || a->viewport().h <= 0.0f)
                    continue;
                top = any ? std::min(top, a->viewport().y) : a->viewport().y;
                any = true;
            }
        }
        tooltip_.set_top_limit(top);
        tooltip_.draw(nearest_, window_width, window_height, dl);
    }
}

int DataInteraction::draw_offview_hints(Figure& figure, ImDrawList* dl)
{
    int drawn = 0;
    for (const auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr || axes_ptr->twin_host())
            continue;
        const Axes& axes = *axes_ptr;
        const Rect& vp   = axes.viewport();
        if (vp.w < 40.0f || vp.h < 40.0f)
            continue;
        // Cached: runs the search only when the view or the data changed.
        const offview::Result& r = offview_.get(axes);
        if (!r.show())
            continue;
        ++drawn;
        if (!dl)
            continue;

        const auto&  c = ui::theme();
        const ImVec2 mid(vp.x + vp.w * 0.5f, vp.y + vp.h * 0.5f);
        // One arrow per series at the plot border, on the line from the
        // centre toward the nearest part of that series, in its colour.
        constexpr float margin = 14.0f;
        constexpr float len    = 12.0f;
        constexpr float half   = 6.0f;
        const float     hw     = vp.w * 0.5f - margin;
        const float     hh     = vp.h * 0.5f - margin;
        for (const offview::Target& t : r.targets)
        {
            const double tx = vp.x + t.fx * vp.w;
            const double ty = vp.y + (1.0 - t.fy) * vp.h;
            float        dx = static_cast<float>(tx - mid.x);
            float        dy = static_cast<float>(ty - mid.y);
            const float  n  = std::sqrt(dx * dx + dy * dy);
            if (!(n > 0.0f) || !std::isfinite(n))
                continue;
            dx /= n;
            dy /= n;
            const float s = std::min(std::abs(dx) > 1e-6f ? hw / std::abs(dx) : 1e9f,
                                     std::abs(dy) > 1e-6f ? hh / std::abs(dy) : 1e9f);
            const ImVec2 tip(mid.x + dx * s, mid.y + dy * s);
            const ImVec2 base(tip.x - dx * len, tip.y - dy * len);
            const ImVec2 p1(base.x - dy * half, base.y + dx * half);
            const ImVec2 p2(base.x + dy * half, base.y - dx * half);
            dl->AddTriangleFilled(
                tip,
                p1,
                p2,
                ImGui::ColorConvertFloat4ToU32(ImVec4(t.color.r, t.color.g, t.color.b, 0.95f)));
            dl->AddTriangle(tip,
                            p1,
                            p2,
                            ImGui::ColorConvertFloat4ToU32(
                                ImVec4(c.bg_primary.r, c.bg_primary.g, c.bg_primary.b, 0.9f)),
                            1.0f);
        }

        // One line in the middle of the plot: what happened and the way back.
        const char*  hint = "No data in view \xc2\xb7 press A to fit";
        const ImVec2 ts   = ImGui::CalcTextSize(hint);
        const float  pad  = 8.0f;
        const ImVec2 b0(mid.x - ts.x * 0.5f - pad, mid.y - ts.y * 0.5f - pad * 0.5f);
        const ImVec2 b1(mid.x + ts.x * 0.5f + pad, mid.y + ts.y * 0.5f + pad * 0.5f);
        dl->AddRectFilled(
            b0,
            b1,
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(c.tooltip_bg.r, c.tooltip_bg.g, c.tooltip_bg.b, 0.85f * c.tooltip_bg.a)),
            ui::tokens::RADIUS_MD);
        dl->AddText(ImVec2(mid.x - ts.x * 0.5f, mid.y - ts.y * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(
                        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 1.0f)),
                    hint);
    }
    return drawn;
}

CursorReadout DataInteraction::crosshair_cursor() const
{
    CursorReadout c             = last_cursor_;
    const bool    compare_shown = compare_.enabled() && !compare_suppressed_;
    if (!c.valid || !crosshair_.enabled() || compare_shown || !tooltip_.enabled())
        return c;
    const NearestPointResult& n = nearest_;
    if (!n.found || n.is_3d || !n.axes || n.axes.get() != active_axes_.get()
        || (n.kind != HoverHitKind::Vertex && n.kind != HoverHitKind::Segment)
        || !(n.distance_px <= tooltip_.snap_radius()) || !std::isfinite(n.data_x)
        || !std::isfinite(n.data_y))
        return c;
    // A sample just past the plot edge: keep the crosshair at the pointer.
    const Rect& vp = n.axes->viewport();
    if (n.screen_x < vp.x || n.screen_x > vp.x + vp.w || n.screen_y < vp.y
        || n.screen_y > vp.y + vp.h)
        return c;
    c.screen_x = n.screen_x;
    c.screen_y = n.screen_y;
    c.data_x   = n.data_x;
    c.data_y   = n.data_y;
    c.snapped  = true;
    return c;
}

bool DataInteraction::draw_spikes_3d(ImDrawList* dl)
{
    // Only while a 3D point under the cursor is hovered (the tooltip's snap
    // radius), and not under an open popup (like the tooltip).
    if (!spikes3d_enabled_ || !nearest_.found || !nearest_.is_3d || !nearest_.axes3d
        || nearest_.axes3d.get() != active_axes3d_.get() || !theme_mgr_
        || !(nearest_.distance_px <= tooltip_.snap_radius_3d())
        || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return false;

    const Axes3D& axes = *nearest_.axes3d;
    const Rect&   vp   = axes.viewport();
    if (vp.w <= 0.0f || vp.h <= 0.0f)
        return false;
    const auto spikes =
        axes3d_box::spike_segments(axes, vec3{nearest_.data_x, nearest_.data_y, nearest_.data_z});

    const auto& colors   = theme_mgr_->colors();
    const ImU32 line_col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(colors.crosshair.r, colors.crosshair.g, colors.crosshair.b, colors.crosshair.a));
    const ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, 1.0f));
    ImDrawList* fg = dl ? dl : ImGui::GetForegroundDrawList();
    fg->PushClipRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), true);

    constexpr float DASH = 5.0f, GAP = 3.0f, WIDTH = 1.25f, FOOT_R = 2.5f;
    bool            drawn = false;
    for (const auto& sp : spikes)
    {
        const Projected3DPoint a = project_axes3d_data_point(axes, sp.from);
        const Projected3DPoint b = project_axes3d_data_point(axes, sp.to);
        if (!a.visible || !b.visible)
            continue;
        const float dx = b.screen_x - a.screen_x, dy = b.screen_y - a.screen_y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (!(len >= 1.0f))
            continue;   // the point lies on that pane
        const float ux = dx / len, uy = dy / len;
        for (float t = 0.0f; t < len; t += DASH + GAP)
        {
            const float e = std::min(t + DASH, len);
            fg->AddLine(ImVec2(a.screen_x + ux * t, a.screen_y + uy * t),
                        ImVec2(a.screen_x + ux * e, a.screen_y + uy * e),
                        line_col,
                        WIDTH);
        }
        // Foot on the pane: a small dot ringed in the background colour.
        fg->AddCircleFilled(ImVec2(b.screen_x, b.screen_y), FOOT_R + 1.0f, ring_col);
        fg->AddCircleFilled(ImVec2(b.screen_x, b.screen_y), FOOT_R, line_col);
        drawn = true;
    }
    fg->PopClipRect();
    return drawn;
}

bool DataInteraction::dispatch_series_selection_from_nearest()
{
    if (!nearest_.found || !nearest_.series || !last_figure_)
        return false;

    auto dispatch_for_axes = [&](AxesBase* axes_base, int ax_idx) -> bool
    {
        if (!axes_base)
            return false;
        int s_idx = 0;
        for (auto& series_ptr : axes_base->series())
        {
            if (series_ptr.get() == nearest_.series.get())
            {
                Axes* axes2d = dynamic_cast<Axes*>(axes_base);
                if (on_series_selected_)
                {
                    on_series_selected_(last_figure_, axes2d, ax_idx, series_ptr.get(), s_idx);
                }
                if (on_point_selected_)
                {
                    on_point_selected_(last_figure_,
                                       axes2d,
                                       ax_idx,
                                       series_ptr.get(),
                                       s_idx,
                                       nearest_.point_index);
                }
                return true;
            }
            s_idx++;
        }
        return false;
    };

    int ax_idx = 0;
    for (auto& axes_ptr : last_figure_->axes())
    {
        if (dispatch_for_axes(axes_ptr.get(), ax_idx))
            return true;
        // A series on the right Y axis (twinx) belongs to the same subplot.
        if (axes_ptr && axes_ptr->twin() && dispatch_for_axes(axes_ptr->twin(), ax_idx))
            return true;
        ax_idx++;
    }

    ax_idx = 0;
    for (auto& axes_ptr : last_figure_->all_axes())
    {
        if (dispatch_for_axes(axes_ptr.get(), ax_idx))
            return true;
        ax_idx++;
    }

    // Fallback: nearest point selected, but series lookup path above didn't match.
    if (on_point_selected_ && active_axes_)
    {
        on_point_selected_(last_figure_,
                           active_axes_,
                           0,
                           const_cast<Series*>(nearest_.series.get()),
                           0,
                           nearest_.point_index);
        return true;
    }

    return false;
}

void DataInteraction::clear_figure_cache(Figure* fig)
{
    if (!fig)
    {
        last_figure_   = nullptr;
        active_axes_   = nullptr;
        active_axes3d_ = nullptr;
        region_axes_   = nullptr;
        region_.set_target_axes(nullptr);
        nearest_ = {};
        markers_.clear();
        annotations_.clear();
        drag_marker_ = -1;
        return;
    }

    // The legend keys its state and pooled ImGui window by figure address.
    legend_.forget_figure(reinterpret_cast<uintptr_t>(fig));

    // Remove ONLY markers and annotations owned by @p fig so closing Tab 2
    // never wipes pinned markers or annotations on Tab 1.
    for (Axes* ax : axes_with_twins(*fig))
    {
        annotations_.remove_for_axes(ax);
        markers_.remove_for_axes(ax);
        for (const auto& sp : ax->series())
        {
            if (sp)
                markers_.remove_for_series(sp.get());
        }
    }
    for (const auto& ab : fig->all_axes())
    {
        if (!ab)
            continue;
        if (const auto* ax3d = dynamic_cast<const Axes3D*>(ab.get()))
            markers_.remove_for_axes3d(ax3d);
        for (const auto& sp : ab->series())
        {
            if (sp)
                markers_.remove_for_series(sp.get());
        }
    }
    drag_marker_ = -1;

    if (last_figure_ == fig)
    {
        last_figure_   = nullptr;
        active_axes_   = nullptr;
        active_axes3d_ = nullptr;
        region_axes_   = nullptr;
        region_.set_target_axes(nullptr);
        nearest_ = {};
    }
}

void DataInteraction::forget_axes(const Axes* ax)
{
    if (!ax)
        return;
    annotations_.remove_for_axes(ax);
    markers_.remove_for_axes(ax);
    for (const auto& sp : ax->series())
        if (sp)
            notify_series_removed(sp.get());
    drag_marker_ = -1;
    if (active_axes_.is(ax))
        active_axes_ = nullptr;
    if (region_axes_.is(ax))
    {
        region_axes_ = nullptr;
        region_.set_target_axes(nullptr);
    }
}

// Undo / redo helpers for tips and annotations.  The steps hold IDs (never
// pointers): their figure (StepFigure), and in it the series
// (Series::instance_id()) or axes (Axes::node_id()).  They look them up when
// they run and do nothing once they are gone.
DataInteraction::StepFigure DataInteraction::step_figure(const Figure* fig) const
{
    StepFigure on;
    on.fig = fig;
    if (fig && figure_lookup_)
        on.id = figure_lookup_.id_of(fig);
    return on;
}

Figure* DataInteraction::resolve(const StepFigure& on, Figure* current) const
{
    if (on.id != 0 && on.id != INVALID_FIGURE_ID && figure_lookup_)
        return figure_lookup_.resolve(on.id);
    // No ID: only the figure the step was made on, while it is the current one.
    return on.fig && current == on.fig ? current : nullptr;
}

void DataInteraction::restore_tip(const StepFigure& on,
                                  size_t            hint,
                                  const DataMarker& snap,
                                  std::uint64_t     series_id)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const std::optional<DataMarker> live = rebind_tip(snap, series_id, *fig);
    if (live && marker_in_figure(*live, *fig))
        markers_.insert(hint, *live);
}

void DataInteraction::take_tip(const StepFigure& on,
                               size_t            hint,
                               const DataMarker& snap,
                               std::uint64_t     series_id)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const Series* s = find_series_by_id(*fig, series_id);
    if (!s)
        return;
    const DataMarker* m = markers_.marker(hint);
    if (m && m->series.is(s) && m->point_index == snap.point_index)
    {
        markers_.remove(hint);
        return;
    }
    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker* t = markers_.marker(i);
        if (t && t->series.is(s) && t->point_index == snap.point_index)
        {
            markers_.remove(i);
            return;
        }
    }
}

void DataInteraction::move_tip(const StepFigure& on,
                               size_t            hint,
                               std::uint64_t     series_id,
                               size_t            from_pt,
                               size_t            to_pt)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const Series* s = find_series_by_id(*fig, series_id);
    if (!s)
        return;
    const DataMarker* m = markers_.marker(hint);
    if (m && m->series.is(s) && m->point_index == from_pt)
    {
        markers_.move_to_point(hint, to_pt);
        return;
    }
    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker* t = markers_.marker(i);
        if (t && t->series.is(s) && t->point_index == from_pt)
        {
            markers_.move_to_point(i, to_pt);
            return;
        }
    }
}

UndoAction DataInteraction::tip_step(std::string       label,
                                     bool              pin,
                                     size_t            idx,
                                     const DataMarker& snap)
{
    const std::uint64_t sid   = snap.series.id();
    const StepFigure    on    = step_figure(last_figure_);
    const auto          alive = alive_.watch();
    auto                take  = [this, alive, on, idx, snap, sid]()
    {
        if (!alive.expired())
            take_tip(on, idx, snap, sid);
    };
    auto restore = [this, alive, on, idx, snap, sid]()
    {
        if (!alive.expired())
            restore_tip(on, idx, snap, sid);
    };
    if (pin)
        return UndoAction{std::move(label), take, restore, &UI_STATE_OWNER};
    return UndoAction{std::move(label), restore, take, &UI_STATE_OWNER};
}

const Axes* DataInteraction::axes_by_node(const Figure& fig, std::uint64_t node)
{
    if (node == 0)
        return nullptr;
    for (const auto& a : fig.axes())
        if (a && a->node_id() == node)   // a sparse subplot grid has empty slots
            return a.get();
    return nullptr;
}

void DataInteraction::restore_annotation(const StepFigure& on,
                                         size_t            hint,
                                         Annotation        snap,
                                         std::uint64_t     axes_node)
{
    snap.editing = false;
    if (snap.axes.id() != 0)   // had axes: a dead ref must not slip through to the insert
    {
        const Figure* fig = resolve(on, last_figure_);
        const Axes*   ax  = fig ? axes_by_node(*fig, axes_node) : nullptr;
        if (!ax)
            return;
        snap.axes = ax;
    }
    annotations_.insert(hint, snap);
}

void DataInteraction::take_annotation(const StepFigure& on,
                                      size_t            hint,
                                      const Annotation& snap,
                                      std::uint64_t     axes_node)
{
    const Axes* wanted = nullptr;
    if (snap.axes.id() != 0)   // had axes: look the node up, even when the ref is dead
    {
        const Figure* fig = resolve(on, last_figure_);
        wanted            = fig ? axes_by_node(*fig, axes_node) : nullptr;
        if (!wanted)
            return;
    }
    // The text is typed after the add, so it is not compared.
    auto match = [wanted, &snap](const Annotation& a)
    {
        const bool same_axes = wanted ? a.axes.is(wanted) : a.axes.id() == 0;
        return same_axes && a.data_x == snap.data_x && a.data_y == snap.data_y;
    };
    if (hint < annotations_.count() && match(annotations_.annotations()[hint]))
    {
        annotations_.remove(hint);
        return;
    }
    for (size_t i = 0; i < annotations_.count(); ++i)
        if (match(annotations_.annotations()[i]))
        {
            annotations_.remove(i);
            return;
        }
}

bool DataInteraction::try_toggle_datatip_at_nearest()
{
    constexpr float SELECT_SNAP_PX = 30.0f;
    if (!nearest_.found || nearest_.distance_px > SELECT_SNAP_PX)
        return false;
    if (nearest_.kind == HoverHitKind::Gap)
        return false;   // nothing drawn there to pin a tip on

    auto push_toggle_undo = [&](bool added, size_t idx, DataMarker snap)
    {
        if (!undo_mgr_)
            return;
        if (added)
            undo_mgr_->push(tip_step("Pin data tip", true, idx, snap));
        else
            undo_mgr_->push(tip_step("Remove data tip", false, idx, snap));
    };

    if (nearest_.is_3d && nearest_.axes3d)
    {
        const size_t before = markers_.count();
        DataMarker   removed_snap;
        size_t       removed_idx = before;
        for (size_t i = 0; i < markers_.count(); ++i)
        {
            const auto& m = markers_.markers()[i];
            if (m.series.is(nearest_.series) && m.point_index == nearest_.point_index)
            {
                removed_snap = m;
                removed_idx  = i;
                break;
            }
        }
        const bool added = markers_.toggle_or_add_3d(nearest_.data_x,
                                                     nearest_.data_y,
                                                     nearest_.data_z,
                                                     nearest_.series,
                                                     nearest_.point_index,
                                                     nearest_.axes3d);
        if (added && markers_.count() > 0)
            push_toggle_undo(true, markers_.count() - 1, markers_.markers().back());
        else if (!added && removed_idx < before)
            push_toggle_undo(false, removed_idx, removed_snap);
        return true;
    }

    if (active_axes_ && nearest_.kind != HoverHitKind::Vertex && nearest_.kind != HoverHitKind::Bar
        && nearest_.kind != HoverHitKind::Bin)
    {
        // Between samples / inside an image / on a contour: pin a data tip at
        // the picked position (no stored sample to toggle).
        markers_.add(nearest_.data_x,
                     nearest_.data_y,
                     nearest_.series,
                     nearest_.point_index,
                     active_axes_,
                     nearest_.dy_dx,
                     nearest_.dy_dx_valid);
        if (markers_.count() > 0)
            push_toggle_undo(true, markers_.count() - 1, markers_.markers().back());
        return true;
    }

    if (active_axes_)
    {
        const size_t before = markers_.count();
        DataMarker   removed_snap;
        size_t       removed_idx = before;
        for (size_t i = 0; i < markers_.count(); ++i)
        {
            const auto& m = markers_.markers()[i];
            if (m.series.is(nearest_.series) && m.point_index == nearest_.point_index)
            {
                removed_snap = m;
                removed_idx  = i;
                break;
            }
        }
        const bool added = markers_.toggle_or_add(nearest_.data_x,
                                                  nearest_.data_y,
                                                  nearest_.series,
                                                  nearest_.point_index,
                                                  active_axes_,
                                                  nearest_.dy_dx,
                                                  nearest_.dy_dx_valid);
        if (added && markers_.count() > 0)
            push_toggle_undo(true, markers_.count() - 1, markers_.markers().back());
        else if (!added && removed_idx < before)
            push_toggle_undo(false, removed_idx, removed_snap);
        return true;
    }

    return false;
}

bool DataInteraction::on_mouse_click_datatip_only(int    button,
                                                  double screen_x,
                                                  double screen_y,
                                                  int    mods)
{
    drop_dead_targets();
    refresh_pointer_state(screen_x, screen_y);

    if ((!active_axes_ && !active_axes3d_) || !last_figure_)
        return false;

    if (button == 0)
    {
        if (active_axes3d_)
        {
            int marker_hit = markers_.hit_test_3d(static_cast<float>(screen_x),
                                                  static_cast<float>(screen_y),
                                                  *active_axes3d_,
                                                  10.0f);
            if (marker_hit >= 0)
            {
                markers_.remove(static_cast<size_t>(marker_hit));
                return true;
            }
        }
        else if (active_axes_)
        {
            int marker_hit = markers_.hit_test(static_cast<float>(screen_x),
                                               static_cast<float>(screen_y),
                                               active_mapping(),
                                               10.0f,
                                               active_axes_);
            if (marker_hit >= 0)
            {
                click_marker(static_cast<size_t>(marker_hit), mods);
                return true;
            }
        }

        const size_t before = markers_.count();
        if (try_toggle_datatip_at_nearest())
        {
            // A new 2D tip is selected, so the arrow keys step it right away.
            if (markers_.count() > before && !markers_.markers().back().is_3d)
            {
                if (mods & SHIFT_MOD)
                    markers_.marker(markers_.count() - 1)->selected = true;
                else
                    markers_.select_only(markers_.count() - 1);
            }
            return true;
        }
        // Click on empty canvas: drop the tip selection (arrow keys pan again).
        if (!(mods & SHIFT_MOD))
            markers_.clear_selection();
    }

    // Right click: remove marker
    if (button == 1)
    {
        if (active_axes3d_)
        {
            int idx = markers_.hit_test_3d(static_cast<float>(screen_x),
                                           static_cast<float>(screen_y),
                                           *active_axes3d_,
                                           10.0f);
            if (idx >= 0)
            {
                markers_.remove(static_cast<size_t>(idx));
                return true;
            }
        }
        else if (active_axes_)
        {
            int idx = markers_.hit_test(static_cast<float>(screen_x),
                                        static_cast<float>(screen_y),
                                        active_mapping(),
                                        10.0f,
                                        active_axes_);
            if (idx >= 0)
            {
                markers_.remove(static_cast<size_t>(idx));
                return true;
            }
        }
    }

    return false;
}

bool DataInteraction::on_mouse_click_series_only(double screen_x, double screen_y)
{
    drop_dead_targets();
    refresh_pointer_state(screen_x, screen_y);

    if (!active_axes_ || !last_figure_)
        return false;

    constexpr float SELECT_SNAP_PX = 30.0f;
    if (nearest_.found && nearest_.distance_px <= SELECT_SNAP_PX)
    {
        return dispatch_series_selection_from_nearest();
    }

    if (on_series_deselected_)
    {
        on_series_deselected_();
        return true;
    }

    return false;
}

bool DataInteraction::on_mouse_click(int button, double screen_x, double screen_y)
{
    drop_dead_targets();
    refresh_pointer_state(screen_x, screen_y);

    if ((!active_axes_ && !active_axes3d_) || !last_figure_)
        return false;

    // Left click: remove an existing data tip if clicked on it, otherwise pin a new one
    if (button == 0)
    {
        if (active_axes3d_)
        {
            int marker_hit = markers_.hit_test_3d(static_cast<float>(screen_x),
                                                  static_cast<float>(screen_y),
                                                  *active_axes3d_,
                                                  10.0f);
            if (marker_hit >= 0)
            {
                markers_.remove(static_cast<size_t>(marker_hit));
                return true;
            }
        }
        else if (active_axes_)
        {
            int marker_hit = markers_.hit_test(static_cast<float>(screen_x),
                                               static_cast<float>(screen_y),
                                               active_mapping(),
                                               10.0f,
                                               active_axes_);
            if (marker_hit >= 0)
            {
                markers_.remove(static_cast<size_t>(marker_hit));
                return true;
            }
        }

        if (try_toggle_datatip_at_nearest())
        {
            dispatch_series_selection_from_nearest();
            return true;
        }
        if (on_series_deselected_)
        {
            // Clicked on canvas but not near any series — deselect
            on_series_deselected_();
            return true;
        }
    }

    // Right click: remove marker
    if (button == 1)
    {
        if (active_axes3d_)
        {
            int idx = markers_.hit_test_3d(static_cast<float>(screen_x),
                                           static_cast<float>(screen_y),
                                           *active_axes3d_,
                                           10.0f);
            if (idx >= 0)
            {
                markers_.remove(static_cast<size_t>(idx));
                return true;
            }
        }
        else if (active_axes_)
        {
            int idx = markers_.hit_test(static_cast<float>(screen_x),
                                        static_cast<float>(screen_y),
                                        active_mapping(),
                                        10.0f,
                                        active_axes_);
            if (idx >= 0)
            {
                markers_.remove(static_cast<size_t>(idx));
                return true;
            }
        }
    }

    return false;
}

void DataInteraction::click_marker(size_t idx, int mods)
{
    const DataMarker* m = markers_.marker(idx);
    if (!m)
        return;
    if (mods & SHIFT_MOD)
    {
        markers_.toggle_selected(idx);
        return;
    }
    // Clicking the only selected tip removes it (the old click-to-toggle).
    if (m->selected && markers_.selected_count() == 1)
    {
        DataMarker snap = *m;
        markers_.remove(idx);
        if (undo_mgr_)
        {
            undo_mgr_->push(tip_step("Remove data tip", false, idx, snap));
        }
        return;
    }
    markers_.select_only(idx);
}

bool DataInteraction::begin_marker_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    refresh_pointer_state(screen_x, screen_y);
    if (!active_axes_ || active_axes3d_)
        return false;
    const int hit = markers_.hit_test(static_cast<float>(screen_x),
                                      static_cast<float>(screen_y),
                                      active_mapping(),
                                      10.0f,
                                      active_axes_);
    if (hit < 0)
        return false;
    const DataMarker* m = markers_.marker(static_cast<size_t>(hit));
    if (!m || !m->series || m->is_3d)
        return false;
    drag_marker_      = hit;
    drag_start_point_ = m->point_index;
    return true;
}

void DataInteraction::update_marker_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    DataMarker* m =
        drag_marker_ >= 0 ? markers_.marker(static_cast<size_t>(drag_marker_)) : nullptr;
    if (!m || !m->series || !m->axes)
        return;
    const auto idx =
        measure::drag_index(*m->series.get(), AxisMapping(*m->axes.get()), screen_x, screen_y);
    if (idx && *idx != m->point_index)
        markers_.move_to_point(static_cast<size_t>(drag_marker_), *idx);
}

void DataInteraction::end_marker_drag(double screen_x, double screen_y, bool moved, int mods)
{
    drop_dead_targets();
    (void)screen_x;
    (void)screen_y;
    const int idx = drag_marker_;
    drag_marker_  = -1;
    if (idx < 0)
        return;
    if (!moved)
    {
        click_marker(static_cast<size_t>(idx), mods);
        return;
    }
    const size_t uidx = static_cast<size_t>(idx);
    if (undo_mgr_)
    {
        if (const DataMarker* m = markers_.marker(uidx); m && m->point_index != drag_start_point_)
        {
            const size_t from_pt = drag_start_point_;
            const size_t to_pt   = m->point_index;
            // The series is live here; the step holds its id, not the pointer.
            const std::uint64_t sid   = m->series.id();
            const StepFigure    on    = step_figure(last_figure_);
            const auto          alive = alive_.watch();
            undo_mgr_->push(UndoAction{"Move data tip",
                                       [this, alive, on, uidx, sid, from_pt, to_pt]()
                                       {
                                           if (alive.expired())
                                               return;
                                           move_tip(on, uidx, sid, to_pt, from_pt);
                                       },
                                       [this, alive, on, uidx, sid, from_pt, to_pt]()
                                       {
                                           if (alive.expired())
                                               return;
                                           move_tip(on, uidx, sid, from_pt, to_pt);
                                       },
                                       &UI_STATE_OWNER});
        }
    }
    // A dragged tip becomes the selection (arrow keys fine-tune it).
    if (!(mods & SHIFT_MOD))
        markers_.select_only(uidx);
}

void DataInteraction::cancel_marker_drag()
{
    drop_dead_targets();
    if (drag_marker_ >= 0)
        markers_.move_to_point(static_cast<size_t>(drag_marker_), drag_start_point_);
    drag_marker_ = -1;
}

bool DataInteraction::add_tip_near_x(Axes& axes, const Series* series, double x)
{
    drop_dead_targets();
    auto usable = [](const Series* s) { return s && s->visible() && measure::point_count(*s) > 0; };
    // The preferred series, else the first usable one, on the axes or on its
    // right Y axis (twinx); the tip goes on the axes that owns it, in its units.
    const Series* target = nullptr;
    Axes*         owner  = nullptr;
    auto          pick   = [&](bool preferred_only)
    {
        for (Axes* side : {&axes, axes.twin()})
        {
            if (!side)
                continue;
            for (const auto& sp : side->series())
            {
                if (usable(sp.get()) && (!preferred_only || sp.get() == series))
                {
                    target = sp.get();
                    owner  = side;
                    return;
                }
            }
        }
    };
    pick(true);
    if (!target)
        pick(false);
    if (!target)
        return false;

    const size_t n    = measure::point_count(*target);
    size_t       best = n;
    double       dist = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < n; ++i)
    {
        double px = 0.0, py = 0.0;
        if (!measure::point_at(*target, i, px, py) || !std::isfinite(px) || !std::isfinite(py))
            continue;
        if (std::abs(px - x) < dist)
        {
            dist = std::abs(px - x);
            best = i;
        }
    }
    if (best == n)
        return false;

    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker& m = markers_.markers()[i];
        if (!m.is_3d && m.series.is(target) && m.point_index == best)
        {
            markers_.select_only(i);
            return true;
        }
    }
    double px = 0.0, py = 0.0;
    measure::point_at(*target, best, px, py);
    markers_.add(px, py, target, best, owner);
    const size_t idx = markers_.count() - 1;
    markers_.move_to_point(idx, best);   // derivative for the readout
    markers_.select_only(idx);
    if (undo_mgr_)
    {
        const DataMarker snap = markers_.markers()[idx];
        undo_mgr_->push(tip_step("Pin data tip", true, idx, snap));
    }
    return true;
}

bool DataInteraction::selected_tip_position(const Axes& axes, double& x, double& y) const
{
    for (const DataMarker& m : markers_.markers())
    {
        if (m.selected && !m.is_3d && m.axes.is(&axes))
        {
            x = m.data_x;
            y = m.data_y;
            return true;
        }
        // A tip on the right Y axis: its height in the left axis' units, so
        // zooming the left axis about it (the right one follows) keeps it put.
        if (m.selected && !m.is_3d && m.axes && m.axes.is(axes.twin()))
        {
            const Axes&      tw = *axes.twin();
            const AxisLimits tl = tw.y_limits();
            const AxisLimits hl = axes.y_limits();
            const double     t0 = to_axis_space(tw.yscale(), tl.min);
            const double     t1 = to_axis_space(tw.yscale(), tl.max);
            const double     h0 = to_axis_space(axes.yscale(), hl.min);
            const double     h1 = to_axis_space(axes.yscale(), hl.max);
            if (!(t1 != t0))
                return false;
            const double f = (to_axis_space(tw.yscale(), m.data_y) - t0) / (t1 - t0);
            x              = m.data_x;
            y              = from_axis_space(axes.yscale(), h0 + f * (h1 - h0));
            return std::isfinite(y);
        }
    }
    return false;
}

bool DataInteraction::step_selected_markers(int delta, bool to_extremum)
{
    drop_dead_targets();
    int effective_delta = delta;
    if (ImGui::GetCurrentContext() && ImGui::GetIO().KeyShift)
        effective_delta *= 10;

    bool any = false;
    struct Move
    {
        size_t        idx;
        std::uint64_t sid;
        size_t        from_pt;
        size_t        to_pt;
    };
    std::vector<Move> moves;
    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker* m = markers_.marker(i);
        if (!m || !m->selected || m->is_3d || !m->series)
            continue;
        if (last_figure_ && !marker_in_figure(*m, *last_figure_))
            continue;
        any = true;
        if (auto next =
                to_extremum
                    ? measure::next_local_extremum(*m->series.get(), m->point_index, delta)
                    : measure::step_index(*m->series.get(), m->point_index, effective_delta))
        {
            if (*next != m->point_index)
            {
                moves.push_back({i, m->series.id(), m->point_index, *next});
                markers_.move_to_point(i, *next);
            }
        }
    }
    if (undo_mgr_ && !moves.empty())
    {
        const auto       alive = alive_.watch();
        const StepFigure on    = step_figure(last_figure_);
        undo_mgr_->push(UndoAction{"Step data tip",
                                   [this, alive, on, moves]()
                                   {
                                       if (alive.expired())
                                           return;
                                       for (auto it = moves.rbegin(); it != moves.rend(); ++it)
                                           move_tip(on, it->idx, it->sid, it->to_pt, it->from_pt);
                                   },
                                   [this, alive, on, moves]()
                                   {
                                       if (alive.expired())
                                           return;
                                       for (const auto& mv : moves)
                                           move_tip(on, mv.idx, mv.sid, mv.from_pt, mv.to_pt);
                                   },
                                   &UI_STATE_OWNER});
    }
    return any;
}

void DataInteraction::draw_measurement_label(ImDrawList*                     dl,
                                             float                           x,
                                             float                           y,
                                             const std::vector<std::string>& lines,
                                             const ui::ThemeColors&          colors)
{
    if (!dl || lines.empty())
        return;
    const float pad    = 6.0f;
    const float line_h = ImGui::GetTextLineHeight();
    float       w      = 0.0f;
    for (const auto& l : lines)
        w = std::max(w, ImGui::CalcTextSize(l.c_str()).x);
    const float box_w = w + pad * 2.0f;
    const float box_h = line_h * static_cast<float>(lines.size()) + pad * 2.0f;
    float       x0    = x - box_w * 0.5f;
    float       y0    = y - pad - box_h;

    // Clamp inside the current viewport so edge labels never clip off screen.
    if (ImGui::GetCurrentContext())
    {
        const ImVec2 disp = ImGui::GetIO().DisplaySize;
        if (disp.x > 0.0f && disp.y > 0.0f)
        {
            constexpr float margin = 6.0f;
            if (x0 + box_w > disp.x - margin)
                x0 = disp.x - margin - box_w;
            if (x0 < margin)
                x0 = margin;
            if (y0 < margin)
                y0 = y + pad;   // flip below point
            if (y0 + box_h > disp.y - margin)
                y0 = std::max(margin, disp.y - margin - box_h);
        }
    }

    const float y1 = y0 + box_h;
    dl->AddRectFilled(ImVec2(x0, y0),
                      ImVec2(x0 + box_w, y1),
                      ui::to_imu32(colors.bg_elevated, 0.92f),
                      4.0f);
    dl->AddRect(ImVec2(x0, y0),
                ImVec2(x0 + box_w, y1),
                ui::to_imu32(colors.border_subtle, 0.9f),
                4.0f);
    float ty = y0 + pad;
    for (const auto& l : lines)
    {
        dl->AddText(ImVec2(x0 + pad, ty), ui::to_imu32(colors.text_primary, 0.94f), l.c_str());
        ty += line_h;
    }
}

void DataInteraction::draw_marker_deltas(Figure& figure, ImDrawList* dl)
{
    if (!theme_mgr_ || markers_.selected_count() < 2)
        return;
    ImDrawList*            fg     = dl ? dl : ImGui::GetForegroundDrawList();
    const ui::ThemeColors& colors = theme_mgr_->colors();
    for (Axes* axes_ptr : axes_with_twins(figure))
    {
        const DataMarker* a     = nullptr;
        const DataMarker* b     = nullptr;
        int               count = 0;
        for (const auto& m : markers_.markers())
        {
            if (m.is_3d || !m.selected || !m.axes.is(axes_ptr))
                continue;
            ++count;
            (a ? b : a) = &m;
        }
        if (count != 2)
            continue;
        const AxisMapping map(*axes_ptr);
        if (!map.x_drawable(a->data_x) || !map.y_drawable(a->data_y) || !map.x_drawable(b->data_x)
            || !map.y_drawable(b->data_y))
            continue;
        // Clip the connector to the plot first: zoomed far in, the tips can
        // be millions of pixels off screen.
        double ax0 = map.to_screen_x(a->data_x);
        double ay0 = map.to_screen_y(a->data_y);
        double bx0 = map.to_screen_x(b->data_x);
        double by0 = map.to_screen_y(b->data_y);
        if (!measure::clip_segment(axes_ptr->viewport(), ax0, ay0, bx0, by0))
            continue;
        const ImVec2 pa(static_cast<float>(ax0), static_cast<float>(ay0));
        const ImVec2 pb(static_cast<float>(bx0), static_cast<float>(by0));

        // Dashed connector between the two tips (visible part only).
        const ImU32 line_col = ui::to_imu32(colors.accent, 0.85f);
        const int   dashes   = measure::dash_count(std::hypot(bx0 - ax0, by0 - ay0), 8.0);
        for (int i = 0; i < dashes; i += 2)
        {
            const float t0 = static_cast<float>(i) / static_cast<float>(dashes);
            const float t1 = std::min(1.0f, static_cast<float>(i + 1) / static_cast<float>(dashes));
            fg->AddLine(ImVec2(pa.x + (pb.x - pa.x) * t0, pa.y + (pb.y - pa.y) * t0),
                        ImVec2(pa.x + (pb.x - pa.x) * t1, pa.y + (pb.y - pa.y) * t1),
                        line_col,
                        1.5f);
        }

        // Earlier sample first, so Δx reads left to right.
        if (b->data_x < a->data_x)
            std::swap(a, b);
        // Tips sit on exact samples: full precision, not pixel precision.
        measure::MeasureFormat fmt    = measure::measure_format(*axes_ptr, b->data_x, b->data_y);
        fmt.x_resolution              = 0.0;
        fmt.y_resolution              = 0.0;
        const measure::Measurement mm = measure::compute_measurement(a->data_x,
                                                                     a->data_y,
                                                                     b->data_x,
                                                                     b->data_y,
                                                                     fmt.xscale,
                                                                     fmt.yscale,
                                                                     fmt.x_unit,
                                                                     fmt.y_unit);
        draw_measurement_label(fg,
                               (pa.x + pb.x) * 0.5f,
                               (pa.y + pb.y) * 0.5f,
                               measure::measurement_lines(mm, fmt),
                               colors);
    }
}

void DataInteraction::add_marker(double        data_x,
                                 double        data_y,
                                 const Series* series,
                                 size_t        index,
                                 const Axes*   axes)
{
    markers_.add(data_x, data_y, series, index, axes);
}

void DataInteraction::remove_marker(size_t idx)
{
    markers_.remove(idx);
}

void DataInteraction::clear_markers()
{
    markers_.clear();
}

void DataInteraction::set_snap_radius(float px)
{
    tooltip_.set_snap_radius(px);
}

// ─── Region selection ───────────────────────────────────────────────────────

void DataInteraction::begin_region_select(double screen_x, double screen_y)
{
    drop_dead_targets();
    if (!active_axes_)
        return;
    region_axes_ = active_axes_;
    region_.set_target_axes(region_axes_);
    region_.begin(screen_x, screen_y, AxisMapping(*active_axes_));
}

void DataInteraction::update_region_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    // Use the axes where the ROI was started, not whatever the cursor is over now
    if (!region_axes_)
        return;
    region_.update_drag(screen_x, screen_y, AxisMapping(*region_axes_));
}

void DataInteraction::finish_region_select()
{
    drop_dead_targets();
    region_.finish(region_axes_ ? region_axes_ : active_axes_);
}

void DataInteraction::set_region_action_callback(RegionActionCallback cb)
{
    region_action_ = std::move(cb);
    if (!region_action_)
    {
        region_.set_action_callback(nullptr);
        return;
    }
    region_.set_action_callback(
        [this](RegionSelect::Action action)
        {
            const Axes* axes = region_axes_ ? region_axes_ : active_axes_;
            if (axes && region_action_)
                region_action_(action == RegionSelect::Action::ExportCsv,
                               axes,
                               region_.data_x_min(),
                               region_.data_x_max());
        });
}

void DataInteraction::dismiss_region_select()
{
    region_.dismiss();
    region_axes_ = nullptr;
}

void DataInteraction::select_series_in_rect(const BoxZoomRect& rect, Figure& figure)
{
    std::vector<RectSelectedEntry> hits;

    // Normalize the screen-space rectangle
    double rx0 = std::min(rect.x0, rect.x1);
    double ry0 = std::min(rect.y0, rect.y1);
    double rx1 = std::max(rect.x0, rect.x1);
    double ry1 = std::max(rect.y0, rect.y1);

    // Subplot index of each 2D axes; a right Y axis (twinx) shares its host's.
    for (Axes* axes_ptr : axes_with_twins(figure))
    {
        const Axes* subplot = axes_ptr->is_twin() ? axes_ptr->twin_host() : axes_ptr;
        int         ax_idx  = 0;
        for (size_t i = 0; i < figure.axes().size(); ++i)
            if (figure.axes()[i].get() == subplot)
                ax_idx = static_cast<int>(i);
        // Map through the axis scale (log axes are linear in log(v)).
        const AxisMapping map(*axes_ptr);

        int s_idx = 0;
        for (auto& series_ptr : axes_ptr->series())
        {
            if (!series_ptr || !series_ptr->visible())
            {
                s_idx++;
                continue;
            }

            const float* x_data = nullptr;
            const float* y_data = nullptr;
            size_t       count  = 0;

            if (auto* ls = dynamic_cast<LineSeries*>(series_ptr.get()))
            {
                x_data = ls->x_data().data();
                y_data = ls->y_data().data();
                count  = ls->point_count();
            }
            else if (auto* sc = dynamic_cast<ScatterSeries*>(series_ptr.get()))
            {
                x_data = sc->x_data().data();
                y_data = sc->y_data().data();
                count  = sc->point_count();
            }

            if (!x_data || !y_data || count == 0)
            {
                s_idx++;
                continue;
            }

            // x/y data are relative to the series offsets; limits are absolute.
            const double xoff     = series_ptr->x_offset();
            const double yoff     = series_ptr->y_offset();
            auto         drawable = [&](size_t i)
            {
                return map.x_drawable(static_cast<double>(x_data[i]) + xoff)
                       && map.y_drawable(static_cast<double>(y_data[i]) + yoff);
            };
            auto scr_x = [&](size_t i)
            { return map.to_screen_x(static_cast<double>(x_data[i]) + xoff); };
            auto scr_y = [&](size_t i)
            { return map.to_screen_y(static_cast<double>(y_data[i]) + yoff); };

            // Check if any data point maps to a screen position inside the rectangle
            bool hit = false;
            for (size_t i = 0; i < count && !hit; ++i)
            {
                if (!drawable(i))
                    continue;   // not drawn on a log axis
                const double px = scr_x(i);
                const double py = scr_y(i);
                if (px >= rx0 && px <= rx1 && py >= ry0 && py <= ry1)
                    hit = true;
            }

            // Also check line segment intersections with the rectangle edges
            if (!hit && count >= 2)
            {
                for (size_t i = 0; i + 1 < count && !hit; ++i)
                {
                    if (!drawable(i) || !drawable(i + 1))
                        continue;
                    double sx0 = scr_x(i);
                    double sy0 = scr_y(i);
                    double sx1 = scr_x(i + 1);
                    double sy1 = scr_y(i + 1);

                    // Cohen-Sutherland: if the segment can be clipped to the rectangle, it
                    // intersects
                    double cx0     = sx0;
                    double cy0     = sy0;
                    double cx1     = sx1;
                    double cy1     = sy1;
                    auto   outcode = [&](double px, double py) -> int
                    {
                        int code = 0;
                        if (px < rx0)
                            code |= 1;
                        else if (px > rx1)
                            code |= 2;
                        if (py < ry0)
                            code |= 4;
                        else if (py > ry1)
                            code |= 8;
                        return code;
                    };
                    int oc0 = outcode(cx0, cy0);
                    int oc1 = outcode(cx1, cy1);
                    for (int iter = 0; iter < 20; ++iter)
                    {
                        if ((oc0 | oc1) == 0)
                        {
                            hit = true;
                            break;
                        }
                        if ((oc0 & oc1) != 0)
                            break;
                        int    oc_out = oc0 ? oc0 : oc1;
                        double px     = 0;
                        double py     = 0;
                        if (oc_out & 8)
                        {
                            px = cx0 + (cx1 - cx0) * (ry1 - cy0) / (cy1 - cy0);
                            py = ry1;
                        }
                        else if (oc_out & 4)
                        {
                            px = cx0 + (cx1 - cx0) * (ry0 - cy0) / (cy1 - cy0);
                            py = ry0;
                        }
                        else if (oc_out & 2)
                        {
                            py = cy0 + (cy1 - cy0) * (rx1 - cx0) / (cx1 - cx0);
                            px = rx1;
                        }
                        else if (oc_out & 1)
                        {
                            py = cy0 + (cy1 - cy0) * (rx0 - cx0) / (cx1 - cx0);
                            px = rx0;
                        }
                        if (oc_out == oc0)
                        {
                            cx0 = px;
                            cy0 = py;
                            oc0 = outcode(cx0, cy0);
                        }
                        else
                        {
                            cx1 = px;
                            cy1 = py;
                            oc1 = outcode(cx1, cy1);
                        }
                    }
                }
            }

            if (hit)
            {
                hits.push_back({&figure, axes_ptr, ax_idx, series_ptr.get(), s_idx});
            }
            s_idx++;
        }
    }

    if (on_rect_series_selected_)
        on_rect_series_selected_(hits);
}

// ─── Annotation tool ────────────────────────────────────────────────────────

bool DataInteraction::on_mouse_click_annotate(int button, double screen_x, double screen_y)
{
    drop_dead_targets();
    if (!active_axes_ || !last_figure_)
        return false;

    // Right click: remove annotation
    if (button == 1)
    {
        int idx = annotations_.hit_test(static_cast<float>(screen_x),
                                        static_cast<float>(screen_y),
                                        active_mapping(),
                                        10.0f,
                                        active_axes_);
        if (idx >= 0)
        {
            const size_t uidx = static_cast<size_t>(idx);
            Annotation   snap = annotations_.annotations()[uidx];
            // capture_document gives the axes their node ids; snap.axes is live here.
            std::uint64_t node = 0;
            if (const Axes* ax = snap.axes.get(); ax && last_figure_)
            {
                doc::capture_document(*last_figure_);
                node = ax->node_id();
            }
            annotations_.remove(uidx);
            if (undo_mgr_)
            {
                const auto       alive = alive_.watch();
                const StepFigure on    = step_figure(last_figure_);
                undo_mgr_->push(UndoAction{"Remove annotation",
                                           [this, alive, on, uidx, snap, node]()
                                           {
                                               if (alive.expired())
                                                   return;
                                               restore_annotation(on, uidx, snap, node);
                                           },
                                           [this, alive, on, uidx, snap, node]()
                                           {
                                               if (alive.expired())
                                                   return;
                                               take_annotation(on, uidx, snap, node);
                                           },
                                           &UI_STATE_OWNER});
            }
            return true;
        }
        return false;
    }

    // Left click
    if (button == 0)
    {
        // If currently editing an annotation, commit it first
        annotations_.cancel_editing();

        // Hit-test existing annotations — clicking on one starts editing
        int hit = annotations_.hit_test(static_cast<float>(screen_x),
                                        static_cast<float>(screen_y),
                                        active_mapping(),
                                        10.0f,
                                        active_axes_);
        if (hit >= 0)
        {
            // Re-enter editing mode on the clicked annotation with its current text
            annotations_.begin_edit(static_cast<size_t>(hit));
            return true;
        }

        // Place a new annotation at the click position (double data coordinates,
        // through the axis scale so it lands under the cursor on log/epoch axes).
        const AxisMapping map = active_mapping();
        const size_t      idx =
            annotations_.add(map.to_data_x(screen_x), map.to_data_y(screen_y), active_axes_);
        if (undo_mgr_)
        {
            const Annotation snap = annotations_.annotations()[idx];
            // capture_document gives the axes their node ids; snap.axes is live here.
            std::uint64_t node = 0;
            if (const Axes* ax = snap.axes.get(); ax && last_figure_)
            {
                doc::capture_document(*last_figure_);
                node = ax->node_id();
            }
            const auto       alive = alive_.watch();
            const StepFigure on    = step_figure(last_figure_);
            undo_mgr_->push(UndoAction{"Add annotation",
                                       [this, alive, on, idx, snap, node]()
                                       {
                                           if (alive.expired())
                                               return;
                                           take_annotation(on, idx, snap, node);
                                       },
                                       [this, alive, on, idx, snap, node]()
                                       {
                                           if (alive.expired())
                                               return;
                                           restore_annotation(on, idx, snap, node);
                                       },
                                       &UI_STATE_OWNER});
        }
        return true;
    }

    return false;
}

void DataInteraction::begin_annotation_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    if (!active_axes_)
        return;

    int hit = annotations_.hit_test(static_cast<float>(screen_x),
                                    static_cast<float>(screen_y),
                                    active_mapping(),
                                    10.0f,
                                    active_axes_);
    if (hit >= 0)
    {
        annotations_.begin_drag(static_cast<size_t>(hit),
                                static_cast<float>(screen_x),
                                static_cast<float>(screen_y));
    }
}

void DataInteraction::update_annotation_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    annotations_.update_drag(static_cast<float>(screen_x), static_cast<float>(screen_y));
}

void DataInteraction::end_annotation_drag()
{
    drop_dead_targets();
    annotations_.end_drag();
}

NearestPointResult DataInteraction::find_nearest(const CursorReadout& cursor, Figure& figure) const
{
    last_query_points_examined_ = 0;
    NearestPointResult best;
    best.found       = false;
    best.distance_px = std::numeric_limits<float>::max();
    float best_dist2 = std::numeric_limits<float>::max();

    auto cx = static_cast<float>(cursor.screen_x);
    auto cy = static_cast<float>(cursor.screen_y);

    // Pure-3D figures never set cursor.valid via 2D hit-test; still allow 3D pick
    // when the pointer is inside a 3D subplot viewport.
    bool over_plot = cursor.valid;
    if (!over_plot)
    {
        for (auto& axes_ptr : figure.all_axes())
        {
            if (!axes_ptr)
                continue;
            const auto& vp = axes_ptr->viewport();
            if (cx >= vp.x && cx <= vp.x + vp.w && cy >= vp.y && cy <= vp.y + vp.h)
            {
                over_plot = true;
                break;
            }
        }
    }
    if (!over_plot)
        return best;

    // 2D candidates.  Samples (vertices) win when within the snap radius;
    // otherwise a point on a line / contour segment within the radius; only
    // then an area under the cursor (bar, histogram bin, image cell).  The
    // closest vertex is still reported beyond the radius (tooltip fades out).
    const float        snap_px    = tooltip_.snap_radius();
    const float        snap2      = snap_px * snap_px;
    float              seg_dist2  = std::numeric_limits<float>::max();
    bool               area_found = false;
    NearestPointResult seg_best;
    NearestPointResult area_best;
    // A NaN / inf sample of a line within the radius horizontally: the gap
    // the cursor is in (S3-22), used when nothing else is under the cursor.
    NearestPointResult gap_best;
    float              gap_dx = std::numeric_limits<float>::max();

    // A twinx() twin (right Y axis) shares its host's plot area: its series
    // are searched on its own y scale.
    for (Axes* axes_ptr : axes_with_twins(figure))
    {
        const auto& vp = axes_ptr->viewport();

        // Only search axes the cursor is inside
        if (cx < vp.x || cx > vp.x + vp.w || cy < vp.y || cy > vp.y + vp.h)
            continue;

        // Project in axis space (log10/log2 for log axes) exactly like the
        // renderer, so the picked point is the one drawn under the cursor.
        const AxisMapping map(*axes_ptr);
        const ScaleType   xscale  = axes_ptr->xscale();
        const AxisLimits  xlim    = axis_space_limits(xscale, axes_ptr->x_limits());
        const double      x_range = axis_mapping::axis_span(xlim);
        const double      cur_dx  = map.to_data_x(cx);
        const double      cur_dy  = map.to_data_y(cy);

        // Snap window [lo, hi] in absolute data x around the cursor (the
        // inverse mapping is not symmetric about the cursor on a log axis).
        double win_lo = -std::numeric_limits<double>::infinity();
        double win_hi = std::numeric_limits<double>::infinity();
        if (vp.w > 0.0f)
        {
            const double cursor_ax_x = xlim.min + (static_cast<double>(cx - vp.x) / vp.w) * x_range;
            const double radius_ax   = std::abs(x_range) * static_cast<double>(snap_px) / vp.w;
            win_lo                   = from_axis_space(xscale, cursor_ax_x - radius_ax);
            win_hi                   = from_axis_space(xscale, cursor_ax_x + radius_ax);
            if (std::isnan(win_lo))
                win_lo = -std::numeric_limits<double>::infinity();
        }

        // Fill the shared fields of a 2D candidate.
        auto make_hit = [&](Series* s, int idx, HoverHitKind kind) -> NearestPointResult
        {
            NearestPointResult r;
            r.found        = true;
            r.series       = s;
            r.series_index = idx;
            r.axes         = axes_ptr;
            r.kind         = kind;
            return r;
        };

        // Screen position of an absolute data point (nullopt: not drawable).
        auto to_screen = [&](double ax_x, double ax_y) -> std::optional<ImVec2>
        {
            if (!std::isfinite(ax_x) || !std::isfinite(ax_y) || !map.x_drawable(ax_x)
                || !map.y_drawable(ax_y))
                return std::nullopt;
            return ImVec2(static_cast<float>(map.to_screen_x(ax_x)),
                          static_cast<float>(map.to_screen_y(ax_y)));
        };

        // Only what is drawn inside the plot area can be read: a sample just
        // past the edge (above or below the Y range, say) is not on screen,
        // so the tooltip must not report it.
        auto in_view = [&](float px, float py)
        {
            constexpr float tol = 0.5f;
            return px >= vp.x - tol && px <= vp.x + vp.w + tol && py >= vp.y - tol
                   && py <= vp.y + vp.h + tol;
        };

        // Vertex + segment pass over samples [b, e) of a polyline given by
        // accessors; `segments` enables the between-samples hit.
        auto scan_polyline = [&](Series*      s,
                                 int          idx,
                                 size_t       b,
                                 size_t       e,
                                 auto&&       get_x,
                                 auto&&       get_y,
                                 bool         vertices,
                                 bool         segments,
                                 HoverHitKind seg_kind)
        {
            const double xoff = s->x_offset();
            const double yoff = s->y_offset();
            last_query_points_examined_ += e - b;
            std::optional<ImVec2> prev;
            double                prev_x = 0.0, prev_y = 0.0;
            for (size_t i = b; i < e; ++i)
            {
                const double abs_x = static_cast<double>(get_x(i)) + xoff;
                const double abs_y = static_cast<double>(get_y(i)) + yoff;
                const auto   p     = to_screen(abs_x, abs_y);
                if (!p && vertices && segments && !std::isfinite(abs_y) && std::isfinite(abs_x)
                    && map.x_drawable(abs_x))
                {
                    const auto gx = static_cast<float>(map.to_screen_x(abs_x));
                    if (std::abs(gx - cx) <= snap_px && std::abs(gx - cx) < gap_dx)
                    {
                        gap_best             = make_hit(s, idx, HoverHitKind::Gap);
                        gap_best.point_index = i;
                        gap_best.data_x      = abs_x;
                        gap_best.data_y      = abs_y;
                        gap_best.screen_x    = gx;
                        gap_best.screen_y    = cy;
                        gap_dx               = std::abs(gx - cx);
                    }
                }
                if (p && vertices && in_view(p->x, p->y))
                {
                    const float dx    = cx - p->x;
                    const float dy    = cy - p->y;
                    const float dist2 = dx * dx + dy * dy;
                    if (dist2 < best_dist2)
                    {
                        best             = make_hit(s, idx, HoverHitKind::Vertex);
                        best.point_index = i;
                        best.data_x      = abs_x;
                        best.data_y      = abs_y;
                        best.screen_x    = p->x;
                        best.screen_y    = p->y;
                        best_dist2       = dist2;
                    }
                }
                if (p && prev && segments)
                {
                    const auto c  = probe::closest_on_segment(prev->x, prev->y, p->x, p->y, cx, cy);
                    const auto sx = static_cast<float>(prev->x + c.t * (p->x - prev->x));
                    const auto sy = static_cast<float>(prev->y + c.t * (p->y - prev->y));
                    if (c.dist2 < seg_dist2 && c.dist2 <= snap2 && in_view(sx, sy))
                    {
                        seg_best             = make_hit(s, idx, seg_kind);
                        seg_best.point_index = c.t < 0.5 ? i - 1 : i;
                        // Interpolate in axis space (what the renderer draws).
                        seg_best.data_x = map.to_data_x(sx);
                        seg_best.data_y = map.to_data_y(sy);
                        if (c.t <= 0.0 || c.t >= 1.0)
                        {
                            seg_best.data_x = c.t <= 0.0 ? prev_x : abs_x;
                            seg_best.data_y = c.t <= 0.0 ? prev_y : abs_y;
                        }
                        seg_best.screen_x = sx;
                        seg_best.screen_y = sy;
                        if (abs_x != prev_x)
                        {
                            seg_best.dy_dx =
                                static_cast<float>((abs_y - prev_y) / (abs_x - prev_x));
                            seg_best.dy_dx_valid = seg_kind == HoverHitKind::Segment;
                        }
                        seg_dist2 = static_cast<float>(c.dist2);
                    }
                }
                prev   = p;
                prev_x = abs_x;
                prev_y = abs_y;
            }
        };

        int series_counter = -1;
        for (auto& series_ptr : axes_ptr->series())
        {
            ++series_counter;
            if (!series_ptr || !series_ptr->visible())
                continue;
            Series* s = series_ptr.get();

            const float* x_data   = nullptr;
            const float* y_data   = nullptr;
            size_t       count    = 0;
            bool         x_sorted = false;
            bool         has_line = false;

            if (auto* ls = dynamic_cast<LineSeries*>(s))
            {
                x_data   = ls->x_data().data();
                y_data   = ls->y_data().data();
                count    = ls->point_count();
                x_sorted = ls->x_is_sorted();
                has_line = ls->line_style() != LineStyle::None;
            }
            else if (auto* sc = dynamic_cast<ScatterSeries*>(s))
            {
                x_data   = sc->x_data().data();
                y_data   = sc->y_data().data();
                count    = sc->point_count();
                x_sorted = sc->x_is_sorted();
            }
            else if (auto* cs = dynamic_cast<ChunkedLineSeries*>(s))
            {
                // Chunked storage: binary search the snap window in the
                // sorted samples, then scan just that window.
                const size_t                        chunks = cs->storage_chunk_count();
                std::vector<std::span<const float>> xs, ys;
                std::vector<size_t>                 starts;
                size_t                              total = 0;
                for (size_t c = 0; c < chunks; ++c)
                {
                    xs.push_back(cs->x_chunk(c));
                    ys.push_back(cs->y_chunk(c));
                    starts.push_back(total);
                    total += std::min(xs.back().size(), ys.back().size());
                }
                if (total == 0)
                    continue;
                auto locate = [&](size_t i)
                {
                    const auto it = std::upper_bound(starts.begin(), starts.end(), i);
                    const auto c  = static_cast<size_t>(it - starts.begin()) - 1;
                    return std::pair<size_t, size_t>{c, i - starts[c]};
                };
                auto get_x = [&](size_t i)
                {
                    const auto [c, k] = locate(i);
                    return xs[c][k];
                };
                auto get_y = [&](size_t i)
                {
                    const auto [c, k] = locate(i);
                    return ys[c][k];
                };
                const double xoff  = s->x_offset();
                auto         lower = [&](double v)
                {
                    size_t lo = 0, hi = total;
                    while (lo < hi)
                    {
                        const size_t mid = lo + (hi - lo) / 2;
                        if (static_cast<double>(get_x(mid)) < v)
                            lo = mid + 1;
                        else
                            hi = mid;
                    }
                    return lo;
                };
                size_t b = lower(win_lo - xoff);
                size_t e = lower(win_hi - xoff);
                if (b > 0)
                    --b;
                if (e < total)
                    ++e;
                // Very dense windows (zoomed far out): scan the samples
                // closest to the cursor only, the rest are sub-pixel.
                constexpr size_t MAX_CHUNKED_SCAN = size_t(1) << 18;
                if (e - b > MAX_CHUNKED_SCAN)
                {
                    const size_t mid = std::clamp(lower(cur_dx - xoff), b, e);
                    b = mid > b + MAX_CHUNKED_SCAN / 2 ? mid - MAX_CHUNKED_SCAN / 2 : b;
                    e = std::min(e, b + MAX_CHUNKED_SCAN);
                }
                scan_polyline(s,
                              series_counter,
                              b,
                              e,
                              get_x,
                              get_y,
                              true,
                              cs->line_style() != LineStyle::None,
                              HoverHitKind::Segment);
                continue;
            }
            else if (auto* st = dynamic_cast<StemSeries*>(s))
            {
                // Stem heads are the samples.
                x_data = st->stem_x().data();
                y_data = st->stem_y().data();
                count  = std::min(st->stem_x().size(), st->stem_y().size());
            }
            else if (auto* bs = dynamic_cast<BarSeries*>(s))
            {
                const double xoff = s->x_offset();
                const double yoff = s->y_offset();
                if (const auto bar = probe::bar_at(*bs, cur_dx - xoff, cur_dy - yoff))
                {
                    const double pos      = bs->bar_positions()[*bar];
                    const double h        = bs->bar_heights()[*bar];
                    const bool   vert     = bs->orientation() == BarOrientation::Vertical;
                    area_best             = make_hit(s, series_counter, HoverHitKind::Bar);
                    area_best.point_index = *bar;
                    area_best.data_x      = (vert ? pos : h) + xoff;
                    area_best.data_y      = (vert ? h : pos) + yoff;
                    area_best.value       = h;
                    area_best.has_value   = true;
                    area_found            = true;
                }
                continue;
            }
            else if (auto* hs = dynamic_cast<HistogramSeries*>(s))
            {
                const double xoff = s->x_offset();
                const double yoff = s->y_offset();
                if (const auto bin = probe::histogram_bin_at(*hs, cur_dx - xoff, cur_dy - yoff))
                {
                    const auto& e         = hs->bin_edges();
                    area_best             = make_hit(s, series_counter, HoverHitKind::Bin);
                    area_best.point_index = *bin;
                    area_best.range_lo    = e[*bin] + xoff;
                    area_best.range_hi    = e[*bin + 1] + xoff;
                    area_best.data_x      = (area_best.range_lo + area_best.range_hi) * 0.5;
                    area_best.value       = hs->bin_counts()[*bin];
                    area_best.data_y      = area_best.value + yoff;
                    area_best.has_value   = true;
                    area_found            = true;
                }
                continue;
            }
            else if (auto* img = dynamic_cast<ImageSeries*>(s))
            {
                size_t col = 0, row = 0;
                if (!img->empty() && img->cell_at(cur_dx, cur_dy, col, row))
                {
                    area_best             = make_hit(s, series_counter, HoverHitKind::Pixel);
                    area_best.point_index = row * img->cols() + col;
                    area_best.cell_col    = col;
                    area_best.cell_row    = row;
                    img->cell_center(col, row, area_best.data_x, area_best.data_y);
                    if (const auto v = img->value_at(cur_dx, cur_dy))
                    {
                        area_best.value     = *v;
                        area_best.has_value = std::isfinite(*v);
                    }
                    area_found = true;
                }
                continue;
            }
            else if (auto* ct = dynamic_cast<ContourSeries*>(s))
            {
                const auto xs = ct->x_data();
                const auto ys = ct->y_data();
                scan_polyline(
                    s,
                    series_counter,
                    0,
                    std::min(xs.size(), ys.size()),
                    [&](size_t i) { return xs[i]; },
                    [&](size_t i) { return ys[i]; },
                    false,
                    true,
                    HoverHitKind::Contour);
                continue;
            }

            if (!x_data || !y_data || count == 0)
                continue;

            // x/y data are relative to the series offsets; limits are absolute.
            const double xoff = s->x_offset();

            size_t query_begin = 0;
            size_t query_end   = count;

            // For monotonic X data, only points (and segments) around the
            // snap window can be interactable.  Binary search that range,
            // keeping one neighbour on either side so segments crossing the
            // window and nearest-point reporting just outside it still work.
            // Unsorted data retains the full scan.
            if (x_sorted && count > 64 && vp.w > 0.0f)
            {
                const auto q = probe::sorted_window(std::span<const float>(x_data, count),
                                                    win_lo - xoff,
                                                    win_hi - xoff);
                query_begin  = q.begin;
                query_end    = q.end;
            }

            scan_polyline(
                s,
                series_counter,
                query_begin,
                query_end,
                [&](size_t i) { return x_data[i]; },
                [&](size_t i) { return y_data[i]; },
                true,
                has_line,
                HoverHitKind::Segment);
        }
    }

    // Pick between the vertex, segment and area candidates.
    if (seg_best.found && seg_dist2 <= snap2)
    {
        const float vd = best.found ? std::sqrt(best_dist2) : std::numeric_limits<float>::max();
        const float sd = std::sqrt(seg_dist2);
        // Inside the radius the sample wins when it is a peak / trough or
        // when samples are far enough apart to tell them from the line, so a
        // peak reads its true value instead of a point on the slope next to it.
        bool sample_wins = false;
        if (best.found && best_dist2 <= snap2)
        {
            bool  extremum = false;
            float gap_px   = 0.0f;
            if (best.series && best.axes && best.kind == HoverHitKind::Vertex)
            {
                const Series* bs  = best.series;   // Resolve once: the loop below re-reads it
                const Axes*   bax = best.axes;
                extremum          = measure::is_local_extremum(*bs, best.point_index);
                const AxisMapping vmap(*bax);
                gap_px = std::numeric_limits<float>::max();
                for (int d : {-1, 1})
                {
                    if (d < 0 && best.point_index == 0)
                        continue;
                    double nx = 0.0, ny = 0.0;
                    if (!measure::point_at(*bs,
                                           d < 0 ? best.point_index - 1 : best.point_index + 1,
                                           nx,
                                           ny))
                        continue;
                    const auto dx = static_cast<float>(vmap.to_screen_x(nx)) - best.screen_x;
                    const auto dy = static_cast<float>(vmap.to_screen_y(ny)) - best.screen_y;
                    if (std::isfinite(dx) && std::isfinite(dy))
                        gap_px = std::min(gap_px, std::sqrt(dx * dx + dy * dy));
                }
                if (gap_px == std::numeric_limits<float>::max())
                    gap_px = 0.0f;
            }
            sample_wins = measure::hover_prefers_sample(extremum, gap_px, vd, sd);
        }
        if (!sample_wins)
        {
            best       = seg_best;
            best_dist2 = seg_dist2;
        }
    }
    if (area_found && !(best.found && best_dist2 <= snap2))
    {
        // The cursor is inside the area: anchor the tooltip at the cursor-side
        // representative point (bar top / bin top / cell centre).
        best = area_best;
        const AxisMapping amap(*area_best.axes);
        best.screen_x = static_cast<float>(amap.to_screen_x(best.data_x));
        best.screen_y = static_cast<float>(amap.to_screen_y(best.data_y));
        // Image cells can be large: keep the readout at the cursor.
        if (best.kind == HoverHitKind::Pixel || !std::isfinite(best.screen_x)
            || !std::isfinite(best.screen_y))
        {
            best.screen_x = cx;
            best.screen_y = cy;
        }
        best_dist2 = 0.0f;
    }

    if (gap_best.found && !area_found && !(best.found && best_dist2 <= snap2))
    {
        best       = gap_best;
        best_dist2 = gap_dx * gap_dx;
    }

    if (best.found)
        best.distance_px = std::sqrt(best_dist2);

    // Search 3D axes (stored in all_axes_, not axes_)
    for (auto& axes_ptr : figure.all_axes())
    {
        if (!axes_ptr)
            continue;
        auto* axes3d = dynamic_cast<Axes3D*>(axes_ptr.get());
        if (!axes3d)
            continue;

        const Nearest3DPickCandidate pick = find_nearest_3d_in_axes(*axes3d, cx, cy);
        if (!pick.found)
            continue;

        if (!best.found || pick.distance_px < best.distance_px)
        {
            best.found        = true;
            best.series       = pick.series;
            best.series_index = -1;
            for (size_t si = 0; si < axes3d->series().size(); ++si)
            {
                if (axes3d->series()[si].get() == pick.series)
                {
                    best.series_index = static_cast<int>(si);
                    break;
                }
            }
            best.point_index = pick.point_index;
            best.data_x      = pick.data_x;
            best.data_y      = pick.data_y;
            best.data_z      = pick.data_z;
            best.screen_x    = pick.screen_x;
            best.screen_y    = pick.screen_y;
            best.distance_px = pick.distance_px;
            best.ndc_depth   = pick.ndc_depth;
            best.is_3d       = true;
            best.axes3d      = axes3d;
            best.axes        = nullptr;
            best.kind        = HoverHitKind::Vertex;
            best.has_value   = false;
            best.dy_dx_valid = false;
            best.dy_dx       = 0.0f;
        }
    }

    // Contour hit: report the level of the line under the cursor.
    if (best.found && best.kind == HoverHitKind::Contour)
    {
        if (const auto* ct = dynamic_cast<const ContourSeries*>(best.series.get()))
        {
            if (const auto level = probe::contour_level_for_point(*ct, best.point_index))
            {
                best.value     = *level;
                best.has_value = true;
            }
        }
    }

    // dy/dx at the nearest point (2D line samples with monotonic x only).
    // Over the samples within a few pixels, so noise does not swamp it (S3-16).
    if (best.found && !best.is_3d && best.series && best.kind == HoverHitKind::Vertex)
    {
        const Series* bs = best.series;   // Resolve once: two reads below
        best.dy_dx_valid =
            measure::point_derivative(*bs,
                                      best.point_index,
                                      best.dy_dx,
                                      measure::slope_half_window(best.axes, best.data_x));
    }

    return best;
}

// ─── Overlay snapshot ────────────────────────────────────────────────────────

namespace
{
bool figure_owns_axes(const Figure& figure, const AxesBase* axes)
{
    for (const Axes* ax : axes_with_twins(figure))   // right Y axes (twinx) too
        if (static_cast<const AxesBase*>(ax) == axes)
            return true;
    for (const auto& ax : figure.all_axes())
        if (ax.get() == axes)
            return true;
    return false;
}

bool figure_owns_series(const Figure& figure, const Series* series)
{
    for (const Axes* ax : axes_with_twins(figure))
    {
        for (const auto& sp : ax->series())
            if (sp.get() == series)
                return true;
    }
    return false;
}

uint64_t fnv_mix(uint64_t h, const void* data, size_t n)
{
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}

template <typename T>
uint64_t fnv_mix(uint64_t h, const T& v)
{
    return fnv_mix(h, &v, sizeof(T));
}
}   // namespace

// A marker or annotation belongs to the figure that owns its axes (or, for
// one without axes, its series).  Entries attached to nothing at all are kept
// with every figure, as before; entries whose axes or series is gone belong
// to none.
bool DataInteraction::marker_belongs_to(const DataMarker& m, const Figure& figure)
{
    if (m.axes.id() != 0)
    {
        const Axes* ax = m.axes.get();
        return ax && figure_owns_axes(figure, ax);
    }
    if (m.axes3d.id() != 0)
    {
        const Axes3D* ax3d = m.axes3d.get();
        return ax3d && figure_owns_axes(figure, ax3d);
    }
    if (m.series.id() != 0)
    {
        const Series* s = m.series.get();
        return s && figure_owns_series(figure, s);
    }
    return true;
}

bool DataInteraction::annotation_belongs_to(const Annotation& a, const Figure& figure)
{
    if (a.axes.id() == 0)
        return true;
    const Axes* ax = a.axes.get();
    return ax && figure_owns_axes(figure, ax);
}

uint64_t DataInteraction::overlay_fingerprint(const Figure& figure) const
{
    // Same content as capture_overlay_snapshot(): what a save would write.
    const OverlaySnapshot snap = capture_overlay_snapshot(figure);
    uint64_t              h    = 1469598103934665603ULL;
    h                          = fnv_mix(h, snap.markers.size());
    for (const auto& m : snap.markers)
    {
        h = fnv_mix(h, m.data_x);
        h = fnv_mix(h, m.data_y);
        h = fnv_mix(h, m.point_index);
        h = fnv_mix(h, m.axes_index);
        h = fnv_mix(h, m.series_label.data(), m.series_label.size());
    }
    h = fnv_mix(h, snap.annotations.size());
    for (const auto& a : snap.annotations)
    {
        h = fnv_mix(h, a.data_x);
        h = fnv_mix(h, a.data_y);
        h = fnv_mix(h, a.offset_x);
        h = fnv_mix(h, a.offset_y);
        h = fnv_mix(h, a.color);
        h = fnv_mix(h, a.axes_index);
        h = fnv_mix(h, a.text.data(), a.text.size());
    }
    // A dragged legend is a change to save.  LegendEntry::outside is not
    // hashed: the layout decides it, not the user.
    for (const auto& l : snap.legends)
    {
        if (l.dx == 0.0f && l.dy == 0.0f)
            continue;
        h = fnv_mix(h, l.axes_index);
        h = fnv_mix(h, l.dx);
        h = fnv_mix(h, l.dy);
    }
    return h;
}

OverlaySnapshot DataInteraction::capture_overlay_snapshot(const Figure& figure) const
{
    OverlaySnapshot snap;
    snap.crosshair_enabled = crosshair_.enabled();
    snap.tooltip_enabled   = tooltip_.enabled();
    snap.spikes3d_enabled  = spikes3d_enabled_;

    // Helper: resolve an Axes pointer to its index in the figure
    auto resolve_axes_index = [&](const Axes* axes) -> size_t
    {
        if (!axes)
            return 0;
        size_t idx = 0;
        for (const auto& ax : figure.axes())
        {
            if (ax.get() == axes)
                return idx;
            ++idx;
        }
        return 0;
    };

    auto resolve_axes3d_index = [&](const Axes3D* axes3d) -> size_t
    {
        if (!axes3d)
            return 0;
        size_t idx = 0;
        for (const auto& ab : figure.all_axes())
        {
            if (ab.get() == static_cast<const AxesBase*>(axes3d))
                return idx;
            ++idx;
        }
        return 0;
    };

    auto resolve_series_index = [](const AxesBase* ab, const Series* s) -> int
    {
        if (!ab || !s)
            return -1;
        for (size_t i = 0; i < ab->series().size(); ++i)
        {
            if (ab->series()[i].get() == s)
                return static_cast<int>(i);
        }
        return -1;
    };

    // Markers
    for (const auto& m : markers_.markers())
    {
        if (!marker_belongs_to(m, figure))
            continue;
        OverlaySnapshot::MarkerEntry me;
        me.data_x          = m.data_x;
        me.data_y          = m.data_y;
        me.data_z          = m.data_z;
        me.is_3d           = m.is_3d;
        me.series_label    = m.series_label;
        me.point_index     = m.point_index;
        const Axes*   ax   = m.axes.get();
        const Axes3D* ax3d = m.axes3d.get();
        const Series* s    = m.series.get();
        if (m.is_3d)
        {
            me.axes_index   = resolve_axes3d_index(ax3d);
            me.series_index = resolve_series_index(ax3d, s);
        }
        else if (ax && ax->is_twin())
        {
            // A tip on the right Y axis (twinx): its host's index, and the
            // series counted after the host's own (an older reader falls back
            // to the label).
            const Axes* host = ax->twin_host();
            const int   si   = resolve_series_index(ax, s);
            me.axes_index    = resolve_axes_index(host);
            me.series_index  = si < 0 ? -1 : static_cast<int>(host->series().size()) + si;
        }
        else
        {
            me.axes_index   = resolve_axes_index(ax);
            me.series_index = resolve_series_index(ax, s);
        }
        snap.markers.push_back(std::move(me));
    }

    // Annotations
    for (const auto& ann : annotations_.annotations())
    {
        if (ann.editing || ann.text.empty() || !annotation_belongs_to(ann, figure))
            continue;
        OverlaySnapshot::AnnotationEntry ae;
        ae.data_x     = ann.data_x;
        ae.data_y     = ann.data_y;
        ae.text       = ann.text;
        ae.color      = ann.color;
        ae.text_color = ann.text_color;
        ae.offset_x   = ann.offset_x;
        ae.offset_y   = ann.offset_y;
        ae.axes_index = resolve_axes_index(ann.axes.get());
        snap.annotations.push_back(std::move(ae));
    }

    // Legends: drag offset and automatic outside placement, indexed as
    // draw_legend_for_figure() does (2D axes, then all_axes()).
    {
        const auto fig_id      = reinterpret_cast<uintptr_t>(&figure);
        const bool best        = figure.legend().position == LegendPosition::Best;
        size_t     idx         = 0;
        auto       capture_one = [&](const AxesBase* ax)
        {
            OverlaySnapshot::LegendEntry le;
            le.axes_index    = idx;
            const bool moved = legend_.drag_offset(fig_id, idx, le.dx, le.dy);
            le.outside       = ax && best && ax->outside_legend_area().w > 0.0f;
            if (moved || le.outside)
                snap.legends.push_back(le);
            ++idx;
        };
        for (const auto& ax : figure.axes())
            capture_one(ax.get());
        for (const auto& ax : figure.all_axes())
            capture_one(ax.get());
    }

    return snap;
}

void DataInteraction::restore_overlay_snapshot(const OverlaySnapshot& snapshot, Figure& figure)
{
    set_crosshair(snapshot.crosshair_enabled);
    set_tooltip(snapshot.tooltip_enabled);
    set_spikes3d(snapshot.spikes3d_enabled);
    clear_markers();
    annotations_.clear();
    append_overlay_snapshot(snapshot, figure);
}

void DataInteraction::append_overlay_snapshot(const OverlaySnapshot& snapshot, Figure& figure)
{
    // Legends first: they do not depend on markers or annotations.
    {
        const auto   fig_id = reinterpret_cast<uintptr_t>(&figure);
        const size_t n2d    = figure.axes().size();
        for (const auto& le : snapshot.legends)
        {
            AxesBase* ax = nullptr;
            if (le.axes_index < n2d)
                ax = figure.axes_mut()[le.axes_index].get();
            else if (le.axes_index - n2d < figure.all_axes().size())
                ax = figure.all_axes_mut()[le.axes_index - n2d].get();
            if (!ax)
                continue;
            legend_.set_drag_offset(fig_id, le.axes_index, le.dx, le.dy);
            // An automatic legend keeps the strip it has (legend_layout::
            // auto_outside): reserve a token strip so the first layout puts
            // it outside again whatever part of the data is in view.
            if (le.outside && figure.legend().position == LegendPosition::Best
                && !(ax->outside_legend_area().w > 0.0f))
                ax->set_viewport(Rect{0.0f, 0.0f, 100.0f, 100.0f}, 1.0f);
        }
    }

    // Helper: resolve an axes index to a pointer
    auto resolve_axes_ptr = [&](size_t idx) -> const Axes*
    {
        if (idx < figure.axes().size() && figure.axes()[idx])
            return figure.axes()[idx].get();
        return nullptr;
    };

    // Restore markers
    for (const auto& me : snapshot.markers)
    {
        if (me.is_3d)
        {
            const Axes3D* axes3d_ptr = nullptr;
            if (me.axes_index < figure.all_axes().size())
                axes3d_ptr = dynamic_cast<const Axes3D*>(figure.all_axes()[me.axes_index].get());
            const Series* series_ptr = nullptr;
            if (axes3d_ptr)
            {
                if (me.series_index >= 0
                    && static_cast<size_t>(me.series_index) < axes3d_ptr->series().size())
                {
                    series_ptr = axes3d_ptr->series()[static_cast<size_t>(me.series_index)].get();
                }
                else
                {
                    for (const auto& sp : axes3d_ptr->series())
                    {
                        if (sp && sp->label() == me.series_label)
                        {
                            series_ptr = sp.get();
                            break;
                        }
                    }
                }
            }
            markers_.add_3d(static_cast<float>(me.data_x),
                            static_cast<float>(me.data_y),
                            me.data_z,
                            series_ptr,
                            me.point_index,
                            axes3d_ptr);
            continue;
        }

        // Find the series by index first, then fall back to label match.
        const Series* series_ptr = nullptr;
        const Axes*   axes_ptr   = resolve_axes_ptr(me.axes_index);
        if (axes_ptr)
        {
            const size_t n_left = axes_ptr->series().size();
            const Axes*  twin   = axes_ptr->twin();
            if (me.series_index >= 0 && static_cast<size_t>(me.series_index) < n_left)
            {
                series_ptr = axes_ptr->series()[static_cast<size_t>(me.series_index)].get();
            }
            else if (me.series_index >= 0 && twin
                     && static_cast<size_t>(me.series_index) - n_left < twin->series().size())
            {
                // On the right Y axis (twinx): counted after the host's series.
                axes_ptr   = twin;
                series_ptr = twin->series()[static_cast<size_t>(me.series_index) - n_left].get();
            }
            if (!series_ptr)
            {
                for (const Axes* side : {axes_ptr, twin})
                {
                    if (!side || series_ptr)
                        continue;
                    for (const auto& sp : side->series())
                    {
                        if (sp->label() == me.series_label)
                        {
                            series_ptr = sp.get();
                            axes_ptr   = side;
                            break;
                        }
                    }
                }
            }
        }
        else
        {
            // Search all axes for the series
            for (const auto& ax : figure.axes())
            {
                if (!ax)
                    continue;
                for (const auto& sp : ax->series())
                {
                    if (sp->label() == me.series_label)
                    {
                        series_ptr = sp.get();
                        axes_ptr   = ax.get();
                        break;
                    }
                }
                if (series_ptr)
                    break;
            }
        }
        add_marker(me.data_x, me.data_y, series_ptr, me.point_index, axes_ptr);
    }

    // Restore annotations
    for (const auto& ae : snapshot.annotations)
    {
        if (ae.text.empty())
            continue;
        const Axes* axes_ptr = resolve_axes_ptr(ae.axes_index);
        size_t      idx      = annotations_.add(ae.data_x, ae.data_y, axes_ptr);
        auto&       ann      = annotations_.annotations_mut()[idx];
        ann.text             = ae.text;
        ann.color            = ae.color;
        ann.text_color       = ae.text_color;
        ann.offset_x         = ae.offset_x;
        ann.offset_y         = ae.offset_y;
        ann.editing          = false;
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
