// Canvas overlays (split-pane outlines, splitters, rubber bands, ...) draw
// above the canvas-level windows but below floating panels, menus, modals and
// tooltips.

#include <gtest/gtest.h>

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)

    #include <imgui.h>
    #include <imgui_internal.h>

    #include <algorithm>
    #include <spectra/figure.hpp>

    #include "ui/input/box_zoom_overlay.hpp"
    #include "ui/input/input.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/legend_interaction.hpp"
    #include "ui/theme/theme.hpp"

namespace
{

constexpr ImGuiWindowFlags k_canvas_flags =
    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
    | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing;

class CanvasOverlayLayerTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1000.0f, 700.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    }

    void TearDown() override { ImGui::DestroyContext(); }

    // One frame shaped like the app's: a canvas-level pane header, the
    // canvas overlays, then a floating panel and (optionally) a modal.
    ImDrawList* run_frame(bool with_modal)
    {
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(100.0f, 100.0f));
        ImGui::SetNextWindowSize(ImVec2(400.0f, 30.0f));
        ImGui::Begin("##pane_header", nullptr, k_canvas_flags);
        ImGui::TextUnformatted("Figure 1");
        ImGui::End();

        ImDrawList* layer_dl = spectra::ui::canvas_overlay_draw_list();
        layer_dl->AddRect(ImVec2(500.0f, 100.0f), ImVec2(900.0f, 600.0f), IM_COL32_WHITE);

        ImGui::SetNextWindowPos(ImVec2(300.0f, 200.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
        ImGui::Begin("Floating panel");
        ImGui::TextUnformatted("panel");
        ImGui::End();

        if (with_modal)
        {
            // Modals need a window to open from.
            ImGui::Begin("##popup_host", nullptr, k_canvas_flags | ImGuiWindowFlags_NoBackground);
            ImGui::OpenPopup("Settings##modal");
            ImGui::SetNextWindowSize(ImVec2(400.0f, 300.0f));
            if (ImGui::BeginPopupModal("Settings##modal"))
            {
                ImGui::TextUnformatted("settings");
                ImGui::EndPopup();
            }
            ImGui::End();
        }

        ImGui::Render();
        return layer_dl;
    }

    static int draw_list_index(ImDrawList* dl)
    {
        ImDrawData* data = ImGui::GetDrawData();
        for (int i = 0; i < data->CmdListsCount; ++i)
            if (data->CmdLists[i] == dl)
                return i;
        return -1;
    }

    static int draw_list_index(const char* window_name)
    {
        ImGuiWindow* w = ImGui::FindWindowByName(window_name);
        return w ? draw_list_index(w->DrawList) : -1;
    }
};

}   // namespace

TEST_F(CanvasOverlayLayerTest, DrawsAbovePaneHeadersAndBelowFloatingPanels)
{
    for (int frame = 0; frame < 3; ++frame)
    {
        ImDrawList* layer = run_frame(false);
        const int   idx   = draw_list_index(layer);
        ASSERT_GE(idx, 0) << "frame " << frame;
        EXPECT_GT(idx, draw_list_index("##pane_header")) << "frame " << frame;
        EXPECT_LT(idx, draw_list_index("Floating panel")) << "frame " << frame;
    }
}

TEST_F(CanvasOverlayLayerTest, DrawsBelowModals)
{
    for (int frame = 0; frame < 3; ++frame)
    {
        ImDrawList* layer = run_frame(true);
        const int   idx   = draw_list_index(layer);
        ASSERT_GE(idx, 0) << "frame " << frame;
        // A popup's first frame is hidden while ImGui measures it.
        if (frame == 0)
            continue;
        const int modal = draw_list_index("Settings##modal");
        ASSERT_GE(modal, 0) << "frame " << frame;
        EXPECT_LT(idx, modal) << "frame " << frame;
    }
}

TEST_F(CanvasOverlayLayerTest, NeverUsesTheForegroundDrawList)
{
    run_frame(false);
    ImGui::NewFrame();
    ImDrawList* layer = spectra::ui::canvas_overlay_draw_list();
    EXPECT_NE(layer, ImGui::GetForegroundDrawList());
    EXPECT_EQ(layer, spectra::ui::canvas_overlay_draw_list());
    ImGui::Render();
}

// Pane tabs and splitters test the raw mouse position: not through a panel or
// a dialog above them.
TEST_F(CanvasOverlayLayerTest, CanvasPointerIsBlockedByPanelsAndModals)
{
    const auto pointer_at = [&](float x, float y, bool with_modal)
    {
        ImGui::GetIO().AddMousePosEvent(x, y);
        for (int i = 0; i < 3; ++i)
            run_frame(with_modal);
        ImGui::NewFrame();
        const bool free = spectra::ui::canvas_has_pointer();
        ImGui::Render();
        return free;
    };
    EXPECT_TRUE(pointer_at(800.0f, 600.0f, false));
    EXPECT_FALSE(pointer_at(400.0f, 300.0f, false));   // the floating panel
    EXPECT_FALSE(pointer_at(800.0f, 600.0f, true));    // beside the modal
}

// QA S3-04: the ROI stats popup (a canvas-level window created after the
// window the data tips draw into) is raised over the data tips, still below
// floating panels.
TEST_F(CanvasOverlayLayerTest, RaisedPlotPopupDrawsAboveTheOverlaysBelowPanels)
{
    for (int frame = 0; frame < 3; ++frame)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(1000.0f, 700.0f));
        ImGui::Begin("##overlay_host", nullptr, k_canvas_flags | ImGuiWindowFlags_NoBackground);
        ImGui::GetWindowDrawList()->AddRect(ImVec2(10, 10), ImVec2(50, 50), IM_COL32_WHITE);
        ImGui::End();
        ImDrawList* layer = spectra::ui::canvas_overlay_draw_list();
        layer->AddRect(ImVec2(500.0f, 100.0f), ImVec2(900.0f, 600.0f), IM_COL32_WHITE);

        ImGui::SetNextWindowPos(ImVec2(200.0f, 200.0f));
        ImGui::SetNextWindowSize(ImVec2(250.0f, 80.0f));
        ImGui::Begin("##region_stats", nullptr, k_canvas_flags);
        spectra::ui::raise_current_window_to_canvas_overlay();
        ImGui::TextUnformatted("12204 points");
        ImGui::End();

        ImGui::SetNextWindowPos(ImVec2(300.0f, 200.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
        ImGui::Begin("Floating panel");
        ImGui::TextUnformatted("panel");
        ImGui::End();
        ImGui::Render();

        const int popup = draw_list_index("##region_stats");
        ASSERT_GE(popup, 0) << "frame " << frame;
        ASSERT_GE(draw_list_index("##overlay_host"), 0) << "frame " << frame;
        EXPECT_GT(popup, draw_list_index("##overlay_host")) << "frame " << frame;
        EXPECT_GT(popup, draw_list_index(layer)) << "frame " << frame;
        EXPECT_LT(popup, draw_list_index("Floating panel")) << "frame " << frame;
    }
}

// A box of 8 pixels over most of the height zooms x only: it is drawn over the whole height
// and says so.
TEST_F(CanvasOverlayLayerTest, ANarrowZoomBoxShowsThatItZoomsXOnly)
{
    spectra::ui::ThemeManager themes;
    spectra::ui::ThemeManager::set_current(&themes);
    themes.ensure_initialized();
    spectra::Figure figure({.width = 1000, .height = 700});
    auto&           ax = figure.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);
    ax.ylim(0.0, 10.0);
    figure.compute_layout();
    const spectra::Rect vp = ax.viewport();

    spectra::InputHandler input;
    input.set_figure(&figure);
    input.set_active_axes(&ax);
    input.set_viewport(vp.x, vp.y, vp.w, vp.h);
    input.set_tool_mode(spectra::ToolMode::BoxZoom);
    const float x = vp.x + 0.5f * vp.w;
    input.on_mouse_button(0, 1, 0, x, vp.y + 0.05 * vp.h);
    input.on_mouse_move(x + 8.0, vp.y + 0.95 * vp.h);

    spectra::BoxZoomOverlay overlay;
    overlay.set_input_handler(&input);
    overlay.set_show_crosshair(false);
    overlay.update(1.0f);
    ImVec2     low;
    ImVec2     high;
    const auto vertices = [&](bool label)
    {
        overlay.set_show_dimensions(label);
        ImGui::NewFrame();
        ImDrawList* dl    = spectra::ui::canvas_overlay_draw_list();
        const int   first = dl->VtxBuffer.Size;
        overlay.draw(1000.0f, 700.0f);
        low  = ImVec2(1e9f, 1e9f);
        high = ImVec2(-1e9f, -1e9f);
        for (int i = first; i < dl->VtxBuffer.Size; ++i)
        {
            const ImVec2 p = dl->VtxBuffer[i].pos;
            low            = ImVec2(std::min(low.x, p.x), std::min(low.y, p.y));
            high           = ImVec2(std::max(high.x, p.x), std::max(high.y, p.y));
        }
        const int count = dl->VtxBuffer.Size - first;
        ImGui::Render();
        return count;
    };
    const int box = vertices(false);
    ASSERT_GT(box, 0);
    EXPECT_NEAR(low.x, x, 8.0f);
    EXPECT_NEAR(high.x, x + 8.0f, 8.0f);
    EXPECT_NEAR(low.y, vp.y, 8.0f);
    EXPECT_NEAR(high.y, vp.y + vp.h, 8.0f);
    EXPECT_GT(vertices(true), box) << "does not say what it zooms";
    spectra::ui::ThemeManager::set_current(nullptr);
}

// A page of plots that scrolls: the legend of a plot below the pane is not drawn,
// and one that is partly in view does not reach over the panel under the pane.
TEST_F(CanvasOverlayLayerTest, LegendsStayInsideThePaneOfTheirFigure)
{
    spectra::Figure    figure({.width = 1000, .height = 700});
    auto&              ax = figure.subplot(1, 1, 1);
    std::vector<float> x{0.0f, 1.0f, 2.0f};
    std::vector<float> y{0.0f, 1.0f, 0.0f};
    ax.line(x, y).label("roll");
    spectra::LegendConfig config = figure.legend();
    config.position              = spectra::LegendPosition::TopRight;
    spectra::ui::ThemeManager themes;
    themes.ensure_initialized();
    spectra::LegendInteraction legends;
    legends.set_theme_manager(&themes);
    const auto id = reinterpret_cast<uintptr_t>(&figure);

    const auto draw = [&](const spectra::Rect& pane, const spectra::Rect& plot)
    {
        ImGui::NewFrame();
        spectra::ui::set_figure_area(&figure, pane);
        legends.draw(ax, plot, 0, config, id);
        ImGui::Render();
        const std::string name = legends.window_name(id, 0);
        return name.empty() ? -1 : draw_list_index(name.c_str());
    };
    const spectra::Rect pane{0.0f, 40.0f, 1000.0f, 360.0f};
    ASSERT_GE(draw(pane, {100.0f, 100.0f, 600.0f, 200.0f}), 0);

    // The top edge of the legend is in view, the rest under the pane's bottom edge.
    const int partly = draw(pane, {100.0f, 380.0f, 600.0f, 200.0f});
    ASSERT_GE(partly, 0);
    for (const ImDrawCmd& cmd : ImGui::GetDrawData()->CmdLists[partly]->CmdBuffer)
        EXPECT_LE(cmd.ClipRect.w, 400.0f);

    EXPECT_EQ(draw(pane, {100.0f, 410.0f, 600.0f, 200.0f}), -1);
}

#else

TEST(CanvasOverlayLayerTest, SkippedWithoutImGui)
{
    GTEST_SKIP() << "ImGui not enabled";
}

#endif
