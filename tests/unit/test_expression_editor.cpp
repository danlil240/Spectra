// test_expression_editor.cpp — typing in the Expression Editor: the list of fields after a
// '$', by keyboard and mouse, and its presets.  Real ImGui frames, no window.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <string>

#include "ui/expression_editor.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra::adapters::ros2;

namespace
{

class ExpressionEditorTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        spectra::ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 900.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        editor_.set_field_entries({{"/imu", "linear_acceleration.x"},
                                   {"/robot1/speed", "data"},
                                   {"/robot1/spin", "data"}});
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        spectra::ui::ThemeManager::set_current(nullptr);
    }

    void frame(int count = 1, bool focus = false)
    {
        for (; count > 0; --count)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(600.0f, 850.0f));
            ImGui::Begin("Expression Editor");
            if (focus)
                ImGui::SetKeyboardFocusHere();
            editor_.draw();
            ImGui::End();
            ImGui::Render();
        }
    }

    void type(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(2);
    }

    void press(ImGuiKey key)
    {
        ImGui::GetIO().AddKeyEvent(key, true);
        frame(40);   // long enough for the key to repeat
        ImGui::GetIO().AddKeyEvent(key, false);
        frame(2);
    }

    void press_once(ImGuiKey key)
    {
        ImGui::GetIO().AddKeyEvent(key, true);
        frame(2);
        ImGui::GetIO().AddKeyEvent(key, false);
        frame(2);
    }

    void click(float x, float y)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y);
        frame(2);
        io.AddMouseButtonEvent(0, true);
        frame(2);
        io.AddMouseButtonEvent(0, false);
        frame(2);
    }

    // The list of fields; null when it is closed.
    static const ImGuiWindow* list()
    {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        return g.OpenPopupStack.empty() ? nullptr : g.OpenPopupStack.back().Window;
    }

    spectra::ui::ThemeManager theme_;
    ExpressionEditor          editor_;
};

}   // namespace

TEST_F(ExpressionEditorTest, EnterAndTabTakeTheMarkedField)
{
    for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Tab})
    {
        SCOPED_TRACE(ImGui::GetKeyName(key));
        editor_.set_pending_expression("");
        frame(1, true);
        frame(2);
        type("$/robot1/sp");
        ASSERT_NE(list(), nullptr);
        press(key);
        EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed/data");
        EXPECT_EQ(list(), nullptr);
        type(" * 2");   // the caret is behind the field
        EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed/data * 2");

        // Elsewhere the first field that is named like this.
        type(" + $/robot1/sp");
        press(ImGuiKey_DownArrow);
        press(ImGuiKey_UpArrow);
        press(ImGuiKey_DownArrow);
        press(key);
        EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed/data * 2 + $/robot1/spin/data");
        ImGui::ClearActiveID();
        frame(2);
    }
}

TEST_F(ExpressionEditorTest, EscapeClosesOnlyTheList)
{
    frame(1, true);
    frame(2);
    type("$/robot1/sp");
    ASSERT_NE(list(), nullptr);
    press(ImGuiKey_Escape);
    EXPECT_EQ(list(), nullptr);
    EXPECT_EQ(editor_.pending_expression(), "$/robot1/sp");
    type("e");
    EXPECT_EQ(editor_.pending_expression(), "$/robot1/spe");
    EXPECT_NE(list(), nullptr);
}

TEST_F(ExpressionEditorTest, TheListFollowsTheWordAtTheCaret)
{
    frame(1, true);
    frame(2);
    type(" + $/robot1/speed/data * 2");
    EXPECT_EQ(list(), nullptr);
    press(ImGuiKey_Home);
    type("$/imu/li");
    ASSERT_NE(list(), nullptr);
    // Below the line of the caret, at its word.
    const ImGuiPlatformImeData& caret = ImGui::GetCurrentContext()->PlatformImeData;
    EXPECT_GE(list()->Pos.y, caret.InputPos.y + caret.InputLineHeight);
    EXPECT_LT(list()->Pos.y, caret.InputPos.y + caret.InputLineHeight + 12.0f);
    EXPECT_LT(list()->Pos.x, 40.0f);
    press(ImGuiKey_Tab);
    type("^2");
    EXPECT_EQ(editor_.pending_expression(),
              "$/imu/linear_acceleration.x^2 + $/robot1/speed/data * 2");

    // In the middle of a word the whole word changes.
    for (int i = 0; i < 8; ++i)
        press_once(ImGuiKey_LeftArrow);
    press_once(ImGuiKey_Backspace);
    ASSERT_NE(list(), nullptr);
    press(ImGuiKey_Enter);
    EXPECT_EQ(editor_.pending_expression(),
              "$/imu/linear_acceleration.x^2 + $/robot1/speed/data * 2");

    // Out of the word: nothing to complete.
    type(" ");
    EXPECT_EQ(list(), nullptr);
}

TEST_F(ExpressionEditorTest, AClickTakesTheFieldAndGoesOnTyping)
{
    frame(1, true);
    frame(2);
    type("$/robot1/sp");
    ASSERT_NE(list(), nullptr);
    const ImRect rows = list()->WorkRect;
    click(rows.Min.x + 20.0f, rows.Min.y + 8.0f);
    frame(3);   // the text field gets the focus back
    EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed/data");
    type("+1");
    EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed/data+1");
}

TEST_F(ExpressionEditorTest, CtrlEnterAppliesWhileTheListIsOpen)
{
    std::string applied;
    editor_.set_on_apply(
        [&](const ExpressionEditor::ApplyRequest& request)
        {
            applied = request.expression;
            return std::string();
        });
    frame(1, true);
    frame(2);
    type("$/robot1/speed");
    ASSERT_NE(list(), nullptr);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    press(ImGuiKey_Enter);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    frame(2);
    EXPECT_EQ(applied, "$/robot1/speed");
    EXPECT_EQ(editor_.pending_expression(), "$/robot1/speed");
    EXPECT_EQ(list(), nullptr);
}

TEST_F(ExpressionEditorTest, APresetCanBeDeleted)
{
    editor_.set_presets({{"absp", "1 + 1", {}}});
    editor_.set_pending_expression("2 + 2");
    frame(3);
    const ImGuiWindow* rows = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
    {
        if (std::string_view(w->Name).find("##preset_list") != std::string_view::npos)
            rows = w;
    }
    ASSERT_NE(rows, nullptr);
    const float y = rows->WorkRect.Min.y + 0.5f * ImGui::GetTextLineHeight();
    for (float x = rows->WorkRect.Max.x - 4.0f;
         x > rows->WorkRect.Min.x + 60.0f && !editor_.presets().empty();
         x -= 4.0f)
        click(x, y);
    EXPECT_TRUE(editor_.presets().empty());
    EXPECT_EQ(editor_.pending_expression(), "2 + 2");
    frame(3);

    // "Undo" is on the next line.
    for (float x = 20.0f; x < 300.0f && editor_.presets().empty(); x += 6.0f)
        click(x, y + ImGui::GetTextLineHeight());
    ASSERT_EQ(editor_.presets().size(), 1u);
    EXPECT_EQ(editor_.presets()[0].name, "absp");
    EXPECT_EQ(editor_.presets()[0].expression, "1 + 1");
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
