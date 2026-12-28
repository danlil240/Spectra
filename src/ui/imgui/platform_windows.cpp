#ifdef SPECTRA_USE_IMGUI
    #include "ui/imgui/platform_windows.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <climits>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <memory>
    #include <string_view>
    #include <utility>
    #include <vector>

    #include "ui/imgui/platform_windows_native.hpp"
    #ifdef _WIN32
        #include <imgui_impl_vulkan.h>
    #endif

namespace spectra::ui
{
namespace
{
// Dear ImGui hides a window that it docks for a frame or two.
constexpr int KEEP_FRAMES = 3;
// How long the focus may take from one of our windows to another.
constexpr int FOCUS_FRAMES = 5;

// The window of a panel that is closed or docked, to be destroyed some frames
// later.  Dear ImGui deletes its viewport before that; this one takes its place.
struct Retired
{
    std::unique_ptr<ImGuiViewport> viewport = std::make_unique<ImGuiViewport>();
    int                            frame    = 0;
};

// The window of a panel or list, and the one it stays above.
struct Owned
{
    void* window = nullptr;
    void* owner  = nullptr;
};

struct State
{
    ImGuiPlatformIO      stock;   // the backends' own functions
    PlatformWindowEvents events;
    std::vector<Retired> retired;
    std::vector<Owned>   owned;
    std::vector<void*>   undrawn;
    std::vector<ImGuiID> covered;            // panels in the Spectra window, under a dialog
    std::vector<ImGuiID> hidden;             // those whose own window is off the screen
    int                  origin_x     = 0;   // of the Spectra window, on the screen
    int                  origin_y     = 0;
    bool                 keep_retired = true;
    int                  focus_lost   = -1;   // the frame, while it is not certain
};

State* state()
{
    return ImGui::GetCurrentContext() ? static_cast<State*>(ImGui::GetIO().BackendLanguageUserData)
                                      : nullptr;
}

void allow_platform_windows(bool allow)
{
    ImGuiConfigFlags& flags = ImGui::GetCurrentContext()->ConfigFlagsCurrFrame;
    if (allow)
        flags |= ImGuiConfigFlags_ViewportsEnable;
    else
        flags &= ~ImGuiConfigFlags_ViewportsEnable;
}

// A menu, list or tooltip belongs to the window it was opened in.  Beside its
// panel under the Spectra window, the window manager may put the panel above it.
void* owner_for(const ImGuiViewport& viewport)
{
    const ImGuiViewport* parent = ImGui::FindViewportByID(viewport.ParentViewportId);
    return parent && parent->PlatformHandle ? parent->PlatformHandle
                                            : ImGui::GetMainViewport()->PlatformHandle;
}

// The list of one panel can take the window of another's, and a panel can go back
// into the Spectra window under its open list.
void update_owners(State& s)
{
    for (auto& [window, owner] : s.owned)
    {
        const ImGuiViewport* viewport = ImGui::FindViewportByPlatformHandle(window);
        void* const          now      = viewport ? owner_for(*viewport) : owner;
        if (now == owner)
            continue;
        owner = now;
        native::set_owner(window, owner);
    }
}

void create_window(ImGuiViewport* viewport)
{
    State* s = state();
    s->stock.Platform_CreateWindow(viewport);
    void* const owner = owner_for(*viewport);
    native::prepare_panel_window(viewport->PlatformHandle, owner);
    s->owned.push_back({viewport->PlatformHandle, owner});
    if (s->events.created)
        s->events.created(viewport->PlatformHandle);
}

    #ifdef _WIN32
// A panel's window has to present like the Spectra window: with MAILBOX beside
// FIFO, NVIDIA's driver held up all windows, now and then for 5 s.  Both take
// MAILBOX where there is one.  Otherwise Dear ImGui would take IMMEDIATE.
void create_renderer_window(ImGuiViewport* viewport)
{
    State* s = state();
    s->stock.Renderer_CreateWindow(viewport);
    if (!viewport->RendererUserData)
        return;
    ImGui_ImplVulkanH_Window* window = ImGui_ImplVulkanH_GetWindowDataFromViewport(viewport);
    if (window->PresentMode == VK_PRESENT_MODE_MAILBOX_KHR
        || window->PresentMode == VK_PRESENT_MODE_FIFO_KHR)
        return;
    window->PresentMode = VK_PRESENT_MODE_FIFO_KHR;
    s->stock.Renderer_SetWindowSize(viewport, viewport->Size);   // makes the swapchain again
}
    #endif

void show_window(ImGuiViewport* viewport)
{
    State* s = state();
    native::hide_until_drawn(viewport->PlatformHandle);
    s->stock.Platform_ShowWindow(viewport);
    s->undrawn.push_back(viewport->PlatformHandle);
}

void destroy(State& s, const Retired& r)
{
    ImGuiViewport& viewport = *r.viewport;
    if (viewport.RendererUserData)
        s.stock.Renderer_DestroyWindow(&viewport);
    if (viewport.PlatformUserData)
        s.stock.Platform_DestroyWindow(&viewport);
    viewport.RendererUserData = viewport.PlatformUserData = viewport.PlatformHandle = nullptr;
}

void destroy_retired(State& s, int before_frame)
{
    std::erase_if(s.retired,
                  [&](const Retired& r)
                  {
                      if (r.frame >= before_frame)
                          return false;
                      destroy(s, r);
                      return true;
                  });
}

// ImGui calls the renderer first, then the platform.  Both keep the window for
// release_platform_windows().
void destroy_renderer_window(ImGuiViewport* viewport)
{
    State* s = state();
    // The main viewport has no window of the renderer.
    if (viewport->RendererUserData)
        s->retired.emplace_back().viewport->RendererUserData =
            std::exchange(viewport->RendererUserData, nullptr);
}

void destroy_platform_window(ImGuiViewport* viewport)
{
    State* s = state();
    if (viewport == ImGui::GetMainViewport())
    {
        s->stock.Platform_DestroyWindow(viewport);
        return;
    }
    std::erase(s->undrawn, viewport->PlatformHandle);
    std::erase_if(s->owned,
                  [viewport](const Owned& o) { return o.window == viewport->PlatformHandle; });
    if (s->retired.empty() || s->retired.back().viewport->PlatformHandle)
        s->retired.emplace_back();
    Retired& r                    = s->retired.back();
    r.frame                       = ImGui::GetFrameCount();
    r.viewport->Flags             = viewport->Flags;
    r.viewport->PlatformUserData  = std::exchange(viewport->PlatformUserData, nullptr);
    r.viewport->PlatformHandle    = std::exchange(viewport->PlatformHandle, nullptr);
    r.viewport->PlatformHandleRaw = std::exchange(viewport->PlatformHandleRaw, nullptr);
    native::set_viewport(r.viewport->PlatformHandle, r.viewport.get());
    if (!s->keep_retired)
        destroy_retired(*s, INT_MAX);
}

// A dialog, a menu or the command palette of the Spectra window: open for a
// moment, and it has to be seen.
bool belongs_over_panels(const ImGuiWindow& window)
{
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (!window.Active || window.Hidden || window.Viewport != ImGui::GetMainViewport())
        return false;
    if (window.Flags & ImGuiWindowFlags_Popup)
        return true;
    return g.NavWindow && g.NavWindow->RootWindow == &window && !window.IsFallbackWindow
           && !window.DockNode && !window.DockNodeAsHost
           && !(window.Flags
                & (ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_Tooltip
                   | ImGuiWindowFlags_ChildWindow));
}

// A panel's own window is above everything in the Spectra window.  One that
// overlaps a dialog is drawn in the Spectra window until the dialog is closed.
void put_covered_panels_in_main(State& s)
{
    ImGuiContext& g    = *ImGui::GetCurrentContext();
    auto*         main = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport());
    s.covered.clear();
    for (int i = 1; i < g.Viewports.Size; ++i)
    {
        ImGuiViewportP* own   = g.Viewports[i];
        ImGuiWindow*    panel = own->Window;
        if (!panel || !own->PlatformWindowCreated || own->LastFrameActive < g.FrameCount
            || (g.MovingWindow && g.MovingWindow->RootWindowDockTree == panel->RootWindowDockTree))
            continue;
        const bool covered = std::ranges::any_of(
            g.Windows,
            [&](const ImGuiWindow* w)
            { return belongs_over_panels(*w) && w->Rect().Overlaps(own->GetMainRect()); });
        if (!covered)
            continue;
        s.covered.push_back(own->ID);
        for (ImGuiWindow* w : g.Windows)
            if (w->Active && w->Viewport == own)
                ImGui::SetWindowViewport(w, main);
        // Nothing to draw there, and the pointer is over the Spectra window.
        own->Flags |= ImGuiViewportFlags_IsMinimized | ImGuiViewportFlags_NoInputs;
    }
}

void drop_platform_windows()
{
    State* s = state();
    if (!s)
        return;
    s->keep_retired = false;
    // Not DestroyPlatformWindows(): it also gives up the main window's data.
    // The last first: the OS closes a panel's lists with it.
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int i = g.Viewports.Size - 1; i > 0; --i)
        ImGui::DestroyPlatformWindow(g.Viewports[i]);
    destroy_retired(*s, INT_MAX);
    s->keep_retired = true;
}
}   // namespace

// The focus goes from one of our windows to another as "lost" and then "gained".
// Dear ImGui releases the mouse buttons when a frame sees only the first, which
// ended a drag as it began.  So a loss counts once no window has got the focus.
namespace
{
void hold_focus_loss(State& s)
{
    ImGuiContext& g    = *ImGui::GetCurrentContext();
    auto&         in   = g.InputEventsQueue;
    bool          lost = false;
    for (const ImGuiInputEvent& e : in)
        if (e.Type == ImGuiInputEventType_Focus)
            lost = !e.AppFocused.Focused;
    if (lost)
    {
        for (int i = in.Size - 1; i >= 0; --i)
            if (in[i].Type == ImGuiInputEventType_Focus)
                in.erase(in.Data + i);
        if (s.focus_lost < 0)
            s.focus_lost = g.FrameCount;
    }
    if (s.focus_lost < 0)
        return;
    for (ImGuiViewport* v : g.Viewports)
    {
        if (v->PlatformUserData && s.stock.Platform_GetWindowFocus
            && s.stock.Platform_GetWindowFocus(v))
        {
            s.focus_lost = -1;
            return;
        }
    }
    if (g.FrameCount - s.focus_lost >= FOCUS_FRAMES)
    {
        s.focus_lost = -1;
        g.IO.AddFocusEvent(false);
    }
}
}   // namespace

void init_platform_windows()
{
    ImGuiIO&                io = ImGui::GetIO();
    const ImGuiBackendFlags required =
        ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_RendererHasViewports;
    if ((io.BackendFlags & required) != required)
        return;

    auto*            s        = new State;
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    s->stock                  = platform;
    native::screen_position(ImGui::GetMainViewport()->PlatformHandle, s->origin_x, s->origin_y);
    io.BackendLanguageUserData      = s;
    platform.Platform_CreateWindow  = create_window;
    platform.Platform_ShowWindow    = show_window;
    platform.Platform_DestroyWindow = destroy_platform_window;
    platform.Renderer_DestroyWindow = destroy_renderer_window;
    #ifdef _WIN32
    if (std::string_view(io.BackendRendererName ? io.BackendRendererName : "")
        == "imgui_impl_vulkan")
        platform.Renderer_CreateWindow = create_renderer_window;
    #endif

    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    // A floating panel always has its own OS window: it looks the same over the
    // Spectra window and beside it, and nothing happens at the edge.
    io.ConfigViewportsNoAutoMerge   = true;
    io.ConfigViewportsNoTaskBarIcon = true;
    // Over a place to dock, the panel shows what is under it.
    io.ConfigDockingTransparentPayload = true;
}

void set_platform_window_events(PlatformWindowEvents events)
{
    if (State* s = state())
        s->events = std::move(events);
}

void shutdown_platform_windows()
{
    State* s = state();
    if (!s)
        return;
    drop_platform_windows();
    ImGuiPlatformIO& platform              = ImGui::GetPlatformIO();
    platform.Platform_CreateWindow         = s->stock.Platform_CreateWindow;
    platform.Platform_ShowWindow           = s->stock.Platform_ShowWindow;
    platform.Platform_DestroyWindow        = s->stock.Platform_DestroyWindow;
    platform.Renderer_DestroyWindow        = s->stock.Renderer_DestroyWindow;
    platform.Renderer_CreateWindow         = s->stock.Renderer_CreateWindow;
    ImGui::GetIO().BackendLanguageUserData = nullptr;
    delete s;
}

void rebuild_renderer_backend(const std::function<void()>& rebuild)
{
    State*               s = state();
    PlatformWindowEvents events;
    if (s)
        events = std::move(s->events);
    shutdown_platform_windows();

    // Shutting the renderer down destroys the windows of all viewports, also
    // the platform backend's data of the main one, which stays in use.
    ImGuiViewport*   main           = ImGui::GetMainViewport();
    ImGuiPlatformIO& platform       = ImGui::GetPlatformIO();
    void* const      user_data      = std::exchange(main->PlatformUserData, nullptr);
    void* const      handle         = main->PlatformHandle;
    void* const      raw            = main->PlatformHandleRaw;
    const auto       destroy_window = std::exchange(platform.Platform_DestroyWindow, nullptr);
    rebuild();
    platform.Platform_DestroyWindow = destroy_window;
    main->PlatformUserData          = user_data;
    main->PlatformHandle            = handle;
    main->PlatformHandleRaw         = raw;

    if (s)
    {
        init_platform_windows();
        set_platform_window_events(std::move(events));
    }
}

void* platform_window_owner(void* window)
{
    const State* s = state();
    if (!s)
        return nullptr;
    const auto at = std::ranges::find(s->owned, window, &Owned::window);
    return at != s->owned.end() ? at->owner : nullptr;
}

bool platform_windows_enabled()
{
    return state() != nullptr;
}

// The frame of a floating panel is still drawn, empty, in the frames after the
// panel was closed.
static bool lost_its_panels(const ImGuiViewportP& viewport)
{
    const ImGuiDockNode* host = viewport.Window ? viewport.Window->DockNodeAsHost : nullptr;
    return host
           && std::ranges::none_of(ImGui::GetCurrentContext()->Windows,
                                   [host](const ImGuiWindow* w) {
                                       return w->Active && w->DockNode
                                              && ImGui::DockNodeGetRootNode(w->DockNode) == host;
                                   });
}

bool platform_windows_need_frame()
{
    const State* s = state();
    if (!s)
        return false;
    if (!s->undrawn.empty() || !s->retired.empty() || s->focus_lost >= 0)
        return true;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int i = 1; i < g.Viewports.Size; ++i)
    {
        const ImGuiViewportP& v = *g.Viewports[i];
        if (v.PlatformWindowCreated && (v.LastFrameActive < g.FrameCount || lost_its_panels(v)))
            return true;
    }
    return false;
}

void finish_undrawn_frame()
{
    if (!state())
        return;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.FrameCount == 0 || g.FrameCountEnded != g.FrameCount
        || g.FrameCountPlatformEnded >= g.FrameCount)
        return;
    allow_platform_windows(true);
    ImGui::UpdatePlatformWindows();
}

void platform_windows_new_frame()
{
    State* s = state();
    if (!s)
        return;
    allow_platform_windows(true);
    hold_focus_loss(*s);
    ImGuiContext& g = *ImGui::GetCurrentContext();

    // The user moved the Spectra window: the panels stay where they are on the
    // screen, so their position relative to it is a new one.
    int x = 0;
    int y = 0;
    native::screen_position(ImGui::GetMainViewport()->PlatformHandle, x, y);
    if (x != s->origin_x || y != s->origin_y)
    {
        s->origin_x = x;
        s->origin_y = y;
        native::main_window_moved();
        for (int i = 1; i < g.Viewports.Size; ++i)
            if (g.Viewports[i]->PlatformWindowCreated)
                g.Viewports[i]->PlatformRequestMove = true;
    }
}

void keep_windows_in_main()
{
    if (!state())
        return;
    allow_platform_windows(false);
    // What is drawn behind or over all windows goes to the viewport of the current
    // window.  Outside of Begin() that is Dear ImGui's implicit window, and
    // ConfigViewportsNoAutoMerge gave it a viewport of its own that is never shown.
    ImGuiContext& g    = *ImGui::GetCurrentContext();
    auto*         main = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport());
    if (g.CurrentWindow && g.CurrentWindow->IsFallbackWindow && g.CurrentWindow->Viewport != main)
    {
        ImGui::SetWindowViewport(g.CurrentWindow, main);
        g.CurrentViewport = main;
    }
}

void platform_windows_end_frame()
{
    if (State* s = state())
    {
        allow_platform_windows(true);
        put_covered_panels_in_main(*s);
    }
}

void present_platform_windows()
{
    State* s = state();
    if (!s)
        return;
    std::erase_if(s->hidden,
                  [&](ImGuiID id)
                  {
                      if (std::ranges::find(s->covered, id) != s->covered.end())
                          return false;
                      auto* v = static_cast<ImGuiViewportP*>(ImGui::FindViewportByID(id));
                      if (v && v->PlatformWindowCreated)
                      {
                          v->LastPlatformPos = ImVec2(FLT_MAX, FLT_MAX);   // place it again
                          show_window(v);
                      }
                      return true;
                  });
    ImGui::UpdatePlatformWindows();
    update_owners(*s);   // before release_platform_windows() destroys an owner
    ImGui::RenderPlatformWindowsDefault();
    for (void* window : std::exchange(s->undrawn, {}))
        if (const auto* v =
                static_cast<ImGuiViewportP*>(ImGui::FindViewportByPlatformHandle(window)))
            native::reveal(window, v->Alpha);
}

void release_platform_windows()
{
    State* s = state();
    if (!s)
        return;
    destroy_retired(*s, ImGui::GetFrameCount() - KEEP_FRAMES + 1);
    for (const ImGuiID id : s->covered)
    {
        ImGuiViewport* v = ImGui::FindViewportByID(id);
        if (!v || !v->PlatformHandle || std::ranges::find(s->hidden, id) != s->hidden.end())
            continue;
        const bool focused =
            s->stock.Platform_GetWindowFocus && s->stock.Platform_GetWindowFocus(v);
        native::hide(v->PlatformHandle);
        if (focused && s->stock.Platform_SetWindowFocus)
            s->stock.Platform_SetWindowFocus(ImGui::GetMainViewport());
        s->hidden.push_back(id);
    }
}

PlatformWindowScope::PlatformWindowScope()
    : before_(ImGui::GetCurrentContext()->ConfigFlagsCurrFrame)
{
    if (state())
        allow_platform_windows(true);
}

PlatformWindowScope::~PlatformWindowScope()
{
    if (state())
        allow_platform_windows((before_ & ImGuiConfigFlags_ViewportsEnable) != 0);
}
}   // namespace spectra::ui
#endif   // SPECTRA_USE_IMGUI
