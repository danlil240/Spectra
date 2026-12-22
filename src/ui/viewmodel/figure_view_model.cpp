#include "ui/viewmodel/figure_view_model.hpp"

#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include "ui/commands/undo_manager.hpp"

namespace spectra
{

FigureViewModel::FigureViewModel(FigureId id, Figure* model) : figure_id_(id), model_(model) {}

void FigureViewModel::save_axes_state()
{
    if (!model_)
        return;

    axes_snapshots_.clear();
    for (const auto& ax : model_->axes())
    {
        if (ax)
        {
            AxesSnapshot snap;
            snap.x_limits = ax->x_limits();
            snap.y_limits = ax->y_limits();
            axes_snapshots_.push_back(snap);
        }
    }
    notify_changed(ChangeField::AxesSnapshots);
}

void FigureViewModel::restore_axes_state()
{
    if (!model_)
        return;

    for (size_t i = 0; i < axes_snapshots_.size() && i < model_->axes().size(); ++i)
    {
        if (model_->axes_mut()[i])
        {
            model_->axes_mut()[i]->xlim(axes_snapshots_[i].x_limits.min,
                                        axes_snapshots_[i].x_limits.max);
            model_->axes_mut()[i]->ylim(axes_snapshots_[i].y_limits.min,
                                        axes_snapshots_[i].y_limits.max);
        }
    }
}

// ── Setters with change notification + optional undo ─────────────────────

void FigureViewModel::set_selected_series_index(int idx)
{
    if (idx == selected_series_index_)
        return;
    int old                = selected_series_index_;
    selected_series_index_ = idx;
    if (undo_mgr_ && !suppressing_undo_)
    {
        auto* self = this;
        // Selection and the tab title are this view model's own state, not
        // the document's: callbacks, which do nothing once it is gone.
        undo_mgr_->push(UndoAction{"Change series selection",
                                   [self, alive = alive_.watch(), old]()
                                   {
                                       if (alive.expired())
                                           return;
                                       self->suppressing_undo_ = true;
                                       self->set_selected_series_index(old);
                                       self->suppressing_undo_ = false;
                                   },
                                   [self, alive = alive_.watch(), idx]()
                                   {
                                       if (alive.expired())
                                           return;
                                       self->suppressing_undo_ = true;
                                       self->set_selected_series_index(idx);
                                       self->suppressing_undo_ = false;
                                   }});
    }
    notify_changed(ChangeField::SelectedSeriesIndex);
}

void FigureViewModel::set_selected_axes_index(int idx)
{
    if (idx == selected_axes_index_)
        return;
    selected_axes_index_ = idx;
    notify_changed(ChangeField::SelectedAxesIndex);
}

void FigureViewModel::set_inspector_scroll_y(float y)
{
    if (y == inspector_scroll_y_)
        return;
    inspector_scroll_y_ = y;
    notify_changed(ChangeField::InspectorScrollY);
}

void FigureViewModel::set_is_modified(bool v)
{
    if (v == is_modified_)
        return;
    is_modified_ = v;
    notify_changed(ChangeField::IsModified);
}

void FigureViewModel::set_custom_title(const std::string& title)
{
    if (title == custom_title_)
        return;
    std::string old = custom_title_;
    custom_title_   = title;
    if (undo_mgr_ && !suppressing_undo_)
    {
        auto* self = this;
        undo_mgr_->push(UndoAction{"Rename figure",
                                   [self, alive = alive_.watch(), old]()
                                   {
                                       if (alive.expired())
                                           return;
                                       self->suppressing_undo_ = true;
                                       self->set_custom_title(old);
                                       self->suppressing_undo_ = false;
                                   },
                                   [self, alive = alive_.watch(), title]()
                                   {
                                       if (alive.expired())
                                           return;
                                       self->suppressing_undo_ = true;
                                       self->set_custom_title(title);
                                       self->suppressing_undo_ = false;
                                   }});
    }
    notify_changed(ChangeField::CustomTitle);
}

void FigureViewModel::set_home_limit(Axes* ax, const InitialLimits& lim)
{
    home_limits_[ax->instance_id()] = lim;
    notify_changed(ChangeField::HomeLimits);
}

const FigureViewModel::InitialLimits* FigureViewModel::home_limits_for(const Axes* ax) const
{
    const auto it = home_limits_.find(ax->instance_id());
    return it != home_limits_.end() ? &it->second : nullptr;
}

void FigureViewModel::forget_home(const Axes* ax)
{
    home_limits_.erase(ax->instance_id());
}

void FigureViewModel::set_home_camera(const Axes3D* ax, const Camera& camera)
{
    if (ax)
        home_cameras_[ax->instance_id()] = camera;
}

const Camera* FigureViewModel::home_camera(const Axes3D* ax) const
{
    const auto it = home_cameras_.find(ax->instance_id());
    return it != home_cameras_.end() ? &it->second : nullptr;
}

void FigureViewModel::restore_home_camera(Axes3D& ax) const
{
    Camera& cam = ax.camera();
    if (const Camera* home = home_camera(&ax))
    {
        cam.azimuth         = home->azimuth;
        cam.elevation       = home->elevation;
        cam.projection_mode = home->projection_mode;
        cam.fov             = home->fov;
        cam.ortho_size      = home->ortho_size;
    }
    else
    {
        // The orientation every Axes3D starts with.
        cam.azimuth   = 45.0f;
        cam.elevation = 30.0f;
    }
    cam.update_position_from_orbit();
}

void FigureViewModel::set_zoom_cache(float data_min, float data_max, size_t series_count)
{
    cached_data_min_          = data_min;
    cached_data_max_          = data_max;
    cached_zoom_series_count_ = series_count;
    zoom_cache_valid_         = true;
    notify_changed(ChangeField::ZoomCache);
}

void FigureViewModel::invalidate_zoom_cache()
{
    zoom_cache_valid_ = false;
}

void FigureViewModel::notify_changed(ChangeField field)
{
    if (on_changed_)
        on_changed_(*this, field);
}

// ── Sub-ViewModel management ────────────────────────────────────────────────

void FigureViewModel::set_model(Figure* m)
{
    model_ = m;
    for (auto& [id, vm] : axes_vms_)
        vm.set_figure(m);
    for (auto& [id, vm] : series_vms_)
        vm.set_figure(m);
}

void FigureViewModel::set_undo_manager(UndoManager* mgr)
{
    undo_mgr_ = mgr;
    for (auto& [id, vm] : axes_vms_)
        vm.set_undo_manager(mgr);
    for (auto& [id, vm] : series_vms_)
        vm.set_undo_manager(mgr);
}

AxesViewModel& FigureViewModel::get_or_create_axes_vm(Axes* ax)
{
    const std::uint64_t id = ax->instance_id();
    auto                it = axes_vms_.find(id);
    if (it != axes_vms_.end())
        return it->second;

    auto [inserted, _] = axes_vms_.emplace(id, AxesViewModel(ax));
    inserted->second.set_undo_manager(undo_mgr_);
    inserted->second.set_figure(model_);
    return inserted->second;
}

SeriesViewModel& FigureViewModel::get_or_create_series_vm(Series* s)
{
    const std::uint64_t id = s->instance_id();
    auto                it = series_vms_.find(id);
    if (it != series_vms_.end())
        return it->second;

    auto [inserted, _] = series_vms_.emplace(id, SeriesViewModel(s));
    inserted->second.set_undo_manager(undo_mgr_);
    inserted->second.set_figure(model_);
    return inserted->second;
}

AxesViewModel* FigureViewModel::find_axes_vm(Axes* ax)
{
    auto it = axes_vms_.find(ax->instance_id());
    return it != axes_vms_.end() ? &it->second : nullptr;
}

SeriesViewModel* FigureViewModel::find_series_vm(Series* s)
{
    auto it = series_vms_.find(s->instance_id());
    return it != series_vms_.end() ? &it->second : nullptr;
}

SeriesLook FigureViewModel::look_of(const Series& series) const
{
    const auto it = series_vms_.find(series.instance_id());
    if (it == series_vms_.end())
        return {series.visible(), series.color(), series.opacity()};
    const SeriesViewModel& vm = it->second;
    return {vm.effective_visible(), vm.effective_color(), vm.effective_opacity()};
}

void FigureViewModel::remove_axes_vm(Axes* ax)
{
    axes_vms_.erase(ax->instance_id());
}

void FigureViewModel::remove_series_vm(Series* s)
{
    series_vms_.erase(s->instance_id());
}

}   // namespace spectra
