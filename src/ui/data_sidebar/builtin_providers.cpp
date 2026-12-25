// builtin_providers.cpp — Data sidebar adapters for logs, topics and CSV files.

#include "ui/data_sidebar/builtin_providers.hpp"

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <span>

#include "ui/app/launch_files.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/topics/topics_panel.hpp"
#include "ui/data/csv_plot.hpp"
#include "core/data_binding.hpp"

namespace spectra::ui::data_sidebar
{

namespace
{

std::string count_text(size_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

template <typename T>
DragPayload make_payload(const char* type, const T& value)
{
    DragPayload out;
    out.type = type;
    out.data.resize(sizeof(T));
    std::memcpy(out.data.data(), &value, sizeof(T));
    return out;
}

}   // namespace

// ─── UnloadedFiles ───────────────────────────────────────────────────────────

namespace
{
std::string absolute_path(const std::string& path)
{
    std::error_code   ec;
    const std::string abs = std::filesystem::absolute(path, ec).lexically_normal().string();
    return ec ? path : abs;
}

// Not one of the small numbers that loaded files have.
uint64_t unloaded_key(const std::string& path)
{
    return static_cast<uint64_t>(std::hash<std::string>{}(path)) | (uint64_t{1} << 63);
}
}   // namespace

void UnloadedFiles::add(const std::string& path)
{
    const std::string abs = absolute_path(path);
    if (std::find(paths_.begin(), paths_.end(), abs) == paths_.end())
        paths_.push_back(abs);
}

void UnloadedFiles::remove(const std::string& path)
{
    if (!paths_.empty())
        std::erase(paths_, absolute_path(path));
}

bool UnloadedFiles::open(uint64_t key) const
{
    for (const std::string& path : paths_)
        if (unloaded_key(path) == key)
        {
            if (open_)
                open_(std::string(path));   // a copy: opening it may take it off the list
            return true;
        }
    return false;
}

bool UnloadedFiles::close(uint64_t key)
{
    return std::erase_if(paths_, [key](const std::string& p) { return unloaded_key(p) == key; })
           > 0;
}

void UnloadedFiles::list_sources(std::vector<DataSource>& out) const
{
    for (const std::string& path : paths_)
    {
        DataSource src;
        src.name   = std::filesystem::path(path).filename().string();
        src.detail = "not loaded";
        src.key    = unloaded_key(path);
        src.state  = DataSource::State::NotLoaded;
        out.push_back(std::move(src));
    }
}

// ─── LogFileProvider ─────────────────────────────────────────────────────────

void LogFileProvider::list_sources(std::vector<DataSource>& out)
{
    if (!panel_)
        return;
    for (const auto& file : panel_->files())
    {
        if (!file.reader)
            continue;
        unloaded_.remove(file.path);
        const auto& fields = file.reader->fields();
        DataSource  src;
        src.name   = file.name;
        src.key    = file.id;
        src.detail = std::string(file.reader->format_name());
        src.fields.reserve(fields.size());
        for (size_t i = 0; i < fields.size(); ++i)
        {
            const auto& lf = fields[i];
            DataField   f;
            if (lf.path.empty())
            {
                f.name = lf.topic;
            }
            else
            {
                f.group = lf.topic;
                f.name  = lf.path;
            }
            f.detail = std::to_string(lf.sample_count);
            if (!lf.unit.empty())
                f.detail += " " + lf.unit;
            f.key = i;
            src.fields.push_back(std::move(f));
        }
        out.push_back(std::move(src));
    }
    unloaded_.list_sources(out);
}

void LogFileProvider::list_files(std::vector<std::string>& out) const
{
    if (panel_)
        for (const auto& file : panel_->files())
            out.push_back(absolute_path(file.path));
    out.insert(out.end(), unloaded_.paths().begin(), unloaded_.paths().end());
}

bool LogFileProvider::add_unloaded(const std::string& path)
{
    if (!panel_ || !panel_->can_open(path))
        return false;
    unloaded_.add(path);
    return true;
}

bool LogFileProvider::set_source_running(uint64_t source_key, bool run)
{
    return run && unloaded_.open(source_key);
}

PlotResult LogFileProvider::plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t)
{
    if (!panel_)
        return {false, "Log files are not available"};
    LineSeries* s = panel_->plot_field(static_cast<uint32_t>(source_key),
                                       static_cast<size_t>(field_key),
                                       t.axes);
    return {s != nullptr, panel_->status(), s};
}

DragPayload LogFileProvider::drag_payload(uint64_t source_key, uint64_t field_key) const
{
    logs::LogFieldDragPayload p;
    p.file_id     = static_cast<uint32_t>(source_key);
    p.field_index = static_cast<uint32_t>(field_key);
    return make_payload(logs::LOG_FIELD_DRAG_TYPE, p);
}

bool LogFileProvider::close_source(uint64_t source_key)
{
    if (unloaded_.close(source_key))
        return true;
    if (!panel_ || !panel_->find_file(static_cast<uint32_t>(source_key)))
        return false;
    panel_->close_file(static_cast<uint32_t>(source_key));
    return true;
}

void LogFileProvider::open()
{
    if (open_dialog_)
        open_dialog_();
}

void LogFileProvider::open_details()
{
    if (panel_)
        panel_->set_visible(true);
}

std::string LogFileProvider::empty_hint() const
{
    return "Open a ULog or MCAP file, or drop one onto the window.";
}

// ─── TopicProvider ───────────────────────────────────────────────────────────

uint64_t TopicProvider::key_for(const std::string& name)
{
    // Never PUBLISHED_SOURCE_KEY.
    const uint64_t h = static_cast<uint64_t>(std::hash<std::string>{}(name));
    return h == PUBLISHED_SOURCE_KEY ? 1 : h;
}

void TopicProvider::list_sources(std::vector<DataSource>& out)
{
    if (!panel_)
        return;
    // Keep the list current even while the Topics panel itself is closed.
    panel_->request_list();

    std::vector<ipc::TopicInfoEntry> topics = panel_->topics();
    std::sort(topics.begin(),
              topics.end(),
              [](const ipc::TopicInfoEntry& a, const ipc::TopicInfoEntry& b)
              { return a.name < b.name; });
    for (const auto& t : topics)
        topics_by_key_[key_for(t.name)] = t;

    auto make_field = [](const ipc::TopicInfoEntry& t, const std::string& shown)
    {
        DataField f;
        f.name = shown;
        char rate[32];
        std::snprintf(rate, sizeof(rate), "%.0f Hz", t.estimated_hz);
        f.detail = std::string(t.kind == ipc::TopicKind::Scalar3D ? "3D " : "") + rate;
        if (!t.publisher_online)
            f.detail += " (offline)";
        f.key = key_for(t.name);
        return f;
    };

    // Plugin data sources: their points are published as "<source>/<label>".
    std::vector<char> owned(topics.size(), 0);
    for (const auto& row : panel_->data_sources())
    {
        DataSource src;
        src.name                 = row.name;
        src.key                  = key_for("source:" + row.name);
        src.state                = row.faulted
                                       ? DataSource::State::Faulted
                                       : (row.running ? DataSource::State::Running : DataSource::State::Stopped);
        src.detail               = row.faulted ? "faulted" : (row.running ? "running" : "stopped");
        source_names_[src.key]   = row.name;
        const std::string prefix = row.name + "/";
        for (size_t i = 0; i < topics.size(); ++i)
        {
            if (topics[i].name.rfind(prefix, 0) == 0)
            {
                owned[i] = 1;
                src.fields.push_back(make_field(topics[i], topics[i].name.substr(prefix.size())));
            }
        }
        out.push_back(std::move(src));
    }

    // Everything else, grouped by parent path ("imu/accel_x" -> imu / accel_x).
    DataSource pub;
    pub.name  = "Topics";
    pub.key   = PUBLISHED_SOURCE_KEY;
    pub.state = DataSource::State::Static;
    for (size_t i = 0; i < topics.size(); ++i)
    {
        if (owned[i])
            continue;
        const std::string& name  = topics[i].name;
        const size_t       slash = name.find_last_of('/');
        std::string        group;
        std::string        leaf = name;
        if (slash != std::string::npos && slash > 0 && slash + 1 < name.size())
        {
            group = name.substr(0, slash);
            leaf  = name.substr(slash + 1);
        }
        DataField f = make_field(topics[i], leaf);
        f.group     = std::move(group);
        pub.fields.push_back(std::move(f));
    }
    // Sorting by name keeps groups contiguous except where a parent path is a
    // prefix of a sibling; stable-sort by group to be sure.
    std::stable_sort(pub.fields.begin(),
                     pub.fields.end(),
                     [](const DataField& a, const DataField& b) { return a.group < b.group; });
    pub.detail = count_text(pub.fields.size(), "topic", "topics");
    if (!pub.fields.empty())
        out.push_back(std::move(pub));
}

PlotResult TopicProvider::plot_field(uint64_t /*source_key*/,
                                     uint64_t          field_key,
                                     const PlotTarget& t)
{
    if (!panel_)
        return {false, "Topics are not available"};
    const auto it = topics_by_key_.find(field_key);
    if (it == topics_by_key_.end())
        return {false, "That topic is no longer published"};
    const std::string& name = it->second.name;
    if (!panel_->submit_subscribe(name, t.figure_id, t.axes_index))
        return {false, "Topics are not connected in this window"};
    return {true, "Subscribed to " + name};
}

DragPayload TopicProvider::drag_payload(uint64_t /*source_key*/, uint64_t field_key) const
{
    const auto it = topics_by_key_.find(field_key);
    if (it == topics_by_key_.end())
        return {};
    return make_payload(topics::TOPIC_DRAG_TYPE, topics::TopicsPanel::make_payload(it->second));
}

bool TopicProvider::set_source_running(uint64_t source_key, bool run)
{
    const auto it = source_names_.find(source_key);
    if (!panel_ || it == source_names_.end())
        return false;
    return panel_->submit_data_source_toggle(it->second, run);
}

void TopicProvider::open_details()
{
    if (panel_)
        panel_->set_visible(true);
}

std::string TopicProvider::empty_hint() const
{
    if (panel_ && !panel_->has_subscribe_callback())
        return "Topics are not connected in this window.";
    return "No topics published yet. Start a UDP bridge, a plugin source or a Python publisher.";
}

// ─── CsvProvider ─────────────────────────────────────────────────────────────

int CsvProvider::x_column(const CsvData& data)
{
    // The first column, unless it is the only one or holds text: then rows
    // are plotted against their index.
    return data.num_cols >= 2 && data.plottable(0) ? 0 : -1;
}

uint64_t CsvProvider::add_file(const std::string& path, std::shared_ptr<const CsvData> data)
{
    if (!data || !data->error.empty() || data->num_cols == 0)
        return 0;
    files_.erase(
        std::remove_if(files_.begin(), files_.end(), [&](const File& f) { return f.path == path; }),
        files_.end());
    File f;
    f.id    = next_id_++;
    f.path  = path;
    f.name  = std::filesystem::path(path).filename().string();
    f.x_col = x_column(*data);
    f.data  = std::move(data);
    files_.push_back(std::move(f));
    return files_.back().id;
}

void CsvProvider::replace_data(const std::string& path, std::shared_ptr<const CsvData> data)
{
    for (auto& f : files_)
        if (f.path == path && data)
            f.data = data;
}

uint64_t CsvProvider::file_id(const std::string& path) const
{
    for (const auto& f : files_)
        if (f.path == path)
            return f.id;
    return 0;
}

int CsvProvider::file_x_column(uint64_t file) const
{
    for (const auto& f : files_)
        if (f.id == file)
            return f.x_col;
    return -1;
}

bool CsvProvider::set_x_column(uint64_t file, int column)
{
    const auto it =
        std::find_if(files_.begin(), files_.end(), [&](const File& f) { return f.id == file; });
    if (it == files_.end())
        return false;
    if (column < 0)
        column = -1;
    else if (!it->data->plottable(static_cast<size_t>(column)))
        return false;
    it->x_col = column;
    return true;
}

uint64_t CsvProvider::add_file(const std::string& path, CsvData data)
{
    return add_file(path, std::make_shared<const CsvData>(std::move(data)));
}

uint64_t CsvProvider::open_file(const std::string& path)
{
    return add_file(path, parse_csv(path));
}

void CsvProvider::list_files(std::vector<std::string>& out) const
{
    for (const File& file : files_)
        out.push_back(absolute_path(file.path));
    out.insert(out.end(), unloaded_.paths().begin(), unloaded_.paths().end());
}

bool CsvProvider::add_unloaded(const std::string& path)
{
    if (classify_open_file(path) != OpenFileKind::Csv)
        return false;
    unloaded_.add(path);
    return true;
}

bool CsvProvider::set_source_running(uint64_t source_key, bool run)
{
    return run && unloaded_.open(source_key);
}

void CsvProvider::list_sources(std::vector<DataSource>& out)
{
    for (const auto& file : files_)
    {
        unloaded_.remove(file.path);
        const CsvData& d = *file.data;
        DataSource     src;
        src.name     = file.name;
        src.key      = file.id;
        src.detail   = count_text(d.num_rows, "row", "rows");
        const int xc = file.x_col;
        for (size_t c = 0; c < d.num_cols; ++c)
        {
            DataField f;
            f.name = d.header(c);
            if (!d.plottable(c))
            {
                f.detail   = "text";
                f.disabled = true;
            }
            else if (static_cast<int>(c) == xc)
            {
                f.detail = d.is_datetime(c) ? "x, date/time" : "x";
            }
            // A guess the user has to know about (03/04/2024).
            if (d.ambiguous_date(c))
            {
                f.detail += f.detail.empty() ? "" : ", ";
                f.detail +=
                    d.date_order(c) == CsvDateOrder::DayFirst ? "day first?" : "month first?";
            }
            f.key = c;
            src.fields.push_back(std::move(f));
        }
        out.push_back(std::move(src));
    }
    unloaded_.list_sources(out);
}

PlotResult CsvProvider::plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t)
{
    const auto it = std::find_if(files_.begin(),
                                 files_.end(),
                                 [&](const File& f) { return f.id == source_key; });
    if (it == files_.end())
        return {false, "That CSV file is no longer loaded"};
    const CsvData& d = *it->data;
    if (!t.axes)
        return {false, "No plot to add the column to"};

    // Same helper as the Column Picker: offsets, datetime axis, labels.
    std::string error;
    LineSeries* line =
        plot_csv_column(*t.axes, d, it->name, it->x_col, static_cast<size_t>(field_key), &error);
    if (!line)
        return {false, error};
    return {true,
            "Plotted " + d.header(static_cast<size_t>(field_key)) + " ("
                + count_text(line->point_count(), "row", "rows") + ")",
            line};
}

std::string CsvProvider::field_binding(uint64_t source_key, uint64_t field_key) const
{
    for (const auto& f : files_)
    {
        if (f.id == source_key)
            return csv_column_binding(*f.data, f.name, f.x_col, static_cast<size_t>(field_key));
    }
    return {};
}

bool CsvProvider::close_source(uint64_t source_key)
{
    if (unloaded_.close(source_key))
        return true;
    const auto it = std::find_if(files_.begin(),
                                 files_.end(),
                                 [&](const File& f) { return f.id == source_key; });
    if (it == files_.end())
        return false;
    // Only the most recent closes can be undone: keep a few.
    static constexpr size_t KEEP_CLOSED = 8;
    if (closed_.size() >= KEEP_CLOSED)
        closed_.erase(closed_.begin());
    closed_.push_back(std::move(*it));
    files_.erase(it);
    return true;
}

bool CsvProvider::reopen_source(uint64_t source_key)
{
    const auto it = std::find_if(closed_.begin(),
                                 closed_.end(),
                                 [&](const File& f) { return f.id == source_key; });
    if (it == closed_.end())
        return false;
    const bool open_again = std::any_of(files_.begin(),
                                        files_.end(),
                                        [&](const File& f) { return f.path == it->path; });
    if (!open_again)
        files_.push_back(std::move(*it));
    closed_.erase(it);
    return !open_again;
}

void CsvProvider::open()
{
    if (open_dialog_)
        open_dialog_();
}

std::string CsvProvider::empty_hint() const
{
    return "Load a CSV file, or drop one onto the window.";
}

// ─── Installation ────────────────────────────────────────────────────────────

CsvProvider* install_builtin_providers(DataSidebarModel& model, const BuiltinProviderHooks& hooks)
{
    if (hooks.log_panel)
        model.add_provider(std::make_unique<LogFileProvider>(hooks.log_panel,
                                                             hooks.open_log_dialog,
                                                             hooks.open_file));
    auto* csv = static_cast<CsvProvider*>(
        model.add_provider(std::make_unique<CsvProvider>(hooks.open_csv_dialog, hooks.open_file)));
    if (hooks.topics_panel)
        model.add_provider(std::make_unique<TopicProvider>(hooks.topics_panel));
    return csv;
}

PlotTarget active_figure_target(FigureManager& figures, UndoManager* undo)
{
    PlotTarget t;
    FigureId   id  = figures.active_index();
    Figure*    fig = figures.registry().get(id);
    if (!fig)
    {
        id  = figures.create_figure(FigureConfig{});
        fig = figures.registry().get(id);
        if (!fig)
            return t;
    }
    Axes* ax        = (!fig->axes().empty() && fig->axes().front()) ? fig->axes().front().get()
                                                                    : &first_plot_or_new(undo, *fig);
    t.axes          = ax;
    t.figure_id     = id;
    const auto& all = fig->all_axes();
    for (size_t i = 0; i < all.size(); ++i)
    {
        if (all[i].get() == ax)
            t.axes_index = static_cast<uint32_t>(i);
    }
    return t;
}

}   // namespace spectra::ui::data_sidebar
