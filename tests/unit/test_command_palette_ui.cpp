// The command palette as drawn: size at a larger UI scale, in a small window,
// and its dimming.  Rendered headlessly in a bare ImGui context.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <string>
    #include <utility>
    #include <vector>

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

    // Two files with a signal called speed; what is plotted is recorded.
    void add_signals()
    {
        PaletteSignal speed;
        speed.name      = "speed";
        speed.source    = "run1.csv";
        speed.unit      = "m/s";
        speed.field_key = 1;
        PaletteSignal rpm;
        rpm.name      = "motor/speed_rpm";
        rpm.source    = "flight.ulg";
        rpm.field_key = 2;
        PaletteSignal text;
        text.name      = "speed_note";
        text.source    = "run1.csv";
        text.disabled  = "not numeric";
        text.field_key = 3;
        signals_       = {rpm, text, speed};
        palette_.set_signal_source([this]() { return signals_; });
        palette_.set_signal_plotter(
            [this](const PaletteSignal& s, PaletteSignalPlace place)
            {
                plotted_.emplace_back(s.field_key, place);
                for (auto& own : signals_)
                    own.plotted |= own.field_key == s.field_key;
            });
    }
    void frame()
    {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        ImGui::NewFrame();
        palette_.draw(size.x, size.y);
        ImGui::Render();
    }
    void type(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame();
        frame();
    }
    // What a user presses for Ctrl: on macOS ImGui swaps Cmd and Ctrl.
    static ImGuiKey ctrl()
    {
        return ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    }
    void enter(ImGuiKey modifier = ImGuiKey_None)
    {
        ImGuiIO& io = ImGui::GetIO();
        if (modifier != ImGuiKey_None)
            io.AddKeyEvent(modifier, true);
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        if (modifier != ImGuiKey_None)
            io.AddKeyEvent(modifier, false);
        frame();
        frame();
    }

    std::vector<PaletteSignal>                           signals_;
    std::vector<std::pair<uint64_t, PaletteSignalPlace>> plotted_;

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

// ─── Signals ─────────────────────────────────────────────────────────────────

TEST_F(CommandPaletteUi, FindsSignalsAndPlotsTheOneChosen)
{
    add_signals();
    show(1280, 800);
    for (size_t i = 0; i < palette_.result_count(); ++i)
        EXPECT_FALSE(palette_.result_id(i).starts_with("signal:")) << "listed before a search";

    type("speed");
    ASSERT_EQ(palette_.result_count(), 3u);
    EXPECT_EQ(palette_.result_id(0), "signal:run1.csv/speed");
    EXPECT_EQ(palette_.result_id(1), "signal:flight.ulg/motor/speed_rpm");
    EXPECT_EQ(palette_.result_id(2), "signal:run1.csv/speed_note");
    enter();
    EXPECT_FALSE(palette_.is_open());
    ASSERT_EQ(plotted_.size(), 1u);
    EXPECT_EQ(plotted_[0], std::make_pair(uint64_t{1}, PaletteSignalPlace::ActivePlot));
}

TEST_F(CommandPaletteUi, ShiftEnterPlotsInANewSubplot)
{
    add_signals();
    show(1280, 800);
    type("rpm");
    enter(ImGuiMod_Shift);
    EXPECT_FALSE(palette_.is_open());
    ASSERT_EQ(plotted_.size(), 1u);
    EXPECT_EQ(plotted_[0], std::make_pair(uint64_t{2}, PaletteSignalPlace::NewSubplot));
}

TEST_F(CommandPaletteUi, CtrlEnterKeepsThePaletteOpenForTheNextSignal)
{
    add_signals();
    show(1280, 800);
    type("@run1 speed");
    enter(ctrl());
    ASSERT_TRUE(palette_.is_open());
    ASSERT_EQ(plotted_.size(), 1u) << "once, also while the keys are held";
    EXPECT_EQ(plotted_[0].second, PaletteSignalPlace::ActivePlot);
    // Typing replaces the query.
    type("@rpm");
    EXPECT_STREQ(palette_.query(), "@rpm");
    enter();
    ASSERT_EQ(plotted_.size(), 2u);
    EXPECT_EQ(plotted_[1].first, 2u);
}

TEST_F(CommandPaletteUi, CmdEnterKeepsItOpenOnMacOs)
{
    add_signals();
    show(1280, 800);
    ImGui::GetIO().ConfigMacOSXBehaviors = true;
    type("motor");
    enter(ImGuiMod_Super);
    EXPECT_TRUE(palette_.is_open());
    enter(ImGuiMod_Ctrl);
    EXPECT_FALSE(palette_.is_open());
    EXPECT_EQ(plotted_.size(), 2u);
}

// Shift let go in the frame that sees Enter go down: the signal went to the
// plot clicked last, and with Ctrl the palette closed.
TEST_F(CommandPaletteUi, AModifierReleasedRightAfterEnterStillCounts)
{
    add_signals();
    ImGuiIO&   io    = ImGui::GetIO();
    const auto quick = [&](ImGuiKey mod)
    {
        io.AddKeyEvent(mod, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, true);
        io.AddKeyEvent(mod, false);
        io.AddKeyEvent(ImGuiKey_Enter, false);
        frame();
        frame();
        frame();
    };
    show(1280, 800);
    type("motor");
    quick(ctrl());
    ASSERT_EQ(plotted_.size(), 1u);
    EXPECT_EQ(plotted_[0].second, PaletteSignalPlace::ActivePlot);
    EXPECT_TRUE(palette_.is_open());
    quick(ImGuiMod_Shift);
    ASSERT_EQ(plotted_.size(), 2u);
    EXPECT_EQ(plotted_[1].second, PaletteSignalPlace::NewSubplot);
    EXPECT_FALSE(palette_.is_open());
}

// Nor does one pressed after Enter count.
TEST_F(CommandPaletteUi, AModifierPressedRightAfterEnterDoesNotCount)
{
    add_signals();
    show(1280, 800);
    type("motor");
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    io.AddKeyEvent(ImGuiMod_Shift, true);
    frame();
    ASSERT_EQ(plotted_.size(), 1u);
    EXPECT_EQ(plotted_[0].second, PaletteSignalPlace::ActivePlot);
}

TEST_F(CommandPaletteUi, FindsFieldsAndOpensTheOneChosen)
{
    PaletteField width;
    width.name     = "Line Width";
    width.where    = "Inspector, speed";
    width.keywords = "thickness";
    PaletteField scale;
    scale.name  = "UI Scale";
    scale.where = "Settings, Appearance";
    std::vector<std::string> opened;
    bool                     open_then = true;
    palette_.set_field_source([&] { return std::vector{width, scale}; });
    palette_.set_field_opener(
        [&](const PaletteField& f)
        {
            opened.push_back(f.name);
            open_then = palette_.is_open();
        });
    add_signals();
    show(1280, 800);
    for (size_t i = 0; i < palette_.result_count(); ++i)
        EXPECT_FALSE(palette_.result_id(i).starts_with("field:")) << "listed before a search";

    // By its other words.
    type("thickness");
    ASSERT_EQ(palette_.result_count(), 1u);
    EXPECT_EQ(palette_.result_id(0), "field:Inspector, speed/Line Width");
    enter();
    EXPECT_FALSE(palette_.is_open());
    EXPECT_EQ(opened, std::vector<std::string>{"Line Width"});
    EXPECT_FALSE(open_then) << "the palette would keep the keyboard";
    EXPECT_TRUE(plotted_.empty());

    show(1280, 800);
    type("@scale");
    EXPECT_EQ(palette_.result_count(), 0u) << "signals only";
}

TEST_F(CommandPaletteUi, AtSignListsSignalsOnly)
{
    add_signals();
    reg_.register_command("view.speed", "Speed", []() {});
    show(1280, 800);
    type("@");
    ASSERT_EQ(palette_.result_count(), 3u);
    for (size_t i = 0; i < 3; ++i)
        EXPECT_TRUE(palette_.result_id(i).starts_with("signal:"));
    type("nothing like it");
    EXPECT_EQ(palette_.result_count(), 0u);
}

TEST_F(CommandPaletteUi, ASignalThatCannotBePlottedStaysListed)
{
    add_signals();
    show(1280, 800);
    type("speed_note");
    ASSERT_EQ(palette_.result_count(), 1u);
    enter();
    EXPECT_TRUE(palette_.is_open());
    EXPECT_TRUE(plotted_.empty());
}

// A signal called grid_voltage must not take the place of Toggle Grid.
TEST_F(CommandPaletteUi, ACommandComesBeforeASignalThatOnlyStartsWithTheQuery)
{
    PaletteSignal grid;
    grid.name = "grid_voltage";
    signals_  = {grid};
    palette_.set_signal_source([this]() { return signals_; });
    reg_.register_command("view.toggle_grid", "Toggle Grid", []() {});
    show(1280, 800);
    type("grid");
    ASSERT_EQ(palette_.result_count(), 2u);
    EXPECT_EQ(palette_.result_id(0), "view.toggle_grid");
}

// A flight log has thousands of fields: the list says how many it leaves out.
TEST_F(CommandPaletteUi, ALongListOfSignalsIsCut)
{
    for (int i = 0; i < 2500; ++i)
    {
        PaletteSignal s;
        s.name = "topic/field_" + std::to_string(i);
        signals_.push_back(s);
    }
    palette_.set_signal_source([this]() { return signals_; });
    show(1280, 800);
    type("@field");
    EXPECT_EQ(palette_.result_count(), 200u);
    type("_2499");
    ASSERT_EQ(palette_.result_count(), 1u);
    EXPECT_EQ(palette_.result_id(0), "signal:/topic/field_2499");
}

#endif   // SPECTRA_USE_IMGUI
