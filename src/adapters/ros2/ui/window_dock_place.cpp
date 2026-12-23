#include "window_dock_place.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <algorithm>
    #include <cmath>
    #include <cstdlib>
    #include <string_view>

    #include <imgui.h>
    #include <imgui_internal.h>

    #include "display/config_blob.hpp"

namespace spectra::adapters::ros2
{

namespace
{
constexpr int kWaitForNeighbour = 3;   // frames
constexpr int kSettled          = 10;

// What follows ### may be numbered per run.
std::string_view lasting_name(const ImGuiWindow& window)
{
    const std::string_view name = window.Name;
    const size_t           id   = name.find("###");
    return id == 0 ? name : name.substr(0, id);
}

const ImGuiDockNode* central_node()
{
    for (const auto& entry : ImGui::GetCurrentContext()->DockContext.Nodes.Data)
    {
        const auto* node = static_cast<const ImGuiDockNode*>(entry.val_p);
        if (node && node->IsDockSpace() && node->IsRootNode() && node->CentralNode)
            return node->CentralNode;
    }
    return nullptr;
}

bool contains(const ImGuiDockNode& tree, const ImGuiDockNode* node)
{
    for (; node; node = node->ParentNode)
    {
        if (node == &tree)
            return true;
    }
    return false;
}

const ImGuiWindow* a_window_of(const ImGuiDockNode* tree, const ImGuiWindow* except)
{
    if (!tree)
        return nullptr;
    for (const ImGuiWindow* window : tree->Windows)
    {
        if (window != except)
            return window;
    }
    const ImGuiWindow* found = a_window_of(tree->ChildNodes[0], except);
    return found ? found : a_window_of(tree->ChildNodes[1], except);
}

struct Split
{
    int side;
    int share;
};

Split split_of(const ImGuiDockNode& node)
{
    const ImGuiDockNode& parent = *node.ParentNode;
    const bool           first  = parent.ChildNodes[0] == &node;
    const bool           x      = parent.SplitAxis == ImGuiAxis_X;
    const ImGuiAxis      axis   = x ? ImGuiAxis_X : ImGuiAxis_Y;
    const float total = parent.ChildNodes[0]->Size[axis] + parent.ChildNodes[1]->Size[axis];
    const int   side =
        x ? (first ? ImGuiDir_Left : ImGuiDir_Right) : (first ? ImGuiDir_Up : ImGuiDir_Down);
    return {side, total > 0.0f ? static_cast<int>(std::lround(node.Size[axis] / total * 1000)) : 0};
}

void queue_dock(ImGuiWindow* target, ImGuiDockNode* node, int side, int share)
{
    const float part  = std::clamp(static_cast<float>(share) / 1000.0f, 0.05f, 0.95f);
    const bool  first = side == ImGuiDir_Left || side == ImGuiDir_Up;
    ImGui::DockContextQueueDock(ImGui::GetCurrentContext(),
                                target,
                                node,
                                ImGui::GetCurrentWindow(),
                                static_cast<ImGuiDir>(side),
                                first ? part : 1.0f - part,
                                false);
}

}   // namespace

void WindowDockPlace::write(ConfigWriter& out) const
{
    out.set("dock_side", side);
    out.set("dock_share", share);
    out.set("dock_neighbour", neighbour);
    out.set("dock_neighbour_side", neighbour_side);
    out.set("dock_neighbour_share", neighbour_share);
}

std::optional<WindowDockPlace> WindowDockPlace::read(const ConfigReader& in)
{
    WindowDockPlace place;
    if (!in.get("dock_side", place.side, -1, 3))
        return std::nullopt;
    in.get("dock_share", place.share, 0, 1000);
    in.get("dock_neighbour", place.neighbour);
    in.get("dock_neighbour_side", place.neighbour_side, -1, 3);
    in.get("dock_neighbour_share", place.neighbour_share, 0, 1000);
    if (place.side < 0 && place.neighbour.empty())
        return std::nullopt;
    return place;
}

std::optional<WindowDockPlace> current_window_dock_place(const std::optional<WindowDockPlace>& last)
{
    const ImGuiWindow*   window = ImGui::GetCurrentWindow();
    const ImGuiDockNode* node   = window->DockNode;
    if (!node)
        return std::nullopt;

    WindowDockPlace      place;
    const ImGuiDockNode* central = central_node();
    if (const ImGuiWindow* tab = a_window_of(node, window))
        place.neighbour = lasting_name(*tab);
    for (; node->ParentNode; node = node->ParentNode)
    {
        const ImGuiDockNode& parent = *node->ParentNode;
        const ImGuiDockNode& other  = *parent.ChildNodes[parent.ChildNodes[0] == node ? 1 : 0];
        const bool           plots  = contains(other, central);
        if (plots)
        {
            const Split split = split_of(*node);
            place.side        = split.side;
            place.share       = split.share;
            break;
        }
        if (!place.neighbour.empty())
            continue;
        if (const ImGuiWindow* beside = a_window_of(&other, window))
        {
            const Split split     = split_of(*node);
            place.neighbour       = lasting_name(*beside);
            place.neighbour_side  = split.side;
            place.neighbour_share = split.share;
        }
    }
    if (place.side < 0 && place.neighbour.empty())
        return std::nullopt;

    if (last && std::abs(last->share - place.share) < 20
        && std::abs(last->neighbour_share - place.neighbour_share) < 20)
    {
        place.share           = last->share;
        place.neighbour_share = last->neighbour_share;
    }
    return place;
}

bool dock_current_window(const WindowDockPlace& place, int attempt)
{
    ImGuiContext&      context = *ImGui::GetCurrentContext();
    const ImGuiWindow* window  = ImGui::GetCurrentWindow();
    if (attempt >= kSettled)
        return true;
    if (window->DockNode)
        return false;
    // One at a time: the target may be about to be docked itself.
    if (!context.DockContext.Requests.empty())
        return false;

    if (!place.neighbour.empty())
    {
        for (ImGuiWindow* other : context.Windows)
        {
            if (other == window || !other->WasActive || lasting_name(*other) != place.neighbour)
                continue;
            // A neighbour that floats alone was in a floating group with this window, or
            // waits for its own place beside the plots.
            if (!other->DockNode && place.side >= 0)
                continue;
            queue_dock(other, other->DockNode, place.neighbour_side, place.neighbour_share);
            return false;
        }
        if (attempt < kWaitForNeighbour)
            return false;
    }
    if (const ImGuiDockNode* central = central_node(); central && place.side >= 0)
    {
        ImGuiDockNode* node = ImGui::DockBuilderGetNode(central->ID);
        queue_dock(node->HostWindow, node, place.side, place.share);
    }
    return false;
}

}   // namespace spectra::adapters::ros2

#endif
