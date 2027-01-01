#ifdef SPECTRA_USE_IMGUI

    #include "ui/imgui/dialog.hpp"

    #include <algorithm>
    #include <imgui_internal.h>

    #include "ui/imgui/popup_keys.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

// Only for Begin(): the window keeps what it needs, and lists, tooltips and questions that
// open from the dialog have their own look.
class FrameStyle
{
   public:
    FrameStyle()
    {
        const auto& c = theme();
        const float s = overlay_scale();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(tokens::SPACE_4 * s, tokens::SPACE_4 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(tokens::SPACE_4 * s, tokens::SPACE_2 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowTitleAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::RADIUS_LG * s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, to_imvec4(c.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, to_imvec4(c.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_TitleBg, to_imvec4(c.bg_secondary, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, to_imvec4(c.bg_secondary, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(c.border_default));
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(c.text_primary, 1.0f));
    }
    ~FrameStyle()
    {
        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(5);
    }
    FrameStyle(const FrameStyle&)            = delete;
    FrameStyle& operator=(const FrameStyle&) = delete;
};

void place_in_the_middle()
{
    if ((ImGui::GetCurrentContext()->NextWindowData.HasFlags & ImGuiNextWindowDataFlags_HasPos)
        == 0)
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                                ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
}

// A window that is as large as its content does not count the title.
void make_room_for(const char* title)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if ((window->Flags & ImGuiWindowFlags_AlwaysAutoResize) == 0)
        return;
    const float bar  = ImGui::CalcTextSize(title, nullptr, true).x + 2.0f * window->TitleBarHeight;
    float&      most = window->DC.CursorMaxPos.x;
    most = std::max(most, window->DC.CursorStartPos.x + bar - 2.0f * window->WindowPadding.x);
}

// The dialog was begun and is closed now: it is not shown without its content.
void hide(ImGuiWindow* window)
{
    window->Hidden = true;
}

}   // namespace

bool begin_dialog(const char* title, bool& closed, const DialogOptions& options)
{
    place_in_the_middle();
    bool open    = true;
    bool visible = false;
    {
        const FrameStyle style;
        visible =
            ImGui::Begin(title,
                         &open,
                         options.flags | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking);
    }
    use_keyboard_in_dialog();
    closed = !open || (options.escape_closes && dialog_escape_pressed());
    if (closed)
        hide(ImGui::GetCurrentWindow());
    if (!closed && visible)
    {
        make_room_for(title);
        return true;
    }
    ImGui::End();
    return false;
}

void end_dialog()
{
    ImGui::End();
}

bool begin_modal_dialog(const char* title, bool& closed, const DialogOptions& options)
{
    closed = false;
    if (!ImGui::IsPopupOpen(title))
    {
        ImGui::GetCurrentContext()->NextWindowData.ClearFlags();   // as BeginPopupModal()
        return false;
    }
    place_in_the_middle();
    bool open    = true;
    bool visible = false;
    {
        const FrameStyle style;
        visible = ImGui::BeginPopupModal(title, &open, options.flags);
    }
    if (!visible)
    {
        closed = !open;   // the close button: ImGui has ended and closed it
        if (ImGuiWindow* window = closed ? ImGui::FindWindowByName(title) : nullptr)
            hide(window);
        return false;
    }
    use_keyboard_in_dialog();
    closed = options.escape_closes && dialog_escape_pressed();
    if (!closed)
    {
        make_room_for(title);
        return true;
    }
    hide(ImGui::GetCurrentWindow());
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return false;
}

void end_modal_dialog()
{
    ImGui::EndPopup();
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
