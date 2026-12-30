#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <spectra/axes3d.hpp>
#include <string>

#include "ui/imgui/field_layout.hpp"
// SelectionContext is header-only, no ImGui dependency
#include "ui/input/axes_selection.hpp"
#include "ui/input/selection_context.hpp"
#include "ui/overlay/plot_overlay_dialog.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_IMGUI_INSPECTOR 1
    #include <imgui.h>
    #include <imgui_internal.h>

    #include <algorithm>
    #include <array>
    #include <cmath>
    #include <functional>
    #include <utility>
    #include <vector>

    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/data_editor.hpp"
    #include "ui/overlay/inspector.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

using namespace spectra;
using namespace spectra::ui;

// ─── Figure summary counts ───────────────────────────────────────────────────

TEST(FigureCounts, Include3DAxesAndTheirSeries)
{
    Figure             fig;
    std::vector<float> v = {0.0f, 1.0f};
    fig.subplot(1, 2, 1).line(v, v);
    auto& ax3 = fig.subplot3d(1, 2, 2);
    ax3.scatter3d(v, v, v);
    ax3.line3d(v, v, v);
    const FigureCounts c = figure_counts(fig);
    EXPECT_EQ(c.axes, 2);
    EXPECT_EQ(c.series, 3);

    Figure only3d;
    only3d.subplot3d(1, 1, 1).scatter3d(v, v, v);
    EXPECT_EQ(figure_counts(only3d).axes, 1);
    EXPECT_EQ(figure_counts(only3d).series, 1);
}

// A ULog field brings one band per flight mode and one line per event: those
// are reference lines, not series of the figure (QA S1-17).
TEST(FigureCounts, ReferenceLinesAreCountedApartFromSeries)
{
    Figure             fig;
    std::vector<float> v  = {0.0f, 1.0f};
    auto&              ax = fig.subplot(1, 1, 1);
    ax.line(v, v);
    ax.vline(0.5, "--");
    ax.hline(0.25);
    const FigureCounts c = figure_counts(fig);
    EXPECT_EQ(c.axes, 1);
    EXPECT_EQ(c.series, 1);
    EXPECT_EQ(c.reference_lines, 2);
}

// ─── SelectionContext Tests ─────────────────────────────────────────────────

TEST(SelectionContext, DefaultIsNone)
{
    SelectionContext ctx;
    EXPECT_EQ(ctx.type, SelectionType::None);
    EXPECT_EQ(ctx.figure, nullptr);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.series, nullptr);
    EXPECT_EQ(ctx.axes_index, -1);
    EXPECT_EQ(ctx.series_index, -1);
}

TEST(SelectionContext, SelectFigure)
{
    Figure           fig;
    SelectionContext ctx;
    ctx.select_figure(&fig);

    EXPECT_EQ(ctx.type, SelectionType::Figure);
    EXPECT_EQ(ctx.figure, &fig);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.series, nullptr);
}

TEST(SelectionContext, SelectAxes)
{
    Figure           fig;
    auto&            ax = fig.subplot(1, 1, 1);
    SelectionContext ctx;
    ctx.select_axes(&fig, &ax, 0);

    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.figure, &fig);
    EXPECT_EQ(ctx.axes, &ax);
    EXPECT_EQ(ctx.axes_index, 0);
    EXPECT_EQ(ctx.series, nullptr);
}

TEST(SelectionContext, SelectSeries)
{
    Figure fig;
    auto&  ax  = fig.subplot(1, 1, 1);
    float  x[] = {1, 2, 3};
    float  y[] = {4, 5, 6};
    auto&  s   = ax.line(x, y).label("test");

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);

    EXPECT_EQ(ctx.type, SelectionType::Series);
    EXPECT_EQ(ctx.figure, &fig);
    EXPECT_EQ(ctx.axes, &ax);
    EXPECT_EQ(ctx.series, &s);
    EXPECT_EQ(ctx.axes_index, 0);
    EXPECT_EQ(ctx.series_index, 0);
}

TEST(SelectionContext, ClearResetsAll)
{
    Figure fig;
    auto&  ax  = fig.subplot(1, 1, 1);
    float  x[] = {1, 2, 3};
    float  y[] = {4, 5, 6};
    auto&  s   = ax.line(x, y);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    EXPECT_EQ(ctx.type, SelectionType::Series);

    ctx.clear();
    EXPECT_EQ(ctx.type, SelectionType::None);
    EXPECT_EQ(ctx.figure, nullptr);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.series, nullptr);
    EXPECT_EQ(ctx.axes_index, -1);
    EXPECT_EQ(ctx.series_index, -1);
}

TEST(SelectionContext, SelectFigureClearsPrevious)
{
    Figure fig;
    auto&  ax  = fig.subplot(1, 1, 1);
    float  x[] = {1, 2, 3};
    float  y[] = {4, 5, 6};
    auto&  s   = ax.line(x, y);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    EXPECT_EQ(ctx.type, SelectionType::Series);
    EXPECT_NE(ctx.series, nullptr);

    // Selecting figure should clear series/axes
    ctx.select_figure(&fig);
    EXPECT_EQ(ctx.type, SelectionType::Figure);
    EXPECT_EQ(ctx.series, nullptr);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.axes_index, -1);
}

TEST(SelectionContext, MultipleAxesSelection)
{
    Figure fig;
    auto&  ax0 = fig.subplot(2, 1, 1);
    auto&  ax1 = fig.subplot(2, 1, 2);

    SelectionContext ctx;
    ctx.select_axes(&fig, &ax0, 0);
    EXPECT_EQ(ctx.axes, &ax0);
    EXPECT_EQ(ctx.axes_index, 0);

    ctx.select_axes(&fig, &ax1, 1);
    EXPECT_EQ(ctx.axes, &ax1);
    EXPECT_EQ(ctx.axes_index, 1);
}

// ─── Axes Selection Preservation Tests ───────────────────────────────────────

TEST(SelectionContext, PreserveAxesIndexWhenSwitchingFigures)
{
    // Create two figures with different numbers of axes
    Figure fig1;
    Figure fig2;

    auto& fig1_ax0 = fig1.subplot(2, 1, 1);   // index 0
    auto& fig1_ax1 = fig1.subplot(2, 1, 2);   // index 1

    auto& fig2_ax0 = fig2.subplot(1, 1, 1);   // index 0 (only axes)

    SelectionContext ctx;

    // Select axes index 1 in fig1
    ctx.select_axes(&fig1, &fig1_ax1, 1);
    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.figure, &fig1);
    EXPECT_EQ(ctx.axes, &fig1_ax1);
    EXPECT_EQ(ctx.axes_index, 1);

    // Simulate switching to fig2 with same axes index (invalid, should fallback to 0)
    // This mimics the logic in ImGuiIntegration::build_ui
    if (ctx.type == SelectionType::Axes && ctx.figure != &fig2)
    {
        int target_idx = ctx.axes_index;
        if (target_idx >= 0 && target_idx < static_cast<int>(fig2.axes().size()))
        {
            ctx.select_axes(&fig2, fig2.axes_mut()[target_idx].get(), target_idx);
        }
        else
        {
            // Index out of range, fall back to first axes
            ctx.select_axes(&fig2, fig2.axes_mut()[0].get(), 0);
        }
    }

    // Should have switched to fig2's axes at index 0 (fallback)
    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.figure, &fig2);
    EXPECT_EQ(ctx.axes, &fig2_ax0);
    EXPECT_EQ(ctx.axes_index, 0);

    // Now try switching back to fig1 with valid index 0
    if (ctx.type == SelectionType::Axes && ctx.figure != &fig1)
    {
        int target_idx = 0;   // Explicitly test index 0
        if (target_idx >= 0 && target_idx < static_cast<int>(fig1.axes().size()))
        {
            ctx.select_axes(&fig1, fig1.axes_mut()[target_idx].get(), target_idx);
        }
        else
        {
            // Fallback (shouldn't happen in this case)
            ctx.select_axes(&fig1, fig1.axes_mut()[0].get(), 0);
        }
    }

    // Should have switched to fig1's axes at index 0
    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.figure, &fig1);
    EXPECT_EQ(ctx.axes, &fig1_ax0);
    EXPECT_EQ(ctx.axes_index, 0);
}

TEST(SelectionContext, HandleEmptyFigureWhenSwitching)
{
    Figure fig_with_axes;
    Figure empty_fig;

    auto& ax = fig_with_axes.subplot(1, 1, 1);

    SelectionContext ctx;
    ctx.select_axes(&fig_with_axes, &ax, 0);

    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.figure, &fig_with_axes);

    // Simulate switching to empty figure (should clear selection)
    if (ctx.figure != &empty_fig && empty_fig.axes().empty())
    {
        ctx.clear();
    }

    // Selection should be cleared
    EXPECT_EQ(ctx.type, SelectionType::None);
    EXPECT_EQ(ctx.figure, nullptr);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.axes_index, -1);
}

// ─── SelectionType enum coverage ────────────────────────────────────────────

TEST(SelectionType, AllValuesDistinct)
{
    EXPECT_NE(SelectionType::None, SelectionType::Figure);
    EXPECT_NE(SelectionType::Figure, SelectionType::Axes);
    EXPECT_NE(SelectionType::Axes, SelectionType::Series);
    EXPECT_NE(SelectionType::None, SelectionType::Series);
}

// ─── Axes section selection: 2D and 3D axes (issue #105) ───────────────────

TEST(AxesSelection, SlotsListBoth2DAnd3DAxesInSlotOrder)
{
    Figure fig;
    auto&  a2    = fig.subplot(1, 2, 1);
    auto&  a3    = fig.subplot3d(1, 2, 2);
    auto   slots = figure_axes_slots(fig);
    ASSERT_EQ(slots.size(), 2u);
    EXPECT_EQ(slots[0].axes2d, &a2);
    EXPECT_EQ(slots[0].axes3d, nullptr);
    EXPECT_EQ(slots[0].index, 0);
    EXPECT_EQ(slots[1].axes3d, &a3);
    EXPECT_EQ(slots[1].axes2d, nullptr);
    EXPECT_EQ(slots[1].base, static_cast<AxesBase*>(&a3));
    EXPECT_EQ(slots[1].index, 1);
}

TEST(AxesSelection, Only3DFigureSelectsThe3DAxes)
{
    // Before #105 the Axes section cleared the selection when a figure had
    // no 2D axes, so a 3D-only figure showed an empty inspector.
    Figure           fig;
    auto&            a3 = fig.subplot3d(1, 1, 1);
    SelectionContext ctx;
    sync_axes_section_selection(ctx, fig);
    EXPECT_EQ(ctx.type, SelectionType::Axes);
    EXPECT_EQ(ctx.axes, nullptr);
    EXPECT_EQ(ctx.axes_base, static_cast<AxesBase*>(&a3));
    EXPECT_EQ(ctx.axes_index, 0);
}

TEST(AxesSelection, Keeps3DSelectionAndSlotAcrossFigures)
{
    Figure f1;
    f1.subplot(1, 2, 1);
    auto&  f1_3d = f1.subplot3d(1, 2, 2);
    Figure f2;
    f2.subplot(1, 2, 1);
    auto& f2_3d = f2.subplot3d(1, 2, 2);

    SelectionContext ctx;
    select_axes_slot(ctx, f1, figure_axes_slots(f1)[1]);
    sync_axes_section_selection(ctx, f1);
    EXPECT_EQ(ctx.axes_base, static_cast<AxesBase*>(&f1_3d));

    sync_axes_section_selection(ctx, f2);   // switched tab: same slot
    EXPECT_EQ(ctx.figure, &f2);
    EXPECT_EQ(ctx.axes_base, static_cast<AxesBase*>(&f2_3d));
    EXPECT_EQ(ctx.axes_index, 1);
}

TEST(AxesSelection, EmptyFigureClears)
{
    Figure           fig;
    SelectionContext ctx;
    ctx.type = SelectionType::Axes;
    sync_axes_section_selection(ctx, fig);
    EXPECT_EQ(ctx.type, SelectionType::None);
}

// ─── Compact inspector rows (narrow panels) ─────────────────────────────────

TEST(InspectorRowLayout, FieldRowsStackWhenTheValueColumnIsTooNarrow)
{
    using namespace spectra::ui::widgets;
    namespace tk = spectra::ui::tokens;
    // Default 320 px inspector: side by side, value after the label column.
    RowLayout r = field_row_layout(288.0f, 40.0f);
    EXPECT_FALSE(r.stacked);
    EXPECT_FLOAT_EQ(r.value_x, tk::INSPECTOR_LABEL_WIDTH);
    // At the 240 px minimum (~208 px content) rows still fit side by side.
    EXPECT_FALSE(field_row_layout(208.0f, 40.0f).stacked);
    // Squeezed below 240 px (down to the 160 px fitted minimum): stacked.
    EXPECT_TRUE(field_row_layout(170.0f, 40.0f).stacked);
    EXPECT_TRUE(field_row_layout(128.0f, 40.0f).stacked);
    // A long label pushes the value column right; too far and it stacks.
    EXPECT_FALSE(field_row_layout(288.0f, 150.0f).stacked);
    EXPECT_FLOAT_EQ(field_row_layout(288.0f, 150.0f).value_x, 150.0f);
    EXPECT_TRUE(field_row_layout(208.0f, 150.0f).stacked);
}

TEST(InspectorRowLayout, TextAndToggleRowsNeverOverlapTheirLabel)
{
    using namespace spectra::ui::widgets;
    RowLayout r = text_row_layout(288.0f, 50.0f, 60.0f, 0.45f);
    EXPECT_FALSE(r.stacked);
    EXPECT_FLOAT_EQ(r.value_x, 288.0f * 0.45f);
    // A label longer than 45 % moves the value after it rather than under it.
    r = text_row_layout(288.0f, 180.0f, 60.0f, 0.45f);
    EXPECT_FALSE(r.stacked);
    EXPECT_FLOAT_EQ(r.value_x, 180.0f);
    // Narrow row: the value would run past the edge, so it goes below.
    EXPECT_TRUE(text_row_layout(140.0f, 90.0f, 70.0f, 0.45f).stacked);

    EXPECT_FALSE(toggle_row_layout(288.0f, 100.0f, 36.0f).stacked);
    EXPECT_FLOAT_EQ(toggle_row_layout(288.0f, 100.0f, 36.0f).value_x, 252.0f);
    EXPECT_TRUE(toggle_row_layout(140.0f, 120.0f, 36.0f).stacked);
}

#ifdef SPECTRA_TEST_IMGUI_INSPECTOR

class InspectorImGui : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ctx_           = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400.0f, 2000.0f);
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
        tm_.ensure_initialized();
        ThemeManager::set_current(&tm_);
    }

    void TearDown() override
    {
        ThemeManager::set_current(nullptr);
        ImGui::DestroyContext(ctx_);
    }

    // Draw the inspector for a few frames (sections animate open) and return
    // the text it emitted on the last one.
    std::string draw(Inspector& insp, Figure& fig, int frames = 40)
    {
        std::string text;
        for (int i = 0; i < frames; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 2000));
            ImGui::Begin("inspector_test");
            const bool last = (i == frames - 1);
            if (last)
                ImGui::LogToBuffer();
            insp.draw(fig);
            if (last)
            {
                text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            }
            ImGui::End();
            ImGui::Render();
        }
        return text;
    }

    ImGuiContext* ctx_ = nullptr;
    ThemeManager  tm_;
};

TEST_F(InspectorImGui, Shows3DAxesPage)
{
    Figure fig;
    fig.subplot(1, 2, 1);
    auto& a3 = fig.subplot3d(1, 2, 2);
    a3.title("Helix");

    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[1]);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);

    EXPECT_NE(out.find("Axes 2 (3D)"), std::string::npos) << out;
    EXPECT_NE(out.find("Enable Lighting"), std::string::npos) << out;
    EXPECT_NE(out.find("Box"), std::string::npos) << out;
    EXPECT_NE(out.find("Back panes"), std::string::npos) << out;
    EXPECT_NE(out.find("XY Plane"), std::string::npos) << out;
    EXPECT_NE(out.find("Reset Camera"), std::string::npos) << out;
    EXPECT_NE(out.find("Projection"), std::string::npos) << out;
    // The selection survives the draw (3D page does not drop it).
    EXPECT_EQ(insp.context().axes_base, static_cast<AxesBase*>(&a3));
}

TEST_F(InspectorImGui, 2DAxesPageHasNo3DControls)
{
    Figure fig;
    auto&  a2 = fig.subplot(1, 1, 1);

    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);

    EXPECT_NE(out.find("Axes 1"), std::string::npos) << out;
    EXPECT_EQ(out.find("(3D)"), std::string::npos) << out;
    EXPECT_EQ(out.find("Enable Lighting"), std::string::npos) << out;
    EXPECT_EQ(insp.context().axes, &a2);
}

// QA S2-29: the series' Label is the first row of its properties, above
// Color, so renaming needs no scrolling.
TEST_F(InspectorImGui, SeriesLabelIsTheFirstAppearanceRow)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s  = ax.line(x, x).label("temp_c");

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);

    const size_t appearance = out.find("APPEARANCE");
    const size_t label      = out.find("Label", appearance);
    const size_t color      = out.find("Color", appearance);
    ASSERT_NE(appearance, std::string::npos) << out;
    ASSERT_NE(label, std::string::npos) << out;
    ASSERT_NE(color, std::string::npos) << out;
    EXPECT_LT(label, color) << out;
}

// The series' name at the top of its page can be typed over.
TEST_F(InspectorImGui, SeriesIsRenamedInItsHeader)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s  = ax.line(x, x).label("temp_c");
    SelectionContext   ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector   insp;
    UndoManager undo;
    insp.set_undo_manager(&undo);
    insp.set_context(ctx);
    draw(insp, fig);

    // The text boxes of the page from the top: the name, then the Label row.
    ImGuiIO&           io = ImGui::GetIO();
    std::vector<float> boxes;
    bool               inside = false;
    for (float y = 10.0f; y < 1000.0f; y += 4.0f)
    {
        io.AddMousePosEvent(300.0f, y);
        draw(insp, fig, 1);
        const bool text = ImGui::GetMouseCursor() == ImGuiMouseCursor_TextInput;
        if (text && !inside)
            boxes.push_back(y);
        inside = text;
    }
    ASSERT_EQ(boxes.size(), 2u);
    io.AddMousePosEvent(300.0f, boxes[0] + 4.0f);
    draw(insp, fig, 1);
    io.AddMouseButtonEvent(0, true);
    draw(insp, fig, 1);
    io.AddMouseButtonEvent(0, false);
    draw(insp, fig, 2);
    ASSERT_TRUE(io.WantTextInput);
    const ImGuiKey ctrl = io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(ctrl, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    draw(insp, fig, 1);
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ctrl, false);
    draw(insp, fig, 1);
    io.AddInputCharactersUTF8("speed");
    draw(insp, fig, 2);
    io.AddKeyEvent(ImGuiKey_Enter, true);
    draw(insp, fig, 1);
    io.AddKeyEvent(ImGuiKey_Enter, false);
    draw(insp, fig, 2);
    EXPECT_EQ(s.label(), "speed");
    ASSERT_EQ(undo.undo_count(), 1u);
    undo.undo();
    EXPECT_EQ(s.label(), "temp_c");
}

// QA S4-32: the series list's trash icon deletes with a toast that offers
// Undo, a second click without moving the pointer does not delete the row
// that moved up under it, and undo puts the series back in its place.
TEST_F(InspectorImGui, SeriesListDeleteShowsUndoToastAndKeepsOrder)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    ax.line(x, x).label("alpha");
    ax.line(x, x).label("beta");
    ax.line(x, x).label("gamma");

    SeriesClipboard  clipboard;
    UndoManager      undo;
    ToastQueue       toasts;
    SelectionContext ctx;
    ctx.select_series_browser(&fig);
    Inspector insp;
    insp.set_context(ctx);
    insp.set_series_clipboard(&clipboard);
    insp.set_undo_manager(&undo);
    insp.set_toast_queue(&toasts);

    ImGuiIO& io    = ImGui::GetIO();
    auto     frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        ImGui::End();
        ImGui::Render();
    };
    // Centres of the red trash glyphs, top to bottom (pointer away from them).
    auto trash_centres = [&]()
    {
        io.AddMousePosEvent(-100.0f, -100.0f);
        frame();
        const ImVec4 red  = ImVec4(theme().error.r, theme().error.g, theme().error.b, 0.75f);
        const ImU32  want = ImGui::ColorConvertFloat4ToU32(red);
        std::vector<std::pair<float, float>> centres;   // (y, x)
        std::vector<std::array<float, 4>>    boxes;
        ImGuiWindow*                         win = ImGui::FindWindowByName("inspector_test");
        for (const ImDrawVert& v : win->DrawList->VtxBuffer)
        {
            if (v.col != want)
                continue;
            bool merged = false;
            for (auto& b : boxes)
            {
                if (std::fabs(v.pos.y - b[1]) < 12.0f || std::fabs(v.pos.y - b[3]) < 12.0f)
                {
                    b      = {std::min(b[0], v.pos.x),
                              std::min(b[1], v.pos.y),
                              std::max(b[2], v.pos.x),
                              std::max(b[3], v.pos.y)};
                    merged = true;
                    break;
                }
            }
            if (!merged)
                boxes.push_back({v.pos.x, v.pos.y, v.pos.x, v.pos.y});
        }
        for (const auto& b : boxes)
            centres.emplace_back((b[1] + b[3]) * 0.5f, (b[0] + b[2]) * 0.5f);
        std::sort(centres.begin(), centres.end());
        return centres;
    };
    auto click = [&](float px, float py)
    {
        io.AddMousePosEvent(px, py);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    };

    for (int i = 0; i < 30; ++i)
        frame();   // sections animate open
    auto rows = trash_centres();
    ASSERT_EQ(rows.size(), 3u);

    // Delete beta.
    click(rows[1].second, rows[1].first);
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(ax.series()[0]->label(), "alpha");
    EXPECT_EQ(ax.series()[1]->label(), "gamma");
    ASSERT_EQ(toasts.size(), 1u);
    EXPECT_NE(toasts.toasts().front().title.find("beta"), std::string::npos);
    EXPECT_EQ(toasts.toasts().front().action_label, "Undo");

    // gamma's trash is now under the pointer: a second click there does nothing.
    click(rows[1].second, rows[1].first);
    EXPECT_EQ(ax.series().size(), 2u);

    // The toast's Undo puts beta back between alpha and gamma.
    ASSERT_TRUE(toasts.toasts().front().action);
    toasts.toasts().front().action();
    ASSERT_EQ(ax.series().size(), 3u);
    EXPECT_EQ(ax.series()[0]->label(), "alpha");
    EXPECT_EQ(ax.series()[1]->label(), "beta");
    EXPECT_EQ(ax.series()[2]->label(), "gamma");
}

// P8C: removing a reference line with its trash icon is one undo step
// (edit_structure with the samples kept before the removal), and undo puts
// the line back.
TEST_F(InspectorImGui, ReferenceLineDeleteIsOneUndoStep)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.hline(1.0);

    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    UndoManager undo;
    Inspector   insp;
    insp.set_context(ctx);
    insp.set_undo_manager(&undo);

    ImGuiIO& io    = ImGui::GetIO();
    auto     frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        ImGui::End();
        ImGui::Render();
    };
    // Centres of the red trash glyphs, as in SeriesListDelete (pointer away).
    auto trash_centres = [&]()
    {
        io.AddMousePosEvent(-100.0f, -100.0f);
        frame();
        const ImVec4 red  = ImVec4(theme().error.r, theme().error.g, theme().error.b, 0.75f);
        const ImU32  want = ImGui::ColorConvertFloat4ToU32(red);
        std::vector<std::pair<float, float>> centres;   // (y, x)
        std::vector<std::array<float, 4>>    boxes;
        // The reference rows sit in the section's child window: scan every
        // window's draw list (vertex positions are screen coordinates).
        ImGuiContext* g = ImGui::GetCurrentContext();
        for (ImGuiWindow* win : g->Windows)
        {
            for (const ImDrawVert& v : win->DrawList->VtxBuffer)
            {
                if (v.col != want)
                    continue;
                bool merged = false;
                for (auto& b : boxes)
                {
                    if (std::fabs(v.pos.y - b[1]) < 12.0f || std::fabs(v.pos.y - b[3]) < 12.0f)
                    {
                        b      = {std::min(b[0], v.pos.x),
                                  std::min(b[1], v.pos.y),
                                  std::max(b[2], v.pos.x),
                                  std::max(b[3], v.pos.y)};
                        merged = true;
                        break;
                    }
                }
                if (!merged)
                    boxes.push_back({v.pos.x, v.pos.y, v.pos.x, v.pos.y});
            }
        }
        for (const auto& b : boxes)
            centres.emplace_back((b[1] + b[3]) * 0.5f, (b[0] + b[2]) * 0.5f);
        std::sort(centres.begin(), centres.end());
        return centres;
    };
    auto click = [&](float px, float py)
    {
        io.AddMousePosEvent(px, py);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    };

    for (int i = 0; i < 30; ++i)
        frame();   // sections animate open
    auto rows = trash_centres();
    ASSERT_EQ(rows.size(), 1u);

    click(rows[0].second, rows[0].first);
    ASSERT_EQ(ax.series().size(), 0u);
    // One undo step, recorded at the click (no gesture involved).
    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(ax.series().size(), 1u);
}

// P8: an edit dragged in the inspector is recorded as one undo step even when
// the inspector is hidden mid-drag: the app calls end_frame() every frame
// after the panels, and once the widget is gone commit_pending_edits()
// records it.  The control phase shows the pre-fix behaviour: without
// end_frame() on the hidden frames the drag is never recorded.
TEST_F(InspectorImGui, EditIsRecordedWhenTheInspectorIsHiddenMidDrag)
{
    Figure             fig;
    auto&              ax   = fig.subplot(1, 1, 1);
    std::vector<float> x    = {0.0f, 1.0f, 2.0f};
    auto&              line = ax.line(x, x);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &line, 0);
    UndoManager undo;
    Inspector   insp;
    insp.set_context(ctx);
    insp.set_undo_manager(&undo);

    ImGuiIO& io = ImGui::GetIO();
    // A drawn frame is like the app's: draw the inspector, then end_frame()
    // after it (draw() ran, so end_frame() records nothing).
    auto drawn_frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        insp.end_frame(fig);
        ImGui::End();
        ImGui::Render();
    };
    // A hidden frame: the inspector does not draw; end_frame() is the only
    // place an open edit can be recorded.
    auto hidden_frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::Begin("other_panel");
        ImGui::End();
        insp.end_frame(fig);
        ImGui::Render();
    };
    for (int i = 0; i < 30; ++i)
    {
        io.AddMousePosEvent(-100.0f, -100.0f);   // pointer away from the panel
        drawn_frame();
    }
    // Find the Line Width slider among the three accent fill bars (drawn up
    // to the value): Opacity's fill reaches the track's end (value 1.0), the
    // others are short.  Vertex positions are screen coordinates (scan every
    // window, as the trash-icon scans do); rows sit in source order:
    // Marker Size, Opacity, Line Width.
    const ImU32 want = ImGui::ColorConvertFloat4ToU32(
        ImVec4(theme().accent.r, theme().accent.g, theme().accent.b, 0.6f));
    std::vector<std::array<float, 4>> boxes;   // (x0, y0, x1, y1)
    for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows)
        for (const ImDrawVert& v : win->DrawList->VtxBuffer)
        {
            if (v.col != want)
                continue;
            bool merged = false;
            for (auto& b : boxes)
                if (std::fabs(v.pos.y - b[1]) < 12.0f || std::fabs(v.pos.y - b[3]) < 12.0f)
                {
                    b      = {std::min(b[0], v.pos.x),
                              std::min(b[1], v.pos.y),
                              std::max(b[2], v.pos.x),
                              std::max(b[3], v.pos.y)};
                    merged = true;
                    break;
                }
            if (!merged)
                boxes.push_back({v.pos.x, v.pos.y, v.pos.x, v.pos.y});
        }
    ASSERT_EQ(boxes.size(), 3u) << "Marker Size, Opacity and Line Width sliders";
    std::sort(boxes.begin(),
              boxes.end(),
              [](const std::array<float, 4>& a, const std::array<float, 4>& b)
              { return a[1] < b[1]; });
    const float track_w = boxes[1][2] - boxes[1][0];   // Opacity: full track
    const auto& lw      = boxes[2];                    // Line Width: bottom row
    ASSERT_GT(track_w, 0.0f);
    EXPECT_NEAR((lw[2] - lw[0]) / track_w, (line.width() - 0.5f) / (12.0f - 0.5f), 0.02f)
        << "the bottom row must be the Line Width slider";
    const float track_x = lw[0];                    // track's left edge
    const float row_y   = (lw[1] + lw[3]) * 0.5f;   // row's centre

    const float w0 = line.width();
    // Press near the track's left edge, then move right while held: the value
    // follows the pointer, so this drags the width.
    io.AddMousePosEvent(track_x + 2.0f, row_y);
    drawn_frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    drawn_frame();
    io.AddMousePosEvent(track_x + 42.0f, row_y);
    drawn_frame();
    ASSERT_NE(line.width(), w0) << "the press-and-move must drag the slider";
    EXPECT_EQ(undo.undo_count(), 0u) << "an active drag is not recorded yet";
    const float dragged = line.width();

    // Hide the inspector mid-drag: frames that do not draw() it.  end_frame()
    // records once the widget is gone; the button is released while hidden.
    hidden_frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    for (int i = 0; i < 5 && undo.undo_count() == 0u; ++i)
        hidden_frame();
    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_FLOAT_EQ(line.width(), dragged) << "the dragged value is kept";
    ASSERT_TRUE(undo.undo());
    EXPECT_FLOAT_EQ(line.width(), w0);

    // Control: the same drag, but the hidden frames do NOT call end_frame():
    // the edit is never recorded (the pre-fix behaviour).
    io.AddMousePosEvent(track_x + 2.0f, row_y);
    drawn_frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    drawn_frame();
    io.AddMousePosEvent(track_x + 42.0f, row_y);
    drawn_frame();
    ASSERT_NE(line.width(), w0) << "the control drag must change the value too";
    for (int i = 0; i < 6; ++i)
    {
        ImGui::NewFrame();
        ImGui::Begin("other_panel");
        ImGui::End();
        ImGui::Render();
        if (i == 2)
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    }
    EXPECT_EQ(undo.undo_count(), 0u) << "without end_frame() the drag is lost";
    // The gesture is still open: end_frame() now records it.
    insp.end_frame(fig);
    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_FLOAT_EQ(line.width(), w0);
}

// The bulk bar's Delete removes everything the one click lists as ONE undo
// step named for the count, and undo brings them all back in order.
TEST_F(InspectorImGui, BulkDeleteIsOneUndoStep)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s0 = ax.line(x, x).label("alpha");
    ax.line(x, x).label("beta");
    auto& s2 = ax.line(x, x).label("gamma");

    SeriesClipboard  clipboard;
    UndoManager      undo;
    SelectionContext ctx;
    ctx.add_series(&fig, &ax, &ax, 0, &s0, 0);
    ctx.add_series(&fig, &ax, &ax, 0, &s2, 2);
    Inspector insp;
    insp.set_context(ctx);
    insp.set_series_clipboard(&clipboard);
    insp.set_undo_manager(&undo);

    ImGuiIO& io    = ImGui::GetIO();
    auto     frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        ImGui::End();
        ImGui::Render();
    };
    // The bar's Delete button: its trash glyph and label in the error colour
    // at the bar's alpha (the rows' trash glyphs are another alpha), as
    // SeriesListDelete finds the rows' trash by colour.
    auto delete_btn = [&]()
    {
        io.AddMousePosEvent(-100.0f, -100.0f);
        frame();
        const ImVec4 red  = ImVec4(theme().error.r, theme().error.g, theme().error.b, 0.85f);
        const ImU32  want = ImGui::ColorConvertFloat4ToU32(red);
        std::vector<std::array<float, 4>> boxes;
        ImGuiContext*                     g = ImGui::GetCurrentContext();
        for (ImGuiWindow* win : g->Windows)
        {
            for (const ImDrawVert& v : win->DrawList->VtxBuffer)
            {
                if (v.col != want)
                    continue;
                bool merged = false;
                for (auto& b : boxes)
                {
                    if (std::fabs(v.pos.y - b[1]) < 12.0f || std::fabs(v.pos.y - b[3]) < 12.0f)
                    {
                        b      = {std::min(b[0], v.pos.x),
                                  std::min(b[1], v.pos.y),
                                  std::max(b[2], v.pos.x),
                                  std::max(b[3], v.pos.y)};
                        merged = true;
                        break;
                    }
                }
                if (!merged)
                    boxes.push_back({v.pos.x, v.pos.y, v.pos.x, v.pos.y});
            }
        }
        return boxes;
    };
    auto click = [&](float px, float py)
    {
        io.AddMousePosEvent(px, py);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    };

    for (int i = 0; i < 30; ++i)
        frame();   // sections animate open
    auto btns = delete_btn();
    ASSERT_EQ(btns.size(), 1u);

    click((btns[0][0] + btns[0][2]) * 0.5f, (btns[0][1] + btns[0][3]) * 0.5f);
    ASSERT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(ax.series()[0]->label(), "beta");
    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_EQ(undo.undo_description(), "Delete 2 series");
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(ax.series().size(), 3u);
    EXPECT_EQ(ax.series()[0]->label(), "alpha");
    EXPECT_EQ(ax.series()[1]->label(), "beta");
    EXPECT_EQ(ax.series()[2]->label(), "gamma");
}

// Without a command registry the Style chips still apply with an undo step
// (the style.<name> command's kind), and undo restores the previous style.
TEST_F(InspectorImGui, StyleChipWithoutRegistryIsUndoable)
{
    Figure fig;
    fig.subplot(1, 1, 1);

    UndoManager      undo;
    SelectionContext ctx;   // None: the figure page carries the STYLE section
    Inspector        insp;
    insp.set_context(ctx);
    insp.set_undo_manager(&undo);

    ImGuiIO& io    = ImGui::GetIO();
    auto     frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        ImGui::End();
        ImGui::Render();
    };
    auto click = [&](float px, float py)
    {
        io.AddMousePosEvent(px, py);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    };
    // The chips' fills with the pointer away: the active one in the accent
    // tint, the idle ones in the elevated surface (widgets::chip).
    auto chip_pts = [&](const ImVec4& fill)
    {
        const ImU32         want = ImGui::ColorConvertFloat4ToU32(fill);
        std::vector<ImVec2> pts;
        ImGuiContext*       g = ImGui::GetCurrentContext();
        for (ImGuiWindow* win : g->Windows)
            for (const ImDrawVert& v : win->DrawList->VtxBuffer)
                if (v.col == want)
                    pts.emplace_back(v.pos.x, v.pos.y);
        return pts;
    };

    for (int i = 0; i < 30; ++i)
        frame();   // sections animate open
    io.AddMousePosEvent(-100.0f, -100.0f);
    frame();
    const ImVec4 active_fill(theme().accent.r, theme().accent.g, theme().accent.b, 0.22f);
    const ImVec4 idle_fill(theme().bg_elevated.r,
                           theme().bg_elevated.g,
                           theme().bg_elevated.b,
                           0.55f);
    const auto   act = chip_pts(active_fill);
    ASSERT_FALSE(act.empty());
    std::array<float, 4> a = {act[0].x, act[0].y, act[0].x, act[0].y};
    for (const ImVec2& p : act)
    {
        a[0] = std::min(a[0], p.x);
        a[1] = std::min(a[1], p.y);
        a[2] = std::max(a[2], p.x);
        a[3] = std::max(a[3], p.y);
    }
    // The idle chip right after the active one on its row.
    float next_x = -1.0f;
    for (const ImVec2& p : chip_pts(idle_fill))
        if (p.y >= a[1] - 2.0f && p.y <= a[3] + 2.0f && p.x > a[2]
            && (next_x < 0.0f || p.x < next_x))
            next_x = p.x;
    if (next_x < 0.0f)
        GTEST_SKIP() << "no idle chip next to the active one";

    click(next_x + 6.0f, (a[1] + a[3]) * 0.5f);
    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_FALSE(fig.style_name().empty());
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(fig.style_name().empty());
}

TEST_F(InspectorImGui, NarrowPanelStacksFieldRows)
{
    // Lay out one slider row in a window of the given width; return the
    // slider frame's left edge relative to the content start, and whether it
    // sits below the label line.
    auto slider_row = [](float width)
    {
        struct Out
        {
            float dx    = 0.0f;
            bool  below = false;
        } out;
        float v = 0.5f;
        for (int i = 0; i < 3; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(width, 400));
            ImGui::Begin("row_test", nullptr, ImGuiWindowFlags_NoDecoration);
            const ImVec2 start = ImGui::GetCursorScreenPos();
            widgets::slider_field("Line Width", v, 0.0f, 10.0f);
            out.dx    = ImGui::GetItemRectMin().x - start.x;
            out.below = ImGui::GetItemRectMin().y >= start.y + ImGui::GetTextLineHeight();
            ImGui::End();
            ImGui::Render();
        }
        return out;
    };

    const auto wide = slider_row(320.0f);
    EXPECT_FALSE(wide.below);
    EXPECT_NEAR(wide.dx, spectra::ui::tokens::INSPECTOR_LABEL_WIDTH, 1.0f);

    const auto narrow = slider_row(180.0f);
    EXPECT_TRUE(narrow.below) << "label and slider must not share a squeezed row";
    EXPECT_NEAR(narrow.dx, 0.0f, 1.0f) << "stacked slider takes the full width";
}

// The two boxes of a range field, drawn once per frame; `v0` / `v1` take what it
// reports, as an axis does.
class RangeFieldTest : public InspectorImGui
{
   protected:
    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width_, 200));
        ImGui::Begin("range_test", nullptr, ImGuiWindowFlags_NoDecoration);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        reports_ += widgets::range_field("Range", v0_, v1_) ? 1 : 0;
        min_box_ = ImVec2(start.x + spectra::ui::tokens::INSPECTOR_LABEL_WIDTH + 10.0f,
                          start.y + ImGui::GetFrameHeight() * 0.5f);
        max_box_ = ImVec2(width_ - 30.0f, min_box_.y);
        colors_.clear();
        for (const ImDrawVert& v : ImGui::GetWindowDrawList()->VtxBuffer)
            colors_.push_back(v.col);
        ImGui::End();
        ImGui::Render();
    }
    void click(ImVec2 at)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(at.x, at.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
    }
    void type(const char* text)
    {
        for (const char* c = text; *c; ++c)
        {
            ImGui::GetIO().AddInputCharacter(static_cast<unsigned int>(*c));
            frame();
        }
    }
    void key(ImGuiKey k)
    {
        ImGui::GetIO().AddKeyEvent(k, true);
        frame();
        ImGui::GetIO().AddKeyEvent(k, false);
        frame();
        frame();
    }
    bool drawn_in_error_color() const
    {
        const ImU32 error = to_imu32(tm_.colors().error, 1.0f);
        return std::find(colors_.begin(), colors_.end(), error) != colors_.end();
    }

    double             v0_      = 0.0;
    double             v1_      = 100.0;
    float              width_   = 400.0f;
    int                reports_ = 0;
    ImVec2             min_box_{};
    ImVec2             max_box_{};
    std::vector<ImU32> colors_;
};

// Every digit was applied at once, so "200" (above the old maximum) was
// dropped after "20" and 200..300 ended as 20..300.
TEST_F(RangeFieldTest, TakesBothNumbersTogether)
{
    frame();
    click(min_box_);
    type("200");
    EXPECT_EQ(reports_, 0) << "the plot must not move while a number is typed";
    key(ImGuiKey_Tab);
    EXPECT_EQ(reports_, 0) << "the maximum is still to come";
    type("300");
    key(ImGuiKey_Enter);
    EXPECT_EQ(reports_, 1);
    EXPECT_DOUBLE_EQ(v0_, 200.0);
    EXPECT_DOUBLE_EQ(v1_, 300.0);
    EXPECT_FALSE(drawn_in_error_color());
}

TEST_F(RangeFieldTest, ImpossibleRangeIsMarkedUntilItIsCorrected)
{
    frame();
    click(min_box_);
    type("200");
    key(ImGuiKey_Enter);
    EXPECT_EQ(reports_, 0);
    EXPECT_DOUBLE_EQ(v0_, 0.0);
    EXPECT_TRUE(drawn_in_error_color());

    // The typed minimum is kept, so only the maximum is missing.
    click(max_box_);
    type("300");
    key(ImGuiKey_Enter);
    EXPECT_DOUBLE_EQ(v0_, 200.0);
    EXPECT_DOUBLE_EQ(v1_, 300.0);
    EXPECT_FALSE(drawn_in_error_color());

    // The mark goes when the axis moves by other means.
    click(min_box_);
    type("900");
    key(ImGuiKey_Enter);
    ASSERT_TRUE(drawn_in_error_color());
    v0_ = 10.0;
    v1_ = 20.0;
    frame();
    EXPECT_FALSE(drawn_in_error_color());
    EXPECT_DOUBLE_EQ(v0_, 10.0);
}

TEST_F(RangeFieldTest, EscapeKeepsTheExactLimit)
{
    v0_ = 1.23456789;
    frame();
    click(min_box_);
    type("5");
    key(ImGuiKey_Escape);
    EXPECT_EQ(reports_, 0);
    EXPECT_EQ(v0_, 1.23456789);
}

// The page was closed with a number half typed: it is not applied when the
// page comes back.
TEST_F(RangeFieldTest, NumberLeftBehindIsDropped)
{
    frame();
    click(min_box_);
    type("50");
    ImGui::NewFrame();   // the field is gone
    ImGui::Render();
    ImGui::NewFrame();
    ImGui::Render();
    frame();
    frame();
    EXPECT_EQ(reports_, 0);
    EXPECT_DOUBLE_EQ(v0_, 0.0);
}

// Selecting another plot while a limit is typed must not move that plot.
TEST_F(InspectorImGui, HalfTypedLimitStaysWithItsPlot)
{
    Figure fig;
    auto&  a = fig.subplot(1, 2, 1);
    auto&  b = fig.subplot(1, 2, 2);
    a.xlim(0.0, 100.0);
    b.xlim(0.0, 100.0);
    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    Inspector insp;
    insp.set_context(ctx);
    draw(insp, fig);

    // The first text box of the page after the title is the minimum of X.
    ImGuiIO& io    = ImGui::GetIO();
    bool     typed = false;
    for (float y = 100.0f; y < 900.0f && !typed; y += 6.0f)
    {
        io.AddMousePosEvent(170.0f, y);
        draw(insp, fig, 1);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        if (g.HoveredId == 0 || !g.HoveredWindow)
            continue;
        const ImGuiID group = ImHashStr("xaxis", 0, g.HoveredWindow->ID);
        const void*   ptr   = &a;
        const ImGuiID field = ImHashStr("Range", 0, ImHashData(&ptr, sizeof(ptr), group));
        if (g.HoveredId != ImHashStr("##min", 0, field))
            continue;
        io.AddMouseButtonEvent(0, true);
        draw(insp, fig, 1);
        io.AddMouseButtonEvent(0, false);
        draw(insp, fig, 1);
        io.AddInputCharacter('5');
        draw(insp, fig, 1);
        typed = true;
    }
    ASSERT_TRUE(typed) << "minimum of the X range not found";
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[1]);
    insp.set_context(ctx);
    draw(insp, fig);
    EXPECT_DOUBLE_EQ(b.x_limits().min, 0.0);
}

TEST_F(RangeFieldTest, ReversedAxisKeepsItsDirection)
{
    v0_ = 100.0;
    v1_ = 0.0;
    frame();
    click(min_box_);
    type("50");
    key(ImGuiKey_Enter);
    EXPECT_DOUBLE_EQ(v0_, 50.0);
    EXPECT_DOUBLE_EQ(v1_, 0.0);
}

// "5.38027e-05" ended as "5.38027e-(" in a narrow box: the size of the number
// was lost.
TEST_F(RangeFieldTest, NarrowBoxDropsDigitsNotTheExponent)
{
    v0_ = 5.38027e-05;
    v1_ = 1.0;
    for (const float width : {260.0f, 300.0f, 400.0f})
    {
        SCOPED_TRACE(width);
        width_ = width;
        frame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width_, 200));
        ImGui::Begin("range_test", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::LogToBuffer();
        widgets::range_field("Range", v0_, v1_);
        const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();
        EXPECT_NE(text.find("e-05"), std::string::npos) << text;
        const size_t at = text.find("5");
        const float  box_w =
            (width - spectra::ui::tokens::INSPECTOR_LABEL_WIDTH
             - ImGui::GetStyle().WindowPadding.x * 2.0f - ImGui::GetStyle().ItemInnerSpacing.x)
            * 0.5f;
        ASSERT_NE(at, std::string::npos) << text;
        const std::string number = text.substr(at, text.find("e-05") + 4 - at);
        EXPECT_LE(ImGui::CalcTextSize(number.c_str()).x,
                  box_w - ImGui::GetStyle().FramePadding.x * 2.0f + 1.0f)
            << number;
    }
}

// Number fields, lists and buttons had an edge of 1.04 to 1.6:1 on the panel;
// in High Contrast "Range" read as plain text next to "Title".
TEST_F(InspectorImGui, EveryInputHasAVisibleOutline)
{
    for (const char* name : {"dark", "night", "light", "high_contrast"})
    {
        tm_.set_theme(name);
        const ImU32 outline = to_imu32(checkbox_border_color(tm_.colors()));
        const char* items[] = {"Linear", "Log"};
        int         item = 0, count = 3;
        float       f = 1.0f;
        double      a = 0.0, b = 1.0;
        const auto  no_sample = [](ImDrawList*, const ImVec2&, const ImVec2&, int, ImU32) {};
        const std::vector<std::pair<const char*, std::function<void()>>> fields = {
            {"drag_field", [&] { widgets::drag_field("Top", f); }},
            {"int_drag_field", [&] { widgets::int_drag_field("Bins", count); }},
            {"range_field", [&] { widgets::range_field("Range", a, b); }},
            {"drag_field2", [&] { widgets::drag_field2("Range", a, b); }},
            {"combo_field", [&] { widgets::combo_field("Scale", item, items, 2); }},
            {"combo_field_with_samples",
             [&] { widgets::combo_field_with_samples("Line", item, items, 2, no_sample); }},
            {"slider_field", [&] { widgets::slider_field("Width", f, 0.0f, 2.0f); }},
            {"button_field", [&] { widgets::button_field("Fit Now"); }},
        };
        for (const auto& [field, draw_field] : fields)
        {
            SCOPED_TRACE(std::string(name) + " " + field);
            bool found = false;
            for (int i = 0; i < 2; ++i)
            {
                ImGui::NewFrame();
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(ImVec2(400, 200));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));   // as the Inspector
                ImGui::Begin("outline_test",
                             nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav);
                draw_field();
                found = false;
                for (const ImDrawVert& v : ImGui::GetWindowDrawList()->VtxBuffer)
                    found |= v.col == outline;
                ImGui::End();
                ImGui::PopStyleColor();
                ImGui::Render();
            }
            EXPECT_TRUE(found);
        }
    }
}

// Heights, paddings and icons of the widgets kept their pixels of 100 % on a
// scaled display, next to text twice as large.
TEST_F(InspectorImGui, WidgetsGrowWithTheUiScale)
{
    bool                                                             open = true;
    bool                                                             on   = false;
    spectra::Color                                                   color{0.2f, 0.4f, 0.6f, 0.5f};
    const std::vector<std::pair<const char*, std::function<void()>>> items = {
        {"section_header",
         [&]
         {
             const float top = ImGui::GetCursorScreenPos().y;
             widgets::section_header("LAYOUT", &open);
             // The header moves the cursor on; make its height the item's.
             ImGui::Dummy(ImVec2(1.0f, ImGui::GetCursorScreenPos().y - top));
         }},
        {"chip", [&] { widgets::chip("Paper", false); }},
        {"toggle_field", [&] { widgets::toggle_field("Visible", on); }},
        {"icon_button_small", [&] { widgets::icon_button_small("x"); }},
        {"toolbar_button", [&] { widgets::toolbar_button(Icon::Copy, "Copy", false); }},
        {"status_pill", [&] { widgets::status_pill("Live", tm_.colors().success, true); }},
    };
    auto height_of = [&](const std::function<void()>& item)
    {
        float h = 0.0f;
        for (int i = 0; i < 2; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(1000, 600));
            ImGui::Begin("scale_test", nullptr, ImGuiWindowFlags_NoDecoration);
            item();
            h = ImGui::GetItemRectSize().y;
            ImGui::End();
            ImGui::Render();
        }
        return h;
    };
    for (const auto& [name, item] : items)
    {
        SCOPED_TRACE(name);
        tm_.set_ui_scale(1.0f);
        tm_.apply_to_imgui();
        const float at_100 = height_of(item);
        tm_.set_ui_scale(2.0f);
        const float at_200 = height_of(item);
        ASSERT_GT(at_100, 0.0f);
        EXPECT_NEAR(at_200, at_100 * 2.0f, at_100 * 0.15f);
    }
    // The swatch of a colour is centred on its label, at any scale.
    for (const float scale : {1.0f, 2.0f})
    {
        SCOPED_TRACE(scale);
        tm_.set_ui_scale(scale);
        float swatch_cy = 0.0f, label_cy = 0.0f, swatch_h = 0.0f;
        for (int i = 0; i < 2; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(1000, 600));
            ImGui::Begin("swatch_test", nullptr, ImGuiWindowFlags_NoDecoration);
            label_cy          = ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f;
            ImDrawList* dl    = ImGui::GetWindowDrawList();
            const int   first = dl->VtxBuffer.Size;
            widgets::color_field("Color", color);
            const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ImVec4(0.2f, 0.4f, 0.6f, 0.5f));
            float       lo = FLT_MAX, hi = 0.0f;
            for (int k = first; k < dl->VtxBuffer.Size; ++k)
                if (dl->VtxBuffer[k].col == fill)
                {
                    lo = std::min(lo, dl->VtxBuffer[k].pos.y);
                    hi = std::max(hi, dl->VtxBuffer[k].pos.y);
                }
            swatch_cy = (lo + hi) * 0.5f;
            swatch_h  = hi - lo;
            ImGui::End();
            ImGui::Render();
        }
        EXPECT_NEAR(swatch_h, 28.0f * scale, 1.5f);
        EXPECT_NEAR(swatch_cy, label_cy, 1.0f);
    }
}

// Types `text` into a drag field (Ctrl+click turns it into a text box, the
// same text box a double-click opens) and presses Enter.  `draw_field` draws
// the field once per frame.
template <typename DrawField>
static void type_into_drag_field(DrawField&& draw_field, const char* text)
{
    ImGuiIO& io    = ImGui::GetIO();
    ImVec2   field = ImVec2(0.0f, 0.0f);
    auto     frame = [&]()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 200));
        ImGui::Begin("drag_test", nullptr, ImGuiWindowFlags_NoDecoration);
        draw_field();
        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();
        field           = ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
        ImGui::End();
        ImGui::Render();
    };
    frame();
    frame();
    io.AddMousePosEvent(field.x, field.y);
    frame();
    // On macOS ImGui swaps the two: Cmd is its Ctrl, and physical Ctrl+click
    // is a right-click.  Send what a user of each platform presses.
    const ImGuiKey ctrl = io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(ctrl, true);
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    io.AddKeyEvent(ctrl, false);
    frame();
    // The text box opens with its text selected: typing replaces it.
    io.AddInputCharactersUTF8(text);
    frame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Enter, false);
    frame();
    frame();
}

TEST_F(InspectorImGui, TypedDragValueIsClampedToRange)
{
    // Figure > Layout: H Gap is 0..200 px, Min Row H 0..1000 px (S4-02).
    float gap   = 12.0f;
    auto  h_gap = [&]() { widgets::drag_field("H Gap", gap, 0.5f, 0.0f, 200.0f, "%.0f px"); };
    type_into_drag_field(h_gap, "-80");
    EXPECT_FLOAT_EQ(gap, 0.0f);

    float row_h = 100.0f;
    type_into_drag_field(
        [&]() { widgets::drag_field("Min Row H", row_h, 1.0f, 0.0f, 1000.0f, "%.0f px"); },
        "5000");
    EXPECT_FLOAT_EQ(row_h, 1000.0f);

    // In range: taken as typed.
    type_into_drag_field(h_gap, "37");
    EXPECT_FLOAT_EQ(gap, 37.0f);

    int width = 800;
    type_into_drag_field([&]() { widgets::int_drag_field("Width", width, 4, 16, 16384, "%d px"); },
                         "99999");
    EXPECT_EQ(width, 16384);
}

// QA S4-03: the text box of a drag field (double-click / Ctrl+click) took any
// character and dropped non-numbers on Enter without a word.  It now keeps
// only the characters of a number, like InputFloat.
TEST_F(InspectorImGui, TypedDragValueKeepsOnlyNumberCharacters)
{
    float row_h  = 100.0f;
    auto  min_rh = [&]()
    { widgets::drag_field("Min Row H", row_h, 1.0f, 0.0f, 1000.0f, "%.0f px"); };
    type_into_drag_field(min_rh, "abc42");
    EXPECT_FLOAT_EQ(row_h, 42.0f);
    type_into_drag_field(min_rh, "120 px");
    EXPECT_FLOAT_EQ(row_h, 120.0f);
    type_into_drag_field(min_rh, "1.5e2");
    EXPECT_FLOAT_EQ(row_h, 150.0f);

    int width = 800;
    type_into_drag_field([&]() { widgets::int_drag_field("Width", width, 4, 16, 16384, "%d px"); },
                         "x640");
    EXPECT_EQ(width, 640);

    float lw = 1.0f;   // a slider's track turns into the same kind of box
    type_into_drag_field([&]() { widgets::slider_field("Line Width", lw, 0.5f, 12.0f); }, "w3");
    EXPECT_FLOAT_EQ(lw, 3.0f);
}

// QA S4-07: the Visible switch sat ~10 px above its label: it was drawn at
// the top of the row while the label sits at frame-padding height.
TEST_F(InspectorImGui, ToggleSwitchIsCentredOnItsLabel)
{
    ImGui::GetStyle().FramePadding = ImVec2(tokens::SPACE_3, tokens::SPACE_2 + 2.0f);   // app
    bool  visible                  = true;
    float label_cy                 = 0.0f;
    float switch_y                 = 0.0f;
    for (int i = 0; i < 2; ++i)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 200));
        ImGui::Begin("toggle_test", nullptr, ImGuiWindowFlags_NoDecoration);
        // The label is text aligned to frame padding: its centre is half a
        // frame below the row's top.
        label_cy = ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f;
        widgets::toggle_field("Visible", visible);
        switch_y = (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f;
        ImGui::End();
        ImGui::Render();
    }
    EXPECT_NEAR(switch_y, label_cy, 1.0f);
}

TEST_F(InspectorImGui, UncheckedCheckboxHasVisibleOutline)
{
    // An unchecked Inspector checkbox (Minor Ticks, Hide Top/Right Spines)
    // showed no box: its fill is ~1.1:1 on the panel and the Inspector
    // window clears ImGuiCol_Border (S4-10).  Something in the box must
    // reach 3:1 against the panel in every theme.
    for (const char* name : {"dark", "night", "light", "high_contrast"})
    {
        SCOPED_TRACE(name);
        tm_.set_theme(name);
        const ui::Color panel = tm_.colors().bg_secondary.with_alpha(1.0f);
        float           best  = 0.0f;
        for (int i = 0; i < 2; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 200));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));   // as the Inspector
            // NoNav: no keyboard focus ring (accent) around the box.
            ImGui::Begin("checkbox_test",
                         nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav);
            ImDrawList* dl    = ImGui::GetWindowDrawList();
            const int   first = dl->VtxBuffer.Size;
            bool        v     = false;
            widgets::checkbox_field("##minor_ticks", v);
            best = 0.0f;
            for (int k = first; k < dl->VtxBuffer.Size; ++k)
            {
                const ImVec4    f = ImGui::ColorConvertU32ToFloat4(dl->VtxBuffer[k].col);
                const ui::Color col(f.x, f.y, f.z, f.w);
                best = std::max(best, col.composite_over(panel).contrast_ratio(panel));
            }
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::Render();
        }
        EXPECT_GE(best, 3.0f);
    }
}

// QA S2-28: the series PREVIEW sparkline filled the area under its curve as
// one convex polygon, which drew fan-shaped streaks above every dip.  The
// fill now covers exactly the area under the curve.
TEST_F(InspectorImGui, SparklineFillStaysUnderTheCurve)
{
    const std::vector<float> values = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.5f, 0.0f};
    const float              w = 300.0f, h = 40.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(400.0f, 200.0f));
    ImGui::Begin("spark");
    widgets::sparkline("##s", values, w, h, spectra::Color{0.2f, 0.6f, 1.0f, 1.0f});
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Fill triangles: all three vertices in the fill colour (alpha 0.15);
    // anti-aliasing fringes fade to alpha 0 and the line is opaque.
    auto is_fill = [](ImU32 c)
    {
        const unsigned a = (c >> IM_COL32_A_SHIFT) & 0xFF;
        return a >= 30 && a <= 45;
    };
    double fill_area = 0.0;
    for (int i = 0; i + 2 < dl->IdxBuffer.Size; i += 3)
    {
        const ImDrawVert& a = dl->VtxBuffer[dl->IdxBuffer[i]];
        const ImDrawVert& b = dl->VtxBuffer[dl->IdxBuffer[i + 1]];
        const ImDrawVert& c = dl->VtxBuffer[dl->IdxBuffer[i + 2]];
        if (!is_fill(a.col) || !is_fill(b.col) || !is_fill(c.col))
            continue;
        fill_area += std::abs((b.pos.x - a.pos.x) * (c.pos.y - a.pos.y)
                              - (c.pos.x - a.pos.x) * (b.pos.y - a.pos.y))
                     * 0.5;
    }
    ImGui::End();
    ImGui::EndFrame();

    // Area under the curve: trapezoids of width w / 6.
    const double step  = w / static_cast<double>(values.size() - 1);
    double       under = 0.0;
    for (size_t i = 0; i + 1 < values.size(); ++i)
        under += 0.5 * (values[i] + values[i + 1]) * h * step;
    EXPECT_NEAR(fill_area, under, under * 0.01);
}

// QA S4-29: an empty Title / Label field was a ~1.1:1 rectangle on the panel,
// with no border and no placeholder.  The field now has a 3:1 outline in
// every theme, and the Inspector's fields show a hint while empty.
TEST_F(InspectorImGui, EmptyTextFieldHasVisibleOutlineAndHint)
{
    for (const char* name : {"dark", "night", "light", "high_contrast"})
    {
        SCOPED_TRACE(name);
        tm_.set_theme(name);
        const ui::Color panel = tm_.colors().bg_secondary.with_alpha(1.0f);
        float           best  = 0.0f;
        for (int i = 0; i < 2; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 200));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));   // as the Inspector
            ImGui::Begin("text_test",
                         nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            std::string value;
            widgets::text_field("Title", value);   // the label itself is drawn first
            const ImVec2 lo = ImGui::GetItemRectMin();
            const ImVec2 hi = ImGui::GetItemRectMax();
            best            = 0.0f;
            for (const ImDrawVert& v : dl->VtxBuffer)
            {
                if (v.pos.x < lo.x - 1.0f || v.pos.x > hi.x + 1.0f || v.pos.y < lo.y - 1.0f
                    || v.pos.y > hi.y + 1.0f)
                    continue;
                const ImVec4    f = ImGui::ColorConvertU32ToFloat4(v.col);
                const ui::Color col(f.x, f.y, f.z, f.w);
                best = std::max(best, col.composite_over(panel).contrast_ratio(panel));
            }
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::Render();
        }
        EXPECT_GE(best, 3.0f);
    }

    // The hint is drawn (not logged as text): an empty field with a hint
    // draws more than one without.
    auto vertices = [](const char* hint)
    {
        int n = 0;
        for (int i = 0; i < 2; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 200));
            ImGui::Begin("hint_test", nullptr, ImGuiWindowFlags_NoDecoration);
            ImDrawList* dl    = ImGui::GetWindowDrawList();
            const int   first = dl->VtxBuffer.Size;
            std::string value;
            widgets::text_field("Title", value, hint);
            n = dl->VtxBuffer.Size - first;
            ImGui::End();
            ImGui::Render();
        }
        return n;
    };
    EXPECT_GT(vertices("Add a title"), vertices(nullptr));
}

// QA S4-13: picking a marker inserted a Marker Size row and pushed every row
// below down under the pointer.  The row is always there (greyed out without
// a marker), so the rows below stay put.
TEST_F(InspectorImGui, MarkerSizeRowIsAlwaysThere)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s  = ax.line(x, x).label("temp_c");
    ASSERT_EQ(s.marker_style(), MarkerStyle::None);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector insp;
    insp.set_context(ctx);
    const std::string none = draw(insp, fig);
    EXPECT_NE(none.find("Marker Size"), std::string::npos) << none;

    s.marker_style(MarkerStyle::Circle);
    const std::string circle = draw(insp, fig);
    // The same rows above Opacity in both states.
    auto lines_before = [](const std::string& text, const char* what)
    {
        const size_t at = text.find(what);
        EXPECT_NE(at, std::string::npos) << text;
        return std::count(text.begin(), text.begin() + static_cast<long>(at), '\n');
    };
    EXPECT_NE(circle.find("Marker Size"), std::string::npos) << circle;
    EXPECT_EQ(lines_before(none, "Opacity"), lines_before(circle, "Opacity"));
}

// Bar Width knew 0.05 to 1.0 in data units: bars 60 apart became hairlines at
// the first touch of the slider.  It is a share of their distance.
TEST_F(InspectorImGui, BarWidthIsAShareOfTheBarSpacing)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 60.0f, 120.0f, 180.0f};
    auto&              s  = ax.bar(x, x).bar_width(48.0f);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);
    EXPECT_NE(out.find("80 %"), std::string::npos) << out;
    EXPECT_FLOAT_EQ(s.bar_width(), 48.0f) << "showing the width must not change it";
}

TEST_F(InspectorImGui, BarsShowTheirCornerRadius)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f};
    auto&              s  = ax.bar(x, x).corner_radius(7.0f);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);
    EXPECT_NE(out.find("Corner Radius"), std::string::npos) << out;
    EXPECT_NE(out.find("7 px"), std::string::npos) << out;
    EXPECT_EQ(s.corner_radius(), 7.0f);
}

// The dots of a stem plot are its own: the Marker list said "None" beside
// them, and nothing could remove them.
TEST_F(InspectorImGui, StemPlotHasADotsSwitchInsteadOfMarkers)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s  = ax.stem(x, x);

    SelectionContext ctx;
    ctx.select_series(&fig, &ax, 0, &s, 0);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);
    EXPECT_NE(out.find("Dots"), std::string::npos) << out;
    EXPECT_NE(out.find("Marker Size"), std::string::npos) << out;
    EXPECT_EQ(out.find("None"), std::string::npos) << out;
}

// The preview took every n-th sample: a single spike was not in the curve.
TEST_F(InspectorImGui, PreviewShowsASingleSpike)
{
    // A flat line with one spike, at a sample that n * i / 200 never hits.
    std::vector<float> x(6000), y(6000, 0.0f);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(i);
    auto highest_point = [&](size_t spike)
    {
        std::vector<float> values = y;
        if (spike < values.size())
            values[spike] = 7.0f;
        Figure fig;
        auto&  ax = fig.subplot(1, 1, 1);
        auto&  s  = ax.line(x, values).color(spectra::Color{0.11f, 0.22f, 0.33f, 1.0f});

        SelectionContext ctx;
        ctx.select_series(&fig, &ax, 0, &s, 0);
        Inspector insp;
        insp.set_context(ctx);
        const ImU32 line = ImGui::ColorConvertFloat4ToU32(ImVec4(0.11f, 0.22f, 0.33f, 1.0f));
        // Height the curve covers (the swatches of the page are squares).
        float lo = FLT_MAX, hi = 0.0f;
        for (int i = 0; i < 40; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 2000));
            ImGui::Begin("spike_test");
            insp.draw(fig);
            ImGui::End();
            ImGui::Render();
            lo = FLT_MAX;
            hi = 0.0f;
            for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
                if (std::string(w->Name).find("PREVIEW") != std::string::npos)
                    for (const ImDrawVert& v : w->DrawList->VtxBuffer)
                        if (v.col == line)
                        {
                            lo = std::min(lo, v.pos.y);
                            hi = std::max(hi, v.pos.y);
                        }
        }
        return hi - lo;
    };
    EXPECT_LT(highest_point(6000), 5.0f) << "a flat line is flat";
    EXPECT_GT(highest_point(3001), 30.0f) << "the spike must reach the top of the 40 px curve";
}

// "X Extent [0, 500]" for data that ends at 499.99.
TEST_F(InspectorImGui, AxesStatisticsKeepTheDigits)
{
    std::vector<float> x(50000), y(50000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = 0.01f * static_cast<float>(i);
        y[i] = 1.0f;
    }
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(x, y);

    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    Inspector insp;
    insp.set_context(ctx);
    const std::string out = draw(insp, fig);
    EXPECT_NE(out.find("[0, 499.99]"), std::string::npos) << out;
    EXPECT_NE(out.find("50,000"), std::string::npos) << out;
}

// Azimuth, Elevation and Field of View wrote to the camera without an undo
// step: Ctrl+Z took back an older edit.
TEST_F(InspectorImGui, CameraAngleIsOneUndoStep)
{
    Figure fig;
    auto&  a3 = fig.subplot3d(1, 1, 1);
    a3.camera().set_azimuth(45.0f);

    UndoManager      undo;
    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    Inspector insp;
    insp.set_undo_manager(&undo);
    insp.set_context(ctx);
    draw(insp, fig);

    ImVec2 at(0.0f, 0.0f);
    auto   frame = [&]
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 2000));
        ImGui::Begin("inspector_test");
        insp.draw(fig);
        ImGui::End();
        ImGui::Render();
    };
    // The Azimuth field, found by its ID under the pointer.
    ImGuiIO& io = ImGui::GetIO();
    for (float y = 100.0f; y < 1900.0f && at.y == 0.0f; y += 6.0f)
    {
        io.AddMousePosEvent(300.0f, y);
        frame();
        const ImGuiID hovered = ImGui::GetCurrentContext()->HoveredId;
        if (hovered == 0)
            continue;
        const ImGuiWindow* w = ImGui::GetCurrentContext()->HoveredWindow;
        const ImGuiID      azimuth =
            ImHashStr("##drag", 0, ImHashStr("Azimuth", 0, ImHashStr("axes3d_camera", 0, w->ID)));
        if (hovered == azimuth)
            at = ImVec2(300.0f, y);
    }
    ASSERT_GT(at.y, 0.0f) << "Azimuth field not found";
    const size_t before = undo.undo_count();
    io.AddMouseButtonEvent(0, true);
    frame();
    for (int i = 1; i <= 5; ++i)
    {
        io.AddMousePosEvent(at.x + 8.0f * static_cast<float>(i), at.y);
        frame();
    }
    io.AddMouseButtonEvent(0, false);
    frame();
    frame();
    ASSERT_NE(a3.camera().azimuth, 45.0f);
    EXPECT_EQ(undo.undo_count(), before + 1) << "one drag is one step";
    ASSERT_TRUE(undo.undo());
    EXPECT_FLOAT_EQ(a3.camera().azimuth, 45.0f);
}

// "Reset to Defaults" left the grid off and the borders hidden after "Dark
// paper", and the chip of that preset marked.
TEST_F(InspectorImGui, ResetToDefaultsUndoesAStylePreset)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    ax.line(x, x);
    fig.apply_style("dark-paper");
    ASSERT_FALSE(ax.grid_enabled());
    ASSERT_TRUE(ax.despined());

    UndoManager      undo;
    SelectionContext ctx;
    ctx.select_figure(&fig);
    Inspector insp;
    insp.set_undo_manager(&undo);
    insp.set_context(ctx);
    bool defaults_applied = false;
    insp.set_new_figure_style([&](Figure&) { defaults_applied = true; });
    draw(insp, fig);

    ImGuiIO& io      = ImGui::GetIO();
    bool     clicked = false;
    for (float y = 60.0f; y < 600.0f && !clicked; y += 6.0f)
    {
        io.AddMousePosEvent(200.0f, y);
        draw(insp, fig, 1);
        const ImGuiID      hovered = ImGui::GetCurrentContext()->HoveredId;
        const ImGuiWindow* w       = ImGui::GetCurrentContext()->HoveredWindow;
        if (hovered == 0 || !w
            || hovered != ImHashStr("Reset to Defaults", 0, ImHashStr("plot_style", 0, w->ID)))
            continue;
        io.AddMouseButtonEvent(0, true);
        draw(insp, fig, 1);
        io.AddMouseButtonEvent(0, false);
        draw(insp, fig, 1);
        clicked = true;
    }
    ASSERT_TRUE(clicked) << "button not found";
    EXPECT_TRUE(ax.grid_enabled());
    EXPECT_FALSE(ax.despined());
    EXPECT_EQ(fig.style_name(), "default");
    EXPECT_TRUE(defaults_applied);
    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(ax.grid_enabled());
    EXPECT_EQ(fig.style_name(), "dark-paper");
}

// The series list left out the 2D plots of a figure that has 3D plots too.
TEST_F(InspectorImGui, SeriesListShows2DAnd3DPlots)
{
    std::vector<float> v = {0.0f, 1.0f, 2.0f};
    Figure             fig;
    fig.subplot(1, 2, 1).line(v, v).label("flat_curve");
    fig.subplot3d(1, 2, 2).line3d(v, v, v).label("space_curve");
    SelectionContext ctx;
    ctx.select_series_browser(&fig);
    Inspector insp;
    insp.set_context(ctx);
    // The names are drawn, not logged: count the rows by their buttons.
    SeriesClipboard clip;
    insp.set_series_clipboard(&clip);
    const std::string out = draw(insp, fig);
    EXPECT_NE(out.find("Axes 1"), std::string::npos) << out;
    EXPECT_NE(out.find("Axes 2"), std::string::npos) << out;
}

// QA S4-30: "1 axes", and a series page headed "Line Series: temp_c" over a
// "Line Series" row.
TEST_F(InspectorImGui, FigureAndSeriesWording)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    auto&              s  = ax.line(x, x).label("temp_c");
    ax.hline(0.5);

    SelectionContext ctx;
    ctx.select_figure(&fig);
    Inspector insp;
    insp.set_context(ctx);
    const std::string figure = draw(insp, fig);
    EXPECT_NE(figure.find("1 plot, 1 series, 1 reference line"), std::string::npos) << figure;
    EXPECT_EQ(figure.find("axes,"), std::string::npos) << figure;

    ctx.select_series(&fig, &ax, 0, &s, 0);
    insp.set_context(ctx);
    const std::string series = draw(insp, fig);
    const size_t      first  = series.find("Line Series");
    ASSERT_NE(first, std::string::npos) << series;
    EXPECT_EQ(series.find("Line Series", first + 1), std::string::npos) << series;
    EXPECT_NE(series.find("temp_c"), std::string::npos) << series;
}

// QA S4-14: REFERENCE LINES said "No reference lines" with no way to add
// one; the Plot menu only adds lines at 0.  The section has a value field
// and + Horizontal / + Vertical buttons; an added line is undoable.
TEST_F(InspectorImGui, ReferenceLinesSectionCanAddLines)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    ax.line(x, x);

    SelectionContext ctx;
    select_axes_slot(ctx, fig, figure_axes_slots(fig)[0]);
    UndoManager undo;
    Inspector   insp;
    insp.set_context(ctx);
    insp.set_undo_manager(&undo);
    const std::string out = draw(insp, fig);
    const size_t      sec = out.find("REFERENCE LINES");
    ASSERT_NE(sec, std::string::npos) << out;
    EXPECT_NE(out.find("+ Horizontal", sec), std::string::npos) << out;
    EXPECT_NE(out.find("+ Vertical", sec), std::string::npos) << out;

    Series& h = insp.add_reference_line(ax, true, 2.5);
    EXPECT_TRUE(h.is_reference_line());
    EXPECT_EQ(h.label(), "y = 2.5");
    insp.add_reference_line(ax, false, -1.0);
    ASSERT_EQ(ax.series().size(), 3u);
    EXPECT_EQ(ax.series()[2]->label(), "x = -1");
    const std::string listed = draw(insp, fig);
    EXPECT_NE(listed.find("y = 2.5"), std::string::npos) << listed;

    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(ax.series().size(), 1u);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_TRUE(ax.series()[1]->is_reference_line());
}

// QA S4-28: the Style chips' tooltips sat at the pointer, over the chip row
// below, and the right-most one ran to the window edge.  item_tooltip_above()
// puts the tooltip above the item and inside the viewport.
TEST_F(InspectorImGui, ItemTooltipAboveStaysClearOfTheRowBelow)
{
    ImGuiIO& io = ImGui::GetIO();
    ImVec2   lo, hi;
    for (int i = 0; i < 5; ++i)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 400));
        ImGui::Begin("chip_test", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::SetCursorScreenPos(ImVec2(340.0f, 200.0f));   // right-most chip
        ImGui::Button("Paper", ImVec2(50.0f, 22.0f));
        lo = ImGui::GetItemRectMin();
        hi = ImGui::GetItemRectMax();
        if (ImGui::IsItemHovered())
            widgets::item_tooltip_above("Apply the Paper plot style to this figure");
        ImGui::End();
        ImGui::Render();
        io.AddMousePosEvent((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    }
    const ImGuiWindow* tip = ImGui::FindWindowByName("##Tooltip_00");
    ASSERT_NE(tip, nullptr);
    ASSERT_TRUE(tip->Active);
    EXPECT_LE(tip->Pos.y + tip->Size.y, lo.y) << "the tooltip covers the item or the row below";
    EXPECT_LE(tip->Pos.x + tip->Size.x, io.DisplaySize.x) << "the tooltip runs off the right edge";
    EXPECT_GE(tip->Pos.x, 0.0f);
}

// QA S4-31: the Line Style and Marker pickers listed names only.  Their
// combo draws a sample before each name: in the closed box (the current
// item) and for every item of the open list.
TEST_F(InspectorImGui, SampleComboDrawsASampleForEveryItem)
{
    static const char* names[] = {"None", "Solid", "Dashed", "Dotted"};
    int                current = 2;
    std::vector<int>   drawn;
    ImVec2             lo, hi;
    ImGuiIO&           io    = ImGui::GetIO();
    auto               frame = [&]()
    {
        drawn.clear();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 400));
        ImGui::Begin("combo_test", nullptr, ImGuiWindowFlags_NoDecoration);
        widgets::combo_field_with_samples(
            "Line Style",
            current,
            names,
            4,
            [&](ImDrawList*, const ImVec2&, const ImVec2&, int i, unsigned int)
            { drawn.push_back(i); });
        lo = ImGui::GetItemRectMin();
        hi = ImGui::GetItemRectMax();
        ImGui::End();
        ImGui::Render();
    };
    frame();
    frame();
    EXPECT_EQ(drawn, std::vector<int>({2})) << "closed box: the current item's sample";

    io.AddMousePosEvent((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    frame();
    std::sort(drawn.begin(), drawn.end());
    EXPECT_EQ(drawn, std::vector<int>({0, 1, 2, 2, 3})) << "open list: every item";
}

// QA S4-26: on the Data tab's highlighted row the greyed row number fell to
// ~2.5:1 on the accent tint.  It is drawn in the values' text colour there.
TEST_F(InspectorImGui, HighlightedDataRowNumberIsNotGreyed)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    auto&              s  = ax.line(x, x).label("temp_c");

    // Vertices drawn in the greyed (TextDisabled) colour.
    auto greyed = [&](ui::DataEditor& editor)
    {
        int n = 0;
        for (int i = 0; i < 3; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 2000));
            ImGui::Begin("data_test");
            editor.draw(fig);
            ImGui::End();
            const ImU32 grey = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            n                = 0;
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
                if (w->Active && w->DrawList)
                    for (const ImDrawVert& v : w->DrawList->VtxBuffer)
                        n += (v.col == grey);
            ImGui::Render();
        }
        return n;
    };
    ui::DataEditor plain;
    ui::DataEditor highlighted;
    highlighted.set_highlighted_point(&s, 2);
    EXPECT_LT(greyed(highlighted), greyed(plain));
}

// The Add Horizontal / Vertical Line dialogs take the typed value with the Add
// button as with Enter.  The field used to write it on Enter only, so Add drew
// the line at the default value.
TEST_F(InspectorImGui, ReferenceLineDialogTakesTheTypedValue)
{
    using Mode = ui::PlotOverlayDialog::Mode;
    for (const Mode mode : {Mode::HorizontalLine, Mode::VerticalLine})
        for (const bool enter : {false, true})
        {
            SCOPED_TRACE(enter ? "Enter" : "Add button");
            Figure fig;
            auto&  ax = fig.subplot(1, 1, 1);
            ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
            ui::PlotOverlayDialog d;
            d.open(&fig, &ax, mode);
            ImGuiIO& io    = ImGui::GetIO();
            auto     frame = [&]
            {
                ImGui::NewFrame();
                d.draw();
                ImGui::Render();
            };
            io.AddMousePosEvent(-1.0f, -1.0f);
            ImGui::NewFrame();   // without the dialog: it appears again
            ImGui::Render();
            for (int i = 0; i < 3; ++i)
                frame();   // the field takes the focus, its text selected
            for (const char c : {'7', '.', '5'})
                io.AddInputCharacter(static_cast<unsigned int>(c));
            for (int i = 0; i < 4; ++i)
                frame();
            ASSERT_EQ(ax.series().size(), 1u);
            if (enter)
            {
                io.AddKeyEvent(ImGuiKey_Enter, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Enter, false);
                frame();
            }
            else
            {
                ImGuiWindow* w = ImGui::FindWindowByName(
                    mode == Mode::HorizontalLine ? "Add Horizontal Line" : "Add Vertical Line");
                ASSERT_NE(w, nullptr);
                // The buttons are the last row, Add at the right.
                const ImGuiStyle& style = ImGui::GetStyle();
                const float       x     = w->Pos.x + w->Size.x - style.WindowPadding.x - 20.0f;
                const float       y     = w->Pos.y + w->Size.y - style.WindowPadding.y - 5.0f;
                io.AddMousePosEvent(x, y);
                frame();
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
            }
            EXPECT_FALSE(d.is_open());
            ASSERT_EQ(ax.series().size(), 2u);
            const auto* line = dynamic_cast<const LineSeries*>(ax.series()[1].get());
            ASSERT_NE(line, nullptr);
            if (mode == Mode::HorizontalLine)
                EXPECT_DOUBLE_EQ(line->y_offset() + line->y_data()[0], 7.5);
            else
                EXPECT_DOUBLE_EQ(line->x_offset() + line->x_data()[0], 7.5);
        }
}

#endif   // SPECTRA_TEST_IMGUI_INSPECTOR

// T5: the dialog holds its axes as a live pointer.  Destroying the axes while
// the dialog is open makes draw() close it instead of dereferencing the dead
// handle (no ImGui context needed: draw() returns before any ImGui call).
TEST(PlotOverlayDialogClosesWhenAxesDestroyed, DrawAfterAxesDestroyed)
{
    Figure                fig;
    auto&                 ax = fig.subplot(1, 1, 1);
    ui::PlotOverlayDialog d;
    d.open(&fig, &ax, ui::PlotOverlayDialog::Mode::HorizontalLine);
    EXPECT_TRUE(d.is_open());
    fig.axes_mut().clear();
    d.draw();
    EXPECT_FALSE(d.is_open());
}
