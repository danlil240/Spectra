#include "ui/viewmodel/axes_view_model.hpp"

#include <cmath>
#include <string>
#include <utility>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

namespace
{

// A change to the axes' document properties: an edit of @p fig (its undo
// step is ops by node ID), or just the change without a figure or manager.
void edit_or_run(UndoManager*                 mgr,
                 Figure*                      fig,
                 std::string                  label,
                 const std::function<void()>& change)
{
    if (mgr && fig)
        edit(mgr, *fig, std::move(label), change);
    else
        change();
}

}   // namespace

AxesViewModel::AxesViewModel(Axes* model) : model_(model) {}

// ── Visual-limit accessors (the model's limits) ──────────────────────────────

AxisLimits AxesViewModel::visual_xlim() const
{
    if (model_)
        return model_->x_limits();
    return {0.0, 1.0};
}

AxisLimits AxesViewModel::visual_ylim() const
{
    if (model_)
        return model_->y_limits();
    return {0.0, 1.0};
}

void AxesViewModel::set_visual_xlim(double min, double max)
{
    if (!model_)
        return;
    // Validate: reject degenerate, NaN, or infinite ranges
    if (std::isnan(min) || std::isnan(max) || std::isinf(min) || std::isinf(max))
        return;
    if (min >= max)
        return;
    AxisLimits old = visual_xlim();
    if (old.min == min && old.max == max)
        return;
    Axes* ax = model_;
    edit_or_run(undo_mgr_, figure_, "Change X limits", [ax, min, max]() { ax->xlim(min, max); });
    notify_changed(ChangeField::VisualXLim);
}

void AxesViewModel::set_visual_ylim(double min, double max)
{
    if (!model_)
        return;
    // Validate: reject degenerate, NaN, or infinite ranges
    if (std::isnan(min) || std::isnan(max) || std::isinf(min) || std::isinf(max))
        return;
    if (min >= max)
        return;
    AxisLimits old = visual_ylim();
    if (old.min == min && old.max == max)
        return;
    Axes* ax = model_;
    edit_or_run(undo_mgr_, figure_, "Change Y limits", [ax, min, max]() { ax->ylim(min, max); });
    notify_changed(ChangeField::VisualYLim);
}

// ── New per-view state setters ───────────────────────────────────────────

void AxesViewModel::set_is_hovered(bool v)
{
    if (v == is_hovered_)
        return;
    is_hovered_ = v;
    notify_changed(ChangeField::IsHovered);
}

void AxesViewModel::set_scroll_y(float y)
{
    if (y == scroll_y_)
        return;
    scroll_y_ = y;
    notify_changed(ChangeField::ScrollY);
}

void AxesViewModel::notify_changed(ChangeField field)
{
    if (on_changed_)
        on_changed_(*this, field);
}

}   // namespace spectra
