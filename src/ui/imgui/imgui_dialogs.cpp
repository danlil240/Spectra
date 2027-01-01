#ifdef SPECTRA_USE_IMGUI

    #include <cmath>
    #include <cstdio>
    #include <format>
    #include <optional>
    #include <ranges>
    #include <span>
    #include <string>
    #include <unordered_map>
    #include <utility>
    #include <vector>

    #include <spectra/series_states.hpp>
    #include "imgui_integration_internal.hpp"
    #include "core/bidi.hpp"
    #include "core/datetime_ticks.hpp"
    #include "ui/imgui/dialog.hpp"
    #include "ui/imgui/field_focus.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/theme_imgui.hpp"

    #include "../../../third_party/tinyfiledialogs.h"
    #include "../data_sidebar/builtin_providers.hpp"
    #include "../data_sidebar/data_sidebar.hpp"
    #include "axes_context_menu_model.hpp"
    #include "ui/app/stdin_spool.hpp"
    #include "ui/commands/axis_scale_actions.hpp"
    #include "ui/commands/dimension_ops.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/y_axis_ops.hpp"
    #include "ui/overlay/inspector_fields.hpp"
    #include "ui/overlay/inspector_undo.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/submenu_placement.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/docking/split_view.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/ui_interaction_log.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/overlay/visibility_refit.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/data/table_file.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/input/axes_selection.hpp"
    #include "ui/input/tool_hints.hpp"
    #include "ui/logs/log_browser_panel.hpp"
    #include "ui/logs/log_plots.hpp"
    #include "ui/workspace/layout_session.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/commands/time_shift.hpp"
    #include "ui/commands/transform_steps.hpp"
    #include "ui/commands/command_registry.hpp"

namespace spectra
{

namespace
{

// The box shown while a file is read on a worker thread.  With `can_cancel`,
// true when its Cancel button was pressed.
bool draw_loading_box(const std::string& name, float fraction, bool can_cancel)
{
    const auto&    colors = ui::theme();
    const ImGuiIO& io     = ImGui::GetIO();
    fraction              = std::clamp(fraction, 0.0f, 1.0f);

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    const float s = ui::overlay_scale();
    ImGui::SetNextWindowSize(ImVec2(360.0f * s, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::to_imvec4(colors.bg_elevated, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ui::to_imvec4(colors.accent, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_MD * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_4 * s, ui::tokens::SPACE_3 * s));
    bool cancel = false;
    if (ImGui::Begin("##file_loading",
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                         | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing
                         | ImGuiWindowFlags_NoNav))
    {
        char text[64];
        std::snprintf(text, sizeof(text), "Loading... %d%%", static_cast<int>(fraction * 100.0f));
        ImGui::TextUnformatted(name.c_str());
        ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 0.0f), text);
        if (can_cancel)
            cancel = ImGui::Button("Cancel");
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return cancel;
}

}   // namespace

void ImGuiIntegration::draw_csv_loading()
{
    std::string path;
    float       fraction = 0.0f;
    if (csv_load_)
    {
        path     = csv_load_->path;
        fraction = csv_load_->progress.load(std::memory_order_relaxed);
    }
    else if (const auto file = layout_session_ ? layout_session_->loading() : std::nullopt)
    {
        path     = file->path;
        fraction = file->fraction;
    }
    if (path.empty())
        return;
    const size_t slash = path.find_last_of("/\\");
    draw_loading_box(slash == std::string::npos ? path : path.substr(slash + 1),
                     fraction,
                     /*can_cancel=*/false);
}

void ImGuiIntegration::draw_log_loading()
{
    if (const auto loading = log_browser_panel_ ? log_browser_panel_->loading() : std::nullopt)
        if (draw_loading_box(loading->name, loading->fraction, /*can_cancel=*/true))
            log_browser_panel_->cancel_loading();
}

// The header line, the separator and the decimal sign, for a file for which the
// automatic choice is wrong.
void ImGuiIntegration::draw_csv_import_options(const CsvData& data)
{
    static constexpr std::pair<char, const char*> SEPARATORS[] = {{0, "Auto"},
                                                                  {',', "Comma"},
                                                                  {';', "Semicolon"},
                                                                  {'\t', "Tab"},
                                                                  {'|', "Pipe"},
                                                                  {' ', "Spaces"}};
    static constexpr std::pair<char, const char*> DECIMALS[]   = {{0, "Auto"},
                                                                  {'.', "Point"},
                                                                  {',', "Comma"}};
    CsvOptions                                    chosen       = data.options;
    const ImGuiStyle&                             style        = ImGui::GetStyle();
    const auto field = [&](const char* text, const std::string& now, float w)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::SetNextItemWidth(w - ImGui::CalcTextSize(text).x - style.ItemInnerSpacing.x);
        return ImGui::BeginCombo((std::string("##csv_") + text).c_str(), visual_order(now).c_str());
    };
    const auto choice = [&](const char* text, auto& value, auto to)
    {
        if (ImGui::Selectable(text, value == to))
            value = to;
    };
    const float w = ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 2.0f;

    const int  line  = chosen.header_line;
    const bool sheet = data.source == CsvSource::Sheet;
    const auto name  = [sheet](size_t number, const std::string& text)
    { return (sheet ? "Row " : "Line ") + std::to_string(number) + ": " + text; };
    std::string now = line == CsvOptions::NO_HEADER ? "None" : "Auto";
    for (const auto& [number, text] : data.first_lines)
        if (line > 0 && number == data.header_line)
            now = name(number, text);
    if (field("Header", now, w * 0.4f))
    {
        choice("Auto", chosen.header_line, CsvOptions::AUTO_HEADER);
        choice("None: the first row is data", chosen.header_line, CsvOptions::NO_HEADER);
        for (const auto& [number, text] : data.first_lines)
            choice(visual_order(name(number, text)).c_str(),
                   chosen.header_line,
                   static_cast<int>(number));
        ImGui::EndCombo();
    }
    const auto signs =
        [&](const char* text, char& value, std::span<const std::pair<char, const char*>> all)
    {
        ImGui::SameLine();
        const auto shown = std::ranges::find(all, value, &std::pair<char, const char*>::first);
        if (!field(text, shown != all.end() ? shown->second : "", w * 0.3f))
            return;
        for (const auto& [sign, sign_name] : all)
            choice(sign_name, value, sign);
        ImGui::EndCombo();
    };
    if (!sheet)
    {
        signs("Separator", chosen.separator, SEPARATORS);
        signs("Decimal", chosen.decimal, DECIMALS);
    }
    if (chosen != data.options)
        read_csv_again(chosen);
}

// The sheets of a workbook, or the arrays of each length, to choose from.
void ImGuiIntegration::draw_csv_tables(const CsvData& data)
{
    const char* text = data.source == CsvSource::Sheet ? "Sheet" : "Table";
    const auto  now  = std::ranges::find(data.tables, data.options.table, &CsvTable::name);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    // The button for the import options stands beside it, until they have a row.
    const ImGuiStyle& style    = ImGui::GetStyle();
    const float       button_w = data.source != CsvSource::Arrays && !csv_import_options_
                                     ? ImGui::CalcTextSize("Import options...").x
                                     + style.FramePadding.x * 2.0f + style.ItemSpacing.x
                                     : 0.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button_w);
    if (!ImGui::BeginCombo("##csv_table",
                           now == data.tables.end() ? "" : visual_order(now->label).c_str()))
        return;
    for (auto table = data.tables.begin(); table != data.tables.end(); ++table)
    {
        ImGui::PushID(static_cast<int>(table - data.tables.begin()));
        // Its names may be in another row.
        if (ImGui::Selectable(visual_order(table->label).c_str(), table == now) && table != now)
            read_csv_again({.table = table->name});
        if (table == now)
            ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

std::string ImGuiIntegration::csv_computed_x_text(size_t row)
{
    const double x = csv_picker_.x_at(row);
    if (std::isnan(x))
        return "(empty)";
    if (csv_picker_.x_is_datetime())
        return format_datetime_readout(x);
    char text[32];
    std::snprintf(text, sizeof(text), "%.15g", x);
    return text;
}

bool ImGuiIntegration::draw_csv_computed_x(const CsvData& data)
{
    if (csv_picker_.x_source() == CsvXSource::Column)
        return false;
    const auto&       colors   = ui::theme();
    const ImGuiStyle& style    = ImGui::GetStyle();
    bool              has_keys = false;
    // Lists the columns with numbers, for a formula (`names`) also those with states; true
    // when one is chosen.
    const auto choose_column = [&](int& column, const std::vector<std::string>* names)
    {
        bool chosen = false;
        for (int c = 0; c < static_cast<int>(data.num_cols); ++c)
        {
            const size_t i = static_cast<size_t>(c);
            if (!data.plottable(i) && !(names && data.has_states(i)))
                continue;
            std::string text = visual_order(data.header(i));
            if (names && (*names)[i] != data.header(i))
                text += "   " + (*names)[i];
            ImGui::PushID(c);
            if (ImGui::Selectable(text.c_str(), c == column))
            {
                column = c;
                chosen = true;
            }
            if (c == column && ImGui::IsWindowAppearing())
                ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        return chosen;
    };

    if (csv_picker_.x_source() == CsvXSource::SecondsFraction)
    {
        CsvSecondsFraction           pair    = csv_picker_.seconds_fraction();
        static constexpr const char* UNITS[] = {
            "seconds",
            "milliseconds",
            "microseconds",
            "nanoseconds",
        };
        const float inner  = style.ItemInnerSpacing.x;
        const float unit_w = ImGui::CalcTextSize("milliseconds").x + ImGui::GetFrameHeight()
                             + style.FramePadding.x * 2.0f;
        // A row for each: names such as header.stamp.sec and
        // header.stamp.nanosec differ in their last letters.
        const float left = ImGui::GetCursorPosX();
        const float text_w =
            std::max(ImGui::CalcTextSize("Seconds").x, ImGui::CalcTextSize("Fraction").x) + inner;
        const float column_w =
            std::max(ImGui::GetFrameHeight() * 2.0f,
                     ImGui::GetContentRegionAvail().x - text_w - unit_w - style.ItemSpacing.x);
        bool       changed = false;
        const auto column  = [&](const char* label, const char* id, int& value)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(left + text_w);
            ImGui::SetNextItemWidth(column_w);
            bool chosen = false;
            if (ImGui::BeginCombo(id,
                                  visual_order(data.header(static_cast<size_t>(value))).c_str()))
            {
                chosen = choose_column(value, nullptr);
                ImGui::EndCombo();
            }
            changed = changed || chosen;
            return chosen;
        };
        column("Seconds", "##csv_x_seconds", pair.seconds);
        if (column("Fraction", "##csv_x_fraction", pair.fraction))
            pair.unit = guess_fraction_unit(data, static_cast<size_t>(pair.fraction));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(unit_w);
        if (ImGui::BeginCombo("##csv_x_unit", UNITS[static_cast<int>(pair.unit)]))
        {
            for (int i = 0; i < 4; ++i)
            {
                if (ImGui::Selectable(UNITS[i], static_cast<int>(pair.unit) == i))
                {
                    pair.unit = static_cast<CsvFractionUnit>(i);
                    changed   = true;
                }
            }
            ImGui::EndCombo();
        }
        if (changed)
            csv_picker_.set_seconds_fraction(pair);
    }
    else
    {
        const auto track_cursor = [](ImGuiInputTextCallbackData* text) -> int
        {
            auto* self = static_cast<ImGuiIntegration*>(text->UserData);
            if (self->csv_formula_focus_)
            {
                self->csv_formula_focus_ = false;
                text->CursorPos =
                    std::min(static_cast<int>(self->csv_formula_end_), text->BufTextLen);
                text->SelectionStart = self->csv_formula_prefilled_ ? 0 : text->CursorPos;
                text->SelectionEnd   = text->CursorPos;
            }
            // Typing replaces what the formula starts with; a column is added to it.
            self->csv_formula_prefilled_ =
                self->csv_formula_prefilled_ && text->HasSelection()
                && std::abs(text->SelectionEnd - text->SelectionStart) == text->BufTextLen;
            if (self->csv_formula_prefilled_)
            {
                self->csv_formula_begin_ = self->csv_formula_end_ =
                    static_cast<size_t>(text->BufTextLen);
                return 0;
            }
            const int a = text->HasSelection() ? text->SelectionStart : text->CursorPos;
            const int b = text->HasSelection() ? text->SelectionEnd : text->CursorPos;
            self->csv_formula_begin_ = static_cast<size_t>(std::min(a, b));
            self->csv_formula_end_   = static_cast<size_t>(std::max(a, b));
            return 0;
        };
        char buf[1024];
        std::snprintf(buf, sizeof(buf), "%s", csv_picker_.x_formula().c_str());
        const float list_w = ImGui::CalcTextSize("Insert column").x + ImGui::GetFrameHeight()
                             + style.FramePadding.x * 2.0f;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - list_w - style.ItemSpacing.x);
        if (csv_formula_focus_)
            ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint("##csv_x_formula",
                                     "sec + nanosec / 1e9",
                                     buf,
                                     sizeof(buf),
                                     ImGuiInputTextFlags_CallbackAlways,
                                     track_cursor,
                                     this))
            csv_picker_.edit_x_formula(buf);
        has_keys = ImGui::IsItemActive() || ImGui::IsItemDeactivated();
        if (ImGui::IsItemDeactivatedAfterEdit())
            csv_picker_.finish_x_formula();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(list_w);
        if (ImGui::BeginCombo("##csv_x_insert", "Insert column"))
        {
            const std::vector<std::string> names  = csv_formula_names(data);
            int                            column = -1;
            if (choose_column(column, &names))
            {
                std::string  formula = csv_picker_.x_formula();
                const size_t cursor  = ui::insert_into_formula(formula,
                                                              csv_formula_begin_,
                                                              csv_formula_end_,
                                                              names[static_cast<size_t>(column)]);
                if (formula.size() < sizeof(buf))
                {
                    csv_picker_.edit_x_formula(formula);
                    csv_picker_.finish_x_formula();
                    csv_formula_begin_ = csv_formula_end_ = cursor;
                    csv_formula_focus_                    = true;
                    csv_formula_prefilled_                = false;
                }
            }
            ImGui::EndCombo();
        }
    }

    // What it gives, or what is wrong with it: one line, clipped, so that nothing below
    // moves while the formula is typed.
    const bool  wrong = !csv_picker_.x_error().empty();
    std::string line  = wrong ? csv_picker_.x_error() : "First rows:  ";
    for (size_t row = 0; !wrong && row < std::min<size_t>(data.num_rows, 3); ++row)
        line += (row ? ",  " : "") + csv_computed_x_text(row);
    line             = visual_order(line);
    const ImVec2 p   = ImGui::GetCursorScreenPos();
    const float  w   = ImGui::GetContentRegionAvail().x;
    const bool   cut = ImGui::CalcTextSize(line.c_str()).x > w;
    ImGui::PushClipRect(p, ImVec2(p.x + w, p.y + ImGui::GetTextLineHeight()), true);
    ImGui::TextColored(ui::to_imvec4(wrong ? colors.error : colors.text_secondary, 1.0f),
                       "%s",
                       line.c_str());
    ImGui::PopClipRect();
    if (cut && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", line.c_str());
    return has_keys;
}

void ImGuiIntegration::draw_csv_dialog()
{
    const auto& colors = ui::theme();
    // Held for the whole frame: another date order replaces the picker's data.
    const std::shared_ptr<const CsvData> shown = csv_picker_.shared_data();
    const CsvData*                       data  = shown.get();
    ImGuiIO&                             io    = ImGui::GetIO();
    csv_picker_.set_more_files(csv_more_files());

    const ImVec4 text_secondary = ui::to_imvec4(colors.text_secondary, 1.0f);
    const ImVec4 text_tertiary  = ui::to_imvec4(colors.text_tertiary, 1.0f);

    // As high as its content, within the window.  The frame in which it opens measures
    // that and is not shown.  Sizes grow with the UI scale.
    const float ui_s      = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;
    const float dialog_w  = std::min(600.0f * ui_s, std::max(360.0f, io.DisplaySize.x - 48.0f));
    const bool  appearing = std::exchange(csv_dialog_appearing_, false);
    const bool  again     = std::exchange(csv_dialog_read_again_, false);
    const bool  opened    = appearing && !again;
    // After the window is resized, or the UI scale changed, the picker is
    // centred and sized again, so it never sits off-centre or runs past the
    // edge (QA S1-39).  Otherwise it keeps its corner: nothing may move under the mouse.
    const bool resized = io.DisplaySize.x != csv_dialog_display_w_
                         || io.DisplaySize.y != csv_dialog_display_h_ || ui_s != csv_dialog_scale_;
    csv_dialog_display_w_ = io.DisplaySize.x;
    csv_dialog_display_h_ = io.DisplaySize.y;
    csv_dialog_scale_     = ui_s;
    if (opened)
        csv_dialog_height_ = csv_dialog_least_height_ = io.DisplaySize.y;
    const bool centre = std::exchange(csv_dialog_centre_, opened || resized) || opened || resized;
    const bool fit    = std::exchange(csv_dialog_fit_, appearing) || centre;
    const ImGuiWindow* placed = ImGui::FindWindowByName("###csv_dialog");
    ImVec2             size   = placed ? placed->SizeFull : ImVec2(dialog_w, 0.0f);
    ImVec2             pos    = placed ? placed->Pos : ImVec2();
    if (fit || !placed)
    {
        const float margin = 16.0f * ui_s;
        const float most   = std::max(360.0f, io.DisplaySize.y - 2.0f * margin);
        const float least  = std::min(csv_dialog_least_height_, most);
        size.y             = std::min(csv_dialog_height_, most);
        if (centre || !placed)
        {
            size.x = dialog_w;
            pos    = ImVec2((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f);
        }
        else
        {
            const float bottom = io.DisplaySize.y - margin;
            size.y             = std::clamp(bottom - pos.y, least, std::max(least, size.y));
            pos.y              = std::max(0.0f, std::min(pos.y, bottom - size.y));
        }
    }
    const ImGuiCond place = fit ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowPos(pos, place);
    ImGui::SetNextWindowSize(size, place);
    ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 360.0f), io.DisplaySize);
    if (appearing)
        ImGui::SetNextWindowFocus();

    // The title names the file; "###" keeps the window identity stable.
    const std::string title  = csv_dialog_title() + "###csv_dialog";
    bool              closed = false;
    bool              plot   = false;
    bool              reload = false;
    // NoScrollWithMouse: the wheel scrolls the column list, or nothing; it
    // never falls through to the plot behind the dialog.
    if (ui::begin_dialog(title.c_str(),
                         closed,
                         {.flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                                   | ImGuiWindowFlags_NoSavedSettings}))
    {
        if (opened)
            ImGui::GetCurrentWindow()->Hidden = true;
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        const bool popup_open =
            ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        const bool enter = ui::dialog_enter_pressed();   // also out of the filter

        if (!csv_error_.empty() || !data)
        {
            // Unreadable file (only reached without a toast queue).
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(text_secondary, "%s", csv_file_path_.c_str());
            ImGui::TextColored(ui::to_imvec4(colors.error),
                               "%s",
                               csv_error_.empty() ? "Could not read the file" : csv_error_.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            if (ImGui::Button("Close", ImVec2(120.0f * ui_s, 32.0f * ui_s)))
                closed = true;
            csv_dialog_height_ = csv_dialog_least_height_ =
                ImGui::GetCursorPosY() + ImGui::GetStyle().WindowPadding.y;
        }
        else
        {
            const ImGuiStyle& style     = ImGui::GetStyle();
            const float       line_h    = ImGui::GetTextLineHeight();
            const float       frame_h   = ImGui::GetFrameHeight();
            const float       spacing_y = style.ItemSpacing.y;

            // Summary, "Plot into" and the buttons stay at the lower edge; what
            // does not fit above them in a small window scrolls.
            // The button row is as tall as the "Plot into" combo next to it.
            const float button_h = std::max(32.0f * ui_s, frame_h);
            const float footer_h = frame_h + spacing_y    // plot as
                                   + line_h + spacing_y   // summary / reason
                                   + button_h;            // layout + buttons
            // So do the lines about the x column, which come and go: the list above gives
            // them their room, and nothing moves.
            const bool dates_line = csv_picker_.x_date_ambiguous();
            const bool order_line = !csv_picker_.x_in_order();
            const auto lines_h    = [&](bool dates, bool order)
            { return (frame_h + spacing_y) * static_cast<float>(int{dates} + int{order}); };
            const float around_h = ImGui::GetWindowSize().y - ImGui::GetContentRegionAvail().y
                                   + footer_h + spacing_y * 2.0f + 1.0f;
            const float body_h =
                ImGui::GetWindowSize().y - around_h - lines_h(dates_line, order_line);
            ImGui::BeginChild("##csv_body",
                              ImVec2(0.0f, std::max(frame_h, body_h)),
                              ImGuiChildFlags_NavFlattened);

            // ── File line ──────────────────────────────────────────────
            {
                std::string info =
                    (is_stdin_file(csv_file_path_) ? "Standard input" : csv_file_path_) + "  ·  "
                    + std::to_string(data->num_cols) + " columns, " + std::to_string(data->num_rows)
                    + " rows";
                // Lines above the table were skipped: say where it begins.
                const bool names_below = !data->first_lines.empty()
                                         && data->header_line > data->first_lines.front().first;
                if (names_below)
                    info +=
                        (data->source == CsvSource::Sheet ? ", names in row " : ", names in line ")
                        + std::to_string(data->header_line);
                ImGui::PushStyleColor(ImGuiCol_Text, text_secondary);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(visual_order(info).c_str());
                if (!data->left_out.empty())
                    ImGui::TextUnformatted(
                        visual_order("Also in the file: " + data->left_out).c_str());
                ImGui::PopStyleColor();
                if (const std::string problems = csv_problems(*data); !problems.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(theme_colors().warning));
                    ImGui::TextUnformatted(problems.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::PopTextWrapPos();
                if (csv_reload_count_ > 0)
                {
                    const std::string n = std::to_string(csv_reload_count_);
                    ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(colors.accent, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                          ui::to_imvec4(colors.accent_hover, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                          ui::to_imvec4(colors.accent_hover, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(colors.text_inverse, 1.0f));
                    reload = ImGui::Button((csv_reload_count_ == 1 ? "Reload the curve"
                                                                   : "Reload the " + n + " curves")
                                               .c_str());
                    ImGui::PopStyleColor(4);
                    ImGui::SameLine();
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, text_secondary);
                    ImGui::TextWrapped("plotted from this file, with the data it has now");
                    ImGui::PopStyleColor();
                }
                const bool tables = data->tables.size() > 1;
                if (tables)
                    draw_csv_tables(*data);
                // Nothing about arrays is a guess.
                if (data->source != CsvSource::Arrays)
                {
                    const bool had_row = csv_import_options_;
                    if (!had_row)
                    {
                        if (tables)
                            ImGui::SameLine();
                        csv_import_options_ = ImGui::Button("Import options...");
                    }
                    // Their row takes the place of the button, which is as high; below the
                    // sheets it is one more.
                    if (csv_import_options_ && (had_row || tables))
                        draw_csv_import_options(*data);
                    if (csv_import_options_ && !had_row && tables)
                        csv_dialog_fit_ = true;
                }
            }

            // ── The other files with these columns ─────────────────────
            if (!csv_runs_.empty())
            {
                const bool is_3d = csv_picker_.z_col() >= 0;
                bool       all   = csv_more_files() > 0;
                ImGui::BeginDisabled(is_3d);
                if (ui::widgets::checkbox_field(
                        ("Apply to all " + std::to_string(csv_runs_.size() + 1)
                         + " files with these columns##csv_runs")
                            .c_str(),
                        all))
                {
                    csv_apply_to_all_ = all;
                    csv_picker_.set_more_files(csv_more_files());
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    static constexpr size_t MOST_NAMED = 12;
                    std::string             tip =
                        is_3d ? "3D plots show one file"
                                          : "One plot for all: a line per file, in one colour in every "
                                            "subplot.\nOff: each file is asked for on its own.\n";
                    for (size_t i = 0; !is_3d && i < std::min(csv_runs_.size(), MOST_NAMED); ++i)
                        tip += "\n" + std::filesystem::path(csv_runs_[i]).filename().string();
                    if (!is_3d && csv_runs_.size() > MOST_NAMED)
                        tip += "\n+" + std::to_string(csv_runs_.size() - MOST_NAMED) + " more";
                    ImGui::SetTooltip("%s", visual_order(tip).c_str());
                }
            }

            // ── X / Z columns ──────────────────────────────────────────
            auto column_name = [&](int col, const char* none) -> std::string
            {
                if (col < 0 || static_cast<size_t>(col) >= data->num_cols)
                    return none;
                return data->header(static_cast<size_t>(col));
            };
            // `more` draws the choices that are no column.
            auto column_combo = [&](const char*        id,
                                    int                current,
                                    const std::string& preview,
                                    auto&&             more,
                                    auto&&             set)
            {
                if (ImGui::BeginCombo(id, visual_order(preview).c_str()))
                {
                    more();
                    for (int c = 0; c < static_cast<int>(data->num_cols); ++c)
                    {
                        if (!data->plottable(static_cast<size_t>(c)))
                            continue;
                        ImGui::PushID(c);
                        const bool is_sel = current == c;
                        if (ImGui::Selectable(
                                visual_order(data->header(static_cast<size_t>(c))).c_str(),
                                is_sel))
                            set(c);
                        if (is_sel)
                            ImGui::SetItemDefaultFocus();
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
            };
            const float half_w = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;
            const float x_text = ImGui::CalcTextSize("X axis").x + style.ItemInnerSpacing.x;
            const float z_text = ImGui::CalcTextSize("Z (3D)").x + style.ItemInnerSpacing.x;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("X axis");
            ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
            ImGui::SetNextItemWidth(half_w - x_text);
            const CsvXSource x_source = csv_picker_.x_source();
            column_combo(
                "##csv_x",
                csv_picker_.x_col(),
                x_source == CsvXSource::SecondsFraction ? "Seconds + fraction"
                : x_source == CsvXSource::Formula       ? "Formula"
                                                  : column_name(csv_picker_.x_col(), "(row index)"),
                [&]()
                {
                    const bool by_column = x_source == CsvXSource::Column;
                    if (ImGui::Selectable("(row index)", by_column && csv_picker_.x_col() < 0))
                        csv_picker_.set_x_col(CSV_ROW_INDEX);
                    ImGui::BeginDisabled(!csv_picker_.has_two_numbers());
                    if (ImGui::Selectable("Seconds + fraction...",
                                          x_source == CsvXSource::SecondsFraction)
                        && x_source != CsvXSource::SecondsFraction)
                        csv_picker_.use_seconds_fraction();
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Seconds in one column, their fraction (such as "
                                          "nanoseconds) in another");
                    if (ImGui::Selectable("Formula...", x_source == CsvXSource::Formula)
                        && x_source != CsvXSource::Formula)
                    {
                        csv_picker_.use_x_formula();
                        csv_formula_begin_ = csv_formula_end_ = csv_picker_.x_formula().size();
                        csv_formula_focus_                    = true;
                        csv_formula_prefilled_                = true;
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Compute x from any columns");
                    ImGui::Separator();
                },
                [&](int c) { csv_picker_.set_x_col(c); });
            if (csv_picker_.x_source() != x_source)
                csv_dialog_fit_ = true;   // it has other rows
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Z (3D)");
            ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
            ImGui::SetNextItemWidth(half_w - z_text);
            column_combo(
                "##csv_z",
                csv_picker_.z_col(),
                column_name(csv_picker_.z_col(), "(none)"),
                [&]()
                {
                    if (ImGui::Selectable("(none)", csv_picker_.z_col() < 0))
                        csv_picker_.set_z_col(-1);
                },
                [&](int c) { csv_picker_.set_z_col(c); });
            const bool formula_has_keys = draw_csv_computed_x(*data);

            // ── Filter ─────────────────────────────────────────────────
            char filter_buf[128];
            std::snprintf(filter_buf, sizeof(filter_buf), "%s", csv_picker_.filter().c_str());
            const float buttons_w = ImGui::CalcTextSize("All").x + ImGui::CalcTextSize("None").x
                                    + style.FramePadding.x * 4.0f + style.ItemSpacing.x * 2.0f;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - buttons_w);
            // One frame later: in a window that just appeared it would be scrolled to the
            // middle, and what stands above it, such as the sheets, out of a small one.
            if (std::exchange(csv_focus_filter_, appearing))
                ImGui::SetKeyboardFocusHere();
            bool filter_changed = false;
            if (ImGui::InputTextWithHint("##csv_filter",
                                         "Filter columns...",
                                         filter_buf,
                                         sizeof(filter_buf)))
            {
                csv_picker_.set_filter(filter_buf);
                filter_changed = true;   // the matches start at the top
            }
            ImGui::SameLine();
            if (ImGui::Button("All"))
                csv_picker_.select_all_listed();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Select every listed column");
            ImGui::SameLine();
            if (ImGui::Button("None"))
                csv_picker_.clear_selection();

            // ── Fixed rows below the list ──────────────────────────────
            static constexpr int PREVIEW_LINES = 4;    // names and three rows
            static constexpr int COMPUTED_X    = -2;   // in place of a column
            const float          ROW_H         = ui::widgets::check_box_size() + 6.0f * ui_s;
            const float          cell_pad_y    = 2.0f * ui_s;
            const float          preview_row_h = line_h + cell_pad_y * 2.0f;
            const float          above_h       = ImGui::GetCursorPosY();
            const float          room          = ImGui::GetContentRegionAvail().y;
            // In a small window the list needs the room more than the preview.
            const int preview_lines = std::min(
                PREVIEW_LINES,
                static_cast<int>((room - spacing_y - ROW_H * 3.0f - 2.0f) / preview_row_h));
            const bool  show_preview = preview_lines >= 2;
            const float preview_h    = static_cast<float>(preview_lines) * preview_row_h + 2.0f;
            const float list_h =
                std::max(ROW_H * 3.0f, show_preview ? room - spacing_y - preview_h : room);

            // The height with all of it, and with the shortest list.  At least five rows: a
            // line about x can take its room from them.  The x column counts too, as it can
            // come into the list.
            const float fixed_h =
                around_h + lines_h(csv_picker_.x_date_ambiguous(), !csv_picker_.x_in_order())
                + above_h + spacing_y + static_cast<float>(PREVIEW_LINES) * preview_row_h + 2.0f;
            const auto height = [&](int list_rows)
            { return std::ceil(fixed_h + ROW_H * static_cast<float>(list_rows) + 8.0f); };
            csv_dialog_height_       = height(std::clamp(static_cast<int>(data->num_cols), 5, 10));
            csv_dialog_least_height_ = height(3);

            // ── Column list ────────────────────────────────────────────
            const std::vector<int> listed = csv_picker_.listed();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::to_imvec4(colors.bg_secondary, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(colors.border_default, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
            const bool list_visible =
                ImGui::BeginChild("##csv_y_cols",
                                  ImVec2(0, list_h),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            if (list_visible)
            {
                if (appearing || filter_changed)
                    ImGui::SetScrollY(0.0f);
                if (listed.empty())
                {
                    ImGui::TextColored(text_tertiary,
                                       csv_picker_.filter().empty()
                                           ? "No other columns"
                                           : "No column matches the filter");
                }
                // A Selectable's hover band reaches half the item spacing above
                // it: start that much lower so the first row is not clipped.  With
                // no row after it, Dear ImGui takes the moved cursor for an error.
                else
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + spacing_y * 0.5f);
                ImDrawList*      dl = ImGui::GetWindowDrawList();
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(listed.size()), ROW_H);
                while (clipper.Step())
                {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                    {
                        const int         col       = listed[static_cast<size_t>(i)];
                        const size_t      c         = static_cast<size_t>(col);
                        const bool        plottable = csv_picker_.can_select(col);
                        const bool        selected  = csv_picker_.is_selected(col);
                        const std::string name      = data->header(c);
                        ImGui::PushID(col);
                        const ImVec2 pos = ImGui::GetCursorScreenPos();
                        const float  w   = ImGui::GetContentRegionAvail().x;
                        ImGui::BeginDisabled(!plottable);
                        // The checkbox shows the selection; the row itself only
                        // highlights on hover.
                        if (ImGui::Selectable("##row", false, 0, ImVec2(w, ROW_H - spacing_y)))
                            csv_picker_.click(col, io.KeyShift);
                        ImGui::EndDisabled();
                        if (!plottable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("%s", data->blocked_reason(c).c_str());

                        // Checkbox, name, and a tag for datetime / text columns.
                        const std::string tag = data->has_states(c)    ? "states"
                                                : !plottable           ? "text"
                                                : data->is_datetime(c) ? "date/time"
                                                                       : "";
                        const float       box = ui::widgets::check_box_size();
                        const float       mid = pos.y + (ROW_H - spacing_y) * 0.5f;
                        const ImVec2      b0(pos.x + 6.0f * ui_s, mid - box * 0.5f);
                        const ImVec2      b1(b0.x + box, b0.y + box);
                        ui::widgets::draw_check_box(dl, b0, selected, plottable);
                        const ImU32 name_col =
                            ui::to_imu32(plottable ? colors.text_primary : colors.text_tertiary);
                        dl->AddText(ImVec2(b1.x + 8.0f * ui_s, mid - line_h * 0.5f),
                                    name_col,
                                    visual_order(name).c_str());
                        if (!tag.empty())
                        {
                            const float tw = ImGui::CalcTextSize(tag.c_str()).x;
                            dl->AddText(ImVec2(pos.x + w - tw - 8.0f, mid - line_h * 0.5f),
                                        ui::to_imu32(colors.text_tertiary),
                                        tag.c_str());
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();

            // ── Preview: raw text of the first rows ────────────────────
            if (show_preview)
            {
                const bool       computed = csv_picker_.x_source() != CsvXSource::Column;
                std::vector<int> cols;
                if (computed)
                    cols.push_back(COMPUTED_X);
                if (csv_picker_.x_col() >= 0)
                    cols.push_back(csv_picker_.x_col());
                for (int c : csv_picker_.selected_in_column_order())
                {
                    if (cols.size() >= 6)
                        break;
                    cols.push_back(c);
                }
                if (ImGui::BeginChild(
                        "##csv_preview",
                        ImVec2(0, preview_h),
                        ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                {
                    if (csv_picker_.selected().empty())
                    {
                        ImGui::TextColored(text_tertiary,
                                           "Select columns to preview their first rows.");
                    }
                    else
                    {
                        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,
                                            ImVec2(style.CellPadding.x, cell_pad_y));
                        if (ImGui::BeginTable("##csv_preview_table",
                                              static_cast<int>(cols.size()),
                                              ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg
                                                  | ImGuiTableFlags_SizingStretchSame))
                        {
                            ImGui::PushStyleColor(ImGuiCol_Text, text_secondary);
                            ImGui::TableNextRow();
                            for (int c : cols)
                            {
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(
                                    visual_order(c == COMPUTED_X
                                                     ? csv_picker_.x_short_name()
                                                     : data->header(static_cast<size_t>(c)))
                                        .c_str());
                            }
                            ImGui::PopStyleColor();
                            const size_t rows = std::min(data->preview.size(),
                                                         static_cast<size_t>(preview_lines - 1));
                            for (size_t r = 0; r < rows; ++r)
                            {
                                ImGui::TableNextRow();
                                for (int c : cols)
                                {
                                    ImGui::TableNextColumn();
                                    if (c == COMPUTED_X)
                                    {
                                        ImGui::TextUnformatted(csv_computed_x_text(r).c_str());
                                        continue;
                                    }
                                    const auto& row = data->preview[r];
                                    // The cell as written in the file
                                    // ("2024-01-02T09:30:00"), not a parsed number.
                                    const size_t ci = static_cast<size_t>(c);
                                    if (ci >= row.size() || row[ci].empty())
                                        ImGui::TextColored(text_tertiary, "(empty)");
                                    else
                                        ImGui::TextUnformatted(visual_order(row[ci]).c_str());
                                }
                            }
                            ImGui::EndTable();
                        }
                        ImGui::PopStyleVar();
                    }
                }
                ImGui::EndChild();
            }
            ImGui::EndChild();

            // An x column out of order draws a line back and forth across
            // the plot: say so, and offer to sort the rows by x.
            if (order_line)
            {
                const std::string x_name = csv_picker_.x_short_name();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(ui::to_imvec4(colors.warning),
                                   "%s is not in increasing order.",
                                   x_name.c_str());
                ImGui::SameLine();
                bool sort = csv_picker_.sort_by_x();
                if (ui::widgets::checkbox_field(("Sort rows by " + x_name + "##csv_sort_x").c_str(),
                                                sort))
                    csv_picker_.set_sort_by_x(sort);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off: the line joins the rows in file order (right for a "
                                      "path or a loop).\nOn: the rows are sorted by %s first.",
                                      x_name.c_str());
            }
            // Dates such as 03/04/2024 read both ways: show which one was
            // taken, and let the user change it.  Lowest, as the line above may come or go
            // with the choice.
            if (dates_line)
            {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(ui::to_imvec4(colors.warning),
                                   "The dates in %s read both ways:",
                                   column_name(csv_picker_.x_date_column(), "x").c_str());
                const CsvDateOrder order  = csv_picker_.x_date_order();
                auto               choice = [&](const char* text, CsvDateOrder to)
                {
                    ImGui::SameLine();
                    if (!ui::widgets::radio_field(text, order == to) || order == to)
                        return;
                    csv_picker_.set_x_date_order(to);
                    if (data_sidebar_ && data_sidebar_->csv_provider())
                        data_sidebar_->csv_provider()->replace_data(csv_file_path_,
                                                                    csv_picker_.shared_data());
                };
                choice("Day first##csv_dates", CsvDateOrder::DayFirst);
                choice("Month first##csv_dates", CsvDateOrder::MonthFirst);
            }

            ImGui::Separator();

            // ── Footer: summary, then layout choice and Plot / Cancel ──
            const bool                   other_data     = csv_target_has_other_data();
            const bool                   is_3d          = csv_picker_.z_col() >= 0;
            const CsvPlotLayout          layout         = csv_picker_.layout(other_data);
            static constexpr const char* LAYOUT_NAMES[] = {
                "Same axes",
                "One subplot per column (shared, linked X)",
                "New figure",
                "Plots with the same columns",
            };
            static constexpr const char* LAYOUT_SHORT[] = {"Same axes",
                                                           "Subplots",
                                                           "New figure",
                                                           "Same columns"};
            const std::string            reason         = csv_plot_problem();
            const bool                   can_plot       = reason.empty();
            draw_csv_plot_as_combo(is_3d);
            {
                // One line, clipped: the summary must not push the buttons around.
                const std::string line = can_plot ? csv_picker_.summary() : reason;
                const ImVec2      p    = ImGui::GetCursorScreenPos();
                const float       w    = ImGui::GetContentRegionAvail().x;
                ImGui::PushClipRect(p, ImVec2(p.x + w, p.y + line_h), true);
                ImGui::TextColored(can_plot ? text_secondary : ui::to_imvec4(colors.warning),
                                   "%s",
                                   visual_order(line).c_str());
                ImGui::PopClipRect();
            }

            const float plot_w =
                std::max(130.0f * ui_s,
                         ImGui::CalcTextSize("Plot 9999 series").x + style.FramePadding.x * 2.0f);
            const float cancel_w =
                std::max(90.0f * ui_s,
                         ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2.0f);
            const float row_y   = ImGui::GetCursorPosY();
            const float buttons = plot_w + cancel_w + style.ItemSpacing.x * 2.0f;
            ImGui::SetCursorPosY(row_y + (button_h - frame_h) * 0.5f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Plot into");
            ImGui::SameLine();
            ImGui::BeginDisabled(is_3d);
            ImGui::SetNextItemWidth(
                std::max(80.0f * ui_s, ImGui::GetContentRegionAvail().x - buttons));
            if (ImGui::BeginCombo("##csv_layout",
                                  is_3d ? "3D axes" : LAYOUT_SHORT[static_cast<int>(layout)]))
            {
                const std::string no_match = csv_match_problem();
                for (int i = 0; i < IM_ARRAYSIZE(LAYOUT_NAMES); ++i)
                {
                    const auto to      = static_cast<CsvPlotLayout>(i);
                    const bool blocked = to == CsvPlotLayout::MatchByName && !no_match.empty();
                    ImGui::BeginDisabled(blocked);
                    if (ImGui::Selectable(LAYOUT_NAMES[i], layout == to))
                        csv_picker_.choose_layout(to);
                    ImGui::EndDisabled();
                    if (to == CsvPlotLayout::MatchByName
                        && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip(
                            "%s",
                            visual_order(blocked ? no_match
                                                 : "Each column on the plot of this figure that "
                                                   "shows it already, to compare the files")
                                .c_str());
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::SetCursorPosY(row_y);
            if (ImGui::Button("Cancel", ImVec2(cancel_w, button_h)))
                closed = true;
            ImGui::SameLine();
            ImGui::SetCursorPosY(row_y);
            // A disabled Plot button looks disabled: neutral fill, dim text.
            ImGui::BeginDisabled(!can_plot);
            if (can_plot)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(colors.accent, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ui::to_imvec4(colors.accent_hover, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ui::to_imvec4(colors.accent_hover, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(colors.text_inverse, 1.0f));
            }
            const size_t      n_sel = csv_picker_.selected().size() * (csv_more_files() + 1);
            const std::string plot_label =
                (n_sel > 1 ? "Plot " + std::to_string(n_sel) + " series" : std::string("Plot"))
                + "###csv_plot";
            if (ImGui::Button(plot_label.c_str(), ImVec2(plot_w, button_h)))
                plot = true;
            if (can_plot)
                ImGui::PopStyleColor(4);
            ImGui::EndDisabled();
            if (!can_plot && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", reason.c_str());

            // Enter plots (unless a combo popup has the keys).  In the formula it ends
            // the formula.
            if (focused && !popup_open && !ui::list_had_keys() && can_plot && !formula_has_keys
                && enter)
                plot = true;
        }
        ui::end_dialog();
    }

    const std::optional<CsvOptions> read_again = std::exchange(csv_read_again_, std::nullopt);
    if (reload)
        reload_csv_curves();
    else if (plot)
        plot_csv_selection();
    else if (closed)
        leave_csv_picker();
    else if (read_again)
    {
        csv_dialog_open_       = false;   // while a large file is read
        csv_dialog_read_again_ = true;
        start_csv_load(csv_file_path_, *read_again);
    }
}

// "Plot as" next to "Plot into" (S2-38): Line, Scatter (each column against
// the X column), Bar (one bar per row) or Histogram (of each column).
void ImGuiIntegration::draw_csv_plot_as_combo(bool is_3d)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Plot as");
    ImGui::SameLine();
    ImGui::BeginDisabled(is_3d);
    const float w = ImGui::CalcTextSize("Histogram").x + ImGui::GetFrameHeight()
                    + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(w);
    const PlotKind current = is_3d ? PlotKind::Line : csv_picker_.kind();
    if (ImGui::BeginCombo("##csv_plot_as", is_3d ? "3D line" : plot_kind_name(current)))
    {
        for (PlotKind kind : ALL_PLOT_KINDS)
            if (ImGui::Selectable(plot_kind_name(kind), kind == current))
                csv_picker_.set_kind(kind);
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    // What the choice does, in words, next to it.
    std::string hint;
    if (is_3d)
        hint = "A Z column plots 3D lines";
    else if (current == PlotKind::Histogram)
        hint = "Counts of each column's values";
    else if (current == PlotKind::Bar)
        hint = "One bar per row";
    else if (current == PlotKind::States)
        hint = "One coloured band per value";
    else
        hint = std::string(current == PlotKind::Scatter ? "Points" : "Lines") + " against "
               + (csv_picker_.x_source() == CsvXSource::Formula ? "the formula"
                                                                : csv_picker_.x_name());
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::to_imvec4(theme_colors().text_tertiary, 1.0f),
                       "%s",
                       visual_order(hint).c_str());
}

size_t ImGuiIntegration::reload_csv_curves()
{
    csv_dialog_open_ = false;
    if (!inspector_.live_figures())
        return 0;
    std::shared_ptr<const CsvData> data = csv_picker_.shared_data();
    if (data && csv_picker_.sort_by_x() && !csv_picker_.x_in_order())
        data = std::make_shared<const CsvData>(
            csv_sorted_by(*csv_picker_.plot_data(), static_cast<size_t>(csv_picker_.plot_x_col())));
    const CsvReload done =
        reload_csv(undo_manager_, inspector_.live_figures()(), csv_file_path_, std::move(data));
    csv_reloaded(csv_file_path_, done);
    return done.series;
}

void ImGuiIntegration::csv_reloaded(const std::string& path, const CsvReload& done)
{
    if (auto* csv = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr)
    {
        for (const auto& table : done.other_tables)
            if (csv->file_id(path, &table->options.table) != 0)
                csv->add_file(path, table);
        csv->curves_reloaded(path);
    }
    if (csv_read_cb_)
        csv_read_cb_(path);
    if (toasts_)
    {
        const std::string name = std::filesystem::path(path).filename().string();
        if (done.series > 0)
            toasts_->success("Reloaded " + name,
                             std::to_string(done.series)
                                 + (done.series == 1 ? " curve has" : " curves have")
                                 + " the new data" + not_updated_text(done.not_updated));
        if (!done.failed.empty())
            toasts_->warning("Not every curve of " + name + " could be reloaded", done.failed);
    }
}

void ImGuiIntegration::ask_csv_replacement(const std::string& path)
{
    const std::filesystem::path file(path);
    ask_open_path_async("Replace " + file.filename().string(),
                        table_file_patterns(),
                        "Tables",
                        file.parent_path().string(),
                        [this, path](const std::string& to) { replace_csv_file(path, to); });
}

void ImGuiIntegration::replace_csv_file(const std::string& from, const std::string& to)
{
    std::error_code   ec;
    const std::string full = std::filesystem::absolute(to, ec).lexically_normal().string();
    const auto*       csv  = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr;
    const auto        figures =
        inspector_.live_figures() ? inspector_.live_figures()() : std::vector<Figure*>{};
    CsvReplacement next;
    next.from   = from;
    next.to     = ec ? to : full;
    next.curves = csv_series_ids(figures, from);
    next.was    = csv ? csv->file_data(from) : nullptr;
    // Read like the file it takes the place of, which the Data panel may not have
    // (that of a layout).
    next.options =
        next.was ? next.was->options : csv_options_from_text(csv_read_options(figures, from));
    pending_csv_replacements_.push_back(std::move(next));
}

void ImGuiIntegration::finish_csv_replacement(std::shared_ptr<const CsvData> data)
{
    const auto [from, to, curves, was, options] = std::exchange(csv_replacement_, {});
    const std::string from_name                 = std::filesystem::path(from).filename().string();
    const std::string to_name                   = std::filesystem::path(to).filename().string();
    if (!data->error.empty())
    {
        if (toasts_)
            toasts_->error("Could not load " + to_name, data->error);
        return;
    }
    const auto figures =
        inspector_.live_figures() ? inspector_.live_figures()() : std::vector<Figure*>{};
    if (std::filesystem::path(from).lexically_normal() == std::filesystem::path(to))
    {
        const CsvReload done =
            replace_csv(undo_manager_, figures, to, to, data, was.get(), &curves);
        auto*       csv    = data_sidebar_ ? data_sidebar_->csv_provider() : nullptr;
        const auto* listed = csv ? csv->file_at(to) : nullptr;
        const auto  path   = listed ? listed->path : to;
        if (listed)
            csv->add_file(path, std::move(data));
        csv_reloaded(path, done);
        return;
    }
    if (undo_manager_)
        undo_manager_->begin_group("Replace " + from_name + " with " + to_name);
    const CsvReload done = replace_csv(undo_manager_, figures, from, to, data, was.get(), &curves);
    // Nothing of it fits: all stays as it is.
    const bool useless = done.series == 0 && done.kept > 0;
    if (!useless)
    {
        if (data_sidebar_)
        {
            const bool keep = count_csv_series(figures, from) > 0;
            data_sidebar_->replace_csv_file(from, to, std::move(data), keep);
            for (const auto& table : done.other_tables)
                data_sidebar_->replace_csv_file(from, to, table, keep);
        }
        if (csv_replaced_cb_ && done.series > 0)
            csv_replaced_cb_(from, to);
    }
    if (undo_manager_)
        undo_manager_->end_group();
    if (layout_session_)
        layout_session_->follow_figures();
    if (useless)
    {
        if (toasts_)
            toasts_->error(to_name + " does not fit the curves of " + from_name, done.failed);
        return;
    }
    if (settings_store_ && !is_stdin_file(to))
        settings_store_->add_recent_file(to);
    if (!toasts_)
        return;
    toasts_->success(
        "Replaced " + from_name + " with " + to_name,
        done.series == 0
            ? "No curve was plotted from it"
            : std::to_string(done.series) + (done.series == 1 ? " curve has" : " curves have")
                  + " the new data"
                  + (done.shift.empty()
                         ? std::string()
                         : ", without the time shift of " + from_name + " (" + done.shift + ")")
                  + not_updated_text(done.not_updated));
    if (done.kept > 0)
        toasts_->warning(std::to_string(done.kept)
                             + (done.kept == 1 ? " curve still shows " : " curves still show ")
                             + from_name,
                         done.failed);
}

void ImGuiIntegration::ask_log_replacement(const std::string& path)
{
    const std::filesystem::path file(path);
    // Another format has other fields.
    ask_open_path_async("Replace " + file.filename().string(),
                        {"*" + file.extension().string()},
                        "Log files",
                        file.parent_path().string(),
                        [this, path](const std::string& to) { replace_log_file(path, to); });
}

void ImGuiIntegration::replace_log_file(const std::string& from, const std::string& to)
{
    using OpenState = ui::logs::LogBrowserPanel::OpenState;
    if (!log_browser_panel_)
        return;
    std::error_code   ec;
    const std::string full   = std::filesystem::absolute(to, ec).lexically_normal().string();
    const std::string path   = ec ? to : full;
    const std::string source = ui::logs::log_source(path);
    const auto&       files  = log_browser_panel_->files();
    if (std::ranges::find(files, source, &ui::logs::LogBrowserPanel::OpenFile::source)
        != files.end())
    {
        finish_log_replacement(from, path, true);
        return;
    }
    const auto done = [this, from, path](OpenState state)
    {
        if (state == OpenState::Opened)
            finish_log_replacement(from, path, false);
        else if (state == OpenState::Failed && toasts_)
            toasts_->error("Could not open " + std::filesystem::path(path).filename().string(),
                           log_browser_panel_->status());
    };
    const bool      shown = log_browser_panel_->is_visible();
    const OpenState state = log_browser_panel_->open(path, done);
    log_browser_panel_->set_visible(shown);
    if (state != OpenState::Loading)
        done(state);
}

void ImGuiIntegration::finish_log_replacement(const std::string& from,
                                              const std::string& to,
                                              bool               was_open)
{
    const std::string source = from.empty() ? from : ui::logs::log_source(from);
    const std::string target = ui::logs::log_source(to);
    const std::string from_name =
        from.empty() ? "the log" : std::filesystem::path(from).filename().string();
    const std::string to_name = std::filesystem::path(to).filename().string();
    if (source == target)
        return;
    const auto also = [&]
    {
        if (csv_replaced_cb_)
            csv_replaced_cb_(from, target);
    };
    const auto done =
        ui::logs::replace_log(undo_manager_,
                              *log_browser_panel_,
                              layout_session_ ? layout_session_->ulog_provider() : nullptr,
                              source,
                              target,
                              was_open,
                              also);
    const CsvReload& curves = done.curves;
    // What is missing, in one message.
    std::string missing;
    if (!curves.missing.empty())
        missing = "Not in " + to_name + ": " + first_names(curves.missing);
    if (!curves.failed.empty())
        missing += (missing.empty() ? "" : "\n") + curves.failed;
    if (curves.series == 0 && curves.kept > 0)
    {
        if (!was_open)
            for (const auto& file : log_browser_panel_->files())
                if (file.source == target)
                {
                    log_browser_panel_->close_file(file.id);
                    break;
                }
        if (toasts_)
            toasts_->error(to_name + " does not fit the curves of " + from_name, missing);
        return;
    }
    if (layout_session_)
    {
        layout_session_->log_replaced(source, target);
        layout_session_->follow_figures();
    }
    if (settings_store_)
        settings_store_->add_recent_file(to);
    if (!toasts_)
        return;
    toasts_->success(
        "Replaced " + from_name + " with " + to_name,
        curves.series == 0
            ? "No curve was plotted from it"
            : std::to_string(curves.series) + (curves.series == 1 ? " curve has" : " curves have")
                  + " the new data"
                  + (curves.shift.empty()
                         ? std::string()
                         : ", without the time shift of " + from_name + " (" + curves.shift + ")")
                  + not_updated_text(curves.not_updated));
    if (curves.kept > 0)
        toasts_->warning(std::to_string(curves.kept)
                             + (curves.kept == 1 ? " curve still shows " : " curves still show ")
                             + from_name,
                         missing);
    if (done.computed)
        toasts_->warning("Some plots still show " + from_name,
                         "Formulas, trajectories and spectrograms stay with the log they were "
                         "made from");
}

bool ImGuiIntegration::plot_csv_selection()
{
    csv_picker_.finish_x_formula();   // it may still be in the field
    csv_picker_.set_more_files(csv_more_files());
    if (!csv_data_loaded_ || !csv_plot_problem().empty())
        return false;
    csv_dialog_open_ = false;
    if (csv_plot_cb_)
    {
        CsvPlotRequest request =
            csv_picker_.make_request(csv_file_path_, csv_target_has_other_data());
        if (auto it = csv_drop_points_.find(csv_file_path_); it != csv_drop_points_.end())
        {
            request.has_drop_point = true;
            request.drop_x         = it->second.first;
            request.drop_y         = it->second.second;
            csv_drop_points_.erase(it);
        }
        // The Data sidebar plots more columns of this file against the same X.
        if (data_sidebar_ && data_sidebar_->csv_provider())
        {
            auto* csv = data_sidebar_->csv_provider();
            csv->replace_data(csv_file_path_, request.data);
            csv->set_x_column(csv->file_id(csv_file_path_, &request.data->options.table),
                              request.x_col);
        }
        if (csv_more_files() == 0)
        {
            plot_csv_request(request);
            return true;
        }
        // The others first: all of them are one plot, and one undo step.
        CsvRunsPlot    runs{std::move(request), {csv_runs_.begin(), csv_runs_.end()}};
        std::uintmax_t bytes = 0;
        for (const std::string& file : csv_runs_)
        {
            std::error_code ec;
            if (const std::uintmax_t size = std::filesystem::file_size(file, ec); !ec)
                bytes += size;
            csv_drop_points_.erase(file);
            std::erase(pending_csv_loads_, file);
        }
        runs.large = bytes >= CSV_ASYNC_BYTES;
        csv_batch_index_ += csv_runs_.size();
        csv_runs_.clear();
        csv_runs_plot_ = std::move(runs);
        read_csv_runs();
    }
    return true;
}

void ImGuiIntegration::plot_csv_request(const CsvPlotRequest& request)
{
    // Everything the callback creates is one undo step: the series, and
    // the subplots or the figure it made for them.
    if (request.z_col < 0)
    {
        plot_as_one_step(series_ops_host_,
                         close_figure_fn_,
                         "Plot CSV columns",
                         [&]() { csv_plot_cb_(request); });
    }
    else
    {
        const series_ops::AddedSeriesRecorder undo_step(series_ops_host_, "Plot CSV columns");
        csv_plot_cb_(request);
    }
    // The Data panel has the columns with the computed x now: a large file
    // is not kept twice.
    if (request.data != csv_picker_.shared_data())
    {
        csv_picker_.reset(nullptr);
        csv_data_loaded_ = false;
    }
}

void ImGuiIntegration::draw_custom_transform_dialog()
{
    custom_transform_dialog_.draw();
}

void ImGuiIntegration::draw_plot_overlay_dialog()
{
    plot_overlay_dialog_.set_fonts(font_body_, font_heading_);
    plot_overlay_dialog_.draw();
}

namespace
{
// A parameter field that applies on Enter.  The value follows what is typed
// (with EnterReturnsTrue a typed value reached it only on Enter, so typing 2
// and clicking Apply used the old value), and only Enter in the field applies:
// InputDouble also returns true when its -/+ step buttons change the value, so
// a step click applied the transform and closed the dialog.
bool enter_pressed()
{
    return ImGui::IsKeyPressed(ImGuiKey_Enter, false)
           || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
}

bool input_until_enter(const char* label, double* v, double step = 0.1, double step_fast = 1.0)
{
    ImGui::InputDouble(label, v, step, step_fast, "%.15g");
    return ImGui::IsItemDeactivated() && enter_pressed();
}

// Enter presses Apply when no field is edited and no list is open.  Call it
// before the widgets, which close a list on Enter.  Not in the first frame: the
// Enter that opened the dialog (command palette) is still down then.
bool enter_applies()
{
    return ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
           && !ImGui::IsWindowAppearing() && !ImGui::IsAnyItemActive()
           && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)
           && ui::default_button_key_pressed();
}
}   // namespace

void ImGuiIntegration::draw_transform_params_dialog()
{
    if (!xform_param_open_ || !current_figure_)
        return;

    ImGui::SetNextWindowSize(ImVec2(380.0f * ui::overlay_scale(), 0.0f), ImGuiCond_FirstUseEver);
    const std::string title  = xform_param_name_ + " Parameters##xform_params";
    bool              closed = false;
    if (!ui::begin_dialog(title.c_str(), closed))
    {
        xform_param_open_ = !closed;
        return;
    }

    bool        submit  = enter_applies();
    const char* problem = nullptr;   // why it cannot apply
    if (xform_param_name_ == "Scale")
    {
        ImGui::TextUnformatted("Multiply Y values by a constant factor.");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        if (input_until_enter("Factor", &xform_param_scale_))
            submit = true;
    }
    else if (xform_param_name_ == "Offset")
    {
        ImGui::TextUnformatted("Add a constant offset to Y values.");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        if (input_until_enter("Offset", &xform_param_offset_))
            submit = true;
    }
    else if (xform_param_name_ == "Clamp")
    {
        ImGui::TextUnformatted("Clamp Y values to [min, max].");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        input_until_enter("Min", &xform_param_clamp_min_);   // Enter: Max is next
        if (input_until_enter("Max", &xform_param_clamp_max_))
            submit = true;
        if (!(xform_param_clamp_min_ < xform_param_clamp_max_))
            problem = "Min must be below Max";
        // Always one line, so the dialog keeps its size when it appears.
        ImGui::TextColored(ui::to_imvec4(ui::theme().error), "%s", problem ? problem : " ");
    }
    else if (xform_param_name_ == "FFT")
    {
        // Frequencies never go on the time axes (S5-21): the result is always
        // a new subplot with a Frequency axis.
        ImGui::TextUnformatted("One-sided FFT magnitude of the whole series,\n"
                               "in a new subplot with a Frequency (Hz) axis.");
        ImGui::TextDisabled("For a Welch PSD in a new figure, use Show Spectrum.");
        ui::widgets::checkbox_field("Magnitude in dB (20 log10)", xform_param_fft_db_);
        ui::widgets::checkbox_field("Hann window", xform_param_fft_hann_);
        ui::widgets::checkbox_field("Remove DC offset", xform_param_fft_rm_dc_);
        if (input_until_enter("Sample rate Hz (0 = auto)", &xform_param_fft_fs_, 0.0, 0.0))
            submit = true;
        if (xform_param_fft_fs_ < 0.0)
            xform_param_fft_fs_ = 0.0;
        // The rate comes from x, so its unit matters.
        if (xform_param_fft_fs_ == 0.0)
        {
            const auto t = resolve_transform_targets(selection_ctx_,
                                                     current_figure_,
                                                     transform_current_plot());
            ui::draw_time_unit_choice(spectrum_time_unit_,
                                      t.targets.empty() ? nullptr : t.targets.front().axes);
        }
    }

    if (xform_param_name_ != "FFT")
    {
        ImGui::Spacing();
        ImGui::TextUnformatted("Put the result in");
        SeriesTransformMode output = transform_output_;
        if (ui::draw_transform_output_choice(output))
            set_transform_output(output);
    }

    ImGui::Separator();
    const ui::widgets::DialogButton hit = ui::widgets::dialog_buttons("Apply", problem == nullptr);
    if (hit == ui::widgets::DialogButton::Cancel)
        xform_param_open_ = false;

    if ((hit == ui::widgets::DialogButton::Main || submit) && !problem)
    {
        TransformParams params;
        TransformType   type = TransformType::Identity;
        if (xform_param_name_ == "Scale")
        {
            type                = TransformType::Scale;
            params.scale_factor = xform_param_scale_;
        }
        else if (xform_param_name_ == "Offset")
        {
            type                = TransformType::Offset;
            params.offset_value = xform_param_offset_;
        }
        else if (xform_param_name_ == "Clamp")
        {
            type             = TransformType::Clamp;
            params.clamp_min = xform_param_clamp_min_;
            params.clamp_max = xform_param_clamp_max_;
        }
        else if (xform_param_name_ == "FFT")
        {
            type                   = TransformType::FFT;
            params.fft_db          = xform_param_fft_db_;
            params.fft_hann_window = xform_param_fft_hann_;
            params.fft_remove_dc   = xform_param_fft_rm_dc_;
            params.fft_sample_rate = xform_param_fft_fs_;
        }

        auto targets =
            resolve_transform_targets(selection_ctx_, current_figure_, transform_current_plot());
        if (targets.needs_selection())
            targets.targets.clear();   // never guess which series (S2-08)
        DataTransform xform(type, params);

        if (!targets.targets.empty())
        {
            SeriesTransformSpec spec;
            spec.fn = [xform](std::span<const double> x_in,
                              std::span<const double> y_in,
                              std::vector<double>&    x_out,
                              std::vector<double>&    y_out)
            { xform.apply_y(x_in, y_in, x_out, y_out); };
            spec.step        = transform_step(xform_param_name_, params);
            spec.suffix      = xform.description();
            spec.formula     = xform.description();   // "y * 2"; a clamp has no y
            spec.description = "Transform: " + xform.description();
            auto mode        = transform_output_;
            if (type == TransformType::FFT)
            {
                // Frequencies never go on the time axes (S5-21).
                mode               = SeriesTransformMode::NewSubplot;
                spec.changes_units = true;
                spec.suffix        = "FFT";
                spec.description   = "Transform: FFT";
                spec.x_absolute    = true;
                spec.x_in_seconds  = true;
                spec.x_label       = "Frequency (Hz)";
                spec.y_label       = params.fft_db ? "Magnitude (dB)" : "Magnitude";
            }
            run_transform(targets.targets, spec, mode, xform_param_name_);
        }
        xform_param_open_ = false;
    }

    ui::end_dialog();
}

void ImGuiIntegration::open_spectrum_options()
{
    // The active spectrum figure's own settings; the app's last ones when it
    // has none (no spectrum figure active).
    const std::optional<SpectrumSettings> active =
        spectrum_active_settings_ ? spectrum_active_settings_() : std::nullopt;
    spectrum_options_edit_ = active ? *active : spectrum_settings_;
    spectrum_options_status_.clear();
    spectrum_options_open_ = true;
}

// Spectrum Options (S5-10): a small dialog; Apply redraws the active spectrum
// tab and is used by the next Show Spectrum / Spectrogram.
void ImGuiIntegration::draw_spectrum_options_dialog()
{
    bool closed = false;
    if (!ui::begin_dialog("Spectrum Options##spectrum_options", closed))
    {
        spectrum_options_open_ = !closed;
        return;
    }

    SpectrumSettings& e      = spectrum_options_edit_;
    const bool        submit = enter_applies();
    ImGui::PushItemWidth(200.0f * ui::overlay_scale());
    static constexpr SpectralWindow WINDOWS[] = {SpectralWindow::Hann,
                                                 SpectralWindow::Hamming,
                                                 SpectralWindow::Rectangular};
    if (ImGui::BeginCombo("Window", spectral_window_name(e.window)))
    {
        for (SpectralWindow w : WINDOWS)
            if (ImGui::Selectable(spectral_window_name(w), w == e.window))
                e.window = w;
        ImGui::EndCombo();
    }
    const std::string seg =
        e.nperseg == 0 ? std::string("Automatic") : std::to_string(e.nperseg) + " samples";
    if (ImGui::BeginCombo("Segment length", seg.c_str()))
    {
        if (ImGui::Selectable("Automatic", e.nperseg == 0))
            e.nperseg = 0;
        for (size_t n = 64; n <= 16384; n *= 2)
        {
            const std::string label = std::to_string(n) + " samples";
            if (ImGui::Selectable(label.c_str(), e.nperseg == n))
                e.nperseg = n;
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Longer segments: finer frequency resolution, less averaging "
                          "(spectrum) or coarser time steps (spectrogram)");
    int overlap_pct = static_cast<int>(std::lround(e.overlap * 100.0));
    // The number is in the label: on the track the grab would cover it.
    const std::string overlap_label = std::format("Overlap: {} %###overlap", overlap_pct);
    if (ImGui::SliderInt(overlap_label.c_str(), &overlap_pct, 0, 90, ""))
        e.overlap = static_cast<double>(overlap_pct) / 100.0;
    static constexpr SpectralDetrend TRENDS[] = {SpectralDetrend::Mean,
                                                 SpectralDetrend::Linear,
                                                 SpectralDetrend::None};
    if (ImGui::BeginCombo("Remove first", spectral_detrend_name(e.detrend)))
    {
        for (SpectralDetrend d : TRENDS)
            if (ImGui::Selectable(spectral_detrend_name(d), d == e.detrend))
                e.detrend = d;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("What is taken off every segment: a drift hides the lowest frequencies");
    int scale = e.amplitude ? 2 : (e.linear ? 1 : 0);
    ImGui::Combo("Spectrum scale",
                 &scale,
                 "PSD in dB\0PSD linear (unit\xC2\xB2/Hz)\0Amplitude (unit)\0");
    e.linear    = scale == 1;
    e.amplitude = scale == 2;
    ImGui::PopItemWidth();

    // Always one line, so the dialog keeps its size when the status appears.
    ImGui::TextDisabled("%s",
                        spectrum_options_status_.empty() ? " " : spectrum_options_status_.c_str());
    ImGui::Separator();
    const auto& colors = ui::theme();
    ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(colors.accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::to_imvec4(colors.accent_hover));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(colors.text_inverse));
    const ImVec2 button(100.0f * ui::overlay_scale(), 0.0f);
    const bool   apply = ImGui::Button("Apply", button) || submit;
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    if (ImGui::Button("Defaults", button))
        e = SpectrumSettings{};
    ImGui::SameLine();
    if (ImGui::Button("Close", button))
        spectrum_options_open_ = false;
    if (apply)
    {
        spectrum_settings_ = e;
        const bool redrawn = spectrum_redraw_ && spectrum_redraw_(spectrum_settings_);
        spectrum_options_status_ =
            redrawn ? "Redrawn; also used for the next ones." : "Used for the next spectrum.";
    }
    ui::end_dialog();
}

void ImGuiIntegration::draw_shortcut_sheet()
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float          s  = ui::overlay_scale();
    const ImVec2         size(std::min(640.0f * s, vp->WorkSize.x - 2.0f * ui::tokens::SPACE_4),
                      std::min(620.0f * s, vp->WorkSize.y - 2.0f * ui::tokens::SPACE_4));
    ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
    bool closed = false;
    if (ui::begin_dialog("Keyboard Shortcuts and Mouse Gestures###shortcut_sheet",
                         closed,
                         {.flags = ImGuiWindowFlags_NoSavedSettings}))
    {
        if (ImGui::IsWindowAppearing())
            ImGui::SetWindowFocus();
        const auto&           colors = theme_colors();
        const ImVec4          dim(colors.text_secondary.r,
                         colors.text_secondary.g,
                         colors.text_secondary.b,
                         1.0f);
        const ImGuiTableFlags table_flags =
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg;
        auto heading = [&](const char* text)
        {
            ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_1));
            if (font_heading_)
                ImGui::PushFont(font_heading_);
            ImGui::TextUnformatted(text);
            if (font_heading_)
                ImGui::PopFont();
            ImGui::Separator();
        };
        auto row = [&](const char* left, const char* right)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(left);
            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, dim);
            ImGui::TextWrapped("%s", right);
            ImGui::PopStyleColor();
        };

        if (command_registry_ && command_registry_->find("help.show"))
        {
            if (ImGui::Button("Open the online documentation"))
                command_registry_->execute("help.show");
        }

        // Commands that have a key, grouped by category in registry order.
        if (command_registry_)
        {
            std::vector<std::string> categories;
            std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> rows;
            for (const Command* cmd : command_registry_->all_commands())
            {
                if (!cmd || !cmd->enabled)
                    continue;
                const std::string key =
                    menu_shortcut_text(shortcut_manager_, command_registry_, cmd->id);
                if (key.empty())
                    continue;
                auto [it, added] = rows.try_emplace(cmd->category);
                if (added)
                    categories.push_back(cmd->category);
                it->second.emplace_back(key, cmd->label);
            }
            for (const std::string& category : categories)
            {
                heading(category.c_str());
                if (ImGui::BeginTable(("##keys_" + category).c_str(), 2, table_flags))
                {
                    ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                    ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch, 0.66f);
                    for (const auto& [key, label] : rows[category])
                        row(key.c_str(), label.c_str());
                    ImGui::EndTable();
                }
            }
        }

        const auto gestures = [&](const char* title, std::span<const ui::GestureHint> hints)
        {
            heading(title);
            if (ImGui::BeginTable(title, 2, table_flags))
            {
                ImGui::TableSetupColumn("gesture", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch, 0.66f);
                for (const ui::GestureHint& g : hints)
                    row(g.gesture, g.effect);
                ImGui::EndTable();
            }
        };
        gestures("Mouse", ui::GESTURE_HINTS);
        gestures("Mouse on 3D plots", ui::GESTURE_HINTS_3D);
        ui::end_dialog();
    }
    if (closed)
        shortcut_sheet_open_ = false;
}

void ImGuiIntegration::draw_about_window()
{
    ImGui::SetNextWindowSize(ImVec2(420.0f * ui::overlay_scale(), 0.0f), ImGuiCond_Appearing);
    bool              closed = false;
    const std::string title  = "About " + about_app_name_ + "###about_window";
    if (ui::begin_dialog(
            title.c_str(),
            closed,
            {.flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize}))
    {
        if (ImGui::IsWindowAppearing())
            ImGui::SetWindowFocus();
    #ifdef SPECTRA_VERSION_STRING
        ImGui::Text("%s %s", about_app_name_.c_str(), SPECTRA_VERSION_STRING);
    #else
        ImGui::TextUnformatted(about_app_name_.c_str());
    #endif
        if (!about_tagline_.empty())
            ImGui::TextWrapped("%s", about_tagline_.c_str());
        ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_2));
        if (command_registry_ && command_registry_->find("help.show")
            && ImGui::Button("Online Documentation"))
            command_registry_->execute("help.show");
        ImGui::SameLine();
        if (ImGui::Button("Close"))
            closed = true;
        ui::end_dialog();
    }
    if (closed)
        about_open_ = false;
}

void ImGuiIntegration::draw_cvd_preview_badge()
{
    if (!theme_mgr_ || theme_mgr_->cvd_preview() == ui::CVDType::None || !layout_manager_)
        return;
    const Rect canvas = layout_manager_->canvas_rect();
    if (canvas.w < 1.0f || canvas.h < 1.0f)
        return;

    const auto& c = ui::theme();
    const float s = ui::overlay_scale();
    // Top-left of the canvas, clear of the centred figure title and the legend.
    // (Below the figure tab strip of the pane, above the plot area's top edge.)
    ImGui::SetNextWindowPos(
        ImVec2(canvas.x + ui::tokens::SPACE_3 * s,
               canvas.y + (SplitPane::PANE_TAB_HEIGHT + ui::tokens::SPACE_1) * s),
        ImGuiCond_Always);
    // Size to content (also overrides any size request left over this frame).
    ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    // Pill: half the badge height (a huge rounding makes ImGui grow the window).
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,
                        (ImGui::GetTextLineHeight() + 2.0f * ui::tokens::SPACE_1 * s) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_3 * s, ui::tokens::SPACE_1 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::tokens::SPACE_2 * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(c.warning.r, c.warning.g, c.warning.b, 0.8f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("##cvd_preview_badge", nullptr, flags))
    {
        ImGui::TextColored(ImVec4(c.warning.r, c.warning.g, c.warning.b, 1.0f),
                           "%s",
                           ui::icon_str(ui::Icon::Eye));
        ImGui::SameLine();
        ImGui::Text("Color vision preview: %s", ui::cvd_type_label(theme_mgr_->cvd_preview()));
        ImGui::SameLine();
        if (ImGui::SmallButton("Off"))
            theme_mgr_->set_cvd_preview(ui::CVDType::None);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Show the real colors (View > Color Vision Preview)");
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(5);
}

// ─── Axes Right-Click Context Menu ───────────────────────────────────────────

namespace
{
// The axes of `figure` (2D, its twin, or 3D) that holds `series`; null when the figure no
// longer has it.  Only compares pointers, so a series that was removed is safe to pass.
AxesBase* find_series_owner(Figure& figure, const Series* series)
{
    auto holds = [series](const AxesBase* ax)
    {
        if (!ax)
            return false;
        for (const auto& sp : ax->series())
            if (sp.get() == series)
                return true;
        return false;
    };
    for (auto& axp : figure.axes_mut())
    {
        if (!axp)
            continue;
        if (holds(axp.get()))
            return axp.get();
        if (axp->twin() && holds(axp->twin()))
            return axp->twin();
    }
    for (auto& axp : figure.all_axes_mut())
        if (holds(axp.get()))
            return axp.get();
    return nullptr;
}

// Right-click distance (pixels) within which a line counts as the one clicked.
constexpr float kSeriesContextSnapPx = 16.0f;
}   // namespace

void ImGuiIntegration::move_series_y_axis(const series_ops::SeriesRef& target, bool right)
{
    const auto side = right ? y_axis_ops::Side::Right : y_axis_ops::Side::Left;
    std::vector<series_ops::SeriesRef> list;
    if (selection_ctx_.type == ui::SelectionType::Series
        && selection_ctx_.is_selected(target.series))
        list = series_ops::live_selection(series_ops_host_, selection_ctx_);
    if (list.empty())
        list.push_back(target);
    y_axis_ops::move_to_side(
        series_ops_host_,
        list,
        side,
        side == y_axis_ops::Side::Right ? "Move to right Y axis" : "Move to left Y axis",
        [this](Series* s, Axes* from, Axes* to) { on_series_changed_axes(s, from, to); });
}

void ImGuiIntegration::on_series_changed_axes(Series* series, Axes* from, Axes* to)
{
    auto follows = [&](const Series* s, const Axes* ax, const AxesBase* ab)
    { return s == series && (ax == from || ab == from); };
    if (follows(selection_ctx_.series, selection_ctx_.axes, selection_ctx_.axes_base))
    {
        selection_ctx_.axes      = to;
        selection_ctx_.axes_base = to;
    }
    for (auto& e : selection_ctx_.selected_series)
    {
        if (follows(e.series, e.axes, e.axes_base))
        {
            e.axes      = to;
            e.axes_base = to;
        }
    }
    if (data_interaction_)
        data_interaction_->retarget_series_axes(series, from, to);
}

void ImGuiIntegration::draw_axes_context_menu(Figure& figure)
{
    if (!input_handler_)
        return;

    // A selection made only for the menu goes again when the menu is left without
    // a choice.  The Select tool's right-click selects for good, as its left one.
    auto lent_to_menu = [this](Series* s)
    { context_menu_selected_ = interaction_mode_ == ToolMode::Select ? nullptr : s; };

    // A right-clicked series that is not selected becomes the selection, as in
    // a file list: the menu's Copy / Cut / Delete / Spectrum items act on it.
    // A series that is part of a multi-selection keeps that selection.
    auto select_for_menu = [&](Series* s)
    {
        if (!s
            || (selection_ctx_.type == ui::SelectionType::Series && selection_ctx_.figure == &figure
                && selection_ctx_.is_selected(s)))
            return;
        AxesBase* owner = find_series_owner(figure, s);
        if (!owner)
            return;
        int ax_idx = 0;
        for (size_t i = 0; i < figure.axes().size(); ++i)
        {
            const auto& ax = figure.axes()[i];
            if (ax && (ax.get() == owner || ax->twin() == owner))
                ax_idx = static_cast<int>(i);
        }
        for (size_t i = 0; i < figure.all_axes().size(); ++i)
            if (figure.all_axes()[i].get() == owner)
                ax_idx = static_cast<int>(i);
        int s_idx = 0;
        for (size_t i = 0; i < owner->series().size(); ++i)
            if (owner->series()[i].get() == s)
                s_idx = static_cast<int>(i);
        select_series_no_toggle(&figure, dynamic_cast<Axes*>(owner), ax_idx, s, s_idx);
        selection_ctx_.axes_base = owner;
        if (!selection_ctx_.selected_series.empty())
            selection_ctx_.selected_series[0].axes_base = owner;
        lent_to_menu(s);
    };

    // Right-click on a legend entry: the legend records it (its window owns the mouse, so the
    // press below is never armed); open the menu for that series and its axes.
    if (series_context_menu_enabled_ && data_interaction_)
    {
        const auto req = data_interaction_->legend().take_context_request();
        // Resolve once into locals: the request was recorded during the last
        // draw, and the objects it names may be gone by now.
        Series*   s = req.series.get();
        AxesBase* a = req.axes.get();
        if (s && a)
        {
            context_menu_axes_   = a;
            context_menu_series_ = s;
            context_menu_point_.clear();   // a legend entry is no point
            select_for_menu(s);
            ImGui::OpenPopup("##axes_context_menu");
        }
    }

    // Detect right-click context intent on PRESS, but only open on RELEASE
    // when there was no drag. This prevents right-drag zoom from spawning a
    // popup that steals the next left click (e.g. first play click after zoom).
    // A press that only closes an open menu or popup (it is off them) still
    // counts: one right-click elsewhere on the plot closes the old menu and
    // opens a new one, as in any desktop app.
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !io.WantCaptureMouseUnlessPopupClose)
    {
        AxesBase* hit       = input_handler_->hit_test_all_axes(static_cast<double>(io.MousePos.x),
                                                          static_cast<double>(io.MousePos.y));
        context_menu_armed_ = (hit != nullptr);
        context_menu_pressed_axes_ = hit;
        context_menu_press_x_      = io.MousePos.x;
        context_menu_press_y_      = io.MousePos.y;
    }

    if (context_menu_armed_)
    {
        constexpr float kContextClickMaxDragPx = 4.0f;
        float           dx                     = io.MousePos.x - context_menu_press_x_;
        float           dy                     = io.MousePos.y - context_menu_press_y_;
        float           dist2                  = dx * dx + dy * dy;

        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)
            && dist2 > kContextClickMaxDragPx * kContextClickMaxDragPx)
        {
            // Became a drag (zoom/pan intent), cancel popup arming.
            context_menu_armed_        = false;
            context_menu_pressed_axes_ = nullptr;
        }
        else if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        {
            if (!io.WantCaptureMouse && context_menu_pressed_axes_)
            {
                context_menu_axes_   = context_menu_pressed_axes_;
                context_menu_series_ = nullptr;
                context_menu_point_.clear();

                // The line nearest to where the button went down, looked up
                // there: the last hover update may predate the pointer
                // reaching the plot (a move off a window is not the plot's).
                const NearestPointResult* np = nullptr;
                if (data_interaction_)
                    np = &data_interaction_->nearest_point_at(context_menu_press_x_,
                                                              context_menu_press_y_);

                // A line close to the pointer is the series the menu acts on.
                if (series_context_menu_enabled_ && np && np->found && np->series
                    && np->distance_px <= kSeriesContextSnapPx)
                {
                    context_menu_series_       = const_cast<Series*>(np->series.get());
                    context_menu_point_series_ = context_menu_series_.get();
                    context_menu_point_        = point_fields(*np);
                }

                // The clicked line is selected in every mode; in Select mode a
                // line up to 40 px away is too (MATLAB-like), never deselected.
                Series* pick = context_menu_series_;
                if (!pick && np && interaction_mode_ == ToolMode::Select && np->found
                    && np->distance_px <= 40.0f && np->series)
                    pick = const_cast<Series*>(np->series.get());
                select_for_menu(pick);

                ImGui::OpenPopup("##axes_context_menu");
            }
            context_menu_armed_        = false;
            context_menu_pressed_axes_ = nullptr;
        }
    }

    // Left without a choice: a click beside it or Esc closed the menu before this frame.
    const ImGuiID menu_id   = ImGui::GetID("##axes_context_menu");
    const auto    menu_open = [menu_id]
    { return ImGui::IsPopupOpen(menu_id, ImGuiPopupFlags_AnyPopupLevel); };
    if (context_menu_selected_ && !menu_open())
    {
        if (selection_ctx_.selected_count() == 1
            && selection_ctx_.is_selected(context_menu_selected_))
            deselect_series();
        context_menu_selected_ = nullptr;
    }

    const auto& colors = ui::theme();

    // Popup styling
    const float scale = ui::overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_2 * scale, ui::tokens::SPACE_2 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ui::tokens::RADIUS_LG * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::SPACE_2 * scale, ui::tokens::SPACE_1 * scale));
    ImGui::PushStyleColor(
        ImGuiCol_PopupBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(colors.border_subtle.r, colors.border_subtle.g, colors.border_subtle.b, 0.4f));

    if (ImGui::BeginPopup("##axes_context_menu"))
    {
        // Taller than the window, the menu scrolls: its submenus open beside the scrollbar.
        const ui::SubmenusBesideScrollbar submenus_beside_scrollbar;
        AxesBase*                         ax_base = context_menu_axes_;
        if (!ax_base)
        {
            ImGui::EndPopup();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(4);
            return;
        }

        // Determine if this is a 2D or 3D axes
        Axes* ax_2d = dynamic_cast<Axes*>(ax_base);
        auto* ax_3d = dynamic_cast<Axes3D*>(ax_base);

        // 2D axes live in figure.axes(), 3D axes in figure.all_axes(); both
        // are indexed by subplot slot.
        int    axes_idx   = -1;
        size_t axes_count = 0;
        for (size_t i = 0; i < figure.axes().size(); ++i)
        {
            if (!figure.axes()[i])
                continue;
            ++axes_count;
            if (figure.axes()[i].get() == ax_base)
            {
                axes_idx = static_cast<int>(i);
            }
        }
        for (size_t i = 0; i < figure.all_axes().size(); ++i)
        {
            if (!figure.all_axes()[i])
                continue;
            ++axes_count;
            if (figure.all_axes()[i].get() == ax_base)
                axes_idx = static_cast<int>(i);
        }
        // The subplot's title names it best ("Pitch (deg)"); untitled ones go by number.
        std::string axes_label =
            !ax_base->title().empty()
                ? ax_base->title()
                : ((axes_idx >= 0 && axes_count > 1) ? "Subplot " + std::to_string(axes_idx + 1)
                                                     : "Axes");
        if (ax_3d)
            axes_label += " (3D)";

        // Build the menu model
        AxesContextMenuState menu_state;
        menu_state.is_3d             = (ax_3d != nullptr);
        menu_state.has_multiple_axes = axis_link_mgr_ && axes_count > 1;
        menu_state.is_linked =
            axis_link_mgr_ && ax_2d
            && (axis_link_mgr_->is_linked(ax_2d) || shares_axis(*ax_2d, LinkAxis::Both));
        menu_state.shows_dates = ax_2d && (ax_2d->xaxis_datetime() || ax_2d->yaxis_datetime());
        menu_state.has_series_clipboard = (series_clipboard_ != nullptr);
        // The adapter apps have no inspector and unregister its command.
        menu_state.has_inspector =
            !command_registry_ || command_registry_->find("panel.toggle_inspector");
        // The series items below act on the clicked series.  The selection
        // items (Copy / Cut / Delete, Spectrum) stay when the clicked series is
        // part of the selection (opening the menu selects it).
        AxesBase* series_owner =
            context_menu_series_ ? find_series_owner(figure, context_menu_series_) : nullptr;
        if (!series_owner)
            context_menu_series_ = nullptr;
        // Only a selection on this figure: the menu acts on the plot it opened on.
        if (selection_ctx_.type == ui::SelectionType::Series && selection_ctx_.figure == &figure
            && (!context_menu_series_ || selection_ctx_.is_selected(context_menu_series_)))
            menu_state.selected_series = selection_ctx_.selected_series.size();
        const auto offer_spectrum = [&](const Series* s, const Axes* axes)
        {
            menu_state.spectrum_views =
                dynamic_cast<const LineSeries*>(s) || dynamic_cast<const ScatterSeries*>(s);
            menu_state.spectrum_time_unit = static_cast<int>(spectrum_time_unit_);
            menu_state.spectrum_auto_unit = spectrum_time_unit_symbol(x_time_unit(axes));
        };
        if (menu_state.selected_series == 1)
        {
            const auto& entry = selection_ctx_.selected_series.front();
            offer_spectrum(entry.series, entry.axes);
        }
        // The clicked series' own spectrum, also when it is one of several selected.
        if (context_menu_series_)
            offer_spectrum(context_menu_series_, dynamic_cast<const Axes*>(series_owner));
        menu_state.spectrum_figure = spectrum_is_active_ && spectrum_is_active_();
        if (series_clipboard_ && series_clipboard_->has_data())
            menu_state.clipboard_series = series_clipboard_->count();
        if (ax_2d)
        {
            menu_state.x_log = axis_scale_is_log(ax_2d->xscale());
            menu_state.y_log = axis_scale_is_log(ax_2d->yscale());
        }
        if (ax_3d || (ax_2d && ax_2d->flat_view()))
        {
            menu_state.show_2d = true;
            if (ax_2d)
                menu_state.flat_plane = static_cast<int>(ax_2d->flat_view()->plane);
            const FlatPlane other      = menu_state.flat_plane == static_cast<int>(FlatPlane::XY)
                                             ? FlatPlane::XZ
                                             : FlatPlane::XY;
            menu_state.show_2d_blocked = show_in_2d_blocked(figure, ax_base, other);
        }
        if (ax_2d && !ax_2d->is_twin())
        {
            menu_state.show_3d_blocked = show_in_3d_blocked(figure, ax_2d);
            menu_state.show_3d         = menu_state.show_3d_blocked.empty()
                                 || dimension_ops::curves_to_raise(*ax_2d, {}).size() > 1;
        }
        menu_state.legend_visible  = figure.legend().visible;
        menu_state.legend_position = static_cast<int>(figure.legend().position);
        // On a series the subplot's items fold into one "Subplot 1" submenu.
        if (context_menu_series_)
            menu_state.subplot_submenu = axes_label;
        const auto items = build_axes_context_menu(menu_state, command_registry_);

        // Header: the series name over a menu opened on a series, else the axes.
        auto draw_caption = [&colors](const std::string& text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_secondary.r,
                                         colors.text_secondary.g,
                                         colors.text_secondary.b,
                                         0.7f));
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopStyleColor();
        };
        // The series of this subplot the series items can act on (its legend entries, twin
        // included): a menu opened beside a line, or on one of two close lines, picks the
        // series here instead of needing a pixel-exact right-click (QA S7-14).
        std::vector<Series*> pickable;
        {
            auto collect = [&pickable](AxesBase* a)
            {
                if (!a)
                    return;
                for (auto& sp : a->series_mut())
                    if (sp && sp->show_in_legend() && !sp->label().empty())
                        pickable.push_back(sp.get());
            };
            collect(ax_base);
            if (ax_2d)
                collect(ax_2d->twin());
        }
        auto fit_name = [](const std::string& text)
        {
            return fit_label_middle(text,
                                    300.0f * ui::overlay_scale(),
                                    LabelFont::Label,
                                    [](const std::string& t, LabelFont)
                                    { return ImGui::CalcTextSize(t.c_str()).x; })
                .text;
        };
        const float item_h = ImGui::GetTextLineHeight() + 10.0f * scale;
        // Lists `pickable`; choosing one keeps the menu open on that series.
        auto draw_series_picker = [&](const char* label)
        {
            if (!ui::begin_row_menu(label, item_h))
                return;
            for (size_t k = 0; k < pickable.size(); ++k)
            {
                Series*           s = pickable[k];
                const std::string name =
                    visual_order(fit_name(s->label())) + "##pick" + std::to_string(k);
                if (ImGui::Selectable(name.c_str(),
                                      s == context_menu_series_,
                                      ImGuiSelectableFlags_NoAutoClosePopups))
                {
                    // No CloseCurrentPopup(): in a submenu it closes the whole menu.
                    context_menu_series_ = s;
                    if (!selection_ctx_.is_selected(s))
                        lent_to_menu(s);
                    select_only_series(figure, s);
                }
            }
            ui::end_row_menu(item_h);
        };
        ImGui::PushFont(font_heading_);
        if (context_menu_series_)
        {
            const std::string name = visual_order(fit_name(context_menu_series_->label()));
            if (pickable.size() > 1)
                draw_series_picker(
                    ((name.empty() ? std::string("Series") : name) + "##series_ctx_pick").c_str());
            else
                draw_caption(name.empty() ? std::string("Series") : name);
        }
        else
        {
            draw_caption(axes_label);
            if (!pickable.empty())
            {
                ImGui::PopFont();
                draw_series_picker("Series##series_ctx_pick");
                ImGui::PushFont(font_heading_);
            }
        }
        ImGui::PopFont();
        if (context_menu_series_)   // the picker may have changed it
            series_owner = find_series_owner(figure, context_menu_series_);

        auto draw_separator = [&colors, scale]()
        {
            ImGui::Dummy(ImVec2(0, 2.0f * scale));
            ImGui::PushStyleColor(ImGuiCol_Separator,
                                  ImVec4(colors.border_subtle.r,
                                         colors.border_subtle.g,
                                         colors.border_subtle.b,
                                         0.3f));
            ImGui::Separator();
            ImGui::PopStyleColor();
            ImGui::Dummy(ImVec2(0, 2.0f * scale));
        };
        draw_separator();

        // The marked events that the click is in.
        if (ax_2d && !ax_2d->marked_ranges().empty())
        {
            const auto under = events::events_at(figure,
                                                 *ax_2d,
                                                 context_menu_press_x_,
                                                 InputHandler::EVENT_EDGE_PX * scale);
            for (size_t k = 0; k < under.size(); ++k)
            {
                const std::string label = std::format("Event: {}##event{}",
                                                      visual_order(fit_name(under[k].range().name)),
                                                      k);
                if (!ui::begin_row_menu(label.c_str(), item_h))
                    continue;
                const auto action = events_panel_.draw_event_items(figure,
                                                                   under[k],
                                                                   ax_2d,
                                                                   axis_link_mgr_,
                                                                   undo_manager_);
                ui::end_row_menu(item_h);
                if (action)
                    run_event_action(*action);
            }
            if (!under.empty())
                draw_separator();
        }

        // Width: widest label + shortcut column
        const float kShortcutGap = 32.0f * scale;
        const float kItemPadX    = 16.0f * scale;
        // A check mark goes to the right of the shortcuts, as ImGui::MenuItem() puts it in
        // the submenus.
        const float check_w = ImGui::GetTextLineHeight() * 1.2f;
        float       item_w  = 200.0f * scale;
        for (const auto& it : items)
        {
            float w = ImGui::CalcTextSize(it.label.c_str()).x + kItemPadX + check_w;
            if (!it.shortcut.empty())
                w += ImGui::CalcTextSize(it.shortcut.c_str()).x + kShortcutGap;
            item_w = std::max(item_w, w);
        }

        // Style for menu items
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderHovered,
            ImVec4(colors.accent_subtle.r, colors.accent_subtle.g, colors.accent_subtle.b, 0.5f));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderActive,
            ImVec4(colors.accent_muted.r, colors.accent_muted.g, colors.accent_muted.b, 0.7f));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));

        auto link_all_2d = [&](LinkAxis axis, const char* what)
        {
            // Same action as the Axes menu / axes.link_* commands: the other
            // subplots take this one's range at once.
            std::vector<Axes*> list;
            for (auto& other : figure.axes_mut())
                if (other)
                    list.push_back(other.get());
            const size_t n = link_axes_synced(*axis_link_mgr_, list, axis, ax_2d);
            if (toasts_ && n >= 2)
                toasts_->success(std::string(axis == LinkAxis::X   ? "X"
                                             : axis == LinkAxis::Y ? "Y"
                                                                   : "X and Y")
                                 + " axes linked (" + std::to_string(n) + " subplots)");
            SPECTRA_LOG_INFO(
                "axes_link",
                std::string("Linked ") + what + " of subplot " + std::to_string(axes_idx + 1));
        };

        // Selection actions share the checked, undoable paths of the
        // series.* commands (ui/commands/series_ops.hpp).
        auto remove_selected_series = [this](const char* verb)
        {
            auto live = series_ops::live_selection(series_ops_host_, selection_ctx_);
            selection_ctx_.clear();
            series_ops::remove_series(series_ops_host_, live, std::string(verb) + " series");
        };

        auto copy_selected_series = [this](bool cut)
        {
            std::vector<const Series*> list;
            for (const auto& ref : series_ops::live_selection(series_ops_host_, selection_ctx_))
                if (series_ops::can_snapshot(*ref.series))
                    list.push_back(ref.series);
            if (list.empty() || !series_clipboard_)
                return;
            if (cut)
                series_clipboard_->cut_multi(list);
            else
                series_clipboard_->copy_multi(list);
        };

        // Series under the right-click: Hide/Show, Rename, Remove.
        if (context_menu_series_)
        {
            auto series_item = [&](const char* label, const char* id, bool danger)
            {
                const ui::Color& tc = danger ? colors.error : colors.text_primary;
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(tc.r, tc.g, tc.b, 1.0f));
                const std::string full = std::string(label) + "##series_ctx_" + id;
                const bool        clicked =
                    ImGui::Selectable(full.c_str(), false, 0, ImVec2(item_w, item_h));
                ImGui::PopStyleColor();
                return clicked;
            };

            Series* const target = context_menu_series_;
            // The point that was clicked; not after the header picked another series.
            if (!context_menu_point_.empty() && context_menu_point_series_.get() == target
                && ui::begin_row_menu("Copy Point Data##series_ctx_point", item_h))
            {
                const auto copy = [](const std::string& text)
                {
                    ui::log_ui_action("axes_context_menu", "copy_point_data", "ok");
                    ImGui::SetClipboardText(text.c_str());
                };
                for (const PointField& f : context_menu_point_)
                {
                    const std::string label = std::format("Copy {}{}",
                                                          static_cast<char>(f.axis - 'x' + 'X'),
                                                          f.interpolated ? " (interp.)" : "");
                    if (ImGui::MenuItem(label.c_str(), f.text.c_str()))
                        copy(f.text);
                }
                if (context_menu_point_.size() > 1 && ImGui::MenuItem("Copy All"))
                    copy(point_text(context_menu_point_));
                ui::end_row_menu(item_h);
            }
            if (series_item(target->visible() ? "Hide" : "Show", "visible", false))
            {
                ui::log_ui_action("axes_context_menu", "series_visibility", "ok");
                // The label names the step: visible() flips inside the change.
                std::string label = target->visible() ? "Hide series" : "Show series";
                series_ops::change_visibility(series_ops_host_,
                                              series_owner,
                                              std::move(label),
                                              [&]() { target->visible(!target->visible()); });
            }
            // A file compared with others in this figure: all of its curves at once.
            std::string file;
            if (const auto curves = csv_curves_of_file(figure, *target, &file); curves.size() >= 2)
            {
                const bool        show = !target->visible();
                const std::string verb = show ? "Show " : "Hide ";
                const std::string name = fit_name(file);
                if (series_item((verb + visual_order(name) + " in all plots").c_str(),
                                "file_visible",
                                false))
                {
                    ui::log_ui_action("axes_context_menu", "file_visibility", "ok");
                    series_ops::set_visible(series_ops_host_, figure, curves, show, verb + file);
                }
            }
            if (series_item("Rename...", "rename", false))
            {
                ui::log_ui_action("axes_context_menu", "series_rename", "ok");
                std::snprintf(rename_buf_, sizeof(rename_buf_), "%s", target->label().c_str());
                rename_series_    = target;
                rename_requested_ = true;
            }
            // Solo, Duplicate, Move to / Copy to another plot (undoable).
            const series_ops::SeriesRef target_ref{
                series_ops::find_axes(series_ops_host_, series_owner),
                target};
            if (data_interaction_ && series_owner && series_item("Solo", "solo", false))
            {
                ui::log_ui_action("axes_context_menu", "series_solo", "ok");
                series_ops::change_visibility(
                    series_ops_host_,
                    series_owner,
                    "Solo series",
                    [&]() { data_interaction_->legend().solo().toggle(*series_owner, *target); });
            }
            if (target_ref.owner.axes && series_ops::can_snapshot(*target))
            {
                if (series_item("Duplicate", "duplicate", false))
                {
                    ui::log_ui_action("axes_context_menu", "series_duplicate", "ok");
                    series_ops::add_series(series_ops_host_,
                                           target_ref.owner,
                                           {SeriesClipboard::snapshot(*target)},
                                           "Duplicate series");
                }
                const auto targets = series_ops::transfer_targets(series_ops_host_, target_ref);
                // A 2D series can also go to a new figure or a new subplot.
                const bool is_2d       = dynamic_cast<Axes*>(series_owner) != nullptr;
                const bool can_new_fig = is_2d && static_cast<bool>(new_figure_fn_);
                bool       can_new_sub = is_2d;
                for (const auto& ab : figure.all_axes())
                    if (ab)
                        can_new_sub = false;   // add_subplot() refuses figures with 3D axes
                auto transfer_menu = [&](const char* label, bool copy)
                {
                    const bool any = !targets.empty() || can_new_fig || can_new_sub;
                    if (!ui::begin_row_menu(label, item_h, any))
                    {
                        if (!any && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("No other plot to %s", copy ? "copy to" : "move to");
                        return;
                    }
                    const char* verb = copy ? "Copy series" : "Move series";
                    if (can_new_fig && ImGui::MenuItem("New Figure"))
                    {
                        ui::log_ui_action(
                            "axes_context_menu",
                            copy ? "series_copy_new_figure" : "series_move_new_figure",
                            "ok");
                        if (!copy && selection_ctx_.type == ui::SelectionType::Series)
                            selection_ctx_.clear();
                        // The figure exists from the next frame on; the move is
                        // checked again then (the series may be gone by then).
                        new_figure_fn_(
                            [host = series_ops_host_, target_ref, copy, verb](FigureId id)
                            {
                                Figure* fig = host.figure ? host.figure(id) : nullptr;
                                if (!fig || fig->axes().empty() || !fig->axes()[0])
                                    return;
                                series_ops::transfer_series(host,
                                                            {target_ref},
                                                            {id, fig->axes_mut()[0].get()},
                                                            copy,
                                                            std::string(verb) + " to new figure");
                            });
                        if (!copy)
                            context_menu_series_ = nullptr;
                        ImGui::CloseCurrentPopup();
                    }
                    if (can_new_sub && ImGui::MenuItem("New Subplot Below"))
                    {
                        ui::log_ui_action(
                            "axes_context_menu",
                            copy ? "series_copy_new_subplot" : "series_move_new_subplot",
                            "ok");
                        if (!copy && selection_ctx_.type == ui::SelectionType::Series)
                            selection_ctx_.clear();
                        series_ops::transfer_to_new_subplot(series_ops_host_,
                                                            target_ref,
                                                            copy,
                                                            std::string(verb) + " to new subplot");
                        if (!copy)
                            context_menu_series_ = nullptr;
                        ImGui::CloseCurrentPopup();
                    }
                    if (!targets.empty() && (can_new_fig || can_new_sub))
                        ImGui::Separator();
                    for (size_t ti = 0; ti < targets.size(); ++ti)
                    {
                        const auto& t = targets[ti];
                        std::string name =
                            get_figure_title_ ? get_figure_title_(t.ref.figure) : std::string();
                        if (name.empty())
                            name = "Figure " + std::to_string(t.ref.figure);
                        if (t.axes_count > 1)
                            name += "  \xE2\x80\xBA  Subplot " + std::to_string(t.axes_index + 1);
                        name += "##xfer" + std::to_string(ti);
                        if (ImGui::MenuItem(name.c_str()))
                        {
                            ui::log_ui_action("axes_context_menu",
                                              copy ? "series_copy_to" : "series_move_to",
                                              "ok");
                            if (!copy && selection_ctx_.type == ui::SelectionType::Series)
                                selection_ctx_.clear();
                            series_ops::transfer_series(series_ops_host_,
                                                        {target_ref},
                                                        t.ref,
                                                        copy,
                                                        copy ? "Copy series" : "Move series");
                            if (!copy)
                                context_menu_series_ = nullptr;
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ui::end_row_menu(item_h);
                };
                transfer_menu("Move to", false);
                transfer_menu("Copy to", true);
            }
            // Left / right Y axis (MATLAB yyaxis, Excel secondary axis).
            if (y_axis_ops::can_move(series_ops_host_, target_ref))
            {
                const auto side = y_axis_ops::side_of(series_owner);
                if (series_item(y_axis_ops::toggle_label(side), "y_axis", false))
                {
                    ui::log_ui_action("axes_context_menu", "series_y_axis", "ok");
                    move_series_y_axis(target_ref, side == y_axis_ops::Side::Left);
                    context_menu_series_ = nullptr;
                    ImGui::CloseCurrentPopup();
                }
            }
            // Style of the clicked series, without a trip to the inspector.
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f));
            // (Each state has a color of its own.)
            if (theme_mgr_ && !dynamic_cast<const StateSeries*>(target)
                && ui::begin_row_menu("Color##series_ctx_color", item_h))
            {
                const ui::DataPalette palette =
                    theme_mgr_->displayed_data_palette(figure.style().palette);
                const float sw   = ImGui::GetTextLineHeight() + 4.0f;
                const int   cols = 5;
                for (size_t i = 0; i < palette.colors.size(); ++i)
                {
                    const ui::Color& pc = palette.colors[i];
                    if (i % cols != 0)
                        ImGui::SameLine(0.0f, 4.0f);
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::ColorButton(
                            "##slot",
                            ImVec4(pc.r, pc.g, pc.b, 1.0f),
                            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha,
                            ImVec2(sw, sw)))
                    {
                        ui::log_ui_action("axes_context_menu", "series_colour", "ok");
                        const auto before = ui::capture_series_style(*target);
                        // A palette slot keeps following the theme and palette.
                        target->set_auto_color_index(static_cast<int>(i));
                        ui::push_series_style_undo(undo_manager_,
                                                   figure,
                                                   *target,
                                                   before,
                                                   ui::capture_series_style(*target));
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
                if (ImGui::MenuItem("More..."))
                    show_series_in_inspector(figure, target);
                ui::end_row_menu(item_h);
            }
            if (auto* line = dynamic_cast<LineSeries*>(target))
            {
                if (ui::begin_row_menu("Width##series_ctx_width", item_h))
                {
                    static constexpr float WIDTHS[] = {0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f};
                    for (float w : WIDTHS)
                    {
                        char label[32];
                        std::snprintf(label, sizeof(label), "%g px", static_cast<double>(w));
                        if (ImGui::MenuItem(label, nullptr, line->width() == w))
                        {
                            ui::log_ui_action("axes_context_menu", "series_width", "ok");
                            const auto before = ui::capture_series_style(*target);
                            line->width(w);
                            ui::push_series_style_undo(undo_manager_,
                                                       figure,
                                                       *target,
                                                       before,
                                                       ui::capture_series_style(*target));
                        }
                    }
                    ui::end_row_menu(item_h);
                }
            }
            ImGui::PopStyleColor();
            if (menu_state.has_inspector && series_item("Style...", "style", false))
            {
                ui::log_ui_action("axes_context_menu", "series_style", "ok");
                show_series_in_inspector(figure, target);
            }
            if (takes_limits(*target) && series_item("Limits...", "limits", false))
            {
                ui::log_ui_action("axes_context_menu", "series_limits", "ok");
                open_limits(target);
            }
            if (takes_limits(*target) && series_item("Fit...", "fit", false))
            {
                ui::log_ui_action("axes_context_menu", "series_fit", "ok");
                open_fit(target);
            }
            if (can_shift_in_time(*target) && series_item("Shift in Time...", "shift", false))
            {
                ui::log_ui_action("axes_context_menu", "series_shift", "ok");
                open_time_shift(target);
            }
            // Plot as > Line / Scatter / Bar / Histogram (S2-38).
            draw_series_plot_as_menu(figure, series_owner, target, item_h);
            // The selection's Delete below already removes it.
            const bool offers_delete =
                menu_state.has_series_clipboard && menu_state.selected_series > 0;
            if (!offers_delete && series_item("Remove", "remove", true))
            {
                ui::log_ui_action("axes_context_menu", "series_remove", "ok");
                if (selection_ctx_.type == ui::SelectionType::Series)
                    selection_ctx_.clear();
                // Deferred like every other removal: on_frame callbacks may hold
                // the series.
                series_ops::remove_series(
                    series_ops_host_,
                    {{series_ops::find_axes(series_ops_host_, series_owner), target}},
                    "Remove series");
                context_menu_series_ = nullptr;
            }
            draw_separator();
        }

        auto draw_link_groups = [&]()
        {
            // Show which link groups this axes belongs to
            if (!ax_2d || !axis_link_mgr_)
                return;
            for (auto gid : axis_link_mgr_->groups_for(ax_2d))
            {
                const auto* grp = axis_link_mgr_->group(gid);
                if (!grp)
                    continue;
                std::string axis_str = (grp->axis == LinkAxis::X)   ? "X"
                                       : (grp->axis == LinkAxis::Y) ? "Y"
                                                                    : "XY";
                ImU32       grp_col  = IM_COL32(static_cast<uint8_t>(grp->color.r * 255),
                                         static_cast<uint8_t>(grp->color.g * 255),
                                         static_cast<uint8_t>(grp->color.b * 255),
                                         255);

                ImVec2      cursor = ImGui::GetCursorScreenPos();
                ImDrawList* dl     = ImGui::GetWindowDrawList();
                dl->AddCircleFilled(ImVec2(cursor.x + 8, cursor.y + 10), 5.0f, grp_col);
                ImGui::Dummy(ImVec2(20, 0));
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(colors.text_secondary.r,
                                             colors.text_secondary.g,
                                             colors.text_secondary.b,
                                             0.8f));
                ImGui::Text("%s (%s, %zu axes)",
                            grp->name.c_str(),
                            axis_str.c_str(),
                            grp->members.size());
                ImGui::PopStyleColor();
            }
        };

        // What a clicked item does (top level or in a submenu such as Link Axes / Export).
        auto run_item = [&](const AxesMenuItem& it)
        {
            switch (it.kind)
            {
                case AxesMenuItemKind::Command:
                    if (command_registry_)
                    {
                        // Scope "active axes" commands (e.g. autofit) to the
                        // axes that was right-clicked.
                        if (input_handler_)
                            input_handler_->set_active_axes_base(ax_base);
                        // The spectrum commands act on the selection: the clicked series.
                        if (context_menu_series_ && it.command_id.starts_with("data.show_spectr")
                            && !select_only_series(figure, context_menu_series_))
                            break;
                        command_registry_->execute(it.command_id);
                    }
                    break;
                case AxesMenuItemKind::AxesProperties:
                    if (axes_idx >= 0)
                    {
                        selection_ctx_.select_axes(&figure, ax_2d, axes_idx);
                        selection_ctx_.axes_base = ax_base;
                        active_section_          = Section::Axes;
                        open_inspector_panel();
                    }
                    break;
                case AxesMenuItemKind::LinkX:
                    if (ax_2d)
                        link_all_2d(LinkAxis::X, "X-axis");
                    break;
                case AxesMenuItemKind::LinkY:
                    if (ax_2d)
                        link_all_2d(LinkAxis::Y, "Y-axis");
                    break;
                case AxesMenuItemKind::LinkBoth:
                    if (ax_2d)
                        link_all_2d(LinkAxis::Both, "both axes");
                    break;
                case AxesMenuItemKind::Link3D:
                    if (ax_3d)
                    {
                        for (auto& ab : figure.all_axes_mut())
                        {
                            if (auto* other_3d = dynamic_cast<Axes3D*>(ab.get()))
                            {
                                if (other_3d != ax_3d)
                                    axis_link_mgr_->link_3d(ax_3d, other_3d);
                            }
                        }
                        SPECTRA_LOG_INFO(
                            "axes_link",
                            "Linked 3D axes of subplot " + std::to_string(axes_idx + 1));
                    }
                    break;
                case AxesMenuItemKind::UnlinkThis:
                    if (ax_2d)
                    {
                        axis_link_mgr_->unlink(ax_2d);
                        unshare_subplot(figure, *ax_2d);
                    }
                    if (ax_3d)
                        axis_link_mgr_->remove_from_all_3d(ax_3d);
                    SPECTRA_LOG_INFO("axes_link",
                                     "Unlinked subplot " + std::to_string(axes_idx + 1));
                    break;
                case AxesMenuItemKind::UnlinkAll:
                    // As the Axes menu.
                    if (command_registry_)
                        command_registry_->execute("axes.unlink_all");
                    break;
                case AxesMenuItemKind::CopySeries:
                    copy_selected_series(false);
                    break;
                case AxesMenuItemKind::CutSeries:
                    // Snapshot clipboard data from live series first
                    copy_selected_series(true);
                    remove_selected_series("Cut");
                    break;
                case AxesMenuItemKind::DeleteSeries:
                    remove_selected_series("Delete");
                    break;
                case AxesMenuItemKind::PasteSeries:
                    series_ops::add_series(series_ops_host_,
                                           series_ops::find_axes(series_ops_host_, ax_base),
                                           series_clipboard_->peek_all(),
                                           "Paste series");
                    break;
                case AxesMenuItemKind::Separator:
                case AxesMenuItemKind::LinkGroupsInfo:
                case AxesMenuItemKind::Submenu:
                case AxesMenuItemKind::XScale:
                case AxesMenuItemKind::YScale:
                case AxesMenuItemKind::LegendVisible:
                case AxesMenuItemKind::LegendPosition:
                case AxesMenuItemKind::SpectrumTimeUnit:
                    break;   // submenu choices run through apply_axes_menu_choice()
            }
        };

        // The rows of a submenu; a row with children (a series menu's "Subplot 1" >
        // "Y Scale") opens a nested submenu.
        auto draw_submenu_items = [&](auto& self, const std::vector<AxesMenuItem>& children) -> void
        {
            for (const auto& child : children)
            {
                if (child.kind == AxesMenuItemKind::Separator)
                {
                    ImGui::Separator();
                    continue;
                }
                if (child.kind == AxesMenuItemKind::LinkGroupsInfo)
                {
                    draw_link_groups();
                    continue;
                }
                if (child.kind == AxesMenuItemKind::Submenu)
                {
                    if (ImGui::BeginMenu(child.label.c_str()))
                    {
                        self(self, child.children);
                        ImGui::EndMenu();
                    }
                    continue;
                }
                const bool choice = child.kind == AxesMenuItemKind::XScale
                                    || child.kind == AxesMenuItemKind::YScale
                                    || child.kind == AxesMenuItemKind::LegendVisible
                                    || child.kind == AxesMenuItemKind::LegendPosition
                                    || child.kind == AxesMenuItemKind::SpectrumTimeUnit;
                if (child.danger)
                    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(colors.error));
                const bool picked =
                    ImGui::MenuItem(child.label.c_str(),
                                    child.shortcut.empty() ? nullptr : child.shortcut.c_str(),
                                    child.checked,
                                    child.blocked.empty());
                if (!child.blocked.empty()
                    && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", child.blocked.c_str());
                if (child.danger)
                    ImGui::PopStyleColor();
                if (!picked)
                    continue;
                ui::log_ui_action("axes_context_menu", child.label.c_str(), "ok");
                if (choice)
                    apply_axes_menu_choice(figure, ax_2d, child);
                else
                    run_item(child);
            }
        };

        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& it = items[i];
            if (it.kind == AxesMenuItemKind::Separator)
            {
                draw_separator();
                continue;
            }

            if (it.kind == AxesMenuItemKind::LinkGroupsInfo)
            {
                draw_link_groups();
                continue;
            }

            if (it.kind == AxesMenuItemKind::Submenu)
            {
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(colors.text_primary.r,
                                             colors.text_primary.g,
                                             colors.text_primary.b,
                                             1.0f));
                const std::string menu_id = it.label + "##axes_ctx_" + std::to_string(i);
                if (ui::begin_row_menu(menu_id.c_str(), item_h))
                {
                    draw_submenu_items(draw_submenu_items, it.children);
                    ui::end_row_menu(item_h);
                }
                ImGui::PopStyleColor();
                continue;
            }

            const ui::Color& tc = it.danger ? colors.error : colors.text_primary;
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(tc.r, tc.g, tc.b, 1.0f));
            const std::string id = it.label + "##axes_ctx_" + std::to_string(i);
            const bool        clicked =
                ImGui::Selectable(id.c_str(),
                                  false,
                                  it.blocked.empty() ? 0 : ImGuiSelectableFlags_Disabled,
                                  ImVec2(item_w, item_h));
            ImGui::PopStyleColor();
            if (!it.blocked.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", it.blocked.c_str());

            const ImVec2 rmin = ImGui::GetItemRectMin();
            const ImVec2 rmax = ImGui::GetItemRectMax();
            if (it.checked)
            {
                const float mark = ImGui::GetTextLineHeight() * 0.866f;
                ImGui::RenderCheckMark(ImGui::GetWindowDrawList(),
                                       ImVec2(rmax.x - check_w + (check_w - mark) * 0.5f,
                                              rmin.y + (rmax.y - rmin.y - mark) * 0.5f),
                                       ImGui::GetColorU32(ui::to_imvec4(colors.text_primary)),
                                       mark);
            }
            if (!it.shortcut.empty())
            {
                ImVec2 ts = ImGui::CalcTextSize(it.shortcut.c_str());
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(rmax.x - ts.x - kItemPadX * 0.5f - check_w,
                           rmin.y + (rmax.y - rmin.y - ts.y) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_tertiary.r,
                                                          colors.text_tertiary.g,
                                                          colors.text_tertiary.b,
                                                          1.0f)),
                    it.shortcut.c_str());
            }

            if (!clicked)
                continue;

            ui::log_ui_action("axes_context_menu", it.label.c_str(), "ok");
            run_item(it);
        }

        ImGui::PopStyleVar();      // SelectableTextAlign
        ImGui::PopStyleColor(3);   // Header, HeaderHovered, HeaderActive

        // A chosen item closes the menu here; it may need the selection, so that stays.
        if (!menu_open())
            context_menu_selected_ = nullptr;

        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(2);   // PopupBg, Border
    ImGui::PopStyleVar(4);     // WindowPadding, PopupRounding, PopupBorderSize, ItemSpacing
}

// A choice of the axes menu's "Y Scale", "X Scale", "Legend" and "Spectrum
// Time Unit" submenus.
void ImGuiIntegration::apply_axes_menu_choice(Figure& figure, Axes* ax_2d, const AxesMenuItem& item)
{
    switch (item.kind)
    {
        case AxesMenuItemKind::XScale:
        case AxesMenuItemKind::YScale:
        {
            if (!ax_2d)
                return;
            const bool            x_axis = item.kind == AxesMenuItemKind::XScale;
            const AxisScaleResult res =
                set_axis_scale(undo_manager_,
                               &figure,
                               *ax_2d,
                               x_axis,
                               item.value == 1 ? ScaleType::Log10 : ScaleType::Linear);
            if (toasts_ && res.non_positive > 0)
                toasts_->warning(non_positive_message(res.non_positive, x_axis),
                                 "A log axis only shows values above zero");
            break;
        }
        case AxesMenuItemKind::LegendVisible:
        case AxesMenuItemKind::LegendPosition:
        {
            const auto before = ui::capture_figure_props(figure);
            if (item.kind == AxesMenuItemKind::LegendVisible)
            {
                figure.legend().visible = !figure.legend().visible;
            }
            else
            {
                figure.legend().position = static_cast<LegendPosition>(item.value);
                figure.legend().visible  = true;
            }
            ui::push_figure_props_undo(undo_manager_,
                                       figure,
                                       before,
                                       ui::capture_figure_props(figure));
            break;
        }
        case AxesMenuItemKind::SpectrumTimeUnit:
            spectrum_time_unit_ = static_cast<SpectrumTimeUnit>(item.value);
            break;
        default:
            break;
    }
}

// Show the inspector panel (no-op when it is already visible).
void ImGuiIntegration::open_inspector_panel()
{
    const bool inspector_visible = app_shell_ ? app_shell_->panel_visible("core.inspector")
                                              : layout_manager_->is_inspector_visible();
    if (inspector_visible)
        return;
    if (command_registry_ && command_registry_->find("panel.toggle_inspector"))
    {
        command_registry_->execute("panel.toggle_inspector");
    }
    else
    {
        layout_manager_->set_inspector_visible(true);
        panel_open_ = true;
    }
}

// Select @p series and show its properties in the inspector's Series tab.
void ImGuiIntegration::show_series_in_inspector(Figure& figure, Series* series)
{
    if (!select_only_series(figure, series))
        return;
    active_section_ = Section::Series;
    open_inspector_panel();
}

std::vector<PaletteField> ImGuiIntegration::inspector_palette_fields(Figure& figure) const
{
    return ui::list_inspector_fields(
        figure,
        selection_ctx_,
        input_handler_ ? input_handler_->last_pressed_axes() : nullptr);
}

void ImGuiIntegration::show_inspector_field(Figure& figure, const PaletteField& field)
{
    switch (static_cast<ui::InspectorTab>(field.tab))
    {
        case ui::InspectorTab::Figure:
            active_section_ = Section::Figure;
            break;
        case ui::InspectorTab::Axes:
            for (const ui::AxesSlot& slot : ui::figure_axes_slots(figure))
                if (slot.index == field.axes_index)
                {
                    ui::select_axes_slot(selection_ctx_, figure, slot);
                    break;
                }
            active_section_ = Section::Axes;
            break;
        case ui::InspectorTab::Series:
        {
            // Of several selected series, the one that is shown stays it.
            const Series* shown = selection_ctx_.type == ui::SelectionType::Series
                                      ? selection_ctx_.series.get()
                                      : nullptr;
            Figure*       fig   = &figure;
            if (!shown || selection_ctx_.figure != fig || shown->instance_id() != field.series_id)
                select_only_series(
                    figure,
                    ui::find_live_series([fig]() { return std::vector<Figure*>{fig}; },
                                         field.series_id,
                                         nullptr));
            active_section_ = Section::Series;
            break;
        }
    }
    open_inspector_panel();
    ui::request_field_focus({ui::FieldPanel::Inspector, field.section, field.label});
}

bool ImGuiIntegration::select_only_series(Figure& figure, Series* series)
{
    if (!series)
        return false;
    auto try_select = [&](AxesBase* axes_ptr, int ax_idx) -> bool
    {
        if (!axes_ptr)
            return false;
        int s_idx = 0;
        for (auto& sp : axes_ptr->series())
        {
            if (sp.get() == series)
            {
                selection_ctx_.select_series(&figure,
                                             dynamic_cast<Axes*>(axes_ptr),
                                             ax_idx,
                                             sp.get(),
                                             s_idx);
                selection_ctx_.axes_base = axes_ptr;
                if (!selection_ctx_.selected_series.empty())
                    selection_ctx_.selected_series[0].axes_base = axes_ptr;
                return true;
            }
            ++s_idx;
        }
        return false;
    };
    bool found = false;
    for (size_t i = 0; !found && i < figure.axes().size(); ++i)
        if (const auto& ax = figure.axes()[i])
            found = try_select(ax.get(), static_cast<int>(i))
                    || try_select(ax->twin(), static_cast<int>(i));
    for (size_t i = 0; !found && i < figure.all_axes().size(); ++i)
        found = try_select(figure.all_axes()[i].get(), static_cast<int>(i));
    return found;
}

// ─── Axis Link Indicators (colored chain icon on linked axes) ────────────────

void ImGuiIntegration::draw_axis_link_indicators(Figure& figure)
{
    if (!axis_link_mgr_ || axis_link_mgr_->group_count() == 0)
        return;

    ImDrawList* dl   = ui::canvas_overlay_draw_list();
    const Rect  area = ui::figure_area(&figure);
    dl->PushClipRect(ImVec2(area.x, area.y), ImVec2(area.x + area.w, area.y + area.h));

    for (auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr)
            continue;
        Axes* ax = axes_ptr.get();
        if (!axis_link_mgr_->is_linked(ax))
            continue;

        const auto& vp        = ax->viewport();
        auto        group_ids = axis_link_mgr_->groups_for(ax);
        if (group_ids.empty())
            continue;

        // Draw one indicator per group in the top-right corner of the axes
        float icon_x = vp.x + vp.w - 8.0f;
        float icon_y = vp.y + 8.0f;

        for (size_t gi = 0; gi < group_ids.size(); ++gi)
        {
            const auto* grp = axis_link_mgr_->group(group_ids[gi]);
            if (!grp)
                continue;

            ImU32 col    = IM_COL32(static_cast<uint8_t>(grp->color.r * 255),
                                 static_cast<uint8_t>(grp->color.g * 255),
                                 static_cast<uint8_t>(grp->color.b * 255),
                                 200);
            ImU32 bg_col = IM_COL32(0, 0, 0, 100);

            float cx = icon_x - gi * 22.0f;
            float cy = icon_y;

            // Background pill
            dl->AddRectFilled(ImVec2(cx - 10, cy - 8), ImVec2(cx + 10, cy + 8), bg_col, 6.0f);

            // Chain link icon (two interlocking circles)
            dl->AddCircle(ImVec2(cx - 2.5f, cy), 4.5f, col, 0, 1.8f);
            dl->AddCircle(ImVec2(cx + 2.5f, cy), 4.5f, col, 0, 1.8f);

            // Axis label below
            std::string axis_str = (grp->axis == LinkAxis::X)   ? "X"
                                   : (grp->axis == LinkAxis::Y) ? "Y"
                                                                : "XY";
            ImVec2      sz       = ImGui::CalcTextSize(axis_str.c_str());
            dl->AddText(ImVec2(cx - sz.x * 0.5f, cy + 10), col, axis_str.c_str());
        }
    }
    dl->PopClipRect();
}

// ── Tearoff preview card rendering (for borderless preview window) ───────────

void ImGuiIntegration::draw_series_rename_popup(Figure& figure)
{
    constexpr const char* kPopup = "Rename Series##series_rename";
    if (rename_requested_)
    {
        rename_requested_ = false;
        ImGui::OpenPopup(kPopup);
    }
    bool closed = false;
    if (!ui::begin_modal_dialog(kPopup, closed))
    {
        rename_series_ = nullptr;
        return;
    }

    // The series may have been removed while the popup was open.  Resolve it
    // once into a local (every use of a LivePtr takes the lock).
    Series*   s     = rename_series_;
    AxesBase* owner = s ? find_series_owner(figure, s) : nullptr;
    if (!s || !owner)
    {
        rename_series_ = nullptr;
        ImGui::CloseCurrentPopup();
        ui::end_modal_dialog();
        return;
    }

    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool entered = ImGui::InputText("Name",
                                          rename_buf_,
                                          sizeof(rename_buf_),
                                          ImGuiInputTextFlags_EnterReturnsTrue);

    using ui::widgets::DialogButton;
    const DialogButton hit   = ui::widgets::dialog_buttons("OK");
    const bool         apply = hit == DialogButton::Main || entered;
    if (apply || hit == DialogButton::Cancel)
    {
        // An empty name would leave the series out of the legend: keep the old one.
        if (apply && rename_buf_[0] != '\0')
        {
            // One undo step of the figure that owns the series; without one
            // (or an undo manager) the plain label write, as before.
            const std::string new_label(rename_buf_);
            const auto        ref = series_ops::find_axes(series_ops_host_, owner);
            Figure*           fig = nullptr;
            if (ref.axes && series_ops_host_.figure)
                fig = series_ops_host_.figure(ref.figure);
            if (fig)
                edit(undo_manager_,
                     *fig,
                     "Rename series",
                     [s, new_label]() { s->label(new_label); });
            else
                s->label(new_label);
        }
        rename_series_ = nullptr;
        ImGui::CloseCurrentPopup();
    }
    ui::end_modal_dialog();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
