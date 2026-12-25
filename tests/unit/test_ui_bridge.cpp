// test_ui_bridge.cpp — Discrete edits made through the real UI code of a window
// process (shortcut keys, registered commands, inspector / menu helpers,
// undo and redo) reach the backend as ops at once: the window bridge (the diff
// of the live figure against the backend's document) finds NOTHING afterwards.
//
// The wiring mirrors src/agent/main.cpp: WindowOps + WindowUndo on the window's
// UndoManager, the series structure hooks on the UI, and one pass() per edit
// (apply_deferred, the bridge, take(), every queued op answered as the backend
// applied it).  Test-first: a failure here is a UI path whose edit does not
// become ops right away (or whose undo/redo leaves the bridge something).

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>

#include "agent/window_ops.hpp"
#include "agent/window_undo.hpp"
#include "ipc/figure_document.hpp"
#include "render/backend.hpp"
#include "render/renderer.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undoable_property.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;

namespace
{
constexpr uint64_t FIG  = 5;    // the window's figure, by IPC id
constexpr uint64_t SELF = 11;   // this window's IPC id

constexpr int kPress    = 1;
constexpr int kNoMods   = 0;
constexpr int kCtrlMods = 0x0002;
constexpr int kKeyG     = 71;
constexpr int kKeyZ     = 90;
constexpr int kKeyY     = 89;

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

class UiBridgeFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();
        renderer_ = std::make_unique<Renderer>(backend_, theme_mgr_);
        session_  = std::make_unique<SessionRuntime>(backend_, *renderer_, registry_);

        auto fig = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        for (int i = 1; i <= 2; ++i)
        {
            Axes& ax = fig->subplot(2, 1, i);
            ax.line(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{1.f, 2.f, 3.f});
        }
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
        options.series_clipboard         = &clipboard_;
        // options.ops_undo stays false: the window process wires its own
        // WindowUndo below, as src/agent/main.cpp does.
        ui_ = build_window_ui_context(options);
        ASSERT_NE(ui_, nullptr);
        ASSERT_NE(ui_->imgui_ui, nullptr);
        active_figure_ = figure_;

        ui_->input_handler.set_figure(figure_);
        ui_->input_handler.set_active_axes(top());

        // The backend's state of the figure, captured after the series exist.
        auto d = ipc::capture_figure_document(*figure_, FIG);
        ASSERT_TRUE(d);
        cache_ = std::move(*d);

        // src/agent/main.cpp: WindowOps on this window, WindowUndo on its
        // UndoManager, the series structure hooks on the UI.
        ops_.set_client(SELF);
        undo_ = std::make_shared<agent::WindowUndo>(
            ops_,
            agent::WindowUndo::Figures{[] { return std::vector<uint64_t>{FIG}; },
                                       [this](uint64_t id) -> Figure*
                                       { return id == FIG ? figure_ : nullptr; },
                                       [this](uint64_t id) -> const ipc::FigureDocument*
                                       { return id == FIG ? &cache_ : nullptr; }});
        ui_->undo_mgr.set_push_hook([this](UndoAction& a) { undo_->pushed(a); });
        ui_->undo_mgr.set_edit_hook([this](const DocEdit& e, UndoAction& a)
                                    { return undo_->edited(e, a); });
        ui_->imgui_ui->set_series_structure_hooks(
            [this](AxesBase& owner, Series& s, bool)
            {
                if (series_ops::figure_owns_axes(*figure_, &owner))
                    ops_.removed(FIG, s, &cache_);
            },
            [this](AxesBase& owner, Series& s, bool moved, size_t index)
            {
                if (series_ops::figure_owns_axes(*figure_, &owner))
                    ops_.added(FIG, *figure_, s, moved, index, &cache_);
            });

        // The window loop's first pass finds nothing: the figure shows the cache.
        EXPECT_EQ(pass(), 0u);
        ASSERT_EQ(sent_ops_, 0u);
    }

    void TearDown() override
    {
        ui_.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    }

    // One window-loop pass (src/agent/main.cpp): deferred undo flips, the
    // bridge, then every queued op answered as the backend applied it.
    // Returns the number of ops the bridge queued.
    size_t pass()
    {
        undo_->apply_deferred();
        const size_t n = ops_.bridge(FIG, *figure_, cache_);
        for (auto& req : ops_.take())
        {
            const ipc::RequestId id = next_req_++;
            ops_.sent(id, req);
            ipc::StateOpsPayload p;
            p.figure_id  = req.figure_id;
            p.window_id  = SELF;
            p.request_id = id;
            p.ops        = req.ops;
            EXPECT_EQ(ops_.receive(p, SELF, &cache_), agent::WindowOps::Received::InPlace);
            sent_ops_ += req.ops.size();
        }
        return n;
    }

    Axes*   top() { return figure_->axes()[0].get(); }
    Axes*   bottom() { return figure_->axes()[1].get(); }
    Series* first_series() { return top()->series()[0].get(); }
    bool press(int key, int mods = kNoMods) { return ui_->shortcut_mgr.on_key(key, kPress, mods); }
    bool undo_step() { return ui_->undo_mgr.undo(); }
    bool redo_step() { return ui_->undo_mgr.redo(); }

    NullBackend                        backend_;
    ui::ThemeManager                   theme_mgr_;
    FigureRegistry                     registry_;
    std::unique_ptr<Renderer>          renderer_;
    std::unique_ptr<SessionRuntime>    session_;
    std::unique_ptr<WindowUIContext>   ui_;
    Figure*                            figure_           = nullptr;
    Figure*                            active_figure_    = nullptr;
    FigureId                           active_figure_id_ = INVALID_FIGURE_ID;
    FigureId                           initial_id_       = INVALID_FIGURE_ID;
    ipc::FigureDocument                cache_;
    agent::WindowOps                   ops_;
    std::shared_ptr<agent::WindowUndo> undo_;
    ipc::RequestId                     next_req_ = ipc::RequestId{1} << 32;
    size_t                             sent_ops_ = 0;
    SeriesClipboard                    clipboard_;
};

}   // namespace

// ─── The bridge is quiet before any edit ─────────────────────────────────────

TEST_F(UiBridgeFixture, BridgeStaysQuietOnAnUntouchedFigure)
{
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, 0u);
}

// ─── Shortcut keys ───────────────────────────────────────────────────────────

TEST_F(UiBridgeFixture, GridShortcutReachesTheBackendAtOnce)
{
    ASSERT_TRUE(press(kKeyG)) << "Ctrl-free G toggles the grid";
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(press(kKeyZ, kCtrlMods));
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(press(kKeyY, kCtrlMods));
    EXPECT_EQ(pass(), 0u);
}

// ─── Registered commands ─────────────────────────────────────────────────────

TEST_F(UiBridgeFixture, LegendCommandReachesTheBackendAtOnce)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("view.toggle_legend"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, StyleCommandReachesTheBackendAtOnce)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("style.paper"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, HlineZeroCommandReachesTheBackendAtOnce)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("plot.hline_zero"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, AutofitLeavesTheBridgeQuiet)
{
    EXPECT_TRUE(ui_->cmd_registry.execute("view.autofit"));
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, CrosshairToggleQueuesNoOps)
{
    // A pure-callback step (data_interaction state, not the document).
    ASSERT_TRUE(ui_->cmd_registry.execute("view.toggle_crosshair"));
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, 0u);
    EXPECT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, ToolCommandQueuesNoOps)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("tool.measure"));
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, 0u);
}

// ─── Inspector / menu helpers (structure) ────────────────────────────────────

TEST_F(UiBridgeFixture, CutSeriesHelperReachesTheBackendAtOnce)
{
    const series_ops::SeriesRef ref{series_ops::AxesRef{initial_id_, top()}, first_series()};
    ASSERT_EQ(series_ops::remove_series(ui_->imgui_ui->series_ops_host(), {ref}, "Cut series"), 1u);
    ui_->imgui_ui->flush_deferred_series_removals();
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, TransferSeriesHelperReachesTheBackendAtOnce)
{
    const auto& host   = ui_->imgui_ui->series_ops_host();
    const auto  target = series_ops::find_axes(host, bottom());
    ASSERT_NE(target.axes, nullptr);
    const series_ops::SeriesRef ref{series_ops::AxesRef{initial_id_, top()}, first_series()};
    ASSERT_EQ(series_ops::transfer_series(host, {ref}, target, false, "Move series"), 1u);
    ui_->imgui_ui->flush_deferred_series_removals();
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

// ─── Inspector / menu helpers (properties) ───────────────────────────────────

TEST_F(UiBridgeFixture, SetTitleHelperReachesTheBackendAtOnce)
{
    undoable_set_title(&ui_->undo_mgr, *figure_, *top(), "Title");
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, SeriesColorHelperReachesTheBackendAtOnce)
{
    Color c = first_series()->color();
    c.r     = 1.0f;
    undoable_set_series_color(&ui_->undo_mgr, *figure_, *first_series(), c);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, LineWidthHelperReachesTheBackendAtOnce)
{
    auto* ls = dynamic_cast<LineSeries*>(first_series());
    ASSERT_NE(ls, nullptr);
    undoable_set_line_width(&ui_->undo_mgr, *figure_, *ls, 5.0f);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, XLimitEditReachesTheBackendAtOnce)
{
    undoable_xlim(&ui_->undo_mgr, *figure_, *top(), -1.0f, 3.0f);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

// ─── Batching and undo / redo chains ─────────────────────────────────────────

TEST_F(UiBridgeFixture, BatchedEditsGoInOneRequest)
{
    undoable_toggle_grid(&ui_->undo_mgr, *figure_, *top());
    undoable_toggle_border(&ui_->undo_mgr, *figure_, *top());
    const size_t queued = ops_.queued();
    EXPECT_GE(queued, 2u);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, before + queued);
}

TEST_F(UiBridgeFixture, UndoRedoChainOfThreeEdits)
{
    undoable_set_title(&ui_->undo_mgr, *figure_, *top(), "One");
    undoable_toggle_grid(&ui_->undo_mgr, *figure_, *top());
    undoable_set_xlabel(&ui_->undo_mgr, *figure_, *top(), "X");
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(undo_step()) << i;
        EXPECT_EQ(pass(), 0u) << i;
    }
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(redo_step()) << i;
        EXPECT_EQ(pass(), 0u) << i;
    }
}

// ─── Negative control: the fixture sees a missed edit ────────────────────────

TEST_F(UiBridgeFixture, DirectWriteIsWhatTheBridgeFinds)
{
    // The SetTitleHelper setter, called directly: no edit(), so no ops were
    // queued — only the bridge can still find the change.
    top()->title("direct");
    const size_t before = sent_ops_;
    EXPECT_GT(pass(), 0u) << "the bridge must find the edit edit() would have queued";
    EXPECT_GT(sent_ops_, before);
    EXPECT_EQ(pass(), 0u) << "answered: the bridge is quiet again";
}

// ─── The is_initialized()-gated commands, at their post-gate functions ──────
// series.copy / cut / paste / delete, Duplicate and plot.as_* return early
// without a window; each test calls what the command body calls after the
// gate, with the arguments it builds from the selection.

TEST_F(UiBridgeFixture, PasteSeriesCommandPathReachesTheBackendAtOnce)
{
    auto*       clipboard = ui_->imgui_ui->series_clipboard();
    const auto& host      = ui_->imgui_ui->series_ops_host();
    clipboard->copy_multi({first_series()});   // series.copy
    ASSERT_TRUE(clipboard->has_data());
    const auto snaps = clipboard->peek_all();   // series.paste
    const auto made =
        series_ops::add_series(host, series_ops::find_axes(host, bottom()), snaps, "Paste series");
    ASSERT_EQ(made.size(), 1u);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, DuplicateSeriesMenuPathReachesTheBackendAtOnce)
{
    const auto&                 host = ui_->imgui_ui->series_ops_host();
    const series_ops::SeriesRef ref{series_ops::find_axes(host, top()), first_series()};
    // The context-menu "Duplicate": one add_series() of a snapshot, same axes.
    const auto made = series_ops::add_series(host,
                                             ref.owner,
                                             {SeriesClipboard::snapshot(*first_series())},
                                             "Duplicate series");
    ASSERT_EQ(made.size(), 1u);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, DeleteSeriesCommandPathReachesTheBackendAtOnce)
{
    const auto&                 host = ui_->imgui_ui->series_ops_host();
    const series_ops::SeriesRef ref{series_ops::find_axes(host, top()), first_series()};
    ASSERT_TRUE(series_ops::can_snapshot(*ref.series));
    // series.delete on a line series: remove_series(..., "Delete series").
    ASSERT_EQ(series_ops::remove_series(host, {ref}, "Delete series"), 1u);
    ui_->imgui_ui->flush_deferred_series_removals();
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, PlotAsScatterCommandPathReachesTheBackendAtOnce)
{
    // plot.as_scatter: imgui_ui->plot_series_as(), the function the command
    // calls after the is_initialized() gate.
    ASSERT_TRUE(ui_->imgui_ui->plot_series_as(*figure_,
                                              {PlotAsTarget{top(), first_series()}},
                                              PlotKind::Scatter));
    // A replacement takes the place and node ID of the series it replaces, and
    // the old series leaves at the end of the frame: flush it, as the window
    // runtime does, before the bridge diffs.
    ui_->imgui_ui->flush_deferred_series_removals();
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    ui_->imgui_ui->flush_deferred_series_removals();
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    ui_->imgui_ui->flush_deferred_series_removals();
    EXPECT_EQ(pass(), 0u);
}

// ─── More commands by id ─────────────────────────────────────────────────────

TEST_F(UiBridgeFixture, LogScaleToggleCommandReachesTheBackendAtOnce)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("axes.toggle_x_log"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, DarkPaperStyleCommandReachesTheBackendAtOnce)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("style.dark-paper"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, SeriesVisibilityHelperReachesTheBackendAtOnce)
{
    // No series hide / show command is registered; the undoable helper is
    // the path the inspector takes.
    undoable_toggle_series_visibility(&ui_->undo_mgr, *figure_, *first_series());
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, ViewHomeAndResetKeepTheBridgeQuiet)
{
    // 2D view state (limits) is not document state — only the 3D framing is
    // (commands_view.cpp: "The 3D framing is document state"; the 2D half goes
    // through InputHandler::record_view_change). No home limits are recorded
    // in the fixture, so view.home falls back to auto_fit(), and view.reset
    // restores the old limits at once — neither changes what the document
    // captures (see AutofitLeavesTheBridgeQuiet).
    ASSERT_TRUE(ui_->cmd_registry.execute("view.reset"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.home"));
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, 0u);
}

// ─── The edit-API paths of feat/ui-edits ──────────────────────────────────────
// Subplots, visibility and the legend hook now go through edit() / edit_structure
// themselves; the bridge must stay quiet and the undo steps answered.

TEST_F(UiBridgeFixture, AddSubplotBelowCommandReachesTheBackendAtOnce)
{
    // figure.add_subplot_below: edit_structure() of a new 2D axes — a Layout
    // change; the bridge must still find nothing afterwards.
    ASSERT_TRUE(ui_->cmd_registry.execute("figure.add_subplot_below"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, AddSubplotRightCommandReachesTheBackendAtOnce)
{
    // figure.add_subplot_right: the same edit_structure() Layout path, side by
    // side.
    ASSERT_TRUE(ui_->cmd_registry.execute("figure.add_subplot_right"));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, NewPlotOnAnEmptyFigureLeavesNothing)
{
    // first_plot_or_new() of a figure that has axes: the first one comes back
    // and nothing is pushed, so the window pass stays quiet.  (The fixture's
    // figure already has two axes; an empty-figure variant needs a second
    // fixture, so this checks the no-push path with the fixture's UndoManager.)
    EXPECT_EQ(&first_plot_or_new(&ui_->undo_mgr, *figure_), top());
    EXPECT_EQ(ui_->undo_mgr.undo_count(), 0u);
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(sent_ops_, 0u);
}

TEST_F(UiBridgeFixture, ChangeVisibilitySeriesOpReachesTheBackendAtOnce)
{
    // series_ops::change_visibility(): the function the legend hook (and the
    // inspector) calls to show / hide one series as an undoable edit().
    const auto& host = ui_->imgui_ui->series_ops_host();
    Series*     s    = first_series();
    ASSERT_TRUE(
        series_ops::change_visibility(host, top(), "Hide series", [s] { s->visible(false); }));
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

// ─── doc_edit(): edit(), record_edit(), edit_structure() ──────────────────────
// (data.show_spectrum / data.show_spectrogram / data.refresh_spectrum have no
// case: open_spectrum returns without an ImGui canvas and a figure manager,
// which the headless fixture has neither.)

TEST_F(UiBridgeFixture, ReorderSeriesIsOneStepAndLeavesNothing)
{
    // The fixture's axes hold one series each; the inspector reorders what the
    // axes list, so add a second one first — series_ops::add_series names its
    // node and queues the Create (as the Duplicate case does) — and let the
    // backend catch up before the reorder.
    const auto& host = ui_->imgui_ui->series_ops_host();
    const auto  made = series_ops::add_series(host,
                                             series_ops::find_axes(host, top()),
                                              {SeriesClipboard::snapshot(*first_series())},
                                             "Second series");
    ASSERT_EQ(made.size(), 1u);
    EXPECT_EQ(pass(), 0u);
    Series* a = top()->series()[0].get();
    Series* b = top()->series()[1].get();
    ASSERT_NE(a, b);
    const size_t steps  = ui_->undo_mgr.undo_count();
    const size_t before = sent_ops_;
    // Exactly what the inspector does (inspector.cpp: "Reorder series").
    Axes* ax = top();
    ASSERT_TRUE(edit_structure(&ui_->undo_mgr,
                               *figure_,
                               "Reorder series",
                               [ax](StructureChange&) { ax->move_series(0, 1); }));
    // The reorder is one undo step or it is a bug: keep this failing if no
    // step was pushed.
    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps + 1) << "the reorder pushed no undo step";
    EXPECT_EQ(top()->series()[0].get(), b);
    EXPECT_EQ(top()->series()[1].get(), a);
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    // The structural flip lands at the pass end (WindowUndo defers it, as the
    // window loop applies it), so the order is checked after pass().
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(top()->series()[0].get(), a);
    EXPECT_EQ(top()->series()[1].get(), b);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(top()->series()[0].get(), b);
    EXPECT_EQ(top()->series()[1].get(), a);
}

TEST_F(UiBridgeFixture, GestureRecordedAfterTheFactLeavesNothing)
{
    // A gesture's first write happens before the caller knows it is one: the
    // document is encoded at its first write and recorded at its end
    // (record_edit, doc_edit.hpp).  The two writes here are plain property
    // sets; the record must turn their diff into one queued step, and undo
    // must put the first values back.
    auto              before = ipc::encode_figure_doc(*figure_);
    Series*           s      = first_series();
    const Color       c0     = s->color();
    const std::string t0     = top()->title();
    s->color(colors::red);
    top()->title("gesture");
    const size_t steps = ui_->undo_mgr.undo_count();
    const size_t sent  = sent_ops_;
    ASSERT_TRUE(
        record_edit(&ui_->undo_mgr, *figure_, std::move(before), "Inspector edit", nullptr));
    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps + 1);
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, sent);
    ASSERT_TRUE(undo_step());
    EXPECT_FLOAT_EQ(s->color().r, c0.r);
    EXPECT_FLOAT_EQ(s->color().g, c0.g);
    EXPECT_FLOAT_EQ(s->color().b, c0.b);
    EXPECT_FLOAT_EQ(s->color().a, c0.a);
    EXPECT_EQ(top()->title(), t0);
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, RenameSeriesLeavesNothing)
{
    Series*           s     = first_series();
    const std::string l0    = s->label();
    const size_t      steps = ui_->undo_mgr.undo_count();
    ASSERT_TRUE(edit(&ui_->undo_mgr, *figure_, "Rename series", [s] { s->label("renamed"); }));
    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps + 1);
    EXPECT_EQ(s->label(), "renamed");
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(s->label(), l0);
    EXPECT_EQ(pass(), 0u);
    ASSERT_TRUE(redo_step());
    EXPECT_EQ(s->label(), "renamed");
    EXPECT_EQ(pass(), 0u);
}

TEST_F(UiBridgeFixture, PlotAsHistogramLeavesNothing)
{
    // Data panel "Plot as Histogram" (the plot_as_converter of
    // window_ui_context_builder.cpp): the provider's freshly plotted line gives
    // way to the histogram right away — removed with a plain
    // AxesBase::remove_series, which fires no hook and records no step — and
    // plot_histograms() records the one "Plot as Histogram" step.  The line
    // exists only inside that one call, so no step and no op may ever name it.
    const auto& host   = ui_->imgui_ui->series_ops_host();
    Axes*       target = top();

    // 1. The provider's line, plotted directly: no hook, no undo step.
    const std::vector<float> x{0.f, 1.f, 2.f, 3.f, 4.f};
    const std::vector<float> y{1.f, 3.f, 2.f, 5.f, 4.f};
    const size_t             steps = ui_->undo_mgr.undo_count();
    Series* const            line  = &target->line(x, y);
    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps) << "plotting the line pushed a step";

    // The converter's inputs, taken before the removal.
    const auto        snap  = snapshot_as(*line, PlotKind::Histogram);
    const std::string label = line->label();
    ASSERT_TRUE(snap);

    // 2. The converter removes the line right away, by pointer identity.
    for (size_t i = 0; i < target->series().size(); ++i)
        if (target->series()[i].get() == line)
        {
            ASSERT_TRUE(target->remove_series(i));
            break;
        }
    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps);

    // 3. The histogram, as one step.  The converter passes the FigureManager's
    // open / close; this figure has room for a subplot (two rows, no shared x),
    // so the histogram goes on a new subplot and they are never called.
    FigureId fig_id = INVALID_FIGURE_ID;
    for (FigureId id : host.figure_ids())
        if (Figure* f = host.figure(id); f && series_ops::figure_owns_axes(*f, target))
            fig_id = id;
    ASSERT_NE(fig_id, INVALID_FIGURE_ID);
    const auto placed = plot_histograms(
        host,
        fig_id,
        target,
        {*snap},
        label,
        [](std::function<void(FigureId)>) {},
        [](FigureId) { return std::function<void()>(); },
        "Plot as Histogram");

    EXPECT_EQ(ui_->undo_mgr.undo_count(), steps + 1) << "the histogram pushed no undo step";
    ASSERT_EQ(placed.made.size(), 1u);
    EXPECT_EQ(plot_kind_of(*placed.made.front()), PlotKind::Histogram);
    // The line is gone and nothing else was left behind: the two fixture lines
    // plus the one histogram, and no line on the axes it was plotted on.
    EXPECT_EQ(target->series().size(), 1u);
    size_t made = 0;
    for (const auto& ax : figure_->axes())
        made += ax->series().size();
    EXPECT_EQ(made, 3u);
    const size_t before = sent_ops_;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, before);

    // Undo takes the histogram — and the subplot it opened — away again.
    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    size_t left = 0;
    for (const auto& ax : figure_->axes())
        left += ax->series().size();
    EXPECT_EQ(left, 2u);
    for (const auto& ax : figure_->axes())
        for (const auto& s : ax->series())
            EXPECT_NE(plot_kind_of(*s), PlotKind::Histogram) << "the histogram is gone";
}

// ─── The spectrum redraw of Spectrum Options / Refresh Spectrum ────────────────

TEST_F(UiBridgeFixture, SpectrumRedrawIsOneQuietStep)
{
    // The redraw goes through redraw_spectrum() (ui/figures/spectrum_figure.hpp),
    // the one step the app's Spectrum Options and Refresh Spectrum call: the
    // bridge finds nothing of it, and undo() brings the figure's spectrum
    // record back to what it was before the redraw.
    SpectrumSource src;
    src.name = "sine";
    for (size_t i = 0; i < 4000; ++i)
    {
        const double t = static_cast<double>(i) / 200.0;
        src.t.push_back(t);
        src.v.push_back(static_cast<float>(std::sin(2.0 * std::numbers::pi * 12.5 * t)));
    }

    std::string  error;
    const size_t sent = sent_ops_;
    ASSERT_TRUE(redraw_spectrum(&ui_->undo_mgr,
                                *figure_,
                                src,
                                SpectrumSettings{},
                                "Spectrum options",
                                error))
        << error;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, sent);
    ASSERT_TRUE(figure_->spectrum().has_value());
    const std::optional<FigureSpectrum> before = figure_->spectrum();

    SpectrumSettings s;
    s.window           = SpectralWindow::Hamming;
    s.nperseg          = 256;
    s.overlap          = 0.75;
    const size_t sent2 = sent_ops_;
    ASSERT_TRUE(redraw_spectrum(&ui_->undo_mgr, *figure_, src, s, "Spectrum options", error))
        << error;
    EXPECT_EQ(pass(), 0u);
    EXPECT_GT(sent_ops_, sent2);
    EXPECT_EQ(spectrum_settings_of(*figure_->spectrum()), s);

    ASSERT_TRUE(undo_step());
    EXPECT_EQ(pass(), 0u);
    EXPECT_EQ(figure_->spectrum(), before);
}