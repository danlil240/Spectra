#include "ui/overlay/statistics_panel.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>

#include <imgui.h>

#include "ui/imgui/widgets.hpp"
#include "ui/theme/theme.hpp"
#include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

uint64_t ptr_key(const void* p)
{
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
}

void add_axes_key(std::vector<uint64_t>& key, const Axes& ax, bool visible_range)
{
    key.push_back(ptr_key(&ax));
    if (visible_range)
    {
        const AxisLimits lim = ax.x_limits();
        key.push_back(std::bit_cast<uint64_t>(lim.min));
        key.push_back(std::bit_cast<uint64_t>(lim.max));
    }
    key.push_back(ax.series().size());
    for (const auto& s : ax.series())
    {
        key.push_back(ptr_key(s.get()));
        if (!s)
            continue;
        key.push_back(s->instance_id());
        key.push_back(s->change_generation());
        key.push_back(s->visible() ? 1u : 0u);
        key.push_back(std::hash<std::string>{}(s->label()));
    }
}

std::string num(double v)
{
    return std::format("{:.6g}", v);
}

}   // namespace

std::vector<uint64_t> StatisticsPanel::make_key(const Figure*                  fig,
                                                std::span<const Series* const> selection) const
{
    std::vector<uint64_t> key;
    key.push_back(ptr_key(fig));
    key.push_back(visible_range_ ? 1u : 0u);
    key.push_back(selection.size());
    for (const Series* s : selection)
        key.push_back(ptr_key(s));
    if (!fig)
        return key;
    for (const auto& ap : fig->axes())
    {
        if (!ap)
            continue;
        add_axes_key(key, *ap, visible_range_);
        if (const Axes* twin = ap->twin())
            add_axes_key(key, *twin, visible_range_);
    }
    return key;
}

bool StatisticsPanel::refresh(const Figure* fig, std::span<const Series* const> selection)
{
    std::vector<uint64_t> key = make_key(fig, selection);
    if (key == key_ && !key_.empty())
        return false;
    key_ = std::move(key);
    rows_.clear();
    from_selection_ = false;
    if (!fig)
        return true;
    rows_ = statistics_rows(*fig, selection, visible_range_);
    // A selection from another figure (or of hidden series) matches nothing:
    // show every visible series then.
    from_selection_ = !selection.empty() && !rows_.empty();
    if (!selection.empty() && rows_.empty())
        rows_ = statistics_rows(*fig, {}, visible_range_);
    return true;
}

void StatisticsPanel::draw(const Figure* fig, std::span<const Series* const> selection)
{
    if (!open_)
        return;
    refresh(fig, selection);

    ImGui::SetNextWindowSize(ImVec2(900.0f, 260.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Statistics", &open_))
    {
        ImGui::End();
        return;
    }

    const auto&  th    = ui::theme();
    const ImVec4 muted = ui::to_imvec4(th.text_secondary);

    if (widgets::radio_field("Visible range", visible_range_))
        visible_range_ = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Only the samples inside the x range each plot shows");
    ImGui::SameLine();
    if (widgets::radio_field("All data", !visible_range_))
        visible_range_ = false;
    ImGui::SameLine();
    if (ImGui::Button("Copy as TSV"))
        ImGui::SetClipboardText(tsv().c_str());
    ImGui::SameLine();
    ImGui::TextColored(muted,
                       "%zu series%s",
                       rows_.size(),
                       from_selection_ ? " (selection)" : " (all visible)");

    if (rows_.empty())
    {
        ImGui::TextColored(muted, "No visible series in this figure.");
        ImGui::End();
        return;
    }

    static constexpr const char* HEADERS[] = {"Series",
                                              "Axis",
                                              "n",
                                              "Min",
                                              "Max",
                                              "Mean",
                                              "Median",
                                              "Std",
                                              "RMS",
                                              "p5",
                                              "p95",
                                              "x from",
                                              "x to",
                                              "NaN"};
    constexpr int                COLS      = static_cast<int>(std::size(HEADERS));
    const ImGuiTableFlags        flags     = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY
                                  | ImGuiTableFlags_SizingFixedFit;
    // Not resizable: fixed-fit columns then re-fit their content every frame,
    // so a value that grows (after a zoom) is not cut off.
    if (ImGui::BeginTable("##statistics", COLS, flags))
    {
        ImGui::TableSetupScrollFreeze(1, 1);
        for (const char* h : HEADERS)
            ImGui::TableSetupColumn(h);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < rows_.size(); ++i)
        {
            const StatisticsRow&    r = rows_[i];
            const SeriesStatistics& s = r.stats;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.right_axis ? "right" : "left");
            ImGui::TableNextColumn();
            ImGui::Text("%zu", s.y_finite);
            const bool   any = s.y_finite > 0;
            const bool   pct = s.y_finite >= 4;
            const double vals[] =
                {s.ymin, s.ymax, s.y_mean, s.y_median, s.y_std, s.y_rms, s.p05, s.p95};
            for (size_t k = 0; k < std::size(vals); ++k)
            {
                ImGui::TableNextColumn();
                const bool shown = any && (k < 6 || pct) && !std::isnan(vals[k]);
                ImGui::TextUnformatted(shown ? num(vals[k]).c_str() : "-");
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(s.x_finite > 0 ? num(s.xmin).c_str() : "-");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(s.x_finite > 0 ? num(s.xmax).c_str() : "-");
            ImGui::TableNextColumn();
            ImGui::Text("%zu", s.y_nonfinite);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

}   // namespace spectra::ui
