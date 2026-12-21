#include "view_history.hpp"

#include <algorithm>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <utility>

namespace spectra
{

bool figure_has_2d_axes(const Figure& fig, const Axes* ax)
{
    if (!ax)
        return false;
    for (const auto& p : fig.axes())
        if (p && (p.get() == ax || p->twin() == ax))
            return true;
    return false;
}

const AxesView* find_axes_view(const ViewState& state, const Axes* ax)
{
    if (!ax)
        return nullptr;
    for (const auto& v : state)
        if (v.axes.is(ax))
            return &v;
    return nullptr;
}

const AxesView* find_axes3d_view(const ViewState& state, const Axes3D* ax)
{
    if (!ax)
        return nullptr;
    for (const auto& v : state)
        if (v.axes3d.is(ax))
            return &v;
    return nullptr;
}

void set_axes_view(ViewState& state, Axes* ax, AxisLimits x, AxisLimits y)
{
    for (auto& v : state)
    {
        if (v.axes == ax)
        {
            v.x = x;
            v.y = y;
            return;
        }
    }
    state.push_back({ax, x, y});
}

namespace
{
bool same_limits(const AxisLimits& a, const AxisLimits& b)
{
    return a.min == b.min && a.max == b.max;
}

bool same_vec(const vec3& a, const vec3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool same_camera(const Camera& a, const Camera& b)
{
    return same_vec(a.position, b.position) && same_vec(a.target, b.target) && same_vec(a.up, b.up)
           && a.projection_mode == b.projection_mode && a.fov == b.fov
           && a.ortho_size == b.ortho_size && a.azimuth == b.azimuth && a.elevation == b.elevation
           && a.distance == b.distance;
}
}   // namespace

bool same_view(const ViewState& a, const ViewState& b)
{
    if (a.size() != b.size())
        return false;
    for (const auto& v : a)
    {
        Axes3D* ax3d = v.axes3d;
        if (ax3d)
        {
            const AxesView* o = find_axes3d_view(b, ax3d);
            if (!o || !same_limits(v.x, o->x) || !same_limits(v.y, o->y) || !same_limits(v.z, o->z)
                || !same_camera(v.camera, o->camera) || v.auto_ortho != o->auto_ortho)
                return false;
            continue;
        }
        const AxesView* o = find_axes_view(b, v.axes);
        if (!o || !same_limits(v.x, o->x) || !same_limits(v.y, o->y))
            return false;
    }
    return true;
}

size_t apply_view_state(Figure& fig, const ViewState& state)
{
    size_t applied = 0;
    for (const auto& v : state)
    {
        Axes3D* ax3d = v.axes3d;
        if (ax3d)
        {
            const auto& all3d = fig.all_axes();
            if (std::none_of(all3d.begin(),
                             all3d.end(),
                             [&](const auto& p) { return p.get() == ax3d; }))
                continue;
            ax3d->xlim(v.x.min, v.x.max);
            ax3d->ylim(v.y.min, v.y.max);
            ax3d->zlim(v.z.min, v.z.max);
            ax3d->camera() = v.camera;
            ax3d->camera().update_position_from_orbit();
            ++applied;
            continue;
        }
        Axes* ax = v.axes;
        if (!ax || !figure_has_2d_axes(fig, ax))
            continue;
        ax->xlim(v.x.min, v.x.max);
        ax->ylim(v.y.min, v.y.max);
        ++applied;
    }
    // A state holding both y ranges of an axes with a right Y axis (twinx)
    // set them both: the left one's change must not move the right one again
    // (Axes::sync_twin_y).
    for (const auto& v : state)
    {
        Axes* ax = v.axes;
        if (ax && figure_has_2d_axes(fig, ax) && ax->twin() && find_axes_view(state, ax->twin()))
            ax->mark_twin_y_synced();
    }
    return applied;
}

// ─── ViewHistory ────────────────────────────────────────────────────────────

ViewHistory::PushResult ViewHistory::push(std::string       label,
                                          ViewState         before,
                                          ViewState         after,
                                          std::string       coalesce_key,
                                          Clock::duration   coalesce_window,
                                          Clock::time_point now)
{
    if (!coalesce_key.empty() && cursor_ == entries_.size() && !entries_.empty())
    {
        auto&      top     = entries_.back();
        const bool in_time = coalesce_window <= Clock::duration::zero()
                             || (now >= top->updated && now - top->updated <= coalesce_window);
        if (top->coalesce_key == coalesce_key && in_time)
        {
            // Axes new to this burst (linked meanwhile) keep their first state.
            for (const auto& v : before)
                if (v.axes3d ? !find_axes3d_view(top->before, v.axes3d)
                             : !find_axes_view(top->before, v.axes))
                    top->before.push_back(v);
            for (const auto& v : after)
            {
                if (!v.axes3d)
                {
                    set_axes_view(top->after, v.axes, v.x, v.y);
                    continue;
                }
                auto it = std::find_if(top->after.begin(),
                                       top->after.end(),
                                       [&](const AxesView& t) { return t.axes3d == v.axes3d; });
                if (it != top->after.end())
                    *it = v;
                else
                    top->after.push_back(v);
            }
            top->updated = now;
            return {top, true};
        }
    }

    if (same_view(before, after))
        return {};

    entries_.resize(cursor_);   // a new change drops the forward entries
    auto entry          = std::make_shared<ViewHistoryEntry>();
    entry->label        = std::move(label);
    entry->before       = std::move(before);
    entry->after        = std::move(after);
    entry->coalesce_key = std::move(coalesce_key);
    entry->updated      = now;
    entries_.push_back(entry);
    if (entries_.size() > MAX_ENTRIES)
        entries_.erase(entries_.begin());
    cursor_ = entries_.size();
    return {entry, false};
}

const ViewState* ViewHistory::back()
{
    if (cursor_ == 0)
        return nullptr;
    --cursor_;
    return &entries_[cursor_]->before;
}

const ViewState* ViewHistory::forward()
{
    if (cursor_ >= entries_.size())
        return nullptr;
    return &entries_[cursor_++]->after;
}

const ViewState& ViewHistory::undo_entry(const std::shared_ptr<ViewHistoryEntry>& entry)
{
    if (cursor_ > 0 && entries_[cursor_ - 1] == entry)
        --cursor_;
    return entry->before;
}

const ViewState& ViewHistory::redo_entry(const std::shared_ptr<ViewHistoryEntry>& entry)
{
    if (cursor_ < entries_.size() && entries_[cursor_] == entry)
        ++cursor_;
    return entry->after;
}

const ViewState* ViewHistory::undo_run(const EntryRun& run)
{
    if (run.empty())
        return nullptr;
    const auto it = std::find(entries_.begin(), entries_.end(), run.front());
    if (it == entries_.end())
        return &run.front()->before;   // dropped from the history
    const auto k = static_cast<size_t>(it - entries_.begin());
    if (cursor_ <= k)
        return nullptr;
    cursor_ = k;
    return &run.front()->before;
}

const ViewState* ViewHistory::redo_run(const EntryRun& run)
{
    if (run.empty())
        return nullptr;
    const auto it = std::find(entries_.begin(), entries_.end(), run.back());
    if (it != entries_.end())
        cursor_ = static_cast<size_t>(it - entries_.begin()) + 1;
    return &run.back()->after;
}

std::string ViewHistory::back_label() const
{
    return cursor_ > 0 ? entries_[cursor_ - 1]->label : std::string{};
}

std::string ViewHistory::forward_label() const
{
    return cursor_ < entries_.size() ? entries_[cursor_]->label : std::string{};
}

void ViewHistory::clear()
{
    entries_.clear();
    cursor_ = 0;
}

// ─── ViewHistoryStore ───────────────────────────────────────────────────────

std::shared_ptr<ViewHistory> ViewHistoryStore::history(const Figure* fig)
{
    auto& slot = histories_[fig];
    if (!slot)
        slot = std::make_shared<ViewHistory>();
    return slot;
}

ViewHistory* ViewHistoryStore::find(const Figure* fig) const
{
    auto it = histories_.find(fig);
    return it == histories_.end() ? nullptr : it->second.get();
}

const Figure* ViewHistoryStore::figure_of(const ViewHistory* h) const
{
    for (const auto& [fig, history] : histories_)
        if (history.get() == h)
            return fig;
    return nullptr;
}

void ViewHistoryStore::forget(const Figure* fig)
{
    histories_.erase(fig);
}

}   // namespace spectra
