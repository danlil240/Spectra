#pragma once

/// @file easy.hpp
/// @brief The Spectra Easy API: MATLAB-style free functions in a single header.
///
/// Every function acts on an implicit "current" figure and axes, creating them on first
/// use, so a complete program can be `plot()` followed by `show()`. See the overview below
/// and `examples/easy_api_demo.cpp`. Drop down to App / Figure / Axes for full control.

// ─── Spectra Easy API ───────────────────────────────────────────────────────
//
// The simplest possible interface for scientific plotting.
// One header, zero boilerplate. Works identically in inproc and multiproc modes.
//
//   #include <spectra/easy.hpp>
//
//   int main() {
//       std::vector<float> x = {0, 1, 2, 3, 4};
//       std::vector<float> y = {0, 1, 4, 9, 16};
//
//       spectra::plot(x, y, "r--o");          // MATLAB-style format string
//       spectra::title("My Plot");
//       spectra::xlabel("X"); spectra::ylabel("Y");
//       spectra::show();
//   }
//
// ─── Progressive Complexity ─────────────────────────────────────────────────
//
// Level 1: One-liner plots
//   spectra::plot(x, y);
//   spectra::scatter(x, y);
//   spectra::show();
//
// Level 2: Styling
//   spectra::plot(x, y, "r--o").label("sin(x)");
//   spectra::plot(x, y2, "b:s").label("cos(x)");
//   spectra::title("Trig");
//   spectra::legend();
//   spectra::show();
//
// Level 3: Subplots
//   spectra::subplot(2, 1, 1);
//   spectra::plot(x, y1);
//   spectra::title("Top");
//
//   spectra::subplot(2, 1, 2);
//   spectra::plot(x, y2);
//   spectra::title("Bottom");
//   spectra::show();
//
// Level 4: Multiple windows & tabs
//   spectra::figure();              // Window 1
//   spectra::plot(x, y1);
//
//   spectra::tab();                 // Tab in same window
//   spectra::plot(x, y2);
//
//   spectra::figure();              // Window 2 (new OS window)
//   spectra::plot(x, y3);
//   spectra::show();
//
// Level 5: Real-time / animation
//   auto& line = spectra::plot(x, y);
//   spectra::on_update([&](float dt, float t) {
//       for (int i = 0; i < N; ++i)
//           y[i] = sin(x[i] + t);
//       line.set_y(y);
//   });
//   spectra::show();
//
// Level 6: 3D
//   spectra::figure();
//   spectra::plot3(x, y, z);
//   spectra::scatter3(x, y, z, "ro");
//   spectra::surf(xg, yg, zv);
//   spectra::show();
//
// Level 7: Full control (drop down to object API)
//   spectra::App app;
//   auto& fig = app.figure();
//   auto& ax  = fig.subplot(1, 1, 1);
//   ax.line(x, y);
//   app.run();
//
// ─────────────────────────────────────────────────────────────────────────────

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <spectra/style.hpp>
#include <string>
#include <string_view>
#include <vector>

#include <spectra/knob_manager.hpp>

namespace spectra
{

/// Tunable coefficient for interactive function plots (y = f(x, params...)).
struct FplotParam
{
    std::string name;
    double      value   = 1.0;
    double      min_val = -10.0;
    double      max_val = 10.0;
};

// ─── Internal: Global State ─────────────────────────────────────────────────

namespace detail
{

struct InteractiveHLine
{
    LineSeries* series = nullptr;
    Knob*       knob   = nullptr;
};

struct InteractiveVLine
{
    LineSeries* series = nullptr;
    Knob*       knob   = nullptr;
};

struct InteractiveFplot
{
    LineSeries*                                            series = nullptr;
    std::vector<Knob*>                                     knobs;
    std::function<double(double, std::span<const double>)> func;
    int                                                    n = 200;
    std::vector<float>                                     xs;
    std::vector<float>                                     ys;
    std::vector<double>                                    param_scratch;
};

/// Set by spectra::use_headless() before the easy-API App exists.
inline bool& headless_requested()
{
    static bool requested = false;
    return requested;
}

inline bool headless_env()
{
    const char* env = std::getenv("SPECTRA_HEADLESS");
    return env != nullptr && env[0] != '\0' && !(env[0] == '0' && env[1] == '\0');
}

inline App& global_app()
{
    static App instance(
        []
        {
            AppConfig config;
            config.headless = headless_requested() || headless_env();
            return config;
        }());
    return instance;
}

struct EasyState
{
    App*    app          = nullptr;
    Figure* current_fig  = nullptr;
    Axes*   current_ax   = nullptr;
    Axes3D* current_ax3d = nullptr;
    bool    owns_app     = false;

    // Animation callback
    std::function<void(float dt, float elapsed)> on_update_cb;
    uint64_t                                     on_update_frame_ =
        UINT64_MAX;   // frame guard: prevents double-fire when wired to multiple figures

    // Knob manager (shared across all figures in easy API)
    KnobManager knob_mgr;

    // All figures created in this easy-API session (for on_update wiring)
    std::vector<Figure*> all_figures;

    // Auto-created state tracking
    bool has_explicit_figure  = false;
    bool has_explicit_subplot = false;

    // Interactive reference lines / function plots (see easy_interactive.hpp).
    std::vector<InteractiveHLine> interactive_hlines_;
    std::vector<InteractiveVLine> interactive_vlines_;
    std::vector<InteractiveFplot> interactive_fplots_;
    bool                          interactive_anim_wired_ = false;

    bool has_interactive_bindings() const
    {
        return !interactive_hlines_.empty() || !interactive_vlines_.empty()
               || !interactive_fplots_.empty();
    }

    void tick_interactive();

    App& ensure_app()
    {
        if (!app)
        {
            app      = &global_app();
            owns_app = false;
        }
        return *app;
    }

    Figure& ensure_figure()
    {
        ensure_app();
        if (!current_fig)
        {
            current_fig = &app->figure();
            all_figures.push_back(current_fig);
            has_explicit_figure = false;
        }
        return *current_fig;
    }

    Axes& ensure_axes()
    {
        ensure_figure();
        if (!current_ax)
        {
            current_ax           = &current_fig->subplot(1, 1, 1);
            has_explicit_subplot = false;
        }
        return *current_ax;
    }

    Axes3D& ensure_axes3d()
    {
        ensure_figure();
        if (!current_ax3d)
        {
            current_ax3d         = &current_fig->subplot3d(1, 1, 1);
            has_explicit_subplot = false;
        }
        return *current_ax3d;
    }

    void reset()
    {
        current_fig      = nullptr;
        current_ax       = nullptr;
        current_ax3d     = nullptr;
        on_update_cb     = nullptr;
        on_update_frame_ = UINT64_MAX;
        all_figures.clear();
        has_explicit_figure  = false;
        has_explicit_subplot = false;
        interactive_hlines_.clear();
        interactive_vlines_.clear();
        interactive_fplots_.clear();
        interactive_anim_wired_ = false;
        // Don't reset app — it persists
    }
};

inline EasyState& easy_state()
{
    static EasyState s;
    return s;
}

/// Narrows double data to the float storage every series uses (explicitly, so
/// consumers building with conversion warnings stay clean).
inline std::vector<float> to_floats(std::span<const double> values)
{
    std::vector<float> out;
    out.reserve(values.size());
    for (const double v : values)
        out.push_back(static_cast<float>(v));
    return out;
}

}   // namespace detail

// ─── Figure Management ──────────────────────────────────────────────────────

/// Create a new figure (new OS window). Returns the Figure for advanced use.
inline Figure& figure(uint32_t width  = DEFAULT_WINDOW_WIDTH,
                      uint32_t height = DEFAULT_WINDOW_HEIGHT)
{
    auto& s = detail::easy_state();
    s.ensure_app();
    s.current_fig = &s.app->figure({.width = width, .height = height});
    s.all_figures.push_back(s.current_fig);
    s.current_ax           = nullptr;
    s.current_ax3d         = nullptr;
    s.has_explicit_figure  = true;
    s.has_explicit_subplot = false;
    return *s.current_fig;
}

/// Create a new figure (new OS window) with a custom tab/window title.
///
///      spectra::figure("Trajectory");
///
inline Figure& figure(const std::string& name,
                      uint32_t           width  = DEFAULT_WINDOW_WIDTH,
                      uint32_t           height = DEFAULT_WINDOW_HEIGHT)
{
    Figure& fig = figure(width, height);
    fig.set_tab_title(name);
    return fig;
}

/// Create a new figure that opens as a tab next to an existing figure.
inline Figure& figure(Figure& tab_next_to,
                      uint32_t /*width*/  = DEFAULT_WINDOW_WIDTH,
                      uint32_t /*height*/ = DEFAULT_WINDOW_HEIGHT)
{
    auto& s = detail::easy_state();
    s.ensure_app();
    s.current_fig = &s.app->figure(tab_next_to);
    s.all_figures.push_back(s.current_fig);
    s.current_ax           = nullptr;
    s.current_ax3d         = nullptr;
    s.has_explicit_figure  = true;
    s.has_explicit_subplot = false;
    return *s.current_fig;
}

/// Create a new figure as a tab in the current window.
/// If no figure exists yet, behaves like figure() (creates a new window).
///
///      spectra::figure();          // Window 1
///      spectra::plot(x, y_sin);    //   tab 1: sine
///
///      spectra::tab();             //   tab 2 (same window)
///      spectra::plot(x, y_cos);    //   tab 2: cosine
///
///      spectra::figure();          // Window 2 (new OS window)
///      spectra::plot(x, y_exp);
///
inline Figure& tab(uint32_t width = 0, uint32_t height = 0)
{
    auto& s = detail::easy_state();
    s.ensure_app();

    if (!s.current_fig)
    {
        // No current figure — just create a new window
        return figure(width ? width : DEFAULT_WINDOW_WIDTH,
                      height ? height : DEFAULT_WINDOW_HEIGHT);
    }

    // Create a new figure as a tab next to the current figure
    s.current_fig = &s.app->figure(*s.current_fig);
    s.all_figures.push_back(s.current_fig);
    s.current_ax           = nullptr;
    s.current_ax3d         = nullptr;
    s.has_explicit_figure  = true;
    s.has_explicit_subplot = false;
    return *s.current_fig;
}

/// Create a new tab in the current window with a custom title.
///
///      spectra::figure("Trajectories");
///      spectra::plot(x, y);
///      spectra::tab("XY View");
///      spectra::plot(x, z);
///
/// If there is no current figure, opens a new window with the given title.
inline Figure& tab(const std::string& name, uint32_t width = 0, uint32_t height = 0)
{
    Figure& fig = tab(width, height);
    fig.set_tab_title(name);
    return fig;
}

/// Set (or change) the title of the current tab/figure.
///
///      spectra::figure();
///      spectra::tab_name("Interceptor");
///
inline void tab_name(const std::string& name)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.current_fig->set_tab_title(name);
}

// ─── Plot Styles ────────────────────────────────────────────────────────────
//
//   spectra::style::use("paper");          // every figure created from now on
//   {
//       spectra::style::context talk("talk");   // only figures created in this scope
//       spectra::plot(x, y);
//   }
//
// Built-in styles: spectra::style::available() ("default", "paper", "talk",
// "minimal", "dark-paper").  Existing figures keep their look; restyle one
// with Figure::apply_style().

namespace style
{

/// Use the built-in style @p name for figures created from now on (like
/// matplotlib's plt.style.use).  Returns false for an unknown name.
inline bool use(std::string_view name)
{
    return detail::easy_state().ensure_app().use_style(name);
}

/// Scoped style: figures created while it lives use @p name; the previous
/// default style is restored when it goes out of scope.
class context
{
   public:
    explicit context(std::string_view name)
        : app_(detail::easy_state().ensure_app()), previous_(app_.default_style())
    {
        ok_ = app_.use_style(name);
    }
    ~context() { app_.set_default_style(previous_); }

    context(const context&)            = delete;
    context& operator=(const context&) = delete;

    /// False when the style name was unknown (the default style is unchanged).
    bool ok() const { return ok_; }

   private:
    App&                      app_;
    std::optional<StyleSheet> previous_;
    bool                      ok_ = false;
};

}   // namespace style

// ─── Subplot Selection ──────────────────────────────────────────────────────

/// Select a 2D subplot (creates the figure if needed). 1-based index.
inline Axes& subplot(int rows, int cols, int index)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.current_ax           = &s.current_fig->subplot(rows, cols, index);
    s.current_ax3d         = nullptr;
    s.has_explicit_subplot = true;
    return *s.current_ax;
}

/// Select a 3D subplot (creates the figure if needed). 1-based index.
inline Axes3D& subplot3d(int rows, int cols, int index)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.current_ax3d         = &s.current_fig->subplot3d(rows, cols, index);
    s.current_ax           = nullptr;
    s.has_explicit_subplot = true;
    return *s.current_ax3d;
}

// ─── 2D Plotting ────────────────────────────────────────────────────────────

/// Plot a line. Auto-creates figure and axes if needed.
inline LineSeries& plot(std::span<const float> x,
                        std::span<const float> y,
                        std::string_view       fmt = "-")
{
    return detail::easy_state().ensure_axes().plot(x, y, fmt);
}

/// Plot with explicit PlotStyle.
inline LineSeries& plot(std::span<const float> x, std::span<const float> y, const PlotStyle& style)
{
    return detail::easy_state().ensure_axes().plot(x, y, style);
}

/// Double-precision overloads for data float cannot hold precisely, such as
/// Unix timestamps or 1e7 + small variations (see Axes::plot).
inline LineSeries& plot(std::span<const double> x,
                        std::span<const double> y,
                        std::string_view        fmt = "-")
{
    return detail::easy_state().ensure_axes().plot(x, y, fmt);
}

inline LineSeries& plot(std::span<const double> x,
                        std::span<const double> y,
                        const PlotStyle&        style)
{
    return detail::easy_state().ensure_axes().plot(x, y, style);
}

/// Braced-list convenience overloads (std::span cannot be built from a braced
/// list in C++20), so quick snippets work without declaring vectors:
///
///   spectra::plot({0.f, 1.f, 2.f}, {0.f, 1.f, 4.f}, "c-o");
///
/// The data is copied into the series, so the temporaries may go away.
inline LineSeries& plot(std::initializer_list<float> x,
                        std::initializer_list<float> y,
                        std::string_view             fmt = "-")
{
    return plot(std::span<const float>(x.begin(), x.size()),
                std::span<const float>(y.begin(), y.size()),
                fmt);
}

inline LineSeries& plot(std::initializer_list<float> x,
                        std::initializer_list<float> y,
                        const PlotStyle&             style)
{
    return plot(std::span<const float>(x.begin(), x.size()),
                std::span<const float>(y.begin(), y.size()),
                style);
}

/// Create an empty line series (for real-time append).
inline LineSeries& plot()
{
    return detail::easy_state().ensure_axes().line();
}

/// Step plot (see Axes::step): the value changes in steps at each x.
///
///      spectra::step(t, mode, "-", spectra::DrawStyle::StepsPost);
///
inline LineSeries& step(std::span<const float> x,
                        std::span<const float> y,
                        std::string_view       fmt   = "-",
                        DrawStyle              where = DrawStyle::StepsPre)
{
    return detail::easy_state().ensure_axes().step(x, y, fmt, where);
}

/// Stairs (see Axes::stairs): values[i] holds from edges[i] to edges[i + 1].
inline LineSeries& stairs(std::span<const float> values,
                          std::span<const float> edges,
                          std::string_view       fmt = "-")
{
    return detail::easy_state().ensure_axes().stairs(values, edges, fmt);
}

/// Horizontal reference line (e.g. y=0). Default style is dashed gray.
inline LineSeries& hline(double y, std::string_view fmt = "k--")
{
    return detail::easy_state().ensure_axes().hline(y, fmt);
}

/// Vertical reference line (e.g. x=0). Default style is dashed gray.
inline LineSeries& vline(double x, std::string_view fmt = "k--")
{
    return detail::easy_state().ensure_axes().vline(x, fmt);
}

/// Plot a function y = f(x) over [xmin, xmax].
///
///      spectra::fplot([](double x) { return x * x; }, -2.0, 2.0);
///      spectra::fplot([](double x) { return std::sin(x); }, 0.0, 6.28, 300, "r-");
///
inline LineSeries& fplot(std::function<double(double)> func,
                         double                        xmin,
                         double                        xmax,
                         int                           n   = 200,
                         std::string_view              fmt = "-")
{
    return detail::easy_state().ensure_axes().fplot(std::move(func), xmin, xmax, n, fmt);
}

/// Scatter plot.
inline ScatterSeries& scatter(std::span<const float> x, std::span<const float> y)
{
    return detail::easy_state().ensure_axes().scatter(x, y);
}

/// Double-precision scatter (see plot(std::span<const double>, ...)).
inline ScatterSeries& scatter(std::span<const double> x, std::span<const double> y)
{
    return detail::easy_state().ensure_axes().scatter(x, y);
}

/// Braced-list convenience overload: spectra::scatter({1.f, 2.f}, {3.f, 4.f}).
inline ScatterSeries& scatter(std::initializer_list<float> x, std::initializer_list<float> y)
{
    return scatter(std::span<const float>(x.begin(), x.size()),
                   std::span<const float>(y.begin(), y.size()));
}

/// Create an empty scatter series (for real-time append).
inline ScatterSeries& scatter()
{
    return detail::easy_state().ensure_axes().scatter();
}

// ─── Statistical Plots ──────────────────────────────────────────────────────

/// Create an empty box plot series. Add boxes with .add_box(x, data).
inline BoxPlotSeries& box_plot()
{
    return detail::easy_state().ensure_axes().box_plot();
}

/// Create an empty violin series. Add violins with .add_violin(x, data).
inline ViolinSeries& violin()
{
    return detail::easy_state().ensure_axes().violin();
}

/// matplotlib-style names for box_plot() / violin().
inline BoxPlotSeries& boxplot()
{
    return box_plot();
}

inline ViolinSeries& violinplot()
{
    return violin();
}

/// Histogram from raw data values.
inline HistogramSeries& histogram(std::span<const float> values, int bins = 30)
{
    return detail::easy_state().ensure_axes().histogram(values, bins);
}

inline HistogramSeries& histogram(std::initializer_list<float> values, int bins = 30)
{
    return histogram(std::span<const float>(values.begin(), values.size()), bins);
}

/// Histogram of double values (stored as float, like every histogram).
inline HistogramSeries& histogram(std::span<const double> values, int bins = 30)
{
    const std::vector<float> v = detail::to_floats(values);
    return histogram(std::span<const float>(v), bins);
}

/// matplotlib-style name for histogram().
inline HistogramSeries& hist(std::span<const float> values, int bins = 30)
{
    return histogram(values, bins);
}

inline HistogramSeries& hist(std::span<const double> values, int bins = 30)
{
    return histogram(values, bins);
}

inline HistogramSeries& hist(std::initializer_list<float> values, int bins = 30)
{
    return histogram(values, bins);
}

/// Bar chart from positions and heights.
inline BarSeries& bar(std::span<const float> positions, std::span<const float> heights)
{
    return detail::easy_state().ensure_axes().bar(positions, heights);
}

inline BarSeries& bar(std::initializer_list<float> positions, std::initializer_list<float> heights)
{
    return bar(std::span<const float>(positions.begin(), positions.size()),
               std::span<const float>(heights.begin(), heights.size()));
}

/// Bar chart from double positions (time stamps keep their seconds) and heights.
inline BarSeries& bar(std::span<const double> positions, std::span<const double> heights)
{
    return detail::easy_state().ensure_axes().bar(positions, heights);
}

/// Bar chart of named categories: bar i at x = i, one x tick per category name.
inline BarSeries& bar(const std::vector<std::string>& categories, std::span<const float> heights)
{
    return detail::easy_state().ensure_axes().bar(categories, heights);
}

inline BarSeries& bar(const std::vector<std::string>& categories, std::span<const double> heights)
{
    const std::vector<float> h = detail::to_floats(heights);
    return bar(categories, std::span<const float>(h));
}

inline BarSeries& bar(const std::vector<std::string>& categories,
                      std::initializer_list<float>    heights)
{
    return bar(categories, std::span<const float>(heights.begin(), heights.size()));
}

/// Filled uncertainty/confidence envelope between lower and upper samples.
inline BandSeries& band(std::span<const float> x,
                        std::span<const float> lower,
                        std::span<const float> upper)
{
    return detail::easy_state().ensure_axes().band(x, lower, upper);
}

/// Band from doubles (time stamps keep their seconds).
inline BandSeries& band(std::span<const double> x,
                        std::span<const double> lower,
                        std::span<const double> upper)
{
    return detail::easy_state().ensure_axes().band(x, lower, upper);
}

// ─── Grid Plots (image, heatmap, contour) ───────────────────────────────────

/// Show a scalar grid (row-major, cols x rows; row 0 at the top) as a
/// colormapped image.  See ImageSeries for colormap, range and interpolation.
inline ImageSeries& imshow(std::span<const float> values, size_t cols, size_t rows)
{
    return detail::easy_state().ensure_axes().imshow(values, cols, rows);
}

/// Heatmap: imshow() with each cell's value printed in it; non-empty names
/// label the columns / rows on the axes.
inline ImageSeries& heatmap(std::span<const float>   values,
                            size_t                   cols,
                            size_t                   rows,
                            std::vector<std::string> col_names = {},
                            std::vector<std::string> row_names = {})
{
    return detail::easy_state().ensure_axes().heatmap(values,
                                                      cols,
                                                      rows,
                                                      std::move(col_names),
                                                      std::move(row_names));
}

/// Contour lines of z (row-major, cols x rows; row 0 at the bottom).
inline ContourSeries& contour(std::span<const float> z, size_t cols, size_t rows, int levels = 8)
{
    return detail::easy_state().ensure_axes().contour(z, cols, rows, levels);
}

/// Filled contours of z (same layout as contour()).
inline ImageSeries& contourf(std::span<const float> z, size_t cols, size_t rows, int levels = 8)
{
    return detail::easy_state().ensure_axes().contourf(z, cols, rows, levels);
}

/// Show (or hide) the colorbar of the current axes.  It appears when the axes
/// holds a colormapped series (image, heatmap, contour, colormapped scatter).
inline void colorbar(bool visible = true)
{
    detail::easy_state().ensure_axes().show_colorbar(visible);
}

/// Show the colorbar of the current axes with a label along it, e.g.
/// colorbar("Temperature (K)").
inline void colorbar(const std::string& label)
{
    auto& ax = detail::easy_state().ensure_axes();
    ax.show_colorbar(true);
    ax.set_colorbar_label(label);
}

inline void colorbar(const char* label)
{
    colorbar(std::string(label ? label : ""));
}

// ─── Shape Annotations ──────────────────────────────────────────────────────

/// Create an empty shape series. Add shapes with .rect(), .circle(), .arrow(), etc.
inline ShapeSeries& shapes()
{
    return detail::easy_state().ensure_axes().shapes();
}

// Per-shape convenience functions — each creates its own ShapeSeries so
// styles (fill_color, line_color, fill_opacity, etc.) are independent.
//
//   spectra::rect(1,1,2,2).fill_color({1,0,0,1}).fill_opacity(0.5f);
//   spectra::circle(5,5,1).fill_color({0,0,1,1});
//

/// Add a rectangle at (x, y) with width w and height h (data coordinates).
inline ShapeSeries& rect(double x, double y, double w, double h)
{
    return detail::easy_state().ensure_axes().shapes().rect(x, y, w, h);
}

/// Add a circle centred at (cx, cy) with radius r.
inline ShapeSeries& circle(double cx, double cy, double r)
{
    return detail::easy_state().ensure_axes().shapes().circle(cx, cy, r);
}

/// Add an ellipse centred at (cx, cy) with radii rx and ry.
inline ShapeSeries& ellipse(double cx, double cy, double rx, double ry)
{
    return detail::easy_state().ensure_axes().shapes().ellipse(cx, cy, rx, ry);
}

/// Add an arrow from (x1, y1) to (x2, y2).
inline ShapeSeries& arrow(double x1, double y1, double x2, double y2)
{
    return detail::easy_state().ensure_axes().shapes().arrow(x1, y1, x2, y2);
}

/// Add a ring (annulus) centred at (cx, cy).
inline ShapeSeries& ring(double cx, double cy, double outer_r, double inner_r)
{
    return detail::easy_state().ensure_axes().shapes().ring(cx, cy, outer_r, inner_r);
}

/// Add a closed polygon through the given vertices.
inline ShapeSeries& polygon(std::span<const float> x, std::span<const float> y)
{
    return detail::easy_state().ensure_axes().shapes().polygon(x, y);
}

inline ShapeSeries& polygon(std::span<const double> x, std::span<const double> y)
{
    return detail::easy_state().ensure_axes().shapes().polygon(x, y);
}

/// Add a straight line segment from (x1, y1) to (x2, y2).
inline ShapeSeries& shape_line(double x1, double y1, double x2, double y2)
{
    return detail::easy_state().ensure_axes().shapes().line(x1, y1, x2, y2);
}

/// Add a text label anchored at (x, y) in data coordinates.
inline ShapeSeries& text_annotation(double x, double y, const std::string& content)
{
    return detail::easy_state().ensure_axes().shapes().text(x, y, content);
}

// ─── 3D Plotting ────────────────────────────────────────────────────────────

/// 3D line plot.
inline LineSeries3D& plot3(std::span<const float> x,
                           std::span<const float> y,
                           std::span<const float> z)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.line3d(x, y, z);
    ax.auto_fit();
    return ref;
}

/// 3D scatter plot.
inline ScatterSeries3D& scatter3(std::span<const float> x,
                                 std::span<const float> y,
                                 std::span<const float> z)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.scatter3d(x, y, z);
    ax.auto_fit();
    return ref;
}

/// The same from doubles: positions far from zero, such as map coordinates in
/// metres, keep their small differences.
inline LineSeries3D& plot3(std::span<const double> x,
                           std::span<const double> y,
                           std::span<const double> z)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.line3d(x, y, z);
    ax.auto_fit();
    return ref;
}

inline ScatterSeries3D& scatter3(std::span<const double> x,
                                 std::span<const double> y,
                                 std::span<const double> z)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.scatter3d(x, y, z);
    ax.auto_fit();
    return ref;
}

/// Braced-list convenience overloads for 3D line / scatter plots.
inline LineSeries3D& plot3(std::initializer_list<float> x,
                           std::initializer_list<float> y,
                           std::initializer_list<float> z)
{
    return plot3(std::span<const float>(x.begin(), x.size()),
                 std::span<const float>(y.begin(), y.size()),
                 std::span<const float>(z.begin(), z.size()));
}

inline ScatterSeries3D& scatter3(std::initializer_list<float> x,
                                 std::initializer_list<float> y,
                                 std::initializer_list<float> z)
{
    return scatter3(std::span<const float>(x.begin(), x.size()),
                    std::span<const float>(y.begin(), y.size()),
                    std::span<const float>(z.begin(), z.size()));
}

/// Surface plot.
inline SurfaceSeries& surf(std::span<const float> x_grid,
                           std::span<const float> y_grid,
                           std::span<const float> z_values)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.surface(x_grid, y_grid, z_values);
    ax.auto_fit();
    return ref;
}

inline SurfaceSeries& surf(std::span<const double> x_grid,
                           std::span<const double> y_grid,
                           std::span<const double> z_values)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.surface(x_grid, y_grid, z_values);
    ax.auto_fit();
    return ref;
}

/// Mesh plot.
inline MeshSeries& mesh(std::span<const float> vertices, std::span<const uint32_t> indices)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.mesh(vertices, indices);
    ax.auto_fit();
    return ref;
}

inline MeshSeries& mesh(std::span<const double> vertices, std::span<const uint32_t> indices)
{
    auto& ax  = detail::easy_state().ensure_axes3d();
    auto& ref = ax.mesh(vertices, indices);
    ax.auto_fit();
    return ref;
}

/// Create an empty 3D shape series. Add shapes with .box(), .sphere(), .cylinder(), etc.
inline ShapeSeries3D& shapes3d()
{
    return detail::easy_state().ensure_axes3d().shapes3d();
}

// ─── Axes Configuration (applies to current axes) ───────────────────────────

/// Set x-axis limits of the current axes.
inline void xlim(double min, double max)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->xlim(min, max);
    else
        s.ensure_axes().xlim(min, max);
}

/// Set y-axis limits of the current axes.
inline void ylim(double min, double max)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->ylim(min, max);
    else
        s.ensure_axes().ylim(min, max);
}

/// Set z-axis limits of the current 3D axes.
inline void zlim(double min, double max)
{
    detail::easy_state().ensure_axes3d().zlim(min, max);
}

/// Set the title of the current axes.
inline void title(const std::string& t)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->title(t);
    else
        s.ensure_axes().title(t);
}

/// Set the x-axis label of the current axes.
inline void xlabel(const std::string& lbl)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->xlabel(lbl);
    else
        s.ensure_axes().xlabel(lbl);
}

/// Set the y-axis label of the current axes.
inline void ylabel(const std::string& lbl)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->ylabel(lbl);
    else
        s.ensure_axes().ylabel(lbl);
}

/// Set the z-axis label of the current 3D axes.
inline void zlabel(const std::string& lbl)
{
    detail::easy_state().ensure_axes3d().zlabel(lbl);
}

/// Show or hide grid lines on the current axes.
inline void grid(bool enabled = true)
{
    auto& s = detail::easy_state();
    if (s.current_ax3d)
        s.current_ax3d->grid(enabled);
    else
        s.ensure_axes().grid(enabled);
}

/// Set the visible streaming buffer length (in seconds) for current 2D axes.
/// While enabled, x/y limits follow the latest data window automatically.
inline void presented_buffer(float seconds)
{
    detail::easy_state().ensure_axes().presented_buffer(seconds);
}

/// Show the legend of the current figure at the given position.
/// The default, LegendPosition::Best, picks the corner that covers the least data.
inline void legend(LegendPosition pos = LegendPosition::Best)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.current_fig->legend().position = pos;
    s.current_fig->legend().visible  = true;
}

// ─── Real-Time / Animation ──────────────────────────────────────────────────

/// Register a per-frame update callback. Called with (dt, elapsed_seconds) as often as
/// the display shows a frame; on_update(fps, callback) sets another rate.
/// Use this to update data in real-time (e.g. live sensor streams, simulations).
///
///      auto& line = spectra::plot(x, y);
///      spectra::on_update([&](float dt, float t) {
///          for (int i = 0; i < N; ++i) y[i] = sin(x[i] + t);
///          line.set_y(y);
///          spectra::xlim(t - 10, t);  // sliding window
///      });
///      spectra::show();
///
inline void on_update(std::function<void(float dt, float elapsed)> callback)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.on_update_cb = std::move(callback);

    // Wire the animation callback on ALL figures so it fires regardless of
    // which tab is active.  The frame guard (on_update_frame_) ensures the
    // user callback executes at most once per frame tick — critical because
    // the multiproc loop fires anim_on_frame_ for every animated figure.
    auto on_frame_cb = [&s](Frame& f)
    {
        uint64_t fc = f.frame_number();
        if (fc == s.on_update_frame_)
            return;   // already fired this frame
        s.on_update_frame_ = fc;
        if (s.on_update_cb)
            s.on_update_cb(f.delta_time(), f.elapsed_seconds());
    };
    for (auto* fig : s.all_figures)
    {
        fig->animate().on_frame(on_frame_cb).play();
    }
}

/// Register per-frame update with explicit FPS target.
inline void on_update(float fps, std::function<void(float dt, float elapsed)> callback)
{
    auto& s = detail::easy_state();
    s.ensure_figure();
    s.on_update_cb = std::move(callback);

    auto on_frame_cb = [&s](Frame& f)
    {
        uint64_t fc = f.frame_number();
        if (fc == s.on_update_frame_)
            return;
        s.on_update_frame_ = fc;
        if (s.on_update_cb)
            s.on_update_cb(f.delta_time(), f.elapsed_seconds());
    };
    for (auto* fig : s.all_figures)
    {
        fig->animate().fps(fps).on_frame(on_frame_cb).play();
    }
}

// ─── Knobs (Interactive Parameters) ──────────────────────────────────────────
//
// Knobs are interactive controls that appear as a floating panel on the plot.
// When the user adjusts a knob, it changes a variable's value in real-time,
// triggering data recomputation via the on_update callback.
//
// Level 1: Define a knob, read its value in on_update:
//
//   auto& freq = spectra::knob("Frequency", 1.0f, 0.1f, 10.0f);
//   auto& line = spectra::plot(x, y);
//   spectra::on_update([&](float dt, float t) {
//       for (int i = 0; i < N; i++) y[i] = sin(freq.value * x[i]);
//       line.set_y(y);
//   });
//   spectra::show();
//
// Level 2: Per-knob callback (fires only when that knob changes):
//
//   spectra::knob("Amplitude", 1.0f, 0.0f, 5.0f, [&](float val) {
//       for (int i = 0; i < N; i++) y[i] = val * sin(x[i]);
//       line.set_y(y);
//   });
//
// Level 3: Other knob types:
//
//   spectra::knob_int("Harmonics", 3, 1, 10);
//   spectra::knob_bool("Show Grid", true);
//   spectra::knob_choice("Waveform", {"Sine", "Square", "Triangle"});
//

/// Add a float slider knob.  Returns reference to the Knob for reading .value.
inline Knob& knob(const std::string&         name,
                  float                      default_val,
                  float                      min_val,
                  float                      max_val,
                  std::function<void(float)> on_change = nullptr)
{
    return detail::easy_state()
        .knob_mgr.add_float(name, default_val, min_val, max_val, 0.0f, std::move(on_change));
}

/// Float knob with explicit step size.
inline Knob& knob(const std::string&         name,
                  float                      default_val,
                  float                      min_val,
                  float                      max_val,
                  float                      step,
                  std::function<void(float)> on_change = nullptr)
{
    return detail::easy_state()
        .knob_mgr.add_float(name, default_val, min_val, max_val, step, std::move(on_change));
}

/// Integer slider knob.
inline Knob& knob_int(const std::string&         name,
                      int                        default_val,
                      int                        min_val,
                      int                        max_val,
                      std::function<void(float)> on_change = nullptr)
{
    return detail::easy_state().knob_mgr.add_int(name,
                                                 default_val,
                                                 min_val,
                                                 max_val,
                                                 std::move(on_change));
}

/// Boolean checkbox knob.
inline Knob& knob_bool(const std::string&         name,
                       bool                       default_val = false,
                       std::function<void(float)> on_change   = nullptr)
{
    return detail::easy_state().knob_mgr.add_bool(name, default_val, std::move(on_change));
}

/// Choice dropdown knob.
inline Knob& knob_choice(const std::string&              name,
                         const std::vector<std::string>& choices,
                         int                             default_index = 0,
                         std::function<void(float)>      on_change     = nullptr)
{
    return detail::easy_state().knob_mgr.add_choice(name,
                                                    choices,
                                                    default_index,
                                                    std::move(on_change));
}

/// Set a global callback that fires whenever ANY knob value changes.
/// Useful for batch recomputation of plot data.
inline void on_knob_change(std::function<void()> callback)
{
    detail::easy_state().knob_mgr.set_on_any_change(std::move(callback));
}

/// Access the knob manager directly (for advanced use).
inline KnobManager& knobs()
{
    return detail::easy_state().knob_mgr;
}

// ─── Export ─────────────────────────────────────────────────────────────────
//
// save_png / save_svg / save_pdf / save_html write the file before they return: the
// figure is rendered alone (no window, no UI chrome), so a script that only
// saves never needs show().  Without a render device the request stays queued
// and is written when show() runs.  They return false if the request was
// rejected (empty path, missing or unwritable directory).

namespace detail
{
inline bool flush_export(bool queued)
{
    if (queued)
        easy_state().ensure_app().flush_exports();
    return queued;
}
}   // namespace detail

/// Save current figure as PNG (the figure only).  See Figure::save_png().
inline bool save_png(const std::string& path)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_png(path));
}

/// Save current figure as PNG with explicit resolution.
inline bool save_png(const std::string& path, uint32_t width, uint32_t height)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_png(path, width, height));
}

/// Save current figure as SVG.  Returns false if the request was rejected.
inline bool save_svg(const std::string& path)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_svg(path));
}

/// Save current figure as PNG with per-export options, e.g. {.theme = "light"}.
inline bool save_png(const std::string& path, const ExportOptions& options)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_png(path, options));
}

/// Save current figure as SVG with per-export options, e.g. {.theme = "light"}.
inline bool save_svg(const std::string& path, const ExportOptions& options)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_svg(path, options));
}

/// Save current figure as a vector PDF.  Returns false if the request was rejected.
inline bool save_pdf(const std::string& path)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_pdf(path));
}

/// Save current figure as PDF with per-export options, e.g. {.theme = "light"}.
inline bool save_pdf(const std::string& path, const ExportOptions& options)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_pdf(path, options));
}

/// Save current figure as one interactive HTML page.  See Figure::save_html().
inline bool save_html(const std::string& path)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_html(path));
}

/// Save current figure as HTML with per-export options, e.g. {.theme = "light"}.
inline bool save_html(const std::string& path, const ExportOptions& options)
{
    return detail::flush_export(detail::easy_state().ensure_figure().save_html(path, options));
}

/// Copy current figure to the system clipboard as a PNG image.
inline void copy_to_clipboard()
{
    detail::easy_state().ensure_figure().copy_to_clipboard();
}

/// Save the current figure to @p path right now, rendered offscreen: .png,
/// .svg or .pdf by the file extension (matplotlib's savefig).
///
/// Unlike save_png() / save_svg() / save_pdf(), which write the file when
/// show() runs, the file exists when this returns, and no window or display
/// is needed.  Files use the "light" theme unless ExportOptions::theme names
/// another.  Returns false (with the reason in the log) when nothing was
/// written.  See spectra::render_to_file().
inline bool savefig(const std::string& path, const ExportOptions& options = {})
{
    return render_to_file(detail::easy_state().ensure_figure(), path, options);
}

// ─── Show & Run ─────────────────────────────────────────────────────────────

/// Run the easy API without windows (servers, CI, containers): show() then
/// renders one offscreen frame, writes the files requested with save_png() /
/// save_svg() / save_pdf() and returns.  Call it before the first plot call;
/// returns false when it is too late (the easy-API app already exists).
/// The environment variable SPECTRA_HEADLESS=1 does the same without a code
/// change.
inline bool use_headless(bool headless = true)
{
    auto& s = detail::easy_state();
    if (s.app != nullptr)
        return s.app->is_headless() == headless;
    detail::headless_requested() = headless;
    return true;
}

/// Show all figures and enter the interactive event loop (blocking).
/// This is the last call in your program.  The figures' windows open here, not
/// on the plot calls.  Returns false when nothing was shown; the reason is
/// logged:
///  - Spectra could not initialize its render backend (e.g. no Vulkan driver):
///    no pending exports were written either;
///  - no window could be opened (no display): the pending exports were still
///    written offscreen.  Use use_headless() / SPECTRA_HEADLESS=1 when that is
///    intended; show() then returns true.
inline bool show()
{
    auto& s = detail::easy_state();
    s.ensure_app();
    bool ok = s.app->ok();

    // Transfer easy-API knobs into the App so the window UI context can pick them up.
    // The App stores a pointer to the easy-API KnobManager; the window init code
    // copies knobs into the per-window KnobManager at create_first_window_with_ui().
    s.app->set_knob_manager(&s.knob_mgr);

    s.app->run();
    ok = ok && !s.app->window_failed();
    s.reset();
    return ok;
}

// ─── Utility ────────────────────────────────────────────────────────────────

/// Get the current axes (2D). Returns nullptr if no axes created yet.
inline Axes* gca()
{
    return detail::easy_state().current_ax;
}

/// A second y axis on the right of the current axes, sharing its x axis
/// (matplotlib's twinx).  It becomes the current axes, so the next plot()
/// uses the right-hand y axis; subplot() switches back.
inline Axes& twinx()
{
    auto& s      = detail::easy_state();
    auto& twin   = s.ensure_axes().twinx();
    s.current_ax = &twin;
    return twin;
}

/// Get the current 3D axes. Returns nullptr if no 3D axes created yet.
inline Axes3D* gca3d()
{
    return detail::easy_state().current_ax3d;
}

/// Get the current figure. Returns nullptr if no figure created yet.
inline Figure* gcf()
{
    return detail::easy_state().current_fig;
}

/// Clear the current axes (remove all series).
inline void cla()
{
    auto& s = detail::easy_state();
    if (s.current_ax)
        s.current_ax->clear_series();
    if (s.current_ax3d)
        s.current_ax3d->clear_series();
}

}   // namespace spectra

#include <spectra/easy_interactive.hpp>
