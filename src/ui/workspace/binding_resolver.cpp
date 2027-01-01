#include "binding_resolver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <set>
#include <spectra/series.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <system_error>

#include <spectra/figure.hpp>

#include "core/data_origin.hpp"
#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "core/series_columns.hpp"
#include "core/state_slots.hpp"
#include "core/stored_samples.hpp"
#include "core/x_unit.hpp"
#include "math/data_transform.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"
#include "ui/data/table_file.hpp"
#include "ui/data/time_align.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/data/xy_plot.hpp"
#include "ui/overlay/offview_hint.hpp"

namespace spectra
{

namespace fs = std::filesystem;

// ─── FileCsvBindingProvider ─────────────────────────────────────────────────

void FileCsvBindingProvider::add_search_dir(const std::string& dir)
{
    if (dir.empty())
        return;
    for (const auto& d : dirs_)
    {
        if (d == dir)
            return;
    }
    dirs_.push_back(dir);
}

void FileCsvBindingProvider::search_first(const std::vector<std::string>& dirs)
{
    std::vector<std::string> earlier;
    earlier.swap(dirs_);
    for (const auto& dir : dirs)
        add_search_dir(dir);
    for (const auto& dir : earlier)
        add_search_dir(dir);
    for (auto& [name, path] : picked_)
        picked_earlier_[name] = std::move(path);
    picked_.clear();
}

void FileCsvBindingProvider::set_file(const std::string& file_name, const std::string& path)
{
    picked_[file_name] = path;
    // Read again: the user may have picked an updated file.
    std::erase_if(cache_, [&](const auto& entry) { return entry.first.first == path; });
}

std::string FileCsvBindingProvider::locate(const std::string& file_name)
{
    std::error_code ec;
    if (auto it = picked_.find(file_name);
        it != picked_.end() && fs::is_regular_file(it->second, ec))
        return it->second;

    const fs::path name(file_name);
    if (name.is_absolute())
        return fs::is_regular_file(name, ec) ? name.string() : std::string{};

    for (const auto& dir : dirs_)
    {
        const fs::path candidate = fs::path(dir) / name;
        if (fs::is_regular_file(candidate, ec))
            return (name.has_parent_path() ? candidate.lexically_normal() : candidate).string();
    }
    if (auto it = picked_earlier_.find(file_name);
        it != picked_earlier_.end() && fs::is_regular_file(it->second, ec))
        return it->second;
    return {};
}

const CsvData& FileCsvBindingProvider::load(const std::string& path, const CsvOptions& options)
{
    const Key key(path, csv_options_text(options));
    auto      it = cache_.find(key);
    if (it == cache_.end())
        it = cache_.emplace(key, parse_csv(path, nullptr, nullptr, options)).first;
    return it->second;
}

bool FileCsvBindingProvider::ready(const std::string& path, const CsvOptions& options)
{
    const Key key(path, csv_options_text(options));
    if (cache_.count(key) != 0)
        return true;
    if (jobs_.count(key) == 0)
    {
        if (table_work_bytes(path) < BACKGROUND_BYTES)
            return true;
        auto job    = std::make_unique<Job>();
        job->result = std::async(std::launch::async,
                                 [path, options, progress = &job->progress]
                                 { return parse_csv(path, progress, nullptr, options); });
        jobs_.emplace(key, std::move(job));
    }
    return false;
}

bool FileCsvBindingProvider::poll()
{
    bool finished = false;
    for (auto it = jobs_.begin(); it != jobs_.end();)
    {
        if (it->second->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            ++it;
            continue;
        }
        cache_.insert_or_assign(it->first, it->second->result.get());
        it       = jobs_.erase(it);
        finished = true;
    }
    return finished;
}

std::optional<FileCsvBindingProvider::Loading> FileCsvBindingProvider::loading() const
{
    if (jobs_.empty())
        return std::nullopt;
    const auto& [key, job] = *jobs_.begin();
    return Loading{key.first, job->progress.load(std::memory_order_relaxed)};
}

// ─── Transforms ─────────────────────────────────────────────────────────────

void apply_transform_steps(std::span<const LayoutTransformStep> steps,
                           std::vector<double>&                 x,
                           std::vector<double>&                 y)
{
    for (const auto& step : steps)
    {
        if (!step.enabled || step.type < 0 || step.type >= static_cast<int>(TransformType::Custom))
            continue;
        const auto      type = static_cast<TransformType>(step.type);
        TransformParams params;
        switch (type)
        {
            case TransformType::Scale:
                params.scale_factor = step.param;
                break;
            case TransformType::Offset:
                params.offset_value = step.param;
                break;
            case TransformType::Clamp:
                params.clamp_min = -std::fabs(step.param);
                params.clamp_max = std::fabs(step.param);
                break;
            case TransformType::FFT:
                params.fft_sample_rate = step.param;
                break;
            default:
                break;
        }
        const DataTransform transform(type, params);
        std::vector<double> x_out;
        std::vector<double> y_out;
        transform.apply_y(x, y, x_out, y_out);
        x = std::move(x_out);
        y = std::move(y_out);
    }
}

// ─── BindingResolver ────────────────────────────────────────────────────────

namespace
{

int find_column(const CsvData& data, const std::string& name)
{
    for (size_t c = 0; c < data.headers.size() && c < data.columns.size(); ++c)
    {
        if (data.headers[c] == name)
            return static_cast<int>(c);
    }
    // "Column 1" is what a column without a header is called.
    for (size_t c = 0; c < data.columns.size(); ++c)
    {
        if (data.header(c) == name)
            return static_cast<int>(c);
    }
    const size_t before = data.column_before_names(name);
    return before < data.columns.size() ? static_cast<int>(before) : -1;
}

BindingResult unresolved(std::string msg, std::string file = {})
{
    return {BindingStatus::Unresolved, std::move(msg), std::move(file)};
}

// The x values that `formula` gives, with the dates it reads in `order`.
std::vector<double> computed_x(const CsvData&     data,
                               const std::string& formula,
                               CsvDateOrder       order,
                               std::string&       error)
{
    CsvFormula as_read(data, formula, CsvNewWord::MayCome);
    error = as_read.error();
    if (std::none_of(as_read.columns().begin(),
                     as_read.columns().end(),
                     [&](size_t c) { return data.ambiguous_date(c); }))
        return as_read.values();
    const CsvData in_order = csv_with_formula_dates(data, formula, order);
    return CsvFormula(in_order, formula, CsvNewWord::MayCome).values();
}

std::vector<double> absolute(const data::SampleView& stored, double offset)
{
    std::vector<double> out(stored.size());
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = offset + stored[i];
    return out;
}

}   // namespace

void set_samples(Series& series, std::span<const double> x, std::span<const double> y)
{
    if (auto* line = dynamic_cast<LineSeries*>(&series))
        line->set_x(x).set_y(y);
    else if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
        scatter->set_x(x).set_y(y);
}

std::string csv_binding_samples(const CsvData&       data,
                                const DataBinding&   binding,
                                const Axes*          axes,
                                std::vector<double>& x,
                                std::vector<double>& y,
                                bool                 states)
{
    const std::string name(csv_file_name(binding.source));
    const int         y_col = find_column(data, binding.field);
    if (y_col < 0)
        return "no column '" + binding.field + "' in " + name;
    int x_col = -1;
    if (!binding.x_field.empty())
    {
        x_col = find_column(data, binding.x_field);
        if (x_col < 0)
            return "no column '" + binding.x_field + "' in " + name;
        if (data.holds_words(static_cast<size_t>(x_col)))
            return "column '" + binding.x_field + "' in " + name + " holds text, no x values";
    }
    const auto y_index = static_cast<size_t>(y_col);
    if (data.holds_words(y_index) && !(states && data.has_states(y_index)))
        return "column '" + binding.field + "' in " + name
               + (states ? ": " + data.blocked_reason(y_index) : " holds text, no numbers");

    y = data.columns[y_index];
    // Dates that read both ways: as they were read when it was saved.
    const auto order = binding.x_dates == "dmy"   ? CsvDateOrder::DayFirst
                       : binding.x_dates == "mdy" ? CsvDateOrder::MonthFirst
                                                  : CsvDateOrder::None;
    if (!binding.x_formula.empty())
    {
        std::string error;
        x = computed_x(data, binding.x_formula, order, error);
        if (!error.empty())
            return "X in " + name + ": " + error;
        if (axes)
            to_axis_time(*axes, x);
    }
    else if (x_col >= 0)
    {
        const auto xc = static_cast<size_t>(x_col);
        const bool other =
            data.ambiguous_date(xc) && order != CsvDateOrder::None && order != data.date_order(xc);
        x = other ? csv_with_date_order(data, xc, order).columns[xc] : data.columns[xc];
        if (axes)
            to_axis_time(*axes, x);
    }
    else
    {
        x.resize(y.size());
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = static_cast<double>(data.rows_before + i);
    }
    return {};
}

const std::vector<std::string>* csv_binding_words(const CsvData& data, const DataBinding& binding)
{
    const int column = find_column(data, binding.field);
    return column >= 0 && data.has_states(static_cast<size_t>(column))
               ? &data.column_words[static_cast<size_t>(column)]
               : nullptr;
}

BindingResult BindingResolver::resolve(const std::string&                   uri,
                                       Series&                              series,
                                       FigureId                             figure_id,
                                       uint32_t                             axes_index,
                                       std::span<const LayoutTransformStep> steps,
                                       const Axes*                          axes) const
{
    if (addons_)
    {
        const std::string_view scheme = std::string_view(uri).substr(0, uri.find("://"));
        const auto             it     = addons_->find(scheme);
        if (it != addons_->end() && it->second)
            return it->second(uri, series, figure_id, axes_index);
    }
    std::string error;
    const auto  binding = parse_data_binding(uri, &error);
    if (!binding)
        return unresolved(error);

    switch (binding->scheme)
    {
        case BindingScheme::Topic:
        {
            if (!topics_)
                return unresolved("no topic connection in this window");
            switch (topics_->bind_topic(binding->source, figure_id, axes_index, series))
            {
                case TopicBindingProvider::Result::Subscribed:
                    return {BindingStatus::Bound, "subscribed to " + binding->source};
                case TopicBindingProvider::Result::Pending:
                    return {BindingStatus::Waiting, "waiting for topic " + binding->source};
                case TopicBindingProvider::Result::Unavailable:
                    break;
            }
            return unresolved("could not subscribe to topic " + binding->source);
        }

        case BindingScheme::Csv:
        {
            if (!csv_)
                return unresolved("CSV files cannot be opened here");
            auto* const states = dynamic_cast<StateSeries*>(&series);
            if (!states && !dynamic_cast<LineSeries*>(&series)
                && !dynamic_cast<ScatterSeries*>(&series))
                return unresolved("only line, scatter and state series can take CSV data");

            const std::string path = csv_->locate(binding->source);
            if (path.empty())
                return unresolved("file " + binding->source + " not found");
            const std::string name(csv_file_name(binding->source));
            const CsvOptions  options = csv_options_from_text(binding->read);
            if (!csv_->ready(path, options))
                return {BindingStatus::Waiting, "loading " + name, path};
            const CsvData& data = csv_->load(path, options);
            if (!data.error.empty())
                return unresolved(name + ": " + data.error, path);

            std::vector<double> x;
            std::vector<double> y;
            error = csv_binding_samples(data, *binding, axes, x, y, states != nullptr);
            if (!error.empty())
                return unresolved(error, path);

            const std::size_t rows = y.size();
            if (states)
            {
                if (const auto* words = csv_binding_words(data, *binding))
                {
                    states->set_data(x, y, *words);
                }
                else if (auto numbers = detail::number_states(SampleChunk({}, y),
                                                              0.0,
                                                              StateSeries::MAX_PLOTTED_STATES))
                {
                    states->set_data(x, numbers->indices, std::move(numbers->names));
                }
                else
                {
                    return unresolved("column '" + binding->field + "' in " + name + ": "
                                          + states_blocked_reason(SampleChunk({}, y)),
                                      path);
                }
                return {BindingStatus::Bound, std::to_string(rows) + " points from " + path, path};
            }
            apply_transform_steps(steps, x, y);
            if (!apply_steps(binding->steps, x, y, error))
                return unresolved(error, path);
            set_samples(series, x, y);
            return {BindingStatus::Bound, std::to_string(rows) + " points from " + path, path};
        }

        case BindingScheme::Ulog:
        case BindingScheme::Log:
        {
            // An add-on reads fields over time only.
            const bool px4 = ulog_ && binding->scheme == BindingScheme::Ulog
                             && binding->x_source.empty() && binding->z_field.empty();
            if (!px4 && !logs_)
                return unresolved("no log is open in this window");
            {
                BindingResult result = px4 ? ulog_->bind_ulog_of(binding->file,
                                                                 binding->source,
                                                                 binding->field,
                                                                 series)
                                           : logs_(*binding, series, figure_id, axes_index);
                // An add-on fills lines only.
                if (px4 && logs_ && result.status != BindingStatus::Bound
                    && !dynamic_cast<const LineSeries*>(&series))
                    result = logs_(*binding, series, figure_id, axes_index);
                if (result.status != BindingStatus::Bound || binding->steps.empty())
                    return result;
                std::vector<double> x     = absolute(detail::stored_x(series),
                                                 detail::StoredSamples::source_x_offset(series));
                std::vector<double> y     = absolute(detail::stored_y(series), series.y_offset());
                const auto          depth = detail::column_of(depth_samples(series));
                const auto          was   = x;
                const bool          ok    = apply_steps(binding->steps, x, y, error);
                if (!ok)
                {
                    x.clear();
                    y.clear();
                }
                set_samples(series, x, y);
                // Steps change the values; the points stay unless their x is another.
                if (same_samples(data::SampleView(std::span<const double>(was)),
                                 data::SampleView(std::span<const double>(x))))
                    detail::StoredSamples::set_depth(series, depth);
                return ok ? result : unresolved(error);
            }
        }
    }
    return unresolved("unknown binding");
}

// ─── A file read again ──────────────────────────────────────────────────────

namespace
{

// One file, whose contents are at hand.
class OneCsvFile final : public CsvBindingProvider
{
   public:
    OneCsvFile(std::string path, std::shared_ptr<const CsvData> data)
        : path_(std::move(path)), data_(std::move(data))
    {
    }

    std::string    locate(const std::string&) override { return path_; }
    const CsvData& load(const std::string& path, const CsvOptions& options) override
    {
        if (options == data_->options)
            return *data_;
        auto& other = read_other_ways_[csv_options_text(options)];
        if (!other)
            other = std::make_shared<const CsvData>(parse_csv(path, nullptr, nullptr, options));
        return *other;
    }
    std::vector<std::shared_ptr<const CsvData>> other_tables() const
    {
        std::vector<std::shared_ptr<const CsvData>> out;
        for (const auto& [options, table] : read_other_ways_)
            if (table->error.empty() && table->options.table != data_->options.table
                && std::ranges::none_of(out,
                                        [&](const auto& t)
                                        { return t->options.table == table->options.table; }))
                out.push_back(table);
        return out;
    }

   private:
    std::string                                           path_;
    std::shared_ptr<const CsvData>                        data_;
    std::map<std::string, std::shared_ptr<const CsvData>> read_other_ways_;
};

struct CsvSeries
{
    Figure* figure;
    Axes*   axes;
    Series* series;
};

// Those with a binding that @p wanted(binding, series) takes.
template <typename Wanted>
std::vector<CsvSeries> bound_series(std::span<Figure* const> figures, const Wanted& wanted)
{
    std::vector<CsvSeries> found;
    for (Figure* figure : figures)
        for (Axes* axes : axes_with_twins(*figure))
            for (const auto& series : axes->series())
            {
                auto binding = series ? parse_data_binding(series->data_binding())
                                      : std::optional<DataBinding>{};
                if (binding && wanted(*binding, *series))
                    found.push_back({figure, axes, series.get()});
            }
    return found;
}

std::vector<CsvSeries> series_of_csv(std::span<Figure* const> figures, const std::string& path)
{
    const std::string source = fs::path(path).generic_string();
    return bound_series(figures,
                        [&](DataBinding& binding, const Series&)
                        {
                            if (binding.scheme == BindingScheme::Csv)   // by hand: C:\runs
                                binding.source = fs::path(binding.source).generic_string();
                            return reads_file(binding, source);
                        });
}

bool among(const std::vector<std::uint64_t>& ids, const Series& series)
{
    return std::ranges::find(ids, series.instance_id()) != ids.end();
}

CsvReload replace_found(UndoManager*                   undo,
                        std::span<Figure* const>       figures,
                        const std::vector<CsvSeries>&  found,
                        const std::string&             from,
                        const std::string&             to,
                        std::shared_ptr<const CsvData> data,
                        const CsvData*                 was);

}   // namespace

void show_data(Axes& axes, bool fit_view)
{
    Axes* ax = &axes;
    if (ax->autoscale_mode() == AutoscaleMode::Manual || !offview::find(*ax).any_series)
        return;
    if (fit_view)
    {
        ax->auto_fit();
        return;
    }
    const auto in_view = [](const Axes* a) { return offview::find(*a).any_in_view; };
    if (in_view(ax))
        return;
    std::vector<Axes*> linked = ax->shared_x_axes();
    const bool         keep_x = std::ranges::any_of(linked, in_view);
    if (keep_x)
        linked.clear();
    linked.push_back(ax);
    // Other values at the same time: the time range stays.
    for (Axes* a : linked)
        a->clear_ylim();
    if (!keep_x && std::ranges::none_of(linked, in_view))
        ax->clear_xlim();
}

std::string csv_read_options(std::span<Figure* const> figures, const std::string& path)
{
    const auto found = series_of_csv(figures, path);
    return found.empty() ? std::string()
                         : parse_data_binding(found.front().series->data_binding())->read;
}

size_t count_csv_series(std::span<Figure* const> figures, const std::string& path)
{
    return series_of_csv(figures, path).size();
}

std::vector<std::uint64_t> csv_series_ids(std::span<Figure* const> figures, const std::string& path)
{
    std::vector<std::uint64_t> out;
    for (const CsvSeries& s : series_of_csv(figures, path))
        out.push_back(s.series->instance_id());
    return out;
}

std::string missing_in_csv(const CsvData& data, const DataBinding& binding)
{
    const auto missing = [&](const std::string& column)
    { return find_column(data, column) < 0 ? "no column '" + column + "'" : std::string(); };
    if (std::string y = missing(binding.field); !y.empty())
        return y;
    if (!binding.x_formula.empty())
    {
        const std::string error = CsvFormula(data, binding.x_formula, CsvNewWord::MayCome).error();
        return error.empty() ? error : "X: " + error;
    }
    return binding.x_field.empty() ? std::string() : missing(binding.x_field);
}

namespace
{

// The order of the dates of @p binding's x column, for a file in which they can
// be read either way, when the file @p was settled it.
void keep_date_order(DataBinding& binding, const CsvData& was)
{
    const int x_col = binding.x_field.empty() ? -1 : find_column(was, binding.x_field);
    if (x_col < 0 || !binding.x_dates.empty())
        return;
    const CsvDateOrder order = was.date_order(static_cast<size_t>(x_col));
    if (order != CsvDateOrder::None)
        binding.x_dates = order == CsvDateOrder::DayFirst ? "dmy" : "mdy";
}

// @p series shows another file from now on: its time shift goes, to @p was as text, and it
// gets that of the other file.
void drop_time_shift(std::span<Figure* const> figures, Axes& axes, Series& series, std::string& was)
{
    if (was.empty() && series.time_shift() != 0.0)
        was = time_shift_text(series.time_shift(), shift_unit(axes));
    series.time_shift(0.0);
    take_shift_of_file(figures, axes, series);
}

// The files of the series on @p axes.
std::vector<std::string> sources_on(const Axes& axes)
{
    std::vector<std::string> out;
    for (const auto& series : axes.series())
        if (const auto b = series ? parse_data_binding(series->data_binding()) : std::nullopt;
            b && !binding_file(*b).empty())
            out.push_back(binding_file(*b));
    return out;
}

// Plots that show the time from the start of a recording (Axes::xaxis_time_origin()) and
// have no other curves than those of @p found, which are of another one now, and @p computed
// from them: they count from its start.
void count_from_start(const std::vector<CsvSeries>&     found,
                      const std::vector<ComputedCurve>& computed)
{
    using Stored = detail::StoredSamples;
    std::vector<Axes*> plots;
    std::vector<Axes*> axes;
    for (const CsvSeries& f : found)
        axes.push_back(f.axes);
    for (const ComputedCurve& c : computed)
        axes.push_back(c.axes);
    const auto only_found = [&](const Axes& axes)
    {
        return std::ranges::all_of(
            axes.series(),
            [&](const auto& s)
            {
                return !s || s->is_reference_line() || times_of(*s).empty()
                       || std::ranges::find(found, s.get(), &CsvSeries::series) != found.end()
                       || std::ranges::find(computed, s.get(), &ComputedCurve::series)
                              != computed.end();
            });
    };
    for (Axes* ax : axes)
    {
        const std::vector<Axes*>& linked = ax->shared_x_axes();
        if (!ax->is_twin() && !ax->twin() && !ax->xaxis_datetime() && !shows_xy(*ax)
            && std::ranges::find(plots, ax) == plots.end() && only_found(*ax)
            && std::ranges::all_of(linked, [&](const Axes* a) { return only_found(*a); }))
            plots.push_back(ax);
    }
    const auto on_plots = [&](const CsvSeries& f)
    { return std::ranges::find(plots, f.axes) != plots.end(); };
    double first = std::numeric_limits<double>::infinity();
    for (const CsvSeries& f : found)
        if (const auto x = align::first_x(*f.series); x && on_plots(f))
            first = std::min(first, *x - f.series->time_shift() + f.axes->xaxis_time_origin());
    const double origin = std::isfinite(first) && first >= EPOCH_SECONDS_MIN ? first : 0.0;
    for (const CsvSeries& f : found)
        if (on_plots(f))
            Stored::source_x_offset(
                *f.series,
                Stored::source_x_offset(*f.series) + (f.axes->xaxis_time_origin() - origin));
    for (Axes* ax : plots)
        ax->xaxis_time_origin(origin);
}

// Gives the series of @p found the data of the file @p to, as one undo step: @p read fills
// one from the binding that @p rebind made of its own.
CsvReload replace_data(UndoManager*                             undo,
                       std::span<Figure* const>                 figures,
                       const std::vector<CsvSeries>&            found,
                       const std::string&                       from,
                       const std::string&                       to,
                       const ReadSeriesFn&                      read,
                       const std::function<void(DataBinding&)>& rebind);

}   // namespace

CsvReload reload_csv(UndoManager*                      undo,
                     std::span<Figure* const>          figures,
                     const std::string&                path,
                     std::shared_ptr<const CsvData>    data,
                     const std::vector<std::uint64_t>* only)
{
    const auto found =
        only
            ? bound_series(figures,
                           [&](const DataBinding& binding, const Series& series)
                           { return binding.scheme == BindingScheme::Csv && among(*only, series); })
            : series_of_csv(figures, path);
    return replace_found(undo, figures, found, path, path, std::move(data), nullptr);
}

CsvReload replace_csv(UndoManager*                      undo,
                      std::span<Figure* const>          figures,
                      const std::string&                from,
                      const std::string&                to,
                      std::shared_ptr<const CsvData>    data,
                      const CsvData*                    was,
                      const std::vector<std::uint64_t>* only)
{
    auto found = series_of_csv(figures, from);
    if (only)
        std::erase_if(found, [&](const CsvSeries& s) { return !among(*only, *s.series); });
    return replace_found(undo, figures, found, from, to, std::move(data), was);
}

namespace
{

CsvReload replace_found(UndoManager*                   undo,
                        std::span<Figure* const>       figures,
                        const std::vector<CsvSeries>&  found,
                        const std::string&             from,
                        const std::string&             to,
                        std::shared_ptr<const CsvData> data,
                        const CsvData*                 was)
{
    if (found.empty() || !data || !data->error.empty())
        return {};
    OneCsvFile            file(to, std::move(data));
    const BindingResolver resolver(nullptr, &file);
    CsvReload             result = replace_data(
        undo,
        figures,
        found,
        from,
        to,
        [&](const std::string& uri, Series& series, Axes& axes)
        { return resolver.resolve(uri, series, 0, 0, {}, &axes); },
        [&](DataBinding& binding)
        {
            binding.source = fs::path(to).generic_string();
            if (was)
                keep_date_order(binding, *was);
        });
    result.other_tables = file.other_tables();
    return result;
}

}   // namespace

std::string first_names(const std::vector<std::string>& names)
{
    constexpr size_t MOST = 6;
    std::string      out;
    for (size_t i = 0; i < names.size() && i < MOST; ++i)
        out += (i ? ", " : "") + names[i];
    if (names.size() > MOST)
        out += " and " + std::to_string(names.size() - MOST) + " more";
    return out;
}

std::string not_updated_text(const std::vector<std::string>& names)
{
    return names.empty() ? std::string() : "\nNot updated: " + first_names(names);
}

std::vector<const Series*> curves_of_no_file(std::span<Figure* const> figures)
{
    std::vector<const Series*> out;
    for (const Figure* figure : figures)
        figure->for_each_axes(
            [&](const AxesBase* axes)
            {
                for (const auto& s : axes->series())
                    if (s && s->data_binding().empty() && !s->is_reference_line()
                        && s->show_in_legend() && !dynamic_cast<const ShapeSeries*>(s.get())
                        && !dynamic_cast<const ShapeSeries3D*>(s.get()))
                        out.push_back(s.get());
            });
    return out;
}

std::string curve_name(const Series& series)
{
    return series.label().empty() ? "(no name)" : series.label();
}

CsvReload replace_log_curves(UndoManager*             undo,
                             std::span<Figure* const> figures,
                             const std::string&       from,
                             const std::string&       to,
                             const ReadSeriesFn&      read)
{
    return replace_data(undo,
                        figures,
                        series_of_csv(figures, from),
                        from,
                        to,
                        read,
                        [&](DataBinding& binding)
                        { binding.file = fs::path(to).generic_string(); });
}

namespace
{

CsvReload replace_data(UndoManager*                             undo,
                       std::span<Figure* const>                 figures,
                       const std::vector<CsvSeries>&            found,
                       const std::string&                       from,
                       const std::string&                       to,
                       const ReadSeriesFn&                      read,
                       const std::function<void(DataBinding&)>& rebind)
{
    CsvReload            result;
    const bool           another = fs::path(from).generic_string() != fs::path(to).generic_string();
    bool                 from_log = false;
    std::vector<Figure*> changed;
    std::vector<Axes*>   axes;
    std::vector<Axes*>   fitted;   // showing all of their data: they go on doing so
    const auto           will_change = [&](Figure* figure, Axes* ax)
    {
        if (std::find(changed.begin(), changed.end(), figure) == changed.end())
            changed.push_back(figure);
        if (std::find(axes.begin(), axes.end(), ax) != axes.end())
            return;
        axes.push_back(ax);
        if (!view_differs_from_fit(*ax))
            fitted.push_back(ax);
    };
    std::set<const Series*> with_computed;
    for (const CsvSeries& s : found)
    {
        will_change(s.figure, s.axes);
        with_computed.insert(s.series);
    }
    const std::vector<Figure*> of_file = changed;
    for (const ComputedCurve& c : computed_curves(figures))
        if (c.reads(with_computed))
        {
            will_change(c.figure, c.axes);
            with_computed.insert(c.series);
        }

    const std::string from_name = from.empty() ? "the log" : fs::path(from).filename().string();
    const std::string to_name   = fs::path(to).filename().string();
    edit_structure(
        undo,
        changed,
        another ? "Replace " + from_name + " with " + to_name : "Reload " + from_name,
        [&](StructureChange& told)
        {
            for (const CsvSeries& s : found)
            {
                std::string uri     = s.series->data_binding();
                auto        binding = *parse_data_binding(uri);
                const auto  old     = binding_file(binding);
                from_log            = binding.scheme != BindingScheme::Csv;
                if (another)
                {
                    rebind(binding);
                    uri = format_data_binding(binding);
                }
                keep_samples(*s.series);
                const BindingResult got = read(uri, *s.series, *s.axes);
                if (got.status != BindingStatus::Bound)
                {
                    ++result.kept;
                    if (const std::string name = binding_field(binding); !got.no_field)
                    {
                        if (result.failed.empty())
                            result.failed = s.series->label() + ": " + got.message;
                    }
                    else if (std::ranges::find(result.missing, name) == result.missing.end())
                        result.missing.push_back(name);
                    continue;
                }
                told.resampled.push_back(s.series);
                ++result.series;
                if (!another)
                    continue;
                s.series->set_data_binding(uri);
                drop_time_shift(figures, *s.axes, *s.series, result.shift);
                s.series->label(csv_label_of_file(
                    s.series->label(),
                    from_log ? label_without_file(s.series->label(), old) : binding.field,
                    old,
                    binding_file(binding),
                    sources_on(*s.axes)));
            }
            const auto due = curves_to_compute(computed_curves(figures),
                                               {told.resampled.begin(), told.resampled.end()});
            if (another && result.kept == 0 && from_log)
                count_from_start(found, due);
            for (const ComputedCurve& c : due)
            {
                keep_samples(*c.series);
                const ComputedInputs inputs = computed_inputs(c);
                set_computed(*c.series, inputs, compute_samples(inputs));
                told.resampled.push_back(c.series);
                result.computed.push_back(c.series);
            }
            for (Axes* ax : axes)
            {
                if (std::find(fitted.begin(), fitted.end(), ax) != fitted.end())
                    ax->auto_fit();
                else
                    show_data(*ax, false);
            }
        });
    if (result.series > 0)
        for (const Series* s : curves_of_no_file(of_file))
            if (std::ranges::find(result.computed, s) == result.computed.end())
                result.not_updated.push_back(curve_name(*s));
    return result;
}

}   // namespace

}   // namespace spectra
