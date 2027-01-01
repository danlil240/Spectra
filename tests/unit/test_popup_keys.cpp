// The keyboard in open lists and menus, and the clear button of the search box, drawn in a
// bare ImGui context without a GPU.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <chrono>
    #include <cstring>
    #include <functional>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <string>
    #include <string_view>
    #include <thread>
    #include <utility>
    #include <vector>

    #include "ui/imgui/dialog.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/fit_dialog.hpp"
    #include "ui/overlay/preview_plot.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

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
        spectra::ui::use_keyboard_in_dialog();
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

// In a dialog Tab goes from button to button and Space or Enter presses the one with the
// frame.  Before the first Tab, Enter is for the default button.
TEST_F(PopupKeysTest, DialogControlsWorkWithTheKeyboard)
{
    bool       is_dialog = false;
    int        a = 0, b = 0, by_enter = 0;
    const auto content = [&]()
    {
        if (is_dialog)
            spectra::ui::use_keyboard_in_dialog();
        a += ImGui::Button("a") ? 1 : 0;
        b += ImGui::Button("b") ? 1 : 0;
        by_enter += spectra::ui::default_button_key_pressed() ? 1 : 0;
    };
    // A panel: the keys are the plot's.
    for (int i = 0; i < 3; ++i)
        frame(content);
    press(ImGuiKey_Tab, content);
    press(ImGuiKey_Space, content);
    EXPECT_EQ(a + b, 0);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureKeyboard);

    is_dialog = true;
    for (int i = 0; i < 3; ++i)
        frame(content);
    EXPECT_TRUE(ImGui::GetIO().WantCaptureKeyboard);
    press(ImGuiKey_Enter, content);
    EXPECT_EQ(by_enter, 1);
    EXPECT_EQ(a + b, 0);

    press(ImGuiKey_Tab, content);
    press(ImGuiKey_Tab, content);
    press(ImGuiKey_Space, content);
    EXPECT_EQ(b, 1);
    press(ImGuiKey_Enter, content);
    EXPECT_EQ(b, 2);
    EXPECT_EQ(a, 0);
    EXPECT_EQ(by_enter, 1) << "Enter pressed two buttons";
}

// ImGui closes a list on Esc before the dialog is drawn: the dialog must not take that Esc.
// Also after Tab, when controls show the frame of the keyboard.
TEST_F(PopupKeysTest, EnterInAFieldIsTheDialogs)
{
    double     number  = 1.0;
    bool       checked = false;
    int        applied = 0;
    ImVec2     field;
    const auto content = [&]()
    {
        spectra::ui::use_keyboard_in_dialog();
        applied += spectra::ui::dialog_enter_pressed();
        ImGui::InputDouble("##number", &number, 0.0, 0.0, "%.6g");
        field = ImVec2(ImGui::GetItemRectMin().x + 5.0f, ImGui::GetItemRectMin().y + 5.0f);
        ImGui::Checkbox("check", &checked);
    };
    frame(content);
    click(field, content);
    ImGui::SetNavCursorVisible(true);
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    press(ImGuiKey_Enter, content);
    EXPECT_EQ(applied, 1);

    // On the checkbox it is the checkbox's.
    click(field, content);
    press(ImGuiKey_Tab, content);
    frame(content);
    ASSERT_FALSE(ImGui::GetIO().WantTextInput);
    press(ImGuiKey_Enter, content);
    EXPECT_EQ(applied, 1);
    EXPECT_TRUE(checked);
}

TEST_F(PopupKeysTest, EscClosesTheListOfADialogFirst)
{
    int        escapes = 0;
    ImVec2     combo;
    bool       list    = false;
    const auto content = [&]()
    {
        spectra::ui::use_keyboard_in_dialog();
        escapes += spectra::ui::dialog_escape_pressed() ? 1 : 0;
        list = ImGui::BeginCombo("##list", "a");
        if (list)
        {
            ImGui::Selectable("a");
            ImGui::EndCombo();
        }
        else
        {
            const ImVec2 min = ImGui::GetItemRectMin();
            combo            = ImVec2(min.x + 20.0f, min.y + 5.0f);
        }
    };
    frame(content);
    click(combo, content);
    ASSERT_TRUE(list);
    press(ImGuiKey_Escape, content);
    EXPECT_FALSE(list);
    EXPECT_EQ(escapes, 0);
    press(ImGuiKey_Escape, content);
    EXPECT_EQ(escapes, 1);
}

// All dialogs have the same title bar, and its close button and Esc end them.
TEST_F(PopupKeysTest, TheSharedFrameOfDialogs)
{
    using namespace spectra::ui;
    for (const bool modal : {false, true})
    {
        SCOPED_TRACE(modal ? "modal" : "window");
        const char* title =
            modal ? "Keep it?###asked" : "A name that is longer than the text###free";
        bool       open    = false;
        bool       asks    = false;   // a question over the dialog
        bool       escape  = true;
        int        drawn   = 0;
        int        ended   = 0;
        int        cleared = 0;
        const auto content = [&]()
        {
            if (!open)
                return;
            if (modal && !ImGui::IsPopupOpen(title))
                ImGui::OpenPopup(title);
            bool                closed = false;
            const DialogOptions options{.escape_closes = escape};
            if (modal ? begin_modal_dialog(title, closed, options)
                      : begin_dialog(title, closed, options))
            {
                ++drawn;
                EXPECT_FALSE(closed);
                ImGui::TextUnformatted("text");
                if (std::exchange(asks, false))
                    ImGui::OpenPopup("Sure?");
                if (bool no = false; begin_modal_dialog("Sure?", no))
                    end_modal_dialog();
                else if (no)
                    ++cleared;
                modal ? end_modal_dialog() : end_dialog();
            }
            if (closed)
            {
                ++ended;
                open = false;
            }
        };
        const auto show = [&]()
        {
            open = true;
            for (int i = 0; i < 3; ++i)
                frame(content);
        };

        show();
        const ImGuiWindow* window = ImGui::FindWindowByName(title);
        ASSERT_NE(window, nullptr);
        EXPECT_TRUE(dialog_has_keys());
        EXPECT_NEAR(window->Pos.x + window->Size.x * 0.5f, 400.0f, 1.0f);
        EXPECT_NEAR(window->Pos.y + window->Size.y * 0.5f, 300.0f, 1.0f);
        EXPECT_EQ(window->WindowBorderSize, 1.0f);
        EXPECT_FLOAT_EQ(window->TitleBarHeight, ImGui::GetFontSize() + 2.0f * 8.0f);
        // The whole name fits beside the button.
        EXPECT_GE(window->Size.x,
                  ImGui::CalcTextSize(title, nullptr, true).x + window->TitleBarHeight);

        // The question over it gets the Esc.
        asks = true;
        frame(content);
        frame(content);
        press(ImGuiKey_Escape, content);
        EXPECT_EQ(cleared, 1);
        EXPECT_EQ(ended, 0);
        EXPECT_TRUE(open);

        escape = false;
        press(ImGuiKey_Escape, content);
        EXPECT_TRUE(open);
        escape = true;
        press(ImGuiKey_Escape, content);
        EXPECT_EQ(ended, 1);
        EXPECT_FALSE(open);
        frame(content);
        EXPECT_FALSE(window->Active);

        show();
        const int    before = drawn;
        const ImVec2 button(window->Pos.x + window->Size.x - 0.5f * window->TitleBarHeight - 4.0f,
                            window->Pos.y + 0.5f * window->TitleBarHeight);
        click(button, content);
        EXPECT_EQ(ended, 2);
        EXPECT_FALSE(open);
        EXPECT_GT(drawn, before);
        EXPECT_FALSE(
            ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    }
}

// A dialog as high as what is in it is in the middle when it is first seen, and does not
// push its buttons off a low screen.
TEST_F(PopupKeysTest, TheButtonsOfAHighDialogStayInView)
{
    ImVec2     pos(0.0f, 0.0f), size(0.0f, 0.0f);
    float      body = 0.0f, scroll = 0.0f, buttons = 0.0f;
    const auto draw = [&](float content)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(300, 0));
        ImGui::Begin("dialog");
        const bool seen = !ImGui::GetCurrentWindow()->Hidden;
        spectra::ui::begin_dialog_body("##body");
        ImGui::Dummy(ImVec2(10.0f, content));
        scroll = ImGui::GetScrollMaxY();
        spectra::ui::end_dialog_body();
        body = ImGui::GetItemRectSize().y;
        ImGui::Separator();
        spectra::ui::widgets::dialog_buttons("Apply", true);
        buttons = ImGui::GetItemRectMax().y;
        pos     = ImGui::GetWindowPos();
        size    = ImGui::GetWindowSize();
        ImGui::End();
        ImGui::Render();
        return seen;
    };
    int frames = 1;
    while (!draw(200.0f) && frames < 10)
        ++frames;
    EXPECT_LE(frames, 4);
    EXPECT_NEAR(body, 208.0f, 1.0f);
    EXPECT_EQ(scroll, 0.0f);
    EXPECT_NEAR(pos.y + size.y * 0.5f, 300.0f, 1.0f);
    EXPECT_LT(buttons, pos.y + size.y);
    for (const float content : {400.0f, 2000.0f})
    {
        for (int i = 0; i < 5; ++i)
            draw(content);
        EXPECT_EQ(scroll > 0.0f, content > 1000.0f) << content;
        EXPECT_GE(pos.y, 0.0f) << content;
        EXPECT_LE(pos.y + size.y, 600.0f) << content;
        EXPECT_LT(buttons, pos.y + size.y) << content;
    }
}

// Every dialog ends the same way: Cancel, then the main button, at the right edge.
TEST_F(PopupKeysTest, DialogButtonsAreCancelThenTheMainOneAtTheRight)
{
    using spectra::ui::widgets::DialogButton;
    bool         enabled = true;
    DialogButton hit     = DialogButton::None;
    ImVec2       min, max;
    float        right   = 0.0f;
    const auto   content = [&]()
    {
        right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        hit   = spectra::ui::widgets::dialog_buttons("Apply", enabled);
        min   = ImGui::GetItemRectMin();
        max   = ImGui::GetItemRectMax();
    };
    frame(content);   // the theme takes effect after this frame
    frame(content);
    EXPECT_NEAR(max.x, right, 1.0f);
    const float y     = (min.y + max.y) * 0.5f;
    const auto  press = [&](float x)
    {
        DialogButton seen = DialogButton::None;
        click(ImVec2(x, y),
              [&]()
              {
                  content();
                  if (hit != DialogButton::None)
                      seen = hit;
              });
        return seen;
    };
    EXPECT_EQ(press(min.x + 10.0f), DialogButton::Main);
    EXPECT_EQ(press(min.x - 20.0f), DialogButton::Cancel);
    enabled = false;
    EXPECT_EQ(press(min.x + 10.0f), DialogButton::None);
    EXPECT_EQ(press(min.x - 20.0f), DialogButton::Cancel);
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

namespace
{

// The Fit dialog over a plot of `y` at 0, 1, 2, ...
struct FitWindow
{
    spectra::Figure                      figure;
    spectra::ui::settings::SettingsStore store;
    spectra::FitDialog                   dialog;

    explicit FitWindow(const std::vector<double>& y)
    {
        std::vector<double> x;
        for (std::size_t i = 0; i < y.size(); ++i)
            x.push_back(static_cast<double>(i));
        spectra::Series& line         = figure.subplot(1, 1, 1).line(x, y);
        store.data_mut().fit_formulas = {"a * x", "b * x"};
        dialog.set_host({[this]() { return &figure; }, nullptr, nullptr, nullptr});
        dialog.set_settings_store(&store);
        dialog.open(&line);
    }

    // Draws until the fit is there, and what is as high as its content has its height.
    bool settle()
    {
        const auto frame = [this]()
        {
            ImGui::NewFrame();
            dialog.draw();
            ImGui::Render();
        };
        // What is typed in the first one is fitted from the second one on.
        frame();
        frame();
        for (int i = 0; i < 2000 && (!dialog.result() || dialog.wants_frames()); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            frame();
        }
        for (int i = 0; i < 6; ++i)
            frame();
        return dialog.result() != nullptr;
    }

    // From the lowest to the highest y of what is drawn in this color, between `top` and
    // `bottom`.
    static ImVec2 height_of(const spectra::ui::Color& color, float top = 0.0f, float bottom = 1e9f)
    {
        const ImU32 wanted = spectra::ui::to_imu32(color, 0.0f);
        ImVec2      out(1e9f, -1e9f);
        for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        {
            if (std::string_view(w->Name).find("##body") == std::string_view::npos)
                continue;
            for (const ImDrawVert& v : w->DrawList->VtxBuffer)
                if ((v.col & ~IM_COL32_A_MASK) == (wanted & ~IM_COL32_A_MASK)
                    && (v.col & IM_COL32_A_MASK) != 0 && v.pos.y >= top && v.pos.y <= bottom)
                    out = ImVec2(std::min(out.x, v.pos.y), std::max(out.y, v.pos.y));
        }
        return out;
    }
    static ImVec2 preview() { return height_of(spectra::ui::theme().bg_primary); }
};

}   // namespace

// While a formula is typed, what is clicked below it stays where it is: the samples above the
// small plot, and the residuals and the buttons at the end of the window.
TEST_F(PopupKeysTest, TheFitDialogKeepsStillWhileAFormulaIsTyped)
{
    theme_.ensure_initialized();
    ImGui::GetIO().DisplaySize = ImVec2(1200.0f, 1000.0f);   // higher than the dialog gets
    std::vector<double> y;
    for (int i = 0; i < 30; ++i)
        y.push_back(0.1 * i * i + 2.0 * i + 1.0);
    FitWindow fit(y);
    ASSERT_TRUE(fit.settle());
    fit.dialog.choose_model(spectra::FitModel::Formula);
    fit.dialog.set_formula("");
    ASSERT_TRUE(fit.settle());
    ImGui::ClearActiveID();   // the field would keep its own text instead of those set below
    const ImGuiWindow* window = ImGui::FindWindowByName("###spectra_fit");
    ASSERT_NE(window, nullptr);
    const ImVec2 size = window->Size;
    const ImVec2 pos  = window->Pos;
    const ImVec2 plot = FitWindow::preview();
    ASSERT_NEAR(plot.y - plot.x, 130.0f, 2.0f) << "not the small plot";

    for (const char* typed :
         {"a", "a * x", "a * x +", "a * x + b", "a * x + b + ", "a * x + b + c * x^2", "a * y", ""})
    {
        SCOPED_TRACE(typed);
        fit.dialog.set_formula(typed);
        ASSERT_TRUE(fit.settle());
        EXPECT_NEAR(FitWindow::preview().x, plot.x, 1.0f);
        EXPECT_NEAR(window->Pos.y, pos.y, 1.0f);
        EXPECT_NEAR(window->Size.y, size.y, 1.0f);
    }

    // More names need another row; they do not go away again with every letter.
    fit.dialog.set_formula("a * x + b + c * x^2 + d * x^3");
    ASSERT_TRUE(fit.settle());
    const float  high  = window->Size.y;
    const ImVec2 lower = FitWindow::preview();
    EXPECT_GT(high, size.y);
    EXPECT_LT(high, 900.0f);
    fit.dialog.set_formula("a * x + b + c * x^2 + d * x^");
    ASSERT_TRUE(fit.settle());
    EXPECT_NEAR(FitWindow::preview().x, lower.x, 1.0f);
    EXPECT_NEAR(window->Size.y, high, 1.0f);

    // Another curve: no room is kept for what it does not have.
    fit.dialog.choose_model(spectra::FitModel::Line);
    ASSERT_TRUE(fit.settle());
    EXPECT_LT(window->Size.y, size.y);
}

// A formula is typed as soon as it is chosen, without a click into its field.
TEST_F(PopupKeysTest, TheFitDialogTakesAFormulaAtOnce)
{
    theme_.ensure_initialized();
    FitWindow fit({1.0, 2.0, 4.0, 8.0});
    ASSERT_TRUE(fit.settle());
    fit.dialog.choose_model(spectra::FitModel::Formula);
    fit.dialog.set_formula("a * x");   // such as the one used last, which is replaced
    ASSERT_TRUE(fit.settle());
    ImGui::GetIO().AddInputCharactersUTF8("b + x");
    ASSERT_TRUE(fit.settle());
    EXPECT_EQ(fit.dialog.settings().formula, "b + x");
}

// The curve of a good fit goes through the samples: both are seen.
TEST_F(PopupKeysTest, TheFitDialogShowsTheSamplesBesideTheCurve)
{
    theme_.ensure_initialized();
    std::vector<double> y(41, 50.0);
    y[10] = 0.0;
    y[30] = 100.0;
    FitWindow fit(y);
    fit.dialog.choose_model(spectra::FitModel::Formula);
    fit.dialog.set_formula("a + 0 * x");   // a flat curve over most of them
    ASSERT_TRUE(fit.settle());
    ASSERT_TRUE(fit.dialog.result()->ok()) << fit.dialog.result()->problem;
    const auto&  c      = spectra::ui::theme();
    const ImVec2 box    = FitWindow::preview();
    const float  middle = (box.x + box.y) * 0.5f;
    const ImVec2 dots   = FitWindow::height_of(c.text_secondary, middle - 20.0f, middle + 20.0f);
    const ImVec2 curve  = FitWindow::height_of(c.accent, box.x, box.y);
    ASSERT_LE(curve.x, curve.y) << "no curve";
    EXPECT_LE(dots.x, curve.x - 1.0f);
    EXPECT_GE(dots.y, curve.y + 1.0f);
}

#endif   // SPECTRA_USE_IMGUI
