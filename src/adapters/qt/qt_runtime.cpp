#include "qt_runtime.hpp"

#include "qt_surface_host.hpp"
#include "qt_theme.hpp"
#include "resize_throttle.hpp"

#include "render/msaa_setting.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/input/input.hpp"
#include "ui/theme/theme.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "core/figure_layout.hpp"
    #include "core/layout.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/data_interaction.hpp"
#endif

#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <utility>
#include <QtCore/QEvent>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>
#include <QtGui/QPlatformSurfaceEvent>
#include <QtGui/QWindow>

#ifdef SPECTRA_USE_IMGUI
    #include <QtGui/QCursor>
#endif

namespace spectra::adapters::qt
{

namespace
{
// Tells when the native surface of a watched window is about to be destroyed.  An event
// filter also sees the event sent by ~QWindow(), which an event() override of the
// window's class does not.
class SurfaceWatcher final : public QObject
{
   public:
    SurfaceWatcher(std::function<void(QWindow*)> on_gone, std::function<void(QWindow*)> on_leave)
        : on_gone_(std::move(on_gone)), on_leave_(std::move(on_leave))
    {
    }

    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (event->type() == QEvent::PlatformSurface
            && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType()
                   == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
            on_gone_(static_cast<QWindow*>(object));   // installed on windows only
        // A drag goes on outside the window.
        else if (event->type() == QEvent::Leave && QGuiApplication::mouseButtons() == Qt::NoButton)
            on_leave_(static_cast<QWindow*>(object));
        return false;
    }

   private:
    std::function<void(QWindow*)> on_gone_;
    std::function<void(QWindow*)> on_leave_;
};
}   // namespace

#ifdef SPECTRA_USE_IMGUI
namespace
{
// Qt cursor for this frame: the plot cursor for the active tool, else the
// shape an ImGui widget asked for (splitters, text fields, links).  The ImGui
// UI runs headless here, so nothing else forwards ImGui cursors to Qt.
Qt::CursorShape qt_cursor_for(PlotCursor plot, WidgetCursor widget)
{
    switch (plot)
    {
        case PlotCursor::OpenHand:
            return Qt::OpenHandCursor;
        case PlotCursor::Grabbing:
            return Qt::ClosedHandCursor;
        case PlotCursor::Crosshair:
            return Qt::CrossCursor;
        case PlotCursor::Text:
            return Qt::IBeamCursor;
        case PlotCursor::Default:
            break;
    }
    switch (widget)
    {
        case WidgetCursor::TextInput:
            return Qt::IBeamCursor;
        case WidgetCursor::ResizeAll:
            return Qt::SizeAllCursor;
        case WidgetCursor::ResizeNS:
            return Qt::SizeVerCursor;
        case WidgetCursor::ResizeEW:
            return Qt::SizeHorCursor;
        case WidgetCursor::ResizeNESW:
            return Qt::SizeBDiagCursor;
        case WidgetCursor::ResizeNWSE:
            return Qt::SizeFDiagCursor;
        case WidgetCursor::Hand:
            return Qt::PointingHandCursor;
        case WidgetCursor::NotAllowed:
            return Qt::ForbiddenCursor;
        case WidgetCursor::Arrow:
            break;
    }
    return Qt::ArrowCursor;
}
}   // namespace
#endif

QtRuntime::QtRuntime() = default;
QtRuntime::~QtRuntime()
{
    shutdown();
}

QtRuntime::WindowState* QtRuntime::find_window_state(QWindow* window)
{
    if (!window)
    {
        return nullptr;
    }
    auto it = window_states_.find(window);
    return it != window_states_.end() ? it->second.get() : nullptr;
}

const QtRuntime::WindowState* QtRuntime::find_window_state(QWindow* window) const
{
    if (!window)
    {
        return nullptr;
    }
    auto it = window_states_.find(window);
    return it != window_states_.end() ? it->second.get() : nullptr;
}

bool QtRuntime::adopt_vulkan_instance(VkInstance instance)
{
    if (initialized_ || instance == VK_NULL_HANDLE)
    {
        return false;
    }

    if (!vulkan_instance_)
    {
        vulkan_instance_ = std::make_unique<QVulkanInstance>();
    }

    if (vulkan_instance_->vkInstance() == VK_NULL_HANDLE)
    {
        vulkan_instance_->setVkInstance(instance);
    }

    return vulkan_instance_->vkInstance() == instance;
}

QVulkanInstance* QtRuntime::vulkan_instance() const
{
    return vulkan_instance_.get();
}

bool QtRuntime::init()
{
    if (initialized_)
    {
        return true;
    }

    // Create Qt surface host for Vulkan extension/surface queries
    surface_host_ = std::make_unique<QtSurfaceHost>();

    // Create Vulkan backend (non-headless — we have a real surface)
    backend_ = std::make_unique<VulkanBackend>();
    backend_->set_surface_host(surface_host_.get());
    if (vulkan_instance_ && vulkan_instance_->vkInstance() != VK_NULL_HANDLE)
    {
        backend_->set_external_instance(vulkan_instance_->vkInstance());
    }

    if (!backend_->init(false /*headless*/))
    {
        SPECTRA_LOG_ERROR("qt_runtime", "Failed to initialize Vulkan backend");
        return false;
    }
    backend_->set_msaa_samples(msaa_setting(0, backend_->draws_on_cpu()));

    // Adopt the VkInstance into a QVulkanInstance so Qt can use it
    if (!vulkan_instance_)
    {
        vulkan_instance_ = std::make_unique<QVulkanInstance>();
    }
    if (vulkan_instance_->vkInstance() == VK_NULL_HANDLE)
    {
        vulkan_instance_->setVkInstance(backend_->instance());
    }

    // create() initializes the Qt-side Vulkan wrapper (XCB/Wayland bridge).
    // Must be called after setVkInstance() and before surfaceForWindow().
    if (!vulkan_instance_->isValid())
    {
        if (!vulkan_instance_->create())
        {
            SPECTRA_LOG_ERROR("qt_runtime",
                              "QVulkanInstance::create() failed (VkResult="
                                  + std::to_string(static_cast<int>(vulkan_instance_->errorCode()))
                                  + ")");
            return false;
        }
    }

    // Wire the QVulkanInstance into the surface host so create_surface works
    surface_host_->set_vulkan_instance(vulkan_instance_.get());

    // Register the Qt-owned ThemeManager as the active instance.
    ui::ThemeManager::set_current(&theme_mgr_);

    // Register the built-in themes before selecting one: set_theme() on an empty manager
    // used to be a no-op, so the requested theme was lost and ImGui init later fell back
    // to "night".  Applying it here means the first presented frame already uses it.
    theme_mgr_.ensure_initialized();
    theme_mgr_.set_theme(DEFAULT_THEME);
    if (theme_mgr_.current_theme_name() != DEFAULT_THEME)
    {
        SPECTRA_LOG_WARN("qt_runtime",
                         std::string("Unknown theme '") + DEFAULT_THEME + "', using '"
                             + theme_mgr_.current_theme_name() + "'");
    }

    initialized_ = true;
    (void)poll_theme_change();   // a callback registered before init() gets the palette now
    SPECTRA_LOG_INFO("qt_runtime",
                     "Initialized (swapchain/pipelines deferred until attach_window)");
    return true;
}

void QtRuntime::shutdown()
{
    watcher_.reset();   // also ends the connections and timers that use it
    watched_.clear();

    if (!initialized_)
    {
        return;
    }

    if (backend_)
    {
        backend_->wait_idle();
    }

#ifdef SPECTRA_USE_IMGUI
    for (auto& [window, state] : window_states_)
        if (state)
            state->imgui_ui.reset();
    data_interactions_.clear();
#endif

    // Destroy per-window contexts before renderer/backend teardown.
    if (backend_)
    {
        for (auto& [window, state] : window_states_)
        {
            (void)window;
            if (!state || !state->window_ctx)
            {
                continue;
            }
            backend_->set_active_window(state->window_ctx.get());
            backend_->destroy_window_context(*state->window_ctx);
        }
        backend_->set_active_window(nullptr);
    }

    window_states_.clear();
    pending_input_handlers_.clear();
    primary_window_       = nullptr;
    current_frame_window_ = nullptr;
    next_window_id_       = 1;

    renderer_.reset();
    backend_.reset();

    surface_host_.reset();
    vulkan_instance_.reset();

    ui::ThemeManager::set_current(nullptr);

    theme_notified_ = false;
    initialized_    = false;
    SPECTRA_LOG_INFO("qt_runtime", "Shutdown complete");
}

bool QtRuntime::attach_window(QWindow* window, uint32_t width, uint32_t height)
{
    if (!initialized_ || !window)
    {
        return false;
    }

    if (has_window(window))
    {
        if (!primary_window_)
        {
            primary_window_ = window;
        }
        return true;
    }

    // Ensure the QWindow has VulkanSurface type
    if (window->surfaceType() != QSurface::VulkanSurface)
    {
        window->setSurfaceType(QSurface::VulkanSurface);
    }

    // Bind QVulkanInstance to the window
    if (window->vulkanInstance() != vulkan_instance_.get())
    {
        window->setVulkanInstance(vulkan_instance_.get());
    }

    auto state                       = std::make_unique<WindowState>();
    state->window_ctx                = VulkanBackend::create_window_context();
    state->window_ctx->id            = next_window_id_++;
    state->window_ctx->native_window = static_cast<void*>(window);
    state->device_pixel_ratio        = window->devicePixelRatio();
    state->surface_scale = compute_surface_scale(window->width(), window->height(), width, height);

    if (auto pending_it = pending_input_handlers_.find(window);
        pending_it != pending_input_handlers_.end())
    {
        state->input_handler = pending_it->second;
    }

    if (!backend_->init_window_context(*state->window_ctx, width, height))
    {
        SPECTRA_LOG_ERROR("qt_runtime", "Failed to initialize window context");
        return false;
    }

    // First attached window initializes shared renderer resources.
    if (!renderer_)
    {
        backend_->set_active_window(state->window_ctx.get());
        renderer_ = std::make_unique<Renderer>(*backend_, theme_mgr_);
        if (!renderer_->init())
        {
            SPECTRA_LOG_ERROR("qt_runtime", "Failed to initialize renderer");
            backend_->destroy_window_context(*state->window_ctx);
            return false;
        }
    }

    backend_->set_active_window(state->window_ctx.get());
    backend_->ensure_pipelines();

#ifdef SPECTRA_USE_IMGUI
    create_window_ui(window, *state);
#endif

    window_states_.emplace(window, std::move(state));
    watch(window);
    if (!primary_window_)
    {
        primary_window_ = window;
    }

    SPECTRA_LOG_INFO("qt_runtime",
                     "Window attached: " + std::to_string(width) + "x" + std::to_string(height));
    return true;
}

#ifdef SPECTRA_USE_IMGUI
void QtRuntime::create_window_ui(QWindow* window, WindowState& state)
{
    state.imgui_ui = make_imgui_integration();
    // Must be wired before init_headless(): it initializes the theme and the
    // overlay draw path dereferences the theme manager unconditionally.
    state.imgui_ui->set_theme_manager(&theme_mgr_);
    if (!state.imgui_ui->init_headless(*backend_,
                                       state.surface_scale.layout_width,
                                       state.surface_scale.layout_height))
    {
        SPECTRA_LOG_WARN("qt_runtime",
                         "ImGui headless init failed — this window renders the canvas only");
        state.imgui_ui.reset();
        return;
    }
    auto& data = data_interactions_[window];
    if (!data)
    {
        data = std::make_unique<DataInteraction>();
        data->set_theme_manager(&theme_mgr_);
    }
    state.imgui_ui->set_data_interaction(data.get());
    if (state.input_handler)
    {
        state.imgui_ui->set_input_handler(state.input_handler);
        state.input_handler->set_data_interaction(data.get());
    }
}
#endif

void QtRuntime::set_redraw_callback(RedrawCallback cb)
{
    redraw_cb_ = std::move(cb);
    for (auto& [window, state] : window_states_)
        state->redraw_requested = false;
}

void QtRuntime::request_redraw(QWindow* window)
{
    auto* state = find_window_state(window);
    if (!redraw_cb_ || !state || state->redraw_requested || !watcher_)
        return;
    state->redraw_requested = true;
    // From the event loop: the host may draw in the callback, and this may be inside a frame.
    QTimer::singleShot(0,
                       watcher_.get(),
                       [this, target = QPointer<QWindow>(window)]
                       {
                           const auto* st = target ? find_window_state(target.data()) : nullptr;
                           if (!st || !st->redraw_requested)
                               return;   // gone, or drawn since
                           if (const RedrawCallback cb = redraw_cb_)
                               cb(target.data());
                       });
}

bool QtRuntime::animating(const WindowState& state) const
{
#ifdef SPECTRA_USE_IMGUI
    if (state.imgui_ui && state.imgui_ui->has_active_chrome_animations())
        return true;
#endif
    if (state.input_handler && state.input_handler->has_active_animations())
        return true;
    return theme_mgr_.is_transitioning();
}

bool QtRuntime::needs_frame(QWindow* window) const
{
    const auto* state = find_window_state(window);
    return state && (state->redraw_requested || state->resize_pending || animating(*state));
}

bool QtRuntime::device_lost() const
{
    return backend_ && backend_->is_device_lost();
}

void QtRuntime::set_device_lost_callback(DeviceLostCallback cb)
{
    device_lost_cb_ = std::move(cb);
}

// Hover, tooltip and crosshair end with the mouse; Qt sends no move event for it.
void QtRuntime::mouse_left(QWindow* window)
{
    auto* state = find_window_state(window);
    if (!state)
        return;
    state->has_forwarded_mouse = false;
    std::fill(std::begin(state->mouse_down), std::end(state->mouse_down), false);
#ifdef SPECTRA_USE_IMGUI
    if (state->input_handler)
        state->input_handler->clear_cursor_readout();
#endif
    request_redraw(window);
}

void QtRuntime::watch(QWindow* window)
{
    if (!watcher_)
        watcher_ = std::make_unique<SurfaceWatcher>([this](QWindow* w) { release_window(w); },
                                                    [this](QWindow* w) { mouse_left(w); });
    if (!watched_.insert(window).second)
        return;
    window->installEventFilter(watcher_.get());
    QObject::connect(window,
                     &QObject::destroyed,
                     watcher_.get(),
                     [this, window]
                     {
                         release_window(window);
                         pending_input_handlers_.erase(window);
                         watched_.erase(window);
#ifdef SPECTRA_USE_IMGUI
                         data_interactions_.erase(window);
#endif
                     });
}

void QtRuntime::detach_window(QWindow* window)
{
    if (has_window(window))
        pending_input_handlers_.erase(window);
    release_window(window);
}

void QtRuntime::release_window(QWindow* window)
{
    if (!initialized_ || !window)
    {
        return;
    }

    auto it = window_states_.find(window);
    if (it == window_states_.end())
    {
        return;
    }

    auto* state = it->second.get();
    if (backend_ && state && state->window_ctx)
    {
        backend_->set_active_window(state->window_ctx.get());
#ifdef SPECTRA_USE_IMGUI
        if (state->imgui_ui)
        {
            backend_->wait_idle();   // the last frame may still use its buffers
            state->imgui_ui.reset();
        }
#endif
        backend_->destroy_window_context(*state->window_ctx);
    }

    if (current_frame_window_ == window)
    {
        current_frame_window_ = nullptr;
    }

    window_states_.erase(it);

    if (primary_window_ == window)
    {
        primary_window_ = window_states_.empty() ? nullptr : window_states_.begin()->first;
    }

    if (backend_)
    {
        WindowContext* next_ctx = nullptr;
        if (auto* primary_state = find_window_state(primary_window_))
        {
            next_ctx = primary_state->window_ctx.get();
        }
        backend_->set_active_window(next_ctx);
    }
}

bool QtRuntime::has_window(QWindow* window) const
{
    return find_window_state(window) != nullptr;
}

SurfaceScale QtRuntime::surface_scale(QWindow* window) const
{
    if (const auto* state = find_window_state(window))
    {
        return state->surface_scale;
    }
    return SurfaceScale{};
}

QPointF QtRuntime::map_to_layout(QWindow* window, const QPointF& window_pos) const
{
    const auto* state = find_window_state(window);
    if (!state || !window)
    {
        return window_pos;
    }
    const LayoutPoint p = window_to_layout(state->surface_scale,
                                           window->width(),
                                           window->height(),
                                           static_cast<float>(window_pos.x()),
                                           static_cast<float>(window_pos.y()));
    return QPointF(p.x, p.y);
}

bool QtRuntime::resize(QWindow* window, uint32_t width, uint32_t height)
{
    if (!initialized_ || !window || width == 0 || height == 0)
    {
        return false;
    }

    auto* state = find_window_state(window);
    if (!state || !state->window_ctx || !backend_)
    {
        return false;
    }

    backend_->set_active_window(state->window_ctx.get());
    return backend_->recreate_swapchain_for(*state->window_ctx, width, height);
}

bool QtRuntime::resize(uint32_t width, uint32_t height)
{
    return resize(primary_window_, width, height);
}

void QtRuntime::mark_swapchain_dirty(QWindow* window)
{
    if (!initialized_ || !window)
    {
        return;
    }

    auto* state = find_window_state(window);
    if (!state || !state->window_ctx)
    {
        return;
    }

    state->resize_pending              = true;
    state->window_ctx->swapchain_dirty = true;

    SPECTRA_LOG_DEBUG("qt_runtime", "Swapchain marked dirty for window {}", state->window_ctx->id);
}

void QtRuntime::mark_swapchain_dirty()
{
    mark_swapchain_dirty(primary_window_);
}

void QtRuntime::report_device_lost()
{
    if (device_lost_reported_ || !device_lost_cb_ || !watcher_ || !device_lost())
        return;
    device_lost_reported_ = true;
    QTimer::singleShot(0,
                       watcher_.get(),
                       [cb = device_lost_cb_]
                       {
                           const DeviceLostCallback call = cb;   // it may delete the runtime
                           call();
                       });
}

bool QtRuntime::begin_frame(QWindow* window)
{
    if (auto* state = find_window_state(window))
        state->redraw_requested = false;   // what changes from here on needs another frame
    const bool started = start_frame(window);
    report_device_lost();
    return started;
}

bool QtRuntime::start_frame(QWindow* window)
{
    if (!initialized_ || !window || !backend_ || !renderer_)
    {
        return false;
    }

    auto* state = find_window_state(window);
    if (!state || !state->window_ctx)
    {
        return false;
    }

    backend_->set_active_window(state->window_ctx.get());

    // devicePixelRatio changes when the window moves to a screen with another
    // scale: the logical size stays, the framebuffer size does not, and not
    // every platform reports that as OUT_OF_DATE.  Recreate right away (no
    // wait unless a resize is also pending).
    const double dpr = window->devicePixelRatio();
    if (dpr != state->device_pixel_ratio)
    {
        SPECTRA_LOG_DEBUG("qt_runtime",
                          "devicePixelRatio of window {} changed {} -> {}",
                          state->window_ctx->id,
                          state->device_pixel_ratio,
                          dpr);
        state->device_pixel_ratio          = dpr;
        state->window_ctx->swapchain_dirty = true;
    }

    // Handle swapchain recreation if needed (dirty from resize or OUT_OF_DATE)
    if (state->window_ctx->swapchain_dirty || state->window_ctx->swapchain_invalidated)
    {
        // Rebuild at most every k_resize_interval while resize events keep coming.
        // OUT_OF_DATE from present is always immediate (must recreate).
        if (state->resize_pending && !state->window_ctx->swapchain_invalidated)
        {
            const auto wait =
                resize_wait(std::chrono::steady_clock::now(), state->last_resize_rebuild);
            if (wait.count() > 0)
            {
                ++state->frame_skip_count;
                SPECTRA_LOG_DEBUG("qt_runtime",
                                  "Resize: next rebuild in {}ms, skipping frame for window {} "
                                  "(skip #{})",
                                  wait.count(),
                                  state->window_ctx->id,
                                  state->frame_skip_count);
                // Schedule a wakeup for the end of the wait so event-driven
                // Qt hosts never stall on the final skipped resize frame.
                if (!state->resize_timer_scheduled)
                {
                    state->resize_timer_scheduled = true;
                    QPointer<QWindow> target(window);
                    QTimer::singleShot(static_cast<int>(wait.count()),
                                       watcher_.get(),
                                       [this, target]()
                                       {
                                           if (!target)
                                               return;
                                           if (auto* st = find_window_state(target.data()))
                                               st->resize_timer_scheduled = false;
                                           if (redraw_cb_)
                                               request_redraw(target.data());
                                           else
                                               target->requestUpdate();
                                       });
                }
                return false;
            }
            state->resize_timer_scheduled = false;
        }

        platform::SurfaceSize sz{};
        if (surface_host_ && surface_host_->framebuffer_size(static_cast<void*>(window), sz)
            && sz.width > 0 && sz.height > 0)
        {
            ++state->swapchain_recreate_count;
            SPECTRA_LOG_DEBUG("qt_runtime",
                              "Recreating swapchain for window {}: {}x{} (recreate #{}, dirty={}, "
                              "invalidated={})",
                              state->window_ctx->id,
                              sz.width,
                              sz.height,
                              state->swapchain_recreate_count,
                              state->window_ctx->swapchain_dirty,
                              state->window_ctx->swapchain_invalidated);

            if (!backend_->recreate_swapchain_for(*state->window_ctx, sz.width, sz.height))
            {
                SPECTRA_LOG_WARN("qt_runtime",
                                 "Swapchain recreation failed for window {}",
                                 state->window_ctx->id);
                return false;
            }
            state->window_ctx->swapchain_dirty       = false;
            state->window_ctx->swapchain_invalidated = false;
            state->resize_pending                    = false;
            state->last_resize_rebuild               = std::chrono::steady_clock::now();

#ifdef SPECTRA_USE_IMGUI
            if (state->imgui_ui)
            {
                state->imgui_ui->on_swapchain_recreated(*backend_);
            }
#endif
        }
        else
        {
            ++state->frame_skip_count;
            SPECTRA_LOG_DEBUG(
                "qt_runtime",
                "Surface not ready (minimized?) for window {} — skipping frame (skip #{})",
                state->window_ctx->id,
                state->frame_skip_count);
            return false;   // Surface not ready (minimized, etc.)
        }
    }

    // Wait on all OTHER windows' in-flight fences before recording commands.
    // The Renderer shares text vertex buffers and overlay scratch buffers across
    // windows. Without this wait, this window's host-side uploads (text vertices,
    // tick geometry) overwrite memory that another window's submitted-but-not-yet-
    // executed command buffer is still reading on the GPU — causing tick label
    // flicker and geometry corruption on the other canvas.
    for (auto& [other_win, other_state] : window_states_)
    {
        if (other_win != window && other_state && other_state->window_ctx)
        {
            backend_->wait_window_fences(*other_state->window_ctx);
        }
    }

    if (!backend_->begin_frame())
    {
        return false;
    }

    renderer_->flush_pending_deletions();
    current_frame_window_ = window;
    return true;
}

bool QtRuntime::begin_frame()
{
    return begin_frame(primary_window_);
}

void QtRuntime::render_figure(QWindow* window, Figure& figure)
{
    if (!initialized_ || !window || !backend_ || !renderer_)
    {
        return;
    }

    auto* state = find_window_state(window);
    if (!state || !state->window_ctx)
    {
        return;
    }

    if (current_frame_window_ != window)
    {
        return;
    }

    backend_->set_active_window(state->window_ctx.get());

    // The swapchain is in framebuffer pixels; lay the figure and the UI out in
    // the window's device-independent pixels and draw them pixel_scale times
    // larger (same scheme as EmbedSurface::set_dpi_scale and the GLFW app).
    const uint32_t fb_w  = backend_->swapchain_width();
    const uint32_t fb_h  = backend_->swapchain_height();
    SurfaceScale   scale = compute_surface_scale(window->width(), window->height(), fb_w, fb_h);
    backend_->set_pixel_scale(scale.pixel_scale);
    if (backend_->pixel_scale() != scale.pixel_scale)
    {
        // Backend draws 1:1 only: lay out in framebuffer pixels instead.
        backend_->set_pixel_scale(1.0f);
        scale = SurfaceScale{fb_w, fb_h, 1.0f};
    }
    state->surface_scale = scale;

    const uint32_t lw = scale.layout_width;
    const uint32_t lh = scale.layout_height;
    const auto     sw = static_cast<float>(lw);
    const auto     sh = static_cast<float>(lh);

    const bool size_changed = (figure.width() != lw || figure.height() != lh);
    if (size_changed)
    {
        figure.set_size(lw, lh);
    }

    bool layout_applied = false;

#ifdef SPECTRA_USE_IMGUI
    ImGuiIntegration* const imgui_ui = state->imgui_ui.get();
    const auto              data_it  = data_interactions_.find(window);
    DataInteraction* const  data =
        data_it != data_interactions_.end() ? data_it->second.get() : nullptr;
    if (imgui_ui)
    {
        if (state->input_handler)
        {
            imgui_ui->set_input_handler(state->input_handler);
            if (data)
            {
                state->input_handler->set_data_interaction(data);
                const auto& readout = state->input_handler->cursor_readout();
                imgui_ui->set_cursor_data(readout.data_x, readout.data_y, readout.valid);
                data->update(readout, figure);
                if (readout.over_3d)
                {
                    double     x = 0.0, y = 0.0, z = 0.0;
                    const bool picked = data->readout_3d(x, y, z);
                    imgui_ui->set_cursor_data_3d(x, y, z, picked);
                }
            }
        }
        else
        {
            imgui_ui->set_input_handler(nullptr);
            if (data)
            {
                CursorReadout no_cursor;
                no_cursor.valid = false;
                data->update(no_cursor, figure);
                imgui_ui->set_cursor_data(0.0f, 0.0f, false);
            }
        }

        float      dt  = 1.0f / 60.0f;
        const auto now = std::chrono::steady_clock::now();
        if (state->ui_has_last_frame_time)
        {
            dt = std::chrono::duration<float>(now - state->ui_last_frame_time).count();
            dt = std::clamp(dt, 1.0f / 240.0f, 0.1f);
        }
        state->ui_last_frame_time     = now;
        state->ui_has_last_frame_time = true;

        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w = sw;
        fi.display_h = sh;
        fi.dt        = dt;
        fi.dpi_scale = scale.pixel_scale;

        // Prefer per-window forwarded mouse/wheel state; only fall back to global cursor
        // when the window has no forwarded events AND is actively focused.
        if (state->has_forwarded_mouse)
        {
            const LayoutPoint mouse = window_to_layout(scale,
                                                       window->width(),
                                                       window->height(),
                                                       static_cast<float>(state->mouse_pos.x()),
                                                       static_cast<float>(state->mouse_pos.y()));
            fi.mouse_x              = mouse.x;
            fi.mouse_y              = mouse.y;
            for (int i = 0; i < 5; ++i)
                fi.mouse_down[i] = state->mouse_down[i];
        }
        else if (window->isActive())
        {
            const QPointF     local_pos = window->mapFromGlobal(QCursor::pos().toPointF());
            const LayoutPoint mouse     = window_to_layout(scale,
                                                       window->width(),
                                                       window->height(),
                                                       static_cast<float>(local_pos.x()),
                                                       static_cast<float>(local_pos.y()));
            fi.mouse_x                  = mouse.x;
            fi.mouse_y                  = mouse.y;

            const Qt::MouseButtons buttons = QGuiApplication::mouseButtons();
            fi.mouse_down[0]               = (buttons & Qt::LeftButton) != 0;
            fi.mouse_down[1]               = (buttons & Qt::RightButton) != 0;
            fi.mouse_down[2]               = (buttons & Qt::MiddleButton) != 0;
        }
        fi.mouse_wheel   = state->wheel_y;
        fi.mouse_wheel_h = state->wheel_x;
        state->wheel_y   = 0.0f;
        state->wheel_x   = 0.0f;

        imgui_ui->new_frame_headless(fi);
        imgui_ui->build_ui(figure);

        const Qt::CursorShape cursor =
            qt_cursor_for(imgui_ui->plot_cursor(), imgui_ui->widget_cursor());
        if (window->cursor().shape() != cursor)
            window->setCursor(QCursor(cursor));

        auto& lm = imgui_ui->get_layout_manager();

        const Rect  canvas    = lm.canvas_rect();
        const auto& fig_style = figure.style();
        // The plot text and its room follow the interface scale the host has set.
        const float ui_scale = theme_mgr_.ui_scale();
        Margins     fig_margins;
        fig_margins.left = fig_style.margin_left * ui_scale;
        fig_margins.right =
            LayoutManager::plot_margin_right(fig_style.margin_right * ui_scale, ui_scale);
        fig_margins.top    = fig_style.margin_top * ui_scale;
        fig_margins.bottom = fig_style.margin_bottom * ui_scale;

        layout_figure(figure, canvas, fig_margins, 0.0f, ui_scale);

        layout_applied = true;
    }
#endif

    if (!layout_applied && size_changed)
    {
        // Canvas-only fallback when ImGui integration is unavailable.
        figure.compute_layout();
    }

    // Series data is uploaded by render_figure_content(), only when dirty
    // (see EmbedSurface::Impl::render_frame).

    // render_figure_content() already calls render_plot_text() and
    // render_plot_geometry() internally — do NOT call them again here.
    renderer_->begin_render_pass();
    // The ImGui overlay (when built) draws the interactive legend; otherwise
    // the renderer draws it.
    bool legend_overlay = false;
#ifdef SPECTRA_USE_IMGUI
    legend_overlay = imgui_ui && data;
#endif
    renderer_->set_legend_overlay_active(legend_overlay);
    renderer_->render_figure_content(figure);
    renderer_->render_text(sw, sh);

#ifdef SPECTRA_USE_IMGUI
    if (imgui_ui)
    {
        imgui_ui->render(*backend_);
    }
#endif

    renderer_->end_render_pass();

    // build_ui() may have switched theme (command palette, theme menu): restyle the
    // host's native chrome to match.
    (void)poll_theme_change();
}

QPalette QtRuntime::theme_palette() const
{
    return palette_from_theme(theme_mgr_.colors());
}

void QtRuntime::set_theme_changed_callback(ThemeChangedCallback cb)
{
    theme_changed_cb_ = std::move(cb);
    theme_notified_   = false;
    (void)poll_theme_change();
}

bool QtRuntime::poll_theme_change()
{
    if (!initialized_ || !theme_changed_cb_)
    {
        return false;
    }
    const uint32_t version = theme_mgr_.theme_version();
    if (theme_notified_ && version == notified_theme_version_)
    {
        return false;
    }
    theme_notified_         = true;
    notified_theme_version_ = version;
    for (const auto& [window, state] : window_states_)
        request_redraw(window);
    theme_changed_cb_(theme_palette());
    return true;
}

void QtRuntime::render_figure(Figure& figure)
{
    render_figure(primary_window_, figure);
}

bool QtRuntime::render_window(QWindow* window, Figure& figure)
{
    if (!begin_frame(window))
    {
        return false;
    }
    render_figure(window, figure);
    end_frame(window);
    return true;
}

bool QtRuntime::render_window(Figure& figure)
{
    return render_window(primary_window_, figure);
}

void QtRuntime::end_frame(QWindow* window)
{
    if (!initialized_ || !window || !backend_)
    {
        return;
    }

    auto* state = find_window_state(window);
    if (!state || !state->window_ctx)
    {
        return;
    }

    if (current_frame_window_ != window)
    {
        return;
    }

    backend_->set_active_window(state->window_ctx.get());
    backend_->end_frame();
    current_frame_window_ = nullptr;
    if (animating(*state))
        request_redraw(window);
    report_device_lost();
}

void QtRuntime::end_frame()
{
    end_frame(primary_window_);
}

void QtRuntime::set_input_handler(QWindow* window, InputHandler* input)
{
    if (!window)
    {
        return;
    }

    pending_input_handlers_[window] = input;
    watch(window);

    if (auto* state = find_window_state(window))
    {
        state->input_handler = input;

#ifdef SPECTRA_USE_IMGUI
        if (const auto data = data_interactions_.find(window);
            data != data_interactions_.end() && input)
        {
            input->set_data_interaction(data->second.get());
        }
#endif
    }
}

void QtRuntime::set_input_handler(InputHandler* input)
{
    set_input_handler(primary_window_, input);
}

void QtRuntime::forward_mouse_move(QWindow* window, const QPointF& window_pos)
{
    if (auto* state = find_window_state(window ? window : primary_window_))
    {
        state->has_forwarded_mouse = true;
        state->mouse_pos           = window_pos;
        request_redraw(window ? window : primary_window_);
    }
}

void QtRuntime::forward_mouse_button(QWindow*       window,
                                     int            button,
                                     bool           down,
                                     const QPointF& window_pos)
{
    if (auto* state = find_window_state(window ? window : primary_window_))
    {
        state->has_forwarded_mouse = true;
        state->mouse_pos           = window_pos;
        if (button >= 0 && button < 5)
            state->mouse_down[button] = down;
        request_redraw(window ? window : primary_window_);
    }
}

void QtRuntime::forward_wheel(QWindow* window, float dx, float dy)
{
    if (auto* state = find_window_state(window ? window : primary_window_))
    {
        state->wheel_x += dx;
        state->wheel_y += dy;
        request_redraw(window ? window : primary_window_);
    }
}

void QtRuntime::forward_key(QWindow* window, int glfw_key, bool down, int mods)
{
#ifdef SPECTRA_USE_IMGUI
    if (auto* state = find_window_state(window ? window : primary_window_);
        state && state->imgui_ui)
    {
        state->imgui_ui->add_headless_key_event(glfw_key, down, mods);
        request_redraw(window ? window : primary_window_);
    }
#else
    (void)window;
    (void)glfw_key;
    (void)down;
    (void)mods;
#endif
}

void QtRuntime::forward_char(QWindow* window, unsigned int codepoint)
{
#ifdef SPECTRA_USE_IMGUI
    if (auto* state = find_window_state(window ? window : primary_window_);
        state && state->imgui_ui)
    {
        state->imgui_ui->add_headless_char(codepoint);
        request_redraw(window ? window : primary_window_);
    }
#else
    (void)window;
    (void)codepoint;
#endif
}

WindowContext* QtRuntime::window_context(QWindow* window) const
{
    if (auto* state = find_window_state(window))
    {
        return state->window_ctx.get();
    }
    return nullptr;
}

WindowContext* QtRuntime::window_context() const
{
    return window_context(primary_window_);
}

}   // namespace spectra::adapters::qt
