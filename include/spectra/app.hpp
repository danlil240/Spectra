#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <spectra/figure.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <spectra/figure_registry.hpp>

namespace spectra
{

class VulkanBackend;
struct OffscreenExportJob;

/// @brief GPU backend used for rendering.
enum class RenderBackend
{
    Vulkan,
    WebGPU,
};

/// @brief Options for constructing an App.
struct AppConfig
{
    /// Render offscreen without opening windows (export, CI).
    bool        headless = false;
    std::string socket_path;   ///< non-empty → multiproc mode; empty → check SPECTRA_SOCKET env
    /// Rendering backend.
    RenderBackend backend = RenderBackend::Vulkan;
    // Start the automation Unix socket + MCP HTTP server (remote UI control).
    // Off by default; can also be enabled with SPECTRA_AUTOMATION=1. See SECURITY.md.
    bool enable_automation = false;

    /// When true, App::run() installs process-wide SIGINT/SIGTERM handlers that
    /// request a graceful exit (App::request_exit()) and ignores SIGPIPE.
    /// When false, run() still turns SIGINT/SIGTERM into a graceful exit while
    /// it runs, but only where the host left the default disposition (a
    /// host's own handler is never replaced), and restores the default when it
    /// returns.  The standalone `spectra` executable turns it on.
    bool install_signal_handlers = false;

    /// Theme name: "night", "dark", "light" or "high_contrast".  Empty → "night"
    /// for headless apps, or the user's saved default for windowed apps.  When
    /// set, it overrides the user's settings in both modes.
    std::string theme{};
    /// Data (series colour) palette name, e.g. "default", "colorblind", "tol_bright".
    /// Empty → "default" (the theme's own palette) for headless apps, or the user's
    /// saved default for windowed apps.  When set, it overrides the user's settings.
    std::string data_palette{};
    /// Headless apps ignore the user's settings.json so exports render the same
    /// on every machine.  Set to true to apply the user's saved theme and
    /// palette anyway.  Windowed apps always read the user's settings.
    ///
    /// settings.json (like every per-user Spectra file) lives in Spectra's config
    /// directory: $SPECTRA_CONFIG_DIR if set (used as-is), else
    /// $XDG_CONFIG_HOME/spectra (absolute paths, non-Windows), else
    /// $HOME/.config/spectra.  Point SPECTRA_CONFIG_DIR at an empty directory to
    /// isolate a windowed app from saved user settings.
    bool use_user_settings = false;
    /// Layout file (File > Save Layout, `spectra --layout`) to open on the first
    /// frame of a windowed app: its figures are created and their data bindings
    /// re-resolved against topics and CSV files.  Empty = none.
    std::string open_layout{};
    /// Files to open on the first frame of a windowed app, as if dropped on the
    /// window (`spectra data.csv flight.ulg`): CSV/TSV open the column picker,
    /// ULog/MCAP the log browser, .spectra layouts like open_layout.  With
    /// open_layout, a CSV/TSV that has the columns of one of the layout's files
    /// takes its place instead.  "-" is standard input: a CSV that is plotted while
    /// it is written.
    std::vector<std::string> open_files{};
    /// Add-on to start for and its arguments (`spectra --addon NAME ARGS...`):
    /// the first element is the add-on's name.  Empty = none.
    std::vector<std::string> addon_args{};
    /// Samples per pixel that smooth the outlines of 3D surfaces, meshes and
    /// filled shapes, on screen and in exports: 1 (off), 2, 4 or 8.  Lowered to
    /// what the GPU can do.  0: 4, but 1 for windows on a computer without a GPU.
    /// The SPECTRA_MSAA environment variable overrides it.
    uint32_t msaa = 0;
    /// Load the user's plugins when a windowed app starts: those in the plugins
    /// folder of the config directory and in the folders added in the Plugins
    /// panel.  The standalone `spectra` executable turns it on; the program must
    /// export Spectra's C functions to its plugins.
    bool load_plugins = false;

    /// Open the first window, and its panels, as the last one was left, also when
    /// that is not the size of the figure.  The user can switch it off in the
    /// settings.  The standalone `spectra` executable turns it on.
    bool remember_window = false;

    /// Ask GitHub once a day whether there is a newer Spectra, and tell the user.
    /// Nothing is downloaded, and the user can switch it off in the settings.  Only
    /// a windowed app checks.  The standalone `spectra` executable turns it on.
    bool check_for_updates = false;
};

class SessionRuntime;
class WindowRuntime;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
class WindowManager;
#endif

/// @brief Owns figures, windows and the renderer, and runs the event loop.
///
/// Typical use:
/// @code
/// spectra::App app;
/// auto& fig = app.figure();
/// fig.subplot(1, 1, 1).plot(x, y, "b-");
/// app.run();
/// @endcode
/// The app runs in-process unless AppConfig::socket_path or the SPECTRA_SOCKET environment
/// variable names a `spectra-backend` socket, in which case it runs in multi-process mode.
///
/// @par Many Apps in one process
/// Each in-process App makes its own GPU device, which takes a few tens of milliseconds: a
/// program that needs many figures is faster with one App that holds them all.  The first
/// VkInstance stays until the process ends, so that the GPU drivers are loaded only once
/// (NVIDIA's cannot be loaded more than about 26 times in one process on Linux).
class App
{
   public:
    /// @brief Create an application; no window opens until run().
    explicit App(const AppConfig& config = {});
    ~App();

    App(const App&)            = delete;
    App& operator=(const App&) = delete;

    /// @brief True when the render backend and renderer initialized successfully.
    ///
    /// When false (e.g. no Vulkan driver / GPU available), run() logs an error
    /// and returns immediately without rendering or exporting anything.
    bool ok() const { return initialized_; }

    /// @brief True when run() could not open a window (no display).
    ///
    /// run() then logs the reason, writes the pending file exports offscreen
    /// and returns without showing anything.  Use AppConfig::headless for
    /// programs that are meant to run without a display.
    bool window_failed() const { return window_failed_; }

    /// @brief True when AnimationBuilder::record() left no usable video.
    ///
    /// Ask after run(), which logs the reason (the folder or the ending of the
    /// file, ffmpeg not installed, a full disk, ...).
    bool recording_failed() const { return recording_failed_; }

    /// @brief Names of the themes that files and windows can use.
    ///
    /// With AppConfig::use_user_settings those of the user's folder are there
    /// after init_runtime().
    std::vector<std::string> themes() const;

    /// @brief Create a new figure shown in its own window.
    Figure& figure(const FigureConfig& config = {});
    /// @brief Create a new figure shown as a tab next to @p sibling.
    Figure& figure(Figure& sibling);

    /// @brief Make the built-in plot style @p name (see style::available()) the
    /// style of every figure created from now on.  Existing figures keep theirs
    /// (use Figure::apply_style()).  Returns false for an unknown name.
    bool use_style(std::string_view name);
    /// @brief Set (or with nullopt clear) the style of figures created from now on.
    void set_default_style(std::optional<StyleSheet> style) { default_style_ = std::move(style); }
    /// @brief Style applied to new figures, or nullopt for the built-in look.
    const std::optional<StyleSheet>& default_style() const { return default_style_; }

    /// @brief Write the pending Figure::save_png() / save_svg() / save_pdf()
    /// requests of every figure now, without waiting for run().
    ///
    /// A windowed app renders each figure alone, offscreen (no window is needed
    /// and no window chrome ends up in the image).  Does nothing for a headless
    /// app, which writes its exports in run().  A request that cannot be served
    /// yet (no render device) stays queued for run().  Returns the number of
    /// files written.
    size_t flush_exports();

    /// @brief Run the application until all windows close (blocking).
    ///
    /// Runs in-process, or in multi-process mode when a backend socket is configured.
    ///
    /// Returns immediately (after logging an ERROR) when ok() is false.
    void run();

    // Frame-by-frame control (alternative to run()).
    // init_runtime() performs all setup, step() runs one frame,
    // shutdown_runtime() cleans up.  run_inproc() calls these internally.
    /// @brief Result of a single step() call.
    struct StepResult
    {
        bool     should_exit   = false;
        float    frame_time_ms = 0.0f;
        uint64_t frame_number  = 0;
    };

    /// @brief Set up windows and the renderer for frame-by-frame control.
    void init_runtime();
    /// @brief Process events and render one frame.
    ///
    /// Draws what the program changed in the shown figures since the last call.
    /// With nothing to draw it waits for an event, but no longer than one frame.
    StepResult step();
    /// @brief Tear down what init_runtime() created.
    void shutdown_runtime();

    // Access internals exposed for QA / testing after init_runtime().
    /// @brief UI context (QA/testing; valid after init_runtime()).
    WindowUIContext* ui_context();
    /// @brief Session runtime (QA/testing; valid after init_runtime()).
    SessionRuntime* session();
    /// @brief Registry of all figures owned by this app.
    FigureRegistry& figure_registry() { return registry_; }
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    WindowManager* window_manager();
#endif

    /// @brief True when the app renders offscreen only.
    bool is_headless() const { return config_.headless; }

    /// @brief Request a graceful exit; safe to call from a signal handler.
    ///
    /// Signal-safe: call from SIGINT/SIGTERM handlers to request graceful exit.
    /// The next iteration of the run loop will detect this and break out,
    /// allowing shutdown_runtime() to run.
    static void request_exit();

    // Access internals (for renderer integration)
    /// @brief Rendering backend (advanced integration).
    Backend* backend() { return backend_.get(); }
    /// @brief Renderer (advanced integration).
    Renderer* renderer() { return renderer_.get(); }

    // Knob manager (set by easy API before run(), or by user directly)
    /// @brief Attach an external knob manager (not owned).
    void set_knob_manager(KnobManager* km) { knob_manager_ = km; }
    /// @brief Attached knob manager, or nullptr.
    KnobManager* knob_manager() const { return knob_manager_; }

   private:
    /// Headless, drawing on the device of another backend (exports of a window).
    App(const AppConfig& config, const VulkanBackend* device_of);
    friend bool run_offscreen_export(const OffscreenExportJob& job, std::string* error);

    void run_inproc();
    void run_multiproc();
    /// One pass of the frame loop.  @p idle_wait_s: the longest it waits for an
    /// event when nothing has to be drawn.
    StepResult run_frame(double idle_wait_s);
    void       deliver_topic_samples();
    /// One frame while the OS keeps the event loop to itself (a window drag on Windows).
    void interactive_frame();

    /// Opaque runtime state created by init_runtime(), destroyed by shutdown_runtime().
    struct AppRuntime;
    std::unique_ptr<AppRuntime> runtime_;

    /// Group figures into windows based on sibling relationships.
    /// Returns a vector of groups; each group is a vector of FigureIds
    /// that should share one OS window.
    std::vector<std::vector<FigureId>> compute_window_groups() const;

    /// run() could not open a window: write the pending file exports offscreen.
    void write_pending_exports_offscreen();

    AppConfig                         config_;
    bool                              initialized_      = false;
    bool                              window_failed_    = false;
    bool                              recording_failed_ = false;
    FigureRegistry                    registry_;
    std::unique_ptr<ui::ThemeManager> theme_mgr_;
    std::unique_ptr<Backend>          backend_;
    std::unique_ptr<Renderer>         renderer_;

    /// Maps a FigureId to the FigureId it should be tabbed next to.
    /// Figures not in this map get their own window.
    std::unordered_map<FigureId, FigureId> sibling_map_;

    /// External knob manager (not owned — set by easy API or user)
    KnobManager* knob_manager_ = nullptr;

    /// Style applied to new figures (use_style / set_default_style).
    std::optional<StyleSheet> default_style_;

    static std::atomic<bool> s_exit_requested_;
};

}   // namespace spectra
