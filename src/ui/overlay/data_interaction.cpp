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
    #include "core/series_columns.hpp"
    #include "core/state_strips.hpp"
    #include "nearest_search.hpp"
    #include "axes3d_pick.hpp"
    #include "canvas_overlay_layer.hpp"
    #include "crosshair_mapping.hpp"
    #include "doc/doc_state.hpp"
    #include "series_probe.hpp"
    #include "marker_actions.hpp"
    #include "marked_events.hpp"
    #include "measure_math.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

namespace
{
constexpr int SHIFT_MOD = 0x0001;   // GLFW_MOD_SHIFT

// Keeps what is drawn to `dl` inside the pane of `figure`: with a scrolled page of
// plots the overlays would reach over the tab strip or a panel below the plots.
class PaneClip
{
   public:
    PaneClip(ImDrawList* dl, const Figure* figure) : dl_(figure ? dl : nullptr)
    {
        if (!dl_)
            return;
        const Rect area = ui::figure_area(figure);
        dl_->PushClipRect(ImVec2(area.x, area.y), ImVec2(area.x + area.w, area.y + area.h), true);
    }
    ~PaneClip()
    {
        if (dl_)
            dl_->PopClipRect();
    }
    PaneClip(const PaneClip&)            = delete;
    PaneClip& operator=(const PaneClip&) = delete;

   private:
    ImDrawList* dl_;
};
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

    data::SampleView x_data;
    data::SampleView y_data;
    size_t           count = 0;

    if (auto* ls = dynamic_cast<const LineSeries*>(series))
    {
        x_data = x_samples(*ls);
        y_data = y_samples(*ls);
        count  = ls->point_count();
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(series))
    {
        x_data = x_samples(*sc);
        y_data = y_samples(*sc);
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
    const double abs_x = x_data[point_index] + series->x_offset();
    float        dy_dx = 0.0f;
    const bool   dy_dx_valid =
        measure::point_derivative(*series,
                                  point_index,
                                  dy_dx,
                                  measure::slope_half_window(target_axes, abs_x));
    const double abs_y = y_data[point_index] + series->y_offset();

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

// Objects can die between frames (undo, another window's ops): drop the state
// that names them, so DataInteraction keeps working with live objects only,
// without the caller having to notify it.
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

void DataInteraction::update(const CursorReadout& pointer, Figure& figure, Figure* pointed)
{
    drop_dead_targets();
    CursorReadout cursor = pointer;
    if (hover_suppressed_)
    {
        cursor.valid   = false;
        cursor.over_3d = false;
    }
    last_cursor_    = cursor;
    last_figure_    = &figure;
    pointer_figure_ = pointed ? pointed : &figure;
    Figure& hovered = *pointer_figure_;

    // Keep live marker coordinates, labels, colors, and derivatives synced with data edits.
    const size_t tips = markers_.count();
    markers_.refresh_from_series();
    if (markers_.count() != tips)
        drag_marker_ = -1;   // indices shifted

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

    for (auto& axes_ptr : hovered.axes())
    {
        if (try_axes_hit(axes_ptr.get()))
            break;
    }
    if (!active_axes_ && !active_axes3d_)
    {
        for (auto& axes_ptr : hovered.all_axes())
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

    if (!std::exchange(tool_asked_, false) && !drag_pending_)
    {
        // The tool that wanted a sample is not used any more.
        tool_search_.cancel();
        snap_pending_ = false;
    }
    if (drag_pending_)
        drag_marker_to(drag_pending_->first, drag_pending_->second, false);

    // Run nearest-point query (skip when pointer is outside the plot/window)
    if (cursor.valid)
        find_nearest(cursor, hovered);
    else
    {
        nearest_ = {};
        search_.cancel();
    }
}

bool DataInteraction::refresh_pointer_state(double screen_x, double screen_y, bool search)
{
    // A click acts on the pane it is in, also before that one is active.
    if (pointer_figure_)
        last_figure_ = pointer_figure_;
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
    if (search)
        find_nearest(cursor, *last_figure_, true);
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
    if (const auto move = legend_.take_move(fig_id))
        legend_moved(figure, *move);
}

void DataInteraction::legend_moved(Figure& figure, const LegendInteraction::Move& move)
{
    if (undo_mgr_)
        undo_mgr_->begin_group("Move legend");
    if (move.pulled_in)
        edit(undo_mgr_,
             figure,
             "Move legend",
             [&] { figure.legend().position = LegendPosition::TopLeft; });
    if (!undo_mgr_)
        return;
    const StepFigure on  = step_figure(&figure);
    const auto       put = [this, alive = alive_.watch(), on, move](bool moved)
    {
        if (alive.expired())
            return;
        if (Figure* fig = resolve(on, last_figure_))
            legend_.set_drag_offset(reinterpret_cast<uintptr_t>(fig),
                                    move.axes_index,
                                    moved ? move.to_dx : move.from_dx,
                                    moved ? move.to_dy : move.from_dy);
    };
    undo_mgr_->push(about_figure(
        on.id,
        UndoAction{"Move legend", [put] { put(false); }, [put] { put(true); }, &UI_STATE_OWNER}));
    undo_mgr_->end_group();
}

void DataInteraction::draw_pinned_overlays(Figure& figure, ImDrawList* dl)
{
    const PaneClip clip(dl, &figure);
    offview_hints_drawn_ += draw_offview_hints(figure, dl);

    if (const CursorPair* pair = cursors_of(figure))
        cursor_overlay_.draw(figure, *pair, axis_link_mgr_, compare_.mode(), cursors_editing_, dl);
    draw_mark(figure, dl);

    // Draw markers (data tips) — always visible, even when cursor is outside the figure.
    // Each marker is drawn using its owning axes' viewport and limits so that
    // markers stay in their correct subplot regardless of cursor position.
    if (!markers_.markers().empty())
    {
        for (Axes* axes_ptr : axes_with_twins(figure))
            markers_.draw(AxisMapping(*axes_ptr), 1.0f, axes_ptr, dl);
        for (auto& axes_ptr : figure.all_axes())
        {
            if (auto* axes3d = dynamic_cast<Axes3D*>(axes_ptr.get()))
                markers_.draw_3d(*axes3d, 1.0f, dl);
        }
        draw_marker_deltas(figure, dl);
    }

    for (auto& axes_ptr : figure.axes())
    {
        if (axes_ptr)
            annotations_.draw(AxisMapping(*axes_ptr), 1.0f, axes_ptr.get(), dl);
        // The region selection stays on the plot where it was started.
        if (axes_ptr && axes_ptr.get() == region_axes_
            && (region_.is_dragging() || region_.has_selection()))
        {
            const PaneClip roi_clip(ui::canvas_overlay_draw_list(), &figure);
            const ImVec2   size = ImGui::GetIO().DisplaySize;
            region_.set_several_plots(
                events::plots_with_x_of(figure, *axes_ptr, axis_link_mgr_).size() > 1);
            region_.draw(AxisMapping(*axes_ptr), size.x, size.y);
        }
    }

    // The crosshair is in another pane: its place on the axes linked to that one.
    if (!axis_link_mgr_ || &figure == (pointer_figure_ ? pointer_figure_ : last_figure_))
        return;
    for (auto& axes_ptr : figure.axes())
    {
        const Axes*        ax     = axes_ptr.get();
        const SharedCursor cursor = axis_link_mgr_->shared_cursor_for(ax);
        if (!cursor.valid || cursor.source_axes == ax)
            continue;
        const auto at = [&](LinkAxis dim, double value)
        {
            const auto peers = axis_link_mgr_->linked_peers(ax, dim);
            return std::find(peers.begin(), peers.end(), cursor.source_axes) != peers.end()
                       ? value
                       : std::numeric_limits<double>::quiet_NaN();
        };
        crosshair_.draw_linked(*ax,
                               at(LinkAxis::X, cursor.data_x),
                               at(LinkAxis::Y, cursor.data_y),
                               dl);
    }
}

void DataInteraction::draw_overlays(float       window_width,
                                    float       window_height,
                                    Figure*     current_figure,
                                    ImDrawList* dl)
{
    // Removals at the last frame's end run before this frame's update():
    // drop their tips here too, so a gone series' tooltip never shows.
    drop_dead_targets();
    Figure* overlay_figure = current_figure ? current_figure : last_figure_;
    if (current_figure)
        last_figure_ = current_figure;

    Figure* const hovered = pointer_figure_ ? pointer_figure_ : overlay_figure;

    // Draw legend interaction for each axes (gated on figure legend visibility)
    offview_hints_drawn_ = 0;
    offview_.begin_frame();
    cursor_overlay_.begin_frame();
    if (overlay_figure)
    {
        draw_legend_for_figure(*overlay_figure);
        draw_pinned_overlays(*overlay_figure, dl);
    }

    // 3D spike lines under the tooltip and data tips' readouts.
    spikes3d_drawn_ = draw_spikes_3d(dl);

    // Draw crosshair: use multi-axes mode if figure has multiple axes
    {
        const PaneClip      clip(dl, hovered);
        const CursorReadout cross = crosshair_cursor();
        if (hovered && hovered->axes().size() > 1)
        {
            crosshair_.draw_all_axes(cross, *hovered, axis_link_mgr_, dl);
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
    }

    // Compare-at-X readout with the crosshair: one tooltip listing every
    // series at the cursor X.  Hidden (like the tooltip) under an open popup.
    compare_drawn_ = false;
    compare_.begin_frame();
    if (crosshair_.enabled() && compare_.enabled() && !compare_suppressed_ && active_axes_
        && last_cursor_.valid && hovered
        && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    {
        compare_drawn_ = compare_.draw(last_cursor_,
                                       *hovered,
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
        if (hovered)
        {
            bool any = false;
            for (const auto& a : hovered->all_axes())
            {
                if (!a || a->viewport().h <= 0.0f)
                    continue;
                top = any ? std::min(top, a->viewport().y) : a->viewport().y;
                any = true;
            }
            for (const auto& a : hovered->axes())
            {
                if (!a || a->viewport().h <= 0.0f)
                    continue;
                top = any ? std::min(top, a->viewport().y) : a->viewport().y;
                any = true;
            }
        }
        tooltip_.set_top_limit(top);
        tooltip_.draw(hover_box_hidden_by_tip() ? NearestPointResult{} : nearest_,
                      window_width,
                      window_height,
                      dl);
    }
}

bool DataInteraction::hover_box_hidden_by_tip()
{
    if (tip_shown_at_
        && (tip_shown_at_->first != last_cursor_.screen_x
            || tip_shown_at_->second != last_cursor_.screen_y))
        tip_shown_at_.reset();   // the pointer moved
    return tip_shown_at_
           || std::any_of(markers_.markers().begin(),
                          markers_.markers().end(),
                          [this](const DataMarker& m)
                          {
                              return m.series.is(nearest_.series)
                                     && m.point_index == nearest_.point_index
                                     && nearest_.kind != HoverHitKind::Segment
                                     && nearest_.kind != HoverHitKind::Band;
                          });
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
        constexpr float len    = 17.0f;
        constexpr float half   = 7.0f;
        constexpr float notch  = 4.5f;
        const float     hw     = vp.w * 0.5f - margin;
        const float     hh     = vp.h * 0.5f - margin;
        for (const offview::Target& t : r.targets)
        {
            const double tx = vp.x + t.fx * vp.w;
            const double ty = vp.y + (1.0 - t.fy) * vp.h;
            float        dx = static_cast<float>(tx - mid.x);
            float        dy = static_cast<float>(ty - mid.y);
            // Out of view to one side only: straight up, down, left or right.
            if (t.fx >= 0.0 && t.fx <= 1.0)
                dx = 0.0f;
            else if (t.fy >= 0.0 && t.fy <= 1.0)
                dy = 0.0f;
            const float n = std::sqrt(dx * dx + dy * dy);
            if (!(n > 0.0f) || !std::isfinite(n))
                continue;
            dx /= n;
            dy /= n;
            const float s = std::min(std::abs(dx) > 1e-6f ? hw / std::abs(dx) : 1e9f,
                                     std::abs(dy) > 1e-6f ? hh / std::abs(dy) : 1e9f);
            ImVec2 tip(mid.x + dx * s, mid.y + dy * s);
            if (dx == 0.0f)
                tip.x = std::clamp(static_cast<float>(tx), mid.x - hw, mid.x + hw);
            else if (dy == 0.0f)
                tip.y = std::clamp(static_cast<float>(ty), mid.y - hh, mid.y + hh);
            const ImVec2 base(tip.x - dx * len, tip.y - dy * len);
            const ImVec2 in(base.x + dx * notch, base.y + dy * notch);
            const ImVec2 p1(base.x - dy * half, base.y + dx * half);
            const ImVec2 p2(base.x + dy * half, base.y - dx * half);
            const ImU32  fill =
                ImGui::ColorConvertFloat4ToU32(ImVec4(t.color.r, t.color.g, t.color.b, 0.95f));
            dl->AddTriangleFilled(tip, p1, in, fill);
            dl->AddTriangleFilled(tip, in, p2, fill);
            const ImVec2 outline[] = {tip, p1, in, p2};
            dl->AddPolyline(outline,
                            4,
                            ImGui::ColorConvertFloat4ToU32(
                                ImVec4(c.bg_primary.r, c.bg_primary.g, c.bg_primary.b, 0.9f)),
                            ImDrawFlags_Closed,
                            1.0f);
        }

        // One line in the middle of the plot: what happened and the way back.
        const std::string key  = fit_key_ ? fit_key_() : "A";
        const std::string hint = "No data in view \xc2\xb7 "
                                 + (key.empty() ? "double-click" : "press " + key) + " to fit";
        const ImVec2 ts  = ImGui::CalcTextSize(hint.c_str());
        const float  pad = 8.0f;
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
                    hint.c_str());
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
    // They hold copies of samples, of a figure that may go now.
    search_.cancel();
    tool_search_.cancel();
    if (!fig)
    {
        last_figure_    = nullptr;
        pointer_figure_ = nullptr;
        active_axes_    = nullptr;
        active_axes3d_  = nullptr;
        region_axes_    = nullptr;
        region_.set_target_axes(nullptr);
        nearest_ = {};
        markers_.clear();
        annotations_.clear();
        drag_marker_ = -1;
        cursors_.clear();
        cursor_drag_.reset();
        return;
    }

    std::erase_if(cursors_, [fig](const FigureCursors& c) { return c.figure == fig; });
    if (cursor_drag_ && !cursors_owned_by(cursor_drag_->owner))
        cursor_drag_.reset();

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

    if (last_figure_ == fig || pointer_figure_ == fig)
    {
        last_figure_    = last_figure_ == fig ? nullptr : last_figure_;
        pointer_figure_ = nullptr;
        active_axes_    = nullptr;
        active_axes3d_  = nullptr;
        region_axes_    = nullptr;
        region_.set_target_axes(nullptr);
        nearest_ = {};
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
                                  SeriesKey         series)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const std::optional<DataMarker> live = rebind_tip(snap, series, *fig);
    if (live && marker_in_figure(*live, *fig))
        markers_.insert(hint, *live);
}

void DataInteraction::take_tip(const StepFigure& on,
                               size_t            hint,
                               const DataMarker& snap,
                               SeriesKey         series)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const Series* s = find_series_by_id(*fig, series);
    if (!s)
        return;
    const DataMarker* m = markers_.marker(hint);
    if (m && m->series.is(s) && m->sample() == snap.sample())
    {
        markers_.remove(hint);
        return;
    }
    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker* t = markers_.marker(i);
        if (t && t->series.is(s) && t->sample() == snap.sample())
        {
            markers_.remove(i);
            return;
        }
    }
}

void DataInteraction::move_tip(const StepFigure& on,
                               size_t            hint,
                               SeriesKey         series,
                               std::uint64_t     from,
                               std::uint64_t     to)
{
    const Figure* fig = resolve(on, last_figure_);
    if (!fig)
        return;
    const Series* s = find_series_by_id(*fig, series);
    if (!s)
        return;
    const DataMarker* m = markers_.marker(hint);
    if (m && m->series.is(s) && m->sample() == from)
    {
        markers_.move_to_sample(hint, to);
        return;
    }
    for (size_t i = 0; i < markers_.count(); ++i)
    {
        const DataMarker* t = markers_.marker(i);
        if (t && t->series.is(s) && t->sample() == from)
        {
            markers_.move_to_sample(i, to);
            return;
        }
    }
}

UndoAction DataInteraction::tip_step(std::string       label,
                                     bool              pin,
                                     size_t            idx,
                                     const DataMarker& snap)
{
    const SeriesKey  sid(snap);
    const StepFigure on    = step_figure(last_figure_);
    const auto       alive = alive_.watch();
    auto             take  = [this, alive, on, idx, snap, sid]()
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
        return about_figure(on.id, UndoAction{std::move(label), take, restore, &UI_STATE_OWNER});
    return about_figure(on.id, UndoAction{std::move(label), restore, take, &UI_STATE_OWNER});
}

void DataInteraction::remove_tip(size_t idx)
{
    const DataMarker* m = markers_.marker(idx);
    if (!m)
        return;
    const DataMarker snap = *m;
    markers_.remove(idx);
    if (undo_mgr_)
        undo_mgr_->push(tip_step("Remove data tip", false, idx, snap));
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
    // Its text and offset may have changed since: only the anchor is compared.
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

DataInteraction::AnnotationPlace DataInteraction::annotation_place(const Annotation& a)
{
    AnnotationPlace place{step_figure(last_figure_), 0};
    // capture_document gives the axes their node ids.
    if (const Axes* ax = a.axes.get(); ax && last_figure_ && undo_mgr_)
    {
        doc::capture_document(*last_figure_);
        place.axes_node = ax->node_id();
    }
    return place;
}

void DataInteraction::push_annotation_step(std::string               label,
                                           const AnnotationPlace&    place,
                                           size_t                    idx,
                                           std::optional<Annotation> before,
                                           std::optional<Annotation> after)
{
    if (!undo_mgr_)
        return;
    const auto change =
        [this, alive = alive_.watch(), place, idx](const std::optional<Annotation>& from,
                                                   const std::optional<Annotation>& to)
    {
        if (alive.expired())
            return;
        if (from)
            take_annotation(place.figure, idx, *from, place.axes_node);
        if (to)
            restore_annotation(place.figure, idx, *to, place.axes_node);
    };
    undo_mgr_->push(about_figure(place.figure.id,
                                 UndoAction{std::move(label),
                                            [change, before, after]() { change(after, before); },
                                            [change, before, after]() { change(before, after); },
                                            &UI_STATE_OWNER}));
}

void DataInteraction::set_undo_manager(UndoManager* um)
{
    undo_mgr_ = um;
    annotations_.set_on_edited(
        [this](size_t                           idx,
               const std::optional<Annotation>& before,
               const std::optional<Annotation>& after)
        {
            push_annotation_step(!before  ? "Add annotation"
                                 : !after ? "Remove annotation"
                                          : "Edit annotation",
                                 edited_place_,
                                 idx,
                                 before,
                                 after);
        });
}

float DataInteraction::select_radius() const
{
    return 30.0f * (theme_mgr_ ? std::max(1.0f, theme_mgr_->ui_scale()) : 1.0f);
}

int DataInteraction::marker_at(double screen_x, double screen_y) const
{
    Axes* const axes = active_axes_.get();
    for (const Axes* side : {axes, axes ? axes->twin() : nullptr})
    {
        if (!side)
            continue;
        const int hit = markers_.hit_test(static_cast<float>(screen_x),
                                          static_cast<float>(screen_y),
                                          AxisMapping(*side),
                                          10.0f,
                                          side);
        if (hit >= 0)
            return hit;
    }
    return -1;
}

bool DataInteraction::try_toggle_datatip_at_nearest()
{
    if (!nearest_.found || nearest_.distance_px > select_radius())
        return false;
    if (nearest_.kind == HoverHitKind::Gap || nearest_.kind == HoverHitKind::State)
        return false;   // nothing drawn there to pin a tip on, or no y value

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

    // A series on the right Y axis: the tip goes on that axis, in its units.
    const Axes* const axes = nearest_.axes ? nearest_.axes.get() : active_axes_.get();
    if (active_axes_ && nearest_.kind != HoverHitKind::Vertex && nearest_.kind != HoverHitKind::Bar
        && nearest_.kind != HoverHitKind::Bin && nearest_.kind != HoverHitKind::Box
        && nearest_.kind != HoverHitKind::Violin)
    {
        // Between samples / inside an image / on a contour: pin a data tip at
        // the picked position (no stored sample to toggle).
        markers_.add(nearest_.data_x,
                     nearest_.data_y,
                     nearest_.series,
                     nearest_.point_index,
                     axes,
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
                                                  axes,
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
    refresh_pointer_state(screen_x, screen_y, button == 0);
    click_changed_tip_ = false;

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
                remove_tip(static_cast<size_t>(marker_hit));
                return true;
            }
        }
        else if (active_axes_)
        {
            int marker_hit = marker_at(screen_x, screen_y);
            if (marker_hit >= 0)
            {
                click_marker(static_cast<size_t>(marker_hit), mods);
                return true;
            }
        }

        const size_t before = markers_.count();
        if (try_toggle_datatip_at_nearest())
        {
            click_changed_tip_ = undo_mgr_ != nullptr;
            click_revision_    = undo_mgr_ ? undo_mgr_->revision() : 0;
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
        // Click on empty canvas: drop the tip selection (arrow keys pan again)
        // and the selected series.  A state strip or a gap in a line pins no tip,
        // but a click there is on the series.
        if (!(mods & SHIFT_MOD))
        {
            markers_.clear_selection();
            const bool on_series = nearest_.found && nearest_.distance_px <= select_radius();
            if (!on_series && on_series_deselected_)
                on_series_deselected_();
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
                remove_tip(static_cast<size_t>(idx));
                return true;
            }
        }
        else if (active_axes_)
        {
            int idx = marker_at(screen_x, screen_y);
            if (idx >= 0)
            {
                remove_tip(static_cast<size_t>(idx));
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

    if (nearest_.found && nearest_.distance_px <= select_radius())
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
                remove_tip(static_cast<size_t>(marker_hit));
                return true;
            }
        }
        else if (active_axes_)
        {
            int marker_hit = marker_at(screen_x, screen_y);
            if (marker_hit >= 0)
            {
                remove_tip(static_cast<size_t>(marker_hit));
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
                remove_tip(static_cast<size_t>(idx));
                return true;
            }
        }
        else if (active_axes_)
        {
            int idx = marker_at(screen_x, screen_y);
            if (idx >= 0)
            {
                remove_tip(static_cast<size_t>(idx));
                return true;
            }
        }
    }

    return false;
}

bool DataInteraction::take_back_click_tip()
{
    // Only while that click's undo step is still the newest one.
    if (!std::exchange(click_changed_tip_, false) || !undo_mgr_
        || undo_mgr_->revision() != click_revision_)
        return false;
    return undo_mgr_->undo();
}

void DataInteraction::click_marker(size_t idx, int mods)
{
    click_changed_tip_  = false;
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
        remove_tip(idx);
        return;
    }
    markers_.select_only(idx);
}

bool DataInteraction::begin_marker_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    refresh_pointer_state(screen_x, screen_y, false);
    if (!active_axes_ || active_axes3d_)
        return false;
    const int hit = marker_at(screen_x, screen_y);
    if (hit < 0)
        return false;
    const DataMarker* m = markers_.marker(static_cast<size_t>(hit));
    if (!m || !m->series || m->is_3d)
        return false;
    drag_marker_       = hit;
    drag_start_sample_ = m->sample();
    return true;
}

void DataInteraction::update_marker_drag(double screen_x, double screen_y)
{
    drop_dead_targets();
    drag_marker_to(screen_x, screen_y, false);
}

void DataInteraction::drag_marker_to(double screen_x, double screen_y, bool now)
{
    tool_asked_ = true;
    drag_pending_.reset();
    DataMarker* m =
        drag_marker_ >= 0 ? markers_.marker(static_cast<size_t>(drag_marker_)) : nullptr;
    if (!m || !m->series || !m->axes)
        return;
    std::optional<size_t> idx;
    if (measure::slides_along_x(*m->series.get()))
        idx =
            measure::drag_index(*m->series.get(), AxisMapping(*m->axes.get()), screen_x, screen_y);
    else if (const NearestFound* found =
                 tool_search_.find(make_nearest_query(*m->axes.get(),
                                                      static_cast<float>(screen_x),
                                                      static_cast<float>(screen_y),
                                                      0.0f,
                                                      m->series.get()),
                                   now))
    {
        if (found->vertex.found)
            idx = found->vertex.point_index;
    }
    else
        drag_pending_ = {screen_x, screen_y};
    if (idx && *idx != m->point_index)
        markers_.move_to_point(static_cast<size_t>(drag_marker_), *idx);
}

void DataInteraction::end_marker_drag(double screen_x, double screen_y, bool moved, int mods)
{
    drop_dead_targets();
    if (moved && drag_pending_)
        drag_marker_to(screen_x, screen_y, true);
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
        if (const DataMarker* m = markers_.marker(uidx); m && m->sample() != drag_start_sample_)
        {
            const std::uint64_t from = drag_start_sample_;
            const std::uint64_t to   = m->sample();
            // The series is live here; the step holds its id, not the pointer.
            const SeriesKey  sid(*m);
            const StepFigure on    = step_figure(last_figure_);
            const auto       alive = alive_.watch();
            undo_mgr_->push(about_figure(on.id,
                                         UndoAction{"Move data tip",
                                                    [this, alive, on, uidx, sid, from, to]()
                                                    {
                                                        if (alive.expired())
                                                            return;
                                                        move_tip(on, uidx, sid, to, from);
                                                    },
                                                    [this, alive, on, uidx, sid, from, to]()
                                                    {
                                                        if (alive.expired())
                                                            return;
                                                        move_tip(on, uidx, sid, from, to);
                                                    },
                                                    &UI_STATE_OWNER}));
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
        markers_.move_to_sample(static_cast<size_t>(drag_marker_), drag_start_sample_);
    drag_marker_ = -1;
    drag_pending_.reset();
}

measure::SnapPoint DataInteraction::snap_to_data(const Axes& axes,
                                                 double      x,
                                                 double      y,
                                                 double      radius_px,
                                                 bool        now)
{
    tool_asked_               = true;
    const NearestFound* found = tool_search_.find(make_nearest_query(axes,
                                                                     static_cast<float>(x),
                                                                     static_cast<float>(y),
                                                                     static_cast<float>(radius_px)),
                                                  now);
    snap_pending_             = found == nullptr;
    measure::SnapPoint snap;
    if (!found || !found->vertex.found)
        return snap;
    const NearestHit& hit = found->vertex;
    snap.distance_px      = std::sqrt(hit.distance2);
    snap.found            = snap.distance_px <= radius_px;
    snap.x                = hit.data_x;
    snap.y                = hit.data_y;
    snap.axes             = hit.axes == 0 ? &axes : axes.twin();
    snap.series           = snap.axes->series()[static_cast<size_t>(hit.series_index)].get();
    snap.index            = hit.point_index;
    return snap;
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
        SeriesKey     sid;
        std::uint64_t from;
        std::uint64_t to;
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
                const std::uint64_t from = m->sample();
                markers_.move_to_point(i, *next);
                tip_shown_at_ = {last_cursor_.screen_x, last_cursor_.screen_y};
                moves.push_back({i, SeriesKey(*m), from, m->sample()});
            }
        }
    }
    if (undo_mgr_ && !moves.empty())
    {
        const auto       alive = alive_.watch();
        const StepFigure on    = step_figure(last_figure_);
        undo_mgr_->push(
            about_figure(on.id,
                         UndoAction{"Step data tip",
                                    [this, alive, on, moves]()
                                    {
                                        if (alive.expired())
                                            return;
                                        for (auto it = moves.rbegin(); it != moves.rend(); ++it)
                                            move_tip(on, it->idx, it->sid, it->to, it->from);
                                    },
                                    [this, alive, on, moves]()
                                    {
                                        if (alive.expired())
                                            return;
                                        for (const auto& mv : moves)
                                            move_tip(on, mv.idx, mv.sid, mv.from, mv.to);
                                    },
                                    &UI_STATE_OWNER}));
    }
    return any;
}

// ─── Cursors A and B ────────────────────────────────────────────────────────

DataInteraction::FigureCursors* DataInteraction::cursors_owned_by(const Figure* figure)
{
    const auto it = std::ranges::find(cursors_, figure, &FigureCursors::figure);
    return it != cursors_.end() ? &*it : nullptr;
}

const CursorPair* DataInteraction::cursors_of(const Figure& figure) const
{
    for (const FigureCursors& c : cursors_)
        if (c.figure == &figure && c.pair.any())
            return &c.pair;
    for (const FigureCursors& c : cursors_)
        if (c.figure != &figure && c.pair.any() && c.pair.home
            && cursors::reference_axes(figure, c.pair, axis_link_mgr_))
            return &c.pair;
    return nullptr;
}

std::optional<CursorRange> DataInteraction::cursor_range(const Figure& figure) const
{
    const CursorPair* pair = cursors_of(figure);
    return pair ? cursors::between(figure, *pair, axis_link_mgr_) : std::nullopt;
}

bool DataInteraction::clear_cursors(const Figure& figure)
{
    const CursorPair* pair = cursors_of(figure);
    if (!pair)
        return false;
    std::erase_if(cursors_, [pair](const FigureCursors& c) { return &c.pair == pair; });
    cursor_drag_.reset();
    return true;
}

std::optional<CursorId> DataInteraction::cursor_at(const Figure& figure,
                                                   const Axes&   axes,
                                                   double        screen_x,
                                                   double        reach_px) const
{
    const CursorPair* pair = cursors_of(figure);
    if (!pair)
        return std::nullopt;
    const std::vector<const Axes*> crossed = cursors::crossed_axes(figure, *pair, axis_link_mgr_);
    if (std::ranges::find(crossed, &axes) == crossed.end())
        return std::nullopt;
    const AxisMapping       map(axes);
    std::optional<CursorId> hit;
    double                  nearest = reach_px;
    // Of two at the same distance, the one used last.
    const CursorId other = pair->active == CursorId::A ? CursorId::B : CursorId::A;
    for (const CursorId id : {other, pair->active})
        if (const auto& c = pair->at(id); c && map.x_drawable(c->x))
            if (const double d = std::abs(map.to_screen_x(c->x) - screen_x); d <= nearest)
            {
                nearest = d;
                hit     = id;
            }
    return hit;
}

// A plot with another x axis than the cursors have takes those of its figure over.
DataInteraction::FigureCursors& DataInteraction::cursors_for(const Figure& figure, const Axes& axes)
{
    if (const CursorPair* pair = cursors_of(figure); pair && fits(figure, *pair, axes))
        for (FigureCursors& c : cursors_)
            if (&c.pair == pair)
                return c;
    if (FigureCursors* own = cursors_owned_by(&figure))
        return *own;
    return cursors_.emplace_back(FigureCursors{&figure, {}});
}

bool DataInteraction::fits(const Figure& figure, const CursorPair& pair, const Axes& axes) const
{
    const Axes* ref = cursors::reference_axes(figure, pair, axis_link_mgr_);
    return pair.any() && ref && cursors::same_x(*ref, axes, axis_link_mgr_);
}

void DataInteraction::put_cursor_a(const Figure& figure,
                                   const Axes&   axes,
                                   double        x,
                                   const Series* series)
{
    drop_dead_targets();
    CursorPair& pair = cursors_for(figure, axes).pair;
    if (!fits(figure, pair, axes))
    {
        pair      = {};
        pair.home = &axes;
    }
    pair.a      = TimeCursor{x, series};
    pair.active = CursorId::A;
}

void DataInteraction::mark_x(const Axes* axes, double x)
{
    mark_ = {};
    if (!axes)
        return;
    mark_.home = axes;
    mark_.a    = TimeCursor{x, {}};
}

void DataInteraction::draw_mark(const Figure& figure, ImDrawList* dl) const
{
    if (!mark_.a || !dl)
        return;
    const float scale = ui::overlay_scale();
    for (const Axes* axes : cursors::crossed_axes(figure, mark_, axis_link_mgr_))
    {
        const Rect&       vp = axes->viewport();
        const AxisMapping map(*axes);
        if (!map.x_drawable(mark_.a->x))
            continue;
        const auto x = static_cast<float>(map.to_screen_x(mark_.a->x));
        if (x >= vp.x && x <= vp.x + vp.w)
            dl->AddLine(ImVec2(x, vp.y),
                        ImVec2(x, vp.y + vp.h),
                        ui::to_imu32(ui::theme().accent),
                        1.5f * scale);
    }
}

void DataInteraction::press_cursor(const Figure& figure,
                                   const Axes&   axes,
                                   double        screen_x,
                                   double        screen_y,
                                   double        reach_px,
                                   bool          free)
{
    drop_dead_targets();
    FigureCursors& own = cursors_for(figure, axes);
    CursorDrag     drag{.owner = own.figure, .axes = &axes, .before = own.pair};
    CursorPair&    pair = own.pair;
    if (!fits(figure, pair, axes))
    {
        pair      = {};
        pair.home = &axes;
    }
    drag.press_x = screen_x;
    drag.reach   = reach_px;
    if (const auto taken = cursor_at(figure, axes, screen_x, reach_px * 0.5))
    {
        pair.active  = *taken;
        drag.holding = true;
        drag.offset  = screen_x - AxisMapping(axes).to_screen_x(pair.at(*taken)->x);
        cursor_drag_ = drag;
        return;
    }
    if (!pair.a)
        pair.active = CursorId::A;
    else if (!pair.b)
        pair.active = CursorId::B;
    drag.fresh   = !pair.at(pair.active);
    cursor_drag_ = drag;
    move_cursor_to(screen_x, screen_y, free, true);
}

void DataInteraction::move_cursor_to(double screen_x, double screen_y, bool free, bool now)
{
    const Axes*    axes = cursor_drag_ ? cursor_drag_->axes.get() : nullptr;
    FigureCursors* own  = cursor_drag_ ? cursors_owned_by(cursor_drag_->owner) : nullptr;
    if (!axes || !own)
        return;
    TimeCursor cursor;
    const Rect vp = axes->viewport();
    // Not out of the plot, where it could not be taken again.
    const double             x = std::clamp(screen_x - cursor_drag_->offset,
                                static_cast<double>(vp.x),
                                static_cast<double>(vp.x + vp.w));
    const measure::SnapPoint snap =
        free ? measure::SnapPoint{} : snap_to_data(*axes, x, screen_y, cursor_drag_->reach, now);
    if (snap.found)
    {
        cursor.x      = snap.x;
        cursor.series = snap.series;
    }
    else
        cursor.x = AxisMapping(*axes).to_data_x(x);
    own->pair.at(own->pair.active) = cursor;
}

void DataInteraction::drag_cursor(double screen_x, double screen_y, bool free)
{
    if (!cursor_drag_)
        return;
    // A click on a line picks that cursor and leaves it where it is.
    if (cursor_drag_->holding && std::abs(screen_x - cursor_drag_->press_x) < 3.0)
        return;
    cursor_drag_->holding = false;
    move_cursor_to(screen_x, screen_y, free, false);
}

void DataInteraction::end_cursor_drag(double screen_x, double screen_y, bool free)
{
    if (!cursor_drag_)
        return;
    if (!cursor_drag_->holding)
        move_cursor_to(screen_x, screen_y, free, true);
    cursor_placed_ = cursor_placed_ || cursor_drag_->fresh;
    cursor_drag_.reset();
}

void DataInteraction::cancel_cursor_drag()
{
    if (!cursor_drag_)
        return;
    if (FigureCursors* own = cursors_owned_by(cursor_drag_->owner))
        own->pair = cursor_drag_->before;
    cursor_drag_.reset();
}

bool DataInteraction::step_cursor(const Figure& figure, int steps, bool to_extremum)
{
    drop_dead_targets();
    const CursorPair* shown = cursors_of(figure);
    if (!shown)
        return false;
    CursorPair* pair = nullptr;
    for (FigureCursors& c : cursors_)
        if (&c.pair == shown)
            pair = &c.pair;
    const Axes* axes   = cursors::reference_axes(figure, *pair, axis_link_mgr_);
    auto&       cursor = pair->at(pair->active);
    if (!axes || !cursor)
        return true;
    if (ImGui::GetCurrentContext() && ImGui::GetIO().KeyShift)
        steps *= 10;
    if (const Series* s = cursors::followed_series(*cursor, *axes))
    {
        if (const auto x = cursors::step(*s, cursor->x, steps, to_extremum))
            *cursor = TimeCursor{*x, s};
    }
    else if (!to_extremum)
    {
        // No curve to follow: a pixel.
        const AxisMapping map(*axes);
        cursor->x = map.to_data_x(map.to_screen_x(cursor->x) + steps);
    }
    return true;
}

bool DataInteraction::set_cursor(const Figure& figure, CursorId id, double x)
{
    drop_dead_targets();
    const CursorPair* shown = cursors_of(figure);
    const Axes* axes = shown ? cursors::reference_axes(figure, *shown, axis_link_mgr_) : nullptr;
    if (!axes || !AxisMapping(*axes).x_drawable(x))
        return false;
    for (FigureCursors& c : cursors_)
        if (&c.pair == shown)
        {
            c.pair.at(id) = TimeCursor{x, {}};
            c.pair.active = id;
        }
    return true;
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
            if (const auto range = region_range(); range && region_action_)
                region_action_(action, *range);
        });
}

std::optional<DataInteraction::RegionRange> DataInteraction::region_range() const
{
    const Axes* axes = region_axes_ ? region_axes_.get() : active_axes_.get();
    if (!axes || !region_.has_selection())
        return std::nullopt;
    return RegionRange{axes, region_.data_x_min(), region_.data_x_max()};
}

void DataInteraction::dismiss_region_select()
{
    region_.dismiss();
    region_axes_ = nullptr;
}

namespace
{
// Whether the segment (x0, y0)-(x1, y1) has a point inside the rectangle.
bool segment_in_rect(double x0,
                     double y0,
                     double x1,
                     double y1,
                     double left,
                     double top,
                     double right,
                     double bottom)
{
    // The part of the segment inside all four edges (Liang-Barsky).
    double       from = 0.0;
    double       to   = 1.0;
    const double dx   = x1 - x0;
    const double dy   = y1 - y0;
    const auto   clip = [&](double p, double q)
    {
        if (p == 0.0)
            return q >= 0.0;
        const double t = q / p;
        if (p < 0.0)
            from = std::max(from, t);
        else
            to = std::min(to, t);
        return from <= to;
    };
    return clip(-dx, x0 - left) && clip(dx, right - x0) && clip(-dy, y0 - top)
           && clip(dy, bottom - y0);
}
}   // namespace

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
        const std::vector<StateStrip> strips = state_strips(*subplot);
        int                           ax_idx = 0;
        for (size_t i = 0; i < figure.axes().size(); ++i)
            if (figure.axes()[i].get() == subplot)
                ax_idx = static_cast<int>(i);
        // Map through the axis scale (log axes are linear in log(v)).
        const AxisMapping map(*axes_ptr);
        const double      box_x_lo = std::min(map.to_data_x(rx0), map.to_data_x(rx1));
        const double      box_x_hi = std::max(map.to_data_x(rx0), map.to_data_x(rx1));
        const double      box_y_lo = std::min(map.to_data_y(ry0), map.to_data_y(ry1));
        const double      box_y_hi = std::max(map.to_data_y(ry0), map.to_data_y(ry1));

        int s_idx = 0;
        for (auto& series_ptr : axes_ptr->series())
        {
            if (!series_ptr || !series_ptr->visible())
            {
                s_idx++;
                continue;
            }

            // Stems, bars and bins are hit on their area, samples and the
            // lines between them where they are drawn.
            const Series& series = *series_ptr;
            bool          hit  = probe::area_in_box(series, box_x_lo, box_x_hi, box_y_lo, box_y_hi);
            const auto*   line = dynamic_cast<const LineSeries*>(&series);
            const auto*   chunked = dynamic_cast<const ChunkedLineSeries*>(&series);
            const bool    joined  = (line && line->line_style() != LineStyle::None)
                                || (chunked && chunked->line_style() != LineStyle::None);
            const bool has_points = line || chunked || dynamic_cast<const ScatterSeries*>(&series);
            double     prev_x     = std::numeric_limits<double>::quiet_NaN();
            double     prev_y     = prev_x;
            const auto touches    = [&](size_t, double x, double y)
            {
                if (!map.x_drawable(x) || !map.y_drawable(y))
                {
                    prev_x = std::numeric_limits<double>::quiet_NaN();   // a gap
                    return true;
                }
                const double sx = map.to_screen_x(x);
                const double sy = map.to_screen_y(y);
                hit             = (sx >= rx0 && sx <= rx1 && sy >= ry0 && sy <= ry1)
                      || (joined && std::isfinite(prev_x)
                          && segment_in_rect(prev_x, prev_y, sx, sy, rx0, ry0, rx1, ry1));
                prev_x = sx;
                prev_y = sy;
                return !hit;
            };
            if (!hit && has_points)
                probe::visit_samples(series, box_x_lo, box_x_hi, touches);
            for (const StateStrip& strip : strips)
                hit = hit
                      || (strip.series == &series && rx0 <= strip.row.x + strip.row.w
                          && rx1 >= strip.row.x && ry0 <= strip.row.y + strip.row.h
                          && ry1 >= strip.row.y);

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
    if (pointer_figure_)
        last_figure_ = pointer_figure_;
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
            const size_t          uidx  = static_cast<size_t>(idx);
            const Annotation      snap  = annotations_.annotations()[uidx];
            const AnnotationPlace place = annotation_place(snap);
            annotations_.remove(uidx);
            push_annotation_step("Remove annotation", place, uidx, snap, std::nullopt);
            return true;
        }
        return false;
    }

    // Left click
    if (button == 0)
    {
        // If currently editing an annotation, commit it first
        annotations_.commit_edit();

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
            edited_place_ = annotation_place(annotations_.annotations()[static_cast<size_t>(hit)]);
            return true;
        }

        // Place a new annotation at the click position (double data coordinates,
        // through the axis scale so it lands under the cursor on log/epoch axes).
        const AxisMapping map = active_mapping();
        const size_t      idx =
            annotations_.add(map.to_data_x(screen_x), map.to_data_y(screen_y), active_axes_);
        // The undo step comes with the text (AnnotationManager::commit_edit()).
        edited_place_ = annotation_place(annotations_.annotations()[idx]);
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
        const auto idx  = static_cast<size_t>(hit);
        dragged_before_ = annotations_.annotations()[idx];
        dragged_index_  = idx;
        annotations_.begin_drag(idx, static_cast<float>(screen_x), static_cast<float>(screen_y));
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
    if (const Annotation* moved = annotations_.dragged();
        moved && dragged_before_
        && (moved->offset_x != dragged_before_->offset_x
            || moved->offset_y != dragged_before_->offset_y))
        push_annotation_step("Move annotation",
                             annotation_place(*moved),
                             dragged_index_,
                             dragged_before_,
                             *moved);
    dragged_before_.reset();
    annotations_.end_drag();
}

void DataInteraction::find_nearest(const CursorReadout& cursor, Figure& figure, bool click)
{
    const auto   cx = static_cast<float>(cursor.screen_x);
    const auto   cy = static_cast<float>(cursor.screen_y);
    NearestQuery query =
        make_nearest_query(figure, cx, cy, tooltip_.snap_radius(), &shape_vertices_);
    const NearestFound* found = nullptr;
    if (click && nearest_.found && !search_pending_)
    {
        // The click means the sample that is shown, also when the pointer moved a
        // little since and the new place takes a long search.
        found = search_.find(query);
        if (!found && std::hypot(cx - nearest_x_, cy - nearest_y_) <= 4.0f)
            return;
    }
    if (!found)
        found = search_.find(std::move(query), click);
    search_pending_             = found == nullptr;
    last_query_points_examined_ = 0;
    if (!found)
    {
        nearest_ = {};
        return;
    }
    if (nearest_answer_ != search_.answers())
    {
        nearest_answer_             = search_.answers();
        nearest_result_             = nearest_of(*found, cursor, figure);
        last_query_points_examined_ = found->samples_examined;
    }
    nearest_   = nearest_result_;
    nearest_x_ = cx;
    nearest_y_ = cy;
}

namespace
{
// Its place among the series of `axes`; -1 when it is not one of them.
int series_index_on(const Axes& axes, const Series& series)
{
    const auto& all = axes.series();
    const auto  at  = std::ranges::find_if(all, [&](const auto& s) { return s.get() == &series; });
    return at == all.end() ? -1 : static_cast<int>(at - all.begin());
}
}   // namespace

NearestPointResult DataInteraction::nearest_of(const NearestFound&  found,
                                               const CursorReadout& cursor,
                                               Figure&              figure) const
{
    const auto cx = static_cast<float>(cursor.screen_x);
    const auto cy = static_cast<float>(cursor.screen_y);

    // 2D candidates.  Samples (vertices) win when within the snap radius;
    // otherwise a point on a line / contour segment within the radius; only
    // then an area under the cursor (bar, histogram bin, image cell).  The
    // closest vertex is still reported beyond the radius (tooltip fades out).
    const float              snap_px = tooltip_.snap_radius();
    const float              snap2   = snap_px * snap_px;
    const std::vector<Axes*> all     = axes_with_twins(figure);

    // Fill the shared fields of a 2D candidate.
    const auto make_hit = [](const Axes* axes, const Series* s, int idx, HoverHitKind kind)
    {
        NearestPointResult r;
        r.found        = true;
        r.series       = s;
        r.series_index = idx;
        r.axes         = axes;
        r.kind         = kind;
        return r;
    };
    const auto of_hit = [&](const NearestHit& hit, HoverHitKind kind)
    {
        if (!hit.found)
            return NearestPointResult{};
        const Axes*        axes   = all[hit.axes];
        const Series*      series = axes->series()[static_cast<size_t>(hit.series_index)].get();
        NearestPointResult r      = make_hit(axes, series, hit.series_index, kind);
        r.point_index             = hit.point_index;
        r.data_x                  = hit.data_x;
        r.data_y                  = hit.data_y;
        r.screen_x                = hit.screen_x;
        r.screen_y                = hit.screen_y;
        r.dy_dx                   = hit.dy_dx;
        r.dy_dx_valid             = hit.dy_dx_valid;
        return r;
    };
    NearestPointResult best       = of_hit(found.vertex, HoverHitKind::Vertex);
    float              best_dist2 = found.vertex.distance2;

    // The area under the cursor, of the series on top.
    NearestPointResult area_best;
    for (const Axes* axes : all)
    {
        const Rect& vp = axes->viewport();
        if (cx < vp.x || cx > vp.x + vp.w || cy < vp.y || cy > vp.y + vp.h)
            continue;
        const AxisMapping map(*axes);
        const double      cur_dx         = map.to_data_x(cx);
        const double      cur_dy         = map.to_data_y(cy);
        int               series_counter = -1;
        for (const auto& series_ptr : axes->series())
        {
            ++series_counter;
            if (!series_ptr || !series_ptr->visible())
                continue;
            const Series* s    = series_ptr.get();
            const double  xoff = s->x_offset();
            const double  yoff = s->y_offset();
            if (auto* bs = dynamic_cast<const BarSeries*>(s))
            {
                if (const auto bar = probe::bar_at(*bs, cur_dx - xoff, cur_dy - yoff))
                {
                    const double pos      = bs->bar_positions()[*bar];
                    const double h        = bs->bar_heights()[*bar];
                    const double end      = bs->bar_top(*bar);
                    const bool   vert     = bs->orientation() == BarOrientation::Vertical;
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Bar);
                    area_best.point_index = *bar;
                    area_best.data_x      = (vert ? pos : end) + xoff;
                    area_best.data_y      = (vert ? end : pos) + yoff;
                    area_best.value       = h;
                    area_best.has_value   = true;
                }
            }
            else if (auto* hs = dynamic_cast<const HistogramSeries*>(s))
            {
                if (const auto bin = probe::histogram_bin_at(*hs, cur_dx - xoff, cur_dy - yoff))
                {
                    const auto& e         = hs->bin_edges();
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Bin);
                    area_best.point_index = *bin;
                    area_best.range_lo    = e[*bin] + xoff;
                    area_best.range_hi    = e[*bin + 1] + xoff;
                    area_best.data_x      = (area_best.range_lo + area_best.range_hi) * 0.5;
                    area_best.value       = hs->bin_counts()[*bin];
                    area_best.data_y      = area_best.value + yoff;
                    area_best.has_value   = true;
                }
            }
            else if (auto* bp = dynamic_cast<const BoxPlotSeries*>(s))
            {
                if (const auto box = probe::box_at(*bp, cur_dx - xoff, cur_dy - yoff))
                {
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Box);
                    area_best.point_index = *box;
                    area_best.data_x      = bp->positions()[*box] + xoff;
                    area_best.data_y      = bp->stats()[*box].median + yoff;
                }
            }
            else if (auto* vs = dynamic_cast<const ViolinSeries*>(s))
            {
                if (const auto violin = probe::violin_at(*vs, cur_dx - xoff, cur_dy - yoff))
                {
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Violin);
                    area_best.point_index = *violin;
                    area_best.data_x      = vs->violins()[*violin].x_position + xoff;
                    area_best.data_y      = cur_dy;
                }
            }
            else if (auto* band = dynamic_cast<const BandSeries*>(s))
            {
                size_t left = 0;
                double lo = 0.0, hi = 0.0;
                if (probe::band_at(*band, cur_dx - xoff, cur_dy - yoff, left, lo, hi))
                {
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Band);
                    area_best.point_index = left;
                    area_best.data_x      = cur_dx;
                    area_best.data_y      = cur_dy;
                    area_best.range_lo    = std::min(lo, hi) + yoff;
                    area_best.range_hi    = std::max(lo, hi) + yoff;
                }
            }
            else if (auto* img = dynamic_cast<const ImageSeries*>(s))
            {
                size_t col = 0, row = 0;
                if (!img->empty() && img->cell_at(cur_dx, cur_dy, col, row))
                {
                    area_best             = make_hit(axes, s, series_counter, HoverHitKind::Pixel);
                    area_best.point_index = row * img->cols() + col;
                    area_best.cell_col    = col;
                    area_best.cell_row    = row;
                    img->cell_center(col, row, area_best.data_x, area_best.data_y);
                    if (const auto v = img->value_at(cur_dx, cur_dy))
                    {
                        area_best.value     = *v;
                        area_best.has_value = std::isfinite(*v);
                    }
                }
            }
        }
    }

    // A state strip under the cursor: drawn over the areas, below the lines.
    for (const Axes* axes : all)
    {
        if (axes->is_twin())
            continue;   // its strips come with those of its host
        for (const StateStrip& strip : state_strips(*axes))
        {
            const Rect& row = strip.row;
            if (cx < row.x || cx > row.x + row.w || cy < row.y || cy > row.y + row.h)
                continue;
            const Axes* const owner =
                axes->twin() && series_index_on(*axes, *strip.series) < 0 ? axes->twin() : axes;
            const AxisMapping map(*owner);
            const double      x   = map.to_data_x(cx);
            const StateRun*   run = strip.series->run_at(x);
            // A band shorter than a pixel is drawn two wide: the first of the pixel.
            if (!run)
                run = strip.series->run_at(map.to_data_x(cx - 1.0f));
            if (!run)
                continue;
            const double offset   = strip.series->x_offset();
            area_best             = make_hit(owner,
                                 strip.series,
                                 series_index_on(*owner, *strip.series),
                                 HoverHitKind::State);
            area_best.point_index = static_cast<size_t>(run->state);
            area_best.range_lo    = run->begin + offset;
            area_best.range_hi    = run->end + offset;
            area_best.data_x      = x;
            area_best.data_y      = map.to_data_y(cy);
        }
    }

    // Pick between the vertex, segment and area candidates.
    if (found.segment.found)
    {
        const float vd = best.found ? std::sqrt(best_dist2) : std::numeric_limits<float>::max();
        const float sd = std::sqrt(found.segment.distance2);
        // Inside the radius the sample wins when it is a peak / trough or
        // when samples are far enough apart to tell them from the line, so a
        // peak reads its true value instead of a point on the slope next to it.
        bool sample_wins = false;
        if (best.found && best_dist2 <= snap2)
        {
            const Series*     bs       = best.series;   // Resolve once: the loop below re-reads it
            const bool        extremum = measure::is_local_extremum(*bs, best.point_index);
            const AxisMapping vmap(*best.axes);
            float             gap_px = std::numeric_limits<float>::max();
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
            sample_wins = measure::hover_prefers_sample(extremum, gap_px, vd, sd);
        }
        if (!sample_wins)
        {
            best       = of_hit(found.segment,
                          found.segment.contour ? HoverHitKind::Contour : HoverHitKind::Segment);
            best_dist2 = found.segment.distance2;
        }
    }
    if (area_best.found && !(best.found && best_dist2 <= snap2))
    {
        // The cursor is inside the area: anchor the tooltip at the cursor-side
        // representative point (bar top / bin top / cell centre).
        best = area_best;
        const AxisMapping amap(*area_best.axes);
        best.screen_x = static_cast<float>(amap.to_screen_x(best.data_x));
        best.screen_y = static_cast<float>(amap.to_screen_y(best.data_y));
        // Image cells can be large: keep the readout at the cursor.
        if (best.kind == HoverHitKind::Pixel || best.kind == HoverHitKind::State
            || !std::isfinite(best.screen_x) || !std::isfinite(best.screen_y))
        {
            best.screen_x = cx;
            best.screen_y = cy;
        }
        best_dist2 = 0.0f;
    }

    // In a gap of a line, when nothing else is under the cursor.
    if (found.gap.found && !area_best.found && !(best.found && best_dist2 <= snap2))
    {
        best       = of_hit(found.gap, HoverHitKind::Gap);
        best_dist2 = found.gap.distance2;
    }

    best.distance_px = best.found ? std::sqrt(best_dist2) : std::numeric_limits<float>::max();

    // 3D axes: in the order in which the search met them.
    size_t pick_index = 0;
    for (const auto& axes_ptr : figure.all_axes())
    {
        const auto* axes3d = dynamic_cast<const Axes3D*>(axes_ptr.get());
        if (!axes3d || !Pick3DView(*axes3d, cx, cy).inside || pick_index >= found.picks.size())
            continue;
        const Nearest3DPickCandidate& pick = found.picks[pick_index++];
        if (!pick.found || (best.found && !(pick.distance_px < best.distance_px)))
            continue;
        const auto& all3d = axes3d->series();
        const auto  at =
            std::ranges::find_if(all3d, [&](const auto& s) { return s.get() == pick.series; });
        if (at == all3d.end())
            continue;
        best.found        = true;
        best.series       = at->get();
        best.series_index = static_cast<int>(at - all3d.begin());
        best.point_index  = pick.point_index;
        best.data_x       = pick.data_x;
        best.data_y       = pick.data_y;
        best.data_z       = pick.data_z;
        best.screen_x     = pick.screen_x;
        best.screen_y     = pick.screen_y;
        best.distance_px  = pick.distance_px;
        best.ndc_depth    = pick.ndc_depth;
        best.is_3d        = true;
        best.axes3d       = axes3d;
        best.axes         = nullptr;
        best.kind         = pick.interpolated ? HoverHitKind::Segment : HoverHitKind::Vertex;
        best.has_value    = false;
        best.dy_dx_valid  = false;
        best.dy_dx        = 0.0f;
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
    // Over the samples within a few pixels, so noise does not swamp it.
    if (best.found && !best.is_3d && best.series && best.kind == HoverHitKind::Vertex)
    {
        const Series* bs = best.series;   // Resolve once: two reads below
        best.dy_dx_valid =
            measure::point_derivative(*bs,
                                      best.point_index,
                                      best.dy_dx,
                                      measure::slope_half_window(best.axes, best.data_x),
                                      &best.dy_dx_reach);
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
        me.readout         = m.is_3d ? std::string() : marker_tip_text(m);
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

    for (const FigureCursors& c : cursors_)
        if (c.figure == &figure)
        {
            snap.cursor_a    = c.pair.a ? std::optional(c.pair.a->x) : std::nullopt;
            snap.cursor_b    = c.pair.b ? std::optional(c.pair.b->x) : std::nullopt;
            snap.cursor_axes = resolve_axes_index(c.pair.home.get());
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
            snap.legend_corners.push_back(best ? legend_.best_corner(fig_id, idx)
                                               : LegendPosition::None);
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

    if (snapshot.cursor_a || snapshot.cursor_b)
    {
        FigureCursors* own = cursors_owned_by(&figure);
        if (!own)
            own = &cursors_.emplace_back(FigureCursors{&figure, {}});
        own->pair = {};
        if (snapshot.cursor_a)
            own->pair.a = TimeCursor{*snapshot.cursor_a, {}};
        if (snapshot.cursor_b)
            own->pair.b = TimeCursor{*snapshot.cursor_b, {}};
        own->pair.active = snapshot.cursor_b ? CursorId::B : CursorId::A;
        own->pair.home   = resolve_axes_ptr(snapshot.cursor_axes);
    }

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
            markers_
                .add_3d(me.data_x, me.data_y, me.data_z, series_ptr, me.point_index, axes3d_ptr);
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
