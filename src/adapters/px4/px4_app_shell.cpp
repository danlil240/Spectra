#include "px4_app_shell.hpp"

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "ui/window/window_manager.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "../../../third_party/tinyfiledialogs.h"
    #include "../../ui/dialog_env_guard.hpp"
    #include "../../ui/native_dialog_policy.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/shell/app_shell.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <memory>
#include <cstring>
#include <filesystem>
#include <span>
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

// ---------------------------------------------------------------------------
// Predefined auto-plot groups — flight-review style.
// Each entry: { group_title, ylabel, [ {topic, field, array_idx}, ... ] }
// Fields are tried in order; only those present in the ULog are added.
// ---------------------------------------------------------------------------

struct FieldDef
{
    const char* topic;
    const char* field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    const char* label_override{nullptr};
    float       scale{1.0f};
};

struct GroupDef
{
    const char*           title;
    const char*           ylabel;
    std::vector<FieldDef> fields;
};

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

constexpr float kRadToDeg = 57.29577951308232f;

std::string display_name(const std::string& path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    return name.empty() ? path : name;
}

void scale_values(std::vector<float>& v, float scale)
{
    if (scale == 1.0f)
        return;
    for (float& x : v)
        x *= scale;
}

static const GroupDef k_auto_plot_groups[] = {
    {"Attitude setpoint (deg)",
     "deg",
     {
         {"vehicle_attitude_setpoint", "roll_body", -1, 0, "roll sp", kRadToDeg},
         {"vehicle_attitude_setpoint", "pitch_body", -1, 0, "pitch sp", kRadToDeg},
         {"vehicle_attitude_setpoint", "yaw_body", -1, 0, "yaw sp", kRadToDeg},
     }},
    {"Angular Velocity (rad/s)",
     "rad/s",
     {
         {"vehicle_angular_velocity", "xyz", 0, 0, "roll rate"},
         {"vehicle_angular_velocity", "xyz", 1, 0, "pitch rate"},
         {"vehicle_angular_velocity", "xyz", 2, 0, "yaw rate"},
         {"vehicle_rates_setpoint", "roll", -1, 0, "roll rate sp"},
         {"vehicle_rates_setpoint", "pitch", -1, 0, "pitch rate sp"},
         {"vehicle_rates_setpoint", "yaw", -1, 0, "yaw rate sp"},
     }},
    {"Altitude (m)",
     "m",
     {
         {"vehicle_local_position", "z", -1, 0, "altitude (−z)", -1.0f},
         {"vehicle_local_position_setpoint", "z", -1, 0, "altitude sp (−z)", -1.0f},
     }},
    {"Velocity (m/s)",
     "m/s",
     {
         {"vehicle_local_position", "vx", -1, 0, "vx"},
         {"vehicle_local_position", "vy", -1, 0, "vy"},
         {"vehicle_local_position", "vz", -1, 0, "vz"},
     }},
    {"Acceleration (m/s²)",
     "m/s²",
     {
         {"sensor_combined", "accelerometer_m_s2", 0, 0, "ax"},
         {"sensor_combined", "accelerometer_m_s2", 1, 0, "ay"},
         {"sensor_combined", "accelerometer_m_s2", 2, 0, "az"},
     }},
    {"Battery voltage (V)",
     "V",
     {
         {"battery_status", "voltage_v", -1, 0, "voltage (V)"},
     }},
    {"Battery current (A)",
     "A",
     {
         {"battery_status", "current_a", -1, 0, "current (A)"},
     }},
    {"Actuator Outputs",
     "output",
     {
         {"actuator_outputs", "output", 0, 0, "motor 1"},
         {"actuator_outputs", "output", 1, 0, "motor 2"},
         {"actuator_outputs", "output", 2, 0, "motor 3"},
         {"actuator_outputs", "output", 3, 0, "motor 4"},
     }},
    {"Airspeed (m/s)",
     "m/s",
     {
         {"airspeed", "indicated_airspeed_m_s", -1, 0, "IAS"},
         {"airspeed", "true_airspeed_m_s", -1, 0, "TAS"},
     }},
};

}   // namespace

// ---------------------------------------------------------------------------
// parse_px4_args
// ---------------------------------------------------------------------------

Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out)
{
    Px4AppConfig cfg;
    cfg.recent_files_path = Px4RecentFiles::default_path();

    static const char* const kUsage =
        "Usage: spectra-px4 [options] [FILE.ulg]\n"
        "  --ulog FILE         Open ULog file on launch\n"
        "  --host HOST         Unused (kept for compatibility); the link listens on all "
        "interfaces\n"
        "  --port PORT         MAVLink UDP listen port (default 14540; 14550 = GCS link)\n"
        "  --connect           Auto-connect to MAVLink on launch\n"
        "  --window-s SEC      History window for real-time plots (default 60)\n"
        "  --chunked           Use chunked series (large logs, long live sessions)\n"
        "  --budget BYTES      Memory budget for chunked series (0 = unlimited)\n"
        "  --help              Show this help\n";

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
        else if (arg == "--host" && i + 1 < argc)
        {
            cfg.host = argv[++i];
        }
        else if (arg == "--port" && i + 1 < argc)
        {
            cfg.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        }
        else if (arg == "--connect")
        {
            cfg.auto_connect = true;
        }
        else if (arg == "--window-s" && i + 1 < argc)
        {
            cfg.time_window_s = std::atof(argv[++i]);
        }
        else if (arg == "--chunked")
        {
            cfg.use_chunked = true;
        }
        else if (arg == "--budget" && i + 1 < argc)
        {
            cfg.chunked_memory_budget = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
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
    shutdown();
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
    live_panel_->set_port(cfg_.port);
    live_panel_->set_connect_callback([this](uint16_t port) { connect_live(port); });
    live_panel_->set_disconnect_callback([this]() { disconnect_live(); });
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
        [this](const std::string& topic, const std::string& field, int array_idx, uint8_t multi_id)
        {
            // Same path as a drop: on an auto-plot it joins the first subplot.
            drop_field(make_field_drag_payload(topic, field, array_idx, false, multi_id));
        });

    // Load the recent-files list before the launch file is pushed onto it.
    recent_.set_path(cfg_.recent_files_path);
    if (!recent_.path().empty())
        recent_.load();
    recent_menu_dirty_ = true;

    // Open initial ULog file if specified.
    if (!cfg_.ulog_file.empty())
    {
        // Blocking: the log must be there before the first frame.
        if (!open_ulog_blocking(cfg_.ulog_file))
        {
            SPECTRA_LOG_ERROR("px4", "failed to open ULog: {}", last_load_error_);
        }
    }

    // Auto-connect if requested.
    if (cfg_.auto_connect)
        connect_live(cfg_.port);

#ifdef SPECTRA_USE_IMGUI
    initialize();
#endif
    refresh_recent_menu();

    return true;
}

// ---------------------------------------------------------------------------
// connect_live
// ---------------------------------------------------------------------------

void Px4AppShell::connect_live(uint16_t port)
{
    cfg_.port = port;
    if (bridge_.state() != BridgeState::Disconnected)
        bridge_.shutdown();   // lets init() accept a new port after Error / Connected
    bridge_.init(cfg_.host, cfg_.port);
    bridge_.start();
    for (auto& fp : plots_)
        fp->mgr.set_bridge(&bridge_);
    if (live_panel_)
        live_panel_->set_port(cfg_.port);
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
    cancel_load();
    bridge_.shutdown();
    reader_.close();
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

    // Pull new live samples (a no-op without a bridge or new messages).
    for (auto& fp : plots_)
        fp->mgr.poll();

    sync_canvas_figure();
    refresh_recent_menu();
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
    draw_frame();
    draw_field_drop_target();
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

    // A newer open replaces the one in flight; the loaded log is untouched
    // until the new one has parsed.
    cancel_load();

    auto job  = std::make_unique<LoadJob>();
    job->path = path;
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

    if (!job.ok)
    {
        // The log that was open stays loaded.
        last_load_ok_    = false;
        last_load_error_ = job.error;
        set_panel_visible("px4.ulog_file", true);
        toasts_->error("Could not open " + display_name(path) + ": " + job.error);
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

    for (auto& fp : plots_)
    {
        fp->mgr.load_ulog(reader_);
        // Every figure keeps its groups but shows the new log's samples;
        // fields the new log lacks are dropped.
        if (!fp->groups.empty() || fp->mgr.field_count() > 0)
        {
            reload_groups(*fp);
            sync_figure(*fp, true);
        }
    }
    set_panel_visible("px4.ulog_file", true);
    last_open_error_.clear();
    toasts_->success("Opened " + display_name(path) + ": " + std::to_string(reader_.topic_count())
                     + " topics, " + std::to_string(reader_.dropouts().size()) + " dropouts");
    recent_.push(path);
    recent_menu_dirty_ = true;

    // Generate flight-review-style plots on file open, but only into a figure
    // the user has not plotted anything in (other figures keep their groups,
    // now showing the new log's data).
    adopt_manager_fields(active_plots());
    if (active_plots().groups.empty())
        auto_plot_ulog();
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

void Px4AppShell::auto_plot_ulog()
{
    if (!reader_.is_open())
        return;

    refresh_figure_targets();
    FigurePlots& fp = active_plots();

    if (!fp.mgr.has_ulog_data())
        fp.mgr.load_ulog(reader_);
    adopt_manager_fields(fp);   // fields added by hand count as plotted

    const auto topics       = fp.mgr.available_topics();
    auto       topic_exists = [&](const char* t)
    { return std::find(topics.begin(), topics.end(), std::string(t)) != topics.end(); };

    for (const auto& gdef : k_auto_plot_groups)
    {
        SubplotGroup group;
        group.title  = gdef.title;
        group.ylabel = gdef.ylabel;

        for (const auto& fdef : gdef.fields)
        {
            if (!topic_exists(fdef.topic))
                continue;

            AutoPlotField apf;
            apf.topic     = fdef.topic;
            apf.field     = fdef.field;
            apf.array_idx = fdef.array_idx;
            apf.multi_id  = fdef.multi_id;
            if (has_key(fp, apf.key()))
                continue;   // already plotted, by hand or by an earlier Auto Plot

            // Extract the field; skip it when the log does not have it.
            std::vector<double> times;
            std::vector<float>  values;
            if (!fp.mgr.extract_ulog_field(fdef.topic,
                                           fdef.field,
                                           fdef.array_idx,
                                           fdef.multi_id,
                                           times,
                                           values))
                continue;

            apf.label =
                fdef.label_override
                    ? fdef.label_override
                    : (fdef.array_idx >= 0 ? std::string(fdef.topic) + "." + fdef.field + "["
                                                 + std::to_string(fdef.array_idx) + "]"
                                           : std::string(fdef.topic) + "." + fdef.field);

            apf.scale = fdef.scale;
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
void Px4AppShell::reload_groups(FigurePlots& fp)
{
    for (auto& group : fp.groups)
    {
        std::vector<AutoPlotField> kept;
        for (auto& apf : group.fields)
        {
            if (apf.live)
            {
                kept.push_back(std::move(apf));
                continue;
            }
            std::vector<double> times;
            std::vector<float>  values;
            if (!fp.mgr.extract_ulog_field(apf.topic,
                                           apf.field,
                                           apf.array_idx,
                                           apf.multi_id,
                                           times,
                                           values)
                || times.empty())
                continue;
            scale_values(values, apf.scale);
            apf.times  = std::move(times);
            apf.values = std::move(values);
            kept.push_back(std::move(apf));
        }
        if (kept.size() != group.fields.size())
            group.style_dirty = true;
        group.fields = std::move(kept);
    }
    std::erase_if(fp.groups, [](const SubplotGroup& g) { return g.fields.empty(); });

    // Manager fields the new log cannot supply would come back as empty plots.
    for (size_t i = fp.mgr.field_count(); i-- > 0;)
    {
        const PlotField& pf = fp.mgr.fields()[i];
        if (!is_live_field(pf) && pf.times.empty())
            fp.mgr.remove_field(i);
    }
}

bool Px4AppShell::is_live_field(const PlotField& pf) const
{
    // A field whose topic the open log does not hold can only be a live channel.
    return !reader_.is_open() || !reader_.data_for(pf.topic, pf.multi_id);
}

bool Px4AppShell::has_key(const FigurePlots& fp, const SeriesKey& key)
{
    for (const auto& group : fp.groups)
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
// close_all_plots
// ---------------------------------------------------------------------------

void Px4AppShell::close_all_plots()
{
    refresh_figure_targets();
    FigurePlots& fp = active_plots();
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

    // Expand the drop to the fields it names: one field, or a whole topic.
    std::vector<FieldKey> keys;
    if (!field.empty())
        keys.push_back({field, payload.array_idx});
    else if (payload.live)
    {
        if (auto latest = bridge_.channel_latest(topic))
            for (const auto& f : latest->fields)
                keys.push_back({f.name, -1});
    }
    else
    {
        // topic_fields() lists full paths ("q[2]", "pos.x"); they plot as-is.
        for (const auto& k : fp->mgr.topic_fields(topic, payload.multi_id))
            keys.push_back({k, -1});
    }
    if (keys.empty())
    {
        toasts_->warning("Nothing to plot", "Topic " + topic + " has no fields in this source.");
        return false;
    }

    if (!payload.live && !reader_.data_for(topic, payload.multi_id))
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
        apf.label     = topic + "." + k.name
                    + (k.array_idx >= 0 ? "[" + std::to_string(k.array_idx) + "]" : "");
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
            if (!fp->mgr.extract_ulog_field(topic,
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
            toasts_->warning("Already plotted", topic + " is already in this figure.");
        else
            toasts_->warning("Nothing to plot", topic + " has no plottable samples in this log.");
        return false;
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
            file_panel_->set_plot_manager(*mgr);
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
    const auto id = link_mgr_->create_group("px4 time", spectra::LinkAxis::X);
    for (auto& ax : fp.figure->axes_mut())
        if (ax)
            link_mgr_->add_to_group(id, ax.get());
    fp.link_group = id;
}

void Px4AppShell::set_toast_queue(spectra::ui::ToastQueue* queue)
{
    toasts_ = queue ? queue : &own_toasts_;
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
    fp.placeholder_styled = false;
    fp.last_revision      = static_cast<uint64_t>(-1);
}

std::pair<int, int> Px4AppShell::auto_plot_grid(int num_groups)
{
    if (num_groups <= 3)
        return {std::max(1, num_groups), 1};
    // Tile into columns so each plot keeps a usable height instead of stacking
    // every group into one column that overflows the canvas.  Rows are capped
    // at three for up to nine groups; beyond that the canvas scrolls.
    const int cols = num_groups <= 6 ? 2 : 3;
    const int rows = (num_groups + cols - 1) / cols;
    return {rows, cols};
}

// ---------------------------------------------------------------------------
// sync_groups — one subplot per group; series are created, updated and removed
// only through the ownership list, so a series the user (or a transform) added
// to an axes is never touched.
// ---------------------------------------------------------------------------

namespace
{

bool axes_hold(const spectra::Axes& ax, const spectra::Series* s)
{
    for (const auto& sp : ax.series())
        if (sp.get() == s)
            return true;
    return false;
}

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
        const auto& sv = axp->series();
        for (size_t j = 0; j < sv.size(); ++j)
            if (sv[j].get() == s)
            {
                axp->remove_series(j);
                return;
            }
    }
}

}   // namespace

void Px4AppShell::sync_groups(FigurePlots& fp, bool force)
{
    spectra::Figure* fig = fp.figure;
    if (!fig)
        return;

    auto& axes_vec = fig->axes_mut();

    // Drop the series of fields that are no longer in any group.
    for (size_t i = fp.owned.size(); i-- > 0;)
    {
        if (has_key(fp, fp.owned[i].key))
            continue;
        remove_series_anywhere(*fig, fp.owned[i].series);
        fp.owned.erase(fp.owned.begin() + static_cast<ptrdiff_t>(i));
    }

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
        if (!fp.placeholder_styled)
        {
            ax.title(reader_.is_open() ? "PX4 ULog — no data" : "PX4");
            ax.xlabel("time (s)");
            ax.ylabel("");
            fp.placeholder_styled = true;
        }
        fig->legend().visible = false;
        fp.last_revision      = revision;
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
                follow_live_ = false;
        }
    }
    bool live_changed = false;   // a live series got new points or was (re)built

    for (size_t i = 0; i < n; ++i)
    {
        auto& group = fp.groups[i];
        auto& ax    = *axes_vec[i];

        if (group.style_dirty || group.styled_axes != &ax)
        {
            ax.title(group.title);
            ax.xlabel("time (s)");
            ax.ylabel(group.ylabel);
            ax.grid(true);
            ax.show_border(true);
            group.style_dirty = false;
            group.styled_axes = &ax;
        }

        bool changed = false;
        for (auto& f : group.fields)
        {
            const SeriesKey  key = f.key();
            auto             it  = std::find_if(fp.owned.begin(),
                                   fp.owned.end(),
                                   [&](const OwnedSeries& o) { return o.key == key; });
            spectra::Series* s   = it != fp.owned.end() ? it->series : nullptr;
            if (s && !axes_hold(ax, s))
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
            const std::vector<double>& src_times  = live_src ? live_src->times : f.times;
            const std::vector<float>&  src_values = live_src ? live_src->values : f.values;

            if (!s)
            {
                // First plotted: build from the whole history; what is pending
                // is already in it.
                if (cfg_.use_chunked)
                {
                    auto& cs = ax.chunked_line();
                    cs.set_data(to_f32(src_times), src_values);
                    cs.label(f.label);
                    cs.enable_lod(true);
                    if (cfg_.chunked_memory_budget > 0)
                        cs.set_memory_budget(cfg_.chunked_memory_budget);
                    s = &cs;
                }
                else
                {
                    auto& ls = add_line(ax, src_times, src_values);
                    ls.label(f.label);
                    s = &ls;
                }
                if (it != fp.owned.end())
                    it->series = s;
                else
                    fp.owned.push_back({key, s});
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
                    chunked->set_data(to_f32(f.times), f.values);
                else if (auto* line = dynamic_cast<spectra::LineSeries*>(s))
                {
                    line->set_x(std::span<const double>(f.times));
                    line->set_y(f.values);
                }
                changed = true;
            }
        }

        // Fit when a series was built or replaced, so user zoom is preserved
        // while live points stream in.  Y stays on autoscale until the user
        // sets its limits.
        if (changed)
            ax.auto_fit();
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

}   // namespace spectra::adapters::px4
