#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <spectra/annotation.hpp>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <spectra/marked_range.hpp>
#include <spectra/series.hpp>
#include <spectra/series_shapes.hpp>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

class TimeZone;   // core/time_zone.hpp

struct AxesShareGroup;

namespace detail
{
struct FlatView;   // core/flat_view.hpp

// Keeps one AxesBase in the process-wide live table of src/core/live_objects.hpp
// while the AxesBase::live_ member lives: its constructor registers (axes, id),
// its destructor erases id.  Every constructor registers through the default
// member initializer `live_{this, instance_id_}` — a copy would get a fresh
// instance_id_ and register that, never the source's pointer — so copy and move
// of the entry are deleted.  Defined in src/core/live_objects.cpp.
class LiveAxes
{
   public:
    LiveAxes(AxesBase* axes, std::uint64_t id);
    ~LiveAxes();
    LiveAxes(const LiveAxes&)            = delete;
    LiveAxes& operator=(const LiveAxes&) = delete;

   private:
    std::uint64_t id_;
};
}   // namespace detail

/// @brief How Axes::auto_fit() chooses axis limits.
enum class AutoscaleMode
{
    Fit,      ///< Fit to data range exactly
    Tight,    ///< Fit with no padding
    Padded,   ///< Fit with small padding (default)
    Manual,   ///< User-specified limits only
};

/// @brief How several bar series on one axes share a category position.
enum class BarMode : uint8_t
{
    Grouped,   ///< Side by side, each series in its own slot of the bar width (default)
    Stacked,   ///< On top of each other; negative values stack downwards separately
    Overlay,   ///< Drawn over each other at full width
};

/// @brief Axis scale transform.
enum class ScaleType
{
    Linear,   ///< Standard linear scale (default)
    Log10,    ///< Base-10 logarithmic scale
    Log2,     ///< Base-2 logarithmic scale
    Sqrt,     ///< Square-root scale
};

/// @brief Which side of the axis line tick marks are drawn on.
enum class TickDirection : uint8_t
{
    Out,   ///< Outside the plot area (default)
    In,    ///< Inside the plot area
};

struct StyleSheet;

/// @brief Colours and sizes of ticks, labels and grid lines.
///
/// Colours with alpha 0 and sizes <= 0 follow the theme.  Sizes are in logical
/// pixels; on screen they are multiplied by the UI scale setting (exports keep
/// them as given).
struct AxisStyle
{
    Color tick_color  = {0.0f, 0.0f, 0.0f, 0.0f};   ///< tick label colour; alpha=0 → theme
    Color label_color = {0.0f, 0.0f, 0.0f, 0.0f};   ///< axis label colour; alpha=0 → theme
    Color grid_color  = {0.0f, 0.0f, 0.0f, 0.0f};   ///< alpha=0 → use theme grid_line color
    float tick_length = 5.0f;
    float label_size  = 15.0f;   ///< axis label font size (px); <= 0 → theme (15)
    float title_size  = 18.0f;   ///< axes title font size (px); <= 0 → theme (18)
    float grid_width  = 1.0f;
    float tick_size   = 0.0f;    ///< tick label font size (px); <= 0 → theme (13)
    bool  title_bold  = false;   ///< axes title in bold
};

/// @brief A closed axis range [min, max] in data coordinates.
struct AxisLimits
{
    double min = 0.0;
    double max = 1.0;
};

/// @brief Tick positions and their formatted labels.
struct TickResult
{
    std::vector<double>      positions;
    std::vector<std::string> labels;
    /// Offset / multiplier shared by all labels ("×10⁻⁶", "+1.7×10⁹"), drawn in
    /// the axis corner; value = label × 10^n + offset.  Empty for plain labels.
    std::string offset_label;
};

/// @brief Common base of 2D Axes and 3D Axes3D: owns series, title, grid and border state.
class AxesBase
{
   public:
    virtual ~AxesBase();

    /// @brief Fit axis limits to the data of all visible series.
    virtual void auto_fit() = 0;

    /// @brief Series plotted in these axes, in draw order.
    const std::vector<std::unique_ptr<Series>>& series() const { return series_; }
    std::vector<std::unique_ptr<Series>>&       series_mut() { return series_; }

    /// ID of these axes in the figure's document, kept across saves and
    /// between processes; unique among the figure's axes and series.  0 until
    /// the document gives them one (capturing the figure does).
    std::uint64_t node_id() const { return node_id_; }
    void          set_node_id(std::uint64_t id) { node_id_ = id; }

    // Unique in this process and never reused (unlike node_id(), which is 0
    // until the figure's document is first captured).  Not copied.
    std::uint64_t instance_id() const { return instance_id_; }

    /// Safely remove all series, notifying the renderer to defer GPU cleanup.
    /// Always prefer this over series_mut().clear().
    void clear_series();

    /// Add a series made elsewhere (a copy, a loaded file).  Unlike the
    /// factories (line(), scatter(), ...) it keeps the series' own colour and
    /// sizes.  Returns the series.
    Series& adopt_series(std::unique_ptr<Series> series);

    /// Remove a single series by index (0-based).  Returns false if out of range.
    bool remove_series(size_t index);

    /// Move a series from one index to another (reorder).  Returns false if out of range.
    bool move_series(size_t from, size_t to);

    /// Called by the framework to wire up deferred GPU cleanup.
    using SeriesRemovedCallback = std::function<void(const Series*)>;
    void set_series_removed_callback(SeriesRemovedCallback cb)
    {
        on_series_removed_ = std::move(cb);
    }
    bool has_series_removed_callback() const { return static_cast<bool>(on_series_removed_); }
    const SeriesRemovedCallback& series_removed_callback() const { return on_series_removed_; }

    /// Called by the framework (the renderer) to free what it keeps for these
    /// axes when they are destroyed.  Runs from ~AxesBase, while series() is
    /// still intact.
    using DestroyedCallback = std::function<void(const AxesBase*)>;
    void set_destroyed_callback(DestroyedCallback cb) { on_destroyed_ = std::move(cb); }
    const DestroyedCallback& destroyed_callback() const { return on_destroyed_; }

    // ── Event system integration ──
    void         set_event_system(EventSystem* es) { event_system_ = es; }
    EventSystem* event_system() const { return event_system_; }

    /// Assign the axes' layout cell.  When a colorbar is shown (see
    /// show_colorbar), a strip on the right of the cell is reserved for it and
    /// viewport() is the remaining plot area.  A positive
    /// @p outside_legend_width first reserves a strip of that width on the
    /// right of the cell for a LegendPosition::OutsideRight legend
    /// (see outside_legend_area()).
    virtual void set_viewport(const Rect& r, float outside_legend_width = 0.0f);
    const Rect&  viewport() const { return viewport_; }
    /// Internal: moves the plot area alone, for one drawing.
    void place_plot_area(const Rect& area) { viewport_ = area; }
    /// Strip reserved right of the plot area (and colorbar) for an outside
    /// legend; zero-sized when none is reserved.
    const Rect& outside_legend_area() const { return outside_legend_area_; }

    /// Where a window shows the legend of these axes, given to the copy that
    /// is exported so the file has it in the same place.
    struct ShownLegend
    {
        std::optional<LegendPosition> corner;      ///< Of an automatic (Best) legend
        float                         dx = 0.0f;   ///< How far the user dragged it, in pixels
        float                         dy = 0.0f;
    };
    const ShownLegend& shown_legend() const { return shown_legend_; }
    void               set_shown_legend(const ShownLegend& l) { shown_legend_ = l; }

    /// Screen scale of the axes text, tick marks and their padding (the UI
    /// scale setting).  Set by the layout together with the viewport; 1 for
    /// exports and headless layouts.
    float text_scale() const { return text_scale_; }
    void  set_text_scale(float s) { text_scale_ = (s > 0.0f && s < 16.0f) ? s : 1.0f; }

    /// @brief Axes title.
    const std::string& title() const { return title_; }
    void               title(const std::string& t) { title_ = t; }

    /// @brief Whether grid lines are drawn.
    bool grid_enabled() const { return grid_enabled_; }
    void grid(bool enabled) { grid_enabled_ = enabled; }

    bool border_enabled() const { return border_enabled_; }
    void show_border(bool enabled) { border_enabled_ = enabled; }

    /// @brief Whether the axes themselves are drawn: grid, border or 3D box, ticks,
    /// tick and axis labels, 3D axis arrows.  Off leaves the title, the series,
    /// the legend and the colorbar (matplotlib's axis("off")).
    bool axes_visible() const { return axes_visible_; }
    void show_axes(bool visible) { axes_visible_ = visible; }

    /// @brief Whether minor grid lines are drawn between the major ones (2D axes;
    /// only while the grid is on).  On by default.
    bool minor_grid_enabled() const { return minor_grid_enabled_; }
    void minor_grid(bool enabled) { minor_grid_enabled_ = enabled; }

    /// @brief Whether minor tick marks are drawn between the major ones (2D axes).
    bool minor_ticks_enabled() const { return minor_ticks_enabled_; }
    void minor_ticks(bool enabled) { minor_ticks_enabled_ = enabled; }

    /// @brief Hide the top and right axis lines (2D axes), keeping the bottom
    /// and left ones.  Has no effect while the border is hidden.
    bool despined() const { return despined_; }
    void despine(bool enabled = true) { despined_ = enabled; }

    /// @brief Side of the axis lines the tick marks point to (2D axes).
    TickDirection tick_direction() const { return tick_direction_; }
    void          tick_direction(TickDirection d) { tick_direction_ = d; }

    /// @brief Width of new line series (pixels).  Set by apply_style().
    float default_line_width() const { return default_line_width_; }
    /// @brief Marker size of new series (pixels).  Set by apply_style().
    float default_marker_size() const { return default_marker_size_; }
    /// @brief The same on a new line, which hides a part of its markers.
    float default_line_marker_size() const { return 1.4f * default_marker_size_; }
    /// @brief Set the line width and marker size of new series (values <= 0 or
    /// non-finite are ignored).  Existing series are not changed.
    void set_series_defaults(float line_width, float marker_size)
    {
        if (line_width > 0.0f && line_width < 1e4f)
            default_line_width_ = line_width;
        if (marker_size > 0.0f && marker_size < 1e4f)
            default_marker_size_ = marker_size;
    }

    /// @brief Apply the axes part of a plot style: grid, minor grid / ticks,
    /// spines, tick direction and length, font sizes, and the line width and
    /// marker size of new series.  Existing series that still have the previous
    /// default width / marker size take the new one; explicitly set ones keep theirs.
    void apply_style(const StyleSheet& style);

    /// Colorbar visibility.  Drawn (and given layout space) when the axes holds a
    /// colormapped ScatterSeries or SurfaceSeries.
    bool colorbar_visible() const { return colorbar_visible_; }
    void show_colorbar(bool visible) { colorbar_visible_ = visible; }

    /// Text along the colorbar (what its values are, e.g. "Temperature (K)").
    /// Empty: no label.  Shown when the colorbar is.
    const std::string& colorbar_label() const { return colorbar_label_; }
    void               set_colorbar_label(const std::string& label) { colorbar_label_ = label; }

    /// @brief Mutable tick/label/grid style.
    AxisStyle&       axis_style() { return axis_style_; }
    const AxisStyle& axis_style() const { return axis_style_; }

    // Deprecated aliases — prefer grid(bool) and show_border(bool)
    void               set_grid_enabled(bool e) { grid_enabled_ = e; }
    void               set_border_enabled(bool e) { border_enabled_ = e; }
    const std::string& get_title() const { return title_; }

   protected:
    std::vector<std::unique_ptr<Series>> series_;
    std::uint64_t                        node_id_ = 0;
    std::string                          title_;
    std::string                          colorbar_label_;
    bool                                 grid_enabled_        = true;
    bool                                 border_enabled_      = true;
    bool                                 axes_visible_        = true;
    bool                                 colorbar_visible_    = false;
    bool                                 minor_grid_enabled_  = true;
    bool                                 minor_ticks_enabled_ = false;
    bool                                 despined_            = false;
    TickDirection                        tick_direction_      = TickDirection::Out;
    float                                default_line_width_  = 2.0f;
    float                                default_marker_size_ = 6.0f;
    AxisStyle                            axis_style_;
    Rect                                 viewport_;
    Rect                                 outside_legend_area_{0.0f, 0.0f, 0.0f, 0.0f};
    ShownLegend                          shown_legend_;
    float                                text_scale_ = 1.0f;
    SeriesRemovedCallback                on_series_removed_;
    DestroyedCallback                    on_destroyed_;
    EventSystem*                         event_system_ = nullptr;
    // Process-unique, never reused, not copied: see instance_id().
    static std::uint64_t next_instance_id();
    std::uint64_t        instance_id_ = next_instance_id();
    // Registers these axes in the process-wide live table (src/core/live_objects.hpp)
    // while they live: see detail::LiveAxes.
    detail::LiveAxes live_{this, instance_id_};
};

/// @brief A 2D coordinate system that owns line, scatter, statistical and shape series.
///
/// Series factory methods return a reference to the new series for fluent styling:
/// @code
/// auto& ax = fig.subplot(1, 1, 1);
/// ax.plot(x, y, "r--o").label("measured");
/// ax.xlabel("time (s)");
/// @endcode
class Axes : public AxesBase
{
   public:
    Axes() = default;
    ~Axes() override;
    Axes(const Axes&)            = delete;
    Axes& operator=(const Axes&) = delete;

    // Series creation — returns reference for fluent API
    /// @brief Add a line series from x/y data.
    LineSeries& line(std::span<const float> x, std::span<const float> y);
    /// @brief Add an empty line series (fill it later with set_x/set_y/append).
    LineSeries& line();

    /// @brief Add a scatter series from x/y data.
    ScatterSeries& scatter(std::span<const float> x, std::span<const float> y);
    /// @brief Add an empty scatter series.
    ScatterSeries& scatter();

    /// MATLAB-style plot: plot(x, y, "r--o") creates a line series with the
    /// given format string applied. See parse_format_string() in plot_style.hpp.
    LineSeries& plot(std::span<const float> x,
                     std::span<const float> y,
                     std::string_view       fmt = "-");
    LineSeries& plot(std::span<const float> x, std::span<const float> y, const PlotStyle& style);

    /// Double-precision overloads of line(), scatter() and plot().  Use them for
    /// data that float cannot hold precisely, such as Unix timestamps
    /// (~1.7e9 s) or 1e7 + small variations: the series stores float offsets
    /// from a double origin (see LineSeries::set_x(std::span<const double>)),
    /// and the plot, axis limits, ticks and readouts show the true values.
    /// (Templates only so that existing calls such as line({}, {}) still pick
    /// the float overloads.)
    template <typename = void>
    LineSeries& line(std::span<const double> x, std::span<const double> y)
    {
        return line_f64(x, y);
    }
    template <typename = void>
    ScatterSeries& scatter(std::span<const double> x, std::span<const double> y)
    {
        return scatter_f64(x, y);
    }
    template <typename = void>
    LineSeries& plot(std::span<const double> x,
                     std::span<const double> y,
                     std::string_view        fmt = "-")
    {
        auto& ref = line_f64(x, y);
        ref.format(fmt);
        return ref;
    }
    template <typename = void>
    LineSeries& plot(std::span<const double> x, std::span<const double> y, const PlotStyle& style)
    {
        auto& ref = line_f64(x, y);
        ref.plot_style(style);
        return ref;
    }

    /// The same for bar(), band() and stem(): a time stamp keeps its seconds.
    template <typename = void>
    BarSeries& bar(std::span<const double> positions, std::span<const double> heights)
    {
        return bar_f64(positions, heights);
    }
    template <typename = void>
    BandSeries& band(std::span<const double> x,
                     std::span<const double> lower,
                     std::span<const double> upper)
    {
        return band_f64(x, lower, upper);
    }
    template <typename = void>
    StemSeries& stem(std::span<const double> x, std::span<const double> y)
    {
        return stem_f64(x, y);
    }

    /// Step plot, like matplotlib's step(): a line with the given format whose
    /// value changes in steps at each x.  `where` picks where the step sits
    /// (StepsPre, the matplotlib default, StepsMid or StepsPost).
    LineSeries& step(std::span<const float> x,
                     std::span<const float> y,
                     std::string_view       fmt   = "-",
                     DrawStyle              where = DrawStyle::StepsPre);

    /// Stairs, like matplotlib's stairs(): values[i] holds from edges[i] to
    /// edges[i + 1], so `edges` has one entry more than `values` (otherwise
    /// the series is empty).  A post-step line through the edges.
    LineSeries& stairs(std::span<const float> values,
                       std::span<const float> edges,
                       std::string_view       fmt = "-");

    /// Horizontal / vertical reference lines (e.g. y=0, x=0). Span uses sentinel
    /// coordinates so auto_fit ignores them.
    LineSeries& hline(double y, std::string_view fmt = "-");
    LineSeries& vline(double x, std::string_view fmt = "-");

    /// Sample y = f(x) over [xmin, xmax] with n evenly spaced points.
    LineSeries& fplot(std::function<double(double)> func,
                      double                        xmin,
                      double                        xmax,
                      int                           n   = 200,
                      std::string_view              fmt = "-");

    /// Chunked line series — for large datasets and streaming (ROS2, PX4, etc.)
    ChunkedLineSeries& chunked_line();

    // Statistical plot series creation
    /// @brief Add an empty box-plot series.
    BoxPlotSeries& box_plot();
    /// @brief Add an empty violin series.
    ViolinSeries& violin();
    /// @brief Add a histogram of @p values with @p bins bins.
    HistogramSeries& histogram(std::span<const float> values, int bins = 30);
    /// @brief Add a bar chart with bars at @p positions.
    BarSeries& bar(std::span<const float> positions, std::span<const float> heights);
    /// @brief Add a bar chart of named categories: bar i sits at x = i and the
    /// x axis shows one tick per category, labelled with its name.
    BarSeries& bar(const std::vector<std::string>& categories, std::span<const float> heights);
    /// @brief Add a filled band between @p lower and @p upper (e.g. a confidence interval).
    BandSeries& band(std::span<const float> x,
                     std::span<const float> lower,
                     std::span<const float> upper);
    /// @brief Add a stem plot.
    StemSeries& stem(std::span<const float> x, std::span<const float> y);

    /// @brief Add a strip of coloured bands, one for each time a state held: @p states
    /// has the state from each x on, "" for none.  See <spectra/series_states.hpp>.
    StateSeries& states(std::span<const double> x, std::span<const std::string> states);
    /// @brief Add an empty state series, for StateSeries::append_state() or set_data().
    StateSeries& states();

    /// Shape annotation series (rectangles, circles, arrows, polygons, etc.)
    ShapeSeries& shapes();

    // Grid-valued series (configure them through <spectra/series_image.hpp>).
    // The axes fit tightly to their extent, and AxesBase::show_colorbar(true)
    // adds a colorbar for their colormap.
    /// @brief Show a scalar grid (row-major, @p cols x @p rows) as a colormapped
    /// image; row 0 is drawn at the top, cell (c, r) is centred on x = c.
    ImageSeries& imshow(std::span<const float> values, size_t cols, size_t rows);
    /// @brief Heatmap: imshow() with each cell's value printed in it.  Non-empty
    /// @p col_names / @p row_names label the columns / rows on the axes.
    ImageSeries& heatmap(std::span<const float>   values,
                         size_t                   cols,
                         size_t                   rows,
                         std::vector<std::string> col_names = {},
                         std::vector<std::string> row_names = {});
    /// @brief Contour lines of z (row-major, row 0 at the bottom, node (c, r)
    /// at x = c, y = r) at about @p levels nice levels.
    ContourSeries& contour(std::span<const float> z, size_t cols, size_t rows, int levels = 8);
    /// @brief Filled contours of z (same layout as contour()): bands between
    /// about @p levels nice levels covering the data range.
    ImageSeries& contourf(std::span<const float> z, size_t cols, size_t rows, int levels = 8);

    // Text annotations (drawn on top of the series, clipped to the plot area)
    /// @brief Place @p text with its anchor at data coordinates (x, y).
    /// Defaults: left-aligned, text sitting just above the anchor, theme text colour.
    TextAnnotation& text(double x, double y, std::string_view text);
    /// @brief Place @p text centred at (text_x, text_y) with an arrow pointing to (x, y).
    TextAnnotation& annotate(std::string_view text,
                             double           x,
                             double           y,
                             double           text_x,
                             double           text_y);
    /// @brief Annotations in draw order. They do not take part in auto_fit().
    const std::vector<std::unique_ptr<TextAnnotation>>& annotations() const { return annotations_; }
    /// @brief Remove all annotations (invalidates references returned by text()/annotate()).
    void clear_annotations() { annotations_.clear(); }

    /// @brief Named ranges of x (events), drawn as bands behind the data. They do not take
    /// part in auto_fit(). A twinx() twin shows those of its host.
    const std::vector<MarkedRange>& marked_ranges() const { return marked_ranges_; }
    /// @brief Replace them all. Ranges without a finite start and end are left out; an end
    /// before its start is swapped with it.
    void marked_ranges(std::vector<MarkedRange> ranges);

    // The 3D plot that this one shows flat, to go back to; null for any other plot
    // (src/core/flat_view.hpp).
    const std::shared_ptr<const detail::FlatView>& flat_view() const { return flat_view_; }
    void flat_view(std::shared_ptr<const detail::FlatView> view) { flat_view_ = std::move(view); }

    // Axis configuration
    /// @brief Set fixed x-axis limits (disables x autoscale).
    void xlim(double min, double max);
    /// @brief Set fixed y-axis limits (disables y autoscale).
    void ylim(double min, double max);
    /// @brief Remove the fixed x limits and return to autoscale.
    void clear_xlim();
    /// @brief Remove the fixed y limits and return to autoscale.
    void clear_ylim();
    /// @brief The fixed x limits (xlim(), or frozen by AutoscaleMode::Manual),
    /// or nothing while x is autoscaled.
    std::optional<AxisLimits> explicit_xlim() const { return xlim_; }
    /// @brief The fixed y limits, or nothing while y is autoscaled.
    std::optional<AxisLimits> explicit_ylim() const { return ylim_; }
    /// @brief Keep the automatic y range fitted to the samples inside the x range
    /// instead of to all of them.
    ///
    /// The y range then follows every change of the x range and of the data; with
    /// no sample inside the x range it covers all of them.  Turning it on drops
    /// fixed y limits, and ylim() turns it off again.  Axes that share y
    /// (sharey()) switch together and show the range that fits them all.
    void keep_y_fitted(bool enabled);
    bool keep_y_fitted() const { return keep_y_fitted_; }
    /// @brief Whether the range of keep_y_fitted() runs from high to low.  Turning
    /// that on keeps the direction the y axis has.
    void fitted_y_reversed(bool reversed) { fitted_y_reversed_ = reversed; }
    bool fitted_y_reversed() const { return fitted_y_reversed_; }
    /// The range a window shows instead while the view is moving, so that y does
    /// not jump during a drag (maintained by InputHandler; not saved).
    void hold_fitted_y(std::optional<AxisLimits> y) { held_fitted_y_ = y; }
    /// @brief Set the axes title.
    void title(const std::string& t);
    /// @brief Set the x-axis label.
    void xlabel(const std::string& lbl);
    /// @brief Set the y-axis label.
    void ylabel(const std::string& lbl);
    /// @brief Show or hide grid lines.
    void grid(bool enabled);
    /// @brief Show or hide the axes border.
    void show_border(bool enabled);
    /// @brief Choose how auto_fit() computes limits.
    void autoscale_mode(AutoscaleMode mode);
    /// @brief Show only the most recent @p seconds of x data and follow new data (streaming).
    ///
    /// Axes that share x (sharex(), a twinx() twin) show one window: it is set,
    /// paused and resumed on all of them and ends at the newest sample of any.
    void presented_buffer(float seconds);
    /// @brief Pin the right edge of the presented buffer window.
    void set_presented_buffer_right_edge(double x);
    /// @brief Unpin it: the window ends at the newest sample again.
    void clear_presented_buffer_right_edge();

    /// Axis scale type (linear, log10, log2, sqrt).  A twinx() twin shares
    /// its host's x axis: the host's x scale is the twin's too.
    void xscale(ScaleType s)
    {
        xscale_ = s;
        if (twin_)
            twin_->xscale_ = s;
    }
    ScaleType xscale() const { return xscale_; }
    void      yscale(ScaleType s) { yscale_ = s; }
    ScaleType yscale() const { return yscale_; }

    /// How bar series of the same orientation share a position (default
    /// BarMode::Grouped).  Grouped places the series that have bars at the
    /// same positions side by side within the widest bar width; series whose
    /// positions no other series uses keep their full width.  Stacked stacks
    /// the values of every visible bar series, starting from the first
    /// series' baseline; positive and negative values stack separately.
    void    bar_mode(BarMode mode) { bar_mode_ = mode; }
    BarMode bar_mode() const { return bar_mode_; }
    /// Apply bar_mode() to the bar series' layout (offset, width, per-bar
    /// base).  Cheap when nothing changed; limits and the renderers call it.
    void sync_bar_layout() const;

    /// Date-time axis: the values are Unix epoch seconds (UTC, e.g. from the
    /// double-precision plot()/line() overloads) and the ticks fall on calendar
    /// steps (seconds .. years) labelled as times and dates ("14:30", "Mar 05",
    /// "2024"), with the date or year context in the axis corner.  The clock is
    /// that of the figure's time zone (Figure::time_zone()).  Only applies
    /// while the axis scale is ScaleType::Linear.
    void xaxis_datetime(bool enabled)
    {
        x_datetime_ = enabled;
        if (twin_)
            twin_->x_datetime_ = enabled;
    }
    bool xaxis_datetime() const { return x_datetime_; }
    void yaxis_datetime(bool enabled) { y_datetime_ = enabled; }
    bool yaxis_datetime() const { return y_datetime_; }

    /// What the hover tooltip and data tips call the x and y values ("X" and
    /// "Y" when empty), and whether they show the slope dy/dx.  A spectrum
    /// says "f [Hz]" / "PSD [dB]" and has no slope: dB per Hz means nothing.
    struct Readout
    {
        std::string x_name;
        std::string y_name;
        bool        slope = true;
    };
    void           readout(Readout r) { readout_ = std::move(r); }
    const Readout& readout() const { return readout_; }

    /// @internal The zone whose clock the date-time axes show: nullptr for the
    /// times as they are in the data.  Figure::time_zone() sets it; it lives forever.
    void date_zone(const TimeZone* zone)
    {
        date_zone_ = zone;
        if (twin_)
            twin_->date_zone_ = zone;
    }
    const TimeZone* date_zone() const { return date_zone_; }

    /// Unix time (seconds) that x = 0 stands for while the axis shows a time
    /// span as "seconds from start" instead of dates; 0 when the x values are
    /// not shifted.  Bookkeeping only (ticks and limits do not read it): the
    /// "X axis as date/time" toggle uses it to move between the two views.
    void   xaxis_time_origin(double unix_seconds) { x_time_origin_ = unix_seconds; }
    double xaxis_time_origin() const { return x_time_origin_; }

    /// Fixed ticks (matplotlib's xticks / yticks): marks only at `positions`
    /// inside the axis limits, labelled with `labels` (same length) or, when
    /// `labels` is empty, with the formatted values.  An empty `positions`
    /// hides the ticks and their labels.  Overrides the automatic, category
    /// and date-time ticks until cleared.
    void xticks(std::vector<double> positions, std::vector<std::string> labels = {});
    void yticks(std::vector<double> positions, std::vector<std::string> labels = {});
    /// Back to automatic ticks.
    void clear_xticks() { manual_xticks_.reset(); }
    void clear_yticks() { manual_yticks_.reset(); }
    /// The fixed ticks as given (labels empty when formatted), or nullptr.
    const TickResult* manual_xticks() const { return manual_xticks_ ? &*manual_xticks_ : nullptr; }
    const TickResult* manual_yticks() const { return manual_yticks_ ? &*manual_yticks_ : nullptr; }

    // Twin axes (matplotlib's twinx)
    /// @brief A second y axis on the right of this axes, sharing its x axis.
    /// The twin is drawn in the same plot area: its series use its own y
    /// limits, ticks, scale and label (shown on the right), while x limits,
    /// pan and zoom follow this axes.  Its series join this axes' legend and
    /// continue its colour cycle.  Created on the first call; later calls
    /// return the same twin.  Calling it on a twin returns that twin.
    Axes& twinx();
    /// Lays out the plot area and, with a twin, keeps room on the right for
    /// the twin's tick labels and label; the twin gets the same plot area.
    void set_viewport(const Rect& r, float outside_legend_width = 0.0f) override;
    /// @brief The twin made by twinx(), or nullptr.
    Axes* twin() const { return twin_.get(); }
    /// @brief For a twin: the axes it belongs to; nullptr otherwise.
    Axes* twin_host() const { return twin_host_; }
    bool  is_twin() const { return twin_host_ != nullptr; }
    /// @brief Delete the twin and its series.
    void remove_twin();
    /// @brief Detach the twin and hand it over (nullptr without one): the axes
    /// no longer draws or lays out a right y axis.  The twin keeps its series,
    /// limits and label, so restore_twin() can put it back as it was (undo).
    std::unique_ptr<Axes> release_twin();
    /// @brief Put back a twin that release_twin() took from this axes.  False
    /// (and @p twin left as it is) when this axes has a twin already or
    /// @p twin was not this axes' twin.
    bool restore_twin(std::unique_ptr<Axes>& twin);
    /// @brief Take this axes' current y limits as already carried over to the
    /// twin, so the next sync_twin_y() leaves the twin alone.  For code that
    /// sets both y ranges itself (undo of a view change).
    void mark_twin_y_synced() { twin_seen_ylim_ = y_limits(); }
    /// @brief Carry a change of this axes' y view over to its twin, so pan and
    /// zoom move both y axes together.  Called once per frame by the renderer:
    /// when this axes' explicit y limits changed since the last call, the
    /// twin's y range is scaled and shifted by the same fractions of its
    /// height.  Autoscaled limits (no explicit ylim) are only recorded.
    void sync_twin_y();

    // Shared axes (matplotlib's sharex / sharey)
    /// @brief Share the x axis with @p other.  All axes of a share group show the
    /// same x limits: setting them on one (xlim(), pan, zoom) sets them on all,
    /// auto_fit() resets all, and autoscaling fits the data of the whole group.
    /// Explicit limits already set on members are merged (their union) on joining.
    void sharex(Axes& other);
    /// @brief Share the y axis with @p other (see sharex()).
    void sharey(Axes& other);
    /// @brief Leave the x share group; the current limits stay.
    void unshare_x();
    /// @brief Leave the y share group; the current limits stay.
    void unshare_y();
    /// @brief True when this axes shares its x / y axis with at least one other axes.
    bool x_shared() const;
    bool y_shared() const;
    /// @brief The other axes this one shares its x / y axis with.
    std::vector<Axes*> shared_x_axes() const;
    std::vector<Axes*> shared_y_axes() const;

    /// @brief Whether the x / y tick labels are drawn.  The figure layout hides
    /// them on the inner axes of a shared column / row, so only the outer axes
    /// (bottom row for x, left column for y) carry them.
    bool x_tick_labels_visible() const { return x_tick_labels_visible_ && !x_tick_labels_inner_; }
    bool y_tick_labels_visible() const { return y_tick_labels_visible_ && !y_tick_labels_inner_; }
    void set_tick_labels_visible(bool x, bool y)
    {
        x_tick_labels_visible_ = x;
        y_tick_labels_visible_ = y;
    }
    /// @brief As set_tick_labels_visible() left them, whatever the figure layout hides.
    bool x_tick_labels_enabled() const { return x_tick_labels_visible_; }
    bool y_tick_labels_enabled() const { return y_tick_labels_visible_; }
    /// @brief Called by the figure layout: an axes next to this one has its x / y labels.
    void set_tick_labels_inner(bool x, bool y)
    {
        x_tick_labels_inner_ = x;
        y_tick_labels_inner_ = y;
    }

    // Accessors
    /// @brief Current x-axis limits (explicit or auto-fitted).
    AxisLimits x_limits() const;
    /// @brief Current y-axis limits (explicit or auto-fitted).
    AxisLimits         y_limits() const;
    const std::string& title() const { return title_; }
    const std::string& xlabel() const { return xlabel_; }
    const std::string& ylabel() const { return ylabel_; }
    bool               grid_enabled() const { return grid_enabled_; }
    bool               border_enabled() const { return border_enabled_; }
    AutoscaleMode      autoscale_mode() const { return autoscale_mode_; }
    bool has_presented_buffer() const { return presented_buffer_seconds_.has_value(); }
    bool is_presented_buffer_following() const
    {
        return presented_buffer_following_ && presented_buffer_seconds_.has_value();
    }
    float presented_buffer_seconds() const { return presented_buffer_seconds_.value_or(0.0f); }
    /// Right edge the live window follows: the pinned right edge when one is
    /// set, else the latest x sample of the axes that share x.  nullopt without a presented buffer
    /// or data.
    std::optional<double> presented_buffer_head() const;
    /// The pinned right edge (set_presented_buffer_right_edge()), if any.
    std::optional<double> presented_buffer_right_edge() const
    {
        return presented_buffer_right_edge_;
    }

    /// How far the newest sample of the axes that share x lies before the pinned
    /// right edge: a source that sends no more.  0 without a pinned edge or data.
    double presented_buffer_silence() const;

    /// Re-enable live X-follow without clearing any manual Y override.
    /// No-op if no presented_buffer has been configured.
    void resume_follow();

    // Deprecated aliases
    const std::string& get_title() const { return title_; }
    const std::string& get_xlabel() const { return xlabel_; }
    const std::string& get_ylabel() const { return ylabel_; }
    AutoscaleMode      get_autoscale_mode() const { return autoscale_mode_; }

    // Tick computation
    /// @brief Compute x tick positions and labels for the current limits.
    TickResult compute_x_ticks() const;
    /// @brief Compute y tick positions and labels for the current limits.
    TickResult compute_y_ticks() const;

    /// @brief Fit axis limits to the data of all visible series.
    void auto_fit() override;
    /// @brief Limits auto_fit() would give for the current data and autoscale
    /// mode; the view is not changed.  Hidden series are not fitted (unless
    /// every series is hidden).
    void fitted_limits(AxisLimits& x, AxisLimits& y) const
    {
        x = auto_limits(true);
        y = auto_limits(false);
    }
    /// @brief Limits that fit the samples of the visible series inside @p x to the
    /// height, with the room fitted_limits() leaves; the part of it for strips of
    /// states only with @p strip_room.  False, and @p y as it was, without such a
    /// sample.
    bool fitted_y_limits(const AxisLimits& x, AxisLimits& y, bool strip_room = true) const;

    // ── Continuous topic-driven auto-zoom ──
    //
    /// When enabled (typically by the Topics drag-drop / subscribe path), the
    /// session runtime calls topic_auto_zoom_tick() each frame after thread-safe
    /// series have been committed.  The tick re-runs auto_fit() so the view
    /// keeps following the live data extent.  If the user pans or zooms (which
    /// mutates xlim_/ylim_ to values that differ from the last auto-fit result),
    /// auto-zoom is automatically disabled so the user's view is preserved.
    void set_topic_auto_zoom(bool enabled);
    bool topic_auto_zoom() const { return topic_auto_zoom_; }
    void topic_auto_zoom_tick();

    /// Layout hold (internal; maintained by layout_figure()).  While the view
    /// is in motion (limits changing quickly), the room reserved for tick
    /// labels and offset labels never shrinks, so the plot area keeps its size
    /// instead of twitching by a pixel or two as labels scroll.  The hold is
    /// released once the view has been at rest for a moment.
    struct LayoutHold
    {
        bool                                  have_limits = false;
        double                                x0 = 0.0, x1 = 0.0, y0 = 0.0, y1 = 0.0;
        bool                                  have_change = false;
        std::chrono::steady_clock::time_point last_change{};
        bool                                  moving = false;
        // Held measurements (only meaningful while moving).
        float y_tick_w     = 0.0f;    // widest y tick label
        float x_overhang   = 0.0f;    // half the widest x tick label
        bool  x_offset_row = false;   // row for the x tick offset label
        bool  y_offset_row = false;   // row for the y tick offset label
        // What the hold was measured for; a change resets it.
        float text_scale = 0.0f;
        float cell_w     = 0.0f;
        float cell_h     = 0.0f;

        void release()
        {
            moving       = false;
            have_change  = false;
            y_tick_w     = 0.0f;
            x_overhang   = 0.0f;
            x_offset_row = false;
            y_offset_row = false;
        }
    };
    LayoutHold& layout_hold() const { return layout_hold_; }

    /// @brief How much a legend in each inside corner covers, as last counted
    /// by legend_layout.hpp for the view and data that `inputs` stands for.
    /// [0]: for the choice of the corner, the rest: whether it fits inside at
    /// all, newest first.  One layout asks that for several cells: the
    /// provisional one, the final one, and that one beside a column's strip.
    struct LegendScores
    {
        std::uint64_t              inputs = 0;
        std::array<std::size_t, 4> corner{};
    };
    std::array<LegendScores, 7>& legend_scores() const { return legend_scores_; }

   private:
    mutable LayoutHold                  layout_hold_;
    mutable std::array<LegendScores, 7> legend_scores_;

    LineSeries&    line_f64(std::span<const double> x, std::span<const double> y);
    ScatterSeries& scatter_f64(std::span<const double> x, std::span<const double> y);
    BarSeries&     bar_f64(std::span<const double> positions, std::span<const double> heights);
    BandSeries&    band_f64(std::span<const double> x,
                            std::span<const double> lower,
                            std::span<const double> upper);
    StemSeries&    stem_f64(std::span<const double> x, std::span<const double> y);

    // Internal helper: construct T(args...), assign default cycle color, push to series_
    template <typename T, typename... Args>
    T& add_series(Args&&... args);

    // Limits before log-axis clamping (see x_limits()).
    AxisLimits x_limits_unclamped() const;
    AxisLimits y_limits_unclamped() const;

    // Data extent of all autoscaled series, cached between limit queries:
    // x_limits()/y_limits() run many times per frame and a full scan of a
    // million-point series costs tens of milliseconds.  Keyed on each series'
    // identity, change_generation() and autoscale exclusion.
    struct DataExtentCache
    {
        std::vector<std::uint64_t> key;
        double                     x[3]   = {0.0, 0.0, 0.0};   // min, max, min_pos
        double                     y[3]   = {0.0, 0.0, 0.0};
        double                     sx[3]  = {0.0, 0.0, 0.0};   // sticky (grid, bar baseline) extent
        double                     sy[3]  = {0.0, 0.0, 0.0};
        bool                       valid  = false;
        bool                       states = false;   // has a StateSeries
    };
    const DataExtentCache& data_extent_cached() const;   // caller holds extent_mutex_
    // Union of the cached data extents of every member of a share group, x
    // (x_axis) or y: ext/sticky are [min, max, min_pos] as in DataExtentCache.
    // Locks each member's extent_mutex_ in turn; the caller holds none.
    static void group_extent(AxesShareGroup& g, bool x_axis, double (&ext)[3], double (&sticky)[3]);
    // Autoscaled limits of one axis from the (group) data extents and the
    // autoscale mode.
    AxisLimits auto_limits(bool x_axis) const;

    // The ticks of one axis, as last made.  A frame asks for them many times,
    // from the layout to the labels.
    struct TickCache
    {
        std::vector<std::uint64_t> content;   // series: bars and boxes place ticks
        AxisLimits                 limits{};
        double                     axis_px  = 0.0;
        ScaleType                  scale    = ScaleType::Linear;
        bool                       datetime = false;
        const TimeZone*            zone     = nullptr;
        int                        style    = 0;   // of the labels: tick_label_style()
        bool                       valid    = false;
        TickResult                 ticks;
        std::vector<std::uint64_t> whole;   // samples known to be whole numbers
    };
    TickResult ticks_of(bool x_axis) const;

    // presented_buffer(): latest x of the data, and the y extent of the samples
    // inside the last window asked for.  Cached like DataExtentCache.
    struct LiveWindowCache
    {
        std::vector<std::uint64_t> key;
        bool                       valid        = false;
        bool                       has_latest_x = false;   // latest_x was computed ...
        std::optional<double>      latest_x;               // ... (empty: no data)
        bool                       has_window = false;     // y was computed for ...
        double                     window_min = 0.0;       // ... this window
        double                     window_max = 0.0;
        bool                       y_found    = false;             // samples inside the window
        double                     y[3]       = {0.0, 0.0, 0.0};   // min, max, min_pos
        bool                       has_fit    = false;   // fitted_y_limits() was asked for ...
        AxisLimits                 fit_x{};              // ... this x range
        AutoscaleMode              fit_mode  = AutoscaleMode::Padded;
        ScaleType                  fit_scale = ScaleType::Linear;
        bool                       fit_found = false;
        AxisLimits                 fit{};
    };
    void                  refresh_live_cache() const;   // caller holds extent_mutex_
    std::optional<double> latest_data_x() const;
    std::optional<double> latest_shared_x() const;   // of the axes that share x
    // Y extent [min, max, min_pos] of the samples in the window; false if none.
    bool windowed_y(double window_min, double window_max, double (&y)[3]) const;

    mutable std::mutex      extent_mutex_;
    mutable DataExtentCache extent_cache_;
    mutable LiveWindowCache live_cache_;
    mutable std::mutex      tick_mutex_;
    mutable TickCache       tick_cache_[2];   // x, y

    std::optional<AxisLimits> xlim_;
    std::optional<AxisLimits> ylim_;
    // keep_y_fitted(): only while ylim_ is empty.
    bool                      keep_y_fitted_     = false;
    bool                      fitted_y_reversed_ = false;
    std::optional<AxisLimits> held_fitted_y_;
    AxisLimits                kept_y_fit() const;

    std::vector<std::unique_ptr<TextAnnotation>> annotations_;
    std::vector<MarkedRange>                     marked_ranges_;
    std::shared_ptr<const detail::FlatView>      flat_view_;

    std::string               xlabel_;
    std::string               ylabel_;
    ScaleType                 xscale_        = ScaleType::Linear;
    ScaleType                 yscale_        = ScaleType::Linear;
    bool                      x_datetime_    = false;
    double                    x_time_origin_ = 0.0;   // see xaxis_time_origin()
    bool                      y_datetime_    = false;
    const TimeZone*           date_zone_     = nullptr;
    Readout                   readout_;
    std::optional<TickResult> manual_xticks_;
    std::optional<TickResult> manual_yticks_;
    AutoscaleMode             autoscale_mode_ = AutoscaleMode::Padded;
    std::optional<float>      presented_buffer_seconds_;
    bool                      presented_buffer_following_ = false;
    std::optional<double>     presented_buffer_right_edge_;

    // Bar layout: the mode and the inputs of the last sync_bar_layout().
    BarMode                            bar_mode_ = BarMode::Grouped;
    mutable std::mutex                 bar_layout_mutex_;
    mutable std::vector<std::uint64_t> bar_layout_key_;
    // twinx(): the owned twin, or for a twin the axes that owns it.
    std::unique_ptr<Axes> twin_;
    Axes*                 twin_host_ = nullptr;
    // sync_twin_y(): the y limits seen at the previous call.
    std::optional<AxisLimits> twin_seen_ylim_;
    // Share groups (sharex()/sharey()); null when not shared.
    std::shared_ptr<AxesShareGroup> share_x_;
    std::shared_ptr<AxesShareGroup> share_y_;
    bool                            x_tick_labels_visible_ = true;
    bool                            y_tick_labels_visible_ = true;
    bool                            x_tick_labels_inner_   = false;
    bool                            y_tick_labels_inner_   = false;

    // Topic-driven continuous auto-zoom state (see set_topic_auto_zoom).
    bool                      topic_auto_zoom_ = false;
    std::optional<AxisLimits> last_auto_xlim_;
    std::optional<AxisLimits> last_auto_ylim_;
};

}   // namespace spectra
