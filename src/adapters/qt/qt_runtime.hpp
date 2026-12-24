#pragma once

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#include <QtCore/QPointF>
#include <QtGui/QPalette>
#include <QtGui/QVulkanInstance>

#include "render/pixel_scale.hpp"
#include "ui/theme/theme.hpp"

class QObject;
class QWindow;

namespace spectra
{
class VulkanBackend;
class Renderer;
class Figure;
class InputHandler;
struct WindowContext;
#ifdef SPECTRA_USE_IMGUI
class ImGuiIntegration;
class DataInteraction;
#endif
}   // namespace spectra

namespace spectra::adapters::qt
{

class QtSurfaceHost;

// Bootstrap runtime that owns Spectra's Vulkan backend + renderer and
// drives a frame loop for one or more QWindow canvases.
//
// HiDPI: the swapchain is sized in framebuffer pixels (window size *
// devicePixelRatio) while the figure and the ImGui UI are laid out in the
// window's device-independent pixels and drawn devicePixelRatio times larger,
// so text and UI keep their apparent size and stay sharp.  Feed InputHandler
// positions mapped with map_to_layout().  A devicePixelRatio change (window
// moved to a screen with another scale) is picked up by begin_frame().
//
// Typical usage:
//   QtRuntime rt;
//   rt.init();                     // creates VkInstance, VkDevice, Renderer
//   rt.attach_window(qwindow, w, h);  // creates surface + swapchain
//   // in requestUpdate / timer:
//   rt.begin_frame();
//   rt.render_figure(fig);
//   rt.end_frame();
class QtRuntime
{
   public:
    QtRuntime();
    ~QtRuntime();

    // Non-copyable
    QtRuntime(const QtRuntime&)            = delete;
    QtRuntime& operator=(const QtRuntime&) = delete;

    // Initialize Vulkan instance, device, and renderer.
    // Must be called before attach_window().
    bool init();

    // Shut down all Vulkan resources.  Safe to call multiple times.
    void shutdown();

    bool is_initialized() const { return initialized_; }

    // True once the GPU device was lost (driver reset or update).  No frame can
    // be drawn from then on: begin_frame() and render_window() return false.
    // To go on, tell the user or replace the runtime by a new one.
    bool device_lost() const;

    // Adopt an existing VkInstance (e.g. from host app).
    // Must be called BEFORE init() if the host already created a VkInstance.
    // If not called, init() creates its own instance.
    bool adopt_vulkan_instance(VkInstance instance);

    // Bind a QWindow as a Vulkan canvas.
    // Creates VkSurfaceKHR + swapchain + command buffers + sync objects.
    // width/height are the framebuffer size in pixels: window->size() * devicePixelRatio().
    // The QWindow must have surfaceType() == QSurface::VulkanSurface.
    // Returns true on success.
    // The window is detached by itself when it is deleted or its native surface goes away
    // (QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed); attach it again when Qt has made
    // a new surface.  Its input handler is kept for that.
    bool attach_window(QWindow* window, uint32_t width, uint32_t height);
    void detach_window(QWindow* window);
    bool has_window(QWindow* window) const;

    // Recreate swapchain after resize (width/height in framebuffer pixels).
    bool resize(QWindow* window, uint32_t width, uint32_t height);
    bool resize(uint32_t width, uint32_t height);

    // Mark swapchain as needing recreation (deferred to next begin_frame).
    // Use this from resize/DPR-change events instead of calling resize() directly.
    void mark_swapchain_dirty(QWindow* window);
    void mark_swapchain_dirty();

    // Frame lifecycle — call from Qt's update/timer callback.
    bool begin_frame(QWindow* window);
    bool begin_frame();
    void render_figure(QWindow* window, Figure& figure);
    void render_figure(Figure& figure);
    void end_frame(QWindow* window);
    void end_frame();

    // Convenience: full frame lifecycle in one call.
    bool render_window(QWindow* window, Figure& figure);
    bool render_window(Figure& figure);

    // Wire per-window input handler so modular UI overlays (legend/tooltips)
    // receive the same interaction state as the canvas.
    void set_input_handler(QWindow* window, InputHandler* input);
    void set_input_handler(InputHandler* input);

    // Per-window event forwarding into ImGui (prevents global cursor bleed across
    // multiple QWindow canvases and delivers wheel, key, and text input).
    void forward_mouse_move(QWindow* window, const QPointF& window_pos);
    void forward_mouse_button(QWindow* window, int button, bool down, const QPointF& window_pos);
    void forward_wheel(QWindow* window, float dx, float dy);
    void forward_key(QWindow* window, int glfw_key, bool down, int mods = 0);
    void forward_char(QWindow* window, unsigned int codepoint);

    // Map a position in `window` coordinates (device-independent pixels, as in
    // QMouseEvent::position() / QWheelEvent::position()) to the figure layout
    // coordinates InputHandler works in.  Do not multiply by devicePixelRatio:
    // the figure is laid out in the same units as the window.
    QPointF map_to_layout(QWindow* window, const QPointF& window_pos) const;

    // Layout size and pixel scale used for `window`'s last rendered frame.
    SurfaceScale surface_scale(QWindow* window) const;

    // Accessors
    QVulkanInstance* vulkan_instance() const;
    VulkanBackend*   backend() const { return backend_.get(); }
    Renderer*        renderer() const { return renderer_.get(); }
    WindowContext*   window_context(QWindow* window) const;
    WindowContext*   window_context() const;

    // Theme applied by init() before the first frame.
    static constexpr const char* DEFAULT_THEME = "dark";

    // The runtime-owned theme manager (registered as current by init()).
    ui::ThemeManager&       theme_manager() { return theme_mgr_; }
    const ui::ThemeManager& theme_manager() const { return theme_mgr_; }

    // QPalette matching the current Spectra theme (see palette_from_theme()).  Apply it to
    // the host's native widgets (QApplication::setPalette, QStatusBar, ...) so the chrome
    // around the canvas follows the plot UI instead of the platform's light default.
    QPalette theme_palette() const;

    // Called with the theme palette once on registration (when init() has run) and again
    // whenever the theme colours change — e.g. the user picks another theme in the
    // command palette or an animated transition advances.  Changes are detected once per
    // rendered frame; poll_theme_change() checks immediately.  Pass nullptr to clear.
    using ThemeChangedCallback = std::function<void(const QPalette&)>;
    void set_theme_changed_callback(ThemeChangedCallback cb);

    // Invoke the theme callback if the theme changed since it was last notified.
    // Returns true when the callback ran.
    bool poll_theme_change();

    // Called when a window needs a frame: after forwarded input, when the mouse leaves,
    // after a theme change, when a resize was held back, and after each frame while
    // something in it still moves.  Draw on this call instead of on a timer.  It comes from
    // the Qt event loop, never from inside a frame or an input call, and at most once until
    // the next begin_frame() of that window.  It is not called for data, axes or figures
    // that the host changes itself, nor for events the host gives only to its InputHandler.
    // Pass nullptr to clear.
    using RedrawCallback = std::function<void(QWindow*)>;
    void set_redraw_callback(RedrawCallback cb);
    // True while `window` should be drawn again without a new event.
    bool needs_frame(QWindow* window) const;

    // Called once, from the event loop, when device_lost() turns true.  It may replace the
    // runtime by a new one.
    using DeviceLostCallback = std::function<void()>;
    void set_device_lost_callback(DeviceLostCallback cb);

   private:
    struct WindowState
    {
        std::unique_ptr<WindowContext>        window_ctx;
        InputHandler*                         input_handler = nullptr;
        std::chrono::steady_clock::time_point last_resize_rebuild{};
        bool                                  resize_pending           = false;
        uint32_t                              swapchain_recreate_count = 0;
        uint32_t                              frame_skip_count         = 0;
        // devicePixelRatio the swapchain was sized for; a change means the
        // window moved to a screen with another scale.
        double       device_pixel_ratio = 0.0;
        SurfaceScale surface_scale{};
        bool         resize_timer_scheduled = false;
        bool         redraw_requested       = false;

        // Per-window forwarded input state for ImGui.
        bool    has_forwarded_mouse = false;
        QPointF mouse_pos{};
        bool    mouse_down[5] = {};
        float   wheel_x       = 0.0f;
        float   wheel_y       = 0.0f;

#ifdef SPECTRA_USE_IMGUI
        // Each canvas has its own UI: hover, pressed buttons and the text field with
        // the keyboard belong to one window.
        std::unique_ptr<ImGuiIntegration>     imgui_ui;
        std::chrono::steady_clock::time_point ui_last_frame_time{};
        bool                                  ui_has_last_frame_time = false;
#endif
    };

    void mouse_left(QWindow* window);
    // Detaches `window` when it goes away.
    void watch(QWindow* window);
    // Asks the host for a frame of `window`, once until the next frame starts.
    void request_redraw(QWindow* window);
    bool animating(const WindowState& state) const;
    bool start_frame(QWindow* window);
    void report_device_lost();
    // detach_window() without forgetting the input handler.
    void release_window(QWindow* window);
#ifdef SPECTRA_USE_IMGUI
    void create_window_ui(QWindow* window, WindowState& state);
#endif

    WindowState*       find_window_state(QWindow* window);
    const WindowState* find_window_state(QWindow* window) const;

    bool initialized_ = false;

    RedrawCallback       redraw_cb_;
    DeviceLostCallback   device_lost_cb_;
    bool                 device_lost_reported_ = false;
    ThemeChangedCallback theme_changed_cb_;
    uint32_t             notified_theme_version_ = 0;
    bool                 theme_notified_         = false;

    ui::ThemeManager                                           theme_mgr_;
    std::unique_ptr<QtSurfaceHost>                             surface_host_;
    std::unique_ptr<QVulkanInstance>                           vulkan_instance_;
    std::unique_ptr<VulkanBackend>                             backend_;
    std::unique_ptr<Renderer>                                  renderer_;
    std::unordered_map<QWindow*, std::unique_ptr<WindowState>> window_states_;
    std::unordered_map<QWindow*, InputHandler*>                pending_input_handlers_;
    std::unique_ptr<QObject>                                   watcher_;
    std::unordered_set<QWindow*>                               watched_;
    QWindow*                                                   primary_window_       = nullptr;
    QWindow*                                                   current_frame_window_ = nullptr;
    uint32_t                                                   next_window_id_       = 1;

#ifdef SPECTRA_USE_IMGUI
    // One per window, kept until the window is deleted: input handlers point to them,
    // also while the window is detached.
    std::unordered_map<QWindow*, std::unique_ptr<DataInteraction>> data_interactions_;
#endif
};

}   // namespace spectra::adapters::qt
