#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <spectra/color.hpp>
    #include <spectra/series.hpp>
    #include <string>
    #include <vector>

    #include "axis_mapping.hpp"
    #include "core/live_objects.hpp"

struct ImDrawList;

namespace spectra::ui
{
class ThemeManager;
}   // namespace spectra::ui

namespace spectra
{

class Axes;
class Axes3D;

// A persistent data marker pinned to a specific data point.
struct DataMarker
{
    // Absolute data x/y (include the series x_offset/y_offset); double so
    // epoch-scale timestamps and large offsets keep their precision.
    double                  data_x = 0.0;
    double                  data_y = 0.0;
    double                  data_z = 0.0;
    SeriesRef<const Series> series;
    size_t                  point_index = 0;
    Color                   color       = colors::white;
    std::string             series_label;          // series name shown in datatip
    AxesRef<const Axes>     axes;                  // owning 2D axes (for multi-subplot)
    AxesRef<const Axes3D>   axes3d;                // owning 3D axes
    float                   dy_dx       = 0.0f;    // finite-difference derivative
    bool                    dy_dx_valid = false;   // true when derivative was computed
    bool                    is_3d       = false;
    bool                    selected    = false;   // picked for arrow-key stepping / delta readout
    bool                    reference = false;   // the differences of marker_table() count from it

    // The slope is fitted over this X distance to each side, taken from the view
    // when the tip was put there: a zoom does not change its number.  0: not yet.
    double slope_window = 0.0;
    double dy_dx_reach  = 0.0;   // what of it has samples, for the label

    // Samples the series had dropped at its front when point_index was right.
    std::uint64_t dropped = 0;
    // Names the sample for good, also after a live series dropped its oldest ones.
    std::uint64_t sample() const { return dropped + point_index; }
};

// The lines of a 2D data tip below the series name: the coordinates and, where
// it means something, the slope.
std::string marker_tip_text(const DataMarker& m);

// Manages a collection of persistent data markers.
// Markers survive zoom/pan and are drawn as pinned indicators on the canvas.
class DataMarkerManager
{
   public:
    DataMarkerManager() = default;

    void add(double        data_x,
             double        data_y,
             const Series* series,
             size_t        index,
             const Axes*   axes        = nullptr,
             float         dy_dx       = 0.0f,
             bool          dy_dx_valid = false);
    void remove(size_t marker_index);
    void clear();
    // Insert @p marker at @p marker_index (clamped to the end), e.g. to undo a removal.
    void insert(size_t marker_index, DataMarker marker);

    // Remove all markers that reference the given series (call before series is destroyed)
    void remove_for_series(const Series* series);

    // Remove all markers that belong to the given axes (2D or 3D).
    void remove_for_axes(const Axes* axes);
    void remove_for_axes3d(const Axes3D* axes3d);
    // Drop markers whose series, or whose axes, no longer exist.
    void prune();
    // Markers of @p series on @p from now belong to @p to (the series moved
    // between an axes and its twinx() twin, which share the x axis).
    void retarget_series_axes(const Series* series, const Axes* from, const Axes* to);

    // Refresh coordinates, derivative, label, and color of live markers from
    // their owning Series so data edits / style edits are reflected immediately.
    void refresh_from_series();

    // Toggle a data label: if a marker already exists at this (series, index),
    // remove it; otherwise add a new one. Returns true if a label was added.
    bool toggle_or_add(double        data_x,
                       double        data_y,
                       const Series* series,
                       size_t        index,
                       const Axes*   axes        = nullptr,
                       float         dy_dx       = 0.0f,
                       bool          dy_dx_valid = false);

    void add_3d(double        data_x,
                double        data_y,
                double        data_z,
                const Series* series,
                size_t        index,
                const Axes3D* axes3d);
    bool toggle_or_add_3d(double        data_x,
                          double        data_y,
                          double        data_z,
                          const Series* series,
                          size_t        index,
                          const Axes3D* axes3d);

    const std::vector<DataMarker>& markers() const { return markers_; }
    DataMarker* marker(size_t idx) { return idx < markers_.size() ? &markers_[idx] : nullptr; }

    // Selection (2D tips): a plain click selects one tip, Shift+click adds
    // or removes one, Esc clears.  Two selected tips show a delta readout.
    void   select_only(size_t idx);
    void   toggle_selected(size_t idx);
    bool   clear_selection();   // true when something was selected
    size_t selected_count() const;

    // Of the tips @p rows only @p idx is DataMarker::reference.
    void set_reference(const std::vector<size_t>& rows, size_t idx);

    // Move tip @p idx to sample @p point_index of its series (drag / arrow
    // keys).  Returns false when the tip or the sample does not exist.
    bool move_to_point(size_t idx, size_t point_index);
    // The same with DataMarker::sample(); false once the series dropped it.
    bool move_to_sample(size_t idx, std::uint64_t sample);

    size_t count() const { return markers_.size(); }

    // Draw all markers. Converts data coords to screen coords through @p map
    // (viewport, limits and axis scales of the owning axes).
    // When filter_axes is non-null, only markers belonging to that axes are drawn.
    // When dl is non-null, draws into the given draw list instead of GetForegroundDrawList().
    void draw(const AxisMapping& map,
              float              opacity     = 1.0f,
              const Axes*        filter_axes = nullptr,
              ImDrawList*        dl          = nullptr);

    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }

    // Hit-test: returns index of marker near screen position, or -1.
    // When filter_axes is non-null, only markers belonging to that axes are tested.
    int hit_test(float              screen_x,
                 float              screen_y,
                 const AxisMapping& map,
                 float              radius_px   = 10.0f,
                 const Axes*        filter_axes = nullptr) const;

    // Draw / hit-test compact pinned labels on 3D axes (camera-projected).
    void draw_3d(const Axes3D& axes3d, float opacity = 1.0f, ImDrawList* dl = nullptr);
    int  hit_test_3d(float         screen_x,
                     float         screen_y,
                     const Axes3D& axes3d,
                     float         radius_px = 10.0f) const;

   private:
    std::vector<DataMarker> markers_;

    ui::ThemeManager* theme_mgr_ = nullptr;

    // Find existing marker for the same series + point_index, or -1
    int find_duplicate(const Series* series, size_t point_index) const;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
