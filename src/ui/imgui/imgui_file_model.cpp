#ifdef SPECTRA_USE_IMGUI

// imgui_file_model.cpp — toasts, the Save / Don't Save / Cancel prompt and the
// crash-recovery prompt (DocumentSession, ToastQueue).

    #include <algorithm>
    #include <cctype>
    #include <string_view>
    #include <optional>
    #include <string>
    #include <vector>

    #include "imgui_integration_internal.hpp"
    #include "core/bidi.hpp"
    #include "render/vulkan/vk_backend.hpp"
    #include "ui/app/update_check.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/ui_interaction_log.hpp"
    #include "ui/workspace/document_session.hpp"
    #include "ui/workspace/layout_session.hpp"

namespace spectra
{

namespace
{

// Shared look of the file-model modals: same chrome as Theme Settings.
struct ModalStyle
{
    explicit ModalStyle(const ui::ThemeColors& c)
    {
        const float s = ui::overlay_scale();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_6 * s, ui::tokens::SPACE_5 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_LG * s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ui::tokens::SPACE_4 * s, ui::tokens::SPACE_2 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui::tokens::SPACE_2 * s, 6.0f * s));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ui::to_imvec4(c.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(c.border_subtle, 0.3f));
        ImGui::PushStyleColor(ImGuiCol_TitleBg, ui::to_imvec4(c.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ui::to_imvec4(c.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_primary, 1.0f));
    }
    ~ModalStyle()
    {
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(6);
    }
    ModalStyle(const ModalStyle&)            = delete;
    ModalStyle& operator=(const ModalStyle&) = delete;
};

enum class ButtonRole
{
    Primary,
    Secondary,
    Danger,
};

// Width of a modal's button: 110 px at 100 %, more when its text needs it.
float modal_button_width(const char* label)
{
    return std::max(
        110.0f * ui::overlay_scale(),
        ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f);
}

bool modal_button(const ui::ThemeColors& c, const char* label, ButtonRole role, float width)
{
    ImVec4 bg;
    ImVec4 hover;
    ImVec4 text;
    switch (role)
    {
        case ButtonRole::Primary:
            bg    = ui::to_imvec4(c.accent, 1.0f);
            hover = ui::to_imvec4(c.accent_hover, 1.0f);
            text  = ui::to_imvec4(c.text_inverse, 1.0f);
            break;
        case ButtonRole::Danger:
            bg    = ui::to_imvec4(c.bg_tertiary, 0.8f);
            hover = ui::to_imvec4(c.error, 0.25f);
            text  = ui::to_imvec4(c.error, 1.0f);
            break;
        case ButtonRole::Secondary:
        default:
            bg    = ui::to_imvec4(c.bg_tertiary, 0.8f);
            hover = ui::to_imvec4(c.accent_subtle, 0.6f);
            text  = ui::to_imvec4(c.text_primary, 1.0f);
            break;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, hover);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    const bool pressed = ImGui::Button(label, ImVec2(width, 0.0f));
    ImGui::PopStyleColor(4);
    return pressed;
}

const ui::Color& toast_color(const ui::ThemeColors& c, ui::ToastKind kind)
{
    switch (kind)
    {
        case ui::ToastKind::Success:
            return c.success;
        case ui::ToastKind::Warning:
            return c.warning;
        case ui::ToastKind::Error:
            return c.error;
        case ui::ToastKind::Info:
        default:
            return c.info;
    }
}

ui::Icon toast_icon(ui::ToastKind kind)
{
    switch (kind)
    {
        case ui::ToastKind::Success:
            return ui::Icon::Check;
        case ui::ToastKind::Warning:
            return ui::Icon::Warning;
        case ui::ToastKind::Error:
            return ui::Icon::Error;
        case ui::ToastKind::Info:
        default:
            return ui::Icon::Info;
    }
}

}   // namespace

void ImGuiIntegration::draw_file_model_overlays()
{
    if (document_)
    {
        document_->check_recovery();
        draw_recovery_prompt();
        draw_unsaved_changes_prompt();
        draw_overwrite_prompt();
    }
    // File dialogs: polls the native dialog process and draws the waiting
    // veil or the in-app path prompt.
    // Its failures (no native helper, a helper that crashed) are toasts of the
    // window being drawn.
    FileDialogService::instance().draw();
    if (toasts_)
    {
        for (const auto& [title, detail] : FileDialogService::instance().take_reports())
            toasts_->warning(title, detail);
        if (settings_store_)
        {
            if (const std::string why = settings_store_->take_save_error(); !why.empty())
                toasts_->error("Settings could not be saved", why);
        }
        UpdateCheck::instance().report(*toasts_, settings_store_);
    }
    draw_toasts();
}

// ─── Toasts ──────────────────────────────────────────────────────────────────

void ImGuiIntegration::draw_toasts()
{
    if (!toasts_)
        return;
    ImGuiIO& io = ImGui::GetIO();
    toasts_->update(io.DeltaTime);
    if (toasts_->empty())
        return;
    // A window screenshot is read back from this frame: keep transient
    // notifications out of the picture.
    if (backend_ && backend_->has_pending_surface_capture())
        return;

    const auto& c        = theme_colors();
    const float s        = ui::overlay_scale();
    const float margin   = ui::tokens::SPACE_4 * s;
    const float width    = std::min(340.0f * s, std::max(1.0f, io.DisplaySize.x - margin * 2.0f));
    const float pad      = ui::tokens::SPACE_3 * s;
    const float space_1  = ui::tokens::SPACE_1 * s;
    const float space_2  = ui::tokens::SPACE_2 * s;
    const float radius   = ui::tokens::RADIUS_MD * s;
    const float line_gap = 2.0f * s;
    const float accent_w = 3.0f * s;
    const float icon_sz  = ImGui::GetTextLineHeight();
    float       bottom   = io.DisplaySize.y - margin;
    if (layout_manager_)
    {
        const Rect sb = layout_manager_->status_bar_rect();
        if (sb.h > 0.0f)
            bottom = sb.y - margin;
    }

    // Newest at the bottom, stacked upwards.
    struct Card
    {
        uint64_t id;
        float    h;
    };
    std::vector<Card> cards;
    const float       text_w   = width - pad * 2.0f - accent_w - icon_sz - space_2;
    const float       close_sz = 18.0f * s;
    // The title wraps (a long one was cut off mid-sentence) left of the close button.
    const float title_w = std::max(40.0f * s, text_w - close_sz - space_1);
    for (const auto& t : toasts_->toasts())
    {
        float h = pad * 2.0f + ImGui::CalcTextSize(t.title.c_str(), nullptr, false, title_w).y;
        if (!t.detail.empty())
            h += ImGui::CalcTextSize(t.detail.c_str(), nullptr, false, text_w).y + line_gap;
        if (!t.action_label.empty())
            h += ImGui::GetFrameHeight() + space_1;
        cards.push_back({t.id, h});
    }
    float total_h = 0.0f;
    for (const auto& card : cards)
        total_h += card.h + space_2;

    float anchor_right  = io.DisplaySize.x - margin;
    float anchor_bottom = bottom;
    if (layout_manager_)
    {
        const Rect cr = layout_manager_->canvas_rect();
        if (cr.w > 120.0f && cr.h > 80.0f)
        {
            anchor_right  = cr.x + cr.w - margin;
            anchor_bottom = std::min(bottom, cr.y + cr.h - margin);
        }
    }
    float win_x = std::max(margin, anchor_right - width);
    float win_y = std::max(margin, anchor_bottom - total_h);
    // The CSV column picker is not modal: keep the stack (e.g. "Restore
    // unsaved changes?" at launch) off its Plot / Cancel buttons.
    if (csv_dialog_open_)
    {
        const ImGuiWindow* dlg = ImGui::FindWindowByName("###csv_dialog");
        if (dlg && dlg->WasActive)
        {
            const auto o = ui::toast_stack_clear_of(win_x,
                                                    win_y,
                                                    width,
                                                    total_h,
                                                    dlg->Pos.x,
                                                    dlg->Pos.y,
                                                    dlg->Pos.x + dlg->Size.x,
                                                    dlg->Pos.y + dlg->Size.y,
                                                    io.DisplaySize.x,
                                                    margin);
            win_x        = o.x;
            win_y        = o.y;
        }
    }

    ImGui::SetNextWindowPos(ImVec2(win_x, win_y));
    ImGui::SetNextWindowSize(ImVec2(width, total_h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings
                                   | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
                                   | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##spectra_toasts", nullptr, flags))
    {
        // Docked panels are separate windows that get focus; keep the stack above
        // them, but below a menu that the user has opened.
        ImGuiWindow* menu = nullptr;
        for (const ImGuiPopupData& popup : ImGui::GetCurrentContext()->OpenPopupStack)
            if (!menu && popup.Window && popup.Window->WasActive
                && (popup.Window->Flags & ImGuiWindowFlags_Modal) == 0)
                menu = popup.Window;
        if (menu)
            ImGui::BringWindowToDisplayBehind(ImGui::GetCurrentWindow(), menu);
        else
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImDrawList* dl       = ImGui::GetWindowDrawList();
        uint64_t    dismiss  = 0;
        uint64_t    activate = 0;
        float       y        = ImGui::GetWindowPos().y;
        const float x        = ImGui::GetWindowPos().x;
        size_t      i        = 0;
        for (const auto& t : toasts_->toasts())
        {
            const float h = cards[i++].h;
            // Fade in over 0.15 s; self-dismissing toasts fade out in their last 0.4 s.
            float alpha = std::clamp(t.age / ui::ToastQueue::FADE_IN, 0.0f, 1.0f);
            if (t.lifetime > 0.0f)
                alpha = std::min(alpha, std::clamp((t.lifetime - t.age) / 0.4f, 0.0f, 1.0f));

            const ImVec2     p0(x, y);
            const ImVec2     p1(x + width, y + h);
            const ui::Color& kc = toast_color(c, t.kind);

            // Allow child buttons (action + close) inside the card to receive clicks.
            ImGui::SetCursorScreenPos(p0);
            ImGui::PushID(static_cast<int>(t.id));
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##toast", ImVec2(width, h));
            const bool card_hovered = ImGui::IsMouseHoveringRect(p0, p1, false);
            toasts_->set_paused(t.id, card_hovered);
            const bool card_clicked = ImGui::IsItemClicked();

            for (int layer = 1; layer <= 3; ++layer)
            {
                const float off = static_cast<float>(layer) * 2.0f * s;
                dl->AddRectFilled(ImVec2(p0.x + off * 0.3f, p0.y + off),
                                  ImVec2(p1.x + off * 0.3f, p1.y + off),
                                  IM_COL32(0, 0, 0, static_cast<int>(18 * alpha)),
                                  radius + off);
            }
            dl->AddRectFilled(
                p0,
                p1,
                ui::to_imu32(card_hovered ? c.bg_tertiary : c.bg_elevated, 0.98f * alpha),
                radius);
            dl->AddRect(p0, p1, ui::to_imu32(c.border_default, 0.65f * alpha), radius);
            // The left edge of the card itself, so it has the card's round corners.
            dl->PushClipRect(p0, ImVec2(p0.x + accent_w, p1.y), true);
            dl->AddRectFilled(p0, p1, ui::to_imu32(kc, alpha), radius);
            dl->PopClipRect();

            const float tx = p0.x + accent_w + pad;
            float       ty = p0.y + pad;
            if (font_icon_)
            {
                dl->AddText(font_icon_,
                            icon_sz * 0.9f,
                            ImVec2(tx, ty + s),
                            ui::to_imu32(kc, alpha),
                            ui::icon_str(toast_icon(t.kind)));
            }
            const float text_x = tx + icon_sz + space_2;
            dl->AddText(nullptr,
                        0.0f,
                        ImVec2(text_x, ty),
                        ui::to_imu32(c.text_primary, alpha),
                        visual_order(t.title).c_str(),
                        nullptr,
                        title_w);

            // Close button in the corner (never collides with title text)
            bool         child_clicked = false;
            const ImVec2 close_min(p1.x - pad - close_sz,
                                   ty + (ImGui::GetTextLineHeight() - close_sz) * 0.5f);
            const ImVec2 close_max(close_min.x + close_sz, close_min.y + close_sz);
            ImGui::SetCursorScreenPos(close_min);
            if (ImGui::InvisibleButton("##dismiss_toast", ImVec2(close_sz, close_sz)))
            {
                dismiss       = t.id;
                child_clicked = true;
            }
            const bool close_hovered = ImGui::IsItemHovered();
            if (close_hovered)
                dl->AddRectFilled(close_min,
                                  close_max,
                                  ui::to_imu32(c.text_primary, 0.12f * alpha),
                                  ui::tokens::RADIUS_SM * s);
            ImFont*     close_font = font_icon_ ? font_icon_ : ImGui::GetFont();
            const char* close_text = font_icon_ ? ui::icon_str(ui::Icon::Close) : "x";
            const float glyph      = icon_sz * 0.85f;
            const auto  glyph_size = close_font->CalcTextSizeA(glyph, FLT_MAX, 0.0f, close_text);
            dl->AddText(close_font,
                        glyph,
                        ImVec2(close_min.x + (close_sz - glyph_size.x) * 0.5f,
                               close_min.y + (close_sz - glyph_size.y) * 0.5f),
                        ui::to_imu32(close_hovered ? c.text_primary : c.text_secondary, alpha),
                        close_text);

            ty += ImGui::CalcTextSize(t.title.c_str(), nullptr, false, title_w).y + line_gap;
            if (!t.detail.empty())
            {
                dl->AddText(nullptr,
                            0.0f,
                            ImVec2(text_x, ty),
                            ui::to_imu32(c.text_secondary, alpha),
                            visual_order(t.detail).c_str(),
                            nullptr,
                            text_w);
                ty += ImGui::CalcTextSize(t.detail.c_str(), nullptr, false, text_w).y;
            }
            if (!t.action_label.empty())
            {
                ImGui::SetCursorScreenPos(ImVec2(text_x, ty + space_1));
                if (modal_button(c, t.action_label.c_str(), ButtonRole::Secondary, 0.0f))
                {
                    activate      = t.id;
                    child_clicked = true;
                }
            }
            if (card_clicked && !child_clicked && t.action_label.empty())
                dismiss = t.id;
            ImGui::PopID();
            y += h + space_2;
        }
        if (activate)
            toasts_->activate(activate);
        else if (dismiss)
            toasts_->dismiss(dismiss);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// ─── Save / Don't Save / Cancel ──────────────────────────────────────────────

ImGuiIntegration::DocumentAnswer ImGuiIntegration::draw_document_modal(const char* popup_id,
                                                                       bool        open,
                                                                       const DocumentQuestion& q)
{
    if (open && !ImGui::IsPopupOpen(popup_id))
        ImGui::OpenPopup(popup_id);
    if (!ImGui::IsPopupOpen(popup_id))
        return DocumentAnswer::None;

    const auto& c  = theme_colors();
    ImGuiIO&    io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    const float s = ui::overlay_scale();
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(420.0f * s, io.DisplaySize.x), 0.0f),
                                        ImVec2(560.0f * s, 600.0f * s));

    ModalStyle             style(c);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse
                                   | ImGuiWindowFlags_AlwaysAutoResize
                                   | ImGuiWindowFlags_NoTitleBar;
    if (!ImGui::BeginPopupModal(popup_id, nullptr, flags))
        return DocumentAnswer::None;
    if (!open)
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return DocumentAnswer::None;
    }

    ui::use_keyboard_in_dialog();
    if (font_icon_)
    {
        ImGui::PushFont(font_icon_);
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.warning, 1.0f));
        ImGui::TextUnformatted(ui::icon_str(ui::Icon::Warning));
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::SameLine();
    }
    // A long file name wraps: the box is at most 560 px wide.
    ImGui::PushFont(font_title_ ? font_title_ : ImGui::GetFont());
    ImGui::PushTextWrapPos(560.0f * s - ui::tokens::SPACE_6 * s);
    ImGui::TextUnformatted(visual_order(q.headline).c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 2.0f * s));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary, 1.0f));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 400.0f * s);
    ImGui::TextUnformatted(visual_order(q.body).c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_3 * s));

    DocumentAnswer answer   = DocumentAnswer::None;
    const float    cancel_w = modal_button_width("Cancel");
    const float    keep_w   = modal_button_width(q.keep);
    if (modal_button(c, q.lose, ButtonRole::Danger, modal_button_width(q.lose)))
        answer = DocumentAnswer::Lose;
    ImGui::SameLine();
    const float right =
        ImGui::GetContentRegionAvail().x - (cancel_w + keep_w + ImGui::GetStyle().ItemSpacing.x);
    if (right > 0.0f)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + right);
    if (modal_button(c, "Cancel", ButtonRole::Secondary, cancel_w))
        answer = DocumentAnswer::Cancel;
    ImGui::SameLine();
    if (modal_button(c, q.keep, ButtonRole::Primary, keep_w))
        answer = DocumentAnswer::Keep;
    ImGui::SetItemDefaultFocus();   // Tab starts at the button that loses nothing
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_tertiary, 1.0f));
    ImGui::TextUnformatted("Enter: save    Esc: cancel");
    ImGui::PopStyleColor();

    if (answer == DocumentAnswer::None
        && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            answer = DocumentAnswer::Cancel;
        else if (ui::default_button_key_pressed())
            answer = DocumentAnswer::Keep;
    }
    if (answer != DocumentAnswer::None)
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return answer;
}

void ImGuiIntegration::draw_unsaved_changes_prompt()
{
    const UnsavedChangesPrompt& prompt = document_->prompt();
    DocumentQuestion            q;
    if (prompt.is_open())
    {
        switch (prompt.reason())
        {
            case UnsavedChangesPrompt::Reason::CloseFigure:
            {
                std::string what = prompt.subject();
                if (what.empty())
                {
                    const FigureId id =
                        dock_system_ ? dock_system_->active_figure_index() : INVALID_FIGURE_ID;
                    what = get_figure_title_ && id != INVALID_FIGURE_ID
                               ? "\"" + get_figure_title_(id) + "\""
                               : std::string("this figure");
                }
                q.headline = "Close " + what + " without saving?";
                q.body     = "Changes that are not saved in " + document_->display_name()
                         + " will be lost. Save the workspace first to keep them.";
                break;
            }
            case UnsavedChangesPrompt::Reason::Open:
                q.headline = "Save changes to " + document_->display_name() + "?";
                q.body     = "Opening another workspace replaces this window.";
                break;
            case UnsavedChangesPrompt::Reason::Quit:
            default:
                q.headline = "Save changes to " + document_->display_name() + " before closing?";
                q.body     = "Your changes will be lost if you don't save them.";
                break;
        }
    }
    q.lose = "Don't Save";
    q.keep = document_->path().empty() ? "Save As..." : "Save";

    const DocumentAnswer answer =
        draw_document_modal("Unsaved Changes##spectra_doc", prompt.is_open(), q);
    if (answer == DocumentAnswer::None)
        return;
    using Choice        = UnsavedChangesPrompt::Choice;
    const Choice choice = answer == DocumentAnswer::Keep   ? Choice::Save
                          : answer == DocumentAnswer::Lose ? Choice::DontSave
                                                           : Choice::Cancel;
    ui::log_ui_action("dialog",
                      choice == Choice::Save       ? "Unsaved: Save"
                      : choice == Choice::DontSave ? "Unsaved: Don't Save"
                                                   : "Unsaved: Cancel",
                      "ok");
    // The popup is closed: Save may open a dialog and closing may tear the
    // window down.
    document_->resolve_prompt(choice);
}

// ─── The file changed on disk ────────────────────────────────────────────────

void ImGuiIntegration::draw_overwrite_prompt()
{
    DocumentQuestion q;
    q.headline = "Replace " + document_->display_name() + "?";
    q.body     = "Another window or program changed this file after it was opened here. "
                 "Replacing it loses those changes.";
    q.lose     = "Replace";
    q.keep     = "Save As...";

    const DocumentAnswer answer =
        draw_document_modal("File Changed##spectra_doc", document_->overwrite_pending(), q);
    if (answer == DocumentAnswer::None)
        return;
    using Overwrite        = DocumentSession::Overwrite;
    const Overwrite choice = answer == DocumentAnswer::Keep   ? Overwrite::SaveAs
                             : answer == DocumentAnswer::Lose ? Overwrite::Replace
                                                              : Overwrite::Cancel;
    ui::log_ui_action("dialog",
                      choice == Overwrite::SaveAs    ? "File changed: Save As"
                      : choice == Overwrite::Replace ? "File changed: Replace"
                                                     : "File changed: Cancel",
                      "ok");
    document_->resolve_overwrite(choice);
}

// ─── Crash recovery ──────────────────────────────────────────────────────────

void ImGuiIntegration::draw_recovery_prompt()
{
    static constexpr const char* k_popup_id = "Restore Unsaved Work##spectra_recovery";
    // The restore offered as a notification with a Restore button (kept until
    // answered): used when the modal would cover something, and for Esc.
    auto offer_as_toast = [this]()
    {
        // Offered once; the modal below is re-opened while still pending.
        recovery_offered_ = true;
        if (!toasts_)
            return;
        // Toasts are narrow: a short title, the subject ("session1.spectra
        // (2 figures, autosaved 14:03)") on the detail line.
        std::string                       subject  = document_->recovery_question();
        static constexpr std::string_view k_prefix = "Restore unsaved changes to ";
        if (subject.rfind(k_prefix, 0) == 0)
            subject.erase(0, k_prefix.size());
        if (!subject.empty() && subject.back() == '?')
            subject.pop_back();
        if (subject.starts_with("an "))   // not a file name
            subject[0] = 'A';
        const auto id = toasts_->push(
            ui::ToastKind::Info,
            "Restore unsaved changes?",
            subject.empty() ? std::string("Spectra was closed with unsaved changes.") : subject);
        toasts_->set_lifetime(id, 0.0f);   // stays until answered or dismissed
        toasts_->set_action(id,
                            "Restore",
                            [this]()
                            {
                                if (document_)
                                    document_->restore_recovery();
                            });
    };
    if (document_->recovery_pending() && !recovery_offered_ && !ImGui::IsPopupOpen(k_popup_id)
        && !document_->prompt().is_open())
    {
        // Never stack the question over what the user asked for: when files or
        // a layout were given on the command line, or another dialog is up
        // (CSV column picker, Data Bindings, any popup), offer the restore as
        // a notification with a Restore button instead of a modal.
        const bool busy =
            recovery_quiet_ || csv_dialog_open_
            || (layout_session_ && layout_session_->is_visible())
            || FileDialogService::instance().active()
            || ImGui::IsPopupOpen(nullptr,
                                  ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        if (busy && toasts_)
        {
            offer_as_toast();
        }
        else
        {
            ImGui::OpenPopup(k_popup_id);
        }
    }
    if (!ImGui::IsPopupOpen(k_popup_id))
        return;

    const auto& c  = theme_colors();
    ImGuiIO&    io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ModalStyle             style(c);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse
                                   | ImGuiWindowFlags_AlwaysAutoResize
                                   | ImGuiWindowFlags_NoTitleBar;
    if (!ImGui::BeginPopupModal(k_popup_id, nullptr, flags))
        return;
    if (!document_->recovery_pending())
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    ui::use_keyboard_in_dialog();
    const float s = ui::overlay_scale();
    ImGui::PushFont(font_title_ ? font_title_ : ImGui::GetFont());
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440.0f * s);
    ImGui::TextUnformatted(document_->recovery_question().c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 2.0f * s));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary, 1.0f));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440.0f * s);
    // True after a crash, a kill and a SIGTERM alike.
    ImGui::TextUnformatted(document_->recovery_files().size() > 1
                               ? "Spectra was closed with unsaved changes. The autosaved copies "
                                 "can be restored, each in a window of its own."
                               : "Spectra was closed with unsaved changes. The autosaved copy can "
                                 "be restored into this window.");
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_3 * s));

    bool restore = false;
    bool discard = false;
    bool later   = false;
    if (modal_button(c, "Discard", ButtonRole::Danger, modal_button_width("Discard")))
        discard = true;
    ImGui::SameLine();
    if (modal_button(c, "Restore", ButtonRole::Primary, modal_button_width("Restore")))
        restore = true;
    ImGui::SetItemDefaultFocus();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_tertiary, 1.0f));
    ImGui::TextUnformatted("Enter: restore    Esc: decide later");
    ImGui::PopStyleColor();
    if (ui::default_button_key_pressed())
        restore = true;
    // Esc never throws the autosave away: the question moves to a
    // notification with a Restore button, and the copy is kept.
    else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        later = true;

    if (restore || discard || later)
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (restore)
            document_->restore_recovery();
        else if (discard)
            document_->discard_recovery();
        else
            offer_as_toast();
        return;
    }
    ImGui::EndPopup();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
