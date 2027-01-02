// RosPluginWindow: what it stores in the window's file and as the last
// session, and how it comes back (see ros_saved_state.hpp).

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <spectra/axes.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <span>
#include <utility>

#include "bag_player.hpp"
#include "display/config_blob.hpp"
#include "figure_lines.hpp"
#include "plugin_guard.hpp"
#include "ros_bag_plots.hpp"
#include "ros_expressions.hpp"
#include "ros_live_plots.hpp"
#include "ros_plugin.hpp"
#include "ros_plugin_bag.hpp"
#include "ros_plugin_window.hpp"
#include "ros_saved_state.hpp"
#include "ros_start_config.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/overlay/toast_queue.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{
constexpr double kSettingsCheckS = 1.0;

std::optional<std::string> read_text(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), {});
}

}   // namespace

const RosPlotSpec* RosPluginWindow::spec_of(const LineSeries& line) const
{
    if (const RosPlotSpec* live = plots_->spec_of(line))
        return live;
    return bag_plots_ ? bag_plots_->spec_of(line) : nullptr;
}

RosSavedState RosPluginWindow::capture_settings() const
{
    RosCore&      core = plugin_.core();
    RosSavedState state;
    RosSession&   s   = state.session;
    state.time_source = plots_->time_source();
    state.history_s   = plots_->history_seconds();
    s.layout          = "default";
    s.time_window_s   = plots_->view_seconds();
    s.pruning_enabled = plots_->history_seconds() > 0.0;
    s.fixed_frame     = core.chosen_fixed_frame();
    if (const RosPluginBag* bag = plugin_.bag())
        s.bag_path = bag->is_open() ? bag->path() : bag->opening_path();
    for (const ExpressionPreset& p : expressions_->editor().presets())
        s.expression_presets.push_back({p.name, p.expression, p.variables});
    for (const auto& display : core.displays())
    {
        if (display)
            s.displays.push_back({display->type_id(),
                                  display->topic(),
                                  display->enabled(),
                                  display->serialize_config_blob()});
    }

    const Camera& camera     = panels_->scene_viewport().camera();
    s.camera_pose.azimuth    = camera.azimuth;
    s.camera_pose.elevation  = camera.elevation;
    s.camera_pose.distance   = camera.distance;
    s.camera_pose.target     = {camera.target.x, camera.target.y, camera.target.z};
    s.camera_pose.projection = camera.projection_mode == Camera::ProjectionMode::Orthographic
                                   ? "orthographic"
                                   : "perspective";
    s.camera_pose.fov        = camera.fov;
    std::ranges::copy(panels_->scene_viewport().background_rgba(),
                      s.scene_background_color.begin());
    return state;
}

RosSavedState RosPluginWindow::capture_session() const
{
    RosSavedState state = capture_settings();
    RosSession&   s     = state.session;
    s.node_name         = plugin_.core().config().node_name;
#ifdef SPECTRA_USE_IMGUI
    for (const std::string& id : panel_ids_)
        s.panels.by_id[id] = panel_visible(id.c_str());
#endif
    const auto columns = panels_->topic_list().column_visibility();
    s.topic_monitor    = {columns.show_type,
                          columns.show_hz,
                          columns.show_pubs,
                          columns.show_subs,
                          columns.show_bw,
                          columns.show_age,
                          columns.show_hidden};

    s.link_x = false;
    return state;
}

std::vector<RosSession> RosPluginWindow::capture_figures()
{
    const SpecOfFn          known = [this](const LineSeries& line) { return spec_of(line); };
    std::vector<RosSession> out;
    for (const Figure* fig : all_figures())
    {
        RosSession plots;
        if (!capture_plots(*fig, known, plots))
            continue;
        plots.link_x = std::ranges::any_of(
            fig->axes(),
            [&](const auto& ax) { return ax && host_.axis_links().is_linked(ax.get()); });
        out.push_back(std::move(plots));
    }
    return out;
}

void RosPluginWindow::apply_settings(const RosSavedState& state, OpenBag open_bag)
{
    const RosSession& s = state.session;
    if (state.time_source)
        set_time_source(*state.time_source);
    if (s.time_window_s > 0.0)
        plots_->set_view_seconds(s.time_window_s, all_figures());
    // spectra-ros kept no more than its time window; that is not taken over.
    if (state.history_s)
        plots_->set_history_seconds(*state.history_s);
    else
        plots_->set_history_seconds(
            s.pruning_enabled ? std::max(kDefaultHistorySeconds, s.time_window_s + s.prune_buffer_s)
                              : 0.0);

    RosCore& core = plugin_.core();
    core.set_fixed_frame(s.fixed_frame);
    core.clear_displays();
    for (const DisplaySessionEntry& e : s.displays)
    {
        auto display = core.display_registry().create(e.type_id);
        if (!display)
            continue;
        display->set_topic(e.topic);
        display->deserialize_config_blob(e.config_blob);
        display->set_enabled(e.enabled);
        core.add_display(std::move(display));
    }
    if (!s.expression_presets.empty())
    {
        std::vector<ExpressionPreset> presets;
        for (const ExpressionPresetEntry& p : s.expression_presets)
            presets.push_back({p.name, p.expression, p.variables});
        expressions_->editor().set_presets(presets);
    }

    Camera camera;
    camera.reset();
    camera.set_azimuth(static_cast<float>(s.camera_pose.azimuth));
    camera.set_elevation(static_cast<float>(s.camera_pose.elevation));
    camera.set_distance(static_cast<float>(s.camera_pose.distance));
    camera.set_target({s.camera_pose.target[0], s.camera_pose.target[1], s.camera_pose.target[2]});
    camera.set_fov(static_cast<float>(s.camera_pose.fov));
    camera.set_projection(s.camera_pose.projection == "orthographic"
                              ? Camera::ProjectionMode::Orthographic
                              : Camera::ProjectionMode::Perspective);
    panels_->scene_viewport().set_camera(camera);
    std::array<float, 4> background{};
    std::ranges::transform(s.scene_background_color,
                           background.begin(),
                           [](double v) { return static_cast<float>(v); });
    panels_->scene_viewport().set_background_rgba(background);

    open_saved_bag(s.bag_path, open_bag);
}

void RosPluginWindow::open_saved_bag(const std::string& path, OpenBag open_bag)
{
    RosPluginBag* bag = plugin_.bag();
    if (path.empty() || !bag)
        return;
    const std::string current = bag->is_opening() ? bag->opening_path() : bag->path();
    std::error_code   ec;
    if (!current.empty()
        && (open_bag == OpenBag::Stays || current == path
            || std::filesystem::equivalent(current, path, ec)))
        return;
    if (!std::filesystem::exists(path, ec))
    {
        // Else its plots wait for topics that nobody publishes, or show another bag.
        std::string text = path;
        if (!current.empty())
            text += "\nIts plots show the open bag " + current;
        const uint64_t toast =
            host_.toasts().warning("The bag of this file was not found", std::move(text));
        host_.toasts().set_lifetime(toast, ui::ToastQueue::ERROR_LIFETIME);
        host_.toasts().set_action(toast,
                                  "Open Bag...",
                                  [this, alive = std::weak_ptr<int>(alive_)]
                                  {
                                      if (!alive.expired())
                                          host_.commands().execute("ros.open_bag");
                                  });
        return;
    }
    bag->start_open(path,
                    [this, alive = std::weak_ptr<int>(alive_)](bool ok, const std::string& error)
                    {
                        if (!ok && !alive.expired())
                            host_.toasts().error("Could not open the bag", error);
                    });
}

void RosPluginWindow::apply_panels(const RosSavedState& state, OpenBag open_bag)
{
    const RosSession& s = state.session;
#ifdef SPECTRA_USE_IMGUI
    for (const std::string& id : panel_ids_)
    {
        if (id != "ros.display_windows")
            host_.panels().set_visible(id, s.panels.visible(id));
    }
#endif
    panels_->topic_list().set_column_visibility({.show_type   = s.topic_monitor.show_type,
                                                 .show_hz     = s.topic_monitor.show_hz,
                                                 .show_pubs   = s.topic_monitor.show_pubs,
                                                 .show_subs   = s.topic_monitor.show_subs,
                                                 .show_bw     = s.topic_monitor.show_bw,
                                                 .show_age    = s.topic_monitor.show_age,
                                                 .show_hidden = s.topic_monitor.show_hidden});
    apply_settings(state, open_bag);
}

void RosPluginWindow::apply_session(const RosSavedState& state, OpenBag open_bag)
{
    apply_panels(state, open_bag);
    const RosSession&       s       = state.session;
    std::vector<RosSession> figures = state.more_figures;
    figures.insert(figures.begin(), s);
    std::erase_if(figures,
                  [](const RosSession& plots)
                  { return plots.subscriptions.empty() && plots.expressions.empty(); });
    if (!figures.empty())
        when_bag_opened([this, figures = std::move(figures)] { add_session_figures(figures); });
}

void RosPluginWindow::add_session_figures(const std::vector<RosSession>& figures)
{
    for (const RosSession& plots : figures)
    {
        with_new_figure(
            [this, plots](Figure& fig)
            {
                build_plots(plots,
                            fig,
                            [this](const RosPlotSpec& spec, Axes& ax)
                            {
                                if (LineSeries* line = add_plot(spec, {}, ax))
                                    return line;
                                // Kept empty: the next start may be able to
                                // plot it (with the type's workspace sourced).
                                LineSeries& line = ax.line();
                                line.label(plot_label(spec));
                                line.set_data_binding(plot_binding(spec));
                                return &line;
                            });
                if (plots.link_x)
                    link_time_axes(fig);
            });
    }
}

void RosPluginWindow::link_time_axes(Figure& fig)
{
    std::vector<Axes*> linked;
    for (auto& ax : fig.axes_mut())
    {
        const auto xy = [](const auto& s)
        {
            const auto spec = parse_plot_binding(s->data_binding());
            return spec && spec->is_xy();
        };
        if (ax && std::ranges::none_of(ax->series(), xy))
            linked.push_back(ax.get());
    }
    if (linked.size() < 2)
        return;
    const LinkGroupId group = host_.axis_links().create_group("ROS time", LinkAxis::X);
    for (Axes* ax : linked)
        host_.axis_links().add_to_group(group, ax);
}

void RosPluginWindow::link_second_plot(Figure& fig)
{
    const auto of_topic = [](const std::unique_ptr<Axes>& ax)
    {
        return std::ranges::any_of(
            ax->series(),
            [](const auto& s) { return s && parse_plot_binding(s->data_binding()).has_value(); });
    };
    size_t plots = 0;
    for (const auto& ax : fig.axes())
    {
        if (!ax)
            continue;
        if (!of_topic(ax))
            return;
        ++plots;
    }
    if (plots == 2)
        link_time_axes(fig);
}

bool RosPluginWindow::open_session(const std::string& path, OpenBag open_bag)
{
    const std::optional<std::string> text = read_text(path);
    RosSavedState                    state;
    std::string                      error = "Cannot read " + path;
    if (!text || !from_text(*text, state, error))
    {
        host_.toasts().error("Could not open the session", error);
        return false;
    }
    apply_session(state, open_bag);
    session_path_ = path;
    return true;
}

bool RosPluginWindow::restore_last_session()
{
    const std::string                path = RosSessionManager::default_autosave_path();
    const std::optional<std::string> text = read_text(path);
    RosSavedState                    state;
    std::string                      error;
    if (!text)
        return false;   // the first start
    if (!from_text(*text, state, error))
    {
        SPECTRA_LOG_WARN("ros", "The last session was not restored from {}: {}", path, error);
        return false;
    }
    apply_session(state, OpenBag::Stays);
    return true;
}

std::string RosPluginWindow::file_settings(AddonSettings::Target target)
{
    // A file is not of this add-on unless something of it is in the window.
    RosSavedState state = capture_settings();
    RosSession&   s     = state.session;
    if (target == AddonSettings::Target::Layout)
        s.bag_path.clear();
    const bool only_grid = s.displays.size() == 1 && s.displays[0].type_id == "grid";
    bool       used      = (!s.displays.empty() && !only_grid) || !s.bag_path.empty()
                || !s.expression_presets.empty() || state.time_source != TimeSource::Receive
                || state.history_s != kDefaultHistorySeconds
                || s.time_window_s != kDefaultViewSeconds;
    for_each_line(all_figures(),
                  [&](const LineSeries& line, const Axes&)
                  { used = used || parse_plot_binding(line.data_binding()); });
    if (target == AddonSettings::Target::File)
        state.lines = saved_lines();
    return used ? to_text(state) : std::string();
}

void RosPluginWindow::restore_file_settings(const std::string& text)
{
    RosSavedState state;
    std::string   error;
    if (!from_text(text, state, error))
    {
        host_.toasts().error("The ROS settings of this file were not read", error);
        return;
    }
    // One that is being opened was asked for on the command line, with this file.
    apply_settings(
        state,
        plugin_.bag() && plugin_.bag()->is_opening() ? OpenBag::Stays : OpenBag::Replaced);
    // The figures are there already (a document, or the add-on came later).
    // Their samples stay until "Reconnect Saved Plots".
    const std::vector<Figure*> figures = all_figures();
    for (const RosSavedState::Line& saved : state.lines)
    {
        if (saved.figure >= figures.size() || saved.axes >= figures[saved.figure]->axes().size())
            continue;
        Axes* ax = figures[saved.figure]->axes_mut()[saved.axes].get();
        if (ax && saved.right)
            ax = ax->twin();
        if (ax && saved.series < ax->series().size())
            ax->series_mut()[saved.series]->set_data_binding(saved.binding);
    }
    when_bag_opened(
        [this, of_bag = !state.session.bag_path.empty()]
        {
            size_t recorded = 0;
            for_each_line(all_figures(),
                          [&](LineSeries& line, Axes& ax)
                          {
                              const auto spec = parse_plot_binding(line.data_binding());
                              if (!spec || spec_of(line))
                                  return;
                              if (line.point_count() == 0)
                              {
                                  bind_line(line, ax, *spec);
                                  return;
                              }
                              ++recorded;
                              if (ax.has_presented_buffer())
                              {
                                  // Nothing comes in: a view of the samples, not a live one.
                                  const AxisLimits x = ax.x_limits();
                                  ax.presented_buffer(0.0f);
                                  ax.xlim(x.min, x.max);
                              }
                          });
            if (recorded == 0 || of_bag)
                return;
            const uint64_t toast = host_.toasts().info(
                recorded == 1 ? "1 ROS plot shows recorded samples"
                              : std::to_string(recorded) + " ROS plots show recorded samples",
                "They are not connected to ROS");
            host_.toasts().set_lifetime(toast, ui::ToastQueue::ERROR_LIFETIME);
            host_.toasts().set_action(toast,
                                      "Reconnect",
                                      [this, alive = std::weak_ptr<int>(alive_)]
                                      {
                                          if (!alive.expired())
                                              guarded(plugin_.errors(),
                                                      "ROS reconnect",
                                                      [&] { reconnect_saved_plots(); });
                                      });
        });
    watched_settings_ = watched_settings();
}

std::vector<RosSavedState::Line> RosPluginWindow::saved_lines()
{
    std::vector<RosSavedState::Line> out;
    const std::vector<Figure*>       figures = all_figures();
    for (size_t f = 0; f < figures.size(); ++f)
    {
        const auto& axes = figures[f]->axes();
        for (size_t a = 0; a < axes.size(); ++a)
        {
            for (const Axes* ax : {axes[a].get(), axes[a] ? axes[a]->twin() : nullptr})
            {
                for (size_t s = 0; ax && s < ax->series().size(); ++s)
                {
                    const std::string& uri = ax->series()[s]->data_binding();
                    if (parse_plot_binding(uri))
                        out.push_back({f, a, s, uri, ax->is_twin()});
                }
            }
        }
    }
    return out;
}

void RosPluginWindow::reconnect_saved_plots()
{
    const auto recorded = std::make_shared<std::vector<RecordedLine>>();
    for_each_line(all_figures(),
                  [&](LineSeries& line, Axes& ax)
                  {
                      const auto spec = parse_plot_binding(line.data_binding());
                      if (!spec || spec_of(line))
                          return;
                      RecordedLine before{line.instance_id(), *spec, {}, {}, ax.explicit_xlim()};
                      const size_t count = line.point_count();
                      before.x.reserve(count);
                      before.y.reserve(count);
                      for (size_t i = 0; i < count; ++i)
                      {
                          before.x.push_back(line.x_offset() - line.time_shift() + line.x_at(i));
                          before.y.push_back(line.y_offset() + line.y_at(i));
                      }
                      if (go_live(line, ax, *spec))
                          recorded->push_back(std::move(before));
                  });
    if (recorded->empty())
    {
        host_.toasts().info("No saved ROS plots to reconnect", "");
        return;
    }

    // The samples are kept nowhere else: Undo brings them back.
    UndoAction step;
    step.description = "Reconnect saved ROS plots";
    step.owner       = this;
    step.bytes       = [recorded]
    {
        size_t bytes = 0;
        for (const RecordedLine& r : *recorded)
            bytes += (r.x.capacity() + r.y.capacity()) * sizeof(double);
        return bytes;
    };
    step.undo_fn = [this, recorded]
    {
        for (const RecordedLine& r : *recorded)
        {
            const auto [line, ax] = find_line(all_figures(), r.instance);
            if (!line)
                continue;
            plots_->release(r.instance);
            if (bag_plots_)
                bag_plots_->release(r.instance);
            line->set_x(std::span<const double>(r.x));
            line->set_y(std::span<const double>(r.y));
            ax->presented_buffer(0.0f);
            if (r.xlim)
                ax->xlim(r.xlim->min, r.xlim->max);
            else
                ax->clear_xlim();
        }
    };
    step.redo_fn = [this, recorded]
    {
        for (const RecordedLine& r : *recorded)
        {
            const auto [line, ax] = find_line(all_figures(), r.instance);
            if (line)
                go_live(*line, *ax, r.spec);
        }
    };
    host_.undo().push(std::move(step));
    const size_t count = recorded->size();
    host_.toasts().info("Reconnected " + std::to_string(count) + (count == 1 ? " plot" : " plots"),
                        "Undo brings the recorded samples back");
}

bool RosPluginWindow::go_live(LineSeries& line, Axes& ax, const RosPlotSpec& spec)
{
    const BindingResult result = bind_line(line, ax, spec);
    if (result.status == BindingStatus::Unresolved)
    {
        set_status(result.message, true);
        return false;
    }
    line.set_x(std::span<const double>{});
    line.set_y(std::span<const double>{});
    return true;
}

void RosPluginWindow::resume_lost_lines()
{
    std::map<uint64_t, RosPlotSpec>& lost = plugin_.lost_lines();
    if (lost.empty())
        return;
    for_each_line(all_figures(),
                  [&](LineSeries& line, Axes& ax)
                  {
                      const auto entry = lost.extract(line.instance_id());
                      if (entry.empty() || spec_of(line))
                          return;
                      std::string error;
                      if (!plots_->resume(line, ax, entry.mapped(), error))
                          set_status(error, true);
                  });
}

BindingResult RosPluginWindow::bind_line(LineSeries& line, Axes& ax, const RosPlotSpec& spec)
{
    std::string error;
    if (bag_plots_ && bag_plots_->has(spec))
    {
        plots_->release(line.instance_id());
        if (bag_plots_->fill(line, ax, spec, error))
            return {BindingStatus::Bound, "from the open bag"};
        return {BindingStatus::Unresolved, error};
    }
    if (!plots_->bind(line, ax, spec, error))
        return {BindingStatus::Unresolved, error};
    if (plots_->topics_known(spec))
        return {BindingStatus::Bound, "live"};
    return {BindingStatus::Waiting, "waiting for " + plot_label(spec)};
}

BindingResult RosPluginWindow::resolve_binding(const std::string& uri,
                                               Series&            series,
                                               FigureId           figure)
{
    const auto spec = parse_plot_binding(uri);
    if (!spec)
        return {BindingStatus::Unresolved, "not a ROS plot"};
    BindingResult result{BindingStatus::Unresolved, "a ROS plot needs a line in a 2D plot"};
    Figure*       fig = host_.figures().get_figure(figure);
    if (!fig)
        return result;
    for_each_line({&fig, 1},
                  [&](LineSeries& line, Axes& ax)
                  {
                      if (&line == &series)
                          result = bind_line(line, ax, *spec);
                  });
    return result;
}

std::string RosPluginWindow::watched_settings() const
{
    // The camera, the bag, the frame picked by itself and the places of windows are saved
    // too, but are no edit of the file.
    RosSavedState state = capture_settings();
    RosSession&   s     = state.session;
    s.camera_pose       = {};
    s.bag_path.clear();
    s.fixed_frame.clear();
    if (!watches_displays_ || (s.displays.size() == 1 && s.displays[0].type_id == "grid"))
        s.displays.clear();
    for (DisplaySessionEntry& display : s.displays)
        display.config_blob = without_window_place(display.config_blob);
    return to_text(state);
}

void RosPluginWindow::state_tick(double now_s)
{
    if (now_s - last_settings_check_s_ < kSettingsCheckS)
        return;
    last_settings_check_s_ = now_s;
    const bool  displays   = plugin_.scene_owner() == this;
    const bool  other      = std::exchange(watches_displays_, displays) != displays;
    std::string now        = watched_settings();
    if (watched_settings_.empty() || other)
        watched_settings_ = std::move(now);
    else if (now != watched_settings_)
    {
        watched_settings_ = std::move(now);
        host_.file_settings_changed();
    }
}

}   // namespace spectra::adapters::ros2
