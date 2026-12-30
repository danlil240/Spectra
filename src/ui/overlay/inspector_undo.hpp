#pragma once

// inspector_undo.hpp — undo for property edits made in the Inspector.
//
// The Inspector edits a series, an axes or a figure through many small
// widgets.  Instead of one undo helper per widget, it captures the editable
// state of the target before and after drawing its widgets; a difference
// opens an edit, and the edit is pushed as ONE undo step once no widget is
// active any more (so a slider drag, a colour-picker drag or a typed label is
// one step).
//
// The step is an edit() (ui/commands/doc_edit.hpp) of the target's figure:
// ops by node ID, which do nothing once the target is gone (series removed,
// figure tab closed).  An axes step that switches the autoscale mode keeps
// callbacks; they resolve the axes again through a LiveFiguresFn lookup and
// do nothing when it is gone (without a lookup the pointer is trusted).

#include <cstdint>
#include <functional>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra::ui
{

inline bool same_color(const spectra::Color& a, const spectra::Color& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// Returns the figures that are alive right now (all windows).
using LiveFiguresFn = std::function<std::vector<Figure*>()>;

// ─── Series ──────────────────────────────────────────────────────────────────

struct SeriesStyleState
{
    spectra::Color color;
    int            auto_color_index = -1;
    char           color_letter     = 0;
    bool           visible          = true;
    LineStyle      line_style       = LineStyle::Solid;
    MarkerStyle    marker_style     = MarkerStyle::None;
    float          marker_size      = 0.0f;
    float          opacity          = 1.0f;
    std::string    label;
    // LineSeries only
    bool          is_line    = false;
    float         line_width = 0.0f;
    DrawStyle     draw_style = DrawStyle::Default;
    DenseLineMode dense_mode = DenseLineMode::Auto;
    // ScatterSeries only
    bool  is_scatter = false;
    float point_size = 0.0f;
    // BarSeries / HistogramSeries only (S2-38: Bins and Bar Width are undoable)
    bool  is_bar    = false;
    float bar_width = 0.0f;
    float bar_round = 0.0f;   // corner radius
    bool  is_hist   = false;
    int   hist_bins = 0;
};

inline SeriesStyleState capture_series_style(const Series& s)
{
    SeriesStyleState st;
    st.color            = s.color();
    st.auto_color_index = s.auto_color_index();
    st.color_letter     = s.color_letter();
    st.visible          = s.visible();
    st.line_style       = s.line_style();
    st.marker_style     = s.marker_style();
    st.marker_size      = s.marker_size();
    st.opacity          = s.opacity();
    st.label            = s.label();
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        st.is_line    = true;
        st.line_width = line->width();
        st.draw_style = line->draw_style();
        st.dense_mode = line->dense_mode();
    }
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
    {
        st.is_scatter = true;
        st.point_size = scatter->size();
    }
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        st.is_bar    = true;
        st.bar_width = bars->bar_width();
        st.bar_round = bars->corner_radius();
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        st.is_hist   = true;
        st.hist_bins = hist->bins();
    }
    return st;
}

inline void apply_series_style(Series& s, const SeriesStyleState& st)
{
    if (!same_color(s.color(), st.color) || s.auto_color_index() != st.auto_color_index
        || s.color_letter() != st.color_letter)
    {
        // set_color() marks the colour explicit; restoring the palette index /
        // format letter afterwards makes it follow the theme again.
        s.set_color(st.color);
        s.set_auto_color_index(st.auto_color_index);
        s.set_color_letter(st.color_letter);
    }
    if (s.visible() != st.visible)
        s.visible(st.visible);
    if (s.line_style() != st.line_style)
        s.line_style(st.line_style);
    if (s.marker_style() != st.marker_style)
        s.marker_style(st.marker_style);
    if (s.marker_size() != st.marker_size)
        s.marker_size(st.marker_size);
    if (s.opacity() != st.opacity)
        s.opacity(st.opacity);
    if (s.label() != st.label)
        s.label(st.label);
    if (auto* line = dynamic_cast<LineSeries*>(&s); line && st.is_line)
    {
        if (line->width() != st.line_width)
            line->width(st.line_width);
        if (line->draw_style() != st.draw_style)
            line->draw_style(st.draw_style);
        if (line->dense_mode() != st.dense_mode)
            line->dense_mode(st.dense_mode);
    }
    else if (auto* scatter = dynamic_cast<ScatterSeries*>(&s); scatter && st.is_scatter)
    {
        if (scatter->size() != st.point_size)
            scatter->size(st.point_size);
    }
    else if (auto* bars = dynamic_cast<BarSeries*>(&s); bars && st.is_bar)
    {
        if (bars->bar_width() != st.bar_width)
            bars->bar_width(st.bar_width);
        if (bars->corner_radius() != st.bar_round)
            bars->corner_radius(st.bar_round);
    }
    else if (auto* hist = dynamic_cast<HistogramSeries*>(&s); hist && st.is_hist)
    {
        if (hist->bins() != st.hist_bins)
            hist->bins(st.hist_bins);
    }
}

/// Names what differs between @p a and @p b ("Line color", "Line width",
/// ...); "Series style" when several fields differ and "" when none does.
inline std::string describe_series_change(const SeriesStyleState& a, const SeriesStyleState& b)
{
    std::vector<const char*> what;
    if (!same_color(a.color, b.color) || a.auto_color_index != b.auto_color_index
        || a.color_letter != b.color_letter)
        what.push_back(a.is_scatter ? "Marker color" : "Line color");
    if (a.visible != b.visible)
        what.push_back(b.visible ? "Show series" : "Hide series");
    if (a.line_style != b.line_style)
        what.push_back("Line style");
    if (a.marker_style != b.marker_style)
        what.push_back("Marker");
    if (a.marker_size != b.marker_size)
        what.push_back("Marker size");
    if (a.opacity != b.opacity)
        what.push_back("Opacity");
    if (a.label != b.label)
        what.push_back("Series label");
    if (a.line_width != b.line_width)
        what.push_back("Line width");
    if (a.draw_style != b.draw_style)
        what.push_back("Draw style");
    if (a.dense_mode != b.dense_mode)
        what.push_back("Dense data mode");
    if (a.point_size != b.point_size)
        what.push_back("Point size");
    if (a.bar_width != b.bar_width)
        what.push_back("Bar width");
    if (a.bar_round != b.bar_round)
        what.push_back("Bar corners");
    if (a.hist_bins != b.hist_bins)
        what.push_back("Histogram bins");
    if (what.empty())
        return {};
    return what.size() == 1 ? what.front() : "Series style";
}

// ─── Axes (2D) ───────────────────────────────────────────────────────────────

struct AxesPropsState
{
    std::string   title;
    std::string   xlabel;
    std::string   ylabel;
    bool          grid        = true;
    bool          border      = true;
    bool          axes_shown  = true;
    bool          minor_grid  = false;
    bool          minor_ticks = false;
    bool          despine     = false;
    TickDirection tick_dir    = TickDirection::Out;
    AutoscaleMode autoscale   = AutoscaleMode::Padded;
    BarMode       bar_mode    = BarMode::Grouped;
    // The explicit limits: set back only with a switch of autoscale mode
    // (which freezes or clears them), so a pan or zoom during an edit of
    // other fields is not in its step.  No part of describe_axes_change().
    std::optional<AxisLimits> xlim;
    std::optional<AxisLimits> ylim;
    bool                      keep_y = false;
};

inline AxesPropsState capture_axes_props(const Axes& ax)
{
    AxesPropsState st;
    st.title       = ax.get_title();
    st.xlabel      = ax.get_xlabel();
    st.ylabel      = ax.get_ylabel();
    st.grid        = ax.grid_enabled();
    st.border      = ax.border_enabled();
    st.axes_shown  = ax.axes_visible();
    st.minor_grid  = ax.minor_grid_enabled();
    st.minor_ticks = ax.minor_ticks_enabled();
    st.despine     = ax.despined();
    st.tick_dir    = ax.tick_direction();
    st.autoscale   = ax.get_autoscale_mode();
    st.bar_mode    = ax.bar_mode();
    st.xlim        = ax.explicit_xlim();
    st.ylim        = ax.explicit_ylim();
    st.keep_y      = ax.keep_y_fitted();
    return st;
}

inline void apply_axes_props(Axes& ax, const AxesPropsState& st)
{
    if (ax.get_title() != st.title)
        ax.title(st.title);
    if (ax.get_xlabel() != st.xlabel)
        ax.xlabel(st.xlabel);
    if (ax.get_ylabel() != st.ylabel)
        ax.ylabel(st.ylabel);
    if (ax.grid_enabled() != st.grid)
        ax.set_grid_enabled(st.grid);
    if (ax.border_enabled() != st.border)
        ax.set_border_enabled(st.border);
    if (ax.axes_visible() != st.axes_shown)
        ax.show_axes(st.axes_shown);
    if (ax.minor_grid_enabled() != st.minor_grid)
        ax.minor_grid(st.minor_grid);
    if (ax.minor_ticks_enabled() != st.minor_ticks)
        ax.minor_ticks(st.minor_ticks);
    if (ax.despined() != st.despine)
        ax.despine(st.despine);
    if (ax.tick_direction() != st.tick_dir)
        ax.tick_direction(st.tick_dir);
    if (ax.get_autoscale_mode() != st.autoscale)
    {
        // Manual freezes the limits it finds, an automatic mode clears them:
        // the state's own limits go with the mode.
        ax.autoscale_mode(st.autoscale);
        if (st.xlim)
            ax.xlim(st.xlim->min, st.xlim->max);
        else if (ax.explicit_xlim())
            ax.clear_xlim();
        if (st.ylim)
            ax.ylim(st.ylim->min, st.ylim->max);
        else if (ax.explicit_ylim())
            ax.clear_ylim();
        ax.keep_y_fitted(st.keep_y);
    }
    if (ax.bar_mode() != st.bar_mode)
        ax.bar_mode(st.bar_mode);
}

inline std::string describe_axes_change(const AxesPropsState& a, const AxesPropsState& b)
{
    std::vector<const char*> what;
    if (a.title != b.title)
        what.push_back("Axes title");
    if (a.xlabel != b.xlabel)
        what.push_back("X label");
    if (a.ylabel != b.ylabel)
        what.push_back("Y label");
    if (a.grid != b.grid)
        what.push_back(b.grid ? "Show grid" : "Hide grid");
    if (a.border != b.border)
        what.push_back(b.border ? "Show border" : "Hide border");
    if (a.axes_shown != b.axes_shown)
        what.push_back(b.axes_shown ? "Show axes" : "Hide axes");
    if (a.minor_grid != b.minor_grid)
        what.push_back("Minor grid");
    if (a.minor_ticks != b.minor_ticks)
        what.push_back("Minor ticks");
    if (a.despine != b.despine)
        what.push_back("Top/right spines");
    if (a.tick_dir != b.tick_dir)
        what.push_back("Tick direction");
    if (a.autoscale != b.autoscale)
        what.push_back("Autoscale mode");
    if (a.bar_mode != b.bar_mode)
        what.push_back("Bar mode");
    if (what.empty())
        return {};
    return what.size() == 1 ? what.front() : "Axes properties";
}

// ─── Figure ──────────────────────────────────────────────────────────────────

struct FigurePropsState
{
    std::string  suptitle;
    FigureStyle  style;
    LegendConfig legend;
    ShareAxes    share_x = ShareAxes::None;
    ShareAxes    share_y = ShareAxes::None;
    std::string  time_zone;
};

inline FigurePropsState capture_figure_props(const Figure& fig)
{
    FigurePropsState st;
    st.suptitle  = fig.suptitle();
    st.style     = fig.style();
    st.legend    = fig.legend();
    st.share_x   = fig.share_x();
    st.share_y   = fig.share_y();
    st.time_zone = fig.time_zone();
    return st;
}

inline bool same_figure_style(const FigureStyle& a, const FigureStyle& b)
{
    return same_color(a.background, b.background) && a.background_override == b.background_override
           && a.margin_top == b.margin_top && a.margin_bottom == b.margin_bottom
           && a.margin_left == b.margin_left && a.margin_right == b.margin_right
           && a.subplot_hgap == b.subplot_hgap && a.subplot_vgap == b.subplot_vgap
           && a.min_subplot_height == b.min_subplot_height
           && a.constrained_layout == b.constrained_layout && a.palette == b.palette;
}

inline bool same_legend(const LegendConfig& a, const LegendConfig& b)
{
    return a.position == b.position && a.visible == b.visible && a.font_size == b.font_size
           && same_color(a.bg_color, b.bg_color) && same_color(a.border_color, b.border_color)
           && a.padding == b.padding && a.has_bg_color == b.has_bg_color
           && a.has_border_color == b.has_border_color;
}

inline void apply_figure_props(Figure& fig, const FigurePropsState& st)
{
    if (fig.suptitle() != st.suptitle)
        fig.suptitle(st.suptitle);
    fig.style()  = st.style;
    fig.legend() = st.legend;
    if (fig.share_x() != st.share_x)
        fig.share_x(st.share_x);
    if (fig.share_y() != st.share_y)
        fig.share_y(st.share_y);
    if (fig.time_zone() != st.time_zone)
        fig.time_zone(st.time_zone);
}

inline std::string describe_figure_change(const FigurePropsState& a, const FigurePropsState& b)
{
    std::vector<const char*> what;
    if (a.suptitle != b.suptitle)
        what.push_back("Figure title");
    if (!same_color(a.style.background, b.style.background)
        || a.style.background_override != b.style.background_override)
        what.push_back("Background color");
    {
        FigureStyle la         = a.style;
        la.background          = b.style.background;
        la.background_override = b.style.background_override;
        if (!same_figure_style(la, b.style))
            what.push_back("Figure layout");
    }
    if (a.legend.visible != b.legend.visible)
        what.push_back(b.legend.visible ? "Show legend" : "Hide legend");
    if (a.legend.position != b.legend.position)
        what.push_back("Legend position");
    {
        LegendConfig la = a.legend;
        la.visible      = b.legend.visible;
        la.position     = b.legend.position;
        if (!same_legend(la, b.legend))
            what.push_back("Legend style");
    }
    if (a.share_x != b.share_x || a.share_y != b.share_y)
        what.push_back("Shared axes");
    if (a.time_zone != b.time_zone)
        what.push_back("Time zone");
    if (what.empty())
        return {};
    return what.size() == 1 ? what.front() : "Figure properties";
}

// ─── Target lookup ───────────────────────────────────────────────────────────

inline Series* find_live_series(const LiveFiguresFn& live, std::uint64_t id, Series* fallback)
{
    if (!live)
        return fallback;
    for (Figure* fig : live())
    {
        if (!fig)
            continue;
        Series* found  = nullptr;
        auto    search = [&](AxesBase* ax)
        {
            if (found || !ax)
                return;
            for (auto& sp : ax->series_mut())
                if (sp && sp->instance_id() == id)
                {
                    found = sp.get();
                    return;
                }
        };
        fig->for_each_axes(search);   // right Y axes (twinx) included
        if (found)
            return found;
    }
    return nullptr;
}

inline Axes* find_live_axes(const LiveFiguresFn& live, Axes* axes)
{
    if (!live)
        return axes;
    for (Figure* fig : live())
    {
        if (!fig)
            continue;
        for (auto& ax : fig->axes_mut())
            if (ax && (ax.get() == axes || ax->twin() == axes))
                return axes;
    }
    return nullptr;
}

/// The live figure with Figure::instance_id() @p id, or nullptr (also for 0).
inline Figure* find_live_figure(const LiveFiguresFn& live, std::uint64_t id)
{
    if (!live || id == 0)
        return nullptr;
    for (Figure* fig : live())
        if (fig && fig->instance_id() == id)
            return fig;
    return nullptr;
}

/// The live figure that holds series @p id (right Y axes included), or nullptr.
inline Figure* figure_of_series(const LiveFiguresFn& live, std::uint64_t id)
{
    if (!live)
        return nullptr;
    for (Figure* fig : live())
        if (fig && find_live_series([fig]() { return std::vector<Figure*>{fig}; }, id, nullptr))
            return fig;
    return nullptr;
}

/// The live figure that holds axes @p axes (a host or its right Y axes), or
/// nullptr.
inline Figure* figure_of_axes(const LiveFiguresFn& live, const Axes* axes)
{
    if (!live)
        return nullptr;
    for (Figure* fig : live())
    {
        if (!fig)
            continue;
        for (auto& ax : fig->axes_mut())
            if (ax && (ax.get() == axes || ax->twin() == axes))
                return fig;
    }
    return nullptr;
}

// ─── Undo steps ──────────────────────────────────────────────────────────────

// Each pushes one undo step that moves its target, in figure @p fig, between
// @p before and @p after (already applied): the target goes back to
// @p before, and edit() makes the change to @p after again, which finds it
// as ops.  Returns the step's description, "" when nothing differs.

inline std::string push_series_style_undo(UndoManager*            mgr,
                                          Figure&                 fig,
                                          Series&                 s,
                                          const SeriesStyleState& before,
                                          const SeriesStyleState& after)
{
    const std::string what = describe_series_change(before, after);
    if (!mgr || what.empty())
        return what;
    apply_series_style(s, before);
    edit(mgr, fig, what, [&] { apply_series_style(s, after); });
    return what;
}

// A switch of autoscale mode is exact too: the states hold the explicit
// limits, which apply_axes_props() sets back with the mode, and the step's
// ops hold mode and limits (applied in that order).  The reset to @p before
// and the change to @p after each set the limits again, so an axes'
// limits-changed event fires for both (the undoable_* helpers make their
// change once: one event).
inline std::string push_axes_props_undo(UndoManager*          mgr,
                                        Figure&               fig,
                                        Axes&                 ax,
                                        const AxesPropsState& before,
                                        const AxesPropsState& after)
{
    const std::string what = describe_axes_change(before, after);
    if (!mgr || what.empty())
        return what;
    apply_axes_props(ax, before);
    edit(mgr, fig, what, [&] { apply_axes_props(ax, after); });
    return what;
}

inline std::string push_figure_props_undo(UndoManager*            mgr,
                                          Figure&                 fig,
                                          const FigurePropsState& before,
                                          const FigurePropsState& after)
{
    const std::string what = describe_figure_change(before, after);
    if (!mgr || what.empty())
        return what;
    apply_figure_props(fig, before);
    edit(mgr, fig, what, [&] { apply_figure_props(fig, after); });
    return what;
}

}   // namespace spectra::ui
