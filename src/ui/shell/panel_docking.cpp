#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/panel_docking.hpp"

    #include <algorithm>
    #include <cmath>
    #include <utility>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/shell/dock_slot.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui::shell
{
namespace
{
constexpr float ZONE_WIDTH     = 72.0f;   // from the edge, at UI scale 1
constexpr float SIDE_MIN_WIDTH = 300.0f;
constexpr float SIDE_MAX_SHARE = 0.33f;
constexpr float FLOAT_WIDTH    = 460.0f;
constexpr float FLOAT_HEIGHT   = 480.0f;
constexpr float ZONE_FADE_TIME = 0.12f;   // seconds
constexpr int   SETTLE_FRAMES  = 3;

float ui_scale()
{
    return std::max(ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi, 0.5f);
}

size_t side_index(DockSlot slot)
{
    return slot == DockSlot::Left ? 0 : slot == DockSlot::Right ? 1 : 2;
}

ImVec4 header_color()
{
    const auto& colors = theme();
    return to_imvec4(colors.bg_primary.lerp(colors.bg_secondary, 0.45f), 1.0f);
}
}   // namespace

ImGuiWindowClass PanelDocking::window_class()
{
    ImGuiWindowClass c;
    c.ClassId               = ImHashStr("SpectraPanel");
    c.DockingAlwaysTabBar   = true;   // the same header, docked or not
    c.DockingAllowUnclassed = false;
    return c;
}

std::optional<DockSlot> edge_zone(float x, float y, const Rect& workspace, float scale)
{
    const float bottom = workspace.y + workspace.h;
    if (workspace.w <= 0.0f || workspace.h <= 0.0f || y < workspace.y)
        return std::nullopt;
    const float reach  = ZONE_WIDTH * scale;
    const float side   = std::min(reach, workspace.w * 0.25f);
    const float height = std::min(reach, workspace.h * 0.25f);
    const float left   = x - workspace.x;
    const float right  = workspace.x + workspace.w - x;
    const float below  = bottom - y;
    // The nearest edge, for the corners.
    DockSlot slot = DockSlot::Left;
    float    part = left / side;
    if (right / side < part)
    {
        slot = DockSlot::Right;
        part = right / side;
    }
    if (below / height < part)
    {
        slot = DockSlot::Bottom;
        part = below / height;
    }
    return part <= 1.0f ? std::optional(slot) : std::nullopt;
}

Rect side_rect(DockSlot slot, float share, const Rect& workspace)
{
    Rect r = workspace;
    if (slot == DockSlot::Bottom)
    {
        r.h = std::floor(workspace.h * share);
        r.y = workspace.y + workspace.h - r.h;
        return r;
    }
    r.w = std::floor(workspace.w * share);
    if (slot == DockSlot::Right)
        r.x = workspace.x + workspace.w - r.w;
    return r;
}

float comfortable_share(DockSlot slot, float ratio, const Rect& workspace, float scale, float width)
{
    if (slot == DockSlot::Bottom || workspace.w <= 0.0f)
        return ratio;
    const float least = std::max(width, SIDE_MIN_WIDTH) * scale;
    return std::max(ratio, std::min(least / workspace.w, SIDE_MAX_SHARE));
}

PanelDocking::HostStyle::HostStyle()
{
    ImGuiStyle& style      = ImGui::GetStyle();
    rounding_              = style.WindowRounding;
    border_                = style.WindowBorderSize;
    const ImVec4 bg        = style.Colors[ImGuiCol_TitleBg];
    const ImVec4 bg_active = style.Colors[ImGuiCol_TitleBgActive];
    title_ = {bg.x, bg.y, bg.z, bg.w, bg_active.x, bg_active.y, bg_active.z, bg_active.w};
    // A panel fills its OS window: the desktop rounds the corners.
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
        style.WindowRounding = 0.0f;
    style.WindowBorderSize         = 1.0f;
    style.Colors[ImGuiCol_TitleBg] = style.Colors[ImGuiCol_TitleBgActive] = header_color();
}

PanelDocking::HostStyle::~HostStyle()
{
    ImGuiStyle& style                    = ImGui::GetStyle();
    style.WindowRounding                 = rounding_;
    style.WindowBorderSize               = border_;
    const auto& t                        = title_;
    style.Colors[ImGuiCol_TitleBg]       = {t[0], t[1], t[2], t[3]};
    style.Colors[ImGuiCol_TitleBgActive] = {t[4], t[5], t[6], t[7]};
}

void PanelDocking::dock(const std::string& title, DockSlot slot, float share)
{
    std::erase_if(requests_, [&](const Request& r) { return r.title == title; });
    requests_.push_back({title, slot, share});
    settle();
}

void PanelDocking::reset()
{
    requests_.clear();
    sides_ = {};
    floating_sizes_.clear();
    reset_ = true;
    settle();
}

bool PanelDocking::is_docked(const std::string& title) const
{
    const ImGuiWindow* window = ImGui::FindWindowByName(title.c_str());
    return window && window->DockNode && dockspace_id_ != 0
           && ImGui::DockNodeGetRootNode(window->DockNode)->ID == dockspace_id_;
}

PanelDocking::Size PanelDocking::floating_size(const ImGuiWindow& window) const
{
    if (const auto it = floating_sizes_.find(window.Name); it != floating_sizes_.end())
        return it->second;
    const float scale = ui_scale();
    Size        size{FLOAT_WIDTH * scale, FLOAT_HEIGHT * scale};
    // One from a side shows as much as before, but is seen to have left it.
    if (window.Size.y > window.Size.x)
        size = {std::max(size.w, window.Size.x), std::max(size.h, window.Size.y * 0.85f)};
    return size;
}

void PanelDocking::undock(const std::string& title)
{
    ImGuiWindow* window = ImGui::FindWindowByName(title.c_str());
    if (!window || !is_docked(title))
        return;
    const Size size = floating_size(*window);
    // Beside its old place, so that it is seen to have left it.
    const float step = 32.0f * ui_scale();
    window->Pos      = ImVec2(window->Pos.x + step, window->Pos.y + step);
    window->SizeFull = window->Size = ImVec2(size.w, size.h);
    ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), window);
    settle();
}

void PanelDocking::settle()
{
    settled_at_ = ImGui::GetFrameCount() + SETTLE_FRAMES;
}

void PanelDocking::panels_shown(int count)
{
    if (std::exchange(shown_, count) != count)
        settle();
}

bool PanelDocking::settling() const
{
    return ImGui::GetFrameCount() < settled_at_;
}

float PanelDocking::canvas_share(DockSlot slot, float share) const
{
    const ImGuiDockNode* central = canvas_node(dockspace_id_);
    if (!central)
        return share;
    const float whole = slot == DockSlot::Bottom ? workspace_.h / std::max(central->Size.y, 1.0f)
                                                 : workspace_.w / std::max(central->Size.x, 1.0f);
    return std::clamp(share * whole, 0.05f, 0.8f);
}

// The node at a side of the canvas; split off the canvas when there is none.
unsigned int PanelDocking::side_node(DockSlot slot, float share)
{
    const ImGuiDockNode* central = canvas_node(dockspace_id_);
    if (!central)
        return 0;
    ImGuiID& known = sides_[side_index(slot)];
    if (known != 0)
    {
        const ImGuiDockNode* node = ImGui::DockBuilderGetNode(known);
        if (node && node->IsLeafNode()
            && ImGui::DockNodeGetRootNode(const_cast<ImGuiDockNode*>(node))->ID == dockspace_id_)
            return known;
    }
    // From the saved layout, or where the user docked a panel.
    const ImGuiAxis axis = slot == DockSlot::Bottom ? ImGuiAxis_Y : ImGuiAxis_X;
    const int       at   = slot == DockSlot::Left ? 0 : 1;
    for (const ImGuiDockNode* node = central; node->ParentNode; node = node->ParentNode)
    {
        ImGuiDockNode* side = node->ParentNode->ChildNodes[at];
        if (node->ParentNode->SplitAxis != axis || !side || side == node)
            continue;
        while (side->IsSplitNode())
            side = side->ChildNodes[0];
        return known = side->ID;
    }
    ImGuiID rest = 0;
    known        = ImGui::DockBuilderSplitNode(central->ID,
                                        static_cast<ImGuiDir>(dock_dir_for(slot)),
                                        canvas_share(slot, share),
                                        nullptr,
                                        &rest);
    ImGui::DockBuilderFinish(dockspace_id_);
    return known;
}

void PanelDocking::before_dock_space(unsigned int dockspace_id, const Rect& workspace)
{
    dockspace_id_ = dockspace_id;
    workspace_    = workspace;
    track_drag();

    // Not in the first frame: there is no dock space to split yet.
    if (canvas_node(dockspace_id_))
    {
        if (std::exchange(reset_, false))
        {
            ImGui::DockBuilderRemoveNodeDockedWindows(dockspace_id_);
            ImGui::DockBuilderRemoveNodeChildNodes(dockspace_id_);
        }
        for (const Request& r : std::exchange(requests_, {}))
        {
            const ImGuiID node = side_node(r.slot, r.share);
            if (node == 0)
                continue;
            ImGuiDockNode* side = ImGui::DockBuilderGetNode(node);
            if (const ImGuiDockNode* parent = side->ParentNode;
                parent && r.slot != DockSlot::Bottom && parent->SplitAxis == ImGuiAxis_X)
            {
                // The side is there already, for a panel that asked for less.
                ImGuiDockNode* other = parent->ChildNodes[parent->ChildNodes[0] == side ? 1 : 0];
                const float    total = side->SizeRef.x + other->SizeRef.x;
                const float    want  = std::min(std::floor(workspace_.w * r.share), total * 0.8f);
                if (side->SizeRef.x < want)
                {
                    side->SizeRef.x  = want;
                    other->SizeRef.x = total - want;
                }
            }
            settle();
            ImGui::DockBuilderDockWindow(r.title.c_str(), node);
            side->SelectedTabId = ImHashStr("#TAB", 0, ImHashStr(r.title.c_str()));
        }
    }
    ImGui::PushStyleColor(ImGuiCol_TitleBg, header_color());
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, header_color());
}

void PanelDocking::after_dock_space()
{
    ImGui::PopStyleColor(2);
    // The sides of the canvas are edge_zone()'s, not Dear ImGui's drop boxes.
    // Panels keep those: one can be docked above, below or over another.
    ImGuiDockNode* root    = ImGui::DockBuilderGetNode(dockspace_id_);
    ImGuiDockNode* central = canvas_node(dockspace_id_);
    if (root)
        root->SetLocalFlags(root->LocalFlags | ImGuiDockNodeFlags_NoDockingSplit);
    if (central)
        central->SetLocalFlags(central->LocalFlags | ImGuiDockNodeFlags_NoDockingSplit
                               | ImGuiDockNodeFlags_NoDockingOverMe);

    // What is laid out by the canvas follows it in the next frame.
    if (central
        && (central->Pos.x != canvas_.x || central->Pos.y != canvas_.y
            || central->Size.x != canvas_.w || central->Size.y != canvas_.h))
    {
        canvas_ = {central->Pos.x, central->Pos.y, central->Size.x, central->Size.y};
        settle();
    }

    if (!zone_ || zone_shown_ <= 0.0f)
        return;
    const float scale = ui_scale();
    const float shown = 1.0f - (1.0f - zone_shown_) * (1.0f - zone_shown_);
    const float ratio = comfortable_share(*zone_, dock_ratio_for(*zone_), workspace_, scale);
    const Rect  r = side_rect(*zone_, canvas_share(*zone_, ratio) * (0.7f + 0.3f * shown), canvas_);
    const float gap = 6.0f * scale;
    const ImVec2 min(r.x + gap, r.y + gap);
    const ImVec2 max(r.x + r.w - gap, r.y + r.h - gap);
    const auto&  accent = theme().accent;
    ImDrawList*  dl     = canvas_overlay_draw_list();
    dl->AddRectFilled(min,
                      max,
                      ImGui::GetColorU32(to_imvec4(accent, 0.20f * shown)),
                      tokens::RADIUS_LG * scale);
    dl->AddRect(min,
                max,
                ImGui::GetColorU32(to_imvec4(accent, 0.90f * shown)),
                tokens::RADIUS_LG * scale,
                0,
                1.5f * scale);
}

const ImGuiDockNode* PanelDocking::part_of(const ImGuiWindow& window) const
{
    ImGuiDockNode*       central = canvas_node(dockspace_id_);
    const ImGuiDockNode* node    = window.DockNode;
    while (node && node->ParentNode && central
           && !ImGui::DockNodeIsInHierarchyOf(central, node->ParentNode))
        node = node->ParentNode;
    return central && node && node->ParentNode ? node : nullptr;
}

static DockSlot slot_of(const ImGuiDockNode& part)
{
    if (part.ParentNode->SplitAxis == ImGuiAxis_Y)
        return DockSlot::Bottom;
    return part.ParentNode->ChildNodes[0] == &part ? DockSlot::Left : DockSlot::Right;
}

std::optional<DockSlot> PanelDocking::side_of(const std::string& title) const
{
    const ImGuiDockNode* part =
        is_docked(title) ? part_of(*ImGui::FindWindowByName(title.c_str())) : nullptr;
    return part ? std::optional(slot_of(*part)) : std::nullopt;
}

void PanelDocking::remember_press(const ImGuiWindow& window)
{
    const ImGuiDockNode* part = part_of(window);
    if (!part)
        return;
    pressed_.slot  = slot_of(*part);
    pressed_.share = pressed_.slot == DockSlot::Bottom
                         ? part->SizeRef.y / std::max(workspace_.h, 1.0f)
                         : part->SizeRef.x / std::max(workspace_.w, 1.0f);
    pressed_.titles.clear();
    for (const ImGuiWindow* w : window.DockNode->Windows)
        pressed_.titles.emplace_back(w->Name);
}

void PanelDocking::track_drag()
{
    ImGuiContext& g      = *ImGui::GetCurrentContext();
    ImGuiWindow*  moving = g.MovingWindow ? g.MovingWindow->RootWindowDockTree : nullptr;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        pressed_ = {};
    if (moving && moving->DockNodeAsHost && moving->DockNodeAsHost->IsFloatingNode()
        && moving->WindowClass.ClassId == window_class().ClassId)
    {
        const ImVec2         mouse   = g.IO.MousePos;
        const ImGuiViewport* main    = ImGui::GetMainViewport();
        const ImGuiDockNode* central = canvas_node(dockspace_id_);
        const bool in_window = mouse.x >= main->Pos.x && mouse.x < main->Pos.x + main->Size.x
                               && mouse.y >= main->Pos.y && mouse.y < main->Pos.y + main->Size.y;
        std::optional<DockSlot> zone;
        if (in_window && central)
            zone = edge_zone(mouse.x, mouse.y, workspace_, ui_scale());
        // Over a docked panel: that one takes it.
        if (zone && central->Size.x > 0.0f)
        {
            const float x = std::clamp(mouse.x, workspace_.x, workspace_.x + workspace_.w - 1.0f);
            const float y = std::clamp(mouse.y, workspace_.y, workspace_.y + workspace_.h - 1.0f);
            if (x < central->Pos.x || x >= central->Pos.x + central->Size.x || y < central->Pos.y
                || y >= central->Pos.y + central->Size.y)
                zone.reset();
        }
        if (zone != zone_)
            zone_shown_ = 0.0f;
        zone_       = zone;
        dragged_    = moving->ID;
        zone_shown_ = zone ? std::min(1.0f, zone_shown_ + g.IO.DeltaTime / ZONE_FADE_TIME) : 0.0f;
        // See through it to the place it will take.
        if (moving->Viewport && moving->ViewportOwned)
            moving->Viewport->Alpha = 1.0f - 0.30f * zone_shown_;
        return;
    }
    // Escape ended the move: back to where the panel was docked.
    if (dragged_ != 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)
        && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        for (const std::string& title : std::exchange(pressed_.titles, {}))
            if (!is_docked(title))
                dock(title, pressed_.slot, pressed_.share);
    }
    else if (zone_ && dragged_ != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const ImGuiWindow* host = ImGui::FindWindowByID(dragged_);
        if (host && host->DockNodeAsHost && host->DockNodeAsHost->IsLeafNode())
        {
            const float share =
                comfortable_share(*zone_, dock_ratio_for(*zone_), workspace_, ui_scale());
            for (const ImGuiWindow* window : host->DockNodeAsHost->Windows)
                dock(window->Name, *zone_, share);
        }
    }
    zone_.reset();
    dragged_    = 0;
    zone_shown_ = 0.0f;
}

void PanelDocking::before_panel() const
{
    const ImGuiWindowClass c = window_class();
    ImGui::SetNextWindowClass(&c);
}

bool PanelDocking::after_panel(Panel& panel)
{
    ImGuiContext& g      = *ImGui::GetCurrentContext();
    ImGuiWindow*  window = ImGui::FindWindowByName(panel.title().c_str());
    if (!window || window->LastFrameActive != g.FrameCount || !window->DockNode)
        return false;

    const auto& colors = theme();
    const auto  set    = [window](ImGuiWindowDockStyleCol which, const ImVec4& color)
    { window->DockStyle.Colors[which] = ImGui::ColorConvertFloat4ToU32(color); };
    const ImVec4 body = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    set(ImGuiWindowDockStyleCol_TabSelected, body);
    set(ImGuiWindowDockStyleCol_TabDimmedSelected, body);
    set(ImGuiWindowDockStyleCol_TabFocused, header_color());
    set(ImGuiWindowDockStyleCol_TabDimmed, header_color());
    set(ImGuiWindowDockStyleCol_TabHovered, to_imvec4(colors.bg_tertiary, 1.0f));
    set(ImGuiWindowDockStyleCol_TabSelectedOverline, to_imvec4(colors.accent, 1.0f));
    set(ImGuiWindowDockStyleCol_TabDimmedSelectedOverline, to_imvec4(colors.accent, 0.45f));

    if (is_docked(panel.title()))
    {
        // Its size once it is dragged out, which can be as soon as the next frame.
        // Both are set again for a docked window before anything uses them.
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && window->DockNode->TabBar
            && window->DockNode->TabBar->BarRect.Contains(g.IO.MouseClickedPos[0]))
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                remember_press(*window);
            const Size   size = floating_size(*window);
            const float  grip = g.IO.MouseClickedPos[0].x - window->DockNode->Pos.x;
            const ImVec2 full(std::max(size.w, grip + 60.0f * ui_scale()), size.h);
            window->SizeFull       = full;
            window->DockNode->Size = full;
        }
    }
    else if (!g.MovingWindow && window->DockNode->HostWindow)
    {
        ImGuiWindow* host              = window->DockNode->HostWindow;
        const ImVec2 size              = host->SizeFull;
        floating_sizes_[panel.title()] = {size.x, size.y};
        // Without OS windows for panels (native Wayland, browser) one that was
        // dropped past the edge comes back: only a sliver of it was left.
        if (!(g.IO.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) && workspace_.w > 0.0f)
        {
            const auto inside = [](float pos, float length, float from, float room)
            { return std::max(from, std::min(pos, from + room - length)); };
            const ImVec2 pos(inside(host->Pos.x, size.x, workspace_.x, workspace_.w),
                             inside(host->Pos.y, size.y, workspace_.y, workspace_.h));
            if (pos.x != host->Pos.x || pos.y != host->Pos.y)
            {
                ImGui::SetWindowPos(host, pos, ImGuiCond_Always);
                settle();
            }
        }
    }
    return header_actions(panel, window);
}

bool PanelDocking::header_actions(Panel& panel, ImGuiWindow* window)
{
    ImGuiContext&        g    = *ImGui::GetCurrentContext();
    const ImGuiDockNode* node = window->DockNode;
    if (!node->HostWindow || !node->TabBar)
        return false;
    // Its tab; the panel in front also has the free part of the header.
    bool on_header = g.HoveredWindow && g.HoveredWindow == node->HostWindow
                     && node->TabBar->BarRect.Contains(g.IO.MousePos);
    const bool docked = is_docked(panel.title());
    if (on_header && !window->DC.DockTabItemRect.Contains(g.IO.MousePos))
    {
        on_header = node->VisibleWindow == window;
        for (const ImGuiWindow* other : node->Windows)
            on_header = on_header && !other->DC.DockTabItemRect.Contains(g.IO.MousePos);
        if (on_header && docked && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            pressed_.header = node->ID;
    }
    // Dear ImGui moves a floating panel by this part, but takes a docked one out
    // only by its tab.
    if (docked && pressed_.header == node->ID && ImGui::IsMouseDragging(ImGuiMouseButton_Left)
        && !(node->MergedFlags & ImGuiDockNodeFlags_NoUndocking))
    {
        pressed_.header = 0;
        ImGui::StartMouseMovingWindowOrNode(window, window->DockNode, true);
        settle();
    }
    const bool may_leave =
        !(window->WindowClass.DockNodeFlagsOverrideSet & ImGuiDockNodeFlags_NoUndocking);
    const auto share = [&](DockSlot slot)
    {
        return comfortable_share(slot,
                                 dock_ratio_for(slot),
                                 workspace_,
                                 ui_scale(),
                                 panel.default_width());
    };
    const DockSlot home =
        dock_dir_for(panel.default_slot()) >= 0 ? panel.default_slot() : DockSlot::Left;
    const float close_button = g.FontSize + g.Style.FramePadding.x;

    if (on_header && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
        && !(window->DC.DockTabItemRect.Contains(g.IO.MousePos)
             && g.IO.MousePos.x > window->DC.DockTabItemRect.Max.x - close_button))
    {
        if (!docked)
            dock(panel.title(), home, share(home));
        else if (may_leave)
            undock(panel.title());
    }

    bool close = false;
    // As a part of the panel's window, so that the menu is above it.
    ImGui::Begin(panel.title().c_str());
    if (on_header && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        ImGui::OpenPopup("##panel_header_menu");
    if (ImGui::BeginPopup("##panel_header_menu"))
    {
        const bool own_window = (g.IO.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;
        if (ImGui::MenuItem(own_window ? "Open in Own Window" : "Float",
                            nullptr,
                            false,
                            docked && may_leave))
            undock(panel.title());
        ImGui::Separator();
        if (ImGui::MenuItem("Dock Left"))
            dock(panel.title(), DockSlot::Left, share(DockSlot::Left));
        if (ImGui::MenuItem("Dock Right"))
            dock(panel.title(), DockSlot::Right, share(DockSlot::Right));
        if (ImGui::MenuItem("Dock at Bottom"))
            dock(panel.title(), DockSlot::Bottom, share(DockSlot::Bottom));
        if (panel.closable())
        {
            ImGui::Separator();
            close = ImGui::MenuItem("Close");
        }
        ImGui::EndPopup();
    }
    ImGui::End();
    return close;
}
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
