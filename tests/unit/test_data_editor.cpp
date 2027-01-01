#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_stats.hpp>

#include "ui/commands/ops_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/data_editor.hpp"
#include "ui/overlay/readout_format.hpp"
#include "ui/shell/floating_panel.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/theme/theme.hpp"
#endif

// DataEditor is behind SPECTRA_USE_IMGUI guard, so most tests here cover the
// data model, which does not need ImGui.  DataEditorEdit clicks in the table.

using namespace spectra;

// ─── Test Fixtures ──────────────────────────────────────────────────────────

class DataEditorDataTest : public ::testing::Test
{
   protected:
    void SetUp() override { fig_ = std::make_unique<Figure>(); }

    std::unique_ptr<Figure> fig_;
};

// ─── 2D Series Data Access ──────────────────────────────────────────────────

TEST_F(DataEditorDataTest, LineSeries2DDataAccess)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y    = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    auto&              line = ax.line(x, y);

    EXPECT_EQ(line.point_count(), 5u);
    EXPECT_FLOAT_EQ(line.x_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(line.y_data()[4], 50.0f);
}

TEST_F(DataEditorDataTest, ScatterSeries2DDataAccess)
{
    auto&              ax      = fig_->subplot(1, 1, 1);
    std::vector<float> x       = {0.5f, 1.5f, 2.5f};
    std::vector<float> y       = {5.0f, 15.0f, 25.0f};
    auto&              scatter = ax.scatter(x, y);

    EXPECT_EQ(scatter.point_count(), 3u);
    EXPECT_FLOAT_EQ(scatter.x_data()[1], 1.5f);
    EXPECT_FLOAT_EQ(scatter.y_data()[2], 25.0f);
}

// ─── 2D Series Inline Edit (set_x / set_y) ─────────────────────────────────

TEST_F(DataEditorDataTest, LineSeriesEditX)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f, 2.0f, 3.0f};
    std::vector<float> y    = {10.0f, 20.0f, 30.0f};
    auto&              line = ax.line(x, y);

    // Edit X[1] from 2.0 to 99.0
    std::vector<float> new_x(line.x_data().begin(), line.x_data().end());
    new_x[1] = 99.0f;
    line.set_x(new_x);

    EXPECT_FLOAT_EQ(line.x_data()[1], 99.0f);
    EXPECT_EQ(line.point_count(), 3u);
}

TEST_F(DataEditorDataTest, LineSeriesEditY)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f, 2.0f, 3.0f};
    std::vector<float> y    = {10.0f, 20.0f, 30.0f};
    auto&              line = ax.line(x, y);

    std::vector<float> new_y(line.y_data().begin(), line.y_data().end());
    new_y[0] = -5.0f;
    line.set_y(new_y);

    EXPECT_FLOAT_EQ(line.y_data()[0], -5.0f);
}

TEST_F(DataEditorDataTest, ScatterSeriesEditX)
{
    auto&              ax      = fig_->subplot(1, 1, 1);
    std::vector<float> x       = {1.0f, 2.0f};
    std::vector<float> y       = {10.0f, 20.0f};
    auto&              scatter = ax.scatter(x, y);

    std::vector<float> new_x(scatter.x_data().begin(), scatter.x_data().end());
    new_x[0] = 42.0f;
    scatter.set_x(new_x);

    EXPECT_FLOAT_EQ(scatter.x_data()[0], 42.0f);
}

TEST_F(DataEditorDataTest, ScatterSeriesEditY)
{
    auto&              ax      = fig_->subplot(1, 1, 1);
    std::vector<float> x       = {1.0f, 2.0f};
    std::vector<float> y       = {10.0f, 20.0f};
    auto&              scatter = ax.scatter(x, y);

    std::vector<float> new_y(scatter.y_data().begin(), scatter.y_data().end());
    new_y[1] = -100.0f;
    scatter.set_y(new_y);

    EXPECT_FLOAT_EQ(scatter.y_data()[1], -100.0f);
}

// ─── 3D Series Data Access ──────────────────────────────────────────────────

TEST_F(DataEditorDataTest, LineSeries3DDataAccess)
{
    auto&              ax3d   = fig_->subplot3d(1, 1, 1);
    std::vector<float> x      = {1.0f, 2.0f, 3.0f};
    std::vector<float> y      = {4.0f, 5.0f, 6.0f};
    std::vector<float> z      = {7.0f, 8.0f, 9.0f};
    auto&              line3d = ax3d.line3d(x, y, z);

    EXPECT_EQ(line3d.point_count(), 3u);
    EXPECT_FLOAT_EQ(line3d.x_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(line3d.y_data()[1], 5.0f);
    EXPECT_FLOAT_EQ(line3d.z_data()[2], 9.0f);
}

TEST_F(DataEditorDataTest, ScatterSeries3DDataAccess)
{
    auto&              ax3d      = fig_->subplot3d(1, 1, 1);
    std::vector<float> x         = {0.1f, 0.2f};
    std::vector<float> y         = {0.3f, 0.4f};
    std::vector<float> z         = {0.5f, 0.6f};
    auto&              scatter3d = ax3d.scatter3d(x, y, z);

    EXPECT_EQ(scatter3d.point_count(), 2u);
    EXPECT_FLOAT_EQ(scatter3d.x_data()[0], 0.1f);
    EXPECT_FLOAT_EQ(scatter3d.z_data()[1], 0.6f);
}

// ─── 3D Series Inline Edit ──────────────────────────────────────────────────

TEST_F(DataEditorDataTest, LineSeries3DEditZ)
{
    auto&              ax3d   = fig_->subplot3d(1, 1, 1);
    std::vector<float> x      = {1.0f, 2.0f};
    std::vector<float> y      = {3.0f, 4.0f};
    std::vector<float> z      = {5.0f, 6.0f};
    auto&              line3d = ax3d.line3d(x, y, z);

    std::vector<float> new_z(line3d.z_data().begin(), line3d.z_data().end());
    new_z[0] = 999.0f;
    line3d.set_z(new_z);

    EXPECT_FLOAT_EQ(line3d.z_data()[0], 999.0f);
}

TEST_F(DataEditorDataTest, ScatterSeries3DEditXYZ)
{
    auto&              ax3d      = fig_->subplot3d(1, 1, 1);
    std::vector<float> x         = {1.0f, 2.0f, 3.0f};
    std::vector<float> y         = {4.0f, 5.0f, 6.0f};
    std::vector<float> z         = {7.0f, 8.0f, 9.0f};
    auto&              scatter3d = ax3d.scatter3d(x, y, z);

    std::vector<float> new_x(scatter3d.x_data().begin(), scatter3d.x_data().end());
    new_x[2] = 100.0f;
    scatter3d.set_x(new_x);

    std::vector<float> new_y(scatter3d.y_data().begin(), scatter3d.y_data().end());
    new_y[0] = 200.0f;
    scatter3d.set_y(new_y);

    std::vector<float> new_z(scatter3d.z_data().begin(), scatter3d.z_data().end());
    new_z[1] = 300.0f;
    scatter3d.set_z(new_z);

    EXPECT_FLOAT_EQ(scatter3d.x_data()[2], 100.0f);
    EXPECT_FLOAT_EQ(scatter3d.y_data()[0], 200.0f);
    EXPECT_FLOAT_EQ(scatter3d.z_data()[1], 300.0f);
}

// ─── Multiple Axes ──────────────────────────────────────────────────────────

TEST_F(DataEditorDataTest, MultipleAxesIteration)
{
    auto& ax1 = fig_->subplot(2, 1, 1);
    auto& ax2 = fig_->subplot(2, 1, 2);

    std::vector<float> x1 = {1.0f, 2.0f};
    std::vector<float> y1 = {3.0f, 4.0f};
    ax1.line(x1, y1);

    std::vector<float> x2 = {5.0f, 6.0f, 7.0f};
    std::vector<float> y2 = {8.0f, 9.0f, 10.0f};
    ax2.scatter(x2, y2);

    // 2D axes are stored in axes(), not all_axes()
    EXPECT_EQ(fig_->axes().size(), 2u);
    EXPECT_EQ(fig_->axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig_->axes()[1]->series().size(), 1u);
}

TEST_F(DataEditorDataTest, MixedAxes2D3D)
{
    fig_->subplot(1, 2, 1);
    fig_->subplot3d(1, 2, 2);

    // 2D and 3D axes are stored in separate vectors
    EXPECT_EQ(fig_->axes().size(), 1u);
    EXPECT_EQ(fig_->all_axes().size(), 2u);   // subplot3d uses all_axes_
    EXPECT_NE(dynamic_cast<Axes*>(fig_->axes()[0].get()), nullptr);
    EXPECT_NE(dynamic_cast<Axes3D*>(fig_->all_axes()[1].get()), nullptr);
}

// ─── Empty States ───────────────────────────────────────────────────────────

TEST_F(DataEditorDataTest, EmptyFigure)
{
    EXPECT_TRUE(fig_->axes().empty());
    EXPECT_TRUE(fig_->all_axes().empty());
}

TEST_F(DataEditorDataTest, EmptyAxes)
{
    fig_->subplot(1, 1, 1);
    EXPECT_TRUE(fig_->axes()[0]->series().empty());
}

TEST_F(DataEditorDataTest, EmptySeriesData)
{
    auto& ax   = fig_->subplot(1, 1, 1);
    auto& line = ax.line();

    EXPECT_EQ(line.point_count(), 0u);
    EXPECT_TRUE(line.x_data().empty());
    EXPECT_TRUE(line.y_data().empty());
}

// ─── Series Labels and Colors ───────────────────────────────────────────────

TEST_F(DataEditorDataTest, SeriesLabelDisplay)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f};
    std::vector<float> y    = {2.0f};
    auto&              line = ax.line(x, y).label("Temperature");

    EXPECT_EQ(line.label(), "Temperature");
}

TEST_F(DataEditorDataTest, SeriesColorDisplay)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f};
    std::vector<float> y    = {2.0f};
    auto&              line = ax.line(x, y).color(Color{1.0f, 0.0f, 0.0f, 1.0f});

    EXPECT_FLOAT_EQ(line.color().r, 1.0f);
    EXPECT_FLOAT_EQ(line.color().g, 0.0f);
}

// ─── Dirty Flag After Edit ──────────────────────────────────────────────────

TEST_F(DataEditorDataTest, DirtyFlagAfterSetX)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f, 2.0f};
    std::vector<float> y    = {3.0f, 4.0f};
    auto&              line = ax.line(x, y);

    line.clear_dirty();
    EXPECT_FALSE(line.is_dirty());

    std::vector<float> new_x = {10.0f, 20.0f};
    line.set_x(new_x);
    EXPECT_TRUE(line.is_dirty());
}

TEST_F(DataEditorDataTest, DirtyFlagAfterSetY)
{
    auto&              ax   = fig_->subplot(1, 1, 1);
    std::vector<float> x    = {1.0f, 2.0f};
    std::vector<float> y    = {3.0f, 4.0f};
    auto&              line = ax.line(x, y);

    line.clear_dirty();
    std::vector<float> new_y = {30.0f, 40.0f};
    line.set_y(new_y);
    EXPECT_TRUE(line.is_dirty());
}

// ─── Large Dataset ──────────────────────────────────────────────────────────

TEST_F(DataEditorDataTest, LargeDataset)
{
    auto&              ax = fig_->subplot(1, 1, 1);
    constexpr size_t   N  = 10000;
    std::vector<float> x(N), y(N);
    for (size_t i = 0; i < N; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i * i);
    }
    auto& line = ax.line(x, y);

    EXPECT_EQ(line.point_count(), N);
    EXPECT_FLOAT_EQ(line.x_data()[9999], 9999.0f);

    // Edit a point in the middle
    std::vector<float> new_x(line.x_data().begin(), line.x_data().end());
    new_x[5000] = -1.0f;
    line.set_x(new_x);
    EXPECT_FLOAT_EQ(line.x_data()[5000], -1.0f);
}

// ─── Multiple Series in Same Axes ───────────────────────────────────────────

TEST_F(DataEditorDataTest, MultipleSeriesPerAxes)
{
    auto& ax = fig_->subplot(1, 1, 1);

    std::vector<float> x1 = {1.0f, 2.0f};
    std::vector<float> y1 = {3.0f, 4.0f};
    ax.line(x1, y1).label("Series A");

    std::vector<float> x2 = {5.0f, 6.0f, 7.0f};
    std::vector<float> y2 = {8.0f, 9.0f, 10.0f};
    ax.scatter(x2, y2).label("Series B");

    EXPECT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(ax.series()[0]->label(), "Series A");
    EXPECT_EQ(ax.series()[1]->label(), "Series B");

    // Verify independent data
    auto* ls = dynamic_cast<LineSeries*>(ax.series()[0].get());
    auto* ss = dynamic_cast<ScatterSeries*>(ax.series()[1].get());
    ASSERT_NE(ls, nullptr);
    ASSERT_NE(ss, nullptr);
    EXPECT_EQ(ls->point_count(), 2u);
    EXPECT_EQ(ss->point_count(), 3u);
}

// ─── What the table shows ───────────────────────────────────────────────────

// A sample reads as it was written in the file, and typing the text that is
// shown changes nothing.
TEST(DataEditorText, SamplesHaveNoRoundingNoise)
{
    using ui::format_sample;
    EXPECT_EQ(format_sample(0.3f, 0.0, true), "0.3");
    EXPECT_EQ(format_sample(0.0998f, 0.0, true), "0.0998");
    EXPECT_EQ(format_sample(0.3, 0.0, false), "0.3");
    EXPECT_EQ(format_sample(-1234567.0, 0.0, false), "-1234567");
    EXPECT_EQ(format_sample(0.0, 0.0, true), "0");
    EXPECT_EQ(format_sample(100.0f, 0.0, true), "100");
    EXPECT_EQ(format_sample(1.5e-7f, 0.0, true), "1.5e-07");
    EXPECT_EQ(format_sample(2e20, 0.0, false), "2e+20");
    // Time stored relative to an offset.
    EXPECT_EQ(format_sample(0.25f, 1.7e9, true), "1700000000.25");
    for (const float v : {0.1f, 3.4028235e38f, 1.17549435e-38f, 16777217.0f, 0.333333343f})
        EXPECT_EQ(std::strtof(format_sample(v, 0.0, true).c_str(), nullptr), v);
    for (const double v : {0.1 + 0.2, 1.0 / 3.0, 1e-5, 123456789.123456789})
        EXPECT_EQ(std::strtod(format_sample(v).c_str(), nullptr), v);
}

TEST(DataEditorText, TablesShareThePanel)
{
    using ui::data_table_height;
    EXPECT_FLOAT_EQ(data_table_height(800.0f, 30.0f, 1), 770.0f);
    EXPECT_FLOAT_EQ(data_table_height(800.0f, 30.0f, 2), 370.0f);
    EXPECT_FLOAT_EQ(data_table_height(800.0f, 30.0f, 10), 200.0f) << "the panel scrolls";
}

#ifdef SPECTRA_USE_IMGUI
// ─── Editing a cell with the mouse ──────────────────────────────────────────

class DataEditorEdit : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(600.0f, 500.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        (void)ui::theme();   // the first use sets ImGui's sizes
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        editor_.select_series(0);
    }
    void TearDown() override
    {
        ImGui::DestroyContext();
        ui::ThemeManager::set_current(nullptr);
    }

    // @p text, if given, gets the text of all of the last frame's rows.
    void frame(int n = 1, std::string* text = nullptr)
    {
        for (int i = 0; i < n; ++i)
        {
            ImGui::NewFrame();
            if (text && i + 1 == n)
                ImGui::LogToBuffer();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImVec2(600.0f, 500.0f));
            ImGui::Begin("Data Editor", nullptr, ImGuiWindowFlags_NoMove);
            editor_.draw(fig_);
            ImGui::End();
            if (text && i + 1 == n)
            {
                *text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            }
            ImGui::Render();
        }
    }
    bool shows(const char* text)
    {
        frame(1, &text_);
        return text_.find(text) != std::string::npos;
    }
    // The table drawn in the last frame.
    const ImGuiTable& table()
    {
        auto& tables = ImGui::GetCurrentContext()->Tables;
        int   last   = 0;
        for (int i = 0; i < tables.GetMapSize(); ++i)
            if (const ImGuiTable* t = tables.TryGetMapData(i);
                t && t->LastFrameActive == ImGui::GetFrameCount())
                last = i;
        return *tables.TryGetMapData(last);
    }
    bool in_view(int row)
    {
        const float y = cell(row, 1).y;
        const auto& r = table().InnerWindow->InnerRect;
        return y > r.Min.y + table().InnerWindow->DecoInnerSizeY1 && y < r.Max.y;
    }
    // The middle of the cell of @p column (0 is the index), beside its digits.
    ImVec2 cell(int row, int column)
    {
        frame(4);
        const ImGuiTable& t   = table();
        const auto&       c   = t.Columns[column];
        const float       top = t.InnerWindow->InnerRect.Min.y + t.InnerWindow->DecoInnerSizeY1
                          - t.InnerWindow->Scroll.y;
        return {(c.WorkMinX + c.WorkMaxX) * 0.5f,
                top
                    + (static_cast<float>(row) + 0.5f)
                          * (ImGui::GetFontSize() + 2.0f * t.RowCellPaddingY)};
    }
    void key(ImGuiKey k, bool shift = false)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Shift, shift);
        io.AddKeyEvent(k, true);
        frame();
        io.AddKeyEvent(k, false);
        io.AddKeyEvent(ImGuiMod_Shift, false);
        frame();
    }
    void type(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(2);
    }
    // Left end of the text in the last row's cell of @p column (0 is the index).
    ImVec2 last_row_cell(int column)
    {
        frame(4);   // the window and the table find their sizes
        auto& tables = ImGui::GetCurrentContext()->Tables;
        EXPECT_EQ(tables.GetMapSize(), 1);
        const ImGuiTable* t = tables.TryGetMapData(0);
        return {t->Columns[column].WorkMinX, (t->RowPosY1 + t->RowPosY2) * 0.5f};
    }
    void press(ImVec2 at)
    {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        frame();
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(3);
    }
    void release()
    {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame(3);
    }
    void click(ImVec2 at)
    {
        press(at);
        release();
    }
    // Longer than the time between the clicks of a double click.
    void wait() { frame(60); }
    void type_and_enter(const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(2);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
        frame(2);
    }

    ui::ThemeManager theme_;
    Figure           fig_;
    ui::DataEditor   editor_;
    std::string      text_;   // what shows() looked at last
};

// The second click of the double click landed in the field that the first one
// had opened, and selected one word of it: 0.0699 became 50699.
TEST_F(DataEditorEdit, ADoubleClickSelectsTheWholeValue)
{
    LineSeries&  line = fig_.subplot(1, 1, 1).line(std::vector<float>{1.0f, 2.0f},
                                                  std::vector<float>{0.5f, 0.0699f});
    const ImVec2 cell = last_row_cell(2);
    const ImVec2 at{cell.x + 4.0f, cell.y};
    click(at);
    click(at);
    type_and_enter("5");
    EXPECT_EQ(line.y_data()[1], 5.0f);

    // The same after a double click that moves a little, and with three clicks.
    wait();
    line.set_y(std::vector<float>{0.5f, 0.0699f});
    click(at);
    press(at);
    ImGui::GetIO().AddMousePosEvent(at.x + 3.0f, at.y);
    frame(2);
    release();
    type_and_enter("6");
    EXPECT_EQ(line.y_data()[1], 6.0f);

    wait();
    line.set_y(std::vector<float>{0.5f, 0.0699f});
    for (int i = 0; i < 4; ++i)
        click(at);
    type_and_enter("7");
    EXPECT_EQ(line.y_data()[1], 7.0f);
    EXPECT_EQ(line.y_data()[0], 0.5f);
}

TEST_F(DataEditorEdit, AnEditedCurveIsNoLongerComputed)
{
    LineSeries& line =
        fig_.subplot(1, 1, 1).line(std::vector<float>{1.0f, 2.0f}, std::vector<float>{3.0f, 4.0f});
    line.set_computed_from("formula=y&of=1");
    UndoManager undo;
    editor_.set_undo_manager(&undo);
    const ImVec2 cell = last_row_cell(2);
    const ImVec2 at{cell.x + 4.0f, cell.y};
    click(at);
    click(at);
    type_and_enter("5");
    EXPECT_EQ(line.y_data()[1], 5.0f);
    EXPECT_EQ(line.computed_from(), "");
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(line.y_data()[1], 4.0f);
    EXPECT_EQ(line.computed_from(), "formula=y&of=1");
    editor_.set_undo_manager(nullptr);
}

TEST_F(DataEditorEdit, ADoubleClickSelectsTheWholeValueOf3DData)
{
    const std::vector<float> v    = {0.5f, 0.0699f};
    LineSeries3D&            line = fig_.subplot3d(1, 1, 1).line3d(v, v, v);
    for (const int column : {1, 2, 3})
    {
        const ImVec2 cell = last_row_cell(column);
        const ImVec2 at{cell.x + 4.0f, cell.y};
        click(at);
        click(at);
        type_and_enter("5");
        wait();
    }
    EXPECT_EQ(line.x_data()[1], 5.0f);
    EXPECT_EQ(line.y_data()[1], 5.0f);
    EXPECT_EQ(line.z_data()[1], 5.0f);
}

TEST_F(DataEditorEdit, AClickSelectsTheWholeValue)
{
    LineSeries&  line = fig_.subplot(1, 1, 1).line(std::vector<float>{1.0f, 2.0f},
                                                  std::vector<float>{0.5f, 0.0699f});
    const ImVec2 cell = last_row_cell(2);
    click({cell.x + 4.0f, cell.y});
    wait();
    type_and_enter("5");
    EXPECT_EQ(line.y_data()[1], 5.0f);
}

// Clicks in a field that is already open are the text field's own.
TEST_F(DataEditorEdit, ALaterClickPlacesTheCursor)
{
    LineSeries&  line = fig_.subplot(1, 1, 1).line(std::vector<float>{1.0f, 2.0f},
                                                  std::vector<float>{0.5f, 0.0699f});
    const ImVec2 cell = last_row_cell(2);
    click({cell.x + 4.0f, cell.y});
    wait();
    click({cell.x + 1.0f, cell.y});   // in front of the 0
    type_and_enter("5");
    EXPECT_FLOAT_EQ(line.y_data()[1], 50.0699f);

    wait();
    line.set_y(std::vector<float>{0.5f, 0.0699f});
    click({cell.x + 4.0f, cell.y});
    wait();
    click({cell.x + 1.0f, cell.y});
    click({cell.x + 1.0f, cell.y});   // a double click selects a word, "0."
    type_and_enter("5");
    EXPECT_EQ(line.y_data()[1], 50699.0f);
}

// Only the digits took the click, and what was typed next went to the plot.
TEST_F(DataEditorEdit, AllOfACellOpensItsField)
{
    const std::vector<float> v    = {1.0f, 2.0f, 3.0f};
    LineSeries&              line = fig_.subplot(1, 1, 1).line(v, v);
    click(cell(1, 1));
    EXPECT_TRUE(ImGui::GetIO().WantTextInput);
    type_and_enter("-4");
    EXPECT_EQ(line.x_data()[1], -4.0f);
    EXPECT_EQ(line.y_data()[1], 2.0f);
}

TEST_F(DataEditorEdit, KeysGoFromCellToCell)
{
    const std::vector<float> v    = {1.0f, 2.0f, 3.0f};
    LineSeries&              line = fig_.subplot(1, 1, 1).line(v, v);
    click(cell(0, 1));
    type("10");
    key(ImGuiKey_Tab);   // to the Y of the row
    type("11");
    key(ImGuiKey_Tab);   // to the X of the next one
    type("20");
    key(ImGuiKey_Enter);   // below
    type("30");
    key(ImGuiKey_Tab, true);   // back to the Y above
    type("21");
    key(ImGuiKey_UpArrow);
    type("12");
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_DownArrow);
    type("31");
    key(ImGuiKey_Tab);   // the last cell
    frame();
    EXPECT_FALSE(ImGui::GetIO().WantTextInput);
    EXPECT_EQ(std::vector<float>(line.x_data().begin(), line.x_data().end()),
              (std::vector<float>{10.0f, 20.0f, 30.0f}));
    EXPECT_EQ(std::vector<float>(line.y_data().begin(), line.y_data().end()),
              (std::vector<float>{12.0f, 21.0f, 31.0f}));
}

TEST_F(DataEditorEdit, KeysGoThroughA3DTable)
{
    const std::vector<float> v    = {1.0f, 2.0f};
    LineSeries3D&            line = fig_.subplot3d(1, 1, 1).line3d(v, v, v);
    click(cell(0, 2));
    type("5");
    key(ImGuiKey_Tab);
    type("6,5");
    key(ImGuiKey_Tab);
    type("7");
    key(ImGuiKey_Enter);
    EXPECT_EQ(line.y_data()[0], 5.0f);
    EXPECT_EQ(line.z_data()[0], 6.5f);
    EXPECT_EQ(line.x_data()[1], 7.0f);
}

// The cell above is drawn first and took the field before it had stored "9".
TEST_F(DataEditorEdit, AClickInARowAboveKeepsWhatWasTyped)
{
    const std::vector<float> v    = {1.0f, 2.0f, 3.0f};
    LineSeries&              line = fig_.subplot(1, 1, 1).line(v, v);
    click(cell(2, 2));
    type("9");
    click(cell(0, 2));
    EXPECT_EQ(line.y_data()[2], 9.0f);
    type_and_enter("8");
    EXPECT_EQ(line.y_data()[0], 8.0f);
}

// 7,5 became 7, and 12abc became 12, without a word.
TEST_F(DataEditorEdit, ADecimalCommaIsAPointAndTextIsRefused)
{
    const std::vector<float> v    = {1.0f, 2.0f, 3.0f};
    LineSeries&              line = fig_.subplot(1, 1, 1).line(v, v);
    click(cell(1, 2));
    type_and_enter("7,5");
    EXPECT_EQ(line.y_data()[1], 7.5f);
    key(ImGuiKey_Escape);

    click(cell(1, 2));
    for (const auto& [text, why] : {std::pair{"12abc", "\"12abc\" is not a number"},
                                    std::pair{"1.234,5", "\"1.234,5\" is not a number"},
                                    std::pair{"0x10", "\"0x10\" is not a number"},
                                    std::pair{"inf", "\"inf\" is not a number"},
                                    std::pair{"1e39", "1e39 is too large"},
                                    std::pair{"1e400", "1e400 is too large"}})
    {
        type_and_enter(text);
        EXPECT_TRUE(shows(why)) << text_;
        EXPECT_EQ(line.y_data()[1], 7.5f) << text;
        EXPECT_TRUE(ImGui::GetIO().WantTextInput) << "the field stays open";
    }
    // Another cell is not opened over it, until the text was seen refused.
    type("abc");
    click(cell(0, 2));
    EXPECT_TRUE(shows("\"abc\" is not a number")) << text_;
    click(cell(0, 2));
    EXPECT_FALSE(shows("is not a number")) << text_;
    type_and_enter("4");
    EXPECT_EQ(line.y_data()[0], 4.0f);
    EXPECT_EQ(line.y_data()[1], 7.5f);
}

TEST_F(DataEditorEdit, AnEmptyCellIsAGap)
{
    const std::vector<float> v    = {1.0f, 2.0f, 3.0f};
    LineSeries&              line = fig_.subplot(1, 1, 1).line(v, v);
    UndoManager              undo;
    OpsUndo::install(undo,
                     {[] { return std::vector<FigureId>{1}; }, [&](FigureId) { return &fig_; }});
    editor_.set_undo_manager(&undo);
    int undone = 0;
    editor_.set_on_history(
        [&](bool redo)
        {
            ++undone;
            redo ? undo.redo() : undo.undo();
        });
    click(cell(1, 2));
    key(ImGuiKey_Delete);
    key(ImGuiKey_Enter);
    EXPECT_TRUE(std::isnan(line.y_data()[1]));
    EXPECT_EQ(undo.undo_count(), 1u);

    // The field is on the next row now, but Ctrl+Z is still for the value.
    // On macOS that is Cmd+Z: ImGui swaps the two keys there.
    const ImGuiKey ctrl = ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    ImGui::GetIO().AddKeyEvent(ctrl, true);
    key(ImGuiKey_Z);
    ImGui::GetIO().AddKeyEvent(ctrl, false);
    frame(2);
    EXPECT_EQ(undone, 1);
    EXPECT_EQ(line.y_data()[1], 2.0f);
    EXPECT_FALSE(ImGui::GetIO().WantTextInput);
    EXPECT_TRUE(undo.redo());
    EXPECT_TRUE(std::isnan(line.y_data()[1]));

    click(cell(0, 2));
    type_and_enter("nan");
    EXPECT_TRUE(std::isnan(line.y_data()[0]));
    key(ImGuiKey_Escape);

    // X has no gaps.
    click(cell(0, 1));
    key(ImGuiKey_Delete);
    key(ImGuiKey_Enter);
    EXPECT_EQ(line.x_data()[0], 1.0f);
    EXPECT_TRUE(shows("can be left empty")) << text_;
}

TEST_F(DataEditorEdit, SeriesOnTheRightAxisAreListed)
{
    const std::vector<float> v  = {1.0f, 2.0f};
    Axes&                    ax = fig_.subplot(1, 1, 1);
    ax.line(v, v).label("big");
    LineSeries& small = ax.twinx().line(v, v);
    small.label("small");
    editor_.select_series(-1);
    frame(20);
    EXPECT_TRUE(shows("All Series (2)")) << text_;
    editor_.select_series(1);
    click(cell(0, 2));
    type_and_enter("6");
    EXPECT_EQ(small.y_data()[0], 6.0f);
}

// A data tip selected in the plot brings the table to its subplot and row.
TEST_F(DataEditorEdit, TheTableFollowsTheSelectedPoint)
{
    std::vector<float> v(500);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = static_cast<float>(i);
    fig_.subplot(2, 1, 1).line(v, v).label("first");
    Axes& second = fig_.subplot(2, 1, 2);
    second.ylabel("Speed");
    second.line(v, v).label("a");
    LineSeries& b = second.line(v, v);
    b.label("b");
    editor_.select_series(-1);
    frame(4);
    EXPECT_TRUE(shows("Axes 1: first")) << text_;

    editor_.set_highlighted_point(&b, 160, true);
    frame(4);
    EXPECT_EQ(editor_.selected_axes(), 1);
    EXPECT_EQ(editor_.selected_series(), 1);
    EXPECT_TRUE(shows("Axes 2: Speed")) << text_;
    EXPECT_TRUE(in_view(160));

    // Once: it can be scrolled away from there, and a hovered point is only marked.
    ImGui::SetScrollY(table().InnerWindow, 0.0f);
    editor_.set_highlighted_point(&b, 160, true);
    EXPECT_TRUE(in_view(0));
    editor_.set_highlighted_point(&b, 300);
    EXPECT_FALSE(in_view(300));
}

TEST_F(DataEditorEdit, NamesAreShownAsWritten)
{
    const std::vector<float> v(1500, 1.0f);
    Axes&                    ax = fig_.subplot(1, 1, 1);
    ax.xlabel("time_s");
    ax.line(v, v).label("temp_c");
    editor_.select_series(-1);
    frame(20);   // the section opens
    EXPECT_TRUE(shows("temp_c   1,500 points")) << text_;
    EXPECT_TRUE(shows("time_s")) << text_;
    EXPECT_FALSE(shows("TEMP_C")) << text_;
    ax.xlabel("");
    ax.series_mut()[0]->set_data_binding("csv://sensors.csv?x=clock#temp_c");
    EXPECT_TRUE(shows("clock")) << text_;
}

TEST_F(DataEditorEdit, BarsHaveATableOfTheirValues)
{
    const std::vector<float> x = {1.0f, 2.0f};
    const std::vector<float> y = {10.0f, 20.5f};
    fig_.subplot(1, 1, 1).bar(x, y).label("ramp");
    editor_.select_series(-1);
    frame(20);
    EXPECT_TRUE(shows("ramp (Bar)   2 bars")) << text_;
    EXPECT_TRUE(shows("20.5")) << text_;
    click(cell(0, 2));
    EXPECT_FALSE(ImGui::GetIO().WantTextInput) << "only shown";

    Figure other;
    other.subplot(1, 1, 1).histogram(y).label("spread");
    fig_ = std::move(other);
    frame(20);
    EXPECT_TRUE(shows("spread (Histogram)   2 values")) << text_;
    EXPECT_TRUE(shows("cannot be shown as a table")) << text_;
}
#endif

TEST(FloatingPanel, StaysOnTheScreen)
{
    const auto at = [](ImVec2 p, ImVec2 size)
    {
        const ImVec2 q = ui::shell::keep_on_screen(p, size, ImVec2(900, 600));
        return std::pair(q.x, q.y);
    };
    EXPECT_EQ(at({100, 50}, {600, 500}), std::pair(100.0f, 50.0f));
    EXPECT_EQ(at({100, 150}, {600, 500}), std::pair(100.0f, 100.0f));
    EXPECT_EQ(at({-20, 150}, {600, 800}), std::pair(0.0f, 0.0f));
}

TEST(FloatingPanel, AToolWindowOpensAtTheRightClearOfTheLegend)
{
    const Rect area{84.0f, 86.0f, 1344.0f, 732.0f};
    const auto at = [&](ImVec2 size, std::vector<Rect> taken)
    {
        const ImVec2 p = ui::shell::tool_window_pos(area, size, taken);
        return std::pair(p.x, p.y);
    };
    const Rect legend{1182.0f, 126.0f, 214.0f, 126.0f};
    const Rect cursors{868.0f, 576.0f, 560.0f, 242.0f};
    EXPECT_EQ(at({560, 400}, {}), std::pair(868.0f, 86.0f));
    EXPECT_EQ(at({560, 400}, {cursors}), std::pair(868.0f, 86.0f));
    // Beside what is in the way, whatever the order.
    EXPECT_EQ(at({560, 400}, {legend, cursors}), std::pair(610.0f, 86.0f));
    const Rect middle{700.0f, 100.0f, 100.0f, 50.0f};
    EXPECT_EQ(at({560, 400}, {middle, legend}), std::pair(128.0f, 86.0f));
    EXPECT_EQ(at({560, 600}, {cursors}), std::pair(296.0f, 86.0f));
    // The legend of a lower plot of which the window takes only the edge is not in the way.
    const Rect lower{868.0f, 480.0f, 200.0f, 38.0f};
    EXPECT_EQ(at({560, 400}, {lower}), std::pair(868.0f, 86.0f));
    // No room beside it: the corner.  Wider than the area: its left edge.
    EXPECT_EQ(at({1200, 400}, {legend}), std::pair(228.0f, 86.0f));
    EXPECT_EQ(at({1500, 400}, {}), std::pair(84.0f, 86.0f));
}
