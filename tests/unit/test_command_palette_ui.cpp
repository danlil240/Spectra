// The command palette as drawn: size at a larger UI scale, in a small window,
// and its dimming.  Rendered headlessly in a bare ImGui context.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <string>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "ui/commands/command_palette.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;

class CommandPaletteUi : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&tm_);
        tm_.ensure_initialized();
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        tm_.apply_to_imgui();
        for (int i = 0; i < 40; ++i)
            reg_.register_command("cmd." + std::to_string(i),
                                  "Command " + std::to_string(i),
                                  []() {});
        palette_.set_command_registry(&reg_);
    }
    void TearDown() override
    {
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }

    // Opens the palette and draws until its opening animation is over.
    void show(float w, float h)
    {
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(w, h);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        palette_.open();
        for (int i = 0; i < 120; ++i)
        {
            ImGui::NewFrame();
            palette_.draw(w, h);
            ImGui::Render();
        }
        window_ = ImGui::FindWindowByName("##command_palette");
        ASSERT_NE(window_, nullptr);
    }
    // Height of the part that lists the commands.
    float list_height() const
    {
        for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && std::string(w->Name).find("palette_results") != std::string::npos)
                return w->Size.y;
        return 0.0f;
    }

    ui::ThemeManager tm_;
    CommandRegistry  reg_;
    CommandPalette   palette_;
    ImGuiWindow*     window_ = nullptr;
};

// The box kept its 560 x 420 pixels at 200 %, where they show two commands.
TEST_F(CommandPaletteUi, GrowsWithTheUiScale)
{
    show(1600, 1200);
    const ImVec2 at_100   = window_->Size;
    const float  list_100 = list_height();
    palette_.close();
    tm_.set_ui_scale(2.0f);
    show(3200, 2400);
    EXPECT_NEAR(window_->Size.x, at_100.x * 2.0f, 4.0f);
    EXPECT_NEAR(window_->Size.y, at_100.y * 2.0f, 8.0f);
    EXPECT_NEAR(list_height(), list_100 * 2.0f, 20.0f);
}

// It ran past the lower edge of a small window.
TEST_F(CommandPaletteUi, StaysInsideASmallWindow)
{
    show(720, 432);
    EXPECT_LT(window_->Pos.y + window_->Size.y, 432.0f);
    EXPECT_GT(list_height(), 100.0f);
    palette_.close();
    show(400, 300);
    EXPECT_GE(window_->Pos.x, 0.0f);
    EXPECT_LE(window_->Pos.x + window_->Size.x, 400.0f);
    EXPECT_LT(window_->Pos.y + window_->Size.y, 300.0f);
}

// The dimming left out a square around the palette: its round corners stood on
// the undimmed plot.
TEST_F(CommandPaletteUi, DimsTheWindowUpToTheRoundCorners)
{
    show(1600, 1200);
    const ImVec2 corner(window_->Pos.x + 1.0f, window_->Pos.y + 1.0f);
    const auto&  windows = ImGui::GetCurrentContext()->Windows;
    bool         dimmed  = false;
    for (const ImGuiWindow* w : windows)
    {
        if (w == window_)
            break;   // drawn from here on: above the palette
        const ImDrawList* dl = w->DrawList;
        for (int i = 0; w->Active && i + 2 < dl->IdxBuffer.Size; i += 3)
        {
            ImVec2 p[3];
            for (int k = 0; k < 3; ++k)
                p[k] = dl->VtxBuffer[dl->IdxBuffer[i + k]].pos;
            dimmed |= ImTriangleContainsPoint(p[0], p[1], p[2], corner);
        }
    }
    EXPECT_TRUE(dimmed);
}

#endif   // SPECTRA_USE_IMGUI
