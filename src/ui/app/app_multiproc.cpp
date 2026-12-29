// app_multiproc.cpp — Multi-process run implementation.
//
// Auto-spawns spectra-backend (found next to own binary), connects via IPC,
// pushes all figures, and waits for the agent windows to close.
// Single-terminal UX: just call app.run() — no manual backend startup needed.
//
// Always compiled; selected at runtime via AppConfig::socket_path or SPECTRA_SOCKET env var.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <spectra/app.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/window_defaults.hpp>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "anim/frame_scheduler.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"
#include "platform/win32_process.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "ui/app/remote_playback_clock.hpp"
#include "ui/app/window_png_export.hpp"
#include "ui/overlay/knob_manager.hpp"
#include "ui/theme/svg_style.hpp"

#ifdef _WIN32
    #include <process.h>
    #ifdef __MINGW32__
        #include <sys/types.h>
    #elif defined(_MSC_VER)
using pid_t = int;
    #endif
    #define getpid _getpid
#else
    #include <csignal>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
    #endif
#endif

namespace spectra
{
#ifndef _WIN32
// ─── Find own binary directory ───────────────────────────────────────────────
static std::string self_dir()
{
    #if defined(__linux__)
    char    buf[4096] = {};
    ssize_t n         = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0)
    {
        std::string path(buf, static_cast<size_t>(n));
        auto        slash = path.rfind('/');
        if (slash != std::string::npos)
            return path.substr(0, slash + 1);
    }
    #elif defined(__APPLE__)
    char     buf[4096] = {};
    uint32_t size      = sizeof(buf);
    if (::_NSGetExecutablePath(buf, &size) == 0)
    {
        std::string path(buf);
        auto        slash = path.rfind('/');
        if (slash != std::string::npos)
            return path.substr(0, slash + 1);
    }
    #endif
    return "";
}
#endif

// ─── The spectra-backend this app started, if any ────────────────────────────
struct SpawnedBackend
{
#ifdef _WIN32
    platform::ChildProcess process;

    // Looks next to this program, one directory up (the program is in
    // build/examples/, the backend in build/), then along PATH.
    bool start(const std::string& sock_path)
    {
        const std::filesystem::path dir     = platform::program_directory();
        std::filesystem::path       program = dir / "spectra-backend.exe";
        std::error_code             ec;
        if (!std::filesystem::exists(program, ec))
            program = dir.parent_path() / "spectra-backend.exe";
        if (!std::filesystem::exists(program, ec))
            program = platform::find_on_path(L"spectra-backend.exe");
        if (program.empty())
            return false;
        const std::string args[] = {"--socket", sock_path, "--idle-exit"};
        process                  = platform::start_program(program, args);
        return static_cast<bool>(process);
    }

    bool started() const { return static_cast<bool>(process); }
    bool running() const { return process && !platform::has_ended(process); }

    void end()
    {
        if (process)
            platform::end_program(process);
        process = {};
    }
#else
    pid_t pid = -1;   // -1 also once it ended

    SpawnedBackend()                                 = default;
    SpawnedBackend(const SpawnedBackend&)            = delete;
    SpawnedBackend& operator=(const SpawnedBackend&) = delete;

    // Reaps it, so it does not stay a zombie.
    ~SpawnedBackend()
    {
        // Wait briefly for clean shutdown.
        for (int i = 0; i < 20 && running(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    bool start(const std::string& sock_path)
    {
        std::string dir         = self_dir();
        std::string backend_bin = dir + "spectra-backend";
        if (::access(backend_bin.c_str(), X_OK) != 0)
        {
            // Try one directory up (e.g. binary is in build/examples/, backend in build/)
            if (dir.size() > 1)
            {
                auto parent_slash = dir.rfind('/', dir.size() - 2);
                if (parent_slash != std::string::npos)
                {
                    std::string parent    = dir.substr(0, parent_slash + 1);
                    std::string candidate = parent + "spectra-backend";
                    if (::access(candidate.c_str(), X_OK) == 0)
                        backend_bin = candidate;
                }
            }
            if (::access(backend_bin.c_str(), X_OK) != 0)
                backend_bin = "spectra-backend";   // fall back to PATH
        }

        pid = ::fork();
        if (pid == 0)
        {
            // Child: exec the backend
            ::execlp(backend_bin.c_str(),
                     backend_bin.c_str(),
                     "--socket",
                     sock_path.c_str(),
                     "--idle-exit",
                     nullptr);
            ::_exit(127);
        }
        return pid > 0;
    }

    bool started() const { return pid > 0; }

    bool running()
    {
        int status = 0;
        if (pid > 0 && ::waitpid(pid, &status, WNOHANG) != 0)
            pid = -1;
        return pid > 0;
    }

    void end()
    {
        if (pid <= 0)
            return;
        int status = 0;
        ::kill(pid, SIGTERM);
        ::waitpid(pid, &status, 0);
        pid = -1;
    }
#endif
};

// ─── Send an IPC message helper ─────────────────────────────────────────────
static bool send_msg(ipc::Connection&     conn,
                     ipc::MessageType     type,
                     ipc::SessionId       session_id,
                     ipc::WindowId        window_id,
                     std::vector<uint8_t> payload = {})
{
    ipc::Message msg;
    msg.header.type        = type;
    msg.header.session_id  = session_id;
    msg.header.window_id   = window_id;
    msg.payload            = std::move(payload);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

void App::run_multiproc()
{
    if (registry_.count() == 0)
    {
        SPECTRA_LOG_WARN("app", "No figures to display");
        return;
    }

    // ── Headless mode: render + export locally (no daemon needed) ─────────
    if (config_.headless)
    {
        if (!backend_ || !renderer_)
        {
            SPECTRA_LOG_ERROR("app", "Cannot run headless: backend or renderer not initialized");
            return;
        }

        // One pass per figure, plus one for each further queued save request.
        std::vector<FigureId> export_passes;
        for (auto id : registry_.all_ids())
        {
            const Figure* fig = registry_.get(id);
            export_passes.insert(export_passes.end(),
                                 1 + (fig ? fig->queued_exports_.size() : 0),
                                 id);
        }
        for (size_t pass = 0; pass < export_passes.size(); ++pass)
        {
            const FigureId id  = export_passes[pass];
            Figure*        fig = registry_.get(id);
            if (!fig)
                continue;
            if (pass > 0 && export_passes[pass - 1] == id && !fig->advance_export_queue())
                continue;
            fig->compute_layout();

            uint32_t export_w =
                fig->export_req_.png_width > 0 ? fig->export_req_.png_width : fig->width();
            uint32_t export_h =
                fig->export_req_.png_height > 0 ? fig->export_req_.png_height : fig->height();

            const bool has_picture = backend_->create_offscreen_framebuffer(export_w, export_h);
            static_cast<VulkanBackend*>(backend_.get())->ensure_pipelines();

            // Per-export themes (ExportOptions::theme): the PNG render and the
            // SVG each use their own, restored right after.
            std::optional<ui::ScopedExportTheme> png_theme;
            png_theme.emplace(theme_mgr_.get(), fig->export_req_.png_theme);

            // A larger-than-figure export keeps the figure's layout and draws it
            // scaled up (HiDPI), so lines, markers and text keep their size.
            ExportViewport ev =
                compute_export_viewport(fig->width(), fig->height(), export_w, export_h);
            backend_->set_pixel_scale(ev.pixel_scale);
            if (backend_->pixel_scale() != ev.pixel_scale)   // backend cannot scale
                ev = {export_w, export_h, 1.0f};
            uint32_t orig_w     = fig->config_.width;
            uint32_t orig_h     = fig->config_.height;
            fig->config_.width  = ev.layout_width;
            fig->config_.height = ev.layout_height;
            fig->compute_layout();

            const bool transparent = fig->export_req_.png_transparent;
            renderer_->set_transparent_background(transparent);
            if (has_picture && backend_->begin_frame())
            {
                renderer_->render_figure(*fig);
                backend_->end_frame();
            }
            renderer_->set_transparent_background(false);
            backend_->set_pixel_scale(1.0f);

            fig->config_.width  = orig_w;
            fig->config_.height = orig_h;
            fig->compute_layout();
            png_theme.reset();

            // Device lost is unrecoverable: the framebuffer holds no valid
            // image and every further frame would fail, so stop exporting.
            if (backend_->is_device_lost())
            {
                SPECTRA_LOG_CRITICAL("app", "GPU device lost during headless export, aborting");
                break;
            }

            if (!fig->export_req_.png_path.empty() && !has_picture)
            {
                SPECTRA_LOG_ERROR("app",
                                  "Cannot write {}: no picture of {} x {} px",
                                  fig->export_req_.png_path,
                                  export_w,
                                  export_h);
            }
            else if (!fig->export_req_.png_path.empty())
            {
                std::vector<uint8_t> pixels(static_cast<size_t>(export_w) * export_h * 4);
                if (backend_->readback_framebuffer(pixels.data(), export_w, export_h))
                {
                    if (transparent)
                        unpremultiply_rgba(pixels.data(), static_cast<size_t>(export_w) * export_h);
                    if (!ImageExporter::write_png(fig->export_req_.png_path,
                                                  pixels.data(),
                                                  export_w,
                                                  export_h,
                                                  fig->export_req_.png_dpi))
                        SPECTRA_LOG_ERROR("app",
                                          "Failed to write PNG: {}",
                                          fig->export_req_.png_path);
                }
                else
                {
                    SPECTRA_LOG_ERROR("app", "Failed to readback framebuffer");
                }
            }

            if (!fig->export_req_.svg_path.empty())
            {
                ui::ScopedExportTheme svg_theme(theme_mgr_.get(), fig->export_req_.svg_theme);
                if (theme_mgr_)
                {
                    const ui::ThemeColors surface = theme_mgr_->plot_surface_colors(fig->style());
                    ui::resolve_auto_series_colors(
                        *fig,
                        theme_mgr_->plot_surface_data_palette(fig->style()),
                        ui::is_light_plot_background(surface),
                        ui::effective_figure_background(fig->style(), surface));
                }
                SvgStyle svg_style =
                    theme_mgr_
                        ? ui::svg_style_from_theme(theme_mgr_->plot_surface_colors(fig->style()))
                        : SvgStyle{};
                svg_style.transparent_background = fig->export_req_.svg_transparent;
                svg_style.vectors_only           = fig->export_req_.svg_vectors_only;
                svg_style.embed_font             = fig->export_req_.svg_embed_font;
                if (!SvgExporter::write_svg(fig->export_req_.svg_path, *fig, svg_style))
                    SPECTRA_LOG_ERROR("app", "Failed to write SVG: {}", fig->export_req_.svg_path);
            }

            if (!fig->export_req_.pdf_path.empty())
                write_pending_pdf(*fig, theme_mgr_.get());
            write_pending_html(*fig, theme_mgr_.get());
        }

        if (backend_)
            backend_->wait_idle();
        return;
    }

    // Use an explicit socket when requested so external publishers can rendezvous
    // with this backend. Otherwise use a per-process unique socket.
    std::string sock = config_.socket_path;
    if (sock.empty())
    {
        if (const char* env = std::getenv("SPECTRA_SOCKET"); env && *env)
            sock = env;
    }
    if (sock.empty())
        sock = ipc::default_socket_path();   // $XDG_RUNTIME_DIR or temp dir

    if (const size_t max_len = ipc::max_socket_path_length(); max_len > 0 && sock.size() > max_len)
    {
        SPECTRA_LOG_ERROR("app",
                          "IPC socket path is too long ({} bytes, platform max {}): {} — "
                          "use a shorter AppConfig::socket_path / SPECTRA_SOCKET or "
                          "XDG_RUNTIME_DIR",
                          sock.size(),
                          max_len,
                          sock);
        return;
    }

    std::unique_ptr<ipc::Connection> conn;
    SpawnedBackend                   backend;

    // First try connecting to an already-running daemon at `sock` (e.g. a shared
    // broker started via SPECTRA_SOCKET). Only spawn a private backend if none is
    // listening there yet.
    conn = ipc::Client::connect(sock);
    if (!conn || !conn->is_open())
    {
        if (!backend.start(sock))
        {
            SPECTRA_LOG_ERROR("app", "Failed to spawn spectra-backend");
            return;
        }

        // The backend needs a moment to start: longer the first time, when a
        // virus scanner reads it.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            conn = ipc::Client::connect(sock);
        } while ((!conn || !conn->is_open()) && backend.running()
                 && std::chrono::steady_clock::now() < deadline);

        if (!conn || !conn->is_open())
        {
            SPECTRA_LOG_ERROR(
                "app",
                "spectra-backend {}",
                backend.running() ? "did not answer in time" : "ended while starting");
            backend.end();
            return;
        }
    }

    // Send HELLO
    ipc::HelloPayload hello;
    hello.agent_build = "spectra-app/0.1.0";
    send_msg(*conn, ipc::MessageType::HELLO, 0, 0, ipc::encode_hello(hello));

    // Wait for WELCOME
    ipc::SessionId session_id = 0;
    ipc::WindowId  window_id  = 0;
    {
        auto welcome_msg = conn->recv();
        if (!welcome_msg || welcome_msg->header.type != ipc::MessageType::WELCOME)
        {
            SPECTRA_LOG_ERROR("app", "No WELCOME: {}", ipc::handshake_failure(welcome_msg));
            return;
        }
        auto wp = ipc::decode_welcome(welcome_msg->payload);
        if (!wp)
        {
            SPECTRA_LOG_ERROR("app", "Failed to decode WELCOME");
            return;
        }
        session_id = wp->session_id;
        window_id  = wp->window_id;
    }

    // Drain any initial messages (CMD_ASSIGN_FIGURES, STATE_SNAPSHOT for default figure)
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < deadline)
        {
            ipc::PollSocket socket{.fd = conn->fd()};
            if (ipc::poll_sockets({&socket, 1}, 50) <= 0)
                break;
            auto msg_opt = conn->recv();
            if (!msg_opt)
                break;
        }
    }

    // Push all figures, then list them in a STATE_SNAPSHOT.  The window group
    // lets the daemon put sibling figures in one window.
    ipc::StateSnapshotPayload snap;
    snap.revision   = 1;
    snap.session_id = session_id;

    auto window_groups = compute_window_groups();

    // Map registry FigureId → IPC figure_id (starting at 100)
    std::unordered_map<FigureId, uint64_t> reg_to_ipc;
    uint64_t                               fig_counter = 100;
    for (auto id : registry_.all_ids())
        reg_to_ipc[id] = fig_counter++;

    // 1-based window group of each figure (0: none).
    std::unordered_map<FigureId, uint32_t> group_of;
    for (uint32_t gi = 0; gi < window_groups.size(); ++gi)
        for (auto reg_id : window_groups[gi])
            group_of[reg_id] = gi + 1;

    // Each figure goes as its document state, with its samples; the snapshot
    // lists the figures (title, window group, live rate) and the knobs.
    // sent_docs keeps the document the windows have, without the samples.
    std::unordered_map<FigureId, ipc::FigureDocument> sent_docs;
    std::unordered_map<uint64_t, ipc::SentSamples>    sent_samples;   // by Series::instance_id()
    const auto                                        all_sent = [&](const Figure& fig)
    {
        for (const Series* s : doc::document_series(fig))
        {
            sent_samples[s->instance_id()] = ipc::SentSamples(*s);
            const_cast<Series*>(s)->clear_dirty();
        }
    };
    auto send_document = [&](const ipc::FigureDocument& d)
    {
        for (const auto& m : ipc::document_messages(d, session_id, window_id, 1))
            if (!conn->send(m))
                return false;
        return true;
    };

    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;
        fig->compute_layout();
        ipc::SnapshotFigureState entry;
        entry.figure_id    = reg_to_ipc[id];
        entry.title        = fig->tab_title();
        entry.window_group = group_of[id];
        if (entry.title.empty())   // tab_title() wins over "Figure N"
            entry.title = default_figure_title(reg_to_ipc[id] - 99);
        // Mark animated figures so the window's timeline treats them as
        // animated (auto-play, open-ended duration) and sends its transport
        // back as SET_ANIM_PLAYBACK.
        if (fig->anim_.on_frame)
            entry.live_fps = fig->anim_fps() > 0.0f ? fig->anim_fps() : 60.0f;
        if (auto d = ipc::capture_figure_document(*fig, entry.figure_id))
        {
            d->window_group = entry.window_group;
            d->live_fps     = entry.live_fps;
            send_document(*d);
            all_sent(*fig);
            d->samples.clear();
            sent_docs[id] = std::move(*d);
        }
        else
            SPECTRA_LOG_ERROR("app",
                              "Figure '{}' has a series with more samples than a message "
                              "holds: its window opens empty",
                              entry.title);
        // The document carries the current data: only later edits go.
        for (const Series* s : doc::document_series(*fig))
            const_cast<Series*>(s)->clear_dirty();
        snap.figures.push_back(std::move(entry));
    }

    // Serialize knobs into the snapshot so the agent window can display them
    if (knob_manager_ && !knob_manager_->empty())
    {
        for (const auto& k : knob_manager_->knobs())
        {
            ipc::SnapshotKnobState ks;
            ks.name    = k.name;
            ks.type    = static_cast<uint8_t>(k.type);
            ks.value   = k.value;
            ks.min_val = k.min_val;
            ks.max_val = k.max_val;
            ks.step    = k.step;
            ks.choices = k.choices;
            snap.knobs.push_back(std::move(ks));
        }
    }

    send_msg(*conn,
             ipc::MessageType::STATE_SNAPSHOT,
             session_id,
             window_id,
             ipc::encode_state_snapshot(snap));

    // The daemon spawns one agent per figure automatically when it
    // receives the STATE_SNAPSHOT.  No need to send REQ_CREATE_WINDOW.

    bool  has_any_animation = false;
    float max_fps           = 60.0f;
    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (fig && fig->has_animation())
        {
            has_any_animation = true;
            if (fig->anim_fps() > max_fps)
                max_fps = fig->anim_fps();
        }
    }

    // Per-figure animation clocks driven by the window's timeline
    // (SET_ANIM_PLAYBACK).
    std::unordered_map<uint64_t, FigureId> ipc_to_reg;
    for (const auto& [reg_id, ipc_id] : reg_to_ipc)
        ipc_to_reg[ipc_id] = reg_id;
    auto mono_seconds = []()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    PlaybackClocks playback_clocks(mono_seconds());
    for (auto id : registry_.all_ids())
    {
        const Figure* fig   = registry_.get(id);
        const auto    group = group_of[id];
        // A window opens with the first figure of its group in front.
        const Figure* front = group ? registry_.get(window_groups[group - 1].front()) : fig;
        playback_clocks.add(id,
                            group,
                            front && !front->has_animation(),
                            !fig || fig->anim_duration() <= 0.0f);
    }
    auto apply_app_diff = [&](const ipc::StateDiffPayload& diff)
    {
        for (const auto& op : diff.ops)
        {
            if (op.type == ipc::DiffOp::Type::SET_KNOB_VALUE && knob_manager_)
            {
                knob_manager_->set_value(op.str_val, op.f1);
            }
            else if (op.type == ipc::DiffOp::Type::SET_ANIM_PLAYBACK)
            {
                auto it = ipc_to_reg.find(op.figure_id);
                if (it != ipc_to_reg.end() && op.series_index <= 2)
                {
                    playback_clocks.apply(it->second,
                                          static_cast<RemotePlaybackState>(op.series_index),
                                          op.f1,
                                          mono_seconds());
                    SPECTRA_LOG_DEBUG("app",
                                      "Timeline sync: figure " + std::to_string(op.figure_id)
                                          + " state " + std::to_string(op.series_index)
                                          + " playhead " + std::to_string(op.f1));
                }
            }
        }
    };

    // Sends what changed in a document figure since the last call: its
    // properties (or, after a structure change, the whole figure again) and
    // the samples of the series whose data changed.
    auto sync_document = [&](Figure& fig, ipc::FigureDocument& sent)
    {
        auto now = ipc::encode_figure_doc(fig);
        if (now != sent.doc)
        {
            const auto prev = doc::decode<doc::fb::FigureDocT>(sent.doc);
            const auto next = doc::decode<doc::fb::FigureDocT>(now);
            if (!prev || !next || !doc::same_structure(*prev, *next))
            {
                if (auto full = ipc::capture_figure_document(fig, sent.figure_id))
                {
                    full->window_group = sent.window_group;
                    full->live_fps     = sent.live_fps;
                    send_document(*full);
                    all_sent(fig);
                    sent.doc = std::move(full->doc);
                    return;
                }
            }
            sent.doc = std::move(now);
            conn->send(ipc::properties_message(sent, session_id, window_id, 0));
        }
        uint32_t index = 0;
        for (const Series* s : doc::document_series(fig))
        {
            if (s->is_dirty())
            {
                for (auto& block : ipc::changed_samples(*s, index, sent_samples[s->instance_id()]))
                    conn->send(ipc::samples_message(sent.figure_id,
                                                    std::move(block),
                                                    session_id,
                                                    window_id));
                const_cast<Series*>(s)->clear_dirty();
            }
            ++index;
        }
    };

    std::unique_ptr<FrameScheduler> scheduler;
    if (has_any_animation)
    {
        scheduler = std::make_unique<FrameScheduler>(max_fps);
    }

    // Wait until all agent windows are closed (backend sends CMD_CLOSE_WINDOW or drops connection)
    auto                  last_heartbeat     = std::chrono::steady_clock::now();
    static constexpr auto HEARTBEAT_INTERVAL = std::chrono::milliseconds(5000);
    while (true)
    {
        if (s_exit_requested_.load(std::memory_order_relaxed))
        {
            SPECTRA_LOG_INFO("app", "Exit requested (signal) — shutting down");
            break;
        }

        if (scheduler)
            scheduler->begin_frame();

        // Without an animation: how soon data from another thread shows.
        int  timeout_ms     = scheduler ? 0 : 33;
        bool exit_requested = false;

        while (true)
        {
            ipc::PollSocket backend{.fd = conn->fd()};
            const int       pr = ipc::poll_sockets({&backend, 1}, timeout_ms);
            if (pr == 0)
                break;   // timeout
            if (pr < 0 || backend.closed)
            {
                exit_requested = true;
                break;
            }

            auto msg = conn->recv();
            if (!msg || msg->header.type == ipc::MessageType::CMD_CLOSE_WINDOW)
            {
                exit_requested = true;
                break;
            }
            // Knob values and timeline transport from the agent UI
            if (msg->header.type == ipc::MessageType::STATE_DIFF)
            {
                auto diff = ipc::decode_state_diff(msg->payload);
                if (diff)
                    apply_app_diff(*diff);
            }
            timeout_ms = 0;   // only block on the first iteration
        }
        if (exit_requested)
            break;

        auto now = std::chrono::steady_clock::now();
        if (now - last_heartbeat >= HEARTBEAT_INTERVAL)
        {
            if (!send_msg(*conn, ipc::MessageType::EVT_HEARTBEAT, session_id, window_id, {}))
                break;
            last_heartbeat = now;
        }

        for (auto id : registry_.all_ids())
        {
            Figure* fig  = registry_.get(id);
            auto    sent = sent_docs.find(id);
            if (fig && ipc::take_new_data(*fig) && !scheduler && sent != sent_docs.end())
                sync_document(*fig, sent->second);
        }

        if (scheduler)
        {
            Frame frame = scheduler->current_frame();

            for (auto id : registry_.all_ids())
            {
                Figure* fig = registry_.get(id);
                if (fig && fig->has_animation())
                {
                    const auto time = playback_clocks.at(id, mono_seconds());
                    if (fig->anim_.on_frame && time)
                    {
                        // Render at the window timeline's time
                        // (Play/Pause/Stop/scrub/loop).
                        Frame fig_frame       = frame;
                        fig_frame.elapsed_sec = static_cast<float>(time->seconds);
                        fig_frame.paused      = !time->playing;
                        if (fig_frame.paused)
                            fig_frame.dt = 0.0f;
                        fig->anim_.time = fig_frame.elapsed_sec;
                        fig->anim_.on_frame(fig_frame);
                    }
                }

                if (fig)
                    if (auto sent = sent_docs.find(id); sent != sent_docs.end())
                        sync_document(*fig, sent->second);
            }

            scheduler->end_frame();
        }
    }

    // Only request shutdown when we spawned a private backend for this app;
    // when attached to an externally managed daemon, just disconnect cleanly.
    if (backend.started())
    {
        ipc::ReqCloseWindowPayload close_req;
        close_req.window_id = window_id;
        close_req.reason    = "app_exit";
        send_msg(*conn,
                 ipc::MessageType::REQ_CLOSE_WINDOW,
                 session_id,
                 window_id,
                 ipc::encode_req_close_window(close_req));
    }
    conn->close();
}

}   // namespace spectra
