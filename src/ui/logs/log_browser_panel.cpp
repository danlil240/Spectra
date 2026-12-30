// log_browser_panel.cpp — log file browser panel implementation.

#include "log_browser_panel.hpp"

#include "core/bidi.hpp"
#include "core/data_binding.hpp"
#include "core/datetime_ticks.hpp"
#include "core/state_slots.hpp"
#include "core/stored_samples.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/data/xy_plot.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <span>
#include <utility>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::ui::logs
{

namespace sl = spectra::logs;

struct LogBrowserPanel::LoadJob
{
    std::string                    path;
    std::unique_ptr<sl::LogReader> reader;   // the worker's until `result` is ready
    LoadedFn                       done;
    std::optional<ClosedFile>      closed;   // set by reopen_file()
    uint64_t                       size = 0;
    std::atomic<uint64_t>          bytes_read{0};
    std::atomic<bool>              cancel{false};

    std::future<bool> result;   // last: its destructor waits for the worker
};

namespace
{

constexpr std::string_view ULOG_FORMAT = "ULog";

// Topics of a ULog are named "sensor_gps[1]" for the instance 1, their bindings
// "sensor_gps/1".
std::string bound_topic(const sl::LogReader& reader, const sl::LogField& field)
{
    std::string topic = field.topic;
    if (const size_t at = topic.rfind('[');
        reader.format_name() == ULOG_FORMAT && at != std::string::npos && topic.ends_with(']'))
    {
        topic.pop_back();
        topic[at] = '/';
    }
    return topic;
}

// `x`: the field on x, null for the time.
std::string field_binding(const LogBrowserPanel::OpenFile& file,
                          const sl::LogField&              field,
                          const sl::LogField*              x = nullptr)
{
    const sl::LogReader& reader = *file.reader;
    DataBinding          b;
    b.file   = file.source;
    b.scheme = reader.format_name() == ULOG_FORMAT ? BindingScheme::Ulog : BindingScheme::Log;
    b.source = bound_topic(reader, field);
    b.field  = field.path;
    if (x)
    {
        b.x_source = bound_topic(reader, *x);
        b.x_field  = x->path;
    }
    return format_data_binding(b);
}

struct BoundField
{
    size_t                field = 0;
    std::optional<size_t> x{};   // none: the time
    std::optional<size_t> z{};
    bool                  z_is_time = false;
    bool                  has_z() const { return z || z_is_time; }
};
std::optional<BoundField> find_bound_field(const sl::LogReader& reader, const DataBinding& binding)
{
    const bool ulog = reader.format_name() == ULOG_FORMAT;
    if (binding.scheme != (ulog ? BindingScheme::Ulog : BindingScheme::Log))
        return std::nullopt;
    const auto find = [&](std::string topic, const std::string& path)
    {
        if (const size_t at = topic.rfind('/'); ulog && at != std::string::npos)
        {
            topic[at] = '[';
            topic += ']';
        }
        return reader.find_field(topic, path);
    };
    const auto field = find(binding.source, binding.field);
    if (!field)
        return std::nullopt;
    BoundField out{*field};
    if (!binding.x_source.empty() && !(out.x = find(binding.x_source, binding.x_field)))
        return std::nullopt;
    if (!binding.z_source.empty() && !(out.z = find(binding.z_source, binding.z_field)))
        return std::nullopt;
    out.z_is_time = binding.z_source.empty() && !binding.z_field.empty();
    return out;
}

// Whether a curve can have a field for its third coordinate.
bool is_curve(const Series& s)
{
    return dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s)
           || dynamic_cast<const LineSeries3D*>(&s) || dynamic_cast<const ScatterSeries3D*>(&s);
}

size_t points_of(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return line->point_count();
    if (const auto* dots = dynamic_cast<const ScatterSeries*>(&s))
        return dots->point_count();
    if (const auto* line3 = dynamic_cast<const LineSeries3D*>(&s))
        return line3->point_count();
    const auto* dots3 = dynamic_cast<const ScatterSeries3D*>(&s);
    return dots3 ? dots3->point_count() : 0;
}

// The three coordinates of a curve; an x that is the time as it was logged.
struct XyzSamples
{
    std::vector<double> x;
    std::vector<double> y;
    std::vector<double> z;
};
std::string read_points(const sl::LogReader& reader, const BoundField& of, XyzSamples& out)
{
    std::vector<double> time;
    if (of.x)
    {
        XySamples xy;
        if (std::string why = read_xy_samples(reader, *of.x, of.field, xy); !why.empty())
            return why;
        out.x = std::move(xy.x);
        out.y = std::move(xy.y);
        time  = std::move(xy.time);
    }
    else
    {
        sl::LogSeries y;
        if (!reader.read(of.field, y))
            return reader.last_error();
        if (y.time.empty() || reader.fields()[of.field].text)
            return reader.fields()[of.field].full_name() + " has no numbers";
        out.y = std::move(y.values);
        time  = std::move(y.time);
    }
    if (of.z)
        if (std::string why = read_z_samples(reader, *of.z, time, out.z); !why.empty())
            return why;
    if (of.z_is_time)
    {
        // As on an x axis (log_time_shift()): dates count from the first one.
        out.z              = time;
        const double start = time.front() >= EPOCH_SECONDS_MIN ? time.front() : 0.0;
        for (double& t : out.z)
            t -= start;
    }
    if (!of.x)
        out.x = std::move(time);
    return {};
}

// What a curve of `y` over `x` is called: "gps/lat vs lon", "bat/v vs pos/x".
std::string xy_name(const sl::LogField& y, const sl::LogField& x)
{
    return y.full_name() + " vs " + (x.topic == y.topic ? x.path : x.full_name());
}

std::string with_unit(const sl::LogField& field)
{
    return field.full_name() + (field.unit.empty() ? "" : " [" + field.unit + "]");
}

// Calls numbers ("2") by the names they have in the log ("ERROR").
void name_values(const sl::LogField& field, std::vector<std::string>& names)
{
    for (std::string& name : names)
        for (const auto& [value, text] : field.value_names)
            if (name == detail::number_state_name(value))
            {
                name = text;
                break;
            }
}

void move_source_x(Series& series, double by)
{
    using Stored = spectra::detail::StoredSamples;
    Stored::source_x_offset(series, Stored::source_x_offset(series) + by);
}

// The samples of a field, on the time base of `ax`.
template <typename XySeries>
void set_log_samples(Axes& ax, XySeries& series, const sl::LogSeries& data)
{
    // Log time reads as seconds from the start of the recording (an MCAP log
    // time is a Unix timestamp); "X axis as date/time" switches to dates.  The
    // first samples on the axes set the origin (QA S1-21).
    const double shift = log_time_shift(ax, data.time.front());
    series.set_x(std::span<const double>(data.time));
    series.set_y(std::span<const double>(data.values));
    move_source_x(series, -shift);
}

// The samples of a field over another.
template <typename XySeries>
void set_xy_samples(XySeries& series, const XySamples& data)
{
    series.set_x(std::span<const double>(data.x));
    series.set_y(std::span<const double>(data.y));
}

// The same for states: `data` has the texts of `field`, or numbers.  Returns why it cannot.
std::string set_log_states(Axes&                ax,
                           StateSeries&         series,
                           const sl::LogField&  field,
                           const sl::LogSeries& data)
{
    const data::SampleView values = SampleChunk({}, data.values);
    auto                   states = field.text ? detail::NumberStates{data.values, data.names}
                                               : detail::number_states(values, 0.0, StateSeries::MAX_PLOTTED_STATES)
                                   .value_or(detail::NumberStates{});
    if (states.names.empty())
        return field.full_name() + ": " + states_blocked_reason(values);
    if (!field.text)
        name_values(field, states.names);
    const double shift = log_time_shift(ax, data.time.front());
    series.set_data(data.time, states.indices, std::move(states.names));
    move_source_x(series, -shift);
    return {};
}

}   // namespace

LogBrowserPanel::LogBrowserPanel() = default;
LogBrowserPanel::~LogBrowserPanel()
{
    for (auto& job : loads_)
        job->cancel = true;
    loads_.clear();   // waits for the one being read
    // Views first: they may refer to their files' readers.
    for (auto& f : files_)
        f.view.reset();
}

void LogBrowserPanel::set_registry(const sl::LogReaderRegistry* r)
{
    registry_ = r;
}

const sl::LogReaderRegistry& LogBrowserPanel::registry() const
{
    if (registry_)
        return *registry_;
    if (!own_registry_)
    {
        // Lazily built so panels wired to an app registry never pay for it.
        own_registry_ = std::make_unique<sl::LogReaderRegistry>();
        sl::register_builtin_log_readers(*own_registry_);
    }
    return *own_registry_;
}

void LogBrowserPanel::set_status(std::string msg, bool error)
{
    status_       = std::move(msg);
    status_error_ = error;
    hint_size_    = 0;
}

bool LogBrowserPanel::can_open(const std::string& path) const
{
    return registry().can_open(path);
}

bool LogBrowserPanel::report_missing(const std::string& path)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec))
        return false;
    // In full: a relative path starts at a folder the user does not see.
    const auto full = std::filesystem::absolute(path, ec);
    set_status("File not found: " + (ec ? path : full.string()), true);
    return true;
}

bool LogBrowserPanel::open_file(const std::string& path)
{
    return open_file(path, nullptr);
}

bool LogBrowserPanel::open_file(const std::string& path, ClosedFile* closed)
{
    visible_ = true;
    if (report_missing(path))
        return false;

    std::string error;
    auto        reader = registry().open(path, &error);
    if (!reader)
    {
        set_status(error, true);
        return false;
    }
    add_file(path, std::move(reader), closed);
    return true;
}

LogBrowserPanel::OpenState LogBrowserPanel::open(const std::string& path, LoadedFn done)
{
    return open(path, std::move(done), nullptr);
}

LogBrowserPanel::OpenState LogBrowserPanel::open(const std::string& path,
                                                 LoadedFn           done,
                                                 ClosedFile*        closed)
{
    std::error_code ec;
    const auto      size = std::filesystem::file_size(path, ec);
    if (ec || size < background_bytes_ || !registry().opens_in_background(path))
        return open_file(path, closed) ? OpenState::Opened : OpenState::Failed;

    visible_ = true;
    for (const auto& job : loads_)
        if (job->path == path && !job->cancel)
            return OpenState::Loading;
    auto        job = std::make_unique<LoadJob>();
    std::string error;
    job->reader = registry().create_for(path, &error);
    if (!job->reader)
    {
        set_status(error, true);
        return OpenState::Failed;
    }
    job->path = path;
    job->done = std::move(done);
    job->size = size;
    if (closed)
        job->closed = std::move(*closed);
    loads_.push_back(std::move(job));
    start_next_load();
    return OpenState::Loading;
}

void LogBrowserPanel::start_next_load()
{
    if (loads_.empty() || loads_.front()->result.valid())
        return;
    LoadJob& job = *loads_.front();
    job.reader->set_load_hooks({&job.bytes_read, &job.cancel});
    job.result = std::async(std::launch::async, [&job] { return job.reader->try_open(job.path); });
}

bool LogBrowserPanel::is_loading(const std::string& path) const
{
    return std::any_of(loads_.begin(),
                       loads_.end(),
                       [&](const auto& job) { return job->path == path; });
}

std::optional<LogBrowserPanel::Loading> LogBrowserPanel::loading() const
{
    if (loads_.empty())
        return std::nullopt;
    const LoadJob& job = *loads_.front();
    Loading        out;
    out.name = std::filesystem::path(job.path).filename().string();
    if (job.size > 0)
        out.fraction = std::min(1.0f,
                                static_cast<float>(job.bytes_read.load(std::memory_order_relaxed))
                                    / static_cast<float>(job.size));
    return out;
}

void LogBrowserPanel::cancel_loading()
{
    if (!loads_.empty())
        loads_.front()->cancel = true;
}

void LogBrowserPanel::poll_loading()
{
    if (loads_.empty()
        || loads_.front()->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    // Out of the queue first: `done` may open another file.
    const std::unique_ptr<LoadJob> job = std::move(loads_.front());
    loads_.pop_front();
    const bool read = job->result.get();
    start_next_load();

    OpenState state = OpenState::Opened;
    if (job->cancel)
    {
        state = OpenState::Cancelled;
        set_status("Stopped reading " + std::filesystem::path(job->path).filename().string(),
                   false);
    }
    else if (!read)
    {
        state = OpenState::Failed;
        set_status(std::string(job->reader->format_name()) + ": " + job->reader->last_error(),
                   true);
    }
    else
    {
        job->reader->set_load_hooks({});
        add_file(job->path, std::move(job->reader), job->closed ? &*job->closed : nullptr);
    }
    if (job->done)
        job->done(state);
}

void LogBrowserPanel::add_file(const std::string&             path,
                               std::unique_ptr<sl::LogReader> reader,
                               ClosedFile*                    closed)
{
    // Re-opening a file replaces its entry (fresh contents, new id so stale
    // drag payloads cannot address the new field list).  Undo of Close keeps the id.
    files_.erase(std::remove_if(files_.begin(),
                                files_.end(),
                                [&](const OpenFile& f) { return f.path == path; }),
                 files_.end());

    OpenFile f;
    f.id     = closed ? closed->id : next_file_id_++;
    f.path   = path;
    f.name   = std::filesystem::path(path).filename().string();
    f.source = log_source(path);
    f.tree   = sl::build_field_tree(reader->fields());
    f.reader = std::move(reader);

    std::string msg = "Opened " + f.name + " (" + std::string(f.reader->format_name()) + ", "
                      + std::to_string(f.reader->fields().size()) + " fields)";
    const bool has_warnings = !f.reader->warnings().empty();
    if (has_warnings)
        msg += ". " + f.reader->warnings().front();

    files_.push_back(std::move(f));
    make_view(files_.back());
    if (OpenFile& added = files_.back();
        closed && added.view && added.view_factory == closed->view_factory)
        added.view->give_plot_state(std::move(closed->plots));
    std::string hint;
    if (const auto text = addon_hint(path); !files_.back().view && !text.empty())
        hint.append(". ").append(text);
    SPECTRA_LOG_INFO("logs", "{}{}", msg, hint);
    set_status(msg + hint, false);
    hint_size_ = hint.size();
    if (files_changed_)
        files_changed_(path);
}

void LogBrowserPanel::make_view(OpenFile& file)
{
    if (file.view || !file.reader)
        return;
    const LogFileInfo info{file.id, file.path, file.name, file.reader.get()};
    for (const ViewFactory& factory : view_factories_)
    {
        if (!factory.make)
            continue;
        if (auto view = factory.make(*this, info))
        {
            file.view         = std::move(view);
            file.view_factory = factory.id;
            return;
        }
    }
}

uint64_t LogBrowserPanel::add_file_view(LogFileViewFactory factory)
{
    const uint64_t id = next_view_factory_++;
    view_factories_.push_back({id, std::move(factory)});
    for (auto& f : files_)
        make_view(f);
    // The add-on that the last opened file asked for is here now.
    if (hint_size_ > 0 && !files_.empty() && files_.back().view)
    {
        status_.resize(status_.size() - hint_size_);
        hint_size_ = 0;
    }
    return id;
}

void LogBrowserPanel::remove_file_view(uint64_t id)
{
    std::erase_if(view_factories_, [id](const ViewFactory& f) { return f.id == id; });
    // The code of the add-on may be unloaded next.
    for (auto& f : closed_)
        if (f.view_factory == id)
            f.plots.reset();
    for (auto& job : loads_)
        if (job->closed && job->closed->view_factory == id)
            job->closed->plots.reset();
    for (auto& f : files_)
    {
        if (f.view_factory == id)
        {
            f.view.reset();
            f.view_factory = 0;
        }
    }
}

LogFileView* LogBrowserPanel::file_view(uint32_t file_id) const
{
    const OpenFile* f = find_file(file_id);
    return f ? f->view.get() : nullptr;
}

Axes* LogBrowserPanel::axes_for(Axes* target) const
{
    if (target)
        return target;
    return axes_provider_ ? axes_provider_() : nullptr;
}

Figure* LogBrowserPanel::new_figure(const std::string& title) const
{
    return figure_factory_ ? figure_factory_(title) : nullptr;
}

void LogBrowserPanel::edit(const Figure*                figure,
                           const Axes*                  target,
                           const std::string&           label,
                           const std::function<void()>& change) const
{
    if (edit_)
        edit_(figure, target, label, change);
    else
        change();
}

std::vector<Figure*> LogBrowserPanel::figures() const
{
    return figure_list_ ? figure_list_() : std::vector<Figure*>{};
}

bool LogBrowserPanel::show_figure(const Figure& figure) const
{
    return show_figure_ && show_figure_(figure);
}

void LogBrowserPanel::ask_save_path(const std::string&                      default_name,
                                    std::function<void(const std::string&)> on_path) const
{
    if (save_path_cb_)
        save_path_cb_(default_name, std::move(on_path));
}

void LogBrowserPanel::close_file(uint32_t file_id)
{
    if (OpenFile* f = find_file(file_id))
    {
        // Only the most recent closes can be undone.
        static constexpr size_t KEEP_CLOSED = 8;
        if (closed_.size() >= KEEP_CLOSED)
            closed_.erase(closed_.begin());
        closed_.push_back(
            {f->id, f->path, f->view_factory, f->view ? f->view->take_plot_state() : nullptr});
    }
    files_.erase(std::remove_if(files_.begin(),
                                files_.end(),
                                [&](const OpenFile& f) { return f.id == file_id; }),
                 files_.end());
    if (files_changed_)
        files_changed_("");
}

bool LogBrowserPanel::reopen_file(uint32_t file_id)
{
    const auto it =
        std::ranges::find_if(closed_, [&](const ClosedFile& f) { return f.id == file_id; });
    if (it == closed_.end())
        return false;
    ClosedFile file = std::move(*it);
    closed_.erase(it);
    if (is_loading(file.path)
        || std::ranges::any_of(files_, [&](const OpenFile& f) { return f.path == file.path; }))
        return false;
    const std::string path    = file.path;
    const bool        visible = visible_;
    const OpenState   state   = open(path, {}, &file);
    visible_                  = visible;
    if (state == OpenState::Failed)
        closed_.push_back(std::move(file));   // it may be back later
    return state != OpenState::Failed;
}

const LogBrowserPanel::OpenFile* LogBrowserPanel::find_file(uint32_t file_id) const
{
    for (const auto& f : files_)
    {
        if (f.id == file_id)
            return &f;
    }
    return nullptr;
}

LogBrowserPanel::OpenFile* LogBrowserPanel::find_file(uint32_t file_id)
{
    return const_cast<OpenFile*>(std::as_const(*this).find_file(file_id));
}

void LogBrowserPanel::name_by_file(Axes&              ax,
                                   Series&            line,
                                   const std::string& path,
                                   const std::string& field)
{
    std::erase_if(plotted_, [](const PlottedField& p) { return !p.line; });
    bool                     clashes = false;
    std::vector<Series*>     renamed;
    std::vector<std::string> sources;
    for (const auto& s : ax.series())
    {
        if (!s || s.get() == &line)
            continue;
        const auto from =
            std::ranges::find_if(plotted_,
                                 [&](const PlottedField& p) { return p.line == s.get(); });
        if (from == plotted_.end())
        {
            clashes = clashes || s->label() == field;   // from where is not known
            continue;
        }
        if (from->field != field || from->path == path)
            continue;
        clashes = true;
        sources.push_back(from->path);
        renamed.push_back(s->label() == field || is_file_label(s->label(), field, from->path)
                              ? s.get()
                              : nullptr);   // a name the user gave
    }
    plotted_.push_back({&line, path, field});
    if (!clashes)
        return;
    sources.push_back(path);
    renamed.push_back(&line);
    for (size_t i = 0; i < renamed.size(); ++i)
        if (renamed[i])
            renamed[i]->label(file_label(field, sources[i], sources));
}

LineSeries* LogBrowserPanel::plot_field(uint32_t file_id, size_t field_index, Axes* target)
{
    const OpenFile* file = find_file(file_id);
    if (file && file->reader && field_index < file->reader->fields().size()
        && file->reader->fields()[field_index].text)
    {
        set_status(file->reader->fields()[field_index].full_name() + " is a text field", true);
        return nullptr;
    }
    return dynamic_cast<LineSeries*>(plot_signal(file_id, field_index, target));
}

Series* LogBrowserPanel::plot_signal(uint32_t file_id, size_t field_index, Axes* target)
{
    OpenFile* file = find_file(file_id);
    if (!file || !file->reader)
    {
        set_status("That log file is no longer open", true);
        return nullptr;
    }
    const auto& fields = file->reader->fields();
    if (field_index >= fields.size())
    {
        set_status("Unknown field", true);
        return nullptr;
    }
    const sl::LogField& field = fields[field_index];

    sl::LogSeries data;
    if (!file->reader->read(field_index, data))
    {
        set_status(field.full_name() + ": " + file->reader->last_error(), true);
        return nullptr;
    }
    if (data.time.empty())
    {
        set_status(field.full_name() + " has no samples", true);
        return nullptr;
    }

    Axes* ax = target ? target : (axes_provider_ ? axes_provider_() : nullptr);
    if (!ax)
    {
        set_status("No plot to add " + field.full_name() + " to", true);
        return nullptr;
    }

    if (raise_ && takes_z(*ax))
    {
        plot_z(file_id, field_index, *ax);
        return nullptr;
    }
    if (shows_xy(*ax))
    {
        set_status("The x of that plot is no time: plot " + field.full_name() + " in a new subplot",
                   true);
        return nullptr;
    }

    const bool first_series = ax->series().empty();
    // A view the user zoomed or panned stays (QA S1-04).
    const bool  keep_view = !first_series && view_differs_from_fit(*ax);
    LineSeries* line      = field.text ? nullptr : &ax->line();
    Series&     made      = line ? static_cast<Series&>(*line) : ax->states();
    if (line)
    {
        set_log_samples(*ax, *line, data);
        // As the PX4 add-on draws them: a mode or a flag has no values in between.
        if (file->reader->format_name() == ULOG_FORMAT && sl::is_whole_number_type(field.type))
            line->draw_style(DrawStyle::StepsPost);
    }
    else
        set_log_states(*ax, static_cast<StateSeries&>(made), field, data);
    made.label(field.full_name());
    made.set_data_binding(field_binding(*file, field));
    take_shift_of_file(figures(), *ax, made);
    if (first_series && ax->xlabel().empty())
        ax->xlabel("Time (s)");
    if (file->view && line)
        file->view->field_plotted(*ax, *line, field);
    name_by_file(*ax, made, file->path, field.full_name());
    if (!keep_view)
        ax->auto_fit();

    set_status("Plotted " + made.label() + " (" + std::to_string(data.time.size()) + " samples)"
                   + (ax->title().empty() ? std::string() : " in " + ax->title()),
               false);
    return &made;
}

LineSeries* LogBrowserPanel::plot_xy(uint32_t file_id, size_t x_field, size_t y_field, Axes* target)
{
    const OpenFile* file = find_file(file_id);
    if (!file || !file->reader)
    {
        set_status("That log file is no longer open", true);
        return nullptr;
    }
    XySamples data;
    if (std::string error = read_xy_samples(*file->reader, x_field, y_field, data); !error.empty())
    {
        set_status(std::move(error), true);
        return nullptr;
    }
    const sl::LogField& x    = file->reader->fields()[x_field];
    const sl::LogField& y    = file->reader->fields()[y_field];
    const std::string   name = xy_name(y, x);
    Axes*               ax   = axes_for(target);
    if (!ax)
    {
        set_status("No plot to add " + name + " to", true);
        return nullptr;
    }
    if (!has_only_xy(*ax))
    {
        set_status("That plot has curves over the time: plot " + name + " in a new subplot", true);
        return nullptr;
    }
    const bool  first     = ax->series().empty();
    const bool  keep_view = !first && view_differs_from_fit(*ax);
    LineSeries& line      = ax->line();
    set_xy_samples(line, data);
    line.label(name);
    line.set_data_binding(field_binding(*file, y, &x));
    if (first && ax->xlabel().empty())
        ax->xlabel(with_unit(x));
    if (first && ax->ylabel().empty())
        ax->ylabel(with_unit(y));
    name_by_file(*ax, line, file->path, name);
    if (!keep_view)
        ax->auto_fit();
    set_status("Plotted " + line.label() + " (" + std::to_string(data.y.size()) + " samples)"
                   + (ax->title().empty() ? std::string() : " in " + ax->title()),
               false);
    return &line;
}

bool LogBrowserPanel::takes_z(const AxesBase& ax)
{
    if (const auto* flat = dynamic_cast<const Axes*>(&ax))
        return shows_xy(*flat) && has_only_xy(*flat);
    return dynamic_cast<const Axes3D*>(&ax)
           && std::ranges::any_of(ax.series(), [](const auto& s) { return s && reads_xy(*s); });
}

bool LogBrowserPanel::lacks_z(const AxesBase& ax)
{
    return takes_z(ax)
           && std::ranges::any_of(ax.series(),
                                  [](const auto& s)
                                  {
                                      const auto b = s && is_curve(*s)
                                                         ? parse_data_binding(s->data_binding())
                                                         : std::nullopt;
                                      return b && !b->x_source.empty() && b->z_field.empty();
                                  });
}

bool LogBrowserPanel::plot_z(uint32_t file_id, size_t field_index, AxesBase& ax)
{
    const auto fail = [this](std::string why)
    {
        set_status(std::move(why), true);
        return false;
    };
    const OpenFile* file = find_file(file_id);
    if (!file || !file->reader)
        return fail("That log file is no longer open");
    if (field_index >= file->reader->fields().size())
        return fail("Unknown field");
    const sl::LogField& field = file->reader->fields()[field_index];
    const std::string   name  = field.full_name();
    if (!raise_ || !takes_z(ax))
        return fail("The x of that plot is no time: plot " + name + " in a new subplot");
    if (raising_ == ax.instance_id())
        return fail("A plot has one z: plot " + name + " in a new subplot");

    struct Curve
    {
        Series*     series = nullptr;
        DataBinding of;
    };
    std::vector<Curve> curves;
    bool               full = false;
    for (const auto& s : ax.series())
    {
        if (!s || s->is_reference_line() || !is_curve(*s))
            continue;
        auto b = parse_data_binding(s->data_binding());
        if (!b || b->x_source.empty())
            continue;
        if (!b->z_field.empty())
            full = true;
        else if (file_with(*b) == file)
            curves.push_back({s.get(), std::move(*b)});
    }
    if (curves.empty())
        return fail(full ? "The curves of that plot have a z: plot " + name + " in a new subplot"
                         : "The curves of that plot are not of the log of " + name);
    // A position gets its own height, not that of another one in the plot.
    const std::string topic    = bound_topic(*file->reader, field);
    const auto        of_topic = [&](const Curve& c) { return c.of.source == topic; };
    if (std::ranges::any_of(curves, of_topic))
        std::erase_if(curves, [&](const Curve& c) { return !of_topic(c); });

    std::vector<dimension_ops::Depth> depths;
    for (Curve& c : curves)
    {
        const BoundField bound = *find_bound_field(*file->reader, c.of);
        XySamples        xy;
        if (std::string why = read_xy_samples(*file->reader, *bound.x, bound.field, xy);
            !why.empty())
            return fail(std::move(why));
        if (xy.time.size() != points_of(*c.series))
            return fail(c.series->label() + " has other points than the log: plot it again first");
        dimension_ops::Depth d;
        d.series = c.series;
        if (std::string why = read_z_samples(*file->reader, field_index, xy.time, d.values);
            !why.empty())
            return fail(std::move(why));
        c.of.z_source = topic;
        c.of.z_field  = field.path;
        // The steps of a curve are those of its y: with a z it cannot be read again.
        d.binding = c.of.steps.empty() ? format_data_binding(c.of) : std::string();
        depths.push_back(std::move(d));
    }
    const std::string of = depths.size() == 1 ? depths.front().series->label()
                                              : std::to_string(depths.size()) + " curves";
    raising_             = ax.instance_id();
    set_status(name + " is the z of " + of, false);
    raise_(ax, std::move(depths), with_unit(field), [this] { raising_ = 0; });
    return true;
}

Series* LogBrowserPanel::plot_payload(const LogFieldDragPayload& payload, Axes* target)
{
    // No curve is added, and the axes are replaced after this: an undo step of its own.
    if (Axes* ax = raise_ ? axes_for(target) : nullptr; ax && takes_z(*ax))
    {
        plot_z(payload.file_id, payload.field_index, *ax);
        return nullptr;
    }
    Series* made = nullptr;
    edit(nullptr,
         target,
         "Plot field",
         [&] { made = plot_signal(payload.file_id, payload.field_index, target); });
    return made;
}

void LogBrowserPanel::name_states(const std::string& binding, std::vector<std::string>& names) const
{
    const auto named = parse_data_binding(binding);
    if (const OpenFile* file = named ? file_with(*named) : nullptr)
        name_values(file->reader->fields()[find_bound_field(*file->reader, *named)->field], names);
}

bool LogBrowserPanel::can_shift_in_time(uint32_t file_id) const
{
    const OpenFile* file = find_file(file_id);
    return file && can_shift_ && can_shift_(file->path);
}

void LogBrowserPanel::shift_in_time(uint32_t file_id) const
{
    if (can_shift_in_time(file_id))
        shift_file_(find_file(file_id)->path);
}

std::string log_source(const std::string& path)
{
    std::error_code ec;
    const auto      full = std::filesystem::absolute(path, ec).lexically_normal().generic_string();
    return ec ? path : full;
}

const LogBrowserPanel::OpenFile* LogBrowserPanel::file_named(const std::string& source) const
{
    const OpenFile* same_name = nullptr;
    for (const OpenFile& f : files_)
    {
        if (f.source == source)
            return &f;
        if (csv_file_name(f.source) == csv_file_name(source))
            same_name = &f;
    }
    // Moved with its folder.  A log of the same name in another folder is another flight.
    std::error_code ec;
    return same_name && !std::filesystem::exists(source, ec) ? same_name : nullptr;
}

const LogBrowserPanel::OpenFile* LogBrowserPanel::file_with(const DataBinding& binding) const
{
    const auto has_it = [&](const OpenFile& f)
    { return f.reader && find_bound_field(*f.reader, binding); };
    if (!binding.file.empty())
    {
        const OpenFile* file = file_named(binding.file);
        return file && has_it(*file) ? file : nullptr;
    }
    const auto file = std::find_if(files_.rbegin(), files_.rend(), has_it);
    return file == files_.rend() ? nullptr : &*file;
}

std::string LogBrowserPanel::fill_series(const DataBinding& binding, Axes& ax, Series& series) const
{
    const OpenFile* file = file_with(binding);
    if (!file && !binding.file.empty() && !file_named(binding.file))
        return std::string(csv_file_name(binding.file)) + " is not open";
    if (!file)
    {
        const bool  ulog = binding.scheme == BindingScheme::Ulog;
        const bool  open = std::any_of(files_.begin(),
                                      files_.end(),
                                      [&](const OpenFile& f)
                                      { return ulog == (f.reader->format_name() == ULOG_FORMAT); });
        std::string what = binding.source + "/" + binding.field;
        if (!binding.x_source.empty())
            what += " with " + binding.x_source + "/" + binding.x_field;
        return open ? "no " + what + " in the open log"
                    : std::string(ulog ? "no ULog is open" : "no recording is open");
    }
    const BoundField bound = *find_bound_field(*file->reader, binding);
    if (bound.has_z())
    {
        // A plane of a 3D plot.
        XyzSamples at;
        if (std::string why = read_points(*file->reader, bound, at); !why.empty())
            return why;
        auto* line    = dynamic_cast<LineSeries*>(&series);
        auto* scatter = dynamic_cast<ScatterSeries*>(&series);
        if (!line && !scatter)
            return "only lines and scatters can take three fields";
        const double    shift = bound.x ? 0.0 : log_time_shift(ax, at.x.front());
        const auto      depth = detail::column_of(data::SampleView(std::span<const double>(at.z)));
        const XySamples xy{std::move(at.x), std::move(at.y), {}};
        line ? set_xy_samples(*line, xy) : set_xy_samples(*scatter, xy);
        detail::StoredSamples::set_depth(series, depth);
        if (!bound.x)
            move_source_x(series, -shift);
        return {};
    }
    if (bound.x)
    {
        XySamples xy;
        if (std::string error = read_xy_samples(*file->reader, *bound.x, bound.field, xy);
            !error.empty())
            return error;
        if (auto* line = dynamic_cast<LineSeries*>(&series))
            set_xy_samples(*line, xy);
        else if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
            set_xy_samples(*scatter, xy);
        else
            return "only lines and scatters can take a field over another";
        return {};
    }
    sl::LogSeries       data;
    const size_t        index = bound.field;
    const sl::LogField& field = file->reader->fields()[index];
    if (!file->reader->read(index, data))
        return file->reader->last_error();
    if (data.time.empty())
        return binding.source + "/" + binding.field + " has no samples";
    if (auto* states = dynamic_cast<StateSeries*>(&series))
        return set_log_states(ax, *states, field, data);
    if (field.text)
        return binding.source + "/" + binding.field + " holds text, no numbers";
    if (auto* line = dynamic_cast<LineSeries*>(&series))
        set_log_samples(ax, *line, data);
    else if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
        set_log_samples(ax, *scatter, data);
    else
        return "only lines, scatters and states can take log data";
    return {};
}

void LogBrowserPanel::before_undo(Figure& figure)
{
    for (auto& f : files_)
        if (f.view)
            f.view->before_undo(figure);
}

void push_before_undo(UndoManager& undo, LogBrowserPanel& panel, std::function<Figure*()> find)
{
    UndoAction step;
    step.undo_fn = [&panel, find = std::move(find)]
    {
        if (Figure* figure = find())
            panel.before_undo(*figure);
    };
    step.redo_fn = [] {};
    step.owner   = &UI_STATE_OWNER;   // the marks are no part of the document
    undo.push(std::move(step));
}

void edit_plots(UndoManager&                 undo,
                LogBrowserPanel&             panel,
                Figure&                      figure,
                std::function<Figure*()>     find,
                const std::string&           label,
                const std::function<void()>& change)
{
    undo.begin_group(label);
    if (edit_structure(&undo, figure, label, [&](StructureChange&) { change(); }))
        push_before_undo(undo, panel, std::move(find));
    undo.end_group();
}

void LogBrowserPanel::update_figure(Figure& figure)
{
    for (auto& f : files_)
        if (f.view)
            f.view->update_figure(figure);
    for (const auto& ax : figure.axes())
        if (ax)
            keep_to_scale(*ax);
}

// ─── UI ──────────────────────────────────────────────────────────────────────

void LogBrowserPanel::set_filter(const std::string& text)
{
    const size_t n = std::min(text.size(), sizeof(filter_buf_) - 1);
    std::copy_n(text.begin(), n, filter_buf_);
    filter_buf_[n] = '\0';
}

bool LogBrowserPanel::collect_matches(OpenFile& file, const sl::LogFieldNode& node) const
{
    bool any = false;
    if (node.field_index >= 0)
    {
        const auto& fields = file.reader->fields();
        any = sl::field_matches_filter(fields[static_cast<size_t>(node.field_index)], filter_buf_);
    }
    for (const sl::LogFieldNode& c : node.children)
        any |= collect_matches(file, c);
    if (any)
        file.matches.insert(&node);
    return any;
}

#ifndef SPECTRA_USE_IMGUI

void LogBrowserPanel::draw(Figure*) {}
void LogBrowserPanel::draw_file(OpenFile&, bool) {}
bool LogBrowserPanel::draw_node(const OpenFile&, const sl::LogFieldNode&, bool)
{
    return false;
}

#else

void LogBrowserPanel::draw(Figure* figure)
{
    if (!visible_)
        return;
    draw_figure_ = figure;
    struct ClearFigure
    {
        Figure*& f;
        ~ClearFigure() { f = nullptr; }
    } clear_figure{draw_figure_};

    // Room for the ULog tabs (Topics .. Log) and a tree of ~20 rows, at the
    // left of the window, clear of most of the plot.  Not when the window is
    // docked or the shell docks it now: a position would undock it again.
    const ImGuiWindow* window = ImGui::FindWindowByName("Log Browser");
    const bool         docked =
        (window && window->DockId != 0)
        || (ImGui::GetCurrentContext()->NextWindowData.HasFlags & ImGuiNextWindowDataFlags_HasDock);
    if (!docked)
    {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float          s  = ui::overlay_scale();
        const float          h  = std::min(720.0f * s, vp->WorkSize.y * 0.8f);
        ImGui::SetNextWindowPos(ui::shell::floating_panel_pos(0), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(520.0f * s, h), ImGuiCond_FirstUseEver);
    }
    if (!ImGui::Begin("Log Browser", &visible_))
    {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Open..."))
    {
        if (open_dialog_cb_)
            open_dialog_cb_();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Open a log file (or drop one onto the window)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##log_filter", "Search fields...", filter_buf_, sizeof(filter_buf_));

    if (!status_.empty())
    {
        const auto& th = ui::theme();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ui::to_imvec4(status_error_ ? th.error : th.text_secondary));
        ImGui::TextWrapped("%s", status_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    ImGui::BeginChild("##log_tree", ImVec2(0, 0), 0);
    if (files_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
        ImGui::TextWrapped(
            "Open a ULog (.ulg) or MCAP (.mcap) file with File > Open Log..., or drop one onto "
            "the window. Drag a field onto a plot, or double-click it, to plot it.");
        ImGui::PopStyleColor();
    }
    const bool filtering = filter_buf_[0] != '\0';
    unfold_now_          = file_to_unfold(figure);
    for (auto& f : files_)
        draw_file(f, filtering);
    ImGui::EndChild();

    ImGui::End();

    if (pending_close_ != 0)
    {
        close_file(pending_close_);
        pending_close_ = 0;
    }
}

uint32_t LogBrowserPanel::file_to_unfold(const Figure* figure)
{
    const auto viewed = [](const OpenFile& f) { return f.view != nullptr; };
    if (std::count_if(files_.begin(), files_.end(), viewed) < 2)
    {
        // Alone it stays as the user has it; the last one of several is unfolded again.
        const auto     only = std::find_if(files_.begin(), files_.end(), viewed);
        const uint32_t was  = std::exchange(unfolded_file_, 0);
        front_figure_       = figure;
        newest_file_        = files_.empty() ? 0 : files_.back().id;
        return was != 0 && only != files_.end() && only->id != was ? only->id : 0;
    }
    uint32_t want = 0;
    if (files_.back().id != newest_file_ && files_.back().view)
        want = files_.back().id;
    else if (!find_file(unfolded_file_) || figure != front_figure_)
    {
        const LogFileView* now   = file_view(unfolded_file_);
        const auto         shown = std::find_if(files_.rbegin(),
                                        files_.rend(),
                                        [&](const OpenFile& f)
                                        { return figure && f.view && f.view->shows(*figure); });
        if (now && figure && now->shows(*figure))
            want = 0;
        else if (shown != files_.rend())
            want = shown->id;
        else if (!now)
            want = std::find_if(files_.rbegin(), files_.rend(), viewed)->id;
    }
    newest_file_  = files_.back().id;
    front_figure_ = figure;
    if (want != 0)
        unfolded_file_ = want;
    return want;
}

void LogBrowserPanel::draw_file(OpenFile& file, bool filtering)
{
    ImGui::PushID(static_cast<int>(file.id));
    const std::string header =
        file.name + "  [" + std::string(file.reader->format_name()) + "]###file";
    if (file.view && unfold_now_ != 0)
        ImGui::SetNextItemOpen(file.id == unfold_now_);
    else
        ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);
    const bool open = ImGui::CollapsingHeader(header.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", file.path.c_str());
    if (ImGui::BeginPopupContextItem("##file_ctx"))
    {
        if (ImGui::MenuItem("Close"))
            pending_close_ = file.id;
        ImGui::EndPopup();
    }

    if (open)
    {
        for (const auto& w : file.reader->warnings())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().warning));
            ImGui::TextWrapped("%s", w.c_str());
            ImGui::PopStyleColor();
        }
        const auto&      left_out   = file.reader->left_out();
        constexpr size_t MOST_LINES = 4;
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
        for (size_t i = 0; i < left_out.size() && i < MOST_LINES; ++i)
            ImGui::TextWrapped("%s %s: %s",
                               left_out[i].topic.c_str(),
                               left_out[i].path.c_str(),
                               left_out[i].reason.c_str());
        if (left_out.size() > MOST_LINES)
            ImGui::TextWrapped("%zu more fields are not listed", left_out.size() - MOST_LINES);
        ImGui::PopStyleColor();

        if (file.view)
        {
            file.view->draw(draw_figure_);
            ImGui::PopID();
            return;
        }

        if (filtering && file.matches_for != filter_buf_)
        {
            file.matches.clear();
            for (const auto& topic : file.tree.children)
                collect_matches(file, topic);
            file.matches_for = filter_buf_;
        }
        bool any = false;
        for (const auto& topic : file.tree.children)
            any |= draw_node(file, topic, filtering);
        if (!any && filtering)
            ImGui::TextDisabled("No fields match \"%s\".", filter_buf_);
        else if (!any)
            ImGui::TextDisabled("No plottable fields.");
    }
    ImGui::PopID();
}

bool LogBrowserPanel::draw_node(const OpenFile& file, const sl::LogFieldNode& node, bool filtering)
{
    if (filtering && !file.matches.contains(&node))
        return false;

    if (node.field_index >= 0)
    {
        // A field far outside the visible part only takes its space.  The
        // rows next to it are drawn, for the arrow keys; and all of them
        // during a drag, whose source row may be scrolled away.
        const float row_h  = ImGui::GetTextLineHeight();
        const float margin = 4.0f * ImGui::GetTextLineHeightWithSpacing();
        const float y      = ImGui::GetCursorScreenPos().y;
        const float top    = ImGui::GetWindowPos().y;
        if ((y + row_h < top - margin || y > top + ImGui::GetWindowHeight() + margin)
            && !ImGui::GetDragDropPayload())
        {
            ImGui::Dummy(ImVec2(0.0f, row_h));
            return true;
        }
        const auto&         fields = file.reader->fields();
        const sl::LogField& field  = fields[static_cast<size_t>(node.field_index)];

        ImGui::PushID(node.field_index);
        ImGui::TreeNodeEx(node.name.c_str(),
                          ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen
                              | ImGuiTreeNodeFlags_SpanAvailWidth);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            plot_payload({file.id, static_cast<uint32_t>(node.field_index)});
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        {
            ImGui::SetTooltip("%s\ntype: %s%s%s\nsamples: %zu\nDrag onto a plot or double-click",
                              field.full_name().c_str(),
                              field.type.empty() ? "?" : field.type.c_str(),
                              field.unit.empty() ? "" : "\nunit: ",
                              field.unit.c_str(),
                              field.sample_count);
        }
        if (ImGui::BeginDragDropSource())
        {
            LogFieldDragPayload payload;
            payload.file_id     = file.id;
            payload.field_index = static_cast<uint32_t>(node.field_index);
            ImGui::SetDragDropPayload(LOG_FIELD_DRAG_TYPE, &payload, sizeof(payload));
            ImGui::TextUnformatted(visual_order(field.full_name()).c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu", field.sample_count);
        ImGui::PopID();
        return true;
    }

    // Group: open while searching so matches are visible.
    if (filtering)
        ImGui::SetNextItemOpen(true);
    const bool open = ImGui::TreeNodeEx(node.name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
    if (open)
    {
        for (const auto& child : node.children)
            draw_node(file, child, filtering);
        ImGui::TreePop();
    }
    return true;
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::ui::logs
