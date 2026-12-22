// spectra-px4 — standalone PX4 ULog visualizer / real-time inspection tool.
//
// Modes:
//   1. Offline: load a .ulg file, browse topics, plot fields
//   2. Real-time: connect via MAVLink (UDP, TCP, serial), live telemetry plotting
//
// CLI:
//   --ulog FILE       open a ULog file on launch
//   --compare FILE    open a second ULog to compare with the first
//   --port PORT       MAVLink UDP listen port (default 14540)
//   --connect         auto-connect to MAVLink on launch
//   --link LINK       connect to udp://:PORT, udpout://HOST:PORT, tcp://HOST:PORT or
//                     serial://DEVICE:BAUD on launch
//   --heartbeat       send a ground station heartbeat (off by default)
//   --no-heartbeat    do not send it, whatever the last session did
//   --no-rate-requests  do not offer message rate requests
//   --window-s SEC    history window for real-time plots (default 60)
//   --export-csv OUT  write fields of the log to a CSV file and exit (no window):
//                     --topics topic.field ... [--t0 S] [--t1 S] [--resample HZ] [--boot-time]
//
// Examples:
//   spectra-px4 flight.ulg                    # open log file
//   spectra-px4 --connect --port 14540        # live SITL inspection
//   spectra-px4 --link serial:///dev/ttyACM0:115200
//   spectra-px4 --ulog log.ulg --connect      # both modes simultaneously
//   spectra-px4 --export-csv att.csv --topics vehicle_attitude.q[0] --resample 50 log.ulg

#include "px4_adapter.hpp"
#include "px4_app_shell.hpp"
#include "adapters/px4/ui/px4_ulog_binding.hpp"

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#ifdef SPECTRA_USE_IMGUI
    #include "ui/app/window_ui_context.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/native_dialog_policy.hpp"
#endif

#include <csignal>
#include <cstdio>
#include <iostream>
#include <string>

// ---------------------------------------------------------------------------
// Global shutdown flag
// ---------------------------------------------------------------------------

static spectra::adapters::px4::Px4AppShell* g_shell = nullptr;

static void sigint_handler(int /*sig*/)
{
    if (g_shell)
    {
        g_shell->request_shutdown();
    }
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main(int argc, char** argv)
{
    using namespace spectra::adapters::px4;

#ifdef SPECTRA_USE_IMGUI
    spectra::init_native_dialog_policy(argc, argv);
#endif

    // Parse CLI args.
    std::string        err;
    const Px4AppConfig cfg = parse_px4_args(argc, argv, err);

    if (!err.empty())
    {
        const bool is_help = (err.find("Usage:") == 0);
        std::fputs(err.c_str(), is_help ? stdout : stderr);
        std::fputc('\n', is_help ? stdout : stderr);
        return is_help ? 0 : 1;
    }

    // --export-csv: write the file and exit before any window, GPU or UI exists.
    if (!cfg.export_csv_path.empty())
        return px4_export_csv_file(cfg.ulog_file, cfg.export_csv_path, cfg.export_csv, std::cerr);

    spectra::setup_dual_logging(spectra::default_console_log_level(spectra::LogLevel::Info),
                                spectra::default_file_log_level());

    SPECTRA_LOG_INFO("px4", "spectra-px4 {}", adapter_version());

    // Create Spectra App.
    spectra::AppConfig app_cfg;
    spectra::App       app(app_cfg);

    spectra::FigureConfig fig_cfg;
    fig_cfg.width  = cfg.window_width;
    fig_cfg.height = cfg.window_height;
    auto& fig      = app.figure(fig_cfg);

    // Create shell.
    Px4AppShell shell(cfg);
    shell.set_canvas_figure(&fig);
    g_shell = &shell;
    std::signal(SIGINT, sigint_handler);
    std::signal(SIGTERM, sigint_handler);

    if (!shell.init())
    {
        SPECTRA_LOG_ERROR("px4", "failed to initialise");
        return 1;
    }

    SPECTRA_LOG_INFO("px4", "ready.  Ctrl+C to exit.");

    // Keep the launch figure animating so frames keep coming. The shell is
    // polled from the render loop below, not from this figure's on_frame:
    // only the active and split-visible figures get frame callbacks, and the
    // shell must keep polling when another figure is shown.
    fig.animate().fps(60.0f).on_frame([](spectra::Frame& /*frame*/) {}).loop(true).play();

    app.init_runtime();

#ifdef SPECTRA_USE_IMGUI
    // Hide Spectra's default chrome — spectra-px4 draws its own menu bar, nav rail, status bar
    // and dock layout through the shared AppShell, styled by the main app's ThemeManager.
    auto* ui_ctx = app.ui_context();
    // The shell's commands live in this window's context; see shutdown below.
    auto* const commands_ctx = ui_ctx;
    // The window is not a .spectra document: the shell keeps its own session
    // file, so closing must not ask to save "Untitled" and no crash-recovery
    // copy of the figure is written.
    if (ui_ctx)
        ui_ctx->document.set_document_enabled(false);
    if (ui_ctx && ui_ctx->imgui_ui)
    {
        ui_ctx->imgui_ui->enable_docking();
        auto& lm = ui_ctx->imgui_ui->get_layout_manager();
        lm.set_inspector_visible(false);
        lm.set_tab_bar_visible(false);
        ui_ctx->imgui_ui->set_nav_rail_visible(false);
        ui_ctx->imgui_ui->set_canvas_visible(false);
        // Keep the figure tabs ("+" adds a figure) and split-pane splitters
        // of the main app; the px4 shell plots into whichever figure is active.
        ui_ctx->imgui_ui->set_pane_chrome_visible(true);
        // Right-click on a plot: remove series, link axes, export.
        ui_ctx->imgui_ui->set_axes_context_menu_enabled(true);
        // Right-click on a line or a legend entry: Hide/Show, Rename, Remove for that series.
        // Only the series of plotted fields or derived views qualify, never the flight-mode bands
        // or event lines.
        ui_ctx->imgui_ui->set_series_context_menu(
            [&shell](const spectra::Series* s)
            { return shell.is_field_series(s) || shell.is_derived_series(s); });
        ui_ctx->imgui_ui->add_series_context_action("Show Spectrum",
                                                    [&shell](const spectra::Series* s)
                                                    { shell.show_spectrum_for_series(s); });
        ui_ctx->imgui_ui->add_series_context_action("Show Spectrogram",
                                                    [&shell](const spectra::Series* s)
                                                    { shell.show_spectrogram_for_series(s); });
        // Long legend labels keep both the start and the end of the field name.
        if (ui_ctx->data_interaction)
            ui_ctx->data_interaction->legend().set_elide_middle(true);
        ui_ctx->imgui_ui->set_render_figure_enabled(true);
        ui_ctx->imgui_ui->set_command_bar_visible(false);
        ui_ctx->imgui_ui->set_status_bar_visible(false);
        shell.set_layout_manager(&lm);
        shell.set_figure_source(&app.figure_registry(),
                                [ui_ctx]() {
                                    return ui_ctx->fig_mgr ? ui_ctx->fig_mgr->active_index()
                                                           : spectra::INVALID_FIGURE_ID;
                                });
        // Drops from the ULog / Live panels land in the split pane under the cursor.
        shell.set_figure_hit_test(
            [ui_ctx](float x, float y)
            {
                auto& dock = ui_ctx->dock_system;
                if (dock.is_split())
                {
                    for (const auto& pane : dock.get_pane_infos())
                    {
                        const auto& b = pane.bounds;
                        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h)
                            return pane.figure_index;
                    }
                }
                return ui_ctx->fig_mgr ? ui_ctx->fig_mgr->active_index()
                                       : spectra::INVALID_FIGURE_ID;
            });
        // Reuse the main app's chrome: Vision command bar + icon/label nav rail.
        shell.set_chrome_integration(ui_ctx->imgui_ui.get());
        // The px4 menu items go through the app's command registry so the
        // menu, command palette and keys agree.  Exit (Ctrl+Q) is the main
        // app's app.quit: it closes the windows and ends the loop below.
        shell.register_commands(ui_ctx->cmd_registry, ui_ctx->shortcut_mgr);
        Px4AppShell::hide_core_commands(ui_ctx->cmd_registry, ui_ctx->shortcut_mgr);
        // File > Open... (Ctrl+O), the start page and the command line open
        // ULogs in this shell, like a dropped .ulg; other files take the
        // main app's path.
        ui_ctx->plugin_file_open = shell.app_file_open(ui_ctx->plugin_file_open);
        // OS title: "flight.ulg — Spectra PX4", as spectra-ros names itself.
        ui_ctx->title_app_name = "Spectra PX4";
        ui_ctx->title_document = [&shell]() { return shell.window_document_name(); };
        // Open results and rejected drops show as the window's toasts; the
        // auto-plot subplots link X through the window's axis link manager.
        shell.set_toast_queue(&ui_ctx->toasts);
        // Layouts opened here resolve ulog:// bindings against the open log.
        ui_ctx->layout_session.set_ulog_provider(&shell.ulog_binding_provider());
        shell.set_axis_link_manager(&ui_ctx->axis_link_mgr);
        shell.set_undo_manager(&ui_ctx->undo_mgr);
        ui_ctx->imgui_ui->set_extra_draw_callback(
            [&shell, ui_ctx]()
            {
                if (ui_ctx && ui_ctx->imgui_ui)
                    ui_ctx->imgui_ui->set_nav_rail_visible(shell.nav_rail_visible());
                shell.draw();
            });
    }

    // Wire WindowManager so panels can create real OS windows on detach.
    if (auto* wm = app.window_manager())
        shell.set_window_manager(wm);
#endif

    // Render loop.
    for (;;)
    {
        if (shell.shutdown_requested())
            break;
        shell.poll();
        auto result = app.step();
        shell.process_pending_panels();
        if (result.should_exit)
            break;
    }

    // Clean shutdown.
    SPECTRA_LOG_INFO("px4", "shutting down.");

#ifdef SPECTRA_USE_IMGUI
    {
        // Closing the window destroys its WindowUIContext, and with it the
        // command registry and shortcut manager register_commands() used.
        // Unregister only while that context is still alive; otherwise the
        // pointers dangle (use-after-free: 0xC0000005 on exit on Windows).
        auto* ctx = app.ui_context();
        if (ctx && ctx == commands_ctx)
        {
            ctx->layout_session.set_ulog_provider(nullptr);
            ctx->title_document = nullptr;
            if (ctx->imgui_ui)
                ctx->imgui_ui->set_extra_draw_callback(nullptr);
            shell.unregister_commands();
        }
        else
        {
            shell.forget_commands();
        }
        // The window's toasts / link manager die with its context.
        shell.set_toast_queue(nullptr);
        shell.set_axis_link_manager(nullptr);
        if (ctx && ctx == commands_ctx)
            shell.set_undo_manager(nullptr);
        else
            shell.forget_undo_manager();
    }
#endif

    app.shutdown_runtime();
    shell.shutdown();
    g_shell = nullptr;
    return 0;
}
