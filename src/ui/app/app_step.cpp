// app_step.cpp — Frame-by-frame control API for App.
// Extracts init / step / shutdown from app_inproc.cpp so external
// drivers (QA agent, test harnesses) can pump frames individually.

#include <spectra/app.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

#include "anim/frame_scheduler.hpp"
#include "adapters/data_source_registry.hpp"
#include "adapters/data_source_topics.hpp"
#include "io/export_registry.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "math/data_transform.hpp"
#include "render/msaa_setting.hpp"
#include "render/renderer.hpp"
#include "ui/app/render_to_file.hpp"
#include "ui/app/figure_clock.hpp"
#include "ui/app/run_mode.hpp"
#include "io/svg_export_internal.hpp"
#include "render/series_type_registry.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#ifdef SPECTRA_USE_WEBGPU
    #include "render/webgpu/wgpu_backend.hpp"
#endif
#include "ui/commands/command_queue.hpp"
#include "session_runtime.hpp"
#include "window_runtime.hpp"
#include "window_ui_context_runtime.hpp"
#include "window_manager_bootstrap.hpp"
#include "window_ui_context_builder.hpp"
#include "window_ui_context.hpp"
#include "window_png_export.hpp"
#include "core/data_binding.hpp"
#include "ui/workspace/plugin_api.hpp"
#include "ui/workspace/native_plugin_loader.hpp"
#include "ui/workspace/plugin_ui_registry.hpp"
#include "ui/workspace/host_build_id.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "ui/app/window_host.hpp"
#include "ui/window/app_identity.hpp"
#include "ui/app/app_native_plugin_host.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/app/window_memory.hpp"
#include "core/config_paths.hpp"
#include "ui/settings/settings_store.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>

    #include "render/pixel_scale.hpp"
    #include "ui/input/input.hpp"
    #include "ui/window/glfw_adapter.hpp"
    #ifdef __EMSCRIPTEN__
        #include <emscripten.h>
    #endif
#endif

#ifdef SPECTRA_USE_SDL3
    #include <SDL3/SDL.h>
    #include "ui/window/sdl3_adapter.hpp"
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "register_commands.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/workspace/workspace.hpp"
#endif

#include "ui/automation/automation_security.hpp"
#include "ui/automation/automation_server.hpp"
#include "ui/automation/mcp_server.hpp"
#include "ui/native_dialog_policy.hpp"

#include "ui/app/csv_follow_host.hpp"
#include "ui/app/stdin_spool.hpp"
#include "ui/app/update_check.hpp"

#include "../../app/inproc_topic_server.hpp"
#include "daemon/bridges/udp_json_bridge.hpp"

#include "perf_metrics.hpp"

#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#ifdef __linux__
    #include <dlfcn.h>
#endif

namespace spectra
{

// ─── App ctor/dtor (must be here where AppRuntime is complete) ───────────────
App::App(const AppConfig& config) : App(config, nullptr) {}

App::App(const AppConfig& config, const VulkanBackend* device_of) : config_(config)
{
    if (!config_.headless)
        PerfMetrics::instance().mark_startup_begin();

    // Install the default console/file sinks unless the host application has
    // already configured logging (its own sinks or setup_dual_logging()).
    spectra::ensure_default_logging();

    SPECTRA_LOG_INFO("app",
                     "Initializing Spectra application (headless: "
                         + std::string(config_.headless ? "true" : "false") + ")");

    const bool multiproc = runs_through_backend(config_);
    SPECTRA_LOG_INFO("app", "Runtime mode: " + std::string(multiproc ? "multiproc" : "inproc"));

#ifdef SPECTRA_USE_SDL3
    // SDL must be initialized before VulkanBackend::init() because
    // SDL_Vulkan_GetInstanceExtensions() is called during Vulkan instance
    // creation and requires the SDL video subsystem to be running.
    if (!config_.headless)
    {
        // Desktops list the windows of an app under this name.
        SDL_SetHint(SDL_HINT_APP_ID, window_class(this_desktop_app_id()).c_str());
        if (!SDL_Init(SDL_INIT_VIDEO))
        {
            SPECTRA_LOG_ERROR("app",
                              std::string("Failed to pre-initialize SDL video: ") + SDL_GetError());
            return;
        }
    }
#endif

    auto vulkan = std::make_unique<VulkanBackend>();
    if (device_of)
        vulkan->share_device(*device_of);
    backend_ = std::move(vulkan);
#ifdef SPECTRA_USE_WEBGPU
    if (config_.backend == RenderBackend::WebGPU)
        backend_ = std::make_unique<WebGPUBackend>();
#endif
    if (!backend_->init(config_.headless))
    {
        SPECTRA_LOG_ERROR("app",
                          "Failed to initialize Vulkan backend (no usable Vulkan driver/device?). "
                          "Nothing will be rendered or exported; check App::ok().");
#ifdef SPECTRA_USE_GLFW
        // Vulkan instance creation initializes GLFW to query the required surface
        // extensions. No window will ever be created now, so release the display
        // connection instead of leaking it for the lifetime of the process.
        if (!config_.headless)
            glfwTerminate();
#endif
        return;
    }
    backend_->set_msaa_samples(
        msaa_setting(config_.msaa, !config_.headless && backend_->draws_on_cpu()));

    // Create the App-owned ThemeManager and register it as the active instance
    // so ThemeManager::instance() returns this object instead of the fallback
    // singleton for the lifetime of this App.
    // (Thread-scoped when another App in this process already owns it, e.g.
    // the Export dialog's headless preview App on a worker thread.)
    theme_mgr_ = std::make_unique<ui::ThemeManager>();
    theme_mgr_->set_styles_imgui(!config_.headless);
    ui::ThemeManager::claim_current(theme_mgr_.get());
    theme_mgr_->ensure_initialized();

    renderer_ = std::make_unique<Renderer>(*backend_, *theme_mgr_);
    if (!renderer_->init())
    {
        SPECTRA_LOG_ERROR("app", "Failed to initialize renderer");
        return;
    }

    initialized_ = true;
    if (!config_.headless)
        PerfMetrics::instance().mark_startup_end();
    SPECTRA_LOG_INFO("app", "Spectra application initialized successfully");
}

App::~App()
{
    // Guard each destruction step with try-catch.  On CI with lavapipe
    // (software Vulkan), non-deterministic std::system_error("Invalid
    // argument") can be thrown from deep inside member destructors
    // (likely from pthread operations in the software driver).  Since
    // destructors are noexcept, an uncaught throw triggers std::terminate.
    try
    {
        shutdown_runtime();
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("shutdown", std::string("Exception in shutdown_runtime: ") + e.what());
    }
    catch (...)
    {
    }

    try
    {
        runtime_.reset();
    }
    catch (...)
    {
    }

    try
    {
        renderer_.reset();
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("shutdown", std::string("Exception in ~Renderer: ") + e.what());
    }
    catch (...)
    {
    }

    // Clear the singleton pointer before the ThemeManager member is destroyed
    // to prevent any remaining call sites from dereferencing a dangling pointer.
    ui::ThemeManager::release_current(theme_mgr_.get());
    theme_mgr_.reset();
    if (backend_)
    {
        try
        {
            backend_->shutdown();
        }
        catch (...)
        {
        }
    }

#ifdef SPECTRA_USE_SDL3
    // Balance the pre-backend SDL_Init(SDL_INIT_VIDEO) call made before
    // VulkanBackend::init().  SdlAdapter::shutdown() already decremented the
    // SDL subsystem reference count once (via SDL_Quit); this call brings
    // the count to zero and fully releases the video subsystem.
    if (!config_.headless && SDL_WasInit(SDL_INIT_VIDEO))
        SDL_Quit();
#endif
}

// ─── Native plugin host ──────────────────────────────────────────────────────
namespace
{
// Native plugins resolve Spectra's symbols from the executable, so only an
// executable that exports them can host one (the spectra app and the window
// agent do; the adapters' own executables do not).
bool host_exports_spectra_symbols()
{
#ifdef __linux__
    return dlsym(RTLD_DEFAULT, "spectra_host_build_id") != nullptr;
#else
    return false;
#endif
}
}   // namespace

// ─── AppRuntime: all state that lives across frames ──────────────────────────
struct App::AppRuntime
{
    AppRuntime(const AppRuntime&)            = delete;
    AppRuntime& operator=(const AppRuntime&) = delete;

    CommandQueue   cmd_queue;
    FrameScheduler scheduler;
    SessionRuntime session;

    // Host registries the plugin manager points to: declared before it so
    // they outlive it even if ~AppRuntime has to unload plugins itself.
    ExportFormatRegistry    export_format_registry;
    logs::LogReaderRegistry log_reader_registry;   // log browser readers (ULog, MCAP)
    FileOpenHandlers        file_open_handlers;    // file types plugins open
    DataSourceRegistry      data_source_registry;
    SeriesTypeRegistry      series_type_registry;
    PluginUiRegistry        plugin_ui;   // C plugins' panels and menu items (before plugin_manager)
    PluginManager           plugin_manager;
    // UI context whose command registry, shortcuts and undo stack the plugin
    // manager uses (headless context or a window's).  Plugins are unloaded
    // or re-hosted before it is destroyed (see App::release_plugin_ui_host).
    WindowUIContext* plugin_host_ctx = nullptr;

    std::unique_ptr<ui::settings::SettingsStore> settings_store;

    FrameState frame_state;
    uint64_t   frame_number    = 0;
    bool       has_framebuffer = false;   // headless: create_offscreen_framebuffer() worked

    WindowUIContext*                 ui_ctx_ptr = nullptr;
    std::unique_ptr<WindowUIContext> headless_ui_ctx;

    Figure*  active_figure    = nullptr;
    FigureId active_figure_id = INVALID_FIGURE_ID;

#ifdef SPECTRA_USE_GLFW
    std::unique_ptr<GlfwAdapter>   glfw;
    std::unique_ptr<WindowManager> window_mgr;
    // Pan/zoom for backends without WindowManager (WebGPU, incl. the browser
    // build): GLFW callbacks feed this handler directly.
    std::unique_ptr<InputHandler>         simple_input;
    std::chrono::steady_clock::time_point simple_input_last;
    Figure*                               simple_input_fig = nullptr;
#endif

#ifdef SPECTRA_USE_SDL3
    std::unique_ptr<Sdl3Adapter>   sdl3;
    std::unique_ptr<WindowManager> window_mgr;
#endif

#ifdef SPECTRA_USE_IMGUI
    std::unique_ptr<WindowMemory> window_memory;   // AppConfig::remember_window
#endif

    // Native plugins (after window_mgr: destroyed before the windows).  The
    // loader is declared last so it detaches from window_hosts first.
    std::unique_ptr<AppNativePluginHost>            native_host;
    std::map<uint32_t, std::unique_ptr<WindowHost>> window_hosts;
    std::unique_ptr<NativePluginLoader>             native_plugins;

#ifdef SPECTRA_USE_FFMPEG
    std::unique_ptr<VideoExporter> video_exporter;
    std::vector<uint8_t>           video_frame_pixels;
    bool                           is_recording         = false;
    uint64_t                       video_frames_written = 0;
#endif

    // Wall-clock for frame timing
    std::chrono::steady_clock::time_point last_step_time;

    std::unique_ptr<AutomationServer> auto_server;
    std::unique_ptr<McpServer>        mcp_server;

    std::unique_ptr<CsvFollowHost> csv_follow;

    std::unique_ptr<InprocTopicServer> topic_server;
    // Optional UDP JSON/CSV bridge publishing into topic_server
    // (SPECTRA_UDP_BRIDGE).  Stopped before topic_server.
    std::unique_ptr<daemon::UdpJsonBridge> udp_bridge;
    // Window whose TopicsPanel is wired to topic_server (only one at a time).
    // When that window closes, the panel is rewired to a surviving window.
    bool     topics_panel_wired     = false;
    uint32_t topics_panel_window_id = 0;

    // Pending windowed PNG / clipboard capture (pre-present readback whose
    // size is resolved from the frame that is actually captured).
    WindowPngExport png_export;

    AppRuntime(float fps, Backend& backend, Renderer& renderer, FigureRegistry& registry)
        : scheduler(fps), session(backend, renderer, registry)
    {
    }

    // Explicit noexcept(false) destructor: the implicit default destructor
    // is noexcept, which means any exception thrown during member destruction
    // triggers std::terminate.  On CI with lavapipe (software Vulkan),
    // non-deterministic std::system_error("Invalid argument") can occur
    // during member cleanup.  Making the destructor noexcept(false) lets
    // the exception propagate to callers that have try-catch guards.
    //
    // App::shutdown_runtime() unloads plugins while every host object is
    // alive; this is the fallback for any other teardown path.  The body runs
    // before any member is destroyed, so the plugins' registrations are still
    // removed from live registries here.
    ~AppRuntime() noexcept(false)
    {
        plugin_manager.unload_all();
        plugin_manager.detach_host();
    }
};

#ifdef SPECTRA_USE_GLFW
namespace
{

// Logical layout size and pixel scale for a window without WindowManager.
// The figure is laid out in window coordinates and drawn at framebuffer
// resolution, so it keeps its size and stays sharp on HiDPI screens and
// browser canvases with devicePixelRatio > 1.
SurfaceScale simple_surface_scale(GLFWwindow* w)
{
    int ww = 0, wh = 0, fw = 0, fh = 0;
    glfwGetWindowSize(w, &ww, &wh);
    glfwGetFramebufferSize(w, &fw, &fh);
    return compute_surface_scale(ww,
                                 wh,
                                 static_cast<uint32_t>(std::max(fw, 0)),
                                 static_cast<uint32_t>(std::max(fh, 0)));
}

// GLFW reports the cursor in window coordinates; map it to the figure's
// layout coordinates (identical unless the window is smaller than its
// framebuffer and the layout falls back to framebuffer pixels).
void cursor_to_layout(GLFWwindow* w, double& x, double& y)
{
    int ww = 0, wh = 0;
    glfwGetWindowSize(w, &ww, &wh);
    const SurfaceScale s = simple_surface_scale(w);
    if (ww > 0 && wh > 0)
    {
        x *= static_cast<double>(s.layout_width) / ww;
        y *= static_cast<double>(s.layout_height) / wh;
    }
}

InputHandler* simple_input_of(GLFWwindow* w)
{
    return static_cast<InputHandler*>(glfwGetWindowUserPointer(w));
}

// Wire GLFW input to an InputHandler for windows that have no WindowManager
// (non-Vulkan backends such as WebGPU).  Without this the plot ignores the
// mouse and keyboard entirely.
template <typename Runtime>
void install_simple_input(Runtime& rt)
{
    auto* win = rt.glfw ? static_cast<GLFWwindow*>(rt.glfw->native_window()) : nullptr;
    if (!win)
        return;
    rt.simple_input      = std::make_unique<InputHandler>();
    rt.simple_input_last = std::chrono::steady_clock::now();
    glfwSetWindowUserPointer(win, rt.simple_input.get());

    glfwSetMouseButtonCallback(win,
                               [](GLFWwindow* w, int button, int action, int mods)
                               {
                                   double x = 0.0, y = 0.0;
                                   glfwGetCursorPos(w, &x, &y);
                                   cursor_to_layout(w, x, y);
                                   if (auto* in = simple_input_of(w))
                                       in->on_mouse_button(button, action, mods, x, y);
                               });
    glfwSetCursorPosCallback(win,
                             [](GLFWwindow* w, double x, double y)
                             {
                                 cursor_to_layout(w, x, y);
                                 if (auto* in = simple_input_of(w))
                                     in->on_mouse_move(x, y);
                             });
    glfwSetScrollCallback(win,
                          [](GLFWwindow* w, double dx, double dy)
                          {
                              double x = 0.0, y = 0.0;
                              glfwGetCursorPos(w, &x, &y);
                              cursor_to_layout(w, x, y);
                              int mods = 0;
                              if (glfwGetKey(w, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS
                                  || glfwGetKey(w, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS)
                                  mods |= GLFW_MOD_SHIFT;
                              if (glfwGetKey(w, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS
                                  || glfwGetKey(w, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS)
                                  mods |= GLFW_MOD_CONTROL;
                              if (auto* in = simple_input_of(w))
                                  in->on_scroll(dx, dy, x, y, mods);
                          });
    glfwSetKeyCallback(win,
                       [](GLFWwindow* w, int key, int /*scancode*/, int action, int mods)
                       {
                           if (auto* in = simple_input_of(w))
                               in->on_key(key, action, mods);
                       });
}

// Keep the swapchain and pixel scale in step with the window.  In the browser
// the GLFW window is also resized to fill the canvas's parent element, so the
// plot follows the page layout instead of staying at its initial size.
template <typename Runtime>
void sync_simple_surface(Runtime& rt, Backend& backend)
{
    auto* win = rt.glfw ? static_cast<GLFWwindow*>(rt.glfw->native_window()) : nullptr;
    if (!win)
        return;

    #ifdef __EMSCRIPTEN__
    // clang-format off
    const int css_w = EM_ASM_INT({
        const c = Module.canvas;
        return (c && c.parentElement) ? Math.floor(c.parentElement.clientWidth) : 0;
    });
    const int css_h = EM_ASM_INT({
        const c = Module.canvas;
        return (c && c.parentElement) ? Math.floor(c.parentElement.clientHeight) : 0;
    });
    // clang-format on
    int ww = 0, wh = 0;
    glfwGetWindowSize(win, &ww, &wh);
    if (css_w > 0 && css_h > 0 && (css_w != ww || css_h != wh))
        glfwSetWindowSize(win, css_w, css_h);
    #endif

    int fw = 0, fh = 0;
    glfwGetFramebufferSize(win, &fw, &fh);
    if (fw <= 0 || fh <= 0)
        return;   // minimised or hidden: keep the last swapchain
    if (static_cast<uint32_t>(fw) != backend.swapchain_width()
        || static_cast<uint32_t>(fh) != backend.swapchain_height())
    {
        backend.recreate_swapchain(static_cast<uint32_t>(fw), static_cast<uint32_t>(fh));
    }
    backend.set_pixel_scale(simple_surface_scale(win).pixel_scale);
}

// Point the handler at the figure being drawn and advance its animations
// (animated zoom, inertial pan).
template <typename Runtime>
void update_simple_input(Runtime& rt, Backend& backend)
{
    if (!rt.simple_input)
        return;
    auto  now            = std::chrono::steady_clock::now();
    float dt             = std::chrono::duration<float>(now - rt.simple_input_last).count();
    rt.simple_input_last = now;

    Figure* fig = rt.frame_state.active_figure;
    if (!fig)
        return;
    if (fig != rt.simple_input_fig)
    {
        // New figure: default to its first axes until a click hit-tests one.
        rt.simple_input_fig = fig;
        rt.simple_input->set_figure(fig);
        if (!fig->axes().empty() && fig->axes()[0])
            rt.simple_input->set_active_axes(fig->axes()[0].get());
        else if (!fig->all_axes().empty() && fig->all_axes()[0])
            rt.simple_input->set_active_axes_base(fig->all_axes()[0].get());
    }
    // Same logical size the session's simple render path lays the figure out at.
    const float    ps       = backend.pixel_scale();
    const uint32_t layout_w = logical_extent(backend.swapchain_width(), ps);
    const uint32_t layout_h = logical_extent(backend.swapchain_height(), ps);
    rt.simple_input->set_viewport(0.0f,
                                  0.0f,
                                  static_cast<float>(layout_w),
                                  static_cast<float>(layout_h));
    rt.simple_input->update(dt);
}

}   // namespace
#endif

// Points C plugins' panels and menu items at @p ctx's window (or nowhere) and
// syncs them there once per frame, outside drawing.
static void host_plugin_ui(PluginUiRegistry& plugin_ui, WindowUIContext* ctx)
{
    if (!ctx)
    {
        plugin_ui.set_host(nullptr, nullptr, nullptr);
        return;
    }
#ifdef SPECTRA_USE_IMGUI
    if (ctx->app_shell)
    {
        ctx->app_shell->ensure_initialized();   // core menus come first
        plugin_ui.set_host(&ctx->app_shell->panels(),
                           &ctx->app_shell->menu_bar(),
                           &ctx->cmd_registry);
        ctx->add_background_tick([&plugin_ui]() { return plugin_ui.sync(); });
        return;
    }
#endif
    plugin_ui.set_host(nullptr, nullptr, &ctx->cmd_registry);
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
// Called before `dying` (a window's UI context) is destroyed.  When it hosts
// the plugin manager's command registry, shortcuts and undo stack, plugins
// must not outlive it bound to them: they registered commands and undo
// actions there.  With another open window they move to that window's context
// and keep running; with none left (the app is closing) they are unloaded now,
// while every host object is still alive.  Main thread, GPU idle.
static void release_plugin_ui_host(PluginManager&    plugin_manager,
                                   PluginUiRegistry& plugin_ui,
                                   WindowUIContext*& host,
                                   WindowUIContext*  dying,
                                   WindowManager&    window_mgr)
{
    if (!dying || dying != host)
        return;

    WindowUIContext* next = nullptr;
    for (auto* wctx : window_mgr.windows())
    {
        if (wctx && wctx->ui_ctx && wctx->ui_ctx.get() != dying && !wctx->is_preview)
        {
            next = wctx->ui_ctx.get();
            break;
        }
    }

    if (next)
    {
        plugin_manager.move_to_window(&next->cmd_registry, &next->shortcut_mgr, &next->undo_mgr);
    }
    else
    {
        plugin_manager.unload_all();
        plugin_manager.set_command_registry(nullptr);
        plugin_manager.set_shortcut_manager(nullptr);
        plugin_manager.set_undo_manager(nullptr);
    }
    host_plugin_ui(plugin_ui, next);
    host = next;
}
#endif

// Let the Topics panel list the UDP bridge and the plugin data sources, and
// start / stop the latter.  Both live on AppRuntime, which outlives every
// window's panel.
static void wire_data_source_controls(ui::topics::TopicsPanel&                      panel,
                                      DataSourceRegistry&                           data_sources,
                                      const std::unique_ptr<daemon::UdpJsonBridge>& udp_bridge)
{
    panel.set_bridge_callback(
        [&udp_bridge]() -> std::optional<ui::topics::BridgeRow>
        {
            if (!udp_bridge)
                return std::nullopt;
            const daemon::TopicBridgeStats st = udp_bridge->stats();
            return ui::topics::BridgeRow{udp_bridge->describe(),
                                         udp_bridge->status(),
                                         st.last_error,
                                         st.parse_errors > 0 || st.topic_limit};
        });
    panel.set_data_source_callbacks(
        [&data_sources]()
        {
            std::vector<ui::topics::DataSourceRow> rows;
            for (auto& st : data_sources.status())
                rows.push_back(
                    ui::topics::DataSourceRow{std::move(st.name), st.running, st.faulted});
            return rows;
        },
        [&data_sources](const std::string& name, bool start)
        { data_sources.set_running(name, start); });
}

// Start the in-process UDP bridge when SPECTRA_UDP_BRIDGE is set.
static std::unique_ptr<daemon::UdpJsonBridge> start_udp_bridge_from_env(InprocTopicServer& sink)
{
    const char* spec = std::getenv("SPECTRA_UDP_BRIDGE");
    if (!spec || spec[0] == '\0')
        return nullptr;

    daemon::UdpBridgeConfig cfg;
    std::string             err;
    if (const char* prefix = std::getenv("SPECTRA_UDP_BRIDGE_PREFIX"); prefix && prefix[0] != '\0')
        cfg.prefix = prefix;
    if (!daemon::parse_udp_bridge_spec(spec, cfg, &err))
    {
        SPECTRA_LOG_WARN("topics", "UDP bridge disabled: {}", err);
        return nullptr;
    }
    auto bridge = std::make_unique<daemon::UdpJsonBridge>(cfg);
    if (!bridge->start(sink, daemon::BRIDGE_OWNER_ID_BASE + 1, &err))
    {
        SPECTRA_LOG_WARN("topics", "UDP bridge failed to start: {}", err);
        return nullptr;
    }
    SPECTRA_LOG_INFO("topics", "UDP bridge listening: {}", bridge->describe());
    return bridge;
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
// Keep exactly one open window's TopicsPanel wired to the topic server.  The
// panel unwires itself when its window is destroyed; this wires the panel of
// the first surviving regular window instead.  Main thread only.
static void rewire_topics_panel_if_needed(InprocTopicServer&  server,
                                          WindowManager&      window_mgr,
                                          FigureRegistry&     registry,
                                          DataSourceRegistry& data_sources,
                                          const std::unique_ptr<daemon::UdpJsonBridge>& udp_bridge,
                                          bool&                                         wired,
                                          uint32_t& wired_window_id)
{
    #ifdef SPECTRA_USE_IMGUI
    // Every window resolves layout topic bindings through the server (cheap
    // pointer store; covers windows opened since the last step).
    for (auto* wctx : window_mgr.windows())
    {
        if (wctx && wctx->ui_ctx)
            wctx->ui_ctx->layout_session.set_topic_provider(&server);
    }
    #endif

    WindowContext* candidate = nullptr;
    for (auto* wctx : window_mgr.windows())
    {
        if (!wctx || !wctx->ui_ctx || wctx->should_close || wctx->is_preview
            || wctx->panel_draw_callback)
            continue;
        if (wired && wctx->id == wired_window_id)
            return;   // still wired to an open window
        if (!candidate)
            candidate = wctx;
    }

    wired = false;
    if (!candidate)
        return;

    server.wire_topics_panel(candidate->ui_ctx->topics_panel, &registry);
    wire_data_source_controls(candidate->ui_ctx->topics_panel, data_sources, udp_bridge);
    wired           = true;
    wired_window_id = candidate->id;
}
#endif

// ─── init_runtime ────────────────────────────────────────────────────────────
void App::init_runtime()
{
    // The numbers of the process, so not those of a headless export App in it.
    if (!config_.headless)
        PerfMetrics::instance().mark_startup_resume();

    if (!initialized_ || !backend_ || !renderer_)
    {
        SPECTRA_LOG_ERROR("app", "Cannot run: backend or renderer not initialized");
        return;
    }

    auto       all_ids       = registry_.all_ids();
    auto       window_groups = compute_window_groups();
    const bool empty_start   = all_ids.empty();

    float    init_fps       = 60.0f;
    Figure*  init_active    = nullptr;
    FigureId init_active_id = INVALID_FIGURE_ID;

    if (!empty_start)
    {
        init_active_id = all_ids[0];
        init_active    = registry_.get(init_active_id);
        if (init_active && init_active->anim_.fps > 0.0f)
            init_fps = init_active->anim_.fps;
    }

    uint32_t init_w = init_active ? init_active->width() : DEFAULT_WINDOW_WIDTH;
    uint32_t init_h = init_active ? init_active->height() : DEFAULT_WINDOW_HEIGHT;

    runtime_ = std::make_unique<AppRuntime>(init_fps, *backend_, *renderer_, registry_);
    auto& rt = *runtime_;
    logs::register_builtin_log_readers(rt.log_reader_registry);

    // Headless apps ignore ~/.config/spectra/settings.json unless asked
    // (AppConfig::use_user_settings) so exports look the same on every machine;
    // explicit AppConfig::theme / data_palette override either source.
    rt.settings_store = std::make_unique<ui::settings::SettingsStore>();
    const bool read_user =
        ui::settings::reads_user_settings(config_.headless, config_.use_user_settings);
    if (read_user)
    {
        rt.settings_store->load();
        rt.settings_store->set_on_change([&store = *rt.settings_store]() { store.save(); });
        // User themes / palettes (<config>/themes, <config>/palettes) before
        // the startup theme is resolved, so settings may name one.
        theme_mgr_->load_user_files(user_config_dir());
    }
    {
        // Theme, palette and (windowed) toggle pair, UI scale and glass, all
        // from settings.json: the same path as the multiproc window process.
        if (read_user)
            rt.settings_store->migrate_legacy_glass(*theme_mgr_);
        const auto startup =
            ui::settings::resolve_startup_theme(read_user ? &rt.settings_store->data() : nullptr,
                                                config_.theme,
                                                config_.data_palette);
        ui::settings::apply_startup_appearance(*theme_mgr_,
                                               read_user ? &rt.settings_store->data() : nullptr,
                                               config_.theme,
                                               config_.data_palette);
        if (theme_mgr_->current_theme_name() != startup.theme)
            SPECTRA_LOG_WARN("app",
                             "Unknown theme '{}', using '{}'",
                             startup.theme,
                             theme_mgr_->current_theme_name());
        if (theme_mgr_->current_data_palette_name() != startup.data_palette)
            SPECTRA_LOG_WARN("app",
                             "Unknown data palette '{}', using '{}'",
                             startup.data_palette,
                             theme_mgr_->current_data_palette_name());
    }

    [[maybe_unused]] const WindowPlacement* left_at = nullptr;
    [[maybe_unused]] int                    others  = 0;
#ifdef SPECTRA_USE_IMGUI
    if (config_.remember_window && read_user && !config_.headless)
    {
        rt.window_memory = std::make_unique<WindowMemory>(*rt.settings_store);
        left_at          = rt.window_memory->left_at();
        others           = rt.window_memory->others();
    }
#endif

    rt.frame_state.active_figure_id = init_active_id;
    rt.frame_state.active_figure    = init_active;
    rt.active_figure                = init_active;
    rt.active_figure_id             = init_active_id;

    rt.frame_state.has_animation = init_active ? init_active->has_animation() : false;

    if (!config_.headless)
    {
        rt.scheduler.set_mode(FrameScheduler::Mode::VSync);
    }
    else if (init_active && !rt.frame_state.has_animation)
    {
        rt.scheduler.set_mode(FrameScheduler::Mode::Uncapped);   // one frame: nothing to pace
    }

#ifdef SPECTRA_USE_FFMPEG
    rt.is_recording = (init_active != nullptr) && !init_active->export_req_.video_path.empty();
#else
    if (init_active && !init_active->export_req_.video_path.empty())
    {
        SPECTRA_LOG_WARN("app", "Video recording requested but SPECTRA_USE_FFMPEG is not enabled");
        recording_failed_ = true;
    }
#endif

#ifdef SPECTRA_USE_FFMPEG
    if (rt.is_recording)
    {
        if (init_active->anim_.fps <= 0.0f)
            init_active->anim_.fps = 60.0f;   // a file has no display to follow
        VideoExporter::Config vcfg;
        vcfg.output_path = init_active->export_req_.video_path;
        vcfg.width       = init_active->width();
        vcfg.height      = init_active->height();
        vcfg.fps         = init_active->anim_.fps;
        try
        {
            rt.video_exporter = std::make_unique<VideoExporter>(vcfg);
        }
        catch (const std::exception& e)
        {
            SPECTRA_LOG_ERROR("app", "The video is not recorded: {}", e.what());
        }
        // Offline recording: drive animation time from the frame counter so the
        // file has exactly duration * fps frames regardless of render speed.
        rt.scheduler.set_target_fps(init_active->anim_.fps);
        rt.scheduler.set_mode(FrameScheduler::Mode::Offline);
        if (!rt.video_exporter || !rt.video_exporter->is_open())
        {
            if (rt.video_exporter)
                SPECTRA_LOG_ERROR("app",
                                  "Failed to open video exporter for: {}",
                                  init_active->export_req_.video_path);
            rt.video_exporter.reset();
            recording_failed_ = true;
            rt.session.request_exit();   // writes the other exports
        }
        else
        {
            rt.video_frame_pixels.resize(static_cast<size_t>(init_active->width())
                                         * init_active->height() * 4);
        }
        if (!config_.headless)
        {
            config_.headless = true;
        }
    }
#endif

#ifdef SPECTRA_USE_GLFW
    if (!config_.headless)
    {
        rt.glfw = std::make_unique<GlfwAdapter>();
        if (!rt.glfw->init(init_w, init_h, "Spectra", left_at, others))
        {
            // No display (or no window system): there is nothing to show and
            // no event loop to run.  Fall back to one offscreen frame so the
            // pending save_png() / save_svg() / save_pdf() requests are still
            // written, then let run() return instead of spinning.
            // The advice is for a program with figures of its own, not for `spectra`.
            SPECTRA_LOG_ERROR(
                "app",
                "Cannot open a window: no display found (is DISPLAY or WAYLAND_DISPLAY set?).{}",
                all_ids.empty()
                    ? ""
                    : " Nothing is shown; pending file exports are written offscreen. For "
                      "programs without a display use AppConfig::headless, or with the easy "
                      "API spectra::use_headless() / SPECTRA_HEADLESS=1.");
            rt.glfw.reset();
            config_.headless = true;
            window_failed_   = true;
            write_pending_exports_offscreen();
        }
        else
        {
            // init() may have shrunk the window to fit the screen.
            int ww = 0, wh = 0;
            rt.glfw->window_size(ww, wh);
            if (ww > 0 && wh > 0)
            {
                init_w = static_cast<uint32_t>(ww);
                init_h = static_cast<uint32_t>(wh);
            }
            backend_->create_surface(rt.glfw->native_window());
            backend_->create_swapchain(init_w, init_h);

            // WindowManager requires VulkanBackend — skip for other backends.
            if (config_.backend == RenderBackend::Vulkan)
            {
                WindowManagerBootstrapOptions wm_opts;
                wm_opts.backend                = static_cast<VulkanBackend*>(backend_.get());
                wm_opts.registry               = &registry_;
                wm_opts.renderer               = renderer_.get();
                wm_opts.theme_mgr              = theme_mgr_.get();
                wm_opts.session                = &rt.session;
                wm_opts.settings_store         = rt.settings_store.get();
                wm_opts.plugin_manager         = &rt.plugin_manager;
                wm_opts.export_format_registry = &rt.export_format_registry;
                wm_opts.log_reader_registry    = &rt.log_reader_registry;
                wm_opts.ops_undo               = true;
                rt.window_mgr                  = create_configured_window_manager(wm_opts);
                rt.window_mgr->set_interactive_frame_handler([this]() { interactive_frame(); });

                std::vector<FigureId> first_group =
                    window_groups.empty() ? std::vector<FigureId>{} : window_groups[0];
                auto* initial_wctx =
                    rt.window_mgr->create_first_window_with_ui(rt.glfw->native_window(),
                                                               first_group);

                if (initial_wctx && initial_wctx->ui_ctx)
                {
                    rt.ui_ctx_ptr              = initial_wctx->ui_ctx.get();
                    rt.ui_ctx_ptr->glfw_window = initial_wctx->glfw_window;
                }

    #ifdef SPECTRA_USE_IMGUI
                if (rt.window_memory && initial_wctx && rt.glfw->placement())
                    rt.window_memory->opened(*rt.window_mgr, *initial_wctx, *rt.glfw->placement());
    #endif

                // Pre-create a hidden preview window so tab tearoff is instant.
                rt.window_mgr->request_preview_warmup();

                for (size_t gi = 1; gi < window_groups.size(); ++gi)
                {
                    auto& group = window_groups[gi];
                    if (group.empty())
                        continue;

                    auto*    fig0 = registry_.get(group[0]);
                    uint32_t w    = fig0 ? fig0->width() : 800;
                    uint32_t h    = fig0 ? fig0->height() : 600;

                    auto* new_wctx =
                        rt.window_mgr->create_window_with_ui(w, h, "Spectra", group[0]);

                    if (new_wctx && new_wctx->ui_ctx && new_wctx->ui_ctx->fig_mgr)
                    {
                        for (size_t fi = 1; fi < group.size(); ++fi)
                        {
                            new_wctx->ui_ctx->fig_mgr->add_figure(group[fi], FigureState{});
                            new_wctx->assigned_figures.push_back(group[fi]);
                        }
                    }
                }
            }   // if (config_.backend == RenderBackend::Vulkan)
            else
            {
                install_simple_input(rt);
                rt.glfw->show_window();
            }
        }
    }
#endif

#ifdef SPECTRA_USE_SDL3
    if (!config_.headless)
    {
        rt.sdl3 = std::make_unique<Sdl3Adapter>();
        if (!rt.sdl3->init(init_w, init_h, "Spectra", left_at, others))
        {
            SPECTRA_LOG_ERROR("app", "Failed to create SDL3 window");
            rt.sdl3.reset();
        }
        else
        {
            backend_->create_surface(rt.sdl3->native_window());
            backend_->create_swapchain(init_w, init_h);

            if (config_.backend == RenderBackend::Vulkan)
            {
                WindowManagerBootstrapOptions wm_opts;
                wm_opts.backend                = static_cast<VulkanBackend*>(backend_.get());
                wm_opts.registry               = &registry_;
                wm_opts.renderer               = renderer_.get();
                wm_opts.theme_mgr              = theme_mgr_.get();
                wm_opts.session                = &rt.session;
                wm_opts.settings_store         = rt.settings_store.get();
                wm_opts.plugin_manager         = &rt.plugin_manager;
                wm_opts.export_format_registry = &rt.export_format_registry;
                wm_opts.log_reader_registry    = &rt.log_reader_registry;
                wm_opts.ops_undo               = true;
                rt.window_mgr                  = create_configured_window_manager(wm_opts);
                rt.window_mgr->set_interactive_frame_handler([this]() { interactive_frame(); });

                std::vector<FigureId> first_group =
                    window_groups.empty() ? std::vector<FigureId>{} : window_groups[0];
                auto* initial_wctx =
                    rt.window_mgr->create_first_window_with_ui(rt.sdl3->native_window(),
                                                               first_group);

                if (initial_wctx && initial_wctx->ui_ctx)
                {
                    rt.ui_ctx_ptr              = initial_wctx->ui_ctx.get();
                    rt.ui_ctx_ptr->glfw_window = initial_wctx->glfw_window;
                }
    #ifdef SPECTRA_USE_IMGUI
                if (rt.window_memory && initial_wctx && rt.sdl3->placement())
                    rt.window_memory->opened(*rt.window_mgr, *initial_wctx, *rt.sdl3->placement());
    #endif

                for (size_t gi = 1; gi < window_groups.size(); ++gi)
                {
                    auto& group = window_groups[gi];
                    if (group.empty())
                        continue;
                    auto*    fig0 = registry_.get(group[0]);
                    uint32_t w    = fig0 ? fig0->width() : 800;
                    uint32_t h    = fig0 ? fig0->height() : 600;
                    auto*    new_wctx =
                        rt.window_mgr->create_window_with_ui(w, h, "Spectra", group[0]);
                    if (new_wctx && new_wctx->ui_ctx && new_wctx->ui_ctx->fig_mgr)
                    {
                        for (size_t fi = 1; fi < group.size(); ++fi)
                        {
                            new_wctx->ui_ctx->fig_mgr->add_figure(group[fi], FigureState{});
                            new_wctx->assigned_figures.push_back(group[fi]);
                        }
                    }
                }
            }   // if (config_.backend == RenderBackend::Vulkan)
        }
    }
#endif

    if (!rt.ui_ctx_ptr)
    {
        // Headless mode: use the shared builder with `headless = true`
        // for a minimal context (FigureManager + ThemeManager only),
        // avoiding destruction-order issues in rapid create/destroy cycles.
        WindowUIContextBuildOptions headless_opts;
        headless_opts.registry       = &registry_;
        headless_opts.theme_mgr      = theme_mgr_.get();
        headless_opts.mode           = WindowUIContextBuildMode::Headless;
        headless_opts.settings_store = rt.settings_store.get();
        rt.headless_ui_ctx           = build_window_ui_context(headless_opts);
        rt.ui_ctx_ptr                = rt.headless_ui_ctx.get();
    }

    // Wire plugin host services after UI context creation.
    rt.plugin_host_ctx = rt.ui_ctx_ptr;
    rt.plugin_manager.set_command_registry(&rt.ui_ctx_ptr->cmd_registry);
    rt.plugin_manager.set_shortcut_manager(&rt.ui_ctx_ptr->shortcut_mgr);
    rt.plugin_manager.set_undo_manager(&rt.ui_ctx_ptr->undo_mgr);
    rt.plugin_manager.set_plugin_ui_registry(&rt.plugin_ui);
    host_plugin_ui(rt.plugin_ui, rt.ui_ctx_ptr);
    rt.plugin_manager.set_transform_registry(&TransformRegistry::instance());
    rt.plugin_manager.set_export_format_registry(&rt.export_format_registry);
    rt.plugin_manager.set_data_source_registry(&rt.data_source_registry);
    rt.plugin_manager.set_series_type_registry(&rt.series_type_registry);
    rt.plugin_manager.set_backend(backend_.get());
    renderer_->set_series_type_registry(&rt.series_type_registry);
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (rt.window_mgr)
    {
        rt.plugin_manager.set_overlay_registry(&rt.window_mgr->overlay_registry());
        rt.window_mgr->set_window_ui_destroying_handler(
            [&rt](WindowContext& wctx)
            {
    #ifdef SPECTRA_USE_IMGUI
                if (rt.window_memory)
                    rt.window_memory->remember(*rt.window_mgr, wctx);
    #endif
                if (auto it = rt.window_hosts.find(wctx.id); it != rt.window_hosts.end())
                {
                    if (rt.native_plugins)
                        rt.native_plugins->detach_window(*it->second);
                    rt.window_hosts.erase(it);
                }
                release_plugin_ui_host(rt.plugin_manager,
                                       rt.plugin_ui,
                                       rt.plugin_host_ctx,
                                       wctx.ui_ctx.get(),
                                       *rt.window_mgr);
            });

        // Native plugins: loaded once, attached to every window (this one and
        // every later one), detached from a window before it is destroyed.
        Backend* backend = backend_.get();
        auto     attach  = [&rt, backend](WindowContext& wctx)
        {
            if (wctx.is_preview || wctx.is_panel || !wctx.ui_ctx)
                return;
            const uint32_t id             = wctx.id;
            wctx.ui_ctx->plugin_file_open = [&rt, id](const std::string& path)
            { return rt.file_open_handlers.open(id, path); };
    #ifdef SPECTRA_USE_IMGUI
            if (wctx.ui_ctx->imgui_ui)
                wctx.ui_ctx->imgui_ui->set_native_plugin_status_provider(
                    [&rt]() {
                        return rt.native_plugins ? rt.native_plugins->status()
                                                 : std::vector<NativePluginStatus>{};
                    });
            if (wctx.ui_ctx->imgui_ui && rt.native_plugins)
                wctx.ui_ctx->imgui_ui->set_native_plugin_enable_handler(
                    [&rt](const std::string& name, bool enabled)
                    {
                        // Inside the frame: applied between frames (App::step).
                        if (rt.native_plugins && rt.native_plugins->request_enabled(name, enabled))
                            rt.session.redraw_tracker().mark_dirty("native plugin switched");
                    });
    #endif
            if (!rt.native_plugins || rt.native_plugins->loaded_count() == 0
                || rt.window_hosts.contains(id))
                return;
            auto host = make_window_host(id, *wctx.ui_ctx, *backend);
            if (!host)
                return;
            rt.native_plugins->attach_window(*host);
            rt.window_hosts[id] = std::move(host);
        };
        // Built-in plugins (compiled into this program, e.g. the PX4 add-on)
        // run everywhere; loaded ones need the exported Spectra symbols.
        const bool load_native = host_exports_spectra_symbols();
        if (!config_.headless && (load_native || !builtin_native_plugins().empty()))
        {
            rt.native_host = std::make_unique<AppNativePluginHost>(
                rt.log_reader_registry,
                rt.data_source_registry,
                rt.file_open_handlers,
                []() { WindowManager::wake_from_any_thread(); });
            rt.native_host->set_launch_args(config_.addon_args);
            rt.native_plugins = std::make_unique<NativePluginLoader>(*rt.native_host);
            rt.native_plugins->load_builtin(builtin_native_plugins());
            if (load_native)
            {
                if (rt.settings_store)
                {
                    // Started for an add-on: it loads for this run even when it
                    // is switched off in the Plugins panel.
                    auto disabled = rt.settings_store->data().disabled_native_plugins;
                    if (!config_.addon_args.empty())
                        std::erase_if(disabled,
                                      [&](const std::string& name) {
                                          return same_addon_name(name, config_.addon_args.front());
                                      });
                    rt.native_plugins->set_disabled_names(std::move(disabled));
                }
                rt.native_plugins->load_all(native_plugin_search_dirs(),
                                            [](const char* name) -> const char*
                                            { return std::getenv(name); });
            }
        }
        for (auto* wctx : rt.window_mgr->windows())
        {
            if (wctx)
                attach(*wctx);
        }
        rt.window_mgr->set_window_ui_created_handler(attach);
    }
#endif

    rt.ui_ctx_ptr->plugin_manager = &rt.plugin_manager;
    if (rt.ui_ctx_ptr->imgui_ui)
    {
        rt.ui_ctx_ptr->imgui_ui->set_plugin_manager(&rt.plugin_manager);
        rt.ui_ctx_ptr->imgui_ui->set_export_format_registry(&rt.export_format_registry);
    }

#ifdef SPECTRA_USE_IMGUI
    if (knob_manager_ && !knob_manager_->empty() && rt.ui_ctx_ptr->imgui_ui)
    {
        rt.ui_ctx_ptr->imgui_ui->set_knob_manager(knob_manager_);
    }

    if (rt.ui_ctx_ptr && rt.ui_ctx_ptr->fig_mgr)
    {
        WindowUIContextRuntimeWireOptions wire_opts;
        wire_opts.ui_ctx                 = rt.ui_ctx_ptr;
        wire_opts.registry               = &registry_;
        wire_opts.session                = &rt.session;
        wire_opts.active_figure          = init_active;
        wire_opts.has_animation          = rt.frame_state.has_animation;
        wire_opts.tab_drag_already_wired = (rt.window_mgr != nullptr);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        wire_opts.window_manager = rt.window_mgr.get();
    #endif
        wire_window_ui_runtime(wire_opts);
    }

    // After the window's own commands and shortcuts, which a plugin must not take.
    if (config_.load_plugins && !config_.headless && rt.ui_ctx_ptr && rt.settings_store)
    {
        const auto&              settings = rt.settings_store->data();
        std::vector<std::string> dirs     = {PluginManager::default_plugin_dir()};
        dirs.insert(dirs.end(), settings.plugin_scan_dirs.begin(), settings.plugin_scan_dirs.end());
        const auto scan = rt.plugin_manager.load_from(dirs, settings.disabled_plugins);
        rt.ui_ctx_ptr->settings_cfg.apply_overrides();   // the user's keys for their commands
        if (!scan.failures.empty())
        {
            std::string reasons;
            for (const std::string& failure : scan.failures)
                reasons += (reasons.empty() ? "" : "\n") + failure;
            rt.ui_ctx_ptr->toasts.error(scan.failures.size() == 1 ? "A plugin could not be loaded"
                                                                  : "Plugins could not be loaded",
                                        reasons);
            if (rt.ui_ctx_ptr->imgui_ui)
                rt.ui_ctx_ptr->imgui_ui->set_plugins_panel_status("Not loaded at start:\n"
                                                                  + reasons);
        }
    }

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // With the panels of every add-on; what is opened below may show more.
    if (rt.window_memory && rt.window_mgr)
    {
        if (WindowContext* first = rt.window_mgr->find_window_for(rt.ui_ctx_ptr))
            rt.window_memory->restore_panels(*first);
    }
    #endif
    if (config_.check_for_updates && !config_.headless)
        UpdateCheck::instance().start_if_due(*rt.settings_store);
    // CSV files that grow, or are written again.
    if (!config_.headless)
    {
        std::function<void()> wake;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (rt.window_mgr)
            wake = rt.window_mgr->waker();
    #endif
        rt.csv_follow = std::make_unique<CsvFollowHost>(
            registry_,
            [this, &rt]
            {
                std::vector<WindowUIContext*> out;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                if (rt.window_mgr)
                    for (const auto* window : rt.window_mgr->windows())
                        if (window && window->ui_ctx && window->ui_ctx->fig_mgr)
                            out.push_back(window->ui_ctx.get());
    #endif
                if (WindowUIContext* ui = ui_context(); out.empty() && ui && ui->fig_mgr)
                    out.push_back(ui);
                return out;
            },
            wake);
    }

    // `spectra --layout file.spectra`: opened on the first frame, once the
    // topic server is up so topic bindings can subscribe.  The CSV files and logs given
    // with it (`--layout file.spectra today.csv`) are its data.
    std::vector<std::string>                     open_files = config_.open_files;
    std::shared_ptr<StdinSpool>                  input;   // `tail -f log.csv | spectra -`
    std::function<void(const std::string& path)> open_input = [this](const std::string& path)
    {
        if (WindowUIContext* ui = ui_context(); ui && ui->imgui_ui)
            ui->imgui_ui->open_path(path);
    };
    if (std::erase(open_files, "-") > 0 && rt.csv_follow && rt.ui_ctx_ptr)
    {
        std::string error;
        input = StdinSpool::start(error);
        if (!input)
            rt.ui_ctx_ptr->toasts.error("Standard input cannot be read", error);
    }
    if (!config_.open_layout.empty() && rt.ui_ctx_ptr)
    {
        const auto data = std::ranges::stable_partition(
            open_files,
            [](const std::string& f)
            {
                const OpenFileKind kind = classify_open_file(f);
                return kind != OpenFileKind::Csv && kind != OpenFileKind::Log;
            });
        std::vector<std::string> given(data.begin(), data.end());
        open_files.erase(data.begin(), data.end());
        if (input)
            open_input = [this, given](const std::string& path)
            {
                std::vector<std::string> files = given;
                files.push_back(path);
                if (WindowUIContext* ui = ui_context())
                    ui->layout_session.request_open(config_.open_layout, files);
            };
        else
            rt.ui_ctx_ptr->layout_session.request_open(config_.open_layout, std::move(given));
    }
    if (input)
        rt.csv_follow->read_input(std::move(input), std::move(open_input));

    if (!config_.headless && rt.ui_ctx_ptr && rt.ui_ctx_ptr->imgui_ui)
    {
        auto& imgui_ui = rt.ui_ctx_ptr->imgui_ui;
        // Wire OS drag-and-drop: the window the file was dropped on opens it
        // like File > Open (WindowUIContext::open_file_fn): .spectra
        // workspaces/figures/layouts, CSV/TSV/TXT (Load from CSV), ULog/MCAP
        // (log browser).  Without one, ImGuiIntegration::open_path() routes it.
        auto* imgui_ui_ptr = imgui_ui.get();
        if (rt.window_mgr)
        {
            auto* wm = rt.window_mgr.get();
            rt.window_mgr->set_file_drop_handler(
                [wm](uint32_t window_id, const std::string& path)
                {
                    WindowContext* target = wm->find_window(window_id);
                    float          drop_x = 0.0f;
                    float          drop_y = 0.0f;
                    const bool     at     = wm->drop_position(drop_x, drop_y);
                    if (target && target->ui_ctx && target->ui_ctx->open_file_fn)
                    {
                        target->ui_ctx->open_file_fn(path);
                        if (at && target->ui_ctx->imgui_ui)
                            target->ui_ctx->imgui_ui->set_csv_drop_point(path, drop_x, drop_y);
                        return;
                    }
                    WindowUIContext* ui =
                        target && target->ui_ctx ? target->ui_ctx.get() : wm->first_ui_context();
                    if (!ui || !ui->imgui_ui)
                        return;
                    ui->imgui_ui->open_path(path);
                    if (at)
                        ui->imgui_ui->set_csv_drop_point(path, drop_x, drop_y);
                });
        }

        // Files, a layout or an add-on on the command line: crash recovery must
        // not pop a modal over them (it is offered as a notification instead).
        if (!config_.open_files.empty() || !config_.open_layout.empty()
            || !config_.addon_args.empty())
            imgui_ui_ptr->set_recovery_quiet(true);
        // `spectra data.csv flight.ulg`: opened like a drop on the first window.
        for (const std::string& path : open_files)
            imgui_ui_ptr->open_path(path);
    }
#endif

    if (config_.headless)
    {
        // A figure larger than the GPU can draw may still be saved as SVG or PDF.
        rt.has_framebuffer = std::max(init_w, init_h) <= backend_->max_offscreen_edge()
                             && backend_->create_offscreen_framebuffer(init_w, init_h);
        if (config_.backend == RenderBackend::Vulkan)
            static_cast<VulkanBackend*>(backend_.get())->ensure_pipelines();
    }

    rt.scheduler.reset();

    rt.last_step_time = std::chrono::steady_clock::now();

    // Start automation server for MCP-driven testing.
    // Opt-in only (AppConfig::enable_automation, SPECTRA_AUTOMATION=1, or an explicit
    // SPECTRA_AUTO_SOCKET path): the endpoints allow remote input injection, command
    // execution and file writes, so they must never be on by default.  See SECURITY.md.
    {
        const char* auto_env = std::getenv("SPECTRA_AUTO_SOCKET");
        // The environment opt-in is for interactive apps only: headless Apps
        // (file exports, the Export dialog's preview) run inside another
        // process that already owns the automation socket and MCP port.
        const bool want_automation =
            config_.enable_automation
            || (!config_.headless && automation_security::automation_requested(false));

        if (want_automation)
        {
            std::string auto_sock;
            if (auto_env && auto_env[0] != '\0')
                auto_sock = auto_env;
            else
                auto_sock = AutomationServer::default_socket_path();

            rt.auto_server = std::make_unique<AutomationServer>();
            if (rt.auto_server->start(auto_sock))
            {
                SPECTRA_LOG_INFO("app", "Automation server started: " + auto_sock);

                // An agent drives this process: a modal OS file dialog would block the
                // main loop and with it every automation/MCP request.
                if (native_dialogs_enabled())
                {
                    set_native_dialogs_enabled(false);
                    SPECTRA_LOG_INFO("app",
                                     "Native file dialogs disabled (automation server active)");
                }

                std::string mcp_bind = "127.0.0.1";
                if (const char* mcp_bind_env = std::getenv("SPECTRA_MCP_BIND"))
                {
                    if (mcp_bind_env[0] != '\0')
                        mcp_bind = mcp_bind_env;
                }
                if (mcp_bind != "127.0.0.1")
                    SPECTRA_LOG_WARN("app",
                                     "SPECTRA_MCP_BIND=" + mcp_bind
                                         + " exposes the MCP server beyond loopback; it is "
                                           "protected only by its bearer token");

                uint16_t mcp_port        = 8765;
                bool     mcp_port_pinned = false;
                if (const char* mcp_port_env = std::getenv("SPECTRA_MCP_PORT"))
                {
                    if (mcp_port_env[0] != '\0')
                    {
                        const long parsed_port = std::strtol(mcp_port_env, nullptr, 10);
                        if (parsed_port > 0 && parsed_port <= 65535)
                        {
                            mcp_port        = static_cast<uint16_t>(parsed_port);
                            mcp_port_pinned = true;
                        }
                    }
                }

                rt.mcp_server = std::make_unique<McpServer>();
                // If the user didn't pin a port, probe a small range so multiple
                // Spectra instances on the same machine don't collide on 8765.
                bool           started   = false;
                const uint16_t max_tries = mcp_port_pinned ? 1 : 16;
                for (uint16_t i = 0; i < max_tries; ++i)
                {
                    const auto try_port = static_cast<uint16_t>(mcp_port + i);
                    if (rt.mcp_server->start(*rt.auto_server, mcp_bind, try_port))
                    {
                        started = true;
                        break;
                    }
                }
                if (started)
                    SPECTRA_LOG_INFO("app", "MCP server started: " + rt.mcp_server->endpoint());
                else
                    rt.mcp_server.reset();
            }
            else
            {
                SPECTRA_LOG_WARN("app", "Automation server failed to start");
                rt.auto_server.reset();
            }
        }
    }

    // ── InprocTopicServer ─────────────────────────────────────────────────
    // Start a publisher-facing socket server so external publishers can push
    // topics into this inproc app without a separate spectra-backend daemon.
    // Only in windowed (non-headless) mode to avoid socket leaks in test runs.
    if (!config_.headless)
    {
        rt.topic_server = std::make_unique<InprocTopicServer>();
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (rt.window_mgr)
            rt.topic_server->set_wake_fn(rt.window_mgr->waker());
#endif
        rt.topic_server->start(&registry_);
        bool wired_via_window_mgr = false;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (rt.window_mgr)
        {
            rewire_topics_panel_if_needed(*rt.topic_server,
                                          *rt.window_mgr,
                                          registry_,
                                          rt.data_source_registry,
                                          rt.udp_bridge,
                                          rt.topics_panel_wired,
                                          rt.topics_panel_window_id);
            wired_via_window_mgr = true;
        }
#endif
        if (!wired_via_window_mgr && rt.ui_ctx_ptr)
        {
            rt.topic_server->wire_topics_panel(rt.ui_ctx_ptr->topics_panel, &registry_);
#ifdef SPECTRA_USE_IMGUI
            rt.ui_ctx_ptr->layout_session.set_topic_provider(rt.topic_server.get());
#endif
            wire_data_source_controls(rt.ui_ctx_ptr->topics_panel,
                                      rt.data_source_registry,
                                      rt.udp_bridge);
        }
        rt.udp_bridge = start_udp_bridge_from_env(*rt.topic_server);
    }

    if (!config_.headless)
        PerfMetrics::instance().mark_startup_end();
    SPECTRA_LOG_INFO("app",
                     "Startup completed in "
                         + std::to_string(PerfMetrics::instance().startup_total_us() / 1000.0)
                         + " ms");
}

// ─── step ────────────────────────────────────────────────────────────────────
// No window could be opened: the file exports that were waiting for run() are
// each drawn by a headless App of their own (this App's device was created
// for a window surface), with the theme this App would have shown.
void App::write_pending_exports_offscreen()
{
    const std::string app_theme = theme_mgr_ ? theme_mgr_->current_theme_name() : std::string();
    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;
        std::vector<FigureExportRequest> requests;
        requests.push_back(std::move(fig->export_req_));
        for (auto& queued : fig->queued_exports_)
            requests.push_back(std::move(queued));
        fig->export_req_ = FigureExportRequest{};
        fig->queued_exports_.clear();
        auto theme = [&](const std::string& t) { return t.empty() ? app_theme : t; };
        for (const FigureExportRequest& req : requests)
        {
            if (!req.png_path.empty())
            {
                ExportOptions o{req.png_width,
                                req.png_height,
                                theme(req.png_theme),
                                req.png_transparent};
                render_figure_copy(*fig, req.png_path, "png", o);
            }
            if (!req.svg_path.empty())
            {
                ExportOptions o{0, 0, theme(req.svg_theme), req.svg_transparent};
                o.vectors_only = req.svg_vectors_only;
                o.embed_font   = req.svg_embed_font;
                render_figure_copy(*fig, req.svg_path, "svg", o);
            }
            if (!req.pdf_path.empty())
            {
                ExportOptions o{0, 0, theme(req.pdf_theme), req.pdf_transparent};
                o.vectors_only = req.pdf_vectors_only;
                render_figure_copy(*fig, req.pdf_path, "pdf", o);
            }
            if (!req.html_path.empty())
                render_figure_copy(*fig,
                                   req.html_path,
                                   "html",
                                   ExportOptions{.theme = theme(req.html_theme)});
            if (!req.video_path.empty())
            {
                recording_failed_ = true;
                SPECTRA_LOG_ERROR("app", "Video '{}' was not recorded (no window)", req.video_path);
            }
        }
    }
}

// Deliver topic samples queued by the topic server's worker thread, and the new
// rows of CSV files that are followed.  Must run on
// the main thread before the session commits pending series data, so that the
// samples show up in this frame.
void App::deliver_topic_samples()
{
    auto& rt = *runtime_;
#ifdef SPECTRA_USE_IMGUI
    if (rt.csv_follow && rt.csv_follow->update())
        rt.session.redraw_tracker().mark_dirty("CSV rows");
#endif
    if (!rt.topic_server)
        return;
    // Plugin data sources publish as topics "<source>/<series label>";
    // their samples are queued like any publisher's and drained below.
    pump_data_sources_to_topics(rt.data_source_registry, *rt.topic_server);
    rt.topic_server->drain_pending();
}

void App::interactive_frame()
{
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    auto& rt = *runtime_;
    deliver_topic_samples();
    rt.session.pump_interactive_frame(rt.scheduler,
                                      rt.cmd_queue,
                                      rt.window_mgr.get(),
                                      rt.frame_state);
#endif
}

App::StepResult App::step()
{
    if (!runtime_)
        return run_frame(0.0);
    WindowManager* windows = nullptr;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    windows = runtime_->window_mgr.get();
#endif
    // The program has the loop: it may have changed the figures since the last
    // step, and it has other work than to wait for events.
    runtime_->session.draw_program_changes(windows);
    const StepResult result = run_frame(1.0 / 60.0);
    runtime_->session.remember_shown(windows);
    return result;
}

App::StepResult App::run_frame(double idle_wait_s)
{
    StepResult result;
    if (!runtime_ || window_failed_)
    {
        result.should_exit = true;
        return result;
    }

    auto& rt = *runtime_;

    auto step_start = std::chrono::steady_clock::now();
    rt.session.set_idle_wait(idle_wait_s);

    // The window it pointed into may have closed since the last step.
    rt.ui_ctx_ptr = ui_context();

    // Poll automation server for pending remote commands
    if (rt.auto_server)
    {
        rt.auto_server->poll(*this, rt.ui_ctx_ptr);
        // Automation commands will have been drained into cmd_queue;
        // the tick() will mark dirty when it processes them.
    }

    deliver_topic_samples();

    // A PNG capture with its own theme: the frame it reads back is drawn with
    // that theme (only the plot follows it; ImGui keeps its applied style),
    // then the window is redrawn in the app theme.  Every capture suspends the
    // colour vision deficiency preview (a view setting) the same way.
    std::optional<ui::ScopedExportTheme> capture_theme;
    if (rt.png_export.awaiting_capture()
        && ui::ScopedExportTheme::needed_for(theme_mgr_.get(), rt.png_export.theme()))
    {
        capture_theme.emplace(theme_mgr_.get(), rt.png_export.theme());
        rt.session.redraw_tracker().mark_dirty("themed export");
    }

    // The Plugins panel's switches, between frames: a plugin switched off
    // removes its panels, which no frame may be drawing, and frees GPU
    // objects, so the GPU is idle first.
    if (rt.native_plugins && rt.native_plugins->has_requested_switches())
    {
        if (backend_)
            backend_->wait_idle();
        for (const auto& [name, enabled] : rt.native_plugins->apply_requested_switches())
        {
            if (!rt.settings_store)
                continue;
            auto& names = rt.settings_store->data_mut().disabled_native_plugins;
            std::erase(names, name);
            if (!enabled)
                names.push_back(name);
            rt.settings_store->notify_change();
        }
        rt.session.redraw_tracker().mark_dirty("native plugin switched");
    }

    // Redraws native plugins asked for, from whatever thread.
    if (rt.native_host)
    {
        if (const auto reason = rt.native_host->take_redraw_request())
            rt.session.redraw_tracker().mark_dirty(reason->c_str());
    }

    rt.session.tick(rt.scheduler,
                    rt.cmd_queue,
                    config_.headless,
                    rt.ui_ctx_ptr,
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                    rt.window_mgr.get(),
#endif
                    rt.frame_state);
    rt.active_figure = rt.frame_state.active_figure;
#ifdef SPECTRA_USE_IMGUI
    // What a plugin did wrong: it is switched off, the user should know.
    if (!config_.headless)
        for (const PluginFault& fault : take_plugin_faults())
        {
            WindowUIContext* ui = ui_context();   // tick() may have closed the window
            if (!ui || fault.name == "spectra_plugin_init")
                continue;   // load_plugin() says why
            ui->toasts.error("A plugin failed: " + fault.name, fault.reason);
            rt.session.redraw_tracker().mark_dirty("plugin failed");
        }
#endif
    if (capture_theme)
    {
        capture_theme.reset();
        rt.session.redraw_tracker().mark_dirty("themed export done");
    }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // tick() may have closed the window whose TopicsPanel was wired.
    if (rt.topic_server && rt.window_mgr)
        rewire_topics_panel_if_needed(*rt.topic_server,
                                      *rt.window_mgr,
                                      registry_,
                                      rt.data_source_registry,
                                      rt.udp_bridge,
                                      rt.topics_panel_wired,
                                      rt.topics_panel_window_id);
#endif

    if (rt.active_figure && !registry_.get(rt.frame_state.active_figure_id))
    {
        rt.active_figure                = nullptr;
        rt.frame_state.active_figure    = nullptr;
        rt.frame_state.active_figure_id = INVALID_FIGURE_ID;
    }

#ifdef SPECTRA_USE_FFMPEG
    if (rt.video_exporter && rt.video_exporter->is_open() && rt.active_figure)
    {
        if (backend_->readback_framebuffer(rt.video_frame_pixels.data(),
                                           rt.active_figure->width(),
                                           rt.active_figure->height()))
        {
            if (rt.video_exporter->write_frame(rt.video_frame_pixels.data()))
                ++rt.video_frames_written;
            else
                rt.session.request_exit();   // finish() below reports it
        }
    }
#endif

    // Windowed exports: write a finished PNG capture, schedule a pre-present
    // capture for a pending PNG / clipboard request (it runs inside end_frame()
    // of the next rendered frame and takes that frame's size), and write
    // pending SVGs now.  Headless exports are written by shutdown_runtime().
    if (!config_.headless)
    {
        auto*          vk         = (config_.backend == RenderBackend::Vulkan)
                                        ? static_cast<VulkanBackend*>(backend_.get())
                                        : nullptr;
        WindowManager* window_mgr = nullptr;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        window_mgr = rt.window_mgr.get();
#endif
        // Plugin series are drawn into SVGs by their type's vector export callback.
        SvgExportHost svg_host;
        svg_host.custom_series =
            [&rt](const CustomSeries& cs, const float* rgba, float opacity, CustomVectorSink& sink)
        { return rt.series_type_registry.export_vector(cs, rgba, opacity, sink); };
        if (service_window_exports(
                rt.png_export,
                registry_,
                rt.active_figure ? rt.frame_state.active_figure_id : INVALID_FIGURE_ID,
                vk,
                window_mgr,
                theme_mgr_.get(),
                &svg_host))
            rt.session.redraw_tracker().mark_dirty("png export");
        if (rt.auto_server)
            for (const WindowPngExport::FinishedPng& png : rt.png_export.finished_pngs())
                rt.auto_server->image_saved(png.path, png.error);
    }

    // The active figure's animation is over
    if (rt.active_figure && animation_ends(rt.active_figure->anim_))
    {
#ifdef SPECTRA_USE_FFMPEG
        if (rt.is_recording && rt.video_exporter)
        {
            // Offline recording: stop after exactly duration * fps frames.
            const auto target_frames = static_cast<uint64_t>(
                std::llround(static_cast<double>(rt.active_figure->anim_.duration)
                             * static_cast<double>(rt.active_figure->anim_.fps)));
            if (rt.video_frames_written >= std::max<uint64_t>(1, target_frames))
                rt.session.request_exit();
        }
        else
#endif
            if (animation_end_ends_app(rt.active_figure->anim_,
                                       config_.headless,
                                       rt.scheduler.elapsed_seconds()))
        {
            rt.session.request_exit();
        }
    }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (!rt.window_mgr)
    {
    #ifdef SPECTRA_USE_GLFW
        if (rt.glfw)
        {
            if (rt.simple_input)
                sync_simple_surface(rt, *backend_);
            update_simple_input(rt, *backend_);
            rt.glfw->poll_events();
            if (rt.glfw->should_close())
            {
                SPECTRA_LOG_INFO("main_loop", "Window closed, exiting loop");
                rt.session.request_exit();
            }
        }
    #elif defined(SPECTRA_USE_SDL3)
        if (rt.sdl3)
        {
            rt.sdl3->poll_events();
            if (rt.sdl3->should_close())
            {
                SPECTRA_LOG_INFO("main_loop", "Window closed, exiting loop");
                rt.session.request_exit();
            }
        }
    #endif
    }
#endif

    rt.frame_number++;
    PerfMetrics::instance().increment_frame_count();

    auto  step_end = std::chrono::steady_clock::now();
    float ms       = std::chrono::duration<float, std::milli>(step_end - step_start).count();

    result.should_exit   = rt.session.should_exit();
    result.frame_time_ms = ms;
    result.frame_number  = rt.frame_number;

    return result;
}

// ─── shutdown_runtime ────────────────────────────────────────────────────────
size_t App::flush_exports()
{
    if (config_.headless || !initialized_)
        return 0;
    size_t written = 0;
    // Images asked for in an earlier frame may still be rendering.
    if (runtime_)
        written += runtime_->png_export.finish_offscreen(registry_);
    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;
        if (!fig->export_req_.png_path.empty()
            && service_offscreen_png_request(*fig, theme_mgr_.get()))
            ++written;
        if (!fig->export_req_.svg_path.empty() && write_pending_svg(*fig, theme_mgr_.get()))
            ++written;
        if (!fig->export_req_.pdf_path.empty() && write_pending_pdf(*fig, theme_mgr_.get()))
            ++written;
        if (!fig->export_req_.html_path.empty() && write_pending_html(*fig, theme_mgr_.get()))
            ++written;
    }
    return written;
}

void App::shutdown_runtime()
{
    if (!runtime_)
        return;

    auto& rt = *runtime_;

    SPECTRA_LOG_INFO("main_loop", "Exited main render loop");

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (rt.window_mgr)
    {
        // Ended by a signal: nobody was asked whether to save.
        if (s_exit_requested_.load(std::memory_order_relaxed))
            rt.window_mgr->flush_autosaves();
    #ifdef SPECTRA_USE_IMGUI
        if (rt.window_memory)
        {
            // Open windows were not closed by the user: the one used last counts.
            WindowContext* last = nullptr;
            for (WindowContext* w : rt.window_mgr->windows())
                if (w && w->ui_ctx && !w->is_preview && !w->is_panel
                    && (!last || w->z_order > last->z_order))
                    last = w;
            if (last)
                rt.window_memory->remember(*rt.window_mgr, *last);
        }
    #endif
        // Images still being rendered are waited for: not with a frozen window.
        rt.window_mgr->hide_all();
    }
#endif
    rt.png_export.finish_offscreen(registry_);

    // Stop before MCP/automation: the topic worker may call UI callbacks that
    // reference TopicsPanel, which is destroyed when the user closes the window.
    if (rt.udp_bridge)
    {
        rt.udp_bridge->stop();
        rt.udp_bridge.reset();
    }
#ifdef SPECTRA_USE_IMGUI
    rt.csv_follow.reset();
#endif
    if (rt.topic_server)
    {
        rt.topic_server->stop();
#ifdef SPECTRA_USE_IMGUI
        // Layout sessions must not keep the server as their topic provider.
        // ui_context() and not rt.ui_ctx_ptr: the last window has usually closed
        // by now, and its UI context went with it.
        if (WindowUIContext* ui = ui_context())
            ui->layout_session.set_topic_provider(nullptr);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (rt.window_mgr)
        {
            for (auto* wctx : rt.window_mgr->windows())
            {
                if (wctx && wctx->ui_ctx)
                    wctx->ui_ctx->layout_session.set_topic_provider(nullptr);
            }
        }
    #endif
#endif
        rt.topic_server.reset();
    }

    if (rt.mcp_server)
    {
        rt.mcp_server->stop();
        rt.mcp_server.reset();
    }

    if (rt.auto_server)
    {
        rt.auto_server->stop();
        rt.auto_server.reset();
    }

#ifdef SPECTRA_USE_FFMPEG
    if (rt.video_exporter)
    {
        if (!rt.video_exporter->finish())
        {
            recording_failed_ = true;
            SPECTRA_LOG_ERROR("app",
                              "The video is missing or broken: ffmpeg failed or is not installed "
                              "({} frames written)",
                              rt.video_frames_written);
        }
        rt.video_exporter.reset();
    }
#endif

    // Process exports for all figures (headless batch mode)
    // Plugin series are drawn into SVGs by their type's vector export callback.
    SvgExportHost svg_host;
    svg_host.custom_series =
        [&rt](const CustomSeries& cs, const float* rgba, float opacity, CustomVectorSink& sink)
    { return rt.series_type_registry.export_vector(cs, rgba, opacity, sink); };
    bool framebuffer_holds_active = rt.has_framebuffer;
    // One pass per figure, plus one for each further queued save request.
    std::vector<FigureId> export_passes;
    for (auto id : registry_.all_ids())
    {
        const Figure* fig = registry_.get(id);
        export_passes.insert(export_passes.end(), 1 + (fig ? fig->queued_exports_.size() : 0), id);
    }
    for (size_t pass = 0; pass < export_passes.size(); ++pass)
    {
        const FigureId id      = export_passes[pass];
        Figure*        fig_ptr = registry_.get(id);
        if (!fig_ptr)
            continue;
        auto& f = *fig_ptr;
        if (pass > 0 && export_passes[pass - 1] == id && !f.advance_export_queue())
            continue;

        if (config_.headless && !f.export_req_.png_path.empty())
        {
            uint32_t export_w = f.export_req_.png_width > 0 ? f.export_req_.png_width : f.width();
            uint32_t export_h =
                f.export_req_.png_height > 0 ? f.export_req_.png_height : f.height();

            // The framebuffer still holds the active figure's last frame only
            // until another figure has been re-rendered into it.
            // A per-export theme draws this figure (only) with that theme; a
            // frame drawn with the CVD preview is never reused for the file.
            const bool view_differs =
                ui::ScopedExportTheme::needed_for(theme_mgr_.get(), f.export_req_.png_theme);
            ui::ScopedExportTheme export_theme(theme_mgr_.get(), f.export_req_.png_theme);
            const bool            transparent = f.export_req_.png_transparent;
            bool needs_render = (&f != rt.active_figure) || !framebuffer_holds_active
                                || (export_w != f.width()) || (export_h != f.height())
                                || export_theme.active() || view_differs || transparent;

            bool has_picture = true;
            if (needs_render)
            {
                framebuffer_holds_active = false;
                has_picture = backend_->create_offscreen_framebuffer(export_w, export_h);
                if (config_.backend == RenderBackend::Vulkan)
                    static_cast<VulkanBackend*>(backend_.get())->ensure_pipelines();

                // A larger-than-figure export keeps the figure's layout and draws
                // it scaled up (HiDPI), so lines, markers and text keep their size.
                ExportViewport ev =
                    compute_export_viewport(f.width(), f.height(), export_w, export_h);
                backend_->set_pixel_scale(ev.pixel_scale);
                if (backend_->pixel_scale() != ev.pixel_scale)   // backend cannot scale
                    ev = {export_w, export_h, 1.0f};
                uint32_t orig_w  = f.config_.width;
                uint32_t orig_h  = f.config_.height;
                f.config_.width  = ev.layout_width;
                f.config_.height = ev.layout_height;
                f.compute_layout();

                renderer_->set_transparent_background(transparent);
                if (has_picture && backend_->begin_frame())
                {
                    renderer_->render_figure(f);
                    backend_->end_frame();
                }
                renderer_->set_transparent_background(false);
                backend_->set_pixel_scale(1.0f);

                f.config_.width  = orig_w;
                f.config_.height = orig_h;
                f.compute_layout();
            }

            // Device lost is unrecoverable: no valid image can be read back and
            // every further frame would fail, so stop exporting.
            if (backend_->is_device_lost())
            {
                SPECTRA_LOG_CRITICAL("app", "GPU device lost during export, aborting");
                break;
            }

            // No memory for a picture that there is not: it can be many GB.
            std::vector<uint8_t> pixels(has_picture ? static_cast<size_t>(export_w) * export_h * 4
                                                    : 0);
            if (!has_picture)
            {
                SPECTRA_LOG_ERROR("app",
                                  "Cannot write {}: no picture of {} x {} px",
                                  f.export_req_.png_path,
                                  export_w,
                                  export_h);
            }
            else if (backend_->readback_framebuffer(pixels.data(), export_w, export_h))
            {
                if (transparent)
                    unpremultiply_rgba(pixels.data(), static_cast<size_t>(export_w) * export_h);
                if (!ImageExporter::write_png(f.export_req_.png_path,
                                              pixels.data(),
                                              export_w,
                                              export_h,
                                              f.export_req_.png_dpi))
                {
                    SPECTRA_LOG_ERROR("app", "Failed to write PNG: {}", f.export_req_.png_path);
                }
            }
            else
            {
                SPECTRA_LOG_ERROR("app", "Failed to readback framebuffer");
            }
        }

        write_pending_svg(f, theme_mgr_.get(), &svg_host);
        write_pending_pdf(f, theme_mgr_.get(), &svg_host);
        write_pending_html(f, theme_mgr_.get(), &svg_host);
    }

    // Unload plugins while everything they registered into is still alive:
    // the command registry, shortcuts and undo stack of the host UI context
    // (a window's, or the headless one), the windows' shared overlay registry,
    // the export / data-source / series-type registries, the Renderer (which
    // runs plugin cleanup for live custom series) and the backend.  The GPU
    // must be idle first because that cleanup frees plugin GPU resources.
    // Detaching afterwards keeps any later unload from walking dead hosts.
    if (backend_)
        backend_->wait_idle();
    // Native plugins first: detach every window, then shut them down (their
    // libraries stay loaded).
    if (rt.native_plugins)
        rt.native_plugins->shutdown();
    rt.window_hosts.clear();
    rt.plugin_manager.unload_all();
    rt.plugin_manager.detach_host();
    rt.plugin_ui.set_host(nullptr, nullptr, nullptr);
    rt.plugin_host_ctx = nullptr;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (rt.window_mgr)
    {
    #ifdef SPECTRA_USE_GLFW
        if (rt.glfw)
            rt.glfw->release_window();
    #elif defined(SPECTRA_USE_SDL3)
        if (rt.sdl3)
            rt.sdl3->release_window();
    #endif
        rt.window_mgr->shutdown();
        rt.window_mgr.reset();
    }
#endif

    if (backend_)
    {
        backend_->wait_idle();
    }

    // Renderer holds a non-owning pointer into AppRuntime::series_type_registry.
    // Destroy custom pipelines while both are still alive, then detach so
    // ~Renderer (in ~App) does not touch freed registry memory.
    if (renderer_ && backend_)
    {
        rt.series_type_registry.destroy_pipelines(*backend_);
        renderer_->set_series_type_registry(nullptr);
    }

    try
    {
        runtime_.reset();
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("shutdown",
                          std::string("Exception during AppRuntime destruction: ") + e.what());
        // Force-null the pointer to avoid double-free in ~App()
        runtime_.reset();
    }
    catch (...)
    {
        runtime_.reset();
    }
}

// ─── Accessors ───────────────────────────────────────────────────────────────
std::vector<std::string> App::themes() const
{
    return theme_mgr_ ? theme_mgr_->available_themes() : std::vector<std::string>{};
}

WindowUIContext* App::ui_context()
{
    if (!runtime_)
        return nullptr;

    auto& rt = *runtime_;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (rt.window_mgr)
    {
        for (auto* wctx : rt.window_mgr->windows())
        {
            if (wctx && wctx->ui_ctx && !wctx->is_preview)
            {
                rt.ui_ctx_ptr = wctx->ui_ctx.get();
                return rt.ui_ctx_ptr;
            }
        }

        // All windows were closed/destroyed this frame.
        rt.ui_ctx_ptr = nullptr;
        return nullptr;
    }
#endif

    if (rt.headless_ui_ctx)
        rt.ui_ctx_ptr = rt.headless_ui_ctx.get();

    return rt.ui_ctx_ptr;
}

SessionRuntime* App::session()
{
    return runtime_ ? &runtime_->session : nullptr;
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
WindowManager* App::window_manager()
{
    return runtime_ ? runtime_->window_mgr.get() : nullptr;
}
#endif

}   // namespace spectra
