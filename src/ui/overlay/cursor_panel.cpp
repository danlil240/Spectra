#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/cursor_panel.hpp"

    #include <algorithm>
    #include <charconv>
    #include <cmath>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <imgui.h>
    #include <iterator>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <string>

    #include "core/bidi.hpp"
    #include "ui/overlay/axis_readout.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/overlay_text_fit.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

// "0.000005" for "5e-06", to type over.
std::string plain_number(const std::string& text)
{
    if (text.find('e') == std::string::npos)
        return text;
    std::array<char, 40> plain{};
    const auto [end, error] = std::to_chars(plain.data(),
                                            plain.data() + plain.size(),
                                            std::strtod(text.c_str(), nullptr),
                                            std::chars_format::fixed);
    return error == std::errc{} ? std::string(plain.data(), end) : text;
}

// A field that shows @p now unless it is being typed in.  The number, once another one was
// typed.
std::optional<double> place_field(const char*           id,
                                  const std::string&    now,
                                  std::array<char, 48>& text)
{
    ImGui::SetNextItemWidth(
        std::max(90.0f * overlay_scale(),
                 ImGui::CalcTextSize(now.c_str()).x + 3.0f * ImGui::GetStyle().FramePadding.x));
    ImGui::InputText(id,
                     text.data(),
                     text.size(),
                     ImGuiInputTextFlags_CharsScientific | ImGuiInputTextFlags_AutoSelectAll);
    std::optional<double> typed;
    if (ImGui::IsItemDeactivatedAfterEdit() && now != text.data())
    {
        char*        end    = nullptr;
        const double number = std::strtod(text.data(), &end);
        if (end != text.data() && std::strspn(end, " ") == std::strlen(end)
            && std::isfinite(number))
            typed = number;
    }
    if (!typed && !ImGui::IsItemActive())
        std::snprintf(text.data(), text.size(), "%s", now.c_str());
    return typed;
}

}   // namespace

CursorPanel::Action CursorPanel::draw(const Figure*          figure,
                                      const CursorPair*      pair,
                                      const AxisLinkManager* links,
                                      probe::ProbeMode       mode,
                                      float                  corner_x,
                                      float                  corner_y)
{
    const Axes* ref = open_ && figure && pair && pair->both()
                          ? cursors::reference_axes(*figure, *pair, links)
                          : nullptr;
    shown_          = ref != nullptr;
    if (!shown_)
        return Action::None;
    table_.refresh(*figure, *pair, links, mode);

    const float scale = ui::overlay_scale();
    ImGui::SetNextWindowPos(ImVec2(corner_x, corner_y), ImGuiCond_FirstUseEver, ImVec2(1.0f, 1.0f));
    // High enough for the usual few series.
    const ImGuiStyle& style  = ImGui::GetStyle();
    const float       row_h  = ImGui::GetTextLineHeight() + style.CellPadding.y * 2.0f;
    const auto        rows   = static_cast<float>(std::clamp<size_t>(table_.rows().size(), 2, 8));
    const float       height = ImGui::GetFrameHeight() * 3.0f + style.ItemSpacing.y * 2.0f
                         + style.WindowPadding.y * 2.0f + row_h * (rows + 1.5f);
    ImGui::SetNextWindowSize(ImVec2(720.0f * scale, height), ImGuiCond_FirstUseEver);
    bool       keep_open = true;
    const bool visible   = ImGui::Begin(TITLE, &keep_open, ImGuiWindowFlags_NoFocusOnAppearing);
    if (!keep_open)
        close_by_user();
    if (!visible)
    {
        ImGui::End();
        return Action::None;
    }

    const auto&  th    = ui::theme();
    const ImVec4 muted = ui::to_imvec4(th.text_secondary);

    // ── Where they are ──────────────────────────────────────────────────
    const std::string unit  = cursors::x_unit(*ref);
    const bool        dates = axis_is_datetime(ref, ReadoutAxis::X);
    const auto        place = [&](CursorId id, const char* name, const char* field)
    {
        const double x = pair->at(id)->x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(muted, "%s", name);
        ImGui::SameLine();
        const std::string text = statistics_text(ref, 'x', x, pair->range());
        if (dates)
            ImGui::TextUnformatted(text.c_str());
        else if (const auto typed =
                     place_field(field, plain_number(text), text_[id == CursorId::B]))
            typed_ = Typed{id, *typed};
        if (!unit.empty())
        {
            ImGui::SameLine();
            ImGui::TextUnformatted(unit.c_str());
        }
        ImGui::SameLine(0.0f, 18.0f * scale);
    };
    place(CursorId::A, "A", "##A");
    place(CursorId::B, "B", "##B");
    std::string difference;
    for (const std::string& line : cursors::difference_lines(*ref, pair->a->x, pair->b->x))
        difference += (difference.empty() ? "" : "     ") + line;
    ImGui::TextUnformatted(difference.c_str());

    // ── What to do with them ────────────────────────────────────────────
    Action action = Action::None;
    ImGui::BeginDisabled(pair->a->x == pair->b->x);
    if (ImGui::Button("Zoom to"))
        action = Action::ZoomTo;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Copy as TSV"))
    {
        ImGui::SetClipboardText(table_.tsv(ref, *pair).c_str());
        action = Action::Copied;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear"))
        action = Action::Clear;

    // ── What the series read ────────────────────────────────────────────
    static constexpr const char* HEADERS[] =
        {"Series", "At A", "At B", "Change", "Min", "Max", "Mean", "Std", "RMS"};
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY
                                  | ImGuiTableFlags_SizingFixedFit;
    if (table_.rows().empty())
        ImGui::TextColored(muted, "No visible series at the cursors.");
    else if (ImGui::BeginTable("##cursors", static_cast<int>(std::size(HEADERS)), flags))
    {
        ImGui::TableSetupScrollFreeze(1, 1);
        for (const char* h : HEADERS)
            ImGui::TableSetupColumn(h);
        ImGui::TableHeadersRow();
        for (const cursors::Row& r : table_.rows())
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            // A dot in the colour of the curve.
            const float           line = ImGui::GetTextLineHeight();
            const ImVec2          at   = ImGui::GetCursorScreenPos();
            const spectra::Color& c    = r.series->color();
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(at.x + line * 0.35f, at.y + line * 0.5f),
                line * 0.25f,
                ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 1.0f)));
            ImGui::Dummy(ImVec2(line * 0.7f, line));
            ImGui::SameLine(0.0f, line * 0.3f);
            // A long name, such as that of a fit, leaves room for the numbers.
            const std::string name = overlay_fit::ellipsize(
                r.name,
                200.0f * overlay_scale(),
                [](std::string_view text)
                { return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x; });
            ImGui::TextUnformatted(name.c_str());
            if (name != r.name && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s", r.name.c_str());

            const bool   any  = r.samples > 0;
            const XRange seen = any ? XRange{r.min, r.max} : XRange{};
            const auto   cell = [&](char                         axis,
                                  const std::optional<double>& v,
                                  const XRange&                of,
                                  const std::string&           state = {})
            {
                ImGui::TableNextColumn();
                const std::string text = !state.empty() ? visual_order(state)
                                         : v            ? statistics_text(r.axes, axis, *v, of)
                                                        : "-";
                ImGui::TextUnformatted(text.c_str());
            };
            cell('y', r.at_a, seen, r.state_a);
            cell('y', r.at_b, seen, r.state_b);
            cell(0, r.change(), {});   // a difference: no date, its own digits
            cell('y', any ? std::optional(r.min) : std::nullopt, seen);
            cell('y', any ? std::optional(r.max) : std::nullopt, seen);
            cell('y', any ? std::optional(r.mean) : std::nullopt, seen);
            cell(0, any ? std::optional(r.std) : std::nullopt, {});
            cell('y', any ? std::optional(r.rms) : std::nullopt, seen);
        }
        ImGui::EndTable();
    }
    ImGui::End();
    return action;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
