#ifdef SPECTRA_USE_IMGUI
    #include <gtest/gtest.h>
    #include <memory>
    #include "imgui.h"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/shell/dock_slot.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"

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

// Without plugin panels that dock, the main window keeps its layout as is.
TEST(ShellDockSlot, DockSpaceOnlyForVisibleDockedExtensionPanels)
{
    ImGuiIntegration imgui;
    SpectraAppShell  shell(&imgui);
    EXPECT_FALSE(shell.wants_dock_space());

    shell.panels().add(panel("core.timeline", DockSlot::Bottom, true));
    EXPECT_FALSE(shell.wants_dock_space());   // core panels keep their own layout

    shell.panels().add(panel("ext.floating", DockSlot::Floating, true));
    EXPECT_FALSE(shell.wants_dock_space());

    shell.panels().add(panel("ext.right", DockSlot::Right, false));
    EXPECT_FALSE(shell.wants_dock_space());   // hidden

    shell.panels().set_visible("ext.right", true);
    EXPECT_TRUE(shell.wants_dock_space());
}
#else
    #include <gtest/gtest.h>
TEST(ShellDockSlot, SkippedWithoutImGui)
{
    SUCCEED();
}
#endif
