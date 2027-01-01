#include "ui/app/export_layout.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_shapes.hpp>

#include "core/config_paths.hpp"
#include "core/data_binding.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/app/offscreen_export.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/data/axis_link_state.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/figures/figure_registry.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/logs/log_plots.hpp"
#include "ui/overlay/data_interaction.hpp"
#include "ui/overlay/measure_math.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/binding_resolver.hpp"
#include "ui/workspace/csv_match.hpp"
#include "ui/workspace/figure_copy.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/layout.hpp"
#include "ui/workspace/overlay_snapshot.hpp"
#include "ui/workspace/workspace.hpp"
#include "ui/workspace/workspace_document.hpp"

namespace spectra
{

namespace
{

namespace fs = std::filesystem;
using ui::settings::ExportFormat;

// Reads a file at once: there is no window that has to go on meanwhile.
class CsvFilesNow final : public CsvBindingProvider
{
   public:
    explicit CsvFilesNow(const std::vector<std::string>& dirs) { files_.search_first(dirs); }

    std::string    locate(const std::string& name) override { return files_.locate(name); }
    const CsvData& load(const std::string& path, const CsvOptions& options) override
    {
        return files_.load(path, options);
    }

   private:
    FileCsvBindingProvider files_;
};

// The figures of the file, as a window would show them.
struct OpenedFile
{
    ui::ThemeManager     theme;   // that of the export: new notes take its accent colour
    FigureRegistry       registry;
    std::vector<Figure*> figures;
    AxisLinkManager      links;
    DataInteraction      overlays;   // notes and data tips
    std::string          palette;
    std::string          warning;   // what is not as the command asks for
    std::string          error;     // why they cannot be drawn, "" when they can

    OpenedFile() { ui::ThemeManager::claim_current(&theme); }
    ~OpenedFile() { ui::ThemeManager::release_current(&theme); }
    OpenedFile(const OpenedFile&)            = delete;
    OpenedFile& operator=(const OpenedFile&) = delete;

    Figure* add(std::unique_ptr<Figure> figure)
    {
        figures.push_back(registry.get(registry.register_figure(std::move(figure))));
        return figures.back();
    }
};

std::string file_name(const std::string& path)
{
    return fs::path(path).filename().string();
}

void warn(OpenedFile& file, const std::string& text)
{
    file.warning += (file.warning.empty() ? "" : "; ") + text;
}

// The files given with the layout.
struct GivenFiles
{
    std::vector<std::string> tables;
    std::vector<std::string> logs;   // as bindings name them: log_source()
};

std::optional<DataBinding> log_binding(const std::string& uri)
{
    auto b = parse_data_binding(uri);
    if (b && b->scheme != BindingScheme::Ulog && b->scheme != BindingScheme::Log)
        b.reset();
    return b;
}

bool is_ulog(const std::string& file)
{
    return open_file_extension(file) == "ulg";
}

// Why the files given with the layout cannot take the place of its own.
std::string match_error(const std::vector<CsvMatch>& matches, const std::vector<std::string>& files)
{
    for (const CsvMatch& m : matches)
        if (!m.missing.empty())
            return file_name(m.file) + " cannot take the place of " + file_name(m.source) + ": "
                   + m.missing;
    for (const std::string& file : files)
    {
        std::error_code ec;
        const bool      used = std::ranges::any_of(matches,
                                              [&](const CsvMatch& m)
                                              { return fs::equivalent(m.file, file, ec); });
        if (used)
            continue;
        // It may be empty, or no table at all.
        const std::string why = parse_csv(file).error;
        return file_name(file)
               + (why.empty() ? " has none of the columns that the layout shows" : ": " + why);
    }
    return {};
}

// The same for the logs.
std::string log_match_error(const std::vector<CsvMatch>&    matches,
                            const std::vector<std::string>& bindings,
                            const std::vector<std::string>& logs)
{
    for (const std::string& log : logs)
    {
        const bool used = std::ranges::find(matches, log, &CsvMatch::file) != matches.end()
                          || std::ranges::any_of(bindings,
                                                 [&](const std::string& uri)
                                                 {
                                                     const auto b = log_binding(uri);
                                                     return b && b->file == log;
                                                 });
        if (!used)
            return file_name(log) + ": the layout has no " + (is_ulog(log) ? "ULog" : "recording")
                   + " left whose place it can take";
    }
    return {};
}

// Reads the logs that the curves of the layout @p data at @p path are of: those of
// @p matches, and of its own those that none of them takes the place of.
std::string open_logs(const WorkspaceData&         data,
                      const std::string&           path,
                      const std::vector<CsvMatch>& matches,
                      ui::logs::LogBrowserPanel&   logs)
{
    std::vector<std::string> files;
    const auto               add = [&files](const std::string& file)
    {
        if (std::ranges::find(files, file) == files.end())
            files.push_back(file);
    };
    // The curves of a layout with one log do not name it.
    const auto add_unnamed = [&](bool ulog)
    {
        const auto given = std::ranges::find_if(
            matches,
            [&](const CsvMatch& m) { return m.source.empty() && is_ulog(m.file) == ulog; });
        if (given != matches.end())
        {
            add(given->file);
            return true;
        }
        bool found = false;
        for (const std::string& own : Workspace::layout_logs(data, path))
            if (is_ulog(own) == ulog)
            {
                add(own);
                found = true;
            }
        return found;
    };
    for (const auto& figure : data.figures)
        for (const auto& series : figure.series)
        {
            const auto b = log_binding(series.binding);
            if (!b)
                continue;
            const bool ulog = b->scheme == BindingScheme::Ulog;
            if (!b->file.empty())
                add(b->file);
            else if (!add_unnamed(ulog))
                return std::string("the layout does not say which ") + (ulog ? "ULog" : "recording")
                       + " its curves are of; name one after the layout";
        }
    for (const std::string& file : files)
        if (!logs.open_file(file))
            return logs.status();
    return {};
}

// The curves without data, one line per reason.
std::string unresolved_error(const std::vector<LayoutBindingSlot>& slots)
{
    std::vector<std::pair<std::string, std::string>> reasons;   // and the curves
    for (const LayoutBindingSlot& slot : slots)
    {
        if (slot.result.status == BindingStatus::Bound)
            continue;
        auto it = std::ranges::find(reasons,
                                    slot.result.message,
                                    &std::pair<std::string, std::string>::first);
        if (it == reasons.end())
            it = reasons.insert(reasons.end(), {slot.result.message, {}});
        it->second += (it->second.empty() ? "" : ", ") + slot.label;
    }
    std::string out;
    for (const auto& [reason, curves] : reasons)
        out += (out.empty() ? "" : "; ") + reason + (curves.empty() ? "" : " (" + curves + ")");
    return out;
}

// The curves of @p saved that have no slot: a layout brings back lines, scatter
// plots and strips of states only.
std::string curves_left_out(const WorkspaceData& saved, const LayoutOpenResult& opened)
{
    std::string out;
    for (size_t i = 0; i < saved.figures.size() && i < opened.figure_ids.size(); ++i)
    {
        std::vector<std::string> there;
        for (const LayoutBindingSlot& slot : opened.slots)
            if (slot.figure_id == opened.figure_ids[i])
                there.push_back(slot.label);
        for (const auto& series : saved.figures[i].series)
        {
            const auto it = std::ranges::find(there, series.name);
            if (it != there.end())
                there.erase(it);
            else
                out +=
                    (out.empty() ? "" : ", ") + (series.name.empty() ? series.type : series.name);
        }
    }
    return out;
}

// What the add-ons read from @p logs, null when there is no ULog.
std::unique_ptr<UlogBindingProvider> addon_fields(const LogFieldsFn&               log_fields,
                                                  const ui::logs::LogBrowserPanel& logs)
{
    const bool any =
        std::ranges::any_of(logs.files(), [](const auto& f) { return is_ulog(f.path); });
    return any && log_fields ? log_fields(logs) : nullptr;
}

void open_layout(const std::string& path,
                 const GivenFiles&  given,
                 const LogFieldsFn& log_fields,
                 OpenedFile&        out)
{
    WorkspaceData data;
    if (!Workspace::load(path, data))
    {
        out.error = "the file is damaged, cut off or from a newer Spectra";
        return;
    }
    if (!data.layout_only)
    {
        out.error = "the file has no data and does not say where it is; save a layout with File > "
                    "Export > Shareable Layout";
        return;
    }
    validate_workspace_data(data);
    find_log_files(data, path);

    std::vector<std::string> bindings;
    std::vector<std::string> shifted;   // files whose curves were moved in time
    for (const auto& figure : data.figures)
        for (const auto& series : figure.series)
        {
            bindings.push_back(series.binding);
            if (const auto b = parse_data_binding(series.binding); b && series.time_shift != 0.0)
                shifted.push_back(binding_file(*b));
        }
    std::vector<CsvMatch>       matches     = match_csv_files(bindings, given.tables);
    const std::vector<CsvMatch> log_matches = match_log_files(bindings, given.logs);
    out.error                               = match_error(matches, given.tables);
    if (out.error.empty())
        out.error = log_match_error(log_matches, bindings, given.logs);
    if (!out.error.empty())
        return;
    // Curves that name no log are of the one that is open.
    std::ranges::copy_if(log_matches,
                         std::back_inserter(matches),
                         [](const CsvMatch& m) { return !m.source.empty(); });
    use_csv_matches(data, matches);
    for (const CsvMatch& m : matches)
        if (file_name(m.source) != file_name(m.file)
            && std::ranges::find(shifted, m.source) != shifted.end())
            warn(out,
                 file_name(m.file) + " is drawn without the time shift of " + file_name(m.source));
    ui::logs::LogBrowserPanel logs;
    out.error = open_logs(data, path, log_matches, logs);
    if (!out.error.empty())
        return;
    const auto addon     = addon_fields(log_fields, logs);
    const auto from_logs = [&](const DataBinding& binding,
                               Series&            series,
                               FigureId           figure_id,
                               uint32_t           axes_index) -> BindingResult
    {
        const Figure* figure = out.registry.get(figure_id);
        if (!figure || axes_index >= figure->axes().size() || !figure->axes()[axes_index])
            return {BindingStatus::Unresolved, "the plot is gone"};
        // As in a window: first the add-on's reading of a field, and what it computes.
        if (addon && binding.scheme == BindingScheme::Ulog && binding.x_source.empty()
            && binding.z_field.empty())
            if (const auto read =
                    addon->bind_ulog_of(binding.file, binding.source, binding.field, series);
                read.status == BindingStatus::Bound)
                return read;
        BindingResult read =
            ui::logs::read_log_field(logs, binding, *figure->axes()[axes_index], series);
        if (read.status == BindingStatus::Unresolved && !logs.file_with(binding))
        {
            std::string names = file_name(binding.file);
            if (binding.file.empty())
                for (const auto& f : logs.files())
                    if (is_ulog(f.path) == (binding.scheme == BindingScheme::Ulog))
                        names += (names.empty() ? "" : " or ") + f.name;
            read.message = "no " + binding_field(binding) + " in " + names;
        }
        return read;
    };

    std::error_code ec;
    CsvFilesNow     csv(Workspace::layout_search_dirs(data, path, {fs::current_path(ec).string()}));
    const LayoutOpenResult opened =
        instantiate_layout(data,
                           out.registry,
                           BindingResolver(nullptr, &csv, nullptr, nullptr, from_logs));
    out.error = unresolved_error(opened.slots);
    if (const std::string names = curves_left_out(data, opened); !names.empty())
        warn(out, "a layout brings back lines, scatter plots and states only, without " + names);
    for (const FigureId id : opened.figure_ids)
        out.figures.push_back(out.registry.get(id));
    restore_axis_links(out.links, data.axis_link_state, out.figures, false);
    out.palette = data.data_palette_name;
}

// One figure with its data (Save Figure), or a whole window (File > Save).
void open_with_data(const std::string& path, bool one_figure, OpenedFile& out)
{
    std::string               bytes;
    WorkspaceDocumentContents contents;
    WorkspaceData             data;
    const bool                read = WorkspaceDocument::read_file(path, bytes);
    if (one_figure)
        contents.figure_blobs.push_back(std::move(bytes));
    else if (read && WorkspaceDocument::decode(bytes, contents)
             && Workspace::deserialize_json(contents.workspace_json, data))
        validate_workspace_data(data);
    for (const std::string& blob : contents.figure_blobs)
    {
        auto               figure = std::make_unique<Figure>();
        OverlaySnapshot    overlay;
        std::istringstream in(blob, std::ios::binary);
        if (!FigureSerializer::load(in, *figure, &overlay))
        {
            out.error = "the file is damaged or from a newer Spectra";
            return;
        }
        out.overlays.append_overlay_snapshot(overlay, *out.add(std::move(figure)));
    }
    if (contents.figure_blobs.empty())
        out.error = "the file is damaged or from a newer Spectra";
    if (!data.axis_link_state.empty())
        restore_axis_links(out.links, data.axis_link_state, out.figures, false);
    out.palette = data.data_palette_name;
}

// The columns and fields of @p given take the place of what figures with data show.
void replace_data(const GivenFiles& given, const LogFieldsFn& log_fields, OpenedFile& out)
{
    std::vector<std::string>   bindings;
    std::vector<const Series*> curves;
    for (Figure* figure : out.figures)
        figure->for_each_axes(
            [&](AxesBase* axes)
            {
                for (const auto& series : axes->series())
                    if (series)
                    {
                        bindings.push_back(series->data_binding());
                        curves.push_back(series.get());
                    }
            });
    const std::vector<CsvMatch> matches     = match_csv_files(bindings, given.tables);
    const std::vector<CsvMatch> log_matches = match_log_files(bindings, given.logs);
    out.error                               = match_error(matches, given.tables);
    if (out.error.empty())
        out.error = log_match_error(log_matches, bindings, given.logs);

    // Those that no file is for, and curves that are of none, such as a fit.
    std::vector<const Series*> old;
    for (size_t i = 0; i < curves.size(); ++i)
    {
        const auto  b    = parse_data_binding(bindings[i]);
        const auto& from = b && b->scheme == BindingScheme::Csv ? matches : log_matches;
        const bool  is_new =
            b && b->scheme != BindingScheme::Topic
            && (std::ranges::find(from, binding_file(*b), &CsvMatch::source) != from.end()
                || std::ranges::find(given.logs, binding_file(*b)) != given.logs.end());
        if (!is_new && !curves[i]->is_reference_line()
            && !dynamic_cast<const ShapeSeries*>(curves[i]))
            old.push_back(curves[i]);
    }

    std::vector<std::string> shifts;
    const auto               done = [&](const CsvMatch& m, const CsvReload& curves)
    {
        out.error = curves.failed;
        for (const Series* computed : curves.computed)
            std::erase(old, computed);
        if (!curves.shift.empty())
            shifts.push_back(file_name(m.file) + " is drawn without the time shift of "
                             + file_name(m.source) + " (" + curves.shift + ")");
    };
    ui::logs::LogBrowserPanel logs;
    logs.set_figure_access([&out] { return out.figures; }, [](const Figure&) { return false; });
    for (const CsvMatch& m : log_matches)
    {
        if (!out.error.empty())
            return;
        if (!logs.open_file(m.file))
        {
            out.error = logs.status();
            return;
        }
        const auto addon = addon_fields(log_fields, logs);
        done(m, ui::logs::replace_log(nullptr, logs, addon.get(), m.source, m.file, false).curves);
    }
    for (const CsvMatch& m : matches)
    {
        if (!out.error.empty())
            return;
        const std::string read = csv_read_options(out.figures, m.source);
        auto              data = std::make_shared<const CsvData>(
            parse_csv(m.file, nullptr, nullptr, csv_options_from_text(read)));
        if (data->error.empty())
            done(m, replace_csv(nullptr, out.figures, m.source, m.file, data));
        else
            out.error = file_name(m.file) + ": " + data->error;
    }
    std::string names;
    for (const Series* curve : old)
        names += (names.empty() ? "" : ", ") + curve_name(*curve);
    if (!names.empty())
        warn(out, "these curves still show the data that they were saved with: " + names);
    for (const std::string& shift : shifts)
        warn(out, shift);
}

// The data tips show what their samples are now.  One without its sample goes: it
// would show a value of the old data.
void refresh_tips(const std::vector<Figure*>& figures, DataInteraction& overlays)
{
    // A slope is that over a few pixels of the plot.
    for (Figure* figure : figures)
        figure->compute_layout();
    for (size_t i = overlays.markers().size(); i-- > 0;)
    {
        const DataMarker& tip    = overlays.markers()[i];
        const Series*     series = tip.series.get();
        double            x      = 0.0;
        double            y      = 0.0;
        if (!tip.is_3d && series && !measure::point_at(*series, tip.point_index, x, y))
            overlays.remove_marker(i);
    }
    overlays.refresh_markers();
}

// "report.pdf" for the only figure, else "report-1.pdf", "report-2.pdf" ...
std::string numbered(const std::string& path, size_t index, size_t count)
{
    if (count == 1)
        return path;
    const fs::path p(path);
    const auto name = p.stem().string() + "-" + std::to_string(index + 1) + p.extension().string();
    return (p.parent_path() / name).string();
}

// Why no file can be written at @p path, as far as that shows before.
std::string target_error(const std::string& path)
{
    std::error_code ec;
    const fs::path  p(path);
    if (fs::is_directory(p, ec))
        return path + " is a folder";
    if (p.has_parent_path() && !fs::is_directory(p.parent_path(), ec))
        return "the folder " + p.parent_path().string() + " does not exist";
    return {};
}

// Makes @p theme that of @p themes; returns why it cannot.
std::string choose_theme(ui::ThemeManager& themes, const std::string& theme)
{
    themes.ensure_initialized();
    themes.load_user_files(user_config_dir());
    std::string all;
    for (const std::string& name : themes.available_themes())
    {
        if (name == theme)
        {
            themes.set_theme(theme);
            return {};
        }
        all += (all.empty() ? "" : ", ") + name;
    }
    return "there is no theme '" + theme + "' (there are " + all + ")";
}

struct Output
{
    std::string path;
    std::string bytes;
};

// Draws @p figure as @p output.path asks for; returns why it cannot.
std::string draw(const LaunchArgs& args, OpenedFile& file, const Figure& figure, Output& output)
{
    OverlaySnapshot overlay = file.overlays.capture_overlay_snapshot(figure);
    overlay.linked_x        = linked_x_plots(file.links, figure);
    const FigureCopy copy(figure, &overlay);

    OffscreenExportJob job;
    job.figure        = &copy;
    job.format        = ui::settings::export_format_from_string(open_file_extension(output.path));
    job.size          = ui::settings::resolve_export_size(args.export_size,
                                                 figure.width(),
                                                 figure.height(),
                                                 full_export_height(figure));
    job.app_theme     = args.export_theme;
    job.app_palette   = file.palette;
    job.export_theme  = args.export_theme;
    job.user_settings = true;
    // A smaller picture than the one that was asked for is not what was asked for.
    const bool  inches = args.export_size.unit == ui::settings::ExportSizeUnit::Inches;
    const float scale =
        inches ? args.export_size.dpi / ui::settings::LAYOUT_PX_PER_INCH : args.export_size.scale;
    const auto edge = static_cast<float>(std::max(job.size.layout_width, job.size.layout_height));
    if (job.format == ExportFormat::Png
        && edge * scale > static_cast<float>(ui::settings::MAX_EXPORT_PIXELS) + 1.0f)
        return "the picture would have more than " + std::to_string(ui::settings::MAX_EXPORT_PIXELS)
               + " pixels per edge: use a smaller --size or --dpi";

    job.out_path = offscreen_temp_path(ui::settings::export_format_extension(job.format));
    std::string error;
    const bool  ok = run_offscreen_export(job, &error);
    if (ok)
    {
        std::ifstream in(fs::path(job.out_path), std::ios::binary);
        output.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    fs::remove(job.out_path, ec);
    if (ok && !output.bytes.empty())
        return {};
    constexpr std::string_view PREFIX = "Export: ";
    if (error.starts_with(PREFIX))
        error.erase(0, PREFIX.size());
    return error.empty() ? "drawing failed" : error;
}

}   // namespace

int export_layout(const LaunchArgs&  args,
                  std::ostream&      out,
                  std::ostream&      err,
                  const LogFieldsFn& log_fields)
{
    const auto fail = [&err](const std::string& why)
    {
        err << "spectra: " << why << "\n";
        return 1;
    };
    // All that can be said before anything is read.
    GivenFiles given;
    for (const std::string& file : args.files)
    {
        std::error_code ec;
        if (file == STDIN_ARGUMENT)
            return fail("--export does not read standard input; write it to a file first");
        if (!fs::exists(file, ec))
            return fail("file not found: " + file);
        const OpenFileKind kind = classify_open_file(file);
        if (kind == OpenFileKind::Csv)
            given.tables.push_back(file);
        else if (kind == OpenFileKind::Log)
            given.logs.push_back(ui::logs::log_source(file));
        else
            return fail(file
                        + ": only tables (CSV and other text, Excel, NumPy, MATLAB) and logs "
                          "(ULog, MCAP) can take the place of the layout's data");
    }
    for (const std::string& path : args.exports)
        if (const std::string why = target_error(path); !why.empty())
            return fail("cannot write " + path + ": " + why);
    OpenedFile file;
    if (const std::string why = choose_theme(file.theme, args.export_theme); !why.empty())
        return fail(why);

    switch (const auto kind = WorkspaceDocument::sniff_file(args.layout))
    {
        case SpectraFileKind::Json:
            open_layout(args.layout, given, log_fields, file);
            break;
        case SpectraFileKind::WorkspaceDocument:
        case SpectraFileKind::Figure:
            open_with_data(args.layout, kind == SpectraFileKind::Figure, file);
            if (file.error.empty() && !args.files.empty())
                replace_data(given, log_fields, file);
            refresh_tips(file.figures, file.overlays);
            break;
        case SpectraFileKind::Missing:
            file.error = "the file cannot be read";
            break;
        case SpectraFileKind::Unknown:
            file.error = "not a Spectra file";
            break;
    }
    std::erase_if(file.figures,
                  [](const Figure* f)
                  { return !f || (f->axes().empty() && f->all_axes().empty()); });
    if (file.error.empty() && file.figures.empty())
        file.error = "the file has no plots";
    if (!file.error.empty())
        return fail(args.layout + ": " + file.error);
    if (!file.warning.empty())
        err << "spectra: warning: " << args.layout << ": " << file.warning << "\n";

    // First all pictures, then the files: what fails leaves the old ones as they are.
    std::vector<Output> outputs;
    for (const std::string& path : args.exports)
        for (size_t i = 0; i < file.figures.size(); ++i)
        {
            Output& o = outputs.emplace_back(Output{numbered(path, i, file.figures.size()), {}});
            const std::string why = draw(args, file, *file.figures[i], o);
            if (!why.empty())
                return fail("cannot write " + o.path + ": " + why);
        }
    for (const Output& o : outputs)
    {
        std::string why;
        if (!WorkspaceDocument::write_file(o.path, o.bytes, &why))
            return fail(why.starts_with("cannot write") ? why
                                                        : "cannot write " + o.path + ": " + why);
        out << o.path << "\n";
    }
    return 0;
}

}   // namespace spectra
