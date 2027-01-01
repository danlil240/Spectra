#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/limits_panel.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <format>
    #include <imgui.h>
    #include <iterator>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <string>
    #include <utility>

    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/series_statistics.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/time_cursors.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

struct Field
{
    const char*           label;
    std::optional<double> ValueLimits::*level;
    LimitLevel                          kind;
};
// From the lowest value to the highest.
constexpr Field FIELDS[] = {{"Low alarm", &ValueLimits::alarm_low, LimitLevel::Alarm},
                            {"Low warning", &ValueLimits::warning_low, LimitLevel::Warning},
                            {"High warning", &ValueLimits::warning_high, LimitLevel::Warning},
                            {"High alarm", &ValueLimits::alarm_high, LimitLevel::Alarm}};

std::string name_of(const Series& s)
{
    return s.label().empty() ? "Series" : s.label();
}

ImVec4 level_color(LimitLevel level)
{
    const auto& th = theme();
    return to_imvec4(level == LimitLevel::Alarm     ? th.error
                     : level == LimitLevel::Warning ? th.warning
                                                    : th.text_secondary);
}

std::string with_unit(std::string text, const std::string& unit)
{
    return unit.empty() ? text : text + " " + unit;
}

}   // namespace

ImVec2 LimitsPanel::first_size()
{
    return {560.0f * overlay_scale(), 400.0f * overlay_scale()};
}

void LimitsPanel::open(Series* series)
{
    open_   = true;
    series_ = series;
}

void LimitsPanel::draw_levels(Figure& figure, Series* chosen, UndoManager* undo)
{
    if (!ImGui::BeginTable("##levels", static_cast<int>(std::size(FIELDS))))
        return;
    for (const Field& field : FIELDS)
    {
        ImGui::TableNextColumn();
        ImGui::TextColored(level_color(field.kind), "%s", field.label);
    }
    ImGui::BeginDisabled(!chosen);
    for (std::size_t i = 0; i < std::size(FIELDS); ++i)
    {
        const Field& field = FIELDS[i];
        auto&        text  = text_[i];
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::PushID(field.label);
        ImGui::InputTextWithHint("##level",
                                 "none",
                                 text.data(),
                                 text.size(),
                                 ImGuiInputTextFlags_CharsScientific);
        const bool done   = ImGui::IsItemDeactivatedAfterEdit();
        const bool typing = ImGui::IsItemActive();
        ImGui::PopID();

        if (done && chosen)
        {
            char*        end   = nullptr;
            const double value = std::strtod(text.data(), &end);
            const bool   blank = std::strspn(text.data(), " ") == std::strlen(text.data());
            ValueLimits  next  = chosen->value_limits();
            if (blank)
                next.*field.level = std::nullopt;
            else if (end != text.data())
                next.*field.level = value;
            if (!(next == chosen->value_limits()))
                edit(undo,
                     figure,
                     "Set limits of " + name_of(*chosen),
                     [&]() { chosen->value_limits(next); });
        }
        if (!typing)
        {
            const ValueLimits levels = chosen ? chosen->value_limits() : ValueLimits{};
            const auto&       level  = levels.*field.level;
            std::snprintf(text.data(),
                          text.size(),
                          "%s",
                          level ? std::format("{}", *level).c_str() : "");
        }
    }
    ImGui::EndDisabled();
    ImGui::EndTable();
    if (const std::string wrong = chosen ? limits::problem(chosen->value_limits()) : "";
        !wrong.empty())
        ImGui::TextColored(level_color(LimitLevel::Warning), "%s", wrong.c_str());
}

std::optional<LimitsPanel::GoTo> LimitsPanel::draw_list(const std::vector<Row>& rows)
{
    std::optional<GoTo>          go;
    static constexpr const char* HEADERS[] = {"Series", "Level", "Start", "Duration", "Peak"};
    const ImGuiTableFlags        flags     = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp
                                  | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("##violations", static_cast<int>(std::size(HEADERS)), flags))
        return go;
    ImGui::TableSetupScrollFreeze(0, 1);
    static constexpr float WEIGHTS[] = {1.3f, 1.0f, 1.2f, 1.2f, 0.9f};
    for (std::size_t i = 0; i < std::size(HEADERS); ++i)
        ImGui::TableSetupColumn(HEADERS[i], ImGuiTableColumnFlags_None, WEIGHTS[i]);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const Row&               row  = rows[static_cast<std::size_t>(i)];
            const limits::Violation& v    = *row.violation;
            Axes* const              axes = row.entry->axes;
            // A right axis has the x axis of the plot it belongs to.
            Axes* const x_axes = axes->is_twin() ? axes->twin_host() : axes;
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(name_of(*row.entry->series).c_str(),
                                  false,
                                  ImGuiSelectableFlags_SpanAllColumns))
                go = GoTo{x_axes, std::min(v.start, v.end), std::max(v.start, v.end)};
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s\nShow it in the plot", name_of(*row.entry->series).c_str());
            if (ImGui::BeginPopupContextItem("##violation"))
            {
                const GoTo it{x_axes, std::min(v.start, v.end), std::max(v.start, v.end)};
                if (ImGui::MenuItem("Zoom To"))
                    go = it;
                if (ImGui::MenuItem("Keep as Event..."))
                {
                    go       = it;
                    go->keep = true;
                }
                ImGui::EndPopup();
            }
            ImGui::TableNextColumn();
            ImGui::TextColored(level_color(v.level),
                               "%s %s",
                               v.high ? "High" : "Low",
                               v.level == LimitLevel::Alarm ? "alarm" : "warning");
            const XRange view{x_axes->x_limits().min, x_axes->x_limits().max};
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(
                with_unit(statistics_text(x_axes, 'x', v.start, view), cursors::x_unit(*x_axes))
                    .c_str());
            ImGui::TableNextColumn();
            std::string lasted = with_unit(statistics_text(x_axes, 0, v.duration(), {}),
                                           cursors::length_unit(*x_axes));
            if (v.active)
                lasted += " so far";
            ImGui::TextUnformatted(lasted.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(statistics_text(axes, 'y', v.peak, {}).c_str());
            ImGui::PopID();
        }
    ImGui::EndTable();
    return go;
}

std::optional<LimitsPanel::GoTo> LimitsPanel::draw(Figure*                figure,
                                                   const limits::Monitor& monitor,
                                                   UndoManager*           undo)
{
    if (!open_ || !figure)
        return std::nullopt;

    ImGui::SetNextWindowSize(first_size(), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(TITLE, &open_))
    {
        ImGui::End();
        return std::nullopt;
    }

    std::vector<Entry> entries;
    figure->for_each_axes(
        [&](AxesBase* base)
        {
            if (auto* axes = dynamic_cast<Axes*>(base))
                for (const auto& series : axes->series_mut())
                    if (series && takes_limits(*series))
                        entries.push_back({axes, series.get(), monitor.of(*series)});
        });
    const ImVec4 muted = to_imvec4(theme().text_secondary);
    if (entries.empty())
    {
        ImGui::TextColored(muted, "Plot a line or a scatter to set limits on it.");
        ImGui::End();
        return std::nullopt;
    }

    // ── Whose limits ────────────────────────────────────────────────────
    auto found = std::ranges::find(entries, series_.get(), &Entry::series);
    if (found == entries.end())
    {
        // The only one there is, or the only one with limits.
        const auto with_limits = [](const Entry& e) { return e.log != nullptr; };
        if (entries.size() == 1)
            found = entries.begin();
        else if (std::ranges::count_if(entries, with_limits) == 1)
            found = std::ranges::find_if(entries, with_limits);
        if (found != entries.end())
            series_ = found->series;
    }
    const Entry chosen = found != entries.end() ? *found : Entry{};
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##series",
                          chosen.series ? name_of(*chosen.series).c_str() : "Choose a curve"))
    {
        for (const Entry& e : entries)
        {
            ImGui::PushID(e.series);
            if (ImGui::Selectable(name_of(*e.series).c_str(), e.series == chosen.series))
                series_ = e.series;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    draw_levels(*figure, chosen.series, undo);
    if (chosen.log)
    {
        const limits::SeriesLog& log = *chosen.log;
        ImGui::TextColored(level_color(log.now),
                           "%s",
                           log.now == LimitLevel::Alarm     ? "Last sample: beyond an alarm limit"
                           : log.now == LimitLevel::Warning ? "Last sample: beyond a warning limit"
                                                            : "Last sample: within the limits");
        ImGui::SameLine(0.0f, 18.0f * overlay_scale());
        const std::string counts = limits::counts_text(log);
        ImGui::TextUnformatted(!log.complete    ? "Reading the samples..."
                               : counts.empty() ? "Never beyond them"
                                                : counts.c_str());
    }

    // ── What went beyond ────────────────────────────────────────────────
    ImGui::Separator();
    std::vector<Row> rows;
    bool             any_limits = false;
    for (const Entry& e : entries)
        if (e.log)
        {
            any_limits = true;
            for (const limits::Violation& v : e.log->violations)
                rows.push_back({&e, &v});
        }
    // The newest first.
    std::ranges::stable_sort(rows,
                             [](const Row& a, const Row& b)
                             { return a.violation->start > b.violation->start; });
    std::optional<GoTo> go;
    if (rows.empty())
    {
        ImGui::TextColored(muted,
                           "%s",
                           any_limits
                               ? "No series of this figure went beyond its limits."
                               : "Set a limit above to list when the series goes beyond it.");
    }
    else
    {
        if (ImGui::Button("Copy as TSV"))
        {
            std::string tsv = "series\tlevel\tstart\tduration\tpeak\tpeak_at\tover\n";
            for (const Row& r : rows)
                tsv += std::format("{}\t{} {}\t{}\t{}\t{}\t{}\t{}\n",
                                   name_of(*r.entry->series),
                                   r.violation->high ? "high" : "low",
                                   r.violation->level == LimitLevel::Alarm ? "alarm" : "warning",
                                   r.violation->start,
                                   r.violation->duration(),
                                   r.violation->peak,
                                   r.violation->peak_x,
                                   r.violation->active ? "no" : "yes");
            ImGui::SetClipboardText(tsv.c_str());
            copied_ = true;
        }
        go = draw_list(rows);
    }
    ImGui::End();
    return go;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
