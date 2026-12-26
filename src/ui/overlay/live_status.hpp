#pragma once

// Live (presented-buffer) state of a 2D axes for the per-axes live pill and
// the status bar: following new data, or paused and how far behind the
// newest sample the view's right edge is.  Header-only and toolkit-free.

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

namespace spectra::ui
{

struct LiveAxesStatus
{
    bool live      = false;   // the axes has a presented buffer
    bool following = false;   // the view tracks new data
    // Paused: newest sample minus the view's right edge (>= 0).  0 when x is not time.
    double behind_seconds = 0.0;
    double silent_seconds = 0.0;   // following: since when no sample has come, 0 while they do

    // Following a source that sends.
    bool ok() const { return following && silent_seconds == 0.0; }
};

// False when x may count something else than seconds: a column of a file, unless it is
// a date.
inline bool live_x_is_time(const Axes& axes)
{
    return axes.xaxis_datetime()
           || std::ranges::none_of(axes.series(),
                                   [](const auto& s)
                                   { return s && s->data_binding().starts_with("csv://"); });
}

// A source slower than this shows its samples late, not none.
constexpr double kSilentSeconds = 1.0;

inline LiveAxesStatus live_status(const Axes& axes)
{
    LiveAxesStatus st;
    st.live = axes.has_presented_buffer();
    if (!st.live)
        return st;
    st.following = axes.is_presented_buffer_following();
    if (st.following)
    {
        const double silent = axes.presented_buffer_silence();
        st.silent_seconds   = silent >= kSilentSeconds ? silent : 0.0;
        return st;
    }
    if (auto head = axes.presented_buffer_head(); head && live_x_is_time(axes))
    {
        const double behind = *head - axes.x_limits().max;
        if (std::isfinite(behind))
            st.behind_seconds = std::max(0.0, behind);
    }
    return st;
}

// "0.4 s", "12 s", "3 min", "1.5 h" — how far a paused view lags.
inline std::string format_behind(double seconds)
{
    seconds = std::max(0.0, seconds);
    if (seconds < 10.0)
        return std::format("{:.1f} s", seconds);
    if (seconds < 120.0)
        return std::format("{:.0f} s", seconds);
    if (seconds < 7200.0)
        return std::format("{:.0f} min", seconds / 60.0);
    return std::format("{:.1f} h", seconds / 3600.0);
}

// Pill text: "Following", "No data for 12 s" or "Paused" / "Paused · 12 s behind".  Lags under
// 0.05 s (one or two frames of new data) read as plain "Paused".
inline std::string live_pill_label(const LiveAxesStatus& st)
{
    if (!st.live)
        return {};
    if (st.silent_seconds > 0.0)
        return st.silent_seconds < 120.0
                   ? std::format("No data for {:.0f} s", std::floor(st.silent_seconds))
                   : "No data for " + format_behind(st.silent_seconds);
    if (st.following)
        return "Following";
    if (st.behind_seconds < 0.05)
        return "Paused";
    return "Paused \xC2\xB7 " + format_behind(st.behind_seconds) + " behind";
}

// Resume live follow on @p axes (no-op without a presented buffer).
inline void resume_live_follow(Axes& axes)
{
    axes.resume_follow();
}

// Pause live follow on @p axes, freezing the window currently shown.
inline void pause_live_follow(Axes& axes)
{
    if (!axes.is_presented_buffer_following())
        return;
    const AxisLimits x = axes.x_limits();
    axes.xlim(x.min, x.max);
}

// Live state of a whole figure: following while every live axes does, and
// behind as far as the axes that is furthest behind.
inline LiveAxesStatus live_status(const Figure& figure)
{
    LiveAxesStatus all;
    all.following = true;
    for (const auto& ax : figure.axes())
    {
        if (!ax || !ax->has_presented_buffer())
            continue;
        const LiveAxesStatus st = live_status(*ax);
        all.live                = true;
        all.following           = all.following && st.following;
        all.behind_seconds      = std::max(all.behind_seconds, st.behind_seconds);
        all.silent_seconds      = std::max(all.silent_seconds, st.silent_seconds);
    }
    all.following = all.live && all.following;
    if (!all.following)
        all.silent_seconds = 0.0;
    return all;
}

// Pause every live axes of @p figure, or resume them all when one is paused.
// False when the figure has none.
inline bool toggle_live_follow(Figure& figure)
{
    const LiveAxesStatus st = live_status(figure);
    for (auto& ax : figure.axes_mut())
    {
        if (!ax || !ax->has_presented_buffer())
            continue;
        if (st.following)
            pause_live_follow(*ax);
        else
            resume_live_follow(*ax);
    }
    return st.live;
}

}   // namespace spectra::ui
