#pragma once

// Keeps an auto-fitted view fitted when series are shown or hidden (legend
// click, solo, context menu): a view the user has zoomed or panned is left
// alone, per dimension.

#include <spectra/axes.hpp>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "ui/data/xy_plot.hpp"

namespace spectra::ui
{

struct AutoFitState
{
    bool x = false;   // x limits equal the auto-fit range
    bool y = false;
};

inline bool limits_nearly_equal(const AxisLimits& a, const AxisLimits& b)
{
    const double span = std::max({std::abs(a.max - a.min), std::abs(b.max - b.min), 1e-300});
    const double eps  = span * 1e-6;
    return std::abs(a.min - b.min) <= eps && std::abs(a.max - b.max) <= eps;
}

// Which dimensions of `ax` currently show exactly what auto_fit() would.
inline AutoFitState capture_auto_fit_state(const Axes& ax)
{
    AutoFitState st;
    if (ax.autoscale_mode() == AutoscaleMode::Manual || ax.series().empty())
        return st;
    // A track shows more than the fit on one axis (keep_to_scale()).
    if (shows_all_to_scale(ax))
        return {true, true};
    AxisLimits fx;
    AxisLimits fy;
    ax.fitted_limits(fx, fy);
    st.x = !ax.is_presented_buffer_following() && limits_nearly_equal(ax.x_limits(), fx);
    st.y = !ax.keep_y_fitted() && limits_nearly_equal(ax.y_limits(), fy);
    return st;
}

// After the change: move the dimensions that were fitted to the new fit.
// Returns true when a limit changed.
inline bool reapply_auto_fit(Axes& ax, const AutoFitState& st)
{
    if (!st.x && !st.y)
        return false;
    AxisLimits fx;
    AxisLimits fy;
    ax.fitted_limits(fx, fy);
    bool changed = false;
    if (st.x && std::isfinite(fx.min) && std::isfinite(fx.max)
        && !limits_nearly_equal(ax.x_limits(), fx))
    {
        ax.xlim(fx.min, fx.max);
        changed = true;
    }
    if (st.y && std::isfinite(fy.min) && std::isfinite(fy.max)
        && !limits_nearly_equal(ax.y_limits(), fy))
    {
        ax.ylim(fy.min, fy.max);
        changed = true;
    }
    return changed;
}

// Run `change` (which shows / hides series of `axes`) and keep an auto-fitted
// 2D view fitted to what is visible afterwards.
template <typename Fn>
void change_visibility_refit(const std::vector<AxesBase*>& axes, Fn&& change)
{
    std::vector<std::pair<Axes*, AutoFitState>> fitted;
    for (AxesBase* base : axes)
        if (Axes* const ax = dynamic_cast<Axes*>(base))
            fitted.emplace_back(ax, capture_auto_fit_state(*ax));
    change();
    for (const auto& [ax, st] : fitted)
        reapply_auto_fit(*ax, st);
}

template <typename Fn>
void change_visibility_refit(AxesBase* axes, Fn&& change)
{
    change_visibility_refit(std::vector<AxesBase*>{axes}, std::forward<Fn>(change));
}

}   // namespace spectra::ui
