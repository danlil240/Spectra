// TopicStatsOverlay::draw_series_controls: the per-series controls of
// spectra-ros's subplots, kept apart from the overlay so that code without the
// subplot manager (the main app's ROS plugin) does not link it.

#include "subplot_manager.hpp"
#include "ui/topic_stats_overlay.hpp"

#include <spectra/color.hpp>
#include <spectra/series.hpp>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

#ifdef SPECTRA_USE_IMGUI

void TopicStatsOverlay::draw_series_controls(SubplotManager* subplot_mgr, int active_slot)
{
    if (!subplot_mgr || active_slot < 1)
        return;

    const StatsSnapshot snap = snapshot();
    if (snap.topic.empty())
        return;

    const int n_series = subplot_mgr->slot_series_count(active_slot);
    if (n_series <= 0)
        return;

    bool any_for_topic = false;
    for (int i = 0; i < n_series; ++i)
    {
        const SeriesEntry* entry = subplot_mgr->slot_series(active_slot, i);
        if (entry && entry->topic == snap.topic)
        {
            any_for_topic = true;
            break;
        }
    }
    if (!any_for_topic)
        return;

    ImGui::Separator();
    ImGui::TextDisabled("Series on plot %d", active_slot);

    for (int i = 0; i < n_series; ++i)
    {
        const SeriesEntry* entry = subplot_mgr->slot_series(active_slot, i);
        if (!entry || entry->topic != snap.topic || !entry->series)
            continue;

        ImGui::PushID(i);
        auto&                series  = *entry->series;
        const spectra::Color c       = series.color();
        float                rgba[4] = {c.r, c.g, c.b, c.a};
        if (ImGui::ColorEdit4("##color", rgba, ImGuiColorEditFlags_NoInputs))
            series.set_color({rgba[0], rgba[1], rgba[2], rgba[3]});

        ImGui::SameLine();
        ImGui::TextUnformatted(entry->field_path.c_str());

        ImGui::SameLine();
        bool visible = series.visible();
        if (ImGui::Checkbox("##vis", &visible))
            series.visible(visible);

        ImGui::SameLine();
        float width = series.width();
        ImGui::SetNextItemWidth(60.0f);
        if (ImGui::SliderFloat("##width", &width, 0.5f, 6.0f, "%.1f"))
            series.width(width);

        ImGui::SameLine();
        if (ImGui::SmallButton("Remove"))
            subplot_mgr->remove_series_from_slot(active_slot, entry->topic, entry->field_path);

        ImGui::PopID();
    }
}

#else   // SPECTRA_USE_IMGUI

void TopicStatsOverlay::draw_series_controls(SubplotManager*, int) {}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
