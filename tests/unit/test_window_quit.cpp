// File > Exit with a second window open (QA S2-01).  Exit asks about unsaved
// changes before it closes any window, so Cancel leaves every window as it
// was, and opening the second window (Ctrl+Shift+N) keeps the figure the
// first window shows.  Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <cstdlib>
#include <memory>
#include <vector>

#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/document_session.hpp"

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
        app_     = std::make_unique<App>(AppConfig{.headless = false, .socket_path = ""});
        auto& ax = app_->figure({.width = 640, .height = 480}).subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 0.0f});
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

#endif   // SPECTRA_USE_GLFW && SPECTRA_USE_IMGUI
