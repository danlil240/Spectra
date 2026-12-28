// The plot's context menu and the pointer: the wheel over an open menu goes to
// the menu only, one right-click on a line selects it and opens its menu, and
// a move off a window onto the plot shows the hover tooltip.
// Needs a Vulkan device for ImGuiIntegration.

#include <algorithm>
#include <gtest/gtest.h>
#include <vector>

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/figure.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "render/vulkan/vk_backend.hpp"
    #include "ui/app/pointer_move_replay.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/input/input.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;

namespace
{

// One plot (a flat line at y = 0, across the middle of the axes, y = 180 on
// screen) in the
// headless UI, with the input handler and data layer the app wires in.
class ContextMenuInputGpu : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!backend_.init(true))
            GTEST_SKIP() << "No Vulkan device";
        ASSERT_TRUE(backend_.create_offscreen_framebuffer(800, 600));
        ui::ThemeManager::set_current(&tm_);
        tm_.ensure_initialized();

        axes_ = &fig_.subplot(1, 1, 1);
        std::vector<float> x(101), y(101, 0.0f);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = 0.1f * static_cast<float>(i);
        line_ = &axes_->line(x, y);
        axes_->xlim(0.0, 10.0);
        axes_->ylim(-1.0, 1.0);
        axes_->set_viewport(Rect{100.0f, 50.0f, 600.0f, 260.0f});

        // The app's commands behind the axes menu's rows (they do nothing here).
        for (const char* id : {"view.autofit",
                               "view.reset",
                               "view.back",
                               "view.forward",
                               "view.toggle_grid",
                               "view.toggle_legend",
                               "view.toggle_crosshair",
                               "view.toggle_compare_at_x",
                               "axes.toggle_x_datetime",
                               "figure.add_subplot_below",
                               "figure.add_subplot_right",
                               "file.copy_to_clipboard",
                               "file.export_png",
                               "file.export_svg",
                               "file.export_pdf"})
            commands_.register_command(id, id, [] {});

        ui_ = std::make_unique<ImGuiIntegration>();
        ui_->set_theme_manager(&tm_);
        ui_->set_command_registry(&commands_);
        ASSERT_TRUE(ui_->init_headless(backend_, 800, 600));
        input_.set_figure(&fig_);
        ui_->set_input_handler(&input_);
        ui_->set_data_interaction(&di_);
        ui_->set_series_context_menu();
        ready_ = true;
    }

    void TearDown() override
    {
        ui_.reset();
        ui::ThemeManager::set_current(nullptr);
        if (ready_)
            backend_.shutdown();
    }

    // One frame with the pointer at (mx, my), as the app runs it: the UI,
    // then the plot's pointer state.  The plot is never told where the
    // pointer is (its moves were dropped while a window was under it), only
    // ImGui is.
    void frame(float mx, float my, bool right_down = false, float wheel = 0.0f)
    {
        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w     = w_;
        fi.display_h     = h_;
        fi.mouse_x       = mx;
        fi.mouse_y       = my;
        fi.mouse_down[0] = left_down_;
        fi.mouse_down[1] = right_down;
        fi.mouse_wheel   = wheel;
        ui_->new_frame_headless(fi);
        ui_->build_ui(fig_);
        ImGui::EndFrame();
        di_.update(CursorReadout{}, fig_);
    }

    void right_click(float mx, float my)
    {
        frame(mx, my);
        frame(mx, my);
        frame(mx, my, true);
        for (int i = 0; i < 4; ++i)   // the menu sizes itself
            frame(mx, my);
    }

    static int          open_popups() { return ImGui::GetCurrentContext()->OpenPopupStack.Size; }
    static ImGuiWindow* popup(int i)
    {
        return ImGui::GetCurrentContext()->OpenPopupStack[i].Window;
    }

    VulkanBackend                     backend_;
    ui::ThemeManager                  tm_;
    CommandRegistry                   commands_;
    Figure                            fig_{FigureConfig{.width = 800, .height = 600}};
    Axes*                             axes_ = nullptr;
    Series*                           line_ = nullptr;
    InputHandler                      input_;
    DataInteraction                   di_;
    std::unique_ptr<ImGuiIntegration> ui_;
    bool                              ready_     = false;
    bool                              left_down_ = false;
    float                             w_         = 800.0f;
    float                             h_         = 600.0f;
};

}   // namespace

// The wheel over the plot's menu, tall enough to scroll, while one of its
// submenus is open: the rows move under the still pointer, the submenu's row
// scrolls away and the pointer rests on a gap between rows.  ImGui reports
// the menu as not hovered then (its submenu has the focus), and the wheel
// scrolled the menu and zoomed the plot under it.
TEST_F(ContextMenuInputGpu, WheelOverAScrollingMenuGoesOnlyToTheMenu)
{
    h_ = 360.0f;                   // a short window: the axes menu scrolls
    right_click(250.0f, 160.0f);   // empty plot area: the axes menu
    ASSERT_EQ(open_popups(), 1) << "the right-click did not open the axes menu";
    ImGuiWindow* menu = popup(0);
    ASSERT_NE(menu, nullptr);
    ASSERT_GT(menu->ScrollMax.y, 0.0f) << "the menu does not scroll";

    // Hover down the menu, over the plot (above it, the menu is outside the
    // plot and owns the pointer anyway), until a row opens its submenu.
    const Rect  canvas = ui_->get_layout_manager().canvas_rect();
    const float x      = menu->Pos.x + menu->Size.x * 0.5f;
    float       sy     = -1.0f;
    for (float y = std::max(menu->InnerRect.Min.y, canvas.y) + 2.0f;
         y < menu->InnerRect.Max.y && sy < 0.0f;
         y += 4.0f)
    {
        for (int i = 0; i < 4; ++i)
            frame(x, y);
        if (open_popups() >= 2)
            sy = y;
    }
    ASSERT_GE(sy, 0.0f) << "no submenu opened while hovering the menu";

    // The wheel there, a notch at a time, routed as the window's scroll
    // callback does: to the plot only when the UI does not want the mouse.
    const AxisLimits xl     = axes_->x_limits();
    const AxisLimits yl     = axes_->y_limits();
    int              leaked = 0;
    for (int i = 0; i < 30; ++i)
    {
        if (!ui_->wants_capture_mouse())
        {
            ++leaked;
            input_.on_scroll(0.0, -1.0, x, sy);
        }
        frame(x, sy, false, -1.0f);
        frame(x, sy);
    }
    EXPECT_GT(menu->Scroll.y, 0.0f) << "the menu did not scroll";
    EXPECT_EQ(leaked, 0) << "wheel notches that also went to the plot";
    EXPECT_EQ(axes_->x_limits().min, xl.min);
    EXPECT_EQ(axes_->x_limits().max, xl.max);
    EXPECT_EQ(axes_->y_limits().min, yl.min);
    EXPECT_EQ(axes_->y_limits().max, yl.max);
}

// The pointer jumped onto the line from a window (a dialog's button, the
// legend, a menu): the move was ImGui's, so the plot had not looked for the
// line under it.  The right-click opened the plain axes menu and left the
// line unselected; a second right-click was needed.
TEST_F(ContextMenuInputGpu, OneRightClickOnALineSelectsItAndOpensItsMenu)
{
    right_click(400.0f, 180.0f);   // on the line
    ASSERT_EQ(open_popups(), 1) << "no menu opened";
    EXPECT_TRUE(ui_->selection_context().is_selected(line_))
        << "the right-click did not select the line under it";
}

// With a menu open, a right-click on a line elsewhere only closed the menu;
// a second right-click opened the line's.  As in any desktop app, the one
// right-click now closes the open menu and opens the one for the line.
TEST_F(ContextMenuInputGpu, RightClickOnALineWhileAMenuIsOpenOpensItsMenu)
{
    right_click(560.0f, 100.0f);   // empty plot area: the axes menu
    ASSERT_EQ(open_popups(), 1) << "the right-click did not open the axes menu";
    ImGuiWindow* first = popup(0);
    ASSERT_FALSE(ui_->selection_context().is_selected(line_));
    ASSERT_FALSE(first->Rect().Contains(ImVec2(200.0f, 180.0f)));

    right_click(200.0f, 180.0f);   // on the line, off the menu
    ASSERT_EQ(open_popups(), 1) << "the menu closed and no other opened";
    EXPECT_TRUE(ui_->selection_context().is_selected(line_));
    EXPECT_TRUE(popup(0)->Rect().Contains(ImVec2(201.0f, 181.0f)))
        << "the menu did not move to the right-click";
}

// Copy Point Data on a sample of the line: each row puts its text on the clipboard.
TEST_F(ContextMenuInputGpu, CopyPointDataCopiesTheClickedSample)
{
    // The sample at x = 5, and a peak, so that it wins over the line beside it.
    std::vector<double> x{0.0, 5.0, 10.0}, y{0.0, 0.123456789012, 0.0};
    static_cast<LineSeries*>(line_)->set_x(x).set_y(y);

    const auto copied = [&](int row) -> std::string
    {
        ImGui::SetClipboardText("");
        right_click(400.0f, 164.0f);
        if (open_popups() != 1)
            return "(no menu)";
        // Copy Point Data is the first row of the menu that opens a submenu.
        ImGuiWindow* menu = popup(0);
        const float  mx   = menu->Pos.x + 30.0f;
        for (float my = menu->InnerRect.Min.y + 2.0f;
             my < menu->InnerRect.Max.y && open_popups() < 2;
             my += 4.0f)
            for (int i = 0; i < 4; ++i)
                frame(mx, my);
        if (open_popups() != 2)
            return "(no submenu)";
        ImGuiWindow* sub = popup(1);
        for (int i = 0; i < 4; ++i)   // the submenu sizes itself
            frame(sub->Pos.x + 20.0f, sub->Pos.y + 2.0f);
        // Rows X, Y and All, evenly spaced.
        const float sy = sub->Pos.y + sub->Size.y * (static_cast<float>(row) + 0.5f) / 3.0f;
        const float sx = sub->Pos.x + 20.0f;
        frame(sx, sy);
        frame(sx, sy);
        left_down_ = true;
        frame(sx, sy);
        left_down_ = false;
        for (int i = 0; i < 3; ++i)
            frame(sx, sy);
        EXPECT_EQ(open_popups(), 0) << "the menu stayed open";
        return ImGui::GetClipboardText();
    };
    EXPECT_EQ(copied(0), "5");
    EXPECT_EQ(copied(1), "0.123456789012");
    EXPECT_EQ(copied(2), "5\t0.123456789012");
}

// In Pan mode a series that the menu selected stayed selected: only Esc or the
// Select tool dropped it.  Now it is let go when the menu is left without a choice.
TEST_F(ContextMenuInputGpu, LeavingTheMenuDropsTheSelectionItMade)
{
    const auto& sel = ui_->selection_context();
    // Presses and releases, as the menu needs both.
    const auto left_click = [&](float x, float y)
    {
        frame(x, y);
        left_down_ = true;
        frame(x, y);
        left_down_ = false;
        frame(x, y);
        frame(x, y);
    };

    right_click(200.0f, 180.0f);   // on the line
    ASSERT_EQ(open_popups(), 1);
    ASSERT_TRUE(sel.is_selected(line_));
    ASSERT_FALSE(popup(0)->Rect().Contains(ImVec2(150.0f, 80.0f)));
    left_click(150.0f, 80.0f);
    ASSERT_EQ(open_popups(), 0);
    EXPECT_FALSE(sel.is_selected(line_)) << "still selected after a click beside the menu";

    // One that was selected before the menu opened stays.
    ASSERT_TRUE(ui_->select_only_series(fig_, line_));
    right_click(200.0f, 180.0f);
    ASSERT_EQ(open_popups(), 1);
    left_click(150.0f, 80.0f);
    ASSERT_EQ(open_popups(), 0);
    EXPECT_TRUE(sel.is_selected(line_));
    ui_->deselect_series();

    // The Select tool selects with either button.
    ui_->set_interaction_mode(ToolMode::Select);
    right_click(200.0f, 180.0f);
    ASSERT_EQ(open_popups(), 1);
    left_click(150.0f, 80.0f);
    ASSERT_EQ(open_popups(), 0);
    EXPECT_TRUE(sel.is_selected(line_));
}

// A chosen item may work on the selection, or show it (Style...): it stays.
TEST_F(ContextMenuInputGpu, AChosenMenuItemKeepsTheSelection)
{
    const auto& sel = ui_->selection_context();
    right_click(200.0f, 180.0f);
    ASSERT_EQ(open_popups(), 1);
    ASSERT_TRUE(sel.is_selected(line_));
    // The first row that does something: Hide.  A click on Copy Point Data above
    // it only opens the submenu.
    const ImRect menu = popup(0)->Rect();
    const float  x    = menu.GetCenter().x;
    for (float y = menu.Min.y + 4.0f; y < menu.Max.y && line_->visible(); y += 6.0f)
    {
        frame(x, y);
        frame(x, y);
        if (ImGui::GetCurrentContext()->HoveredId == 0)
            continue;
        left_down_ = true;
        frame(x, y);
        left_down_ = false;
        frame(x, y);
        frame(x, y);
    }
    ASSERT_FALSE(line_->visible()) << "the click did not choose Hide";
    ASSERT_EQ(open_popups(), 0);
    EXPECT_TRUE(sel.is_selected(line_));
}

// A click on the empty plot in Pan mode deselects, as with the Select tool; a
// drag, a click on a line and Shift keep the selection.
TEST_F(ContextMenuInputGpu, AClickOnTheEmptyPlotDeselectsInPanMode)
{
    di_.set_theme_manager(&tm_);
    input_.set_data_interaction(&di_);
    di_.set_on_series_deselected([this] { ui_->deselect_series(); });
    ASSERT_EQ(input_.tool_mode(), ToolMode::Pan);
    const auto& sel  = ui_->selection_context();
    const auto  drag = [&](float x0, float y0, float x1, float y1, int mods = 0)
    {
        frame(x0, y0);
        input_.on_mouse_move(x0, y0);
        di_.update(input_.cursor_readout(), fig_);
        input_.on_mouse_button(0, 1, mods, x0, y0);
        input_.on_mouse_move(x1, y1);
        input_.on_mouse_button(0, 0, mods, x1, y1);
    };
    constexpr int SHIFT = 0x0001;

    frame(1.0f, 599.0f);
    ASSERT_TRUE(ui_->select_only_series(fig_, line_));
    drag(400.0f, 180.0f, 400.0f, 180.0f);   // on the line: a data tip
    EXPECT_EQ(di_.markers().size(), 1u);
    EXPECT_TRUE(sel.is_selected(line_));
    drag(250.0f, 80.0f, 250.0f, 80.0f, SHIFT);
    EXPECT_TRUE(sel.is_selected(line_));
    drag(560.0f, 80.0f, 600.0f, 80.0f);
    EXPECT_TRUE(sel.is_selected(line_)) << "a pan deselected";
    drag(250.0f, 80.0f, 250.0f, 80.0f);
    EXPECT_FALSE(sel.is_selected(line_));
}

// The pointer jumped from a window (here the bar above the plot; in the app
// e.g. the CSV picker's Plot button) onto the line.  The window callback asks
// ImGui whether it wants the mouse before ImGui has seen the new position, so
// it drops the move and the plot never hears of it: no hover tooltip until the
// next move.  The frame replays the dropped move once ImGui lets go.
TEST_F(ContextMenuInputGpu, HoverTooltipFollowsTheFirstMoveOffAWindow)
{
    const Rect canvas = ui_->get_layout_manager().canvas_rect();
    ASSERT_GT(canvas.y, 4.0f) << "no window above the plot to come from";
    const float wx = 400.0f, wy = canvas.y * 0.5f;   // over the bar above the plot
    for (int i = 0; i < 3; ++i)
        frame(wx, wy);
    ASSERT_TRUE(ui_->wants_capture_mouse()) << "the bar above the plot does not own the pointer";

    // The jump onto the line, as the window's cursor callback routes it: ImGui
    // still judges hover from the last frame, so the move is dropped.
    const float lx = 400.0f, ly = 180.0f;
    bool        pending = false;
    if (ui_->wants_capture_mouse())
        pending = true;
    else
        input_.on_mouse_move(lx, ly);
    ASSERT_TRUE(pending) << "the move reached the plot: nothing to replay";

    frame(lx, ly);   // ImGui sees the pointer on the plot now
    di_.update(input_.cursor_readout(), fig_);
    EXPECT_FALSE(di_.nearest_point().found) << "the plot knew where the pointer was without a move";

    EXPECT_TRUE(replay_pending_pointer_move(pending, lx, ly, false, *ui_, input_));
    EXPECT_FALSE(pending);
    di_.update(input_.cursor_readout(), fig_);
    EXPECT_TRUE(input_.cursor_readout().valid);
    EXPECT_TRUE(di_.nearest_point().found) << "no hover tooltip for the line under the pointer";
    EXPECT_EQ(di_.nearest_point().series, line_);
}

// A text field that has the focus takes the keys, not the pointer over the plot:
// the wheel zooms, and the press that ends the text is the plot's too.  With the
// Annotate tool that press places the next note.
TEST_F(ContextMenuInputGpu, APlotWorksWhileATextFieldHasTheFocus)
{
    di_.set_theme_manager(&tm_);
    input_.set_data_interaction(&di_);
    input_.set_tool_mode(ToolMode::Annotate);
    const auto at = [&](float x, float y)
    {
        frame(x, y);
        frame(x, y);
        if (!ui_->wants_capture_mouse())
            input_.on_mouse_move(x, y);
        di_.update(input_.cursor_readout(), fig_);
    };
    // As the window's button callback routes them.
    const auto click = [&](float x, float y)
    {
        at(x, y);
        if (!ui_->wants_capture_mouse())
            input_.on_mouse_button(0, 1, 0, x, y);
        left_down_ = true;
        frame(x, y);
        di_.update(input_.cursor_readout(), fig_);
        left_down_ = false;
        input_.on_mouse_button(0, 0, 0, x, y);
        frame(x, y);
    };
    const auto type = [&](const char* text)
    {
        frame(720.0f, 500.0f);
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(720.0f, 500.0f);
        frame(720.0f, 500.0f);
    };
    const auto& notes = di_.annotations().annotations();

    click(600.0f, 100.0f);
    ASSERT_EQ(notes.size(), 1u);
    click(250.0f, 150.0f);   // the empty one goes
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_NEAR(notes[0].data_x, 2.5, 0.01);
    ASSERT_TRUE(notes[0].editing);
    type("first");
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);

    at(600.0f, 250.0f);
    EXPECT_FALSE(ui_->wants_capture_mouse());
    EXPECT_FALSE(ui_->wants_capture_mouse_at(600.0f, 250.0f));
    ASSERT_TRUE(ImGui::GetIO().WantTextInput) << "the pointer took the focus away";

    click(600.0f, 250.0f);
    ASSERT_EQ(notes.size(), 2u) << "the click only ended the first note";
    EXPECT_EQ(notes[0].text, "first");
    type("second");
    EXPECT_TRUE(notes[1].editing);

    // Text being selected with the mouse keeps the pointer, also over the plot.
    const ImGuiWindow* box = ImGui::GetCurrentContext()->ActiveIdWindow;
    ASSERT_NE(box, nullptr);
    const ImVec2 in = box->Rect().GetCenter();
    frame(in.x, in.y);
    left_down_ = true;
    frame(in.x, in.y);
    frame(250.0f, 250.0f);
    EXPECT_TRUE(ui_->wants_capture_mouse());
    EXPECT_TRUE(ui_->wants_capture_mouse_at(250.0f, 250.0f));
}

// A double-click on a legend entry (only this series, or all again) is one undo
// step, from what was shown before it.
TEST_F(ContextMenuInputGpu, ALegendDoubleClickIsOneUndoStep)
{
    di_.set_theme_manager(&tm_);
    UndoManager      undo;
    series_ops::Host host;
    host.figure_ids = [] { return std::vector<FigureId>{1}; };
    host.figure     = [this](FigureId id) { return id == 1 ? &fig_ : nullptr; };
    host.undo       = &undo;
    ui_->set_series_ops_host(host);
    line_->label("a");
    std::vector<float> x = {0.0f, 10.0f};
    for (const char* name : {"b", "c"})
        axes_->line(x, x).label(name);
    const auto shown = [this]
    {
        std::string s;
        for (const auto& series : axes_->series())
            if (series->visible())
                s += series->label();
        return s;
    };
    frame(1.0f, 599.0f);
    frame(1.0f, 599.0f);
    const std::string  name = di_.legend().window_name(reinterpret_cast<uintptr_t>(&fig_), 0);
    const ImGuiWindow* card = ImGui::FindWindowByName(name.c_str());
    ASSERT_NE(card, nullptr);
    const ImVec2 b            = card->Rect().GetCenter();   // the second of three rows
    const auto   double_click = [&]
    {
        for (int i = 0; i < 60; ++i)
            frame(b.x, b.y);
        for (int i = 0; i < 2; ++i)
        {
            left_down_ = true;
            frame(b.x, b.y);
            left_down_ = false;
            frame(b.x, b.y);
        }
    };

    double_click();
    EXPECT_EQ(shown(), "b");
    double_click();
    EXPECT_EQ(shown(), "abc");
    EXPECT_EQ(undo.undo_count(), 2u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(shown(), "b");
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(shown(), "abc");
}

TEST_F(ContextMenuInputGpu, TheWheelScrollsThePageOverItsScrollbar)
{
    frame(1.0f, 1.0f);   // the layout
    const Rect canvas = ui_->get_layout_manager().canvas_rect();
    fig_.set_content_height(canvas.h + 300.0f);
    const float x = canvas.x + canvas.w - 8.0f, y = canvas.y + canvas.h * 0.25f;
    for (int i = 0; i < 3; ++i)
        frame(x, y);
    ASSERT_FLOAT_EQ(fig_.scroll_offset_y(), 0.0f);
    frame(x, y, false, -2.0f);
    EXPECT_FLOAT_EQ(fig_.scroll_offset_y(), 80.0f);
    frame(canvas.x + canvas.w * 0.5f, y, false, -2.0f);
    EXPECT_FLOAT_EQ(fig_.scroll_offset_y(), 80.0f);
}

// Shift and a box add to the selection, as Shift and a click do.
TEST_F(ContextMenuInputGpu, AShiftBoxAddsToTheSelection)
{
    std::vector<float> x     = {0.0f, 10.0f};
    Series*            other = &axes_->line(x, x);
    const auto         box   = [&](std::vector<Series*> hits)
    {
        std::vector<DataInteraction::RectSelectedEntry> entries;
        for (Series* s : hits)
            entries.push_back({&fig_, axes_, 0, s, 0});
        ui_->select_series_in_rect(entries);
    };
    const auto& sel = ui_->selection_context();
    frame(1.0f, 599.0f);
    box({line_});
    ASSERT_TRUE(sel.is_selected(line_));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    frame(1.0f, 599.0f);
    box({other});
    EXPECT_TRUE(sel.is_selected(line_));
    EXPECT_TRUE(sel.is_selected(other));
    box({});
    EXPECT_EQ(sel.selected_count(), 2u);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    frame(1.0f, 599.0f);
    box({other});
    EXPECT_FALSE(sel.is_selected(line_));
}

// On a 3D plot every drag orbits: the tools that need a 2D one are dimmed.
TEST_F(ContextMenuInputGpu, ToolsFor2DPlotsAreDimmedInA3DFigure)
{
    const auto tools = [this](bool dimmed, bool active)
    {
        ui::shell::SpectraNavRail       rail(ui_.get(), nullptr);
        std::vector<ui::shell::NavItem> items;
        rail.build_items(items);
        std::string out;
        for (const auto& item : items)
            if (item.tool_mode && (!dimmed || item.dimmed) && (!active || item.is_active()))
                out += item.label + " ";
        return out;
    };
    ui_->set_interaction_mode(ToolMode::Measure);
    frame(1.0f, 599.0f);
    EXPECT_EQ(tools(true, false), "");
    EXPECT_EQ(tools(false, true), "Measure ");

    // Next to a 2D plot they stay, also when the pointer comes from the 3D one.
    Axes3D& ax3d = fig_.subplot3d(1, 2, 2);
    input_.set_active_axes_base(&ax3d);
    frame(1.0f, 599.0f);
    EXPECT_TRUE(ui_->plot_is_3d());
    EXPECT_EQ(tools(true, false), "");
    EXPECT_EQ(tools(false, true), "Measure ");

    // An empty 2D slot is no plot.
    fig_.axes_mut()[0].reset();
    frame(1.0f, 599.0f);
    EXPECT_EQ(tools(true, false), "Select Zoom Measure Cursors Annotate ROI ");
    EXPECT_EQ(tools(false, true), "Pan ");
}

// While a window keeps the pointer, the dropped move waits.
TEST_F(ContextMenuInputGpu, DroppedMoveWaitsWhileAWindowHasThePointer)
{
    const Rect  canvas = ui_->get_layout_manager().canvas_rect();
    const float wx = 400.0f, wy = canvas.y * 0.5f;
    for (int i = 0; i < 3; ++i)
        frame(wx, wy);
    bool pending = true;
    EXPECT_FALSE(replay_pending_pointer_move(pending, wx, wy, false, *ui_, input_));
    EXPECT_TRUE(pending);
    EXPECT_FALSE(input_.cursor_readout().valid);
    // The command palette keeps it too.
    frame(400.0f, 180.0f);
    EXPECT_FALSE(replay_pending_pointer_move(pending, 400.0, 180.0, true, *ui_, input_));
    EXPECT_TRUE(pending);
}

#endif   // SPECTRA_USE_IMGUI
