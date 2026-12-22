#include "ros_plots_panel.hpp"

#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <utility>

#include "ros_core.hpp"
#include "ros_expressions.hpp"
#include "ros_live_plots.hpp"
#include "ros_start_config.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

RosPlotsPanel::RosPlotsPanel(RosCore& core, RosLivePlots& plots, Actions actions)
    : core_(core), plots_(plots), actions_(std::move(actions))
{
}

void RosPlotsPanel::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::Begin("Live Plots", p_open))
    {
        draw_time_settings();
        ImGui::Separator();
        draw_new_xy();
        ImGui::Separator();
        draw_lines();
    }
    ImGui::End();
#else
    (void)p_open;
#endif
}

void RosPlotsPanel::draw_time_settings()
{
#ifdef SPECTRA_USE_IMGUI
    bool        changed = false;
    const float field_w = ImGui::GetFontSize() * 8.0f;
    double      view    = plots_.view_seconds();
    ImGui::SetNextItemWidth(field_w);
    if (ImGui::InputDouble("Time window (s)",
                           &view,
                           0.0,
                           0.0,
                           "%g",
                           ImGuiInputTextFlags_EnterReturnsTrue))
    {
        const std::vector<Figure*> figures = actions_.figures();
        plots_.set_view_seconds(view, figures);
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("What a plot that follows the newest data shows");

    bool keep_all = plots_.history_seconds() <= 0.0;
    if (ImGui::Checkbox("Keep all samples", &keep_all))
    {
        plots_.set_history_seconds(keep_all ? 0.0 : kDefaultHistorySeconds);
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Up to %zu points per line", RosLivePlots::kMaxPoints);
    if (!keep_all)
    {
        double history = plots_.history_seconds();
        ImGui::SetNextItemWidth(field_w);
        if (ImGui::InputDouble("History (s)",
                               &history,
                               0.0,
                               0.0,
                               "%g",
                               ImGuiInputTextFlags_EnterReturnsTrue)
            && history > 0.0)
        {
            plots_.set_history_seconds(history);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Older samples are removed, except those on screen");
    }

    constexpr const char* kClocks = "Arrival\0Header stamp\0Header stamp if near\0";
    int                   clock   = static_cast<int>(plots_.time_source());
    ImGui::SetNextItemWidth(field_w);
    if (ImGui::Combo("Time of a sample", &clock, kClocks))
    {
        actions_.set_time_source(static_cast<TimeSource>(clock));
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("When the message arrived, or its header.stamp. The last one uses the\n"
                          "stamp only within 5 s of the clock. Live lines start again.");
    if (changed)
        this->changed();
#endif
}

void RosPlotsPanel::draw_new_xy()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::CollapsingHeader("New XY plot"))
        return;
    const auto choose = [](const char* label, std::string& value, auto&& list)
    {
        bool picked = false;
        if (ImGui::BeginCombo(label, value.c_str()))
        {
            for (const std::string& item : list())
            {
                if (ImGui::Selectable(item.c_str(), item == value))
                {
                    value  = item;
                    picked = true;
                }
            }
            ImGui::EndCombo();
        }
        return picked;
    };
    const auto fields = [&] { return plottable_fields(core_, core_.topic_type(xy_.topic)); };
    if (choose("Topic", xy_.topic, [&] { return plottable_topics(core_); }))
    {
        xy_.x_field.clear();
        xy_.field.clear();
    }
    ImGui::BeginDisabled(xy_.topic.empty());
    choose("X", xy_.x_field, fields);
    choose("Y", xy_.field, fields);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(xy_.x_field.empty() || xy_.field.empty());
    if (ImGui::Button("Plot"))
        actions_.plot(xy_);
    ImGui::EndDisabled();
#endif
}

void RosPlotsPanel::draw_lines()
{
#ifdef SPECTRA_USE_IMGUI
    const std::vector<Figure*>                figures = actions_.figures();
    const std::vector<RosLivePlots::LivePlot> lines   = plots_.plots(figures);
    if (lines.empty())
    {
        ImGui::TextDisabled("No live plots. Drag a field from the Topic Monitor onto a plot.");
        return;
    }
    constexpr ImGuiTableFlags flags =
        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("##live_plots", 3, flags))
        return;
    ImGui::TableSetupColumn("Line", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Scale", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableHeadersRow();
    for (const RosLivePlots::LivePlot& line : lines)
    {
        ImGui::PushID(static_cast<int>(line.series->instance_id()));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(line.series->label().c_str());
        if (line.waiting)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(waiting)");
        }
        double scale  = line.spec.scale;
        double offset = line.spec.offset;
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1.0f);
        bool edited = ImGui::InputDouble("##scale",
                                         &scale,
                                         0.0,
                                         0.0,
                                         "%g",
                                         ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1.0f);
        edited |= ImGui::InputDouble("##offset",
                                     &offset,
                                     0.0,
                                     0.0,
                                     "%g",
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        if (edited && plots_.set_scale(*line.series, scale, offset))
            changed();
        ImGui::PopID();
    }
    ImGui::EndTable();
#endif
}

}   // namespace spectra::adapters::ros2
