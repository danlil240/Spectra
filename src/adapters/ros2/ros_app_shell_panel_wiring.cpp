#include "ros_app_shell.hpp"

#include "ui/shell/panel.hpp"
#include "ui/theme/icons.hpp"

namespace spectra::adapters::ros2
{

namespace
{
using spectra::ui::Icon;
using spectra::ui::shell::CallbackPanel;
using spectra::ui::shell::DockSlot;
using spectra::ui::shell::PanelInfo;
}   // namespace

// ---------------------------------------------------------------------------
// RosPanelActions: what this window does when its ROS panels ask
// ---------------------------------------------------------------------------

void RosAppShell::request_select_topic(const std::string& topic, const std::string& type_hint)
{
    on_topic_selected(topic, type_hint);
}

void RosAppShell::request_plot(const std::string& topic_field, const std::string& type_hint)
{
    add_topic_plot(topic_field, type_hint);
}

void RosAppShell::request_plot_field(const std::string& topic,
                                     const std::string& field,
                                     const std::string& type)
{
    // Plotted by draw() once the frame's panels have run.
    workspace_state_.select_topic(topic, type);
    workspace_state_.select_field(field);
    workspace_state_.request_plot();
}

void RosAppShell::request_plot_drop(const FieldDragPayload& payload, PlotTarget target)
{
    handle_plot_request(payload, target);
}

void RosAppShell::request_show_panel(const char* id)
{
    set_panel_visible(id, true);
}

void RosAppShell::request_show_log_time(int64_t stamp_ns)
{
    show_log_time(stamp_ns);
}

bool RosAppShell::request_open_bag(const std::string& path)
{
    return open_bag(path);
}

void RosAppShell::request_close_bag()
{
    close_bag();
}

bool RosAppShell::is_favorite_topic(const std::string& topic) const
{
    return favorite_topics_.contains(topic);
}

void RosAppShell::toggle_favorite_topic(const std::string& topic)
{
    if (topic.empty())
        return;
    if (favorite_topics_.contains(topic))
        favorite_topics_.erase(topic);
    else
        favorite_topics_.insert(topic);
    if (session_mgr_)
    {
        std::vector<std::string> favorites(favorite_topics_.begin(), favorite_topics_.end());
        session_mgr_->save_favorites(favorites);
    }
}

void RosAppShell::notify_plot_rejected(int slot)
{
    const auto* entry = subplot_mgr_ ? subplot_mgr_->slot_entry_pub(slot) : nullptr;
    if (entry && entry->axis_mode == AxisMode::CustomAxes)
        set_status("XY plot holds one series", 3.0f, StatusSeverity::Warning);
    else
        set_status("Already plotted in this subplot", 3.0f, StatusSeverity::Warning);
}

void RosAppShell::handle_plot_request(const FieldDragPayload& payload, PlotTarget target)
{
    if (!payload.valid())
        return;

    std::string topic_field = payload.topic_name;
    if (!payload.field_path.empty())
        topic_field += ':' + payload.field_path;

    // If workspace has an active subplot selection, target that slot.
    if (target == PlotTarget::CurrentAxes && workspace_state_.active_subplot_idx > 0
        && subplot_mgr_)
    {
        const int   slot  = workspace_state_.active_subplot_idx;
        std::string field = payload.field_path;
        if (field.empty())
            field = default_numeric_field(payload.topic_name, payload.type_name);
        if (!field.empty())
        {
            const SubplotHandle h =
                subplot_mgr_->add_plot(slot, payload.topic_name, field, payload.type_name);
            if (h.valid())
                set_panel_visible("ros.plot_area", true);
            else
                notify_plot_rejected(slot);
            return;
        }
    }

    add_topic_plot(topic_field);
}

#ifdef SPECTRA_USE_IMGUI
void RosAppShell::on_register_panels()
{
    auto add_panel = [this](const char* id,
                            const char* title,
                            const char* category,
                            Icon        icon,
                            DockSlot    slot,
                            bool        default_visible,
                            auto        draw_fn)
    {
        PanelInfo info;
        info.id              = id;
        info.title           = title;
        info.category        = category;
        info.icon            = icon;
        info.slot            = slot;
        info.default_visible = default_visible;
        panels().add(std::make_unique<CallbackPanel>(std::move(info), std::move(draw_fn)));
    };

    // The ROS panels around the two of spectra-ros, in the order they always had.
    if (ros_panels_)
        ros_panels_->register_topic_panels(panels());

    add_panel("ros.plot_area",
              "Plot Area",
              "Plots",
              Icon::ChartLine,
              DockSlot::Center,
              true,
              [this](bool* p_open) { draw_plot_area(p_open); });

    add_panel("ros.expression_editor",
              "Expression Editor",
              "Plots",
              Icon::Function,
              DockSlot::Floating,
              false,
              [this](bool* p_open) { draw_expression_editor(p_open); });

    if (ros_panels_)
        ros_panels_->register_tool_panels(panels());

    for (const auto& [id, visible] : pending_panel_visibility_)
        panels().set_visible(id, visible);
}
#endif

}   // namespace spectra::adapters::ros2
