#include "layout.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <system_error>

#include "core/config_paths.hpp"
#include "core/data_binding.hpp"
#include "core/figure_lookup.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/overlay/offview_hint.hpp"

namespace spectra
{

size_t LayoutOpenResult::count(BindingStatus status) const
{
    return static_cast<size_t>(std::count_if(slots.begin(),
                                             slots.end(),
                                             [status](const LayoutBindingSlot& s)
                                             { return s.result.status == status; }));
}

std::string unresolved_label(const std::string& label, const std::string& uri)
{
    const std::string what = uri.empty() ? std::string("no data source") : uri;
    return label.empty() ? "[unresolved: " + what + "]" : label + " [unresolved: " + what + "]";
}

Series* find_series(const FigureRegistry&          registry,
                    FigureId                       figure_id,
                    const SeriesRef<const Series>& series)
{
    const Figure* fig = registry.get(figure_id);
    return fig ? find_series(*fig, series.id()) : nullptr;
}

namespace
{

// The binding @p uri to a field of a log, or a column, of the file @p file.
std::string with_file(const std::string& uri, const std::string& file)
{
    auto binding = parse_data_binding(uri);
    if (!binding || binding->scheme == BindingScheme::Topic)
        return uri;
    (binding->scheme == BindingScheme::Csv ? binding->source : binding->file) =
        std::filesystem::path(file).generic_string();
    return format_data_binding(*binding);
}

// The csv:// binding @p uri with @p file as its source.
std::string with_csv_file(const std::string& uri, const std::string& file)
{
    const auto binding = parse_data_binding(uri);
    return binding && binding->scheme == BindingScheme::Csv ? with_file(uri, file) : uri;
}

}   // namespace

std::string series_binding(const LayoutBindingSlot& slot)
{
    return slot.result.file.empty() ? slot.uri : with_file(slot.uri, slot.result.file);
}

namespace
{

// @p file: read a csv:// binding from it ("" = from the file that it names).
void resolve_slot(LayoutBindingSlot&     slot,
                  Series&                series,
                  const FigureRegistry&  registry,
                  const BindingResolver& resolver,
                  const std::string&     file = {})
{
    if (slot.uri.empty())
    {
        slot.result = {BindingStatus::Unresolved, "no data binding saved for this series"};
    }
    else
    {
        const Figure* fig  = registry.get(slot.figure_id);
        const bool    in   = fig && slot.axes_index < fig->axes().size();
        const Axes*   axes = in ? fig->axes()[slot.axes_index].get() : nullptr;
        slot.result = resolver.resolve(file.empty() ? slot.uri : with_csv_file(slot.uri, file),
                                       series,
                                       slot.figure_id,
                                       slot.axes_index,
                                       slot.steps,
                                       axes);
    }
    // The series names the very file, like one plotted from it.
    series.set_data_binding(series_binding(slot));
    if (series.time_shift() != 0.0 && !slot.log.empty() && !slot.result.file.empty()
        && csv_file_name(slot.result.file) != slot.log)
    {
        series.time_shift(0.0);
        slot.result.message += ", without the time shift of " + slot.log;
    }
    series.label(slot.result.status == BindingStatus::Unresolved
                     ? unresolved_label(slot.label, slot.uri)
                     : slot.label);
}

// The axes of @p slot when it shows curves that can be out of its view.
Axes* axes_with_data(const LayoutBindingSlot& slot, const FigureRegistry& registry)
{
    const Figure* fig = registry.get(slot.figure_id);
    if (!fig || slot.axes_index >= fig->axes().size())
        return nullptr;
    Axes* ax = fig->axes()[slot.axes_index].get();
    return ax && offview::find(*ax).any_series ? ax : nullptr;
}

}   // namespace

void note_view(LayoutBindingSlot& slot, const FigureRegistry& registry)
{
    if (const Axes* ax = axes_with_data(slot, registry))
        slot.fit_view = !view_differs_from_fit(*ax);
}

void show_data(const LayoutBindingSlot& slot, const FigureRegistry& registry)
{
    if (Axes* ax = axes_with_data(slot, registry))
        show_data(*ax, slot.fit_view);
}

LayoutOpenResult instantiate_layout(const WorkspaceData&   data,
                                    FigureRegistry&        registry,
                                    const BindingResolver& resolver)
{
    LayoutOpenResult     out;
    std::vector<Figure*> figs;
    for (const auto& fs : data.figures)
    {
        // A plain workspace has no bindings: its figures open without series.
        auto fig =
            data.layout_only ? Workspace::build_layout_figure(fs) : Workspace::build_figure(fs);
        FigureId id = registry.register_figure(std::move(fig));
        out.figure_ids.push_back(id);
        figs.push_back(registry.get(id));
    }
    Workspace::apply(data, figs);

    for (size_t fi = 0; fi < figs.size(); ++fi)
    {
        Figure* fig = figs[fi];
        if (!fig)
            continue;
        const size_t first_slot = out.slots.size();
        for (size_t ai = 0; ai < fig->axes().size(); ++ai)
        {
            Axes* ax = fig->axes()[ai].get();
            if (!ax)
                continue;
            const auto&                      saved = data.figures[fi].axes;
            std::vector<LayoutTransformStep> steps;
            for (const auto& t : data.transforms)
            {
                if (t.figure_index == fi && t.axes_index == ai)
                    steps.insert(steps.end(), t.steps.begin(), t.steps.end());
            }
            for (auto& s : ax->series_mut())
            {
                if (!s)
                    continue;
                LayoutBindingSlot slot;
                slot.figure_id  = out.figure_ids[fi];
                slot.axes_index = static_cast<uint32_t>(ai);
                slot.series     = s.get();
                slot.uri        = s->data_binding();
                slot.label      = s->label();
                slot.steps      = steps;
                slot.fit_view   = ai < saved.size() && saved[ai].auto_fit;
                if (const auto b = parse_data_binding(slot.uri);
                    b && (b->scheme == BindingScheme::Ulog || b->scheme == BindingScheme::Log))
                    slot.log = csv_file_name(!b->file.empty()             ? b->file
                                             : data.data_logs.size() == 1 ? data.data_logs.front()
                                                                          : "");
                resolve_slot(slot, *s, registry, resolver);
                out.slots.push_back(std::move(slot));
            }
        }
        for (size_t i = first_slot; i < out.slots.size(); ++i)
            show_data(out.slots[i], registry);
    }
    return out;
}

bool rebind_slot(LayoutBindingSlot&     slot,
                 const std::string&     uri,
                 FigureRegistry&        registry,
                 const BindingResolver& resolver)
{
    Series* series = find_series(registry, slot.figure_id, slot.series);
    if (!series)
        return false;
    slot.uri = uri;
    resolve_slot(slot, *series, registry, resolver);
    return true;
}

void clear_slot(const LayoutBindingSlot& slot, const FigureRegistry& registry)
{
    Series*    series = find_series(registry, slot.figure_id, slot.series);
    const auto clear  = [](auto* s) { s->set_x({}).set_y({}); };
    if (auto* line = dynamic_cast<LineSeries*>(series))
        clear(line);
    else if (auto* scatter = dynamic_cast<ScatterSeries*>(series))
        clear(scatter);
    else if (auto* states = dynamic_cast<StateSeries*>(series))
        states->set_data({}, std::span<const double>{}, {});
}

bool refill_slot(LayoutBindingSlot& slot, FigureRegistry& registry, const BindingResolver& resolver)
{
    Series* series = find_series(registry, slot.figure_id, slot.series);
    if (!series)
        return false;
    resolve_slot(slot, *series, registry, resolver, std::string(slot.result.file));
    return true;
}

void keep_csv_files(WorkspaceData&                            data,
                    const std::string&                        layout_path,
                    const std::map<std::string, std::string>& files)
{
    namespace fs = std::filesystem;
    std::error_code        ec;
    FileCsvBindingProvider csv;
    for (const std::string& dir : Workspace::layout_search_dirs(data, layout_path, {}))
        csv.add_search_dir(dir);

    const auto for_each_file = [&](const auto& fn)
    {
        for (auto& fig : data.figures)
            for (auto& ss : fig.series)
            {
                auto binding = parse_data_binding(ss.binding);
                if (!binding || binding->scheme != BindingScheme::Csv)
                    continue;
                if (const auto file = files.find(binding->source); file != files.end())
                    fn(ss, *binding, fs::absolute(file->second, ec).lexically_normal());
            }
    };
    // Two runs with an imu.csv each: the name alone stands for neither.
    std::map<std::string, fs::path> by_name;
    std::set<std::string>           shared;
    for_each_file(
        [&](const auto&, const DataBinding&, const fs::path& path)
        {
            const std::string name = path.filename().string();
            if (const auto it = by_name.emplace(name, path).first; it->second != path)
                shared.insert(name);
        });
    std::vector<std::string> followed;
    for_each_file(
        [&](auto& ss, DataBinding& binding, const fs::path& path)
        {
            const std::string name  = path.filename().string();
            const std::string found = csv.locate(name);
            const bool is_followed  = std::ranges::count(data.followed_files, binding.source) > 0;
            binding.source          = name;
            if (shared.contains(name) || (!found.empty() && !fs::equivalent(found, path, ec)))
            {
                const fs::path base =
                    fs::absolute(fs::path(layout_path), ec).parent_path().lexically_normal();
                const fs::path rel = path.lexically_relative(base);   // empty: on another drive
                binding.source     = (rel.empty() ? path : rel).generic_string();
            }
            ss.binding = format_data_binding(binding);
            if (is_followed && std::ranges::count(followed, binding.source) == 0)
                followed.push_back(binding.source);
        });
    data.followed_files = std::move(followed);
}

namespace
{

// Runs fn(series, binding) for each series that is bound to a log it names.
template <typename Fn>
void for_each_named_log(WorkspaceData& data, Fn&& fn)
{
    for (auto& fig : data.figures)
        for (auto& ss : fig.series)
            if (auto binding = parse_data_binding(ss.binding);
                binding && binding->scheme != BindingScheme::Csv && !binding->file.empty())
                fn(ss, *binding);
}

}   // namespace

void keep_log_files(WorkspaceData& data, const std::string& layout_path)
{
    std::set<std::string> files;
    for_each_named_log(data, [&](auto&, const DataBinding& b) { files.insert(b.file); });
    for_each_named_log(data,
                       [&](auto& ss, DataBinding& b)
                       {
                           WorkspaceData one;
                           if (files.size() > 1)
                               Workspace::set_layout_logs(one, {b.file}, layout_path);
                           b.file     = files.size() > 1 ? one.data_logs.front() : "";
                           ss.binding = format_data_binding(b);
                       });
}

void find_log_files(WorkspaceData& data, const std::string& layout_path)
{
    for_each_named_log(data,
                       [&](auto& ss, const DataBinding& b)
                       {
                           WorkspaceData one;
                           one.data_logs = {b.file};
                           ss.binding    = with_file(ss.binding,
                                                  Workspace::layout_logs(one, layout_path).front());
                       });
}

std::string remap_dock_figures(const std::string&                                      dock_state,
                               const std::function<std::optional<FigureId>(FigureId)>& map)
{
    std::string out;
    out.reserve(dock_state.size());
    size_t pos     = 0;
    bool   in_list = false;   // after a number of "figures":[1,2]
    while (pos < dock_state.size())
    {
        size_t next = std::string::npos;
        size_t klen = 0;
        in_list     = in_list && dock_state[pos] == ',';
        if (in_list)
        {
            next = pos;
            klen = 1;
        }
        for (const char* key : {"\"figure\":", "\"figures\":[", "\"active\":"})
        {
            const size_t p = dock_state.find(key, pos);
            if (p < next)
            {
                next = p;
                klen = std::char_traits<char>::length(key);
            }
        }
        if (next == std::string::npos)
        {
            out.append(dock_state, pos, std::string::npos);
            break;
        }
        const size_t num_start = next + klen;
        in_list                = in_list || dock_state[num_start - 1] == '[';
        size_t num_end         = num_start;
        while (num_end < dock_state.size()
               && std::isdigit(static_cast<unsigned char>(dock_state[num_end])))
            ++num_end;
        out.append(dock_state, pos, num_start - pos);
        if (num_end > num_start)
        {
            const std::string digits = dock_state.substr(num_start, num_end - num_start);
            FigureId          id     = 0;
            const auto [ptr, ec] =
                std::from_chars(digits.data(), digits.data() + digits.size(), id);
            const auto mapped = (ec == std::errc{} && ptr == digits.data() + digits.size())
                                    ? map(id)
                                    : std::nullopt;
            out += mapped ? std::to_string(*mapped) : digits;
        }
        pos = num_end;
    }
    return out;
}

// ─── RecentLayouts ──────────────────────────────────────────────────────────

RecentLayouts::RecentLayouts(std::string path, size_t max_entries)
    : path_(std::move(path)), max_entries_(std::max<size_t>(1, max_entries))
{
}

std::string RecentLayouts::default_path()
{
    const std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        return {};
    return (dir / "recent_layouts.txt").string();
}

bool RecentLayouts::load()
{
    entries_.clear();
    if (path_.empty())
        return false;
    std::ifstream f(path_);
    if (!f.is_open())
        return false;
    std::string line;
    while (std::getline(f, line) && entries_.size() < max_entries_)
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (!line.empty() && std::find(entries_.begin(), entries_.end(), line) == entries_.end())
            entries_.push_back(line);
    }
    return true;
}

bool RecentLayouts::save() const
{
    if (path_.empty())
        return true;
    const std::filesystem::path p(path_);
    std::error_code             ec;
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path(), ec);
    const std::filesystem::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f.is_open())
            return false;
        for (const auto& e : entries_)
            f << e << '\n';
        if (!f.good())
            return false;
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec)
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

namespace
{
// Absolute, lexically normal form, so "./x.json" and "x.json" are one entry
// (and on Windows "/x" matches the stored "D:\\x").
std::string normalize_recent_path(const std::string& file)
{
    std::error_code ec;
    auto            abs = std::filesystem::absolute(file, ec);
    return ec ? file : abs.lexically_normal().string();
}
}   // namespace

void RecentLayouts::reload()
{
    std::error_code ec;
    if (!path_.empty() && std::filesystem::exists(path_, ec))
        load();
}

void RecentLayouts::push(const std::string& file)
{
    if (file.empty())
        return;
    reload();
    const std::string norm = normalize_recent_path(file);
    entries_.erase(std::remove(entries_.begin(), entries_.end(), norm), entries_.end());
    entries_.insert(entries_.begin(), norm);
    if (entries_.size() > max_entries_)
        entries_.resize(max_entries_);
    save();
}

void RecentLayouts::remove(const std::string& file)
{
    reload();
    const std::string norm = normalize_recent_path(file);
    entries_.erase(std::remove_if(entries_.begin(),
                                  entries_.end(),
                                  [&](const std::string& e) { return e == file || e == norm; }),
                   entries_.end());
    save();
}

void RecentLayouts::clear()
{
    entries_.clear();
    save();
}

}   // namespace spectra
