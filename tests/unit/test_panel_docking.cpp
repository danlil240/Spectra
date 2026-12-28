// Panels that dock in the Spectra window and leave it.
#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <cstdlib>
    #include <cstring>
    #include <memory>
    #include <optional>

    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/platform_windows.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/shell/dock_slot.hpp"
    #include "ui/shell/docking_text.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_docking.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;
using namespace spectra::ui::shell;

namespace
{
constexpr Rect WORKSPACE{100.0f, 50.0f, 1000.0f, 600.0f};

// Overwrites what Dear ImGui frees: a dock node used after that fails every time.
constexpr std::size_t HEADER = alignof(std::max_align_t);

void* poison_alloc(std::size_t size, void*)
{
    auto* block = static_cast<unsigned char*>(std::malloc(size + HEADER));
    if (!block)
        return nullptr;
    std::memcpy(block, &size, sizeof(size));
    return block + HEADER;
}

void poison_free(void* at, void*)
{
    if (!at)
        return;
    unsigned char* block = static_cast<unsigned char*>(at) - HEADER;
    std::size_t    size  = 0;
    std::memcpy(&size, block, sizeof(size));
    std::memset(at, 0xDD, size);
    std::free(block);
}

int  fake_window    = 0;
int  windows_shown  = 0;
bool window_focused = true;

// A platform and renderer backend that only pretend to open windows.
void fake_platform()
{
    ImGuiIO&         io       = ImGui::GetIO();
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    io.BackendFlags |=
        ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_RendererHasViewports;
    platform.Platform_CreateWindow = [](ImGuiViewport* v)
    { v->PlatformUserData = v->PlatformHandle = &fake_window; };
    platform.Platform_DestroyWindow  = [](ImGuiViewport*) {};
    platform.Platform_ShowWindow     = [](ImGuiViewport*) { ++windows_shown; };
    platform.Platform_SetWindowPos   = [](ImGuiViewport*, ImVec2) {};
    platform.Platform_SetWindowSize  = [](ImGuiViewport*, ImVec2) {};
    platform.Platform_SetWindowTitle = [](ImGuiViewport*, const char*) {};
    platform.Platform_SetWindowAlpha = [](ImGuiViewport*, float) {};
    platform.Platform_GetWindowFocus = [](ImGuiViewport*) { return window_focused; };
    platform.Platform_GetWindowPos   = [](ImGuiViewport* v) { return v->Pos; };
    platform.Platform_GetWindowSize  = [](ImGuiViewport* v) { return v->Size; };
    ImGuiPlatformMonitor monitor;
    monitor.MainSize = monitor.WorkSize = ImVec2(3000.0f, 2000.0f);
    platform.Monitors.push_back(monitor);
    ImGuiViewport* main  = ImGui::GetMainViewport();
    main->PlatformHandle = main->PlatformUserData = &fake_window;
}

class PanelDockingTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&themes_);
        themes_.ensure_initialized();
        ImGui::GetAllocatorFunctions(&alloc_, &free_, &alloc_data_);
        ImGui::SetAllocatorFunctions(poison_alloc, poison_free);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1200.0f, 700.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        unsigned char* pixels = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        ImGui::SetAllocatorFunctions(alloc_, free_, alloc_data_);
        ui::ThemeManager::set_current(nullptr);
    }

    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(WORKSPACE.x, WORKSPACE.y));
            ImGui::SetNextWindowSize(ImVec2(WORKSPACE.w, WORKSPACE.h));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::Begin("host", nullptr, ImGuiWindowFlags_NoDecoration);
            const ImGuiID          space = ImGui::GetID("space");
            const ImGuiWindowClass c     = PanelDocking::window_class();
            docking_.before_dock_space(space, WORKSPACE);
            room_.apply(space, WORKSPACE.w);
            ImGui::DockSpace(space, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode, &c);
            room_.after_dock_space();
            docking_.after_dock_space();
            ImGui::End();
            ImGui::PopStyleVar();
            docking_.before_panel();
            if (panel_->visible())
                panel_->draw();
            if (docking_.after_panel(*panel_))
                panel_->set_visible(false);
            ImGui::Render();
        }
    }

    // Presses the left button at `from` and moves to `to`; the button stays down.
    void drag(ImVec2 from, ImVec2 to)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(from.x, from.y);
        frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frames(2);
        for (const float t : {0.2f, 0.5f, 1.0f})
        {
            io.AddMousePosEvent(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t);
            frames(2);
        }
    }

    ui::ThemeManager       themes_;
    PanelDocking           docking_;
    CanvasRoom             room_;
    ImGuiMemAllocFunc      alloc_      = nullptr;
    ImGuiMemFreeFunc       free_       = nullptr;
    void*                  alloc_data_ = nullptr;
    std::unique_ptr<Panel> panel_      = []
    {
        PanelInfo info;
        info.id              = "test.panel";
        info.title           = "Test";
        info.default_visible = true;
        info.movable         = true;
        return std::make_unique<CallbackPanel>(info,
                                               [](bool* open)
                                               {
                                                   ImGui::Begin("Test", open);
                                                   ImGui::End();
                                               });
    }();
};
}   // namespace

TEST(PanelDockingZones, TheEdgesOfTheCanvasDockAndTheMiddleDoesNot)
{
    EXPECT_EQ(edge_zone(110.0f, 300.0f, WORKSPACE, 1.0f), DockSlot::Left);
    EXPECT_EQ(edge_zone(1090.0f, 300.0f, WORKSPACE, 1.0f), DockSlot::Right);
    EXPECT_EQ(edge_zone(600.0f, 645.0f, WORKSPACE, 1.0f), DockSlot::Bottom);
    EXPECT_EQ(edge_zone(600.0f, 300.0f, WORKSPACE, 1.0f), std::nullopt);
    // The menu bar is above; there is nothing to dock at.
    EXPECT_EQ(edge_zone(110.0f, 40.0f, WORKSPACE, 1.0f), std::nullopt);
}

TEST(PanelDockingZones, ACornerGoesToTheNearestEdge)
{
    EXPECT_EQ(edge_zone(105.0f, 620.0f, WORKSPACE, 1.0f), DockSlot::Left);
    EXPECT_EQ(edge_zone(150.0f, 648.0f, WORKSPACE, 1.0f), DockSlot::Bottom);
}

TEST(PanelDockingZones, ZonesFollowTheScaleAndNeverFillASmallWindow)
{
    EXPECT_EQ(edge_zone(200.0f, 300.0f, WORKSPACE, 1.0f), std::nullopt);
    EXPECT_EQ(edge_zone(200.0f, 300.0f, WORKSPACE, 2.0f), DockSlot::Left);
    constexpr Rect small{0.0f, 0.0f, 120.0f, 120.0f};
    EXPECT_EQ(edge_zone(60.0f, 40.0f, small, 1.0f), std::nullopt);
    EXPECT_EQ(edge_zone(5.0f, 5.0f, Rect{}, 1.0f), std::nullopt);
}

TEST(PanelDockingZones, ThePreviewIsWhereThePanelGoes)
{
    const Rect right = side_rect(DockSlot::Right, 0.25f, WORKSPACE);
    EXPECT_FLOAT_EQ(right.x, 850.0f);
    EXPECT_FLOAT_EQ(right.w, 250.0f);
    EXPECT_FLOAT_EQ(right.h, WORKSPACE.h);
    const Rect bottom = side_rect(DockSlot::Bottom, 0.5f, WORKSPACE);
    EXPECT_FLOAT_EQ(bottom.y, 350.0f);
    EXPECT_FLOAT_EQ(bottom.w, WORKSPACE.w);
}

TEST(PanelDockingZones, ASideIsWideEnoughToReadAndLeavesTheCanvas)
{
    EXPECT_FLOAT_EQ(comfortable_share(DockSlot::Left, 0.22f, WORKSPACE, 1.0f), 0.3f);
    constexpr Rect wide{0.0f, 0.0f, 3000.0f, 1000.0f};
    EXPECT_FLOAT_EQ(comfortable_share(DockSlot::Left, 0.22f, wide, 1.0f), 0.22f);
    constexpr Rect narrow{0.0f, 0.0f, 500.0f, 600.0f};
    EXPECT_LE(comfortable_share(DockSlot::Left, 0.22f, narrow, 1.0f), 0.34f);
    EXPECT_FLOAT_EQ(comfortable_share(DockSlot::Bottom, 0.28f, narrow, 1.0f), 0.28f);

    // A panel with wide content asks for more, and gets it where there is room.
    constexpr Rect screen{0.0f, 0.0f, 1600.0f, 1000.0f};
    EXPECT_FLOAT_EQ(comfortable_share(DockSlot::Left, 0.22f, screen, 1.0f, 480.0f), 0.3f);
    EXPECT_LE(comfortable_share(DockSlot::Left, 0.22f, WORKSPACE, 1.0f, 480.0f), 0.34f);
}

TEST_F(PanelDockingTest, DocksAtItsSideAndLeavesItAgain)
{
    docking_.dock("Test", DockSlot::Right, 0.3f);
    frames(6);
    ASSERT_TRUE(docking_.is_docked("Test"));
    const ImGuiWindow* window = ImGui::FindWindowByName("Test");
    ASSERT_NE(window, nullptr);
    EXPECT_NEAR(window->Pos.x + window->Size.x, WORKSPACE.x + WORKSPACE.w, 2.0f);
    EXPECT_NEAR(window->Size.x, WORKSPACE.w * 0.3f, 6.0f);
    EXPECT_FALSE(docking_.settling());

    docking_.undock("Test");
    frames(6);
    EXPECT_FALSE(docking_.is_docked("Test"));
    // Not the height of the side it was docked at, but not much less.
    EXPECT_LT(window->Size.y, WORKSPACE.h - 50.0f);
    EXPECT_GT(window->Size.y, WORKSPACE.h * 0.8f);
    EXPECT_GT(window->Size.x, 200.0f);
}

TEST_F(PanelDockingTest, StaysAwakeWhileAPanelTakesItsPlace)
{
    frames(6);
    EXPECT_FALSE(docking_.settling());
    docking_.dock("Test", DockSlot::Left, 0.3f);
    frames(1);
    EXPECT_TRUE(docking_.settling());
}

TEST_F(PanelDockingTest, CloseInTheHeaderMenuHidesThePanel)
{
    ImGuiIO& io = ImGui::GetIO();
    for (const bool docked : {true, false})
    {
        panel_->set_visible(true);
        frames(2);
        docked ? docking_.dock("Test", DockSlot::Left, 0.3f) : docking_.undock("Test");
        frames(6);
        ASSERT_EQ(docking_.is_docked("Test"), docked);
        const ImGuiWindow* window = ImGui::FindWindowByName("Test");
        ASSERT_NE(window, nullptr);
        const ImVec2 tab = window->DC.DockTabItemRect.GetCenter();
        io.AddMousePosEvent(tab.x, tab.y);
        frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
        frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
        frames(3);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        ASSERT_EQ(g.OpenPopupStack.Size, 1);
        const ImGuiWindow* menu = g.OpenPopupStack[0].Window;
        ASSERT_NE(menu, nullptr);
        // Close is the last entry.
        io.AddMousePosEvent(
            menu->Pos.x + menu->Size.x * 0.5f,
            menu->Pos.y + menu->Size.y - menu->WindowPadding.y - ImGui::GetTextLineHeight() * 0.5f);
        frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frames(4);
        EXPECT_FALSE(panel_->visible()) << (docked ? "docked" : "floating");
    }
}

// The 3D scene of ROS is drawn under the UI of the main window: elsewhere its panel is empty.
TEST_F(PanelDockingTest, APanelThatMustStayDockedCannotBeTakenOut)
{
    PanelInfo info;
    info.id              = "test.docked";
    info.title           = "Test";
    info.default_visible = true;
    panel_               = std::make_unique<CallbackPanel>(
        info,
        [](bool* open)
        {
            ImGuiWindowClass docked_only         = PanelDocking::window_class();
            docked_only.DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_NoUndocking;
            ImGui::SetNextWindowClass(&docked_only);
            ImGui::Begin("Test", open);
            ImGui::End();
        });
    docking_.dock("Test", DockSlot::Right, 0.5f);
    frames(6);
    ASSERT_TRUE(docking_.is_docked("Test"));

    ImGuiIO&     io  = ImGui::GetIO();
    const ImVec2 tab = ImGui::FindWindowByName("Test")->DC.DockTabItemRect.GetCenter();
    io.AddMousePosEvent(tab.x, tab.y);
    frames(2);
    for (const bool down : {true, false, true, false})
    {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        frames(1);
    }
    frames(6);
    EXPECT_TRUE(docking_.is_docked("Test")) << "after a double-click on its header";

    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frames(3);
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    ASSERT_EQ(g.OpenPopupStack.Size, 1);
    const ImGuiWindow* menu = g.OpenPopupStack[0].Window;
    ASSERT_NE(menu, nullptr);
    // Open in Own Window is the first entry.
    io.AddMousePosEvent(menu->Pos.x + menu->Size.x * 0.5f,
                        menu->Pos.y + menu->WindowPadding.y + ImGui::GetTextLineHeight() * 0.5f);
    frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frames(6);
    EXPECT_TRUE(docking_.is_docked("Test")) << "after Open in Own Window";
}

// Only the label of the tab took a docked panel out, though the whole header
// looks and, once it floats, works the same.
TEST_F(PanelDockingTest, ADockedPanelIsTakenOutByTheFreePartOfItsHeader)
{
    docking_.dock("Test", DockSlot::Left, 0.3f);
    frames(6);
    ASSERT_TRUE(docking_.is_docked("Test"));
    const ImGuiWindow* window = ImGui::FindWindowByName("Test");
    const ImRect       tab    = window->DC.DockTabItemRect;
    const ImVec2       press(tab.Max.x + 60.0f, tab.GetCenter().y);
    drag(press, ImVec2(600.0f, 300.0f));
    EXPECT_FALSE(docking_.is_docked("Test"));
    ImGui::GetIO().AddMousePosEvent(620.0f, 310.0f);
    frames(2);
    // It hangs on the pointer by the place where it was taken.
    EXPECT_TRUE(window->DockNode->HostWindow->Rect().Contains(ImVec2(620.0f, 310.0f)));
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frames(4);
    EXPECT_FALSE(docking_.is_docked("Test"));
}

TEST_F(PanelDockingTest, EscapeDuringADragPutsThePanelBack)
{
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    for (const DockSlot slot : {DockSlot::Left, DockSlot::Right, DockSlot::Bottom})
    {
        docking_.dock("Test", slot, 0.4f);
        frames(6);
        ASSERT_TRUE(docking_.is_docked("Test"));
        const ImGuiWindow* window = ImGui::FindWindowByName("Test");
        const ImRect       before = window->Rect();
        drag(window->DC.DockTabItemRect.GetCenter(), ImVec2(600.0f, 200.0f));
        ASSERT_FALSE(docking_.is_docked("Test"));
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frames(1);
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frames(6);
        EXPECT_TRUE(docking_.is_docked("Test"));
        EXPECT_NEAR(window->Pos.x, before.Min.x, 3.0f);
        EXPECT_NEAR(window->Pos.y, before.Min.y, 3.0f);
        EXPECT_NEAR(window->Size.x, before.GetWidth(), 3.0f);
        EXPECT_NEAR(window->Size.y, before.GetHeight(), 3.0f);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frames(4);
        EXPECT_TRUE(docking_.is_docked("Test"));
        docking_.undock("Test");
        frames(6);
    }
}

// With another panel at the left, the highlight spanned the whole window but
// the panel got the part beside that one.
TEST_F(PanelDockingTest, ThePanelTakesTheHighlightedPlaceBesideOthers)
{
    PanelInfo info;
    info.id              = "test.two";
    info.title           = "Test";
    info.default_visible = true;
    panel_               = std::make_unique<CallbackPanel>(info,
                                             [](bool* open)
                                             {
                                                 const ImGuiWindowClass c =
                                                     PanelDocking::window_class();
                                                 ImGui::Begin("Test", open);
                                                 ImGui::End();
                                                 ImGui::SetNextWindowClass(&c);
                                                 ImGui::Begin("Another");
                                                 ImGui::End();
                                             });
    docking_.dock("Another", DockSlot::Left, 0.3f);
    docking_.dock("Test", DockSlot::Right, 0.3f);
    frames(6);
    const ImGuiWindow* window = ImGui::FindWindowByName("Test");
    drag(window->DC.DockTabItemRect.GetCenter(), ImVec2(700.0f, 400.0f));
    ImGui::GetIO().AddMousePosEvent(700.0f, 645.0f);
    frames(20);
    ImRect mark(ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX));
    // Its window by name: canvas_overlay_draw_list() is only for within a frame.
    const ImGuiWindow* layer = ImGui::FindWindowByName("##canvas_overlay_layer");
    ASSERT_NE(layer, nullptr);
    for (const ImDrawVert& v : layer->DrawList->VtxBuffer)
        mark.Add(v.pos);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frames(8);
    ASSERT_TRUE(docking_.is_docked("Test"));
    EXPECT_NEAR(mark.Min.x, window->Pos.x, 10.0f);
    EXPECT_NEAR(mark.Max.x, window->Pos.x + window->Size.x, 10.0f);
    EXPECT_NEAR(mark.Min.y, window->DockNode->Pos.y, 10.0f);
    EXPECT_NEAR(mark.Max.y, window->DockNode->Pos.y + window->DockNode->Size.y, 10.0f);
}

// Native Wayland: a panel dropped past the edge was as good as lost.
TEST_F(PanelDockingTest, WithoutOsWindowsAPanelDroppedPastTheEdgeComesBack)
{
    docking_.dock("Test", DockSlot::Left, 0.3f);
    frames(6);
    docking_.undock("Test");
    frames(6);
    const ImGuiWindow* window = ImGui::FindWindowByName("Test");
    ASSERT_TRUE(window && window->DockNode && window->DockNode->HostWindow);
    ImGuiWindow* host = window->DockNode->HostWindow;
    ImGui::SetWindowPos(host, ImVec2(1190.0f, 690.0f), ImGuiCond_Always);
    frames(6);
    EXPECT_GE(host->Pos.x, WORKSPACE.x);
    EXPECT_GE(host->Pos.y, WORKSPACE.y);
    EXPECT_LE(host->Pos.x + host->Size.x, WORKSPACE.x + WORKSPACE.w + 1.0f);
    EXPECT_LE(host->Pos.y + host->Size.y, WORKSPACE.y + WORKSPACE.h + 1.0f);
}

// Taking a panel out frees the node of the canvas.  Its place in the tree is
// taken by another, but Dear ImGui's own pointer to it is old until DockSpace().
TEST_F(PanelDockingTest, ThePlaceOfTheCanvasIsKnownRightAfterAPanelLeft)
{
    for (const DockSlot slot : {DockSlot::Left, DockSlot::Right, DockSlot::Bottom})
    {
        docking_.dock("Test", slot, 0.3f);
        frames(6);
        ASSERT_TRUE(docking_.is_docked("Test"));
        docking_.undock("Test");
        // What was asked for in the same frame splits the canvas again.
        docking_.dock("Another", slot, 0.3f);
        frames(6);
        EXPECT_FALSE(docking_.is_docked("Test"));
    }
}

// The place of a closed panel stayed empty until the mouse moved.
TEST_F(PanelDockingTest, StaysAwakeWhileTheCanvasTakesThePlaceOfAClosedPanel)
{
    docking_.dock("Test", DockSlot::Left, 0.3f);
    docking_.panels_shown(1);
    frames(8);
    ASSERT_FALSE(docking_.settling());
    const auto canvas_width = []
    {
        const ImGuiWindow* host = ImGui::FindWindowByName("host");
        return ImGui::DockBuilderGetCentralNode(ImHashStr("space", 0, host->ID))->Size.x;
    };
    EXPECT_LT(canvas_width(), WORKSPACE.w * 0.8f);

    panel_->set_visible(false);
    docking_.panels_shown(0);
    int drawn = 0;
    for (; docking_.settling() && drawn < 60; ++drawn)
        frames(1);
    EXPECT_GT(drawn, 0);
    EXPECT_NEAR(canvas_width(), WORKSPACE.w, 1.0f);
}

// A tooltip can open in a frame that is not drawn (minimised, no swapchain
// image).  The platform backend's next frame uses the window of every listed
// viewport: Spectra crashed there when it was minimised with a panel outside.
TEST_F(PanelDockingTest, EveryViewportHasItsWindowAfterAnUndrawnFrame)
{
    fake_platform();
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    ImGuiViewport*   main     = ImGui::GetMainViewport();

    ui::init_platform_windows();
    ASSERT_TRUE(ui::platform_windows_enabled());
    for (int i = 0; i < 4; ++i)
    {
        ui::finish_undrawn_frame();
        for (const ImGuiViewport* v : platform.Viewports)
            EXPECT_NE(v->PlatformHandle, nullptr) << "frame " << i;
        ui::platform_windows_new_frame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(1500.0f, 200.0f));
        ImGui::Begin("outside");
        ImGui::End();
        ImGui::EndFrame();   // and nothing is presented
    }
    EXPECT_EQ(platform.Viewports.Size, 2);
    ui::finish_undrawn_frame();
    ui::shutdown_platform_windows();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// A press on a panel outside moves the focus between two windows.  When a frame
// came between "lost" and "gained", the mouse button counted as released and the
// drag did nothing.
TEST_F(PanelDockingTest, ADragOutlivesTheFocusGoingToAnotherWindow)
{
    fake_platform();
    ui::init_platform_windows();
    ImGuiIO&   io    = ImGui::GetIO();
    const auto frame = [](int count = 1)
    {
        for (int i = 0; i < count; ++i)
        {
            ui::finish_undrawn_frame();
            ui::platform_windows_new_frame();
            ImGui::NewFrame();
            ImGui::EndFrame();
        }
    };
    frame(2);
    io.AddMousePosEvent(50.0f, 50.0f);
    io.AddMouseButtonEvent(0, true);
    frame(2);
    ASSERT_TRUE(ImGui::IsMouseDown(0));

    window_focused = false;
    io.AddFocusEvent(false);
    frame();
    EXPECT_TRUE(ImGui::IsMouseDown(0));
    EXPECT_TRUE(ui::platform_windows_need_frame());   // it may be lost for good
    window_focused = true;
    io.AddFocusEvent(true);
    frame(10);
    EXPECT_TRUE(ImGui::IsMouseDown(0));
    EXPECT_FALSE(ui::platform_windows_need_frame());

    // To another application: the button is released.
    window_focused = false;
    io.AddFocusEvent(false);
    frame(10);
    EXPECT_FALSE(ImGui::IsMouseDown(0));
    EXPECT_FALSE(ui::platform_windows_need_frame());

    window_focused = true;
    ui::shutdown_platform_windows();
    ImGuiViewport* main  = ImGui::GetMainViewport();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// The start page, the card of a dragged tab and the shade of dialogs are drawn
// behind or over all windows.  Dear ImGui takes the viewport of the current
// window for that, and with panels outside its implicit window had one of its
// own that is never shown: the card was black and the start page lost its logo.
TEST_F(PanelDockingTest, WhatIsDrawnBehindAndOverAllWindowsIsInTheSpectraWindow)
{
    fake_platform();
    ui::init_platform_windows();
    ImGuiViewport* main = ImGui::GetMainViewport();
    for (int i = 0; i < 3; ++i)
    {
        ui::finish_undrawn_frame();
        ui::platform_windows_new_frame();
        ImGui::NewFrame();
        ui::keep_windows_in_main();
        EXPECT_EQ(ImGui::GetBackgroundDrawList(), ImGui::GetBackgroundDrawList(main)) << i;
        EXPECT_EQ(ImGui::GetForegroundDrawList(), ImGui::GetForegroundDrawList(main)) << i;
        EXPECT_EQ(ImGui::GetWindowViewport(), main) << i;
        {
            // A panel outside keeps its own.
            const ui::PlatformWindowScope outside;
            ImGui::SetNextWindowPos(ImVec2(1500.0f, 200.0f));
            ImGui::Begin("outside");
            EXPECT_NE(ImGui::GetWindowViewport(), main) << i;
            ImGui::End();
        }
        EXPECT_EQ(ImGui::GetWindowViewport(), main) << i;
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2(9, 9), IM_COL32_WHITE);
        ui::platform_windows_end_frame();
        ImGui::Render();
        EXPECT_GT(ImGui::GetDrawData()->TotalVtxCount, 0) << i;
        ui::present_platform_windows();
    }
    EXPECT_EQ(ImGui::GetPlatformIO().Viewports.Size, 2);   // the window and the panel
    ui::shutdown_platform_windows();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// A panel that floats is an OS window above the Spectra window.  A dialog, menu
// or the command palette is a part of the Spectra window, so the panel hid it.
TEST_F(PanelDockingTest, APanelIsUnderTheDialogsAndMenusItOverlaps)
{
    fake_platform();
    ui::init_platform_windows();
    ImGuiViewport* main        = ImGui::GetMainViewport();
    bool           dialog      = false;
    bool           palette     = false;
    ImVec2         panel_pos   = ImVec2(400.0f, 200.0f);
    int            panel_verts = 0;   // of the panel in the Spectra window
    const auto     frame       = [&](int count)
    {
        for (int i = 0; i < count; ++i)
        {
            ui::finish_undrawn_frame();
            ui::platform_windows_new_frame();
            ImGui::NewFrame();
            ui::keep_windows_in_main();
            {
                const ui::PlatformWindowScope outside;
                ImGui::SetNextWindowPos(panel_pos);
                ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f));
                ImGui::Begin("panel", nullptr, ImGuiWindowFlags_NoFocusOnAppearing);
                ImGui::TextUnformatted("text");
                ImGui::End();
            }
            if (dialog && !ImGui::IsPopupOpen("dialog"))
                ImGui::OpenPopup("dialog");
            ImGui::SetNextWindowPos(ImVec2(500.0f, 300.0f));
            ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
            if (ImGui::BeginPopupModal("dialog"))
            {
                if (!dialog)
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (palette)
            {
                ImGui::SetNextWindowPos(ImVec2(500.0f, 300.0f));
                ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
                ImGui::SetNextWindowFocus();
                ImGui::Begin("palette");
                ImGui::End();
            }
            ui::platform_windows_end_frame();
            ImGui::Render();
            panel_verts = 0;
            for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists)
                if (list == ImGui::FindWindowByName("panel")->DrawList)
                    panel_verts += list->VtxBuffer.Size;
            ui::present_platform_windows();
            ui::release_platform_windows();
        }
    };
    const auto in_main = [&]() { return ImGui::FindWindowByName("panel")->Viewport == main; };

    windows_shown = 0;
    frame(4);
    EXPECT_FALSE(in_main());
    EXPECT_EQ(windows_shown, 1);

    dialog = true;
    frame(4);
    EXPECT_TRUE(in_main());
    EXPECT_GT(panel_verts, 0);
    dialog = false;
    frame(4);
    EXPECT_FALSE(in_main());
    EXPECT_EQ(panel_verts, 0);
    EXPECT_EQ(windows_shown, 2);   // the same window, shown again
    EXPECT_FALSE(ui::platform_windows_need_frame());

    palette = true;
    frame(4);
    EXPECT_TRUE(in_main());
    // Beside it the panel keeps its window.
    panel_pos = ImVec2(1500.0f, 200.0f);
    frame(4);
    EXPECT_FALSE(in_main());

    ui::finish_undrawn_frame();
    ui::shutdown_platform_windows();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// A drop-down list that does not fit in its panel's window has one of its own.  It
// belonged to the Spectra window as the panel does, and a window manager is free to
// put the panel, which has the focus, above it.
TEST_F(PanelDockingTest, AListBelongsToTheWindowOfItsPanel)
{
    fake_platform();
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    ImGuiViewport*   main     = ImGui::GetMainViewport();
    // Every window is another one here.
    platform.Platform_CreateWindow = [](ImGuiViewport* v)
    { v->PlatformUserData = v->PlatformHandle = new int; };
    platform.Platform_DestroyWindow = [](ImGuiViewport* v)
    {
        if (v->PlatformHandle != &fake_window)
            delete static_cast<int*>(v->PlatformHandle);
    };
    ui::init_platform_windows();

    const char* const panels[]    = {"left", "right"};
    int               opens       = 0;   // the panel whose list is open
    bool              left_leaves = false;
    const auto        frame       = [&](int count = 1)
    {
        for (int i = 0; i < count; ++i)
        {
            ui::finish_undrawn_frame();
            ui::platform_windows_new_frame();
            ImGui::NewFrame();
            ui::keep_windows_in_main();
            for (int n = 0; n < 2; ++n)
            {
                std::optional<ui::PlatformWindowScope> outside;
                if (n != 0 || !left_leaves)
                    outside.emplace();
                ImGui::SetNextWindowPos(ImVec2(1300.0f + 500.0f * static_cast<float>(n), 200.0f));
                ImGui::SetNextWindowSize(ImVec2(300.0f, 100.0f));
                ImGui::Begin(panels[n]);
                if (opens == n && !ImGui::IsPopupOpen("list"))
                    ImGui::OpenPopup("list");
                ui::PlatformWindowScope list_outside;
                ImGui::SetNextWindowSize(ImVec2(200.0f, 300.0f));
                if (ImGui::BeginPopup("list"))
                {
                    if (opens != n)
                        ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
                ImGui::End();
            }
            ui::platform_windows_end_frame();
            ImGui::Render();
            ui::present_platform_windows();
            ui::release_platform_windows();
        }
    };
    const auto window_of = [](const char* name) -> void*
    {
        const ImGuiWindow* w = ImGui::FindWindowByName(name);
        return w && w->Viewport ? w->Viewport->PlatformHandle : nullptr;
    };
    const auto list = []() -> void*
    {
        const auto& open = ImGui::GetCurrentContext()->OpenPopupStack;
        return open.empty() || !open[0].Window ? nullptr : open[0].Window->Viewport->PlatformHandle;
    };

    frame(4);
    ASSERT_NE(list(), nullptr);
    ASSERT_NE(list(), window_of("left"));
    EXPECT_EQ(ui::platform_window_owner(window_of("left")), main->PlatformHandle);
    EXPECT_EQ(ui::platform_window_owner(list()), window_of("left"));

    opens = 1;
    frame(6);
    ASSERT_NE(list(), nullptr);
    EXPECT_EQ(ui::platform_window_owner(list()), window_of("right"));

    // The panel goes back into the Spectra window with its list open.  The OS closes
    // what belongs to a window that is closed.
    opens = 0;
    frame(6);
    ASSERT_EQ(ui::platform_window_owner(list()), window_of("left"));
    left_leaves = true;
    frame(6);
    ASSERT_NE(list(), nullptr);
    ASSERT_NE(list(), main->PlatformHandle);
    ASSERT_EQ(window_of("left"), main->PlatformHandle);
    EXPECT_EQ(ui::platform_window_owner(list()), main->PlatformHandle);

    ui::finish_undrawn_frame();
    ui::shutdown_platform_windows();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// The x in the title bar of the panel's window: the panel was closed, but its
// empty window stayed until the mouse moved.
TEST_F(PanelDockingTest, FramesAreDrawnUntilTheWindowOfAClosedPanelIsGone)
{
    fake_platform();
    ui::init_platform_windows();
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    ImGuiViewport*   main     = ImGui::GetMainViewport();
    const auto       draw     = [&]()
    {
        ui::finish_undrawn_frame();
        ui::platform_windows_new_frame();
        ImGui::NewFrame();
        ui::keep_windows_in_main();
        if (panel_->visible())
        {
            const ui::PlatformWindowScope outside;
            ImGui::SetNextWindowPos(ImVec2(1500.0f, 200.0f), ImGuiCond_FirstUseEver);
            docking_.before_panel();
            panel_->draw();
            (void)docking_.after_panel(*panel_);
        }
        ui::platform_windows_end_frame();
        ImGui::Render();
        ui::present_platform_windows();
        ui::release_platform_windows();
    };
    for (int i = 0; i < 6; ++i)
        draw();
    ASSERT_EQ(platform.Viewports.Size, 2);
    ASSERT_TRUE(panel_->visible());
    EXPECT_FALSE(ui::platform_windows_need_frame());

    platform.Viewports[1]->PlatformRequestClose = true;
    for (int i = 0; i < 2; ++i)   // the panel's last frame, and one without it
        draw();
    // Then as the app does: only while something asks for a frame.
    for (int i = 0; i < 20 && ui::platform_windows_need_frame(); ++i)
        draw();
    EXPECT_FALSE(panel_->visible());
    EXPECT_EQ(platform.Viewports.Size, 1);

    ui::finish_undrawn_frame();
    ui::shutdown_platform_windows();
    main->PlatformHandle = main->PlatformUserData = nullptr;
}

// ─── Panels as they were left ───────────────────────────────────────────────

namespace
{
// A start of the app: its shell, with two panels of an add-on.
class ShellRun
{
   public:
    ShellRun(DockSlot log_slot, float log_width)
    {
        ui::ThemeManager::set_current(&themes_);
        themes_.ensure_initialized();
        ImGui::CreateContext();
        ImGuiIO& io           = ImGui::GetIO();
        io.IniFilename        = nullptr;
        io.DisplaySize        = ImVec2(1200.0f, 700.0f);
        io.DeltaTime          = 1.0f / 60.0f;
        unsigned char* pixels = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        // As the app does: before the first frame.
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        shell_ = std::make_unique<SpectraAppShell>(&imgui_);
        shell_->ensure_initialized();
        add("test.list", "List", DockSlot::Left, 0.0f);
        add("test.log", "Log", log_slot, log_width);
    }
    ~ShellRun()
    {
        shell_.reset();
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }
    ShellRun(const ShellRun&)            = delete;
    ShellRun& operator=(const ShellRun&) = delete;

    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            ImGui::NewFrame();
            shell_->follow_shown_panels();
            if (shell_->wants_dock_space())
                shell_->submit_dock_space(WORKSPACE);
            shell_->draw_movable_panels();
            ImGui::Render();
        }
    }
    SpectraAppShell& shell() { return *shell_; }
    LayoutManager&   layout() { return imgui_.get_layout_manager(); }

   private:
    void add(const char* id, const char* title, DockSlot slot, float width)
    {
        PanelInfo info;
        info.id    = id;
        info.title = title;
        info.slot  = slot;
        info.width = width;
        shell_->panels().add(std::make_unique<CallbackPanel>(info,
                                                             [title](bool* open)
                                                             {
                                                                 ImGui::Begin(title, open);
                                                                 ImGui::End();
                                                             }));
    }

    ui::ThemeManager                 themes_;
    ImGuiIntegration                 imgui_;
    std::unique_ptr<SpectraAppShell> shell_;
};

// Its place, and whether it is in front of the other tabs there.
struct PlaceOfPanel
{
    float x       = 0.0f;
    float w       = 0.0f;
    bool  docked  = false;
    bool  visible = false;
};

PlaceOfPanel place_of(const char* title)
{
    const ImGuiWindow* window = ImGui::FindWindowByName(title);
    if (!window)
        return {};
    return {window->Pos.x, window->Size.x, window->DockIsActive, !window->Hidden};
}
}   // namespace

TEST(PanelsAsLeft, ComeBackAtTheirSideAndSize)
{
    std::string              docking;
    std::vector<std::string> open;
    PlaceOfPanel             log;
    {
        // The user has the log at the right, wider than usual.
        ShellRun run(DockSlot::Right, 330.0f);
        run.shell().set_panel_visible("test.log", true);
        run.frames(6);
        run.shell().set_panel_visible("test.list", true);
        run.frames(6);
        log     = place_of("Log");
        docking = run.shell().docking();
        open    = run.shell().open_panels();
        ASSERT_TRUE(log.docked);
        EXPECT_NEAR(log.x + log.w, WORKSPACE.x + WORKSPACE.w, 2.0f);
        EXPECT_NEAR(log.w, 330.0f, 6.0f);
    }
    EXPECT_EQ(open, (std::vector<std::string>{"test.log", "test.list"}));   // oldest first
    ASSERT_FALSE(docking.empty());

    // It goes to the left by itself.
    ShellRun again(DockSlot::Left, 0.0f);
    again.shell().restore_panels(open, docking);
    EXPECT_EQ(again.shell().open_panels(), open);
    again.frames(6);
    const PlaceOfPanel now = place_of("Log");
    EXPECT_TRUE(now.docked);
    EXPECT_NEAR(now.x, log.x, 2.0f);
    EXPECT_NEAR(now.w, log.w, 2.0f);
    EXPECT_NEAR(place_of("List").x, WORKSPACE.x, 2.0f);
}

TEST(PanelsAsLeft, AClosedPanelKeepsItsSideToo)
{
    std::string docking;
    {
        ShellRun run(DockSlot::Right, 330.0f);
        run.shell().set_panel_visible("test.log", true);
        run.frames(6);
        run.shell().set_panel_visible("test.log", false);
        run.frames(3);
        docking = run.shell().docking();
    }
    ShellRun again(DockSlot::Left, 0.0f);
    again.shell().restore_panels({}, docking);
    again.frames(4);
    EXPECT_TRUE(again.shell().open_panels().empty());
    again.shell().set_panel_visible("test.log", true);
    again.frames(6);
    EXPECT_NEAR(place_of("Log").x + place_of("Log").w, WORKSPACE.x + WORKSPACE.w, 2.0f);
}

// What is not known any more, and the panels that open by themselves.
TEST(PanelsAsLeft, OfSpectrasOwnPanelsOnlyTheseStayOpen)
{
    ShellRun run(DockSlot::Right, 0.0f);
    run.layout().set_inspector_visible(true);
    run.shell().set_panel_visible("test.log", true);
    run.shell().restore_panels({"core.data", "core.settings", "gone.panel"}, "");
    EXPECT_TRUE(run.layout().is_left_panel_visible());
    EXPECT_FALSE(run.layout().is_inspector_visible());
    // An add-on opened this one, for what it was started with.
    EXPECT_TRUE(run.shell().panel_visible("test.log"));
    EXPECT_EQ(run.shell().open_panels(), (std::vector<std::string>{"core.data", "test.log"}));
}

TEST(PanelsAsLeft, ResetPutsEveryPanelAtItsUsualPlace)
{
    std::string docking;
    {
        ShellRun run(DockSlot::Right, 330.0f);
        run.shell().set_panel_visible("test.log", true);
        run.frames(6);
        docking = run.shell().docking();
    }
    ShellRun run(DockSlot::Left, 0.0f);
    run.shell().restore_panels({"test.log"}, docking);
    run.frames(6);
    ASSERT_GT(place_of("Log").x, WORKSPACE.x + 300.0f);

    run.shell().reset_panels({"core.inspector"});
    EXPECT_FALSE(run.shell().panel_visible("test.log"));
    EXPECT_TRUE(run.layout().is_inspector_visible());
    run.frames(3);
    run.shell().set_panel_visible("test.log", true);
    run.frames(6);
    EXPECT_TRUE(place_of("Log").docked);
    EXPECT_NEAR(place_of("Log").x, WORKSPACE.x, 2.0f);

    // From then on it stays where it is put.
    const float width = place_of("Log").w;
    run.shell().set_panel_visible("test.log", false);
    run.frames(3);
    run.shell().set_panel_visible("test.log", true);
    run.frames(6);
    EXPECT_NEAR(place_of("Log").x, WORKSPACE.x, 2.0f);
    EXPECT_NEAR(place_of("Log").w, width, 2.0f);
}

TEST(DockingText, HasThePanelsAndNothingElse)
{
    const std::string all      = "[Window][Settings]\nPos=10,20\nSize=300,400\nCollapsed=0\n\n"
                                 "[Window][Topics]\nPos=60,60\nSize=300,400\nCollapsed=0\n"
                                 "DockId=0x00000005,0\n\n"
                                 "[Window][Log Browser]\nPos=60,60\nSize=32,35\nCollapsed=0\n\n"
                                 "[Table][0x12345678,2]\nColumn 0  Weight=1.0\n\n"
                                 "[Docking][Data]\nDockSpace ID=0x1 Pos=0,0 Size=9,9 CentralNode=1\n\n";
    const std::string panels[] = {"Topics", "Log Browser"};
    const std::string text     = docking_text(all, panels);
    EXPECT_EQ(text.find("Settings"), std::string::npos);
    EXPECT_EQ(text.find("Table"), std::string::npos);
    EXPECT_NE(text.find("[Window][Topics]\nPos=60,60\nSize=300,400\nCollapsed=0\nDockId="),
              std::string::npos);
    EXPECT_NE(text.find("[Window][Log Browser]"), std::string::npos);
    EXPECT_NE(text.find("[Docking][Data]\nDockSpace"), std::string::npos);
    // The panel of an add-on that is not there now keeps its place.
    EXPECT_NE(docking_text(all, {}).find("[Window][Topics]"), std::string::npos);
    // No panel has a place.
    EXPECT_EQ(docking_text("[Window][Settings]\nPos=1,1\n\n[Docking][Data]\n\n", panels), "");
    EXPECT_EQ(docking_text("", panels), "");
}

TEST(DockingText, SizesFollowTheScale)
{
    EXPECT_EQ(scaled_docking_text("Pos=60,60\nSize=300,401\nDockId=0x00000005,0\n"
                                  "DockNode ID=0x2 Parent=0x1 SizeRef=240,600 Selected=0x300\n",
                                  1.5f),
              "Pos=60,60\nSize=450,602\nDockId=0x00000005,0\n"
              "DockNode ID=0x2 Parent=0x1 SizeRef=360,900 Selected=0x300\n");
    EXPECT_EQ(scaled_docking_text("Size=", 2.0f), "Size=");
    EXPECT_EQ(scaled_docking_text("Size=1", 2.0f), "Size=2");
    EXPECT_EQ(scaled_docking_text("no sizes", 2.0f), "no sizes");
}

#else
TEST(PanelDocking, SkippedWithoutImGui)
{
    SUCCEED();
}
#endif
