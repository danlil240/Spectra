#ifdef SPECTRA_USE_IMGUI
    #include <gtest/gtest.h>
    #include <memory>
    #include "imgui.h"
    #include "imgui_internal.h"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/shell/dock_slot.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;
using namespace spectra::ui::shell;

TEST(ShellDockSlot, MapsEachSlotToADirection)
{
    EXPECT_EQ(dock_dir_for(DockSlot::Left), static_cast<int>(ImGuiDir_Left));
    EXPECT_EQ(dock_dir_for(DockSlot::Right), static_cast<int>(ImGuiDir_Right));
    EXPECT_EQ(dock_dir_for(DockSlot::Bottom), static_cast<int>(ImGuiDir_Down));
    // The centre stays the figure canvas; floating panels never dock.
    EXPECT_EQ(dock_dir_for(DockSlot::Center), -1);
    EXPECT_EQ(dock_dir_for(DockSlot::Floating), -1);
}

TEST(ShellDockSlot, RatiosLeaveTheCanvasMostOfTheWindow)
{
    EXPECT_FLOAT_EQ(dock_ratio_for(DockSlot::Left), 0.22f);
    EXPECT_FLOAT_EQ(dock_ratio_for(DockSlot::Right), 0.26f);
    EXPECT_FLOAT_EQ(dock_ratio_for(DockSlot::Bottom), 0.28f);
    EXPECT_FLOAT_EQ(dock_ratio_for(DockSlot::Floating), 0.0f);
}

TEST(ShellDockSlot, SidesGiveWayToTheCanvas)
{
    using Widths = std::pair<float, float>;
    EXPECT_EQ(CanvasRoom::widths(1600.0f, 350.0f, 400.0f), (Widths{350.0f, 400.0f}));
    EXPECT_EQ(CanvasRoom::widths(820.0f, 350.0f, 0.0f), (Widths{350.0f, 0.0f}));
    const auto [left, right] = CanvasRoom::widths(820.0f, 350.0f, 450.0f);
    EXPECT_GE(820.0f - left - right, CanvasRoom::MIN_CANVAS);
    EXPECT_GT(right, left);
    EXPECT_GE(CanvasRoom::widths(300.0f, 350.0f, 450.0f).first, CanvasRoom::MIN_SIDE);
}

// A window made small and large again: the canvas has room, the sides come back.
TEST(ShellDockSlot, ASmallWindowKeepsACanvas)
{
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename    = nullptr;
    unsigned char* px = nullptr;
    int            w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    CanvasRoom room;
    ImGuiID    space = 0, left = 0, right = 0;
    const auto canvas = [&](float width)
    {
        for (int i = 0; i < 3; ++i)
        {
            io.DisplaySize = ImVec2(width, 600.0f);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::Begin("host", nullptr, ImGuiWindowFlags_NoDecoration);
            space = ImGui::GetID("space");
            room.apply(space, ImGui::GetContentRegionAvail().x);
            ImGui::DockSpace(space);
            room.after_dock_space();
            ImGui::End();
            ImGui::PopStyleVar();
            if (left == 0)
            {
                ImGuiID rest = 0;
                left  = ImGui::DockBuilderSplitNode(space, ImGuiDir_Left, 0.25f, nullptr, &rest);
                right = ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.4f, nullptr, &rest);
                ImGui::DockBuilderDockWindow("l", left);
                ImGui::DockBuilderDockWindow("r", right);
                ImGui::DockBuilderFinish(space);
            }
            for (const char* name : {"l", "r"})
            {
                ImGui::Begin(name);
                ImGui::End();
            }
            ImGui::Render();
        }
        const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(space);
        return central ? central->Size.x : 0.0f;
    };
    const float before = canvas(1600.0f);
    EXPECT_GT(before, 500.0f);
    EXPECT_GE(canvas(820.0f), CanvasRoom::MIN_CANVAS - 10.0f);   // the splitters
    EXPECT_NEAR(canvas(1600.0f), before, 2.0f);

    // The user drags the splitter of the left panel far to the right.
    const ImGuiDockNode* side = ImGui::DockBuilderGetNode(left);
    io.AddMousePosEvent(side->Pos.x + side->Size.x + 1.0f, 300.0f);
    canvas(1600.0f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    canvas(1600.0f);
    io.AddMousePosEvent(1500.0f, 300.0f);
    EXPECT_NEAR(canvas(1600.0f), CanvasRoom::MIN_CANVAS, 10.0f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    EXPECT_NEAR(canvas(1600.0f), CanvasRoom::MIN_CANVAS, 10.0f);
    const float wide = side->Size.x;
    // A double-click on it gives the usual width.
    io.AddMousePosEvent(side->Pos.x + side->Size.x + 1.0f, 300.0f);
    canvas(1600.0f);
    for (const bool down : {true, false, true, false})
    {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        canvas(1600.0f);
    }
    EXPECT_LT(side->Size.x, wide * 0.5f);
    EXPECT_NEAR(side->Size.x, 1600.0f * dock_ratio_for(DockSlot::Left), 4.0f);
    ImGui::DestroyContext();
}

namespace
{
std::unique_ptr<Panel> panel(const char* id, DockSlot slot, bool visible)
{
    PanelInfo info;
    info.id              = id;
    info.title           = id;
    info.slot            = slot;
    info.default_visible = visible;
    return std::make_unique<CallbackPanel>(info, [](bool*) {});
}
}   // namespace

// Without a panel that can dock, the main window keeps its layout as is.
TEST(ShellDockSlot, DockSpaceOnlyForVisiblePanelsThatDock)
{
    ImGuiIntegration imgui;
    SpectraAppShell  shell(&imgui);
    EXPECT_FALSE(shell.wants_dock_space());

    shell.panels().add(panel("core.timeline", DockSlot::Bottom, true));
    EXPECT_FALSE(shell.wants_dock_space());   // core panels keep their own layout

    PanelInfo logs;
    logs.id = logs.title = "core.logs";
    logs.movable         = true;
    shell.panels().add(std::make_unique<CallbackPanel>(logs, [](bool*) {}));
    shell.panels().set_visible("core.logs", true);
    EXPECT_TRUE(shell.wants_dock_space());   // but those that move dock
    shell.panels().set_visible("core.logs", false);

    // It opens floating, and can be dragged to a side of the window.
    shell.panels().add(panel("ext.floating", DockSlot::Floating, true));
    EXPECT_TRUE(shell.wants_dock_space());
    shell.panels().set_visible("ext.floating", false);

    shell.panels().add(panel("ext.right", DockSlot::Right, false));
    EXPECT_FALSE(shell.wants_dock_space());   // hidden

    shell.panels().set_visible("ext.right", true);
    EXPECT_TRUE(shell.wants_dock_space());
}

// The only docked panel, closed and opened again, floated over its old place.
TEST(ShellDockSlot, APanelComesBackDockedAfterNoneWasShown)
{
    ui::ThemeManager themes;
    ui::ThemeManager::set_current(&themes);
    themes.ensure_initialized();
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1200.0f, 700.0f);
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    unsigned char* pixels = nullptr;
    int            w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    {
        ImGuiIntegration imgui;
        SpectraAppShell  shell(&imgui);
        PanelInfo        info;
        info.id = info.title = "ext.left";
        info.slot            = DockSlot::Left;
        info.default_visible = true;
        shell.panels().add(std::make_unique<CallbackPanel>(info,
                                                           [](bool* open)
                                                           {
                                                               ImGui::Begin("ext.left", open);
                                                               ImGui::End();
                                                           }));
        bool       shown  = true;
        const auto frames = [&](int count)
        {
            for (int i = 0; i < count; ++i)
            {
                ImGui::NewFrame();
                shell.follow_shown_panels();
                if (shell.wants_dock_space())
                    shell.submit_dock_space({0.0f, 0.0f, 1200.0f, 700.0f});
                shell.panels().set_visible("ext.left", shown);   // as the nav rail does
                shell.draw_movable_panels();
                ImGui::Render();
            }
        };
        const auto docked = []
        {
            const ImGuiWindow* window = ImGui::FindWindowByName("ext.left");
            return window && window->DockIsActive
                   && ImGui::DockNodeGetRootNode(window->DockNode)->IsDockSpace();
        };
        frames(8);
        ASSERT_TRUE(docked());
        const float width = ImGui::FindWindowByName("ext.left")->Size.x;
        shown             = false;
        frames(8);
        shown = true;
        frames(8);
        EXPECT_TRUE(docked());
        EXPECT_NEAR(ImGui::FindWindowByName("ext.left")->Size.x, width, 1.0f);
    }
    ImGui::DestroyContext();
    ui::ThemeManager::set_current(nullptr);
}

// At 1024x768 Data, Inspector and Topics together left the plot less than 100 px.
TEST(ShellDockSlot, ANewSidePanelTakesTheRoomOfTheOldestOneInASmallWindow)
{
    ui::ThemeManager themes;
    ui::ThemeManager::set_current(&themes);
    themes.ensure_initialized();
    for (const float width : {921.0f, 1900.0f})
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(width, 552.0f);
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        unsigned char* pixels = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        ImGuiIntegration imgui;
        SpectraAppShell  shell(&imgui);
        shell.panels().add(panel("core.data", DockSlot::Left, false));
        shell.panels().add(panel("core.inspector", DockSlot::Right, false));
        shell.panels().add(panel("ext.topics", DockSlot::Left, false));
        imgui.get_layout_manager().set_inspector_visible(false);
        const auto open = [&](const char* id)
        {
            shell.set_panel_visible(id, true);
            ImGui::NewFrame();
            shell.follow_shown_panels();
            ImGui::Render();
        };
        open("core.data");
        open("core.inspector");
        // These two make room for each other in LayoutManager.
        EXPECT_TRUE(shell.panel_visible("core.data"));
        open("ext.topics");
        EXPECT_TRUE(shell.panel_visible("ext.topics"));
        EXPECT_TRUE(shell.panel_visible("core.inspector"));
        EXPECT_EQ(shell.panel_visible("core.data"), width > 1000.0f);
        EXPECT_EQ(imgui.get_layout_manager().is_left_panel_visible(), width > 1000.0f);
        open("core.data");
        EXPECT_TRUE(shell.panel_visible("core.data"));
        EXPECT_TRUE(shell.panel_visible("ext.topics"));
        EXPECT_EQ(shell.panel_visible("core.inspector"), width > 1000.0f);
        ImGui::DestroyContext();
    }
    ui::ThemeManager::set_current(nullptr);
}
#else
    #include <gtest/gtest.h>
TEST(ShellDockSlot, SkippedWithoutImGui)
{
    SUCCEED();
}
#endif
