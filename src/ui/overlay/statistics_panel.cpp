#include "ui/overlay/statistics_panel.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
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

struct Keys
{
    std::vector<uint64_t> asked;   // the figure, its series, the selection, the range mode
    std::vector<uint64_t> data;
    std::vector<uint64_t> views;
};

void add_axes_keys(Keys& keys, const Axes& ax, bool visible_range)
{
    keys.asked.push_back(ptr_key(&ax));
    if (visible_range)
    {
        const AxisLimits lim = ax.x_limits();
        keys.views.push_back(std::bit_cast<uint64_t>(lim.min));
        keys.views.push_back(std::bit_cast<uint64_t>(lim.max));
    }
    keys.asked.push_back(ax.series().size());
    for (const auto& s : ax.series())
    {
        keys.asked.push_back(ptr_key(s.get()));
        if (!s)
            continue;
        keys.asked.push_back(s->instance_id());
        keys.data.push_back(s->change_generation());
        keys.asked.push_back(s->visible() ? 1u : 0u);
        keys.asked.push_back(std::hash<std::string>{}(s->label()));
    }
}

Keys make_keys(const Figure*                  fig,
               std::span<const Series* const> selection,
               StatisticsPanel::Range         range,
               const CursorRange*             between)
{
    const bool visible_range = range == StatisticsPanel::Range::Visible;
    Keys       keys;
    keys.asked.push_back(ptr_key(fig));
    keys.asked.push_back(static_cast<uint64_t>(range));
    if (range == StatisticsPanel::Range::Cursors && between)
    {
        keys.asked.push_back(between->axes.size());
        for (const Axes* ax : between->axes)
            keys.asked.push_back(ptr_key(ax));
        keys.views.push_back(std::bit_cast<uint64_t>(between->x.lo));
        keys.views.push_back(std::bit_cast<uint64_t>(between->x.hi));
    }
    keys.asked.push_back(selection.size());
    for (const Series* s : selection)
        keys.asked.push_back(ptr_key(s));
    if (!fig)
        return keys;
    for (const auto& ap : fig->axes())
    {
        if (!ap)
            continue;
        add_axes_keys(keys, *ap, visible_range);
        if (const Axes* twin = ap->twin())
            add_axes_keys(keys, *twin, visible_range);
    }
    return keys;
}

}   // namespace

bool StatisticsPanel::refresh(const Figure*                  fig,
                              std::span<const Series* const> selection,
                              Clock::time_point              now,
                              const CursorRange*             between)
{
    using namespace std::chrono_literals;
    constexpr size_t MANY_SAMPLES = 200'000;   // some milliseconds
    constexpr auto   VIEW_RESTS   = 100ms;
    constexpr auto   NEXT_DATA    = 500ms;   // a stream has new samples in every frame

    Keys keys = make_keys(fig, selection, range_, between);
    if (keys.views != seen_views_)
    {
        seen_views_ = keys.views;
        moved_at_   = now;
    }
    waiting_ = false;
    if (keys.asked == asked_)
    {
        const bool new_data = keys.data != data_;
        if (!new_data && keys.views == views_)
            return false;
        size_t read = 0;
        for (const StatisticsRow& row : rows_)
            read += row.stats.read;
        waiting_ = read >= MANY_SAMPLES
                   && (new_data ? now - computed_at_ < NEXT_DATA : now - moved_at_ < VIEW_RESTS);
        if (waiting_)
            return false;
    }
    asked_       = std::move(keys.asked);
    data_        = std::move(keys.data);
    views_       = std::move(keys.views);
    computed_at_ = now;
    rows_.clear();
    from_selection_ = false;
    if (!fig || (range_ == Range::Cursors && !between))
        return true;
    if (range_ != Range::Cursors)
        between = nullptr;
    rows_ = statistics_rows(*fig, selection, visible_range(), between);
    // A selection from another figure (or of hidden series) matches nothing:
    // show every visible series then.
    from_selection_ = !selection.empty() && !rows_.empty();
    if (!selection.empty() && rows_.empty())
        rows_ = statistics_rows(*fig, {}, visible_range(), between);
    return true;
}

ImVec2 StatisticsPanel::first_size()
{
    return {900.0f, 260.0f};
}

bool StatisticsPanel::draw(const Figure*                  fig,
                           std::span<const Series* const> selection,
                           const CursorRange*             between)
{
    if (!open_)
        return false;
    refresh(fig, selection, Clock::now(), between);

    ImGui::SetNextWindowSize(first_size(), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(TITLE, &open_))
    {
        ImGui::End();
        return false;
    }

    const auto&  th    = ui::theme();
    const ImVec4 muted = ui::to_imvec4(th.text_secondary);

    // The choices are lower than the button in their row.
    const float row_y    = ImGui::GetCursorPosY();
    const float choice_y = row_y + (ImGui::GetFrameHeight() - widgets::check_box_size()) * 0.5f;
    ImGui::SetCursorPosY(choice_y);
    if (widgets::radio_field("Visible range", range_ == Range::Visible))
        range_ = Range::Visible;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Only the samples inside the x range each plot shows");
    ImGui::SameLine();
    ImGui::SetCursorPosY(choice_y);
    if (widgets::radio_field("Between cursors", range_ == Range::Cursors))
        range_ = Range::Cursors;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Only the samples from cursor A to cursor B (Cursors tool)");
    ImGui::SameLine();
    ImGui::SetCursorPosY(choice_y);
    if (widgets::radio_field("All data", range_ == Range::All))
        range_ = Range::All;
    ImGui::SameLine();
    ImGui::SetCursorPosY(row_y);
    const bool copied = ImGui::Button("Copy as TSV");
    if (copied)
        ImGui::SetClipboardText(tsv().c_str());
    ImGui::SameLine();
    ImGui::SetCursorPosY(row_y);
    ImGui::TextColored(muted,
                       "%zu series%s",
                       rows_.size(),
                       from_selection_ ? " (selection)" : " (all visible)");

    if (rows_.empty())
    {
        ImGui::TextColored(
            muted,
            "%s",
            range_ == Range::Cursors && !between
                ? "Place the cursors A and B in the plot first, with the Cursors tool."
                : "No visible series in this figure.");
        ImGui::End();
        return copied;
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
                // The deviation is a difference: no date, its own digits.
                const bool        deviation = k == 4;
                const XRange      range     = deviation ? XRange{} : XRange{s.ymin, s.ymax};
                const std::string text =
                    shown ? statistics_text(r.axes, deviation ? 0 : 'y', vals[k], range) : "-";
                ImGui::TextUnformatted(text.c_str());
            }
            for (const double x : {s.xmin, s.xmax})
            {
                ImGui::TableNextColumn();
                const std::string text =
                    s.x_finite > 0 ? statistics_text(r.axes, 'x', x, {s.xmin, s.xmax}) : "-";
                ImGui::TextUnformatted(text.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::Text("%zu", s.y_nonfinite);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
    return copied;
}

}   // namespace spectra::ui
