#include "window_ui_context_builder.hpp"

#include <algorithm>
#include <filesystem>
#include <span>
#include <spectra/figure_registry.hpp>

#include <utility>

#include "commands/command_groups.hpp"
#include "register_commands.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #ifdef SPECTRA_USE_GLFW
        #define GLFW_INCLUDE_NONE
        #define GLFW_INCLUDE_VULKAN
        #include <GLFW/glfw3.h>
    #elif defined(SPECTRA_USE_SDL3)
        #include <SDL3/SDL.h>
    #endif

    #include "core/data_binding.hpp"
    #include "ui/app/csv_follow_host.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/ops_undo.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/data/axis_link_state.hpp"
    #include "ui/data/csv_plot.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/data_sidebar/palette_signals.hpp"
    #include "ui/settings/settings_fields.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/figures/subplot_ops.hpp"
    #include "ui/figures/tab_bar.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/platform_windows.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/logs/log_plots.hpp"
    #include "ui/workspace/binding_resolver.hpp"
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        #include "ui/window/window_manager.hpp"
    #endif
#endif

namespace spectra
{

namespace
{

WindowUIContextBuildMode resolve_build_mode(const WindowUIContextBuildOptions& options)
{
    if (options.headless)
        return WindowUIContextBuildMode::Headless;
    return options.mode;
}

#ifdef SPECTRA_USE_IMGUI
// Tab rename (window tab bar and pane tabs) as one undo step.
void rename_figure_undoable(FigureManager&     fig_mgr,
                            UndoManager*       undo,
                            FigureId           id,
                            const std::string& title)
{
    if (!fig_mgr.get_figure(id))
        return;
    const std::string before = fig_mgr.get_title(id);
    if (before == title)
        return;
    fig_mgr.set_title(id, title);
    if (!undo)
        return;
    FigureManager* fm    = &fig_mgr;
    auto           apply = [fm, id](const std::string& t)
    {
        if (fm->get_figure(id))
            fm->set_title(id, t);
    };
    // The tab title is the window's (FigureState), in no document: the step
    // keeps its callbacks (UI_STATE_OWNER), which find the figure by its ID.
    undo->push(about_figure(id,
                            UndoAction{"Rename figure",
                                       [apply, before]() { apply(before); },
                                       [apply, title]() { apply(title); },
                                       &UI_STATE_OWNER}));
}

// Ctrl+click on a legend entry: like a click on the curve, with `add` like one with Shift.
void select_from_legend(ImGuiIntegration& imgui, Figure& figure, Series& series, bool add)
{
    const ui::SelectionContext& now = imgui.selection_context();
    if (!add)
    {
        if (now.type == ui::SelectionType::Series && now.series == &series)
            imgui.deselect_series();
        else if (imgui.select_only_series(figure, &series))
            imgui.set_inspector_section_series();
        return;
    }
    // select_only_series() finds the place of the series.
    const ui::SelectionContext before = now;
    if (!imgui.select_only_series(figure, &series))
        return;
    const ui::SelectedSeriesEntry entry = now.selected_series.front();
    imgui.selection_context()           = before;
    imgui.toggle_series_in_selection(&figure,
                                     entry.axes.get(),
                                     entry.axes_base.get(),
                                     entry.axes_index,
                                     &series,
                                     entry.series_index);
}

// Where the CSV picker and the log browser of a window put what they plot:
// the figure this window shows, or a new one in it.
void wire_file_plots(WindowUIContext& ui, FigureRegistry& registry)
{
    auto& fig_mgr = *ui.fig_mgr;
    ui.imgui_ui->set_csv_plot_callback(
        [&fig_mgr, &registry, &document = ui.document](const CsvPlotRequest& request)
        {
            document.detect_changes();   // made before this plot
            FigureId active_id = fig_mgr.active_index();
            Figure*  fig       = registry.get(active_id);
            // A new figure when asked for, when there is none, and when the
            // request does not fit the active one: 3D next to 2D axes, or
            // a column of subplots in a multi-column grid.
            bool fresh = !fig || request.layout == CsvPlotLayout::NewFigure;
            if (fig && request.z_col >= 0 && !fig->axes().empty())
                fresh = true;
            if (fig && request.layout == CsvPlotLayout::Subplots && fig->grid_cols() > 1)
                fresh = true;
            // "New figure" on a figure that is still empty just uses it.
            if (fig && fresh && request.layout == CsvPlotLayout::NewFigure)
            {
                bool has_series = false;
                for (const auto& ax : fig->axes())
                    has_series = has_series || (ax && !ax->series().empty());
                for (const auto& ax : fig->all_axes())
                    has_series = has_series || (ax && !ax->series().empty());
                if (!has_series && (request.z_col < 0 || fig->axes().empty()))
                    fresh = false;
            }
            // A histogram next to other data needs a subplot of its own:
            // a new figure when this one has no room for it.
            const Axes* first = fig ? first_plot(*fig) : nullptr;
            if (first && !fresh && request.kind == PlotKind::Histogram && request.z_col < 0
                && !histogram_fits_on(*first) && !figure_has_room_for_subplot(*fig))
                fresh = true;
            if (fresh)
            {
                active_id = fig_mgr.create_figure(FigureConfig{});
                fig       = registry.get(active_id);
                if (!fig)
                    return;
            }
            // Same helper as the Data sidebar: column offsets, datetime
            // axis, labels and layout bindings are applied in one place.
            // A file dropped on a subplot joins that subplot.
            Axes* target = nullptr;
            if (!fresh && request.has_drop_point && request.layout == CsvPlotLayout::SameAxes)
                target = csv_axes_at(*fig, request.drop_x, request.drop_y);
            const bool was_empty = !fig_mgr.has_data(active_id);
            plot_csv_selection(*fig, target, request);
            if (was_empty)
            {
                fig_mgr.name_after_file(active_id, request.path, request.more.size());
                document.data_file_plotted(active_id);
            }
        });

    // A tab that is called after the file whose curves it shows follows them to
    // the file that takes its place.
    ui.imgui_ui->set_csv_replaced_callback(
        [&fig_mgr, &registry, undo = &ui.undo_mgr](const std::string& from, const std::string& to)
        {
            if (std::filesystem::path(from).stem() == std::filesystem::path(to).stem())
                return;
            struct Tab
            {
                FigureId    id;
                std::string before;
                std::string after;
            };
            std::vector<Tab> renamed;
            for (const FigureId id : fig_mgr.figure_ids())
            {
                Figure*           fig    = registry.get(id);
                const std::string before = fig_mgr.get_title(id);
                const std::string after  = title_after_file_change(before, from, to);
                if (!fig || after.empty() || count_csv_series(std::span(&fig, 1), to) == 0)
                    continue;
                fig_mgr.set_numbered_title(id, after);
                renamed.push_back({id, before, fig_mgr.get_title(id)});
            }
            if (renamed.empty())
                return;
            const auto rename =
                [&fig_mgr, renamed](std::string Tab::*title, std::string Tab::*other)
            {
                for (const Tab& tab : renamed)
                    if (fig_mgr.get_title(tab.id) == tab.*title)
                        fig_mgr.set_title(tab.id, tab.*other);
            };
            UndoAction action;
            action.description = "Rename tab";
            action.owner       = &UI_STATE_OWNER;
            action.undo_fn     = [=] { rename(&Tab::after, &Tab::before); };
            action.redo_fn     = [=] { rename(&Tab::before, &Tab::after); };
            undo->push(std::move(action));
        });

    // Log browser: double-click / welcome-screen drops plot into the plot of the
    // active figure that was clicked last, else its first, creating a figure when
    // there is none.
    auto& log_panel = ui.log_browser_panel;
    log_panel.set_axes_provider(
        [&fig_mgr, &registry, undo = &ui.undo_mgr, input = &ui.input_handler]() -> Axes*
        {
            FigureId active_id = fig_mgr.active_index();
            Figure*  fig       = registry.get(active_id);
            if (!fig)
            {
                active_id = fig_mgr.create_figure(FigureConfig{});
                fig       = registry.get(active_id);
                if (!fig)
                    return nullptr;
            }
            if (Axes* clicked = input->last_pressed_axes();
                clicked && series_ops::figure_owns_axes(*fig, clicked))
                return clicked;
            if (!fig->axes().empty() && fig->axes().front())
                return fig->axes().front().get();
            return &first_plot_or_new(undo, *fig);
        });
    // ULog presets: each in a new figure, named after the preset and the log.
    log_panel.set_figure_factory(
        [&fig_mgr, &registry](const std::string& title) -> Figure*
        {
            const FigureId id = fig_mgr.create_figure(FigureConfig{});
            if (!registry.get(id))
                return nullptr;
            fig_mgr.set_numbered_title(id, title);
            fig_mgr.switch_to(id);
            return registry.get(id);
        });
    log_panel.set_figure_access(
        [&registry]
        {
            std::vector<Figure*> all;
            for (const FigureId id : registry.all_ids())
                if (Figure* figure = registry.get(id))
                    all.push_back(figure);
            return all;
        },
        [&fig_mgr, &registry](const Figure& figure)
        {
            for (const FigureId id : fig_mgr.figure_ids())
                if (registry.get(id) == &figure)
                {
                    fig_mgr.queue_switch(id);
                    return true;
                }
            return false;
        });
    // One undo step, which also reaches the program that owns the figure, if any.
    log_panel.set_edit_recorder(
        [&fig_mgr, &registry, undo = &ui.undo_mgr, panel = &log_panel, imgui = ui.imgui_ui.get()](
            const Figure*                figure,
            const Axes*                  target,
            const std::string&           label,
            const std::function<void()>& change)
        {
            FigureId edited = INVALID_FIGURE_ID;
            if (figure || target)
                for (const FigureId id : registry.all_ids())
                    if (Figure* f = registry.get(id))
                        if (f == figure || (!figure && series_ops::figure_owns_axes(*f, target)))
                            edited = id;
            if (edited == INVALID_FIGURE_ID)
                edited = fig_mgr.active_index();
            const auto find = [&registry, edited] { return registry.get(edited); };
            if (Figure* f = find())
            {
                ui::logs::edit_plots(*undo, *panel, *f, find, label, change);
                return;
            }
            // There is no figure yet: `change` makes one.
            const series_ops::Host& host   = imgui->series_ops_host();
            const auto              before = series_ops::count_series(host);
            undo->begin_group(label);
            change();
            if (series_ops::record_added_since(host, before, label) > 0)
                ui::logs::push_before_undo(*undo,
                                           *panel,
                                           [&registry, made = fig_mgr.active_index()]
                                           { return registry.get(made); });
            undo->end_group();
        });
    // A field on a plot of fields over each other is their z.
    log_panel.set_raise([imgui = ui.imgui_ui.get()](AxesBase&                         axes,
                                                    std::vector<dimension_ops::Depth> depths,
                                                    const std::string&                label,
                                                    const std::function<void()>&      done)
                        { imgui->set_depth(axes, std::move(depths), label, done); });
    log_panel.set_save_path_callback(
        [ui_ctx = &ui](const std::string&                      default_name,
                       std::function<void(const std::string&)> on_path)
        {
            ask_save_path_async("Export Log Fields as CSV",
                                default_name,
                                {"*.csv"},
                                "CSV file",
                                ui_ctx->export_start_dir(),
                                [ui_ctx, on_path = std::move(on_path)](const std::string& path)
                                {
                                    ui_ctx->last_export_dir =
                                        std::filesystem::path(path).parent_path().string();
                                    on_path(path);
                                });
        });
}
#endif

}   // namespace

bool init_window_imgui_integration(VulkanBackend&    backend,
                                   WindowContext&    wctx,
                                   ImGuiIntegration& imgui,
                                   bool              install_callbacks)
{
#ifdef SPECTRA_USE_IMGUI
    if (!wctx.glfw_window)
        return false;

    ImGuiContext* prev_imgui_ctx = ImGui::GetCurrentContext();
    auto*         prev_active    = backend.active_window();
    backend.set_active_window(&wctx);

    bool imgui_ok = false;
    #ifdef SPECTRA_USE_GLFW
    imgui_ok = imgui.init(backend, static_cast<GLFWwindow*>(wctx.glfw_window), install_callbacks);
    #elif defined(SPECTRA_USE_SDL3)
    imgui_ok = imgui.init_sdl3(backend, static_cast<SDL_Window*>(wctx.glfw_window));
    (void)install_callbacks;
    #endif

    if (!imgui_ok)
    {
        backend.set_active_window(prev_active);
        ImGui::SetCurrentContext(prev_imgui_ctx);
        return false;
    }

    wctx.imgui_context         = ImGui::GetCurrentContext();
    wctx.before_imgui_shutdown = &ui::shutdown_platform_windows;
    backend.set_active_window(prev_active);
    ImGui::SetCurrentContext(prev_imgui_ctx);
    return true;
#else
    (void)backend;
    (void)wctx;
    (void)imgui;
    (void)install_callbacks;
    return false;
#endif
}

std::unique_ptr<WindowUIContext> build_window_ui_context(const WindowUIContextBuildOptions& options)
{
    if (!options.theme_mgr)
        return nullptr;

    const auto mode = resolve_build_mode(options);

    auto ui       = std::make_unique<WindowUIContext>();
    ui->theme_mgr = options.theme_mgr;

    if (mode == WindowUIContextBuildMode::ImGuiOnly)
    {
#ifdef SPECTRA_USE_IMGUI
        ui->imgui_ui = std::make_unique<ImGuiIntegration>();
        ui->imgui_ui->set_theme_manager(options.theme_mgr);
#endif
        return ui;
    }

    if (!options.registry)
        return nullptr;

    // Headless path: minimal FigureManager-only context.
    if (mode == WindowUIContextBuildMode::Headless)
    {
#ifdef SPECTRA_USE_IMGUI
        ui->fig_mgr_owned = std::make_unique<FigureManager>(*options.registry);
        ui->fig_mgr       = ui->fig_mgr_owned.get();
#endif
        return ui;
    }

#ifdef SPECTRA_USE_IMGUI
    Figure** active_figure_ptr =
        options.active_figure ? options.active_figure : &ui->per_window_active_figure;
    FigureId* active_figure_id_ptr =
        options.active_figure_id ? options.active_figure_id : &ui->per_window_active_figure_id;

    ui->fig_mgr_owned = std::make_unique<FigureManager>(*options.registry);
    ui->fig_mgr       = ui->fig_mgr_owned.get();
    {
        auto all = ui->fig_mgr->figure_ids();
        for (auto id : all)
        {
            if (id != options.initial_figure_id)
                ui->fig_mgr->remove_figure(id);
        }
    }
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // "Figure 2" is one figure, whatever window it is in.
    if (options.window_manager)
        ui->fig_mgr->set_titles_elsewhere(
            [ctx = ui.get(), wm = options.window_manager]
            {
                std::vector<std::string> titles;
                for (const WindowContext* window : wm->windows())
                {
                    const WindowUIContext* other = window ? window->ui_ctx.get() : nullptr;
                    if (!other || other == ctx || !other->fig_mgr)
                        continue;
                    for (FigureId id : other->fig_mgr->figure_ids())
                        titles.push_back(other->fig_mgr->get_title(id));
                }
                return titles;
            });
    #endif

    if (options.ops_undo)
    {
        // This window's figures only: the steps of a figure that moves to
        // another window go with it (finish_figure_move()), and what is left
        // here must not change a plot out of sight.
        ui->ops_undo = OpsUndo::install(
            ui->undo_mgr,
            OpsUndo::Figures{
                [fm = ui->fig_mgr] { return fm->figure_ids(); },
                [fm = ui->fig_mgr, registry = options.registry](FigureId id) -> Figure*
                {
                    const auto& ids = fm->figure_ids();
                    return std::ranges::find(ids, id) != ids.end() ? registry->get(id) : nullptr;
                },
                // Undo took series or axes away: no
                // window's UI may keep them.
                [ctx = ui.get(), registry = options.registry, wm = options.window_manager](
                    FigureId                       id,
                    std::span<const Series* const> series,
                    std::span<AxesBase* const>     axes)
                {
                    Figure* fig = registry->get(id);
                    if (!fig)
                        return;
                    ctx->forget_nodes(*fig, series, axes);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                    if (wm)
                        wm->forget_nodes(*fig, series, axes, ctx);
    #else
                    (void)wm;
    #endif
                }});
        // Structure flips wait for the frame end (WindowRuntime::update()).
        ui->ops_undo->set_deferred(true);
    }

    ui->figure_tabs = std::make_unique<TabBar>();
    ui->fig_mgr->set_tab_bar(ui->figure_tabs.get());

    if (options.on_window_close_request)
        ui->fig_mgr->set_on_window_close_request(options.on_window_close_request);

    auto* registry  = options.registry;
    auto* ui_raw    = ui.get();
    auto  on_closed = options.on_figure_closed;
    ui->fig_mgr->set_on_figure_closed(
        [registry, ui_raw, on_closed](FigureId id)
        {
            Figure* fig = registry ? registry->get(id) : nullptr;
            if (fig)
                ui_raw->clear_figure_caches(fig);

            // Remove figure from the split pane tree so stale tabs don't linger
            auto& sv   = ui_raw->dock_system.split_view();
            auto* root = sv.root();
            if (root)
            {
                auto* pane = root->find_by_figure(id);
                if (pane)
                {
                    if (pane->figure_count() <= 1 && root->is_split())
                    {
                        // Sole figure in a split pane — collapse the split
                        ui_raw->dock_system.close_split(id);
                    }
                    else
                    {
                        // Multiple figures in this pane — just remove the tab.
                        // The tab that takes its place becomes active: the
                        // focus stays in this pane.
                        pane->remove_figure(id);
                        if (ui_raw->fig_mgr && ui_raw->fig_mgr->active_index() == id)
                            ui_raw->fig_mgr->switch_to(pane->figure_index());
                    }
                }
            }

            if (on_closed)
                on_closed(id, fig);
        });

    // Notes, data tips and legend positions are the window's; undo steps name the
    // figure by its ID, and a reopened figure has another one.
    ui->fig_mgr->set_on_figure_duplicated(
        [registry, ui_raw](FigureId from, FigureId to)
        {
            const Figure* source = registry ? registry->get(from) : nullptr;
            Figure*       copy   = registry ? registry->get(to) : nullptr;
            if (source && copy && ui_raw->data_interaction)
                ui_raw->data_interaction->append_overlay_snapshot(
                    ui_raw->data_interaction->capture_overlay_snapshot(*source),
                    *copy);
        });
    ui->fig_mgr->set_keep_for_reopen(
        [registry, ui_raw](FigureId id, bool by_undo)
        {
            FigureManager::Kept kept;
            const Figure*       fig = registry ? registry->get(id) : nullptr;
            if (!fig)
                return kept;
            struct Parts
            {
                OverlaySnapshot      overlays;
                OpsUndo::FigureSteps steps;
            };
            auto parts = std::make_shared<Parts>();
            if (ui_raw->data_interaction)
                parts->overlays = ui_raw->data_interaction->capture_overlay_snapshot(*fig);
            if (!by_undo && ui_raw->ops_undo)
                parts->steps = ui_raw->ops_undo->take_figure(ui_raw->undo_mgr, id, fig, true);
            else if (!by_undo)
                ui_raw->undo_mgr.remove_if([id](const UndoAction& a) { return a.only_about(id); });
            for (const auto* actions : {&parts->steps.actions.undo, &parts->steps.actions.redo})
                for (const UndoAction& a : *actions)
                    kept.bytes += a.bytes ? a.bytes() : 0;
            kept.restore = [registry, ui_raw, parts](FigureId now)
            {
                Figure* back = registry->get(now);
                if (back && ui_raw->data_interaction)
                    ui_raw->data_interaction->append_overlay_snapshot(parts->overlays, *back);
                if (ui_raw->ops_undo)
                    ui_raw->ops_undo->adopt_figure(ui_raw->undo_mgr, std::move(parts->steps), now);
            };
            return kept;
        });

    auto* fig_mgr_ptr = ui->fig_mgr;
    auto* dock_ptr    = &ui->dock_system;
    auto* guard_ptr   = &ui->dock_tab_sync_guard;

    ui->figure_tabs->set_tab_change_callback(
        [fig_mgr_ptr, dock_ptr, guard_ptr](size_t new_index)
        {
            if (*guard_ptr)
                return;
            *guard_ptr      = true;
            const auto& ids = fig_mgr_ptr->figure_ids();
            if (new_index < ids.size())
            {
                FigureId fid = ids[new_index];
                fig_mgr_ptr->queue_switch(fid);
                dock_ptr->set_active_figure_index(fid);
            }
            *guard_ptr = false;
        });
    // TabBar is not drawn (pane tabs are); FigureManager::close_figure()
    // calls remove_tab(), which lands here for a figure already closing.
    ui->figure_tabs->set_tab_close_callback(
        [fig_mgr_ptr](size_t index)
        {
            const auto& ids = fig_mgr_ptr->figure_ids();
            if (index < ids.size())
                fig_mgr_ptr->queue_close(ids[index]);
        });

    ui->overlay_registry = options.overlay_registry;
    ui->plugin_manager   = options.plugin_manager;

    if (options.create_imgui_integration)
    {
        ui->imgui_ui = std::make_unique<ImGuiIntegration>();
        ui->imgui_ui->set_theme_manager(options.theme_mgr);
        ui->imgui_ui->set_dock_system(&ui->dock_system);
        ui->imgui_ui->set_command_palette(&ui->cmd_palette);
        ui->imgui_ui->set_command_registry(&ui->cmd_registry);
        ui->imgui_ui->set_shortcut_manager(&ui->shortcut_mgr);
        ui->imgui_ui->set_undo_manager(&ui->undo_mgr);
        ui->imgui_ui->set_axis_link_manager(&ui->axis_link_mgr);
        ui->imgui_ui->set_input_handler(&ui->input_handler);
        if (options.shared_tool_mode)
            ui->imgui_ui->set_shared_tool_mode(options.shared_tool_mode);
        ui->imgui_ui->set_timeline_editor(&ui->timeline_editor);
        ui->imgui_ui->set_mode_transition(&ui->mode_transition);
        ui->imgui_ui->set_dimension_transition(&ui->dimension_transition);
        ui->imgui_ui->set_knob_manager(&ui->knob_manager);
        ui->imgui_ui->set_overlay_registry(ui->overlay_registry);
        ui->imgui_ui->set_plugin_manager(ui->plugin_manager);
        ui->imgui_ui->set_export_format_registry(options.export_format_registry);
        ui->imgui_ui->set_series_clipboard(options.series_clipboard);
        {
            // Undoable series add / remove / move (see ui/commands/series_ops.hpp).
            series_ops::Host host;
            host.figure_ids = [fm = ui->fig_mgr]() { return fm->figure_ids(); };
            host.figure     = [fm = ui->fig_mgr](FigureId id) { return fm->get_figure(id); };
            host.remove     = [imgui = ui->imgui_ui.get()](AxesBase* owner, Series* series)
            {
                // The selection must not keep a series that is going away.
                auto& sel = imgui->selection_context();
                if (sel.series == series || sel.is_selected(series))
                    sel.clear();
                imgui->defer_series_removal(owner, series);
            };
            host.undo = &ui->undo_mgr;
            // Axes left a figure and are about to be destroyed: no window's
            // UI may keep them (as after an undo that drops axes).
            host.axes_detached = [ctx      = ui.get(),
                                  registry = options.registry,
                                  wm       = options.window_manager](FigureId id, AxesBase* axes)
            {
                auto& sel = ctx->imgui_ui->selection_context();
                if (sel.axes_base == axes || sel.axes == axes)
                    sel.clear();
                if (auto* a3 = dynamic_cast<Axes3D*>(axes))
                    ctx->axis_link_mgr.remove_from_all_3d(a3);
                else
                    ctx->axis_link_mgr.remove_from_all(static_cast<Axes*>(axes));
                Figure* fig = registry       ? registry->get(id)
                              : ctx->fig_mgr ? ctx->fig_mgr->get_figure(id)
                                             : nullptr;
                if (!fig)
                    return;
                AxesBase* const gone[] = {axes};
                ctx->forget_nodes(*fig, {}, gone);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                if (wm)
                    wm->forget_nodes(*fig, {}, gone, ctx);
    #else
                (void)wm;
    #endif
            };
            ui->imgui_ui->set_series_ops_host(std::move(host));
        }
        // Right-click on a line or its legend entry: Hide, Solo, Rename,
        // Duplicate, Move to / Copy to, Colour, Width, Style..., Remove.
        ui->imgui_ui->set_series_context_menu();
        ui->imgui_ui->set_topics_panel(&ui->topics_panel);
        ui->topics_panel.set_timeline(&ui->timeline_editor);
        ui->imgui_ui->set_layout_session(&ui->layout_session);
        ui->imgui_ui->set_document_session(&ui->document);
        ui->imgui_ui->set_toast_queue(&ui->toasts);
        if (options.registry)
        {
            FigureRegistry* registry = options.registry;
            ui->imgui_ui->set_live_figures(
                [registry]()
                {
                    std::vector<Figure*> figures;
                    for (auto id : registry->all_ids())
                        if (Figure* f = registry->get(id))
                            figures.push_back(f);
                    return figures;
                });
        }
        ui->layout_session.set_figure_registry(options.registry);
        ui->layout_session.topic_names_fn = [ui_raw = ui.get()]()
        { return ui_raw->topics_panel.topic_names(); };
        ui->log_browser_panel.set_registry(options.log_reader_registry);
        ui->log_browser_panel.set_open_dialog_callback([imgui = ui->imgui_ui.get()]()
                                                       { imgui->open_log_with_dialog(); });
        ui->imgui_ui->set_log_browser_panel(&ui->log_browser_panel);
        // Layouts find the fields of open logs again, whichever is opened first.
        ui->log_browser_panel.set_files_changed_callback(
            [session = &ui->layout_session](const std::string& opened)
            { session->logs_changed(opened); });
        ui->layout_session.set_log_provider(
            [logs = &ui->log_browser_panel, registry = options.registry](const DataBinding& binding,
                                                                         Series&            series,
                                                                         FigureId figure_id,
                                                                         uint32_t axes_index)
            {
                const Figure* fig = registry ? registry->get(figure_id) : nullptr;
                if (!fig || axes_index >= fig->axes().size() || !fig->axes()[axes_index])
                    return BindingResult{BindingStatus::Unresolved, "the plot is gone"};
                return ui::logs::read_log_field(*logs, binding, *fig->axes()[axes_index], series);
            });
        ui->layout_session.set_replace_handler([imgui = ui->imgui_ui.get()](const std::string& path)
                                               { imgui->ask_csv_replacement(path); });
        ui->layout_session.set_replace_log_handler(
            [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->ask_log_replacement(path); });
        ui->layout_session.set_spare_file_handler(
            [imgui = ui->imgui_ui.get()](const std::string& path) { imgui->open_path(path); });
        ui->layout_session.set_log_picker(
            [imgui = ui->imgui_ui.get()](const std::string&                      folder,
                                         std::function<void(const std::string&)> on_path)
            { imgui->open_log_with_dialog(folder, std::move(on_path)); });
        {
            ui::data_sidebar::BuiltinProviderHooks hooks;
            hooks.log_panel       = &ui->log_browser_panel;
            hooks.topics_panel    = &ui->topics_panel;
            hooks.open_log_dialog = [imgui = ui->imgui_ui.get()]()
            { imgui->open_log_with_dialog(); };
            hooks.open_csv_dialog = [imgui = ui->imgui_ui.get()]()
            { imgui->request_open_csv_dialog(); };
            hooks.open_file = [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->open_path(path); };
            hooks.replace_csv_file = [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->ask_csv_replacement(path); };
            hooks.reload_csv_file = [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->reload_csv_file(path); };
            hooks.follow_csv_file = {
                .available   = [ui = ui.get()] { return ui->csv_follow != nullptr; },
                .is_followed = [ui = ui.get()](const std::string& path)
                { return ui->csv_follow && ui->csv_follow->follows(path); },
                .follow =
                    [ui = ui.get()](const std::string& path, bool follow)
                {
                    if (ui->csv_follow)
                        ui->csv_follow->choose(path, follow);
                }};
            ui->imgui_ui->set_csv_read_callback(
                [ui = ui.get()](const std::string& path)
                {
                    if (ui->csv_follow)
                        ui->csv_follow->read_again(path);
                });
            hooks.replace_log_file = [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->ask_log_replacement(path); };
            hooks.shown_figure = [fm = ui->fig_mgr]
            { return fm->registry().get(fm->active_index()); };
            hooks.ulog_provider = [session = &ui->layout_session]
            { return session->ulog_provider(); };
            ui->data_sidebar.set_csv_provider(
                ui::data_sidebar::install_builtin_providers(ui->data_sidebar.model(), hooks));
            ui->data_sidebar.set_table_opener(
                [context = ui.get()](const std::string& path, const std::string& table)
                {
                    context->imgui_ui->table_panel().show_file(path, table);
                    if (context->app_shell)
                        context->app_shell->set_panel_visible("core.table", true);
                    else
                        context->imgui_ui->table_panel().set_visible(true);
                });
            // Every window (inproc, detached, multiproc agent) plots into its
            // own active figure.
            ui->data_sidebar.model().set_target_provider(
                [fm = ui->fig_mgr, undo = &ui->undo_mgr]()
                { return ui::data_sidebar::active_figure_target(*fm, undo); });
            // "Plot in New Subplot / New Figure" (S2-16).  A new subplot
            // goes below the last one of the active figure (or of the one the
            // field was dropped on) and is taken away again by the plot's
            // undo step.
            ui->data_sidebar.model().set_placer(
                [fm    = ui->fig_mgr,
                 imgui = ui->imgui_ui.get(),
                 undo  = &ui->undo_mgr,
                 logs  = &ui->log_browser_panel,
                 links = &ui->axis_link_mgr,
                 model = &ui->data_sidebar.model()](
                    ui::data_sidebar::DataSidebarModel::PlotPlace     place,
                    const ui::data_sidebar::DataSidebarModel::PlotFn& plot)
                {
                    using Place = ui::data_sidebar::DataSidebarModel::PlotPlace;
                    if (place == Place::NewFigure)
                    {
                        const FigureId id  = fm->create_figure(FigureConfig{});
                        Figure*        fig = fm->registry().get(id);
                        if (!fig)
                            return ui::data_sidebar::PlotResult{false, "Could not open a figure"};
                        ui::data_sidebar::PlotTarget t;
                        t.axes      = &fig->subplot(1, 1, 1);
                        t.figure_id = id;
                        return plot(t);
                    }
                    const ui::data_sidebar::PlotTarget cur =
                        model->place_near().axes
                            ? model->place_near()
                            : ui::data_sidebar::active_figure_target(*fm, undo);
                    Figure* fig = fm->registry().get(cur.figure_id);
                    if (!fig || !cur.axes)
                        return ui::data_sidebar::PlotResult{false, "No figure to plot in"};
                    // An empty single plot is used as it is.
                    if (std::ranges::count_if(fig->axes(),
                                              [](const auto& ax) { return ax != nullptr; })
                            == 1
                        && cur.axes->series().empty())
                        return plot(cur);
                    const Axes* last = nullptr;
                    for (const auto& ax : fig->axes())
                        if (ax)
                            last = ax.get();
                    ui::data_sidebar::PlotResult result{
                        false,
                        "A 3D figure has no subplot grid to add to"};
                    undo->begin_group("Plot in New Subplot");
                    series_ops::fill_new_subplot(imgui->series_ops_host(),
                                                 cur.figure_id,
                                                 last,
                                                 "Plot in New Subplot",
                                                 [&](Axes& made)
                                                 {
                                                     ui::data_sidebar::PlotTarget t;
                                                     t.axes      = &made;
                                                     t.figure_id = cur.figure_id;
                                                     // A topic is told the plot by its number.
                                                     for (size_t i = 0; i < fig->axes().size(); ++i)
                                                         if (fig->axes()[i].get() == &made)
                                                             t.axes_index =
                                                                 static_cast<uint32_t>(i);
                                                     result = plot(t);
                                                     // Only when the series is in it.
                                                     if (!result.ok || made.series().empty())
                                                         return false;
                                                     join_x_link(*links, *fig, made);
                                                     return true;
                                                 });
                    if (result.ok)
                        ui::logs::push_before_undo(*undo,
                                                   *logs,
                                                   [reg = &fm->registry(), id = cur.figure_id]
                                                   { return reg->get(id); });
                    undo->end_group();
                    return result;
                });
            // Plotted fields carry their series colour; activating one again
            // removes the series (deferred, like every other removal).
            using SeriesPlace   = ui::data_sidebar::DataSidebarModel::SeriesPlace;
            const auto place_of = [fm = ui->fig_mgr](const Series* series)
            {
                SeriesPlace place;
                for (FigureId id : fm->figure_ids())
                {
                    if (const Figure* fig = fm->registry().get(id))
                        fig->for_each_axes(
                            [&](AxesBase* ax)
                            {
                                if (series_ops::axes_owns_series(*ax, series))
                                    place = {id, series->node_id()};
                            });
                    if (place.figure != INVALID_FIGURE_ID)
                        break;
                }
                return place;
            };
            ui->data_sidebar.model().set_series_hooks(
                [place_of](const Series* series)
                { return place_of(series).figure != INVALID_FIGURE_ID; },
                [imgui = ui->imgui_ui.get(), place_of](AxesBase* owner, Series* series)
                {
                    // Where it is now: it may have been moved to another plot.
                    const auto&    host = imgui->series_ops_host();
                    const FigureId id   = place_of(series).figure;
                    if (const Figure* fig = host.figure(id))
                        fig->for_each_axes(
                            [&](AxesBase* ax)
                            {
                                if (series_ops::axes_owns_series(*ax, series))
                                    owner = ax;
                            });
                    series_ops::remove_series(host,
                                              {{series_ops::find_axes(host, owner), series}},
                                              "Remove " + series->label());
                });
            // The other figures have their own curves of the same fields.
            ui->data_sidebar.model().set_figure_hooks(
                [fm = ui->fig_mgr] { return fm->active_index(); },
                place_of,
                [fm = ui->fig_mgr](const SeriesPlace& place) -> std::pair<AxesBase*, Series*>
                {
                    std::pair<AxesBase*, Series*> found{nullptr, nullptr};
                    if (const Figure* fig = fm->registry().get(place.figure))
                        fig->for_each_axes(
                            [&](AxesBase* ax)
                            {
                                for (const auto& s : ax->series())
                                    if (s && s->node_id() == place.node)
                                        found = {ax, s.get()};
                            });
                    return found;
                });
            // Fields plotted by the Column Picker are found by their binding
            // on the active figure, so they are marked and toggled too.
            ui->data_sidebar.model().set_series_finder(
                [fm = ui->fig_mgr](const std::string& binding) -> std::pair<AxesBase*, Series*>
                {
                    Figure* fig = fm->registry().get(fm->active_index());
                    if (!fig)
                        return {nullptr, nullptr};
                    for (const auto& ax : fig->axes())
                    {
                        if (!ax)
                            continue;
                        for (const auto& s : ax->series())
                        {
                            if (s && same_csv_binding(s->data_binding(), binding))
                                return {ax.get(), s.get()};
                        }
                    }
                    return {nullptr, nullptr};
                });
            // Field menu "Plot as": the plotted line becomes a scatter, a bar chart
            // or states in its place, or a histogram (on axes of its own).
            // Counts before a Data panel plot (the plot observer below).
            auto counts = std::make_shared<series_ops::SeriesCounts>();
            ui->data_sidebar.model().set_plot_as_converter(
                [fm    = ui->fig_mgr,
                 imgui = ui->imgui_ui.get(),
                 logs  = &ui->log_browser_panel,
                 counts](Axes* target, Series* line, PlotKind kind, std::string* why) -> Series*
                {
                    if (!target || !line)
                        return nullptr;
                    *why = plot_as_blocked_reason(*line, kind);
                    if (!why->empty())
                        return nullptr;
                    if (kind != PlotKind::Histogram)
                        return convert_series_now(
                            *target,
                            *line,
                            kind,
                            [&](SeriesSnapshot& made)
                            { logs->name_states(line->data_binding(), made.state_names); });
                    FigureId fig_id = INVALID_FIGURE_ID;
                    for (FigureId id : fm->figure_ids())
                    {
                        Figure* f = fm->registry().get(id);
                        if (f && series_ops::figure_owns_axes(*f, target))
                            fig_id = id;
                    }
                    const auto snap = snapshot_as(*line, kind);
                    if (fig_id == INVALID_FIGURE_ID || !snap)
                        return nullptr;
                    // The line was plotted just now: it gives way to the
                    // histogram, whose step (with the subplot or figure it
                    // opens) is the undo step of this plot.
                    const std::string label = line->label();
                    for (size_t i = 0; i < target->series().size(); ++i)
                        if (target->series()[i].get() == line)
                        {
                            target->remove_series(i);
                            break;
                        }
                    const auto placed = plot_histograms(
                        imgui->series_ops_host(),
                        fig_id,
                        target,
                        {*snap},
                        label,
                        [fm](const std::function<void(FigureId)>& on_created)
                        { on_created(fm->create_figure(FigureConfig{})); },
                        [fm](FigureId id) { return fm->queue_close_for_undo(id); },
                        "Plot as Histogram");
                    *counts = series_ops::count_series(imgui->series_ops_host());
                    return placed.made.empty() ? nullptr : placed.made.front();
                });
            ui->imgui_ui->set_data_sidebar(&ui->data_sidebar);
            ui->data_sidebar.set_undo_manager(&ui->undo_mgr);
            const auto shift_file = [imgui = ui->imgui_ui.get()](const std::string& path)
            { imgui->open_time_shift_of_file(path); };
            const auto can_shift = [imgui = ui->imgui_ui.get()](const std::string& path)
            { return imgui->curve_of_file(path) != nullptr; };
            ui->data_sidebar.set_shift_file(shift_file, can_shift);
            ui->log_browser_panel.set_shift_file(shift_file, can_shift);
            // Plotting a field (double-click, Enter, drop) is one undo step.
            ui->data_sidebar.model().set_plot_observer(
                [imgui = ui->imgui_ui.get(), counts]()
                { *counts = series_ops::count_series(imgui->series_ops_host()); },
                [imgui = ui->imgui_ui.get(), counts](const ui::data_sidebar::PlotResult& r)
                {
                    if (r.ok)
                        series_ops::record_added_since(imgui->series_ops_host(),
                                                       *counts,
                                                       "Plot from Data panel");
                });
        }
        ui->app_shell = std::make_unique<ui::shell::SpectraAppShell>(ui->imgui_ui.get());
        ui->imgui_ui->set_app_shell(ui->app_shell.get());
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        ui->tab_drag_controller.set_window_manager(options.window_manager);
        ui->tab_drag_controller.set_dock_system(&ui->dock_system);
        ui->tab_drag_controller.set_source_window_id(options.window_id);
        ui->imgui_ui->set_tab_drag_controller(&ui->tab_drag_controller);
        ui->imgui_ui->set_window_id(options.window_id);
        ui->imgui_ui->set_window_manager(options.window_manager);
    #endif
    }

    ui->data_interaction = std::make_unique<DataInteraction>();
    ui->data_interaction->set_theme_manager(options.theme_mgr);
    ui->data_interaction->set_axis_link_manager(&ui->axis_link_mgr);
    ui->data_interaction->set_undo_manager(&ui->undo_mgr);
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (options.window_manager && !options.headless)
    {
        ui->data_interaction->set_background_search(options.window_manager->waker());
        if (ui->imgui_ui)
        {
            ui->imgui_ui->events_panel().set_background_search(options.window_manager->waker());
            ui->imgui_ui->table_panel().set_background(options.window_manager->waker());
        }
    }
    #endif
    ui->data_interaction->set_fit_key(
        [keys = &ui->shortcut_mgr]()
        {
            const Shortcut fit = keys->shortcut_for_command("view.autofit");
            return fit.valid() ? fit.display_string() : std::string();
        });
    if (fig_mgr_ptr)
    {
        // Tip and annotation undo steps find their own figure by its ID,
        // also after a tab switch (nothing once it is closed).
        FigureLookup lookup;
        lookup.id_of = [fig_mgr_ptr](const Figure* fig) -> FigureId
        { return fig_mgr_ptr->registry().find_id(fig); };
        lookup.resolve = [fig_mgr_ptr](FigureId id) -> Figure*
        { return fig_mgr_ptr->get_figure(id); };
        ui->data_interaction->set_figure_lookup(std::move(lookup));
    }
    if (ui->imgui_ui)
    {
        ui->imgui_ui->set_data_interaction(ui->data_interaction.get());
        // ROI mini-toolbar: Copy / Export CSV of the selected x-range, or keep it.
        ui->data_interaction->set_region_action_callback(
            [imgui = ui->imgui_ui.get()](RegionSelect::Action                action,
                                         const DataInteraction::RegionRange& range)
            { imgui->region_action(action, *range.axes, range.x_min, range.x_max); });
    }
    ui->input_handler.set_data_interaction(ui->data_interaction.get());

    ui->box_zoom_overlay.set_input_handler(&ui->input_handler);
    if (ui->imgui_ui)
        ui->imgui_ui->set_box_zoom_overlay(&ui->box_zoom_overlay);

    ui->input_handler.set_animation_controller(&ui->anim_controller);
    ui->input_handler.set_smooth_wheel(true);
    ui->input_handler.set_gesture_recognizer(&ui->gesture);
    ui->input_handler.set_shortcut_manager(&ui->shortcut_mgr);
    ui->input_handler.set_undo_manager(&ui->undo_mgr);
    ui->input_handler.set_axis_link_manager(&ui->axis_link_mgr);
    ui->input_handler.set_toast_queue(&ui->toasts);

    auto* imgui_raw = ui->imgui_ui.get();
    ui->data_interaction->set_on_series_selected(
        [imgui_raw](Figure* fig, Axes* ax, int ax_idx, Series* s, int s_idx)
        {
            if (imgui_raw)
                imgui_raw->select_series(fig, ax, ax_idx, s, s_idx);
        });
    ui->data_interaction->set_on_series_right_click_selected(
        [imgui_raw](Figure* fig, Axes* ax, int ax_idx, Series* s, int s_idx)
        {
            if (imgui_raw)
                imgui_raw->select_series_no_toggle(fig, ax, ax_idx, s, s_idx);
        });
    ui->data_interaction->set_on_series_deselected(
        [imgui_raw]()
        {
            if (imgui_raw)
                imgui_raw->deselect_series();
        });
    ui->data_interaction->set_on_rect_series_selected(
        [imgui_raw](const std::vector<DataInteraction::RectSelectedEntry>& entries)
        {
            if (imgui_raw)
                imgui_raw->select_series_in_rect(entries);
        });

    // On the curve Shift adds; on a legend entry Ctrl selects at all, so it does not add here.
    if (ui->imgui_ui && ui->fig_mgr && options.registry)
        ui->data_interaction->legend().set_select_series(
            [imgui_raw, fm = ui->fig_mgr, registry = options.registry](AxesBase& axes,
                                                                       Series&   series,
                                                                       bool      add)
            {
                for (const FigureId id : fm->figure_ids())
                    if (Figure* fig = registry->get(id);
                        fig && series_ops::figure_owns_axes(*fig, &axes))
                    {
                        select_from_legend(*imgui_raw, *fig, series, add);
                        if (id != fm->active_index())   // in another pane
                            fm->queue_switch(id);
                        return;
                    }
            });

    if (ui->imgui_ui && ui->fig_mgr && options.registry)
        wire_file_plots(*ui, *options.registry);

    if (ui->imgui_ui)
    {
        ui->imgui_ui->set_pane_tab_duplicate_cb([fig_mgr_ptr](FigureId index)
                                                { fig_mgr_ptr->duplicate_figure(index); });
        // Close button, middle click and "Close" in the tab menu: same
        // unsaved-changes prompt as Ctrl+W.
        std::function<bool()> close_window;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (WindowManager* wm = options.window_manager)
            close_window = [wm, ui_raw = ui.get()]()
            { return wm->close_window_with_last_figure(ui_raw); };
    #endif
        ui->imgui_ui->set_pane_tab_close_cb(
            [fig_mgr_ptr, doc_ptr = &ui->document, toasts = &ui->toasts, close_window](
                FigureId index)
            { request_close_figure(*fig_mgr_ptr, *doc_ptr, *toasts, index, close_window); });
        // "Close Others" / "Close to the Right".
        ui->imgui_ui->set_pane_tab_close_several_cb(
            [fig_mgr_ptr, doc_ptr = &ui->document](std::vector<FigureId> ids, FigureId stays)
            { request_close_figures(*fig_mgr_ptr, *doc_ptr, std::move(ids), stays); });
        ui->imgui_ui->set_pane_tab_split_right_cb(
            [dock_ptr, fig_mgr_ptr](FigureId index)
            {
                auto* pane = dock_ptr->split_view().root()
                                 ? dock_ptr->split_view().root()->find_by_figure(index)
                                 : nullptr;
                if (!pane)
                    return;
                if (pane->figure_count() < 2)
                {
                    // A single tab has nothing to move: open a new figure there.
                    if (!dock_ptr->can_split())
                        return;
                    dock_ptr->split_into_new_pane(index,
                                                  fig_mgr_ptr->create_figure(),
                                                  SplitDirection::Horizontal);
                    return;
                }
                auto* new_pane = dock_ptr->split_figure_right(index, index);
                if (!new_pane)
                    return;
                auto* parent = new_pane->parent();
                if (parent && parent->first())
                    parent->first()->remove_figure(index);
                dock_ptr->set_active_figure_index(index);
            });
        ui->imgui_ui->set_pane_tab_split_down_cb(
            [dock_ptr, fig_mgr_ptr](FigureId index)
            {
                auto* pane = dock_ptr->split_view().root()
                                 ? dock_ptr->split_view().root()->find_by_figure(index)
                                 : nullptr;
                if (!pane)
                    return;
                if (pane->figure_count() < 2)
                {
                    // A single tab has nothing to move: open a new figure there.
                    if (!dock_ptr->can_split())
                        return;
                    dock_ptr->split_into_new_pane(index,
                                                  fig_mgr_ptr->create_figure(),
                                                  SplitDirection::Vertical);
                    return;
                }
                auto* new_pane = dock_ptr->split_figure_down(index, index);
                if (!new_pane)
                    return;
                auto* parent = new_pane->parent();
                if (parent && parent->first())
                    parent->first()->remove_figure(index);
                dock_ptr->set_active_figure_index(index);
            });
        ui->imgui_ui->set_pane_tab_rename_cb(
            [fig_mgr_ptr, undo = &ui->undo_mgr](size_t index, const std::string& title)
            { rename_figure_undoable(*fig_mgr_ptr, undo, index, title); });
        ui->imgui_ui->set_figure_title_callback(
            [fig_mgr_ptr](size_t fig_idx) -> std::string
            { return fig_mgr_ptr->get_title(static_cast<FigureId>(fig_idx)); });
        ui->imgui_ui->set_new_figure_callback(
            [fig_mgr_ptr](std::function<void(FigureId)> on_created)
            { fig_mgr_ptr->queue_create(std::move(on_created)); });
        ui->imgui_ui->set_close_figure_callback([fig_mgr_ptr](FigureId id)
                                                { return fig_mgr_ptr->queue_close_for_undo(id); });
        ui->imgui_ui->set_figure_ptr_callback([fig_mgr_ptr](FigureId id) -> Figure*
                                              { return fig_mgr_ptr->get_figure(id); });
        ui->imgui_ui->set_figures_callback(
            [fig_mgr_ptr]()
            {
                std::vector<const Figure*> figures;
                for (const FigureId id : fig_mgr_ptr->figure_ids())
                    figures.push_back(fig_mgr_ptr->get_figure(id));
                return figures;
            });
        ui->imgui_ui->set_figure_id_callback([fig_mgr_ptr](const Figure* fig) -> FigureId
                                             { return fig_mgr_ptr->registry().find_id(fig); });
    }

    auto* figure_tabs_raw = ui->figure_tabs.get();
    ui->dock_system.split_view().set_on_active_changed(
        [figure_tabs_raw, fig_mgr_ptr, guard_ptr, imgui_sel = ui->imgui_ui.get()](
            FigureId figure_index)
        {
            // A multi-selection belongs to the pane it was made in: moving to
            // another figure drops it, so Cut / Delete never act on series
            // the user is no longer looking at.
            if (imgui_sel)
            {
                auto& sel = imgui_sel->selection_context();
                if (sel.has_multi_selection()
                    && sel.figure != fig_mgr_ptr->get_figure(figure_index))
                    sel.clear();
            }
            if (*guard_ptr)
                return;
            *guard_ptr      = true;
            const auto& ids = fig_mgr_ptr->figure_ids();
            for (size_t i = 0; i < ids.size(); ++i)
            {
                if (ids[i] == figure_index)
                {
                    if (figure_tabs_raw && i < figure_tabs_raw->get_tab_count())
                        figure_tabs_raw->set_active_tab(i);
                    break;
                }
            }
            fig_mgr_ptr->queue_switch(figure_index);
            *guard_ptr = false;
        });

    ui->shortcut_mgr.set_command_registry(&ui->cmd_registry);
    ui->cmd_palette.set_command_registry(&ui->cmd_registry);
    ui->cmd_palette.set_shortcut_manager(&ui->shortcut_mgr);
    // The start page suggests ways to get data in; recent files are palette
    // items (QA S1-32, S1-33).
    ui->cmd_palette.set_has_figure_fn([fm = ui->fig_mgr]()
                                      { return fm && !fm->figure_ids().empty(); });
    ui->cmd_palette.set_before_open(
        [ui_raw]()
        {
            ui::shell::SpectraAppShell::sync_recent_file_commands(ui_raw->cmd_registry,
                                                                  ui_raw->imgui_ui.get());
        });
    // The Data panel's fields can be found and plotted from the palette, also
    // while that panel is closed.
    ui->cmd_palette.set_signal_source(
        [ui_raw]()
        {
            ui_raw->data_sidebar.model().refresh();
            return ui::data_sidebar::list_palette_signals(ui_raw->data_sidebar.model());
        });
    ui->cmd_palette.set_signal_plotter(
        [ui_raw](const PaletteSignal& signal, PaletteSignalPlace place)
        {
            const auto result = ui::data_sidebar::plot_palette_signal(
                ui_raw->data_sidebar.model(),
                signal,
                place,
                [ui_raw]()
                {
                    return ui::data_sidebar::active_figure_target(
                        *ui_raw->fig_mgr,
                        &ui_raw->undo_mgr,
                        ui_raw->input_handler.last_pressed_axes());
                });
            if (!result.ok)
                ui_raw->toasts.warning("Could not plot " + signal.name, result.message);
        });

    // The fields of the Inspector and of Settings: Enter goes to one.
    const auto figure_shown = [ui_raw]() -> Figure*
    { return ui_raw->fig_mgr ? ui_raw->fig_mgr->active_figure() : nullptr; };
    ui->cmd_palette.set_field_source(
        [ui_raw, figure_shown]()
        {
            std::vector<PaletteField> fields;
            if (Figure* figure = figure_shown(); figure && ui_raw->imgui_ui)
                fields = ui_raw->imgui_ui->inspector_palette_fields(*figure);
            for (PaletteField& field : ui::settings::list_settings_fields())
                fields.push_back(std::move(field));
            return fields;
        });
    ui->cmd_palette.set_field_opener(
        [ui_raw, figure_shown](const PaletteField& field)
        {
            if (field.panel == PaletteField::Panel::Settings)
                ui_raw->settings_panel.show_field(field.tab,
                                                  field.section.c_str(),
                                                  field.label.c_str());
            else if (Figure* figure = figure_shown(); figure && ui_raw->imgui_ui)
                ui_raw->imgui_ui->show_inspector_field(*figure, field);
        });

    Figure* initial_figure          = options.registry->get(options.initial_figure_id);
    ui->per_window_active_figure    = initial_figure;
    ui->per_window_active_figure_id = options.initial_figure_id;
    *active_figure_ptr              = initial_figure;
    *active_figure_id_ptr           = options.initial_figure_id;

    if (initial_figure)
    {
        ui->input_handler.set_figure(initial_figure);
        if (!initial_figure->axes().empty() && initial_figure->axes()[0])
        {
            ui->input_handler.set_active_axes(initial_figure->axes()[0].get());
            const auto& vp = initial_figure->axes()[0]->viewport();
            ui->input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
        }
    }

    CommandBindings bindings;
    bindings.ui_ctx           = ui.get();
    bindings.registry         = options.registry;
    bindings.active_figure    = active_figure_ptr;
    bindings.active_figure_id = active_figure_id_ptr;
    bindings.session          = options.session;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    bindings.window_mgr = options.window_manager;
    #endif
    register_standard_commands(bindings);
    if (ui->imgui_ui)
        ui->imgui_ui->sync_transform_commands();
    if (options.enable_autosave && !options.headless
        && options.mode == WindowUIContextBuildMode::Full)
    {
        ui->document.enable_autosave(DocumentSession::default_autosave_dir());
        ui->document.enable_view_state(DocumentSession::default_view_state_dir());
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (options.window_manager)
            ui->document.set_background_saves(options.window_manager->waker());
    #endif
    }

    if (options.export_format_registry)
    {
        PluginExportCommands::Options export_opts;
        export_opts.formats         = options.export_format_registry;
        export_opts.commands        = &ui->cmd_registry;
        export_opts.active_figure   = active_figure_ptr;
        export_opts.toasts          = &ui->toasts;
        export_opts.is_plotted_file = ui->is_plotted_file;
        export_opts.start_dir       = [ui_raw = ui.get()]() { return ui_raw->export_start_dir(); };
        export_opts.default_stem    = [ui_raw = ui.get()]()
        { return ui_raw->export_dialog.default_stem(); };
        export_opts.on_exported = [ui_raw = ui.get()](const std::string& path)
        { ui_raw->remember_export_dir(path); };
        ui->plugin_export_commands.attach(std::move(export_opts));
    }

    ui->settings_cfg.set_shortcut_manager(&ui->shortcut_mgr);
    ui->settings_cfg.load(ShortcutConfig::default_path());
    ui->settings_cfg.apply_overrides();

    ui->settings_store = options.settings_store;
    ui->settings_panel.set_settings_store(ui->settings_store);
    ui->settings_panel.set_theme_manager(options.theme_mgr);
    ui->settings_panel.set_shortcut_config(&ui->settings_cfg);
    ui->export_dialog.set_settings_store(ui->settings_store);
    ui->export_dialog.set_theme_manager(options.theme_mgr);
    ui->export_dialog.set_backend(options.backend);
    ui->export_dialog.set_start_dir_fn([ui_raw = ui.get()]()
                                       { return ui_raw->export_start_dir(); });
    ui->export_dialog.set_overlay_fn(
        [ui_raw = ui.get()](const Figure& figure)
        {
            OverlaySnapshot snapshot =
                ui_raw->data_interaction
                    ? ui_raw->data_interaction->capture_overlay_snapshot(figure)
                    : OverlaySnapshot{};
            snapshot.linked_x = linked_x_plots(ui_raw->axis_link_mgr, figure);
            return snapshot;
        });
    if (ui->imgui_ui)
    {
        ui->imgui_ui->set_settings_panel(&ui->settings_panel);
        ui->imgui_ui->set_settings_store(ui->settings_store);
        ui->imgui_ui->set_export_dialog(&ui->export_dialog);
        ui->imgui_ui->set_csv_export_dialog(&ui->csv_export_dialog);
    }
    if (ui->settings_store)
        ui::settings::apply_tick_label_settings(ui->settings_store->data().plot);
    if (ui->settings_store && ui->fig_mgr)
    {
        ui->fig_mgr->set_new_figure_hook(
            [store = ui->settings_store](Figure& fig)
            { ui::settings::apply_plot_defaults(fig, store->data().plot); });
    }
    // Settings -> UI Defaults: which panels a new window starts with.
    if (ui->settings_store && ui->imgui_ui)
    {
        const auto& d = ui->settings_store->data();
        ui->imgui_ui->set_nav_rail_visible(d.nav_rail_visible);
        // The app shell mirrors these into its panel registry every frame
        // (sync_panel_state_from_imgui); its panels do not exist yet here.
        ui->imgui_ui->set_startup_inspector_visible(d.inspector_visible);
        ui->imgui_ui->set_timeline_visible(d.timeline_visible);
    }
#endif

    return ui;
}

}   // namespace spectra
