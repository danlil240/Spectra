// Interaction fixes: tool commands / keys select the tool everywhere (ImGui
// owns it), Esc cancels the gesture in progress before closing the palette,
// keyboard and middle-button pan respect log axes and linked axes, and the
// plot cursor follows the tool.

#include <gtest/gtest.h>

#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "ui/input/input.hpp"
#include "ui/input/plot_cursor.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <spectra/figure_registry.hpp>

    #include "render/backend.hpp"
    #include "render/renderer.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/ops_undo.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/commands/y_axis_ops.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/annotation.hpp"
    #include "ui/overlay/live_status.hpp"
    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;

namespace
{
constexpr int kPress    = 1;
constexpr int kRelease  = 0;
constexpr int kLeft     = 0;
constexpr int kMiddle   = 2;
constexpr int kKeyEsc   = 256;
constexpr int kKeyZ     = 90;
constexpr int kKeyP     = 80;
constexpr int kKeyN     = 78;
constexpr int kKeyI     = 73;
constexpr int kKeyM     = 77;
constexpr int kKeyS     = 83;
constexpr int kKeyX     = 88;
constexpr int kKeyLeft  = 263;
constexpr int kKeyRight = 262;
constexpr int kKeySpace = 32;
constexpr int kNoMods   = 0;
constexpr int kCtrlMods = 0x0002;
}   // namespace

// ─── Plot cursor ────────────────────────────────────────────────────────────

TEST(PlotCursor, FollowsTheTool)
{
    EXPECT_EQ(plot_cursor_for(ToolMode::Pan, true, false), PlotCursor::OpenHand);
    EXPECT_EQ(plot_cursor_for(ToolMode::BoxZoom, true, false), PlotCursor::Crosshair);
    EXPECT_EQ(plot_cursor_for(ToolMode::Measure, true, false), PlotCursor::Crosshair);
    EXPECT_EQ(plot_cursor_for(ToolMode::ROI, true, false), PlotCursor::Crosshair);
    EXPECT_EQ(plot_cursor_for(ToolMode::Cursors, true, false), PlotCursor::Crosshair);
    EXPECT_EQ(plot_cursor_for(ToolMode::Annotate, true, false), PlotCursor::Text);
    EXPECT_EQ(plot_cursor_for(ToolMode::Select, true, false), PlotCursor::Default);
}

TEST(PlotCursor, DefaultOffThePlotGrabWhilePanning)
{
    EXPECT_EQ(plot_cursor_for(ToolMode::Pan, false, false), PlotCursor::Default);
    EXPECT_EQ(plot_cursor_for(ToolMode::Measure, false, false), PlotCursor::Default);
    // A pan drag keeps the grab cursor, even off the axes and in other tools
    // (middle-button pan).
    EXPECT_EQ(plot_cursor_for(ToolMode::Pan, false, true), PlotCursor::Grabbing);
    EXPECT_EQ(plot_cursor_for(ToolMode::Measure, true, true), PlotCursor::Grabbing);
}

TEST(PlotCursor, ToolCommandIds)
{
    EXPECT_STREQ(tool_command_id(ToolMode::Pan), "tool.pan");
    EXPECT_STREQ(tool_command_id(ToolMode::BoxZoom), "tool.box_zoom");
    EXPECT_STREQ(tool_command_id(ToolMode::Select), "tool.select");
    EXPECT_STREQ(tool_command_id(ToolMode::Measure), "tool.measure");
    EXPECT_STREQ(tool_command_id(ToolMode::Annotate), "tool.annotate");
    EXPECT_STREQ(tool_command_id(ToolMode::ROI), "tool.roi");
    EXPECT_STREQ(tool_command_id(ToolMode::Cursors), "tool.cursors");
}

// ─── InputHandler: Esc and middle-button pan ────────────────────────────────

namespace
{
class InputFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        fig_     = std::make_unique<Figure>(FigureConfig{800, 600});
        auto& ax = fig_->subplot(1, 1, 1);
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        fig_->compute_layout();
        handler_.set_figure(fig_.get());
        handler_.set_active_axes(&ax);
        const auto& vp = ax.viewport();
        handler_.set_viewport(vp.x, vp.y, vp.w, vp.h);
    }

    Axes&       axes() { return *fig_->axes()[0]; }
    const Rect& vp() { return axes().viewport(); }
    double      px(double fx) { return vp().x + vp().w * fx; }
    double      py(double fy) { return vp().y + vp().h * fy; }

    std::unique_ptr<Figure> fig_;
    InputHandler            handler_;
};
}   // namespace

TEST_F(InputFixture, EscCancelsCtrlBoxZoomInPanMode)
{
    handler_.set_tool_mode(ToolMode::Pan);
    handler_.on_mouse_button(kLeft, kPress, kCtrlMods, px(0.2), py(0.2));
    handler_.on_mouse_move(px(0.6), py(0.6));
    ASSERT_TRUE(handler_.box_zoom_rect().active);
    EXPECT_TRUE(handler_.has_active_gesture());

    handler_.on_key(kKeyEsc, kPress, kNoMods);
    EXPECT_FALSE(handler_.box_zoom_rect().active);
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);

    // Releasing the button afterwards must not zoom.
    handler_.on_mouse_button(kLeft, kRelease, kCtrlMods, px(0.6), py(0.6));
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
}

TEST_F(InputFixture, TheEdgeOfAnEventIsDraggedWithTheToolsThatLeaveItFree)
{
    UndoManager undo;
    handler_.set_undo_manager(&undo);
    MarkedRange event;
    event.start = 2.0;
    event.end   = 4.0;
    axes().marked_ranges({event});
    for (const ToolMode tool : {ToolMode::Pan, ToolMode::Select, ToolMode::ROI})
    {
        handler_.set_tool_mode(tool);
        handler_.on_mouse_move(px(0.4), py(0.5));
        EXPECT_TRUE(handler_.on_event_edge(&axes(), px(0.4), py(0.5)));
        handler_.on_mouse_button(kLeft, kPress, kNoMods, px(0.4), py(0.5));
        EXPECT_TRUE(handler_.is_event_edge_dragging());
        handler_.on_mouse_move(px(0.6), py(0.5));
        EXPECT_NEAR(axes().marked_ranges()[0].end, 6.0, 1e-6);
        // Esc puts it back.
        EXPECT_TRUE(handler_.cancel_active_gesture());
        EXPECT_EQ(axes().marked_ranges()[0].end, 4.0);
        handler_.on_mouse_button(kLeft, kRelease, kNoMods, px(0.6), py(0.5));
        EXPECT_FALSE(undo.can_undo());

        handler_.on_mouse_button(kLeft, kPress, kNoMods, px(0.4), py(0.5));
        handler_.on_mouse_move(px(0.6), py(0.5));
        handler_.on_mouse_button(kLeft, kRelease, kNoMods, px(0.6), py(0.5));
        EXPECT_NEAR(axes().marked_ranges()[0].end, 6.0, 1e-6);
        EXPECT_FALSE(handler_.has_active_gesture());
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(axes().marked_ranges()[0].end, 4.0);
        EXPECT_FALSE(undo.can_undo());
    }
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);   // nothing was panned

    // Beside it, and with a tool that needs the press.
    EXPECT_FALSE(handler_.on_event_edge(&axes(), px(0.3), py(0.5)));
    handler_.set_tool_mode(ToolMode::BoxZoom);
    EXPECT_FALSE(handler_.on_event_edge(&axes(), px(0.4), py(0.5)));
}

TEST_F(InputFixture, EscCancelsMeasureInProgressThenDismissesResult)
{
    handler_.set_tool_mode(ToolMode::Measure);

    // Two-click mode: first click placed, second pending -> in progress.
    handler_.on_mouse_button(kLeft, kPress, kNoMods, px(0.3), py(0.3));
    handler_.on_mouse_button(kLeft, kRelease, kNoMods, px(0.3), py(0.3));
    ASSERT_TRUE(handler_.has_measure_result());
    EXPECT_TRUE(handler_.has_active_gesture());
    EXPECT_TRUE(handler_.cancel_active_gesture());
    EXPECT_FALSE(handler_.has_measure_result());
    EXPECT_FALSE(handler_.has_active_gesture());

    // Finished measurement (drag): not a gesture, but Esc dismisses it.
    handler_.on_mouse_button(kLeft, kPress, kNoMods, px(0.2), py(0.2));
    handler_.on_mouse_move(px(0.7), py(0.7));
    handler_.on_mouse_button(kLeft, kRelease, kNoMods, px(0.7), py(0.7));
    ASSERT_TRUE(handler_.has_measure_result());
    EXPECT_FALSE(handler_.cancel_active_gesture());
    EXPECT_TRUE(handler_.has_measure_result());
    handler_.on_key(kKeyEsc, kPress, kNoMods);
    EXPECT_FALSE(handler_.has_measure_result());
}

TEST_F(InputFixture, EscDuringMeasureDragStopsTheDrag)
{
    handler_.set_tool_mode(ToolMode::Measure);
    handler_.on_mouse_button(kLeft, kPress, kNoMods, px(0.2), py(0.2));
    ASSERT_TRUE(handler_.is_measure_dragging());
    handler_.on_key(kKeyEsc, kPress, kNoMods);
    EXPECT_FALSE(handler_.is_measure_dragging());
    EXPECT_EQ(handler_.mode(), InteractionMode::Idle);
    handler_.on_mouse_button(kLeft, kRelease, kNoMods, px(0.7), py(0.7));
    EXPECT_FALSE(handler_.has_measure_result());
}

TEST_F(InputFixture, MiddlePanOnLogAxisStaysPositive)
{
    axes().yscale(ScaleType::Log10);
    axes().ylim(1.0, 1000.0);
    handler_.set_tool_mode(ToolMode::Select);

    // Drag up by a full viewport height: the view moves three decades down
    // (a linear shift of the old span would reach -998).
    handler_.on_mouse_button(kMiddle, kPress, kNoMods, px(0.5), py(0.9));
    handler_.on_mouse_move(px(0.5), py(-0.1));
    const auto y = axes().y_limits();
    EXPECT_GT(y.min, 0.0);
    EXPECT_NEAR(y.min, 1e-3, 1e-6);
    EXPECT_NEAR(y.max, 1.0, 1e-6);
    handler_.on_mouse_button(kMiddle, kRelease, kNoMods, px(0.5), py(-0.1));
}

#ifdef SPECTRA_USE_IMGUI

TEST_F(InputFixture, MiddlePanPropagatesToLinkedAxes)
{
    auto& other = fig_->subplot(2, 1, 2);
    fig_->compute_layout();
    other.xlim(0.0, 10.0);
    AxisLinkManager links;
    links.link(&axes(), &other, LinkAxis::X);
    handler_.set_axis_link_manager(&links);

    handler_.on_mouse_button(kMiddle, kPress, kNoMods, px(0.5), py(0.5));
    handler_.on_mouse_move(px(0.4), py(0.5));   // drag left: view moves right
    EXPECT_GT(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(other.x_limits().min, axes().x_limits().min);
    EXPECT_DOUBLE_EQ(other.x_limits().max, axes().x_limits().max);
}

// ─── Full window UI context: commands, shortcuts, palette ───────────────────

namespace
{

// Backend that does nothing; enough to construct a Renderer / SessionRuntime.
class NullBackend : public Backend
{
   public:
    bool           init(bool) override { return true; }
    void           shutdown() override {}
    void           wait_idle() override {}
    bool           create_surface(void*) override { return true; }
    bool           create_swapchain(uint32_t, uint32_t) override { return true; }
    bool           recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool           create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }
    PipelineHandle create_pipeline(PipelineType) override { return PipelineHandle{1}; }
    BufferHandle   create_buffer(BufferUsage, size_t) override { return BufferHandle{1}; }
    void           destroy_buffer(BufferHandle) override {}
    void           upload_buffer(BufferHandle, const void*, size_t, size_t) override {}
    TextureHandle  create_texture(uint32_t, uint32_t, const uint8_t*) override
    {
        return TextureHandle{1};
    }
    void     destroy_texture(TextureHandle) override {}
    bool     begin_frame(FrameProfiler*) override { return true; }
    void     end_frame(FrameProfiler*) override {}
    void     begin_render_pass(const Color&) override {}
    void     end_render_pass() override {}
    void     bind_pipeline(PipelineHandle) override {}
    void     bind_buffer(BufferHandle, uint32_t) override {}
    void     bind_index_buffer(BufferHandle) override {}
    void     bind_texture(TextureHandle, uint32_t) override {}
    void     push_constants(const SeriesPushConstants&) override {}
    void     set_viewport(float, float, float, float) override {}
    void     set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void     set_line_width(float) override {}
    void     draw(uint32_t, uint32_t) override {}
    void     draw_instanced(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void     draw_indexed(uint32_t, uint32_t, int32_t) override {}
    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }
};

class WindowUiFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();
        renderer_ = std::make_unique<Renderer>(backend_, theme_mgr_);
        session_  = std::make_unique<SessionRuntime>(backend_, *renderer_, registry_);

        auto fig = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        fig->subplot(2, 1, 1);
        fig->subplot(2, 1, 2);
        fig->compute_layout();
        figure_     = fig.get();
        initial_id_ = registry_.register_figure(std::move(fig));

        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = initial_id_;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.create_imgui_integration = true;
        if (with_ops_undo())
            options.ops_undo = true;
        ui_ = build_window_ui_context(options);
        ASSERT_NE(ui_, nullptr);
        ASSERT_NE(ui_->imgui_ui, nullptr);
        active_figure_ = figure_;

        ui_->input_handler.set_figure(figure_);
        ui_->input_handler.set_active_axes(top());
    }

    // The app's undo mode (OpsUndo, ui/commands/ops_undo.hpp): structure
    // flips wait for the frame end.  OpsUndoUiFixture overrides it.
    virtual bool with_ops_undo() const { return false; }

    void TearDown() override
    {
        ui_.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    }

    Axes* top() { return figure_->axes()[0].get(); }
    Axes* bottom() { return figure_->axes()[1].get(); }

    bool press(int key, int mods = kNoMods) { return ui_->shortcut_mgr.on_key(key, kPress, mods); }

    // What the window loop does every frame.
    void frame_sync() { ui_->input_handler.set_tool_mode(ui_->imgui_ui->get_interaction_mode()); }

    NullBackend                      backend_;
    ui::ThemeManager                 theme_mgr_;
    FigureRegistry                   registry_;
    std::unique_ptr<Renderer>        renderer_;
    std::unique_ptr<SessionRuntime>  session_;
    std::unique_ptr<WindowUIContext> ui_;
    Figure*                          figure_           = nullptr;
    Figure*                          active_figure_    = nullptr;
    FigureId                         active_figure_id_ = INVALID_FIGURE_ID;
    FigureId                         initial_id_       = INVALID_FIGURE_ID;
};

class OpsUndoUiFixture : public WindowUiFixture
{
   protected:
    bool with_ops_undo() const override { return true; }
};

}   // namespace

// ─── Tool commands -> mode ───────────────────────────────────────────────────

TEST_F(WindowUiFixture, ToolKeysSelectTheToolAndSurviveTheFrameSync)
{
    struct Case
    {
        int      key;
        ToolMode mode;
    };
    const Case cases[] = {{kKeyZ, ToolMode::BoxZoom},
                          {kKeyM, ToolMode::Measure},
                          {kKeyS, ToolMode::Select},
                          {kKeyN, ToolMode::Annotate},
                          {kKeyI, ToolMode::ROI},
                          {kKeyX, ToolMode::Cursors},
                          {kKeyP, ToolMode::Pan}};
    for (const auto& c : cases)
    {
        ASSERT_TRUE(press(c.key)) << c.key;
        frame_sync();   // used to overwrite the tool with the stale rail mode
        EXPECT_EQ(ui_->imgui_ui->get_interaction_mode(), c.mode) << c.key;
        EXPECT_EQ(ui_->input_handler.tool_mode(), c.mode) << c.key;
    }
}

TEST_F(WindowUiFixture, PaletteToolCommandsDriveTheRailMode)
{
    EXPECT_TRUE(ui_->cmd_registry.execute("tool.measure"));
    EXPECT_EQ(ui_->imgui_ui->get_interaction_mode(), ToolMode::Measure);
    EXPECT_EQ(ui_->input_handler.tool_mode(), ToolMode::Measure);

    // And the rail (set_interaction_mode) drives the input handler directly.
    ui_->imgui_ui->set_interaction_mode(ToolMode::ROI);
    EXPECT_EQ(ui_->input_handler.tool_mode(), ToolMode::ROI);
}

TEST_F(WindowUiFixture, ArrowsMoveTheCursorOnlyWithItsTool)
{
    std::vector<float> x;
    for (int i = 0; i <= 10; ++i)
        x.push_back(static_cast<float>(i));
    top()->line(x, x);
    top()->xlim(0.0, 10.0);
    top()->ylim(0.0, 10.0);
    figure_->compute_layout();
    auto& input = ui_->input_handler;
    input.set_figure(figure_);
    ASSERT_TRUE(press(kKeyX));
    const Rect vp    = top()->viewport();
    const auto click = [&](double at)
    {
        const double sx = vp.x + vp.w * at / 10.0;
        const double sy = vp.y + vp.h * (1.0 - at / 10.0);
        input.on_mouse_button(kLeft, kPress, kNoMods, sx, sy);
        input.on_mouse_button(kLeft, kRelease, kNoMods, sx, sy);
    };
    EXPECT_FALSE(ui_->cmd_registry.find("view.zoom_to_cursors")->unavailable_reason().empty());
    click(2.0);
    click(6.0);
    const CursorPair* pair = ui_->data_interaction->cursors_of(*figure_);
    ASSERT_NE(pair, nullptr);
    ASSERT_TRUE(pair->both());

    EXPECT_TRUE(press(kKeyRight));
    EXPECT_DOUBLE_EQ(pair->b->x, 7.0);
    EXPECT_DOUBLE_EQ(top()->x_limits().min, 0.0);
    // With another tool they pan the view, and the cursors stay.
    ASSERT_TRUE(press(kKeyP));
    EXPECT_TRUE(press(kKeyLeft));
    EXPECT_DOUBLE_EQ(pair->b->x, 7.0);
    EXPECT_LT(top()->x_limits().min, 0.0);

    EXPECT_TRUE(ui_->cmd_registry.execute("view.zoom_to_cursors"));
    EXPECT_NEAR(top()->x_limits().min, 1.75, 1e-6);
    EXPECT_NEAR(top()->x_limits().max, 7.25, 1e-6);
    EXPECT_TRUE(ui_->cmd_registry.execute("view.clear_cursors"));
    EXPECT_EQ(ui_->data_interaction->cursors_of(*figure_), nullptr);
}

TEST_F(WindowUiFixture, TheKeysOfFindEvents)
{
    const auto& keys = ui_->shortcut_mgr;
    EXPECT_EQ(keys.command_for_shortcut(Shortcut::from_string("Ctrl+F")), "events.find");
    EXPECT_EQ(keys.command_for_shortcut(Shortcut::from_string("F3")), "events.next");
    EXPECT_EQ(keys.command_for_shortcut(Shortcut::from_string("Shift+F3")), "events.previous");
    const auto reason = [&](const char* id)
    { return ui_->cmd_registry.find(id)->unavailable_reason(); };
    EXPECT_FALSE(reason("events.next").empty());
    EXPECT_FALSE(reason("events.keep_range").empty());
    EXPECT_TRUE(ui_->cmd_registry.execute("events.find"));
    EXPECT_TRUE(ui_->imgui_ui->events_panel().is_open());
}

TEST_F(WindowUiFixture, ToolKeysDoNotCollideAndShowInTooltips)
{
    const auto& sm = ui_->shortcut_mgr;
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("N")), "tool.annotate");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("I")), "tool.roi");
    EXPECT_EQ(sm.command_for_shortcut(Shortcut::from_string("A")), "view.autofit");

    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("Pan", ToolMode::Pan), "Pan (P)");
    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("Zoom", ToolMode::BoxZoom), "Zoom (Z)");
    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("ROI", ToolMode::ROI), "ROI (I)");
    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("Annotate", ToolMode::Annotate), "Annotate (N)");
    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("Cursors", ToolMode::Cursors), "Cursors (X)");

    // Rebinding the key updates the tooltip; unbinding drops it.
    ui_->shortcut_mgr.unbind_command("tool.pan");
    EXPECT_EQ(ui_->imgui_ui->tool_tooltip("Pan", ToolMode::Pan), "Pan");
}

// ─── Esc ordering ────────────────────────────────────────────────────────────

TEST_F(WindowUiFixture, EscCancelsGestureBeforeClosingPaletteThenDismissesResults)
{
    auto&       input = ui_->input_handler;
    const auto& vp    = top()->viewport();
    const auto  xlim0 = top()->x_limits();
    const auto  at    = [&](double fx, double fy)
    { return std::pair{vp.x + vp.w * fx, vp.y + vp.h * fy}; };

    // A finished measurement, then a box-zoom drag in progress, with the
    // palette open.
    ASSERT_TRUE(press(kKeyM));
    auto [ax0, ay0] = at(0.2, 0.2);
    auto [ax1, ay1] = at(0.6, 0.6);
    input.on_mouse_button(kLeft, kPress, kNoMods, ax0, ay0);
    input.on_mouse_move(ax1, ay1);
    input.on_mouse_button(kLeft, kRelease, kNoMods, ax1, ay1);
    ASSERT_TRUE(input.has_measure_result());

    ASSERT_TRUE(press(kKeyZ));
    frame_sync();
    input.on_mouse_button(kLeft, kPress, kNoMods, ax0, ay0);
    input.on_mouse_move(ax1, ay1);
    ASSERT_TRUE(input.box_zoom_rect().active);
    ui_->cmd_palette.open();
    ASSERT_TRUE(ui_->cmd_palette.is_open());

    // Esc #1: the drag only.
    EXPECT_TRUE(press(kKeyEsc));
    EXPECT_FALSE(input.box_zoom_rect().active);
    EXPECT_EQ(input.mode(), InteractionMode::Idle);
    EXPECT_TRUE(ui_->cmd_palette.is_open());

    // Esc #2: the palette.
    EXPECT_TRUE(press(kKeyEsc));
    EXPECT_FALSE(ui_->cmd_palette.is_open());

    // Esc #3: the measurement left on screen (tool switched back to Measure:
    // leaving Measure keeps the result data, so check it is cleared by Esc).
    input.set_tool_mode(ToolMode::Measure);
    input.on_mouse_button(kLeft, kPress, kNoMods, ax0, ay0);
    input.on_mouse_move(ax1, ay1);
    input.on_mouse_button(kLeft, kRelease, kNoMods, ax1, ay1);
    ASSERT_TRUE(input.has_measure_result());
    EXPECT_TRUE(press(kKeyEsc));
    EXPECT_FALSE(input.has_measure_result());

    // The view never changed.
    EXPECT_DOUBLE_EQ(top()->x_limits().min, xlim0.min);
    EXPECT_DOUBLE_EQ(top()->x_limits().max, xlim0.max);
}

TEST_F(WindowUiFixture, EscCancelsRoiDragAndPendingAnnotation)
{
    auto&       input = ui_->input_handler;
    const auto& vp    = top()->viewport();

    ASSERT_TRUE(press(kKeyI));
    input.on_mouse_button(kLeft, kPress, kNoMods, vp.x + vp.w * 0.2, vp.y + vp.h * 0.2);
    input.on_mouse_move(vp.x + vp.w * 0.6, vp.y + vp.h * 0.6);
    ASSERT_TRUE(input.has_active_gesture());
    EXPECT_TRUE(press(kKeyEsc));
    EXPECT_FALSE(input.has_active_gesture());
    EXPECT_FALSE(ui_->data_interaction->has_region_selection());
    input.on_mouse_button(kLeft, kRelease, kNoMods, vp.x + vp.w * 0.6, vp.y + vp.h * 0.6);
    EXPECT_FALSE(ui_->data_interaction->has_region_selection());

    // Pending (empty) annotation being typed: Esc drops it.
    auto&        notes = ui_->data_interaction->annotations();
    const size_t i     = notes.add(1.0f, 1.0f, top());
    ASSERT_TRUE(notes.is_editing()) << "a new annotation starts in edit mode";
    (void)i;
    EXPECT_TRUE(press(kKeyEsc));
    EXPECT_FALSE(notes.is_editing());
    EXPECT_EQ(notes.count(), 0u);
}

TEST_F(WindowUiFixture, AnnotationDragCancelRestoresTheStartOffset)
{
    AnnotationManager mgr;
    const size_t      i              = mgr.add(1.0f, 2.0f, nullptr);
    const float       y0             = mgr.annotations()[i].offset_y;
    mgr.annotations_mut()[i].editing = false;
    mgr.begin_drag(i, 10.0f, 10.0f);
    mgr.update_drag(40.0f, 25.0f);
    EXPECT_FLOAT_EQ(mgr.annotations()[i].offset_x, 30.0f);
    mgr.cancel_drag();
    EXPECT_FALSE(mgr.is_dragging());
    EXPECT_FLOAT_EQ(mgr.annotations()[i].offset_x, 0.0f);
    EXPECT_FLOAT_EQ(mgr.annotations()[i].offset_y, y0);
}

// ─── Keyboard pan / zoom: log axes, linked axes, undo ───────────────────────

// 3D spike lines on a 2D figure showed nothing but added an undo step each
// time, so Ctrl+Z undid an invisible toggle (QA S6-22).  Without 3D axes the
// command now only says why; with them it still toggles and is undoable.
TEST_F(WindowUiFixture, SpikeLinesToggleOnA2DFigureChangesNothing)
{
    auto&        di    = *ui_->data_interaction;
    const bool   on    = di.spikes3d_active();
    const size_t undos = ui_->undo_mgr.undo_count();
    ASSERT_TRUE(ui_->cmd_registry.execute("view.toggle_spikes_3d"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.toggle_spikes_3d"));
    EXPECT_EQ(ui_->undo_mgr.undo_count(), undos);
    EXPECT_EQ(di.spikes3d_active(), on);
    ASSERT_FALSE(ui_->toasts.empty());
    EXPECT_EQ(ui_->toasts.toasts().back().title, "No 3D axes");

    Figure fig3d({.width = 400, .height = 300});
    fig3d.subplot3d(1, 1, 1);
    active_figure_ = &fig3d;
    ASSERT_TRUE(ui_->cmd_registry.execute("view.toggle_spikes_3d"));
    EXPECT_EQ(di.spikes3d_active(), !on);
    EXPECT_EQ(ui_->undo_mgr.undo_count(), undos + 1);
    active_figure_ = figure_;
}

TEST_F(WindowUiFixture, ArrowPanOnLogAxisNeverGoesNonPositive)
{
    top()->yscale(ScaleType::Log10);
    top()->ylim(1.0, 100.0);
    for (int i = 0; i < 40; ++i)
        ASSERT_TRUE(ui_->cmd_registry.execute("view.pan_down"));
    const auto y = top()->y_limits();
    EXPECT_GT(y.min, 0.0);
    // 40 steps of 10% of two decades = eight decades down, ratio kept.
    EXPECT_NEAR(std::log10(y.min), -8.0, 1e-6);
    EXPECT_NEAR(std::log10(y.max) - std::log10(y.min), 2.0, 1e-9);

    // +/- zoom on the log axis keeps it positive too.
    for (int i = 0; i < 10; ++i)
        ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_out"));
    EXPECT_GT(top()->y_limits().min, 0.0);
}

TEST_F(WindowUiFixture, ArrowPanAndZoomMoveLinkedAxesAndUndoTogether)
{
    top()->xlim(0.0, 10.0);
    bottom()->xlim(0.0, 10.0);
    bottom()->ylim(-1.0, 1.0);
    ui_->axis_link_mgr.link(top(), bottom(), LinkAxis::X);

    ASSERT_TRUE(ui_->cmd_registry.execute("view.pan_right"));
    EXPECT_NEAR(top()->x_limits().min, 1.0, 1e-9);
    EXPECT_NEAR(bottom()->x_limits().min, 1.0, 1e-9);
    EXPECT_NEAR(bottom()->x_limits().max, 11.0, 1e-9);
    EXPECT_DOUBLE_EQ(bottom()->y_limits().min, -1.0);   // only X is linked

    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    EXPECT_DOUBLE_EQ(bottom()->x_limits().min, top()->x_limits().min);
    EXPECT_DOUBLE_EQ(bottom()->x_limits().max, top()->x_limits().max);

    // Each keyboard step is one Back entry covering both axes; together
    // they are one undo step (a run of navigation).
    ASSERT_TRUE(ui_->cmd_registry.execute("view.back"));
    EXPECT_NEAR(bottom()->x_limits().min, 1.0, 1e-9);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.forward"));
    ASSERT_TRUE(ui_->undo_mgr.undo());
    EXPECT_NEAR(top()->x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(bottom()->x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(bottom()->x_limits().max, 10.0, 1e-9);
}

// S3-28: a figure fed by on_update() keeps its clock (the timeline) playing.
// Space must pause / resume following the newest samples, not freeze the
// clock (which stopped the data while the pill still said "Following", and
// the next Space could not start it again).
TEST_F(WindowUiFixture, SpacePausesAndResumesLiveFollowWhileTheClockRuns)
{
    auto& line = top()->line();
    for (int i = 0; i <= 20; ++i)
        line.append(static_cast<float>(i), 0.0f);
    top()->presented_buffer(5.0f);
    figure_->anim_.on_frame = [](Frame&) {};
    ui_->timeline_editor.play();
    ASSERT_TRUE(ui_->timeline_editor.is_playing());
    ASSERT_TRUE(top()->is_presented_buffer_following());

    ASSERT_TRUE(press(kKeySpace));
    EXPECT_FALSE(top()->is_presented_buffer_following());
    EXPECT_TRUE(ui_->timeline_editor.is_playing());   // data keeps coming
    const AxisLimits frozen = top()->x_limits();
    for (int i = 21; i <= 25; ++i)
        line.append(static_cast<float>(i), 0.0f);
    EXPECT_DOUBLE_EQ(top()->x_limits().max, frozen.max);

    ASSERT_TRUE(press(kKeySpace));
    EXPECT_TRUE(top()->is_presented_buffer_following());
    EXPECT_TRUE(ui_->timeline_editor.is_playing());
    EXPECT_DOUBLE_EQ(top()->x_limits().max, 25.0);
}

// QA S3-29: Pause and Stop in the Timeline panel stop the clock that makes the
// data, so the plot is not "Following" then, and Space starts it again.
TEST_F(WindowUiFixture, LiveDataOfAStoppedClockIsPaused)
{
    auto& line = top()->line();
    for (int i = 0; i <= 20; ++i)
        line.append(static_cast<float>(i), 0.0f);
    top()->presented_buffer(5.0f);
    figure_->anim_.on_frame = [](Frame&) {};
    ui_->timeline_editor.play();
    EXPECT_EQ(ui::live_pill_label(ui::live_status(*figure_, &ui_->timeline_editor)), "Following");
    EXPECT_TRUE(ui::live_status(*figure_, &ui_->timeline_editor).ok());

    for (const bool stop : {false, true})
    {
        ui_->timeline_editor.play();
        stop ? ui_->timeline_editor.stop() : ui_->timeline_editor.pause();
        const auto st = ui::live_status(*figure_, &ui_->timeline_editor);
        EXPECT_TRUE(st.live);
        EXPECT_FALSE(st.ok());
        EXPECT_EQ(ui::live_pill_label(st), "Paused");
        EXPECT_EQ(ui::live_pill_label(ui::live_status(*figure_, *top(), &ui_->timeline_editor)),
                  "Paused");

        ASSERT_TRUE(press(kKeySpace));
        EXPECT_TRUE(ui_->timeline_editor.is_playing());
        EXPECT_TRUE(top()->is_presented_buffer_following());
        EXPECT_TRUE(ui::live_status(*figure_, &ui_->timeline_editor).ok());
    }

    // Data that come from elsewhere do not stop with the timeline.
    figure_->anim_.on_frame = nullptr;
    ui_->timeline_editor.pause();
    EXPECT_EQ(ui::live_pill_label(ui::live_status(*figure_, &ui_->timeline_editor)), "Following");
}

// ─── Ops undo drops pointers into destroyed nodes ────────────────────────────

// B1: an in-process undo that destroys an axes leaves no UI pointer to it.
// The structure flip waits for the frame end (apply_deferred()); the axis
// links go with it (forget_nodes), and the UI's own references (input
// handler, selection, data tips) resolve by ID and drop at their cleanup
// points, which the test runs before the assertions.
TEST_F(OpsUndoUiFixture, UndoThatDropsAnAxesLeavesNoPointerToIt)
{
    ASSERT_NE(ui_->ops_undo, nullptr);
    ASSERT_NE(ui_->data_interaction, nullptr);

    auto&        input        = ui_->input_handler;
    const size_t axes_before  = figure_->axes().size();
    Axes*        added        = nullptr;
    Series*      added_series = nullptr;
    ASSERT_TRUE(edit_structure(&ui_->undo_mgr,
                               *figure_,
                               "Subplot",
                               [&](StructureChange&)
                               {
                                   added = &figure_->subplot(3, 1, 3);
                                   const std::vector<double> x{0.0, 1.0};
                                   const std::vector<double> y{0.0, 1.0};
                                   added_series = &added->line(x, y);
                               }));
    figure_->compute_layout();
    ASSERT_EQ(figure_->axes().size(), axes_before + 1);
    ASSERT_NE(added, nullptr);
    ASSERT_NE(added_series, nullptr);

    // Point every UI that may hold it into the new axes.  Its place is saved
    // by value: the pointers are only ever compared after the undo, never read.
    const auto old_vp = added->viewport();
    input.set_active_axes(added);
    input.set_viewport(old_vp.x, old_vp.y, old_vp.w, old_vp.h);
    auto& sel     = ui_->imgui_ui->selection_context();
    sel.axes      = added;
    sel.axes_base = added;
    sel.selected_series.push_back({added_series, added, added, 2, 0});
    ui_->axis_link_mgr.link(top(), added, LinkAxis::X);
    ui_->data_interaction->add_marker(0.5, 0.5, added_series, 0, added);
    ASSERT_EQ(ui_->data_interaction->markers().size(), 1u);

    // The undo queues the flip: the axes live until the frame end.
    ASSERT_TRUE(ui_->undo_mgr.undo());
    ASSERT_EQ(figure_->axes().size(), axes_before + 1);
    ui_->ops_undo->apply_deferred();
    EXPECT_EQ(figure_->axes().size(), axes_before);

    // The UI's own references drop themselves at their cleanup points
    // (event entry, build_ui); run them here, as a frame would.
    input.drop_dead_targets();
    input.show_first_axes_after_loss(*figure_);
    sel.prune();
    ui_->data_interaction->drop_dead_targets();

    // No pointer to the gone axes remains.
    EXPECT_EQ(input.active_axes(), top());
    EXPECT_EQ(sel.axes, nullptr);
    EXPECT_EQ(sel.axes_base, nullptr);
    EXPECT_TRUE(sel.selected_series.empty());
    EXPECT_TRUE(ui_->axis_link_mgr.linked_peers(top()).empty());
    EXPECT_TRUE(ui_->data_interaction->markers().empty());

    // Mouse over where the axes was, and a frame: no crash on the old place.
    const double mx = old_vp.x + old_vp.w * 0.5;
    const double my = old_vp.y + old_vp.h * 0.5;
    input.on_mouse_move(mx, my);
    input.on_mouse_button(kLeft, kPress, kNoMods, mx, my);
    input.on_mouse_button(kLeft, kRelease, kNoMods, mx, my);
    frame_sync();
}

// A 3D plot becomes a real 2D one and comes back at the end of the frame, each in one undo
// step, and no part of the UI keeps the axes that went.
TEST_F(OpsUndoUiFixture, A3DPlotIsShownIn2DAndBack)
{
    auto&             input = ui_->input_handler;
    auto&             undo  = ui_->undo_mgr;
    const std::string label = "track";
    figure_->axes_mut().clear();
    Axes3D& from = figure_->subplot3d(1, 1, 1);
    from.line3d(std::vector<float>{0, 1, 2},
                std::vector<float>{3, 5, 4},
                std::vector<float>{6, 7, 9})
        .label(label);
    figure_->compute_layout();
    input.set_active_axes_base(&from);
    ui_->imgui_ui->selection_context().axes_base = &from;
    const auto frame_end                         = [&]
    {
        ui_->imgui_ui->flush_deferred_series_removals();
        ui_->imgui_ui->flush_deferred_figure_changes();
        ui_->ops_undo->apply_deferred();
        input.drop_dead_targets();
    };
    const auto reason = [&](const char* id)
    { return ui_->cmd_registry.find(id)->unavailable_reason(); };
    const size_t steps = undo.undo_count();

    EXPECT_EQ(reason("view.show_xz"), "");
    EXPECT_EQ(reason("view.show_3d"), "The figure has no 2D plot");
    ASSERT_TRUE(ui_->cmd_registry.execute("view.show_xz"));
    EXPECT_EQ(figure_->all_axes().size(), 1u) << "not before the frame ends";
    frame_end();
    ASSERT_EQ(figure_->axes().size(), 1u);
    EXPECT_TRUE(figure_->all_axes().empty());
    EXPECT_EQ(undo.undo_count(), steps + 1);
    EXPECT_EQ(input.active_axes_base(), top());
    EXPECT_EQ(ui_->imgui_ui->selection_context().axes_base, top());
    EXPECT_EQ(reason("view.show_xz"), "The plot shows XZ");

    // Another plane, in one step.
    ASSERT_TRUE(ui_->cmd_registry.execute("view.show_yz"));
    frame_end();
    ASSERT_NE(top()->flat_view(), nullptr);
    EXPECT_EQ(top()->flat_view()->plane, FlatPlane::YZ);
    EXPECT_EQ(undo.undo_count(), steps + 2);
    undo.undo();
    frame_end();
    ASSERT_NE(top()->flat_view(), nullptr);
    EXPECT_EQ(top()->flat_view()->plane, FlatPlane::XZ);

    ASSERT_TRUE(ui_->cmd_registry.execute("view.show_3d"));
    frame_end();
    EXPECT_TRUE(figure_->axes().empty());
    ASSERT_EQ(figure_->all_axes().size(), 1u);
    EXPECT_EQ(figure_->all_axes()[0]->series()[0]->label(), label);
    for (int i = 0; i < 2; ++i)
    {
        undo.undo();
        frame_end();
    }
    ASSERT_EQ(figure_->all_axes().size(), 1u);
    EXPECT_TRUE(figure_->axes().empty());
}

// Two curves of an ordinary 2D plot make a 3D one; one curve says what is missing.
TEST_F(OpsUndoUiFixture, A2DPlotWithASecondCurveIsShownIn3D)
{
    const auto reason = [&]
    { return ui_->cmd_registry.find("view.show_3d")->unavailable_reason(); };
    top()->clear_series();
    top()->line(std::vector<float>{0, 1, 2}, std::vector<float>{3, 5, 4}).label("a");
    EXPECT_EQ(reason(), "The plot needs a second curve for the third axis");
    top()->line(std::vector<float>{0, 1, 2}, std::vector<float>{6, 7, 9}).label("b");
    EXPECT_EQ(reason(), "");
    ASSERT_TRUE(ui_->cmd_registry.execute("view.show_3d"));
    ui_->imgui_ui->flush_deferred_figure_changes();
    ASSERT_EQ(figure_->all_axes().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries3D*>(figure_->all_axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->z_samples()[2], 9.0);
}

// A figure that closes before the frame ends takes the change with it.
TEST_F(OpsUndoUiFixture, AChangeOfAPlotThatWentDoesNothing)
{
    top()->clear_series();
    top()->line(std::vector<float>{0, 1}, std::vector<float>{3, 5});
    top()->line(std::vector<float>{0, 1}, std::vector<float>{6, 7});
    ASSERT_TRUE(ui_->cmd_registry.execute("view.show_3d"));
    figure_->axes_mut().clear();
    ui_->imgui_ui->flush_deferred_figure_changes();
    EXPECT_TRUE(figure_->all_axes().empty());
}

// B2: y_axis_ops::move_to_side() destroys a right axis the last series leaves:
// its axes_detached hook drops the bookkeeping keyed by it (axis links), and
// the UI's own references resolve by ID and drop at their cleanup points, as
// after an undo that drops axes (B1).
TEST_F(OpsUndoUiFixture, MoveLastSeriesOffTheRightAxisLeavesNoPointerToIt)
{
    ASSERT_NE(ui_->ops_undo, nullptr);
    auto& input = ui_->input_handler;
    Axes* ax    = top();

    // A series on the left axis, moved to the right: the twin is made.
    auto&       s    = ax->line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 2.0f});
    const auto& host = ui_->imgui_ui->series_ops_host();
    ASSERT_EQ(y_axis_ops::move_to_side(host,
                                       {series_ops::SeriesRef{{initial_id_, ax}, &s}},
                                       y_axis_ops::Side::Right,
                                       "Right"),
              1u);
    Axes* twin = ax->twin();
    ASSERT_NE(twin, nullptr);

    // Point every UI that may hold it into the twin.  Its place is saved
    // by value: the pointers are only ever compared after the move, never read.
    const auto old_vp = twin->viewport();
    input.set_active_axes(twin);
    input.set_viewport(old_vp.x, old_vp.y, old_vp.w, old_vp.h);
    auto& sel     = ui_->imgui_ui->selection_context();
    sel.axes      = twin;
    sel.axes_base = twin;
    ui_->axis_link_mgr.link(ax, twin, LinkAxis::X);
    Axes* const gone = twin;

    // The last series moves back to the left: the twin goes away.
    ASSERT_EQ(y_axis_ops::move_to_side(host,
                                       {series_ops::SeriesRef{{initial_id_, twin}, &s}},
                                       y_axis_ops::Side::Left,
                                       "Left"),
              1u);
    ASSERT_EQ(ax->twin(), nullptr);

    // The UI's own references drop themselves at their cleanup points
    // (event entry, build_ui); run them here, as a frame would.
    input.drop_dead_targets();
    input.show_first_axes_after_loss(*figure_);

    // No pointer to the gone twin remains.
    EXPECT_NE(input.active_axes(), gone);
    EXPECT_EQ(input.active_axes(), top());
    EXPECT_EQ(sel.axes, nullptr);
    EXPECT_EQ(sel.axes_base, nullptr);
    EXPECT_TRUE(ui_->axis_link_mgr.linked_peers(ax).empty());

    // Mouse over where the twin was, and a frame: no crash on the old place.
    const double mx = old_vp.x + old_vp.w * 0.5;
    const double my = old_vp.y + old_vp.h * 0.5;
    input.on_mouse_move(mx, my);
    input.on_mouse_button(kLeft, kPress, kNoMods, mx, my);
    input.on_mouse_button(kLeft, kRelease, kNoMods, mx, my);
    frame_sync();
}

#endif   // SPECTRA_USE_IMGUI
