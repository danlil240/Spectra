// spectra-window — Multi-process window agent.
//
// Uses the EXACT SAME UI stack as the in-process runtime (WindowManager,
// SessionRuntime, WindowRuntime, WindowUIContext, ImGui, full command set).
// Figures are populated from IPC snapshots instead of user code — that is
// the ONLY difference from app_inproc.  One line in CMake controls which
// mode is used.

#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/window_defaults.hpp>

#include "../anim/frame_scheduler.hpp"
#include "../app/program_main.hpp"
#include "../ipc/codec.hpp"
#include "../ipc/figure_document.hpp"
#include "agent/socket_watcher.hpp"
#include "agent/window_ops.hpp"
#include "agent/window_replica.hpp"
#include "agent/window_undo.hpp"
#include "../ipc/message.hpp"
#include "../ipc/transport.hpp"
#include "../render/msaa_setting.hpp"
#include "../render/pixel_scale.hpp"
#include "../render/renderer.hpp"
#include "../render/vulkan/vk_backend.hpp"
#include "ui/commands/command_queue.hpp"
#include <spectra/figure_registry.hpp>
#include "ui/overlay/knob_manager.hpp"
#include "ui/app/register_commands.hpp"
#include "ui/app/remote_playback_clock.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_runtime.hpp"
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/app/window_ui_context_runtime.hpp"
#include "ui/app/window_manager_bootstrap.hpp"
#include "ui/app/window_png_export.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/theme/theme.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/commands/series_ops.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/topics/topics_panel.hpp"
#endif

#include "core/config_paths.hpp"
#include "ui/settings/settings_store.hpp"

#ifdef SPECTRA_USE_GLFW
    #include "ui/window/glfw_adapter.hpp"
#endif

#ifdef SPECTRA_USE_SDL3
    #include <SDL3/SDL.h>
    #include "ui/window/sdl3_adapter.hpp"
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
#endif

#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
    #include "adapters/data_source_registry.hpp"
    #include "io/logs/log_reader_registry.hpp"
    #include "ui/app/app_native_plugin_host.hpp"
    #include "ui/app/file_open_handlers.hpp"
    #include "ui/app/window_host.hpp"
    #include "ui/workspace/builtin_native_plugins.hpp"
    #include "ui/workspace/native_plugin_loader.hpp"
    #define SPECTRA_AGENT_BUILTIN_PLUGINS 1
#endif

#ifdef SPECTRA_WITH_PX4_PLUGIN
    #include "adapters/px4/px4_plugin.hpp"
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>

#if __has_include(<spectra/version.hpp>)
    #include <spectra/version.hpp>
#endif
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef SPECTRA_AGENT_BUILTIN_PLUGINS
namespace
{
// The plugins of this program, attached to every window as App does for the
// in-process runtime: built-in ones, and loaded ones whose manifest says
// "window_agent" (the PX4 add-on is one or the other).
std::vector<spectra::NativePluginManifest> agent_plugin_manifests()
{
    std::vector<spectra::NativePluginManifest> out;
    #ifdef SPECTRA_AGENT_LOADS_PLUGINS
    out = spectra::discover_native_plugins(spectra::native_plugin_search_dirs());
    std::erase_if(out, [](const spectra::NativePluginManifest& m) { return !m.window_agent; });
    #endif
    return out;
}

struct AgentPlugins
{
    spectra::logs::LogReaderRegistry                                   log_readers;
    spectra::DataSourceRegistry                                        data_sources;
    spectra::FileOpenHandlers                                          file_handlers;
    std::unique_ptr<spectra::AppNativePluginHost>                      host;
    std::unique_ptr<spectra::NativePluginLoader>                       loader;
    std::unordered_map<uint32_t, std::unique_ptr<spectra::WindowHost>> windows;

    void attach(spectra::WindowContext& wctx, spectra::Backend& backend)
    {
        if (wctx.is_preview || wctx.is_panel || !wctx.ui_ctx || windows.contains(wctx.id))
            return;
        auto window = spectra::make_window_host(wctx.id, *wctx.ui_ctx, backend);
        if (!window)
            return;
    #ifdef SPECTRA_USE_IMGUI
        // The Plugins panel lists the plugins, with their switches.
        if (auto* ui = wctx.ui_ctx->imgui_ui.get())
        {
            ui->set_native_plugin_status_provider([this]() { return loader->status(); });
            // Inside the frame: applied between frames (apply_switches).
            ui->set_native_plugin_enable_handler(
                [this](const std::string& name, bool enabled)
                {
                    if (loader->request_enabled(name, enabled))
                        spectra::WindowManager::wake_from_any_thread();
                });
        }
    #endif
        loader->attach_window(*window);
        windows[wctx.id] = std::move(window);
    }

    void detach(spectra::WindowContext& wctx)
    {
        if (auto it = windows.find(wctx.id); it != windows.end())
        {
            loader->detach_window(*it->second);
            windows.erase(it);
        }
    }

    // The switches flipped in the Plugins panel, between frames as in App::run_frame:
    // a plugin switched off frees GPU objects.  True when there were some.
    bool apply_switches(spectra::Backend& backend, spectra::ui::settings::SettingsStore& settings)
    {
        if (!loader->has_requested_switches())
            return false;
        backend.wait_idle();
        for (const auto& [name, enabled] : loader->apply_requested_switches())
        {
            spectra::ui::settings::set_native_plugin_enabled(settings.data_mut(), name, enabled);
            settings.notify_change();
        }
        return true;
    }
};
}   // namespace
#endif

namespace
{

std::atomic<bool> g_running{true};

void signal_handler(int /*sig*/)
{
    g_running.store(false, std::memory_order_relaxed);
}

// ─── Send an IPC message helper ──────────────────────────────────────────────
bool send_ipc(spectra::ipc::Connection& conn,
              spectra::ipc::MessageType type,
              spectra::ipc::SessionId   session_id,
              spectra::ipc::WindowId    window_id,
              std::vector<uint8_t>      payload = {})
{
    spectra::ipc::Message msg;
    msg.header.type        = type;
    msg.header.session_id  = session_id;
    msg.header.window_id   = window_id;
    msg.payload            = std::move(payload);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

// The figures the backend sent as documents (protocol 2), by IPC figure id.
using DocumentCache = std::unordered_map<uint64_t, spectra::ipc::FigureDocument>;

// SET_LIVE_FPS: whether figure op.figure_id streams live, and at what rate.
// Takes it into the built figure @p live (nullptr when it is not built) and
// into both caches, so that a rebuild keeps it (a disabling op turns it off).
void apply_live_fps(std::vector<spectra::ipc::SnapshotFigureState>& figures,
                    DocumentCache&                                  documents,
                    spectra::Figure*                                live,
                    const spectra::ipc::DiffOp&                     op)
{
    float fps = 0.0f;
    for (auto& f : figures)
    {
        if (f.figure_id != op.figure_id)
            continue;
        if (!op.bool_val)
            f.live_fps = 0.0f;
        else if (op.f1 > 0.0 && std::isfinite(op.f1))
            f.live_fps = static_cast<float>(op.f1);
        else if (f.live_fps <= 0.0f)
            f.live_fps = 60.0f;
        fps = f.live_fps;
    }
    if (auto d = documents.find(op.figure_id); d != documents.end())
        d->second.live_fps = fps;
    if (live)
    {
        live->anim_.live_streaming = op.bool_val;
        if (op.f1 > 0.0)
            live->anim_.fps = static_cast<float>(op.f1);
    }
}

// ─── Figures from the IPC cache ──────────────────────────────────────────────
// Listed figure @p snap from its document, at @p width x @p height when they
// are given, with the window's unanswered edits (@p ops, may be nullptr) on
// top.  nullptr without a usable document.
std::unique_ptr<spectra::Figure> build_listed(const spectra::ipc::SnapshotFigureState& snap,
                                              const DocumentCache&                     documents,
                                              spectra::agent::WindowOps*               ops,
                                              uint32_t                                 width,
                                              uint32_t                                 height)
{
    const auto d = documents.find(snap.figure_id);
    if (d == documents.end())
    {
        SPECTRA_LOG_WARN("window", "figure {} came without its document", snap.figure_id);
        return nullptr;
    }
    auto fig = ops ? spectra::agent::build_again(snap.figure_id, d->second, *ops)
                   : spectra::ipc::build_figure(d->second);
    if (!fig)
    {
        if (!ops)
            SPECTRA_LOG_WARN("window",
                             "figure {} does not build from its document",
                             snap.figure_id);
        return nullptr;
    }
    if (width > 0 && height > 0)
        fig->set_size(width, height);
    const float fps = std::max(snap.live_fps, d->second.live_fps);
    if (fps > 0.0f)
    {
        fig->anim_.live_streaming = true;
        fig->anim_.fps            = fps;
    }
    return fig;
}

}   // namespace

SPECTRA_PROGRAM_MAIN(int argc, char* argv[])
{
#ifdef SPECTRA_WITH_PX4_PLUGIN
    // The PX4 add-on (ULog flight-log view, live MAVLink), built in.
    spectra::px4::register_px4_builtin_plugin();
#endif

    // Handle --version and --help before anything else
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-v") == 0)
        {
#ifdef SPECTRA_VERSION_STRING
            std::cout << "spectra-window " << SPECTRA_VERSION_STRING << "\n";
#else
            std::cout << "spectra-window (version unknown)\n";
#endif
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
        {
            std::cout << "Usage: spectra-window [OPTIONS]\n"
                      << "\n"
                      << "Options:\n"
                      << "  --socket <path>  Unix socket path to connect to\n"
                      << "  --cascade-index <n>  Offset the window n cascade steps\n"
                      << "  --window <id>    The backend's window this process is for\n"
                      << "  --version, -v    Print version and exit\n"
                      << "  --help, -h       Show this help\n";
            return 0;
        }
    }

    // Parse --socket <path>, --cascade-index <n> and --window <id> arguments
    std::string            socket_path;
    int                    cascade_index = 0;
    spectra::ipc::WindowId spawned_for   = spectra::ipc::INVALID_WINDOW;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--socket")
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                std::cerr << "[spectra-window] --socket requires a path argument\n";
                return 2;
            }
            socket_path = argv[++i];
        }
        else if (arg == "--window")
        {
            char* end = nullptr;
            if (i + 1 < argc)
                spawned_for = std::strtoull(argv[++i], &end, 10);
            if (!end || *end != '\0' || end == argv[i])
            {
                std::cerr << "[spectra-window] --window requires an integer argument\n";
                return 2;
            }
        }
        else if (arg == "--cascade-index")
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                std::cerr << "[spectra-window] --cascade-index requires an integer argument\n";
                return 2;
            }
            try
            {
                cascade_index = std::max(0, std::stoi(argv[++i]));
            }
            catch (...)
            {
                std::cerr << "[spectra-window] invalid --cascade-index value: " << argv[i] << "\n";
                return 2;
            }
        }
        else
        {
            std::cerr << "[spectra-window] Unknown option: " << arg
                      << " (see spectra-window --help)\n";
            return 2;
        }
    }
    if (socket_path.empty())
    {
        SPECTRA_LOG_ERROR("window", "--socket <path> required");
        return 2;
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
    // The terminal closed; nohup ignores it.
    if (std::signal(SIGHUP, signal_handler) == SIG_IGN)
        std::signal(SIGHUP, SIG_IGN);
#endif

    // Initialize dual logging: console=INFO+, file=TRACE+
    spectra::setup_dual_logging(spectra::default_console_log_level(spectra::LogLevel::Info),
                                spectra::default_file_log_level());

    SPECTRA_LOG_INFO("window", "Connecting to backend: {}", socket_path);

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 1: IPC connection + handshake
    // ═══════════════════════════════════════════════════════════════════════

    auto conn = spectra::ipc::Client::connect(socket_path);
    if (!conn)
    {
        SPECTRA_LOG_ERROR("window", "Failed to connect to {}", socket_path);
        return 1;
    }

    SPECTRA_LOG_INFO("window", "Connected to backend");
    SPECTRA_LOG_DEBUG("window", "Backend connection fd={}", conn->fd());

    // Send HELLO
    spectra::ipc::HelloPayload hello;
    hello.protocol_major = spectra::ipc::PROTOCOL_MAJOR;
    hello.protocol_minor = spectra::ipc::PROTOCOL_MINOR;
    hello.agent_build    = "spectra-window/0.1.0";
    hello.capabilities   = 0;
    {
        spectra::ipc::Message hello_msg;
        hello_msg.header.type        = spectra::ipc::MessageType::HELLO;
        hello_msg.header.window_id   = spawned_for;
        hello_msg.payload            = spectra::ipc::encode_hello(hello);
        hello_msg.header.payload_len = static_cast<uint32_t>(hello_msg.payload.size());
        if (!conn->send(hello_msg))
        {
            SPECTRA_LOG_ERROR("window", "Failed to send HELLO");
            return 1;
        }
    }

    // Receive WELCOME
    auto welcome_msg = conn->recv();
    if (!welcome_msg || welcome_msg->header.type != spectra::ipc::MessageType::WELCOME)
    {
        SPECTRA_LOG_ERROR("window", "No WELCOME: {}", spectra::ipc::handshake_failure(welcome_msg));
        return 1;
    }
    auto welcome = spectra::ipc::decode_welcome(welcome_msg->payload);
    if (!welcome)
    {
        SPECTRA_LOG_ERROR("window", "Failed to decode WELCOME");
        return 1;
    }

    spectra::ipc::SessionId session_id    = welcome->session_id;
    spectra::ipc::WindowId  ipc_window_id = welcome->window_id;
    uint32_t                heartbeat_ms  = welcome->heartbeat_ms;

    SPECTRA_LOG_INFO("window",
                     "WELCOME: session={} window={} heartbeat={}ms",
                     session_id,
                     ipc_window_id,
                     heartbeat_ms);

    // Track IPC state
    std::vector<uint64_t>                          assigned_figures;
    uint64_t                                       ipc_active_figure_id = 0;
    std::vector<spectra::ipc::SnapshotFigureState> figure_cache;
    std::vector<spectra::ipc::SnapshotKnobState>   knob_cache;
    spectra::ipc::Revision                         current_revision = 0;
    bool                                           cache_dirty      = false;
    DocumentCache                                  document_cache;
    spectra::ipc::DocumentReceiver                 document_receiver;

    // Drain initial messages (CMD_ASSIGN_FIGURES + STATE_SNAPSHOT)
    {
        auto deadline     = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool got_snapshot = false;
        while (!got_snapshot && std::chrono::steady_clock::now() < deadline)
        {
            spectra::ipc::PollSocket backend{.fd = conn->fd()};
            if (spectra::ipc::poll_sockets({&backend, 1}, 100) <= 0)
                continue;
            auto msg_opt = conn->recv();
            if (!msg_opt)
                break;
            auto& msg = *msg_opt;
            if (spectra::ipc::DocumentReceiver::handles(msg.header.type))
            {
                if (auto e = document_receiver.receive(msg))
                {
                    // Nothing is built yet: into the cache only.
                    const uint64_t id     = e->document.figure_id;
                    auto           it     = document_cache.find(id);
                    const bool     cached = it != document_cache.end();
                    if (cached || e->kind == spectra::ipc::DocumentReceiver::Event::Kind::Full)
                    {
                        if (!cached)
                            it = document_cache.try_emplace(id).first;
                        spectra::agent::take_document(it->second,
                                                      cached,
                                                      std::move(*e),
                                                      nullptr,
                                                      nullptr);
                    }
                }
            }
            else if (msg.header.type == spectra::ipc::MessageType::CMD_ASSIGN_FIGURES)
            {
                auto payload = spectra::ipc::decode_cmd_assign_figures(msg.payload);
                if (payload)
                {
                    assigned_figures     = payload->figure_ids;
                    ipc_active_figure_id = payload->active_figure_id;
                }
            }
            else if (msg.header.type == spectra::ipc::MessageType::STATE_SNAPSHOT)
            {
                auto snap = spectra::ipc::decode_state_snapshot(msg.payload);
                if (snap)
                {
                    figure_cache     = snap->figures;
                    knob_cache       = snap->knobs;
                    current_revision = snap->revision;
                    cache_dirty      = true;
                    got_snapshot     = true;

                    spectra::ipc::AckStatePayload ack;
                    ack.revision = current_revision;
                    send_ipc(*conn,
                             spectra::ipc::MessageType::ACK_STATE,
                             session_id,
                             ipc_window_id,
                             spectra::ipc::encode_ack_state(ack));

                    SPECTRA_LOG_DEBUG("window",
                                      "STATE_SNAPSHOT (init): rev={} figures={}",
                                      current_revision,
                                      figure_cache.size());
                }
            }
            else if (msg.header.type == spectra::ipc::MessageType::CMD_CLOSE_WINDOW)
            {
                // The figure was closed before this process came up: there
                // is nothing to show, so do not open a window at all.
                SPECTRA_LOG_INFO("window", "Closed by the backend before start");
                conn->close();
                return 0;
            }
        }
        if (!got_snapshot)
            SPECTRA_LOG_WARN("window", "No STATE_SNAPSHOT received");
    }

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 2: Build figures into FigureRegistry
    // ═══════════════════════════════════════════════════════════════════════

    // Shared with the in-process app so both runtime modes open at the same size.
    constexpr uint32_t INITIAL_WIDTH  = spectra::DEFAULT_WINDOW_WIDTH;
    constexpr uint32_t INITIAL_HEIGHT = spectra::DEFAULT_WINDOW_HEIGHT;

    // No size override: each figure keeps the size it was created with
    // (FigureConfig / REQ_CREATE_FIGURE), exactly like App::run_inproc.
    spectra::FigureRegistry registry;
    // The IPC id of each built figure, at its position in all_ids (0: not
    // built from its document), as of the last snapshot: the messages map to
    // the built figures by these, not by assigned_figures or figure_cache,
    // which change before the figures follow.
    std::vector<uint64_t>          built_figures;
    std::vector<spectra::FigureId> all_ids;
    spectra::agent::follow_list(
        registry,
        figure_cache,
        {},
        [&](const spectra::ipc::SnapshotFigureState& snap)
        { return build_listed(snap, document_cache, nullptr, 0, 0); },
        all_ids,
        built_figures);
    cache_dirty = false;
    // The figure built for IPC figure @p id; nullptr when there is none.
    auto built_figure = [&built_figures, &all_ids, &registry](uint64_t id) -> spectra::Figure*
    {
        for (size_t i = 0; i < built_figures.size() && i < all_ids.size(); ++i)
            if (id != 0 && built_figures[i] == id)
                return registry.get(all_ids[i]);
        return nullptr;
    };

    // If the daemon has no figures yet (e.g. a publisher launched it before
    // any UI was opened), we run with an empty registry and let the shared
    // window runtime render the branded welcome screen (build_empty_ui).
    // The user can drag a topic onto the canvas, or create a figure from the
    // menu, and the daemon will push it back as a document.
    if (registry.count() == 0)
        SPECTRA_LOG_INFO("window", "Daemon has no figures yet — opening welcome window");

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 3: Initialize GPU + WindowManager + SessionRuntime
    //          (identical to App::run_inproc)
    // ═══════════════════════════════════════════════════════════════════════

    spectra::FrameState frame_state;
    {
        // Pick the correct initial active figure based on IPC assignment
        spectra::FigureId initial_active =
            all_ids.empty() ? spectra::INVALID_FIGURE_ID : all_ids[0];
        if (ipc_active_figure_id != 0)
        {
            for (size_t i = 0; i < assigned_figures.size() && i < all_ids.size(); ++i)
            {
                if (assigned_figures[i] == ipc_active_figure_id)
                {
                    initial_active = all_ids[i];
                    break;
                }
            }
        }
        frame_state.active_figure_id = initial_active;
    }
    frame_state.active_figure           = registry.get(frame_state.active_figure_id);
    spectra::Figure*   active_figure    = frame_state.active_figure;
    spectra::FigureId& active_figure_id = frame_state.active_figure_id;

    auto backend = std::make_unique<spectra::VulkanBackend>();
    if (!backend->init(false))
    {
        SPECTRA_LOG_ERROR("window", "Failed to initialize Vulkan backend");
        return 1;
    }
    backend->set_msaa_samples(spectra::msaa_setting(0, backend->draws_on_cpu()));

    // Agent-owned ThemeManager (no App in multiproc mode).
    // Register it as the active instance so ThemeManager::instance() returns
    // this object for all subsystems (register_commands, renderers, overlays).
    spectra::ui::ThemeManager theme_mgr;
    spectra::ui::ThemeManager::set_current(&theme_mgr);
    theme_mgr.ensure_initialized();

    // Saved preferences (theme, data palette), as App::run does in-process.
    spectra::ui::settings::SettingsStore settings_store;
    settings_store.load();
    theme_mgr.ensure_initialized();
    theme_mgr.load_user_files(spectra::user_config_dir());
    settings_store.set_on_change([&settings_store]() { settings_store.save(); });
    settings_store.migrate_legacy_glass(theme_mgr);
    settings_store.apply_to(theme_mgr);

    auto renderer_ptr = std::make_unique<spectra::Renderer>(*backend, theme_mgr);
    if (!renderer_ptr->init())
    {
        SPECTRA_LOG_ERROR("window", "Failed to initialize renderer");
        return 1;
    }

    spectra::CommandQueue   cmd_queue;
    spectra::FrameScheduler scheduler(active_figure ? active_figure->anim_fps() : 60.0f);
    // Windowed agent uses VK_PRESENT_MODE_FIFO_KHR (VSync) — don't
    // double-pace with FrameScheduler sleep on top.
    scheduler.set_mode(spectra::FrameScheduler::Mode::VSync);
    spectra::SessionRuntime session(*backend, *renderer_ptr, registry);

    frame_state.has_animation = active_figure ? active_figure->has_animation() : false;

    // The UI of the first open window (or the headless one).  Refreshed after
    // every tick: the window it came from may have closed.
    spectra::WindowUIContext* ui_ctx_ptr          = nullptr;
    spectra::WindowContext*   initial_wctx        = nullptr;
    bool                      ui_built_by_builder = false;

#ifdef SPECTRA_USE_GLFW
    std::unique_ptr<spectra::GlfwAdapter>   glfw;
    std::unique_ptr<spectra::WindowManager> window_mgr;

    glfw               = std::make_unique<spectra::GlfwAdapter>();
    uint32_t initial_w = active_figure ? active_figure->width() : INITIAL_WIDTH;
    uint32_t initial_h = active_figure ? active_figure->height() : INITIAL_HEIGHT;
    if (!glfw->init(initial_w, initial_h, "Spectra"))
    {
        SPECTRA_LOG_ERROR("window", "Failed to create GLFW window");
        return 1;
    }
    {
        // init() may have shrunk the window to fit the screen.
        int ww = 0, wh = 0;
        glfw->window_size(ww, wh);
        if (ww > 0 && wh > 0)
        {
            initial_w = static_cast<uint32_t>(ww);
            initial_h = static_cast<uint32_t>(wh);
        }
    }

    backend->create_surface(glfw->native_window());
    backend->create_swapchain(initial_w, initial_h);

    {
        spectra::WindowManagerBootstrapOptions wm_opts;
        wm_opts.backend        = static_cast<spectra::VulkanBackend*>(backend.get());
        wm_opts.registry       = &registry;
        wm_opts.renderer       = renderer_ptr.get();
        wm_opts.theme_mgr      = &theme_mgr;
        wm_opts.session        = &session;
        wm_opts.settings_store = &settings_store;
        window_mgr             = spectra::create_configured_window_manager(wm_opts);
    }

    window_mgr->set_interactive_frame_handler(
        [&session, &scheduler, &cmd_queue, &window_mgr, &frame_state]()
        { session.pump_interactive_frame(scheduler, cmd_queue, window_mgr.get(), frame_state); });

    initial_wctx = window_mgr->create_first_window_with_ui(glfw->native_window(), all_ids);
    if (initial_wctx && cascade_index > 0)
    {
        // Each agent is its own process: offset from where the window manager
        // put this window by the slot the backend assigned.
        int wx = 0;
        int wy = 0;
        glfw->window_pos(wx, wy);
        spectra::ScreenWorkArea wa;
        if (!window_mgr->primary_work_area(wa))
            wa = {};
        auto pos = spectra::cascade_window_position(wx,
                                                    wy,
                                                    cascade_index,
                                                    static_cast<int>(initial_w),
                                                    static_cast<int>(initial_h),
                                                    wa);
        window_mgr->set_window_position(*initial_wctx, pos.first, pos.second);
    }
#elif defined(SPECTRA_USE_SDL3)
    std::unique_ptr<spectra::Sdl3Adapter>   sdl3;
    std::unique_ptr<spectra::WindowManager> window_mgr;

    sdl3               = std::make_unique<spectra::Sdl3Adapter>();
    uint32_t initial_w = active_figure ? active_figure->width() : INITIAL_WIDTH;
    uint32_t initial_h = active_figure ? active_figure->height() : INITIAL_HEIGHT;
    if (!sdl3->init(initial_w, initial_h, "Spectra"))
    {
        SPECTRA_LOG_ERROR("window", "Failed to create SDL3 window");
        return 1;
    }

    backend->create_surface(sdl3->native_window());
    backend->create_swapchain(initial_w, initial_h);

    {
        spectra::WindowManagerBootstrapOptions wm_opts;
        wm_opts.backend        = static_cast<spectra::VulkanBackend*>(backend.get());
        wm_opts.registry       = &registry;
        wm_opts.renderer       = renderer_ptr.get();
        wm_opts.theme_mgr      = &theme_mgr;
        wm_opts.session        = &session;
        wm_opts.settings_store = &settings_store;
        window_mgr             = spectra::create_configured_window_manager(wm_opts);
    }

    initial_wctx = window_mgr->create_first_window_with_ui(sdl3->native_window(), all_ids);
    if (initial_wctx && cascade_index > 0)
    {
        int wx = 0;
        int wy = 0;
        SDL_GetWindowPosition(static_cast<SDL_Window*>(sdl3->native_window()), &wx, &wy);
        spectra::ScreenWorkArea wa;
        if (!window_mgr->primary_work_area(wa))
            wa = {};
        auto pos = spectra::cascade_window_position(wx,
                                                    wy,
                                                    cascade_index,
                                                    static_cast<int>(initial_w),
                                                    static_cast<int>(initial_h),
                                                    wa);
        window_mgr->set_window_position(*initial_wctx, pos.first, pos.second);
    }
#endif

    // Knobs from the IPC cache into a window's KnobManager, which knows them by
    // a name of their own: the knob's, with the figure's title behind it when
    // two figures of this window have one of that name.
    std::vector<std::string> panel_names;   // of each entry of knob_cache
    bool                     knobs_changed = false;
    const auto               fill_knobs    = [&](spectra::KnobManager& km)
    {
        km.clear();
        panel_names.clear();
        for (const auto& ks : knob_cache)
        {
            std::string name = ks.name;
            const bool  shared =
                std::count_if(knob_cache.begin(),
                              knob_cache.end(),
                              [&](const auto& other) { return other.name == ks.name; })
                > 1;
            if (shared && ks.figure_id != 0)
            {
                const auto fig =
                    std::find_if(figure_cache.begin(),
                                 figure_cache.end(),
                                 [&](const auto& f) { return f.figure_id == ks.figure_id; });
                std::string title = fig == figure_cache.end() ? std::string() : fig->title;
                if (title.empty())
                    title = "Figure " + std::to_string(ks.figure_id);
                name += " (" + title + ")";
            }
            // Two figures with one title: their ids tell them apart.
            if (std::find(panel_names.begin(), panel_names.end(), name) != panel_names.end())
                name += " " + std::to_string(ks.figure_id);
            panel_names.push_back(name);
            switch (ks.type)
            {
                case 0:   // Float
                    km.add_float(name, ks.value, ks.min_val, ks.max_val, ks.step);
                    break;
                case 1:   // Int
                    km.add_int(name,
                               static_cast<int>(ks.value),
                               static_cast<int>(ks.min_val),
                               static_cast<int>(ks.max_val));
                    break;
                case 2:   // Bool
                    km.add_bool(name, ks.value >= 0.5f);
                    break;
                case 3:   // Choice
                    km.add_choice(name, ks.choices, static_cast<int>(ks.value));
                    break;
            }
        }
    };
    const auto cached_knob = [&knob_cache](uint64_t figure_id, const std::string& name)
    {
        return std::find_if(knob_cache.begin(),
                            knob_cache.end(),
                            [&](const auto& k)
                            { return k.figure_id == figure_id && k.name == name; });
    };
    // What the user moved in the panel, into the cache and to the backend.
    const auto send_knob_changes = [&]
    {
        if (!ui_ctx_ptr)
            return;
        spectra::ipc::StateDiffPayload diff;
        for (const auto& [name, val] : ui_ctx_ptr->knob_manager.take_pending_changes())
        {
            const auto at = std::find(panel_names.begin(), panel_names.end(), name);
            if (at == panel_names.end())
                continue;
            const auto i = static_cast<size_t>(at - panel_names.begin());
            if (i >= knob_cache.size())
                continue;
            knob_cache[i].value = val;
            spectra::ipc::DiffOp op;
            op.type      = spectra::ipc::DiffOp::Type::SET_KNOB_VALUE;
            op.figure_id = knob_cache[i].figure_id;
            op.str_val   = knob_cache[i].name;
            op.f1        = val;
            diff.ops.push_back(std::move(op));
        }
        if (!diff.ops.empty())
            send_ipc(*conn,
                     spectra::ipc::MessageType::STATE_DIFF,
                     session_id,
                     ipc_window_id,
                     spectra::ipc::encode_state_diff(diff));
    };

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (initial_wctx && initial_wctx->ui_ctx)
    {
        ui_built_by_builder = true;
        ui_ctx_ptr          = initial_wctx->ui_ctx.get();
        // Set tab titles from snapshot cache (so tabs show "Figure 1", "Figure 2", etc.
        // instead of FigureId-based defaults like "Figure 2", "Figure 3", "Figure 4")
        if (ui_ctx_ptr->fig_mgr)
        {
            for (size_t fi = 0; fi < all_ids.size() && fi < figure_cache.size(); ++fi)
            {
                if (!figure_cache[fi].title.empty())
                    ui_ctx_ptr->fig_mgr->set_title(all_ids[fi], figure_cache[fi].title);
            }
            // Switch to the correct initial active figure
            ui_ctx_ptr->fig_mgr->switch_to(frame_state.active_figure_id);
        }

        // Sync WindowContext active figure
        initial_wctx->active_figure_id = frame_state.active_figure_id;

        fill_knobs(ui_ctx_ptr->knob_manager);

        // Pre-create a hidden preview window so tab tearoff is instant.
        window_mgr->request_preview_warmup();
    }

#endif

#ifdef SPECTRA_AGENT_BUILTIN_PLUGINS
    // Plugins: attached to this window and every later one, detached from a
    // window before it is destroyed.
    std::unique_ptr<AgentPlugins>                    agent_plugins;
    const std::vector<spectra::NativePluginManifest> plugin_manifests = agent_plugin_manifests();
    if (window_mgr && backend
        && (!spectra::builtin_native_plugins().empty() || !plugin_manifests.empty()))
    {
        agent_plugins       = std::make_unique<AgentPlugins>();
        agent_plugins->host = std::make_unique<spectra::AppNativePluginHost>(
            agent_plugins->log_readers,
            agent_plugins->data_sources,
            agent_plugins->file_handlers,
            []() { spectra::WindowManager::wake_from_any_thread(); });
        agent_plugins->loader = std::make_unique<spectra::NativePluginLoader>(*agent_plugins->host);
        agent_plugins->loader->set_disabled_names(settings_store.data().disabled_native_plugins);
        agent_plugins->loader->set_enabled_names(settings_store.data().enabled_native_plugins);
        agent_plugins->loader->load_builtin(spectra::builtin_native_plugins());
        agent_plugins->loader->load(plugin_manifests,
                                    [](const char* name) -> const char*
                                    { return std::getenv(name); });
        spectra::Backend* plugin_backend = backend.get();
        for (auto* wctx : window_mgr->windows())
            if (wctx)
                agent_plugins->attach(*wctx, *plugin_backend);
        window_mgr->set_window_ui_created_handler(
            [plugins = agent_plugins.get(), plugin_backend](spectra::WindowContext& wctx)
            { plugins->attach(wctx, *plugin_backend); });
        window_mgr->set_window_ui_destroying_handler(
            [plugins = agent_plugins.get()](spectra::WindowContext& wctx)
            { plugins->detach(wctx); });
    }
#endif

    // Headless fallback (no OS window — e.g. builds without GLFW/SDL3)
    std::unique_ptr<spectra::WindowUIContext> headless_ui_ctx;
    if (!ui_ctx_ptr)
    {
        spectra::WindowUIContextBuildOptions headless_opts;
        headless_opts.registry       = &registry;
        headless_opts.theme_mgr      = &theme_mgr;
        headless_opts.mode           = spectra::WindowUIContextBuildMode::Headless;
        headless_opts.settings_store = &settings_store;
        headless_ui_ctx              = spectra::build_window_ui_context(headless_opts);
        ui_ctx_ptr                   = headless_ui_ctx.get();
    }

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 4: Wire UI subsystems + register commands
    //          (identical to App::run_inproc)
    // ═══════════════════════════════════════════════════════════════════════

#ifdef SPECTRA_USE_IMGUI
    if (ui_ctx_ptr && ui_ctx_ptr->fig_mgr)
    {
        spectra::WindowUIContextRuntimeWireOptions wire_opts;
        wire_opts.ui_ctx                 = ui_ctx_ptr;
        wire_opts.registry               = &registry;
        wire_opts.session                = &session;
        wire_opts.active_figure          = active_figure;
        wire_opts.has_animation          = frame_state.has_animation;
        wire_opts.tab_drag_already_wired = ui_built_by_builder;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        wire_opts.window_manager = window_mgr.get();
    #endif
        spectra::wire_window_ui_runtime(wire_opts);
    }

    if (!ui_built_by_builder && ui_ctx_ptr)
    {
        auto& shortcut_mgr = ui_ctx_ptr->shortcut_mgr;
        auto& cmd_palette  = ui_ctx_ptr->cmd_palette;
        auto& cmd_registry = ui_ctx_ptr->cmd_registry;

        shortcut_mgr.set_command_registry(&cmd_registry);
        shortcut_mgr.register_defaults();
        cmd_palette.set_command_registry(&cmd_registry);
        cmd_palette.set_shortcut_manager(&shortcut_mgr);

        spectra::CommandBindings cb;
        cb.ui_ctx           = ui_ctx_ptr;
        cb.registry         = &registry;
        cb.active_figure    = &active_figure;
        cb.active_figure_id = &active_figure_id;
        cb.session          = &session;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        cb.window_mgr = window_mgr.get();
    #endif
        spectra::register_standard_commands(cb);
    }
#endif

    scheduler.reset();

    SPECTRA_LOG_INFO("window", "Full UI initialized, entering main loop");

    // ── Wire the Topics panel to IPC. ──
#ifdef SPECTRA_USE_IMGUI
    std::mutex                                         pending_topic_subs_mu;
    std::vector<spectra::ui::topics::SubscribeRequest> pending_topic_subs;
    std::atomic<bool>                                  pending_topic_list_request{true};
    uint32_t                                           next_topic_req_id = 1;

    const auto wire_topics_panel = [&](spectra::WindowUIContext& ui)
    {
        auto& panel = ui.topics_panel;
        panel.set_list_request_callback(
            [&pending_topic_list_request]()
            { pending_topic_list_request.store(true, std::memory_order_relaxed); });
        panel.set_subscribe_request_callback(
            [&pending_topic_subs_mu,
             &pending_topic_subs](const spectra::ui::topics::SubscribeRequest& req)
            {
                std::lock_guard<std::mutex> g(pending_topic_subs_mu);
                pending_topic_subs.push_back(req);
            });
    };
    if (ui_ctx_ptr)
        wire_topics_panel(*ui_ctx_ptr);
#endif

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 5: Main loop — SessionRuntime + IPC polling
    // ═══════════════════════════════════════════════════════════════════════

    auto heartbeat_interval = std::chrono::milliseconds(heartbeat_ms);
    // The first one goes at once: it tells the backend that the window opened.
    auto last_heartbeat = std::chrono::steady_clock::now() - heartbeat_interval;

    // Timeline transport sent to the app (SET_ANIM_PLAYBACK) and the IPC
    // figures whose timeline was auto-started once.
    spectra::PlaybackSendFilter playback_send_filter;
#ifdef SPECTRA_USE_IMGUI
    // Only an animated figure can have started it so far (wire_timeline_from_figure).
    spectra::TimelineAutoplay timeline_autoplay(ui_ctx_ptr
                                                && ui_ctx_ptr->timeline_editor.is_playing());
#endif

    // File > Export PNG / SVG and Copy to Clipboard queue requests on the
    // figure; this window process writes them (same path as App::step()).
    spectra::WindowPngExport png_export;

    // OS drag-and-drop: open the file in the window it was dropped on, like
    // File > Open (.spectra, CSV/TSV, ULog/MCAP).
#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
    if (window_mgr)
    {
        auto* wm = window_mgr.get();
        window_mgr->set_file_drop_handler(
            [wm](uint32_t window_id, const std::string& path)
            {
                spectra::WindowContext* target = wm->find_window(window_id);
                if (target && target->ui_ctx && target->ui_ctx->open_file_fn)
                    target->ui_ctx->open_file_fn(path);
            });
    }
#endif

    // Series the user's operations take out of axes and put into them, in
    // this process's every window (torn-off ones too), go to the backend as
    // operations (agent/window_ops.hpp).  New series get node IDs of this
    // window's.  Request ids start above the topic requests' 32-bit ids.
    spectra::agent::WindowOps window_ops;
    window_ops.set_client(ipc_window_id);
    spectra::ipc::RequestId next_ops_req_id = spectra::ipc::RequestId{1} << 32;

    // The user's undo steps as ops by node ID (agent/window_undo.hpp): every
    // window's UndoManager hands its actions to it.
    const auto window_undo = std::make_shared<spectra::agent::WindowUndo>(
        window_ops,
        spectra::agent::WindowUndo::Figures{
            [&built_figures]
            {
                std::vector<uint64_t> ids;
                for (const uint64_t id : built_figures)
                    if (id != 0)
                        ids.push_back(id);
                return ids;
            },
            built_figure,
            [&document_cache](uint64_t id) -> const spectra::ipc::FigureDocument*
            {
                const auto d = document_cache.find(id);
                return d == document_cache.end() ? nullptr : &d->second;
            }});
    // Every window's UndoManager (torn-off ones too).
    const auto for_each_undo = [&](auto&& fn)
    {
        std::unordered_set<spectra::UndoManager*> seen;
        const auto                                visit = [&](spectra::WindowUIContext* ui)
        {
            if (ui && seen.insert(&ui->undo_mgr).second)
                fn(ui->undo_mgr);
        };
        visit(ui_ctx_ptr);
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (window_mgr)
            for (auto* wctx : window_mgr->windows())
                if (wctx)
                    visit(wctx->ui_ctx.get());
#endif
    };
    const auto undo_hook = [weak = std::weak_ptr(window_undo)](spectra::UndoAction& action)
    {
        if (const auto undo = weak.lock())
            undo->pushed(action);
    };
    // A property edit (ui/commands/doc_edit.hpp) goes to the backend as ops at once.
    const auto edit_hook = [weak = std::weak_ptr(window_undo)](const spectra::DocEdit& edit,
                                                               spectra::UndoAction&    action)
    {
        const auto undo = weak.lock();
        return undo && undo->edited(edit, action);
    };
    for_each_undo(
        [&undo_hook, &edit_hook](spectra::UndoManager& mgr)
        {
            mgr.set_push_hook(undo_hook);
            mgr.set_edit_hook(edit_hook);
        });

    // ── The built figures as live replicas (agent/window_replica.hpp) ────
    // Every window's UI (torn-off ones too).
    const auto for_each_ui = [&](auto&& fn)
    {
        std::unordered_set<spectra::WindowUIContext*> seen;
        const auto                                    visit = [&](spectra::WindowUIContext* ui)
        {
            if (ui && seen.insert(ui).second)
                fn(*ui);
        };
        visit(ui_ctx_ptr);
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (window_mgr)
            for (auto* wctx : window_mgr->windows())
                if (wctx)
                    visit(wctx->ui_ctx.get());
#endif
    };
    // Undo actions with callbacks may hold pointers into a figure's axes and
    // series: those that may reach @p fig go when it loses some
    // (agent::goes_with(): all but those of other figures); steps made of ops
    // (agent/window_undo.hpp) reach none and stay.
    const auto drop_callback_steps = [&](const spectra::Figure& fig)
    {
        const auto other = [&](const void* token)
        {
            for (const spectra::FigureId rid : all_ids)
                if (const spectra::Figure* f = registry.get(rid); f && f != &fig && f == token)
                    return true;
            return false;
        };
        for_each_undo(
            [&](spectra::UndoManager& mgr)
            {
                mgr.remove_if([&](const spectra::UndoAction& a)
                              { return spectra::agent::goes_with(a, fig, other); });
            });
    };
    // Drops every window's UI pointers into @p fig's axes and series, as
    // WindowUIContext::clear_figure_caches() does but keeping the undo steps
    // (drop_callback_steps()).  Returns the windows whose input handler
    // showed @p fig: show_in() points them at it (or its new build) again.
    const auto forget_figure = [&](spectra::Figure* fig)
    {
        std::vector<spectra::WindowUIContext*> showing;
        for_each_ui(
            [&](spectra::WindowUIContext& ui)
            {
#ifdef SPECTRA_USE_IMGUI
                if (ui.data_interaction)
                    ui.data_interaction->clear_figure_cache(fig);
                for (auto& ax : fig->axes_mut())
                    if (ax)
                        ui.axis_link_mgr.remove_from_all(ax.get());
                for (auto& ab : fig->all_axes_mut())
                    if (auto* a3 = dynamic_cast<spectra::Axes3D*>(ab.get()))
                        ui.axis_link_mgr.remove_from_all_3d(a3);
                if (ui.imgui_ui)
                    ui.imgui_ui->clear_figure_cache(fig);
#endif
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                if (ui.input_handler.figure() == fig)
                    showing.push_back(&ui);
                ui.input_handler.clear_figure_cache(fig);
#endif
                (void)ui;
                (void)fig;
            });
        return showing;
    };
    const auto show_in =
        [&](const std::vector<spectra::WindowUIContext*>& uis, spectra::Figure* fig)
    {
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        for (auto* ui : uis)
        {
            ui->input_handler.set_figure(fig);
            if (!fig->axes().empty() && fig->axes()[0])
            {
                ui->input_handler.set_active_axes(fig->axes()[0].get());
                const auto& vp = fig->axes()[0]->viewport();
                ui->input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
            }
            else
                ui->input_handler.set_active_axes(nullptr);
        }
#else
        (void)uis;
        (void)fig;
#endif
    };
    // Ops took series or axes out of built figure @p fig (another window's,
    // an undo's; between frames): the undo callbacks that name them go, and
    // every window drops the bookkeeping keyed by those axes (link groups,
    // home limits).  The UI's own references resolve by instance ID and drop
    // themselves each frame (a window whose active axes went shows the
    // figure's first).  The series reached their axes' series-removed
    // callback already (the renderer).
    const auto forget_gone = [&](spectra::Figure& fig, const spectra::agent::Gone& gone)
    {
        drop_callback_steps(fig);
        // The same as an in-process undo's (WindowUIContext::forget_nodes()).
        for_each_ui([&](spectra::WindowUIContext& ui)
                    { ui.forget_nodes(fig, gone.series, gone.axes); });
    };
    const spectra::agent::StructureHooks structure_hooks{
        [&](uint64_t, spectra::Figure& fig, const spectra::agent::Gone& gone)
        { forget_gone(fig, gone); }};
    window_undo->set_hooks(structure_hooks);

    // Figures (IPC ids) to build again from the cache, one by one, at the end
    // of this pass: the backend's change did not apply to them in place.
    std::vector<uint64_t> rebuild_ids;
    // Builds figure @p id again from its cache in place of the built one,
    // under the same registry ID (its tab, dock pane and window stay); the
    // other figures are left as they are.  False when it is not built or its
    // cache does not build: the caller follows the list of figures again.
    const auto rebuild_one = [&](uint64_t id) -> bool
    {
        size_t slot = built_figures.size();
        for (size_t i = 0; i < built_figures.size() && i < all_ids.size(); ++i)
            if (id != 0 && built_figures[i] == id)
            {
                slot = i;
                break;
            }
        const auto d = document_cache.find(id);
        if (slot == built_figures.size() || slot >= all_ids.size() || d == document_cache.end())
            return false;
        const spectra::FigureId reg_id = all_ids[slot];
        spectra::Figure*        old    = registry.get(reg_id);
        if (!old)
            return false;
        auto fig = spectra::agent::build_again(id, d->second, window_ops);
        if (!fig)
            return false;
        const uint32_t sw =
            spectra::logical_extent(backend->swapchain_width(), backend->pixel_scale());
        const uint32_t sh =
            spectra::logical_extent(backend->swapchain_height(), backend->pixel_scale());
        if (sw > 0 && sh > 0)
            fig->set_size(sw, sh);
        float fps = d->second.live_fps;
        for (const auto& snap : figure_cache)
            if (snap.figure_id == id)
                fps = std::max(fps, snap.live_fps);
        if (fps > 0.0f)
        {
            fig->anim_.live_streaming = true;
            fig->anim_.fps            = fps;
        }

        // Nothing may point into the old figure once it goes.
        drop_callback_steps(*old);
        const auto       showing = forget_figure(old);
        auto             gone    = registry.replace(reg_id, std::move(fig));
        spectra::Figure* now     = registry.get(reg_id);
        for_each_ui(
            [&](spectra::WindowUIContext& ui)
            {
#ifdef SPECTRA_USE_IMGUI
                if (ui.per_window_active_figure == old)
                    ui.per_window_active_figure = now;
                if (ui.fig_mgr)
                {
                    const auto ids = ui.fig_mgr->figure_ids();
                    if (std::find(ids.begin(), ids.end(), reg_id) != ids.end())
                    {
                        // Its view state is keyed by the old axes and
                        // series: a fresh one, with the tab's title.
                        spectra::FigureState& st = ui.fig_mgr->state(reg_id);
                        spectra::FigureState  fresh(reg_id, now);
                        fresh.set_custom_title(st.custom_title());
                        fresh.set_is_modified(st.is_modified());
                        fresh.set_undo_manager(st.undo_manager());
                        st = std::move(fresh);
                    }
                }
#endif
                (void)ui;
            });
        if (frame_state.active_figure == old)
            frame_state.active_figure = now;
        if (active_figure == old)
            active_figure = now;
        show_in(showing, now);
        // Its GPU data goes: the figure's own (deferred until the frames in
        // flight are done), its axes' and series' as they are destroyed (the
        // renderer watches them).
        if (renderer_ptr)
            renderer_ptr->notify_figure_removed(gone.get());
        gone.reset();
        return true;
    };
#ifdef SPECTRA_USE_IMGUI
    {
        // The IPC id and built figure of the figure that owns @p owner.
        auto figure_of = [&built_figures, &all_ids, &registry](
                             spectra::AxesBase& owner) -> std::pair<uint64_t, spectra::Figure*>
        {
            for (size_t mi = 0; mi < built_figures.size() && mi < all_ids.size(); ++mi)
            {
                spectra::Figure* fig = registry.get(all_ids[mi]);
                if (built_figures[mi] != 0 && fig
                    && spectra::series_ops::figure_owns_axes(*fig, &owner))
                    return {built_figures[mi], fig};
            }
            return {0, nullptr};
        };
        auto removed = [figure_of, &window_ops, &document_cache](spectra::AxesBase& owner,
                                                                 spectra::Series&   series,
                                                                 bool /*moved*/)
        {
            const auto [id, fig] = figure_of(owner);
            if (!fig)
                return;
            auto d = document_cache.find(id);
            window_ops.removed(id, series, d == document_cache.end() ? nullptr : &d->second);
        };
        auto added = [figure_of, &window_ops, &document_cache](spectra::AxesBase& owner,
                                                               spectra::Series&   series,
                                                               bool               moved,
                                                               size_t             index)
        {
            const auto [id, fig] = figure_of(owner);
            if (!fig)
                return;
            auto d = document_cache.find(id);
            window_ops.added(id,
                             *fig,
                             series,
                             moved,
                             index,
                             d == document_cache.end() ? nullptr : &d->second);
        };
        auto install = [removed, added, undo_hook, edit_hook](spectra::WindowUIContext* ui)
        {
            if (ui)
            {
                ui->undo_mgr.set_push_hook(undo_hook);
                ui->undo_mgr.set_edit_hook(edit_hook);
            }
            if (ui && ui->imgui_ui)
                ui->imgui_ui->set_series_structure_hooks(removed, added);
        };
        install(ui_ctx_ptr);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (window_mgr)
        {
            for (auto* wctx : window_mgr->windows())
                if (wctx)
                    install(wctx->ui_ctx.get());
            // Windows made later (a torn-off tab): after the handler already
            // set (built-in plugins).
            window_mgr->set_window_ui_created_handler(
                [install,
                 before = window_mgr->window_ui_created_handler()](spectra::WindowContext& wctx)
                {
                    if (before)
                        before(wctx);
                    install(wctx.ui_ctx.get());
                });
        }
    #endif
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Ends the rest of an idle loop as soon as the backend sends something.
    std::optional<spectra::agent::SocketWatcher> backend_watcher;
    if (window_mgr)
        backend_watcher.emplace(conn->fd(), window_mgr->waker());
#endif

    // Everything between two frames: this window's changes out, the backend's in.
    const auto exchange_with_backend = [&]()
    {
        // An undo or redo of the last frame that changes a figure's structure
        // applies now, between frames (nothing in the UI points into it),
        // before the bridge compares the figures with the shadow.
        window_undo->apply_deferred();

        // The user's axes layout and property edits since the last pass (the
        // bridge): each built figure against what the backend has with this
        // window's changes on top.
        for (const uint64_t id : built_figures)
        {
            spectra::Figure* fig = built_figure(id);
            const auto       d   = document_cache.find(id);
            if (fig && d != document_cache.end())
                window_ops.bridge(id, *fig, d->second);
        }

        // Send the user's changes before taking the backend's.
        for (auto& req : window_ops.take())
        {
            spectra::ipc::Message m;
            m.header.type        = spectra::ipc::MessageType::REQ_APPLY_OPS;
            m.header.session_id  = session_id;
            m.header.window_id   = ipc_window_id;
            m.header.request_id  = next_ops_req_id++;
            m.payload            = spectra::ipc::encode_req_apply_ops(req);
            m.header.payload_len = static_cast<uint32_t>(m.payload.size());
            if (conn->send(m))
                window_ops.sent(m.header.request_id, req);
            else
                // Not sent: show the backend's state of the figure again.
                rebuild_ids.push_back(req.figure_id);
        }
        // An undo or redo that did not apply to its figure in place: build it
        // again, after its ops went out (the rebuild leaves them for the
        // answer to show).
        for (const uint64_t id : window_undo->take_rebuild())
            rebuild_ids.push_back(id);

        // ── Take the pending IPC messages (non-blocking) ─────────────────
        // A program that sends faster than they apply does not keep the window
        // from drawing: the rest waits for the next pass, which the watcher
        // starts at once.
        const auto take_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(8);
        for (bool first = true; first || std::chrono::steady_clock::now() < take_until;
             first      = false)
        {
            spectra::ipc::PollSocket backend{.fd = conn->fd()};
            if (spectra::ipc::poll_sockets({&backend, 1}, 0) <= 0)
                break;
            if (backend.closed)
            {
                SPECTRA_LOG_WARN("window", "Backend connection lost");
                session.request_exit();
                break;
            }

            auto msg_opt = conn->recv();
            if (!msg_opt)
            {
                SPECTRA_LOG_WARN("window", "Connection to backend lost");
                session.request_exit();
                break;
            }

            auto& msg = *msg_opt;
            switch (msg.header.type)
            {
                case spectra::ipc::MessageType::CMD_ASSIGN_FIGURES:
                {
                    auto payload = spectra::ipc::decode_cmd_assign_figures(msg.payload);
                    if (payload)
                    {
                        assigned_figures     = payload->figure_ids;
                        ipc_active_figure_id = payload->active_figure_id;
                    }
                    break;
                }
                case spectra::ipc::MessageType::CMD_CLOSE_WINDOW:
                    SPECTRA_LOG_DEBUG("window", "CMD_CLOSE_WINDOW");
                    session.request_exit();
                    break;

                case spectra::ipc::MessageType::STATE_DOCUMENT:
                case spectra::ipc::MessageType::STATE_SAMPLES:
                case spectra::ipc::MessageType::STATE_DOCUMENT_END:
                {
                    auto e = document_receiver.receive(msg);
                    if (!e)
                        break;
                    const uint64_t id     = e->document.figure_id;
                    auto           it     = document_cache.find(id);
                    const bool     cached = it != document_cache.end();
                    if (cached || e->kind == spectra::ipc::DocumentReceiver::Event::Kind::Full)
                    {
                        if (!cached)
                            it = document_cache.try_emplace(id).first;
                        spectra::Figure* live = built_figure(id);
                        if (spectra::agent::take_document(it->second,
                                                          cached,
                                                          std::move(*e),
                                                          live,
                                                          &window_ops)
                                .rebuild)
                            rebuild_ids.push_back(id);
                    }
                    // Wake the event loop to draw the change (an idle window
                    // only redraws when something marks it dirty).
                    session.redraw_tracker().mark_dirty("ipc_document");
                    break;
                }

                case spectra::ipc::MessageType::STATE_SNAPSHOT:
                {
                    auto snap = spectra::ipc::decode_state_snapshot(msg.payload);
                    if (snap)
                    {
                        figure_cache     = snap->figures;
                        current_revision = snap->revision;
                        cache_dirty      = true;

                        // A value moved here may still be on its way to the backend.
                        send_knob_changes();
                        for (auto& k : snap->knobs)
                            if (const auto old = cached_knob(k.figure_id, k.name);
                                old != knob_cache.end())
                                k.value = old->value;
                        knob_cache    = std::move(snap->knobs);
                        knobs_changed = true;

                        spectra::ipc::AckStatePayload ack;
                        ack.revision = current_revision;
                        send_ipc(*conn,
                                 spectra::ipc::MessageType::ACK_STATE,
                                 session_id,
                                 ipc_window_id,
                                 spectra::ipc::encode_ack_state(ack));
                    }
                    break;
                }

                case spectra::ipc::MessageType::STATE_DIFF:
                {
                    auto diff = spectra::ipc::decode_state_diff(msg.payload);
                    if (diff)
                    {
                        // Figures come as documents: of the ops that still
                        // reach a window, only a figure's live rate and a new
                        // knob change what it shows.
                        for (const auto& op : diff->ops)
                        {
                            if (op.type == spectra::ipc::DiffOp::Type::SET_KNOB_VALUE)
                            {
                                const bool here =
                                    op.figure_id == 0
                                    || std::any_of(figure_cache.begin(),
                                                   figure_cache.end(),
                                                   [&](const auto& f)
                                                   { return f.figure_id == op.figure_id; });
                                if (here && op.f2 < op.f3
                                    && cached_knob(op.figure_id, op.str_val) == knob_cache.end())
                                {
                                    send_knob_changes();
                                    spectra::ipc::SnapshotKnobState ks;
                                    ks.name      = op.str_val;
                                    ks.value     = static_cast<float>(op.f1);
                                    ks.min_val   = static_cast<float>(op.f2);
                                    ks.max_val   = static_cast<float>(op.f3);
                                    ks.figure_id = op.figure_id;
                                    knob_cache.push_back(std::move(ks));
                                    knobs_changed = true;
                                }
                                continue;
                            }
                            if (op.type != spectra::ipc::DiffOp::Type::SET_LIVE_FPS)
                                continue;
                            spectra::Figure* live = built_figure(op.figure_id);
                            apply_live_fps(figure_cache, document_cache, live, op);
                        }
                        current_revision = diff->new_revision;

                        // Signal the redraw tracker so the event loop wakes
                        // from glfwWaitEventsTimeout and renders the new data.
                        session.redraw_tracker().mark_dirty("ipc_state_diff");

                        spectra::ipc::AckStatePayload ack;
                        ack.revision = current_revision;
                        send_ipc(*conn,
                                 spectra::ipc::MessageType::ACK_STATE,
                                 session_id,
                                 ipc_window_id,
                                 spectra::ipc::encode_ack_state(ack));
                    }
                    break;
                }

                case spectra::ipc::MessageType::STATE_OPS:
                {
                    auto p = spectra::ipc::decode_state_ops(msg.payload);
                    if (!p)
                    {
                        SPECTRA_LOG_WARN("window", "STATE_OPS does not decode");
                        break;
                    }
                    auto                          d = document_cache.find(p->figure_id);
                    spectra::ipc::FigureDocument* cache =
                        d == document_cache.end() ? nullptr : &d->second;
                    spectra::Figure* live = built_figure(p->figure_id);
                    window_undo->received(*p, ipc_window_id);
                    // Into the built figure where it is: properties in
                    // place, under this window's unanswered edits; another
                    // window's structure ops as they are.
                    if (spectra::agent::receive_ops(window_ops,
                                                    *p,
                                                    ipc_window_id,
                                                    cache,
                                                    live,
                                                    &structure_hooks))
                        rebuild_ids.push_back(p->figure_id);
                    session.redraw_tracker().mark_dirty("ipc_ops");
                    break;
                }

                case spectra::ipc::MessageType::RESP_OK:
                    break;
                case spectra::ipc::MessageType::RESP_ERR:
                {
                    const auto     err    = spectra::ipc::decode_resp_err(msg.payload);
                    const uint32_t code   = err ? err->code : 0u;
                    const size_t   was    = window_ops.pending();
                    uint64_t       figure = 0;
                    const bool     again = window_ops.refused(msg.header.request_id, code, &figure);
                    if (window_ops.pending() != was && code != 403)
                        SPECTRA_LOG_WARN("window",
                                         "the backend refused this window's change ({}): {}",
                                         code,
                                         err ? err->message : std::string());
                    if (again)
                        rebuild_ids.push_back(figure);
                    break;
                }

#ifdef SPECTRA_USE_IMGUI
                case spectra::ipc::MessageType::RESP_TOPIC_LIST:
                {
                    auto resp = spectra::ipc::decode_resp_topic_list(msg.payload);
                    if (resp && ui_ctx_ptr)
                        ui_ctx_ptr->topics_panel.set_topics(std::move(resp->topics));
                    break;
                }
                case spectra::ipc::MessageType::EVT_TOPIC_LIST_CHANGED:
                {
                    pending_topic_list_request.store(true, std::memory_order_relaxed);
                    break;
                }
#endif

                default:
                    // Includes RESP_SUBSCRIBE_TOPIC (series arrives via STATE_DIFF).
                    break;
            }
        }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (backend_watcher)
            backend_watcher->arm();
#endif

#ifdef SPECTRA_USE_IMGUI
        // ── Drain pending Topics-panel IPC requests ──────────────────────
        if (ui_ctx_ptr)
        {
            // Keep the panel pointed at the currently active figure.  This
            // is the figure id the daemon expects in REQ_SUBSCRIBE_TOPIC.
            // Map the per-window active figure (registry id) back to the
            // IPC figure id by index into assigned_figures.
            uint64_t target_ipc_fig = ipc_active_figure_id;
            for (size_t i = 0; i < all_ids.size() && i < assigned_figures.size(); ++i)
            {
                if (all_ids[i] == frame_state.active_figure_id)
                {
                    target_ipc_fig = assigned_figures[i];
                    break;
                }
            }
            ui_ctx_ptr->topics_panel.set_target_figure_id(target_ipc_fig);

            // 1. Periodic / event-driven list refresh.
            if (pending_topic_list_request.exchange(false, std::memory_order_relaxed))
            {
                spectra::ipc::ReqListTopicsPayload p;
                spectra::ipc::Message              m;
                m.header.type        = spectra::ipc::MessageType::REQ_LIST_TOPICS;
                m.header.session_id  = session_id;
                m.header.window_id   = ipc_window_id;
                m.header.request_id  = next_topic_req_id++;
                m.payload            = spectra::ipc::encode_req_list_topics(p);
                m.header.payload_len = static_cast<uint32_t>(m.payload.size());
                conn->send(m);
            }

            // 2. Subscribe requests committed by panel UI.
            std::vector<spectra::ui::topics::SubscribeRequest> subs;
            {
                std::lock_guard<std::mutex> g(pending_topic_subs_mu);
                subs.swap(pending_topic_subs);
            }
            for (const auto& s : subs)
            {
                spectra::ipc::ReqSubscribeTopicPayload p;
                p.name         = s.topic_name;
                p.figure_id    = s.figure_id;
                p.axes_index   = s.axes_index;
                p.series_index = s.series_index;
                p.live_window  = s.live_window;

                spectra::ipc::Message m;
                m.header.type        = spectra::ipc::MessageType::REQ_SUBSCRIBE_TOPIC;
                m.header.session_id  = session_id;
                m.header.window_id   = ipc_window_id;
                m.header.request_id  = next_topic_req_id++;
                m.payload            = spectra::ipc::encode_req_subscribe_topic(p);
                m.header.payload_len = static_cast<uint32_t>(m.payload.size());
                conn->send(m);
            }
        }
#endif

        // ── Build again the figures that did not take a change ───────────
        // One by one; the others stay as they are.
        std::vector<uint64_t> not_built;
        if (!rebuild_ids.empty())
        {
            std::vector<uint64_t> done;
            for (const uint64_t id : rebuild_ids)
            {
                if (std::find(done.begin(), done.end(), id) != done.end())
                    continue;
                done.push_back(id);
                if (!rebuild_one(id))
                    not_built.push_back(id);
            }
            cache_dirty = cache_dirty || !not_built.empty();
            session.redraw_tracker().mark_dirty("ipc_figure_rebuild");
        }
        rebuild_ids.clear();

        // ── Follow the list of figures ───────────────────────────────────
        // New figures become tabs of the first window and figures that left
        // the list go.  The others stay in the window, tab and view they have.
        if (cache_dirty)
        {
            const uint32_t sw =
                spectra::logical_extent(backend->swapchain_width(), backend->pixel_scale());
            const uint32_t sh =
                spectra::logical_extent(backend->swapchain_height(), backend->pixel_scale());
#ifdef SPECTRA_USE_IMGUI
            const auto has_tab = [](const spectra::FigureManager& m, spectra::FigureId id)
            {
                const auto& tabs = m.figure_ids();
                return std::find(tabs.begin(), tabs.end(), id) != tabs.end();
            };
#endif

            const auto change = spectra::agent::follow_list(
                registry,
                figure_cache,
                not_built,
                [&](const spectra::ipc::SnapshotFigureState& snap)
                { return build_listed(snap, document_cache, &window_ops, sw, sh); },
                all_ids,
                built_figures);

            for (const spectra::FigureId id : change.gone)
            {
                spectra::Figure* fig = registry.get(id);
                if (!fig)
                    continue;
                drop_callback_steps(*fig);
                (void)forget_figure(fig);
                if (frame_state.active_figure == fig)
                {
                    frame_state.active_figure    = nullptr;
                    frame_state.active_figure_id = spectra::INVALID_FIGURE_ID;
                }
                if (active_figure == fig)
                    active_figure = nullptr;
                for_each_ui(
                    [&](spectra::WindowUIContext& ui)
                    {
#ifdef SPECTRA_USE_IMGUI
                        if (ui.per_window_active_figure == fig)
                            ui.per_window_active_figure = nullptr;
                        if (!ui.fig_mgr || !has_tab(*ui.fig_mgr, id))
                            return;
                        if (auto& dock = ui.dock_system; dock.is_split())
                            if (auto* pane = dock.split_view().pane_for_figure(id))
                            {
                                if (pane->figure_count() <= 1)
                                    dock.close_split(id);
                                else
                                    pane->remove_figure(id);
                            }
                        ui.fig_mgr->remove_figure(id);
#endif
                        (void)ui;
                    });
                if (renderer_ptr)
                    renderer_ptr->notify_figure_removed(fig);
                registry.unregister_figure(id);
            }

            if (!all_ids.empty())
            {
                spectra::FigureId target_id = all_ids[0];
                for (size_t i = 0; i < all_ids.size() && i < figure_cache.size(); ++i)
                    if (ipc_active_figure_id != 0
                        && figure_cache[i].figure_id == ipc_active_figure_id)
                        target_id = all_ids[i];
#ifdef SPECTRA_USE_IMGUI
                if (ui_ctx_ptr && ui_ctx_ptr->fig_mgr)
                {
                    auto* fm = ui_ctx_ptr->fig_mgr;
                    for (size_t i = 0; i < all_ids.size() && i < figure_cache.size(); ++i)
                    {
                        const std::string& title = figure_cache[i].title;
                        if (std::find(change.added.begin(), change.added.end(), all_ids[i])
                            != change.added.end())
                        {
                            spectra::FigureState st;
                            if (!title.empty())
                                st.set_custom_title(title);
                            fm->add_figure(all_ids[i], std::move(st));
                        }
                        else if (!title.empty())
                            for_each_ui(
                                [&](spectra::WindowUIContext& ui)
                                {
                                    if (ui.fig_mgr && has_tab(*ui.fig_mgr, all_ids[i]))
                                        ui.fig_mgr->set_title(all_ids[i], title);
                                });
                    }
                    // A figure of another window is not this one's to show, and
                    // one that goes does not change the tab the user looks at.
                    const bool only_gone = change.added.empty() && !change.gone.empty();
                    if (!has_tab(*fm, target_id) || (only_gone && has_tab(*fm, fm->active_index())))
                        target_id = fm->active_index();
                    fm->switch_to(target_id);
                }
#endif
                frame_state.active_figure_id = target_id;
                frame_state.active_figure    = registry.get(target_id);
                active_figure                = frame_state.active_figure;

#ifdef SPECTRA_USE_IMGUI
                if (ui_ctx_ptr && frame_state.active_figure)
                    show_in({ui_ctx_ptr}, frame_state.active_figure);
#endif
            }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            if (window_mgr)
            {
                std::vector<spectra::WindowContext*> emptied;
                bool                                 others = false;
                for (auto* wctx : window_mgr->windows())
                {
                    if (!wctx || wctx->should_close || wctx->is_preview
                        || wctx->panel_draw_callback)
                        continue;
                    auto&      shown = wctx->assigned_figures;
                    const bool had   = !shown.empty();
                    for (const spectra::FigureId id : change.gone)
                        std::erase(shown, id);
                    if (wctx->ui_ctx.get() == ui_ctx_ptr)
                    {
                        shown.insert(shown.end(), change.added.begin(), change.added.end());
                        wctx->active_figure_id = frame_state.active_figure_id;
                    }
                    else if (!registry.get(wctx->active_figure_id) && !shown.empty())
                        wctx->active_figure_id = shown.front();
                    others = others || !shown.empty();
                    if (had && shown.empty())
                        emptied.push_back(wctx);
                }
                // A window whose last figure is gone closes while others show one.
                if (others)
                    for (auto* wctx : emptied)
                        window_mgr->retire_window(*wctx);
            }
#endif
            cache_dirty = false;
            session.redraw_tracker().mark_dirty("ipc_cache_rebuild");
        }

        // ── Flush knob changes back to app via IPC ─────────────────────
        send_knob_changes();
        if (knobs_changed && ui_ctx_ptr)
        {
            knobs_changed = false;
            fill_knobs(ui_ctx_ptr->knob_manager);
            session.redraw_tracker().mark_dirty("ipc_knobs");
        }

#ifdef SPECTRA_USE_IMGUI
        // ── Flush timeline transport to the app (animation clock) ────────
        // The animated figure's on_frame runs in the app process; the
        // timeline here is its clock (see ui/app/remote_playback_clock.hpp).
        if (ui_ctx_ptr)
        {
            uint64_t ipc_fig = 0;
            for (size_t i = 0; i < all_ids.size() && i < assigned_figures.size(); ++i)
            {
                if (all_ids[i] == frame_state.active_figure_id)
                {
                    ipc_fig = assigned_figures[i];
                    break;
                }
            }
            auto&      tl        = ui_ctx_ptr->timeline_editor;
            const auto transport = [&tl]
            {
                switch (tl.playback_state())
                {
                    case spectra::PlaybackState::Playing:
                    case spectra::PlaybackState::Recording:
                        return spectra::RemotePlaybackState::Playing;
                    case spectra::PlaybackState::Paused:
                        return spectra::RemotePlaybackState::Paused;
                    default:
                        return spectra::RemotePlaybackState::Stopped;
                }
            };
            const auto animated = [&built_figure](uint64_t id)
            {
                const spectra::Figure* f = built_figure(id);
                return f && f->has_animation();
            };
            // An animated figure starts playing, as in-process (the timeline
            // was wired before the snapshot named the figure animated).
            switch (timeline_autoplay.update(ipc_fig, transport(), animated))
            {
                case spectra::TimelineAutoplay::Action::Play:
                    tl.play();
                    break;
                case spectra::TimelineAutoplay::Action::Stop:
                    tl.stop();
                    break;
                case spectra::TimelineAutoplay::Action::None:
                    break;
            }
            const spectra::RemotePlaybackState st = transport();
            const double                       now_s =
                std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            if (animated(ipc_fig)
                && playback_send_filter.should_send(ipc_fig, st, tl.playhead(), now_s))
            {
                spectra::ipc::StateDiffPayload diff;
                spectra::ipc::DiffOp           op;
                op.type         = spectra::ipc::DiffOp::Type::SET_ANIM_PLAYBACK;
                op.figure_id    = ipc_fig;
                op.series_index = static_cast<uint32_t>(st);
                op.f1           = tl.playhead();
                diff.ops.push_back(std::move(op));
                send_ipc(*conn,
                         spectra::ipc::MessageType::STATE_DIFF,
                         session_id,
                         ipc_window_id,
                         spectra::ipc::encode_state_diff(diff));
            }
        }
#endif

        // ── Send heartbeat ───────────────────────────────────────────────
        auto now = std::chrono::steady_clock::now();
        if (now - last_heartbeat >= heartbeat_interval)
        {
            if (!send_ipc(*conn,
                          spectra::ipc::MessageType::EVT_HEARTBEAT,
                          session_id,
                          ipc_window_id))
            {
                SPECTRA_LOG_WARN("window", "Lost connection to backend");
                session.request_exit();
                return;
            }
            last_heartbeat = now;
        }

        // Figures changed by the backend (Python / IPC) are the program's
        // doing, not unsaved edits of the user.
#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
        if (window_mgr)
        {
            for (auto* w : window_mgr->windows())
            {
                if (w && w->ui_ctx)
                    w->ui_ctx->document.absorb_external_changes();
            }
        }
#endif
    };

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // While the user drags the window on Windows, the loop below stands still:
    // the frames drawn meanwhile show the program's new data too.
    if (window_mgr)
        window_mgr->set_interactive_frame_handler(
            [&]()
            {
                exchange_with_backend();
                session.pump_interactive_frame(scheduler, cmd_queue, window_mgr.get(), frame_state);
            });
#endif

    while (!session.should_exit() && g_running.load(std::memory_order_relaxed))
    {
        exchange_with_backend();
        if (session.should_exit())
            break;

#ifdef SPECTRA_AGENT_BUILTIN_PLUGINS
        if (agent_plugins && agent_plugins->apply_switches(*backend, settings_store))
            session.redraw_tracker().mark_dirty("native plugin switched");
#endif

        // ── Standard session tick (same as inproc) ───────────────────────
        // A PNG capture with its own theme draws the captured frame with it;
        // every capture suspends the colour vision deficiency preview.
        std::optional<spectra::ui::ScopedExportTheme> capture_theme;
        if (png_export.awaiting_capture()
            && spectra::ui::ScopedExportTheme::needed_for(&theme_mgr, png_export.theme()))
        {
            capture_theme.emplace(&theme_mgr, png_export.theme());
            session.redraw_tracker().mark_dirty("themed export");
        }
        session.tick(scheduler,
                     cmd_queue,
                     false,
                     ui_ctx_ptr,
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                     window_mgr.get(),
#endif
                     frame_state);
        active_figure = frame_state.active_figure;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // The tick may have closed the window ui_ctx_ptr belonged to: another
        // one takes over its knobs and Topics panel.
        if (window_mgr)
        {
            spectra::WindowUIContext* first = window_mgr->first_ui_context();
            if (first && first != ui_ctx_ptr)
            {
                fill_knobs(first->knob_manager);
    #ifdef SPECTRA_USE_IMGUI
                wire_topics_panel(*first);
                pending_topic_list_request.store(true, std::memory_order_relaxed);
    #endif
            }
            ui_ctx_ptr = first;
        }
#endif
        if (capture_theme)
        {
            capture_theme.reset();
            session.redraw_tracker().mark_dirty("themed export done");
        }

        // ── Exports requested from this window's UI ──────────────────────
        {
            spectra::WindowManager* export_wm = nullptr;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            export_wm = window_mgr.get();
#endif
            if (spectra::service_window_exports(
                    png_export,
                    registry,
                    active_figure ? frame_state.active_figure_id : spectra::INVALID_FIGURE_ID,
                    backend.get(),
                    export_wm,
                    &theme_mgr))
                session.redraw_tracker().mark_dirty("png export");
        }

        // ── Figures the user closed here (a tab, one window of several) ──
        for (size_t i = std::min(all_ids.size(), built_figures.size()); i-- > 0;)
        {
            const uint64_t id = built_figures[i];
            if (id == 0 || registry.get(all_ids[i]))
                continue;
            all_ids.erase(all_ids.begin() + static_cast<std::ptrdiff_t>(i));
            built_figures.erase(built_figures.begin() + static_cast<std::ptrdiff_t>(i));
            std::erase(assigned_figures, id);
            std::erase_if(figure_cache, [id](const auto& f) { return f.figure_id == id; });
            send_knob_changes();
            std::erase_if(knob_cache, [id](const auto& k) { return k.figure_id == id; });
            knobs_changed = true;
            document_cache.erase(id);
            send_ipc(*conn,
                     spectra::ipc::MessageType::REQ_CLOSE_FIGURE,
                     session_id,
                     ipc_window_id,
                     spectra::ipc::encode_req_close_figure({id}));
        }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // Auto-exit when the last window has been closed by the user.
        // Without this, closing the window via the X button leaves the agent
        // process alive (with no windows), the daemon never sees a disconnect,
        // and Python clients waiting on EVT_WINDOW_CLOSED hang forever.
        if (window_mgr && window_mgr->windows().empty())
        {
            SPECTRA_LOG_INFO("window", "All windows closed — exiting");
            session.request_exit();
        }
#endif
    }

    // ═══════════════════════════════════════════════════════════════════════
    // Phase 6: Clean shutdown
    // ═══════════════════════════════════════════════════════════════════════

    SPECTRA_LOG_INFO("window", "Shutting down");

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr)
    {
        window_mgr->set_interactive_frame_handler({});
        if (!g_running.load(std::memory_order_relaxed))
            window_mgr->flush_autosaves();   // ended by a signal, nobody was asked
        window_mgr->hide_all();              // images still being rendered are waited for
    }
    backend_watcher.reset();
#endif
    png_export.finish_offscreen(registry);

    // Notify backend
    send_ipc(*conn, spectra::ipc::MessageType::EVT_WINDOW, session_id, ipc_window_id);

#ifdef SPECTRA_AGENT_BUILTIN_PLUGINS
    // Plugins leave every window before the windows go.
    if (agent_plugins)
    {
        if (window_mgr)
        {
            window_mgr->set_window_ui_created_handler({});
            window_mgr->set_window_ui_destroying_handler({});
        }
        agent_plugins->loader->shutdown();
        agent_plugins.reset();
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr)
    {
    #ifdef SPECTRA_USE_GLFW
        if (glfw)
            glfw->release_window();
    #elif defined(SPECTRA_USE_SDL3)
        if (sdl3)
            sdl3->release_window();
    #endif
        window_mgr->shutdown();
        window_mgr.reset();
    }
#endif

    if (backend)
        backend->wait_idle();

    renderer_ptr.reset();
    if (backend)
    {
        backend->shutdown();
        backend.reset();
    }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Windowing adapter destructor handles cleanup
#endif

    conn->close();

    SPECTRA_LOG_INFO("window", "Agent stopped");
    return 0;
}
