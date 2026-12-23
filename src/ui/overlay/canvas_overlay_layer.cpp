#include "canvas_overlay_layer.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>
    #include <imgui_internal.h>

    #include <algorithm>

namespace spectra::ui
{

namespace
{

constexpr const char* k_layer_window_name = "##canvas_overlay_layer";

// A window the layer must stay below: anything ImGui brings to the front
// (floating panels, menus, popups, modals, tooltips).
bool is_front_window(const ImGuiWindow* w, const ImGuiWindow* layer)
{
    if (w == layer || w->IsFallbackWindow)
        return false;
    if ((w->Flags & ImGuiWindowFlags_ChildWindow) && !(w->Flags & ImGuiWindowFlags_Popup))
        return false;   // Child windows are drawn with their root window
    if (!w->Active && !w->WasActive)
        return false;
    return (w->Flags & ImGuiWindowFlags_NoBringToFrontOnFocus) == 0;
}

void place_layer(ImGuiWindow* layer)
{
    ImGuiContext& g = *GImGui;
    for (ImGuiWindow* w : g.Windows)
    {
        if (is_front_window(w, layer))
        {
            ImGui::BringWindowToDisplayBehind(layer, w);
            return;
        }
    }
    ImGui::BringWindowToDisplayFront(layer);
}

}   // namespace

ImDrawList* canvas_overlay_draw_list()
{
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar
        | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav;
    ImGui::Begin(k_layer_window_name, nullptr, flags);
    ImGuiWindow* layer = ImGui::GetCurrentWindow();
    ImGui::End();
    ImGui::PopStyleVar(2);

    place_layer(layer);
    return layer->DrawList;
}

void set_figure_area(const void* figure, const Rect& area)
{
    // Kept with the layer, so each ImGui context has its own.
    canvas_overlay_draw_list();
    ImGuiStorage& kept = ImGui::FindWindowByName(k_layer_window_name)->StateStorage;
    const ImGuiID id   = ImHashData(&figure, sizeof(figure));
    kept.SetFloat(id, area.x);
    kept.SetFloat(id + 1, area.y);
    kept.SetFloat(id + 2, area.w);
    kept.SetFloat(id + 3, area.h);
}

Rect figure_area(const void* figure)
{
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    Rect         area{0.0f, 0.0f, size.x, size.y};
    if (const ImGuiWindow* layer = ImGui::FindWindowByName(k_layer_window_name))
    {
        const ImGuiStorage& kept = layer->StateStorage;
        const ImGuiID       id   = ImHashData(&figure, sizeof(figure));
        area.x                   = kept.GetFloat(id, area.x);
        area.y                   = kept.GetFloat(id + 1, area.y);
        area.w                   = kept.GetFloat(id + 2, area.w);
        area.h                   = kept.GetFloat(id + 3, area.h);
    }
    return area;
}

Rect intersect(const Rect& a, const Rect& b)
{
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.w, b.x + b.w);
    const float y1 = std::min(a.y + a.h, b.y + b.h);
    return {x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

void clip_current_window(const Rect& area)
{
    for (ImDrawCmd& cmd : ImGui::GetWindowDrawList()->CmdBuffer)
    {
        cmd.ClipRect.x = std::max(cmd.ClipRect.x, area.x);
        cmd.ClipRect.y = std::max(cmd.ClipRect.y, area.y);
        cmd.ClipRect.z = std::max(cmd.ClipRect.x, std::min(cmd.ClipRect.z, area.x + area.w));
        cmd.ClipRect.w = std::max(cmd.ClipRect.y, std::min(cmd.ClipRect.w, area.y + area.h));
    }
}

void raise_current_window_to_canvas_overlay()
{
    if (ImGuiWindow* w = ImGui::GetCurrentWindow())
        place_layer(w);
}

bool canvas_has_pointer()
{
    // Canvas windows take no input, so they never count as hovered.
    return ImGui::GetTopMostPopupModal() == nullptr
           && ImGui::GetCurrentContext()->HoveredWindow == nullptr;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
