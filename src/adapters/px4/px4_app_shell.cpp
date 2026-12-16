#include "px4_app_shell.hpp"

#include "ui/commands/undo_manager.hpp"

#include "adapters/px4/logs/px4_plot_kinds.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"
#include "px4_ulog_binding.hpp"

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include "ui/window/window_manager.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "../../../third_party/tinyfiledialogs.h"
    #include "../../ui/dialog_env_guard.hpp"
    #include "../../ui/native_dialog_policy.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/crosshair_mapping.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/shell/app_shell.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <format>
#include <memory>
#include <cstring>
#include <map>
#include <filesystem>
#include <iterator>
#include <limits>
#include <span>
#include <string_view>
#include <utility>
#include <system_error>

namespace spectra::adapters::px4
{

namespace
{

#ifdef SPECTRA_USE_IMGUI
std::string choose_ulog_file_path()
{
    if (!spectra::native_dialogs_enabled())
        return {};

    DialogEnvGuard env_guard;
    char const*    filter_patterns[] = {"*.ulg", "*.ulog"};
    const char*    home_env          = std::getenv("HOME");
    std::string    default_path      = home_env ? std::string(home_env) + "/" : "/";
    const char*    result            = tinyfd_openFileDialog("Open ULog",
                                               default_path.c_str(),
                                               2,
                                               filter_patterns,
                                               "PX4 ULog (*.ulg)",
                                               0);

    return result ? std::string(result) : std::string();
}
#endif

// Minimum plot-area height per auto-plot row (see sync_groups).
constexpr float kAutoPlotMinSubplotHeight = 80.0f;

// Time vectors are double so boot-time stamps keep their precision; the
// ChunkedLineSeries API is float-only, so that path narrows.
std::vector<float> to_f32(const std::vector<double>& v)
{
    return std::vector<float>(v.begin(), v.end());
}

spectra::LineSeries& add_line(spectra::Axes&             ax,
                              const std::vector<double>& times,
                              const std::vector<float>&  values)
{
    auto& ls = ax.line();
    ls.set_x(std::span<const double>(times));
    ls.set_y(std::span<const float>(values));
    return ls;
}

std::string display_name(const std::string& path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    return name.empty() ? path : name;
}

// Why `path` could not be opened, for a person: a missing file is named by the
// absolute path that was tried (a relative path resolves against the working
// directory, which the user may not know); otherwise the reader's reason.
std::string open_failure_reason(const std::string& path, const std::string& error)
{
    std::error_code             ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    if (!ec && !std::filesystem::exists(abs, ec) && !ec)
        return "No such file: " + abs.string();
    constexpr std::string_view prefix = "ULogReader: ";
    if (error.starts_with(prefix))
        return error.substr(prefix.size());
    return error;
}

void scale_values(std::vector<float>& v, float scale)
{
    if (scale == 1.0f)
        return;
    for (float& x : v)
        x *= scale;
}

}   // namespace

// ---------------------------------------------------------------------------
// parse_px4_args
// ---------------------------------------------------------------------------

Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out)
{
    Px4AppConfig cfg;
    cfg.recent_files_path = Px4RecentFiles::default_path();
    cfg.session_path      = Px4Session::default_path();
    cfg.presets_dir       = Px4Session::default_presets_dir();

    static const char* const kUsage =
        "Usage: spectra-px4 [options] [FILE.ulg]\n"
        "  --ulog FILE         Open ULog file on launch\n"
        "  --compare FILE      Open a second ULog to compare with the first\n"
        "  --host HOST         Unused (kept for compatibility); the link listens on all "
        "interfaces\n"
        "  --port PORT         MAVLink UDP listen port (default 14540; 14550 = GCS link)\n"
        "  --connect           Auto-connect to MAVLink on launch\n"
        "  --link LINK         Connect to this MAVLink link on launch:\n"
        "                        udp://:PORT          listen for UDP (same as --port --connect)\n"
        "                        udpout://HOST:PORT   send to a UDP address\n"
        "                        tcp://HOST:PORT      TCP client\n"
        "                        serial://DEVICE:BAUD serial port (/dev/ttyACM0, COM3)\n"
        "  --heartbeat         Send a ground station heartbeat (the vehicle then counts this\n"
        "                      link as its data link; off by default)\n"
        "  --no-heartbeat      Do not send it, whatever the last session did\n"
        "  --no-rate-requests  Do not offer message rate requests\n"
        "  --window-s SEC      History window for real-time plots (default 60)\n"
        "  --chunked           Use chunked series (large logs, long live sessions)\n"
        "  --budget BYTES      Memory budget for chunked series (0 = unlimited)\n"
        "  --export-csv OUT    Write fields of LOG.ulg to OUT as CSV and exit (no window)\n"
        "  --topics T.F [...]  Fields to export as topic.field (vehicle_attitude.q[0],\n"
        "                      sensor_gps[1].lat), up to the next option\n"
        "  --t0 SEC --t1 SEC   Export only this range (seconds since the log start)\n"
        "  --resample HZ       Uniform grid with sample-and-hold (default: union of timestamps)\n"
        "  --boot-time         Times in seconds since boot, as logged\n"
        "  --help              Show this help\n";

    auto parse_number = [&error_out](const std::string& opt, const char* text, double& out)
    {
        char*        end = nullptr;
        const double v   = std::strtod(text, &end);
        if (end == text || *end != '\0' || !std::isfinite(v))
        {
            error_out = "Invalid number for " + opt + ": '" + text + "'";
            return false;
        }
        out = v;
        return true;
    };

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];

        if (arg == "--help" || arg == "-h")
        {
            error_out = kUsage;
            return cfg;
        }

        if (arg == "--ulog" && i + 1 < argc)
        {
            cfg.ulog_file = argv[++i];
        }
        else if (arg == "--compare")
        {
            if (i + 1 >= argc)
            {
                error_out = "--compare needs a ULog file";
                return cfg;
            }
            cfg.compare_file = argv[++i];
        }
        else if (arg == "--host" && i + 1 < argc)
        {
            cfg.host = argv[++i];
        }
        else if (arg == "--port" && i + 1 < argc)
        {
            cfg.port          = static_cast<uint16_t>(std::atoi(argv[++i]));
            cfg.port_from_cli = true;
        }
        else if (arg == "--connect")
        {
            cfg.auto_connect = true;
        }
        else if (arg == "--link")
        {
            if (i + 1 >= argc)
            {
                error_out = "--link needs a connection, e.g. udp://:14540";
                return cfg;
            }
            std::string problem;
            cfg.link = parse_mavlink_endpoint(argv[++i], problem);
            if (!cfg.link)
            {
                error_out = "--link: " + problem;
                return cfg;
            }
            cfg.auto_connect = true;
        }
        else if (arg == "--heartbeat" || arg == "--no-heartbeat")
        {
            cfg.send_heartbeat          = arg == "--heartbeat";
            cfg.send_heartbeat_from_cli = true;
        }
        else if (arg == "--no-rate-requests")
        {
            cfg.rate_requests          = false;
            cfg.rate_requests_from_cli = true;
        }
        else if (arg == "--window-s" && i + 1 < argc)
        {
            cfg.time_window_s   = std::atof(argv[++i]);
            cfg.window_from_cli = true;
        }
        else if (arg == "--chunked")
        {
            cfg.use_chunked = true;
        }
        else if (arg == "--budget" && i + 1 < argc)
        {
            cfg.chunked_memory_budget = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
        }
        else if (arg == "--export-csv")
        {
            if (i + 1 >= argc)
            {
                error_out = "--export-csv needs an output file";
                return cfg;
            }
            cfg.export_csv_path = argv[++i];
        }
        else if (arg == "--topics")
        {
            while (i + 1 < argc && std::string_view(argv[i + 1]).substr(0, 2) != "--")
                cfg.export_csv.columns.emplace_back(argv[++i]);
        }
        else if (arg == "--t0" || arg == "--t1" || arg == "--resample")
        {
            if (i + 1 >= argc)
            {
                error_out = arg + " needs a number";
                return cfg;
            }
            double v = 0.0;
            if (!parse_number(arg, argv[++i], v))
                return cfg;
            if (arg == "--t0")
                cfg.export_csv.t0_s = v;
            else if (arg == "--t1")
                cfg.export_csv.t1_s = v;
            else if (v > 0.0)
                cfg.export_csv.resample_hz = v;
            else
            {
                error_out = "--resample needs a positive rate in Hz";
                return cfg;
            }
        }
        else if (arg == "--boot-time")
        {
            cfg.export_csv.boot_time = true;
        }
        else if (arg.size() > 1 && arg[0] == '-')
        {
            error_out = "Unknown or incomplete option: " + arg + "\n" + kUsage;
            return cfg;
        }
        else if (Px4AppShell::is_ulog_path(arg))
        {
            cfg.ulog_file = arg;
        }
    }

    if (!cfg.compare_file.empty() && cfg.ulog_file.empty())
    {
        error_out = "--compare needs a log to compare with (FILE.ulg or --ulog FILE)";
        return cfg;
    }

    if (!cfg.export_csv_path.empty())
    {
        if (cfg.ulog_file.empty())
            error_out = "--export-csv needs a ULog file (FILE.ulg or --ulog FILE)";
        else if (cfg.export_csv.columns.empty())
            error_out = "--export-csv needs --topics topic.field [topic.field ...]";
        else if (cfg.export_csv.t0_s && cfg.export_csv.t1_s
                 && *cfg.export_csv.t0_s > *cfg.export_csv.t1_s)
            error_out = "--t0 must not be after --t1";
    }
    else if (!cfg.export_csv.columns.empty() || cfg.export_csv.t0_s || cfg.export_csv.t1_s
             || cfg.export_csv.resample_hz > 0.0 || cfg.export_csv.boot_time)
    {
        error_out = "--topics, --t0, --t1, --resample and --boot-time need --export-csv OUT";
    }

    return cfg;
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

Px4AppShell::Px4AppShell(const Px4AppConfig& cfg)
#ifdef SPECTRA_USE_IMGUI
    : spectra::ui::shell::AppShell(
          spectra::ui::shell::AppShellConfig{.nav_rail = true, .app_name = "Spectra PX4"}),
      cfg_(cfg)
#else
    : cfg_(cfg)
#endif
{
#ifdef SPECTRA_USE_IMGUI
    file_chooser_ = choose_ulog_file_path;
#endif
    plots_.push_back(make_figure_plots(nullptr, spectra::INVALID_FIGURE_ID));
    plots_.front()->primary = true;
}

Px4AppShell::~Px4AppShell()
{
    set_undo_manager(nullptr);   // its steps call back into this shell
    shutdown();
}

void Px4AppShell::set_undo_manager(spectra::UndoManager* mgr)
{
    if (undo_mgr_ && undo_mgr_ != mgr)
        undo_mgr_->remove_owned(this);
    undo_mgr_ = mgr;
}

// ---------------------------------------------------------------------------
// init
// ---------------------------------------------------------------------------

bool Px4AppShell::init()
{
    for (auto& fp : plots_)
        fp->mgr.set_time_window(cfg_.time_window_s);

    file_panel_ = std::make_unique<ULogFilePanel>(reader_, active_plots().mgr);
    live_panel_ = std::make_unique<LiveConnectionPanel>(bridge_, active_plots().mgr);
    live_panel_->set_link(live_link());
    live_panel_->set_connect_callback([this](const MavlinkEndpoint& link) { connect_live(link); });
    bridge_.set_send_heartbeat(cfg_.send_heartbeat);
    bridge_.set_rate_requests_allowed(cfg_.rate_requests);
    live_panel_->set_disconnect_callback([this]() { disconnect_live(); });
    live_panel_->set_live_view_hooks({
        .is_paused            = [this]() { return live_paused(); },
        .set_paused           = [this](bool p) { set_live_paused(p); },
        .is_following         = [this]() { return follow_live_; },
        .set_following        = [this](bool f) { set_follow_live(f); },
        .history_window_s     = [this]() { return history_window(); },
        .set_history_window_s = [this](double s) { set_history_window(s); },
    });
    file_panel_->set_file_callback(
        [this](const std::string& path)
        {
            if (path.empty())
            {
                open_ulog_with_dialog();
                return;
            }

            open_ulog(path);
        });

    // Wire field callback: add to the active figure's plot on double-click.
    file_panel_->set_field_callback(
        [this](const std::string& topic,
               const std::string& field,
               int                array_idx,
               uint8_t            multi_id,
               uint8_t            log_id,
               bool               new_subplot)
        {
            // Joins the selected subplot; Shift (or the field menu) makes a new one.
            activate_field(
                make_field_drag_payload(topic, field, array_idx, false, multi_id, log_id),
                new_subplot);
        });
    file_panel_->set_new_subplot_supported(true);

    // A click on a row of the Log tab centres the plots on that time.
    file_panel_->set_seek_callback([this](double t) { center_plots_on(t); });

    // Load the recent-files list before the launch file is pushed onto it.
    recent_.set_path(cfg_.recent_files_path);
    if (!recent_.path().empty())
        recent_.load();
    recent_menu_dirty_ = true;

    // Restore the last session (groups wait for the log; the CLI file, when
    // given, replaces the session's file and takes the groups).
    restore_session();

    // Open initial ULog file if specified.
    if (!cfg_.ulog_file.empty())
    {
        // --compare: opened after the first log, like a restored comparison.
        if (!cfg_.compare_file.empty())
        {
            pending_comparison_path_   = cfg_.compare_file;
            pending_comparison_origin_ = TimeOrigin::Boot;
        }
        // Blocking: the log must be there before the first frame.
        if (!open_ulog_blocking(cfg_.ulog_file))
        {
            SPECTRA_LOG_ERROR("px4", "failed to open ULog: {}", last_load_error_);
        }
    }

    // Auto-connect if requested.
    if (cfg_.auto_connect)
        connect_live();

#ifdef SPECTRA_USE_IMGUI
    initialize();
#endif
    refresh_recent_menu();

    return true;
}

// ---------------------------------------------------------------------------
// connect_live
// ---------------------------------------------------------------------------

MavlinkEndpoint Px4AppShell::live_link() const
{
    if (cfg_.link)
        return *cfg_.link;
    MavlinkEndpoint link;
    link.port = cfg_.port;
    return link;
}

void Px4AppShell::connect_live(uint16_t port)
{
    MavlinkEndpoint link;
    link.port = port;
    connect_live(link);
}

void Px4AppShell::connect_live(const MavlinkEndpoint& link)
{
    const MavlinkEndpoint next = link;   // `link` may be cfg_'s own
    cfg_.link                  = next;
    if (next.type == MavlinkLinkType::UdpListen)
        cfg_.port = next.port;
    bridge_.shutdown();   // lets init() accept a new link
    bridge_.init(next);
    bridge_.start();
    for (auto& fp : plots_)
        fp->mgr.set_bridge(&bridge_);
    if (live_panel_)
        live_panel_->set_link(next);
    set_panel_visible("px4.live_connection", true);
}

void Px4AppShell::disconnect_live()
{
    bridge_.shutdown();
}

// ---------------------------------------------------------------------------
// shutdown
// ---------------------------------------------------------------------------

void Px4AppShell::shutdown()
{
    // Clean exit: write the session once, before anything is torn down.
    if (!session_exit_saved_)
    {
        session_exit_saved_ = true;
        save_session();
    }
    cancel_load();
    bridge_.shutdown();
    reader_.close();
    comparison_reader_.close();
}

// ---------------------------------------------------------------------------
// set_window_manager
// ---------------------------------------------------------------------------

void Px4AppShell::set_window_manager(spectra::WindowManager* wm)
{
    if (file_panel_)
        file_panel_->set_window_manager(wm);
    if (live_panel_)
        live_panel_->set_window_manager(wm);
    // OS file drops (GLFW drop callback / SDL_EVENT_DROP_FILE) open ULogs.
    // This replaces the main app's CSV drop handler: the PX4 viewer has no
    // CSV column picker.
    if (wm)
        wm->set_file_drop_handler([this](uint32_t /*window_id*/, const std::string& path)
                                  { handle_file_drop(path); });
}

// ---------------------------------------------------------------------------
// File drop
// ---------------------------------------------------------------------------

bool Px4AppShell::is_ulog_path(const std::string& path)
{
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".ulg" || ext == ".ulog";
}

bool Px4AppShell::handle_file_drop(const std::string& path)
{
    if (!is_ulog_path(path))
    {
        SPECTRA_LOG_WARN("px4", "ignoring dropped file (not a .ulg ULog): {}", path);
        toasts_->error("Dropped file is not a PX4 ULog (.ulg)", path);
        return false;
    }
    // One log is open at a time: of several logs dropped together the last wins.
    pending_drop_path_ = path;
    return true;
}

std::function<bool(const std::string&)> Px4AppShell::app_file_open(
    std::function<bool(const std::string&)> next)
{
    return [this, next = std::move(next)](const std::string& path)
    {
        if (is_ulog_path(path))
            return handle_file_drop(path);
        return next && next(path);
    };
}

bool Px4AppShell::process_pending_file_drop()
{
    if (pending_drop_path_.empty())
        return false;
    const std::string path = std::move(pending_drop_path_);
    pending_drop_path_.clear();
    const bool ok = open_ulog(path);
    if (ok)
        SPECTRA_LOG_INFO("px4", "loading dropped ULog: {}", path);
    else
        SPECTRA_LOG_WARN("px4", "failed to open dropped ULog {}", path);
    return ok;
}

// ---------------------------------------------------------------------------
// process_pending_panels — deferred OS window create/destroy
// ---------------------------------------------------------------------------

void Px4AppShell::process_pending_panels()
{
    if (file_panel_)
        file_panel_->process_pending();
    if (live_panel_)
        live_panel_->process_pending();
}

// ---------------------------------------------------------------------------
// poll
// ---------------------------------------------------------------------------

void Px4AppShell::poll()
{
    process_pending_file_drop();
    poll_load_job();
    refresh_figure_targets();
    restore_pending_live();

    // Pull new live samples (a no-op without a bridge or new messages).
    for (auto& fp : plots_)
        fp->mgr.poll();

    sync_canvas_figure();
    update_timeline_bands();
    refresh_recent_menu();
    autosave_session();
}

// ---------------------------------------------------------------------------
// draw
// ---------------------------------------------------------------------------

void Px4AppShell::draw()
{
#ifdef SPECTRA_USE_IMGUI
    if (shutdown_requested())
        return;

    sync_layout_chrome();
    // Rebuild File > Open Recent here, outside menu iteration: a menu click that
    // opens a file must not edit the item list it is being drawn from.
    refresh_recent_menu();
    // Preset files copied into (or removed from) the folder while the app runs show up in
    // Plots > Presets without a restart (QA S7-22).
    if (const double now = ImGui::GetTime(); presets_scan_s_ < 0.0 || now - presets_scan_s_ > 2.0)
    {
        presets_scan_s_ = now;
        rescan_presets();
    }
    refresh_presets_menu();
    draw_frame();
    track_subplot_click();
    draw_mode_strip();
    draw_field_drop_target();
    draw_preset_popup();
    draw_rename_preset_popup();
    draw_formula_popup();
    draw_comparison_offset_popup();
#endif
}

#ifdef SPECTRA_USE_IMGUI
bool Px4AppShell::panel_visible(const char* id) const
{
    if (!is_initialized())
    {
        const auto it = pending_panel_visibility_.find(id);
        if (it != pending_panel_visibility_.end())
            return it->second;
        return false;
    }
    const auto* panel = panels().find(id);
    return panel && panel->visible();
}

void Px4AppShell::set_panel_visible(const char* id, bool v)
{
    if (!is_initialized())
    {
        pending_panel_visibility_[id] = v;
        return;
    }
    panels().set_visible(id, v);
}

bool Px4AppShell::nav_rail_visible() const
{
    return config_.nav_rail;
}

bool Px4AppShell::nav_rail_expanded() const
{
    return nav_rail().expanded();
}

void Px4AppShell::set_nav_rail_visible(bool v)
{
    config_.nav_rail = v;
    sync_layout_chrome();
}

void Px4AppShell::set_nav_rail_expanded(bool v)
{
    nav_rail().set_expanded(v);
    sync_layout_chrome();
}

void Px4AppShell::set_layout_manager(spectra::LayoutManager* lm)
{
    AppShell::set_layout_manager(lm);
    sync_layout_chrome();
}

void Px4AppShell::sync_layout_chrome()
{
    if (spectra::LayoutManager* lm = layout_manager())
        lm->set_nav_rail_visible(config_.nav_rail);
}

void Px4AppShell::draw_ulog_file(bool* p_open)
{
    if (file_panel_)
        file_panel_->draw(p_open);
}

void Px4AppShell::draw_live_connection(bool* p_open)
{
    if (live_panel_)
        live_panel_->draw(p_open);
}
#else
bool Px4AppShell::panel_visible(const char*) const
{
    return false;
}

void Px4AppShell::set_panel_visible(const char*, bool) {}

bool Px4AppShell::nav_rail_visible() const
{
    return false;
}

bool Px4AppShell::nav_rail_expanded() const
{
    return false;
}

void Px4AppShell::set_nav_rail_visible(bool) {}

void Px4AppShell::set_nav_rail_expanded(bool) {}

void Px4AppShell::set_layout_manager(spectra::LayoutManager*) {}

void Px4AppShell::refresh_recent_menu()
{
    recent_menu_dirty_ = false;
}
#endif

// ---------------------------------------------------------------------------
// open_ulog
// ---------------------------------------------------------------------------

bool Px4AppShell::open_ulog(const std::string& path)
{
    if (path.empty())
    {
        toasts_->error("No ULog file was selected.");
        return false;
    }
    return start_load(path, 0);
}

bool Px4AppShell::open_comparison_ulog(const std::string& path)
{
    if (path.empty())
    {
        toasts_->error("No comparison log was selected.");
        return false;
    }
    return start_load(path, 1);
}

bool Px4AppShell::open_comparison_ulog_blocking(const std::string& path)
{
    last_load_ok_ = false;
    if (!open_comparison_ulog(path))
        return false;
    load_job_->thread.join();
    poll_load_job();
    return last_load_ok_;
}

bool Px4AppShell::start_load(const std::string& path, uint8_t log_id)
{
    // A newer open replaces the one in flight; the loaded log is untouched
    // until the new one has parsed.
    cancel_load();

    auto job    = std::make_unique<LoadJob>();
    job->path   = path;
    job->log_id = log_id;
    std::error_code ec;
    const auto      file_size = std::filesystem::file_size(path, ec);
    job->bytes_total.store(ec ? 0 : static_cast<uint64_t>(file_size), std::memory_order_relaxed);
    job->reader.set_load_hooks(&job->bytes_parsed, &job->cancel);

    LoadJob* raw = job.get();
    raw->thread  = std::thread(
        [raw]()
        {
            try
            {
                raw->ok = raw->reader.open(raw->path);
                if (!raw->ok)
                    raw->error = raw->reader.last_error();
            }
            catch (const std::exception& e)
            {
                raw->ok    = false;
                raw->error = e.what();
            }
            catch (...)
            {
                raw->ok    = false;
                raw->error = "unknown error while parsing";
            }
            raw->done.store(true, std::memory_order_release);
        });
    load_job_ = std::move(job);
    return true;
}

bool Px4AppShell::open_ulog_blocking(const std::string& path)
{
    last_load_ok_ = false;
    if (!open_ulog(path))
        return false;
    load_job_->thread.join();
    poll_load_job();
    return last_load_ok_;
}

void Px4AppShell::cancel_load()
{
    if (!load_job_)
        return;
    load_job_->cancel.store(true, std::memory_order_relaxed);
    if (load_job_->thread.joinable())
        load_job_->thread.join();
    load_job_.reset();
}

double Px4AppShell::load_progress() const
{
    if (!load_job_)
        return 0.0;
    const uint64_t total = load_job_->bytes_total.load(std::memory_order_relaxed);
    if (total == 0)
        return 0.0;
    const uint64_t parsed = load_job_->bytes_parsed.load(std::memory_order_relaxed);
    return std::min(1.0, static_cast<double>(parsed) / static_cast<double>(total));
}

std::string Px4AppShell::window_document_name() const
{
    if (!reader_.is_open())
        return {};
    std::string name = display_name(reader_.metadata().path);
    if (comparison_open())
        name += " vs " + display_name(comparison_reader_.metadata().path);
    return name;
}

std::vector<StatusItem> Px4AppShell::log_status_items() const
{
    std::vector<StatusItem> items;
    if (loading())
        items.push_back({load_status_text(), 0});
    if (!reader_.is_open())
        return items;
    const std::string primary = display_name(reader_.metadata().path);
    if (comparison_open())
    {
        std::string tag = cfg_.comparison_label_prefix;
        while (!tag.empty() && (tag.back() == ' ' || tag.back() == ':'))
            tag.pop_back();
        items.push_back({"A: " + primary, 0});
        items.push_back({(tag.empty() ? std::string("B") : tag) + ": "
                             + display_name(comparison_reader_.metadata().path),
                         0});
    }
    else
        items.push_back({"ULog: " + primary, 0});
    if (const auto span = px4_log_time_span(reader_))
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "Duration: %.1f s", span->duration_s());
        items.push_back({buf, 1});
    }
    return items;
}

std::string Px4AppShell::load_status_text() const
{
    if (!load_job_)
        return {};
    return "Loading " + display_name(load_job_->path) + " "
           + std::to_string(static_cast<int>(load_progress() * 100.0)) + " %";
}

void Px4AppShell::poll_load_job()
{
    if (!load_job_ || !load_job_->done.load(std::memory_order_acquire))
        return;
    // Take the job out first: the swap below runs UI code that may start
    // another open.
    std::unique_ptr<LoadJob> job = std::move(load_job_);
    if (job->thread.joinable())
        job->thread.join();
    finish_load(*job);
}

void Px4AppShell::finish_load(LoadJob& job)
{
    const std::string& path = job.path;
    refresh_figure_targets();
    if (job.log_id == 1)
    {
        finish_comparison_load(job);
        return;
    }

    if (!job.ok)
    {
        // The log that was open stays loaded.
        last_load_ok_    = false;
        last_load_error_ = job.error;
        set_panel_visible("px4.ulog_file", true);
        const std::string reason = open_failure_reason(path, job.error);
        toasts_->error("Could not open " + display_name(path), reason);
        if (file_panel_)
            file_panel_->set_load_error("Could not open " + display_name(path) + ". " + reason);
        last_open_error_.clear();
        return;
    }

    // Swap on the UI thread: the old content is destroyed here, and every
    // plot manager is re-pointed at the new one before anything reads it.
    const uint64_t old_generation = reader_.generation();
    reader_                       = std::move(job.reader);
    reader_.ensure_generation_above(old_generation);
    last_load_ok_ = true;
    last_load_error_.clear();
    // The old log's bands and lines go with its timeline; every figure
    // re-applies the new one when it syncs below.
    timeline_ = build_px4_timeline(reader_);
    ++decor_generation_;
    refresh_time_origin();

    for (auto& fp : plots_)
    {
        fp->mgr.load_ulog(reader_);
        // Every figure keeps its groups but shows the new log's samples;
        // fields the new log lacks are dropped.  The comparison log's fields
        // are not touched.
        if (!fp->groups.empty() || fp->mgr.field_count() > 0)
        {
            reload_groups(*fp, 0);
            sync_figure(*fp, true);
        }
    }
    if (file_panel_)
    {
        file_panel_->set_primary_name(display_name(path));
        file_panel_->set_load_error({});
    }
    set_panel_visible("px4.ulog_file", true);
    last_open_error_.clear();
    toasts_->success("Opened " + display_name(path) + ": " + std::to_string(reader_.topic_count())
                     + " topics, " + std::to_string(reader_.dropouts().size()) + " dropouts");
    if (reader_.metadata().damaged())
        toasts_->warning(display_name(path) + " is damaged", reader_.metadata().damage_summary());
    recent_.push(path);
    recent_menu_dirty_ = true;
    last_file_         = path;

    adopt_manager_fields(active_plots());

    // The comparison log of a restored session comes back after the primary
    // log; the layout waits for it, since it may plot its fields.
    bool comparison_started = false;
    if (!pending_comparison_path_.empty())
    {
        const std::string comparison_path = std::move(pending_comparison_path_);
        pending_comparison_path_.clear();
        std::error_code ec;
        if (std::filesystem::exists(comparison_path, ec))
            comparison_started = open_comparison_ulog(comparison_path);
        else
            missing_comparison_path_ = comparison_path;
    }
    if (comparison_started && pending_layout_)
        return;   // finish_comparison_load() applies it
    if (comparison_started && active_plots().groups.empty())
    {
        auto_plot_after_comparison_ = true;   // so the Auto Plot overlays it
        return;
    }
    apply_pending_layout();
}

void Px4AppShell::apply_pending_layout()
{
    // A restored session layout goes into the active figure now that the log
    // is here, and replaces the automatic auto-plot.
    if (pending_layout_)
    {
        const std::vector<SubplotGroup> layout = std::move(*pending_layout_);
        pending_layout_.reset();
        report_layout(apply_groups(layout));
        // Nothing of it exists in this log: show the usual auto-plot instead
        // of an empty canvas.
        if (active_plots().groups.empty() && pending_live_.empty())
            auto_plot_ulog();
        return;
    }

    // Generate flight-review-style plots on file open, but only into a figure
    // the user has not plotted anything in (other figures keep their groups,
    // now showing the new log's data).
    if (active_plots().groups.empty())
        auto_plot_ulog();
}

void Px4AppShell::finish_comparison_load(LoadJob& job)
{
    const std::string& path = job.path;
    if (!job.ok)
    {
        // The comparison log that was open (if any) stays.
        last_load_ok_    = false;
        last_load_error_ = job.error;
        toasts_->error("Could not open comparison log " + display_name(path),
                       open_failure_reason(path, job.error));
        if (pending_layout_ || std::exchange(auto_plot_after_comparison_, false))
            apply_pending_layout();   // its comparison series are skipped
        return;
    }

    const uint64_t old_generation = comparison_reader_.generation();
    comparison_reader_            = std::move(job.reader);
    comparison_reader_.ensure_generation_above(old_generation);
    last_load_ok_ = true;
    last_load_error_.clear();
    comparison_file_ = path;
    missing_comparison_path_.clear();
    comparison_timeline_ = build_px4_timeline(comparison_reader_);
    comparison_mgr_.load_ulog(comparison_reader_);

    // Its own origin: the restored one when this log has it, else Boot.
    TimeOrigin wanted          = pending_comparison_origin_;
    pending_comparison_origin_ = TimeOrigin::Boot;
    auto offset                = origin_offset_s(comparison_reader_, comparison_timeline_, wanted);
    if (!offset)
    {
        toasts_->warning(std::string("Comparison time origin ") + time_origin_name(wanted)
                         + " is not available in this log; using Boot");
        wanted = TimeOrigin::Boot;
        offset = 0.0;
    }
    comparison_origin_ = wanted;
    comparison_offset_ = *offset;
    ++decor_generation_;

    if (file_panel_)
        file_panel_->set_comparison(&comparison_reader_, &comparison_mgr_, display_name(path));

    // A comparison log that replaces another keeps the series the new one has.
    for (auto& fp : plots_)
        if (!fp->groups.empty())
        {
            reload_groups(*fp, 1);
            sync_figure(*fp, true);
        }
    toasts_->success("Opened comparison log " + display_name(path) + ": "
                     + std::to_string(comparison_reader_.topic_count()) + " topics");
    if (pending_layout_ || std::exchange(auto_plot_after_comparison_, false))
        apply_pending_layout();
}

void Px4AppShell::remove_log_fields(uint8_t log_id)
{
    for (auto& fp : plots_)
    {
        for (auto& group : fp->groups)
        {
            const size_t before = group.fields.size();
            std::erase_if(group.fields,
                          [&](const AutoPlotField& f) { return !f.live && f.log_id == log_id; });
            if (group.fields.size() != before)
                group.style_dirty = true;
        }
        std::erase_if(fp->groups, [](const SubplotGroup& g) { return g.fields.empty(); });
        if (log_id == 0)
        {
            // Fields added straight to the manager are the primary log's.
            for (size_t i = fp->mgr.field_count(); i-- > 0;)
                if (!fp->mgr.fields()[i].live)
                    fp->mgr.remove_field(i);
        }
    }
}

void Px4AppShell::close_comparison_ulog()
{
    if (load_job_ && load_job_->log_id == 1)
        cancel_load();
    pending_comparison_path_.clear();
    missing_comparison_path_.clear();
    pending_comparison_origin_ = TimeOrigin::Boot;
    if (!comparison_reader_.is_open() && comparison_file_.empty())
        return;

    remove_log_fields(1);
    comparison_reader_.close();
    comparison_mgr_.clear();
    comparison_timeline_ = Px4Timeline{};
    comparison_origin_   = TimeOrigin::Boot;
    comparison_offset_   = 0.0;
    comparison_file_.clear();
    ++decor_generation_;
    if (file_panel_)
        file_panel_->set_comparison(nullptr, nullptr, {});
    for (auto& fp : plots_)
        sync_figure(*fp, true);
}

void Px4AppShell::close_ulog()
{
    cancel_load();
    close_comparison_ulog();
    remove_log_fields(0);
    reader_.close();
    timeline_      = Px4Timeline{};
    origin_offset_ = 0.0;   // time_origin_ stays: the next log is judged against it
    last_file_.clear();
    ++decor_generation_;
    if (file_panel_)
        file_panel_->set_time_offset(0.0);
    for (auto& fp : plots_)
        sync_figure(*fp, true);
}

const ULogReader* Px4AppShell::log_reader(uint8_t log_id) const
{
    const ULogReader& r = log_id == 1 ? comparison_reader_ : reader_;
    return r.is_open() ? &r : nullptr;
}

bool Px4AppShell::open_recent(const std::string& path)
{
    std::error_code ec;
    const bool      exists = std::filesystem::exists(path, ec);
    if (!exists)
    {
        recent_.remove(path);
        recent_menu_dirty_ = true;
    }
    // A missing file still goes through the load so the user sees the error.
    const bool started = open_ulog(path);
    return exists && started;
}

void Px4AppShell::clear_recent_files()
{
    recent_.clear();
    recent_menu_dirty_ = true;
}

void Px4AppShell::set_file_chooser(std::function<std::string()> chooser)
{
    file_chooser_ = std::move(chooser);
}

// ---------------------------------------------------------------------------
// auto_plot_ulog
// ---------------------------------------------------------------------------

// Answers "does the open log hold this field?" for resolve_preset_fields().
// topic_fields() lists every field of a topic, so it is asked once per topic.
std::function<bool(const std::string&, uint8_t, const std::string&)> Px4AppShell::log_field_lookup(
    const Px4PlotManager& mgr) const
{
    using Cache = std::map<std::pair<std::string, uint8_t>, std::vector<std::string>>;
    auto cache  = std::make_shared<Cache>();
    return [&mgr, cache](const std::string& topic, uint8_t multi_id, const std::string& path)
    {
        // A formula is a field named by its text: it is there when its operands are.
        if (topic == kFormulaTopic)
            return mgr.has_ulog_field(topic, multi_id, path);
        auto it = cache->find({topic, multi_id});
        if (it == cache->end())
            it = cache->emplace(std::make_pair(topic, multi_id), mgr.topic_fields(topic, multi_id))
                     .first;
        return std::find(it->second.begin(), it->second.end(), path) != it->second.end();
    };
}

// Parses a built-in preset and settles its alternatives against the open log;
// fields the log lacks are dropped.  False when the name is not built in.
bool Px4AppShell::resolve_builtin(FigurePlots&               fp,
                                  const std::string&         name,
                                  std::vector<SubplotGroup>& groups) const
{
    const BuiltinPreset* preset = find_builtin_preset(name);
    if (!preset)
        return false;
    Px4Session  session;
    std::string err;
    if (!session.from_json_text(preset->json, err))
    {
        SPECTRA_LOG_ERROR("px4", "built-in preset {} is damaged: {}", name, err);
        return false;
    }
    groups = std::move(session.groups);
    resolve_preset_fields(groups,
                          log_field_lookup(fp.mgr),
                          /*drop_missing=*/true,
                          {},
                          [&mgr = fp.mgr](const std::string& topic)
                          { return mgr.best_instance(topic); });
    add_comparison_fields(groups);
    return true;
}

void Px4AppShell::add_comparison_fields(std::vector<SubplotGroup>& groups) const
{
    if (!comparison_open())
        return;
    for (const auto& g : groups)
        for (const auto& f : g.fields)
            if (!f.live && f.log_id == 1)
                return;   // the layout says where the comparison log goes
    const auto has_b = log_field_lookup(comparison_mgr_);
    for (auto& g : groups)
    {
        if (g.kind != SubplotKind::Time)
            continue;
        std::vector<AutoPlotField> copies;
        for (const auto& f : g.fields)
        {
            if (f.live || f.log_id != 0)
                continue;
            AutoPlotField b = f;
            b.log_id        = 1;
            b.multi_id      = comparison_mgr_.best_instance(f.topic);
            if (!has_b(b.topic, b.multi_id, b.key().path()))
                continue;
            b.label = cfg_.comparison_label_prefix + f.label;
            b.times.clear();
            b.values.clear();
            copies.push_back(std::move(b));
        }
        g.fields.insert(g.fields.end(),
                        std::make_move_iterator(copies.begin()),
                        std::make_move_iterator(copies.end()));
    }
}

void Px4AppShell::auto_plot_ulog()
{
    if (!reader_.is_open())
        return;

    refresh_figure_targets();
    FigurePlots& fp = active_plots();

    if (!fp.mgr.has_ulog_data())
        fp.mgr.load_ulog(reader_);
    adopt_manager_fields(fp);   // fields added by hand count as plotted

    std::vector<SubplotGroup> groups;
    if (!resolve_builtin(fp, default_preset_name(), groups))
        return;

    for (auto& src : groups)
    {
        SubplotGroup group;
        group.title        = src.title;
        group.ylabel       = src.ylabel;
        group.ylabel_right = src.ylabel_right;
        group.kind         = src.kind;
        group.xlabel       = src.xlabel;
        group.range_from   = src.range_from;
        group.range_to     = src.range_to;

        for (auto& apf : src.fields)
        {
            if (src.kind == SubplotKind::Time && has_key(fp, apf.key()))
                continue;   // already plotted, by hand or by an earlier Auto Plot

            // Extract the field; skip it when the log does not have it.
            std::vector<double> times;
            std::vector<float>  values;
            if (!extract_group_field(fp, apf, times, values))
                continue;
            scale_values(values, apf.scale);
            apf.times  = std::move(times);
            apf.values = std::move(values);

            if (!apf.times.empty())
                group.fields.push_back(std::move(apf));
        }

        if (!group.fields.empty())
            fp.groups.push_back(std::move(group));
    }

    sync_figure(fp, true);
}

// Re-extract every group field from the open log, dropping fields (and then
// groups) the log doesn't have.  Live fields keep following the plot manager.
void Px4AppShell::reload_groups(FigurePlots& fp, uint8_t log_id)
{
    for (auto& group : fp.groups)
    {
        std::vector<AutoPlotField> kept;
        std::vector<size_t>        orig;   // position of each kept field before the reload
        size_t                     index = 0;
        for (auto& apf : group.fields)
        {
            const size_t at = index++;
            if (apf.live || apf.log_id != log_id)
            {
                kept.push_back(std::move(apf));
                orig.push_back(at);
                continue;
            }
            std::vector<double> times;
            std::vector<float>  values;
            if (!extract_group_field(fp, apf, times, values) || times.empty())
                continue;
            scale_values(values, apf.scale);
            apf.times  = std::move(times);
            apf.values = std::move(values);
            kept.push_back(std::move(apf));
            orig.push_back(at);
        }
        if (group.kind == SubplotKind::Trajectory)
            keep_complete_pairs(kept, orig);
        group.derived_dirty = true;   // the samples changed
        if (kept.size() != group.fields.size())
            group.style_dirty = true;
        group.fields = std::move(kept);
    }
    std::erase_if(fp.groups, [](const SubplotGroup& g) { return g.fields.empty(); });

    // Manager fields the new log cannot supply would come back as empty plots.
    if (log_id == 0)
        for (size_t i = fp.mgr.field_count(); i-- > 0;)
        {
            const PlotField& pf = fp.mgr.fields()[i];
            if (!is_live_field(pf) && pf.times.empty())
                fp.mgr.remove_field(i);
        }
}

bool Px4AppShell::extract_group_field(const FigurePlots&   fp,
                                      const AutoPlotField& f,
                                      std::vector<double>& times,
                                      std::vector<float>&  values) const
{
    const Px4PlotManager& src = f.log_id == 1 ? comparison_mgr_ : fp.mgr;
    return src.extract_ulog_field(f.topic, f.field, f.array_idx, f.multi_id, times, values);
}

double Px4AppShell::offset_for_log(uint8_t log_id) const
{
    return log_id == 1 ? (comparison_offset_ + comparison_manual_offset_s_) : origin_offset_;
}

double Px4AppShell::view_offset_for(const std::vector<AutoPlotField>& fields) const
{
    for (const auto& f : fields)
        if (!f.live && f.log_id == 0)
            return origin_offset_;
    for (const auto& f : fields)
        if (!f.live && f.log_id == 1)
            return comparison_offset_ + comparison_manual_offset_s_;
    return 0.0;
}

void Px4AppShell::set_history_window(double seconds)
{
    const double clamped = std::clamp(seconds, 1.0, 3600.0);
    cfg_.time_window_s   = clamped;
    for (auto& fp : plots_)
        fp->mgr.set_time_window(clamped);
    session_dirty_ = true;
}

void Px4AppShell::set_comparison_manual_offset(double offset_s)
{
    if (!std::isfinite(offset_s) || offset_s == comparison_manual_offset_s_)
        return;
    const double prev           = comparison_manual_offset_s_;
    comparison_manual_offset_s_ = offset_s;
    if (comparison_open())
        apply_origins(time_origin_, origin_offset_, comparison_origin_, comparison_offset_);
    if (prev != comparison_manual_offset_s_)
        session_dirty_ = true;
}
bool Px4AppShell::is_live_field(const PlotField& pf) const
{
    // A field whose topic the open log does not hold can only be a live channel
    // (a formula has no topic of its own).
    if (pf.topic == kFormulaTopic)
        return !reader_.is_open();
    return !reader_.is_open() || !reader_.data_for(pf.topic, pf.multi_id);
}

bool Px4AppShell::has_key(const FigurePlots& fp, const SeriesKey& key)
{
    // Spectrum and Trajectory groups read a field without plotting it as a time series.
    for (const auto& group : fp.groups)
        if (group.kind == SubplotKind::Time)
            for (const auto& f : group.fields)
                if (f.key() == key)
                    return true;
    return false;
}

void Px4AppShell::adopt_manager_fields(FigurePlots& fp)
{
    for (const auto& pf : fp.mgr.fields())
    {
        const SeriesKey key{pf.topic, pf.field, pf.array_idx, pf.multi_id};
        if (has_key(fp, key))
            continue;
        const bool live = is_live_field(pf);
        if (!live && pf.times.empty())
            continue;

        AutoPlotField f;
        f.topic     = pf.topic;
        f.field     = pf.field;
        f.array_idx = pf.array_idx;
        f.multi_id  = pf.multi_id;
        f.label     = pf.label;
        f.live      = live;
        if (!live)
        {
            f.times  = pf.times;
            f.values = pf.values;
        }

        SubplotGroup group;
        group.title  = pf.label;
        group.ylabel = "value";
        group.fields.push_back(std::move(f));
        fp.groups.push_back(std::move(group));
    }
}

// ---------------------------------------------------------------------------
// Session and layout presets
// ---------------------------------------------------------------------------

namespace
{

// A field as the session stores it: keys, label, scale; no samples.
AutoPlotField key_only(const AutoPlotField& f)
{
    AutoPlotField out;
    out.topic      = f.topic;
    out.field      = f.field;
    out.array_idx  = f.array_idx;
    out.multi_id   = f.multi_id;
    out.log_id     = f.log_id;
    out.label      = f.label;
    out.scale      = f.scale;
    out.live       = f.live;
    out.right_axis = f.right_axis;
    return out;
}

// True when some field of `groups` is read from a log (not from MAVLink).
bool has_log_fields(const std::vector<SubplotGroup>& groups)
{
    return std::any_of(groups.begin(),
                       groups.end(),
                       [](const SubplotGroup& g)
                       {
                           return std::any_of(g.fields.begin(),
                                              g.fields.end(),
                                              [](const AutoPlotField& f) { return !f.live; });
                       });
}

}   // namespace

Px4Session Px4AppShell::capture_session() const
{
    Px4Session s;
    s.last_file         = last_file_;
    s.link_x            = link_x_;
    s.show_flight_modes = show_modes_;
    s.show_events       = show_events_;
    s.history_window_s  = cfg_.time_window_s;
    s.time_origin       = time_origin_;
    s.link              = live_link().to_string();
    s.send_heartbeat    = bridge_.send_heartbeat();
    s.rate_requests     = bridge_.rate_requests_allowed();
    if (load_job_ && load_job_->log_id == 1)
        s.comparison_file = load_job_->path;   // still loading: it comes back next time
    else if (!comparison_file_.empty())
        s.comparison_file = comparison_file_;
    else
        s.comparison_file = pending_comparison_path_;
    s.comparison_time_origin = comparison_open() ? comparison_origin_ : pending_comparison_origin_;
    s.comparison_manual_offset_s = comparison_manual_offset_s_;
    for (const auto& g : active_plots().groups)
    {
        SubplotGroup out;
        out.title        = g.title;
        out.ylabel       = g.ylabel;
        out.ylabel_right = g.ylabel_right;
        out.kind         = g.kind;
        out.xlabel       = g.xlabel;
        out.range_from   = g.range_from;
        out.range_to     = g.range_to;
        for (const auto& f : g.fields)
            out.fields.push_back(key_only(f));
        // Live fields still waiting for a bridge rejoin the subplot they came from.
        for (const auto& p : pending_live_)
            if (g.id != 0 && p.id == g.id)
                for (const auto& f : p.fields)
                    out.fields.push_back(key_only(f));
        s.groups.push_back(std::move(out));
    }
    // Deferred live fields of a subplot that has no log part stay in the session.
    for (const auto& p : pending_live_)
    {
        const bool joined = p.id != 0
                            && std::any_of(active_plots().groups.begin(),
                                           active_plots().groups.end(),
                                           [&](const SubplotGroup& g) { return g.id == p.id; });
        if (!joined)
            s.groups.push_back(p);
    }
    return s;
}

std::string Px4AppShell::session_signature() const
{
    std::string sig =
        std::string(link_x_ ? "x" : "-") + "|" + std::to_string(cfg_.time_window_s) + "|"
        + last_file_ + "|" + live_link().to_string() + (bridge_.send_heartbeat() ? "|h" : "|-")
        + (bridge_.rate_requests_allowed() ? "r|" : "-|") + time_origin_key(time_origin_) + "|"
        + comparison_file_ + "|" + time_origin_key(comparison_origin_);
    for (const auto& g : active_plots().groups)
    {
        sig +=
            "\n" + g.title + "\t" + g.ylabel + "\t" + subplot_kind_name(g.kind) + "\t" + g.xlabel;
        for (const auto& f : g.fields)
            sig += "\n" + f.topic + "/" + std::to_string(f.multi_id) + "/" + f.key().path() + "/"
                   + f.label + "/" + std::to_string(f.scale) + (f.live ? "/L" : "")
                   + (f.log_id != 0 ? "/B" : "") + (f.right_axis ? "/R" : "");
    }
    return sig;
}

bool Px4AppShell::save_session()
{
    if (cfg_.session_path.empty())
        return false;
    if (pending_layout_)
    {
        // The restored layout has not been applied yet; the file still holds it.
        last_session_error_ = "session restore pending";
        return false;
    }
    std::string err;
    const bool  ok      = capture_session().save(cfg_.session_path, err);
    last_session_error_ = ok ? std::string() : err;
    if (!ok)
        SPECTRA_LOG_WARN("px4", "could not save session: {}", err);
    session_sig_   = session_signature();
    last_autosave_ = std::chrono::steady_clock::now();
    return ok;
}

void Px4AppShell::autosave_session()
{
    if (cfg_.session_path.empty() || pending_layout_)
        return;
    if (session_signature() == session_sig_)
        return;
    const std::chrono::duration<double> since = std::chrono::steady_clock::now() - last_autosave_;
    if (since.count() < autosave_interval_s_)
        return;   // changed again soon after a save: the next poll after the interval writes it
    save_session();
}

bool Px4AppShell::restore_session()
{
    session_sig_ = session_signature();
    if (cfg_.session_path.empty())
        return false;
    std::error_code ec;
    if (!std::filesystem::exists(cfg_.session_path, ec))
        return false;   // first launch

    Px4Session  s;
    std::string err;
    if (!s.load(cfg_.session_path, err))
    {
        last_session_error_ = err;
        SPECTRA_LOG_WARN("px4", "session ignored: {}", err);
        toasts_->warning("Session not restored", err);
        return false;
    }
    last_session_error_.clear();

    link_x_                     = s.link_x;
    show_modes_                 = s.show_flight_modes;
    show_events_                = s.show_events;
    comparison_manual_offset_s_ = s.comparison_manual_offset_s;
    if (!cfg_.window_from_cli)
    {
        cfg_.time_window_s = s.history_window_s;
        for (auto& fp : plots_)
            fp->mgr.set_time_window(cfg_.time_window_s);
    }
    // The last link is offered again, not opened.
    std::string link_error;
    if (const auto link = parse_mavlink_endpoint(s.link, link_error);
        link && !cfg_.link && !cfg_.port_from_cli)
    {
        cfg_.link = *link;
        if (link->type == MavlinkLinkType::UdpListen)
            cfg_.port = link->port;
        if (live_panel_)
            live_panel_->set_link(*link);
    }
    if (!cfg_.send_heartbeat_from_cli)
        bridge_.set_send_heartbeat(s.send_heartbeat);
    if (!cfg_.rate_requests_from_cli)
        bridge_.set_rate_requests_allowed(s.rate_requests);

    // The origin comes back with the log (finish_load checks the log has it).
    if (reader_.is_open())
        set_time_origin(s.time_origin);
    else
        time_origin_ = s.time_origin;
    pending_comparison_path_   = s.comparison_file;
    pending_comparison_origin_ = s.comparison_time_origin;
    if (!s.groups.empty())
    {
        // A layout of log fields waits for its log; one of live fields only
        // needs a bridge, which restore_pending_live() waits for.
        if (has_log_fields(s.groups))
            pending_layout_ = std::move(s.groups);
        else
            apply_groups(s.groups);
    }

    // The log of the last session comes back only when it is still there; a
    // file given on the command line replaces it (and gets the groups).
    if (cfg_.ulog_file.empty() && !s.last_file.empty() && std::filesystem::exists(s.last_file, ec))
        open_ulog(s.last_file);

    session_sig_ = session_signature();
    return true;
}

void Px4AppShell::report_layout(const LayoutResult& r)
{
    last_layout_ = r;
    if (r.missing > 0)
        toasts_->warning(std::to_string(r.missing) + " of " + std::to_string(r.total)
                         + " signals not in this log");
}

Px4AppShell::LayoutResult Px4AppShell::apply_groups(const std::vector<SubplotGroup>& groups)
{
    LayoutResult result;
    size_t       skipped_comparison = 0;
    refresh_figure_targets();
    FigurePlots& fp = active_plots();

    // Start from an empty figure, as Close All Plots does.
    fp.groups.clear();
    unlink_axes(fp);
    fp.mgr.clear();
    if (reader_.is_open())
        fp.mgr.load_ulog(reader_);
    pending_live_.clear();

    for (const auto& src : groups)
    {
        SubplotGroup group;
        group.title                 = src.title;
        group.ylabel                = src.ylabel;
        group.ylabel_right          = src.ylabel_right;
        group.kind                  = src.kind;
        group.xlabel                = src.xlabel;
        group.range_from            = src.range_from;
        group.range_to              = src.range_to;
        const bool          is_time = src.kind == SubplotKind::Time;
        std::vector<size_t> orig;   // position in `src` of each field kept in `group`
        size_t              src_index = 0;
        SubplotGroup        live_group;
        live_group.title        = src.title;
        live_group.ylabel       = src.ylabel;
        live_group.ylabel_right = src.ylabel_right;
        const uint64_t gid      = next_group_id_++;

        for (const auto& f : src.fields)
        {
            const size_t  at  = src_index++;
            AutoPlotField apf = key_only(f);
            if (apf.live && !is_time)
                continue;   // a spectrum / trajectory is made from logged samples only
            if (apf.live)
            {
                apf.multi_id = 0;   // MAVLink channels have no instances
                apf.log_id   = 0;
                live_group.fields.push_back(std::move(apf));
                continue;
            }
            if (apf.log_id == 1 && !comparison_open())
            {
                ++skipped_comparison;   // reported once below, not as missing signals
                continue;
            }
            ++result.total;
            const SeriesKey key = apf.key();
            const bool      duplicate =
                is_time
                && (has_key(fp, key)
                    || std::any_of(group.fields.begin(),
                                   group.fields.end(),
                                   [&](const AutoPlotField& g) { return g.key() == key; }));
            if (duplicate)
            {
                --result.total;
                continue;
            }
            std::vector<double> times;
            std::vector<float>  values;
            if (!extract_group_field(fp, apf, times, values) || times.empty())
            {
                ++result.missing;
                continue;
            }
            scale_values(values, apf.scale);
            apf.times  = std::move(times);
            apf.values = std::move(values);
            group.fields.push_back(std::move(apf));
            orig.push_back(at);
            ++result.applied;
        }
        // A trajectory track needs both of its fields.
        if (src.kind == SubplotKind::Trajectory)
            keep_complete_pairs(group.fields, orig);
        if (!live_group.fields.empty() && !group.fields.empty())
        {
            group.id      = gid;
            live_group.id = gid;
        }
        if (!group.fields.empty())
            fp.groups.push_back(std::move(group));
        if (!live_group.fields.empty())
            pending_live_.push_back(std::move(live_group));
    }

    if (skipped_comparison > 0)
    {
        const std::string why = missing_comparison_path_.empty()
                                    ? std::string("No comparison log is open")
                                    : std::string("The comparison log ")
                                          + display_name(missing_comparison_path_)
                                          + " was not found";
        toasts_->warning("Comparison log not available",
                         why + "; " + std::to_string(skipped_comparison) + " series skipped");
        missing_comparison_path_.clear();
    }

    restore_pending_live();
    sync_figure(fp, true);
    return result;
}

// Live fields of a restored layout are added once there is a bridge to feed
// them; until then they wait (and stay in the saved session).
void Px4AppShell::restore_pending_live()
{
    if (pending_live_.empty() || !bridge_.is_connected())
        return;
    FigurePlots& fp = active_plots();
    for (auto& src : pending_live_)
    {
        SubplotGroup group;
        group.title        = src.title;
        group.ylabel       = src.ylabel;
        group.ylabel_right = src.ylabel_right;
        for (auto& f : src.fields)
        {
            if (has_key(fp, f.key()))
                continue;
            fp.mgr.add_live_field(f.topic, f.key().path());
            group.fields.push_back(std::move(f));
        }
        if (group.fields.empty())
            continue;
        // Back into the subplot this group was split from, when it is still there.
        auto home = src.id == 0
                        ? fp.groups.end()
                        : std::find_if(fp.groups.begin(),
                                       fp.groups.end(),
                                       [&](const SubplotGroup& g) { return g.id == src.id; });
        if (home != fp.groups.end())
        {
            for (auto& f : group.fields)
                home->fields.push_back(std::move(f));
            home->style_dirty = true;
        }
        else
        {
            group.id = 0;
            fp.groups.push_back(std::move(group));
        }
    }
    pending_live_.clear();
    sync_figure(fp, true);
}

std::string Px4AppShell::sanitize_preset_name(const std::string& name)
{
    std::string out;
    for (const char ch : name)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c >= 0x80 || c == ' ' || c == '-' || c == '_' || c == '.')
            out += ch;
        else if (c >= 0x20)
            out += '_';
    }
    const auto keep = [](char c) { return c != ' ' && c != '.'; };
    const auto b    = std::find_if(out.begin(), out.end(), keep);
    const auto e    = std::find_if(out.rbegin(), out.rend(), keep).base();
    if (b >= e)
        return {};
    out = std::string(b, e);
    if (out.size() > 64)
        out.resize(64);
    return out;
}

bool Px4AppShell::save_preset(const std::string& name)
{
    if (cfg_.presets_dir.empty())
        return false;
    const std::string clean = sanitize_preset_name(name);
    if (clean.empty())
    {
        toasts_->warning("Enter a name for the preset");
        return false;
    }
    Px4Session s = capture_session();
    if (s.groups.empty())
    {
        toasts_->warning("Nothing to save", "Plot something first.");
        return false;
    }
    s.last_file.clear();   // a preset is a layout, not a log
    s.link.clear();

    std::string err;
    const auto  path = std::filesystem::path(cfg_.presets_dir) / (clean + ".json");
    if (!s.save(path.string(), err))
    {
        toasts_->error("Could not save preset " + clean, err);
        return false;
    }
    presets_menu_dirty_ = true;
    toasts_->success("Saved preset " + clean);
    return true;
}

Px4UlogBindingProvider& Px4AppShell::ulog_binding_provider()
{
    if (!ulog_binding_)
        ulog_binding_ = std::make_unique<Px4UlogBindingProvider>(
            [this]() -> const Px4PlotManager*
            {
                if (!reader_.is_open() || plots_.empty())
                    return nullptr;
                Px4PlotManager& mgr = plots_.front()->mgr;
                if (!mgr.has_ulog_data())
                    mgr.load_ulog(reader_);
                return &mgr;
            });
    return *ulog_binding_;
}

bool Px4AppShell::apply_preset(const std::string& name)
{
    if (cfg_.presets_dir.empty())
        return false;
    const std::string clean = sanitize_preset_name(name);
    const auto        path  = std::filesystem::path(cfg_.presets_dir) / (clean + ".json");
    Px4Session        s;
    std::string       err;
    if (clean.empty() || !s.load(path.string(), err))
    {
        toasts_->error("Could not load preset " + name, err);
        return false;
    }
    if (has_log_fields(s.groups) && !reader_.is_open())
    {
        toasts_->warning("Open a ULog first", "Preset " + clean + " plots fields of a log.");
        return false;
    }
    if (reader_.is_open() && has_log_fields(s.groups))
    {
        // Settle "any_of" alternatives; fields the log lacks stay and are counted.
        refresh_figure_targets();
        FigurePlots& fp = active_plots();
        if (!fp.mgr.has_ulog_data())
            fp.mgr.load_ulog(reader_);
        // Each field is looked up in the log it is read from.
        const bool has_comparison = comparison_open();
        if (resolve_preset_fields(
                s.groups,
                log_field_lookup(fp.mgr),
                /*drop_missing=*/false,
                has_comparison ? log_field_lookup(comparison_mgr_)
                               : HasFieldFn([](const std::string&, uint8_t, const std::string&)
                                            { return false; }),
                [&mgr = fp.mgr](const std::string& topic) { return mgr.best_instance(topic); },
                [this](const std::string& topic)
                { return comparison_open() ? comparison_mgr_.best_instance(topic) : uint8_t{0}; })
            == 0)
        {
            toasts_->warning("Preset " + clean + ": no signals in this log",
                             "None of its signals are in the open log; the plots are unchanged.");
            return false;
        }
        add_comparison_fields(s.groups);
    }
    pending_layout_.reset();   // a preset the user picked beats a layout still waiting
    set_link_x(s.link_x);
    report_layout(apply_groups(s.groups));
    return true;
}

bool Px4AppShell::apply_builtin_preset(const std::string& name)
{
    if (!find_builtin_preset(name))
    {
        toasts_->error("Unknown preset " + name);
        return false;
    }
    if (!reader_.is_open())
    {
        toasts_->warning("Open a ULog first", "Preset " + name + " plots fields of a log.");
        return false;
    }
    refresh_figure_targets();
    FigurePlots& fp = active_plots();
    if (!fp.mgr.has_ulog_data())
        fp.mgr.load_ulog(reader_);

    std::vector<SubplotGroup> groups;
    if (!resolve_builtin(fp, name, groups))
        return false;
    if (groups.empty())
    {
        toasts_->warning("Preset " + name + ": no signals in this log",
                         "None of its signals are in the open log; the plots are unchanged.");
        return false;
    }
    pending_layout_.reset();   // the Link X choice is the user's, not the preset's
    // Fields the log lacks were dropped above, so a partly matching preset is
    // not reported as missing signals.
    last_layout_ = apply_groups(groups);
    return true;
}

std::vector<std::string> Px4AppShell::list_presets() const
{
    return list_preset_files(cfg_.presets_dir);
}

bool Px4AppShell::rename_preset(const std::string& from, const std::string& to)
{
    if (cfg_.presets_dir.empty())
        return false;
    const std::string clean = sanitize_preset_name(to);
    if (clean.empty())
    {
        toasts_->warning("Enter a new name for the preset");
        return false;
    }
    if (clean == from)
        return true;
    const auto names = list_presets();
    if (std::find(names.begin(), names.end(), clean) != names.end())
    {
        toasts_->warning("Preset " + clean + " already exists", "Pick another name.");
        return false;
    }
    const std::filesystem::path dir(cfg_.presets_dir);
    std::error_code             ec;
    std::filesystem::rename(dir / (from + ".json"), dir / (clean + ".json"), ec);
    if (ec)
    {
        toasts_->error("Could not rename preset " + from, ec.message());
        return false;
    }
    presets_menu_dirty_ = true;
    presets_seen_       = list_presets();
    toasts_->success("Renamed preset " + from + " to " + clean);
    return true;
}

bool Px4AppShell::rescan_presets()
{
    std::vector<std::string> names = list_presets();
    if (names == presets_seen_)
        return false;
    presets_seen_       = std::move(names);
    presets_menu_dirty_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// close_all_plots
// ---------------------------------------------------------------------------

void Px4AppShell::close_all_plots()
{
    refresh_figure_targets();
    FigurePlots& fp = active_plots();
    // An undo step brings the layout back (QA S7-17: it was lost for good).
    if (undo_mgr_ && !fp.groups.empty())
    {
        std::vector<SubplotGroup> before = capture_session().groups;
        spectra::Figure*          fig    = fp.figure;
        spectra::UndoAction       step;
        step.description = "Close All Plots";
        step.owner       = this;
        step.undo_fn     = [this, fig, before]()
        {
            refresh_figure_targets();
            if (active_plots().figure != fig)
            {
                toasts_->warning("Close All Plots was not undone",
                                 "Its figure is no longer the active one.");
                return;
            }
            pending_layout_.reset();
            report_layout(apply_groups(before));
        };
        step.redo_fn = [this, fig]()
        {
            refresh_figure_targets();
            if (active_plots().figure != fig)
                return;
            spectra::UndoManager* mgr = std::exchange(undo_mgr_, nullptr);   // no new step
            close_all_plots();
            undo_mgr_ = mgr;
        };
        undo_mgr_->push(std::move(step));
    }
    fp.groups.clear();
    unlink_axes(fp);
    fp.mgr.clear();
    if (reader_.is_open())
        fp.mgr.load_ulog(reader_);
    sync_figure(fp, true);
}

bool Px4AppShell::empty_state_visible() const
{
    if (reader_.is_open() || bridge_.is_connected())
        return false;
    return std::none_of(plots_.begin(),
                        plots_.end(),
                        [](const auto& fp)
                        { return !fp->groups.empty() || fp->mgr.field_count() > 0; });
}

// ---------------------------------------------------------------------------
// Figure targets — one plot set per figure (new figures, split panes).
// ---------------------------------------------------------------------------

void Px4AppShell::set_canvas_figure(spectra::Figure* fig)
{
    FigurePlots& primary  = *plots_.front();
    primary.figure        = fig;
    primary.id            = spectra::INVALID_FIGURE_ID;
    primary.last_revision = static_cast<uint64_t>(-1);
    refresh_figure_targets();
}

void Px4AppShell::set_figure_source(spectra::FigureRegistry*           registry,
                                    std::function<spectra::FigureId()> active_figure)
{
    figure_registry_  = registry;
    active_figure_fn_ = std::move(active_figure);
    refresh_figure_targets();
}

void Px4AppShell::set_figure_hit_test(std::function<spectra::FigureId(float, float)> figure_at)
{
    figure_at_fn_ = std::move(figure_at);
}

Px4AppShell::FigurePlots* Px4AppShell::plots_for(spectra::Figure* fig)
{
    if (!fig)
        return nullptr;
    for (auto& fp : plots_)
        if (fp->figure == fig)
            return fp.get();
    if (!figure_registry_)
        return nullptr;
    const spectra::FigureId id = figure_registry_->find_id(fig);
    if (figure_registry_->get(id) != fig)
        return nullptr;
    plots_.push_back(make_figure_plots(fig, id));
    return plots_.back().get();
}

bool Px4AppShell::drop_field(const Px4FieldDragPayload& payload,
                             spectra::Figure*           figure,
                             int                        axes_index)
{
    refresh_figure_targets();
    FigurePlots* fp = figure ? plots_for(figure) : &active_plots();
    if (!fp)
    {
        toasts_->warning("Cannot plot here", "That figure is not available for PX4 fields.");
        return false;
    }

    // The payload buffers are always NUL-terminated.
    const std::string topic(payload.topic);
    const std::string field(payload.field);
    if (topic.empty())
        return false;

    // Which log the field is read from (a payload without an id is the primary
    // log's; live channels have no log).
    const uint8_t log_id = payload.live ? 0 : (payload.log_id >= 1 ? 1 : 0);
    if (log_id == 1 && !comparison_open())
    {
        toasts_->warning("No comparison log is open", topic);
        return false;
    }
    const Px4PlotManager& src_mgr      = log_id == 1 ? comparison_mgr_ : fp->mgr;
    const ULogReader&     src_reader   = log_id == 1 ? comparison_reader_ : reader_;
    const std::string     label_prefix = log_id == 1 ? cfg_.comparison_label_prefix : std::string();

    // Expand the drop to the fields it names: one field, or a whole topic.
    std::vector<FieldKey> keys;
    if (!field.empty())
        keys.push_back({field, payload.array_idx});
    else if (payload.live)
    {
        if (auto latest = bridge_.channel_latest(topic))
            for (const auto& f : latest->fields)
                keys.push_back({std::string(f.name), -1});
    }
    else
    {
        // topic_fields() lists full paths ("q[2]", "pos.x"); they plot as-is.
        for (const auto& k : src_mgr.topic_fields(topic, payload.multi_id))
            keys.push_back({k, -1});
    }
    if (keys.empty())
    {
        toasts_->warning("Nothing to plot", "Topic " + topic + " has no fields in this source.");
        return false;
    }

    if (!payload.live && !src_reader.data_for(topic, payload.multi_id))
    {
        toasts_->warning("Topic not in the open log", topic);
        return false;
    }

    // The fields this drop adds; one that is already plotted is not added twice.
    std::vector<AutoPlotField> fresh;
    bool                       already_plotted = false;
    for (const auto& k : keys)
    {
        AutoPlotField apf;
        apf.topic     = topic;
        apf.field     = k.name;
        apf.array_idx = k.array_idx;
        apf.multi_id  = payload.multi_id;
        apf.live      = payload.live;
        apf.log_id    = log_id;
        apf.label     = label_prefix
                    + px4_default_field_label(
                        topic,
                        k.name + (k.array_idx >= 0 ? "[" + std::to_string(k.array_idx) + "]" : ""),
                        payload.live ? uint8_t{0} : payload.multi_id);
        if (has_key(*fp, apf.key()))
        {
            already_plotted = true;
            continue;
        }
        if (payload.live)
        {
            // Live samples arrive through the plot manager.
            const auto& mf    = fp->mgr.fields();
            const bool  known = std::any_of(
                mf.begin(),
                mf.end(),
                [&](const PlotField& pf)
                { return SeriesKey{pf.topic, pf.field, pf.array_idx, pf.multi_id} == apf.key(); });
            if (!known)
                fp->mgr.add_live_field(topic, k.name);
        }
        else
        {
            std::vector<double> times;
            std::vector<float>  values;
            if (!src_mgr.extract_ulog_field(topic,
                                            k.name,
                                            k.array_idx,
                                            payload.multi_id,
                                            times,
                                            values)
                || times.empty())
                continue;
            apf.times  = std::move(times);
            apf.values = std::move(values);
        }
        fresh.push_back(std::move(apf));
    }
    if (fresh.empty())
    {
        if (already_plotted)
        {
            // Name the series that holds it: a field may be on the plot under
            // another name ("altitude (-z)" is local position z, negated).
            std::string as;
            if (keys.size() == 1)
            {
                AutoPlotField probe;
                probe.topic     = topic;
                probe.field     = keys.front().name;
                probe.array_idx = keys.front().array_idx;
                probe.multi_id  = payload.multi_id;
                probe.log_id    = log_id;
                for (const auto& group : fp->groups)
                    if (group.kind == SubplotKind::Time)
                        for (const auto& f : group.fields)
                            if (as.empty() && f.key() == probe.key())
                                as = f.label;
            }
            if (!as.empty() && keys.size() == 1)
                toasts_->warning(
                    "Already plotted",
                    topic + "." + keys.front().name + " is in this figure as \"" + as + "\".");
            else
                toasts_->warning("Already plotted", topic + " is already in this figure.");
        }
        else
            toasts_->warning("Nothing to plot", topic + " has no plottable samples in this log.");
        return false;
    }

    // A trajectory takes its fields in X / Y pairs and a spectrogram shows one field, so a drop
    // on them makes a subplot of its own.
    if (axes_index >= 0 && static_cast<size_t>(axes_index) < fp->groups.size())
    {
        const SubplotKind kind = fp->groups[static_cast<size_t>(axes_index)].kind;
        if (kind == SubplotKind::Trajectory || kind == SubplotKind::Spectrogram)
            axes_index = -1;
    }
    if (axes_index >= 0 && static_cast<size_t>(axes_index) < fp->groups.size())
    {
        // Dropped on a subplot: the fields join its group.
        auto& group = fp->groups[static_cast<size_t>(axes_index)];
        for (auto& f : fresh)
            group.fields.push_back(std::move(f));
        group.style_dirty = true;
    }
    else
    {
        // A double-click or a drop on empty canvas: a new subplot at the bottom.
        SubplotGroup group;
        group.title  = fresh.size() == 1 ? fresh.front().label : topic;
        group.ylabel = fresh.size() == 1 ? fresh.front().label : "value";
        group.fields = std::move(fresh);
        fp->groups.push_back(std::move(group));
    }
    sync_figure(*fp, true);
    return true;
}

void Px4AppShell::select_subplot(spectra::Figure* figure, int axes_index)
{
    selected_figure_ = axes_index >= 0 ? figure : nullptr;
    selected_axes_   = axes_index >= 0 && figure ? axes_index : -1;
}

int Px4AppShell::selected_subplot()
{
    refresh_figure_targets();
    const FigurePlots& fp = active_plots();
    if (selected_axes_ < 0 || !fp.figure || fp.figure != selected_figure_
        || static_cast<size_t>(selected_axes_) >= fp.groups.size())
        return -1;
    return selected_axes_;
}

bool Px4AppShell::activate_field(const Px4FieldDragPayload& payload, bool new_subplot)
{
    const int target = new_subplot ? -1 : selected_subplot();
    return drop_field(payload, nullptr, target);
}

bool Px4AppShell::add_formula(const std::string& label,
                              const std::string& expression,
                              std::string&       error)
{
    error.clear();
    if (!reader_.is_open())
    {
        error = "Open a ULog first";
        return false;
    }
    const size_t first = expression.find_first_not_of(" \t");
    if (first == std::string::npos)
    {
        error = "Enter a formula";
        return false;
    }
    const size_t last = expression.find_last_not_of(" \t");

    refresh_figure_targets();
    FigurePlots& fp = active_plots();
    if (!fp.mgr.has_ulog_data())
        fp.mgr.load_ulog(reader_);

    AutoPlotField apf;
    apf.topic = kFormulaTopic;
    apf.field = expression.substr(first, last - first + 1);
    // Without a label the title, Y label and legend name the fields, not the whole
    // "topic.field" text that does not fit (QA S7-12).
    apf.label = label.empty() ? formula_short_label(apf.field) : label;
    if (has_key(fp, apf.key()))
    {
        error = "This formula is already plotted";
        return false;
    }
    if (!fp.mgr.evaluate_formula_text(apf.field, apf.times, apf.values, error))
        return false;

    SubplotGroup group;
    group.title  = apf.label;
    group.ylabel = apf.label;
    group.fields.push_back(std::move(apf));
    fp.groups.push_back(std::move(group));
    sync_figure(fp, true);
    return true;
}

spectra::Figure* Px4AppShell::target_figure() const
{
    return active_plots().figure;
}

std::unique_ptr<Px4AppShell::FigurePlots> Px4AppShell::make_figure_plots(spectra::Figure*  fig,
                                                                         spectra::FigureId id)
{
    auto fp    = std::make_unique<FigurePlots>();
    fp->figure = fig;
    fp->id     = id;
    fp->mgr.set_time_window(cfg_.time_window_s);
    if (reader_.is_open())
        fp->mgr.load_ulog(reader_);
    fp->mgr.set_bridge(&bridge_);
    return fp;
}

void Px4AppShell::refresh_figure_targets()
{
    const Px4PlotManager* prev_mgr = &active_plots().mgr;

    if (figure_registry_)
    {
        // Learn the canvas figure's id, then drop plot sets of closed figures.
        FigurePlots& primary = *plots_.front();
        if (primary.id == spectra::INVALID_FIGURE_ID && primary.figure)
        {
            const spectra::FigureId id = figure_registry_->find_id(primary.figure);
            if (figure_registry_->get(id) == primary.figure)
                primary.id = id;
        }
        for (auto& fp : plots_)
            if (fp->id != spectra::INVALID_FIGURE_ID)
                fp->figure = figure_registry_->get(fp->id);
        // The canvas figure's set always stays (empty state, panels); a
        // closed canvas figure just stops being drawn into.
        for (size_t i = 1; i < plots_.size(); ++i)
            if (plots_[i]->figure == nullptr)
                unlink_axes(*plots_[i]);
        plots_.erase(std::remove_if(plots_.begin() + 1,
                                    plots_.end(),
                                    [](const auto& fp) { return fp->figure == nullptr; }),
                     plots_.end());

        active_plots_ = 0;
        const spectra::FigureId active =
            active_figure_fn_ ? active_figure_fn_() : spectra::INVALID_FIGURE_ID;
        spectra::Figure* active_fig =
            active != spectra::INVALID_FIGURE_ID ? figure_registry_->get(active) : nullptr;
        if (active_fig)
        {
            auto it = std::find_if(plots_.begin(),
                                   plots_.end(),
                                   [&](const auto& fp) { return fp->figure == active_fig; });
            if (it == plots_.end())
            {
                plots_.push_back(make_figure_plots(active_fig, active));
                it = plots_.end() - 1;
            }
            active_plots_ = static_cast<size_t>(it - plots_.begin());
        }
    }
    else
    {
        active_plots_ = 0;
    }

    // Panels add fields to (and list them from) the active figure's set.
    Px4PlotManager* mgr = &active_plots().mgr;
    if (mgr != prev_mgr)
    {
        if (file_panel_)
            file_panel_->set_topic_lister(*mgr);
        if (live_panel_)
            live_panel_->set_plot_manager(*mgr);
    }
}

void Px4AppShell::sync_canvas_figure(bool force)
{
    for (auto& fp : plots_)
        sync_figure(*fp, force);
}

void Px4AppShell::sync_figure(FigurePlots& fp, bool force)
{
    spectra::Figure* fig = fp.figure;
    if (!fig)
        return;

    if (!fp.primary && fp.groups.empty() && fp.mgr.field_count() == 0
        && fp.last_revision == static_cast<uint64_t>(-1))
        return;   // a new figure keeps its own (empty) axes until something is plotted

    if (fp.primary && empty_state_visible())
    {
        // Nothing to plot: drop all axes so the canvas shows the empty state
        // rather than a meaningless 0-1 grid.
        if (!fig->axes().empty())
        {
            rebuild_figure_axes(fp, 1, 1);
            fig->legend().visible = false;
        }
        fp.last_revision = static_cast<uint64_t>(-1);
        return;
    }

    adopt_manager_fields(fp);
    sync_groups(fp, force);
}

// ---------------------------------------------------------------------------
// rebuild_figure_axes — safely reset figure to a fresh rows×cols grid.
// ---------------------------------------------------------------------------

void Px4AppShell::unlink_axes(FigurePlots& fp)
{
    if (fp.link_group)
    {
        link_mgr_->remove_group(*fp.link_group);
        fp.link_group.reset();
    }
}

// Link every auto-plot subplot in X (when enabled and there are two or more).
void Px4AppShell::apply_axis_links(FigurePlots& fp)
{
    unlink_axes(fp);
    if (!link_x_ || fp.groups.empty() || !fp.figure || fp.figure->axes_mut().size() < 2)
        return;
    // Only the subplots over time share an X range (not spectra or trajectories).
    auto&  axes        = fp.figure->axes_mut();
    size_t time_axes   = 0;
    auto   is_time_idx = [&](size_t i)
    { return i >= fp.groups.size() || has_time_axis(fp.groups[i].kind); };
    for (size_t i = 0; i < axes.size(); ++i)
        if (axes[i] && is_time_idx(i))
            ++time_axes;
    if (time_axes < 2)
        return;
    const auto id = link_mgr_->create_group("px4 time", spectra::LinkAxis::X);
    for (size_t i = 0; i < axes.size(); ++i)
        if (axes[i] && is_time_idx(i))
            link_mgr_->add_to_group(id, axes[i].get());
    fp.link_group = id;
}

void Px4AppShell::set_toast_queue(spectra::ui::ToastQueue* queue)
{
    toasts_ = queue ? queue : &own_toasts_;
    if (!queue)
        return;
    // Opening the log of the command line came before the window.
    for (const auto& t : own_toasts_.toasts())
        queue->push(t.kind, t.title, t.detail);
    own_toasts_.clear();
}

void Px4AppShell::set_axis_link_manager(spectra::AxisLinkManager* mgr)
{
    if (!mgr)
    {
        // The window's manager is gone (or going): forget it without touching it.
        for (auto& fp : plots_)
            fp->link_group.reset();
        link_mgr_ = &own_link_mgr_;
        return;
    }
    for (auto& fp : plots_)
        unlink_axes(*fp);
    link_mgr_ = mgr;
    for (auto& fp : plots_)
        apply_axis_links(*fp);
}

void Px4AppShell::set_follow_live(bool on)
{
    follow_live_ = on;
    for (auto& fp : plots_)
        fp->follow_valid = false;   // re-applied on the next sync
}

void Px4AppShell::set_link_x(bool on)
{
    link_x_ = on;
    for (auto& fp : plots_)
        apply_axis_links(*fp);
}

void Px4AppShell::rebuild_figure_axes(FigurePlots& fp, int rows, int cols)
{
    unlink_axes(fp);
    spectra::Figure* fig = fp.figure;
    // Clear all existing series (GPU-safe deferred cleanup).
    for (auto& ax : fig->axes_mut())
        if (ax)
            ax->clear_series();

    // Drop the axes vector and reset the grid.
    fig->axes_mut().clear();
    fig->set_grid(rows, cols);
    fp.owned.clear();   // the series went with the axes
    fp.derived_drawn.clear();
    fp.decor.clear();
    fp.placeholder_styled = false;
    fp.last_revision      = static_cast<uint64_t>(-1);
}

std::pair<int, int> Px4AppShell::auto_plot_grid(int num_groups)
{
    return px4_auto_plot_grid(num_groups);
}

// ---------------------------------------------------------------------------
// sync_groups — one subplot per group; series are created, updated and removed
// only through the ownership list, so a series the user (or a transform) added
// to an axes is never touched.
// ---------------------------------------------------------------------------

namespace
{

bool figure_holds(const spectra::Figure& fig, const spectra::Series* s)
{
    for (const auto& axp : fig.axes())
        if (axp && axes_hold(*axp, s))
            return true;
    return false;
}

// Removes `s` from whichever axes of `fig` holds it (no-op when none does).
void remove_series_anywhere(spectra::Figure& fig, const spectra::Series* s)
{
    for (auto& axp : fig.axes_mut())
    {
        if (!axp)
            continue;
        for (spectra::Axes* ax : {axp.get(), axp->twin()})
        {
            if (!ax)
                continue;
            const auto& sv = ax->series();
            for (size_t j = 0; j < sv.size(); ++j)
                if (sv[j].get() == s)
                {
                    ax->remove_series(j);
                    return;
                }
        }
    }
}

}   // namespace

bool Px4AppShell::is_field_series(const spectra::Series* s) const
{
    if (!s)
        return false;
    for (const auto& fp : plots_)
    {
        if (!fp->figure)
            continue;
        const auto it = std::find_if(fp->owned.begin(),
                                     fp->owned.end(),
                                     [s](const OwnedSeries& o) { return o.series == s; });
        if (it == fp->owned.end() || !figure_holds(*fp->figure, s))
            continue;
        for (const auto& d : fp->decor)
            if (std::find(d.series.begin(), d.series.end(), s) != d.series.end())
                return false;
        return true;
    }
    return false;
}

bool Px4AppShell::is_derived_series(const spectra::Series* s) const
{
    if (!s)
        return false;
    for (const auto& fp : plots_)
    {
        if (!fp->figure)
            continue;
        if (std::find(fp->derived_drawn.begin(), fp->derived_drawn.end(), s)
                != fp->derived_drawn.end()
            && figure_holds(*fp->figure, s))
            return true;
    }
    return false;
}

std::string Px4AppShell::y_label_for(const SubplotGroup& group)
{
    if (group.kind == SubplotKind::Spectrum && group.ylabel.empty())
        return "PSD [dB]";
    if (group.kind == SubplotKind::Spectrogram && group.ylabel.empty())
        return "Frequency [Hz]";
    return group.ylabel;
}

// The data a Spectrum / Trajectory / Spectrogram group draws.  Live (MAVLink) fields are not
// supported here: their samples are not kept as a series that could be transformed, so they are
// skipped.
void Px4AppShell::compute_derived(SubplotGroup& group)
{
    group.derived.clear();
    group.image = {};
    if (group.kind == SubplotKind::Spectrogram)
    {
        // One image per subplot: the first field.
        if (!group.fields.empty() && !group.fields.front().live)
        {
            const AutoPlotField& f = group.fields.front();
            group.image            = spectrogram_image(f.times, f.values);
            if (!group.image.ok())
                toasts_->warning("No spectrogram for " + f.label, group.image.error);
        }
    }
    else if (group.kind == SubplotKind::Spectrum)
    {
        for (const auto& f : group.fields)
        {
            if (f.live)
                continue;
            SpectrumSeries sp;
            if (group.has_range())
            {
                // Only the samples of the part of the log the spectrum is for.
                const auto b  = std::lower_bound(f.times.begin(), f.times.end(), group.range_from);
                const auto e  = std::upper_bound(b, f.times.end(), group.range_to);
                const auto i0 = static_cast<size_t>(b - f.times.begin());
                const auto i1 = static_cast<size_t>(e - f.times.begin());
                const std::vector<double> t(b, e);
                const std::vector<float>  v(
                    f.values.begin() + static_cast<ptrdiff_t>(i0),
                    f.values.begin() + static_cast<ptrdiff_t>(std::min(i1, f.values.size())));
                sp = spectrum_series(t, v);
            }
            else
                sp = spectrum_series(f.times, f.values);
            if (!sp.ok())
            {
                toasts_->warning("No spectrum for " + f.label, sp.error);
                continue;
            }
            SubplotGroup::DerivedLine line;
            line.label = f.label;
            line.x     = std::move(sp.frequency_hz);
            line.y     = std::move(sp.db);
            group.derived.push_back(std::move(line));
        }
    }
    else if (group.kind == SubplotKind::Trajectory)
    {
        // Fields come in pairs: X then Y; an odd leftover is ignored.
        for (size_t i = 0; i + 1 < group.fields.size(); i += 2)
        {
            const AutoPlotField& fx = group.fields[i];
            const AutoPlotField& fy = group.fields[i + 1];
            if (fx.live || fy.live)
                continue;
            TrajectorySeries tr = trajectory_series(fx.times, fx.values, fy.times, fy.values);
            if (tr.x.empty())
                continue;
            SubplotGroup::DerivedLine line;
            line.label = fy.label;
            line.x     = std::move(tr.x);
            line.y     = std::move(tr.y);
            group.derived.push_back(std::move(line));
        }
    }
    group.derived_dirty = false;
}

// One metre is as long on X as on Y, whatever the shape of the plot area.
static void fit_track_to_scale(SubplotGroup& group, spectra::Axes& ax)
{
    const auto [x, y] =
        equal_scale_limits(group.track_x, group.track_y, ax.viewport().w, ax.viewport().h);
    if (x.min != group.scaled_x.min || x.max != group.scaled_x.max || y.min != group.scaled_y.min
        || y.max != group.scaled_y.max)
    {
        ax.xlim(x.min, x.max);
        ax.ylim(y.min, y.max);
    }
    // Read back: the comparison with the current limits is exact.
    group.scaled_x = ax.x_limits();
    group.scaled_y = ax.y_limits();
}

bool Px4AppShell::sync_derived_group(FigurePlots&   fp,
                                     SubplotGroup&  group,
                                     spectra::Axes& ax,
                                     bool           rebuild)
{
    spectra::Figure* fig = fp.figure;
    if (!fig)
        return false;
    const double image_offset =
        group.fields.empty() ? 0.0 : offset_for_log(group.fields.front().log_id);
    if (!rebuild && !group.derived_dirty && group.derived_axes == &ax)
    {
        // Another time origin moves the image; the caller moves the view.
        if (group.kind == SubplotKind::Spectrogram && image_offset != group.image_offset)
        {
            for (auto& sp : ax.series_mut())
                if (auto* img = dynamic_cast<spectra::ImageSeries*>(sp.get());
                    img && !group.derived_series.empty() && img == group.derived_series.front())
                    img->extent(group.image.t0 - image_offset,
                                group.image.t1 - image_offset,
                                group.image.f0,
                                group.image.f1);
            group.image_offset = image_offset;
        }
        // Keep the track to scale when the plot changes shape, until the user zooms or pans.
        const spectra::AxisLimits xl = ax.x_limits();
        const spectra::AxisLimits yl = ax.y_limits();
        if (group.kind == SubplotKind::Trajectory && xl.min == group.scaled_x.min
            && xl.max == group.scaled_x.max && yl.min == group.scaled_y.min
            && yl.max == group.scaled_y.max)
            fit_track_to_scale(group, ax);
        return false;
    }

    for (const spectra::Series* s : group.derived_series)
        if (figure_holds(*fig, s))
            remove_series_anywhere(*fig, s);
    std::erase_if(fp.derived_drawn,
                  [&](const spectra::Series* s)
                  {
                      const auto& d = group.derived_series;
                      return std::find(d.begin(), d.end(), s) != d.end();
                  });
    group.derived_series.clear();

    if (group.derived_dirty || rebuild)
        compute_derived(group);
    for (const auto& line : group.derived)
    {
        auto& ls = add_line(ax, line.x, line.y);
        ls.label(line.label);
        // Colours by position in the group, whatever else is still on the axes.
        ls.set_auto_color_index(static_cast<int>(group.derived_series.size()));
        group.derived_series.push_back(&ls);
        fp.derived_drawn.push_back(&ls);
    }
    if (group.image.ok())
    {
        auto& img = ax.imshow(group.image.db, group.image.cols, group.image.rows);
        img.extent(group.image.t0 - image_offset,
                   group.image.t1 - image_offset,
                   group.image.f0,
                   group.image.f1);
        img.colormap_range(group.image.db_min, group.image.db_max);
        img.label(group.fields.front().label + " [dB]");
        img.set_show_in_legend(false);   // the colorbar says what the colours mean
        group.image_offset = image_offset;
        group.derived_series.push_back(&img);
        fp.derived_drawn.push_back(&img);
    }
    group.derived_axes = &ax;

    ax.auto_fit();
    if (group.kind == SubplotKind::Trajectory && !group.derived.empty())
    {
        group.track_x = ax.x_limits();
        group.track_y = ax.y_limits();
        fit_track_to_scale(group, ax);
    }
    return true;
}

bool Px4AppShell::add_frequency_view(const AutoPlotField& field,
                                     SubplotKind          kind,
                                     double               from,
                                     double               to)
{
    const std::string what = subplot_kind_name(kind);   // "spectrum" or "spectrogram"
    if (field.live)
    {
        toasts_->warning("No " + what + " for live fields", "Spectra needs a logged field.");
        return false;
    }
    if (field.times.size() < 2)
    {
        toasts_->warning("No " + what + " for " + field.label, "The field has too few samples.");
        return false;
    }
    refresh_figure_targets();
    FigurePlots& fp = active_plots();

    // A range that holds the whole field is the whole log.  A spectrogram is always of the
    // whole log: it has the time axis.
    if (kind != SubplotKind::Spectrum || !(to > from)
        || (from <= field.times.front() && to >= field.times.back()))
        from = to = 0.0;
    SubplotGroup group;
    group.kind       = kind;
    group.range_from = from;
    group.range_to   = to;
    group.title      = field.label + " " + what;
    if (group.has_range())
    {
        // In the time the plots show (from the time origin).
        const double off = offset_for_log(field.log_id);
        group.title += std::format(" ({:.1f}-{:.1f} s)", from - off, to - off);
    }

    // The field's view of this kind is shown already: update it rather than adding the
    // same subplot again (QA S7-16, S7-20).
    for (auto& g : fp.groups)
    {
        if (g.kind != kind || g.fields.size() != 1 || !(g.fields.front().key() == field.key()))
            continue;
        if (g.range_from == group.range_from && g.range_to == group.range_to)
        {
            toasts_->info("The " + what + " of " + field.label + " is shown already",
                          "Zoom its subplot to another part of the log for the spectrum of it.");
            return true;
        }
        g.range_from    = group.range_from;
        g.range_to      = group.range_to;
        g.title         = group.title;
        g.style_dirty   = true;
        g.derived_dirty = true;
        compute_derived(g);
        sync_figure(fp, true);
        return true;
    }

    group.fields.push_back(field);
    compute_derived(group);
    if (group.derived.empty() && !group.image.ok())
        return false;   // compute_derived said why
    fp.groups.push_back(std::move(group));
    sync_figure(fp, true);
    return true;
}

bool Px4AppShell::add_spectrum(const AutoPlotField& field, double from, double to)
{
    return add_frequency_view(field, SubplotKind::Spectrum, from, to);
}

bool Px4AppShell::add_spectrogram(const AutoPlotField& field)
{
    return add_frequency_view(field, SubplotKind::Spectrogram);
}

const AutoPlotField* Px4AppShell::field_of_series(const spectra::Series* s) const
{
    if (!s)
        return nullptr;
    for (const auto& fp : plots_)
    {
        const auto it = std::find_if(fp->owned.begin(),
                                     fp->owned.end(),
                                     [s](const OwnedSeries& o) { return o.series == s; });
        if (it == fp->owned.end())
            continue;
        for (const auto& group : fp->groups)
        {
            if (group.kind != SubplotKind::Time)
                continue;
            for (const auto& f : group.fields)
                if (f.key() == it->key)
                    return &f;
        }
    }
    return nullptr;
}

bool Px4AppShell::show_spectrum_for_series(const spectra::Series* s)
{
    const AutoPlotField* f = field_of_series(s);
    if (!f)
        return false;
    // The part of the log its subplot shows (in log time).
    double from = 0.0;
    double to   = 0.0;
    for (const auto& fp : plots_)
        if (fp->figure)
            for (const auto& axp : fp->figure->axes())
                if (axp && axes_hold(*axp, s))
                {
                    const spectra::AxisLimits xl  = axp->x_limits();
                    const double              off = offset_for_log(f->log_id);
                    from                          = xl.min + off;
                    to                            = xl.max + off;
                }
    return add_spectrum(AutoPlotField(*f), from, to);
}

bool Px4AppShell::show_spectrogram_for_series(const spectra::Series* s)
{
    const AutoPlotField* f = field_of_series(s);
    return f && add_spectrogram(AutoPlotField(*f));
}

bool Px4AppShell::can_add_trajectory_xy() const
{
    if (!reader_.is_open())
        return false;
    const uint8_t id = active_plots().mgr.best_instance("vehicle_local_position");
    return static_cast<bool>(reader_.data_for("vehicle_local_position", id));
}

bool Px4AppShell::add_trajectory_xy()
{
    if (!reader_.is_open())
    {
        toasts_->warning("Open a ULog first", "The trajectory is drawn from a log.");
        return false;
    }
    refresh_figure_targets();
    FigurePlots& fp = active_plots();
    // One trajectory per figure: asking again does not add the same subplot (QA S7-20).
    if (std::any_of(fp.groups.begin(),
                    fp.groups.end(),
                    [](const SubplotGroup& g) { return g.kind == SubplotKind::Trajectory; }))
    {
        toasts_->info("The trajectory is shown already");
        return true;
    }
    if (!fp.mgr.has_ulog_data())
        fp.mgr.load_ulog(reader_);

    // One logged field with its samples; false when the log does not have it.
    auto load = [&](const char* topic, const char* field, const char* label, AutoPlotField& out)
    {
        out.topic    = topic;
        out.field    = field;
        out.label    = label;
        out.multi_id = fp.mgr.best_instance(topic);
        std::vector<double> times;
        std::vector<float>  values;
        if (!extract_group_field(fp, out, times, values) || times.empty())
            return false;
        out.times  = std::move(times);
        out.values = std::move(values);
        return true;
    };

    SubplotGroup  group;
    AutoPlotField east;
    AutoPlotField north;
    if (!load("vehicle_local_position", "y", "east", east)
        || !load("vehicle_local_position", "x", "position", north))
    {
        toasts_->warning("No local position", "This log has no vehicle_local_position data.");
        return false;
    }
    group.kind   = SubplotKind::Trajectory;
    group.title  = "Trajectory (North / East)";
    group.xlabel = "East [m]";
    group.ylabel = "North [m]";
    group.fields.push_back(std::move(east));
    group.fields.push_back(std::move(north));

    AutoPlotField east_sp;
    AutoPlotField north_sp;
    if (load("vehicle_local_position_setpoint", "y", "east setpoint", east_sp)
        && load("vehicle_local_position_setpoint", "x", "setpoint", north_sp))
    {
        group.fields.push_back(std::move(east_sp));
        group.fields.push_back(std::move(north_sp));
    }
    fp.groups.push_back(std::move(group));
    sync_figure(fp, true);
    return true;
}

void Px4AppShell::sync_groups(FigurePlots& fp, bool force)
{
    spectra::Figure* fig = fp.figure;
    if (!fig)
        return;

    auto& axes_vec = fig->axes_mut();

    // A series the user renamed (series context menu) keeps the new name in its field, so the
    // session and presets carry it.  A label that came with a newly applied layout (a preset,
    // a restored session) wins over the name the series had before.
    for (auto& o : fp.owned)
    {
        if (!o.series || !figure_holds(*fig, o.series))
            continue;
        const bool renamed = !o.series->label().empty() && o.series->label() != o.label;
        for (auto& group : fp.groups)
            for (auto& f : group.fields)
            {
                if (!(f.key() == o.key))
                    continue;
                if (renamed)
                    f.label = o.series->label();
                else if (!f.label.empty() && f.label != o.label)
                    o.series->label(f.label);
            }
        o.label = o.series->label();
    }

    // Drop the series of fields that are no longer in any group.
    for (size_t i = fp.owned.size(); i-- > 0;)
    {
        if (has_key(fp, fp.owned[i].key))
            continue;
        remove_series_anywhere(*fig, fp.owned[i].series);
        fp.owned.erase(fp.owned.begin() + static_cast<ptrdiff_t>(i));
    }

    // The same for spectrum and trajectory lines whose group is gone.
    std::erase_if(fp.derived_drawn,
                  [&](const spectra::Series* s)
                  {
                      for (const auto& group : fp.groups)
                          if (std::find(group.derived_series.begin(), group.derived_series.end(), s)
                              != group.derived_series.end())
                              return false;
                      remove_series_anywhere(*fig, s);
                      return true;
                  });

    // A series the user removed (axes context menu, inspector) is gone from
    // every axes: forget its field instead of re-creating it.  A group left
    // without fields goes together with its subplot.  The series pointer is
    // only compared here, never dereferenced.
    bool user_removed = false;
    for (size_t i = fp.owned.size(); i-- > 0;)
    {
        const OwnedSeries gone = fp.owned[i];
        if (figure_holds(*fig, gone.series))
            continue;
        user_removed = true;
        fp.owned.erase(fp.owned.begin() + static_cast<ptrdiff_t>(i));
        for (auto& group : fp.groups)
        {
            if (group.kind != SubplotKind::Time)
                continue;   // those fields are not plotted as series of their own
            const size_t before = group.fields.size();
            std::erase_if(group.fields,
                          [&](const AutoPlotField& f) { return f.key() == gone.key; });
            if (group.fields.size() != before)
                group.style_dirty = true;
        }
        for (size_t k = fp.mgr.field_count(); k-- > 0;)
        {
            const PlotField& pf = fp.mgr.fields()[k];
            if (SeriesKey{pf.topic, pf.field, pf.array_idx, pf.multi_id} == gone.key)
                fp.mgr.remove_field(k);
        }
    }
    // Also detect user removal of derived series (Spectrum, Spectrogram, Trajectory)
    // so individual derived subplots can be dismissed without "Close All Plots".
    for (auto& group : fp.groups)
    {
        if (group.kind == SubplotKind::Time || group.derived_series.empty())
            continue;
        bool removed_any = false;
        for (size_t ds = group.derived_series.size(); ds-- > 0;)
        {
            const spectra::Series* s = group.derived_series[ds];
            if (!figure_holds(*fig, s))
            {
                std::erase(fp.derived_drawn, s);
                group.derived_series.erase(group.derived_series.begin()
                                           + static_cast<ptrdiff_t>(ds));
                removed_any = true;
            }
        }
        if (removed_any)
        {
            user_removed = true;
            if (group.derived_series.empty())
                group.fields.clear();
        }
    }
    if (user_removed)
    {
        for (size_t g = fp.groups.size(); g-- > 0;)
        {
            if (!fp.groups[g].fields.empty())
                continue;
            if (g < axes_vec.size() && axes_vec[g])
            {
                unlink_axes(fp);
                const spectra::Axes& dead = *axes_vec[g];
                std::erase_if(fp.owned,
                              [&](const OwnedSeries& o) { return axes_hold(dead, o.series); });
                axes_vec[g]->clear_series();   // deferred GPU cleanup
                axes_vec.erase(axes_vec.begin() + static_cast<ptrdiff_t>(g));
            }
            fp.groups.erase(fp.groups.begin() + static_cast<ptrdiff_t>(g));
        }
    }

    const uint64_t revision = fp.mgr.revision();
    const size_t   n        = fp.groups.size();

    // Grid: keep existing axes (and any foreign series on them); only add or
    // trim at the end.
    const auto [rows, cols] =
        n == 0 ? std::pair<int, int>{1, 1} : auto_plot_grid(static_cast<int>(n));
    const size_t want_axes = std::max<size_t>(n, 1);
    bool         complete  = axes_vec.size() == want_axes;
    for (size_t i = 0; complete && i < axes_vec.size(); ++i)
        complete = axes_vec[i] != nullptr;
    if (fig->grid_rows() != rows || fig->grid_cols() != cols || !complete)
    {
        unlink_axes(fp);
        while (axes_vec.size() > want_axes)
        {
            const size_t last = axes_vec.size() - 1;
            if (axes_vec[last])
            {
                const spectra::Axes& gone = *axes_vec[last];
                std::erase_if(fp.owned,
                              [&](const OwnedSeries& o) { return axes_hold(gone, o.series); });
                axes_vec[last]->clear_series();   // deferred GPU cleanup
            }
            axes_vec.pop_back();
        }
        fig->set_grid(rows, cols);
        for (size_t i = 0; i < want_axes; ++i)
            fig->subplot(rows, cols, static_cast<int>(i) + 1);
        // The default 150 px minimum per row makes three rows of plots (plus
        // title / tick margins) taller than a typical canvas; let the grid
        // shrink to the canvas instead of overflowing it.
        fig->style().min_subplot_height =
            std::min(fig->style().min_subplot_height, kAutoPlotMinSubplotHeight);
    }

    if (n == 0)
    {
        auto& ax = *axes_vec[0];
        if (spectra::Axes* twin = ax.twin(); twin && twin->series().empty())
            ax.remove_twin();   // the empty figure has no right Y axis either
        if (!fp.placeholder_styled)
        {
            // The log is still open: say how to plot it (QA S7-19).
            ax.title(reader_.is_open()
                         ? "No plots: Plots > Auto Plot, a preset, or drag a field here"
                         : "PX4");
            ax.xlabel(reader_.is_open() ? "" : "time (s)");
            ax.ylabel("");
            ax.show_colorbar(false);
            fp.placeholder_styled = true;
        }
        fig->legend().visible = false;
        fp.last_revision      = revision;
        apply_timeline(fp);   // no groups: strips what was drawn
        return;
    }
    fp.placeholder_styled = false;

    // Axes that show a live series.  If the user moved one of them since the
    // follow logic last set its X range, follow-live switches itself off.
    std::vector<char> axes_live(n, 0);
    for (size_t i = 0; i < n; ++i)
        for (const auto& f : fp.groups[i].fields)
        {
            if (!f.live)
                continue;
            const SeriesKey key = f.key();
            const auto      it  = std::find_if(fp.owned.begin(),
                                         fp.owned.end(),
                                         [&](const OwnedSeries& o) { return o.key == key; });
            if (it != fp.owned.end() && it->series && axes_hold(*axes_vec[i], it->series))
                axes_live[i] = 1;
        }
    if (follow_live_ && fp.follow_valid)
    {
        const auto same = [](double a, double b)
        { return std::abs(a - b) <= 1e-6 * std::max(1.0, std::abs(b)); };
        for (size_t i = 0; i < n && follow_live_; ++i)
        {
            if (!axes_live[i])
                continue;
            const spectra::AxisLimits xl = axes_vec[i]->x_limits();
            if (!same(xl.min, fp.follow_lo) || !same(xl.max, fp.follow_hi))
            {
                follow_live_ = false;
                if (toasts_)
                    toasts_->info(
                        "Follow Live paused",
                        "You panned or zoomed a live plot. Click 'Follow Live' to resume.");
            }
        }
    }
    bool live_changed = false;   // a live series got new points or was (re)built

    // Logged subplots as the shared X range logic sees them (see px4_shared_x_ranges).
    std::vector<Px4SubplotX> x_views;
    std::vector<size_t>      x_view_axes;
    std::vector<bool>        x_view_forced;   // its range is not the axes' own fit
    bool                     any_fitted = false;

    // Take a series whose field moved to another subplot off its old axes before anything is
    // added: the palette slot of a new series counts the series already on its axes.
    for (auto& o : fp.owned)
    {
        bool in_place = false;
        for (size_t i = 0; i < n && !in_place; ++i)
        {
            const auto& g = fp.groups[i];
            in_place      = g.kind == SubplotKind::Time && axes_hold(*axes_vec[i], o.series)
                       && std::any_of(g.fields.begin(),
                                      g.fields.end(),
                                      [&](const AutoPlotField& f) { return f.key() == o.key; });
        }
        if (!in_place)
        {
            remove_series_anywhere(*fig, o.series);
            o.series = nullptr;   // a new series may get the same address
        }
    }

    for (size_t i = 0; i < n; ++i)
    {
        auto& group = fp.groups[i];
        auto& ax    = *axes_vec[i];

        // A twin made for the right-axis field of the group that had this subplot before (an
        // earlier preset) goes once nothing is plotted on it and this group has no such field.
        if (spectra::Axes* twin = ax.twin();
            twin && twin->series().empty()
            && !(group.kind == SubplotKind::Time
                 && std::any_of(group.fields.begin(),
                                group.fields.end(),
                                [](const AutoPlotField& f) { return f.right_axis; })))
            ax.remove_twin();

        const bool restyle = group.style_dirty || group.styled_axes != &ax;
        if (restyle)
        {
            ax.title(group.title);
            ax.xlabel(x_label_for(group));
            ax.ylabel(y_label_for(group));
            ax.grid(true);
            ax.show_border(true);
            ax.show_colorbar(group.kind == SubplotKind::Spectrogram);
            ax.set_colorbar_label(group.kind == SubplotKind::Spectrogram ? "PSD [dB]" : "");
            group.style_dirty = false;
            group.styled_axes = &ax;
        }

        // The other kinds are built from their fields when the group is built or changes and
        // do not scroll with live data.  Only a spectrogram follows the shared time axis.
        if (group.kind != SubplotKind::Time)
        {
            const bool drawn = sync_derived_group(fp, group, ax, restyle);
            if (link_x_ && has_time_axis(group.kind))
            {
                const spectra::AxisLimits xl = ax.x_limits();
                x_views.push_back({group.image.ok(), drawn, xl.min, xl.max});
                x_view_axes.push_back(i);
                any_fitted = any_fitted || drawn;
            }
            continue;
        }

        bool changed = false;
        for (auto& f : group.fields)
        {
            const SeriesKey  key = f.key();
            auto             it  = std::find_if(fp.owned.begin(),
                                   fp.owned.end(),
                                   [&](const OwnedSeries& o) { return o.key == key; });
            spectra::Series* s   = it != fp.owned.end() ? it->series : nullptr;
            // A series reused on the other Y axis of its subplot (a preset moved
            // the field between left and right) is rebuilt on the right one and
            // keeps the label, colour and visibility it had.
            struct KeptStyle
            {
                std::string    label;
                spectra::Color color;
                bool           fixed_color{false};
                bool           visible{true};
            };
            std::optional<KeptStyle> kept;
            if (s && axes_hold(ax, s))
            {
                const bool on_twin = ax.twin() && axes_hold(*ax.twin(), s);
                if (on_twin != f.right_axis)
                {
                    kept = KeptStyle{s->label(), s->color(), !s->has_auto_color(), s->visible()};
                    remove_series_anywhere(*fig, s);
                    s = nullptr;
                }
            }
            else if (s)
            {
                remove_series_anywhere(*fig, s);   // moved to another subplot, or gone
                s = nullptr;
            }

            // Live samples come from the plot manager (appended below); logged
            // ones are fixed until the log is reloaded (force).
            const PlotField* live_src = nullptr;
            size_t           live_idx = 0;
            if (f.live)
                for (size_t k = 0; k < fp.mgr.field_count(); ++k)
                {
                    const PlotField& pf = fp.mgr.fields()[k];
                    if (pf.live && SeriesKey{pf.topic, pf.field, pf.array_idx, pf.multi_id} == key)
                    {
                        live_src = &pf;
                        live_idx = k;
                        break;
                    }
                }
            // Logged samples are plotted relative to the time origin; the
            // shifted copy is made only when the series is (re)built.
            const double        log_offset = offset_for_log(f.log_id);
            std::vector<double> shifted;
            if (!live_src && log_offset != 0.0 && (!s || force))
            {
                shifted = f.times;
                for (double& t : shifted)
                    t -= log_offset;
            }
            const std::vector<double>& src_times =
                live_src ? live_src->times : (shifted.empty() ? f.times : shifted);
            const std::vector<float>& src_values = live_src ? live_src->values : f.values;

            if (!s)
            {
                // The right-axis series of a subplot live on its twin.
                spectra::Axes& target = f.right_axis ? ax.twinx() : ax;
                // First plotted: build from the whole history; what is pending
                // is already in it.
                if (cfg_.use_chunked)
                {
                    auto& cs = target.chunked_line();
                    cs.set_data(to_f32(src_times), src_values);
                    cs.label(f.label);
                    cs.enable_lod(true);
                    if (cfg_.chunked_memory_budget > 0)
                        cs.set_memory_budget(cfg_.chunked_memory_budget);
                    s = &cs;
                }
                else
                {
                    auto& ls = add_line(target, src_times, src_values);
                    ls.label(f.label);
                    s = &ls;
                }
                // The comparison log is drawn dashed, to tell it from the primary.
                if (f.log_id != 0)
                    s->line_style(spectra::LineStyle::Dashed);
                // Timeline bands and lines sit in the axes' series list; they
                // must not shift the colour slot of the field.
                if (s->has_auto_color())
                    s->set_auto_color_index(std::max(
                        0,
                        s->auto_color_index() - static_cast<int>(decor_series_on(fp, ax))));
                if (kept)
                {
                    s->label(kept->label);
                    if (kept->fixed_color)
                        s->color(kept->color);
                    s->visible(kept->visible);
                }
                if (it != fp.owned.end())
                {
                    it->series = s;
                    it->label  = s->label();
                }
                else
                    fp.owned.push_back({key, s, s->label()});
                if (live_src)
                {
                    fp.mgr.discard_live_delta(live_idx);
                    axes_live[i] = 1;
                    live_changed = true;
                }
                changed = true;
            }
            else if (live_src)
            {
                if (live_paused_)
                {
                    fp.mgr.discard_live_delta(live_idx);
                    continue;
                }
                LiveDelta delta;
                fp.mgr.take_live_delta(live_idx, delta);
                if (force)
                {
                    // Full rebuild requested (the log or the plots changed).
                    if (auto* chunked = dynamic_cast<spectra::ChunkedLineSeries*>(s))
                        chunked->set_data(to_f32(src_times), src_values);
                    else if (auto* line = dynamic_cast<spectra::LineSeries*>(s))
                    {
                        line->set_x(std::span<const double>(src_times));
                        line->set_y(src_values);
                    }
                    changed      = true;
                    live_changed = true;
                }
                else if (!delta.times.empty())
                {
                    // Append the new points and trim the old: the view the user
                    // set is left alone.
                    for (size_t k = 0; k < delta.times.size(); ++k)
                        s->append(delta.times[k], delta.values[k]);
                    if (delta.trim)
                        s->erase_before(delta.keep_from);
                    live_changed = true;
                }
            }
            else if (force)
            {
                if (auto* chunked = dynamic_cast<spectra::ChunkedLineSeries*>(s))
                    chunked->set_data(to_f32(src_times), f.values);
                else if (auto* line = dynamic_cast<spectra::LineSeries*>(s))
                {
                    line->set_x(std::span<const double>(src_times));
                    line->set_y(f.values);
                }
                changed = true;
            }
        }

        if (spectra::Axes* twin = ax.twin(); twin && twin->get_ylabel() != group.ylabel_right)
            twin->ylabel(group.ylabel_right);

        // Fit when a series was built or replaced, so user zoom is preserved
        // while live points stream in.  Y stays on autoscale until the user
        // sets its limits.
        if (changed)
            ax.auto_fit();

        // Subplots with live fields follow the newest samples instead.
        const bool group_live = std::any_of(group.fields.begin(),
                                            group.fields.end(),
                                            [](const AutoPlotField& f) { return f.live; });
        if (link_x_ && !group_live)
        {
            Px4SubplotX view;
            view.has_data                = std::any_of(group.fields.begin(),
                                        group.fields.end(),
                                        [](const AutoPlotField& f) { return !f.times.empty(); });
            view.fitted                  = changed;
            view.primary                 = std::any_of(group.fields.begin(),
                                       group.fields.end(),
                                       [](const AutoPlotField& f)
                                       { return f.log_id == 0 && !f.times.empty(); });
            const spectra::AxisLimits xl = ax.x_limits();
            view.lo                      = xl.min;
            view.hi                      = xl.max;
            // A fitted subplot that also holds the comparison log shows the primary
            // log's span (with the usual 5 % margin), not the union of both (QA S7-06).
            bool forced = false;
            if (changed && view.primary)
            {
                const double off   = offset_for_log(0);
                double       lo    = std::numeric_limits<double>::infinity();
                double       hi    = -lo;
                bool         mixed = false;
                for (const auto& f : group.fields)
                {
                    if (f.times.empty())
                        continue;
                    if (f.log_id != 0)
                    {
                        mixed = true;
                        continue;
                    }
                    const auto [mn, mx] = std::minmax_element(f.times.begin(), f.times.end());
                    lo                  = std::min(lo, *mn - off);
                    hi                  = std::max(hi, *mx - off);
                }
                if (mixed && hi > lo)
                {
                    const double pad = (hi - lo) * 0.05;
                    view.lo          = lo - pad;
                    view.hi          = hi + pad;
                    forced           = true;
                }
            }
            x_views.push_back(view);
            x_view_axes.push_back(i);
            x_view_forced.push_back(forced);
            any_fitted = any_fitted || changed;
        }
    }

    // Linked subplots show one X range: each was fitted to its own data (and an empty one
    // keeps 0 to 1), so they are brought to a common range.  A view the user set on subplots
    // that were not rebuilt is the one the others take.
    if (any_fitted)
    {
        const auto shared = px4_shared_x_ranges(x_views);
        for (size_t k = 0; k < shared.size(); ++k)
            if (shared[k])
                axes_vec[x_view_axes[k]]->xlim(shared[k]->lo, shared[k]->hi);
            else if (x_view_forced[k])
                axes_vec[x_view_axes[k]]->xlim(x_views[k].lo, x_views[k].hi);
    }

    // Follow the newest sample: the live axes show the last time window (less
    // while less data exists) with the newest point at the right edge.
    if (follow_live_ && (live_changed || !fp.follow_valid))
    {
        double lo = 0.0;
        double hi = 0.0;
        if (fp.mgr.live_x_extent(lo, hi))
        {
            lo = std::max(lo, hi - fp.mgr.time_window());
            if (hi - lo < 1.0)
                lo = hi - 1.0;
            for (size_t i = 0; i < n; ++i)
                if (axes_live[i])
                    axes_vec[i]->xlim(lo, hi);
            fp.follow_lo    = lo;
            fp.follow_hi    = hi;
            fp.follow_valid = true;
        }
    }

    fig->legend().visible = true;
    fp.last_revision      = revision;
    if (!fp.link_group)
        apply_axis_links(fp);
    apply_timeline(fp);
}

// ---------------------------------------------------------------------------
// Timeline: flight-mode bands and event lines
// ---------------------------------------------------------------------------

// Bands and event lines come from adapters/px4/ui/px4_log_plots.hpp (shared with
// the main app): excluded from autoscale, and the bands are re-fitted by
// update_timeline_bands() when the visible Y range changes.

size_t Px4AppShell::decor_series_on(const FigurePlots& fp, const spectra::Axes& ax) const
{
    for (const auto& d : fp.decor)
    {
        if (d.axes != &ax)
            continue;
        size_t held = 0;
        for (const spectra::Series* s : d.series)
            if (axes_hold(ax, s))
                ++held;
        return held;
    }
    return 0;
}

void Px4AppShell::apply_timeline(FigurePlots& fp)
{
    spectra::Figure* fig = fp.figure;
    if (!fig)
        return;

    auto in_figure = [&](const spectra::Axes* a)
    {
        for (const auto& axp : fig->axes())
            if (axp.get() == a)
                return true;
        return false;
    };
    // Removes the series this decoration added (those still on the axes).
    auto strip = [&](FigurePlots::Decor& d)
    {
        for (spectra::Series* s : d.series)
        {
            const auto& sv = d.axes->series();
            for (size_t j = 0; j < sv.size(); ++j)
                if (sv[j].get() == s)
                {
                    d.axes->remove_series(j);
                    break;
                }
        }
        d.series.clear();
        d.series_count = d.axes->series().size();
    };

    // Axes that went away took their decorations with them.
    std::erase_if(fp.decor, [&](const FigurePlots::Decor& d) { return !in_figure(d.axes); });

    const bool want_modes  = show_modes_ && !timeline_.spans.empty();
    const bool want_events = show_events_ && !timeline_.events.empty();

    // The subplots of the groups; with no groups there is nothing to draw on.
    std::vector<spectra::Axes*> targets;
    for (size_t i = 0; i < fp.groups.size() && i < fig->axes().size(); ++i)
        if (fig->axes()[i] && fp.groups[i].kind == SubplotKind::Time)
            targets.push_back(fig->axes()[i].get());

    for (size_t i = fp.decor.size(); i-- > 0;)
        if (std::find(targets.begin(), targets.end(), fp.decor[i].axes) == targets.end())
        {
            strip(fp.decor[i]);
            fp.decor.erase(fp.decor.begin() + static_cast<ptrdiff_t>(i));
        }

    for (spectra::Axes* ax : targets)
    {
        auto it = std::find_if(fp.decor.begin(),
                               fp.decor.end(),
                               [&](const FigurePlots::Decor& d) { return d.axes == ax; });
        if (it == fp.decor.end())
        {
            if (!want_modes && !want_events)
                continue;
            fp.decor.push_back({ax, {}, 0, ax->series().size()});
            it = fp.decor.end() - 1;
        }
        else if (it->generation == decor_generation_ && it->series_count == ax->series().size())
            continue;   // nothing changed on this subplot

        strip(*it);
        if (want_modes)
            for (const Px4ModeSpan& span : timeline_.spans)
                it->series.push_back(add_mode_band(*ax,
                                                   span.t0 - origin_offset_,
                                                   span.t1 - origin_offset_,
                                                   px4_mode_color_slot(span.nav_state),
                                                   span.name,
                                                   kModeBandOpacity));
        if (want_events)
            for (const Px4Event& ev : timeline_.events)
            {
                const int slot = px4_event_color_slot(ev.kind);
                it->series.push_back(add_event_line(*ax, ev.t - origin_offset_, slot, ev.text));
            }
        it->generation   = decor_generation_;
        it->series_count = ax->series().size();
        if (it->series.empty())
            fp.decor.erase(it);
    }
}

void Px4AppShell::update_timeline_bands()
{
    for (auto& fp : plots_)
    {
        spectra::Figure* fig = fp->figure;
        if (!fig || fp->decor.empty())
            continue;
        for (const auto& d : fp->decor)
        {
            bool alive = false;
            for (const auto& axp : fig->axes())
                alive = alive || axp.get() == d.axes;
            if (!alive)
                continue;
            const spectra::AxisLimits yl = d.axes->y_limits();
            for (spectra::Series* s : d.series)
            {
                // A band removed by hand is freed: compare the pointer first.
                if (!axes_hold(*d.axes, s))
                    continue;
                auto* band = dynamic_cast<spectra::BandSeries*>(s);
                if (!band || band->sample_count() != 2)
                    continue;
                if (!px4_band_needs_update(static_cast<double>(band->lower_values()[0]),
                                           static_cast<double>(band->upper_values()[0]),
                                           yl.min,
                                           yl.max))
                    continue;
                const Px4BandRect r = px4_band_rect(static_cast<double>(band->x_values()[0]),
                                                    static_cast<double>(band->x_values()[1]),
                                                    yl.min,
                                                    yl.max);
                band->set_data(r.x, r.lower, r.upper);
            }
        }
    }
}

std::optional<double> Px4AppShell::origin_offset_for(TimeOrigin origin) const
{
    return origin_offset_s(reader_, timeline_, origin);
}

std::string Px4AppShell::time_origin_unavailable_reason(TimeOrigin origin) const
{
    if (origin_offset_for(origin))
        return {};
    if (!reader_.is_open())
        return "Open a log first";
    switch (origin)
    {
        case TimeOrigin::Arming:
            return "This log has no arming event";
        case TimeOrigin::Utc:
            return "This log has no GPS sample with a UTC time";
        default:
            return "Not available in this log";
    }
}

std::string Px4AppShell::x_label_for(const SubplotGroup& group) const
{
    if (group.kind == SubplotKind::Spectrum)
        return "Frequency [Hz]";
    if (group.kind == SubplotKind::Trajectory)
        return group.xlabel.empty() ? "East [m]" : group.xlabel;
    bool has_primary    = false;
    bool has_comparison = false;
    for (const auto& f : group.fields)
        if (!f.live)
            (f.log_id == 1 ? has_comparison : has_primary) = true;
    if (!has_primary && !has_comparison)
        return "time (s)";
    // Two logs with different origins on one axes have no single label.
    if (has_primary && has_comparison && time_origin_ != comparison_origin_)
        return "time (s, per-log origin)";
    return time_origin_axis_label(has_primary ? time_origin_ : comparison_origin_);
}

void Px4AppShell::refresh_time_origin()
{
    auto offset = origin_offset_for(time_origin_);
    if (!offset)
    {
        toasts_->warning(std::string("Time origin ") + time_origin_name(time_origin_)
                         + " is not available in this log; using Boot");
        time_origin_ = TimeOrigin::Boot;
        offset       = 0.0;
    }
    origin_offset_ = *offset;
    if (file_panel_)
        file_panel_->set_time_offset(origin_offset_);
}

bool Px4AppShell::set_time_origin(TimeOrigin origin)
{
    const auto offset = origin_offset_for(origin);
    if (!offset)
    {
        toasts_->warning(
            std::string("Time origin ") + time_origin_name(origin) + " is not available",
            time_origin_unavailable_reason(origin));
        return false;
    }
    if (origin == time_origin_ && *offset == origin_offset_)
        return true;
    TimeOrigin next_comp_origin = comparison_origin_;
    double     next_comp_offset = comparison_offset_;
    if (comparison_open())
    {
        if (const auto comp_off = origin_offset_s(comparison_reader_, comparison_timeline_, origin))
        {
            next_comp_origin = origin;
            next_comp_offset = *comp_off;
        }
    }
    apply_origins(origin, *offset, next_comp_origin, next_comp_offset);
    return true;
}

bool Px4AppShell::set_comparison_time_origin(TimeOrigin origin)
{
    if (!comparison_open())
    {
        toasts_->warning("No comparison log is open");
        return false;
    }
    const auto offset = origin_offset_s(comparison_reader_, comparison_timeline_, origin);
    if (!offset)
    {
        toasts_->warning(
            std::string("Time origin ") + time_origin_name(origin) + " is not available",
            "The comparison log cannot provide it");
        return false;
    }
    if (origin == comparison_origin_ && *offset == comparison_offset_)
        return true;
    apply_origins(time_origin_, origin_offset_, origin, *offset);
    return true;
}

std::string Px4AppShell::align_logs_unavailable_reason() const
{
    if (!comparison_open())
        return "Open a comparison log first";
    if (!reader_.is_open())
        return "Open a log first";
    if (!origin_offset_for(TimeOrigin::Arming))
        return "The primary log has no arming event";
    if (!origin_offset_s(comparison_reader_, comparison_timeline_, TimeOrigin::Arming))
        return "The comparison log has no arming event";
    return {};
}

bool Px4AppShell::align_logs_at_arming()
{
    const std::string why = align_logs_unavailable_reason();
    if (!why.empty())
    {
        toasts_->warning("Cannot align logs at arming", why);
        return false;
    }
    const auto primary = origin_offset_for(TimeOrigin::Arming);
    const auto comparison =
        origin_offset_s(comparison_reader_, comparison_timeline_, TimeOrigin::Arming);
    apply_origins(TimeOrigin::Arming, *primary, TimeOrigin::Arming, *comparison);
    return true;
}

void Px4AppShell::apply_origins(TimeOrigin primary,
                                double     primary_offset,
                                TimeOrigin comparison,
                                double     comparison_offset)
{
    // The data moves by `delta` on the X axis; so does the view of every
    // subplot that shows logged data only (the delta of its first log).
    struct View
    {
        spectra::Axes*      axes;
        spectra::AxisLimits xl;
        bool                shift;
        size_t              group;
        double              old_offset;
    };
    std::vector<std::vector<View>> views(plots_.size());
    for (size_t p = 0; p < plots_.size(); ++p)
    {
        FigurePlots& fp = *plots_[p];
        if (!fp.figure)
            continue;
        const auto& axes = fp.figure->axes();
        for (size_t i = 0; i < fp.groups.size() && i < axes.size(); ++i)
        {
            if (!axes[i])
                continue;
            if (!has_time_axis(fp.groups[i].kind))
                continue;   // frequency / position axes do not move with the time origin
            const auto& fields   = fp.groups[i].fields;
            const bool  any_live = std::any_of(fields.begin(),
                                              fields.end(),
                                              [](const AutoPlotField& f) { return f.live; });
            views[p].push_back({axes[i].get(),
                                axes[i]->x_limits(),
                                !fields.empty() && !any_live,
                                i,
                                view_offset_for(fields)});
        }
    }

    time_origin_       = primary;
    origin_offset_     = primary_offset;
    comparison_origin_ = comparison;
    comparison_offset_ = comparison_offset;
    ++decor_generation_;
    if (file_panel_)
        file_panel_->set_time_offset(origin_offset_);
    for (size_t p = 0; p < plots_.size(); ++p)
    {
        FigurePlots& fp = *plots_[p];
        // Rebuilds the log series (and re-applies the timeline) from the
        // unshifted samples, so switching back and forth never drifts.
        sync_figure(fp, true);
        for (const View& v : views[p])
        {
            const SubplotGroup& group = fp.groups[v.group];
            v.axes->xlabel(x_label_for(group));
            if (v.shift)
            {
                const double delta = view_offset_for(group.fields) - v.old_offset;
                v.axes->xlim(v.xl.min - delta, v.xl.max - delta);
            }
            else
                v.axes->xlim(v.xl.min, v.xl.max);
        }
    }
}

void Px4AppShell::set_show_flight_modes(bool on)
{
    show_modes_ = on;
    ++decor_generation_;
    for (auto& fp : plots_)
        apply_timeline(*fp);
}

void Px4AppShell::set_show_events(bool on)
{
    show_events_ = on;
    ++decor_generation_;
    for (auto& fp : plots_)
        apply_timeline(*fp);
}

bool Px4AppShell::center_plots_on(double t)
{
    bool moved = false;
    for (auto& fp : plots_)
    {
        if (!fp->figure)
            continue;
        const auto& axes = fp->figure->axes();
        for (size_t i = 0; i < fp->groups.size() && i < axes.size(); ++i)
        {
            if (!axes[i] || !has_time_axis(fp->groups[i].kind))
                continue;
            const spectra::AxisLimits xl   = axes[i]->x_limits();
            double                    span = xl.max - xl.min;
            if (!(span > 0.0))
                span = fp->mgr.time_window();
            // Log subplots are in origin-relative seconds, live ones are not.
            const bool   has_log = std::any_of(fp->groups[i].fields.begin(),
                                             fp->groups[i].fields.end(),
                                             [](const AutoPlotField& f) { return !f.live; });
            const double x       = has_log ? t - view_offset_for(fp->groups[i].fields) : t;
            axes[i]->xlim(x - 0.5 * span, x + 0.5 * span);
            moved = true;
        }
    }
    return moved;
}

void Px4AppShell::track_subplot_click()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        return;
    spectra::LayoutManager* lm = layout_manager();
    if (!lm)
        return;
    const spectra::Rect bounds = lm->canvas_rect();
    const ImVec2        mouse  = ImGui::GetIO().MousePos;
    if (mouse.x < bounds.x || mouse.x >= bounds.x + bounds.w || mouse.y < bounds.y
        || mouse.y >= bounds.y + bounds.h)
        return;   // a click in a panel keeps the selection
    spectra::Figure* figure = target_figure();
    if (figure_at_fn_ && figure_registry_)
    {
        const spectra::FigureId id = figure_at_fn_(mouse.x, mouse.y);
        if (id != spectra::INVALID_FIGURE_ID)
            if (spectra::Figure* f = figure_registry_->get(id))
                figure = f;
    }
    if (!figure)
        return;
    const auto& axes = figure->axes();
    for (size_t i = 0; i < axes.size(); ++i)
    {
        if (!axes[i])
            continue;
        const spectra::Rect& vp = axes[i]->viewport();
        if (mouse.x >= vp.x && mouse.x < vp.x + vp.w && mouse.y >= vp.y && mouse.y < vp.y + vp.h)
        {
            select_subplot(figure, static_cast<int>(i));
            return;
        }
    }
#endif
}

void Px4AppShell::draw_mode_strip()
{
#ifdef SPECTRA_USE_IMGUI
    if (!show_modes_ || timeline_.spans.empty())
        return;
    spectra::LayoutManager* lm = layout_manager();
    if (!lm)
        return;
    const spectra::Rect canvas = lm->canvas_rect();
    ImDrawList*         dl     = spectra::ui::canvas_overlay_draw_list();
    ImFont*             font   = ImGui::GetFont();
    if (!dl || !font)
        return;
    const float font_size = ImGui::GetFontSize() * 0.85f;
    const float strip_h   = std::floor(font_size + 4.0f);
    const auto& th        = spectra::ui::theme();
    const ImU32 text_col  = ImGui::ColorConvertFloat4ToU32(
        ImVec4(th.text_primary.r, th.text_primary.g, th.text_primary.b, 0.9f));

    for (const auto& fpp : plots_)
    {
        const FigurePlots& fp = *fpp;
        if (!fp.figure || fp.decor.empty())
            continue;
        // The first time subplot that carries the bands.
        const FigurePlots::Decor* decor = nullptr;
        for (size_t i = 0; i < fp.groups.size() && i < fp.figure->axes().size() && !decor; ++i)
            for (const auto& d : fp.decor)
                if (d.axes == fp.figure->axes()[i].get()
                    && d.series.size() >= timeline_.spans.size())
                    decor = &d;
        if (!decor)
            continue;
        const spectra::Axes& ax = *decor->axes;
        const spectra::Rect& vp = ax.viewport();
        if (vp.w < 40.0f || vp.h < strip_h * 3.0f)
            continue;
        // Only a figure that is on screen where its viewport says it is.
        const float cx = vp.x + vp.w * 0.5f;
        const float cy = vp.y + vp.h * 0.5f;
        if (cx < canvas.x || cx >= canvas.x + canvas.w || cy < canvas.y
            || cy >= canvas.y + canvas.h)
            continue;
        if (figure_at_fn_)
        {
            if (figure_at_fn_(cx, cy) != fp.id)
                continue;
        }
        else if (&fp != &active_plots())
            continue;

        const spectra::AxisLimits xl = ax.x_limits();
        if (!(xl.max > xl.min))
            continue;
        dl->PushClipRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), true);
        for (size_t i = 0; i < timeline_.spans.size(); ++i)
        {
            const Px4ModeSpan& span = timeline_.spans[i];
            const float        x0   = static_cast<float>(
                spectra::crosshair_mapping::data_to_screen_x(ax, span.t0 - origin_offset_));
            const float x1 = static_cast<float>(
                spectra::crosshair_mapping::data_to_screen_x(ax, span.t1 - origin_offset_));
            const float l = std::max(x0, vp.x);
            const float r = std::min(x1, vp.x + vp.w);
            if (!(r - l >= 6.0f))
                continue;
            // The strip takes the band's own colour, a little stronger.
            const spectra::Color c = decor->series[i]->color();
            dl->AddRectFilled(ImVec2(l, vp.y),
                              ImVec2(r, vp.y + strip_h),
                              ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 0.38f)));
            const char*  name = span.name.c_str();
            const ImVec2 sz   = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, name);
            if (sz.x + 8.0f > r - l)
                continue;   // too narrow for its name; the colour still marks it
            dl->AddText(font, font_size, ImVec2(l + 4.0f, vp.y + 2.0f), text_col, name);
        }
        dl->PopClipRect();
    }
#endif
}

void Px4AppShell::draw_field_drop_target()
{
#ifdef SPECTRA_USE_IMGUI
    const ImGuiPayload* active_payload = ImGui::GetDragDropPayload();
    if (!active_payload || !active_payload->IsDataType(PX4_FIELD_DRAG_TYPE))
        return;
    spectra::LayoutManager* lm = layout_manager();
    if (!lm)
        return;
    const spectra::Rect bounds = lm->canvas_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
        return;

    // Figure (split pane) and subplot under the cursor.
    const ImVec2     mouse  = ImGui::GetIO().MousePos;
    spectra::Figure* figure = target_figure();
    if (figure_at_fn_ && figure_registry_)
    {
        const spectra::FigureId id = figure_at_fn_(mouse.x, mouse.y);
        if (id != spectra::INVALID_FIGURE_ID)
            if (spectra::Figure* f = figure_registry_->get(id))
                figure = f;
    }
    int                  axes_index = -1;
    const spectra::Rect* hover_vp   = nullptr;
    if (figure)
    {
        const auto& axes = figure->axes();
        for (size_t i = 0; i < axes.size(); ++i)
        {
            if (!axes[i])
                continue;
            const spectra::Rect& vp = axes[i]->viewport();
            if (mouse.x >= vp.x && mouse.x < vp.x + vp.w && mouse.y >= vp.y
                && mouse.y < vp.y + vp.h)
            {
                axes_index = static_cast<int>(i);
                hover_vp   = &vp;
                break;
            }
        }
    }

    // Highlight where the drop lands: the hovered subplot, else the canvas.
    const spectra::Rect hl     = hover_vp ? *hover_vp : bounds;
    const auto&         accent = spectra::ui::theme().accent;
    ImDrawList*         dl     = spectra::ui::canvas_overlay_draw_list();
    const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ImVec4(accent.r, accent.g, accent.b, 0.16f));
    const ImU32 border =
        ImGui::ColorConvertFloat4ToU32(ImVec4(accent.r, accent.g, accent.b, 0.85f));
    dl->AddRectFilled(ImVec2(hl.x, hl.y), ImVec2(hl.x + hl.w, hl.y + hl.h), fill, 4.0f);
    dl->AddRect(ImVec2(hl.x, hl.y), ImVec2(hl.x + hl.w, hl.y + hl.h), border, 4.0f, 0, 2.0f);

    // Invisible drop window over the canvas, only while a px4 field is dragged.
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar
        | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground
        | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##px4_field_drop", nullptr, flags))
    {
        ImGui::InvisibleButton("##px4_drop_area", ImVec2(bounds.w, bounds.h));
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* p =
                    ImGui::AcceptDragDropPayload(PX4_FIELD_DRAG_TYPE,
                                                 ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
                if (p->DataSize == static_cast<int>(sizeof(Px4FieldDragPayload)))
                    drop_field(*static_cast<const Px4FieldDragPayload*>(p->Data),
                               figure,
                               axes_index);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
#endif
}

bool Px4AppShell::open_ulog_with_dialog()
{
    const std::string path = file_chooser_ ? file_chooser_() : std::string();
    if (path.empty())
        return false;

    return open_ulog(path);
}

bool Px4AppShell::open_comparison_with_dialog()
{
    // The same chooser as Open ULog, so SPECTRA_NO_NATIVE_DIALOGS applies.
    const std::string path = file_chooser_ ? file_chooser_() : std::string();
    if (path.empty())
        return false;

    return open_comparison_ulog(path);
}

}   // namespace spectra::adapters::px4
