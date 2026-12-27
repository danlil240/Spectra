// window_placement.hpp — OS window title and cascade placement rules.
//
// Header-only and windowing-library free so unit tests can check the rules;
// WindowManager (in-process windows) and the spectra-window agent (one
// process per window) apply them.

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace spectra
{

// OS title of a window showing a figure: "<figure title> — Spectra".
// FigureManager::get_title() already falls back to "Figure N"; an empty
// title (no figure) gives plain "Spectra".
inline std::string window_title_for_figure(std::string_view figure_title)
{
    if (figure_title.empty())
        return "Spectra";
    std::string t(figure_title);
    t += " — Spectra";   // em dash
    return t;
}

// OS title with the window's file: "• <figure> — <file> — Spectra".  The
// leading dot marks unsaved changes; @p document_name is empty for a window
// that was never saved (the title is then window_title_for_figure()'s).
inline std::string window_title_for_document(std::string_view figure_title,
                                             std::string_view document_name,
                                             bool             modified,
                                             std::string_view app_name = "Spectra")
{
    // UTF-8 bytes of U+2022 BULLET: a "\u2022" literal follows the compiler's
    // execution charset (MSVC without /utf-8 emits Windows-1252 0x95).
    std::string t = modified ? "\xE2\x80\xA2 " : "";
    if (!figure_title.empty())
    {
        t += figure_title;
        t += " — ";
    }
    if (!document_name.empty())
    {
        t += document_name;
        t += " — ";
    }
    t += app_name;
    return t;
}

// Usable desktop area (monitor minus panels/docks), in screen coordinates.
struct ScreenWorkArea
{
    int x = 0;
    int y = 0;
    int w = 0;   // <= 0 = unknown
    int h = 0;
};

inline constexpr int WINDOW_CASCADE_STEP = 30;

// Largest share of the work area a new window may take: leaves a margin
// around it so the title bar and borders stay reachable.
inline constexpr double WINDOW_MAX_WORK_AREA_FRACTION = 0.9;

// Size of a new @p win_w x @p win_h window on @p work: unchanged when it fits
// in WINDOW_MAX_WORK_AREA_FRACTION of the work area, else scaled down to fit,
// keeping its aspect ratio (a 1500x900 default on a 1366x768 laptop).  An
// unknown work area leaves the size unchanged.
inline std::pair<int, int> fit_window_to_work_area(int            win_w,
                                                   int            win_h,
                                                   ScreenWorkArea work,
                                                   double fraction = WINDOW_MAX_WORK_AREA_FRACTION)
{
    if (win_w <= 0 || win_h <= 0 || work.w <= 0 || work.h <= 0 || !(fraction > 0.0))
        return {win_w, win_h};
    const double max_w = static_cast<double>(work.w) * fraction;
    const double max_h = static_cast<double>(work.h) * fraction;
    const double scale = std::min({1.0, max_w / win_w, max_h / win_h});
    if (scale >= 1.0)
        return {win_w, win_h};
    return {std::max(1, static_cast<int>(win_w * scale)),
            std::max(1, static_cast<int>(win_h * scale))};
}

// Size of the card on the cursor while the tab of a new @p win_w x @p win_h
// window is dragged out: the shape of the window, in a 320x240 box, and never
// too small to see.
inline std::pair<int, int> tear_off_card_size(int win_w, int win_h)
{
    if (win_w <= 0 || win_h <= 0)
        return {320, 200};
    const auto [w, h] = fit_window_to_work_area(win_w, win_h, {0, 0, 320, 240}, 1.0);
    return {std::max(w, 160), std::max(h, 120)};
}

// Height of the title strip of that card, at 100 %.
inline constexpr int TEAR_OFF_CARD_TITLE_H = 28;

// Windows cuts off the fraction: a display of 119.88 Hz says 119.  An animation of
// 119 fps would miss a frame every second there, one of 120 fps misses none.
inline float whole_refresh_rate(int hz)
{
    for (const int whole : {24, 30, 48, 60, 72, 75, 90, 100, 120, 144, 165, 175, 240, 360})
        if (hz + 1 == whole)
            return static_cast<float>(whole);
    return static_cast<float>(hz);
}

// Index of the work area that overlaps the window rectangle (screen
// coordinates, decorations included) the most, or -1 if it overlaps none.
// Used to clamp a window against the monitor it is on rather than the
// primary monitor, which would move it off a secondary display.
inline int work_area_with_most_overlap(int                             x,
                                       int                             y,
                                       int                             w,
                                       int                             h,
                                       std::span<const ScreenWorkArea> areas)
{
    int       best      = -1;
    long long best_area = 0;
    for (size_t i = 0; i < areas.size(); ++i)
    {
        const ScreenWorkArea& a = areas[i];
        if (a.w <= 0 || a.h <= 0)
            continue;
        const long long ow = std::min(x + w, a.x + a.w) - std::max(x, a.x);
        const long long oh = std::min(y + h, a.y + a.h) - std::max(y, a.y);
        if (ow <= 0 || oh <= 0)
            continue;
        if (ow * oh > best_area)
        {
            best_area = ow * oh;
            best      = static_cast<int>(i);
        }
    }
    return best;
}

// Client-area position that keeps a window (client @p win_w x @p win_h plus
// its decorations: @p frame_left/top/right/bottom px) inside @p work.  A window
// larger than the work area keeps its title bar on screen (top-left pinned).
// An unknown work area leaves the position unchanged.
inline std::pair<int, int> keep_window_in_work_area(int            x,
                                                    int            y,
                                                    int            win_w,
                                                    int            win_h,
                                                    int            frame_left,
                                                    int            frame_top,
                                                    int            frame_right,
                                                    int            frame_bottom,
                                                    ScreenWorkArea work)
{
    if (work.w <= 0 || work.h <= 0)
        return {x, y};
    const int outer_w = win_w + frame_left + frame_right;
    const int outer_h = win_h + frame_top + frame_bottom;
    const int min_x   = work.x + frame_left;
    const int min_y   = work.y + frame_top;
    const int max_x   = std::max(min_x, work.x + work.w - outer_w + frame_left);
    const int max_y   = std::max(min_y, work.y + work.h - outer_h + frame_top);
    return {std::clamp(x, min_x, max_x), std::clamp(y, min_y, max_y)};
}

// Top-left position of the @p index-th cascaded window (index 0 = @p base).
// Each window is offset by @p step px right and down from the previous one.
// When the next offset would push a @p win_w x @p win_h window past the work
// area, the cascade wraps back to the base, so windows always stay on screen.
// With an unknown work area the offset is applied without wrapping.
inline std::pair<int, int> cascade_window_position(int            base_x,
                                                   int            base_y,
                                                   int            index,
                                                   int            win_w,
                                                   int            win_h,
                                                   ScreenWorkArea work,
                                                   int            step = WINDOW_CASCADE_STEP)
{
    index = std::max(index, 0);
    step  = std::max(step, 1);
    if (work.w <= 0 || work.h <= 0)
        return {base_x + index * step, base_y + index * step};

    // Keep the base itself inside the work area (a window larger than the
    // work area is pinned to its top-left corner).
    const int max_x = std::max(work.x, work.x + work.w - win_w);
    const int max_y = std::max(work.y, work.y + work.h - win_h);
    base_x          = std::clamp(base_x, work.x, max_x);
    base_y          = std::clamp(base_y, work.y, max_y);

    const int room      = std::min(max_x - base_x, max_y - base_y);
    const int positions = room / step + 1;   // >= 1
    const int k         = index % positions;
    return {base_x + k * step, base_y + k * step};
}

// The client area of a window, in screen coordinates.
struct WindowRect
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const WindowRect&) const = default;
};

// How a window was left, or where one opens.
struct WindowPlacement
{
    WindowRect rect;                 // when it is not maximised
    float      scale      = 1.0f;    // of its display, which the size includes
    bool       positioned = false;   // Wayland does not say where a window is
    bool       maximized  = false;

    bool operator==(const WindowPlacement&) const = default;
};

struct DisplayArea
{
    ScreenWorkArea work;
    float          scale = 1.0f;   // that the size of a window there includes
};

// Room for a title bar above a window that is moved: its real height is not
// known before the window is shown.
inline constexpr int WINDOW_TITLE_ROOM = 32;

// Where a window that was left at @p was opens on the displays there are now
// (the primary one first): on the display that showed most of it, and not larger
// than that.  Without that display its place is up to the window system, as on
// Wayland always; there it is not larger than the largest display.
// @p others windows were opened there before it: it gets a place beside theirs,
// and is not maximised over them.
inline WindowPlacement place_window_again(WindowPlacement              was,
                                          std::span<const DisplayArea> displays,
                                          int                          others = 0)
{
    std::vector<ScreenWorkArea> areas;
    areas.reserve(displays.size());
    for (const DisplayArea& d : displays)
        areas.push_back(d.work);
    was.maximized = was.maximized && others <= 0;
    if (areas.empty())
    {
        was.positioned = false;
        return was;
    }
    WindowRect& r  = was.rect;
    int         on = 0;
    if (was.positioned)
        on = work_area_with_most_overlap(r.x, r.y, r.w, r.h, areas);
    else
        for (size_t i = 1; i < areas.size(); ++i)
            if (areas[i].w > areas[static_cast<size_t>(on)].w)
                on = static_cast<int>(i);
    was.positioned             = was.positioned && on >= 0;
    const DisplayArea& display = displays[static_cast<size_t>(std::max(on, 0))];
    if (display.scale > 0.0f && was.scale > 0.0f && display.scale != was.scale)
    {
        const double change = static_cast<double>(display.scale) / static_cast<double>(was.scale);
        r.w                 = static_cast<int>(std::lround(r.w * change));
        r.h                 = static_cast<int>(std::lround(r.h * change));
        was.scale           = display.scale;
    }
    const ScreenWorkArea& a = display.work;
    if (a.w <= 0 || a.h <= 0)
        return was;
    const int  step   = std::max(others, 0) * WINDOW_CASCADE_STEP;
    const bool inside = was.positioned && r.x >= a.x && r.y >= a.y && r.x + r.w <= a.x + a.w
                        && r.y + r.h <= a.y + a.h;
    if (!inside)
    {
        r.w = std::min(r.w, a.w);
        r.h = std::min(r.h, std::max(1, a.h - WINDOW_TITLE_ROOM));
    }
    if (!was.positioned)
        return was;
    if (!inside)
        std::tie(r.x, r.y) =
            keep_window_in_work_area(r.x, r.y, r.w, r.h, 0, WINDOW_TITLE_ROOM, 0, 0, a);
    if (step > 0)
    {
        // Down and to the right, or the other way where there is no room for that.
        const auto beside = [step](int at, int& length, int from, int room)
        {
            length = std::max(1, std::min(length, room - step));
            return at + step + length <= from + room ? at + step : std::max(from, at - step);
        };
        r.x = beside(r.x, r.w, a.x, a.w);
        r.y = beside(r.y, r.h, a.y, a.h);
    }
    return was;
}

// The place a window goes back to when it is no longer maximised.  Window systems
// report the new size and "maximised" in either order, some time apart: a place
// counts once the window stayed there.
class NormalWindowRect
{
   public:
    using Clock = std::chrono::steady_clock;

    void set(const WindowRect& r)
    {
        normal_ = r;
        last_.reset();
    }
    void seen(const WindowRect& r, bool maximized, Clock::time_point now)
    {
        settle(now);
        if (maximized)
            last_.reset();
        else if (!last_ || *last_ != r)
        {
            last_  = r;
            since_ = now;
        }
    }
    std::optional<WindowRect> get(Clock::time_point now)
    {
        settle(now);
        return normal_;
    }

   private:
    void settle(Clock::time_point now)
    {
        if (last_ && now - since_ >= std::chrono::milliseconds(300))
            normal_ = last_;
    }

    std::optional<WindowRect> normal_;
    std::optional<WindowRect> last_;
    Clock::time_point         since_{};
};

}   // namespace spectra
