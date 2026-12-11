// ExpressionEditor — implementation.
//
// See expression_editor.hpp for design notes.

#include "expression_editor.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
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

void ExpressionEditor::set_pending_label(const std::string& label)
{
    size_t copy_len = std::min(label.size(), LABEL_BUF_SIZE - 1);
    std::memset(label_buf_raw_, 0, sizeof(label_buf_raw_));
    std::memcpy(label_buf_raw_, label.c_str(), copy_len);
    label_buf_ = label_buf_raw_;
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

bool ExpressionEditor::draw_expression_input()
{
    ImGui::SetNextItemWidth(-1.0f);

    // Ctrl+Enter applies; a plain Enter is a newline.
    const bool ctrl_enter =
        ImGui::IsKeyDown(ImGuiMod_Ctrl) && ImGui::IsKeyPressed(ImGuiKey_Enter, false);

    const bool edited = ImGui::InputTextMultiline("##expr_input",
                                                  expr_buf_raw_,
                                                  EXPR_BUF_SIZE,
                                                  ImVec2(-1.0f, 60.0f),
                                                  ImGuiInputTextFlags_None);
    // Ctrl+Enter ends the edit in the same frame, so the box is no longer active.
    const bool input_active = ImGui::IsItemActive() || ImGui::IsItemDeactivated();

    if (edited)
    {
        expr_buf_ = expr_buf_raw_;
        validate();
    }

    // ---- Field autocomplete popup ----
    // When the user types '$', open a filterable dropdown.
    if (edited && !field_entries_.empty())
    {
        // Find the last '$' before the cursor in expr_buf_.
        const int cursor     = static_cast<int>(std::strlen(expr_buf_raw_));
        int       dollar_pos = -1;
        for (int i = cursor - 1; i >= 0; --i)
        {
            if (expr_buf_raw_[i] == '$')
            {
                dollar_pos = i;
                break;
            }
            // Stop at whitespace or an operator; '/' belongs to topic names.
            if (expr_buf_raw_[i] != '/' && std::strchr(" \t\n+-*()^,", expr_buf_raw_[i]))
                break;
        }

        if (dollar_pos >= 0)
        {
            autocomplete_trigger_pos_ = dollar_pos;
            autocomplete_prefix_      = std::string(expr_buf_raw_ + dollar_pos + 1,
                                               static_cast<size_t>(cursor - dollar_pos - 1));
            autocomplete_open_        = true;
            autocomplete_selected_    = 0;
            ImGui::OpenPopup("##field_ac");
        }
        else
        {
            autocomplete_open_ = false;
        }
    }

    // Draw the autocomplete popup.
    if (autocomplete_open_ && !field_entries_.empty())
    {
        ImGui::SetNextWindowSizeConstraints(ImVec2(300, 0), ImVec2(480, 280));
        if (ImGui::BeginPopup("##field_ac",
                              ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav))
        {
            // Build the filtered list (case-insensitive); a long graph shows the first matches.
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
                if (prefix_lower.empty()
                    || to_lower(e.display).find(prefix_lower) != std::string::npos)
                {
                    matches.push_back(i);
                    if (matches.size() >= kMaxShown)
                        break;
                }
            }

            if (matches.empty())
            {
                ImGui::TextDisabled("No matching fields");
            }
            else
            {
                // Clamp selection.
                if (autocomplete_selected_ >= static_cast<int>(matches.size()))
                    autocomplete_selected_ = static_cast<int>(matches.size()) - 1;
                if (autocomplete_selected_ < 0)
                    autocomplete_selected_ = 0;

                auto accept_match = [&](const FieldEntry& e)
                {
                    // Replace only the current $token so trailing expression text is preserved.
                    const std::string insert = e.display;   // "$/topic/field"
                    const size_t      len    = std::strlen(expr_buf_raw_);
                    const size_t      start  = static_cast<size_t>(
                        std::clamp(autocomplete_trigger_pos_, 0, static_cast<int>(len)));
                    size_t token_end = start + (start < len && expr_buf_raw_[start] == '$' ? 1 : 0);
                    while (token_end < len
                           && (expr_buf_raw_[token_end] == '/'
                               || !std::strchr(" \t\n+-*()^,", expr_buf_raw_[token_end])))
                    {
                        ++token_end;
                    }
                    std::string new_expr = std::string(expr_buf_raw_, start) + insert
                                           + std::string(expr_buf_raw_ + token_end);
                    const size_t copy_len = std::min(new_expr.size(), EXPR_BUF_SIZE - 1);
                    std::memcpy(expr_buf_raw_, new_expr.c_str(), copy_len);
                    expr_buf_raw_[copy_len] = '\0';
                    expr_buf_               = expr_buf_raw_;
                    validate();
                    autocomplete_open_ = false;
                    ImGui::CloseCurrentPopup();
                };

                for (int mi = 0; mi < static_cast<int>(matches.size()); ++mi)
                {
                    const auto& e   = field_entries_[static_cast<size_t>(matches[mi])];
                    const bool  sel = (mi == autocomplete_selected_);
                    if (ImGui::Selectable(e.display.c_str(), sel))
                    {
                        accept_match(e);
                    }
                    if (sel)
                        ImGui::SetScrollHereY();
                }

                // Keyboard navigation and acceptance.
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
                    autocomplete_selected_ =
                        std::min(autocomplete_selected_ + 1, static_cast<int>(matches.size()) - 1);
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
                    autocomplete_selected_ = std::max(autocomplete_selected_ - 1, 0);
                if ((ImGui::IsKeyPressed(ImGuiKey_Enter)
                     || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)
                     || ImGui::IsKeyPressed(ImGuiKey_Tab))
                    && !ctrl_enter)
                {
                    accept_match(
                        field_entries_[static_cast<size_t>(matches[autocomplete_selected_])]);
                }
                if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                {
                    autocomplete_open_ = false;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
        else
        {
            autocomplete_open_ = false;
        }
    }

    if (ctrl_enter && input_active)
        return apply();
    return false;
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
    {
        ImGui::TextDisabled("No presets saved.");
        return;
    }

    ImGui::BeginChild("##preset_list", ImVec2(0, 120.0f), 1);
    std::string to_remove;
    for (const auto& p : presets)
    {
        ImGui::PushID(p.name.c_str());

        bool selected = false;
        if (ImGui::Selectable(p.name.c_str(), &selected, ImGuiSelectableFlags_None, ImVec2(0, 0)))
            set_pending_expression(p.expression);

        // Show expression in tooltip.
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(p.expression.c_str());
            ImGui::EndTooltip();
        }

        ImGui::SameLine();
        if (ImGui::SmallButton("x##del"))
            to_remove = p.name;

        ImGui::PopID();
    }
    ImGui::EndChild();
    if (!to_remove.empty())
        engine_.remove_preset(to_remove);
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
