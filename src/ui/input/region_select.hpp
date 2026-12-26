#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstddef>
    #include <cstdint>
    #include <functional>
    #include <spectra/axes.hpp>
    #include <spectra/color.hpp>
    #include <spectra/series.hpp>
    #include <string>
    #include <vector>

    #include "core/live_objects.hpp"
    #include "ui/overlay/axis_mapping.hpp"

struct ImFont;

namespace spectra::ui
{
class ThemeManager;
}   // namespace spectra::ui

namespace spectra
{

class Axes;
class Figure;

// Statistics computed for a selected region of data points.  Values are
// absolute data coordinates (series x_offset/y_offset included), in double so
// epoch timestamps and 1e7 + small data keep their precision.
struct RegionStatistics
{
    size_t point_count = 0;
    double x_min = 0.0, x_max = 0.0;
    double y_min = 0.0, y_max = 0.0;
    double y_mean = 0.0;
    double y_std  = 0.0;
    double y_rms  = 0.0;
    // X of the lowest / highest point (where the trough / peak is).
    double x_at_y_min = 0.0;
    double x_at_y_max = 0.0;

    struct PerSeries
    {
        std::string label;
        size_t      count      = 0;
        double      y_min      = 0.0;
        double      y_max      = 0.0;
        double      x_at_y_min = 0.0;
        double      x_at_y_max = 0.0;
        double      y_mean     = 0.0;
        double      y_std      = 0.0;
        double      y_rms      = 0.0;
    };
    std::vector<PerSeries> per_series;
};

// Format a statistic for the region toolbar: 4 significant digits of the
// spread, plus enough leading digits that a value such as 1e7 + 0.5 or an
// epoch timestamp is not rounded to "1e+07".
std::string format_region_value(double value, double spread);

// Text rows of the region stats popup (also what Copy Stats copies): the
// point count, mean / std / RMS, the min and max with the X where each is,
// and the X range of the points; one block per series when there are
// several.  [box_x0, box_x1] x [box_y0, box_y1] is the drawn rectangle,
// shown when no point is inside.
std::vector<std::string> region_stats_rows(const RegionStatistics& stats,
                                           double                  box_x0,
                                           double                  box_x1,
                                           double                  box_y0,
                                           double                  box_y1);

// Top-left corner of the region stats popup (@p w x @p h) for a selection
// drawn at [rx0, rx1] x [ry0, ry1] (screen pixels): centred below the
// selection, else above it, else beside it (right, then left), else over it,
// and kept inside @p bounds (the part of the window the popup may cover).
struct RegionPopupPos
{
    float x = 0.0f;
    float y = 0.0f;
};
RegionPopupPos
region_popup_pos(float rx0, float ry0, float rx1, float ry1, float w, float h, const Rect& bounds);

// Region selection: shift-drag to select a rectangular region on the plot.
// Shows a floating mini-toolbar with point count and basic statistics.
// The selection rectangle is defined in data coordinates so it survives
// zoom/pan until explicitly dismissed.
class RegionSelect
{
   public:
    RegionSelect() = default;

    // Set fonts for the mini-toolbar rendering
    void set_fonts(ImFont* body, ImFont* heading);

    // ─── Selection lifecycle ────────────────────────────────────────────

    // Begin a new selection at the given screen position.  @p map is the
    // screen <-> data mapping of the axes (viewport, limits, axis scales).
    void begin(double screen_x, double screen_y, const AxisMapping& map);

    // Update the selection end point (while dragging).
    void update_drag(double screen_x, double screen_y, const AxisMapping& map);

    // Finish the selection (mouse release). Computes statistics.
    void finish(const Axes* axes);

    // Compute the statistics again when the data in the box changed (a series
    // hidden, edited or removed, live samples), at most a few times a second.
    // @p now: a clock in seconds.
    void refresh(const Axes& axes, double now);

    // Dismiss / clear the current selection.
    void dismiss();

    // Still fading after the last frame that drew it, or its statistics are old.
    bool animating() const;

    // ─── State queries ──────────────────────────────────────────────────

    bool is_dragging() const { return dragging_; }
    // False once the target axes is destroyed: the region is no longer usable.
    bool has_selection() const
    {
        if (!has_selection_)
            return false;
        return target_axes_.id() == 0 || target_axes_.get() != nullptr;
    }

    // Data-coordinate bounds of the selection rectangle.
    double data_x_min() const { return data_x0_ < data_x1_ ? data_x0_ : data_x1_; }
    double data_x_max() const { return data_x0_ > data_x1_ ? data_x0_ : data_x1_; }
    double data_y_min() const { return data_y0_ < data_y1_ ? data_y0_ : data_y1_; }
    double data_y_max() const { return data_y0_ > data_y1_ ? data_y0_ : data_y1_; }

    const RegionStatistics& statistics() const { return stats_; }

    // ─── Drawing ────────────────────────────────────────────────────────

    // Draw the selection rectangle and floating mini-toolbar.
    // Call inside ImGui frame, after build_ui.
    void draw(const AxisMapping& map, float window_width, float window_height);

    // ─── Configuration ──────────────────────────────────────────────────

    void set_fill_alpha(float a) { fill_alpha_ = a; }
    void set_border_width(float w) { border_width_ = w; }
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }
    void set_target_axes(Axes* ax) { target_axes_ = ax; }

    // Copy / Export CSV buttons of the mini-toolbar (shown when set).
    enum class Action
    {
        Copy,
        ExportCsv,
        ExportCsvAll,   // of every plot over the same x
        KeepEvent,
    };
    void set_action_callback(std::function<void(Action)> cb) { on_action_ = std::move(cb); }

    // Other plots have the x axis of this one: the export asks which of them.
    void set_several_plots(bool several) { several_plots_ = several; }

    // "Zoom to ROI": whoever records view changes applies it.
    using ZoomCallback = std::function<void(Axes*, AxisLimits, AxisLimits)>;
    void set_zoom_callback(ZoomCallback cb) { on_zoom_ = std::move(cb); }

   private:
    // Draw the floating mini-toolbar with statistics.  @p target is the
    // resolved target axes (nullptr when none was set); never dereferenced
    // after the caller checked it live.
    void draw_mini_toolbar(float       rx0,
                           float       ry0,
                           float       rx1,
                           float       ry1,
                           const Rect& plot,
                           float       window_width,
                           float       window_height,
                           Axes*       target);

    // The statistics of the samples inside the selection rectangle, of both Y
    // axes, in one pass over the data around it.
    void compute_statistics(const Axes& axes);
    // The box on the right Y axis (twinx), or nothing useful without one.
    AxisLimits right_box(const Axes& axes) const;
    // What the statistics were computed from is still so.
    bool up_to_date(const Axes& axes) const;

    std::function<void(Action)> on_action_;
    ZoomCallback                on_zoom_;

    bool dragging_      = false;
    bool has_selection_ = false;
    bool several_plots_ = false;

    // Selection rectangle in absolute data coordinates
    double data_x0_ = 0.0, data_y0_ = 0.0;
    double data_x1_ = 0.0, data_y1_ = 0.0;

    // Screen coordinates of the drag
    double screen_start_x_ = 0.0;
    double screen_start_y_ = 0.0;
    double screen_end_x_   = 0.0;
    double screen_end_y_   = 0.0;

    RegionStatistics           stats_;
    std::vector<std::uint64_t> stats_of_;         // the series stats_ describes
    std::vector<std::uint64_t> stats_of_right_;   // those on the right Y axis
    AxisLimits                 stats_box_right_{};
    double                     stats_time_ = -1e9;
    bool                       stats_old_  = false;

    // Animation
    float opacity_ = 0.0f;
    float target_  = 0.0f;   // the fade ends here
    int   drawn_   = -1;     // frame of the last draw

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;

    ui::ThemeManager* theme_mgr_ = nullptr;
    AxesRef<Axes>     target_axes_;

    // Visual config
    float fill_alpha_   = 0.15f;
    float border_width_ = 1.5f;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
