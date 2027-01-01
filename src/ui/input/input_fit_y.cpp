// InputHandler: the y axes fitted to the samples that are visible, once (Fit Y
// to Visible) or after every change of the x range (Axes::keep_y_fitted()).

#include "input.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "core/axis_scale.hpp"
#include "core/state_strips.hpp"
#include "ui/animation/animation_controller.hpp"
#include "ui/data/axis_link.hpp"

namespace spectra
{

namespace
{
bool same(const AxisLimits& a, const AxisLimits& b)
{
    return a.min == b.min && a.max == b.max;
}

void add_once(std::vector<Axes*>& list, Axes* ax)
{
    if (ax && std::find(list.begin(), list.end(), ax) == list.end())
        list.push_back(ax);
}

// The left and the right y axis of the plot @p ax belongs to.
void add_plot(std::vector<Axes*>& list, Axes* ax)
{
    if (ax && ax->is_twin())
        ax = ax->twin_host();
    if (!ax)
        return;
    add_once(list, ax);
    add_once(list, ax->twin());
}

// Linked plots in other figures than @p fig: undo brings back those that changed.
void mark_elsewhere(const Figure* fig, ViewState& before, ViewState& after)
{
    if (!fig)
        return;
    for (size_t i = before.size(); i-- > 0;)
    {
        AxesView& old = before[i];
        if (figure_has_2d_axes(*fig, old.axes))
            continue;
        const auto now = std::find_if(after.begin(),
                                      after.end(),
                                      [&](const AxesView& v) { return v.axes.is(old.axes); });
        if (now == after.end() || (same(old.y, now->y) && old.keep_y == now->keep_y))
        {
            if (now != after.end())
                after.erase(now);
            before.erase(before.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        old.elsewhere = now->elsewhere = true;
    }
}

// The y axis @p ax with the range @p y: automatic when that is the same.
void fix_y(Axes& ax, const AxisLimits& y)
{
    ax.keep_y_fitted(false);
    AxisLimits x;
    AxisLimits all;
    ax.fitted_limits(x, all);
    if (!ax.is_presented_buffer_following() && !same(all, y))
        ax.ylim(y.min, y.max);
}
}   // namespace

InputHandler::~InputHandler()
{
    for (const YFit& f : y_fits_)
        if (Axes* ax = f.kept ? f.axes.get() : nullptr)
            ax->hold_fitted_y(std::nullopt);
}

BoxZoomKind InputHandler::box_zoom_kind() const
{
    const Axes*       ax   = active_axes_;
    const Rect        plot = ax ? viewport_for_axes(ax) : Rect{};
    const BoxZoomKind kind =
        classify_box_zoom(box_zoom_.x1 - box_zoom_.x0, box_zoom_.y1 - box_zoom_.y0, plot.w, plot.h);
    return kind == BoxZoomKind::XY && ax && ax->keep_y_fitted() ? BoxZoomKind::X : kind;
}

std::vector<Axes*> InputHandler::moves_along(Axes* ax) const
{
    std::vector<Axes*> plots;
    add_plot(plots, ax);
    for (size_t i = 0; i < plots.size(); ++i)   // grows
    {
        for (Axes* other : plots[i]->shared_x_axes())
            add_plot(plots, other);
        for (Axes* other : plots[i]->shared_y_axes())
            add_plot(plots, other);
        if (axis_link_mgr_)
            for (Axes* other : axis_link_mgr_->linked_peers(plots[i]))
                add_plot(plots, other);
    }
    return plots;
}

std::optional<AxisLimits> InputHandler::x_target(const Axes& ax) const
{
    const auto own = [this](const Axes& a) -> std::optional<AxisLimits>
    {
        if (const AxesView* end = glide_.running() ? find_axes_view(glide_.end, &a) : nullptr)
            return end->x;
        return anim_ctrl_ ? anim_ctrl_->x_target(a) : std::nullopt;
    };
    if (const auto x = own(ax))
        return x;
    for (const Axes* a : ax.shared_x_axes())
        if (const auto x = own(*a))
            return x;
    if (!axis_link_mgr_ || leading_axes_.empty())
        return std::nullopt;
    const Axes* host = ax.is_twin() ? ax.twin_host() : &ax;
    for (const Axes* a : axis_link_mgr_->linked_peers(host, LinkAxis::X))
        if (std::any_of(leading_axes_.begin(),
                        leading_axes_.end(),
                        [a](const LivePtr<Axes>& lead) { return lead.is(a); }))
            if (const auto x = own(*a))
                return x;
    return std::nullopt;
}

std::optional<AxisLimits> InputHandler::visible_y_fit(const Axes& ax) const
{
    // Axes that share or link y show one range: the data of them all.
    const auto each = [&](const auto& f)
    {
        f(ax);
        for (const Axes* a : ax.shared_y_axes())
            f(*a);
        if (axis_link_mgr_)
            for (const Axes* a : axis_link_mgr_->linked_peers(&ax, LinkAxis::Y))
                f(*a);
    };
    std::optional<AxisLimits> all;
    each(
        [&](const Axes& a)
        {
            AxisLimits y;
            if (a.fitted_y_limits(x_target(a).value_or(a.x_limits()), y, false))
                all = all ? AxisLimits{std::min(all->min, y.min), std::max(all->max, y.max)} : y;
        });
    // The strips of states of each stand below the data of all.
    if (const auto data = all)
        each([&](const Axes& a) { all->min = std::min(all->min, with_strip_room(a, *data).min); });
    return all;
}

void InputHandler::fit_y_visible(Axes* ax)
{
    const std::vector<Axes*> plots = moves_along(ax);
    if (plots.empty())
        return;
    finalize_pending_view();
    ViewState before;
    for (Axes* a : plots)
    {
        a->sync_twin_y();
        before.push_back(axes_view_of(*a));
    }
    ViewState  after    = before;
    const bool animated = anim_ctrl_ != nullptr && !reduced_motion_;
    // Every range first: one that is set moves those that share it.
    std::vector<std::pair<Axes*, AxisLimits>> fits;
    for (Axes* a : plots)
        if (!a->keep_y_fitted())
            if (auto y = visible_y_fit(*a))
            {
                const AxisLimits now = a->y_limits();
                if (now.min > now.max)
                    std::swap(y->min, y->max);
                if (!same(now, *y))
                    fits.emplace_back(a, *y);
            }
    for (const auto& [a, y] : fits)
    {
        if (a->is_presented_buffer_following())   // its automatic range is that fit
        {
            a->clear_ylim();
            set_axes_view(after, axes_view_of(*a));
            continue;
        }
        const AxisLimits x = x_target(*a).value_or(a->x_limits());
        AxesView         v = axes_view_of(*a);
        if (!same(x, v.x))   // on its way there: be there
        {
            cancel_view_animations(a);
            a->xlim(x.min, x.max);
        }
        std::erase_if(y_fits_, [&, plot = a](const YFit& f) { return f.axes.is(plot); });
        if (animated)
        {
            YFit f;
            f.axes   = a;
            f.from   = v.y;
            f.to     = y;
            f.moving = true;
            y_fits_.push_back(f);
        }
        else
            a->ylim(y.min, y.max);
        v.x      = x;
        v.y      = y;
        v.auto_y = false;
        set_axes_view(after, v);
    }
    mark_twins_synced(before);
    mark_elsewhere(figure_, before, after);
    record_view_change(figure_, "Fit Y to Visible", std::move(before), std::move(after));
}

void InputHandler::set_keep_y_fitted(Axes* ax, bool on)
{
    const std::vector<Axes*> plots = moves_along(ax);
    if (plots.empty())
        return;
    finalize_pending_view();
    ViewState before;
    for (Axes* a : plots)
    {
        a->sync_twin_y();
        before.push_back(axes_view_of(*a));
    }
    ViewState after;
    for (const AxesView& v : before)
    {
        Axes* a = v.axes;
        if (on)
        {
            hold_y(*a, v.y);   // it moves to the fit from there
            a->keep_y_fitted(true);
            a->hold_fitted_y(v.y);
        }
        else if (v.keep_y)
            fix_y(*a, v.y);
        after.push_back(axes_view_of(*a));
    }
    mark_twins_synced(before);
    mark_elsewhere(figure_, before, after);
    record_view_change(figure_,
                       on ? "Keep Y Fitted" : "Stop keeping Y fitted",
                       std::move(before),
                       std::move(after));
}

InputHandler::YFit& InputHandler::hold_y(Axes& ax, const AxisLimits& y)
{
    std::erase_if(y_fits_, [&ax](const YFit& f) { return !f.kept && f.axes.is(&ax); });
    for (YFit& f : y_fits_)
        if (f.axes.is(&ax))
            return f;
    YFit f;
    f.axes  = &ax;
    f.kept  = true;
    f.shown = y;
    y_fits_.push_back(f);
    return y_fits_.back();
}

bool InputHandler::y_was_kept(const Axes& ax) const
{
    return std::any_of(y_fits_.begin(),
                       y_fits_.end(),
                       [&ax](const YFit& f) { return f.kept && f.axes.is(&ax); });
}

bool InputHandler::y_fits_moving() const
{
    return std::any_of(y_fits_.begin(), y_fits_.end(), [](const YFit& f) { return f.moving; });
}

void InputHandler::update_y_fits(float dt)
{
    std::vector<Axes*> kept;
    const auto         add = [&kept](Axes* ax)
    {
        if (ax->keep_y_fitted())
            add_once(kept, ax);
        if (Axes* right = ax->twin(); right && right->keep_y_fitted())
            add_once(kept, right);
    };
    if (figure_)
        for (const auto& ax : figure_->axes())
        {
            if (!ax)
                continue;
            add(ax.get());
            if (axis_link_mgr_ && !axis_link_mgr_->groups().empty())   // also in other figures
                for (Axes* peer : axis_link_mgr_->linked_peers(ax.get()))
                    add(peer);
        }
    if (kept.empty() && y_fits_.empty())
        return;

    // Moves @p f on; true when it has arrived.
    const auto advance = [dt](YFit& f, ScaleType scale)
    {
        f.elapsed += dt;
        const float t = std::min(f.elapsed / AUTOFIT_ANIM_DURATION, 1.0f);
        f.shown       = t < 1.0f ? lerp_limits(scale, f.from, f.to, ease::ease_out(t)) : f.to;
        f.moving      = t < 1.0f;
    };
    std::erase_if(y_fits_,
                  [&](YFit& f)
                  {
                      Axes* ax = f.axes;
                      if (!ax)
                          return true;
                      if (f.kept)
                      {
                          if (std::find(kept.begin(), kept.end(), ax) != kept.end())
                              return false;
                          ax->hold_fitted_y(std::nullopt);
                          return true;
                      }
                      if (ax->keep_y_fitted())
                          return true;
                      advance(f, ax->yscale());
                      ax->ylim(f.shown.min, f.shown.max);
                      if (Axes* left = ax->is_twin() ? ax->twin_host() : ax)
                          left->mark_twin_y_synced();   // each has its own way to go
                      return !f.moving;
                  });

    const bool dragging = view_drag_active() || gutter_drag_moved();
    bool       settled  = !dragging;
    for (Axes* ax : kept)
    {
        YFit& f = hold_y(*ax, ax->y_limits());
        if (ax->is_presented_buffer_following())
        {
            ax->hold_fitted_y(std::nullopt);   // the live window moves with every sample
            f.shown  = ax->y_limits();
            f.moving = false;
            continue;
        }
        if (dragging)
            f.moving = false;
        else if (auto to = visible_y_fit(*ax))
        {
            if (ax->fitted_y_reversed())
                std::swap(to->min, to->max);
            if (!same(*to, f.moving ? f.to : f.shown))
            {
                f.from    = f.shown;
                f.to      = *to;
                f.elapsed = 0.0f;
                f.moving  = ease_y_fits_ && anim_ctrl_ && !reduced_motion_;
                if (!f.moving)
                    f.shown = *to;
            }
            else if (f.moving)
                advance(f, ax->yscale());
        }
        else
            f.moving = false;   // nothing to see: the range stays
        ax->hold_fitted_y(f.shown);
        settled = settled && !f.moving && !x_target(*ax);
    }
    if (settled)
        ease_y_fits_ = false;
}

}   // namespace spectra
