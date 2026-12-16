// A submenu of a context menu tall enough to scroll ("Plot as" in the series
// menu) opens beside the menu's outer edge, scrollbar included, and stays
// drawn above the menu after its row is clicked.

#include <gtest/gtest.h>

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)

    #include <string>

    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/overlay/submenu_placement.hpp"

namespace
{

class SubmenuPlacementTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1000.0f, 600.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
        ImGui::GetStyle().ScrollbarSize = 10.0f;   // as the app's theme
    }

    void TearDown() override { ImGui::DestroyContext(); }

    // One frame: a full-screen host window, the context menu (`rows` rows,
    // the "Plot as" submenu third) and, as the app does, the z-order pass
    // before Render().
    void frame(bool open_menu, int rows = 60)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("##host",
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBringToFrontOnFocus
                         | ImGuiWindowFlags_NoSavedSettings);
        if (open_menu)
            ImGui::OpenPopup("##ctx");
        if (ImGui::BeginPopup("##ctx"))
        {
            const spectra::ui::SubmenusBesideScrollbar beside;
            parent_ = ImGui::GetCurrentWindow();
            for (int i = 0; i < rows; ++i)
            {
                if (i == 2)
                {
                    const bool open = ImGui::BeginMenu("Plot as");
                    plot_as_row_    = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    if (open)
                    {
                        ImGui::MenuItem("Line", nullptr, true);
                        ImGui::MenuItem("Scatter");
                        ImGui::MenuItem("Bar");
                        ImGui::MenuItem("Histogram");
                        ImGui::EndMenu();
                    }
                    continue;
                }
                ImGui::Selectable(("Item " + std::to_string(i)).c_str());
            }
            ImGui::EndPopup();
        }
        ImGui::End();
        spectra::ui::keep_submenus_above_parents();
        ImGui::Render();
    }

    // Opens the menu with its top-left corner at `at`, then hovers "Plot as".
    void open_plot_as(ImVec2 at, int rows = 60)
    {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        frame(true, rows);
        for (int k = 0; k < 3; ++k)
            frame(false, rows);
        const ImVec2 c = plot_as_row_.GetCenter();
        ImGui::GetIO().AddMousePosEvent(c.x, c.y);
        for (int k = 0; k < 3; ++k)
            frame(false, rows);
    }

    void click_plot_as(int rows = 60)
    {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(false, rows);
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        for (int k = 0; k < 3; ++k)
            frame(false, rows);
    }

    static ImGuiWindow* submenu()
    {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        return g.OpenPopupStack.Size >= 2 ? g.OpenPopupStack[1].Window : nullptr;
    }

    ImGuiWindow* parent_ = nullptr;
    ImRect       plot_as_row_;
};

}   // namespace

TEST_F(SubmenuPlacementTest, OpensBesideTheScrollbarOfATallMenu)
{
    open_plot_as(ImVec2(300.0f, 20.0f));
    ASSERT_NE(parent_, nullptr);
    ASSERT_TRUE(parent_->ScrollbarY) << "the menu must be tall enough to scroll";
    ImGuiWindow* sub = submenu();
    ASSERT_NE(sub, nullptr);
    ASSERT_TRUE(sub->Active);
    // Left edge on the parent's outer edge, not over its scrollbar.
    EXPECT_GE(sub->Pos.x, parent_->Pos.x + parent_->Size.x - 0.5f);
    EXPECT_GT(ImGui::FindWindowDisplayIndex(sub), ImGui::FindWindowDisplayIndex(parent_));
}

TEST_F(SubmenuPlacementTest, StaysAboveTheMenuAfterItsRowIsClicked)
{
    open_plot_as(ImVec2(300.0f, 20.0f));
    click_plot_as();
    ImGuiWindow* sub = submenu();
    ASSERT_NE(sub, nullptr) << "clicking the row keeps the submenu open";
    ASSERT_TRUE(sub->Active);
    EXPECT_GT(ImGui::FindWindowDisplayIndex(sub), ImGui::FindWindowDisplayIndex(parent_));
    // Drawn after (above) the menu.
    ImDrawData* data   = ImGui::GetDrawData();
    int         i_menu = -1, i_sub = -1;
    for (int i = 0; i < data->CmdListsCount; ++i)
    {
        if (data->CmdLists[i] == parent_->DrawList)
            i_menu = i;
        if (data->CmdLists[i] == sub->DrawList)
            i_sub = i;
    }
    ASSERT_GE(i_menu, 0);
    ASSERT_GE(i_sub, 0);
    EXPECT_GT(i_sub, i_menu);
}

TEST_F(SubmenuPlacementTest, FlipsLeftOfTheMenuWithoutRoomOnTheRight)
{
    open_plot_as(ImVec2(880.0f, 20.0f));
    ASSERT_NE(parent_, nullptr);
    ASSERT_TRUE(parent_->ScrollbarY);
    ImGuiWindow* sub = submenu();
    ASSERT_NE(sub, nullptr);
    // Left of the menu, overlapping at most ImGui's usual depth cue.
    EXPECT_LE(sub->Pos.x + sub->Size.x,
              parent_->Pos.x + ImGui::GetStyle().ItemInnerSpacing.x + 0.5f);
}

TEST_F(SubmenuPlacementTest, AShortMenuKeepsImGuisUsualPlacement)
{
    open_plot_as(ImVec2(300.0f, 20.0f), 6);
    ASSERT_NE(parent_, nullptr);
    ASSERT_FALSE(parent_->ScrollbarY);
    ImGuiWindow* sub = submenu();
    ASSERT_NE(sub, nullptr);
    EXPECT_NEAR(sub->Pos.x,
                parent_->Pos.x + parent_->Size.x - ImGui::GetStyle().ItemInnerSpacing.x,
                0.5f);
    // The scrollbar width read by the placement is restored.
    EXPECT_EQ(parent_->ScrollbarSizes.x, 0.0f);
}

TEST_F(SubmenuPlacementTest, RestoresTheScrollbarWidth)
{
    open_plot_as(ImVec2(300.0f, 20.0f));
    ASSERT_NE(parent_, nullptr);
    EXPECT_EQ(parent_->ScrollbarSizes.x, ImGui::GetStyle().ScrollbarSize);
}

#endif   // SPECTRA_USE_IMGUI && <imgui.h>
