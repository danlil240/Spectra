// The keyboard in open lists and menus, and the clear button of the search box, drawn in a
// bare ImGui context without a GPU.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <cstring>
    #include <functional>
    #include <imgui.h>
    #include <string>

    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/theme.hpp"

namespace
{

class PopupKeysTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        spectra::ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(800.0f, 600.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        spectra::ui::ThemeManager::set_current(nullptr);
    }

    void frame(const std::function<void()>& content)
    {
        spectra::ui::update_popup_navigation();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(300, 400));
        ImGui::Begin("window", nullptr, ImGuiWindowFlags_NoTitleBar);
        content();
        ImGui::End();
        ImGui::Render();
    }

    void click(ImVec2 pos, const std::function<void()>& content)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(pos.x, pos.y);
        frame(content);
        frame(content);
        io.AddMouseButtonEvent(0, true);
        frame(content);
        io.AddMouseButtonEvent(0, false);
        frame(content);
        frame(content);
    }

    void press(ImGuiKey key, const std::function<void()>& content)
    {
        ImGui::GetIO().AddKeyEvent(key, true);
        frame(content);
        ImGui::GetIO().AddKeyEvent(key, false);
        frame(content);
    }

    spectra::ui::ThemeManager theme_;
};

}   // namespace

TEST_F(PopupKeysTest, ArrowsMoveInAnOpenListAndDoNotReachThePlot)
{
    int        chosen = 0;
    ImVec2     combo;
    const auto content = [&]()
    {
        const char* names[] = {"a", "b", "c", "d"};
        if (ImGui::BeginCombo("##topic", names[chosen]))
        {
            for (int i = 0; i < 4; ++i)
            {
                if (ImGui::Selectable(names[i], chosen == i))
                    chosen = i;
                if (chosen == i)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        else
        {
            const ImVec2 min = ImGui::GetItemRectMin();
            combo            = ImVec2(min.x + 20.0f, min.y + 5.0f);
        }
    };
    frame(content);
    EXPECT_FALSE(spectra::ui::list_or_menu_open());
    click(combo, content);
    ASSERT_TRUE(spectra::ui::list_or_menu_open());
    EXPECT_TRUE(ImGui::GetIO().WantCaptureKeyboard);

    press(ImGuiKey_DownArrow, content);
    press(ImGuiKey_DownArrow, content);
    press(ImGuiKey_Enter, content);
    EXPECT_EQ(chosen, 2);
    frame(content);
    EXPECT_FALSE(spectra::ui::list_or_menu_open());
    frame(content);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureKeyboard);   // the plot has the keys again
}

// Tab, G and Delete in the Export dialog acted on the plot behind it.
TEST_F(PopupKeysTest, ADialogKeepsTheKeysWhileItHasTheFocus)
{
    bool       open    = false;
    const auto content = [&]()
    {
        if (!open)
            return;
        ImGui::SetNextWindowPos(ImVec2(400, 100));
        ImGui::SetNextWindowSize(ImVec2(200, 200));
        ImGui::Begin("dialog", &open);
        spectra::ui::take_dialog_keys();
        ImGui::BeginChild("body");
        ImGui::Button("OK");
        ImGui::EndChild();
        ImGui::End();
    };
    frame(content);
    EXPECT_FALSE(spectra::ui::dialog_has_keys());
    open = true;
    frame(content);
    EXPECT_TRUE(spectra::ui::dialog_has_keys());
    click(ImVec2(420, 140), content);   // in its child window
    EXPECT_TRUE(spectra::ui::dialog_has_keys());
    click(ImVec2(100, 100), content);   // the window behind it
    EXPECT_FALSE(spectra::ui::dialog_has_keys());
    click(ImVec2(500, 250), content);
    EXPECT_TRUE(spectra::ui::dialog_has_keys());
    open = false;
    frame(content);
    frame(content);
    EXPECT_FALSE(spectra::ui::dialog_has_keys());
}

TEST_F(PopupKeysTest, ATextFieldInAPopupKeepsTheKeys)
{
    char       text[64] = "";
    bool       open     = true;
    bool       active   = false;
    const auto content  = [&]()
    {
        if (open)
            ImGui::OpenPopup("rename");
        open = false;
        if (ImGui::BeginPopup("rename"))
        {
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere();
            ImGui::InputText("##name", text, sizeof(text));
            active = ImGui::IsItemActive();
            ImGui::Button("OK");
            ImGui::EndPopup();
        }
    };
    for (int i = 0; i < 4; ++i)
        frame(content);
    ASSERT_TRUE(active);
    EXPECT_FALSE(spectra::ui::list_or_menu_open());
    press(ImGuiKey_DownArrow, content);
    frame(content);
    EXPECT_TRUE(active);
    ImGui::GetIO().AddInputCharactersUTF8("x");
    frame(content);
    frame(content);
    EXPECT_STREQ(text, "x");
}

TEST_F(PopupKeysTest, ClearButtonWorksWhileTheSearchIsEdited)
{
    char       text[64] = "";
    ImVec2     min, max;
    float      below   = 0.0f;
    const auto content = [&]()
    {
        spectra::ui::widgets::search_box(text, sizeof(text), "Search");
        below = ImGui::GetCursorScreenPos().y;
        min   = ImGui::GetItemRectMin();
        max   = ImGui::GetItemRectMax();
    };
    frame(content);   // the theme takes effect after this frame
    frame(content);
    const float below_empty = below;
    const float field_right = max.x;
    const float field_mid   = (min.y + max.y) * 0.5f;
    click(ImVec2(60.0f, field_mid), content);
    ImGui::GetIO().AddInputCharactersUTF8("imu");
    frame(content);
    frame(content);
    ASSERT_STREQ(text, "imu");
    EXPECT_EQ(below, below_empty);   // the button does not push the list down

    click(ImVec2(field_right - 13.0f, field_mid), content);
    EXPECT_STREQ(text, "");
    frame(content);
    EXPECT_STREQ(text, "");
}

#endif   // SPECTRA_USE_IMGUI
