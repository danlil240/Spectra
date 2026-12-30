#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

// ─── Uncertainty Band Series ───────────────────────────────────────────────
// A filled envelope between aligned lower and upper samples. This is the
// native primitive behind confidence intervals, forecast ranges, and error
// bands; callers do not need to construct or triangulate polygons manually.

class BandSeries : public Series
{
   public:
    BandSeries() = default;
    BandSeries(std::span<const float> x,
               std::span<const float> lower,
               std::span<const float> upper);

    BandSeries& set_data(std::span<const float> x,
                         std::span<const float> lower,
                         std::span<const float> upper);
    /// From doubles: a large x such as a time stamp is stored relative to an origin in
    /// x_offset() (y_offset() for the bounds), as LineSeries::set_x() does.
    template <typename = void>
    BandSeries& set_data(std::span<const double> x,
                         std::span<const double> lower,
                         std::span<const double> upper)
    {
        set_data_f64(x, lower, upper);
        return *this;
    }

    std::span<const float> x_values() const { return x_; }
    std::span<const float> lower_values() const { return lower_; }
    std::span<const float> upper_values() const { return upper_; }
    size_t                 sample_count() const { return x_.size(); }

    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }

    std::span<const float> fill_verts() const { return fill_verts_; }
    size_t                 fill_vertex_count() const { return fill_verts_.size() / 3; }

    BandSeries& fill_opacity(float value)
    {
        fill_opacity_ = std::clamp(value, 0.0f, 1.0f);
        dirty_.restyle();
        return *this;
    }
    float fill_opacity() const { return fill_opacity_; }

    BandSeries& edge_width(float value)
    {
        edge_width_ = std::max(value, 0.0f);
        dirty_.restyle();
        return *this;
    }
    float edge_width() const { return edge_width_; }

    BandSeries& show_edges(bool value)
    {
        show_edges_ = value;
        dirty_.restyle();
        return *this;
    }
    bool show_edges() const { return show_edges_; }

    using Series::color;
    using Series::label;
    using Series::opacity;
    BandSeries& label(const std::string& value)
    {
        Series::label(value);
        return *this;
    }
    BandSeries& color(const Color& value)
    {
        Series::color(value);
        return *this;
    }
    BandSeries& opacity(float value)
    {
        Series::opacity(value);
        return *this;
    }

    void rebuild_geometry();

   private:
    void set_data_f64(std::span<const double> x,
                      std::span<const double> lower,
                      std::span<const double> upper);

    std::vector<float> x_;
    std::vector<float> lower_;
    std::vector<float> upper_;
    std::vector<float> line_x_;
    std::vector<float> line_y_;
    std::vector<float> fill_verts_;
    float              fill_opacity_ = 0.25f;
    float              edge_width_   = 1.0f;
    bool               show_edges_   = true;
};

// ─── Stat fill style ────────────────────────────────────────────────────────
// Fill and outline style shared by bars, histograms, box plots and violins:
// a flat fill in the series colour at `fill_alpha` with a thin outline.  An
// unset `edge_color` draws the outline in a shade of the fill picked for
// contrast with the plot background (darker on light themes, lighter on dark
// ones).

inline constexpr float STAT_DEFAULT_FILL_ALPHA = 0.88f;
inline constexpr float STAT_DEFAULT_EDGE_WIDTH = 1.0f;

struct StatFillStyle
{
    float                fill_alpha = STAT_DEFAULT_FILL_ALPHA;   // 0..1, times the series alpha
    float                edge_width = STAT_DEFAULT_EDGE_WIDTH;   // pixels, 0 hides the outline
    std::optional<Color> edge_color;                             // unset: theme-aware shade

    static float sanitize_alpha(float a)
    {
        return std::isfinite(a) ? std::clamp(a, 0.0f, 1.0f) : 1.0f;
    }
    static float sanitize_width(float w) { return std::isfinite(w) ? std::max(w, 0.0f) : 0.0f; }
};

// ─── Box Plot Series ────────────────────────────────────────────────────────
// Renders one or more box-and-whisker plots.
// Each box is defined by a dataset; statistics (median, Q1, Q3, whiskers,
// outliers) are computed automatically.

struct BoxPlotStats
{
    float              median       = 0.0f;
    float              q1           = 0.0f;   // 25th percentile
    float              q3           = 0.0f;   // 75th percentile
    float              whisker_low  = 0.0f;
    float              whisker_high = 0.0f;
    std::vector<float> outliers;
    std::size_t        count = 0;   // number of finite samples (0 = unknown; no notch drawn)
};

class BoxPlotSeries : public Series
{
   public:
    BoxPlotSeries() = default;

    // Add a box at the given x position from raw data values.
    // A position that float would round, such as a time stamp, is stored relative
    // to an origin that goes to x_offset(); so are the other boxes then.
    BoxPlotSeries& add_box(double x_position, std::span<const float> values);

    // Add a box from pre-computed statistics.
    BoxPlotSeries& add_box(double                 x_position,
                           float                  median,
                           float                  q1,
                           float                  q3,
                           float                  whisker_low,
                           float                  whisker_high,
                           std::span<const float> outliers = {});

    // Add a box from a full statistics record (keeps the sample count used for notches).
    BoxPlotSeries& add_box(double x_position, BoxPlotStats stats);

    // Box visual width (in data units). Default: 0.6
    BoxPlotSeries& box_width(float w)
    {
        box_width_ = w;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    float box_width() const { return box_width_; }

    // Show outlier points
    BoxPlotSeries& show_outliers(bool show)
    {
        show_outliers_ = show;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool show_outliers() const { return show_outliers_; }

    // Notched box plot: the box narrows to a waist at the median, with notches spanning
    // median +/- 1.57 * IQR / sqrt(n) (clamped to the box). Needs the sample count, so boxes
    // added from bare precomputed statistics (count unknown) are drawn without a notch.
    BoxPlotSeries& notched(bool n)
    {
        notched_ = n;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool notched() const { return notched_; }

    // Access outline geometry (line segments with NaN breaks).  The median
    // segments come last, from median_first_point() on, so the renderer can
    // draw them in a contrasting colour.
    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }
    size_t                 median_first_point() const { return median_first_point_; }

    // Access fill geometry (interleaved x,y,alpha per vertex)
    std::span<const float> fill_verts() const { return fill_verts_; }
    size_t                 fill_vertex_count() const { return fill_verts_.size() / 3; }

    // Opt-in horizontal gradient on fills (off by default: flat fills)
    BoxPlotSeries& gradient(bool g)
    {
        gradient_ = g;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool gradient() const { return gradient_; }

    // ── Fill / outline style (see StatFillStyle) ──
    // Fill opacity, multiplied with the series colour alpha. Default: 0.88
    BoxPlotSeries& fill_alpha(float a)
    {
        style_.fill_alpha = StatFillStyle::sanitize_alpha(a);
        dirty_.restyle();
        return *this;
    }
    float fill_alpha() const { return style_.fill_alpha; }

    // Outline width in pixels; 0 hides the outline. Default: 1
    BoxPlotSeries& edge_width(float w)
    {
        style_.edge_width = StatFillStyle::sanitize_width(w);
        dirty_.restyle();
        return *this;
    }
    float edge_width() const { return style_.edge_width; }

    // Outline colour; std::nullopt (default) uses a theme-aware shade of the fill.
    BoxPlotSeries& edge_color(std::optional<Color> c)
    {
        style_.edge_color = c;
        dirty_.restyle();
        return *this;
    }
    std::optional<Color> edge_color() const { return style_.edge_color; }

    const StatFillStyle& fill_style() const { return style_; }
    BoxPlotSeries&       fill_style(const StatFillStyle& st)
    {
        fill_alpha(st.fill_alpha).edge_width(st.edge_width).edge_color(st.edge_color);
        return *this;
    }

    // Access outlier points (scatter rendering)
    std::span<const float> outlier_x() const { return outlier_x_; }
    std::span<const float> outlier_y() const { return outlier_y_; }
    size_t                 outlier_count() const { return outlier_x_.size(); }

    // Access statistics
    const std::vector<float>&        positions() const { return positions_; }
    const std::vector<BoxPlotStats>& stats() const { return stats_; }

    // Fluent setters (covariant return)
    using Series::color;
    using Series::label;
    using Series::opacity;
    BoxPlotSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    BoxPlotSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    BoxPlotSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    // Rebuild line/scatter geometry from stats
    void rebuild_geometry();

    // Compute statistics from raw data
    static BoxPlotStats compute_stats(std::span<const float> values);

   private:
    std::vector<float>        positions_;
    bool                      own_origin_ = false;   // x_offset_ was picked by add_box()
    std::vector<BoxPlotStats> stats_;
    float                     box_width_     = 0.6f;
    bool                      show_outliers_ = true;
    bool                      notched_       = false;
    bool                      gradient_      = false;
    StatFillStyle             style_;
    size_t                    median_first_point_ = 0;

    // Generated geometry
    std::vector<float> line_x_;
    std::vector<float> line_y_;
    std::vector<float> fill_verts_;   // interleaved {x, y, alpha} per vertex
    std::vector<float> outlier_x_;
    std::vector<float> outlier_y_;
};

// ─── Violin Series ──────────────────────────────────────────────────────────
// Renders one or more violin plots (mirrored kernel density estimate).

class ViolinSeries : public Series
{
   public:
    ViolinSeries() = default;

    // Add a violin at the given x position from raw data values (a time stamp:
    // see BoxPlotSeries::add_box()).
    ViolinSeries& add_violin(double x_position, std::span<const float> values);

    // Violin visual width (in data units). Default: 0.8
    ViolinSeries& violin_width(float w)
    {
        violin_width_ = w;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    float violin_width() const { return violin_width_; }

    // Number of points in the KDE curve. Default: 50
    ViolinSeries& resolution(int n)
    {
        resolution_ = (n < 2) ? 2 : n;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    int resolution() const { return resolution_; }

    // Show inner box plot
    ViolinSeries& show_box(bool show)
    {
        show_box_ = show;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool show_box() const { return show_box_; }

    // Access outline geometry
    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }

    // Access fill geometry (interleaved x,y,alpha per vertex)
    std::span<const float> fill_verts() const { return fill_verts_; }
    size_t                 fill_vertex_count() const { return fill_verts_.size() / 3; }

    // Opt-in horizontal gradient on fills (off by default: flat fills)
    ViolinSeries& gradient(bool g)
    {
        gradient_ = g;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool gradient() const { return gradient_; }

    // ── Fill / outline style (see StatFillStyle) ──
    // Fill opacity, multiplied with the series colour alpha. Default: 0.88
    ViolinSeries& fill_alpha(float a)
    {
        style_.fill_alpha = StatFillStyle::sanitize_alpha(a);
        dirty_.restyle();
        return *this;
    }
    float fill_alpha() const { return style_.fill_alpha; }

    // Outline width in pixels; 0 hides the outline. Default: 1
    ViolinSeries& edge_width(float w)
    {
        style_.edge_width = StatFillStyle::sanitize_width(w);
        dirty_.restyle();
        return *this;
    }
    float edge_width() const { return style_.edge_width; }

    // Outline colour; std::nullopt (default) uses a theme-aware shade of the fill.
    ViolinSeries& edge_color(std::optional<Color> c)
    {
        style_.edge_color = c;
        dirty_.restyle();
        return *this;
    }
    std::optional<Color> edge_color() const { return style_.edge_color; }

    const StatFillStyle& fill_style() const { return style_; }
    ViolinSeries&        fill_style(const StatFillStyle& st)
    {
        fill_alpha(st.fill_alpha).edge_width(st.edge_width).edge_color(st.edge_color);
        return *this;
    }

    // Fluent setters
    using Series::color;
    using Series::label;
    using Series::opacity;
    ViolinSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    ViolinSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    ViolinSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    // Access raw violin data for duplication
    struct ViolinData
    {
        float              x_position;
        std::vector<float> values;
    };
    const std::vector<ViolinData>& violins() const { return violins_; }

    void rebuild_geometry();

   private:
    // The normalised outline of a violin.  Its samples never change, so only
    // another resolution needs a new one.
    struct Density
    {
        int                resolution = 0;
        std::vector<float> sorted;   // samples
        std::vector<float> y;
        std::vector<float> width;   // 0..1
    };
    static void compute_density(const ViolinData& violin, int resolution, Density& out);

    std::vector<ViolinData> violins_;
    std::vector<Density>    densities_;              // of violins_
    bool                    own_origin_   = false;   // x_offset_ was picked by add_violin()
    float                   violin_width_ = 0.8f;
    int                     resolution_   = 50;
    bool                    show_box_     = true;
    bool                    gradient_     = false;
    StatFillStyle           style_;

    // Generated geometry
    std::vector<float> line_x_;
    std::vector<float> line_y_;
    std::vector<float> fill_verts_;   // interleaved {x, y, alpha} per vertex
};

// ─── Histogram Series ───────────────────────────────────────────────────────
// Renders a histogram from raw data values.

class HistogramSeries : public Series
{
   public:
    HistogramSeries() = default;
    HistogramSeries(std::span<const float> values, int bins = 30);

    // Set data and recompute bins
    HistogramSeries& set_data(std::span<const float> values, int bins = 30);

    // Setters that change counts or geometry rebuild immediately, so autoscale and data
    // bounds (which read x_data()/y_data()) always match what the renderer uploads.

    // Number of bins
    HistogramSeries& bins(int n)
    {
        bins_ = n;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    int bins() const { return bins_; }

    /// The bins cover at least lo..hi, in the units of the values, so that
    /// histograms with the same range and number of bins have the same edges.
    /// Values outside widen it.  Default (std::nullopt): from the smallest to
    /// the largest value.  Ignored unless both are finite and lo < hi.
    HistogramSeries& bin_range(double lo, double hi)
    {
        if (!std::isfinite(lo) || !std::isfinite(hi) || !(lo < hi))
            return *this;
        bin_range_ = {lo, hi};
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    HistogramSeries& clear_bin_range()
    {
        bin_range_.reset();
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    const std::optional<std::pair<double, double>>& bin_range() const { return bin_range_; }

    // Cumulative histogram
    HistogramSeries& cumulative(bool c)
    {
        cumulative_ = c;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool cumulative() const { return cumulative_; }

    // Density normalization (area = 1)
    HistogramSeries& density(bool d)
    {
        density_ = d;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool density() const { return density_; }

    // Access outline geometry (step-function)
    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }

    // Access fill geometry (interleaved x,y,alpha per vertex)
    std::span<const float> fill_verts() const { return fill_verts_; }
    size_t                 fill_vertex_count() const { return fill_verts_.size() / 3; }

    // Opt-in horizontal gradient on fills (off by default: flat fills)
    HistogramSeries& gradient(bool g)
    {
        gradient_ = g;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool gradient() const { return gradient_; }

    // ── Fill / outline style (see StatFillStyle) ──
    // Fill opacity, multiplied with the series colour alpha. Default: 0.88
    HistogramSeries& fill_alpha(float a)
    {
        style_.fill_alpha = StatFillStyle::sanitize_alpha(a);
        dirty_.restyle();
        return *this;
    }
    float fill_alpha() const { return style_.fill_alpha; }

    // Outline width in pixels; 0 hides the outline. Default: 1
    HistogramSeries& edge_width(float w)
    {
        style_.edge_width = StatFillStyle::sanitize_width(w);
        dirty_.restyle();
        return *this;
    }
    float edge_width() const { return style_.edge_width; }

    // Outline colour; std::nullopt (default) uses a theme-aware shade of the fill.
    HistogramSeries& edge_color(std::optional<Color> c)
    {
        style_.edge_color = c;
        dirty_.restyle();
        return *this;
    }
    std::optional<Color> edge_color() const { return style_.edge_color; }

    const StatFillStyle& fill_style() const { return style_; }
    HistogramSeries&     fill_style(const StatFillStyle& st)
    {
        fill_alpha(st.fill_alpha).edge_width(st.edge_width).edge_color(st.edge_color);
        return *this;
    }

    // Access bin edges and counts
    const std::vector<float>& bin_edges() const { return bin_edges_; }
    const std::vector<float>& bin_counts() const { return bin_counts_; }

    // Fluent setters
    using Series::color;
    using Series::label;
    using Series::opacity;
    HistogramSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    HistogramSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    HistogramSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    // Access raw values for duplication
    const std::vector<float>& raw_values() const { return raw_values_; }

    void rebuild_geometry();

   private:
    std::optional<std::pair<double, double>> bin_range_;

    std::vector<float> raw_values_;
    int                bins_       = 30;
    bool               cumulative_ = false;
    bool               density_    = false;
    bool               gradient_   = false;
    StatFillStyle      style_;

    // Computed
    std::vector<float> bin_edges_;
    std::vector<float> bin_counts_;

    // Generated geometry (step function)
    std::vector<float> line_x_;
    std::vector<float> line_y_;
    std::vector<float> fill_verts_;   // interleaved {x, y, alpha} per vertex
};

// ─── Bar Series ─────────────────────────────────────────────────────────────
// Renders a bar chart from category positions and heights.

enum class BarOrientation
{
    Vertical,
    Horizontal,
};

class BarSeries : public Series
{
   public:
    BarSeries() = default;
    BarSeries(std::span<const float> positions, std::span<const float> heights);

    // Set bar data
    BarSeries& set_data(std::span<const float> positions, std::span<const float> heights);
    // From doubles: large positions such as time stamps are stored relative to an
    // origin in the offset of the bars' axis, as LineSeries::set_x() does.
    template <typename = void>
    BarSeries& set_data(std::span<const double> positions, std::span<const double> heights)
    {
        set_data_f64(positions, heights);
        return *this;
    }

    // Bar width (in data units). Default: 0.8
    BarSeries& bar_width(float w)
    {
        bar_width_ = w;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    float bar_width() const { return bar_width_; }

    // Baseline value (bottom of bars). Default: 0
    BarSeries& baseline(float b)
    {
        baseline_ = b;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    float baseline() const { return baseline_; }

    /// Where each bar starts on the value axis, one value per bar (a waterfall
    /// or Gantt chart).  Bar i then runs from bottoms[i] to bottoms[i] + its
    /// height and stays in its place: Axes::bar_mode() does not move it.
    /// Empty (default): every bar runs from baseline() to its height.
    BarSeries& bottoms(std::vector<double> starts)
    {
        bottoms_ = std::move(starts);
        dirty_   = true;
        return *this;
    }
    const std::vector<double>& bottoms() const { return bottoms_; }

    // Orientation
    BarSeries& orientation(BarOrientation o)
    {
        if (o != orientation_ && position_origin_ != 0.0)
            std::swap(x_offset_, y_offset_);   // the origin goes with the positions
        orientation_ = o;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    BarOrientation orientation() const { return orientation_; }

    // Access outline geometry (rectangle outlines)
    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }

    // Access fill geometry (interleaved x,y,alpha per vertex)
    std::span<const float> fill_verts() const { return fill_verts_; }
    size_t                 fill_vertex_count() const { return fill_verts_.size() / 3; }

    // Opt-in fill gradient across the bar thickness (left to right on vertical
    // bars, top to bottom on horizontal bars).  Off by default: flat fills.
    BarSeries& gradient(bool g)
    {
        gradient_ = g;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    bool gradient() const { return gradient_; }

    /// Radius of the corners at the end of each bar, in pixels.  Default: 0, square.
    /// The end is the side away from the baseline; a bar that starts elsewhere
    /// (bottoms()) is rounded at both ends, and of stacked bars only the outermost
    /// one is.  A bar too small for the radius gets the largest that fits.
    BarSeries& corner_radius(float px)
    {
        corner_radius_ = std::isfinite(px) ? std::max(px, 0.0f) : 0.0f;
        dirty_.restyle();
        rebuild_geometry();
        return *this;
    }
    float corner_radius() const { return corner_radius_; }

    /// Which corners of bar @p i corner_radius() rounds.
    enum class Rounded : uint8_t
    {
        None,
        End,
        Both,
        Hidden,   ///< Stacked and of no height: its line would cross the round end below.
    };
    Rounded rounded(size_t i) const;

    /// What a pixel is on the axes the bars are drawn on: rounded corners need it, and
    /// are square until it is known.  Units are those the axis is linear in (decades on
    /// a log axis); @p stroke_scale multiplies the radius.  Returns true when the
    /// geometry has to be rebuilt.
    bool set_pixel_scale(ScaleType xscale,
                         ScaleType yscale,
                         double    x_per_px,
                         double    y_per_px,
                         float     stroke_scale);

    // ── Fill / outline style (see StatFillStyle) ──
    // Fill opacity, multiplied with the series colour alpha. Default: 0.88
    BarSeries& fill_alpha(float a)
    {
        style_.fill_alpha = StatFillStyle::sanitize_alpha(a);
        dirty_.restyle();
        return *this;
    }
    float fill_alpha() const { return style_.fill_alpha; }

    // Outline width in pixels; 0 hides the outline. Default: 1
    BarSeries& edge_width(float w)
    {
        style_.edge_width = StatFillStyle::sanitize_width(w);
        dirty_.restyle();
        return *this;
    }
    float edge_width() const { return style_.edge_width; }

    // Outline colour; std::nullopt (default) uses a theme-aware shade of the fill.
    BarSeries& edge_color(std::optional<Color> c)
    {
        style_.edge_color = c;
        dirty_.restyle();
        return *this;
    }
    std::optional<Color> edge_color() const { return style_.edge_color; }

    const StatFillStyle& fill_style() const { return style_; }
    BarSeries&           fill_style(const StatFillStyle& st)
    {
        fill_alpha(st.fill_alpha).edge_width(st.edge_width).edge_color(st.edge_color);
        return *this;
    }

    // Access raw positions/heights
    const std::vector<float>& bar_positions() const { return positions_; }
    const std::vector<float>& bar_heights() const { return heights_; }

    // ── Layout from the owning axes (Axes::bar_mode()) ──
    // Set by Axes::sync_bar_layout(): a grouped series is shifted along the
    // category axis and drawn narrower, a stacked series starts each bar on
    // the bars below it.  The bar values (bar_heights()) never change.

    /// Shift of every bar along the category axis.  0 unless grouped.
    float layout_offset() const { return layout_offset_; }
    /// Width the bars are drawn with: bar_width(), or the slot width when grouped.
    float drawn_width() const { return layout_width_ >= 0.0f ? layout_width_ : bar_width_; }
    /// Where bar @p i starts on the value axis (its baseline or stack base).
    float bar_base(size_t i) const;
    /// Where bar @p i ends on the value axis: its height, or base + height
    /// when stacked.  bar_heights()[i] stays the bar's own value.
    float bar_top(size_t i) const;
    /// Value the bars grow from (baseline(), or the stack origin when
    /// stacked).  Autoscale keeps it at the edge of the axis (sticky).
    float value_origin() const { return layout_origin_.value_or(baseline_); }

    /// Apply a layout (used by Axes::sync_bar_layout()).  @p bases empty means
    /// every bar starts at baseline(); @p stacked makes each bar end at
    /// base + height.  @p covered (one per bar, or empty) is not 0 where another bar
    /// stands on this one.  Returns true when the layout changed.
    bool set_layout(float                offset,
                    float                width,
                    std::vector<float>   bases,
                    bool                 stacked,
                    std::optional<float> origin,
                    std::vector<uint8_t> covered = {});
    /// Back to the plain layout (no offset, full width, baseline()).
    bool reset_layout() { return set_layout(0.0f, -1.0f, {}, false, std::nullopt); }

    /// Category names, one per bar in set_data() order.  The bar axis then gets
    /// one tick per labelled bar, showing its name, instead of numeric ticks.
    BarSeries& categories(std::vector<std::string> labels)
    {
        categories_ = std::move(labels);
        dirty_      = true;
        return *this;
    }
    const std::vector<std::string>& categories() const { return categories_; }

    // Fluent setters
    using Series::color;
    using Series::label;
    using Series::opacity;
    BarSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    BarSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    BarSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    void rebuild_geometry();

   private:
    void set_data_f64(std::span<const double> positions, std::span<const double> heights);
    bool add_rounded_bar(size_t i);

    std::vector<float>       positions_;
    double                   position_origin_ = 0.0;   // picked for double positions
    std::vector<float>       heights_;
    std::vector<double>      bottoms_;   // not shifted by the data offset
    std::vector<std::string> categories_;
    float                    bar_width_   = 0.8f;
    float                    baseline_    = 0.0f;
    BarOrientation           orientation_ = BarOrientation::Vertical;
    bool                     gradient_    = false;
    StatFillStyle            style_;
    float                    corner_radius_ = 0.0f;

    // See set_pixel_scale(); 0: not known
    ScaleType xscale_{};
    ScaleType yscale_{};
    double    x_per_px_     = 0.0;
    double    y_per_px_     = 0.0;
    float     stroke_scale_ = 1.0f;

    // Layout (see set_layout())
    float                layout_offset_ = 0.0f;
    float                layout_width_  = -1.0f;   // < 0: bar_width_
    std::vector<float>   layout_bases_;            // empty: baseline_
    bool                 layout_stacked_ = false;
    std::optional<float> layout_origin_;
    std::vector<uint8_t> layout_covered_;   // empty: none

    // Generated geometry
    std::vector<float> line_x_;
    std::vector<float> line_y_;
    std::vector<float> fill_verts_;   // interleaved {x, y, alpha} per vertex
};

// ─── Stem Series ────────────────────────────────────────────────────────────
// Renders vertical stems (lines) from a baseline to each data point, with
// optional circular heads at the data points.

class StemSeries : public Series
{
   public:
    StemSeries() = default;

    // Set stem data (x positions and y heights)
    StemSeries& set_data(std::span<const float> x, std::span<const float> y);
    // From doubles: a large x such as a time stamp is stored relative to an origin in
    // x_offset(), as LineSeries::set_x() does.
    template <typename = void>
    StemSeries& set_data(std::span<const double> x, std::span<const double> y)
    {
        set_data_f64(x, y);
        return *this;
    }

    // Baseline value (bottom of stems). Default: 0
    StemSeries& baseline(float b)
    {
        baseline_ = b;
        dirty_.restyle();
        return *this;
    }
    float baseline() const { return baseline_; }

    // Stem line width. Default: 1.5
    StemSeries& stem_width(float w)
    {
        stem_width_ = w;
        dirty_.restyle();
        return *this;
    }
    float stem_width() const { return stem_width_; }

    // Show/hide circular heads at data points. Default: true
    StemSeries& show_heads(bool show)
    {
        show_heads_ = show;
        dirty_.restyle();
        return *this;
    }
    bool show_heads() const { return show_heads_; }

    // Access outline geometry (vertical line segments with NaN breaks)
    std::span<const float> x_data() const { return line_x_; }
    std::span<const float> y_data() const { return line_y_; }
    size_t                 point_count() const { return line_x_.size(); }

    // Access raw data
    [[nodiscard]] const std::vector<float>& stem_x() const { return x_.get(); }
    [[nodiscard]] const std::vector<float>& stem_y() const { return y_.get(); }

    // Fluent setters
    using Series::color;
    using Series::label;
    using Series::opacity;
    StemSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    StemSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    StemSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    void rebuild_geometry();

   private:
    friend struct detail::StoredSamples;
    void set_data_f64(std::span<const double> x, std::span<const double> y);

    detail::SharedValues<float> x_;
    detail::SharedValues<float> y_;
    float                       baseline_   = 0.0f;
    float                       stem_width_ = 1.5f;
    bool                        show_heads_ = true;

    // Generated geometry (vertical line segments with NaN breaks)
    std::vector<float> line_x_;
    std::vector<float> line_y_;
};

}   // namespace spectra
