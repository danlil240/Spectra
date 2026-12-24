#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/dock_slot.hpp"

    #include <algorithm>
    #include <cmath>

    #include "imgui.h"
    #include "imgui_internal.h"

namespace spectra::ui::shell
{
namespace
{
    #ifdef IMGUI_HAS_DOCK
ImGuiDockNode* canvas_below(ImGuiDockNode* node)
{
    if (!node || node->IsLeafNode())
        return node && node->IsCentralNode() ? node : nullptr;
    ImGuiDockNode* found = canvas_below(node->ChildNodes[0]);
    return found ? found : canvas_below(node->ChildNodes[1]);
}
    #endif
}   // namespace

ImGuiDockNode* canvas_node(unsigned int dockspace_id)
{
    #ifdef IMGUI_HAS_DOCK
    ImGuiDockNode* root = ImGui::DockBuilderGetNode(dockspace_id);
    if (!root)
        return nullptr;
    ImGuiDockNode* canvas = canvas_below(root);
    if (root->IsRootNode())
        root->CentralNode = canvas;
    return canvas;
    #else
    (void)dockspace_id;
    return nullptr;
    #endif
}

int dock_dir_for(DockSlot slot)
{
    switch (slot)
    {
        case DockSlot::Left:
            return ImGuiDir_Left;
        case DockSlot::Right:
            return ImGuiDir_Right;
        case DockSlot::Bottom:
            return ImGuiDir_Down;
        case DockSlot::Center:
        case DockSlot::Floating:
            break;
    }
    return -1;
}

float dock_ratio_for(DockSlot slot)
{
    switch (slot)
    {
        case DockSlot::Left:
            return 0.22f;
        case DockSlot::Right:
            return 0.26f;
        case DockSlot::Bottom:
            return 0.28f;
        case DockSlot::Center:
        case DockSlot::Floating:
            break;
    }
    return 0.0f;
}

std::pair<float, float> CanvasRoom::widths(float total, float left, float right)
{
    const float wanted = left + right;
    const float room   = total - MIN_CANVAS;
    if (wanted <= room || wanted <= 0.0f)
        return {left, right};
    const float scale = std::max(room, 0.0f) / wanted;
    const auto  give  = [&](float side)
    { return side <= MIN_SIDE ? side : std::max(MIN_SIDE, std::floor(side * scale)); };
    return {give(left), give(right)};
}

void CanvasRoom::apply(unsigned int dockspace_id, float width)
{
    #ifdef IMGUI_HAS_DOCK
    // The outermost node on each side of the canvas.
    ImGuiDockNode* found[2] = {nullptr, nullptr};
    for (ImGuiDockNode* node = canvas_node(dockspace_id); node && node->ParentNode;
         node                = node->ParentNode)
    {
        ImGuiDockNode* parent = node->ParentNode;
        if (parent->SplitAxis != ImGuiAxis_X)
            continue;
        const int      at    = parent->ChildNodes[0] == node ? 1 : 0;
        ImGuiDockNode* other = parent->ChildNodes[at];
        if (other && other->IsVisible && !found[at])
            found[at] = other;
    }

    bool fit = width != width_;
    width_   = width;
    for (int i = 0; i < 2; ++i)
    {
        const float now = found[i] ? found[i]->SizeRef.x : 0.0f;
        const auto  id  = found[i] ? found[i]->ID : 0;
        if (sides_[i].node != id)
            fit = true;
        else if (std::abs(now - sides_[i].given) <= 1.0f)
            continue;
        sides_[i] = {id, now, now};   // new, or dragged by the user
    }
    if (!fit)
        return;
    const auto [left, right] = widths(width, sides_[0].wanted, sides_[1].wanted);
    const float give[2]      = {left, right};
    for (int i = 0; i < 2; ++i)
    {
        sides_[i].given = give[i];
        if (found[i])
            found[i]->SizeRef.x = give[i];
    }
    #else
    (void)dockspace_id;
    (void)width;
    #endif
}
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
