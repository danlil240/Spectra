#include "input.hpp"

#include <cmath>
#include <spectra/logger.hpp>

#include "ui/overlay/data_interaction.hpp"

namespace spectra
{

namespace
{
constexpr int ACTION_PRESS   = 1;
constexpr int ACTION_RELEASE = 0;
}   // anonymous namespace

// ─── Select tool: rectangle multi-select of graphs ──────────────────────────

void InputHandler::handle_mouse_button_select(int action, double x, double y)
{
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle)
    {
        select_start_x_     = x;
        select_start_y_     = y;
        select_rect_active_ = true;
        select_rect_.x0     = x;
        select_rect_.y0     = y;
        select_rect_.x1     = x;
        select_rect_.y1     = y;
        SPECTRA_LOG_DEBUG("input", "Starting select rectangle");
    }
    else if (action == ACTION_RELEASE && select_rect_active_)
    {
        auto  dx_px     = static_cast<float>(x - select_start_x_);
        auto  dy_px     = static_cast<float>(y - select_start_y_);
        float move_dist = std::sqrt(dx_px * dx_px + dy_px * dy_px);

        if (move_dist < click_distance())
        {
            // Click (not drag): single series select/deselect
            if (data_interaction_)
                data_interaction_->on_mouse_click_series_only(x, y);
        }
        else
        {
            // Drag finished: select all series intersecting the rectangle
            SPECTRA_LOG_DEBUG("input", "Finishing select rectangle");
            if (data_interaction_ && figure_)
                data_interaction_->select_series_in_rect(select_rect_, *figure_);
        }
        select_rect_active_ = false;
    }
}

// ─── ROI tool: region-of-interest selection ─────────────────────────────────

void InputHandler::handle_mouse_button_roi(int action, double x, double y)
{
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle)
    {
        if (data_interaction_)
        {
            select_start_x_ = x;
            select_start_y_ = y;
            SPECTRA_LOG_DEBUG("input", "Starting ROI region selection");
            data_interaction_->begin_region_select(x, y);
            region_dragging_ = true;
        }
    }
    else if (action == ACTION_RELEASE && region_dragging_)
    {
        if (data_interaction_)
        {
            auto  dx_px     = static_cast<float>(x - select_start_x_);
            auto  dy_px     = static_cast<float>(y - select_start_y_);
            float move_dist = std::sqrt(dx_px * dx_px + dy_px * dy_px);

            if (move_dist < click_distance())
            {
                // ROI click: dismiss
                data_interaction_->dismiss_region_select();
            }
            else
            {
                SPECTRA_LOG_DEBUG("input", "Finishing ROI region selection");
                data_interaction_->finish_region_select();
            }
        }
        region_dragging_ = false;
    }
}

// ─── Marked events: a drag of an end moves it ───────────────────────────────

bool InputHandler::on_event_edge(const Axes* axes, double x, double y) const
{
    if (event_edge_.active())
        return true;
    const bool free = tool_mode_ == ToolMode::Pan || tool_mode_ == ToolMode::Select
                      || tool_mode_ == ToolMode::ROI;
    if (!free || !axes || !figure_ || mode_ != InteractionMode::Idle || (mods_ & MOD_CONTROL) != 0)
        return false;
    return events::EdgeDrag::edge_at(*figure_, *axes, x, EVENT_EDGE_PX * std::max(1.0f, ui_scale_))
           && !(data_interaction_ && data_interaction_->has_tip_at(x, y));
}

bool InputHandler::handle_mouse_button_event_edge(int action, double x, double y)
{
    if (action == ACTION_RELEASE && event_edge_.active())
    {
        event_edge_.release(undo_mgr_, *figure_);
        mode_ = InteractionMode::Idle;
        return true;
    }
    if (action != ACTION_PRESS || event_edge_.active() || !on_event_edge(active_axes_, x, y)
        || !event_edge_.press(*figure_,
                              *active_axes_,
                              x,
                              EVENT_EDGE_PX * std::max(1.0f, ui_scale_)))
        return false;
    mode_ = InteractionMode::Dragging;
    return true;
}

// ─── Select rect drag on mouse move ─────────────────────────────────────────

void InputHandler::handle_mouse_move_select(double x, double y)
{
    select_rect_.x1 = x;
    select_rect_.y1 = y;
}

// ─── ROI region drag on mouse move ──────────────────────────────────────────

void InputHandler::handle_mouse_move_roi(double x, double y)
{
    if (data_interaction_)
    {
        data_interaction_->update_region_drag(x, y);
    }
}

}   // namespace spectra
