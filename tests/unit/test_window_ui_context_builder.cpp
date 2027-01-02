#include <gtest/gtest.h>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <fstream>
#include <memory>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>

#include "app/inproc_topic_server.hpp"
#include "io/export_registry.hpp"
#include "ui/app/commands/export_paths.hpp"
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/app/window_ui_context_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/shortcut_manager.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/dialogs/file_dialog.hpp"
#include "ui/native_dialog_policy.hpp"
#include "ui/overlay/overlay_registry.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/plugin_api.hpp"
#include "shortcut_consistency.hpp"

using namespace spectra;

#ifdef SPECTRA_USE_IMGUI

class WindowUIContextBuilderTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();

        auto fig1 = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
        fig1->subplot(1, 1, 1);
        primary_id_ = registry_.register_figure(std::move(fig1));

        auto fig2 = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        fig2->subplot(1, 1, 1);
        secondary_id_ = registry_.register_figure(std::move(fig2));
    }

    void TearDown() override { ui::ThemeManager::set_current(nullptr); }

    FigureRegistry         registry_;
    ui::ThemeManager       theme_mgr_;
    PluginManager          plugin_manager_;
    ExportFormatRegistry   export_registry_;
    OverlayRegistry        overlay_registry_;
    SeriesClipboard        shared_clipboard_;
    Figure*                active_figure_    = nullptr;
    FigureId               active_figure_id_ = INVALID_FIGURE_ID;
    FigureRegistry::IdType primary_id_       = INVALID_FIGURE_ID;
    FigureRegistry::IdType secondary_id_     = INVALID_FIGURE_ID;
};

TEST_F(WindowUIContextBuilderTest, BuildsHeadlessSafeContextWithSharedServices)
{
    WindowUIContextBuildOptions options;
    options.registry               = &registry_;
    options.theme_mgr              = &theme_mgr_;
    options.initial_figure_id      = secondary_id_;
    options.active_figure          = &active_figure_;
    options.active_figure_id       = &active_figure_id_;
    options.plugin_manager         = &plugin_manager_;
    options.export_format_registry = &export_registry_;
    options.overlay_registry       = &overlay_registry_;
    options.series_clipboard       = &shared_clipboard_;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(ui_ctx->fig_mgr, nullptr);

    EXPECT_EQ(ui_ctx->theme_mgr, &theme_mgr_);
    EXPECT_EQ(ui_ctx->plugin_manager, &plugin_manager_);
    EXPECT_EQ(ui_ctx->overlay_registry, &overlay_registry_);

    const auto& figure_ids = ui_ctx->fig_mgr->figure_ids();
    ASSERT_EQ(figure_ids.size(), 1u);
    EXPECT_EQ(figure_ids.front(), secondary_id_);

    EXPECT_EQ(active_figure_id_, secondary_id_);
    EXPECT_EQ(active_figure_, registry_.get(secondary_id_));

    EXPECT_NE(ui_ctx->cmd_registry.find("view.reset"), nullptr);
    EXPECT_EQ(ui_ctx->shortcut_mgr.command_for_shortcut(Shortcut::from_string("Ctrl+K")),
              "app.command_palette");
    EXPECT_EQ(ui_ctx->imgui_ui, nullptr);
}

// Overwrites a stretch of stack below the caller, where the build function's
// locals lived.  A command that kept a reference to one of them then reads
// garbage instead of a stale but intact value.
[[gnu::noinline]] static void scribble_stack()
{
    volatile unsigned char junk[64 * 1024];
    std::memset(const_cast<unsigned char*>(junk), 0xA5, sizeof(junk));
}

// Commands must not keep references into register_standard_commands():
// its CommandContext is a local.  Sonify read ctx.ui_ctx when it ran and
// crashed (QA recheck S6-R1).
TEST_F(WindowUIContextBuilderTest, SonifyCommandRunsAfterRegistrationReturned)
{
    WindowUIContextBuildOptions options;
    options.registry               = &registry_;
    options.theme_mgr              = &theme_mgr_;
    options.initial_figure_id      = primary_id_;
    options.active_figure          = &active_figure_;
    options.active_figure_id       = &active_figure_id_;
    options.plugin_manager         = &plugin_manager_;
    options.export_format_registry = &export_registry_;
    options.overlay_registry       = &overlay_registry_;
    options.series_clipboard       = &shared_clipboard_;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(active_figure_, nullptr);
    ASSERT_NE(ui_ctx->cmd_registry.find("accessibility.sonify_series"), nullptr);

    std::vector<float> x(256), y(256);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 32);
    }
    active_figure_->subplot(1, 1, 1).line(x, y);

    // The command asks where to write the WAV (QA S6-20); with native
    // dialogs off that is the in-app prompt.
    namespace fs       = std::filesystem;
    const fs::path old = fs::current_path();
    const fs::path dir = fs::temp_directory_path() / "spectra_test_sonify_cmd";
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::current_path(dir);
    const bool native_was = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    auto& dialogs = FileDialogService::instance();
    dialogs.cancel();

    scribble_stack();
    const bool        ran            = ui_ctx->cmd_registry.execute("accessibility.sonify_series");
    const bool        asked          = dialogs.prompt_open();
    const std::string default_name   = dialogs.current_request().default_name;
    const bool        wrote_into_cwd = fs::exists(dir / "spectra_sonify.wav");
    bool              wrote          = false;
    if (asked)
    {
        dialogs.set_prompt_text((dir / "tone").string());
        dialogs.submit_prompt();
        wrote = fs::exists(dir / "tone.wav");
    }
    dialogs.cancel();
    set_native_dialogs_enabled(native_was);
    fs::current_path(old);
    fs::remove_all(dir);
    EXPECT_TRUE(ran);
    EXPECT_TRUE(asked);
    EXPECT_EQ(fs::path(default_name).extension(), ".wav");
    EXPECT_FALSE(wrote_into_cwd);
    EXPECT_TRUE(wrote);
}

// QA S6-20: Export Accessible HTML Table wrote spectra_data.html into the
// working directory with no dialog; it now asks where, like every export.
TEST_F(WindowUIContextBuilderTest, HtmlTableExportAsksWhereToWrite)
{
    WindowUIContextBuildOptions options;
    options.registry               = &registry_;
    options.theme_mgr              = &theme_mgr_;
    options.initial_figure_id      = primary_id_;
    options.active_figure          = &active_figure_;
    options.active_figure_id       = &active_figure_id_;
    options.plugin_manager         = &plugin_manager_;
    options.export_format_registry = &export_registry_;
    options.overlay_registry       = &overlay_registry_;
    options.series_clipboard       = &shared_clipboard_;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(active_figure_, nullptr);
    active_figure_->subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f, 2.0f},
                                          std::vector<float>{1.0f, 3.0f, 2.0f});

    namespace fs       = std::filesystem;
    const fs::path old = fs::current_path();
    const fs::path dir = fs::temp_directory_path() / "spectra_test_html_cmd";
    fs::remove_all(dir);
    fs::create_directories(dir / "out");
    fs::current_path(dir);
    const bool native_was = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    auto& dialogs = FileDialogService::instance();
    dialogs.cancel();
    // A window that exported before starts there.
    ui_ctx->last_export_dir = (dir / "out").string();

    ui_ctx->cmd_registry.execute("data.export_html_table");
    const bool        asked     = dialogs.prompt_open();
    const std::string start_dir = dialogs.current_request().start_dir;
    const std::string name      = dialogs.current_request().default_name;
    bool              wrote     = false;
    if (asked)
    {
        dialogs.set_prompt_text((dir / "out" / "table").string());
        dialogs.submit_prompt();
        wrote = fs::exists(dir / "out" / "table.html");
    }
    const bool wrote_into_cwd = fs::exists(dir / "spectra_data.html");
    dialogs.cancel();
    set_native_dialogs_enabled(native_was);
    fs::current_path(old);
    fs::remove_all(dir);
    EXPECT_TRUE(asked);
    EXPECT_EQ(start_dir, (dir / "out").string());
    EXPECT_EQ(fs::path(name).extension(), ".html");
    EXPECT_TRUE(wrote);
    EXPECT_FALSE(wrote_into_cwd);
    ASSERT_FALSE(ui_ctx->toasts.toasts().empty());
    EXPECT_EQ(ui_ctx->toasts.toasts().back().title, "Exported table.html");
}

// The CSV export wrote over the recording it had plotted.
TEST_F(WindowUIContextBuilderTest, KnowsTheCsvFilesThatArePlotted)
{
    WindowUIContextBuildOptions options;
    options.registry               = &registry_;
    options.theme_mgr              = &theme_mgr_;
    options.initial_figure_id      = primary_id_;
    options.active_figure          = &active_figure_;
    options.active_figure_id       = &active_figure_id_;
    options.plugin_manager         = &plugin_manager_;
    options.export_format_registry = &export_registry_;
    options.overlay_registry       = &overlay_registry_;
    options.series_clipboard       = &shared_clipboard_;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(active_figure_, nullptr);

    namespace fs       = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "spectra_test_plotted_csv";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string file  = (dir / "s.csv").string();
    const std::string other = (dir / "other.csv").string();
    std::ofstream(file) << "t,v\n0,1\n";
    std::ofstream(other) << "t,v\n0,1\n";
    ui_ctx->layout_session.csv_provider().set_file("s.csv", file);

    ASSERT_TRUE(ui_ctx->is_plotted_file);
    EXPECT_FALSE(ui_ctx->is_plotted_file(file));
    auto& line =
        active_figure_->subplot(1, 1, 1).line(std::vector<float>{0.0f}, std::vector<float>{1.0f});
    line.set_data_binding("csv://s.csv?x=t#v");
    EXPECT_TRUE(ui_ctx->is_plotted_file(file));
    EXPECT_TRUE(ui_ctx->is_plotted_file((dir / "." / "s.csv").string()));
    EXPECT_FALSE(ui_ctx->is_plotted_file(other));
    EXPECT_FALSE(ui_ctx->is_plotted_file((dir / "new.csv").string()));
    fs::remove_all(dir);
}

// QA S6-06: the first export started in $HOME (or wherever an earlier session
// exported), not next to the data on screen.
TEST(ExportStartDir, LastExportThenDataThenDocumentThenEarlierSession)
{
    EXPECT_EQ(choose_export_start_dir("/out", "/data", "/docs/a.spectra", "/old"), "/out");
    EXPECT_EQ(choose_export_start_dir("", "/data", "/docs/a.spectra", "/old"), "/data");
    EXPECT_EQ(choose_export_start_dir("", "", "/docs/a.spectra", "/old"), "/docs");
    EXPECT_EQ(choose_export_start_dir("", "", "", "/old"), "/old");
    EXPECT_EQ(choose_export_start_dir("", "", "", ""), "");
}

TEST_F(WindowUIContextBuilderTest, BuildsImGuiOnlyContextWithoutFigureManager)
{
    WindowUIContextBuildOptions options;
    options.theme_mgr = &theme_mgr_;
    options.mode      = WindowUIContextBuildMode::ImGuiOnly;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    EXPECT_EQ(ui_ctx->theme_mgr, &theme_mgr_);
    ASSERT_NE(ui_ctx->imgui_ui, nullptr);
    EXPECT_EQ(ui_ctx->fig_mgr, nullptr);
    EXPECT_EQ(ui_ctx->cmd_registry.count(), 0u);
}

TEST_F(WindowUIContextBuilderTest, BuildsMinimalHeadlessContext)
{
    WindowUIContextBuildOptions options;
    options.registry  = &registry_;
    options.theme_mgr = &theme_mgr_;
    options.mode      = WindowUIContextBuildMode::Headless;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(ui_ctx->fig_mgr, nullptr);
    EXPECT_EQ(ui_ctx->fig_mgr->figure_ids().size(), 2u);
    EXPECT_EQ(ui_ctx->imgui_ui, nullptr);
    EXPECT_EQ(ui_ctx->cmd_registry.count(), 0u);
}

TEST_F(WindowUIContextBuilderTest, CaptureHomeLimitsStoresAxesExtents)
{
    WindowUIContextBuildOptions options;
    options.registry          = &registry_;
    options.theme_mgr         = &theme_mgr_;
    options.initial_figure_id = primary_id_;

    auto ui_ctx = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(ui_ctx->fig_mgr, nullptr);

    Figure* fig = registry_.get(primary_id_);
    ASSERT_NE(fig, nullptr);
    auto& ax = fig->subplot(1, 1, 1);
    ax.xlim(1.0, 5.0);
    ax.ylim(-2.0, 3.0);

    capture_figure_home_limits(registry_, *ui_ctx->fig_mgr);

    const auto& vm  = ui_ctx->fig_mgr->state(primary_id_);
    const auto* lim = vm.home_limits_for(&ax);
    ASSERT_NE(lim, nullptr);
    EXPECT_DOUBLE_EQ(lim->x.min, 1.0);
    EXPECT_DOUBLE_EQ(lim->x.max, 5.0);
    EXPECT_DOUBLE_EQ(lim->y.min, -2.0);
    EXPECT_DOUBLE_EQ(lim->y.max, 3.0);
}

// S5-27: the Statistics table is a command the palette finds for "stats"
// and "statistics".
TEST_F(WindowUIContextBuilderTest, PaletteFindsTheStatisticsTable)
{
    WindowUIContextBuildOptions options;
    options.registry               = &registry_;
    options.theme_mgr              = &theme_mgr_;
    options.initial_figure_id      = primary_id_;
    options.active_figure          = &active_figure_;
    options.active_figure_id       = &active_figure_id_;
    options.plugin_manager         = &plugin_manager_;
    options.export_format_registry = &export_registry_;
    options.overlay_registry       = &overlay_registry_;
    options.series_clipboard       = &shared_clipboard_;
    auto ui_ctx                    = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);

    const Command* cmd = ui_ctx->cmd_registry.find("data.statistics");
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd->label, "Statistics...");
    for (const char* query : {"stats", "statistics"})
    {
        const auto results = ui_ctx->cmd_registry.search(query, 5);
        ASSERT_FALSE(results.empty()) << query;
        EXPECT_EQ(results.front().command->id, "data.statistics") << query;
    }
}

// S7-39: every key runs the command that shows it in menus and the palette.
// Close Pane declared Ctrl+Shift+W, which runs Close Window.
TEST(AppShortcutTable, MainAppKeysRunTheCommandsThatShowThem)
{
    spectra::test::MainAppWindow app;
    EXPECT_EQ(spectra::test::shortcut_table_problems(app.commands(), app.shortcuts()),
              std::vector<std::string>{});

    // The keys the adapter apps share with this table.
    auto runs = [&](const char* key)
    { return app.shortcuts().command_for_shortcut(Shortcut::from_string(key)); };
    EXPECT_EQ(runs("Ctrl+O"), "file.open");
    EXPECT_EQ(runs("Ctrl+S"), "file.save");
    EXPECT_EQ(runs("Ctrl+Shift+S"), "file.save_as");
    // Close Window exists only where the app has several windows (GLFW); in
    // an SDL3 build Ctrl+Shift+W is free rather than taken by Close Pane.
    if (app.commands().find("app.close_window"))
        EXPECT_EQ(runs("Ctrl+Shift+W"), "app.close_window");
    else
        EXPECT_EQ(runs("Ctrl+Shift+W"), "");
    EXPECT_EQ(runs("F12"), "tools.screenshot_window");
    EXPECT_EQ(runs("F1"), "help.shortcuts");
    EXPECT_NE(app.commands().find("help.about"), nullptr);
}

// "Plot" in the CSV picker, log fields and log presets work in every window,
// not only in the first one of an app.
TEST_F(WindowUIContextBuilderTest, FilePlotsGoToTheFigureOfTheWindow)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_NE(ui_ctx->imgui_ui, nullptr);

    ASSERT_TRUE(ui_ctx->imgui_ui->csv_plot_callback()) << "Plot does nothing";
    const auto path = std::filesystem::temp_directory_path() / "spectra_file_plots.csv";
    {
        std::ofstream out(path);
        out << "t,v\n0,1\n1,2\n2,4\n";
    }
    CsvPlotRequest request;
    request.path   = path.string();
    request.data   = std::make_shared<const CsvData>(parse_csv(path.string()));
    request.y_cols = {1};
    ui_ctx->imgui_ui->csv_plot_callback()(request);
    std::filesystem::remove(path);
    const Figure& shown = *registry_.get(secondary_id_);
    ASSERT_EQ(shown.axes()[0]->series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(shown.axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 3u);

    EXPECT_TRUE(ui_ctx->log_browser_panel.has_axes_provider());
    EXPECT_TRUE(ui_ctx->log_browser_panel.has_figure_factory());
}

// Histograms need a plot of their own, and a figure with a 3D plot has no room
// for another: they go into a new figure, wherever its 3D plot is.
TEST_F(WindowUIContextBuilderTest, FileHistogramNextToA3DPlotGetsANewFigure)
{
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        auto  owned = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        auto& in3d  = owned->subplot3d(1, 2, cell_3d);
        auto& in2d  = owned->subplot(1, 2, 3 - cell_3d);
        in2d.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
        const Figure&               mixed = *owned;
        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = registry_.register_figure(std::move(owned));
        options.create_imgui_integration = true;
        auto ui_ctx                      = build_window_ui_context(options);
        ASSERT_NE(ui_ctx, nullptr);

        const size_t   figures = registry_.all_ids().size();
        CsvPlotRequest request;
        request.path   = "f.csv";
        request.data   = std::make_shared<const CsvData>(parse_csv_text("t,v\n0,1\n1,2\n2,4\n"));
        request.x_col  = 0;
        request.y_cols = {1};
        request.kind   = PlotKind::Histogram;
        ui_ctx->imgui_ui->csv_plot_callback()(request);
        EXPECT_EQ(registry_.all_ids().size(), figures + 1);
        EXPECT_EQ(in2d.series().size(), 1u);
        EXPECT_TRUE(in3d.series().empty());
        EXPECT_EQ(mixed.get_axes(static_cast<size_t>(cell_3d - 1)), nullptr);
    }
}

// A double-click on a field of the Log Browser adds it to the plot that was clicked last, not
// always to the first one.
TEST_F(WindowUIContextBuilderTest, FieldFromTheLogBrowserGoesToThePlotClickedLast)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    auto& logs = ui_ctx->log_browser_panel;
    ASSERT_TRUE(
        logs.open_file(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg"));
    const uint32_t file = logs.files().front().id;

    Figure& figure = *registry_.get(secondary_id_);
    Axes&   first  = figure.subplot(2, 1, 1);
    Axes&   second = figure.subplot(2, 1, 2);
    first.set_viewport({50.0f, 20.0f, 300.0f, 100.0f});
    second.set_viewport({50.0f, 150.0f, 300.0f, 100.0f});
    second.title("Below");
    ASSERT_NE(logs.plot_payload({file, 0}), nullptr);
    EXPECT_EQ(first.series().size(), 1u);

    auto& input = ui_ctx->input_handler;
    input.set_figure(&figure);
    input.on_mouse_button(0, 1, 0, 200.0, 200.0);
    input.on_mouse_button(0, 0, 0, 200.0, 200.0);
    ASSERT_NE(logs.plot_payload({file, 1}), nullptr);
    EXPECT_EQ(first.series().size(), 1u);
    EXPECT_EQ(second.series().size(), 1u);
    EXPECT_NE(logs.status().find("in Below"), std::string::npos) << logs.status();
}

// A field of the Log Browser is one undo step, in a plot that is there and in the one made for
// it when no figure is open.
TEST_F(WindowUIContextBuilderTest, FieldFromTheLogBrowserIsOneUndoStep)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    auto& logs = ui_ctx->log_browser_panel;
    auto& undo = ui_ctx->undo_mgr;
    ASSERT_TRUE(
        logs.open_file(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg"));
    const uint32_t file = logs.files().front().id;

    Axes& ax = *registry_.get(secondary_id_)->axes()[0];
    ASSERT_NE(logs.plot_payload({file, 0}, &ax), nullptr);
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(ax.series().empty());
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(ax.series().size(), 1u);

    undo.clear();
    for (const FigureId id : registry_.all_ids())
        ui_ctx->fig_mgr->remove_figure(id);
    registry_.unregister_figure(primary_id_);
    registry_.unregister_figure(secondary_id_);
    ASSERT_NE(logs.plot_payload({file, 0}), nullptr);
    Figure* made = registry_.get(ui_ctx->fig_mgr->active_index());
    ASSERT_NE(made, nullptr);
    ASSERT_EQ(made->axes().size(), 1u);
    EXPECT_EQ(made->axes()[0]->series().size(), 1u);
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(made->axes().empty() || made->axes()[0]->series().empty());
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(made->axes().size(), 1u);
    EXPECT_EQ(made->axes()[0]->series().size(), 1u);
}

namespace
{
// The row of the first field the sidebar can plot.
size_t first_field_row(ui::data_sidebar::DataSidebarModel& model)
{
    using ui::data_sidebar::RowKind;
    model.refresh();
    model.set_query("_");   // a search shows the fields of every source
    for (size_t i = 0; i < model.rows().size(); ++i)
    {
        const auto& row = model.rows()[i];
        if (row.kind == RowKind::Field
            && !model.sources(row.provider)[row.source].fields[row.field].disabled)
            return i;
    }
    return model.rows().size();
}
}   // namespace

// A field that another figure shows is plotted in the figure on screen, and the other one
// keeps its curve.
TEST_F(WindowUIContextBuilderTest, SidebarFieldOfAHiddenFigureIsPlottedInTheOneShown)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_TRUE(ui_ctx->log_browser_panel.open_file(std::string(SPECTRA_SOURCE_DIR)
                                                    + "/tests/data/ulog/px4_fixture.ulg"));
    auto&        model = ui_ctx->data_sidebar.model();
    const size_t row   = first_field_row(model);
    ASSERT_LT(row, model.rows().size());

    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    const Axes& hidden = *registry_.get(secondary_id_)->axes()[0];
    ASSERT_EQ(hidden.series().size(), 1u);
    EXPECT_NE(model.plotted_series(row), nullptr);

    const FigureId second = ui_ctx->fig_mgr->create_figure(FigureConfig{});
    ui_ctx->fig_mgr->switch_to(second);
    model.refresh();
    EXPECT_EQ(model.plotted_series(row), nullptr) << "marked as plotted in an empty figure";
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    ui_ctx->imgui_ui->flush_deferred_series_removals();
    EXPECT_EQ(hidden.series().size(), 1u) << "taken off the figure that is not on screen";
    ASSERT_EQ(registry_.get(second)->axes().size(), 1u);
    EXPECT_EQ(registry_.get(second)->axes()[0]->series().size(), 1u);

    // Each figure has its own mark, and only its own curve goes.
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    ui_ctx->imgui_ui->flush_deferred_series_removals();
    EXPECT_TRUE(registry_.get(second)->axes()[0]->series().empty());
    EXPECT_EQ(hidden.series().size(), 1u);
    ui_ctx->fig_mgr->switch_to(secondary_id_);
    EXPECT_NE(model.plotted_series(row), nullptr);
}

// Taking a field off the plot in the sidebar is an undo step of its own.
TEST_F(WindowUIContextBuilderTest, SidebarRemovalCanBeUndone)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_TRUE(ui_ctx->log_browser_panel.open_file(std::string(SPECTRA_SOURCE_DIR)
                                                    + "/tests/data/ulog/px4_fixture.ulg"));
    auto&        model = ui_ctx->data_sidebar.model();
    const size_t row   = first_field_row(model);
    ASSERT_LT(row, model.rows().size());
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    const Axes& ax = *registry_.get(secondary_id_)->axes()[0];
    ASSERT_EQ(ax.series().size(), 1u);
    const std::string label = ax.series()[0]->label();

    auto& undo = ui_ctx->undo_mgr;
    undo.clear();
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    ui_ctx->imgui_ui->flush_deferred_series_removals();
    ASSERT_TRUE(ax.series().empty());
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(ax.series()[0]->label(), label);

    // The curve that came back is marked, and goes again instead of a second one coming.
    model.refresh();
    EXPECT_EQ(model.plotted_series(row), ax.series()[0].get());
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    ui_ctx->imgui_ui->flush_deferred_series_removals();
    EXPECT_TRUE(ax.series().empty());
}

// Several fields are one undo step, in one plot, in a new subplot each, in a new subplot
// for all, and when they are taken off again.
TEST_F(WindowUIContextBuilderTest, SeveralSidebarFieldsAreOneUndoStep)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_TRUE(ui_ctx->log_browser_panel.open_file(std::string(SPECTRA_SOURCE_DIR)
                                                    + "/tests/data/ulog/px4_fixture.ulg"));
    auto&        model = ui_ctx->data_sidebar.model();
    const size_t row   = first_field_row(model);
    ASSERT_LT(row, model.rows().size());
    model.select(row);
    model.extend_selection(2);
    const auto fields = model.fields_of(model.selected_fields());
    ASSERT_EQ(fields.size(), 3u);

    auto&         undo   = ui_ctx->undo_mgr;
    const Figure& fig    = *registry_.get(secondary_id_);
    const auto    curves = [&]
    {
        std::vector<size_t> out;
        for (const auto& ax : fig.axes())
            out.push_back(ax ? ax->series().size() : 0);
        return out;
    };
    using Curves = std::vector<size_t>;
    undo.clear();

    ASSERT_TRUE(model.toggle_fields(fields).ok) << model.status();
    EXPECT_EQ(curves(), Curves{3});
    EXPECT_EQ(undo.undo_count(), 1u);
    model.refresh();   // as the sidebar does while it is open
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(curves(), Curves{0});
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(curves(), Curves{3});

    ASSERT_TRUE(model.toggle_fields(fields).ok) << model.status();
    ui_ctx->imgui_ui->flush_deferred_series_removals();
    EXPECT_EQ(curves(), Curves{0});
    EXPECT_EQ(undo.undo_count(), 2u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(curves(), Curves{3});

    // The first plot has curves, so three new ones come.
    undo.clear();
    ASSERT_TRUE(model.plot_fields_apart(fields).ok) << model.status();
    EXPECT_EQ(curves(), (Curves{3, 1, 1, 1}));
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(curves(), Curves{3});
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(curves(), (Curves{3, 1, 1, 1}));
    ASSERT_TRUE(undo.undo());

    undo.clear();
    ASSERT_TRUE(
        model.plot_fields_in(fields, ui::data_sidebar::DataSidebarModel::PlotPlace::NewSubplot).ok);
    EXPECT_EQ(curves(), (Curves{3, 3}));
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(curves(), Curves{3});

    // Dropped on the figure of another pane: its subplots, not those of the active one.
    const Figure&                other = *registry_.get(primary_id_);
    ui::data_sidebar::PlotTarget near;
    near.axes      = other.axes()[0].get();
    near.figure_id = primary_id_;
    undo.clear();
    ASSERT_TRUE(model.plot_fields_apart(fields, near).ok) << model.status();
    EXPECT_EQ(other.axes().size(), 3u);
    EXPECT_EQ(curves(), Curves{3});
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(other.axes().size(), 1u);
}

// QA S7-33: "Plot in New Subplot" of a figure with linked plots joins their link.
TEST_F(WindowUIContextBuilderTest, ANewSubplotJoinsTheLinkOfTheOthers)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    ASSERT_TRUE(ui_ctx->log_browser_panel.open_file(std::string(SPECTRA_SOURCE_DIR)
                                                    + "/tests/data/ulog/px4_fixture.ulg"));
    auto&        model = ui_ctx->data_sidebar.model();
    const size_t row   = first_field_row(model);
    ASSERT_LT(row, model.rows().size());
    const auto new_subplot = [&] {
        return model.plot_row_in(row, ui::data_sidebar::DataSidebarModel::PlotPlace::NewSubplot).ok;
    };
    Figure& fig = *registry_.get(secondary_id_);
    ASSERT_TRUE(model.toggle_row(row).ok) << model.status();
    ASSERT_TRUE(new_subplot());
    ASSERT_EQ(fig.axes().size(), 2u);
    Axes& first  = *fig.axes_mut()[0];
    Axes& second = *fig.axes_mut()[1];
    auto& links  = ui_ctx->axis_link_mgr;
    EXPECT_FALSE(axes_all_linked(links, {&first, &second}, LinkAxis::X));

    link_axes_synced(links, {&first, &second}, LinkAxis::X, &first);
    const AxisLimits all = first.x_limits();
    const AxisLimits part{all.min + 0.25 * (all.max - all.min), all.max};
    first.xlim(part.min, part.max);
    second.xlim(part.min, part.max);
    ASSERT_TRUE(new_subplot());
    ASSERT_EQ(fig.axes().size(), 3u);
    Axes& made = *fig.axes_mut()[2];
    EXPECT_TRUE(axes_all_linked(links, {&first, &second, &made}, LinkAxis::X));
    EXPECT_DOUBLE_EQ(made.x_limits().min, part.min);
    EXPECT_DOUBLE_EQ(made.x_limits().max, part.max);

    ASSERT_TRUE(ui_ctx->undo_mgr.undo());
    ASSERT_EQ(fig.axes().size(), 2u);
    EXPECT_TRUE(axes_all_linked(links, {&first, &second}, LinkAxis::X));
    ASSERT_TRUE(ui_ctx->undo_mgr.redo());
    links.join_returned();   // as at the end of a frame
    ASSERT_EQ(fig.axes().size(), 3u);
    EXPECT_TRUE(axes_all_linked(links, {&first, &second, fig.axes_mut()[2].get()}, LinkAxis::X));
}

// Live topics go to new subplots too, where the window draws them itself.
TEST_F(WindowUIContextBuilderTest, SeveralTopicsGetASubplotEach)
{
    WindowUIContextBuildOptions options;
    options.registry                 = &registry_;
    options.theme_mgr                = &theme_mgr_;
    options.initial_figure_id        = secondary_id_;
    options.create_imgui_integration = true;
    auto ui_ctx                      = build_window_ui_context(options);
    ASSERT_NE(ui_ctx, nullptr);
    InprocTopicServer server;
    server.wire_topics_panel(ui_ctx->topics_panel, &registry_);
    std::vector<ipc::TopicInfoEntry> topics(3);
    topics[0].name = "imu/x";
    topics[1].name = "imu/y";
    topics[2].name = "imu/z";
    ui_ctx->topics_panel.set_list_request_callback(nullptr);
    ui_ctx->topics_panel.set_topics(topics);

    auto& model = ui_ctx->data_sidebar.model();
    model.refresh();
    model.set_query("imu");
    ASSERT_GE(model.selected(), 0);
    ASSERT_TRUE(model.select_file_fields());
    const auto fields = model.fields_of(model.selected_fields());
    ASSERT_EQ(fields.size(), 3u);
    EXPECT_TRUE(model.can_plot_in_new_subplot(fields));
    ASSERT_TRUE(model.plot_fields_apart(fields).ok) << model.status();
    const Figure& fig = *registry_.get(secondary_id_);
    ASSERT_EQ(fig.axes().size(), 3u);
    for (size_t i = 0; i < 3; ++i)
    {
        ASSERT_EQ(fig.axes()[i]->series().size(), 1u);
        EXPECT_EQ(fig.axes()[i]->series()[0]->label(), topics[i].name);
    }
    EXPECT_EQ(ui_ctx->undo_mgr.undo_count(), 1u);
    ASSERT_TRUE(ui_ctx->undo_mgr.undo());
    EXPECT_EQ(fig.axes().size(), 1u);

    // Another process draws them: they come later, and a new subplot would be gone by then.
    ui_ctx->topics_panel.set_subscribe_request_callback([](const auto&) {});
    EXPECT_FALSE(model.can_plot_in_new_subplot(fields));
}

#endif
