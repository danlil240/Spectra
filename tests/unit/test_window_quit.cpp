// File > Exit with a second window open (QA S2-01).  Exit asks about unsaved
// changes before it closes any window, so Cancel leaves every window as it
// was, and opening the second window (Ctrl+Shift+N) keeps the figure the
// first window shows.  Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "doc_fixture.hpp"
#include "env_guard.hpp"
#include "platform/file_lock.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/docking/split_view.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/settings/settings_store.hpp"
#include "ui/shell/spectra_app_shell.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/document_session.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace_document.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#endif

using namespace spectra;

#if defined(SPECTRA_USE_GLFW) && defined(SPECTRA_USE_IMGUI)

namespace
{

bool has_display()
{
    const char* x = std::getenv("DISPLAY");
    const char* w = std::getenv("WAYLAND_DISPLAY");
    return (x && *x) || (w && *w);
}

class WindowQuit : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!has_display())
            GTEST_SKIP() << "No display (run under xvfb-run)";
        app_ = std::make_unique<App>(AppConfig{.headless = false, .socket_path = ""});
        before_start();
        app_->init_runtime();
        if (!app_->backend() || app_->backend()->swapchain_width() == 0 || !app_->session()
            || !app_->window_manager())
            GTEST_SKIP() << "No windowed Vulkan backend";
        steps(2);
    }

    void TearDown() override
    {
        if (app_)
            app_->shutdown_runtime();
        app_.reset();
    }

    virtual void before_start()
    {
        auto& ax = app_->figure({.width = 640, .height = 480}).subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 0.0f});
    }

    void steps(int n)
    {
        for (int i = 0; i < n; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("window quit test");
            app_->step();
        }
    }

    std::unique_ptr<App> app_;
};

}   // namespace

TEST_F(WindowQuit, CancelledExitKeepsEveryWindowAndTheShownFigure)
{
    WindowManager* wm = app_->window_manager();
    ASSERT_EQ(wm->window_count(), 1u);
    WindowContext* main_win = wm->windows().front();
    ASSERT_TRUE(main_win && main_win->ui_ctx && main_win->ui_ctx->fig_mgr);
    WindowUIContext& ui = *main_win->ui_ctx;
    // A second tab in the same window (File > New Figure).
    ASSERT_TRUE(ui.cmd_registry.execute("figure.new"));
    steps(2);
    ASSERT_EQ(ui.fig_mgr->figure_ids().size(), 2u);

    // The first window shows its first figure (not the last tab).
    const FigureId shown = ui.fig_mgr->figure_ids().front();
    ui.fig_mgr->switch_to(shown);
    steps(2);
    ASSERT_EQ(ui.fig_mgr->active_index(), shown);

    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    EXPECT_EQ(ui.fig_mgr->active_index(), shown)
        << "opening a new window switched the first window to another figure";

    // The first window has unsaved changes, the new one none.
    WindowContext* second = nullptr;
    for (WindowContext* w : wm->windows())
        if (w != main_win)
            second = w;
    ASSERT_TRUE(second && second->ui_ctx);
    second->ui_ctx->document.absorb_external_changes();
    ui.document.mark_modified();

    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    steps(3);
    EXPECT_TRUE(ui.document.prompt().is_open());
    EXPECT_EQ(wm->window_count(), 2u) << "a window closed before the Save prompt was answered";

    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    steps(3);
    EXPECT_EQ(wm->window_count(), 2u);
    EXPECT_EQ(ui.fig_mgr->active_index(), shown);

    // Exit again and discard: now every window closes.
    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    steps(1);
    ASSERT_TRUE(ui.document.prompt().is_open());
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
}

// Don't Save in the first window deleted its autosave at once; with Cancel in
// the second one both stay open, and a crash after that lost the first one.
TEST_F(WindowQuit, CancelledExitKeepsTheAutosaves)
{
    namespace fs         = std::filesystem;
    WindowManager*   wm  = app_->window_manager();
    WindowUIContext& one = *wm->windows().front()->ui_ctx;
    ASSERT_TRUE(one.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowUIContext* two = nullptr;
    for (WindowContext* w : wm->windows())
        if (w->ui_ctx.get() != &one)
            two = w->ui_ctx.get();
    ASSERT_NE(two, nullptr);
    Figure* fig = two->fig_mgr->get_figure(two->fig_mgr->active_index());
    ASSERT_NE(fig, nullptr);
    test::build_fixture_figure(*fig);
    std::vector<std::string> files;
    for (WindowUIContext* ui : {&one, two})
    {
        ui->document.mark_modified();
        files.push_back(ui->document.autosave().autosave_path());
    }
    wm->flush_autosaves();
    for (const std::string& file : files)
        ASSERT_TRUE(fs::exists(file)) << file;

    ASSERT_TRUE(one.cmd_registry.execute("app.quit"));
    steps(1);
    ASSERT_TRUE(one.document.prompt().is_open());
    one.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    steps(1);
    ASSERT_TRUE(two->document.prompt().is_open());
    two->document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    steps(2);
    EXPECT_EQ(wm->window_count(), 2u);
    for (const std::string& file : files)
        EXPECT_TRUE(fs::exists(file)) << file;

    // Both answered: nothing is offered at the next start.
    ASSERT_TRUE(one.cmd_registry.execute("app.quit"));
    steps(1);
    one.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    ASSERT_TRUE(two->document.prompt().is_open());
    two->document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
    for (const std::string& file : files)
        EXPECT_FALSE(fs::exists(file)) << file;
}

// Exit with an empty new figure asked to save it.
TEST_F(WindowQuit, ExitWithAnEmptyFigureAsksNothing)
{
    WindowManager*   wm = app_->window_manager();
    WindowUIContext& ui = *wm->windows().front()->ui_ctx;
    ASSERT_TRUE(ui.cmd_registry.execute("figure.close"));
    steps(3);
    ASSERT_EQ(ui.fig_mgr->count(), 0u);
    ASSERT_TRUE(ui.cmd_registry.execute("figure.new"));
    steps(5);
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_FALSE(ui.document.is_modified());
    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
}

// A file that was only opened and looked at, drawn for a while: nothing the
// window does by itself may count as a change.
TEST_F(WindowQuit, ExitAfterOpeningAFileAsksNothing)
{
    namespace fs       = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "spectra_only_opened_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    WindowManager*   wm  = app_->window_manager();
    WindowUIContext& ui  = *wm->windows().front()->ui_ctx;
    Figure*          fig = ui.fig_mgr->get_figure(ui.fig_mgr->active_index());
    ASSERT_NE(fig, nullptr);
    test::build_fixture_figure(*fig);
    steps(2);
    const std::string figure    = (dir / "figure.spectra").string();
    const std::string workspace = (dir / "workspace.spectra").string();
    ASSERT_TRUE(FigureSerializer::save(figure, *fig));
    bool saved = false;
    ui.document.save_to(workspace, [&saved](bool ok) { saved = ok; });
    for (int i = 0; i < 500 && !saved; ++i)
        steps(1);
    ASSERT_TRUE(saved);

    for (const std::string& path : {workspace, figure})
    {
        SCOPED_TRACE(path);
        while (ui.fig_mgr->count() > 0)
        {
            ui.fig_mgr->queue_close_keep_window(ui.fig_mgr->active_index());
            steps(2);
        }
        ASSERT_TRUE(ui.open_file_fn(path));
        steps(10);
        ASSERT_EQ(ui.fig_mgr->count(), 1u);
        EXPECT_FALSE(ui.document.is_modified());
    }
    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
    fs::remove_all(dir);
}

// Alt+F4 on an idle window with unsaved changes: the question waited for the
// next mouse move, because nothing asked for a frame.
TEST_F(WindowQuit, CloseQuestionIsDrawnByAnIdleWindow)
{
    WindowManager*   wm    = app_->window_manager();
    WindowContext*   win   = wm->windows().front();
    DocumentSession& doc   = win->ui_ctx->document;
    RedrawTracker&   frame = app_->session()->redraw_tracker();
    doc.mark_modified();
    frame.set_continuous(false);
    for (int i = 0; i < 100 && !frame.is_idle(); ++i)
        frame.end_frame();
    ASSERT_TRUE(frame.is_idle());

    wm->request_close(win->id);
    EXPECT_TRUE(doc.prompt().is_open());
    EXPECT_TRUE(frame.needs_redraw());
    doc.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
}

// Samples that another thread appends are not the user's edit; neither is
// anything drawing a figure sets by itself.
TEST_F(WindowQuit, LiveSamplesAndDrawingDoNotModifyTheDocument)
{
    WindowUIContext& ui  = *app_->window_manager()->windows().front()->ui_ctx;
    Figure*          fig = ui.fig_mgr->get_figure(ui.fig_mgr->active_index());
    ASSERT_NE(fig, nullptr);
    test::build_fixture_figure(*fig);
    auto* line = dynamic_cast<LineSeries*>(fig->axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    line->set_thread_safe(true);
    ui.document.absorb_external_changes();
    ASSERT_FALSE(ui.document.is_modified());
    steps(5);
    EXPECT_FALSE(ui.document.is_modified()) << "drawing changed a saved property";

    const size_t before = line->point_count();
    for (int i = 0; i < 5; ++i)
    {
        line->append(100.0f + static_cast<float>(i), 1.0f);
        steps(1);
    }
    EXPECT_EQ(line->point_count(), before + 5);
    EXPECT_FALSE(ui.document.is_modified()) << "live samples count as an edit";

    // An edit made between two frames still counts while samples come in.
    fig->axes()[0]->yscale(ScaleType::Log10);
    line->append(200.0f, 1.0f);
    steps(2);
    EXPECT_TRUE(ui.document.is_modified());
    ui.document.absorb_external_changes();
}

// QA S2-24: New Window copied the active figure (all its series) into the
// new window.  It now opens an empty figure.
TEST_F(WindowQuit, NewWindowOpensAnEmptyFigure)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    const FigureId   shown    = ui.fig_mgr->active_index();
    ASSERT_NE(ui.fig_mgr->get_figure(shown), nullptr);
    ASSERT_EQ(ui.fig_mgr->get_figure(shown)->axes()[0]->series().size(), 1u);

    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* second = wm->windows().back();
    ASSERT_TRUE(second != main_win && second->ui_ctx && second->ui_ctx->fig_mgr);
    FigureManager& fm2 = *second->ui_ctx->fig_mgr;
    ASSERT_EQ(fm2.count(), 1u);
    Figure* fresh = fm2.get_figure(fm2.figure_ids().front());
    ASSERT_NE(fresh, nullptr);
    size_t series = 0;
    for (const auto& ax : fresh->axes())
        series += ax ? ax->series().size() : 0;
    EXPECT_EQ(series, 0u) << "the new window holds a copy of the active figure";
    // The first window is unchanged.
    EXPECT_EQ(ui.fig_mgr->count(), 1u);
    EXPECT_EQ(ui.fig_mgr->active_index(), shown);
}

// QA S2-25: a second window could not be closed from its UI, and Ctrl+W on
// its last figure left an empty start-page window behind.
TEST_F(WindowQuit, SecondWindowClosesWithItsLastFigureOrCloseWindow)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;

    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowUIContext& ui2 = *wm->windows().back()->ui_ctx;
    ASSERT_TRUE(ui2.cmd_registry.execute("figure.close"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 1u)
        << "the second window stayed open without figures"
        << (ui2.document.prompt().is_open() ? ": an empty figure asked to be saved" : "");
    EXPECT_EQ(wm->windows().front(), main_win);

    // File > Close Window (Ctrl+Shift+W) closes a second window with its figures.
    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowUIContext& ui3 = *wm->windows().back()->ui_ctx;
    ASSERT_TRUE(ui3.cmd_registry.execute("figure.new"));
    steps(3);
    ASSERT_TRUE(ui3.cmd_registry.execute("app.close_window"));
    steps(3);
    // Unsaved changes (the new tab) ask first, like the title-bar close.
    if (wm->window_count() == 2u)
    {
        ASSERT_TRUE(ui3.document.prompt().is_open());
        ui3.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
        steps(3);
    }
    EXPECT_EQ(wm->window_count(), 1u);

    // The only window keeps its start page when its last figure closes.
    ui.document.absorb_external_changes();
    ASSERT_TRUE(ui.cmd_registry.execute("figure.close"));
    steps(3);
    EXPECT_EQ(wm->window_count(), 1u);
    EXPECT_EQ(ui.fig_mgr->count(), 0u);
}

// QA S2-26: a tab dropped on another window's tab strip split that pane
// (the strip is inside the pane's top edge zone) instead of joining its tabs.
TEST_F(WindowQuit, TabDroppedOnAnotherWindowsTabStripJoinsItsTabs)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    const FigureId   first    = ui.fig_mgr->active_index();

    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* second = wm->windows().back();
    const FigureId moved  = second->ui_ctx->fig_mgr->figure_ids().front();

    auto panes = ui.dock_system.split_view().all_panes();
    ASSERT_EQ(panes.size(), 1u);
    const Rect b = panes.front()->bounds();
    ASSERT_GT(b.h, 4.0f * SplitPane::PANE_TAB_HEIGHT);

    // On the tab strip: join the tabs.  Just below it: still a split.
    const float on_tabs = b.y + SplitPane::PANE_TAB_HEIGHT * 0.5f;
    EXPECT_EQ(wm->compute_cross_window_drop_zone(main_win->id, b.x + b.w * 0.5f, b.y + 30.0f), 3);
    const int zone = wm->compute_cross_window_drop_zone(main_win->id, b.x + b.w * 0.5f, on_tabs);
    EXPECT_EQ(zone, 5);
    const auto info = wm->cross_window_drop_info();
    EXPECT_EQ(info.target_figure_id, first);

    app_->session()->queue_move(
        {moved, main_win->id, info.zone, info.hx, info.hy, info.target_figure_id});
    steps(4);
    EXPECT_FALSE(ui.dock_system.is_split()) << "the drop split the pane";
    EXPECT_EQ(ui.fig_mgr->count(), 2u);
    auto* pane = ui.dock_system.split_view().all_panes().front();
    EXPECT_TRUE(pane->has_figure(first));
    EXPECT_TRUE(pane->has_figure(moved));
}

// Don't Save in one window, then Cancel in the other: Exit is cancelled and
// both windows stay.  The first window's answer counted for that Exit only,
// so closing it later asks again instead of dropping its changes.
TEST_F(WindowQuit, AnswersFromACancelledExitDoNotCarryOver)
{
    WindowManager* wm = app_->window_manager();
    ASSERT_EQ(wm->window_count(), 1u);
    WindowContext* main_win = wm->windows().front();
    ASSERT_TRUE(main_win && main_win->ui_ctx);
    WindowUIContext& ui = *main_win->ui_ctx;
    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* second = nullptr;
    for (WindowContext* w : wm->windows())
        if (w != main_win)
            second = w;
    ASSERT_TRUE(second && second->ui_ctx);

    // Both windows have unsaved changes.
    ui.document.mark_modified();
    second->ui_ctx->document.mark_modified();

    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    steps(2);
    DocumentSession& first_doc  = ui.document;
    DocumentSession& second_doc = second->ui_ctx->document;
    // Whichever window asks first gets Don't Save, the other one Cancel.
    DocumentSession& asked_first  = first_doc.prompt().is_open() ? first_doc : second_doc;
    DocumentSession& asked_second = &asked_first == &first_doc ? second_doc : first_doc;
    ASSERT_TRUE(asked_first.prompt().is_open());
    asked_first.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    steps(2);
    ASSERT_TRUE(asked_second.prompt().is_open());
    asked_second.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    steps(2);
    ASSERT_EQ(wm->window_count(), 2u);

    // Closing the window that said Don't Save asks again.
    WindowContext* answered = &asked_first == &first_doc ? main_win : second;
    wm->request_close(answered->id);
    steps(2);
    EXPECT_TRUE(asked_first.prompt().is_open()) << "the old Don't Save answer was reused";
    EXPECT_EQ(wm->window_count(), 2u);
    asked_first.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
    steps(1);
}

// Tearing a tab off (or moving it) starts a new window: the unsaved changes of
// the figure go with it, so closing that window asks.
TEST_F(WindowQuit, TornOffFigureKeepsItsUnsavedChanges)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    const FigureId   first    = ui.fig_mgr->active_index();
    ASSERT_TRUE(ui.cmd_registry.execute("figure.new"));
    steps(3);
    ASSERT_EQ(ui.fig_mgr->count(), 2u);

    // An edit of the user.
    ui.fig_mgr->get_figure(first)->axes_mut()[0]->title("edited");
    steps(2);
    ASSERT_TRUE(ui.document.is_figure_modified(first));

    app_->session()->queue_detach({first, 640, 480, "torn", 50, 50});
    steps(4);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* torn = wm->windows().back();
    ASSERT_TRUE(torn != main_win && torn->ui_ctx);
    ASSERT_TRUE(torn->ui_ctx->document.is_modified()) << "the edit was thrown away";

    wm->request_close(torn->id);
    steps(2);
    ASSERT_EQ(wm->window_count(), 2u);
    EXPECT_TRUE(torn->ui_ctx->document.prompt().is_open());
    torn->ui_ctx->document.resolve_prompt(UnsavedChangesPrompt::Choice::Cancel);
}

// A second file is added to the file of the window; its toast can still give it
// a window of its own, where saving writes only that file.
TEST_F(WindowQuit, AnAddedFileMovesToAWindowOfItsOwn)
{
    namespace fs       = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "spectra_added_file_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    const FigureId   first    = ui.fig_mgr->active_index();
    // Written on another thread: a later frame takes it in.
    bool saved = false;
    ui.document.save_to((dir / "a.spectra").string(), [&saved](bool ok) { saved = ok; });
    EXPECT_TRUE(ui.document.saving());
    for (int i = 0; i < 500 && !saved; ++i)
        steps(1);
    ASSERT_TRUE(saved);
    fs::copy_file(dir / "a.spectra", dir / "b.spectra");
    ui.open_file_fn((dir / "b.spectra").string());
    steps(3);
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    ASSERT_FALSE(ui.toasts.toasts().empty());
    const auto toast = ui.toasts.toasts().back();
    ASSERT_EQ(toast.action_label, "Open in New Window") << toast.title;
    toast.action();
    steps(4);

    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* second = wm->windows().back();
    ASSERT_TRUE(second != main_win && second->ui_ctx);
    EXPECT_EQ(ui.fig_mgr->figure_ids(), std::vector<FigureId>{first});
    EXPECT_EQ(fs::path(ui.document.path()).filename(), "a.spectra");
    EXPECT_FALSE(ui.document.is_modified());
    EXPECT_EQ(fs::path(second->ui_ctx->document.path()).filename(), "b.spectra");
    EXPECT_FALSE(second->ui_ctx->document.is_modified());

    // Only the file of its own window knows about an edit.
    const FigureId moved = second->ui_ctx->fig_mgr->figure_ids().front();
    second->ui_ctx->fig_mgr->get_figure(moved)->axes_mut()[0]->title("edited");
    steps(2);
    EXPECT_TRUE(second->ui_ctx->document.is_modified());
    EXPECT_FALSE(ui.document.is_modified());
    fs::remove_all(dir);
}

// The last tab of a window dropped on another window: the empty window goes
// away, asks nothing, and File > Exit still works.
TEST_F(WindowQuit, WindowWhoseLastTabMovedAwayIsGone)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext* second = wm->windows().back();
    const FigureId moved  = second->ui_ctx->fig_mgr->figure_ids().front();
    second->ui_ctx->fig_mgr->get_figure(moved)->axes_mut()[0]->line(std::vector<float>{0.0f, 1.0f},
                                                                    std::vector<float>{0.0f, 1.0f});
    steps(2);
    ASSERT_TRUE(second->ui_ctx->document.is_modified());

    app_->session()->queue_move({moved, main_win->id, 0, 0.0f, 0.0f, INVALID_FIGURE_ID});
    steps(4);
    ASSERT_EQ(wm->window_count(), 1u) << "the hidden empty window is still there";
    EXPECT_TRUE(ui.document.is_modified()) << "the moved figure lost its unsaved state";

    ASSERT_TRUE(ui.cmd_registry.execute("app.quit"));
    steps(2);
    ASSERT_TRUE(ui.document.prompt().is_open());
    ui.document.resolve_prompt(UnsavedChangesPrompt::Choice::DontSave);
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
}

// The first window closes while the second stays: nothing keeps using the UI
// of the closed one.
TEST_F(WindowQuit, UiContextIsThatOfAnOpenWindow)
{
    WindowManager*   wm       = app_->window_manager();
    WindowContext*   main_win = wm->windows().front();
    WindowUIContext& ui       = *main_win->ui_ctx;
    EXPECT_EQ(app_->ui_context(), &ui);
    ASSERT_TRUE(ui.cmd_registry.execute("app.new_window"));
    steps(3);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowContext*   second = wm->windows().back();
    WindowUIContext* ui2    = second->ui_ctx.get();

    // On its way out already counts as closed.
    main_win->should_close = true;
    EXPECT_EQ(wm->first_ui_context(), ui2);
    main_win->should_close = false;

    ui.document.absorb_external_changes();
    wm->request_close(main_win->id);
    steps(2);
    ASSERT_EQ(wm->window_count(), 1u);
    EXPECT_EQ(app_->ui_context(), ui2);

    ui2->document.absorb_external_changes();
    wm->request_close(second->id);
    app_->step();
    EXPECT_EQ(wm->window_count(), 0u);
    EXPECT_EQ(app_->ui_context(), nullptr);
}

// Points appended by a thread show at once: the series wakes a resting window,
// and a thread that goes on after the window closed does no harm.
TEST_F(WindowQuit, ThreadSafeSeriesWakesTheWindow)
{
    WindowManager*   wm = app_->window_manager();
    WindowUIContext& ui = *wm->windows().front()->ui_ctx;
    Series&          s  = *ui.fig_mgr->active_figure()->axes()[0]->series()[0];
    EXPECT_FALSE(s.has_wake_fn());
    s.set_thread_safe(true);
    app_->step();
    EXPECT_TRUE(s.has_wake_fn());

    const auto wake = wm->waker();
    wake();
    wm->shutdown();
    wake();
}

// A tab flicked out of the window: the button is up by the time the release
// arrives, so it counts even right after the preview was shown.
TEST_F(WindowQuit, QuickReleaseAfterTearOffIsNotLost)
{
    WindowManager* wm  = app_->window_manager();
    auto*          win = static_cast<GLFWwindow*>(wm->windows().front()->glfw_window);
    wm->begin_mouse_release_tracking();
    EXPECT_TRUE(wm->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT));
    GLFWmousebuttonfun callback = glfwSetMouseButtonCallback(win, nullptr);
    glfwSetMouseButtonCallback(win, callback);
    ASSERT_NE(callback, nullptr);
    callback(win, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    EXPECT_FALSE(wm->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT))
        << "the preview stays on the cursor";
    wm->end_mouse_release_tracking();
}

// An animation with an end stops there; the window and its work stay.
TEST_F(WindowQuit, FiniteAnimationLeavesTheWindowOpen)
{
    WindowUIContext& ui   = *app_->window_manager()->windows().front()->ui_ctx;
    Figure&          fig  = *ui.fig_mgr->active_figure();
    float            last = -1.0f;
    fig.animate().duration(0.1f).on_frame([&](Frame& f) { last = f.elapsed_sec; }).play();
    ui.timeline_editor.play();
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < end)
        steps(1);
    EXPECT_FALSE(app_->session()->should_exit()) << "the app closed itself";
    EXPECT_EQ(app_->window_manager()->window_count(), 1u);
    EXPECT_FLOAT_EQ(last, 0.1f);
    EXPECT_EQ(ui.timeline_editor.playback_state(), PlaybackState::Stopped);
}

// Whoever keeps a window's UI asks again after a close: the first window may be
// the one that went.
TEST_F(WindowQuit, FirstUiContextIsOneOfAWindowStillOpen)
{
    WindowManager*   wm    = app_->window_manager();
    WindowContext*   first = wm->windows().front();
    WindowUIContext* gone  = first->ui_ctx.get();
    ASSERT_EQ(wm->first_ui_context(), gone);
    const FigureId id     = app_->figure_registry().register_figure(std::make_unique<Figure>());
    WindowContext* second = wm->create_window_with_ui(400, 300, "second", id);
    ASSERT_NE(second, nullptr);
    steps(1);
    EXPECT_EQ(wm->first_ui_context(), gone);
    wm->retire_window(*first);
    EXPECT_EQ(wm->first_ui_context(), second->ui_ctx.get()) << "a closing window does not count";
    steps(2);
    ASSERT_EQ(wm->window_count(), 1u);
    EXPECT_EQ(wm->first_ui_context(), second->ui_ctx.get());
}

// A new window is shown with its first frame, not empty before it, and at the
// place it was given.
TEST_F(WindowQuit, WindowsAreListedUnderSpectra)
{
    EXPECT_EQ(app_->window_manager()->desktop_app_id(), "spectra");
}

TEST_F(WindowQuit, NewWindowIsShownWithItsFirstFrame)
{
    WindowManager* wm = app_->window_manager();
    EXPECT_FALSE(wm->windows().front()->awaiting_first_frame);
    const FigureId id  = app_->figure_registry().register_figure(std::make_unique<Figure>());
    WindowContext* win = wm->create_window_with_ui(400, 300, "second", id, 120, 130);
    ASSERT_NE(win, nullptr);
    auto* glfw_win = static_cast<GLFWwindow*>(win->glfw_window);
    EXPECT_EQ(glfwGetWindowAttrib(glfw_win, GLFW_VISIBLE), GLFW_FALSE);
    steps(1);
    EXPECT_FALSE(win->awaiting_first_frame);
    EXPECT_EQ(glfwGetWindowAttrib(glfw_win, GLFW_VISIBLE), GLFW_TRUE);
}

TEST_F(WindowQuit, NothingOfAMinimisedWindowIsVisible)
{
    EXPECT_FALSE(WindowManager::nothing_visible(false, 640, 480));
    EXPECT_TRUE(WindowManager::nothing_visible(true, 640, 480));
    EXPECT_TRUE(WindowManager::nothing_visible(false, 0, 0)) << "minimised on Windows";
    EXPECT_FALSE(app_->window_manager()->is_minimized(*app_->window_manager()->windows().front()));
}

// Two windows with unsaved changes when the app was killed.
class WindowRecovery : public WindowQuit
{
   protected:
    void before_start() override
    {
        namespace fs = std::filesystem;
        fs::create_directories(DocumentSession::default_autosave_dir());
        Figure fig;
        test::build_fixture_figure(fig);
        const auto now = fs::file_time_type::clock::now();
        for (int i = 0; i < 2; ++i)
        {
            std::ostringstream blob(std::ios::binary);
            FigureSerializer::save(blob, fig);
            const std::string file = DocumentSession::default_autosave_dir() + "/autosave-999997-"
                                     + (i == 0 ? "aa" : "bb") + ".spectra";
            std::ofstream(file, std::ios::binary)
                << WorkspaceDocument::encode({"{}", {blob.str()}});
            fs::last_write_time(file, now - std::chrono::minutes(i));
            DocumentSession::RecoveryInfo info;
            info.original_path = paths_[i];
            info.figures       = 1;
            DocumentSession::write_recovery_info(file, info);
        }
    }
    const std::string paths_[2] = {"/nowhere/first.spectra", "/nowhere/second.spectra"};
};

// Both came back as tabs of one untitled window.
TEST_F(WindowRecovery, EachWorkspaceGetsItsWindowAndItsFile)
{
    if (DocumentSession::process_alive(999997))
        GTEST_SKIP() << "test pid is in use";
    namespace fs         = std::filesystem;
    WindowManager*   wm  = app_->window_manager();
    WindowUIContext& one = *wm->windows().front()->ui_ctx;
    ASSERT_EQ(one.document.recovery_files().size(), 2u);
    const std::string              second_file = one.document.recovery_files()[1];
    const std::vector<std::string> data{fs::absolute("imu.csv").lexically_normal().string()};
    one.data_sidebar.add_unloaded_files(data);
    ASSERT_EQ(one.document.restore_recovery(), 2u);
    steps(4);
    ASSERT_EQ(wm->window_count(), 2u);
    WindowUIContext* two = nullptr;
    for (WindowContext* w : wm->windows())
        if (w->ui_ctx.get() != &one)
            two = w->ui_ctx.get();
    ASSERT_NE(two, nullptr);
    size_t i = 0;
    for (WindowUIContext* ui : {&one, two})
    {
        EXPECT_EQ(ui->document.path(), paths_[i++]);
        EXPECT_TRUE(ui->document.is_modified());
        EXPECT_EQ(ui->fig_mgr->count(), 1u);
        EXPECT_NE(ui->fig_mgr->get_figure(ui->fig_mgr->active_index()), nullptr);
        EXPECT_EQ(ui->data_sidebar.files(), data);
    }
    // The copy belongs to the new window now, until its autosave has the work.
    const auto left = []
    {
        size_t n = 0;
        for (const auto& e : fs::directory_iterator(DocumentSession::default_autosave_dir()))
            n += e.path().filename().string().starts_with("recovering-")
                         && e.path().extension() == ".spectra"
                     ? 1
                     : 0;
        return n;
    };
    EXPECT_FALSE(fs::exists(second_file));
    EXPECT_EQ(left(), 2u);
    wm->flush_autosaves();
    EXPECT_EQ(left(), 0u);
    for (WindowUIContext* ui : {&one, two})
    {
        EXPECT_TRUE(fs::exists(ui->document.autosave().autosave_path()));
        ui->document.closing();
    }
}

// Log-out, shutdown, kill.  The last test: the request stays for the process.
TEST_F(WindowQuit, ExitBySignalKeepsTheLastEdits)
{
    namespace fs        = std::filesystem;
    WindowUIContext& ui = *app_->window_manager()->windows().front()->ui_ctx;
    ui.fig_mgr->get_figure(ui.fig_mgr->active_index())->axes()[0]->title("just now");
    const std::string file = ui.document.autosave().autosave_path();
    EXPECT_FALSE(fs::exists(file));
    App::request_exit();
    app_->shutdown_runtime();
    EXPECT_TRUE(fs::exists(file));
    fs::remove(file);
    fs::remove(DocumentSession::recovery_info_path(file));
}

// Starts Spectra again and again with settings of its own.
class WindowAsItWasLeft : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!has_display())
            GTEST_SKIP() << "No display (run under xvfb-run)";
        dir_ = std::filesystem::temp_directory_path() / "spectra_window_as_left";
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
        env_.set(dir_.string());
        start();
    }

    void TearDown() override
    {
        end();
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    void start(bool remember = true)
    {
        app_ = std::make_unique<App>(
            AppConfig{.headless = false, .socket_path = "", .remember_window = remember});
        app_->figure({.width = 640, .height = 480}).subplot(1, 1, 1);
        app_->init_runtime();
        if (!app_->backend() || app_->backend()->swapchain_width() == 0 || !app_->session()
            || !app_->window_manager())
            GTEST_SKIP() << "No windowed Vulkan backend";
        steps(4);
    }

    void end()
    {
        if (app_)
            app_->shutdown_runtime();
        app_.reset();
    }

    void steps(int n)
    {
        for (int i = 0; i < n; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("window as left test");
            app_->step();
        }
    }

    WindowContext&              window() { return *app_->window_manager()->windows().front(); }
    LayoutManager&              layout() { return window().ui_ctx->imgui_ui->get_layout_manager(); }
    ui::shell::SpectraAppShell& shell() { return *window().ui_ctx->app_shell; }

    void place(int x, int y, int w, int h)
    {
        auto* os = static_cast<GLFWwindow*>(window().glfw_window);
        glfwSetWindowSize(os, w, h);
        glfwSetWindowPos(os, x, y);
        steps(4);
    }

    // Until the panels have stopped sliding.
    void settle()
    {
        steps(4);
        for (int i = 0; i < 2000 && layout().is_animating(); ++i)
            steps(1);
        EXPECT_FALSE(layout().is_animating());
        steps(2);
    }

    // Where it is; the window system may need a moment.
    void expect_at(int x, int y, int w, int h)
    {
        WindowRect  at;
        const auto* os = static_cast<GLFWwindow*>(window().glfw_window);
        for (int i = 0; i < 50; ++i)
        {
            glfwGetWindowPos(const_cast<GLFWwindow*>(os), &at.x, &at.y);
            glfwGetWindowSize(const_cast<GLFWwindow*>(os), &at.w, &at.h);
            if (at == WindowRect{x, y, w, h})
                break;
            steps(1);
        }
        EXPECT_EQ(at, (WindowRect{x, y, w, h}))
            << at.x << "," << at.y << " " << at.w << "x" << at.h;
    }

    ui::settings::SettingsData saved() const
    {
        ui::settings::SettingsStore store;
        store.load((dir_ / "settings.json").string());
        return store.data();
    }

    test::EnvGuard        env_{"SPECTRA_CONFIG_DIR"};
    std::filesystem::path dir_;
    std::unique_ptr<App>  app_;
};

TEST_F(WindowAsItWasLeft, SizePlaceAndPanelsComeBack)
{
    place(90, 70, 1300, 700);   // room for two panels
    layout().set_left_panel_width(311.0f);
    layout().set_inspector_width(333.0f);
    shell().set_panel_visible("core.data", true);
    shell().set_panel_visible("core.logs", true);
    layout().set_nav_rail_expanded(true);
    settle();
    end();
    EXPECT_TRUE(saved().window);

    start();
    expect_at(90, 70, 1300, 700);
    EXPECT_FLOAT_EQ(layout().left_panel_width(), 311.0f);
    EXPECT_FLOAT_EQ(layout().inspector_width(), 333.0f);
    EXPECT_TRUE(layout().is_nav_rail_expanded());
    EXPECT_EQ(shell().open_panels(), (std::vector<std::string>{"core.data", "core.logs"}));
    // Nothing moves by itself, start after start.
    settle();
    end();
    const auto once = saved().window;
    start();
    settle();
    end();
    EXPECT_EQ(saved().window, once);
}

// The very first window, closed where it opened.
TEST_F(WindowAsItWasLeft, AWindowThatWasNotMovedIsRememberedToo)
{
    shell().set_panel_visible("core.data", true);
    steps(2);
    end();
    EXPECT_TRUE(saved().window);
    start();
    EXPECT_EQ(shell().open_panels(), (std::vector<std::string>{"core.data"}));
}

// "Reset all settings" forgets the window, also one that opened as it was left.
TEST_F(WindowAsItWasLeft, AWindowThatWasForgottenIsRememberedWhenItCloses)
{
    place(90, 70, 900, 610);
    end();
    start();
    window().ui_ctx->settings_store->data_mut().window = {};
    end();
    EXPECT_EQ(saved().window.at.rect, (WindowRect{90, 70, 900, 610}));
}

TEST_F(WindowAsItWasLeft, ASecondSpectraOpensBesideTheFirst)
{
    place(90, 70, 900, 610);
    end();
    // What the first program holds while it runs.
    const auto first = platform::FileLock::take(dir_ / "window-0.lock");
    ASSERT_TRUE(first);
    start();
    expect_at(120, 100, 900, 610);
    // It was not moved, so the next one opens where the first is.
    end();
    EXPECT_EQ(saved().window.at.rect, (WindowRect{90, 70, 900, 610}));
}

// The desktop lists a window under the app that opened it, whatever other apps the
// process has: a file is exported with a headless one.
TEST(WindowIdentity, IsThatOfTheAppOfTheWindow)
{
    if (!has_display())
        GTEST_SKIP() << "no display";
    App addon(AppConfig{.headless = false, .socket_path = "", .addon_args = {"PX4"}});
    addon.init_runtime();
    if (!addon.window_manager())
        GTEST_SKIP() << "No windowed Vulkan backend";
    {
        App exporting(AppConfig{.headless = true, .socket_path = ""});
        EXPECT_EQ(addon.window_manager()->desktop_app_id(), "spectra-px4");
    }
    addon.shutdown_runtime();
}

TEST_F(WindowAsItWasLeft, OnlyWhenTheSettingIsOn)
{
    place(90, 70, 900, 610);
    end();
    ui::settings::SettingsStore store;
    ASSERT_TRUE(store.load((dir_ / "settings.json").string()));
    store.data_mut().remember_window = false;
    ASSERT_TRUE(store.save());
    start();
    int w = 0;
    int h = 0;
    glfwGetWindowSize(static_cast<GLFWwindow*>(window().glfw_window), &w, &h);
    EXPECT_NE(w, 900);
    place(20, 20, 700, 500);
    end();
    EXPECT_EQ(saved().window.at.rect.w, 900);
}

// A C++ program that shows a figure with the library.
TEST_F(WindowAsItWasLeft, NotForAProgramThatUsesTheLibrary)
{
    place(90, 70, 900, 610);
    end();
    start(/*remember=*/false);
    int w = 0;
    int h = 0;
    glfwGetWindowSize(static_cast<GLFWwindow*>(window().glfw_window), &w, &h);
    EXPECT_NE(w, 900);
    place(20, 20, 700, 500);
    end();
    EXPECT_EQ(saved().window.at.rect.w, 900);
}

TEST_F(WindowAsItWasLeft, TheFullscreenCanvasIsNotTheLayout)
{
    shell().set_panel_visible("core.data", true);
    steps(2);
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("view.fullscreen"));
    steps(2);
    EXPECT_FALSE(layout().is_left_panel_visible());
    end();
    EXPECT_EQ(saved().window.panels, (std::vector<std::string>{"core.data"}));
}

TEST_F(WindowAsItWasLeft, ResetLayoutGoesBackToTheUsualPanels)
{
    shell().set_panel_visible("core.data", true);
    layout().set_left_panel_width(420.0f);
    layout().set_nav_rail_expanded(true);
    steps(2);
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("panel.reset_layout"));
    steps(2);
    EXPECT_TRUE(shell().open_panels().empty());
    EXPECT_FLOAT_EQ(layout().left_panel_width(), LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
    EXPECT_FALSE(layout().is_nav_rail_expanded());
}

// With several windows the one that was used last counts.
TEST_F(WindowAsItWasLeft, ExitRemembersTheWindowUsedLast)
{
    place(90, 70, 900, 610);
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("app.new_window"));
    steps(6);
    ASSERT_EQ(app_->window_manager()->windows().size(), 2u);
    WindowContext* second = app_->window_manager()->windows().back();
    auto*          os     = static_cast<GLFWwindow*>(second->glfw_window);
    glfwSetWindowSize(os, 720, 520);
    glfwSetWindowPos(os, 200, 150);
    glfwFocusWindow(os);
    steps(6);
    if (second->z_order <= window().z_order)
        GTEST_SKIP() << "the window system gave no focus";
    ASSERT_TRUE(second->ui_ctx->cmd_registry.execute("app.quit"));
    steps(6);
    end();
    EXPECT_EQ(saved().window.at.rect, (WindowRect{200, 150, 720, 520}));
}

#endif   // SPECTRA_USE_GLFW && SPECTRA_USE_IMGUI
