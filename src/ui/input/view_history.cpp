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

AxesView axes_view_of(Axes& ax)
{
    AxesView v;
    v.axes      = &ax;
    v.x         = ax.x_limits();
    v.y         = ax.y_limits();
    v.auto_x    = !ax.explicit_xlim().has_value();
    v.auto_y    = !ax.explicit_ylim().has_value();
    v.following = ax.is_presented_buffer_following();
    v.keep_y    = ax.keep_y_fitted();
    return v;
}

AxesView fit_view(Axes& ax, const HomeView* home)
{
    const auto backwards = [](const AxisLimits& l) { return l.min > l.max; };
    Axes*      right     = ax.twin();
    const bool flip_x    = !home && backwards(ax.x_limits());
    const bool flip_y    = !home && backwards(ax.y_limits());
    const bool flip_r    = !home && right && backwards(right->y_limits());
    ax.auto_fit();
    // An axis that runs backwards stays so (an image with row 0 at the top).
    // Automatic limits never do: these are fixed ones.
    if (const AxisLimits l = ax.x_limits(); flip_x && !ax.is_presented_buffer_following())
        ax.xlim(l.max, l.min);
    if (const AxisLimits l = ax.y_limits(); flip_y && !backwards(l))
        ax.ylim(l.max, l.min);
    if (flip_r && !backwards(right->y_limits()))
    {
        const AxisLimits l = right->y_limits();
        right->ylim(l.max, l.min);
    }
    if (home)
    {
        if (!home->auto_x)
            ax.xlim(home->x.min, home->x.max);
        if (!home->auto_y && !ax.keep_y_fitted())
            ax.ylim(home->y.min, home->y.max);
        if (home->following)
            ax.resume_follow();
    }
    // Both y axes are where they belong: the right one must not be moved
    // along with the left one's change.
    if (right)
        ax.mark_twin_y_synced();
    return axes_view_of(ax);
}

void set_axes_view(ViewState& state, const AxesView& view)
{
    for (auto& v : state)
    {
        if (v.axes == view.axes)
        {
            v = view;
            return;
        }
    }
    state.push_back(view);
}

void set_axes_view(ViewState& state, Axes* ax, AxisLimits x, AxisLimits y)
{
    set_axes_view(state, AxesView{ax, x, y});
}

void restore_2d_views(const ViewState& state)
{
    for (const auto& v : state)
    {
        Axes* ax = v.axes;
        if (!ax)
            continue;
        // xlim() pauses live follow (and tells listeners the limits); an
        // automatic dimension then lets go of them again.  A right Y axis has
        // the x range of the left one.
        if (!ax->is_twin() || !find_axes_view(state, ax->twin_host()))
        {
            ax->xlim(v.x.min, v.x.max);
            if (v.auto_x)
                ax->clear_xlim();
        }
        if (v.keep_y)
        {
            ax->keep_y_fitted(true);
            continue;
        }
        ax->ylim(v.y.min, v.y.max);
        if (v.auto_y)
            ax->clear_ylim();
    }
    // Last: xlim() of an axes sharing its x pauses this one too.
    for (const auto& v : state)
    {
        Axes* ax = v.axes;
        if (ax && v.following)
            ax->resume_follow();
    }
    mark_twins_synced(state);
}

void mark_twins_synced(const ViewState& state)
{
    for (const auto& v : state)
    {
        Axes* ax = v.axes;
        if (ax && ax->twin() && find_axes_view(state, ax->twin()))
            ax->mark_twin_y_synced();
    }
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
        if (!o || !same_limits(v.x, o->x) || !same_limits(v.y, o->y) || v.keep_y != o->keep_y)
            return false;
    }
    return true;
}

size_t apply_view_state(Figure& fig, const ViewState& state)
{
    size_t    applied = 0;
    ViewState flat;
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
        if (!ax || !(v.elsewhere || figure_has_2d_axes(fig, ax)))
            continue;
        flat.push_back(v);
        ++applied;
    }
    restore_2d_views(flat);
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
                    set_axes_view(top->after, v);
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

std::vector<const ViewState*> ViewHistory::undo_run(const EntryRun& run)
{
    if (run.empty())
        return {};
    const auto it = std::find(entries_.begin(), entries_.end(), run.front());
    if (it != entries_.end())   // else: dropped from the history
    {
        const auto k = static_cast<size_t>(it - entries_.begin());
        if (cursor_ <= k)
            return {};
        cursor_ = k;
    }
    std::vector<const ViewState*> states;
    for (auto e = run.rbegin(); e != run.rend(); ++e)
        states.push_back(&(*e)->before);
    return states;
}

std::vector<const ViewState*> ViewHistory::redo_run(const EntryRun& run)
{
    if (run.empty())
        return {};
    const auto known = [this](const auto& e)
    { return std::find(entries_.begin(), entries_.end(), e) != entries_.end(); };
    const auto it = std::find(entries_.begin(), entries_.end(), run.back());
    if (it != entries_.end())
        cursor_ = static_cast<size_t>(it - entries_.begin()) + 1;
    std::vector<const ViewState*> states;
    for (const auto& e : run)   // one that Back undid, dropped since, stays undone
        if (e == run.back() || known(e))
            states.push_back(&e->after);
    return states;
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
