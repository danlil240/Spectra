#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <spectra/color.hpp>
    #include <spectra/series.hpp>
    #include <string>
    #include <vector>

    #include "core/live_objects.hpp"

struct ImDrawList;
struct ImFont;

namespace spectra::ui
{
class ThemeManager;
}   // namespace spectra::ui

namespace spectra
{

class Axes;
class Axes3D;

// What the hover pick hit.
enum class HoverHitKind : uint8_t
{
    Vertex,    // a stored sample (line / scatter / stem vertex)
    Segment,   // a point on a line segment between two samples (interpolated)
    Bar,       // inside a bar: value = bar height, data_x/y = bar position / top
    Bin,       // inside a histogram bin: value = bin height, [range_lo, range_hi) = bin
    Pixel,     // inside an image cell: value = cell value (cell_col / cell_row)
    Contour,   // on a contour line: value = level
    Box,       // on a box plot: data_y = median
    Violin,    // inside a violin: data_x = its position
    Band,      // inside a band: [range_lo, range_hi] = its edges at the cursor
    Gap,       // over a NaN / inf sample of a line (a gap): data_y is that value
    State,     // in a band of a state strip: point_index = state, [range_lo, range_hi] = band
};

// Result of nearest-point spatial query
struct NearestPointResult
{
    bool                  found        = false;
    LivePtr<const Series> series       = nullptr;   // Weak: null once the series is gone
    int                   series_index = -1;        // 0-based index within its axes (-1 = unknown)
    size_t                point_index  = 0;
    // Absolute data x/y (include the series x_offset/y_offset); double so
    // epoch-scale timestamps and large offsets keep their precision.
    double                data_x      = 0.0;
    double                data_y      = 0.0;
    double                data_z      = 0.0;
    float                 screen_x    = 0.0f;
    float                 screen_y    = 0.0f;
    float                 distance_px = 0.0f;
    float                 ndc_depth   = 1.0f;    // Clip-space depth for 3D tie-breaking
    float                 dy_dx       = 0.0f;    // Finite-difference derivative at the point
    bool                  dy_dx_valid = false;   // True when derivative could be computed
    double                dy_dx_reach = 0.0;     // X distance it is fitted over to each side
    bool                  is_3d       = false;
    LivePtr<const Axes3D> axes3d      = nullptr;   // Owning 3D axes (for axis labels)
    LivePtr<const Axes>   axes        = nullptr;   // Owning 2D axes (date-time readouts)
    HoverHitKind          kind        = HoverHitKind::Vertex;
    double                value       = 0.0;     // Bar / Bin / Pixel / Contour value
    double                range_lo    = 0.0;     // Bin / State: left edge, Band: lower edge
    double                range_hi    = 0.0;     // Bin / State: right edge, Band: upper edge
    size_t                cell_col    = 0;       // Pixel: image column
    size_t                cell_row    = 0;       // Pixel: image row
    bool                  has_value   = false;   // value is meaningful (false for RGBA cells)
};

// One label / value row of the hover tooltip.
struct TooltipRow
{
    std::string label;
    std::string value;
};

// The rows the hover tooltip shows for @p nearest (2D picks): X / Y (date-time
// aware through nearest.axes), dy/dx for line samples, and the bar height, bin
// range and count, image cell value or contour level for those hits.
std::vector<TooltipRow> tooltip_rows(const NearestPointResult& nearest);

// One coordinate of a point as text to copy.
struct PointField
{
    char        axis         = 'x';     // 'x', 'y' or 'z'
    bool        interpolated = false;   // Read off a line between two samples
    std::string text;
};

// The coordinates of the point @p nearest is on, in full precision (a date on a
// date-time axis).  Z is there in 3D, and for an image cell or a contour, where it
// is the value.  A reference line has one coordinate; bands, state strips, boxes
// and violins have no point.
std::vector<PointField> point_fields(const NearestPointResult& nearest);

// All of them in one line, tab-separated: a row of cells in a spreadsheet.
std::string point_text(const std::vector<PointField>& fields);

// Display name for the hovered series: its label, or "Series N" (1-based,
// matching the order the series were added to the axes) when unlabeled.
inline std::string tooltip_series_name(const NearestPointResult& nearest)
{
    if (nearest.series && !nearest.series->label().empty())
        return nearest.series->label();
    if (nearest.series_index >= 0)
        return "Series " + std::to_string(nearest.series_index + 1);
    return "Series";
}

// Rich hover tooltip rendered via ImGui over the plot canvas.
// Shows series name, coordinates, and a color swatch.
class Tooltip
{
   public:
    Tooltip() = default;

    // Set fonts used for tooltip rendering
    void set_fonts(ImFont* body, ImFont* heading);

    // Draw the tooltip at the given screen position for the given nearest-point result.
    // Call inside an ImGui frame, after build_ui but before ImGui::Render().
    // When dl is non-null, draws into the given draw list instead of GetForegroundDrawList().
    void draw(const NearestPointResult& nearest,
              float                     window_width,
              float                     window_height,
              ImDrawList*               dl = nullptr);

    // Configuration.  Radii are set at 100 % and read at the UI scale.
    void  set_snap_radius(float px) { snap_radius_px_ = px; }
    float snap_radius() const { return snap_radius_px_ * scale(); }

    void  set_snap_radius_3d(float px) { snap_radius_3d_px_ = px; }
    float snap_radius_3d() const { return snap_radius_3d_px_ * scale(); }

    void set_enabled(bool e) { enabled_ = e; }
    bool enabled() const { return enabled_; }

    // Upper edge of the area the tooltip may cover (top of the pane's plot
    // area); keeps it off the tab strip above the canvas.  0 = window top.
    void set_top_limit(float y) { top_limit_ = y; }

    // True while the tooltip still changes without input: fading in or out,
    // or shown while the 100 ms grace after leaving the snap radius runs.
    // The app keeps drawing frames until it settles; else an idle app keeps a
    // half-faded tooltip on screen, e.g. over a figure just switched to (S5-12).
    bool animating() const
    {
        return opacity_ != target_opacity_ || (target_opacity_ > 0.0f && hysteresis_ > 0.0f);
    }
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }

   private:
    float scale() const;   // UI scale, at least 1

    ui::ThemeManager* theme_mgr_         = nullptr;
    ImFont*           font_body_         = nullptr;
    ImFont*           font_heading_      = nullptr;
    float             snap_radius_px_    = 8.0f;
    float             snap_radius_3d_px_ = 16.0f;
    bool              enabled_           = true;
    float             top_limit_         = 0.0f;

    void draw_3d(const NearestPointResult& nearest,
                 float                     window_width,
                 float                     window_height,
                 ImDrawList*               dl);

    // Animation state
    float opacity_        = 0.0f;
    float target_opacity_ = 0.0f;
    float hysteresis_     = 0.0f;   // Time since cursor left snap radius

    // Fade out immediately when the snap point is lost (cursor left plot/window).
    void fade_out_if_no_snap(const NearestPointResult& nearest, float dt);
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
