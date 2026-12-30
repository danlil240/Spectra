/*
 * spectra_embed_c.h — C API for the Spectra Embedding Surface.
 *
 * This provides a pure-C interface to EmbedSurface, suitable for FFI
 * from Python (ctypes), Rust, C#, etc.
 *
 * Usage from C:
 *   SpectraEmbed* s = spectra_embed_create(800, 600);
 *   SpectraFigure* fig = spectra_embed_figure(s);
 *   SpectraAxes* ax = spectra_figure_subplot(fig, 1, 1, 1);
 *   float x[] = {0,1,2,3,4};
 *   float y[] = {0,1,4,9,16};
 *   spectra_axes_line(ax, x, y, 5, NULL);
 *   uint8_t* pixels = malloc(800 * 600 * 4);
 *   spectra_embed_render(s, pixels);
 *   spectra_embed_destroy(s);
 */

#ifndef SPECTRA_EMBED_C_H
#define SPECTRA_EMBED_C_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* Opaque handles.
     *
     * Figure, axes and series handles are owned by the SpectraEmbed they were
     * obtained from: they stay valid (from any thread, with the caller
     * serializing access) until spectra_embed_destroy() is called on that
     * surface. Asking for the same underlying object again returns the same
     * handle. No C API function lets a C++ exception escape: failures are
     * reported through the documented return values (NULL / 0), and
     * spectra_last_error() has the reason.  It is the only sign of a function
     * without a return value: one that cannot use an argument (a NULL, a series
     * of another kind, an unknown SPECTRA_* value, a NaN) leaves everything as
     * it is.  Every call empties it first. */
    typedef struct SpectraEmbed  SpectraEmbed;
    typedef struct SpectraFigure SpectraFigure;
    typedef struct SpectraAxes   SpectraAxes;
    typedef struct SpectraSeries SpectraSeries;
    typedef struct SpectraClient SpectraClient;

    /* ── Enumerations (mirror the C++ core) ──────────────────────────────── */

    /* LineStyle (spectra::LineStyle) */
    enum
    {
        SPECTRA_LINE_NONE         = 0,
        SPECTRA_LINE_SOLID        = 1,
        SPECTRA_LINE_DASHED       = 2,
        SPECTRA_LINE_DOTTED       = 3,
        SPECTRA_LINE_DASH_DOT     = 4,
        SPECTRA_LINE_DASH_DOT_DOT = 5
    };

    /* MarkerStyle (spectra::MarkerStyle) */
    enum
    {
        SPECTRA_MARKER_NONE           = 0,
        SPECTRA_MARKER_CIRCLE         = 1,
        SPECTRA_MARKER_PLUS           = 2,
        SPECTRA_MARKER_CROSS          = 3,
        SPECTRA_MARKER_STAR           = 4,
        SPECTRA_MARKER_SQUARE         = 5,
        SPECTRA_MARKER_DIAMOND        = 6,
        SPECTRA_MARKER_TRIANGLE_UP    = 7,
        SPECTRA_MARKER_TRIANGLE_DOWN  = 8,
        SPECTRA_MARKER_TRIANGLE_LEFT  = 9,
        SPECTRA_MARKER_TRIANGLE_RIGHT = 10
    };

    /* Bar orientation (spectra::BarOrientation) */
    enum
    {
        SPECTRA_BAR_VERTICAL   = 0,
        SPECTRA_BAR_HORIZONTAL = 1
    };

    /* Colormap (spectra::ColormapType) */
    enum
    {
        SPECTRA_CMAP_NONE      = 0,
        SPECTRA_CMAP_VIRIDIS   = 1,
        SPECTRA_CMAP_PLASMA    = 2,
        SPECTRA_CMAP_INFERNO   = 3,
        SPECTRA_CMAP_MAGMA     = 4,
        SPECTRA_CMAP_JET       = 5,
        SPECTRA_CMAP_COOLWARM  = 6,
        SPECTRA_CMAP_GRAYSCALE = 7,
        SPECTRA_CMAP_CIVIDIS   = 8,
        SPECTRA_CMAP_TURBO     = 9,
        SPECTRA_CMAP_TWILIGHT  = 10,
        SPECTRA_CMAP_RDBU      = 11,
        SPECTRA_CMAP_PUOR      = 12,
        SPECTRA_CMAP_HOT       = 13
    };

    /* Legend position (spectra::LegendPosition) */
    enum
    {
        SPECTRA_LEGEND_TOP_RIGHT     = 0,
        SPECTRA_LEGEND_TOP_LEFT      = 1,
        SPECTRA_LEGEND_BOTTOM_RIGHT  = 2,
        SPECTRA_LEGEND_BOTTOM_LEFT   = 3,
        SPECTRA_LEGEND_NONE          = 4,
        SPECTRA_LEGEND_BEST          = 5,
        SPECTRA_LEGEND_OUTSIDE_RIGHT = 6
    };

    /* Axis scale type (spectra::ScaleType) */
    enum
    {
        SPECTRA_SCALE_LINEAR = 0,
        SPECTRA_SCALE_LOG10  = 1,
        SPECTRA_SCALE_LOG2   = 2,
        SPECTRA_SCALE_SQRT   = 3
    };

    /* ── Lifecycle ─────────────────────────────────────────────────────────── */

    /* Create an embed surface with the given dimensions. Returns NULL on failure. */
    SpectraEmbed* spectra_embed_create(uint32_t width, uint32_t height);

    /* Create an embed surface with extended configuration.
     * theme        - theme name ("dark", "night", or "light"), or NULL for default.
     * dpi_scale    - DPI scale factor (1.0 = 96 DPI, 2.0 = Retina/HiDPI).
     * msaa         - MSAA samples (1 = no MSAA, 4 = 4x MSAA); a number the GPU
     *                does not have is lowered to one it has.
     * bg_alpha     - Background alpha (1.0 = opaque, 0.0 = transparent).
     * Returns NULL on failure.  An unknown theme is no failure: the surface has
     * the default one and spectra_last_error() says so. */
    SpectraEmbed* spectra_embed_create_ex(uint32_t    width,
                                          uint32_t    height,
                                          const char* theme,
                                          float       dpi_scale,
                                          uint32_t    msaa,
                                          float       bg_alpha);

    /* Full configuration struct mirroring spectra::EmbedConfig.
     * All boolean fields use int (0 = false, non-zero = true). */
    typedef struct SpectraEmbedConfig
    {
        uint32_t    width;
        uint32_t    height;
        uint32_t    msaa;
        float       dpi_scale;
        float       background_alpha;
        const char* theme; /* NULL → "night" */
        int         show_imgui_chrome;
        int         show_command_bar;
        int         show_status_bar;
        int         show_nav_rail;
        int         show_inspector;
        int         show_legend;
        int         show_crosshair;
    } SpectraEmbedConfig;

    /* Initialize a SpectraEmbedConfig with library defaults. */
    void spectra_embed_config_default(SpectraEmbedConfig* cfg);

    /* Create an embed surface from a full configuration struct.
     * Returns NULL on failure or if cfg is NULL. */
    SpectraEmbed* spectra_embed_create_config(const SpectraEmbedConfig* in);

    /* Destroy an embed surface and free all resources. */
    void spectra_embed_destroy(SpectraEmbed* s);

    /* Returns 1 if the surface is valid, 0 otherwise. */
    int spectra_embed_is_valid(const SpectraEmbed* s);

    /* Why the last call on this thread failed (empty string if it did not). */
    const char* spectra_last_error(void);
    void        spectra_clear_last_error(void);

    /* ── Figure management ─────────────────────────────────────────────────── */

    /* Create a new figure. Returns NULL on failure.  The first one of a surface
     * is active, that is drawn and gets the input; show a later one with
     * spectra_embed_set_active_figure(). */
    SpectraFigure* spectra_embed_figure(SpectraEmbed* s);

    /* Get the active figure. Returns NULL if none. */
    SpectraFigure* spectra_embed_active_figure(SpectraEmbed* s);

    /* Show another figure of this surface. Returns 1 on success, 0 if the figure
     * is NULL or of another surface. */
    int spectra_embed_set_active_figure(SpectraEmbed* s, SpectraFigure* fig);

    /* ── Axes management ───────────────────────────────────────────────────── */

    /* Create a subplot (1-based indexing). Returns NULL on failure. */
    SpectraAxes* spectra_figure_subplot(SpectraFigure* fig, int rows, int cols, int index);

    /* Create a 3D subplot (1-based indexing). Returns NULL on failure. */
    SpectraAxes* spectra_figure_subplot3d(SpectraFigure* fig, int rows, int cols, int index);

    /* ── Series creation ───────────────────────────────────────────────────── */

    /* Values are absolute.  A float holds about 7 digits: use the _f64 forms for
     * larger ones, such as Unix times. */

    /* Add a line series. label can be NULL. Returns NULL on failure. */
    SpectraSeries* spectra_axes_line(SpectraAxes* ax,
                                     const float* x,
                                     const float* y,
                                     uint32_t     count,
                                     const char*  label);

    /* Add a scatter series. label can be NULL. Returns NULL on failure. */
    SpectraSeries* spectra_axes_scatter(SpectraAxes* ax,
                                        const float* x,
                                        const float* y,
                                        uint32_t     count,
                                        const char*  label);

    SpectraSeries* spectra_axes_line_f64(SpectraAxes*  ax,
                                         const double* x,
                                         const double* y,
                                         uint32_t      count,
                                         const char*   label);
    SpectraSeries* spectra_axes_scatter_f64(SpectraAxes*  ax,
                                            const double* x,
                                            const double* y,
                                            uint32_t      count,
                                            const char*   label);

    /* ── Series data update ────────────────────────────────────────────────── */

    /* Update X data for an existing series. */
    void spectra_series_set_x(SpectraSeries* s, const float* x, uint32_t count);

    /* Update Y data for an existing series. */
    void spectra_series_set_y(SpectraSeries* s, const float* y, uint32_t count);

    /* Update both X and Y data atomically (no intermediate mismatch). */
    void spectra_series_set_data(SpectraSeries* s, const float* x, const float* y, uint32_t count);

    /* The same with double values. */
    void spectra_series_set_x_f64(SpectraSeries* s, const double* x, uint32_t count);
    void spectra_series_set_y_f64(SpectraSeries* s, const double* y, uint32_t count);
    void spectra_series_set_data_f64(SpectraSeries* s,
                                     const double*  x,
                                     const double*  y,
                                     uint32_t       count);

    /* ── Series styling ─────────────────────────────────────────── */

    /* Set series RGBA color (components in [0,1]). */
    void spectra_series_set_color(SpectraSeries* s, float r, float g, float b, float a);
    /* Set overall series opacity [0,1]. */
    void spectra_series_set_opacity(SpectraSeries* s, float v);
    /* Set line width in pixels (line / 3D-line series). */
    void spectra_series_set_line_width(SpectraSeries* s, float v);
    /* Set marker size in pixels. */
    void spectra_series_set_marker_size(SpectraSeries* s, float v);
    /* Set marker style (SPECTRA_MARKER_*). */
    void spectra_series_set_marker_style(SpectraSeries* s, int style);
    /* Set line style (SPECTRA_LINE_*). */
    void spectra_series_set_line_style(SpectraSeries* s, int style);
    /* Set series legend label. */
    void spectra_series_set_label(SpectraSeries* s, const char* label);

    /* ── Series streaming helpers ──────────────────────────────── */

    /* Append a single (x,y) point to a line/scatter series. */
    void spectra_series_append_xy(SpectraSeries* s, float x, float y);
    /* Append a batch of points to a line/scatter series. */
    void spectra_series_append_data(SpectraSeries* s,
                                    const float*   x,
                                    const float*   y,
                                    uint32_t       count);
    /* The same with double values. */
    void spectra_series_append_xy_f64(SpectraSeries* s, double x, double y);
    void spectra_series_append_data_f64(SpectraSeries* s,
                                        const double*  x,
                                        const double*  y,
                                        uint32_t       count);
    /* Configure a ring-buffer capacity (max retained points). 0 = unbounded.
     * When exceeded by appends, the oldest points are dropped. */
    void spectra_series_set_capacity(SpectraSeries* s, uint32_t max_points);
    /* Remove all data points from a line/scatter series. */
    void spectra_series_clear(SpectraSeries* s);

    /* ── Bar series options ────────────────────────────────────── */

    void spectra_series_set_bar_width(SpectraSeries* s, float width);
    void spectra_series_set_bar_baseline(SpectraSeries* s, float baseline);
    void spectra_series_set_bar_orientation(SpectraSeries* s, int orientation);
    void spectra_series_set_bar_gradient(SpectraSeries* s, int enabled);
    /* Radius of the corners at the end of each bar, in pixels (0 = square). */
    void spectra_series_set_bar_corner_radius(SpectraSeries* s, float radius);

    /* ── Histogram series options ──────────────────────────────── */

    void spectra_series_set_histogram_bins(SpectraSeries* s, int bins);
    void spectra_series_set_histogram_cumulative(SpectraSeries* s, int enabled);
    void spectra_series_set_histogram_density(SpectraSeries* s, int enabled);
    void spectra_series_set_histogram_gradient(SpectraSeries* s, int enabled);

    /* ── 3D series ─────────────────────────────────────────────── */

    /* Add a 3D line series to a 3D axes. label can be NULL. */
    SpectraSeries* spectra_axes3d_line(SpectraAxes* ax,
                                       const float* x,
                                       const float* y,
                                       const float* z,
                                       uint32_t     count,
                                       const char*  label);

    /* Add a 3D scatter series to a 3D axes. label can be NULL. */
    SpectraSeries* spectra_axes3d_scatter(SpectraAxes* ax,
                                          const float* x,
                                          const float* y,
                                          const float* z,
                                          uint32_t     count,
                                          const char*  label);

    /* Add a 3D surface from grid vectors. x_grid has nx entries, y_grid has ny
     * entries, z_values is row-major with nx*ny entries. label can be NULL. */
    SpectraSeries* spectra_axes3d_surf(SpectraAxes* ax,
                                       const float* x_grid,
                                       uint32_t     nx,
                                       const float* y_grid,
                                       uint32_t     ny,
                                       const float* z_values,
                                       const char*  label);

    /* Update Z data for a 3D line/scatter series. */
    void spectra_series_set_z(SpectraSeries* s, const float* z, uint32_t count);

    /* The same with double values, for positions far from zero such as map
     * coordinates in metres. */
    SpectraSeries* spectra_axes3d_line_f64(SpectraAxes*  ax,
                                           const double* x,
                                           const double* y,
                                           const double* z,
                                           uint32_t      count,
                                           const char*   label);
    SpectraSeries* spectra_axes3d_scatter_f64(SpectraAxes*  ax,
                                              const double* x,
                                              const double* y,
                                              const double* z,
                                              uint32_t      count,
                                              const char*   label);
    SpectraSeries* spectra_axes3d_surf_f64(SpectraAxes*  ax,
                                           const double* x_grid,
                                           uint32_t      nx,
                                           const double* y_grid,
                                           uint32_t      ny,
                                           const double* z_values,
                                           const char*   label);
    void           spectra_series_set_z_f64(SpectraSeries* s, const double* z, uint32_t count);

    /* Set colormap (SPECTRA_CMAP_*) — applies to surface series. */
    void spectra_series_set_colormap(SpectraSeries* s, int colormap);

    /* Set colormap value range — applies to surface series. */
    void spectra_series_set_colormap_range(SpectraSeries* s, float min_val, float max_val);

    /* Set the colormap by matplotlib name ("viridis", "cividis", "RdBu", "turbo_r",
     * ...; case-insensitive, "_r" reverses) on a scatter, surface, image or
     * contour series.  Returns 1 on success, 0 for an unknown name or series. */
    int spectra_series_set_colormap_name(SpectraSeries* s, const char* name);

    /* Reverse (1) or restore (0) the colormap of a scatter, surface, image or
     * contour series. */
    void spectra_series_set_colormap_reversed(SpectraSeries* s, int reversed);

    /* ── Rendering ─────────────────────────────────────────────────────────── */

    /* Render one frame to RGBA buffer. Buffer must be width*height*4 bytes.
     * Colour is not premultiplied (matters for a background alpha below 1).
     * Returns 1 on success, 0 on failure. */
    int spectra_embed_render(SpectraEmbed* s, uint8_t* out_rgba);

    /* Resize the surface. Returns 1 on success, 0 on failure: it keeps its size
     * then. */
    int spectra_embed_resize(SpectraEmbed* s, uint32_t width, uint32_t height);

    /* Render the current frame directly to a PNG file. Returns 1 on success. */
    int spectra_embed_render_png(SpectraEmbed* s, const char* path);

    /* Get current dimensions. */
    uint32_t spectra_embed_width(const SpectraEmbed* s);
    uint32_t spectra_embed_height(const SpectraEmbed* s);

    /* ── Input forwarding ──────────────────────────────────────────────────── */

    void spectra_embed_mouse_move(SpectraEmbed* s, float x, float y);
    void spectra_embed_mouse_button(SpectraEmbed* s,
                                    int           button,
                                    int           action,
                                    int           mods,
                                    float         x,
                                    float         y);
    void spectra_embed_scroll(SpectraEmbed* s, float dx, float dy, float cx, float cy);
    void spectra_embed_key(SpectraEmbed* s, int key, int action, int mods);
    void spectra_embed_char(SpectraEmbed* s, unsigned int codepoint);

    /* Advance animations by dt seconds. */
    void spectra_embed_update(SpectraEmbed* s, float dt);

    /* Get/set background alpha (1.0 = opaque, 0.0 = transparent). */
    void  spectra_embed_set_background_alpha(SpectraEmbed* s, float alpha);
    float spectra_embed_get_background_alpha(const SpectraEmbed* s);

    /* ── Display configuration ────────────────────────────────────────────── */

    /* Set DPI scale factor (1.0 = 96 DPI, 2.0 = Retina/HiDPI): framebuffer
     * pixels per logical pixel.  The plot is laid out at width/scale x
     * height/scale and drawn scale times larger, so text, tick length and line
     * widths scale with it.  Input coordinates stay in framebuffer pixels. */
    void spectra_embed_set_dpi_scale(SpectraEmbed* s, float scale);

    /* Get current DPI scale factor. */
    float spectra_embed_get_dpi_scale(const SpectraEmbed* s);

    /* Data coordinates under the pointer (last mouse move/button), when it is
     * over a 2D axes.  Returns 1 and writes *x / *y, else returns 0. */
    int spectra_embed_get_cursor_data(const SpectraEmbed* s, double* x, double* y);

    /* ── Theme & UI chrome ────────────────────────────────────────────────── */

    /* Set theme by name, such as "dark", "night" or "light". */
    void spectra_embed_set_theme(SpectraEmbed* s, const char* theme);

    /* Show/hide UI chrome elements (requires ImGui build).
     * State is always stored and applied to the live LayoutManager when present. */
    void spectra_embed_set_show_command_bar(SpectraEmbed* s, int visible);
    void spectra_embed_set_show_status_bar(SpectraEmbed* s, int visible);
    void spectra_embed_set_show_nav_rail(SpectraEmbed* s, int visible);
    void spectra_embed_set_show_inspector(SpectraEmbed* s, int visible);
    void spectra_embed_set_show_legend(SpectraEmbed* s, int visible);
    void spectra_embed_set_show_crosshair(SpectraEmbed* s, int visible);

    /* Query current UI chrome visibility (returns 0/1). */
    int spectra_embed_is_command_bar_visible(const SpectraEmbed* s);
    int spectra_embed_is_status_bar_visible(const SpectraEmbed* s);
    int spectra_embed_is_nav_rail_visible(const SpectraEmbed* s);
    int spectra_embed_is_inspector_visible(const SpectraEmbed* s);
    int spectra_embed_is_legend_visible(const SpectraEmbed* s);
    int spectra_embed_is_crosshair_visible(const SpectraEmbed* s);

    /* ── Animation & live data ──────────────────────────────────── */

    /* Frame callback invoked inside spectra_embed_update(dt) with the elapsed
     * time and the delta of the current step. user_data is passed through. */
    typedef void (*SpectraFrameCb)(SpectraEmbed* s, float time_sec, float dt_sec, void* user_data);
    void spectra_embed_set_on_frame(SpectraEmbed* s, SpectraFrameCb cb, void* user_data);
    void spectra_embed_clear_on_frame(SpectraEmbed* s);

    /* Redraw callback invoked when Spectra requests a repaint: after input, a
     * change to the surface, and from spectra_embed_update() while something
     * animates.  Requests made inside the callback are reported by calling it
     * again when it returns, never inside it.  Not called for data or axes that
     * the host changes itself. */
    typedef void (*SpectraRedrawCb)(void* user_data);
    void spectra_embed_set_redraw_callback(SpectraEmbed* s, SpectraRedrawCb cb, void* user_data);

    /* Drive the frame callback over a fixed duration at the given fps.
     * Calls spectra_embed_update() internally; pass duration <= 0 for a single
     * step. Returns the number of frames stepped. */
    int spectra_embed_animation_play(SpectraEmbed* s, float fps, float duration_sec);
    /* Stop a running animation loop and clear the elapsed timeline. */
    void spectra_embed_animation_stop(SpectraEmbed* s);

    /* ── Interactive event callbacks ────────────────────────────── */

    /* Fired when the user selects a concrete data point (left-click near it). */
    typedef void (*SpectraPointSelectedCb)(int    axes_index,
                                           int    series_index,
                                           size_t point_index,
                                           double x,
                                           double y,
                                           void*  user_data);
    /* Fired when the user selects a series (left-click near it). */
    typedef void (*SpectraSeriesSelectedCb)(int axes_index, int series_index, void* user_data);
    /* Fired when the hovered/nearest data point changes. series_index < 0 means
     * the cursor moved away from any series. */
    typedef void (*SpectraHoverCb)(int    axes_index,
                                   int    series_index,
                                   size_t point_index,
                                   double x,
                                   double y,
                                   void*  user_data);
    /* Fired when the visible data range (xlim/ylim) of the active axes changes. */
    typedef void (
        *SpectraViewChangedCb)(double xmin, double xmax, double ymin, double ymax, void* user_data);

    /* Register interactive callbacks. Pass NULL cb to clear. Point/series/hover
     * callbacks require the ImGui chrome build (show_imgui_chrome). */
    void spectra_embed_set_on_point_selected(SpectraEmbed*          s,
                                             SpectraPointSelectedCb cb,
                                             void*                  user_data);
    void spectra_embed_set_on_series_selected(SpectraEmbed*           s,
                                              SpectraSeriesSelectedCb cb,
                                              void*                   user_data);
    void spectra_embed_set_on_hover(SpectraEmbed* s, SpectraHoverCb cb, void* user_data);
    void spectra_embed_set_on_view_changed(SpectraEmbed*        s,
                                           SpectraViewChangedCb cb,
                                           void*                user_data);

    /* ── Axes configuration ───────────────────────────────────────────────── */

    /* Set axis labels. */
    void spectra_axes_set_xlabel(SpectraAxes* ax, const char* label);
    void spectra_axes_set_ylabel(SpectraAxes* ax, const char* label);
    void spectra_axes_set_title(SpectraAxes* ax, const char* title);

    /* Set/get axis limits (manual zoom). Getters return 1 on success, 0 on failure. */
    void spectra_axes_set_xlim(SpectraAxes* ax, float min, float max);
    void spectra_axes_set_ylim(SpectraAxes* ax, float min, float max);
    void spectra_axes_set_xlim_f64(SpectraAxes* ax, double min, double max);
    void spectra_axes_set_ylim_f64(SpectraAxes* ax, double min, double max);
    int  spectra_axes_get_xlim(const SpectraAxes* ax, double* out_min, double* out_max);
    int  spectra_axes_get_ylim(const SpectraAxes* ax, double* out_min, double* out_max);

    /* Enable/disable grid. */
    void spectra_axes_set_grid(SpectraAxes* ax, int enabled);

    /* Show/hide the axes border rectangle. */
    void spectra_axes_show_border(SpectraAxes* ax, int enabled);

    /* Trigger auto-fit so axes limits are reset to encompass all data. */
    void spectra_axes_auto_fit(SpectraAxes* ax);

    /* Set axis scale type (SPECTRA_SCALE_*). */
    void spectra_axes_set_xscale(SpectraAxes* ax, int scale_type);
    void spectra_axes_set_yscale(SpectraAxes* ax, int scale_type);

    /* ── Text annotations (2D axes) ───────────────────────────────────────── */

    /* Horizontal / vertical text alignment (spectra::TextAnnotation::HAlign / VAlign). */
    enum
    {
        SPECTRA_HALIGN_LEFT   = 0,
        SPECTRA_HALIGN_CENTER = 1,
        SPECTRA_HALIGN_RIGHT  = 2
    };
    enum
    {
        SPECTRA_VALIGN_TOP    = 0,
        SPECTRA_VALIGN_MIDDLE = 1,
        SPECTRA_VALIGN_BOTTOM = 2
    };

    /* Place text with its anchor at data coordinates (x, y) (left-aligned,
     * sitting above the anchor, theme text colour). Returns the annotation's
     * index on the axes (>= 0), or -1 on failure (NULL/3D axes, NULL text). */
    int spectra_axes_text(SpectraAxes* ax, float x, float y, const char* text);

    /* Place text centred at (text_x, text_y) with an arrow pointing to (x, y).
     * Returns the annotation index, or -1 on failure. */
    int spectra_axes_annotate(SpectraAxes* ax,
                              const char*  text,
                              float        x,
                              float        y,
                              float        text_x,
                              float        text_y);

    /* Number of text annotations on the axes (0 for NULL/3D axes). */
    int spectra_axes_annotation_count(SpectraAxes* ax);

    /* Style annotation `index` (as returned by spectra_axes_text/annotate).
     * Out-of-range indices are ignored. font_size <= 0 restores the default. */
    void spectra_axes_annotation_set_color(SpectraAxes* ax,
                                           int          index,
                                           float        r,
                                           float        g,
                                           float        b,
                                           float        a);
    void spectra_axes_annotation_set_font_size(SpectraAxes* ax, int index, float font_size);
    void spectra_axes_annotation_set_bold(SpectraAxes* ax, int index, int enabled);
    /* halign: SPECTRA_HALIGN_*, valign: SPECTRA_VALIGN_*. */
    void spectra_axes_annotation_set_align(SpectraAxes* ax, int index, int halign, int valign);
    void spectra_axes_annotation_set_visible(SpectraAxes* ax, int index, int visible);

    /* Remove every text annotation from the axes. */
    void spectra_axes_clear_annotations(SpectraAxes* ax);

    /* ── Legend control ─────────────────────────────────────────── */

    /* Show/hide the legend on the figure that owns these axes. */
    void spectra_axes_show_legend(SpectraAxes* ax, int visible);
    /* Set legend position (SPECTRA_LEGEND_*). */
    void spectra_axes_set_legend_position(SpectraAxes* ax, int position);

    /* Add a histogram series. label can be NULL. Returns NULL on failure. */
    SpectraSeries* spectra_axes_histogram(SpectraAxes* ax,
                                          const float* values,
                                          uint32_t     count,
                                          int          bins,
                                          const char*  label);

    /* Add a bar series. label can be NULL. Returns NULL on failure. */
    SpectraSeries* spectra_axes_bar(SpectraAxes* ax,
                                    const float* positions,
                                    const float* heights,
                                    uint32_t     count,
                                    const char*  label);

    /* Add a stem series. label can be NULL. Returns NULL on failure. */
    SpectraSeries* spectra_axes_stem(SpectraAxes* ax,
                                     const float* x,
                                     const float* y,
                                     uint32_t     count,
                                     const char*  label);
    /* ── Scatter colormap ──────────────────────────────────────── */

    /* Set per-point color values for a scatter series.  Each value is mapped
     * through the active colormap (default: Viridis) to produce per-point colors.
     * They show while there is one per point; a count of 0 removes them. */
    void spectra_series_set_scatter_colors(SpectraSeries* s, const float* values, uint32_t count);

    /* Set the colormap type for a scatter series (SPECTRA_CMAP_*). */
    void spectra_series_set_scatter_colormap(SpectraSeries* s, int colormap);

    /* Set the colormap value range for a scatter series. */
    void spectra_series_set_scatter_colormap_range(SpectraSeries* s, float min_val, float max_val);
    /* ── Figure configuration ─────────────────────────────────────────────── */

    /* Set figure title. */
    void spectra_figure_set_title(SpectraFigure* fig, const char* title);

    /* ── Any property ─────────────────────────────────────────────────────── */

    /* Every property Spectra saves, by name, also those without a function
     * above.  docs/python_properties.md lists the names, types and defaults.
     *
     *   spectra_set_float(spectra_axes_node(ax), "tick_length", 8);
     *   spectra_set_string(spectra_figure_node(fig), "legend_position", "TopLeft");
     *
     * All return 1, or 0 with nothing changed when the node or its handle is
     * NULL, has no such property, or the value does not fit the property's type
     * or range (spectra_last_error() says which). */

    /* What a property belongs to.  Make one with the functions below; it is a
     * plain value, valid as long as its handle. */
    typedef struct SpectraNode
    {
        void* handle;
        int   type;
        int   index;
    } SpectraNode;

    SpectraNode spectra_figure_node(SpectraFigure* fig);
    SpectraNode spectra_axes_node(SpectraAxes* ax);
    SpectraNode spectra_annotation_node(SpectraAxes* ax, int index);
    /* The properties of every series and those of its type. */
    SpectraNode spectra_series_node(SpectraSeries* s);

    int spectra_set_bool(SpectraNode node, const char* name, int value);
    int spectra_set_int(SpectraNode node, const char* name, int64_t value);
    int spectra_set_float(SpectraNode node, const char* name, double value);
    /* A string, or the name of an enum's value. */
    int spectra_set_string(SpectraNode node, const char* name, const char* value);
    int spectra_set_color(SpectraNode node, const char* name, float r, float g, float b, float a);
    /* Back to the default; for limits, ticks and the like, to automatic. */
    int spectra_set_default(SpectraNode node, const char* name);

    /* Several properties at once, or one of another type: the property IDs and a
     * FlatBuffers buffer of the node's table in src/doc/schema/doc_state.fbs that
     * holds them.  own_table: 1 for the series type's own table, else 0. */
    int spectra_set_state(SpectraNode     node,
                          int             own_table,
                          const uint16_t* props,
                          size_t          count,
                          const uint8_t*  state,
                          size_t          size);

    /* The name of that table ("AxesState"); NULL for a bad node. */
    const char* spectra_node_table(SpectraNode node, int own_table);

    /* The figure with all its properties and without samples, as a FigureDoc
     * buffer of the same schema.  Release it with spectra_client_free_reply(). */
    uint8_t* spectra_figure_document(SpectraFigure* fig, size_t* size);

    /* ── Easy Render API ───────────────────────────────────────────────────── */
    /* One-call offscreen rendering. No surface/figure/axes management needed. */
    /* Caller must free returned buffer with spectra_free_pixels().            */

    /* Render a line plot to RGBA pixels. Returns pixel buffer (width*height*4).
     * out_width and out_height are set to the rendered dimensions.
     * Returns NULL on failure. Caller must call spectra_free_pixels(). */
    uint8_t* spectra_render_line(const float* x,
                                 const float* y,
                                 uint32_t     count,
                                 uint32_t     width,
                                 uint32_t     height,
                                 uint32_t*    out_width,
                                 uint32_t*    out_height);

    /* Render a scatter plot to RGBA pixels. Same semantics as spectra_render_line. */
    uint8_t* spectra_render_scatter(const float* x,
                                    const float* y,
                                    uint32_t     count,
                                    uint32_t     width,
                                    uint32_t     height,
                                    uint32_t*    out_width,
                                    uint32_t*    out_height);

    /* Render a line plot and save directly to PNG. Returns 1 on success. */
    int spectra_render_line_png(const float* x,
                                const float* y,
                                uint32_t     count,
                                uint32_t     width,
                                uint32_t     height,
                                const char*  path);

    /* Render a scatter plot and save directly to PNG. Returns 1 on success. */
    int spectra_render_scatter_png(const float* x,
                                   const float* y,
                                   uint32_t     count,
                                   uint32_t     width,
                                   uint32_t     height,
                                   const char*  path);

    /* Free a pixel buffer returned by spectra_render_*() functions. */
    void spectra_free_pixels(uint8_t* pixels);

    /* ── In-process client ─────────────────────────────────────────────────── */

    /* What spectra-backend does for one Python or Rust client, inside the calling
     * process: the same messages, on figures of its own.  No window can be shown
     * and there are no topics; such requests are answered with error 501. */

    /* Returns NULL on failure (see spectra_last_error()). */
    SpectraClient* spectra_client_create(void);
    void           spectra_client_destroy(SpectraClient* client);

    /* Handles one message (header and payload as on the socket) and returns the
     * answers, one after the other in the same form, in a buffer to release with
     * spectra_client_free_reply().  *reply_size is its size, 0 when there is no
     * answer.  Returns NULL when `message` is not one whole message.
     * May be called from any thread; one request runs at a time. */
    uint8_t* spectra_client_request(SpectraClient* client,
                                    const uint8_t* message,
                                    size_t         size,
                                    size_t*        reply_size);
    void     spectra_client_free_reply(uint8_t* reply);

    /* ── Constants ─────────────────────────────────────────────────────────── */

#define SPECTRA_MOUSE_LEFT   0
#define SPECTRA_MOUSE_RIGHT  1
#define SPECTRA_MOUSE_MIDDLE 2

#define SPECTRA_ACTION_RELEASE 0
#define SPECTRA_ACTION_PRESS   1

#define SPECTRA_MOD_SHIFT   0x0001
#define SPECTRA_MOD_CONTROL 0x0002
#define SPECTRA_MOD_ALT     0x0004

#define SPECTRA_KEY_ESCAPE 256
#define SPECTRA_KEY_R      82
#define SPECTRA_KEY_G      71
#define SPECTRA_KEY_A      65
#define SPECTRA_KEY_S      83

#ifdef __cplusplus
}
#endif

#endif /* SPECTRA_EMBED_C_H */
