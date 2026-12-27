// The Data Table panel with a mouse and a keyboard, in a bare ImGui context without a GPU.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <cmath>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <memory>
    #include <optional>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series_states.hpp>
    #include <string>
    #include <vector>

    #include "ui/data/csv_loader.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/table_panel.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace
{

using namespace spectra;
using ui::TablePanel;

std::string g_clipboard;

LineSeries& line(Axes&                      ax,
                 const std::string&         label,
                 const std::vector<double>& x,
                 const std::vector<double>& y)
{
    LineSeries& s = ax.line();
    s.set_x(std::span<const double>(x));
    s.set_y(std::span<const double>(y));
    s.label(label);
    return s;
}

class TablePanelTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io                     = ImGui::GetIO();
        io.DisplaySize                  = ImVec2(900.0f, 600.0f);
        io.DeltaTime                    = 0.05f;
        io.IniFilename                  = nullptr;
        io.ConfigMacOSXBehaviors        = false;
        io.ConfigInputTrickleEventQueue = false;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        g_clipboard.clear();
        ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
        { g_clipboard = text; };
        panel_.set_visible(true);
    }

    void TearDown() override
    {
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }

    // Ten rows: x is 0 to 9, up is x, down is 9 - x, and wave has no order.
    void ten_rows()
    {
        Axes&               ax = figure_.subplot(1, 1, 1);
        std::vector<double> x, up, down;
        for (int i = 0; i < 10; ++i)
        {
            x.push_back(i);
            up.push_back(i);
            down.push_back(9 - i);
        }
        up_ = &line(ax, "up", x, up);
        line(ax, "down", x, down);
        line(ax, "wave", x, {3, 1, 4, 1, 5, 9, 2, 6, 5, 3});
        in_.figure = &figure_;
        frame();
        frame();
    }

    // With @p text: all text that the panel draws, as Dear ImGui gets it.
    TablePanel::Output frame(std::string* text = nullptr)
    {
        ui::update_popup_navigation();
        ImGui::NewFrame();
        if (text)
            ImGui::LogToBuffer();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(size_);
        TablePanel::Output out = panel_.draw(in_);
        if (text)
        {
            *text = ImGui::GetCurrentContext()->LogBuffer.c_str();
            std::erase(*text, '\r');   // Dear ImGui ends lines as the system does
            ImGui::LogFinish();
        }
        ImGui::Render();
        EXPECT_EQ(ImGui::GetCurrentContext()->ErrorCountCurrentFrame, 0) << "wrong use of ImGui";
        if (out.chosen)
            chosen_ = out.chosen;
        if (out.show)
            show_ = out.show;
        copied_ += out.copied;
        return out;
    }

    ImGuiTable* table() const
    {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        for (int i = 0; i < g.Tables.GetMapSize(); ++i)
            if (ImGuiTable* t = g.Tables.TryGetMapData(i); t && t->LastFrameActive == g.FrameCount)
                return t;
        return nullptr;
    }

    // The middle of a cell; row -1 is the header.
    ImVec2 at(int row, std::size_t column) const
    {
        const ImGuiTable* t   = table();
        const float       h   = t->RowMinHeight;
        const auto&       col = t->Columns[static_cast<int>(column)];
        return {(col.MinX + col.MaxX) * 0.5f,
                t->OuterRect.Min.y + 1.0f + h * (static_cast<float>(row) + 1.5f)};
    }

    void move(ImVec2 pos)
    {
        ImGui::GetIO().AddMousePosEvent(pos.x, pos.y);
        frame();
    }

    void button(bool down, int which = 0)
    {
        ImGui::GetIO().AddMouseButtonEvent(which, down);
        frame();
    }

    void click(ImVec2 pos)
    {
        move(pos);
        button(true);
        button(false);
        // Not a part of a double-click with the next one.
        for (int i = 0; i < 10; ++i)
            frame();
    }

    void press(ImGuiKey key, ImGuiKey mod = ImGuiKey_None)
    {
        ImGuiIO& io = ImGui::GetIO();
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, true);
        io.AddKeyEvent(key, true);
        frame();
        io.AddKeyEvent(key, false);
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, false);
        frame();
    }

    void type(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame();
    }

    std::vector<std::string> column(std::size_t c) const
    {
        std::vector<std::string> out;
        for (std::size_t r = 0; r < panel_.table().rows(); ++r)
            out.push_back(panel_.table().text(r, c));
        return out;
    }

    ui::ThemeManager                 theme_;
    Figure                           figure_;
    LineSeries*                      up_ = nullptr;
    TablePanel                       panel_;
    TablePanel::Input                in_;
    ImVec2                           size_{700.0f, 500.0f};
    std::optional<TablePanel::Place> chosen_;
    std::optional<TablePanel::Place> show_;
    std::size_t                      copied_ = 0;
};

using Strings = std::vector<std::string>;

}   // namespace

TEST_F(TablePanelTest, AClickOnARowGivesItsTime)
{
    ten_rows();
    EXPECT_FALSE(panel_.marked());
    click(at(4, 2));
    ASSERT_TRUE(chosen_);
    EXPECT_EQ(chosen_->x, 4.0);
    EXPECT_EQ(chosen_->axes.get(), figure_.axes()[0].get());
    EXPECT_EQ(chosen_->series.get(), up_);
    ASSERT_TRUE(panel_.selection());
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{4, 4, {2}}));
    ASSERT_TRUE(panel_.marked());
    EXPECT_EQ(panel_.marked()->x, 4.0);
    EXPECT_FALSE(show_);

    // Hidden, or when the plot is gone, it marks nothing.
    panel_.set_visible(false);
    frame();
    EXPECT_FALSE(panel_.marked());
}

TEST_F(TablePanelTest, ADoubleClickOrEnterShowsTheRowInThePlot)
{
    ten_rows();
    move(at(3, 1));
    button(true);
    button(false);
    EXPECT_FALSE(show_);
    button(true);
    button(false);
    ASSERT_TRUE(show_);
    EXPECT_EQ(show_->x, 3.0);
    show_.reset();
    press(ImGuiKey_DownArrow);
    EXPECT_FALSE(show_);
    press(ImGuiKey_Enter);
    ASSERT_TRUE(show_);
    EXPECT_EQ(show_->x, 4.0);
}

TEST_F(TablePanelTest, CellsAreSelectedWithTheMouse)
{
    ten_rows();
    move(at(2, 1));
    button(true);
    move(at(4, 2));
    move(at(6, 3));
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{2, 6, {1, 2, 3}}));
    button(false);
    move(at(1, 1));
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{2, 6, {1, 2, 3}}));
    // The time is that of the press.
    EXPECT_EQ(chosen_->x, 2.0);

    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    click(at(8, 1));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{2, 8, {1}}));
    EXPECT_EQ(chosen_->x, 2.0);
}

TEST_F(TablePanelTest, CellsAreSelectedWithTheKeyboard)
{
    ten_rows();
    click(at(4, 2));
    EXPECT_TRUE(panel_.has_keys());
    press(ImGuiKey_DownArrow);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{5, 5, {2}}));
    EXPECT_EQ(chosen_->x, 5.0);
    press(ImGuiKey_LeftArrow);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{5, 5, {1}}));
    press(ImGuiKey_UpArrow, ImGuiMod_Shift);
    press(ImGuiKey_RightArrow, ImGuiMod_Shift);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{4, 5, {1, 2}}));
    press(ImGuiKey_End, ImGuiMod_Shift);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{5, 9, {1, 2}}));
    press(ImGuiKey_Home);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{0, 0, {2}}));
    press(ImGuiKey_A, ImGuiMod_Ctrl);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{0, 9, {0, 1, 2, 3}}));
    press(ImGuiKey_Escape);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{0, 0, {0}}));
    press(ImGuiKey_Escape);
    EXPECT_FALSE(panel_.selection());
}

TEST_F(TablePanelTest, CopiesTheSelection)
{
    ten_rows();
    click(at(1, 1));
    press(ImGuiKey_DownArrow, ImGuiMod_Shift);
    press(ImGuiKey_RightArrow, ImGuiMod_Shift);
    press(ImGuiKey_C, ImGuiMod_Ctrl);
    EXPECT_EQ(g_clipboard, "1\t8\n2\t7\n");
    EXPECT_EQ(copied_, 4u);
}

TEST_F(TablePanelTest, AClickOnAHeaderSorts)
{
    ten_rows();
    click(at(3, 1));
    click(at(-1, 3));
    EXPECT_EQ(column(3), (Strings{"1", "1", "2", "3", "3", "4", "5", "5", "6", "9"}));
    // The row that was selected still is.
    ASSERT_TRUE(panel_.selection());
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{1, 1, {1}}));
    click(at(-1, 3));
    EXPECT_EQ(column(3).front(), "9");
    click(at(-1, 3));
    EXPECT_FALSE(panel_.table().sorted_by());
    EXPECT_EQ(column(1).front(), "0");
}

TEST_F(TablePanelTest, TheFilterIsAppliedAfterAPause)
{
    ten_rows();
    click(at(3, 1));
    // The first field from the left.
    const ImGuiTable* t = table();
    click(ImVec2(
        t->OuterRect.Min.x + 30.0f,
        t->OuterRect.Min.y - ImGui::GetStyle().ItemSpacing.y - 0.5f * ImGui::GetFrameHeight()));
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    EXPECT_FALSE(panel_.has_keys());
    type("wave > 4");
    frame();
    frame();
    EXPECT_EQ(panel_.table().rows(), 10u);
    EXPECT_TRUE(panel_.wants_frame());
    for (int i = 0; i < 8; ++i)
        frame();
    EXPECT_FALSE(panel_.wants_frame());
    EXPECT_EQ(column(0), (Strings{"4", "5", "7", "8"}));
    // Its row is hidden.
    EXPECT_FALSE(panel_.selection());
    type(" + 100");
    press(ImGuiKey_Enter);
    EXPECT_EQ(panel_.table().rows(), 0u);
}

TEST_F(TablePanelTest, GoesToATime)
{
    std::vector<double> x, y;
    for (int i = 0; i < 1000; ++i)
    {
        x.push_back(i * 0.5);
        y.push_back(i);
    }
    line(figure_.subplot(1, 1, 1), "a", x, y);
    in_.figure = &figure_;
    frame();
    panel_.focus_go_to();
    EXPECT_TRUE(panel_.wants_frame() || ImGui::GetIO().WantTextInput);
    frame();
    frame();
    frame();
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    type("250.1");
    press(ImGuiKey_Enter);
    ASSERT_TRUE(chosen_);
    EXPECT_EQ(chosen_->x, 250.0);
    ASSERT_TRUE(show_);
    ASSERT_TRUE(panel_.selection());
    EXPECT_EQ(panel_.selection()->first_row, 500u);
    EXPECT_LT(panel_.first_row(), 500u);
    EXPECT_GT(panel_.first_row(), 450u);
    // The keyboard goes on in the cells.
    frame();
    press(ImGuiKey_DownArrow);
    EXPECT_EQ(chosen_->x, 250.5);

    chosen_.reset();
    panel_.focus_go_to();
    frame();
    frame();
    frame();
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    type("noon");
    press(ImGuiKey_Enter);
    EXPECT_FALSE(chosen_);
}

TEST_F(TablePanelTest, TheCrosshairScrollsToItsRow)
{
    std::vector<double> x, y;
    for (int i = 0; i < 1000; ++i)
    {
        x.push_back(i);
        y.push_back(i);
    }
    Axes& ax = figure_.subplot(1, 1, 1);
    line(ax, "a", x, y);
    in_.figure = &figure_;
    frame();
    frame();
    in_.crosshair_axes = &ax;
    in_.crosshair_x    = 700.2;
    frame();
    EXPECT_LE(panel_.first_row(), 700u);
    EXPECT_GT(panel_.first_row(), 650u);
    // It does not hold the table there.
    const std::size_t there = panel_.first_row();
    move(at(3, 1));
    ImGui::GetIO().AddMouseWheelEvent(0.0f, 2.0f);
    frame();
    frame();
    EXPECT_LT(panel_.first_row(), there);
}

TEST_F(TablePanelTest, NewSamplesStayInViewAtTheEnd)
{
    std::vector<double> x, y;
    for (int i = 0; i < 200; ++i)
    {
        x.push_back(i);
        y.push_back(i);
    }
    LineSeries& s = line(figure_.subplot(1, 1, 1), "a", x, y);
    in_.figure    = &figure_;
    frame();
    frame();
    s.append(200.0f, 1.0f);
    frame();
    EXPECT_EQ(panel_.first_row(), 0u);

    click(at(2, 1));
    press(ImGuiKey_End);
    const std::size_t end = panel_.first_row();
    EXPECT_GT(end, 100u);
    s.append(201.0f, 1.0f);
    s.append(202.0f, 1.0f);
    frame();
    EXPECT_EQ(panel_.first_row(), end + 2);
    // The selected row is still that of its sample.
    EXPECT_EQ(panel_.selection()->first_row, 200u);
}

// Dear ImGui's own scrolling loses rows after 16 million pixels.
TEST_F(TablePanelTest, EveryRowOfALongTableCanBeReached)
{
    constexpr int      N = 3'000'000;
    std::vector<float> x(N), y(N);
    for (int i = 0; i < N; ++i)
    {
        x[static_cast<std::size_t>(i)] = static_cast<float>(i);
        y[static_cast<std::size_t>(i)] = static_cast<float>(i % 7);
    }
    figure_.subplot(1, 1, 1).line(x, y);
    in_.figure = &figure_;
    for (int i = 0; i < 20; ++i)
        frame();
    EXPECT_FALSE(table()->InnerWindow->ScrollbarY) << "a second one beside that of the panel";
    click(at(2, 1));
    press(ImGuiKey_End);
    EXPECT_EQ(chosen_->x, N - 1.0);
    const std::size_t end = panel_.first_row();
    move(at(2, 1));
    ImGui::GetIO().AddMouseWheelEvent(0.0f, 1.0f);
    frame();
    EXPECT_EQ(panel_.first_row(), end - 3);
}

// In a small window the rows come before the line with the number of rows.
TEST_F(TablePanelTest, ALowPanelShowsRows)
{
    ten_rows();
    for (const float height : {60.0f, 100.0f, 130.0f, 160.0f, 200.0f, 300.0f})
    {
        SCOPED_TRACE(height);
        ImGui::SetWindowSize(TablePanel::TITLE, ImVec2(500.0f, height));
        frame();
        frame();
        const ImGuiTable* t = table();
        if (!t && height < 100.0f)
            continue;   // no room at all
        ASSERT_NE(t, nullptr);
        EXPECT_GE(t->OuterRect.GetHeight(), 2.0f * t->RowMinHeight);
        EXPECT_FALSE(t->InnerWindow->ScrollbarY);
    }
}

TEST_F(TablePanelTest, HiddenColumnsStayHiddenWhenACurveIsAdded)
{
    ten_rows();
    table()->Columns[2].IsUserEnabledNextFrame = false;
    frame();
    frame();
    click(at(1, 1));
    press(ImGuiKey_RightArrow);
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{1, 1, {3}}));

    line(*figure_.axes()[0], "more", {0, 1, 2}, {5, 5, 5});
    frame();
    frame();
    EXPECT_FALSE(table()->Columns[2].IsUserEnabled);
    EXPECT_TRUE(table()->Columns[4].IsUserEnabled);
    // The selection too.
    EXPECT_EQ(*panel_.selection(), (ui::CellRange{1, 1, {3}}));
}

TEST_F(TablePanelTest, ACurveOrAFigureCanGoAway)
{
    ten_rows();
    click(at(1, 3));
    figure_.axes()[0]->remove_series(0);
    EXPECT_NO_FATAL_FAILURE(frame());
    EXPECT_EQ(panel_.table().columns().size(), 3u);
    figure_.axes()[0]->clear_series();
    frame();
    EXPECT_TRUE(panel_.table().columns().empty());
    EXPECT_FALSE(panel_.marked());
    in_.figure = nullptr;
    frame();
    EXPECT_TRUE(panel_.table().columns().empty());
}

TEST_F(TablePanelTest, ShowsAnOpenFile)
{
    ui::data_sidebar::CsvProvider files;
    const uint64_t                id =
        files.add_file("/runs/imu.csv", parse_csv_text("time,ax,ay\n0,1,2\n1,3,4\n2,5,6\n"));
    ASSERT_NE(id, 0u);
    in_.files = &files;
    panel_.show_file("/runs/imu.csv");
    frame();
    frame();
    EXPECT_EQ(column(2), (Strings{"2", "4", "6"}));
    click(at(1, 1));
    // It is in no plot.
    EXPECT_FALSE(chosen_);

    // The plot that shows a column of it over the same x.
    Axes&       ax = figure_.subplot(1, 1, 1);
    LineSeries& s  = line(ax, "ay", {0, 1, 2}, {2, 4, 6});
    s.set_data_binding(files.field_binding(id, 2));
    in_.figure = &figure_;
    click(at(2, 1));
    ASSERT_TRUE(chosen_);
    EXPECT_EQ(chosen_->x, 2.0);
    EXPECT_EQ(chosen_->axes.get(), &ax);

    // Closed: the figure again.
    files.close_source(id);
    frame();
    EXPECT_EQ(panel_.file(), "");
    EXPECT_EQ(panel_.table().columns().size(), 2u);
}

TEST_F(TablePanelTest, ShowsTheSheetThatWasAskedFor)
{
    ui::data_sidebar::CsvProvider files;
    const auto                    sheet = [&](const char* name, const char* text)
    {
        CsvData data       = parse_csv_text(text);
        data.options.table = name;
        return files.add_file("/runs/book.xlsx", std::move(data));
    };
    ASSERT_NE(sheet("Motors", "t,rpm\n0,100\n1,200\n"), 0u);
    const uint64_t second = sheet("Battery", "t,volts\n0,12\n1,11\n");
    ASSERT_NE(second, 0u);
    ASSERT_EQ(files.files().size(), 2u);
    in_.files = &files;
    panel_.show_file("/runs/book.xlsx", "Battery");
    std::string text;
    frame();
    frame(&text);
    EXPECT_EQ(column(1), (Strings{"12", "11"}));
    EXPECT_NE(text.find("book.xlsx: Battery"), std::string::npos) << text;

    files.close_source(second);
    frame();
    EXPECT_EQ(panel_.file(), "");
}

// Names with Hebrew letters are turned round to be drawn, and copied as they are.
TEST_F(TablePanelTest, NamesAreDrawnFromTheRight)
{
    size_    = ImVec2(900.0f, 500.0f);   // one line for all fields above the table
    Axes& ax = figure_.subplot(1, 1, 1);
    ax.title("ניסוי");
    ax.xlabel("זמן");
    line(ax, "מתח", {0, 1, 2}, {5, 6, 7});
    line(ax, "זרם", {0, 0.5, 1.5, 2}, {1, 2, 3, 4});
    line(ax, "a##b", {0, 1, 2}, {1, 1, 1});
    in_.figure = &figure_;
    ui::data_sidebar::CsvProvider files;
    ASSERT_NE(files.add_file("/runs/טיסה.csv", parse_csv_text("זמן,מתח\n0,1\n1,3\n")), 0u);
    in_.files = &files;
    frame();
    frame();

    const auto shows = [this](const Strings& expected)
    {
        std::string text;
        frame(&text);
        for (const std::string& part : expected)
            EXPECT_NE(text.find(part), std::string::npos) << part << " is not in\n" << text;
        for (const char* stored : {"ניסוי", "זמן", "מתח", "זרם", "טיסה"})
            EXPECT_EQ(text.find(stored), std::string::npos) << stored << " is in\n" << text;
    };
    const auto wait = [this]
    {
        for (int i = 0; i < 20; ++i)
            frame();
    };
    // The fields above the table, at @p x from its left edge.
    const auto above = [this](float x)
    {
        const ImRect r = table()->OuterRect;
        return ImVec2(r.Min.x + x,
                      r.Min.y - ImGui::GetStyle().ItemSpacing.y - 0.5f * ImGui::GetFrameHeight());
    };

    shows({"ןמז", "חתמ", "םרז", "a# #b", "Rows: חתמ", "Go to ןמז"});
    move(at(-1, 1));
    wait();
    shows({"חתמ\n", "In יוסינ", "In a filter: "});
    // The columns that can be hidden, then the signals that can give the rows.
    button(true, 1);
    button(false, 1);
    wait();
    ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    shows({"Size column to fit", "חתמ"});
    press(ImGuiKey_Escape);
    click(above(200.0f));
    ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    shows({"חתמ", "םרז"});
    press(ImGuiKey_Escape);
    click(above(30.0f));
    ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    shows({"Figure on screen", "csv.הסיט"});
    press(ImGuiKey_Escape);

    panel_.show_file("/runs/טיסה.csv");
    frame();
    frame();
    move(above(30.0f));
    wait();
    shows({"csv.הסיט", "/runs/הסיט.csv", "ןמז", "חתמ"});

    const auto tsv = panel_.table().tsv({0, 1, {0, 1}}, true, 1000);
    ASSERT_TRUE(tsv);
    EXPECT_EQ(*tsv, "זמן\tמתח\n0\t1\n1\t3\n");
}

// The figure on screen can change or close while the mouse selects cells.
TEST_F(TablePanelTest, StatesAreShownByName)
{
    Axes& ax = figure_.subplot(1, 1, 1);
    ax.states(std::vector<double>{0, 2, 3},
              std::vector<std::string>{"תקלה 12", "##two\nlines", "ok"})
        .label("mode");
    line(ax, "speed", {0, 1, 2, 3}, {5, 6, 7, 8});
    ax.states(std::vector<double>{0}, std::vector<std::string>{"##" + std::string(80, 'w')});
    in_.figure = &figure_;
    frame();
    frame();
    const auto wait = [this]
    {
        for (int i = 0; i < 20; ++i)
            frame();
        std::string text;
        frame(&text);
        return text;
    };
    // The letters in a cell, each as its place in the font, and where they begin.
    struct Drawn
    {
        std::vector<float> letters;
        float              left  = 0.0f;
        ImU32              color = 0;
    };
    const auto drawn = [this](int row, std::size_t col)
    {
        const ImGuiTable* t      = table();
        const ImRect      cell   = ImGui::TableGetCellBgRect(t, static_cast<int>(col));
        const float       top    = at(row, col).y - 0.5f * t->RowMinHeight;
        const float       bottom = top + t->RowMinHeight;
        const ImU32       colors[]{ui::to_imu32(ui::theme().text_primary),
                                   ui::to_imu32(ui::theme().text_tertiary)};
        Drawn             out;
        for (const ImDrawVert& v : t->InnerWindow->DrawList->VtxBuffer)
        {
            if (v.pos.x < cell.Min.x || v.pos.x > cell.Max.x || v.pos.y < top || v.pos.y > bottom
                || std::ranges::find(colors, v.col) == std::end(colors))
                continue;
            if (out.letters.empty())
                out.left = v.pos.x - cell.Min.x;
            out.letters.push_back(v.uv.x);
            out.color = v.col;
        }
        return out;
    };
    const auto letters_of = [](const char* text)
    {
        ImDrawList* list = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
        const int   from = list->VtxBuffer.Size;
        list->AddText(ImGui::GetIO().Fonts->Fonts[0],
                      ImGui::GetStyle().FontSizeBase,
                      ImVec2(0.0f, 0.0f),
                      IM_COL32_WHITE,
                      text);
        std::vector<float> out;
        for (int i = from; i < list->VtxBuffer.Size; ++i)
            out.push_back(list->VtxBuffer[i].uv.x);
        return out;
    };
    // From the left, unlike numbers; Hebrew turned round, and a line break is no second line.
    const Drawn first = drawn(0, 1);
    EXPECT_EQ(first.letters, letters_of("12 הלקת"));
    EXPECT_LT(first.left, 10.0f);
    EXPECT_EQ(first.color, ui::to_imu32(ui::theme().text_primary));
    EXPECT_GT(drawn(0, 2).left, 30.0f);
    EXPECT_EQ(drawn(1, 1).letters, first.letters);
    EXPECT_EQ(drawn(1, 1).color, ui::to_imu32(ui::theme().text_tertiary));
    EXPECT_EQ(drawn(2, 1).letters, letters_of("##two lines"));
    EXPECT_GT(drawn(0, 3).letters.size(), 4u * 20);   // cut off, but not at the ##

    move(at(1, 1));
    EXPECT_NE(wait().find("Unchanged since the sample before"), std::string::npos);
    move(at(0, 1));
    EXPECT_EQ(wait().find("Unchanged"), std::string::npos);
    move(at(-1, 0));
    const std::string text = wait();
    EXPECT_NE(text.find("Filter, such as mode == \"12 הלקת\""), std::string::npos) << text;
}

TEST_F(TablePanelTest, ADragEndsWithItsTable)
{
    ten_rows();
    Figure other;
    Figure empty;
    line(other.subplot(1, 1, 1), "other", {0, 1, 2, 3}, {4, 5, 6, 7});
    const std::vector<const Figure*> next = {&other, &empty, nullptr};
    for (std::size_t i = 0; i < next.size(); ++i)
    {
        SCOPED_TRACE(i);
        in_.figure = &figure_;
        frame();
        frame();
        move(at(2, 1));
        button(true);
        const ImVec2 to = at(5, 2);
        move(to);
        ASSERT_TRUE(panel_.selection());
        EXPECT_TRUE(panel_.wants_frame());

        in_.figure = next[i];
        move(ImVec2(to.x, to.y - 5.0f));
        move(to);
        EXPECT_FALSE(panel_.selection());
        // No frames for a drag that is over.
        for (int k = 0; k < 5; ++k)
            frame();
        EXPECT_FALSE(panel_.wants_frame());
        button(false);
    }
}

// The row that was clicked, while there are no cursors.
TEST_F(TablePanelTest, ItsRowIsALineInThePlotsOverTheSameX)
{
    for (int i = 1; i <= 2; ++i)
    {
        Axes& ax = figure_.subplot(2, 1, i);
        line(ax, "a", {0, 10}, {0, 10});
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
    }
    figure_.compute_layout();
    ImGui::NewFrame();
    DataInteraction data;
    const auto      drawn = [&]
    {
        ImDrawList dl(ImGui::GetDrawListSharedData());
        dl._ResetForNewFrame();
        dl.PushClipRectFullScreen();
        dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
        data.draw_pinned_overlays(figure_, &dl);
        std::vector<ImVec2> points;
        for (const ImDrawVert& v : dl.VtxBuffer)
            points.push_back(v.pos);
        return points;
    };
    const std::size_t before = drawn().size();
    data.mark_x(figure_.axes()[1].get(), 4.0);
    const auto with_mark = drawn();
    EXPECT_GT(with_mark.size(), before);
    for (const auto& axes : figure_.axes())
    {
        const Rect& vp = axes->viewport();
        const float x  = vp.x + vp.w * 0.4f;
        EXPECT_TRUE(std::ranges::any_of(with_mark,
                                        [&](ImVec2 p) {
                                            return std::abs(p.x - x) < 3.0f && p.y > vp.y - 3.0f
                                                   && p.y < vp.y + vp.h + 3.0f;
                                        }));
    }
    data.mark_x(figure_.axes()[1].get(), 40.0);   // out of view
    EXPECT_EQ(drawn().size(), before);
    data.mark_x(nullptr, 0.0);
    EXPECT_EQ(drawn().size(), before);
    ImGui::Render();
}

#endif   // SPECTRA_USE_IMGUI
