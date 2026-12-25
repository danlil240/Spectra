// ExpressionEditor — implementation.
//
// See expression_editor.hpp for design notes.

#include "expression_editor.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>
    #include "toolbar_wrap.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

ExpressionEditor::ExpressionEditor()
{
    std::memset(expr_buf_raw_, 0, sizeof(expr_buf_raw_));
    std::memset(label_buf_raw_, 0, sizeof(label_buf_raw_));
    std::memset(new_var_buf_, 0, sizeof(new_var_buf_));
    std::memset(new_topic_buf_, 0, sizeof(new_topic_buf_));
    std::memset(new_field_buf_, 0, sizeof(new_field_buf_));
    std::memset(new_type_buf_, 0, sizeof(new_type_buf_));
    std::memset(preset_name_buf_, 0, sizeof(preset_name_buf_));
}

// ---------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------

void ExpressionEditor::set_pending_expression(const std::string& expr)
{
    size_t copy_len = std::min(expr.size(), EXPR_BUF_SIZE - 1);
    std::memset(expr_buf_raw_, 0, sizeof(expr_buf_raw_));
    std::memcpy(expr_buf_raw_, expr.c_str(), copy_len);
    expr_buf_ = expr_buf_raw_;
    validate();
}

void ExpressionEditor::set_presets(const std::vector<ExpressionPreset>& presets)
{
    std::string json = "[";
    for (size_t i = 0; i < presets.size(); ++i)
    {
        if (i)
            json += ',';
        json += presets[i].serialize();
    }
    json += "]";
    engine_.deserialize_presets(json);
}

bool ExpressionEditor::validate()
{
    const CompileResult r = engine_.compile(expr_buf_);
    last_ok_              = r.ok;
    last_error_           = r.ok ? std::string() : r.error;
    last_error_col_       = r.ok ? -1 : r.error_col;
    return r.ok;
}

bool ExpressionEditor::apply()
{
    expr_buf_  = expr_buf_raw_;
    label_buf_ = label_buf_raw_;
    if (!validate())
        return false;

    if (!on_apply_cb_)
    {
        last_ok_        = false;
        last_error_     = "There is no plot to add the series to.";
        last_error_col_ = -1;
        return false;
    }

    ApplyRequest request;
    request.expression  = expr_buf_;
    request.label       = label_buf_;
    request.target_slot = target_;

    const std::string error = on_apply_cb_(request);
    if (!error.empty())
    {
        last_ok_        = false;
        last_error_     = error;
        last_error_col_ = -1;
        return false;
    }
    last_applied_ = expr_buf_;
    return true;
}

// ---------------------------------------------------------------------------
// draw() — full panel
// ---------------------------------------------------------------------------

bool ExpressionEditor::draw()
{
#ifndef SPECTRA_USE_IMGUI
    return false;
#else
    bool applied = false;

    ImGui::PushID("ExprEditor");

    // Section: Expression input.
    ImGui::SeparatorText("Expression");
    applied = draw_expression_input();
    draw_error_banner();

    draw_target_row();

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##series_name",
                                 "Series name (optional)",
                                 label_buf_raw_,
                                 LABEL_BUF_SIZE))
        label_buf_ = label_buf_raw_;

    // Apply button.
    const bool can_apply = expr_buf_raw_[0] != '\0';
    if (!can_apply)
        ImGui::BeginDisabled();
    if (ImGui::Button("Apply##expr"))
        applied = apply() || applied;
    if (!can_apply)
        ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::TextDisabled("(Ctrl+Enter to apply)");

    if (!last_applied_.empty() && last_ok_)
    {
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().success),
                           "Added: %s",
                           last_applied_.c_str());
    }

    // Section: Variable bindings.
    ImGui::Spacing();
    ImGui::SeparatorText("Variables");
    draw_variable_table();
    draw_variable_add_row();

    // Section: Presets.
    ImGui::Spacing();
    ImGui::SeparatorText("Presets");
    draw_preset_section();

    // Help tooltip button.
    ImGui::Spacing();
    if (ImGui::SmallButton("Syntax Help"))
        ImGui::OpenPopup("##expr_help");
    draw_help_tooltip();

    ImGui::PopID();
    return applied;
#endif
}

// ---------------------------------------------------------------------------
// draw_inline() — compact form (expression + error only)
// ---------------------------------------------------------------------------

bool ExpressionEditor::draw_inline()
{
#ifndef SPECTRA_USE_IMGUI
    return false;
#else
    ImGui::PushID("ExprEditorInline");

    bool applied = draw_expression_input();
    draw_error_banner();

    ImGui::SameLine();
    if (ImGui::SmallButton("Apply"))
        applied = apply() || applied;

    ImGui::PopID();
    return applied;
#endif
}

// ---------------------------------------------------------------------------
// Private drawing helpers
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI

void ExpressionEditor::draw_target_row()
{
    std::string preview;
    if (target_ == TARGET_NEW_PLOT)
        preview = "New plot";
    else if (target_ == TARGET_ACTIVE)
        preview = active_slot_ >= 1 ? std::format("Selected plot (plot {})", active_slot_)
                                    : std::string("New plot (none selected)");
    else
        preview = std::format("Plot {}", target_);

    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::BeginCombo("Add to##target", preview.c_str()))
    {
        if (ImGui::Selectable("Selected plot", target_ == TARGET_ACTIVE))
            target_ = TARGET_ACTIVE;
        if (ImGui::Selectable("New plot", target_ == TARGET_NEW_PLOT))
            target_ = TARGET_NEW_PLOT;
        for (int slot = 1; slot <= plot_count_; ++slot)
        {
            if (ImGui::Selectable(std::format("Plot {}", slot).c_str(), target_ == slot))
                target_ = slot;
        }
        ImGui::EndCombo();
    }
}

bool ExpressionEditor::find_field_word()
{
    const std::string_view text(expr_buf_raw_);
    // '/' belongs to topic names.
    const auto ends_word = [](char c) { return std::strchr(" \t\n+-*()^,", c) != nullptr; };

    const size_t caret = std::min(static_cast<size_t>(std::max(caret_, 0)), text.size());
    size_t       begin = caret;
    while (begin > 0 && text[begin - 1] != '$' && !ends_word(text[begin - 1]))
        --begin;
    if (begin == 0 || text[begin - 1] != '$')
        return false;

    size_t end = caret;
    while (end < text.size() && text[end] != '$' && !ends_word(text[end]))
        ++end;
    word_begin_          = static_cast<int>(begin) - 1;
    word_end_            = static_cast<int>(end);
    autocomplete_prefix_ = std::string(text.substr(begin, caret - begin));
    return true;
}

std::vector<int> ExpressionEditor::matching_fields() const
{
    // Case-insensitive; a long graph shows the first matches.
    auto to_lower = [](std::string s)
    {
        std::transform(s.begin(),
                       s.end(),
                       s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string prefix_lower = to_lower(autocomplete_prefix_);

    constexpr size_t kMaxShown = 200;
    std::vector<int> matches;
    for (int i = 0; i < static_cast<int>(field_entries_.size()); ++i)
    {
        const auto& e = field_entries_[static_cast<size_t>(i)];
        if (prefix_lower.empty() || to_lower(e.display).find(prefix_lower) != std::string::npos)
        {
            matches.push_back(i);
            if (matches.size() >= kMaxShown)
                break;
        }
    }
    return matches;
}

bool ExpressionEditor::draw_expression_input()
{
    ImGui::SetNextItemWidth(-1.0f);

    // Ctrl+Enter applies; a plain Enter is a newline.
    const bool ctrl_enter =
        ImGui::IsKeyDown(ImGuiMod_Ctrl) && ImGui::IsKeyPressed(ImGuiKey_Enter, false);

    // A field clicked in the list: the text field takes it when it has the focus again.
    if (!accepted_field_.empty())
        ImGui::SetKeyboardFocusHere();

    // While the list of fields is open these keys belong to it, not to the text field.
    const ImGuiID      list_id    = ImGui::GetID("##field_ac");
    constexpr ImGuiKey TAKE_KEY[] = {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Tab};
    bool               moved      = false;
    if (autocomplete_open_)
    {
        const std::vector<int> matches = matching_fields();
        const int              last    = static_cast<int>(matches.size()) - 1;
        if (ctrl_enter || ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, list_id))
        {
            autocomplete_open_ = false;
        }
        else if (last >= 0)
        {
            const int before = autocomplete_selected_;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
                ++autocomplete_selected_;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
                --autocomplete_selected_;
            autocomplete_selected_ = std::clamp(autocomplete_selected_, 0, last);
            moved                  = autocomplete_selected_ != before;
            for (const ImGuiKey key : TAKE_KEY)
            {
                if (ImGui::IsKeyPressed(key, ImGuiInputFlags_None, list_id))
                {
                    const int field = matches[static_cast<size_t>(autocomplete_selected_)];
                    accepted_field_ = field_entries_[static_cast<size_t>(field)].display;
                }
            }
        }
    }

    // An active text field keeps its own copy of the text, so only its callback can change it.
    const auto callback = [](ImGuiInputTextCallbackData* data) -> int
    {
        auto* self = static_cast<ExpressionEditor*>(data->UserData);
        if (!self->accepted_field_.empty())
        {
            // Only the word at the caret changes; the text behind it stays.
            const int begin = std::clamp(self->word_begin_, 0, data->BufTextLen);
            const int end   = std::clamp(self->word_end_, begin, data->BufTextLen);
            const int size  = static_cast<int>(self->accepted_field_.size());
            if (data->BufTextLen - (end - begin) + size < data->BufSize)
            {
                data->DeleteChars(begin, end - begin);
                data->InsertChars(begin, self->accepted_field_.c_str());
                data->CursorPos = begin + size;
            }
            data->SelectionStart = data->SelectionEnd = data->CursorPos;
            self->accepted_field_.clear();
        }
        else if (self->autocomplete_open_
                 && (ImGui::IsKeyPressed(ImGuiKey_DownArrow)
                     || ImGui::IsKeyPressed(ImGuiKey_UpArrow)))
        {
            // The arrow moved the mark in the list, not the caret.
            data->CursorPos      = std::min(self->caret_, data->BufTextLen);
            data->SelectionStart = data->SelectionEnd = data->CursorPos;
        }
        self->caret_ = data->CursorPos;
        return 0;
    };
    const bool accepting = !accepted_field_.empty();
    const bool edited    = ImGui::InputTextMultiline("##expr_input",
                                                  expr_buf_raw_,
                                                  EXPR_BUF_SIZE,
                                                  ImVec2(-1.0f, 60.0f),
                                                  ImGuiInputTextFlags_CallbackAlways,
                                                  callback,
                                                  this);
    // Ctrl+Enter ends the edit in the same frame, so the box is no longer active.
    const bool input_active = ImGui::IsItemActive() || ImGui::IsItemDeactivated();

    if (edited)
    {
        expr_buf_ = expr_buf_raw_;
        validate();
    }

    // ---- Field autocomplete popup ----
    // Typing in a '$' word opens a list of the fields that match it, until the caret leaves it.
    if (accepting && accepted_field_.empty())
    {
        autocomplete_open_ = false;
    }
    else if (edited)
    {
        autocomplete_open_     = !field_entries_.empty() && find_field_word();
        autocomplete_selected_ = 0;
        moved                  = true;
    }
    else if (autocomplete_open_)
    {
        const int begin    = word_begin_;
        autocomplete_open_ = find_field_word() && word_begin_ == begin;
    }

    if (autocomplete_open_)
    {
        if (edited && !ImGui::IsPopupOpen(list_id, ImGuiPopupFlags_None))
            ImGui::OpenPopup(list_id);
        draw_field_list(list_id, moved);
    }
    else if (ImGui::IsPopupOpen(list_id, ImGuiPopupFlags_None))
    {
        ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->BeginPopupStack.Size, false);
    }

    if (autocomplete_open_)
    {
        ImGui::SetKeyOwner(ImGuiKey_Escape, list_id);
        if (!matching_fields().empty())
        {
            for (const ImGuiKey key : TAKE_KEY)
                ImGui::SetKeyOwner(key, list_id);
        }
    }

    if (ctrl_enter && input_active)
        return apply();
    return false;
}

void ExpressionEditor::draw_field_list(unsigned int popup_id, bool scroll_to_selected)
{
    constexpr float MAX_HEIGHT = 280.0f;

    const std::vector<int> matches = matching_fields();

    // At the '$' of the word: below it, or above it when it does not fit there.
    if (ImGui::IsItemActive())
    {
        const ImGuiPlatformImeData& caret = ImGui::GetCurrentContext()->PlatformImeData;
        const ImGuiViewport*        view  = ImGui::GetWindowViewport();

        const float gap    = ImGui::GetStyle().FramePadding.y;
        const float top    = caret.InputPos.y - gap;
        const float bottom = caret.InputPos.y + caret.InputLineHeight + gap;
        const float rows   = static_cast<float>(std::max<size_t>(matches.size(), 1));
        const float height = std::min(
            rows * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y * 2.0f,
            MAX_HEIGHT);
        const float room = view->WorkPos.y + view->WorkSize.y - bottom;
        list_above_      = room < height && top - view->WorkPos.y > room;
        list_x_ = caret.InputPos.x - ImGui::CalcTextSize(("$" + autocomplete_prefix_).c_str()).x;
        list_y_ = list_above_ ? top : bottom;
    }
    ImGui::SetNextWindowPos(ImVec2(list_x_, list_y_),
                            ImGuiCond_Always,
                            ImVec2(0.0f, list_above_ ? 1.0f : 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(300, 0), ImVec2(480, MAX_HEIGHT));
    if (!ImGui::BeginPopupEx(popup_id,
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
                                 | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar
                                 | ImGuiWindowFlags_NoSavedSettings))
    {
        autocomplete_open_ = false;
        return;
    }

    if (matches.empty())
        ImGui::TextDisabled("No matching fields");
    for (int mi = 0; mi < static_cast<int>(matches.size()); ++mi)
    {
        const auto& e   = field_entries_[static_cast<size_t>(matches[static_cast<size_t>(mi)])];
        const bool  sel = (mi == autocomplete_selected_);
        if (ImGui::Selectable(e.display.c_str(), sel))
        {
            accepted_field_    = e.display;
            autocomplete_open_ = false;
        }
        if (sel && scroll_to_selected)
            ImGui::SetScrollHereY();
    }
    ImGui::EndPopup();
}

void ExpressionEditor::draw_error_banner()
{
    if (last_ok_ || last_error_.empty())
        return;

    ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
    if (last_error_col_ >= 0)
        ImGui::TextWrapped("[col %d] %s", last_error_col_, last_error_.c_str());
    else
        ImGui::TextWrapped("%s", last_error_.c_str());
    ImGui::PopStyleColor();
}

void ExpressionEditor::draw_variable_table()
{
    const auto& vars = engine_.variables();
    if (vars.empty())
    {
        ImGui::TextDisabled("No variables in expression.");
        return;
    }

    if (ImGui::BeginTable(
            "##var_table",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Variable", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("Topic", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Bound", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < vars.size(); ++i)
        {
            const auto& v     = vars[i];
            const auto  bound = resolver_ ? resolver_(v) : std::nullopt;

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            // The first variable drives the series: one point per message of it.
            if (i == 0)
                ImGui::Text("%s  (drives)", v.c_str());
            else
                ImGui::TextUnformatted(v.c_str());

            ImGui::TableSetColumnIndex(1);
            if (bound)
                ImGui::TextUnformatted(bound->topic.c_str());
            else
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning), "unbound");

            ImGui::TableSetColumnIndex(2);
            if (bound)
                ImGui::TextUnformatted(bound->field_path.c_str());
            else
                ImGui::TextDisabled("-");

            ImGui::TableSetColumnIndex(3);
            if (bound)
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().success), "Yes");
            else
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error), "No");
        }

        ImGui::EndTable();
    }
}

void ExpressionEditor::draw_variable_add_row()
{
    ImGui::PushID("##var_add");
    ImGui::Text("Add binding (a short name for a field, e.g. $ax):");

    const ImGuiStyle& style = ImGui::GetStyle();
    const float       add_w = ImGui::CalcTextSize("Add").x + style.FramePadding.x * 2.0f;
    const float       col_w =
        std::max(40.0f,
                 (ImGui::GetContentRegionAvail().x - add_w - style.ItemSpacing.x * 4.0f) * 0.25f);

    ImGui::SetNextItemWidth(col_w);
    ImGui::InputTextWithHint("##v", "$name", new_var_buf_, FIELD_BUF_SIZE);
    ImGui::SameLine();

    ImGui::SetNextItemWidth(col_w);
    ImGui::InputTextWithHint("##t", "/topic", new_topic_buf_, FIELD_BUF_SIZE);
    ImGui::SameLine();

    ImGui::SetNextItemWidth(col_w);
    ImGui::InputTextWithHint("##f", "field", new_field_buf_, FIELD_BUF_SIZE);
    ImGui::SameLine();

    ImGui::SetNextItemWidth(col_w);
    ImGui::InputTextWithHint("##ty", "type (optional)", new_type_buf_, FIELD_BUF_SIZE);
    ImGui::SameLine();

    const bool can_add =
        new_var_buf_[0] != '\0' && new_topic_buf_[0] != '\0' && new_field_buf_[0] != '\0';

    if (!can_add)
        ImGui::BeginDisabled();
    if (ImGui::SmallButton("Add"))
    {
        VariableBindingRequest req;
        req.var_name   = new_var_buf_;
        req.topic      = new_topic_buf_;
        req.field_path = new_field_buf_;
        req.type_name  = new_type_buf_;

        binding_error_.clear();
        if (on_binding_cb_)
            binding_error_ = on_binding_cb_(req);

        if (binding_error_.empty())
        {
            std::memset(new_var_buf_, 0, sizeof(new_var_buf_));
            std::memset(new_topic_buf_, 0, sizeof(new_topic_buf_));
            std::memset(new_field_buf_, 0, sizeof(new_field_buf_));
            std::memset(new_type_buf_, 0, sizeof(new_type_buf_));
        }
    }
    if (!can_add)
        ImGui::EndDisabled();

    if (!binding_error_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
        ImGui::TextWrapped("%s", binding_error_.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::PopID();
}

void ExpressionEditor::draw_preset_section()
{
    // Save current as preset.
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText("Preset name##pn", preset_name_buf_, PRESET_NAME_SIZE);
    ImGui::SameLine();

    const bool can_save = preset_name_buf_[0] != '\0' && engine_.is_compiled();
    if (!can_save)
        ImGui::BeginDisabled();
    if (ImGui::SmallButton("Save"))
    {
        engine_.save_preset(preset_name_buf_);
        std::memset(preset_name_buf_, 0, sizeof(preset_name_buf_));
    }
    if (!can_save)
        ImGui::EndDisabled();

    ImGui::Spacing();

    // Scrollable preset list.
    const auto presets = engine_.presets();
    if (presets.empty())
        ImGui::TextDisabled("No presets saved.");
    else
        draw_preset_list(presets);

    if (deleted_preset_)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Deleted \"%s\"", deleted_preset_->name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Undo##del"))
        {
            auto all = engine_.presets();
            all.push_back(*deleted_preset_);
            set_presets(all);
            deleted_preset_.reset();
        }
    }
}

void ExpressionEditor::draw_preset_list(const std::vector<ExpressionPreset>& presets)
{
    ImGui::BeginChild("##preset_list", ImVec2(0, 120.0f), 1);
    std::optional<ExpressionPreset> to_remove;
    for (const auto& p : presets)
    {
        ImGui::PushID(p.name.c_str());

        const float delete_x = row_end_x(p.name.c_str(), button_width("x"));
        if (ImGui::Selectable(p.name.c_str(), false, ImGuiSelectableFlags_AllowOverlap))
            set_pending_expression(p.expression);

        // Show expression in tooltip.
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(p.expression.c_str());
            ImGui::EndTooltip();
        }

        ImGui::SameLine(delete_x);
        if (ImGui::SmallButton("x##del"))
            to_remove = p;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Delete this preset");

        ImGui::PopID();
    }
    ImGui::EndChild();
    if (to_remove)
    {
        engine_.remove_preset(to_remove->name);
        deleted_preset_ = std::move(to_remove);
    }
}

void ExpressionEditor::draw_help_tooltip()
{
    if (ImGui::BeginPopup("##expr_help"))
    {
        ImGui::TextUnformatted("Variables:  $topic.field.path  (e.g. $/imu.linear_acceleration.x)\n"
                               "            $/joint_states.position[3]  (array element)");
        ImGui::TextUnformatted(ExpressionEngine::syntax_help());
        ImGui::TextUnformatted("One point per message of the first $variable; the other variables\n"
                               "hold their latest value.\n"
                               "Example:  sqrt($/imu.acc.x^2 + $/imu.acc.y^2 + $/imu.acc.z^2)");
        ImGui::EndPopup();
    }
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
