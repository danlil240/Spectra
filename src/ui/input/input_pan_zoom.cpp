#include "input.hpp"

#include <cmath>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <spectra/logger.hpp>

#include "core/axis_scale.hpp"
#include "gesture_recognizer.hpp"
#include "ui/animation/animation_controller.hpp"
#include "ui/camera/view_presets.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/overlay/axes3d_axis_pick.hpp"
#include "ui/overlay/data_interaction.hpp"
#include "ui/overlay/live_status.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/overlay/view_cube.hpp"

namespace spectra
{

namespace
{
constexpr int MOUSE_BUTTON_LEFT  = 0;
constexpr int MOUSE_BUTTON_RIGHT = 1;
constexpr int ACTION_PRESS       = 1;
constexpr int ACTION_RELEASE     = 0;

// Zoom the ranges of a 3D plot.  A range stops at the widest useful view, like
// that of a 2D axis (clamp_max_span).
template <typename Zoom>
void zoom_ranges_3d(Axes3D& ax, const Zoom& zoom)
{
    const auto ranges = [&ax] { return std::array{ax.x_limits(), ax.y_limits(), ax.z_limits()}; };
    const auto from   = ranges();
    zoom();
    auto       to       = ranges();
    const auto span     = [](const AxisLimits& l) { return l.max - l.min; };
    const auto too_wide = [&](size_t i, double widest)
    { return span(to[i]) > span(from[i]) && !(span(to[i]) <= widest); };
    if (!too_wide(0, MAX_LINEAR_SPAN) && !too_wide(1, MAX_LINEAR_SPAN)
        && !too_wide(2, MAX_LINEAR_SPAN))
        return;
    // The data may need more.
    const Camera cam = ax.camera();
    ax.auto_fit();
    ax.camera()    = cam;
    const auto fit = ranges();
    for (size_t i = 0; i < to.size(); ++i)
    {
        const double size = std::max({span(fit[i]), std::abs(fit[i].min), std::abs(fit[i].max)});
        if (too_wide(i, std::max(MAX_LINEAR_SPAN, MAX_LINEAR_SPAN_PER_FIT * size)))
            to[i] = from[i];
    }
    ax.xlim(to[0].min, to[0].max);
    ax.ylim(to[1].min, to[1].max);
    ax.zlim(to[2].min, to[2].max);
}

// How much of its x a live plot shows when `wanted` is asked for: a tenth of a second to
// a day, and up to all of a file, whose x may count something else.
float live_window(const Axes& axes, double wanted)
{
    double least = 0.1;
    double most  = 86400.0;
    if (!ui::live_x_is_time(axes) || axes.presented_buffer_seconds() > most)
    {
        AxisLimits x;
        AxisLimits y;
        axes.fitted_limits(x, y);
        const double all = std::max<double>(x.max - x.min, axes.presented_buffer_seconds());
        least            = std::min(least, 1e-4 * all);
        most             = std::max(most, all);
    }
    return static_cast<float>(std::clamp(wanted, least, most));
}

}   // anonymous namespace

void InputHandler::update_axes3d_arrow_hover(AxesBase* hit_base, double x, double y)
{
    if (is_3d_orbit_drag_ || is_3d_pan_drag_ || rclick_zoom_dragging_)
        return;

    if (figure_)
    {
        for (auto& axes_ptr : figure_->all_axes_mut())
        {
            auto* axes3d = dynamic_cast<Axes3D*>(axes_ptr.get());
            if (axes3d)
                axes3d->set_hovered_axis_arrow(Axes3D::AxisArrowHover::None);
        }
    }

    auto* axes3d = dynamic_cast<Axes3D*>(hit_base);
    if (!axes3d)
        return;

    const Axis3DArrowPick pick =
        pick_axes3d_axis_arrow(*axes3d, static_cast<float>(x), static_cast<float>(y));
    axes3d->set_hovered_axis_arrow(axis_pick_to_hover(pick));
}

void InputHandler::animate_axes3d_camera(Axes3D*       axes3d,
                                         const Camera& target,
                                         const char*   undo_label,
                                         bool          target_auto_ortho)
{
    Camera&   cam    = axes3d->camera();
    ViewState before = capture_view_3d(axes3d);
    set_axes3d_auto_ortho(axes3d, target_auto_ortho);

    // Going to perspective switches now, so the move itself is seen in
    // perspective; going to orthographic switches when the move ends.
    if (target.projection_mode == Camera::ProjectionMode::Perspective)
        cam.projection_mode = Camera::ProjectionMode::Perspective;

    if (anim_ctrl_)
    {
        anim_ctrl_->cancel_all();
        anim_ctrl_->animate_camera(cam, target, AUTOFIT_ANIM_DURATION, ease::ease_out);
    }
    else
    {
        cam = target;
        cam.update_position_from_orbit();
    }

    // One view-history entry (Back / Forward, and undo) to the target view;
    // it restores the automatic-orthographic mark with the camera, so a
    // restored preset view still returns to perspective on orbit.
    ViewState after = capture_view_3d(axes3d);
    if (!after.empty())
    {
        after.front().camera = target;
        after.front().camera.update_position_from_orbit();
        after.front().auto_ortho = target_auto_ortho;
    }
    record_view_change_3d(axes3d, undo_label, std::move(before), std::move(after));
}

void InputHandler::snap_axes3d_axis_view(Axes3D* axes3d, Camera::AxisView axis_view)
{
    Camera target = axes3d->camera();
    target.align_view_to_axis(axis_view);
    animate_axes3d_camera(axes3d, target, "Align 3D axis view", axes3d_auto_ortho(axes3d));
}

bool InputHandler::axes3d_auto_ortho(const Axes3D* axes3d) const
{
    return std::any_of(auto_ortho_axes_.begin(),
                       auto_ortho_axes_.end(),
                       [&](const auto& p) { return p.is(axes3d); });
}

void InputHandler::set_axes3d_auto_ortho(const Axes3D* axes3d, bool on)
{
    std::erase_if(auto_ortho_axes_, [&](const auto& p) { return p.is(axes3d); });
    if (on)
        auto_ortho_axes_.push_back(axes3d);
}

void InputHandler::apply_axes3d_view_preset(Axes3D* axes3d, Camera::ViewPreset preset)
{
    if (!axes3d)
        return;
    const ViewPresetPlan plan =
        plan_view_preset(axes3d->camera(), preset, axes3d_auto_ortho(axes3d));
    animate_axes3d_camera(axes3d, plan.target, "3D view preset", plan.auto_ortho);
}

void InputHandler::toggle_axes3d_projection(Axes3D* axes3d)
{
    if (!axes3d)
        return;
    Camera after = toggled_projection(axes3d->camera());
    after.update_position_from_orbit();
    const char* label       = after.projection_mode == Camera::ProjectionMode::Orthographic
                                  ? "Orthographic projection"
                                  : "Perspective projection";
    const auto  apply       = [axes3d, after]() { axes3d->camera() = after; };
    const bool  before_auto = axes3d_auto_ortho(axes3d);
    // An explicit choice: presets keep it, orbiting does not undo it.
    set_axes3d_auto_ortho(axes3d, false);
    const bool owned = figure_
                       && std::any_of(figure_->all_axes().begin(),
                                      figure_->all_axes().end(),
                                      [axes3d](const auto& a) { return a.get() == axes3d; });
    if (!undo_mgr_ || !owned)
    {
        apply();
        return;
    }

    // The camera is document state: an edit by node ID.  The automatic-ortho
    // mark is this handler's own state; its callbacks only compare the axes
    // pointer (never read it), so they are safe once the axes is gone.
    undo_mgr_->begin_group(label);
    edit(undo_mgr_, *figure_, label, apply, figure_);
    const Axes3D* key = axes3d;
    undo_mgr_->push(UndoAction{label,
                               [this, key, before_auto]()
                               { set_axes3d_auto_ortho(key, before_auto); },
                               [this, key]() { set_axes3d_auto_ortho(key, false); },
                               figure_});
    undo_mgr_->end_group();
}

// ─── 3D camera interaction (orbit, right-click zoom, middle/Shift+Left pan) ─

void InputHandler::handle_mouse_button_3d(Axes3D* axes3d,
                                          int     button,
                                          int     action,
                                          int     mods,
                                          double  x,
                                          double  y)
{
    auto begin_3d_pan = [&](int btn)
    {
        if (anim_ctrl_)
            anim_ctrl_->cancel_for_camera(&axes3d->camera());
        is_3d_pan_drag_      = true;
        pan_3d_button_       = btn;
        drag_start_x_        = x;
        drag_start_y_        = y;
        mode_                = InteractionMode::Dragging;
        drag3d_axes_         = axes3d;
        drag3d_start_camera_ = axes3d->camera();
        drag3d_start_view_   = capture_view_3d(axes3d);
    };

    auto end_3d_pan = [&]()
    {
        is_3d_pan_drag_ = false;
        mode_           = InteractionMode::Idle;
        if (drag3d_axes_ == axes3d)
            record_view_change_3d(axes3d, "Pan 3D", std::move(drag3d_start_view_));
        drag3d_axes_ = nullptr;
    };

    if (button == MOUSE_BUTTON_LEFT && action == ACTION_PRESS)
    {
        const view_cube::Hit cube_hit =
            view_cube::hit_test(*axes3d, static_cast<float>(x), static_cast<float>(y), ui_scale_);
        if (cube_hit.kind == view_cube::HitKind::ProjectionToggle)
        {
            toggle_axes3d_projection(axes3d);
            is_3d_orbit_drag_     = false;
            view_cube_face_armed_ = false;
            mode_                 = InteractionMode::Idle;
            drag3d_axes_          = nullptr;
            return;
        }
        if (cube_hit.kind == view_cube::HitKind::Face)
        {
            // Arm face snap on release so dragging on the view cube still orbits!
            view_cube_face_armed_   = true;
            view_cube_press_preset_ = cube_hit.preset;
        }
        else
        {
            view_cube_face_armed_ = false;
        }

        // Shift+Left-drag pans 3D plots for laptop/trackpad users without a middle button.
        if (!view_cube_face_armed_ && (mods & MOD_SHIFT))
        {
            begin_3d_pan(MOUSE_BUTTON_LEFT);
            return;
        }

        if (!view_cube_face_armed_ && gesture_ && gesture_->on_click(x, y))
        {
            is_3d_orbit_drag_ = false;
            mode_             = InteractionMode::Idle;
            drag3d_axes_      = nullptr;

            const Axis3DArrowPick axis_pick =
                pick_axes3d_axis_arrow(*axes3d, static_cast<float>(x), static_cast<float>(y));
            if (axis_pick != Axis3DArrowPick::None)
            {
                SPECTRA_LOG_DEBUG("input", "Double-click on 3D axis arrow — align view");
                snap_axes3d_axis_view(axes3d, axis_pick_to_camera_view(axis_pick));
                return;
            }

            SPECTRA_LOG_DEBUG("input", "Double-click on 3D axes — auto-fit");
            if (data_interaction_)
                data_interaction_->take_back_click_tip();
            fit_axes3d(axes3d, "Auto-fit 3D");
            return;
        }

        if (anim_ctrl_)
            anim_ctrl_->cancel_for_camera(&axes3d->camera());

        is_3d_orbit_drag_ = true;
        drag_start_x_     = x;
        drag_start_y_     = y;
        orbit_press_x_    = x;
        orbit_press_y_    = y;
        mode_             = InteractionMode::Dragging;
        // Capture state for undo
        drag3d_axes_         = axes3d;
        drag3d_start_camera_ = axes3d->camera();
        drag3d_start_view_   = capture_view_3d(axes3d);
        return;
    }
    if (button == MOUSE_BUTTON_LEFT && action == ACTION_RELEASE && is_3d_pan_drag_
        && pan_3d_button_ == MOUSE_BUTTON_LEFT)
    {
        end_3d_pan();
        return;
    }
    if (button == MOUSE_BUTTON_LEFT && action == ACTION_RELEASE && is_3d_orbit_drag_)
    {
        const double dx_click = x - orbit_press_x_;
        const double dy_click = y - orbit_press_y_;
        const float  move_dist =
            static_cast<float>(std::sqrt(dx_click * dx_click + dy_click * dy_click));
        const bool was_click     = move_dist < click_distance();
        const bool was_cube_face = view_cube_face_armed_;
        const auto cube_preset   = view_cube_press_preset_;

        is_3d_orbit_drag_     = false;
        view_cube_face_armed_ = false;
        mode_                 = InteractionMode::Idle;
        // An orbit drag is not the first click of a double-click: re-grabbing
        // at the same spot right after it must orbit again, not auto-fit.
        SPECTRA_LOG_DEBUG("input", "3D orbit drag released ({})", was_click ? "click" : "drag");
        if (!was_click && gesture_)
            gesture_->cancel_click();

        if (was_click && was_cube_face)
        {
            axes3d->camera() = drag3d_start_camera_;
            axes3d->camera().update_position_from_orbit();
            apply_axes3d_view_preset(axes3d, cube_preset);
            drag3d_axes_ = nullptr;
            return;
        }

        if (was_click && data_interaction_)
        {
            // Short click: undo only micro-orbit jitter, not an intentional nudge away
            // from an axis-aligned snap (drag3d_start may be the snapped pose).
            auto&       cam         = axes3d->camera();
            const float angle_delta = std::abs(cam.azimuth - drag3d_start_camera_.azimuth)
                                      + std::abs(cam.elevation - drag3d_start_camera_.elevation);
            const vec3  pos_delta  = cam.position - drag3d_start_camera_.position;
            const float pos_delta2 = vec3_length_sq(pos_delta);
            if (angle_delta < 0.5f && pos_delta2 < 1e-4f)
            {
                cam = drag3d_start_camera_;
                cam.update_position_from_orbit();
            }
            data_interaction_->on_mouse_click_datatip_only(0, x, y);
            drag3d_axes_ = nullptr;
            return;
        }

        // One view-history entry (and undo step) for the orbit drag
        if (drag3d_axes_ == axes3d)
            record_view_change_3d(axes3d, "Orbit 3D", std::move(drag3d_start_view_));
        drag3d_axes_ = nullptr;
        return;
    }
    if (button == MOUSE_BUTTON_RIGHT && action == ACTION_PRESS)
    {
        rclick_zoom_dragging_ = true;
        rclick_zoom_3d_       = true;
        rclick_zoom_axis_     = ZoomAxis::None;
        rclick_zoom_start_x_  = x;
        rclick_zoom_start_y_  = y;
        rclick_zoom_xlim_min_ = axes3d->x_limits().min;
        rclick_zoom_xlim_max_ = axes3d->x_limits().max;
        rclick_zoom_ylim_min_ = axes3d->y_limits().min;
        rclick_zoom_ylim_max_ = axes3d->y_limits().max;
        rclick_zoom_zlim_min_ = axes3d->z_limits().min;
        rclick_zoom_zlim_max_ = axes3d->z_limits().max;
        mode_                 = InteractionMode::Dragging;
        // Capture state for undo
        drag3d_axes_         = axes3d;
        drag3d_start_camera_ = axes3d->camera();
        drag3d_start_view_   = capture_view_3d(axes3d);
        // Project normalized-cube unit axes via proj * view (NOT proj * view * model,
        // which breaks whenever the data limits do not bracket 0).
        {
            const auto& vp     = axes3d->viewport();
            const auto& cam    = axes3d->camera();
            mat4        proj   = axes3d->projection_matrix(vp);
            mat4        view   = cam.view_matrix();
            mat4        vp_mat = mat4_mul(proj, view);

            // Project a normalized-cube point to viewport screen coords.
            auto project = [&](vec3 p, float& sx, float& sy) -> bool
            {
                float cx = vp_mat.m[0] * p.x + vp_mat.m[4] * p.y + vp_mat.m[8] * p.z + vp_mat.m[12];
                float cy = vp_mat.m[1] * p.x + vp_mat.m[5] * p.y + vp_mat.m[9] * p.z + vp_mat.m[13];
                float cw =
                    vp_mat.m[3] * p.x + vp_mat.m[7] * p.y + vp_mat.m[11] * p.z + vp_mat.m[15];
                if (cw <= 0.001f)
                    return false;
                sx = vp.x + (cx / cw + 1.0f) * 0.5f * vp.w;
                sy = vp.y + (cy / cw + 1.0f) * 0.5f * vp.h;
                return true;
            };

            // Origin of the normalized cube
            vec3  origin{0.0f, 0.0f, 0.0f};
            float ox = NAN;
            float oy = NAN;
            if (project(origin, ox, oy))
            {
                // Unit steps along each normalized-cube axis
                const float step         = 1.0f;
                vec3        axis_tips[3] = {{step, 0, 0}, {0, step, 0}, {0, 0, step}};
                for (int i = 0; i < 3; ++i)
                {
                    float tx = NAN;
                    float ty = NAN;
                    if (project(axis_tips[i], tx, ty))
                    {
                        float ddx = tx - ox;
                        float ddy = ty - oy;
                        float len = std::sqrt(ddx * ddx + ddy * ddy);
                        if (len > 1e-4f)
                        {
                            ddx /= len;
                            ddy /= len;
                        }
                        rclick_zoom_axis_sx_[i] = ddx;
                        rclick_zoom_axis_sy_[i] = ddy;
                    }
                    else
                    {
                        rclick_zoom_axis_sx_[i] = (i == 0) ? 1.0f : 0.0f;
                        rclick_zoom_axis_sy_[i] = (i == 1) ? 1.0f : 0.0f;
                    }
                }
            }
            else
            {
                rclick_zoom_axis_sx_[0] = 1.0f;
                rclick_zoom_axis_sy_[0] = 0.0f;
                rclick_zoom_axis_sx_[1] = 0.0f;
                rclick_zoom_axis_sy_[1] = 1.0f;
                rclick_zoom_axis_sx_[2] = 0.0f;
                rclick_zoom_axis_sy_[2] = 0.0f;
            }
        }
        return;
    }
    if (button == MOUSE_BUTTON_RIGHT && action == ACTION_RELEASE && rclick_zoom_dragging_
        && rclick_zoom_3d_)
    {
        const bool did_zoom   = (rclick_zoom_axis_ != ZoomAxis::None);
        rclick_zoom_dragging_ = false;
        rclick_zoom_3d_       = false;
        rclick_zoom_axis_     = ZoomAxis::None;
        mode_                 = InteractionMode::Idle;
        // Only push Undo when an axis actually zoomed (plain context-menu right-clicks
        // must not pollute Undo or wipe the Redo stack).
        if (did_zoom && drag3d_axes_ == axes3d)
            record_view_change_3d(axes3d, "Zoom 1D 3D", std::move(drag3d_start_view_));
        drag3d_axes_ = nullptr;
        return;
    }
    if (button == MOUSE_BUTTON_MIDDLE && action == ACTION_PRESS)
    {
        begin_3d_pan(MOUSE_BUTTON_MIDDLE);
        return;
    }
    if (button == MOUSE_BUTTON_MIDDLE && action == ACTION_RELEASE && is_3d_pan_drag_
        && pan_3d_button_ == MOUSE_BUTTON_MIDDLE)
    {
        end_3d_pan();
        return;
    }
}

// ─── Middle-mouse pan (2D) ──────────────────────────────────────────────────

void InputHandler::handle_mouse_button_middle_pan(int action, double x, double y)
{
    if (action == ACTION_PRESS && !middle_pan_dragging_ && active_axes_)
    {
        // Cancel any running animations
        if (anim_ctrl_)
            anim_ctrl_->cancel_for_axes(active_axes_);

        middle_pan_dragging_ = true;
        middle_pan_moved_    = false;
        middle_pan_start_x_  = x;
        middle_pan_start_y_  = y;
        auto xlim            = active_axes_->x_limits();
        auto ylim            = active_axes_->y_limits();
        middle_pan_xlim_min_ = xlim.min;
        middle_pan_xlim_max_ = xlim.max;
        middle_pan_ylim_min_ = ylim.min;
        middle_pan_ylim_max_ = ylim.max;
        begin_view_gesture();
    }
    else if (action == ACTION_RELEASE && middle_pan_dragging_)
    {
        middle_pan_dragging_ = false;
        end_view_gesture("Pan");
    }
}

// ─── Right-click drag zoom (2D) ────────────────────────────────────────────

void InputHandler::handle_mouse_button_rclick_zoom(int action, double x, double y)
{
    if (action == ACTION_PRESS && !rclick_zoom_dragging_ && active_axes_)
    {
        // Cancel any running animations
        if (anim_ctrl_)
            anim_ctrl_->cancel_for_axes(active_axes_);

        rclick_zoom_dragging_ = true;
        rclick_zoom_3d_       = false;
        rclick_zoom_axis_     = ZoomAxis::None;
        rclick_zoom_start_x_  = x;
        rclick_zoom_start_y_  = y;
        auto xlim             = active_axes_->x_limits();
        auto ylim             = active_axes_->y_limits();
        rclick_zoom_xlim_min_ = xlim.min;
        rclick_zoom_xlim_max_ = xlim.max;
        rclick_zoom_ylim_min_ = ylim.min;
        rclick_zoom_ylim_max_ = ylim.max;
        // Capture drag-start position in data space as zoom anchor
        screen_to_data(x, y, rclick_zoom_anchor_data_x_, rclick_zoom_anchor_data_y_);
        begin_view_gesture();
    }
    else if (action == ACTION_RELEASE && rclick_zoom_dragging_ && !rclick_zoom_3d_)
    {
        rclick_zoom_dragging_ = false;
        rclick_zoom_axis_     = ZoomAxis::None;
        end_view_gesture("Zoom");
    }
}

// ─── Box zoom tool (left-click) ─────────────────────────────────────────────

void InputHandler::handle_mouse_button_box_zoom(int action, double x, double y)
{
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle && active_axes_)
    {
        // Cancel any running animations on this axes
        if (anim_ctrl_)
        {
            anim_ctrl_->cancel_for_axes(active_axes_);
        }
        SPECTRA_LOG_DEBUG("input", "Starting box zoom (BoxZoom tool)");
        mode_            = InteractionMode::Dragging;
        box_zoom_.active = true;
        box_zoom_.x0     = x;
        box_zoom_.y0     = y;
        box_zoom_.x1     = x;
        box_zoom_.y1     = y;
    }
    else if (action == ACTION_RELEASE && mode_ == InteractionMode::Dragging)
    {
        SPECTRA_LOG_DEBUG("input", "Ending box zoom (BoxZoom tool)");
        apply_box_zoom();
        mode_ = InteractionMode::Idle;
    }
}

// ─── Pan tool (left-click: drag, double-click, ctrl+box-zoom, inertia) ──────

void InputHandler::handle_mouse_button_pan(int action, int mods, double x, double y)
{
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle)
    {
        // An inertial glide still running ends here: record where it got to.
        finalize_pending_view();

        // Cancel any running animations on this axes (new input overrides)
        if (anim_ctrl_)
        {
            anim_ctrl_->cancel_for_axes(active_axes_);
        }

        // Ctrl+left-click in Pan mode → begin box zoom
        if (mods & MOD_CONTROL)
        {
            SPECTRA_LOG_DEBUG("input", "Ctrl+left-click — starting box zoom in Pan mode");
            mode_                 = InteractionMode::Dragging;
            ctrl_box_zoom_active_ = true;
            box_zoom_.active      = true;
            box_zoom_.x0          = x;
            box_zoom_.y0          = y;
            box_zoom_.x1          = x;
            box_zoom_.y1          = y;
            return;
        }

        // The first click of a double-click may have pinned a data tip right
        // here: take that back, so the second one fits instead of grabbing it.
        const bool is_double = gesture_ && gesture_->on_click(x, y);
        if (is_double && data_interaction_)
            data_interaction_->take_back_click_tip();

        // Press on a 2D data tip: drag it along its series instead of panning.
        if (data_interaction_ && data_interaction_->begin_marker_drag(x, y))
        {
            mode_         = InteractionMode::Dragging;
            tip_dragging_ = true;
            drag_start_x_ = x;
            drag_start_y_ = y;
            return;
        }

        // Double-click detection: auto-fit with animated transition
        if (is_double)
        {
            SPECTRA_LOG_DEBUG("input", "Double-click detected — animated auto-fit");
            if (auto* axes3d = dynamic_cast<Axes3D*>(active_axes_base_.get()))
            {
                // 3D: auto_fit resets limits + camera in one call
                axes3d->auto_fit();
                return;   // Don't start a pan drag on double-click
            }
            if (active_axes_)
            {
                fit_axes_with_links(active_axes_, "Auto-fit");
                return;   // Don't start a pan drag on double-click
            }
        }

        // Begin pan drag
        mode_            = InteractionMode::Dragging;
        drag_moved_      = false;
        drag_start_x_    = x;
        drag_start_y_    = y;
        drag_start_time_ = Clock::now();
        pan_trail_.clear();
        add_pan_sample(x, y);

        auto xlim            = active_axes_->x_limits();
        auto ylim            = active_axes_->y_limits();
        drag_start_xlim_min_ = xlim.min;
        drag_start_xlim_max_ = xlim.max;
        drag_start_ylim_min_ = ylim.min;
        drag_start_ylim_max_ = ylim.max;
        begin_view_gesture();
    }
    else if (action == ACTION_RELEASE && mode_ == InteractionMode::Dragging)
    {
        if (tip_dragging_)
        {
            const double dx_px = x - drag_start_x_;
            const double dy_px = y - drag_start_y_;
            const bool   moved = std::sqrt(dx_px * dx_px + dy_px * dy_px) >= click_distance();
            tip_dragging_      = false;
            mode_              = InteractionMode::Idle;
            if (data_interaction_)
                data_interaction_->end_marker_drag(x, y, moved, mods);
            // A dragged tip is not the first click of a double-click.
            if (moved && gesture_)
                gesture_->cancel_click();
            return;
        }

        // Check if this was a Ctrl+drag box zoom
        if (ctrl_box_zoom_active_)
        {
            SPECTRA_LOG_DEBUG("input", "Ending Ctrl+drag box zoom");
            apply_box_zoom();
            mode_                 = InteractionMode::Idle;
            ctrl_box_zoom_active_ = false;
            return;
        }

        mode_ = InteractionMode::Idle;

        // Click without a drag: nothing panned (pan_threshold_passed()), so
        // the limits stay as they are, automatic or live ones too.
        {
            if (!pan_threshold_passed(x, y))
            {
                view_gesture_open_ = false;
                view_gesture_before_.clear();

                // Pan-mode click behavior: select/highlight nearest point (data tip).
                if (data_interaction_)
                {
                    data_interaction_->on_mouse_click_datatip_only(0, x, y, mods);
                }
                return;
            }
        }
        // A pan drag is not the first click of a double-click (see the 3D orbit).
        if (gesture_)
            gesture_->cancel_click();

        start_pan_glide(x, y);

        // One history entry per drag; an inertial glide is folded into it
        // when it ends (finalize_pending_view).
        end_view_gesture("Pan", has_active_animations());
    }
}

// ─── Glide after a pan ─────────────────────────────────────────────────────

void InputHandler::add_pan_sample(double x, double y)
{
    const Clock::time_point now = Clock::now();
    pan_trail_.push_back({now, x, y});
    // One sample older than the window stays: where the pointer was then.
    const auto first =
        std::find_if(pan_trail_.begin(),
                     pan_trail_.end(),
                     [&](const PanSample& p) { return now - p.time < PAN_GLIDE_WINDOW; });
    if (first - pan_trail_.begin() > 1)
        pan_trail_.erase(pan_trail_.begin(), first - 1);
}

void InputHandler::start_pan_glide(double x, double y)
{
    if (!anim_ctrl_ || !active_axes_ || reduced_motion_)
        return;
    add_pan_sample(x, y);
    // The speed over the last moments of the drag: a pointer that rested
    // before the button went up does not glide, and neither does a flick.
    const PanSample& from  = pan_trail_.front();
    const PanSample& to    = pan_trail_.back();
    using Seconds          = std::chrono::duration<double>;
    constexpr double MIN_S = 0.008;
    constexpr double MAX_S = Seconds(PAN_GLIDE_WINDOW).count();
    const double     dt    = std::clamp(Seconds(to.time - from.time).count(), MIN_S, MAX_S);
    double           vx_px = (to.x - from.x) / dt;
    double           vy_px = (to.y - from.y) / dt;
    if (std::hypot(vx_px, vy_px) < MIN_GLIDE_SPEED_PX
        || Seconds(to.time - drag_start_time_).count() < 0.05)
        return;
    constexpr double MAX_PX = 3000.0;
    vx_px                   = std::clamp(vx_px, -MAX_PX, MAX_PX);
    vy_px                   = std::clamp(vy_px, -MAX_PX, MAX_PX);

    // In axis space per second (decades / octaves on a log axis), so the
    // glide goes on at the drag's speed on screen.
    Axes&            ax = *active_axes_;
    const Rect&      vp = viewport_for_axes(active_axes_);
    const AxisLimits lx = axis_space_limits(ax.xscale(), ax.x_limits());
    const AxisLimits ly = axis_space_limits(ax.yscale(), ax.y_limits());
    const auto       vx = static_cast<float>(-vx_px * (lx.max - lx.min) / vp.w);
    const auto       vy = static_cast<float>(vy_px * (ly.max - ly.min) / vp.h);
    anim_ctrl_->animate_inertial_pan(ax, vx, vy, PAN_INERTIA_DURATION);
    leading_axes_.emplace_back(&ax);
}

// ─── 3D camera drag (orbit/pan) on mouse move ──────────────────────────────

void InputHandler::handle_mouse_move_3d_drag(double x, double y)
{
    if (auto* axes3d = dynamic_cast<Axes3D*>(active_axes_base_.get()))
    {
        auto& cam = axes3d->camera();
        auto  dx  = static_cast<float>(x - drag_start_x_);
        auto  dy  = static_cast<float>(y - drag_start_y_);

        if (is_3d_orbit_drag_)
        {
            if (anim_ctrl_)
                anim_ctrl_->cancel_all();
            // A view preset switched to orthographic; orbiting away from the
            // axis view returns to perspective (an explicit choice is kept).
            // The mark stays: a click that undoes jitter restores the
            // orthographic preset camera, which should still count as automatic.
            if (cam.projection_mode == Camera::ProjectionMode::Orthographic
                && axes3d_auto_ortho(axes3d) && (dx != 0.0f || dy != 0.0f))
                cam.projection_mode = Camera::ProjectionMode::Perspective;
            cam.orbit(dx * ORBIT_SENSITIVITY, -dy * ORBIT_SENSITIVITY);
        }
        else if (is_3d_pan_drag_)
        {
            const auto& vp = viewport_for_axes(axes3d);
            axes3d->pan_limits(dx, dy, vp.w, vp.h);
            if (axis_link_mgr_)
                axis_link_mgr_->propagate_from_3d(axes3d);
        }

        drag_start_x_ = x;
        drag_start_y_ = y;
    }
}

// ─── Right-click drag zoom on mouse move ────────────────────────────────────

void InputHandler::handle_mouse_move_rclick_zoom(double x, double y)
{
    const double dx_total = x - rclick_zoom_start_x_;
    const double dy_total = y - rclick_zoom_start_y_;
    const bool   locked   = rclick_zoom_axis_ != ZoomAxis::None;

    // Lock axis direction once drag exceeds threshold
    if (rclick_zoom_axis_ == ZoomAxis::None)
    {
        double abs_dx = std::abs(dx_total);
        double abs_dy = std::abs(dy_total);
        if (abs_dx >= RCLICK_AXIS_LOCK_THRESHOLD || abs_dy >= RCLICK_AXIS_LOCK_THRESHOLD)
        {
            if (rclick_zoom_3d_)
            {
                // 3D: pick the axis whose screen-projected direction best aligns
                // with the drag direction (camera-aware, works at any view angle).
                auto drag_len = static_cast<float>(std::sqrt(abs_dx * abs_dx + abs_dy * abs_dy));
                if (drag_len > 1e-4f)
                {
                    float ndx      = static_cast<float>(dx_total) / drag_len;
                    float ndy      = static_cast<float>(dy_total) / drag_len;
                    float best_dot = -1.0f;
                    int   best_i   = 0;
                    for (int i = 0; i < 3; ++i)
                    {
                        // Use absolute dot product — axis direction or its opposite both zoom
                        float d =
                            std::abs(ndx * rclick_zoom_axis_sx_[i] + ndy * rclick_zoom_axis_sy_[i]);
                        if (d > best_dot)
                        {
                            best_dot = d;
                            best_i   = i;
                        }
                    }
                    static constexpr ZoomAxis kMap[3] = {ZoomAxis::X, ZoomAxis::Y, ZoomAxis::Z};
                    rclick_zoom_axis_                 = kMap[best_i];
                }
            }
            else
            {
                // 2D: 15° cones near horizontal/vertical are pure 1D.
                // Middle angles use proportional XY blending.
                constexpr double kRadToDeg = 57.29577951308232;
                auto angle_deg = static_cast<float>(std::atan2(abs_dy, abs_dx) * kRadToDeg);
                if (angle_deg <= RCLICK_AXIS_1D_THRESHOLD_DEG)
                {
                    rclick_zoom_axis_ = ZoomAxis::X;
                }
                else if (angle_deg >= (90.0f - RCLICK_AXIS_1D_THRESHOLD_DEG))
                {
                    rclick_zoom_axis_ = ZoomAxis::Y;
                }
                else
                {
                    rclick_zoom_axis_ = ZoomAxis::XY;
                }
            }
        }
    }

    // Apply zoom once axis is locked
    if (rclick_zoom_axis_ != ZoomAxis::None)
    {
        // Use the projected screen axis direction in 3D, or the dominant one in 2D.
        // Drag along +axis (or right/up in 2D) = zoom in (shrink range).
        double zoom_x = 0.0;
        double zoom_y = 0.0;
        if (rclick_zoom_3d_)
        {
            const int idx =
                (rclick_zoom_axis_ == ZoomAxis::X) ? 0 : (rclick_zoom_axis_ == ZoomAxis::Y ? 1 : 2);
            zoom_x = dx_total * rclick_zoom_axis_sx_[idx] + dy_total * rclick_zoom_axis_sy_[idx];
        }
        else if (rclick_zoom_axis_ == ZoomAxis::X)
            zoom_x = dx_total;
        else if (rclick_zoom_axis_ == ZoomAxis::Y)
            zoom_y = -dy_total;   // screen Y inverted
        else if (const double sum = std::abs(dx_total) + std::abs(dy_total); sum > 1e-6)
        {
            // Each axis by its share of the way:
            // near-horizontal => mostly X, near-vertical => mostly Y.
            const double both = (dx_total - dy_total) * 0.5;
            zoom_x            = both * std::abs(dx_total) / sum;
            zoom_y            = both * std::abs(dy_total) / sum;
        }
        zoom_x *= -RCLICK_ZOOM_SENSITIVITY;
        zoom_y *= -RCLICK_ZOOM_SENSITIVITY;
        if (!locked)   // the way until the axis is known does not zoom
        {
            const double way    = std::max(std::abs(dx_total), std::abs(dy_total));
            rclick_zoom_done_x_ = zoom_x * RCLICK_AXIS_LOCK_THRESHOLD / way;
            rclick_zoom_done_y_ = zoom_y * RCLICK_AXIS_LOCK_THRESHOLD / way;
        }
        const double factor_x = std::exp(zoom_x - std::exchange(rclick_zoom_done_x_, zoom_x));
        const double factor_y = std::exp(zoom_y - std::exchange(rclick_zoom_done_y_, zoom_y));

        if (rclick_zoom_3d_)
        {
            if (auto* axes3d = dynamic_cast<Axes3D*>(active_axes_base_.get()))
            {
                zoom_ranges_3d(*axes3d,
                               [&]
                               {
                                   const auto f = static_cast<float>(factor_x);
                                   if (rclick_zoom_axis_ == ZoomAxis::X)
                                       axes3d->zoom_limits_x(f);
                                   else if (rclick_zoom_axis_ == ZoomAxis::Y)
                                       axes3d->zoom_limits_y(f);
                                   else if (rclick_zoom_axis_ == ZoomAxis::Z)
                                       axes3d->zoom_limits_z(f);
                               });
                if (axis_link_mgr_)
                    axis_link_mgr_->propagate_from_3d(axes3d);
            }
        }
        else if (active_axes_)
        {
            const double anchor_x = rclick_zoom_anchor_data_x_;
            const double anchor_y = rclick_zoom_anchor_data_y_;

            if (active_axes_->is_presented_buffer_following()
                && (rclick_zoom_axis_ == ZoomAxis::X || rclick_zoom_axis_ == ZoomAxis::XY))
            {
                active_axes_->presented_buffer(
                    live_window(*active_axes_,
                                active_axes_->presented_buffer_seconds() * factor_x));
            }
            else if (rclick_zoom_axis_ == ZoomAxis::X || rclick_zoom_axis_ == ZoomAxis::XY)
            {
                // Zoom anchored at drag-start X position:
                const AxisLimits from = active_axes_->x_limits();
                const AxisLimits z    = clamp_min_span(clamp_max_span(
                    *active_axes_,
                    ViewAxes::X,
                    from,
                    zoom_limits_about(active_axes_->xscale(), from, anchor_x, factor_x)));
                active_axes_->xlim(z.min, z.max);
            }

            if (rclick_zoom_axis_ == ZoomAxis::Y
                || (rclick_zoom_axis_ == ZoomAxis::XY && !active_axes_->keep_y_fitted()))
            {
                // Zoom anchored at drag-start Y position
                const AxisLimits from = active_axes_->y_limits();
                const AxisLimits z    = clamp_min_span(clamp_max_span(
                    *active_axes_,
                    ViewAxes::Y,
                    from,
                    zoom_limits_about(active_axes_->yscale(), from, anchor_y, factor_y)));
                active_axes_->ylim(z.min, z.max);
            }
            if (axis_link_mgr_)
                axis_link_mgr_->propagate_limits(active_axes_,
                                                 active_axes_->x_limits(),
                                                 active_axes_->y_limits());
        }
    }
}

// ─── Pan/BoxZoom drag on mouse move ─────────────────────────────────────────

bool InputHandler::pan_threshold_passed(double x, double y)
{
    // Once past it the drag stays one, also when it comes back to its start.
    if (std::hypot(x - drag_start_x_, y - drag_start_y_) >= click_distance())
        drag_moved_ = true;
    return drag_moved_;
}

void InputHandler::handle_mouse_move_pan_drag(double x, double y)
{
    // Ctrl+drag box zoom in Pan mode: update box rect
    if (ctrl_box_zoom_active_)
    {
        move_box_zoom_corner(x, y);
        return;
    }

    if (tool_mode_ == ToolMode::Pan)
    {
        add_pan_sample(x, y);
        if (!pan_threshold_passed(x, y))
            return;

        // Pan logic
        const auto& vp = viewport_for_axes(active_axes_);

        // Compute drag delta in screen pixels
        double dx_screen = x - drag_start_x_;
        double dy_screen = y - drag_start_y_;

        // Convert pixel delta to a fraction of the axis span and shift in
        // axis space (double precision to avoid catastrophic cancellation at
        // deep zoom; log axes pan by whole ratios instead of going negative).
        const AxisLimits new_x = pan_limits(active_axes_->xscale(),
                                            {drag_start_xlim_min_, drag_start_xlim_max_},
                                            -dx_screen / vp.w);
        const AxisLimits new_y = pan_limits(active_axes_->yscale(),
                                            {drag_start_ylim_min_, drag_start_ylim_max_},
                                            dy_screen / vp.h);

        active_axes_->xlim(new_x.min, new_x.max);
        if (!active_axes_->keep_y_fitted())
            active_axes_->ylim(new_y.min, new_y.max);

        // Propagate pan to linked axes
        if (axis_link_mgr_)
        {
            axis_link_mgr_->propagate_limits(active_axes_,
                                             active_axes_->x_limits(),
                                             active_axes_->y_limits());
        }
    }
    else if (tool_mode_ == ToolMode::BoxZoom)
    {
        // Box zoom logic
        move_box_zoom_corner(x, y);
    }
}

void InputHandler::move_box_zoom_corner(double x, double y)
{
    // The box ends at the edge of the plot: there is nothing to see past it.
    const Rect& vp = viewport_for_axes(active_axes_);
    box_zoom_.x1   = std::clamp<double>(x, vp.x, static_cast<double>(vp.x) + vp.w);
    box_zoom_.y1   = std::clamp<double>(y, vp.y, static_cast<double>(vp.y) + vp.h);
}

// ─── Scroll: 3D zoom ───────────────────────────────────────────────────────

void InputHandler::handle_scroll_3d(Axes3D* axes3d,
                                    double  y_offset,
                                    double  cursor_x,
                                    double  cursor_y,
                                    bool    zoom_ranges)
{
    if (!axes3d || y_offset == 0.0)
        return;

    const bool      smooth = eases_in(y_offset);
    const ViewGlide glide  = std::exchange(glide_, {});
    const bool      same   = glide.axes.is(axes3d) && glide.ranges_3d == zoom_ranges;
    if (glide.running() && !same)
        finish_glide(glide);

    ViewState   before    = capture_view_3d(axes3d);
    const float clamped_y = static_cast<float>(std::clamp(y_offset, -10.0, 10.0));
    // Symmetric exponential zoom: +1 and -1 are exact inverses, and fractional
    // trackpad deltas scale proportionally instead of jumping by +-10%.
    float factor = std::pow(1.0f / (1.0f + ZOOM_3D_FACTOR), clamped_y);
    if (same && !glide.end.empty())   // and what earlier steps have left
    {
        const AxesView& now   = before.front();
        const AxesView& end   = glide.end.front();
        const bool      persp = now.camera.projection_mode == Camera::ProjectionMode::Perspective;
        const double    left  = zoom_ranges ? (end.x.max - end.x.min) / (now.x.max - now.x.min)
                                : persp     ? end.camera.distance / now.camera.distance
                                            : end.camera.ortho_size / now.camera.ortho_size;
        if (std::isfinite(left) && left > 0.0)
            factor *= static_cast<float>(left);
    }
    if (zoom_ranges)
    {
        // Shift+wheel: scale the axis ranges about their centres (the box
        // keeps its size, the data inside it grows or shrinks).
        zoom_ranges_3d(*axes3d, [&] { axes3d->zoom_limits(factor); });
        if (axis_link_mgr_)
            axis_link_mgr_->propagate_from_3d(axes3d);
    }
    else
    {
        // Move the camera (perspective distance / orthographic size) toward
        // the point under the cursor: the ranges stay, so nothing is clipped
        // at the box faces, and the point under the cursor stays put.
        if (anim_ctrl_)
            anim_ctrl_->cancel_for_camera(&axes3d->camera());
        Camera&     cam      = axes3d->camera();
        const bool  persp    = cam.projection_mode == Camera::ProjectionMode::Perspective;
        const float size_old = persp ? cam.distance : cam.ortho_size;
        cam.zoom(factor);
        const float size_new = persp ? cam.distance : cam.ortho_size;
        const float f        = size_old > 0.0f ? size_new / size_old : 1.0f;
        const auto& vp       = axes3d->viewport();
        if (f > 0.0f && f != 1.0f && vp.w > 1.0f && vp.h > 1.0f)
        {
            // Pixels from the viewport centre; Camera::pan() moves the
            // content by (dx, dy) pixels at the target's depth.
            const float cx = static_cast<float>(cursor_x) - (vp.x + vp.w * 0.5f);
            const float cy = static_cast<float>(cursor_y) - (vp.y + vp.h * 0.5f);
            const float k  = (1.0f - f) / f;
            cam.pan(-cx * k, -cy * k, vp.w, vp.h);
        }
    }
    ViewState after = capture_view_3d(axes3d);
    if (smooth || same)
    {
        // Back to where the view is; advance_glide() takes it to the end.
        const AxesView& now = before.front();
        if (zoom_ranges)
            set_ranges(*axes3d, now.x, now.y, now.z);
        else
            axes3d->camera() = now.camera;
        glide_.axes      = axes3d;
        glide_.now       = capture_view_3d(axes3d);
        glide_.end       = after;
        glide_.ranges_3d = zoom_ranges;
    }
    // One view-history entry (and undo step) per wheel burst.
    record_view_change_3d(axes3d,
                          zoom_ranges ? "Zoom 3D ranges" : "Zoom 3D",
                          std::move(before),
                          std::move(after),
                          zoom_ranges ? "wheel3d_ranges" : "wheel3d",
                          WHEEL_COALESCE_WINDOW);
}

// ─── Scroll: 2D zoom / horizontal pan ───────────────────────────────────────

namespace
{
// Give @p ax these limits; a dimension that has them stays as it is, automatic too.
void set_limits(Axes* ax, const AxisLimits& x, const AxisLimits& y)
{
    if (!ax)
        return;
    const AxisLimits now_x = ax->x_limits();
    const AxisLimits now_y = ax->y_limits();
    if (now_x.min != x.min || now_x.max != x.max)
        ax->xlim(x.min, x.max);
    if ((now_y.min != y.min || now_y.max != y.max) && !ax->keep_y_fitted())
        ax->ylim(y.min, y.max);
}

bool same_limits(const AxisLimits& a, const AxisLimits& b)
{
    return a.min == b.min && a.max == b.max;
}

bool same_ranges(const Axes3D& ax, const AxesView& v)
{
    return same_limits(ax.x_limits(), v.x) && same_limits(ax.y_limits(), v.y)
           && same_limits(ax.z_limits(), v.z);
}

bool same_angles(const Camera& a, const Camera& b)
{
    return a.azimuth == b.azimuth && a.elevation == b.elevation;
}

bool same_place(const Camera& a, const Camera& b)
{
    return a.distance == b.distance && a.ortho_size == b.ortho_size && a.target.x == b.target.x
           && a.target.y == b.target.y && a.target.z == b.target.z;
}
}   // namespace

void InputHandler::handle_scroll_2d(double   x_offset,
                                    double   y_offset,
                                    double   cursor_x,
                                    double   cursor_y,
                                    ViewAxes axes)
{
    if (!active_axes_)
        return;
    // Y follows by itself; a step for the y axis alone ends that.
    if (axes == ViewAxes::Both && active_axes_->keep_y_fitted())
        axes = ViewAxes::X;

    const bool      smooth = eases_in(y_offset);
    const ViewGlide glide  = std::exchange(glide_, {});
    const bool      same   = glide.axes.is(active_axes_.get());
    if (glide.running() && !same)
        finish_glide(glide);

    // An inertial glide or animated zoom still running ends here.
    finalize_pending_view();
    cancel_view_animations(active_axes_);

    const auto& vp = viewport_for_axes(active_axes_);

    // Compute cursor position in data space
    float saved_vp_x = vp_x_;
    float saved_vp_y = vp_y_;
    float saved_vp_w = vp_w_;
    float saved_vp_h = vp_h_;
    vp_x_            = vp.x;
    vp_y_            = vp.y;
    vp_w_            = vp.w;
    vp_h_            = vp.h;

    double data_x = NAN;
    double data_y = NAN;
    screen_to_data(cursor_x, cursor_y, data_x, data_y);

    vp_x_ = saved_vp_x;
    vp_y_ = saved_vp_y;
    vp_w_ = saved_vp_w;
    vp_h_ = saved_vp_h;

    // Wider tick labels move an edge of the plot by a few pixels, and with it the
    // data under a pointer at rest.  Its next steps stay about the same point, or
    // every one of them would multiply that error.
    if (wheel_anchor_.axes.is(active_axes_.get()) && wheel_anchor_.cursor_x == cursor_x
        && wheel_anchor_.cursor_y == cursor_y)
    {
        constexpr double MAX_SHIFT_PX = 12.0;   // further: the view was moved
        const auto keep = [](ScaleType sc, const AxisLimits& lim, float px, double was, double& at)
        {
            const AxisLimits a = axis_space_limits(sc, lim);
            const double     d = to_axis_space(sc, was) - to_axis_space(sc, at);
            if (std::abs(d / (a.max - a.min)) * px <= MAX_SHIFT_PX)
                at = was;
        };
        keep(active_axes_->xscale(), active_axes_->x_limits(), vp.w, wheel_anchor_.data_x, data_x);
        keep(active_axes_->yscale(), active_axes_->y_limits(), vp.h, wheel_anchor_.data_y, data_y);
    }
    wheel_anchor_.axes     = active_axes_.get();
    wheel_anchor_.cursor_x = cursor_x;
    wheel_anchor_.cursor_y = cursor_y;
    wheel_anchor_.data_x   = data_x;
    wheel_anchor_.data_y   = data_y;

    const bool zoom_x = view_axes_has_x(axes);
    const bool zoom_y = view_axes_has_y(axes);

    // Exponential zoom: symmetric in both directions.
    // scroll up (y_offset>0) → factor<1 (zoom in), scroll down → factor>1 (zoom out)
    float factor = std::pow(1.0f / (1.0f + ZOOM_FACTOR), static_cast<float>(y_offset));
    factor       = std::clamp(factor, 0.1f, 10.0f);

    // Live views keep following while the user changes the visible history
    // span with the wheel. Manual Y overrides are handled separately.
    if (y_offset != 0.0 && zoom_x && active_axes_->is_presented_buffer_following()
        && active_axes_->has_presented_buffer())
    {
        const float now  = active_axes_->presented_buffer_seconds();
        const float from = same && glide.seconds_end > 0.0f ? glide.seconds_end : now;
        const float to   = live_window(*active_axes_, static_cast<double>(from) * factor);
        if (smooth || same)
        {
            glide_.axes        = active_axes_.get();
            glide_.seconds_now = now;
            glide_.seconds_end = to;
        }
        else
        {
            active_axes_->presented_buffer(to);
        }
        return;
    }

    const ViewState before = capture_view(active_axes_);
    const char*     label  = "Zoom";
    std::string     key;

    // What earlier steps have left, as a factor of each span: the view goes on
    // from where it is, about the point that is under the pointer now.
    double      left_x = 1.0;
    double      left_y = 1.0;
    const auto* end    = same ? find_axes_view(glide.end, active_axes_) : nullptr;
    if (end)
    {
        const auto left = [](ScaleType scale, const AxisLimits& now, const AxisLimits& to)
        {
            const AxisLimits a = axis_space_limits(scale, now);
            const AxisLimits b = axis_space_limits(scale, to);
            const double     f = (b.max - b.min) / (a.max - a.min);
            return std::isfinite(f) && f > 0.0 ? f : 1.0;
        };
        left_x = left(active_axes_->xscale(), before.front().x, end->x);
        if (!active_axes_->keep_y_fitted())
            left_y = left(active_axes_->yscale(), before.front().y, end->y);
    }

    // Double precision preserves deep zoom; log / sqrt axes zoom in axis
    // space so the cursor stays fixed on screen.
    if (y_offset != 0.0 || end)
    {
        bool at_limit  = false;
        bool at_widest = false;
        if (zoom_x || left_x != 1.0)
        {
            bool             clamped = false;
            const AxisLimits from    = active_axes_->x_limits();
            AxisLimits       zx      = clamp_min_span(zoom_limits_about(active_axes_->xscale(),
                                                             from,
                                                             data_x,
                                                             zoom_x ? left_x * factor : left_x),
                                           &clamped);
            at_limit                 = at_limit || clamped;
            zx = clamp_max_span(*active_axes_, ViewAxes::X, end ? end->x : from, zx, &clamped);
            at_widest = at_widest || clamped;
            active_axes_->xlim(zx.min, zx.max);
        }
        if (zoom_y || left_y != 1.0)
        {
            bool             clamped = false;
            const AxisLimits from    = active_axes_->y_limits();
            AxisLimits       zy      = clamp_min_span(zoom_limits_about(active_axes_->yscale(),
                                                             from,
                                                             data_y,
                                                             zoom_y ? left_y * factor : left_y),
                                           &clamped);
            at_limit                 = at_limit || clamped;
            zy = clamp_max_span(*active_axes_, ViewAxes::Y, end ? end->y : from, zy, &clamped);
            at_widest = at_widest || clamped;
            active_axes_->ylim(zy.min, zy.max);
        }
        // Zooming further would only blur the numbers: say so (S3-09).
#ifdef SPECTRA_USE_IMGUI
        if (at_limit && toasts_)
            ui::say_max_zoom(*toasts_);
        if (at_widest && toasts_)
            toasts_->info_replacing("view.min_zoom", "Minimum zoom", "The view cannot get wider");
#else
        (void)at_limit;
        (void)at_widest;
#endif
        label = axes == ViewAxes::X ? "Zoom X" : (axes == ViewAxes::Y ? "Zoom Y" : "Zoom");
        key   = "zoom";
    }

    // Horizontal wheel / trackpad swipe pans X (positive = scroll left).
    const bool pan_x = x_offset != 0.0 && axes != ViewAxes::Y;
    const auto pan   = [&]()
    {
        const AxisLimits px = pan_limits(active_axes_->xscale(),
                                         active_axes_->x_limits(),
                                         -x_offset * WHEEL_PAN_FRACTION);
        active_axes_->xlim(px.min, px.max);
    };
    if (pan_x)
    {
        pan();
        if (key.empty())
        {
            label = "Pan X";
            key   = "pan";
        }
    }

    if (key.empty())
        return;

    // Linked axes follow (each takes the linked dimension's new limits).
    const auto move_peers = [&]()
    {
        if (axis_link_mgr_)
            axis_link_mgr_->propagate_limits(active_axes_,
                                             active_axes_->x_limits(),
                                             active_axes_->y_limits());
    };
    move_peers();
    ViewState after = capture_view(active_axes_);
    if (smooth || end)
    {
        // Back to where the view is; advance_glide() takes it to the end.  A
        // pan is made at once.
        for (const AxesView& v : before)
            set_limits(v.axes, v.x, v.y);
        mark_twins_synced(before);
        if (pan_x)
        {
            pan();
            move_peers();
        }
        glide_.axes = active_axes_.get();
        glide_.now  = capture_view(active_axes_);
        glide_.end  = after;
    }

    // One history entry per wheel burst on this axes / axis combination.
    key += ":" + std::to_string(active_axes_.id()) + ":" + std::to_string(static_cast<int>(axes));
    record_view_change(figure_,
                       label,
                       before,
                       std::move(after),
                       std::move(key),
                       WHEEL_COALESCE_WINDOW);
}

// ─── Wheel steps on their way ──────────────────────────────────────────────

void InputHandler::set_smooth_wheel(bool on)
{
    smooth_wheel_ = on;
    if (!on)
        finish_glide(std::exchange(glide_, {}));
}

bool InputHandler::eases_in(double y_offset)
{
    // A wheel moves in whole notches.  Smaller steps come from a touchpad (or
    // a fine wheel): they are smooth already, and larger ones among them too.
    const Clock::time_point now = Clock::now();
    if (y_offset != 0.0 && std::abs(y_offset) < 1.0)
        fine_scroll_ = now;
    return smooth_wheel_ && !reduced_motion_ && std::abs(y_offset) >= 1.0
           && now - fine_scroll_ > FINE_SCROLL_WINDOW;
}

void InputHandler::set_ranges(Axes3D&           ax,
                              const AxisLimits& x,
                              const AxisLimits& y,
                              const AxisLimits& z)
{
    ax.xlim(x.min, x.max);
    ax.ylim(y.min, y.max);
    ax.zlim(z.min, z.max);
    if (axis_link_mgr_)
        axis_link_mgr_->propagate_from_3d(&ax);
}

ViewState InputHandler::capture_figure_view_3d(Figure& fig) const
{
    ViewState state;
    for (auto& ax : fig.all_axes_mut())
        if (auto* ax3d = dynamic_cast<Axes3D*>(ax.get()))
            state.push_back(capture_view_3d(ax3d).front());
    return state;
}

void InputHandler::ease_3d_views_from(const ViewState& before)
{
    finish_glide(std::exchange(glide_, {}));
    if (!anim_ctrl_)
        return;
    ViewGlide glide;
    // Every end first: putting one plot back moves the ones linked to it.
    ViewState starts;
    for (const AxesView& from : before)
    {
        Axes3D* ax = from.axes3d;
        if (!ax)
            continue;
        const Camera& cam = ax->camera();
        if (same_ranges(*ax, from) && same_place(cam, from.camera) && same_angles(cam, from.camera))
            continue;
        glide.end.push_back(capture_view_3d(ax).front());
        starts.push_back(from);
    }
    for (const AxesView& from : starts)
    {
        Axes3D* ax  = from.axes3d;
        Camera& cam = ax->camera();
        anim_ctrl_->cancel_for_camera(&cam);
        if (!same_ranges(*ax, from))
            set_ranges(*ax, from.x, from.y, from.z);
        cam.distance   = from.camera.distance;
        cam.ortho_size = from.camera.ortho_size;
        cam.target     = from.camera.target;
        cam.azimuth    = from.camera.azimuth;
        cam.elevation  = from.camera.elevation;
        cam.update_position_from_orbit();
        glide.axes = ax;
    }
    for (const AxesView& v : glide.end)   // linked ranges may have moved it since
        glide.now.push_back(capture_view_3d(v.axes3d).front());
    glide.duration = AUTOFIT_ANIM_DURATION;
    glide_         = std::move(glide);
}

void InputHandler::fit_axes3d(Axes3D* ax, const char* label)
{
    if (!ax)
        return;
    ViewState before = capture_view_3d(ax);
    ax->auto_fit();
    if (axis_link_mgr_)
        axis_link_mgr_->propagate_from_3d(ax);
    ViewState after = capture_view_3d(ax);
    ease_3d_views_from(before);
    record_view_change_3d(ax, label, std::move(before), std::move(after));
}

void InputHandler::finish_glide(const ViewGlide& glide)
{
    if (Axes* ax = dynamic_cast<Axes*>(glide.axes.get()); ax && glide.seconds_end > 0.0f)
    {
        if (ax->is_presented_buffer_following())
            ax->presented_buffer(glide.seconds_end);
        return;
    }
    for (const AxesView& v : glide.end)
    {
        set_limits(v.axes, v.x, v.y);
        Axes3D* ax3d = v.axes3d;
        if (!ax3d)
            continue;
        if (!same_ranges(*ax3d, v))
            set_ranges(*ax3d, v.x, v.y, v.z);
        Camera& cam    = ax3d->camera();
        cam.distance   = v.camera.distance;
        cam.ortho_size = v.camera.ortho_size;
        cam.target     = v.camera.target;
        // Only a glide that turns it: a program may be turning it meanwhile.
        if (const AxesView* now = find_axes3d_view(glide.now, ax3d);
            now && !same_angles(now->camera, v.camera))
        {
            cam.azimuth   = v.camera.azimuth;
            cam.elevation = v.camera.elevation;
        }
        cam.update_position_from_orbit();
    }
    mark_twins_synced(glide.end);
}

void InputHandler::advance_glide(float dt)
{
    if (!glide_.running())
        return;
    // The first frame may come after an idle wait: it takes one frame's step.
    if (glide_.elapsed == 0.0f && !reduced_motion_)
        dt = std::min(dt, 1.0f / 60.0f);
    // Ease out: the share of the way still to go that this frame takes.
    const float left_before = 1.0f - glide_.elapsed / glide_.duration;
    glide_.elapsed += dt;
    const float  left_after = 1.0f - glide_.elapsed / glide_.duration;
    const bool   last       = left_after <= 0.0f;
    const float  ratio      = last ? 0.0f : left_after / left_before;
    const double share      = 1.0 - static_cast<double>(ratio * ratio * ratio);

    if (glide_.seconds_end > 0.0f)
    {
        Axes* ax = dynamic_cast<Axes*>(glide_.axes.get());
        if (!ax || !ax->is_presented_buffer_following()
            || ax->presented_buffer_seconds() != glide_.seconds_now)
        {
            glide_ = {};
            return;
        }
        ax->presented_buffer(last ? glide_.seconds_end
                                  : glide_.seconds_now
                                        + (glide_.seconds_end - glide_.seconds_now)
                                              * static_cast<float>(share));
        glide_.seconds_now = ax->presented_buffer_seconds();
        if (last)
            glide_ = {};
        return;
    }

    // Something else set the view (a command, a program, live data): leave it.
    const auto moves_x = [this](size_t i)
    { return !same_limits(glide_.now[i].x, glide_.end[i].x); };
    const auto moves_y = [this](size_t i)
    { return !glide_.end[i].keep_y && !same_limits(glide_.now[i].y, glide_.end[i].y); };
    bool ours = glide_.axes.get() != nullptr && glide_.now.size() == glide_.end.size();
    for (size_t i = 0; ours && i < glide_.now.size(); ++i)
    {
        const AxesView& now = glide_.now[i];
        if (const Axes* ax = now.axes)
            ours = (!moves_x(i) || same_limits(ax->x_limits(), now.x))
                   && (!moves_y(i) || same_limits(ax->y_limits(), now.y));
        else if (const Axes3D* ax3d = now.axes3d)
            ours = same_ranges(*ax3d, now) && same_place(ax3d->camera(), now.camera)
                   && (same_angles(now.camera, glide_.end[i].camera)
                       || same_angles(now.camera, ax3d->camera()));
        else
            ours = false;
    }
    if (!ours)
    {
        glide_ = {};
        return;
    }
    if (last)
    {
        finish_glide(std::exchange(glide_, {}));
        return;
    }
    for (size_t i = 0; i < glide_.now.size(); ++i)
    {
        const AxesView& now = glide_.now[i];
        const AxesView& end = glide_.end[i];
        if (Axes* ax = now.axes)
        {
            const AxisLimits x = lerp_limits(ax->xscale(), now.x, end.x, share);
            const AxisLimits y = lerp_limits(ax->yscale(), now.y, end.y, share);
            if (moves_x(i))
                ax->xlim(x.min, x.max);
            if (moves_y(i))
                ax->ylim(y.min, y.max);
        }
        else if (Axes3D* ax3d = now.axes3d)
        {
            const auto to = [share](const AxisLimits& a, const AxisLimits& b)
            { return lerp_limits(ScaleType::Linear, a, b, share); };
            if (!same_ranges(*ax3d, end))
                set_ranges(*ax3d, to(now.x, end.x), to(now.y, end.y), to(now.z, end.z));
            Camera&    cam = ax3d->camera();
            const auto f   = static_cast<float>(share);
            cam.distance += (end.camera.distance - cam.distance) * f;
            cam.ortho_size += (end.camera.ortho_size - cam.ortho_size) * f;
            cam.target = cam.target + (end.camera.target - cam.target) * share;
            if (!same_angles(now.camera, end.camera))
            {
                cam.azimuth += (end.camera.azimuth - cam.azimuth) * f;
                cam.elevation += (end.camera.elevation - cam.elevation) * f;
            }
            cam.update_position_from_orbit();
        }
    }
    mark_twins_synced(glide_.end);
    // As they were taken: a linked or shared axes may have moved with another.
    for (AxesView& v : glide_.now)
    {
        if (Axes* ax = v.axes)
            v = axes_view_of(*ax);
        else if (Axes3D* ax3d = v.axes3d)
            v = capture_view_3d(ax3d).front();
    }
}

// ─── View history ───────────────────────────────────────────────────────────

ViewState InputHandler::capture_view(Axes* ax) const
{
    ViewState state;
    if (!ax)
        return state;
    const auto add = [&state](Axes& a)
    {
        if (!find_axes_view(state, &a))
            state.push_back(axes_view_of(a));
        // The right Y axis (twinx) moves with the left one.
        a.sync_twin_y();
        if (a.twin() && !find_axes_view(state, a.twin()))
            state.push_back(axes_view_of(*a.twin()));
    };
    add(*ax);
    if (axis_link_mgr_)
        for (Axes* peer : axis_link_mgr_->linked_peers(ax))
            if (peer)
                add(*peer);
    return state;
}

ViewState InputHandler::capture_figure_view(const Figure& fig)
{
    ViewState state;
    for (const auto& ax : fig.axes())
    {
        if (!ax)
            continue;
        ax->sync_twin_y();
        state.push_back(axes_view_of(*ax));
        if (ax->twin())   // the right Y axis (twinx)
            state.push_back(axes_view_of(*ax->twin()));
    }
    return state;
}

ViewState InputHandler::capture_view_with_twin(Axes* ax) const
{
    return capture_view(ax && ax->is_twin() ? ax->twin_host() : ax);
}

ViewState InputHandler::capture_view_3d(Axes3D* ax) const
{
    ViewState state;
    if (!ax)
        return state;
    AxesView v;
    v.axes3d     = ax;
    v.x          = ax->x_limits();
    v.y          = ax->y_limits();
    v.z          = ax->z_limits();
    v.camera     = ax->camera();
    v.auto_ortho = axes3d_auto_ortho(ax);
    state.push_back(v);
    return state;
}

void InputHandler::record_view_change_3d(Axes3D*                             ax,
                                         std::string                         label,
                                         ViewState                           before,
                                         ViewState                           after,
                                         std::string                         coalesce_key,
                                         std::chrono::steady_clock::duration coalesce_window)
{
    if (!ax || !figure_)
        return;
    if (after.empty())
        after = capture_view_3d(ax);
    record_view_change(figure_,
                       std::move(label),
                       std::move(before),
                       std::move(after),
                       std::move(coalesce_key),
                       coalesce_window);
}

void InputHandler::record_figure_view_change(Figure&                      fig,
                                             std::string                  label,
                                             ViewState                    before,
                                             ViewState                    after,
                                             const std::function<void()>& fit_3d)
{
    const ViewState before3d = capture_figure_view_3d(fig);
    fit_3d();
    const ViewState after3d = capture_figure_view_3d(fig);
    before.insert(before.end(), before3d.begin(), before3d.end());
    after.insert(after.end(), after3d.begin(), after3d.end());
    ease_3d_views_from(before3d);
    record_view_change(&fig, std::move(label), std::move(before), std::move(after));
}

void InputHandler::cancel_view_animations(Axes* ax)
{
    if (!ax)
        return;
    if (glide_.axes.is(ax) || find_axes_view(glide_.end, ax))
        glide_ = {};
    std::erase_if(y_fits_, [ax](const YFit& f) { return !f.kept && f.axes.is(ax); });
    if (anim_ctrl_)
        anim_ctrl_->cancel_for_axes(ax);
    if (ax->twin())
        cancel_view_animations(ax->twin());
}

void InputHandler::move_linked(Axes*      ax,
                               AxisLimits x,
                               AxisLimits y,
                               bool       animated,
                               ViewState& after)
{
    if (!ax || !axis_link_mgr_)
        return;
    const std::vector<Axes*> peers = axis_link_mgr_->linked_peers(ax);
    if (peers.empty())
        return;
    ViewState now;
    for (Axes* peer : peers)
    {
        cancel_view_animations(peer);
        peer->sync_twin_y();
        now.push_back(axes_view_of(*peer));
        if (peer->twin())
            now.push_back(axes_view_of(*peer->twin()));
    }
    axis_link_mgr_->propagate_limits(ax, x, y);
    for (Axes* peer : peers)
        peer->sync_twin_y();
    for (const AxesView& v : now)
        set_axes_view(after, axes_view_of(*v.axes));
    if (!animated)
        return;
    // Back to where they are now; update() moves them along with @p ax.
    for (const AxesView& v : now)
    {
        const AxisLimits px = v.axes->x_limits();
        const AxisLimits py = v.axes->y_limits();
        if (px.min != v.x.min || px.max != v.x.max)
            v.axes->xlim(v.x.min, v.x.max);
        if ((py.min != v.y.min || py.max != v.y.max) && !v.axes->keep_y_fitted())
            v.axes->ylim(v.y.min, v.y.max);
    }
    mark_twins_synced(now);
    leading_axes_.emplace_back(ax);
}

namespace
{
// The limits of @p ax on the X (or Y) axis that fit its own data.
AxisLimits fitted_on(const Axes& ax, LinkAxis dim)
{
    AxisLimits x;
    AxisLimits y;
    ax.fitted_limits(x, y);
    return dim == LinkAxis::X ? x : y;
}

// The right Y axis of @p ax once the left one has the range @p y (it moves
// along: Axes::sync_twin_y).  Both are left as they are.
AxesView twin_at(Axes& ax, const AxisLimits& y)
{
    ax.sync_twin_y();
    const ViewState now{axes_view_of(ax), axes_view_of(*ax.twin())};
    ax.ylim(y.min, y.max);
    ax.sync_twin_y();
    const AxesView there = axes_view_of(*ax.twin());
    for (const AxesView& v : now)
    {
        v.axes->ylim(v.y.min, v.y.max);
        if (v.auto_y)
            v.axes->clear_ylim();
    }
    ax.mark_twin_y_synced();
    return there;
}

// Alike to the eye: both ends within 1 % of the span on screen.
bool looks_same(const Axes& ax, LinkAxis dim, AxisLimits a, AxisLimits b)
{
    const ScaleType s = dim == LinkAxis::X ? ax.xscale() : ax.yscale();
    a                 = axis_space_limits(s, a);
    b                 = axis_space_limits(s, b);
    const double tol  = 0.01 * std::abs(b.max - b.min);
    return std::abs(a.min - b.min) <= tol && std::abs(a.max - b.max) <= tol;
}
}   // namespace

std::optional<AxisLimits> InputHandler::linked_fit(const Axes& ax, LinkAxis dim) const
{
    if (!axis_link_mgr_)
        return std::nullopt;
    const std::vector<Axes*> peers = axis_link_mgr_->linked_peers(&ax, dim);
    if (peers.empty())
        return std::nullopt;
    std::optional<AxisLimits> all;
    const auto                add = [&](const Axes& a)
    {
        if (a.series().empty())
            return;
        const AxisLimits own = fitted_on(a, dim);
        all = all ? AxisLimits{std::min(all->min, own.min), std::max(all->max, own.max)} : own;
    };
    add(ax);
    for (const Axes* peer : peers)
        add(*peer);
    return all;
}

void InputHandler::release_linked(const Axes& ax, bool following, bool animated, ViewState& after)
{
    if (!axis_link_mgr_)
        return;
    const auto on_x = axis_link_mgr_->linked_peers(&ax, LinkAxis::X);
    const auto on_y = axis_link_mgr_->linked_peers(&ax, LinkAxis::Y);
    for (Axes* peer : axis_link_mgr_->linked_peers(&ax))
    {
        const AxesView* moved = find_axes_view(after, peer);
        if (!moved || peer->series().empty())
            continue;
        AxesView   v        = *moved;
        const auto fits_own = [&](const std::vector<Axes*>& linked, LinkAxis dim, AxisLimits to)
        {
            return std::find(linked.begin(), linked.end(), peer) != linked.end()
                   && looks_same(*peer, dim, fitted_on(*peer, dim), to);
        };
        // Follows live data along with the fitted plot: fixed limits stop it.
        if (following && peer->has_presented_buffer()
            && std::find(on_x.begin(), on_x.end(), peer) != on_x.end())
        {
            peer->clear_xlim();
            peer->resume_follow();
            v = axes_view_of(*peer);
        }
        const bool free_x = fits_own(on_x, LinkAxis::X, v.x);
        const bool free_y = fits_own(on_y, LinkAxis::Y, v.y);
        v.auto_x          = v.auto_x || free_x;
        v.auto_y          = v.auto_y || free_y;
        set_axes_view(after, v);
        if (animated)
        {
            AxesView end = v;
            end.auto_x   = free_x;
            end.auto_y   = free_y;
            std::erase_if(linked_fits_, [&](const AxesView& f) { return f.axes == peer; });
            linked_fits_.push_back(end);
            continue;
        }
        if (free_x)
            peer->clear_xlim();
        if (free_y)
            peer->clear_ylim();
    }
}

void InputHandler::fit_axes_with_links(Axes* ax, const char* label)
{
    if (ax && ax->is_twin())
        ax = ax->twin_host();
    if (!ax)
        return;
    finalize_pending_view();
    const ViewState before   = capture_view_with_twin(ax);
    ViewState       after    = before;
    const bool      animated = fit_axes(ax, after);
    if (const AxesView* fitted = find_axes_view(after, ax))
    {
        const AxisLimits x         = fitted->x;
        const AxisLimits y         = fitted->y;
        const bool       following = fitted->following;
        move_linked(ax, x, y, animated, after);
        release_linked(*ax, following, animated, after);
    }
    record_view_change(figure_, label, before, std::move(after));
}

void InputHandler::zoom_view(Axes* ax, AxisLimits x, AxisLimits y, const char* label)
{
    if (!ax)
        return;
    finalize_pending_view();
    const ViewState before   = capture_view(ax);
    ViewState       after    = before;
    const bool      animated = anim_ctrl_ != nullptr;
    if (ax->keep_y_fitted())
    {
        const AxisLimits now = ax->y_limits();
        if (same_limits(x, ax->x_limits()))   // y by hand
            ax->ylim(now.min, now.max);
        else
            y = now;
    }
    // No narrower than the wheel goes (S3-09); an axis that stays is left alone.
    bool       at_limit = false;
    const auto limited  = [&at_limit](AxisLimits to, const AxisLimits& now)
    {
        bool             clamped = false;
        const AxisLimits out     = same_limits(to, now) ? to : clamp_min_span(to, &clamped);
        at_limit                 = at_limit || clamped;
        return out;
    };
    x = limited(x, ax->x_limits());
    y = limited(y, ax->y_limits());
#ifdef SPECTRA_USE_IMGUI
    if (at_limit && toasts_)
        ui::say_max_zoom(*toasts_);
#endif
    const bool kept = ax->keep_y_fitted();
    if (ax->twin() && !kept && !ax->twin()->keep_y_fitted())
        set_axes_view(after, twin_at(*ax, y));
    if (anim_ctrl_)
    {
        anim_ctrl_->animate_axis_limits(*ax, x, y, ZOOM_ANIM_DURATION, ease::ease_out);
    }
    else
    {
        set_axes_xlim(ax, x.min, x.max);
        if (!kept)
            set_axes_ylim(ax, y.min, y.max);
    }
    AxesView end{ax, x, y};
    end.keep_y = kept;
    set_axes_view(after, end);
    move_linked(ax, x, y, animated, after);
    record_view_change(figure_, label, before, std::move(after));
}

void InputHandler::zoom_x(const std::vector<Axes*>& plots, double lo, double hi, const char* label)
{
    finalize_pending_view();
    ViewState before;
    for (Axes* ax : plots)
        for (const AxesView& v : capture_view(ax))
            if (!find_axes_view(before, v.axes))
                before.push_back(v);
    if (before.empty())
        return;
    for (Axes* ax : plots)
    {
        cancel_view_animations(ax);
        const AxisLimits now = ax->x_limits();
        if (now.min <= now.max)
            set_axes_xlim(ax, lo, hi);
        else
            set_axes_xlim(ax, hi, lo);
        if (axis_link_mgr_)
            axis_link_mgr_->propagate_limits(ax, ax->x_limits(), ax->y_limits());
    }
    ViewState after;
    for (const AxesView& v : before)
        after.push_back(axes_view_of(*v.axes));
    record_view_change(figure_, label, std::move(before), std::move(after));
}

bool InputHandler::fit_axes(Axes* ax, ViewState& after, const HomeView* home)
{
    if (ax && ax->is_twin())
        ax = ax->twin_host();
    if (!ax)
        return false;
    cancel_view_animations(ax);
    const AxisLimits old_x     = ax->x_limits();
    const AxisLimits old_y     = ax->y_limits();
    Axes*            right     = ax->twin();
    const AxisLimits old_right = right ? right->y_limits() : AxisLimits{};
    AxesView         target    = fit_view(*ax, home);
    // Linked axes show one range: the data of them all.  One that runs
    // backwards stays so, with fixed limits.
    const auto all_data = [&](LinkAxis dim, const AxisLimits& old)
    {
        std::optional<AxisLimits> all = linked_fit(*ax, dim);
        if (all && old.min > old.max)
            std::swap(all->min, all->max);
        return all;
    };
    const bool backwards_x = !home && old_x.min > old_x.max;
    const bool backwards_y = !home && old_y.min > old_y.max;
    if ((target.auto_x || backwards_x) && !target.following)
        if (const auto x = all_data(LinkAxis::X, old_x);
            x && !looks_same(*ax, LinkAxis::X, target.x, *x))
            ax->xlim(x->min, x->max);
    if ((target.auto_y || backwards_y) && !ax->keep_y_fitted())
        if (const auto y = all_data(LinkAxis::Y, old_y);
            y && !looks_same(*ax, LinkAxis::Y, target.y, *y))
        {
            ax->ylim(y->min, y->max);
            if (right)
                ax->mark_twin_y_synced();
        }
    target = axes_view_of(*ax);
    set_axes_view(after, target);
    AxesView right_target;
    if (right)
    {
        right_target = axes_view_of(*right);
        set_axes_view(after, right_target);
    }

    // Not animated: a plot that follows live data (fixed limits on the way
    // there would stop it), and one that showed its fit already.
    const bool there = same_limits(old_x, target.x) && same_limits(old_y, target.y)
                       && (!right || same_limits(old_right, right_target.y));
    if (there || target.following || !anim_ctrl_)
        return false;
    ax->xlim(old_x.min, old_x.max);
    if (!ax->keep_y_fitted())
        ax->ylim(old_y.min, old_y.max);
    if (right)
    {
        if (!right->keep_y_fitted())
            right->ylim(old_right.min, old_right.max);
        ax->mark_twin_y_synced();
        right_target.x      = target.x;
        right_target.auto_x = false;   // they share x: the left one's fit ends it
    }
    const auto go = [&](Axes& axes, const AxesView& to)
    {
        anim_ctrl_->animate_axis_limits(axes, to.x, to.y, AUTOFIT_ANIM_DURATION, ease::ease_out);
        std::erase_if(running_fits_, [&](const AxesView& f) { return f.axes == &axes; });
        running_fits_.push_back(to);
    };
    if (right)
        go(*right, right_target);   // settles first, while x is still fixed
    go(*ax, target);
    return true;
}

void InputHandler::settle_fits()
{
    const auto same = [](const AxisLimits& a, const AxisLimits& b)
    { return a.min == b.min && a.max == b.max; };
    const auto release = [&](const AxesView& f)
    {
        Axes* ax = f.axes;
        if (!ax || !same(ax->x_limits(), f.x)
            || !(ax->keep_y_fitted() || same(ax->y_limits(), f.y)))
            return;
        if (f.auto_x)
            ax->clear_xlim();
        if (f.auto_y)
            ax->clear_ylim();
    };
    const auto settled = [&](const AxesView& f)
    {
        Axes* ax = f.axes;
        if (!ax)
            return true;
        AxisLimits x;
        AxisLimits y;
        if (anim_ctrl_ && anim_ctrl_->get_pending_target(ax, x, y))
            return !(same(x, f.x) && same(y, f.y));   // false: still on its way
        // Arrived.  Anything else interrupted it, and what it set stays.
        release(f);
        return true;
    };
    std::erase_if(running_fits_, settled);
    if (leading_axes_.empty())   // nothing moves along any more
    {
        for (const AxesView& f : linked_fits_)
            release(f);
        linked_fits_.clear();
    }
}

void InputHandler::apply_view(Figure* fig, const ViewState& state)
{
    if (!fig)
        return;
    glide_       = {};
    ease_y_fits_ = true;
    for (const auto& v : state)
    {
        Axes3D* ax3d = v.axes3d;
        if (ax3d)
        {
            const auto& all3d = fig->all_axes();
            if (std::none_of(all3d.begin(),
                             all3d.end(),
                             [&](const auto& p) { return p.get() == ax3d; }))
                continue;
            if (anim_ctrl_)
                anim_ctrl_->cancel_for_camera(&ax3d->camera());
            set_axes3d_auto_ortho(ax3d, v.auto_ortho);
            continue;
        }
        Axes* ax = v.axes;
        if (v.elsewhere || figure_has_2d_axes(*fig, ax))
            cancel_view_animations(ax);
    }
    apply_view_state(*fig, state);
    // Axes linked since the state was recorded (a subplot added meanwhile)
    // take the restored range too, so linked axes stay in step.  Peers the
    // state holds are left alone: they may be automatic or live again.
    if (!axis_link_mgr_)
        return;
    for (const auto& v : state)
    {
        // The state of a 3D plot holds that plot alone.
        Axes3D* ax3d = v.axes3d;
        if (ax3d)
        {
            const auto left_out = [&](const auto& group)
            {
                return group.second.contains(ax3d)
                       && std::any_of(group.second.members.begin(),
                                      group.second.members.end(),
                                      [&](const auto& m)
                                      { return m.get() && !find_axes3d_view(state, m.get()); });
            };
            const auto& groups = axis_link_mgr_->groups_3d();
            if (std::any_of(groups.begin(), groups.end(), left_out))
                axis_link_mgr_->propagate_from_3d(ax3d);
            continue;
        }
        Axes*      ax   = v.axes;
        const bool live = figure_has_2d_axes(*fig, ax);
        if (!live)
            continue;
        const auto peers = axis_link_mgr_->linked_peers(ax);
        if (std::any_of(peers.begin(),
                        peers.end(),
                        [&](Axes* peer) { return !find_axes_view(state, peer); }))
            axis_link_mgr_->propagate_limits(ax, ax->x_limits(), ax->y_limits());
    }
}

void InputHandler::record_view_change(Figure*                             fig,
                                      std::string                         label,
                                      ViewState                           before,
                                      ViewState                           after,
                                      std::string                         coalesce_key,
                                      std::chrono::steady_clock::duration coalesce_window)
{
    if (!fig)
        fig = figure_;
    ease_y_fits_ = true;

    if (!fig)
    {
        // No figure to keep a history for (bare embedding): undo only.
        if (undo_mgr_ && !same_view(before, after))
        {
            undo_mgr_->push(UndoAction{label,
                                       [before]() { restore_2d_views(before); },
                                       [after]() { restore_2d_views(after); }});
        }
        return;
    }

    // A new change ends the previous animated one: where it started is
    // where the previous one ended.
    finalize_pending_view(&before);

    std::shared_ptr<ViewHistory> history = view_history_.history(fig);

    // Coalescing extends the newest entry and its undo step in place, which
    // is only right while that undo step is still on top of the stack and
    // nothing was undone / redone since (another action pushed in between,
    // or an undo whose redo a new step must clear).
    if (undo_mgr_ && !coalesce_key.empty())
    {
        auto last = history->last_entry();
        if (last
            && (view_undo_entry_.lock() != last || undo_mgr_->revision() != view_undo_revision_))
            history->seal_last();
    }
    auto result = history->push(label,
                                std::move(before),
                                std::move(after),
                                std::move(coalesce_key),
                                coalesce_window);
    if (!result.entry)
        return;

    // A coalesced step extends the undo step pushed with the entry.
    if (result.coalesced || !undo_mgr_)
        return;

    // Consecutive view changes are one undo step (S3-35): Ctrl+Z after a
    // run of pans / zooms goes back to the view before them in one press,
    // also after Back / Forward inside the run, never forward.
    auto entry = result.entry;
    if (auto run = view_undo_run_.lock();
        run && run->figure == fig && run->history.lock() == history && !undo_mgr_->in_group()
        && undo_mgr_->revision() == view_undo_revision_)
    {
        run->entries.push_back(entry);
        undo_mgr_->rename_last(std::to_string(run->entries.size()) + " view changes");
        view_undo_entry_ = entry;
        return;
    }

    auto run     = std::make_shared<ViewUndoRun>();
    run->figure  = fig;
    run->history = history;
    run->entries.push_back(entry);
    // Kept as callbacks (not ops): the step walks the view history (Back /
    // Forward and coalesced runs move with it).  The figure is looked up by
    // its history when the step runs: none, and the step does nothing.
    const auto walk = [this, run](bool back)
    {
        const auto h = run->history.lock();
        // The store holds the figure as a key only: the window owns it, and
        // forgets its history before the figure goes.
        Figure* f = h ? const_cast<Figure*>(view_history_.figure_of(h.get())) : nullptr;
        if (!f)
            return;   // figure closed
        finalize_pending_view();
        for (const ViewState* st : back ? h->undo_run(run->entries) : h->redo_run(run->entries))
            apply_view(f, *st);
    };
    undo_mgr_->push(
        UndoAction{entry->label, [walk]() { walk(true); }, [walk]() { walk(false); }, fig});
    view_undo_run_      = run;
    view_undo_entry_    = entry;
    view_undo_revision_ = undo_mgr_->revision();
}

void InputHandler::commit_axes_limits_edit(Figure*     fig,
                                           Axes*       ax,
                                           AxisLimits  old_x,
                                           AxisLimits  old_y,
                                           std::string coalesce_key)
{
    if (!ax)
        return;
    const AxesView old_right = ax->twin() ? axes_view_of(*ax->twin()) : AxesView{};
    ViewState      before    = capture_view(ax);
    AxesView       old{ax, old_x, old_y};
    old.keep_y = ax->keep_y_fitted() || y_was_kept(*ax);
    set_axes_view(before, old);
    if (old_right.axes)
        set_axes_view(before, old_right);
    if (axis_link_mgr_)
        axis_link_mgr_->propagate_limits(ax, ax->x_limits(), ax->y_limits());
    ViewState after = capture_view(ax);

    // The axes must belong to the figure whose history records it.
    if (!fig)
        fig = figure_;
    if (fig && !figure_has_2d_axes(*fig, ax))
        fig = nullptr;
    if (!fig)
        return;
    record_view_change(fig, "Edit axis limits", std::move(before), std::move(after), coalesce_key);
}

void InputHandler::finalize_pending_view(const ViewState* end_state)
{
    if (!pending_view_entry_)
        return;
    auto    entry        = std::move(pending_view_entry_);
    Figure* fig          = pending_view_figure_;
    pending_view_entry_  = nullptr;
    pending_view_figure_ = nullptr;
    if (!fig || !view_history_.find(fig))
        return;
    for (const auto& v : entry->after)
        if (Axes* ax = v.axes)
            ax->sync_twin_y();
    for (auto& v : entry->after)
    {
        Axes* ax = v.axes;
        if (const AxesView* known = end_state ? find_axes_view(*end_state, ax) : nullptr)
        {
            v = *known;
        }
        else if (figure_has_2d_axes(*fig, ax))
        {
            v = axes_view_of(*ax);
        }
    }
}

bool InputHandler::can_view_back(const Figure* fig) const
{
    const ViewHistory* h = view_history_.find(fig ? fig : figure_);
    return h && h->can_back();
}

bool InputHandler::can_view_forward(const Figure* fig) const
{
    const ViewHistory* h = view_history_.find(fig ? fig : figure_);
    return h && h->can_forward();
}

bool InputHandler::view_back(Figure* fig)
{
    if (!fig)
        fig = figure_;
    if (!fig)
        return false;
    finalize_pending_view();
    ViewHistory* h = view_history_.find(fig);
    if (!h)
        return false;
    const ViewState* state = h->back();
    if (!state)
        return false;
    apply_view(fig, *state);
    return true;
}

bool InputHandler::view_forward(Figure* fig)
{
    if (!fig)
        fig = figure_;
    if (!fig)
        return false;
    finalize_pending_view();
    ViewHistory* h = view_history_.find(fig);
    if (!h)
        return false;
    const ViewState* state = h->forward();
    if (!state)
        return false;
    apply_view(fig, *state);
    return true;
}

void InputHandler::begin_view_gesture()
{
    finalize_pending_view();
    view_gesture_open_   = active_axes_ != nullptr;
    view_gesture_figure_ = figure_;
    view_gesture_before_ = capture_view(active_axes_);
}

void InputHandler::end_view_gesture(const char* label, bool settles_later)
{
    if (!view_gesture_open_)
        return;
    view_gesture_open_ = false;
    if (view_gesture_before_.empty())
        return;
    Axes*     ax    = view_gesture_before_.front().axes;
    Figure*   fig   = view_gesture_figure_ ? view_gesture_figure_ : figure_;
    ViewState after = capture_view(ax);
    record_view_change(fig, label, std::move(view_gesture_before_), std::move(after));
    view_gesture_before_.clear();

    // An inertial glide keeps moving the view: its end state is folded into
    // this entry once it stops (finalize_pending_view).
    if (settles_later && fig)
    {
        if (ViewHistory* h = view_history_.find(fig); h && h->cursor() == h->size() && h->size())
        {
            pending_view_entry_  = view_history_.history(fig)->last_entry();
            pending_view_figure_ = fig;
        }
    }
}

// ─── Axis gutters ───────────────────────────────────────────────────────────

AxisGutter InputHandler::hit_test_gutter(double screen_x, double screen_y, Axes** out_axes) const
{
    if (out_axes)
        *out_axes = nullptr;
    if (!figure_)
        return AxisGutter::None;
    for (const auto& ax : figure_->axes())
    {
        if (!ax)
            continue;
        // As wide as the tick labels, which grow with the text.
        const float      x_band = AXIS_GUTTER_X_BAND * ax->text_scale();
        const float      y_band = AXIS_GUTTER_Y_BAND * ax->text_scale();
        const AxisGutter g      = hit_test_axis_gutter(ax->viewport(),
                                                  screen_x,
                                                  screen_y,
                                                  // None between plots that share an axis.
                                                  ax->x_tick_labels_visible() ? x_band : 0.0f,
                                                  ax->y_tick_labels_visible() ? y_band : 0.0f);
        if (g != AxisGutter::None)
        {
            if (out_axes)
                *out_axes = ax.get();
            return g;
        }
        // Right of the plot: the right Y axis' (twinx) tick labels.
        if (ax->twin() && hit_test_right_y_gutter(ax->viewport(), screen_x, screen_y, y_band))
        {
            if (out_axes)
                *out_axes = ax->twin();
            return AxisGutter::Y;
        }
    }
    return AxisGutter::None;
}

void InputHandler::handle_gutter_press(AxisGutter gutter,
                                       Axes*      axes,
                                       int        button,
                                       double     x,
                                       double     y)
{
    active_axes_       = axes;
    active_axes_base_  = axes;
    last_pressed_axes_ = axes;
    cancel_view_animations(axes);
    // Double-click on the tick labels fits that axis only, like the
    // double-click on the plot fits both.
    if (button == MOUSE_BUTTON_LEFT && gesture_ && gesture_->on_click(x, y))
    {
        fit_gutter_axis(gutter, axes);
        return;
    }
    begin_view_gesture();
    gutter_drag_        = gutter;
    gutter_drag_button_ = button;
    gutter_drag_x_      = x;
    gutter_drag_y_      = y;
    gutter_drag_moved_  = false;
    gutter_drag_lim_    = gutter == AxisGutter::X ? axes->x_limits() : axes->y_limits();
}

void InputHandler::handle_gutter_move(double x, double y)
{
    if (!active_axes_)
        return;
    if (!gutter_drag_moved_
        && std::hypot(x - gutter_drag_x_, y - gutter_drag_y_) < click_distance())
        return;   // still a click: the axis keeps its automatic limits
    gutter_drag_moved_ = true;
    const auto& vp     = active_axes_->viewport();
    if (gutter_drag_ == AxisGutter::X && vp.w > 0.0f)
    {
        const AxisLimits l =
            pan_limits(active_axes_->xscale(), gutter_drag_lim_, -(x - gutter_drag_x_) / vp.w);
        active_axes_->xlim(l.min, l.max);
    }
    else if (gutter_drag_ == AxisGutter::Y && vp.h > 0.0f)
    {
        const AxisLimits l =
            pan_limits(active_axes_->yscale(), gutter_drag_lim_, (y - gutter_drag_y_) / vp.h);
        active_axes_->ylim(l.min, l.max);
    }
    if (axis_link_mgr_)
        axis_link_mgr_->propagate_limits(active_axes_,
                                         active_axes_->x_limits(),
                                         active_axes_->y_limits());
}

void InputHandler::fit_gutter_axis(AxisGutter gutter, Axes* axes)
{
    if (!axes || gutter == AxisGutter::None)
        return;
    if (gutter == AxisGutter::Y && axes->keep_y_fitted())
        return;   // it is
    const ViewState before = capture_view(axes);
    AxisLimits      fx;
    AxisLimits      fy;
    axes->fitted_limits(fx, fy);
    const AxisLimits x          = axes->x_limits();
    const AxisLimits y          = axes->y_limits();
    const bool       x_reversed = x.min > x.max;
    // An axis that runs backwards stays so, as with Fit.
    if (gutter == AxisGutter::X)
    {
        // X: the whole data, as Fit does.
        if (x_reversed)
            std::swap(fx.min, fx.max);
        axes->xlim(fx.min, fx.max);
    }
    else
    {
        // Y: the data inside the visible X range (what is on screen), padded
        // the way autoscale pads; the full fit when none is visible.
        axes->fitted_y_limits(x, fy);
        if (std::isfinite(fy.min) && std::isfinite(fy.max) && fy.max > fy.min)
        {
            if (y.min > y.max)
                std::swap(fy.min, fy.max);
            axes->ylim(fy.min, fy.max);
        }
    }
    if (axis_link_mgr_)
        axis_link_mgr_->propagate_limits(axes, axes->x_limits(), axes->y_limits());
    record_view_change(figure_,
                       gutter == AxisGutter::X ? "Fit X" : "Fit Y",
                       before,
                       capture_view(axes));
}

void InputHandler::end_gutter_drag(bool commit)
{
    const AxisGutter g = gutter_drag_;
    gutter_drag_       = AxisGutter::None;
    if (g == AxisGutter::None)
        return;
    if (commit)
    {
        end_view_gesture(g == AxisGutter::X ? "Pan X" : "Pan Y");
        return;
    }
    // Cancelled (Esc): put the axis back where the drag started.
    if (view_gesture_open_ && view_gesture_figure_)
        apply_view(view_gesture_figure_, view_gesture_before_);
    view_gesture_open_ = false;
    view_gesture_before_.clear();
}

}   // namespace spectra
