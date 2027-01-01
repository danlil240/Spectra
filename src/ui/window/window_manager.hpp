#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/overlay/overlay_registry.hpp"
#include "ui/window/app_identity.hpp"
#include "ui/window/window_placement.hpp"
#include <climits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Forward declarations
struct GLFWwindow;
struct SDL_Window;

namespace spectra
{

struct WindowContext;
class VulkanBackend;
class Renderer;
class ExportFormatRegistry;
namespace logs
{
class LogReaderRegistry;
}
class PluginManager;
class SessionRuntime;
namespace platform
{
class WaylandTabDrag;
}

namespace ui::settings
{
class SettingsStore;
}

// Manages multiple OS windows, each with its own GLFW window, Vulkan surface,
// swapchain, command buffers, and sync objects.  Shared Vulkan resources
// (VkInstance, VkDevice, pipelines, descriptor pool, series GPU buffers)
// remain in VulkanBackend.
//
// Usage:
//   WindowManager wm;
//   wm.init(backend);
//   auto* initial = wm.create_initial_window(glfw_window);
//   auto* secondary = wm.create_window(800, 600, "Window 2");
//   ...
//   // In render loop:
//   wm.poll_events();
//   wm.process_pending_closes();
//   for (auto* wctx : wm.windows()) { ... }
//   ...
//   wm.shutdown();
class WindowManager
{
   public:
    WindowManager();
    ~WindowManager();

    WindowManager(const WindowManager&)            = delete;
    WindowManager& operator=(const WindowManager&) = delete;

    // Initialize the window manager with a reference to the Vulkan backend
    // and figure registry.  Must be called before any other method.
    void init(VulkanBackend*    backend,
              FigureRegistry*   registry  = nullptr,
              Renderer*         renderer  = nullptr,
              ui::ThemeManager* theme_mgr = nullptr);

    // Create the initial (first) window uniformly — same ownership as
    // secondary windows.  Takes ownership of the backend's initial
    // WindowContext (which already has surface + swapchain initialized)
    // and installs WindowManager GLFW callbacks on it.
    // Returns the context pointer, or nullptr on failure.
    WindowContext* create_initial_window(void* glfw_window);

    // Create a new OS window with its own swapchain and Vulkan resources.
    // Returns nullptr on failure.
    // With @p show false it stays hidden until show_new_window().
    WindowContext* create_window(uint32_t           width,
                                 uint32_t           height,
                                 const std::string& title,
                                 bool               show = true);

    // Puts a window created hidden on the screen; the session calls it when the
    // first frame is about to be drawn, so nobody looks at an empty window
    // while its swapchain, fonts and panels are made.  Does nothing later on.
    void show_new_window(WindowContext& wctx);

    // Mark a window for destruction.  Actual cleanup happens in
    // process_pending_closes() to avoid mutating the window list during
    // iteration.
    void request_close(uint32_t window_id);

    // File > Exit: closes every window, but only once each window with
    // unsaved changes has been answered (Save or Don't Save), one prompt at a
    // time.  Cancel on a prompt leaves every window open as it was.
    void request_quit();

    // UI of the first open figure window, or nullptr when there is none.  Any
    // window can close first (they are peers), so ask again after every
    // process_pending_closes() instead of keeping the pointer.
    WindowUIContext* first_ui_context() const;

    // Unsaved-changes guard for closing @p wctx: true = close now.  A window
    // whose document is modified shows Save / Don't Save / Cancel instead and
    // closes itself once the user picks Save or Don't Save.
    bool confirm_close(WindowContext& wctx);
    // The same guard for one close / quit attempt; @p again runs once the
    // user picks Save or Don't Save.
    bool confirm_close(WindowContext& wctx, std::function<void()> again, uint64_t attempt);

    // Brings the autosave of every window up to date, before the app ends
    // without asking (log-out, kill).
    void flush_autosaves();

    // The last figure of @p wctx went to another window: hides the window now
    // and destroys it with the next process_pending_closes(), without asking.
    void retire_window(WindowContext& wctx);

    // Destroy a window immediately.  Waits for GPU idle on that window's
    // resources before cleanup.  Do NOT call while iterating windows().
    void destroy_window(uint32_t window_id);

    // Takes every window off the screen, before the app waits for its last work.
    void hide_all();

    // Process any windows that have been marked for close (either via
    // request_close or GLFW's should_close flag).
    void process_pending_closes();

    // Single glfwPollEvents() call for all windows.
    void poll_events();

    // SDL3 event pump — drains SDL_PollEvent and routes to input handlers.
    void process_sdl3_events();

    // Block until an event arrives or timeout (seconds) elapses.
    // Use when the application is idle (nothing to render) to save CPU/GPU.
    // Interrupts wait_events_timeout() from any thread.
    static void wake_from_any_thread();
    void        wait_events_timeout(double timeout_seconds);
    // wake_from_any_thread() for threads that may outlive this manager (a
    // user's thread appending to a series): does nothing after shutdown().
    std::function<void()> waker() const;

    // Returns all currently active (non-closed) window contexts.
    const std::vector<WindowContext*>& windows() const { return active_ptrs_; }

    // Returns the window that currently has OS focus, or nullptr.
    WindowContext* focused_window() const;

    // Returns true if at least one window is still open.
    bool any_window_open() const;

    // Returns the window context for a given window ID, or nullptr.
    WindowContext* find_window(uint32_t window_id) const;

    // A panel of `window_id` got an OS window of its own (`window` is the
    // GLFWwindow* / SDL_Window*): its input belongs to that Spectra window.
    void adopt_panel_window(void* window, uint32_t window_id);
    // The window whose UI context is @p ui, or nullptr.
    WindowContext* find_window_for(const WindowUIContext* ui) const;

    // Ctrl+W / tab close on the last figure of @p ui's window: when another
    // figure window stays open, the window closes with it (request_close(),
    // which asks about unsaved changes) and this returns true.  The only
    // figure window returns false and stays open on its start page.
    bool close_window_with_last_figure(const WindowUIContext* ui);

    // Invalidate cached figure/axes pointers across all window UI contexts.
    void clear_figure_caches(Figure* fig);

    // WindowUIContext::forget_nodes() in every window UI context but
    // @p skip (one that did it already).
    void forget_nodes(Figure&                        fig,
                      std::span<const Series* const> series,
                      std::span<AxesBase* const>     axes,
                      const WindowUIContext*         skip = nullptr);

    // Set the screen position of a window (top-left corner).
    void set_window_position(WindowContext& wctx, int x, int y);

    // The same, but kept inside the work area of the display it is on, so that a
    // tab dropped near an edge does not leave a window mostly off screen.
    void place_window(WindowContext& wctx, int screen_x, int screen_y);

    // The window opened at @p at (the App's first one, as it was left).
    void placed_at(WindowContext& wctx, const WindowPlacement& at);
    // Where a window is; when it is maximised or minimised, the place it goes
    // back to.  Nothing for a hidden one.
    std::optional<WindowPlacement> placement_of(const WindowContext& wctx);

    // Pass as create_window_with_ui()'s screen_x/screen_y to cascade the new
    // window from the existing ones instead of placing it explicitly.
    static constexpr int WINDOW_POS_AUTO = INT_MIN;

    // Set the OS title of a window (no-op when unchanged); updates wctx.title.
    void set_window_title(WindowContext& wctx, const std::string& title);

    // Retitle a figure window from its active figure ("<figure> — Spectra").
    // Preview and panel windows are left alone.
    void sync_window_title(WindowContext& wctx);
    // The title sync_window_title() gives a window with this UI context:
    // "<figure> — <file> — Spectra", or "<document> — <app>" when an adapter
    // app set title_document ("flight.ulg — Spectra PX4").
    static std::string os_title(const WindowUIContext& ui);

    // Usable area of the primary monitor; false when unknown (e.g. headless).
    bool primary_work_area(ScreenWorkArea& out) const;

    // Size for a new window with a figure out of the window @p from.  A figure
    // shown there has that window's pixels as its size, and a new window is
    // made larger by the scale of its display once more.
    std::pair<uint32_t, uint32_t> new_window_size(const Figure*        figure,
                                                  const WindowContext* from) const;

    // Cascade position for a new width x height figure window: offset
    // WINDOW_CASCADE_STEP px per open figure window from the first one,
    // wrapped to the work area.  Returns false when no window is open yet
    // (the OS / window manager then places it).
    bool next_cascade_position(uint32_t width, uint32_t height, int& x, int& y) const;

    // Move a figure from one window to another.
    // Reassigns the figure's FigureId to the target window.
    // Returns true on success, false if source or target window not found.
    bool move_figure(FigureId figure_id, uint32_t from_window_id, uint32_t to_window_id);

    // Detach a figure into a new OS window at the given screen position.
    // Creates a new window sized to the figure's dimensions and assigns the
    // figure to it.  Returns the new WindowContext, or nullptr on failure.
    // Will refuse to detach if it's the last figure (caller must check).
    WindowContext* detach_figure(FigureId           figure_id,
                                 uint32_t           width,
                                 uint32_t           height,
                                 const std::string& title,
                                 int                screen_x,
                                 int                screen_y);

    // Create the very first window with full UI stack.  Unlike create_window_with_ui(),
    // this method also handles the backend's initial WindowContext handoff (the backend
    // creates surface + swapchain during init, and this method takes ownership).
    // After this call, the first window is identical to any secondary window.
    // The glfw_window handle must already exist (created by GlfwAdapter or caller).
    // figure_ids are ALL figures to assign to this window (the first becomes active).
    // Returns the new WindowContext, or nullptr on failure.
    WindowContext* create_first_window_with_ui(void*                        glfw_window,
                                               const std::vector<FigureId>& figure_ids);

    // Create a new OS window with full UI stack (ImGui, FigureManager, DockSystem,
    // InputHandler, etc.).  The window gets its own ImGui context and can render
    // independently.  figure_id is the initial figure to assign to the window.
    // Returns the new WindowContext, or nullptr on failure.
    WindowContext* create_window_with_ui(uint32_t           width,
                                         uint32_t           height,
                                         const std::string& title,
                                         FigureId           initial_figure_id,
                                         int                screen_x = WINDOW_POS_AUTO,
                                         int                screen_y = WINDOW_POS_AUTO);

    // Install full input GLFW callbacks (cursor, mouse, scroll, key, char,
    // cursor_enter) on a WindowContext that already has ui_ctx set.
    // Used after moving a UI context into a window that was created with
    // only basic callbacks (framebuffer size, close, focus).
    void install_input_callbacks(WindowContext& wctx);

    // Returns the number of open windows.
    size_t window_count() const { return active_ptrs_.size(); }

    // ── Detached-panel window ─────────────────────────────────────────

    // Create a lightweight OS window that renders only panel content via
    // the supplied draw callback.  Session runtime detects the callback
    // and runs a minimal ImGui frame (no FigureManager / DockSystem).
    // Returns the new WindowContext, or nullptr on failure.
    WindowContext* create_panel_window(uint32_t              width,
                                       uint32_t              height,
                                       const std::string&    title,
                                       std::function<void()> draw_callback,
                                       int                   screen_x = 0,
                                       int                   screen_y = 0);

    // Destroy a panel window by its ID (immediate, GPU-wait + cleanup).
    void destroy_panel_window(uint32_t window_id);

    // ── Tearoff preview window ───────────────────────────────────────

    // Pre-create a hidden preview window so tearoff drags are instant.
    // Call once after the first window is fully initialized.
    // Safe to call multiple times (no-op if already warmed up).
    void warmup_preview_window(uint32_t width = 280, uint32_t height = 200);
    // The same once the new windows are on the screen, so they do not wait for
    // it.  warmup_preview_when_shown() is called every tick with nothing to draw.
    void request_preview_warmup() { preview_warmup_wanted_ = true; }
    void warmup_preview_when_shown();

    // Request creation of a preview window (deferred to avoid mutating
    // windows_ while iterating).  Safe to call from TabDragController.
    void request_preview_window(uint32_t           width,
                                uint32_t           height,
                                int                screen_x,
                                int                screen_y,
                                const std::string& figure_title);

    // Request destruction of the preview window (deferred).
    void request_destroy_preview();

    // Move the preview window to follow the mouse cursor (screen coords).
    // This is safe mid-iteration (only calls glfwSetWindowPos).
    void move_preview_window(int screen_x, int screen_y) const;

    // Process deferred preview create/destroy requests.
    // Call AFTER the render loop iteration completes.
    void process_deferred_preview();

    // Returns true if a preview window exists (or creation is pending).
    bool has_preview_window() const;

    // True when nothing of @p wctx can be on screen: it is minimised, or its
    // drawing area is empty (Windows does that to a minimised window).
    bool is_minimized(const WindowContext& wctx) const;
    // Frames per second of the display the window is on; 60 when it does not say.
    // The system is asked once a second: the window may have moved to another one.
    float       refresh_rate(WindowContext& wctx) const;
    static bool nothing_visible(bool iconified, int width, int height)
    {
        return iconified || width <= 0 || height <= 0;
    }

    // Get the current preview window (nullptr if none).
    WindowContext* preview_window() const;

    // True while the preview may be drawn.  On native Wayland it is not always on
    // the screen, and then a frame for it can block.
    bool preview_on_screen() const;

    // Check if a mouse button is pressed on ANY GLFW window.
    // On X11, creating a new window during an active drag can transfer
    // the implicit pointer grab, so we check all windows.
    bool is_mouse_button_held(int glfw_button) const;

    // Callback-based mouse release tracking for tab drag.
    // When active, is_mouse_button_held uses the callback-tracked state
    // instead of polling (which can give false RELEASE after creating
    // a new GLFW window on X11).
    void begin_mouse_release_tracking();
    void end_mouse_release_tracking();

    // How a drag learns whether the left button is still down when it is told
    // of a release (GLFW reports one too when the window loses the focus);
    // empty = cannot tell.  Default: the Wayland mouse or the X server.
    using LeftButtonQuery = std::function<std::optional<bool>()>;
    void set_left_button_query(LeftButtonQuery query) { left_button_down_ = std::move(query); }

    // What keeps the preview at the cursor on native Wayland; for tests.
    void set_wayland_drag(std::unique_ptr<platform::WaylandTabDrag> drag);

    // The cursor in @p wctx's own coordinates during a drag.  False where that
    // is not known because the cursor is elsewhere (native Wayland).
    bool drag_cursor_in(const WindowContext& wctx, double& x, double& y) const;

    // Get the global screen-space cursor position by querying GLFW. Pass a
    // window id to keep the reference frame stable while another window (such
    // as a tearoff preview) is being shown/moved. Returns true on success.
    bool get_global_cursor_pos(double&  screen_x,
                               double&  screen_y,
                               uint32_t reference_window_id = 0) const;

    // Cross-window drag target — set each frame by the active
    // TabDragController so target windows can draw dock highlights.
    void     set_drag_target_window(uint32_t wid) { drag_target_window_id_ = wid; }
    uint32_t drag_target_window() const { return drag_target_window_id_; }

    // Compute the drop zone on a target window's DockSystem given cursor
    // position in that window's local coordinates.  Returns the DropZone
    // enum cast to int (0=None,1=Left,2=Right,3=Top,4=Bottom,5=Center).
    // Also stores the highlight rect for overlay rendering.
    int compute_cross_window_drop_zone(uint32_t target_wid, float local_x, float local_y);

    // Query the last computed cross-window drop highlight rect (in target window local coords).
    // Returns {0,0,0,0} if no valid zone.
    struct CrossWindowDropInfo
    {
        int      zone = 0;                               // DropZone cast to int
        float    hx = 0, hy = 0, hw = 0, hh = 0;         // highlight rect
        FigureId target_figure_id = INVALID_FIGURE_ID;   // figure in the pane under cursor
    };
    CrossWindowDropInfo cross_window_drop_info() const { return cross_drop_info_; }

    // Tab drag handlers — stored and applied to every new window's
    // TabDragController in init_window_ui().  Set these before creating
    // windows so all windows get the same drag behavior.
    using TabDetachHandler = std::function<
        void(FigureId fid, uint32_t w, uint32_t h, const std::string& title, int sx, int sy)>;
    using TabMoveHandler = std::function<void(FigureId fid,
                                              uint32_t target_window_id,
                                              int      drop_zone,
                                              float    local_x,
                                              float    local_y,
                                              FigureId target_figure_id)>;
    // `window`: the id of the only window to draw, 0 for every window.
    using RedrawRequestHandler = std::function<void(const char* reason, uint32_t window)>;
    using FileDropHandler      = std::function<void(uint32_t window_id, const std::string& path)>;
    using FigureUnregisteringHandler = std::function<void(FigureId, Figure*)>;
    using InteractiveFrameHandler    = std::function<void()>;
    // Called once per window, after GPU idle and before its UI context is
    // destroyed (window close and shutdown()), while the context and the
    // window's figures are alive.
    using WindowUIDestroyingHandler = std::function<void(WindowContext&)>;
    // Called once a window's UI context is complete (every window kind).
    using WindowUICreatedHandler = std::function<void(WindowContext&)>;

    void set_tab_detach_handler(TabDetachHandler cb) { tab_detach_handler_ = std::move(cb); }
    void set_tab_move_handler(TabMoveHandler cb) { tab_move_handler_ = std::move(cb); }
    void set_redraw_request_handler(RedrawRequestHandler cb)
    {
        redraw_request_handler_ = std::move(cb);
    }
    void set_file_drop_handler(FileDropHandler cb) { file_drop_handler_ = std::move(cb); }

    // Route one OS file drop to the file drop handler.  Shared by every
    // windowing backend (GLFW drop callback, SDL_EVENT_DROP_FILE) so drops
    // behave the same everywhere.  Returns false when no handler is set or
    // the path is null/empty.
    bool dispatch_file_drop(uint32_t window_id, const char* path);
    // Cursor position (window coordinates) of the OS drop being dispatched;
    // false outside a drop or when the backend does not report one.
    bool drop_position(float& x, float& y) const
    {
        x = drop_x_;
        y = drop_y_;
        return drop_position_valid_;
    }
    void set_figure_unregistering_handler(FigureUnregisteringHandler cb)
    {
        figure_unregistering_handler_ = std::move(cb);
    }
    void set_interactive_frame_handler(InteractiveFrameHandler cb)
    {
        interactive_frame_handler_ = std::move(cb);
    }
    void set_window_ui_destroying_handler(WindowUIDestroyingHandler cb)
    {
        window_ui_destroying_handler_ = std::move(cb);
    }
    void set_window_ui_created_handler(WindowUICreatedHandler cb)
    {
        window_ui_created_handler_ = std::move(cb);
    }
    // The handler set, so a later one can chain it.
    const WindowUICreatedHandler& window_ui_created_handler() const
    {
        return window_ui_created_handler_;
    }

    // Render one frame synchronously (Win32 size/move modal loop).
    void request_interactive_frame();

    // Set the event system for cross-subsystem notifications.
    void set_event_system(EventSystem* es) { event_system_ = es; }

    // Shared plugin services wired into each window UI context.
    void set_plugin_manager(PluginManager* mgr) { plugin_manager_ = mgr; }
    void set_export_format_registry(ExportFormatRegistry* reg) { export_format_registry_ = reg; }
    void set_log_reader_registry(const logs::LogReaderRegistry* reg) { log_reader_registry_ = reg; }
    void set_session_runtime(SessionRuntime* session) { session_ = session; }

    // Process-scoped settings store passed through to each window UI context.
    void set_settings_store(ui::settings::SettingsStore* s) { settings_store_ = s; }

    // Windows made from now on keep their undo steps as ops by node ID
    // (WindowUIContextBuildOptions::ops_undo): the in-process app.
    void set_ops_undo(bool on) { ops_undo_ = on; }

    // The app the desktop lists the windows created from now on under.
    void               set_desktop_app_id(std::string id) { desktop_app_id_ = std::move(id); }
    const std::string& desktop_app_id() const { return desktop_app_id_; }

    // Shared overlay registry (owned here, shared with all windows and PluginManager).
    OverlayRegistry& overlay_registry() { return shared_overlay_registry_; }

#ifdef SPECTRA_USE_IMGUI
    // A key of the window @p ui that its ImGui context, the current one, has been
    // told of: for the shortcuts and the plot, unless a dialog, a list, a panel or
    // a text field has the keyboard.  In GLFW's numbers; @p now in seconds.
    static void route_key(WindowUIContext& ui, int key, int action, int mods, double now);
#endif

    // Shutdown: destroy all windows and release resources.
    // After this, the WindowManager is in an uninitialized state.
    void shutdown();

   private:
    // Rebuild the active_ptrs_ cache from windows_.
    void rebuild_active_list();

    // GLFW callback trampolines — route events to the correct WindowContext.
    static void glfw_framebuffer_size_callback(GLFWwindow* window, int width, int height);
    static void glfw_window_close_callback(GLFWwindow* window);
    static void glfw_window_focus_callback(GLFWwindow* window, int focused);
    static void glfw_window_refresh_callback(GLFWwindow* window);
    static void glfw_content_scale_callback(GLFWwindow* window, float x, float y);
    static void glfw_window_pos_callback(GLFWwindow* window, int x, int y);
    static void glfw_window_size_callback(GLFWwindow* window, int width, int height);
    static void glfw_window_maximize_callback(GLFWwindow* window, int maximized);

    // Framebuffer/close/focus/refresh — shared by all GLFW windows.
    void install_glfw_lifecycle_callbacks(GLFWwindow* glfw_win);

    // Full input callbacks for windows with UI (mouse, key, scroll, char, cursor enter)
    static void glfw_cursor_pos_callback(GLFWwindow* window, double x, double y);
    static void glfw_mouse_button_callback(GLFWwindow* window, int button, int action, int mods);
    static void glfw_scroll_callback(GLFWwindow* window, double x_offset, double y_offset);
    static void glfw_key_callback(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void glfw_char_callback(GLFWwindow* window, unsigned int codepoint);
    static void glfw_cursor_enter_callback(GLFWwindow* window, int entered);
    // Pointer, wheel, focus and close of a panel's own window go to ImGui only:
    // there is no plot in it.
    void        install_panel_callbacks(GLFWwindow* window);
    static void glfw_drop_callback(GLFWwindow* window, int count, const char** paths);

    // Helper: find the WindowContext for a GLFW window handle
    WindowContext* find_by_glfw_window(GLFWwindow* window) const;
    // Also for the window of one of its panels.
    WindowContext* owner_of(GLFWwindow* window) const;

    // Every window, or only `of` for what stays inside it (the pointer over it,
    // the wheel).
    void request_redraw(const char* reason);
    void request_redraw(const char* reason, const WindowContext& of);

    // Asks the window system for the scale of the display the window is on.
    void update_display_scale(WindowContext& wctx);
    // The window was moved, resized or maximised.
    void note_place(const WindowContext& wctx);

    // Initialize the full UI subsystem bundle (ImGui, FigureManager, etc.)
    bool init_window_ui(WindowContext& wctx, FigureId initial_figure_id);

    WindowUIContextBuildOptions make_ui_build_options(WindowContext& wctx,
                                                      FigureId       initial_figure_id);

    bool init_minimal_window_imgui(WindowContext& wctx);

    void wire_tab_drag_handlers(WindowUIContext& ui);

    std::unordered_map<uint32_t, NormalWindowRect> normal_rects_;   // by window id

    // OS windows of panels (GLFWwindow* / SDL_Window*) -> the window they belong to.
    std::unordered_map<void*, uint32_t> panel_windows_;

    VulkanBackend*                              backend_   = nullptr;
    FigureRegistry*                             registry_  = nullptr;
    Renderer*                                   renderer_  = nullptr;
    ui::ThemeManager*                           theme_mgr_ = nullptr;
    std::vector<std::unique_ptr<WindowContext>> windows_;
    std::vector<WindowContext*> active_ptrs_;   // cache of raw pointers for fast iteration
    uint32_t                    next_window_id_ = 1;

    bool preview_warmup_wanted_ = false;

    // Shared with the functions waker() returned; closed by shutdown().
    struct WakeGate
    {
        std::mutex mutex;
        bool       open = true;
    };
    std::shared_ptr<WakeGate> wake_gate_ = std::make_shared<WakeGate>();

    // IDs of windows pending destruction (deferred to avoid mutation during iteration)
    std::vector<uint32_t> pending_close_ids_;
    // Each close / quit request is its own attempt: Save / Don't Save answers
    // count for that attempt only (see DocumentSession::confirm_close_window).
    uint64_t next_close_attempt_ = 1;
    void     close_step(uint32_t window_id, uint64_t attempt);
    void     quit_step(uint64_t attempt);
    void     close_confirmed(WindowContext& wctx);

    // Tearoff preview window (0 = none active)
    uint32_t preview_window_id_ = 0;

    // Pre-created hidden preview window for instant tearoff.
    // Lives outside windows_ when pooled; moved in on show, back on hide.
    std::unique_ptr<WindowContext> pooled_preview_;

    // Tab drag handlers (applied to every new window's TabDragController)
    TabDetachHandler        tab_detach_handler_;
    TabMoveHandler          tab_move_handler_;
    RedrawRequestHandler    redraw_request_handler_;
    InteractiveFrameHandler interactive_frame_handler_;
    bool                    interactive_frame_in_flight_ = false;

    // Images that closed windows had not finished exporting.
    struct UnfinishedExports;
    std::vector<std::shared_ptr<UnfinishedExports>> unfinished_exports_;
    void                                            collect_unfinished_exports(bool wait);

    // OS file drop handler
    FileDropHandler            file_drop_handler_;
    bool                       drop_position_valid_ = false;
    float                      drop_x_              = 0.0f;
    float                      drop_y_              = 0.0f;
    FigureUnregisteringHandler figure_unregistering_handler_;
    WindowUIDestroyingHandler  window_ui_destroying_handler_;
    WindowUICreatedHandler     window_ui_created_handler_;
    bool                       ops_undo_       = false;
    std::string                desktop_app_id_ = this_desktop_app_id();

    // Cross-window drag target tracking
    uint32_t            drag_target_window_id_ = 0;
    CrossWindowDropInfo cross_drop_info_;

    // Shared clipboard across all windows (owned here, passed by pointer to each window's UI)
    SeriesClipboard shared_clipboard_;
    // One tool for all windows (S2-27); made with the first window's UI.
    std::shared_ptr<ToolMode> shared_tool_mode_;

    // Shared overlay registry across all windows (owned here, wired to PluginManager)
    OverlayRegistry shared_overlay_registry_;

    // Shared plugin services (owned externally by AppRuntime)
    PluginManager*                 plugin_manager_         = nullptr;
    ExportFormatRegistry*          export_format_registry_ = nullptr;
    const logs::LogReaderRegistry* log_reader_registry_    = nullptr;
    SessionRuntime*                session_                = nullptr;

    // Process-scoped settings store (owned externally by App/agent).
    ui::settings::SettingsStore* settings_store_ = nullptr;

    // Monotonic z-order counter — incremented each time any window gains focus.
    // Each window's z_order field stores the value at its last focus event.
    uint64_t next_z_order_ = 1;

    // Callback-based mouse release tracking (tab drag)
    bool            mouse_release_tracking_ = false;
    bool            mouse_release_seen_     = false;
    LeftButtonQuery left_button_down_;
    void            on_drag_button_released();

    // Native Wayland, null elsewhere: keeps the preview at the cursor.
    std::unique_ptr<platform::WaylandTabDrag> wayland_drag_;
    void                                      connect_wayland_drag();   // once a window is open

    EventSystem* event_system_ = nullptr;

    // Deferred preview window requests
    struct PendingPreviewCreate
    {
        uint32_t    width    = 0;
        uint32_t    height   = 0;
        int         screen_x = 0;
        int         screen_y = 0;
        std::string title;
    };
    std::optional<PendingPreviewCreate> pending_preview_create_;
    bool                                pending_preview_destroy_ = false;

    // Internal: actually create/destroy the preview window.
    void           destroy_pooled_preview();
    WindowContext* create_preview_window_impl(uint32_t           width,
                                              uint32_t           height,
                                              int                screen_x,
                                              int                screen_y,
                                              const std::string& figure_title);
    void           destroy_preview_window_impl();
};

}   // namespace spectra
