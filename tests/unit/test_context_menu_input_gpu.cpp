// The plot's context menu and the pointer: the wheel over an open menu goes to
// the menu only, and one right-click on a line selects it and opens its menu.
// Needs a Vulkan device for ImGuiIntegration.

#include <algorithm>
#include <gtest/gtest.h>
#include <vector>

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/figure.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "render/vulkan/vk_backend.hpp"
    #include "ui/commands/command_registry.hpp"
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
    bool                              ready_ = false;
    float                             w_     = 800.0f;
    float                             h_     = 600.0f;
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

#endif   // SPECTRA_USE_IMGUI
