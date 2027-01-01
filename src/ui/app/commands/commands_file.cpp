// commands_file.cpp — File command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"
#include "command_groups.hpp"
#include "ui/app/session_runtime.hpp"

#include <optional>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undoable_property.hpp"
#include "ui/figures/figure_manager.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/docking/dock_arrange.hpp"
    #include "ui/export_dialog.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/workspace/plugin_api.hpp"
    #include "ui/workspace/workspace.hpp"
    #include "ui/workspace/figure_copy.hpp"
    #include "ui/workspace/figure_serializer.hpp"
    #include "ui/workspace/csv_match.hpp"
    #include "ui/workspace/layout.hpp"
    #include "ui/workspace/layout_session.hpp"
    #include "ui/workspace/view_state.hpp"
    #include "ui/workspace/workspace_document.hpp"
    #include "ui/data/axis_link_state.hpp"
    #include "ui/data/clipboard_export.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "io/logs/log_reader_registry.hpp"

    #include "ui/app/csv_follow_host.hpp"
    #include "ui/app/launch_files.hpp"
    #include "ui/app/stdin_spool.hpp"
    #include "ui/app/window_png_export.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "core/data_binding.hpp"
    #include "core/figure_layout.hpp"

    #include <algorithm>
    #include <cctype>
    #include <chrono>
    #include <cstdlib>
    #include <ctime>
    #include <filesystem>
    #include <fstream>
    #include <iterator>
    #include <memory>
    #include <sstream>
    #include <unordered_map>
#endif

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
namespace
{
// "2026-12-16 14:03" (local time) of @p path's last write, "" if unknown.
std::string file_written_at(const std::string& path)
{
    std::error_code ec;
    const auto      mtime = std::filesystem::last_write_time(path, ec);
    if (ec)
        return {};
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        mtime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t t = std::chrono::system_clock::to_time_t(sys);
    std::tm           tm{};
    #ifdef _WIN32
    localtime_s(&tm, &t);
    #else
    localtime_r(&t, &tm);
    #endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
    return buf;
}
}   // namespace
#endif

std::vector<CommandDescriptor> make_file_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx           = ctx.ui_ctx;
    auto&  registry         = ctx.registry;
    auto*& active_figure    = *ctx.active_figure;
    auto&  imgui_ui         = ui_ctx.imgui_ui;
    auto&  data_interaction = ui_ctx.data_interaction;
    auto&  dock_system      = ui_ctx.dock_system;
    auto&  undo_mgr         = ui_ctx.undo_mgr;
    auto&  fig_mgr          = *ui_ctx.fig_mgr;
    auto&  tm               = *ui_ctx.theme_mgr;

    auto& toasts       = ui_ctx.toasts;
    auto& document     = ui_ctx.document;
    auto  file_name_of = [](const std::string& path)
    { return std::filesystem::path(path).filename().string(); };

    // Remember the export folder for this window and, through settings.json,
    // for the next session.
    auto remember_export_dir = [&ui_ctx](const std::string& path)
    { ui_ctx.remember_export_dir(path); };
    // The first export from a window starts next to the data, not in the
    // folder an earlier session exported to (WindowUIContext::export_start_dir).

    // Folder the data on screen came from: Open and Save As start there.
    auto data_folder = [&]() -> std::string
    { return imgui_ui ? imgui_ui->data_folder() : std::string(); };

    // The CSV file that bindings call @p source; "" when it is not found.
    auto locate_csv = [&ui_ctx](const std::string& source)
    {
        if (std::filesystem::path(source).is_absolute())
            return source;
        std::string found = ui_ctx.layout_session.csv_provider().locate(source);
        if (found.empty() && ui_ctx.settings_store)
            for (const std::string& recent : ui_ctx.settings_store->data().recent_files)
                if (std::filesystem::path(recent).filename().string() == source)
                    return recent;
        return found;
    };
    ui_ctx.locate_csv_file = locate_csv;
    ui_ctx.is_plotted_file = [&registry, locate_csv](const std::string& path)
    {
        bool plotted = false;
        for (FigureId id : registry.all_ids())
        {
            const Figure* fig = registry.get(id);
            if (!fig)
                continue;
            fig->for_each_axes(
                [&](const AxesBase* ax)
                {
                    for (const auto& s : ax->series())
                    {
                        const auto b = s ? parse_data_binding(s->data_binding()) : std::nullopt;
                        if (plotted || !b || b->scheme != BindingScheme::Csv)
                            continue;
                        std::error_code ec;
                        plotted = std::filesystem::equivalent(locate_csv(b->source), path, ec);
                    }
                });
        }
        return plotted;
    };

    // File name (no extension) for an export of the active figure: its tab
    // title, or for a generic "Figure N" tab the data file its first bound
    // series came from, then the workspace file.
    auto default_export_stem = [&]() -> std::string
    {
        if (!active_figure)
            return {};
        std::string title   = fig_mgr.get_title(registry.find_id(active_figure));
        const bool  generic = title.empty()
                             || (title.rfind("Figure ", 0) == 0
                                 && title.find_first_not_of("0123456789", 7) == std::string::npos);
        if (generic)
        {
            title.clear();
            auto from_bindings = [&](const auto& axes_list)
            {
                for (const auto& ax : axes_list)
                {
                    if (!ax)
                        continue;
                    for (const auto& sp : ax->series())
                    {
                        if (!sp || sp->data_binding().empty() || !title.empty())
                            continue;
                        const auto b = parse_data_binding(sp->data_binding());
                        if (b && b->scheme == BindingScheme::Csv && !b->source.empty())
                            title = std::filesystem::path(b->source).stem().string();
                    }
                }
            };
            from_bindings(active_figure->axes());
            from_bindings(active_figure->all_axes());
            if (title.empty() && !document.path().empty())
                title = std::filesystem::path(document.path()).stem().string();
        }
        std::string stem;
        for (char ch : title)
        {
            const auto u = static_cast<unsigned char>(ch);
            if (std::isalnum(u) || ch == '-' || ch == '_' || ch == '.' || u >= 0x80)
                stem += ch;
            else if (!stem.empty() && stem.back() != '_')
                stem += '_';
        }
        while (!stem.empty() && (stem.back() == '_' || stem.back() == '.'))
            stem.pop_back();
        return stem;
    };

    // ─── File > Export ───────────────────────────────────────────────────
    // Every image export goes through the Export Figure dialog's offscreen
    // render (the figure alone, at the chosen size / DPI / theme / style):
    //   file.export_dialog        Export Figure...   Ctrl+Shift+E
    //   file.export_again         Export Again       Ctrl+E  (same file and
    //                             settings; opens the dialog the first time)
    //   file.export_png/svg/pdf/html  the dialog with that format selected
    // A screenshot of the whole window is Tools > Screenshot (Window).
    // Last export target per figure (this session), for Export Again.
    auto last_targets = std::make_shared<std::unordered_map<FigureId, std::string>>();
    ui_ctx.export_dialog.set_default_name_fn(default_export_stem);
    ui_ctx.export_dialog.set_figure_id_fn([&](const Figure& figure)
                                          { return registry.find_id(&figure); });
    ui_ctx.export_dialog.set_on_exported(
        [&, last_targets, remember_export_dir, file_name_of](const std::string& path, FigureId id)
        {
            remember_export_dir(path);
            (*last_targets)[id] = path;
            toasts.success("Exported " + file_name_of(path), ui::ToastQueue::folder_detail(path));
        });
    ui_ctx.export_dialog.set_on_copied(
        [&toasts](uint32_t w, uint32_t h)
        {
            toasts.success("Copied figure image",
                           std::to_string(w) + " \xc3\x97 " + std::to_string(h) + " px");
        });
    ui_ctx.export_dialog.set_on_error([&toasts](const std::string& title, const std::string& detail)
                                      { toasts.error(title, detail); });

    struct ImageExport
    {
        const char*                id;
        const char*                label;
        const char*                shortcut;
        ui::settings::ExportFormat format;
    };
    static const ImageExport image_exports[] = {
        {"file.export_png", "Export PNG...", "", ui::settings::ExportFormat::Png},
        {"file.export_svg", "Export SVG...", "", ui::settings::ExportFormat::Svg},
        {"file.export_pdf", "Export PDF...", "Ctrl+Alt+E", ui::settings::ExportFormat::Pdf},
        {"file.export_html", "Export Interactive HTML...", "", ui::settings::ExportFormat::Html},
    };
    for (const ImageExport& ex : image_exports)
    {
        cmds.push_back({ex.id,
                        ex.label,
                        ex.shortcut,
                        "File",
                        static_cast<uint16_t>(ui::Icon::Export),
                        [&, ex]()
                        {
                            if (active_figure)
                                ui_ctx.export_dialog.open(ex.format);
                        }});
    }

    cmds.push_back({"file.export_again",
                    "Export Again",
                    "Ctrl+E",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Export),
                    [&, last_targets]()
                    {
                        if (!active_figure)
                            return;
                        const auto it = last_targets->find(registry.find_id(active_figure));
                        if (it == last_targets->end())
                        {
                            // Nothing exported from this figure yet: choose where and how.
                            ui_ctx.export_dialog.open();
                            return;
                        }
                        auto              settings = ui_ctx.export_dialog.stored_settings();
                        const std::string ext      = logs::lowercase_extension(it->second);
                        settings.format            = ui::settings::export_format_from_string(ext);
                        const std::string target   = it->second;   // on_exported rewrites the map
                        ui_ctx.export_dialog.start_export(*active_figure, settings, target);
                    }});

    // The window as it is on screen (panels, legends where they are drawn).
    cmds.push_back({"tools.screenshot_window",
                    "Screenshot (Window)...",
                    "F12",
                    "Tools",
                    static_cast<uint16_t>(ui::Icon::Export),
                    [&, default_export_stem, remember_export_dir, file_name_of]()
                    {
                        if (!active_figure)
                            return;
                        std::string stem = default_export_stem();
                        ask_save_path_async(
                            "Save Window Screenshot",
                            (stem.empty() ? std::string("spectra") : stem) + "_window.png",
                            {"*.png"},
                            "PNG Image",
                            ui_ctx.export_start_dir(),
                            [&, remember_export_dir, file_name_of](const std::string& chosen)
                            {
                                if (!active_figure)
                                    return;
                                std::string path = chosen;
                                if (std::filesystem::path(path).extension().empty())
                                    path += ".png";
                                remember_export_dir(path);
                                const std::string fail = "Could not save the screenshot";
                                if (!active_figure->save_png(path))
                                {
                                    toasts.error(fail, "Cannot write " + path);
                                    return;
                                }
                                // Read back from the window a moment later (toasts and the
                                // FPS readout are left out of that frame).
                                active_figure->export_req_.png_window_capture = true;
                                toasts.watch_file_write(path, "Saved " + file_name_of(path), fail);
                            });
                    }});

    {
        CsvExportDialog::Host host;
        host.default_stem    = default_export_stem;
        host.start_dir       = [&ui_ctx]() { return ui_ctx.export_start_dir(); };
        host.on_exported     = remember_export_dir;
        host.is_plotted_file = ui_ctx.is_plotted_file;
        host.selected_series = [&]() -> std::vector<const Series*>
        {
            std::vector<const Series*> out;
            if (imgui_ui)
            {
                for (const auto& e : imgui_ui->selection_context().selected_series)
                {
                    const Series* s = e.series;
                    if (s)
                        out.push_back(s);
                }
            }
            return out;
        };
        host.cursor_range = [&data_interaction, &active_figure]() -> std::optional<CursorRange>
        {
            return data_interaction && active_figure
                       ? data_interaction->cursor_range(*active_figure)
                       : std::nullopt;
        };
        ui_ctx.csv_export_dialog.set_host(std::move(host));
        ui_ctx.csv_export_dialog.set_toasts(&toasts);
    }

    cmds.push_back({"file.export_csv",
                    "Export CSV Data...",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::FileText),
                    [&]()
                    {
                        if (active_figure && imgui_ui)
                            imgui_ui->open_csv_export_options();
                    }});

    cmds.push_back({"file.copy_to_clipboard",
                    "Copy as Image",
                    "Ctrl+Shift+C",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Copy),
                    [&]()
                    {
                        if (!active_figure || !registry.get(registry.find_id(active_figure)))
                            return;
                        if (figure_has_plugin_series(*active_figure))
                        {
                            // Plugin series only exist in this window's renderer.
                            active_figure->copy_to_clipboard();
                            toasts.info("Copying the figure as shown in the window");
                            return;
                        }
                        // The figure alone, with the Export dialog's remembered choices.
                        ui_ctx.export_dialog.start_copy(*active_figure,
                                                        ui_ctx.export_dialog.stored_settings());
                    }});

    // File > Open... (Ctrl+O): .spectra workspaces / figures / layouts and
    // data files (tables, ULog, MCAP).
    auto open_any = [&, file_name_of](const std::string& path) -> bool
    {
        // File types (and bag folders) that plugins open come first.
        if (ui_ctx.plugin_file_open && ui_ctx.plugin_file_open(path))
            return true;
        std::error_code ec;
        // An add-on's file without the add-on: say which one opens it.
        if (const auto hint = addon_hint(path);
            !hint.empty() && !ui_ctx.log_browser_panel.can_open(path))
        {
            toasts.error("Cannot open " + file_name_of(path), std::string(hint));
            return false;
        }
        if (std::filesystem::is_directory(path, ec))
        {
            toasts.error("Cannot open " + file_name_of(path),
                         "It is a folder. Open the files in it (a ROS 2 bag folder needs the "
                         "ROS 2 plugin)");
            return false;
        }
        if (!std::filesystem::is_regular_file(path, ec))
        {
            // In full: a relative path starts at a folder the user does not see.
            const auto full = std::filesystem::absolute(path, ec);
            toasts.error("Could not open " + file_name_of(path),
                         "File not found: " + (ec ? path : full.string()));
            if (ui_ctx.log_browser_panel.can_open(path))
                ui_ctx.log_browser_panel.report_missing(path);
            return false;
        }
        const OpenFileKind kind = classify_open_file(
            path,
            [&](const std::string& f) { return ui_ctx.log_browser_panel.can_open(f); });
        if (kind == OpenFileKind::Csv)
        {
            if (!imgui_ui)
                return false;
            imgui_ui->request_csv_load(path);
            return true;
        }
        if (kind == OpenFileKind::Log)
        {
            // open_log_file() also shows the panel and records a recent file.
            if (imgui_ui ? imgui_ui->open_log_file(path) : ui_ctx.log_browser_panel.open_file(path))
                return true;
            // The reader's own message (e.g. unsupported compression).
            const std::string& why = ui_ctx.log_browser_panel.status();
            toasts.error("Could not open " + file_name_of(path),
                         why.empty() ? std::string("The file could not be read") : why);
            return false;
        }
        if (kind == OpenFileKind::Layout)
            return ui_ctx.layout_session.open(path);
        toasts.error("Cannot open " + file_name_of(path), why_not_opened(path));
        return false;
    };

    cmds.push_back({"file.open",
                    "Open...",
                    "Ctrl+O",
                    "File",
                    static_cast<uint16_t>(ui::Icon::FolderOpen),
                    [&]()
                    {
                        // Native dialog; the chosen file goes through open_path()
                        // and from there to open_any (set_open_file_handler).
                        if (imgui_ui)
                            imgui_ui->open_file_with_dialog();
                    }});
    ui_ctx.open_file_fn = open_any;
    // Start page recent list, command-line files, drops and the dialog above
    // all route through ImGuiIntegration::open_path(): give it this window's
    // handler so they get workspace sniffing and toasts too.
    if (imgui_ui)
        imgui_ui->set_open_file_handler(open_any);

    cmds.push_back({"file.open_log",
                    "Open Log...",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::FolderOpen),
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->open_log_with_dialog();
                    }});

    auto& layout_session = ui_ctx.layout_session;
    layout_session.set_figure_registry(&registry);

    // One entry per id, null where there is no figure.
    auto figures_of = [&](const std::vector<FigureId>& ids)
    {
        std::vector<Figure*> out;
        for (FigureId id : ids)
            out.push_back(id == INVALID_FIGURE_ID ? nullptr : registry.get(id));
        return out;
    };
    // Notes live in DataInteraction, also those of a figure without data.
    auto is_blank = [&](const Figure& fig)
    {
        return is_blank_figure(fig)
               && (!data_interaction
                   || data_interaction->capture_overlay_snapshot(fig).annotations.empty());
    };
    auto links_fingerprint = [&, is_blank]() -> uint64_t
    {
        std::vector<std::pair<uint64_t, const Figure*>> figs;
        for (FigureId id : fig_mgr.figure_ids())
        {
            const Figure* fig = registry.get(id);
            if (fig && !is_blank(*fig))
                figs.emplace_back(static_cast<uint64_t>(id), fig);
        }
        return axis_links_fingerprint(ui_ctx.axis_link_mgr, figs);
    };

    // This window's workspace state (Save Workspace and Save Layout).
    auto capture_workspace = [&, figures_of]() -> WorkspaceData
    {
        WorkspaceData::PanelState panels;
        if (imgui_ui)
        {
            auto& lm                 = imgui_ui->get_layout_manager();
            panels.inspector_visible = lm.is_inspector_visible();
            panels.inspector_width   = lm.inspector_width();
            panels.nav_rail_expanded = lm.is_nav_rail_expanded();
        }

        std::vector<Figure*> figs;
        for (auto id : fig_mgr.figure_ids())
        {
            Figure* f = registry.get(id);
            if (f)
                figs.push_back(f);
        }
        auto data = Workspace::capture(figs,
                                       fig_mgr.active_index(),
                                       tm.current_theme_name(),
                                       panels.inspector_visible,
                                       panels.inspector_width,
                                       panels.nav_rail_expanded);
        if (data_interaction)
        {
            data.interaction.crosshair_enabled = data_interaction->crosshair_active();
            data.interaction.tooltip_enabled   = data_interaction->tooltip_active();
            data.interaction.spikes3d_enabled  = data_interaction->spikes3d_active();
            for (const auto& m : data_interaction->markers())
            {
                if (m.is_3d)
                    continue;   // workspace markers are 2D only
                OverlaySnapshot::MarkerEntry me;
                me.data_x       = m.data_x;
                me.data_y       = m.data_y;
                me.series_label = m.series_label;
                me.point_index  = m.point_index;
                for (auto* fig : figs)
                {
                    if (!fig || !m.axes)
                        continue;
                    for (size_t ai = 0; ai < fig->axes().size(); ++ai)
                    {
                        if (fig->axes()[ai].get() == m.axes)
                            me.axes_index = ai;
                    }
                }
                data.interaction.markers.push_back(std::move(me));
            }

            for (const auto& ann : data_interaction->annotations().annotations())
            {
                if (ann.editing)
                    continue;
                if (ann.text.empty())
                    continue;
                OverlaySnapshot::AnnotationEntry ae;
                ae.data_x     = ann.data_x;
                ae.data_y     = ann.data_y;
                ae.text       = ann.text;
                ae.color      = ann.color;
                ae.offset_x   = ann.offset_x;
                ae.offset_y   = ann.offset_y;
                ae.axes_index = 0;
                if (ann.axes && !figs.empty())
                {
                    for (auto* fig : figs)
                    {
                        if (!fig)
                            continue;
                        size_t ai = 0;
                        for (const auto& ax : fig->axes())
                        {
                            if (ax.get() == ann.axes)
                            {
                                ae.axes_index = ai;
                                break;
                            }
                            ++ai;
                        }
                    }
                }
                data.interaction.annotations.push_back(std::move(ae));
            }
        }
        for (size_t i = 0; i < data.figures.size() && i < fig_mgr.count(); ++i)
        {
            // Positional: figure i is the i-th tab (ids are not indices).
            const FigureId fid               = fig_mgr.figure_ids()[i];
            data.figures[i].custom_tab_title = fig_mgr.get_title(fid);
            data.figures[i].is_modified      = fig_mgr.is_modified(fid);
        }
        data.undo_count                   = undo_mgr.undo_count();
        data.redo_count                   = undo_mgr.redo_count();
        data.dock_state                   = dock_system.serialize();
        const std::vector<Figure*> linked = figures_of(fig_mgr.figure_ids());
        data.axis_link_state =
            capture_axis_links(ui_ctx.axis_link_mgr, {linked.begin(), linked.end()});
        data.last_export_dir = ui_ctx.last_export_dir;
        if (ui_ctx.plugin_manager)
            data.plugin_state = ui_ctx.plugin_manager->serialize_state();
        data.addon_settings = ui_ctx.addon_settings.capture(AddonSettings::Target::File);
        return data;
    };

    // Window state into the default location (no data, no file name).  Kept
    // for the command palette and scripts; File > Save is the user-facing save.
    cmds.push_back({"file.save_workspace",
                    "Legacy: Save Session State (window state, no data)",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Save),
                    [&, capture_workspace]()
                    {
                        WorkspaceData data = capture_workspace();
                        // Figure positions, not this session's figure ids.
                        const auto& ids         = fig_mgr.figure_ids();
                        auto        position_of = [&ids](FigureId id) -> std::optional<FigureId>
                        {
                            auto it = std::find(ids.begin(), ids.end(), id);
                            if (it == ids.end())
                                return std::nullopt;
                            return static_cast<FigureId>(it - ids.begin());
                        };
                        data.active_figure_index = position_of(fig_mgr.active_index()).value_or(0);
                        data.dock_state          = remap_dock_figures(data.dock_state, position_of);
                        // Says where it went: nothing else shows this save.
                        const std::string path = Workspace::default_path();
                        if (Workspace::save(path, data))
                            toasts.success("Saved session state",
                                           "Window layout, no data: " + path);
                        else
                            toasts.error("Could not save session state", "Cannot write " + path);
                    }});

    // ─── File > Save / Save As: the whole window, data included ──────────
    auto capture_document = [&, capture_workspace]() -> std::optional<WorkspaceDocument::Writer>
    {
        WorkspaceData data     = capture_workspace();
        data.data_palette_name = tm.current_data_palette_name();
        data.source_files      = ui_ctx.data_sidebar.files();
        std::erase_if(data.source_files, is_stdin_file);
        if (ui_ctx.csv_follow)
            data.followed_files = ui_ctx.csv_follow->followed_files(ui_ctx);
        const auto& ids         = fig_mgr.figure_ids();
        auto        position_of = [&ids](FigureId id) -> std::optional<FigureId>
        {
            auto it = std::find(ids.begin(), ids.end(), id);
            if (it == ids.end())
                return std::nullopt;
            return static_cast<FigureId>(it - ids.begin());
        };
        data.active_figure_index = position_of(fig_mgr.active_index()).value_or(0);
        data.dock_state          = remap_dock_figures(data.dock_state, position_of);

        // Encoded and written later, maybe on another thread: the figures may
        // change by then, these copies do not.
        auto figures = std::make_shared<std::vector<FigureCopy>>();
        for (FigureId id : ids)
        {
            const Figure* fig = registry.get(id);
            if (!fig)
                continue;
            if (data_interaction)
            {
                const OverlaySnapshot snap = data_interaction->capture_overlay_snapshot(*fig);
                figures->emplace_back(*fig, &snap);
            }
            else
            {
                figures->emplace_back(*fig);
            }
        }
        return
            [json = Workspace::serialize_json(data), figures](std::ostream& out, std::string& error)
        { return WorkspaceDocument::write(out, json, *figures, &error); };
    };

    document.set_toasts(&toasts);
    document.set_capture_fn(capture_document);
    document.set_snapshot_fn(
        [&, links_fingerprint, is_blank]()
        {
            DocumentTracker::Snapshot snap;
            uint64_t                  h = 1469598103934665603ULL;
            for (FigureId id : fig_mgr.figure_ids())
            {
                Figure* fig = registry.get(id);
                if (fig && is_blank(*fig))
                {
                    snap.figures.emplace_back(id, k_blank_figure);
                    continue;
                }
                const std::string title = fig_mgr.get_title(id);
                h                       = (h ^ static_cast<uint64_t>(id)) * 1099511628211ULL;
                h                       = (h ^ std::hash<std::string>{}(title)) * 1099511628211ULL;
                if (fig)
                {
                    // Data tips and annotations live in DataInteraction, not
                    // the Figure, but are saved with it: editing them counts.
                    uint64_t fp = figure_fingerprint(*fig);
                    if (data_interaction)
                        fp = (fp ^ data_interaction->overlay_fingerprint(*fig)) * 1099511628211ULL;
                    snap.figures.emplace_back(id, fp);
                }
            }
            snap.structure = h ^ links_fingerprint();
            return snap;
        });
    // Pan / zoom / camera: kept for a saved document without marking it
    // modified (see DocumentSession, view state).
    auto view_figures = [&]()
    {
        std::vector<const Figure*> figs;
        for (FigureId id : fig_mgr.figure_ids())
            figs.push_back(registry.get(id));
        return figs;
    };
    document.set_view_state_fns([view_figures]() { return view_fingerprint(view_figures()); },
                                [view_figures]() { return capture_view_state(view_figures()); });
    document.set_suggest_name_fn([&]() { return fig_mgr.file_name_for(fig_mgr.active_index()); });
    // Save As starts next to the file, else where layouts were last saved,
    // else in the folder the data came from.  Non-blocking.
    document.set_ask_save_path_async_fn(
        [&, data_folder](const std::string& suggested, std::function<void(const std::string&)> done)
        {
            std::string dir;
            if (!document.path().empty())
                dir = std::filesystem::path(document.path()).parent_path().string();
            else if (!layout_session.last_dir.empty())
                dir = layout_session.last_dir;
            else
                dir = data_folder();
            ask_save_path_async("Save As",
                                suggested,
                                {"*.spectra"},
                                "Spectra workspace",
                                dir,
                                [&, done = std::move(done)](const std::string& path)
                                {
                                    layout_session.last_dir =
                                        std::filesystem::path(path).parent_path().string();
                                    if (done)
                                        done(path);
                                });
        });
    document.set_on_saved([&](const std::string& path) { layout_session.recent().push(path); });

    cmds.push_back(
        {"file.save", "Save", "Ctrl+S", "File", static_cast<uint16_t>(ui::Icon::Save), [&]() {
             document.save();
         }});

    cmds.push_back({"file.save_as",
                    "Save As...",
                    "Ctrl+Shift+S",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Save),
                    [&]() { document.save_as(); }});

    // Save the window as a shareable layout: data bindings, no data.
    auto save_layout_to = [&, capture_workspace, file_name_of](const std::string& path) -> bool
    {
        WorkspaceData data;
        // Unresolved series show "[unresolved: ...]" in the legend; save their real labels.
        layout_session.with_saved_labels([&]() { data = capture_workspace(); });
        Workspace::make_layout(data);
        data.addon_settings    = ui_ctx.addon_settings.capture(AddonSettings::Target::Layout);
        data.data_palette_name = tm.current_data_palette_name();

        // Store figure positions, not this session's figure ids.
        const auto& ids         = fig_mgr.figure_ids();
        auto        position_of = [&ids](FigureId id) -> std::optional<FigureId>
        {
            auto it = std::find(ids.begin(), ids.end(), id);
            if (it == ids.end())
                return std::nullopt;
            return static_cast<FigureId>(it - ids.begin());
        };
        data.active_figure_index = position_of(fig_mgr.active_index()).value_or(0);
        data.dock_state          = remap_dock_figures(data.dock_state, position_of);

        // The CSV bindings of a layout hold file names only: remember the
        // folders those files are in, so the layout finds them when it is
        // saved somewhere else than next to its data.
        {
            std::vector<std::string>           dirs;
            std::vector<std::string>           logs;
            std::map<std::string, std::string> files;
            for (const auto& f : data.figures)
                for (const auto& ss : f.series)
                {
                    const auto binding = parse_data_binding(ss.binding);
                    if (const auto* log =
                            binding ? ui_ctx.log_browser_panel.file_with(*binding) : nullptr)
                        logs.push_back(log->path);
                    if (!binding || binding->scheme != BindingScheme::Csv)
                        continue;
                    const std::string found = locate_csv(binding->source);
                    if (!found.empty())
                    {
                        dirs.push_back(std::filesystem::path(found).parent_path().string());
                        files[binding->source] = found;
                        if (ui_ctx.csv_follow && ui_ctx.csv_follow->follows(found)
                            && !is_stdin_file(found))
                            data.followed_files.push_back(binding->source);
                    }
                }
            Workspace::set_layout_data_dirs(data, dirs, path);
            Workspace::set_layout_logs(data, logs, path);
            keep_csv_files(data, path, files);
            keep_log_files(data, path);
        }

        if (!Workspace::save(path, data))
        {
            SPECTRA_LOG_WARN("layout", "Could not write layout {}", path);
            toasts.error("Could not export " + file_name_of(path), "Cannot write " + path);
            return false;
        }
        size_t bindings      = 0;
        size_t empty_figures = 0;   // have series, but none can be re-bound
        for (const auto& f : data.figures)
        {
            size_t bound = 0;
            for (const auto& ss : f.series)
                bound += ss.binding.empty() ? 0 : 1;
            bindings += bound;
            if (bound == 0 && !f.series.empty())
                ++empty_figures;
        }
        // A layout holds no data: say so, and warn about figures whose series
        // have no data source to re-bind (they will open empty).
        const std::string summary = std::to_string(data.figures.size()) + " figure"
                                    + (data.figures.size() == 1 ? "" : "s") + ", "
                                    + std::to_string(bindings) + " data binding"
                                    + (bindings == 1 ? "" : "s") + ", no data";
        if (empty_figures > 0)
            toasts.warning("Exported layout " + file_name_of(path),
                           std::to_string(empty_figures) + " of "
                               + std::to_string(data.figures.size())
                               + " figures have no data source and will open empty. "
                                 "Use File > Save to keep the data.");
        else
            toasts.success("Exported layout " + file_name_of(path), summary);
        SPECTRA_LOG_INFO("layout",
                         "Saved layout {} ({} figure(s), {} data binding(s))",
                         path,
                         data.figures.size(),
                         bindings);
        layout_session.recent().push(path);
        return true;
    };

    cmds.push_back({"file.save_layout",
                    "Export Shareable Layout (no data)...",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Save),
                    [&, save_layout_to]()
                    {
                        // The start page has no figure to lay out (the menu
                        // item is greyed there; the palette lands here).
                        if (fig_mgr.count() == 0)
                        {
                            toasts.info("Nothing to export",
                                        "A layout is made from open figures: plot some data "
                                        "first");
                            return;
                        }
                        const std::string name = fig_mgr.file_name_for(fig_mgr.active_index());
                        ask_save_path_async(
                            "Export Shareable Layout",
                            name.empty() ? "layout.spectra" : name + "-layout.spectra",
                            {"*.spectra"},
                            "Spectra layout",
                            layout_session.last_dir,
                            [&, save_layout_to](const std::string& chosen)
                            {
                                const std::string path = with_extension(chosen, ".spectra");
                                layout_session.last_dir =
                                    std::filesystem::path(path).parent_path().string();
                                save_layout_to(path);
                            });
                    }});

    // Add-on settings of a file opened into an empty window.
    auto restore_addon_settings = [&](const WorkspaceData& data)
    {
        ui_ctx.addon_settings.restore(data.addon_settings);
        std::string names;
        for (const std::string& name : ui_ctx.addon_settings.missing())
            names += (names.empty() ? "" : ", ") + name;
        if (!names.empty())
            toasts.info("This file uses add-ons that are not loaded",
                        names + ". Their settings stay in the file.");
    };

    // Open a layout: new figures (tabs) whose series re-resolve their bindings.
    // Returns why it could not, or "".
    auto open_json_layout =
        [&, restore_addon_settings, figures_of](const std::string& path) -> const char*
    {
        WorkspaceData data;
        if (!Workspace::load(path, data))
        {
            SPECTRA_LOG_WARN("layout", "Could not open layout {}", path);
            return "The layout file is damaged, cut off or from a newer Spectra";
        }
        if (data.figures.empty())
            return "The layout file has no figures";
        validate_workspace_data(data);
        find_log_files(data, path);
        if (!data.layout_only)
            SPECTRA_LOG_INFO("layout",
                             "{} is a workspace, not a layout: opening its figures without "
                             "series",
                             path);

        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path  abs_path = fs::absolute(path, ec);
        // CSV files are looked up next to the layout, in the data folders the
        // layout recorded (relative, then absolute), in the working directory
        // and in the folders of recently opened data files.
        {
            std::vector<std::string> extra{fs::current_path(ec).string()};
            if (ui_ctx.settings_store)
                for (const std::string& recent : ui_ctx.settings_store->data().recent_files)
                    extra.push_back(fs::path(recent).parent_path().string());
            layout_session.csv_provider().search_first(
                Workspace::layout_search_dirs(data, path, extra));
        }
        layout_session.last_dir = abs_path.parent_path().string();

        // The files given with the layout are read in place of its own.
        std::vector<std::string> bindings;
        for (const auto& figure : data.figures)
            for (const auto& series : figure.series)
                bindings.push_back(series.binding);
        auto given = layout_session.match_given_files(bindings);
        // A layout that names no log is filled when the one given is open.
        for (CsvMatch& match : layout_session.match_given_logs(bindings, false))
            if (!match.source.empty())
                given.push_back(std::move(match));
        // Those that were shifted in time.
        std::vector<std::string> shifted;
        for (const auto& figure : data.figures)
            for (const auto& series : figure.series)
                if (const auto b = parse_data_binding(series.binding);
                    b && series.time_shift != 0.0)
                    shifted.push_back(binding_file(*b));
        use_csv_matches(data, given);
        for (const CsvMatch& match : given)
        {
            const std::string from = fs::path(match.source).filename().string();
            const std::string to   = fs::path(match.file).filename().string();
            if (!match.missing.empty())
                toasts.warning(to + " does not have all columns of " + from, match.missing);
            else if (from != to)
                toasts.info(to + " takes the place of " + from,
                            fs::path(path).filename().string()
                                + (std::ranges::find(shifted, match.source) == shifted.end()
                                       ? ""
                                       : ", without the time shift of " + from));
        }

        const bool fresh = fig_mgr.count() == 0;
        // First: an add-on may bring back the source the bindings name.
        if (fresh)
            restore_addon_settings(data);
        auto result = instantiate_layout(data, registry, layout_session.resolver());
        result.logs = Workspace::layout_logs(data, path);
        for (size_t i = 0; i < result.figure_ids.size(); ++i)
        {
            const FigureId id = result.figure_ids[i];
            fig_mgr.add_figure(id, FigureState(id, registry.get(id)));
            if (!data.figures[i].custom_tab_title.empty())
                fig_mgr.set_title(id, data.figures[i].custom_tab_title);
            if (Figure* fig = registry.get(id))
                ui_ctx.log_browser_panel.update_figure(*fig);   // a flight log's modes and events
        }

        restore_axis_links(ui_ctx.axis_link_mgr,
                           data.axis_link_state,
                           figures_of(result.figure_ids),
                           !fresh);

        // Window-level state only when the layout is the whole window;
        // opened next to existing figures it just adds tabs.
        if (fresh)
        {
            // The theme is the user's choice (Settings), not the file's: the saved
            // theme_name is not applied, so opening or restoring a file never
            // switches e.g. Light back to Night.
            if (!data.data_palette_name.empty())
                tm.set_data_palette(data.data_palette_name);
            if (imgui_ui)
            {
                auto& lm = imgui_ui->get_layout_manager();
                if (data.panels.inspector_visible)
                    lm.set_inspector_visible(*data.panels.inspector_visible);
                if (data.panels.nav_rail_expanded)
                    lm.set_nav_rail_expanded(*data.panels.nav_rail_expanded);
            }
            if (data.layout_only && !data.dock_state.empty())
                dock_arrange::restore_saved(dock_system, data.dock_state, result.figure_ids);
            if (data_interaction)
            {
                data_interaction->set_crosshair(data.interaction.crosshair_enabled);
                data_interaction->set_tooltip(data.interaction.tooltip_enabled);
                data_interaction->set_spikes3d(data.interaction.spikes3d_enabled);
            }
        }
        if (!result.figure_ids.empty())
        {
            size_t active = 0;
            if (data.layout_only && data.active_figure_index < result.figure_ids.size())
                active = static_cast<size_t>(data.active_figure_index);
            fig_mgr.queue_switch(result.figure_ids[active]);
        }

        SPECTRA_LOG_INFO("layout",
                         "Opened layout {}: {} bound, {} waiting, {} unresolved",
                         path,
                         result.count(BindingStatus::Bound),
                         result.count(BindingStatus::Waiting),
                         result.count(BindingStatus::Unresolved));
        // Listed in the Data panel, where another file can take their place.
        std::vector<std::string> files;
        for (const LayoutBindingSlot& slot : result.slots)
            if (const auto b = parse_data_binding(slot.uri);
                b && b->scheme == BindingScheme::Csv && !slot.result.file.empty()
                && std::ranges::find(files, slot.result.file) == files.end())
                files.push_back(slot.result.file);
        ui_ctx.data_sidebar.add_unloaded_files(files);
        if (ui_ctx.csv_follow)
            ui_ctx.csv_follow->files().follow_later(data.followed_files);
        layout_session.adopt(std::move(result));
        layout_session.recent().push(path);
        return "";
    };

    // A workspace document (File > Save): its figures, with data, become new
    // tabs.  Into an empty window it also brings the window state back.
    // @p damaged counts the figures that could not be loaded (skipped).
    auto open_workspace_document = [&, restore_addon_settings, figures_of](const std::string& path,
                                                                           size_t& damaged) -> bool
    {
        damaged = 0;
        std::string               bytes;
        WorkspaceDocumentContents contents;
        if (!WorkspaceDocument::read_file(path, bytes)
            || !WorkspaceDocument::decode(bytes, contents))
            return false;
        WorkspaceData data;
        if (!Workspace::deserialize_json(contents.workspace_json, data))
            data = WorkspaceData{};
        validate_workspace_data(data);

        const bool            fresh = fig_mgr.count() == 0;
        std::vector<FigureId> new_ids;
        // One per saved figure, INVALID_FIGURE_ID for a damaged one.
        std::vector<FigureId> saved_ids(contents.figure_blobs.size(), INVALID_FIGURE_ID);
        for (size_t i = 0; i < contents.figure_blobs.size(); ++i)
        {
            auto               fig = std::make_unique<Figure>();
            OverlaySnapshot    snap;
            std::istringstream in(contents.figure_blobs[i], std::ios::binary);
            if (!FigureSerializer::load(in, *fig, &snap))
            {
                SPECTRA_LOG_WARN("document", "{}: figure {} is damaged, skipped", path, i + 1);
                ++damaged;
                continue;
            }
            const FigureId id = registry.register_figure(std::move(fig));
            fig_mgr.add_figure(id, FigureState(id, registry.get(id)));
            if (i < data.figures.size() && !data.figures[i].custom_tab_title.empty())
                fig_mgr.set_title(id, data.figures[i].custom_tab_title);
            // Append: each figure's overlays join those of the figures
            // already open (and of the previous blobs).
            if (data_interaction)
                data_interaction->append_overlay_snapshot(snap, *registry.get(id));
            new_ids.push_back(id);
            saved_ids[i] = id;
        }
        if (new_ids.empty())
            return false;
        restore_axis_links(ui_ctx.axis_link_mgr,
                           data.axis_link_state,
                           figures_of(saved_ids),
                           !fresh);

        if (fresh)
        {
            // The theme is the user's choice (Settings), not the file's: the saved
            // theme_name is not applied, so opening or restoring a file never
            // switches e.g. Light back to Night.
            if (!data.data_palette_name.empty())
                tm.set_data_palette(data.data_palette_name);
            if (imgui_ui)
            {
                auto& lm = imgui_ui->get_layout_manager();
                if (data.panels.inspector_visible)
                    lm.set_inspector_visible(*data.panels.inspector_visible);
                if (data.panels.nav_rail_expanded)
                    lm.set_nav_rail_expanded(*data.panels.nav_rail_expanded);
            }
            if (!data.dock_state.empty())
                dock_arrange::restore_saved(dock_system, data.dock_state, saved_ids);
            if (data_interaction)
            {
                data_interaction->set_crosshair(data.interaction.crosshair_enabled);
                data_interaction->set_tooltip(data.interaction.tooltip_enabled);
                data_interaction->set_spikes3d(data.interaction.spikes3d_enabled);
            }
            restore_addon_settings(data);
            // The view the file was last looked at with (pan / zoom after
            // the last save), when every figure loaded.
            if (new_ids.size() == contents.figure_blobs.size())
            {
                const std::string view = document.load_view_state(path);
                if (!view.empty())
                {
                    std::vector<Figure*> figs;
                    for (FigureId id : new_ids)
                        figs.push_back(registry.get(id));
                    apply_view_state(view, figs);
                }
            }
        }
        for (std::string& file : data.source_files)
            file = Workspace::find_source_file(file, path);
        ui_ctx.data_sidebar.add_unloaded_files(data.source_files);
        if (ui_ctx.csv_follow)
            ui_ctx.csv_follow->files().follow_later(data.followed_files);
        const size_t   last   = saved_ids.size() - 1;
        const FigureId active = saved_ids[std::min<size_t>(data.active_figure_index, last)];
        fig_mgr.queue_switch(active != INVALID_FIGURE_ID ? active : new_ids.front());
        SPECTRA_LOG_INFO("document", "Opened {} ({} figure(s))", path, new_ids.size());
        return true;
    };
    // One figure saved by Save Figure (FigureSerializer): a new tab.
    auto open_figure_file = [&](const std::string& path) -> bool
    {
        auto            fig = std::make_unique<Figure>();
        OverlaySnapshot snap;
        if (!FigureSerializer::load(path, *fig, &snap))
            return false;
        const FigureId id = registry.register_figure(std::move(fig));
        fig_mgr.add_figure(id, FigureState(id, registry.get(id)));
        fig_mgr.set_numbered_title(id, std::filesystem::path(path).stem().string());
        if (data_interaction)
            data_interaction->append_overlay_snapshot(snap, *registry.get(id));
        fig_mgr.queue_switch(id);
        return true;
    };

    // The figures of a file that was added to another one, in a window of
    // their own that has the file.
    SessionRuntime* session          = ctx.session;
    const auto      queue_own_window = [&, session](std::vector<FigureId> figs, PendingDetach move)
    {
        const auto ids = fig_mgr.figure_ids();   // some may be closed by now
        std::erase_if(figs, [&](FigureId id) { return std::ranges::find(ids, id) == ids.end(); });
        if (figs.empty())
            return;
        const Figure* first = registry.get(figs.front());
        move.figure_id      = figs.front();
        move.width          = first && first->width() > 0 ? first->width() : 800;
        move.height         = first && first->height() > 0 ? first->height() : 600;
        move.title          = fig_mgr.get_title(figs.front());
        move.screen_x       = 80;
        move.screen_y       = 80;
        move.more.assign(figs.begin() + 1, figs.end());
        session->queue_detach(std::move(move));
    };
    const auto move_file_to_new_window = [queue_own_window](const std::string&           path,
                                                            const std::string&           stamp,
                                                            const std::vector<FigureId>& figs)
    {
        PendingDetach move;
        move.file       = path;
        move.file_stamp = stamp;
        queue_own_window(figs, std::move(move));
    };

    // The CSV files and logs given with a file whose figures have their data: their
    // columns take the place of what the new figures show.
    const auto use_given_files = [&](size_t open_before)
    {
        std::vector<std::string> bindings;
        const auto               ids = fig_mgr.figure_ids();
        for (size_t i = open_before; i < ids.size(); ++i)
            if (const Figure* fig = registry.get(ids[i]))
                for (const Axes* ax : axes_with_twins(*fig))
                    for (const auto& series : ax->series())
                        if (series)
                            bindings.push_back(series->data_binding());
        if (!imgui_ui)
            return;
        for (const CsvMatch& match : layout_session.match_given_files(bindings))
            imgui_ui->replace_csv_file(match.source, match.file);
        for (const CsvMatch& match : layout_session.match_given_logs(bindings, true))
            imgui_ui->replace_log_file(match.source, match.file);
    };

    // Every .spectra open (File > Open, Open Recent, drag and drop, --layout)
    // lands here and is routed by the file's contents.
    layout_session.set_open_handler(
        [&,
         open_json_layout,
         open_workspace_document,
         open_figure_file,
         file_name_of,
         session,
         move_file_to_new_window,
         use_given_files](const std::string& path) -> bool
        {
            const std::string name        = file_name_of(path);
            const size_t      open_before = fig_mgr.count();
            document.detect_changes();   // made before the file came
            switch (WorkspaceDocument::sniff_file(path))
            {
                case SpectraFileKind::Missing:
                    toasts.error("Could not open " + name, "File not found: " + path);
                    layout_session.recent().remove(path);
                    return false;
                case SpectraFileKind::WorkspaceDocument:
                {
                    const bool fresh   = open_before == 0;
                    size_t     damaged = 0;
                    if (!open_workspace_document(path, damaged))
                    {
                        toasts.error("Could not open " + name,
                                     "The workspace file is damaged or from a newer Spectra");
                        return false;
                    }
                    layout_session.recent().push(path);
                    use_given_files(open_before);
                    // Three files opened are three tabs "Figure 1" otherwise.
                    if (const auto ids = fig_mgr.figure_ids(); ids.size() == open_before + 1)
                        fig_mgr.name_after_file(ids.back(), path);
                    document.figures_opened();
                    if (damaged > 0)
                    {
                        // Not the save target: saving would write the file
                        // again without the figures that did not load.
                        toasts.warning("Opened " + name + " in part",
                                       std::to_string(damaged)
                                           + " damaged figure(s) were left out. Save under a "
                                             "new name to keep the original file.");
                        return true;
                    }
                    if (fresh)
                        document.adopt_opened(path);
                    // Its figures are part of the window's file from now on.
                    else if (!document.path().empty())
                    {
                        const uint64_t toast = toasts.success(
                            "Added " + name + " to " + file_name_of(document.path()),
                            "Save writes both into " + file_name_of(document.path()));
                        if (session)
                        {
                            const auto            ids = fig_mgr.figure_ids();
                            std::vector<FigureId> added(
                                ids.begin() + static_cast<std::ptrdiff_t>(open_before),
                                ids.end());
                            toasts.set_action(toast,
                                              "Open in New Window",
                                              [move_file_to_new_window,
                                               path,
                                               added,
                                               stamp = DocumentSession::file_stamp(path)]()
                                              { move_file_to_new_window(path, stamp, added); });
                        }
                        return true;
                    }
                    toasts.success("Opened " + name, ui::ToastQueue::folder_detail(path));
                    return true;
                }
                case SpectraFileKind::Figure:
                    if (!open_figure_file(path))
                    {
                        toasts.error("Could not open " + name, "The figure file is damaged");
                        return false;
                    }
                    document.figures_opened();
                    use_given_files(open_before);
                    layout_session.recent().push(path);
                    toasts.success("Opened " + name, ui::ToastQueue::folder_detail(path));
                    return true;
                case SpectraFileKind::Json:
                    if (const std::string error = open_json_layout(path); !error.empty())
                    {
                        toasts.error("Could not open " + name, error);
                        return false;
                    }
                    document.figures_opened();
                    return true;
                case SpectraFileKind::Unknown:
                default:
                    toasts.error("Could not open " + name, "Not a Spectra file");
                    return false;
            }
        });
    document.set_open_fn(open_workspace_document);
    #ifdef SPECTRA_USE_GLFW
    if (session && ctx.window_mgr)
        document.set_open_restored_fn(
            [&, open_workspace_document, queue_own_window](
                const std::string&                   autosave,
                const DocumentSession::RecoveryInfo& info,
                size_t&                              damaged)
            {
                const size_t before = fig_mgr.count();
                if (!open_workspace_document(autosave, damaged))
                    return false;
                const auto    ids = fig_mgr.figure_ids();
                PendingDetach move;
                move.restored = true;
                // In part it is a new document, as in restore_recovery().
                if (damaged == 0)
                {
                    move.file       = info.original_path;
                    move.file_stamp = info.disk_stamp;
                    move.autosave   = autosave;
                }
                queue_own_window({ids.begin() + static_cast<std::ptrdiff_t>(before), ids.end()},
                                 std::move(move));
                return true;
            });
    #endif
    layout_session.set_fill_guard(
        [&](const std::function<void()>& fill)
        {
            document.detect_changes();
            fill();
            // The flight modes and events of a log that filled a plot.
            for (const FigureId id : registry.all_ids())
                if (Figure* fig = registry.get(id))
                    ui_ctx.log_browser_panel.update_figure(*fig);
            document.absorb_external_changes();
        });

    cmds.push_back({"file.open_layout",
                    "Open Layout...",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::FolderOpen),
                    [&]()
                    {
                        ask_open_path_async("Open Layout",
                                            {"*.spectra"},
                                            "Spectra layout",
                                            layout_session.last_dir,
                                            [&](const std::string& path)
                                            { layout_session.open(path); });
                    }});

    cmds.push_back({"file.data_bindings",
                    "Data Bindings",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::Link),
                    [&]() { layout_session.set_visible(!layout_session.is_visible()); }});

    cmds.push_back(
        {"file.load_workspace",
         "Legacy: Restore Session State",
         "",
         "File",
         static_cast<uint16_t>(ui::Icon::FolderOpen),
         [&, figures_of]()
         {
             WorkspaceData     data;
             const std::string state_path = Workspace::default_path();
             if (!Workspace::load(state_path, data))
             {
                 toasts.info("No saved session state",
                             "Legacy: Save Session State writes one; File > Save keeps the "
                             "data too");
                 return;
             }
             {
                 // With no figure open (welcome screen) the workspace brings its
                 // figures back: same size and subplot layout, empty axes (series
                 // data is not stored in workspaces). Loading into open figures
                 // keeps them and is undoable as before.
                 const bool had_figures = active_figure != nullptr && fig_mgr.count() > 0;
                 if (fig_mgr.count() == 0)
                 {
                     for (const auto& fs : data.figures)
                     {
                         FigureId id = registry.register_figure(Workspace::build_figure(fs));
                         fig_mgr.add_figure(id, FigureState(id, registry.get(id)));
                     }
                 }
                 Figure* target = active_figure;
                 if (!target && fig_mgr.count() > 0)
                     target = registry.get(fig_mgr.active_index());
                 if (!target)
                     return;
                 std::vector<Figure*> figs;
                 for (auto id : fig_mgr.figure_ids())
                 {
                     Figure* f = registry.get(id);
                     if (f)
                         figs.push_back(f);
                 }
                 // Into open figures: the target's change is one undo step
                 // by node ID (as before, the other figures' is not).
                 if (had_figures)
                     edit(&undo_mgr,
                          *target,
                          "Load workspace",
                          [&]() { Workspace::apply(data, figs); });
                 else
                 {
                     Workspace::apply(data, figs);
                     restore_axis_links(ui_ctx.axis_link_mgr,
                                        data.axis_link_state,
                                        figures_of(fig_mgr.figure_ids()),
                                        false);
                 }
                 if (data_interaction)
                 {
                     data_interaction->set_crosshair(data.interaction.crosshair_enabled);
                     data_interaction->set_tooltip(data.interaction.tooltip_enabled);
                     data_interaction->set_spikes3d(data.interaction.spikes3d_enabled);

                     // Markers: find the series by label in the saved axes
                     // (first figure that has it), keeping absolute x/y.
                     data_interaction->clear_markers();
                     for (const auto& me : data.interaction.markers)
                     {
                         const Axes*   axes_ptr   = nullptr;
                         const Series* series_ptr = nullptr;
                         for (auto* fig : figs)
                         {
                             if (!fig || me.axes_index >= fig->axes().size()
                                 || !fig->axes()[me.axes_index])
                                 continue;
                             const Axes* ax = fig->axes()[me.axes_index].get();
                             for (const auto& sp : ax->series())
                             {
                                 if (sp && sp->label() == me.series_label)
                                 {
                                     series_ptr = sp.get();
                                     axes_ptr   = ax;
                                     break;
                                 }
                             }
                             if (series_ptr)
                                 break;
                         }
                         data_interaction->add_marker(me.data_x,
                                                      me.data_y,
                                                      series_ptr,
                                                      me.point_index,
                                                      axes_ptr);
                     }

                     data_interaction->annotations().clear();
                     for (const auto& ae : data.interaction.annotations)
                     {
                         if (ae.text.empty())
                             continue;
                         const Axes* axes_ptr = nullptr;
                         for (auto* fig : figs)
                         {
                             if (!fig)
                                 continue;
                             if (ae.axes_index < fig->axes().size() && fig->axes()[ae.axes_index])
                             {
                                 axes_ptr = fig->axes()[ae.axes_index].get();
                                 break;
                             }
                         }
                         size_t idx =
                             data_interaction->annotations().add(ae.data_x, ae.data_y, axes_ptr);
                         auto& ann    = data_interaction->annotations().annotations_mut()[idx];
                         ann.text     = ae.text;
                         ann.color    = ae.color;
                         ann.offset_x = ae.offset_x;
                         ann.offset_y = ae.offset_y;
                         ann.editing  = false;
                     }
                 }
                 for (size_t i = 0; i < data.figures.size() && i < fig_mgr.count(); ++i)
                 {
                     if (!data.figures[i].custom_tab_title.empty())
                     {
                         fig_mgr.set_title(fig_mgr.figure_ids()[i],
                                           data.figures[i].custom_tab_title);
                     }
                 }
                 if (data.active_figure_index < fig_mgr.count())
                 {
                     fig_mgr.queue_switch(fig_mgr.figure_ids()[data.active_figure_index]);
                 }
                 // The theme is the user's choice (Settings), not the file's: the saved
                 // theme_name is not applied, so opening or restoring a file never
                 // switches e.g. Light back to Night.
                 if (imgui_ui)
                 {
                     auto& lm = imgui_ui->get_layout_manager();
                     if (data.panels.inspector_visible)
                         lm.set_inspector_visible(*data.panels.inspector_visible);
                     if (data.panels.nav_rail_expanded)
                         lm.set_nav_rail_expanded(*data.panels.nav_rail_expanded);
                 }
                 if (!data.dock_state.empty())
                     dock_arrange::restore_saved(dock_system,
                                                 data.dock_state,
                                                 fig_mgr.figure_ids());
                 if (ui_ctx.plugin_manager && !data.plugin_state.empty())
                     ui_ctx.plugin_manager->deserialize_state(data.plugin_state);
                 if (!data.last_export_dir.empty())
                     ui_ctx.last_export_dir = data.last_export_dir;
                 // Session state has no data: say what came back, and from when.
                 const std::string when = file_written_at(state_path);
                 const size_t      n    = data.figures.size();
                 toasts.success("Restored session state",
                                std::to_string(n) + (n == 1 ? " figure" : " figures")
                                    + " (layout only, no data)"
                                    + (when.empty() ? std::string() : ", saved " + when));
             }
         }});

    cmds.push_back(
        {"file.save_figure",
         "Save Active Figure As...",
         "",
         "File",
         static_cast<uint16_t>(ui::Icon::Save),
         [&, default_export_stem, data_folder, file_name_of]()
         {
             if (!active_figure)
                 return;
             std::string stem = default_export_stem();
             ask_save_path_async(
                 "Save Figure",
                 (stem.empty() ? std::string("figure") : stem) + ".spectra",
                 {"*.spectra"},
                 "Spectra Figure",
                 layout_session.last_dir.empty() ? data_folder() : layout_session.last_dir,
                 [&, file_name_of](const std::string& chosen)
                 {
                     if (!active_figure)
                         return;
                     const std::string path = with_extension(chosen, ".spectra");
                     bool              ok   = false;
                     if (data_interaction)
                     {
                         auto snap = data_interaction->capture_overlay_snapshot(*active_figure);
                         ok        = FigureSerializer::save(path, *active_figure, &snap);
                     }
                     else
                     {
                         ok = FigureSerializer::save(path, *active_figure);
                     }
                     if (ok)
                         toasts.success("Saved " + file_name_of(path),
                                        ui::ToastQueue::folder_detail(path));
                     else
                         toasts.error("Could not save " + file_name_of(path),
                                      "Cannot write " + path);
                 });
         }});

    cmds.push_back({"file.load_figure",
                    "Replace Active Figure from File...",
                    "",
                    "File",
                    static_cast<uint16_t>(ui::Icon::FolderOpen),
                    [&, data_folder, file_name_of, open_figure_file]()
                    {
                        if (!active_figure)
                            return;
                        ask_open_path_async(
                            "Open Figure",
                            {"*.spectra"},
                            "Spectra Figure",
                            layout_session.last_dir.empty() ? data_folder()
                                                            : layout_session.last_dir,
                            [&, file_name_of, open_figure_file](const std::string& path)
                            {
                                if (WorkspaceDocument::sniff_file(path) != SpectraFileKind::Figure)
                                {
                                    toasts.error("Could not open " + file_name_of(path),
                                                 "Not a single-figure .spectra file");
                                    return;
                                }
                                // The file opens as a new figure and the old one closes,
                                // so a wrong choice can be taken back (Reopen).
                                const FigureId old = fig_mgr.active_index();
                                if (!open_figure_file(path))
                                {
                                    toasts.error("Could not open " + file_name_of(path),
                                                 "The figure file is damaged");
                                    return;
                                }
                                close_figure_reopenable(fig_mgr, toasts, old, "Replaced");
                            });
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
