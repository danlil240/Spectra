#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <spectra/axes.hpp>
#include <optional>
#include <spectra/fwd.hpp>
#include <spectra/style.hpp>
#include <spectra/window_defaults.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

/// @brief Initial size of a Figure in pixels.
struct FigureConfig
{
    /// Figure width in pixels.
    uint32_t width = DEFAULT_WINDOW_WIDTH;
    /// Figure height in pixels.
    uint32_t height = DEFAULT_WINDOW_HEIGHT;
};

/// @brief Where the legend of each axes is drawn.
enum class LegendPosition
{
    TopRight,
    TopLeft,
    BottomRight,
    BottomLeft,
    None,
    Best,           // Corner with the least overlap with plotted data (default)
    OutsideRight,   // Right of the axes, top-aligned; the plot area shrinks to make room
};

/// @brief Legend placement and appearance for a Figure.
struct LegendConfig
{
    LegendPosition position  = LegendPosition::Best;
    bool           visible   = true;
    float          font_size = 0.0f;   ///< 0 = use default from font
    /// Legend fill.  Used when has_bg_color is true or its RGB is not black;
    /// otherwise (the default) the theme's legend colour is used.
    Color bg_color = {};
    /// Legend border.  Same rule as bg_color, with has_border_color.
    Color border_color = {};
    float padding      = 8.0f;
    /// Set to use bg_color / border_color even when it is pure black, which is
    /// otherwise read as "unset" for backward compatibility.
    bool has_bg_color     = false;
    bool has_border_color = false;

    /// True when the legend fill comes from bg_color rather than the theme.
    constexpr bool uses_bg_color() const
    {
        return has_bg_color || bg_color.r != 0.0f || bg_color.g != 0.0f || bg_color.b != 0.0f;
    }
    /// True when the legend border comes from border_color rather than the theme.
    constexpr bool uses_border_color() const
    {
        return has_border_color || border_color.r != 0.0f || border_color.g != 0.0f
               || border_color.b != 0.0f;
    }
};

/// @brief Which subplots of a Figure share an axis (Figure::share_x() / share_y()),
/// like matplotlib's ``subplots(sharex=...)``.
enum class ShareAxes : uint8_t
{
    None = 0,   ///< Every axes has its own limits (default)
    All  = 1,   ///< All 2D axes of the figure share the axis
    Row  = 2,   ///< Axes in the same grid row share the axis
    Col  = 3,   ///< Axes in the same grid column share the axis
};

/// @brief Figure background colour, outer margins and subplot spacing (pixels).
///
/// The margins are kept around the whole subplot grid; @ref subplot_hgap /
/// @ref subplot_vgap separate neighbouring plot areas.  With
/// @ref constrained_layout (default) the margins and gaps are minimums: they
/// grow so tick labels, axis labels and titles fit without overlapping a
/// neighbouring subplot or leaving the figure.
struct FigureStyle
{
    /// Figure background, used only when @ref background_override is true.
    Color background = colors::white;
    /// When false (default) the figure follows the active theme's canvas colour.
    bool  background_override = false;
    float margin_top          = 40.0f;
    float margin_bottom       = 60.0f;
    float margin_left         = 70.0f;
    float margin_right        = 20.0f;
    float subplot_hgap        = 40.0f;
    float subplot_vgap        = 50.0f;
    float min_subplot_height  = 150.0f;   ///< Minimum pixel height per subplot row
    /// Size margins and gaps from the measured labels (see above).  When false the
    /// grid uses the margins and gaps exactly.
    bool constrained_layout = true;
    /// Data palette for this figure's auto-coloured series (e.g. "colorblind");
    /// empty (default) follows the app's palette selection.
    std::string palette;
};

/// @brief Fluent builder that configures and starts a per-frame animation on a Figure.
///
/// Obtain one from Figure::animate():
/// @code
/// fig.animate().on_frame([&](spectra::Frame& f) { /* update data */ }).play();
/// @endcode
class AnimationBuilder
{
   public:
    /// @brief The rate of the display the window is on (60 fps in a recording).
    static constexpr float DISPLAY_RATE = 0.0f;

    /// @brief Create a builder bound to @p fig.
    explicit AnimationBuilder(Figure& fig);

    /// @brief Target frame rate in frames per second (default @ref DISPLAY_RATE).
    AnimationBuilder& fps(float target_fps);
    /// @brief Animation length in seconds; 0 is endless.  At its end a window
    /// stays open and shows the last frame; a headless app ends.
    AnimationBuilder& duration(float seconds);
    /// @brief Callback invoked once per frame before rendering.
    AnimationBuilder& on_frame(std::function<void(Frame&)> callback);
    /// @brief Restart the timeline when @ref duration is reached.
    AnimationBuilder& loop(bool enabled);

    /// @brief Start the animation in an interactive window.
    void play();
    /// @brief Render the animation offscreen and encode it with ffmpeg to
    /// @p output_path: .mp4, .mov, .mkv, .webm or .gif.  App::recording_failed()
    /// tells whether it worked.
    void record(const std::string& output_path);

   private:
    Figure&                     figure_;
    float                       target_fps_ = DISPLAY_RATE;
    float                       duration_   = 0.0f;   ///< 0 = indefinite
    bool                        loop_       = false;
    std::function<void(Frame&)> on_frame_;
};

struct HtmlExtras;   // io/html_export.hpp

/// @brief Pending export requests (PNG / SVG / PDF / HTML / video).  Populated by Figure::save_*
/// and AnimationBuilder::record(); consumed by the runtime after rendering.
struct FigureExportRequest
{
    std::string png_path;
    uint32_t    png_width  = 0;   ///< 0 = use figure's native resolution
    uint32_t    png_height = 0;
    std::string png_theme;   ///< empty = active app theme
    bool        png_transparent   = false;
    float       png_dpi           = 0.0f;   ///< pixels per inch for pHYs (0 = none)
    bool        copy_to_clipboard = false;
    /// Windowed apps only: read the PNG / clipboard image back from the window
    /// (a screenshot, UI chrome included) instead of rendering the figure alone.
    bool        png_window_capture = false;
    std::string svg_path;
    std::string svg_theme;   ///< empty = active app theme
    bool        svg_transparent  = false;
    bool        svg_vectors_only = false;
    bool        svg_embed_font   = false;
    std::string pdf_path;
    std::string pdf_theme;   ///< empty = active app theme
    bool        pdf_transparent  = false;
    bool        pdf_vectors_only = false;
    std::string html_path;
    std::string html_theme;   ///< empty = active app theme
    /// What the window shows on the figure: notes, data tips, linked axes.
    std::shared_ptr<const HtmlExtras> html_extras;
    std::string                       video_path;
};

/// @brief Optional settings for one Figure::save_png() / save_svg() / save_pdf() /
/// save_html() call.
struct ExportOptions
{
    uint32_t width  = 0;   ///< PNG width in pixels (0 = figure width); ignored for the others
    uint32_t height = 0;   ///< PNG height in pixels (0 = figure height); ignored for the others
    /// Theme this export is drawn with, e.g. "light" or "dark" (any registered
    /// theme name).  Empty uses the app's active theme.  Only this file is
    /// affected; an unknown name logs a warning and falls back to the active theme.
    std::string theme;
    /// Leave the figure background out: a PNG gets a transparent background
    /// (offscreen / headless rendering only; a capture of an on-screen window
    /// stays opaque), an SVG / PDF no background rectangle.  Ignored for HTML.
    bool transparent = false;
    /// PNG resolution in pixels per inch, stored in the file (pHYs chunk) so
    /// print and layout tools place it at its physical size.  0 = not written.
    float dpi = 0.0f;
    /// SVG / PDF: write every series as shapes.  By default a series of more than
    /// about 100,000 shapes is embedded as a picture, because viewers open such a
    /// file slowly or not at all.  Ignored for PNG and HTML.
    bool vectors_only = false;
    /// SVG: put the glyphs of Inter that the text uses into the file (some 30-60 KB),
    /// so that it looks the same where Inter is not installed.  PDF and HTML files
    /// always hold them.
    bool embed_font = false;
};

/// @brief Animation state set by AnimationBuilder, driven by WindowRuntime.
struct FigureAnimState
{
    float                       fps            = AnimationBuilder::DISPLAY_RATE;
    float                       duration       = 0.0f;
    bool                        loop           = false;
    bool                        live_streaming = false;
    std::function<void(Frame&)> on_frame;

    /// Per-figure elapsed time so each figure keeps its own timeline
    /// position even when it's not the active tab in a split view.
    float time = 0.0f;
};

namespace detail
{
// Figure::instance_id(): every Figure object gets a fresh one, also a figure
// copied or moved into (so two live figures never share one); assigning
// keeps the target's own.
class FigureInstanceId
{
   public:
    FigureInstanceId() : value_(next()) {}
    FigureInstanceId(const FigureInstanceId&) : value_(next()) {}
    FigureInstanceId& operator=(const FigureInstanceId&) { return *this; }
    std::uint64_t     value() const { return value_; }

   private:
    static std::uint64_t next();
    std::uint64_t        value_;
};
}   // namespace detail

/// @brief How a spectrum figure was made (Data > Show Spectrum / Show Spectrogram).
///
/// The figure only keeps it, so it is saved and undone with the figure; the
/// app's spectrum code gives the numbers their meaning.
struct FigureSpectrum
{
    uint8_t     view    = 0;         ///< 0 spectrum, 1 spectrogram
    uint8_t     window  = 0;         ///< 0 Hann, 1 Hamming, 2 Rectangular
    uint64_t    nperseg = 0;         ///< samples per segment; 0 = automatic
    double      overlap = 0.5;       ///< fraction of a segment
    bool        linear  = false;     ///< PSD in units^2/Hz instead of dB
    uint8_t     unit    = 1;         ///< the source's x unit: 1 s, 2 ms, 3 us, 4 ns
    std::string source;              ///< the source series' name
    bool        live = false;        ///< read from a live series: a snapshot
    std::string taken;               ///< clock time the snapshot was taken
    bool        amplitude = false;   ///< amplitude of a sine, in units, instead of a PSD
    uint8_t     detrend   = 0;       ///< taken off a segment: 0 mean, 1 straight line, 2 nothing

    bool operator==(const FigureSpectrum&) const = default;
};
/// @brief A canvas holding a grid of 2D and 3D axes; the top-level object you plot into.
///
/// Create figures through App::figure() (or spectra::figure() in the Easy API), add axes with
/// subplot() / subplot3d(), then display with App::run() or export with save_png().
class Figure
{
   public:
    /// @brief Construct a figure with the given size.
    explicit Figure(const FigureConfig& config = {});

    /// @brief Get or create the 2D axes at 1-based @p index in a @p rows x @p cols grid.
    Axes& subplot(int rows, int cols, int index);
    /// @brief Get or create the 3D axes at 1-based @p index in a @p rows x @p cols grid.
    Axes3D& subplot3d(int rows, int cols, int index);

    /// @brief Compute the subplot layout. Figures are displayed when App::run() runs.
    void show();
    /// @brief Request a PNG export at native resolution.
    ///
    /// Export calls only validate and queue the request; the file is written by
    /// the runtime after the figure is rendered (during / at the end of
    /// App::run()).  They return false — and queue nothing — when the path is
    /// empty, is a directory, or its parent directory is missing or not
    /// writable.  Later render/write failures are reported through the logger.
    bool save_png(const std::string& path);
    /// @brief Request a PNG export at the given resolution (see save_png()).
    bool save_png(const std::string& path, uint32_t export_width, uint32_t export_height);
    /// @brief Request a PNG export with per-export options (size, theme).
    bool save_png(const std::string& path, const ExportOptions& options);
    /// @brief Request an SVG vector export (see save_png() for the return value).
    bool save_svg(const std::string& path);
    /// @brief Request an SVG vector export with per-export options (theme).
    bool save_svg(const std::string& path, const ExportOptions& options);
    /// @brief Request a PDF vector export (see save_png() for the return value).
    bool save_pdf(const std::string& path);
    /// @brief Request a PDF vector export with per-export options (theme).
    bool save_pdf(const std::string& path, const ExportOptions& options);
    /// @brief Request an interactive HTML page: one file with the figure's data and
    /// a viewer that opens in any browser, without a network connection (see
    /// save_png() for the return value).  Whoever has the file has the data.  Hidden
    /// series are left out.
    bool save_html(const std::string& path);
    /// @brief Request an interactive HTML page with per-export options (theme).
    bool save_html(const std::string& path, const ExportOptions& options);
    /// @brief Copy a rendered image of the figure to the system clipboard.
    void copy_to_clipboard();

    /// @brief Start configuring an animation for this figure.
    AnimationBuilder animate();

    /// @brief Figure width in pixels.
    uint32_t width() const { return config_.width; }
    /// @brief Figure height in pixels.
    uint32_t height() const { return config_.height; }
    /// @brief Resize the figure (pixels).
    void set_size(uint32_t w, uint32_t h)
    {
        config_.width  = w;
        config_.height = h;
    }

    /// Tab/window title set by user code (e.g. spectra::tab("Name")).
    /// When non-empty, the UI uses this as the tab/window display title
    /// instead of the auto-generated "Figure N".
    const std::string& tab_title() const { return tab_title_; }
    void               set_tab_title(std::string title) { tab_title_ = std::move(title); }

    /// The largest node ID (AxesBase::node_id(), Series::node_id()) the
    /// figure's owner has given or met: capturing the figure gives a new node
    /// the next one, so the ID of a removed node is never given again (an undo
    /// brings that node back).  0 for a new figure, or one built from a
    /// document: its nodes' largest ID then counts.
    std::uint64_t node_id_mark() const { return node_id_mark_; }
    void          set_node_id_mark(std::uint64_t mark) { node_id_mark_ = mark; }

    /// Process-unique and never reused, unlike the figure's address: UI state
    /// kept across frames names a figure by it, so a figure made later at the
    /// same address is not taken for it.  Not copied.
    std::uint64_t instance_id() const { return instance_id_.value(); }
    /// How the figure was made when it is a spectrum figure; empty otherwise.
    const std::optional<FigureSpectrum>& spectrum() const { return spectrum_; }
    void set_spectrum(std::optional<FigureSpectrum> spectrum) { spectrum_ = std::move(spectrum); }

    /// @brief All 2D axes, in creation order.
    const std::vector<std::unique_ptr<Axes>>& axes() const { return axes_; }
    std::vector<std::unique_ptr<Axes>>&       axes_mut() { return axes_; }

    /// @brief All axes, including 3D ones.
    const std::vector<std::unique_ptr<AxesBase>>& all_axes() const { return all_axes_; }
    std::vector<std::unique_ptr<AxesBase>>&       all_axes_mut() { return all_axes_; }

    /// Return the 2D Axes at `index` if it exists, else nullptr.
    /// Checks axes() (2D) first, then all_axes() (3D/generic) with a dynamic_cast.
    Axes* get_axes(size_t index) const
    {
        if (index < axes_.size() && axes_[index])
            return axes_[index].get();
        if (index < all_axes_.size() && all_axes_[index])
            return dynamic_cast<Axes*>(all_axes_[index].get());
        return nullptr;
    }

    /// Iterate all axes (2D and 3D) and call fn(AxesBase*) for each non-null
    /// entry.  A 2D axes' twinx() twin (right Y axis) follows its host: it
    /// holds series and style of the figure like any other axes.
    template <typename Fn>
    void for_each_axes(Fn&& fn) const
    {
        for (auto& a : axes_)
        {
            if (!a)
                continue;
            fn(static_cast<AxesBase*>(a.get()));
            if (Axes* twin = a->twin())
                fn(static_cast<AxesBase*>(twin));
        }
        for (auto& a : all_axes_)
            if (a)
                fn(a.get());
    }

    /// @brief Figure title drawn centred above the subplot grid (matplotlib's suptitle).
    /// An empty string removes it.
    void               suptitle(std::string_view text) { suptitle_ = std::string(text); }
    const std::string& suptitle() const { return suptitle_; }

    /// @brief The time zone of the date-time axes (Axes::xaxis_datetime()): the clock
    /// their ticks and readouts show, daylight saving included.  "UTC", an offset
    /// ("+02:00") or a name of the time zone database ("Europe/Berlin"); the axis then
    /// ends with it ("2026-10-25 UTC+1").  Empty, the default: the times as they are in
    /// the data, without a sign of a zone.  A name this computer does not know is drawn
    /// in UTC and kept.
    void               time_zone(std::string_view name);
    const std::string& time_zone() const { return time_zone_; }

    /// @brief Share the x axis between subplots (see ShareAxes): shared axes show
    /// the same x limits, autoscale to the data of the whole group, and only the
    /// bottom axes of a shared column draw x tick labels.  Applies to the 2D axes
    /// that exist now and to ones created later.
    void      share_x(ShareAxes mode);
    ShareAxes share_x() const { return share_x_; }
    /// @brief Share the y axis between subplots (see share_x()); only the left
    /// axes of a shared row draw y tick labels.
    void      share_y(ShareAxes mode);
    ShareAxes share_y() const { return share_y_; }

    /// @brief Turn on constrained layout (FigureStyle::constrained_layout), so the
    /// subplot spacing fits the labels.  Equivalent of matplotlib's tight_layout().
    void tight_layout() { style_.constrained_layout = true; }

    /// Where the suptitle is drawn (window / image pixels), set by the layout;
    /// zero-sized when there is none.
    const Rect& suptitle_rect() const { return suptitle_rect_; }
    void        set_suptitle_rect(const Rect& r) { suptitle_rect_ = r; }

    /// The page: the whole area the figure was last laid out in, with its margins (window /
    /// image pixels).  Zero-sized before the first layout.
    const Rect& layout_area() const { return layout_area_; }
    void        set_layout_area(const Rect& r) { layout_area_ = r; }

    /// @brief Mutable figure style (background, margins, gaps).
    FigureStyle&       style() { return style_; }
    const FigureStyle& style() const { return style_; }
    /// @brief Apply a plot style (see StyleSheet) to the figure and all its axes.
    /// Axes created later by subplot() / subplot3d() get it as well.
    void apply_style(const StyleSheet& style);
    /// @brief Apply the built-in style @p name ("default", "paper", "talk",
    /// "minimal", "dark-paper").  Returns false (and changes nothing) for an
    /// unknown name.
    bool apply_style(std::string_view name);
    /// @brief The style last applied, or nullopt when none was.
    const std::optional<StyleSheet>& style_sheet() const { return style_sheet_; }
    /// @brief Record @p style as the figure's style without applying it (undo,
    /// file loading): only axes created later by subplot() use it.
    void set_style_sheet(std::optional<StyleSheet> style) { style_sheet_ = std::move(style); }
    /// @brief Name of the style last applied; empty when none was.
    std::string style_name() const { return style_sheet_ ? style_sheet_->name : std::string(); }

    /// @brief Mutable legend configuration.
    LegendConfig&       legend() { return legend_; }
    const LegendConfig& legend() const { return legend_; }

    // Layout: called by renderer before drawing
    /// @brief Recompute axes viewports from the subplot grid (called by the renderer).
    void compute_layout();

    // Subplot grid info
    /// @brief Number of subplot grid rows.
    int grid_rows() const { return grid_rows_; }
    /// @brief Number of subplot grid columns.
    int grid_cols() const { return grid_cols_; }

    /// Scroll state for overflowing subplot grids
    float scroll_offset_y() const { return scroll_offset_y_; }
    void  set_scroll_offset_y(float offset) { scroll_offset_y_ = offset; }
    float content_height() const { return content_height_; }
    void  set_content_height(float h) { content_height_ = h; }
    bool  needs_scroll(float visible_height) const
    {
        return content_height_ > visible_height + 0.5f;
    }

    /// Explicitly set grid dimensions (e.g. after removing rows/cols).
    void set_grid(int rows, int cols)
    {
        if (rows >= 1)
            grid_rows_ = rows;
        if (cols >= 1)
            grid_cols_ = cols;
    }

    // Animation property accessors
    /// @brief Target animation frame rate.
    float anim_fps() const { return anim_.fps; }
    float anim_duration() const { return anim_.duration; }
    bool  anim_loop() const { return anim_.loop; }
    /// @brief True if a frame callback or live streaming is active.
    bool has_animation() const { return static_cast<bool>(anim_.on_frame) || anim_.live_streaming; }

    /// Export / animation sub-objects (public so runtime subsystems can
    /// consume pending requests without requiring friend access).
    FigureExportRequest export_req_;
    FigureAnimState     anim_;
    /// Further save_png() / save_svg() / save_pdf() / save_html() requests of a kind whose
    /// slot in export_req_ was already taken, in call order.
    std::vector<FigureExportRequest> queued_exports_;

    /// @brief Move the next queued request into export_req_ once the file
    /// requests there are done (all their paths empty).  Returns true if a
    /// request was moved.
    bool promote_queued_export();
    /// @brief Drop the file requests in export_req_ (they have been written)
    /// and move the next queued request in.  Returns false when none is left.
    bool advance_export_queue();

   private:
    // Re-group the 2D axes for share_x_ / share_y_ (called when a mode is set
    // and when a subplot is created).
    void apply_share_modes(bool x, bool y);

    friend class AnimationBuilder;
    friend class App;
    friend class FigureManager;
    friend class WindowRuntime;
    friend class SessionRuntime;
    friend class FigureSerializer;
    friend class EmbedSurface;

    FigureConfig                           config_;
    FigureStyle                            style_;
    std::optional<StyleSheet>              style_sheet_;
    LegendConfig                           legend_;
    std::vector<std::unique_ptr<Axes>>     axes_;
    std::vector<std::unique_ptr<AxesBase>> all_axes_;
    int                                    grid_rows_ = 1;
    int                                    grid_cols_ = 1;

    /// Scroll state for overflow when subplots exceed visible area
    float       scroll_offset_y_ = 0.0f;
    float       content_height_  = 0.0f;
    std::string tab_title_;
    std::string suptitle_;
    std::string time_zone_;
    Rect        suptitle_rect_{0.0f, 0.0f, 0.0f, 0.0f};
    Rect        layout_area_{0.0f, 0.0f, 0.0f, 0.0f};
    ShareAxes   share_x_ = ShareAxes::None;
    ShareAxes   share_y_ = ShareAxes::None;

    std::uint64_t node_id_mark_ = 0;

    detail::FigureInstanceId instance_id_;

    std::optional<FigureSpectrum> spectrum_;
};

/// @brief Render @p figure offscreen now and write it to @p path.
///
/// The format follows the extension: .png, .svg or .pdf (anything else is
/// rejected with an error in the log).  Unlike Figure::save_png(), which
/// writes the file when the app runs, this returns once the file is on disk,
/// needs no window or display and leaves the figure untouched; it draws a copy
/// of the figure, so series added by plugins are not included.
/// ExportOptions::theme defaults to "light" here, the usual choice for files.
/// Returns false when nothing was written (bad path, no Vulkan device).
bool render_to_file(const Figure&        figure,
                    const std::string&   path,
                    const ExportOptions& options = {});

}   // namespace spectra
