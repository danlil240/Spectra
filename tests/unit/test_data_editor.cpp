#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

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

    void frame(int n = 1)
    {
        for (int i = 0; i < n; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImVec2(600.0f, 500.0f));
            ImGui::Begin("Data Editor", nullptr, ImGuiWindowFlags_NoMove);
            editor_.draw(fig_);
            ImGui::End();
            ImGui::Render();
        }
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
