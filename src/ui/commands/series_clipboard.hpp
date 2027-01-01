#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

namespace spectra
{

// Serialized snapshot of a single series for clipboard operations.
// Stores a deep copy of all data + style so the original can be deleted.
struct SeriesSnapshot
{
    enum class Type
    {
        Line,
        Scatter,
        Line3D,
        Scatter3D,
        Bar,         // x_data: positions, y_data: heights
        Histogram,   // y_data: the raw values (x_data empty)
        States,      // y_data: an index into state_names, NaN for none
    };

    Type               type = Type::Line;
    std::string        label;
    Color              color;
    int                auto_color_index = -1;     // palette slot (Series::auto_color_index())
    char               color_letter     = '\0';   // format letter (Series::color_letter())
    PlotStyle          style;
    ValueLimits        limits;
    std::string        file_binding;     // Series::data_binding() of a file; a topic's stays behind
    std::string        computed_from;    // Series::computed_from()
    std::uint64_t      axes       = 0;   // AxesBase::instance_id() of the plot it was on
    bool               visible    = true;
    float              line_width = 2.0f;                 // LineSeries / LineSeries3D
    DrawStyle          draw_style = DrawStyle::Default;   // LineSeries
    float              point_size = 4.0f;                 // ScatterSeries / ScatterSeries3D
    std::vector<float> x_data;
    std::vector<float> y_data;
    std::vector<float> z_data;   // 3D only (empty for 2D)
    // Lines and scatters: instead of x_data / y_data / z_data when a float does
    // not hold every sample exactly.
    std::vector<double> x_doubles;
    std::vector<double> y_doubles;
    std::vector<double> z_doubles;
    // Logical value = offset + stored float (Series::x_offset / y_offset):
    // epoch-scale or large-valued columns keep their place when moved.
    double x_offset   = 0.0;
    double time_shift = 0.0;   // part of x_offset
    double y_offset   = 0.0;

    // BarSeries / HistogramSeries: fill and outline.
    StatFillStyle fill;
    bool          gradient = false;
    // BarSeries
    float                    bar_width       = 0.8f;
    float                    bar_baseline    = 0.0f;
    BarOrientation           bar_orientation = BarOrientation::Vertical;
    std::vector<std::string> bar_categories;
    std::vector<double>      bar_bottoms;
    float                    bar_corner_radius = 0.0f;
    // HistogramSeries
    int  hist_bins       = 30;
    bool hist_cumulative = false;
    bool hist_density    = false;

    std::optional<std::pair<double, double>> hist_range;
    // StateSeries
    std::vector<std::string>   state_names;
    std::vector<std::uint32_t> state_slots;

    bool is_3d() const { return type == Type::Line3D || type == Type::Scatter3D; }
    bool is_2d() const { return !is_3d(); }
};

// Manages copy/cut/paste of series data across figures and tabs.
// Thread-safe.  Not a singleton — stack-allocated in App and passed by pointer.
class SeriesClipboard
{
   public:
    SeriesClipboard() = default;

    // Take a deep-copy snapshot of a series.
    static SeriesSnapshot snapshot(const Series& series);

    // Materialise a snapshot into a new series on the given axes.
    // Returns pointer to the newly created series (owned by axes).
    static Series* paste_to(AxesBase& axes, const SeriesSnapshot& snap);

    // Copy: snapshot the series into the internal clipboard buffer.
    void copy(const Series& series);

    // Cut: snapshot + mark for deferred deletion.
    // The caller is responsible for actually removing the series from its axes
    // after this call returns (the clipboard only stores the data).
    void cut(const Series& series);

    // Copy multiple series at once (replaces clipboard contents).
    void copy_multi(const std::vector<const Series*>& series_list);

    // Cut multiple series at once (replaces clipboard contents).
    void cut_multi(const std::vector<const Series*>& series_list);

    // Paste the clipboard contents into the given axes.
    // Returns the new series, or nullptr if clipboard is empty.
    Series* paste(AxesBase& axes);

    // Paste all clipboard contents into the given axes.
    // Returns vector of newly created series pointers.
    std::vector<Series*> paste_all(AxesBase& axes);

    // Query state
    bool   has_data() const;
    bool   is_cut() const;
    size_t count() const;

    // Clear the clipboard
    void clear();

    // Access the stored snapshot (for display purposes)
    const SeriesSnapshot* peek() const;

    // Access all stored snapshots
    const std::vector<SeriesSnapshot>& peek_all() const;

   private:
    mutable std::mutex          mutex_;
    std::vector<SeriesSnapshot> buffers_;
    bool                        has_data_ = false;
    bool                        is_cut_   = false;
};

}   // namespace spectra
