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
#include "ui/logs/log_plots.hpp"
#include "ui/topics/topics_panel.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"
#include "ui/data/xy_plot.hpp"
#include "core/data_binding.hpp"

namespace spectra::ui::data_sidebar
{

namespace
{

std::string count_text(size_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

std::string byte_text(std::uintmax_t bytes)
{
    const char* unit  = "bytes";
    double      value = static_cast<double>(bytes);
    for (const char* larger : {"kB", "MB", "GB"})
    {
        if (value < 1000.0)
            break;
        value /= 1000.0;
        unit = larger;
    }
    char text[32];
    std::snprintf(text, sizeof(text), bytes < 1000 ? "%.0f %s" : "%.1f %s", value, unit);
    return text;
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

std::string UnloadedFiles::path_of(uint64_t key) const
{
    const auto it =
        std::ranges::find_if(paths_, [key](const auto& p) { return unloaded_key(p) == key; });
    return it == paths_.end() ? std::string() : *it;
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
        const auto& fields   = file.reader->fields();
        const auto& left_out = file.reader->left_out();
        DataSource  src;
        src.name    = file.name;
        src.key     = file.id;
        src.detail  = std::string(file.reader->format_name());
        src.tooltip = file.path + "\n" + count_text(fields.size(), "field", "fields");
        for (const std::string& warning : file.reader->warnings())
            src.warning += (src.warning.empty() ? "" : "\n") + warning;
        src.fields.reserve(fields.size() + left_out.size());

        // Fields the reader leaves out follow those of their topic, greyed out.
        size_t     next         = 0;
        const auto add_left_out = [&](const std::string* before)
        {
            for (; next < left_out.size() && (!before || left_out[next].topic < *before); ++next)
            {
                DataField f;
                f.group    = left_out[next].topic;
                f.name     = left_out[next].path;
                f.detail   = NOT_LISTED;
                f.key      = fields.size() + next;
                f.disabled = true;
                f.reason   = left_out[next].reason;
                src.fields.push_back(std::move(f));
            }
        };
        for (size_t i = 0; i < fields.size(); ++i)
        {
            const auto& lf = fields[i];
            add_left_out(&lf.topic);
            DataField f;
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
            f.unit  = lf.unit;
            f.words = lf.text;
            f.key   = i;
            src.fields.push_back(std::move(f));
        }
        add_left_out(nullptr);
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

std::string LogFileProvider::source_path(uint64_t source_key) const
{
    const auto* file = panel_ ? panel_->find_file(static_cast<uint32_t>(source_key)) : nullptr;
    return file ? file->path : std::string();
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
    const auto* file = panel_->find_file(static_cast<uint32_t>(source_key));
    if (file && file->reader && field_key >= file->reader->fields().size())
    {
        const size_t i = static_cast<size_t>(field_key) - file->reader->fields().size();
        if (const auto& left_out = file->reader->left_out(); i < left_out.size())
            return {false, left_out[i].path + " is " + left_out[i].reason};
    }
    if (t.solid && panel_->takes_z(*t.solid))
    {
        const bool ok = panel_->plot_z(static_cast<uint32_t>(source_key),
                                       static_cast<size_t>(field_key),
                                       *t.solid);
        return {ok, panel_->status()};
    }
    Series* s = panel_->plot_signal(static_cast<uint32_t>(source_key),
                                    static_cast<size_t>(field_key),
                                    t.axes);
    // A z adds no curve.
    return {!panel_->status_is_error(), panel_->status(), s};
}

bool LogFileProvider::can_plot_xy(uint64_t source_key, uint64_t x_field, uint64_t y_field) const
{
    const auto* file = panel_ ? panel_->find_file(static_cast<uint32_t>(source_key)) : nullptr;
    if (!file || !file->reader)
        return false;
    const auto& fields = file->reader->fields();
    return x_field < fields.size() && y_field < fields.size() && !fields[x_field].text
           && !fields[y_field].text;
}

bool LogFileProvider::fits_xy(const Axes& axes) const
{
    return has_only_xy(axes);
}

PlotResult LogFileProvider::plot_xy(uint64_t          source_key,
                                    uint64_t          x_field,
                                    uint64_t          y_field,
                                    const PlotTarget& t)
{
    if (!panel_)
        return {false, "Log files are not available"};
    LineSeries* line = nullptr;
    panel_->edit(nullptr,
                 t.axes,
                 "Plot x and y",
                 [&]
                 {
                     line = panel_->plot_xy(static_cast<uint32_t>(source_key),
                                            static_cast<size_t>(x_field),
                                            static_cast<size_t>(y_field),
                                            t.axes);
                 });
    return {line != nullptr, panel_->status(), line};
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

bool LogFileProvider::reopen_source(uint64_t source_key)
{
    return panel_ && panel_->reopen_file(static_cast<uint32_t>(source_key));
}

void LogFileProvider::replace_source(uint64_t source_key)
{
    if (const std::string path = source_path(source_key); replace_file_ && !path.empty())
        replace_file_(path);
}

bool LogFileProvider::can_add_to_plots(uint64_t source_key) const
{
    const Figure* figure = shown_figure_ && panel_ ? shown_figure_() : nullptr;
    return figure
           && !logs::fields_to_add(*panel_,
                                   ulog_ ? ulog_() : nullptr,
                                   *figure,
                                   static_cast<uint32_t>(source_key))
                   .empty();
}

std::string LogFileProvider::add_to_plots(uint64_t source_key)
{
    Figure*           figure = shown_figure_ && panel_ ? shown_figure_() : nullptr;
    const std::string name(csv_file_name(source_path(source_key)));
    if (!figure || name.empty())
        return {};
    const size_t added = logs::add_log_to_plots(*panel_,
                                                ulog_ ? ulog_() : nullptr,
                                                *figure,
                                                static_cast<uint32_t>(source_key));
    return added == 0 ? "No plot shows a field that " + name + " has too"
                      : "Added " + count_text(added, "curve", "curves") + " of " + name;
}

std::vector<std::pair<uint64_t, uint64_t>> LogFileProvider::same_fields(uint64_t source_key,
                                                                        uint64_t field_key) const
{
    std::vector<std::pair<uint64_t, uint64_t>> out;
    if (panel_)
        for (const auto& f : logs::field_of_all(*panel_,
                                                static_cast<uint32_t>(source_key),
                                                static_cast<size_t>(field_key)))
            out.emplace_back(f.file_id, f.field);
    return out;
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

bool TopicProvider::plots_at_once() const
{
    return panel_ && panel_->subscribes_at_once();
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

// Bindings write paths with '/' on every system.
static bool same_file(const std::string& a, const std::string& b)
{
    return a == b
           || std::filesystem::path(a).generic_string()
                  == std::filesystem::path(b).generic_string();
}

// `data` of the file of `old`, with the x that was computed for it.  `order`: of its dates.
static std::shared_ptr<const CsvData> with_computed_x(const CsvData&                 old,
                                                      std::shared_ptr<const CsvData> data,
                                                      CsvDateOrder order = CsvDateOrder::None)
{
    if (old.x_formula.empty() || !data->x_formula.empty())
        return data;
    std::string error;
    CsvData     with = csv_with_x_formula(csv_with_formula_dates(*data, old.x_formula, order),
                                      old.x_formula,
                                      old.headers.back(),
                                      &error,
                                      CsvNewWord::MayCome);
    return error.empty() ? std::make_shared<const CsvData>(std::move(with)) : data;
}

std::vector<CsvProvider::File>::iterator CsvProvider::find_table(const std::string& path,
                                                                 const CsvData&     data)
{
    // Without a name when the file has only one table: it may have had, or have now, more.
    const std::string& table = data.options.table;
    return std::ranges::find_if(
        files_,
        [&](const File& f)
        {
            const std::string& of_file = f.data->options.table;
            return f.path == path && (of_file == table || of_file.empty() || table.empty());
        });
}

uint64_t CsvProvider::add_file(const std::string& path, std::shared_ptr<const CsvData> data)
{
    if (!data || !data->error.empty() || data->num_cols == 0)
        return 0;
    const auto old = find_table(path, *data);
    if (old != files_.end())
    {
        // Read again: the user may have chosen how its dates are read.
        const CsvData& had = *old->data;
        data = with_computed_x(had, std::move(data), had.date_order(had.num_cols - 1));
    }
    File f;
    f.path     = path;
    f.name     = std::filesystem::path(path).filename().string();
    f.x_col    = x_column(*data);
    f.outdated = curves_outdated(path);
    if (old != files_.end() && old->data->headers == data->headers)
    {
        // The same file again: its rows, and what is plotted from them, stay.
        f.id = old->id;
        if (old->x_col < 0 || data->plottable(static_cast<size_t>(old->x_col)))
            f.x_col = old->x_col;
    }
    else
    {
        f.id = next_id_++;
    }
    f.data = std::move(data);
    std::error_code ec;
    if (const auto bytes = std::filesystem::file_size(path, ec); !ec)
    {
        f.size_text = byte_text(bytes);
        f.bytes     = bytes;
    }
    if (const auto written = std::filesystem::last_write_time(path, ec); !ec)
        f.written = written;
    const uint64_t id = f.id;
    if (old != files_.end())
        *old = std::move(f);
    else
        files_.push_back(std::move(f));
    return id;
}

bool CsvProvider::changed_on_disk(const File& file)
{
    std::error_code ec;
    const auto      written = std::filesystem::last_write_time(file.path, ec);
    if (ec)
        return false;
    const auto bytes = std::filesystem::file_size(file.path, ec);
    return !ec && (written != file.written || bytes != file.bytes);
}

bool CsvProvider::curves_outdated(const std::string& path) const
{
    return std::ranges::any_of(files_,
                               [&](const File& f)
                               { return f.path == path && (f.outdated || changed_on_disk(f)); });
}

void CsvProvider::curves_reloaded(const std::string& path)
{
    for (auto& f : files_)
        if (f.path == path)
            f.outdated = false;
}

void CsvProvider::replace_data(const std::string& path, std::shared_ptr<const CsvData> data)
{
    if (!data)
        return;
    if (const auto it = find_table(path, *data); it != files_.end())
        it->data = with_computed_x(*it->data, data);
}

// `rows` of the file of `old`, with its dates read and its x computed as they were for it.
static CsvData read_like(const CsvData& old, CsvData rows)
{
    for (size_t c = 0; c < rows.num_cols; ++c)
        if (rows.ambiguous_date(c) && old.date_order(c) != CsvDateOrder::None)
            rows = csv_with_date_order(std::move(rows), c, old.date_order(c));
    if (old.x_formula.empty())
        return rows;
    return csv_with_x_formula(
        csv_with_formula_dates(std::move(rows), old.x_formula, old.date_order(old.num_cols - 1)),
        old.x_formula,
        old.headers.back(),
        nullptr,
        CsvNewWord::MayCome);
}

void CsvProvider::take_rows(const std::string&             path,
                            std::shared_ptr<const CsvData> data,
                            const CsvData*                 rows,
                            const CsvFileStamp&            stamp)
{
    for (auto& f : files_)
    {
        if (!same_file(f.path, path) || !data || !(f.data->options == data->options))
            continue;
        f.bytes     = stamp.bytes;
        f.written   = stamp.written;
        f.size_text = byte_text(stamp.bytes);
        f.outdated  = false;

        const CsvData& had   = *f.data;
        bool           alike = had.x_formula.empty();
        for (size_t c = 0; c < data->num_cols; ++c)
            alike = alike
                    && (!data->ambiguous_date(c) || had.date_order(c) == CsvDateOrder::None
                        || had.date_order(c) == data->date_order(c));
        const std::string x =
            f.x_col < 0 ? std::string() : had.header(static_cast<size_t>(f.x_col));
        if (alike)
        {
            f.own.reset();
            f.data = data;
        }
        else if (rows && f.own && f.own == f.data)
        {
            csv_add_rows(*f.own, read_like(had, *rows));
            if (data->rows_before > f.own->rows_before)
                csv_drop_rows(*f.own, data->rows_before - f.own->rows_before);
            continue;
        }
        else
        {
            f.own  = std::make_shared<CsvData>(read_like(had, *data));
            f.data = f.own;
        }
        // Another file has its columns elsewhere.
        const CsvData& now = *f.data;
        if (f.x_col >= 0
            && (static_cast<size_t>(f.x_col) >= now.num_cols
                || now.header(static_cast<size_t>(f.x_col)) != x))
        {
            f.x_col = x_column(now);
            for (size_t c = 0; c < now.num_cols; ++c)
                if (now.header(c) == x && now.plottable(c))
                    f.x_col = static_cast<int>(c);
        }
    }
}

const CsvProvider::File* CsvProvider::file_at(const std::string& path) const
{
    const auto it =
        std::ranges::find_if(files_, [&](const File& f) { return same_file(f.path, path); });
    return it == files_.end() ? nullptr : &*it;
}

const CsvProvider::File* CsvProvider::loaded(uint64_t source_key) const
{
    const auto it = std::ranges::find(files_, source_key, &File::id);
    return it == files_.end() ? nullptr : &*it;
}

uint64_t CsvProvider::add_file_like(uint64_t                       like,
                                    const std::string&             path,
                                    std::shared_ptr<const CsvData> data)
{
    const auto old = std::ranges::find(files_, like, &File::id);
    if (!data || old == files_.end() || same_file(old->path, path))
        return add_file(path, std::move(data));
    const CsvData&    had   = *old->data;
    const int         x_col = old->x_col;
    const std::string x     = x_col < 0 ? "" : had.header(static_cast<size_t>(x_col));
    data              = with_computed_x(had, std::move(data), had.date_order(had.num_cols - 1));
    const uint64_t id = add_file(path, data);   // `old` and `had` are gone now
    if (x_col < 0)
        set_x_column(id, -1);
    for (size_t c = 0; x_col >= 0 && c < data->num_cols; ++c)
        if (data->header(c) == x && set_x_column(id, static_cast<int>(c)))
            break;
    return id;
}

uint64_t CsvProvider::file_id(const std::string& path, const std::string* table) const
{
    for (const auto& f : files_)
        if (same_file(f.path, path) && (!table || f.data->options.table == *table))
            return f.id;
    return 0;
}

std::shared_ptr<const CsvData> CsvProvider::file_data(const std::string& path) const
{
    const auto it = std::ranges::find(files_, file_id(path), &File::id);
    return it == files_.end() ? nullptr : it->data;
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
        if (const std::string path = absolute_path(file.path);
            std::ranges::find(out, path) == out.end())
            out.push_back(path);
    out.insert(out.end(), unloaded_.paths().begin(), unloaded_.paths().end());
}

std::string CsvProvider::source_path(uint64_t source_key) const
{
    const auto it = std::ranges::find(files_, source_key, &File::id);
    return it == files_.end() ? std::string() : it->path;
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

void CsvProvider::replace_source(uint64_t source_key)
{
    const auto        it   = std::ranges::find(files_, source_key, &File::id);
    const std::string path = it != files_.end() ? it->path : unloaded_.path_of(source_key);
    if (replace_file_ && !path.empty())
        replace_file_(path);
}

bool CsvProvider::supports_reload(uint64_t source_key) const
{
    return reload_file_ && loaded(source_key) && !is_followed(source_key);
}

void CsvProvider::reload_source(uint64_t source_key)
{
    if (const File* file = loaded(source_key); file && reload_file_)
        reload_file_(std::string(file->path));
}

bool CsvProvider::supports_follow(uint64_t source_key) const
{
    const File* file = loaded(source_key);
    return file && file->data->source == CsvSource::Text && following_.available
           && following_.available();
}

bool CsvProvider::is_followed(uint64_t source_key) const
{
    const File* file = loaded(source_key);
    return file && following_.is_followed && following_.is_followed(file->path);
}

void CsvProvider::follow_source(uint64_t source_key, bool on)
{
    if (const File* file = loaded(source_key); file && following_.follow)
        following_.follow(std::string(file->path), on);
}

bool CsvProvider::forget(const std::string& path)
{
    const size_t before = unloaded_.paths().size();
    unloaded_.remove(path);
    return unloaded_.paths().size() != before;
}

std::string CsvProvider::title(const File& file) const
{
    std::vector<std::string> paths;
    for (const auto& f : files_)
        paths.push_back(f.path);
    const std::string& table = file.data->options.table;
    return csv_short_name(file.path, paths) + (table.empty() ? "" : ": " + table);
}

void CsvProvider::list_sources(std::vector<DataSource>& out)
{
    for (const auto& file : files_)
    {
        unloaded_.remove(file.path);
        const CsvData& d = *file.data;
        DataSource     src;
        src.name    = title(file);
        src.key     = file.id;
        src.detail  = count_text(d.num_rows, "row", "rows");
        src.tooltip = file.path + "\n" + src.detail;
        if (!file.size_text.empty())
            src.tooltip += ", " + file.size_text;
        if (is_followed(file.id))
        {
            src.detail += ", following";
            src.tooltip += ", following";
        }
        else if (changed_on_disk(file))
            src.warning =
                "The file has changed since it was read: Reload in its menu reads it again";
        const int xc = file.x_col;
        for (size_t c = 0; c < d.num_cols; ++c)
        {
            DataField f;
            f.name = d.header(c);
            if (d.has_states(c))
            {
                f.detail = count_text(d.column_words[c].size(), "state", "states");
                f.words  = true;
            }
            else if (!d.plottable(c))
            {
                f.detail   = "text";
                f.disabled = true;
                f.reason   = d.blocked_reason(c);
            }
            else if (static_cast<int>(c) == xc)
            {
                f.detail = d.is_datetime(c) ? "x, date/time" : "x";
            }
            if (d.is_computed(c))
                f.detail += f.detail.empty() ? "computed" : ", computed";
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

    // Against the row number it would squeeze what is plotted against it.
    const std::string name = d.header(static_cast<size_t>(field_key));
    if (static_cast<int>(field_key) == it->x_col && !t.axes->series().empty())
        return {false, name + " is the X column: use a new subplot"};

    // Same helper as the Column Picker: offsets, datetime axis, labels.
    std::string error;
    Series*     made =
        plot_csv_signal(*t.axes, d, it->path, it->x_col, static_cast<size_t>(field_key), &error);
    if (!made)
        return {false, error};
    return {true, "Plotted " + name + " (" + count_text(d.num_rows, "row", "rows") + ")", made};
}

std::string CsvProvider::field_binding(uint64_t source_key, uint64_t field_key) const
{
    for (const auto& f : files_)
    {
        if (f.id == source_key)
            return csv_column_binding(*f.data, f.path, f.x_col, static_cast<size_t>(field_key));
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

void CsvProvider::remove_file(uint64_t id)
{
    std::erase_if(files_, [&](const File& f) { return f.id == id; });
}

bool CsvProvider::reopen_source(uint64_t source_key)
{
    const auto it = std::find_if(closed_.begin(),
                                 closed_.end(),
                                 [&](const File& f) { return f.id == source_key; });
    if (it == closed_.end())
        return false;
    const bool open_again = std::any_of(
        files_.begin(),
        files_.end(),
        [&](const File& f)
        { return f.path == it->path && f.data->options.table == it->data->options.table; });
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
    return "Load a CSV, Excel, NumPy or MATLAB file, or drop one onto the window.";
}

// ─── Installation ────────────────────────────────────────────────────────────

CsvProvider* install_builtin_providers(DataSidebarModel& model, const BuiltinProviderHooks& hooks)
{
    if (hooks.log_panel)
    {
        auto files = std::make_unique<LogFileProvider>(hooks.log_panel,
                                                       hooks.open_log_dialog,
                                                       hooks.open_file);
        files->set_plot_hooks(hooks.replace_log_file, hooks.shown_figure, hooks.ulog_provider);
        model.add_provider(std::move(files));
    }
    auto* csv = static_cast<CsvProvider*>(
        model.add_provider(std::make_unique<CsvProvider>(hooks.open_csv_dialog,
                                                         hooks.open_file,
                                                         hooks.replace_csv_file,
                                                         hooks.reload_csv_file,
                                                         hooks.follow_csv_file)));
    if (hooks.topics_panel)
        model.add_provider(std::make_unique<TopicProvider>(hooks.topics_panel));
    return csv;
}

PlotTarget active_figure_target(FigureManager& figures, UndoManager* undo, const Axes* preferred)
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
    Axes*       ax    = (!fig->axes().empty() && fig->axes().front()) ? fig->axes().front().get()
                                                                      : &first_plot_or_new(undo, *fig);
    const auto& plots = fig->axes();
    for (const auto& own : plots)
    {
        if (preferred && own.get() == preferred)
            ax = own.get();
    }
    t.axes      = ax;
    t.figure_id = id;
    for (size_t i = 0; i < plots.size(); ++i)
    {
        if (plots[i].get() == ax)
            t.axes_index = static_cast<uint32_t>(i);
    }
    return t;
}

}   // namespace spectra::ui::data_sidebar
