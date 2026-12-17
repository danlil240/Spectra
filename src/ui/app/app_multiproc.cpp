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
#include "ipc/axes_format_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "ui/app/figure_snapshot.hpp"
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
    #include <poll.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
    #endif
#endif

namespace spectra
{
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

// ─── Spawn spectra-backend and return its PID ────────────────────────────────
static pid_t spawn_backend(const std::string& sock_path)
{
#ifndef _WIN32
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

    pid_t pid = ::fork();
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
    return pid;
#else
    (void)sock_path;
    return -1;
#endif
}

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

            backend_->create_offscreen_framebuffer(export_w, export_h);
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
            if (backend_->begin_frame())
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

            if (!fig->export_req_.png_path.empty())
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
                if (!SvgExporter::write_svg(fig->export_req_.svg_path, *fig, svg_style))
                    SPECTRA_LOG_ERROR("app", "Failed to write SVG: {}", fig->export_req_.svg_path);
            }

            if (!fig->export_req_.pdf_path.empty())
                write_pending_pdf(*fig, theme_mgr_.get());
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
    pid_t                            spawned_backend_pid = -1;

    // First try connecting to an already-running daemon at `sock` (e.g. a shared
    // broker started via SPECTRA_SOCKET). Only spawn a private backend if none is
    // listening there yet.
    conn = ipc::Client::connect(sock);
    if (!conn || !conn->is_open())
    {
        spawned_backend_pid = spawn_backend(sock);
        if (spawned_backend_pid <= 0)
        {
            SPECTRA_LOG_ERROR("app", "Failed to spawn spectra-backend");
            return;
        }

        // Retry connection with backoff (backend needs a moment to start)
        for (int attempt = 0; attempt < 20; ++attempt)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            conn = ipc::Client::connect(sock);
            if (conn && conn->is_open())
                break;
        }

        if (!conn || !conn->is_open())
        {
            SPECTRA_LOG_ERROR("app", "Timed out waiting for spectra-backend to start");
#ifndef _WIN32
            ::kill(spawned_backend_pid, SIGTERM);
            int status = 0;
            ::waitpid(spawned_backend_pid, &status, 0);
#endif
            return;
        }
    }

    // RAII guard so any child backend we spawned is always reaped on exit.
    struct BackendReaper
    {
        pid_t pid{-1};
        ~BackendReaper()
        {
#ifndef _WIN32
            if (pid > 0)
            {
                int status = 0;
                // Wait briefly for clean shutdown before non-blocking reap.
                for (int i = 0; i < 20; ++i)
                {
                    if (::waitpid(pid, &status, WNOHANG) != 0)
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                ::waitpid(pid, &status, WNOHANG);
            }
#endif
        }
    } backend_reaper{spawned_backend_pid};

    // Send HELLO
    ipc::HelloPayload hello;
    hello.agent_build = "spectra-app/0.1.0";
    send_msg(*conn, ipc::MessageType::HELLO, 0, 0, ipc::encode_hello(hello));

    // Wait for WELCOME
    ipc::SessionId session_id     = 0;
    ipc::WindowId  window_id      = 0;
    bool           send_documents = false;   // the backend takes STATE_DOCUMENT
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
        session_id     = wp->session_id;
        window_id      = wp->window_id;
        send_documents = ipc::backend_takes_documents(*wp);
        if (!send_documents)
            SPECTRA_LOG_INFO("app",
                             "The backend speaks IPC protocol {}.{} (0.0: older than 1.2), which "
                             "does not take figures as documents: sending them in the snapshot",
                             wp->protocol_major,
                             wp->protocol_minor);
    }

    // Drain any initial messages (CMD_ASSIGN_FIGURES, STATE_SNAPSHOT for default figure)
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < deadline)
        {
#ifndef _WIN32
            struct pollfd pfd
            {
            };
            pfd.fd      = conn->fd();
            pfd.events  = POLLIN;
            pfd.revents = 0;
            if (::poll(&pfd, 1, 50) <= 0 || !(pfd.revents & POLLIN))
                break;
#endif
            auto msg_opt = conn->recv();
            if (!msg_opt)
                break;
        }
    }

    // Serialize and push all figures as a STATE_SNAPSHOT.
    // Assign window_group so the daemon groups sibling figures into one agent.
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

    // Figures sent as their document state (protocol 2), with the document
    // the windows have; the snapshot names them with a stub.  A figure whose
    // samples do not fit a message goes in the snapshot as before.
    std::unordered_map<FigureId, ipc::FigureDocument> sent_docs;
    auto send_document = [&](const ipc::FigureDocument& d)
    {
        for (const auto& m : ipc::document_messages(d, session_id, window_id, 1))
            if (!conn->send(m))
                return false;
        return true;
    };

    fig_counter = 100;
    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;
        fig->compute_layout();
        auto fig_snap = figure_to_snapshot(*fig, reg_to_ipc[id]);
        // The snapshot carries the current data; only later edits need a
        // SET_SERIES_DATA (a stats series update makes the window rebuild).
        for_each_snapshot_series(*fig,
                                 [](uint32_t, uint32_t, const Series& s)
                                 { const_cast<Series&>(s).clear_dirty(); });
        if (fig_snap.title.empty())   // tab_title() wins over "Figure N"
            fig_snap.title = default_figure_title(reg_to_ipc[id] - 99);
        // Mark animated figures so the window's timeline treats them as
        // animated (auto-play, open-ended duration) and sends its transport
        // back as SET_ANIM_PLAYBACK.
        if (fig->anim_.on_frame && fig_snap.live_fps <= 0.0f)
            fig_snap.live_fps = fig->anim_fps() > 0.0f ? fig->anim_fps() : 60.0f;
        auto d = send_documents ? ipc::capture_figure_document(*fig, reg_to_ipc[id])
                                : std::optional<ipc::FigureDocument>{};
        if (d)
        {
            d->window_group = group_of[id];
            d->live_fps     = fig_snap.live_fps;
            send_document(*d);
            d->samples.clear();
            sent_docs[id] = std::move(*d);
            fig_snap.axes.clear();
            fig_snap.series.clear();
        }
        snap.figures.push_back(std::move(fig_snap));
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

    // Assign window_group: figures in the same group get the same non-zero ID
    for (uint32_t gi = 0; gi < window_groups.size(); ++gi)
    {
        uint32_t group_id = gi + 1;   // 1-based group IDs
        for (auto reg_id : window_groups[gi])
        {
            uint64_t ipc_id = reg_to_ipc[reg_id];
            for (auto& fs : snap.figures)
            {
                if (fs.figure_id == ipc_id)
                {
                    fs.window_group = group_id;
                    break;
                }
            }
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
    // (SET_ANIM_PLAYBACK); figures without one keep the scheduler clock.
    std::unordered_map<uint64_t, FigureId> ipc_to_reg;
    for (const auto& [reg_id, ipc_id] : reg_to_ipc)
        ipc_to_reg[ipc_id] = reg_id;
    std::unordered_map<FigureId, RemotePlaybackClock> playback_clocks;
    auto                                              mono_seconds = []()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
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
                    playback_clocks[it->second].apply(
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
                    for (const Series* s : doc::document_series(fig))
                        const_cast<Series*>(s)->clear_dirty();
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
                auto blocks = doc::encode_samples(*s, ipc::DOCUMENT_SAMPLE_BLOCK);
                for (size_t b = 0; b < blocks.size(); ++b)
                    conn->send(ipc::samples_message(sent.figure_id,
                                                    {index, b > 0, std::move(blocks[b])},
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

    // Track last-sent axis limits so we can emit SET_AXIS_LIMITS diffs
    // when the user callback changes them (e.g. live_ax->xlim(t-10, t)).
    struct AxisLimitsKey
    {
        uint64_t ipc_fig_id;
        uint32_t axes_idx;
    };
    struct AxisLimitsKeyHash
    {
        size_t operator()(const AxisLimitsKey& k) const
        {
            return std::hash<uint64_t>{}(k.ipc_fig_id)
                   ^ (static_cast<size_t>(std::hash<uint32_t>{}(k.axes_idx)) << 16);
        }
    };
    struct AxisLimitsKeyEq
    {
        bool operator()(const AxisLimitsKey& a, const AxisLimitsKey& b) const
        {
            return a.ipc_fig_id == b.ipc_fig_id && a.axes_idx == b.axes_idx;
        }
    };
    struct SentLimits
    {
        double xmin, xmax, ymin, ymax;
    };
    std::unordered_map<AxisLimitsKey, SentLimits, AxisLimitsKeyHash, AxisLimitsKeyEq> sent_limits;

    // Last-sent text annotations per axes (seeded from the initial snapshot)
    // so annotations added or edited by user callbacks reach the windows.
    std::unordered_map<AxisLimitsKey,
                       std::vector<ipc::SnapshotAnnotationState>,
                       AxisLimitsKeyHash,
                       AxisLimitsKeyEq>
        sent_annotations;
    // Last-sent axis scales / date-time modes per axes, legend position per
    // figure and bar category names per (figure, figure-wide series index),
    // so changes made by user callbacks reach the windows.
    std::unordered_map<AxisLimitsKey, ipc::SnapshotAxisState, AxisLimitsKeyHash, AxisLimitsKeyEq>
                                          sent_formats;
    std::unordered_map<uint64_t, uint8_t> sent_legend_pos;
    // Last-sent suptitle / layout (constrained, share modes) per figure.
    std::unordered_map<uint64_t, ipc::SnapshotFigureState> sent_layout;
    std::unordered_map<AxisLimitsKey, std::vector<std::string>, AxisLimitsKeyHash, AxisLimitsKeyEq>
        sent_categories;
    // Last-sent line draw style / dense mode per (figure, figure-wide series index).
    std::unordered_map<AxisLimitsKey,
                       std::pair<uint8_t, uint8_t>,
                       AxisLimitsKeyHash,
                       AxisLimitsKeyEq>
        sent_draw_styles;
    for (const auto& fs : snap.figures)
    {
        for (size_t ai = 0; ai < fs.axes.size(); ++ai)
        {
            const AxisLimitsKey key{fs.figure_id, static_cast<uint32_t>(ai)};
            sent_annotations[key] = fs.axes[ai].annotations;
            sent_formats[key]     = fs.axes[ai];
        }
        sent_legend_pos[fs.figure_id] = fs.legend_position;
        {
            ipc::SnapshotFigureState lay;
            lay.suptitle              = fs.suptitle;
            lay.constrained_layout    = fs.constrained_layout;
            lay.share_x               = fs.share_x;
            lay.share_y               = fs.share_y;
            sent_layout[fs.figure_id] = std::move(lay);
        }
        for (size_t si = 0; si < fs.series.size(); ++si)
        {
            sent_categories[AxisLimitsKey{fs.figure_id, static_cast<uint32_t>(si)}] =
                fs.series[si].categories;
            sent_draw_styles[AxisLimitsKey{fs.figure_id, static_cast<uint32_t>(si)}] = {
                fs.series[si].draw_style,
                fs.series[si].dense_mode};
        }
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

#ifndef _WIN32
        struct pollfd pfd
        {
        };
        pfd.fd     = conn->fd();
        pfd.events = POLLIN;

        int  timeout_ms     = scheduler ? 0 : 1000;
        bool exit_requested = false;

        while (true)
        {
            pfd.revents = 0;
            int pr      = ::poll(&pfd, 1, timeout_ms);
            if (pr < 0)
            {
                exit_requested = true;
                break;
            }
            if (pr == 0)
                break;   // timeout

            if (pfd.revents & (POLLHUP | POLLERR))
            {
                exit_requested = true;
                break;
            }
            if (pfd.revents & POLLIN)
            {
                auto msg = conn->recv();
                if (!msg)
                {
                    exit_requested = true;
                    break;
                }
                if (msg->header.type == ipc::MessageType::CMD_CLOSE_WINDOW)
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
            }
            else
            {
                break;
            }
            timeout_ms = 0;   // only block on the first iteration
        }
        if (exit_requested)
            break;
#else
        if (!scheduler)
        {
            auto msg = conn->recv();
            if (!msg)
                break;
            if (msg->header.type == ipc::MessageType::CMD_CLOSE_WINDOW)
                break;
        }
#endif

        auto now = std::chrono::steady_clock::now();
        if (now - last_heartbeat >= HEARTBEAT_INTERVAL)
        {
            if (!send_msg(*conn, ipc::MessageType::EVT_HEARTBEAT, session_id, window_id, {}))
                break;
            last_heartbeat = now;
        }

        if (scheduler)
        {
            Frame                 frame = scheduler->current_frame();
            ipc::StateDiffPayload diff;

            for (auto id : registry_.all_ids())
            {
                Figure* fig = registry_.get(id);
                if (fig && fig->has_animation())
                {
                    if (fig->anim_.on_frame)
                    {
                        // Render at the window timeline's time once it has
                        // reported one (Play/Pause/Stop/scrub/loop).
                        Frame fig_frame = frame;
                        auto  clock     = playback_clocks.find(id);
                        if (clock != playback_clocks.end() && clock->second.synced())
                        {
                            fig_frame.elapsed_sec =
                                static_cast<float>(clock->second.time(mono_seconds()));
                            fig_frame.paused = !clock->second.playing();
                            if (fig_frame.paused)
                                fig_frame.dt = 0.0f;
                        }
                        fig->anim_.time = fig_frame.elapsed_sec;
                        fig->anim_.on_frame(fig_frame);
                    }
                }

                if (fig)
                {
                    if (auto sent = sent_docs.find(id); sent != sent_docs.end())
                    {
                        sync_document(*fig, sent->second);
                        continue;
                    }
                    uint32_t axes_idx = 0;
                    for (const auto& ax_ptr : fig->axes())
                    {
                        if (!ax_ptr)
                        {
                            axes_idx++;
                            continue;
                        }

                        // Emit SET_AXIS_LIMITS if limits changed since last frame
                        {
                            auto          xlim = ax_ptr->x_limits();
                            auto          ylim = ax_ptr->y_limits();
                            AxisLimitsKey key{reg_to_ipc[id], axes_idx};
                            auto          it = sent_limits.find(key);
                            bool changed = (it == sent_limits.end()) || it->second.xmin != xlim.min
                                           || it->second.xmax != xlim.max
                                           || it->second.ymin != ylim.min
                                           || it->second.ymax != ylim.max;
                            if (changed)
                            {
                                ipc::DiffOp op;
                                op.type       = ipc::DiffOp::Type::SET_AXIS_LIMITS;
                                op.figure_id  = reg_to_ipc[id];
                                op.axes_index = axes_idx;
                                op.f1         = xlim.min;
                                op.f2         = xlim.max;
                                op.f3         = ylim.min;
                                op.f4         = ylim.max;
                                diff.ops.push_back(std::move(op));
                                sent_limits[key] = {xlim.min, xlim.max, ylim.min, ylim.max};
                            }
                        }

                        axes_idx++;
                    }
                    // twinx() twins: their y limits, at their snapshot index
                    // (after the grid slots, figure_to_snapshot()).
                    {
                        uint32_t tw_idx = static_cast<uint32_t>(snapshot_axes_slot_count(*fig));
                        for (size_t host : snapshot_twin_hosts(*fig))
                        {
                            const Axes&   tw   = *fig->axes()[host]->twin();
                            auto          xlim = tw.x_limits();
                            auto          ylim = tw.y_limits();
                            AxisLimitsKey key{reg_to_ipc[id], tw_idx};
                            auto          it = sent_limits.find(key);
                            if (it == sent_limits.end() || it->second.ymin != ylim.min
                                || it->second.ymax != ylim.max || it->second.xmin != xlim.min
                                || it->second.xmax != xlim.max)
                            {
                                ipc::DiffOp op;
                                op.type       = ipc::DiffOp::Type::SET_AXIS_LIMITS;
                                op.figure_id  = reg_to_ipc[id];
                                op.axes_index = tw_idx;
                                op.f1         = xlim.min;
                                op.f2         = xlim.max;
                                op.f3         = ylim.min;
                                op.f4         = ylim.max;
                                diff.ops.push_back(std::move(op));
                                sent_limits[key] = {xlim.min, xlim.max, ylim.min, ylim.max};
                            }
                            ++tw_idx;
                        }
                    }

                    // Text annotations: emit ops when Axes::text()/annotate()
                    // changed, addressed by snapshot axes slot.
                    const size_t slots = snapshot_axes_slot_count(*fig);
                    for (size_t slot = 0; slot < slots; ++slot)
                    {
                        auto* ax2d = dynamic_cast<const Axes*>(snapshot_axes_at(*fig, slot));
                        if (!ax2d)
                            continue;
                        const auto    slot_idx = static_cast<uint32_t>(slot);
                        AxisLimitsKey key{reg_to_ipc[id], slot_idx};
                        std::vector<ipc::SnapshotAnnotationState> now_ann;
                        now_ann.reserve(ax2d->annotations().size());
                        for (const auto& ann : ax2d->annotations())
                        {
                            if (ann)
                                now_ann.push_back(ipc::annotation_to_state(*ann));
                        }
                        auto& sent = sent_annotations[key];
                        if (now_ann != sent)
                        {
                            for (auto& op :
                                 ipc::diff_annotations(sent, now_ann, reg_to_ipc[id], slot_idx))
                                diff.ops.push_back(std::move(op));
                            sent = std::move(now_ann);
                        }
                    }

                    // Axis scales / date-time tick mode of the 2D axes.
                    for (size_t slot = 0; slot < slots; ++slot)
                    {
                        auto* ax2d = dynamic_cast<const Axes*>(snapshot_axes_at(*fig, slot));
                        if (!ax2d)
                            continue;
                        const auto             slot_idx = static_cast<uint32_t>(slot);
                        ipc::SnapshotAxisState now;
                        ipc::axis_format_to_state(*ax2d, now);
                        auto& sent = sent_formats[AxisLimitsKey{reg_to_ipc[id], slot_idx}];
                        if (!ipc::same_axis_format(now, sent))
                        {
                            diff.ops.push_back(
                                ipc::make_axis_scale_op(reg_to_ipc[id], slot_idx, now));
                            ipc::apply_axis_scale_op(
                                sent,
                                ipc::make_axis_scale_op(reg_to_ipc[id], slot_idx, now));
                        }
                    }

                    // Legend position.
                    {
                        const uint8_t pos   = ipc::legend_position_to_wire(fig->legend().position);
                        auto [lp, inserted] = sent_legend_pos.try_emplace(reg_to_ipc[id], pos);
                        if (!inserted && lp->second != pos)
                        {
                            diff.ops.push_back(
                                ipc::make_legend_position_op(reg_to_ipc[id],
                                                             fig->legend().position));
                            lp->second = pos;
                        }
                    }

                    // Suptitle and layout (constrained layout, shared axes).
                    {
                        ipc::SnapshotFigureState now;
                        ipc::figure_layout_to_state(*fig, now);
                        auto [sl, inserted] = sent_layout.try_emplace(reg_to_ipc[id], now);
                        if (!inserted)
                        {
                            if (sl->second.suptitle != now.suptitle)
                                diff.ops.push_back(
                                    ipc::make_figure_suptitle_op(reg_to_ipc[id], now.suptitle));
                            if (!ipc::same_figure_layout(sl->second, now))
                                diff.ops.push_back(ipc::make_figure_layout_op(reg_to_ipc[id], now));
                            sl->second = std::move(now);
                        }
                    }

                    // Series data: index the series figure-wide, in snapshot
                    // order, as the daemon's FigureModel and the window do.
                    for_each_snapshot_series(
                        *fig,
                        [&](uint32_t slot, uint32_t global_idx, const Series& s)
                        {
                            if (auto* bar = dynamic_cast<const BarSeries*>(&s))
                            {
                                auto& sent =
                                    sent_categories[AxisLimitsKey{reg_to_ipc[id], global_idx}];
                                if (sent != bar->categories())
                                {
                                    diff.ops.push_back(
                                        ipc::make_series_categories_op(reg_to_ipc[id],
                                                                       slot,
                                                                       global_idx,
                                                                       bar->categories()));
                                    sent = bar->categories();
                                }
                            }
                            if (auto* line = dynamic_cast<const LineSeries*>(&s))
                            {
                                const std::pair<uint8_t, uint8_t> now{
                                    ipc::draw_style_to_wire(line->draw_style()),
                                    ipc::dense_mode_to_wire(line->dense_mode())};
                                auto& sent =
                                    sent_draw_styles[AxisLimitsKey{reg_to_ipc[id], global_idx}];
                                if (sent != now)
                                {
                                    diff.ops.push_back(
                                        ipc::make_series_draw_style_op(reg_to_ipc[id],
                                                                       slot,
                                                                       global_idx,
                                                                       line->draw_style(),
                                                                       line->dense_mode()));
                                    sent = now;
                                }
                            }
                            if (!s.is_dirty())
                                return;
                            ipc::SnapshotSeriesState payload;
                            encode_snapshot_series_data(s, payload);

                            ipc::DiffOp op;
                            op.type         = ipc::DiffOp::Type::SET_SERIES_DATA;
                            op.figure_id    = reg_to_ipc[id];
                            op.axes_index   = slot;
                            op.series_index = global_idx;
                            op.f1           = s.x_offset();   // data origins
                            op.f2           = s.y_offset();
                            op.data         = std::move(payload.data);
                            diff.ops.push_back(std::move(op));
                            const_cast<Series&>(s).clear_dirty();
                        });
                }
            }

            if (!diff.ops.empty())
            {
                send_msg(*conn,
                         ipc::MessageType::STATE_DIFF,
                         session_id,
                         window_id,
                         ipc::encode_state_diff(diff));
            }

            scheduler->end_frame();
        }
    }

    // Only request shutdown when we spawned a private backend for this app;
    // when attached to an externally managed daemon, just disconnect cleanly.
    if (spawned_backend_pid > 0)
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
