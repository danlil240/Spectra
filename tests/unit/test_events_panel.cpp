// The Events window: typing a condition, going from hit to hit, and naming an event.
// Real ImGui frames, no window.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>
#include <vector>

#include "ui/commands/undo_manager.hpp"
#include "ui/imgui/widgets.hpp"
#include "ui/overlay/events_panel.hpp"
#include "ui/overlay/limits_panel.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;
using ui::EventsPanel;
using Action = EventsPanel::Action;

namespace
{

class EventsPanelTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 900.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        // The clipboard of this process, not the desktop's.
        ImGuiPlatformIO& platform            = ImGui::GetPlatformIO();
        platform.Platform_ClipboardUserData  = &clipboard_;
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
        { *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = text; };

        // Above 8 from 2 to 4, from 6 to 7 and at 9.
        std::vector<float> x, y{0, 0, 9, 10, 0, 0, 12, 0, 0, 9, 0};
        for (std::size_t i = 0; i < y.size(); ++i)
            x.push_back(static_cast<float>(i));
        axes_.line(x, y).label("current_a");
        axes_.xlabel("Time (s)");
        axes_.xlim(0.0, 10.0);
        axes_.set_viewport({0.0f, 0.0f, 100.0f, 100.0f});
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }

    // The last thing that the window asked for.
    std::optional<Action> frame(int count = 2)
    {
        std::optional<Action> asked;
        for (; count > 0; --count)
        {
            ImGui::NewFrame();
            if (auto action = panel_.draw(shown_, nullptr, &undo_, &theme_))
                asked = action;
            panel_.draw_marks(figure_, nullptr, *ImGui::GetForegroundDrawList());
            ImGui::Render();
        }
        return asked;
    }

    void type(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(3);
    }

    std::optional<Action> press(ImGuiKey key, bool shift = false)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Shift, shift);
        io.AddKeyEvent(key, true);
        auto asked = frame(3);
        io.AddKeyEvent(key, false);
        io.AddKeyEvent(ImGuiMod_Shift, false);
        if (auto later = frame(2))
            asked = later;
        return asked;
    }

    std::optional<Action> step(int by)
    {
        panel_.step(by);
        return frame(2);
    }

    ui::ThemeManager theme_;
    std::string      clipboard_;
    Figure           figure_;
    Axes&            axes_  = figure_.subplot(1, 1, 1);
    Figure*          shown_ = &figure_;
    UndoManager      undo_;
    EventsPanel      panel_;
};

}   // namespace

TEST_F(EventsPanelTest, IsTypedIntoRightAwayAndEnterGoesToTheFirstHit)
{
    EXPECT_FALSE(panel_.can_step(&figure_));
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 8");
    EXPECT_TRUE(panel_.can_step(&figure_));
    auto go = press(ImGuiKey_Enter);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->kind, Action::Kind::Show);
    EXPECT_EQ(go->axes, &axes_);
    EXPECT_EQ(go->start, 2.0);
    EXPECT_EQ(go->end, 4.0);
    // Enter stays in the field: the next one goes on, with Shift back.
    go = press(ImGuiKey_Enter);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->start, 6.0);
    go = press(ImGuiKey_Enter, true);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->start, 2.0);
}

TEST_F(EventsPanelTest, StepsGoRoundAndStartInTheView)
{
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 8");
    axes_.xlim(5.0, 8.0);
    auto go = step(1);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->start, 6.0);
    EXPECT_EQ(step(1)->start, 9.0);
    EXPECT_EQ(step(1)->start, 2.0);
    EXPECT_EQ(step(-1)->start, 9.0);
    EXPECT_EQ(step(-1)->start, 6.0);
}

TEST_F(EventsPanelTest, ALongConditionDoesNotBlowUpTheColumn)
{
    // The last column of the list, as ImGui has it.
    const auto last_header = []() -> std::string
    {
        auto& tables = ImGui::GetCurrentContext()->Tables;
        for (int i = 0; i < tables.GetMapSize(); ++i)
            if (const ImGuiTable* table = tables.TryGetMapData(i);
                table && table->ColumnsCount == 4)
                return ImGui::TableGetColumnName(table, 3);
        return {};
    };
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a * 2 > 8");
    EXPECT_EQ(last_header(), "Max current_a * 2");
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("abs(current_a - 1) + abs(current_a - 1) + abs(current_a - 1) > 8");
    const std::string header = last_header();
    EXPECT_TRUE(header.starts_with("Max abs(current_a")) << header;
    EXPECT_TRUE(header.ends_with("...")) << header;
    EXPECT_LT(ImGui::CalcTextSize(header.c_str()).x, 230.0f);
}

TEST_F(EventsPanelTest, AStepOpensTheWindowAgain)
{
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 8");
    panel_.set_open(false);
    frame();
    EXPECT_FALSE(panel_.wants_frame());
    const auto go = step(1);
    EXPECT_TRUE(panel_.is_open());
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->start, 2.0);
}

TEST_F(EventsPanelTest, AStepWithoutHitsIsForgotten)
{
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 100");
    EXPECT_FALSE(step(1).has_value());
    EXPECT_FALSE(panel_.wants_frame());
    type("0");   // still no hit
    EXPECT_FALSE(frame().has_value());
}

TEST_F(EventsPanelTest, KeepingAnEventAsksForItsNameAndIsOneUndoStep)
{
    panel_.ask_to_keep(axes_, 4.0, 2.0);
    frame(4);
    type("Take-off");   // over the proposed name
    press(ImGuiKey_Enter);
    ASSERT_EQ(axes_.marked_ranges().size(), 1u);
    EXPECT_EQ(axes_.marked_ranges()[0].name, "Take-off");
    EXPECT_EQ(axes_.marked_ranges()[0].start, 2.0);
    EXPECT_EQ(axes_.marked_ranges()[0].end, 4.0);
    EXPECT_TRUE(panel_.take_kept());
    EXPECT_FALSE(panel_.take_kept());
    EXPECT_EQ(undo_.undo_count(), 1u);

    // The proposed name stays when nothing is typed, and Escape keeps nothing.
    panel_.ask_to_keep(axes_, 5.0, 6.0);
    frame(4);
    press(ImGuiKey_Escape);
    EXPECT_EQ(axes_.marked_ranges().size(), 1u);
    panel_.ask_to_keep(axes_, 5.0, 6.0);
    frame(4);
    press(ImGuiKey_Enter);
    ASSERT_EQ(axes_.marked_ranges().size(), 2u);
    EXPECT_EQ(axes_.marked_ranges()[1].name, "Event 2");

    // In the list of events F3 goes through those.
    panel_.open(EventsPanel::Tab::Marked);
    frame(4);
    const auto go = step(-1);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->kind, Action::Kind::Show);
}

TEST_F(EventsPanelTest, TheWindowComesToTheFrontOnceWhenItOpens)
{
    // Again and again, it closed every menu and dialog of the app.
    const auto menu_stays = [&]()
    {
        bool open = false;
        for (int i = 0; i < 4; ++i)
        {
            ImGui::NewFrame();
            panel_.draw(shown_, nullptr, &undo_, &theme_);
            if (i == 0)
                ImGui::OpenPopup("menu");
            open = ImGui::BeginPopup("menu");
            if (open)
                ImGui::EndPopup();
            ImGui::Render();
        }
        return open;
    };
    MarkedRange range;
    range.start = 2.0;
    range.end   = 4.0;
    axes_.marked_ranges({range});
    for (const auto tab : {EventsPanel::Tab::Marked, EventsPanel::Tab::Find})
    {
        panel_.open(tab);
        frame(4);
        EXPECT_TRUE(menu_stays());
    }
    Figure empty;
    empty.subplot(1, 1, 1);
    shown_ = &empty;
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    EXPECT_TRUE(menu_stays());
}

TEST_F(EventsPanelTest, EditingTheNameLeavesALongNoteWhole)
{
    MarkedRange range;
    range.end  = 1.0;
    range.name = "Test";
    range.note = std::string(2000, 'n');   // more than the dialog can show, from a script
    axes_.marked_ranges({range});
    panel_.ask_to_edit(events::marked_events(figure_).front());
    frame(4);
    type("Take-off");
    press(ImGuiKey_Enter);
    EXPECT_EQ(axes_.marked_ranges()[0].name, "Take-off");
    EXPECT_EQ(axes_.marked_ranges()[0].note, range.note);
    EXPECT_EQ(undo_.undo_count(), 1u);
}

TEST_F(EventsPanelTest, TheDialogClosesWhenItsEventOrFigureIsGone)
{
    panel_.ask_to_keep(axes_, 1.0, 2.0);
    frame(4);
    ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    Figure other;
    shown_ = &other;
    frame(4);
    EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    shown_ = nullptr;
    panel_.ask_to_keep(axes_, 1.0, 2.0);
    EXPECT_FALSE(frame(4).has_value());

    shown_ = &figure_;
    MarkedRange range;
    range.end = 1.0;
    events::keep_event(nullptr, figure_, axes_, range, nullptr);
    panel_.ask_to_edit(events::marked_events(figure_).front());
    frame(4);
    ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    axes_.marked_ranges({});
    frame(4);
    EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
}

TEST_F(EventsPanelTest, FocusSelectsWhatIsTypedToTypeAnew)
{
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 100");
    // Also while the field has the keyboard.
    panel_.open(EventsPanel::Tab::Find);
    frame(4);
    type("current_a > 11");
    const auto go = step(1);
    ASSERT_TRUE(go.has_value());
    EXPECT_EQ(go->start, 6.0);
}

// Names with Hebrew letters are turned round to be drawn.
TEST_F(EventsPanelTest, NamesAreDrawnFromTheRight)
{
    axes_.marked_ranges(
        {{.start = 2.0, .end = 4.0, .name = "המראה", .note = "רוח חזקה", .color = {}}});
    panel_.open(EventsPanel::Tab::Marked);
    frame(4);
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    panel_.draw(shown_, nullptr, &undo_, &theme_);
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::Render();
    EXPECT_NE(text.find("הארמה"), std::string::npos) << text;
    EXPECT_NE(text.find("הקזח חור"), std::string::npos) << text;

    // Of a curve, in the lists: "##" would end it.
    EXPECT_EQ(ui::widgets::name_label("מתח"), "חתמ");
    EXPECT_EQ(ui::widgets::name_label("a##b###c"), "a# #b# # #c");
}

TEST_F(EventsPanelTest, AFigureWithoutCurvesHasNothingToFind)
{
    Figure empty;
    empty.subplot(1, 1, 1);
    shown_ = &empty;
    panel_.open(EventsPanel::Tab::Find);
    EXPECT_FALSE(frame(4).has_value());
    EXPECT_FALSE(panel_.can_step(nullptr));
}

// ─── The list of hits below the options ─────────────────────────────────────

class EventsPanelRoom : public EventsPanelTest
{
   protected:
    void SetUp() override
    {
        EventsPanelTest::SetUp();
        panel_.open(EventsPanel::Tab::Find);
        frame(4);
        type("current_a > 8");
    }

    static ImGuiWindow& window() { return *ImGui::FindWindowByName(EventsPanel::TITLE); }

    void set_height(float height)
    {
        ImGui::SetWindowSize(EventsPanel::TITLE, ImVec2(520.0f, height));
        frame(3);
    }

    static float row_height()
    {
        return ImGui::GetTextLineHeight() + 2.0f * ImGui::GetStyle().CellPadding.y;
    }

    // As high as it takes for a few more than four rows while the options are closed.
    float set_height_of_four_rows()
    {
        set_height(600.0f);
        const float height = 600.0f - (list_rows().first - 4.2f) * row_height();
        set_height(height);
        return height;
    }

    // Opens or closes the options, as the keyboard does.
    void toggle_options()
    {
        const ImGuiID tabs     = window().GetID("##events_tabs");
        ImGuiContext& g        = *ImGui::GetCurrentContext();
        g.NavNextActivateId    = ImHashStr("Options", 0, ImHashStr("Find", 0, tabs));
        g.NavNextActivateFlags = ImGuiActivateFlags_None;
        frame(4);
    }

    // Of the list with the hits, and its part that the window shows.
    static std::pair<float, float> list_rows()
    {
        auto& tables = ImGui::GetCurrentContext()->Tables;
        for (int i = 0; i < tables.GetMapSize(); ++i)
            if (const ImGuiTable* t = tables.TryGetMapData(i); t && t->ColumnsCount == 4)
            {
                const float row  = row_height();
                const float seen = std::min(t->OuterRect.Max.y, window().InnerRect.Max.y)
                                   - std::max(t->OuterRect.Min.y, window().InnerRect.Min.y);
                // Without the header.
                return {t->OuterRect.GetHeight() / row - 1.0f, seen / row - 1.0f};
            }
        return {0.0f, 0.0f};
    }
};

TEST_F(EventsPanelRoom, OpeningTheOptionsMakesTheWindowHigher)
{
    const float height = set_height_of_four_rows();
    ASSERT_GE(list_rows().second, 4.0f);
    toggle_options();
    EXPECT_GT(window().Size.y, height);
    EXPECT_GE(list_rows().second, 4.0f);
    EXPECT_EQ(window().ScrollMax.y, 0.0f);

    // Enough room: it stays as it is.
    toggle_options();
    set_height(600.0f);
    toggle_options();
    EXPECT_EQ(window().Size.y, 600.0f);
    EXPECT_GE(list_rows().second, 4.0f);
}

TEST_F(EventsPanelRoom, ALowWindowScrollsAndKeepsFourRows)
{
    toggle_options();
    set_height(170.0f);
    EXPECT_EQ(window().Size.y, 170.0f);   // not higher again
    EXPECT_GE(list_rows().first, 4.0f);
    EXPECT_GT(window().ScrollMax.y, 0.0f);

    // At the lower edge of the screen there is no room to grow.
    toggle_options();
    const float height = set_height_of_four_rows();
    ImGui::SetWindowPos(EventsPanel::TITLE, ImVec2(20.0f, 890.0f - height));
    frame(2);
    toggle_options();
    EXPECT_LE(window().Pos.y + window().Size.y, 900.0f);
    EXPECT_GE(list_rows().first, 4.0f);
}

// ─── Limits ─────────────────────────────────────────────────────────────────

class LimitsPanelTest : public EventsPanelTest
{
   protected:
    void SetUp() override
    {
        EventsPanelTest::SetUp();
        first_ = axes_.series_mut()[0].get();
    }

    void draw(int count = 3)
    {
        for (; count > 0; --count)
        {
            monitor_.update({&figure_});
            ImGui::NewFrame();
            limits_.draw(&figure_, monitor_, &undo_);
            ImGui::Render();
        }
    }

    std::string texts()
    {
        draw();
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        limits_.draw(&figure_, monitor_, &undo_);
        std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return text;
    }

    // Types a level of the field below @p label; clicks it with the mouse first.
    void set_level(const char* label, const char* text)
    {
        draw();
        const ImGuiWindow* window = ImGui::FindWindowByName(ui::LimitsPanel::TITLE);
        ASSERT_NE(window, nullptr);
        const ImGuiID levels = ImHashStr("##levels", 0, window->ID);
        const ImGuiID field  = ImHashStr("##level", 0, ImHashStr(label, 0, levels));
        ImGuiIO&      io     = ImGui::GetIO();
        bool          found  = false;
        for (float y = 0.0f; y < window->Size.y && !found; y += 5.0f)
            for (float x = 4.0f; x < window->Size.x && !found; x += 30.0f)
            {
                io.AddMousePosEvent(window->Pos.x + x, window->Pos.y + y);
                draw(1);
                found = ImGui::GetCurrentContext()->HoveredId == field;
            }
        ASSERT_TRUE(found) << label;
        io.AddMouseButtonEvent(0, true);
        draw(2);
        io.AddMouseButtonEvent(0, false);
        draw(2);
        io.AddInputCharactersUTF8(text);
        draw(2);
        ImGui::ClearActiveID();   // leaves the field
        draw(2);
    }

    Series*         first_ = nullptr;
    limits::Monitor monitor_;
    ui::LimitsPanel limits_;
};

TEST_F(LimitsPanelTest, TheOnlyCurveIsTaken)
{
    limits_.open(nullptr);
    EXPECT_NE(texts().find("current_a"), std::string::npos);
    set_level("High alarm", "8");
    EXPECT_EQ(first_->value_limits().alarm_high, 8.0);
}

TEST_F(LimitsPanelTest, OfSeveralCurvesOneIsChosenFirst)
{
    std::vector<float> x{0, 1, 2, 3}, y{1, 2, 3, 4};
    Series&            second = axes_.line(x, y).label("temp_C");
    limits_.open(nullptr);
    EXPECT_NE(texts().find("Choose a curve"), std::string::npos) << texts();
    set_level("High alarm", "3");
    EXPECT_EQ(first_->value_limits(), ValueLimits{});
    EXPECT_EQ(second.value_limits(), ValueLimits{});
    EXPECT_EQ(undo_.undo_count(), 0u);

    // That of a selection, or of the menu of a curve.
    limits_.open(&second);
    EXPECT_EQ(texts().find("Choose a curve"), std::string::npos) << texts();
    set_level("High alarm", "3");
    EXPECT_EQ(first_->value_limits(), ValueLimits{});
    EXPECT_EQ(second.value_limits().alarm_high, 3.0);

    // Opened on no curve, what went beyond its limits is listed all the same.
    limits_.open(nullptr);
    const std::string text = texts();
    EXPECT_NE(text.find("Choose a curve"), std::string::npos) << text;
    EXPECT_NE(text.find("High alarm"), std::string::npos) << text;
    EXPECT_NE(text.find("Copy as TSV"), std::string::npos) << text;
    EXPECT_NE(text.find("temp_C"), std::string::npos) << text;
}

TEST_F(LimitsPanelTest, AFigureWithoutTheChosenCurveAsksAgain)
{
    limits_.open(first_);
    EXPECT_EQ(texts().find("Choose a curve"), std::string::npos);
    std::vector<float> x{0, 1, 2, 3}, y{1, 2, 3, 4};
    axes_.line(x, y).label("a");
    axes_.line(x, y).label("b");
    EXPECT_EQ(texts().find("Choose a curve"), std::string::npos);
    axes_.remove_series(0);
    EXPECT_NE(texts().find("Choose a curve"), std::string::npos) << texts();
}

