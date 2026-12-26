#include "binding_resolver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <system_error>

#include <spectra/figure.hpp>

#include "core/data_origin.hpp"
#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "core/state_slots.hpp"
#include "core/stored_samples.hpp"
#include "math/data_transform.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"
#include "ui/data/table_file.hpp"
#include "ui/data/time_axis.hpp"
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
    CsvFormula as_read(data, formula);
    error = as_read.error();
    if (std::none_of(as_read.columns().begin(),
                     as_read.columns().end(),
                     [&](size_t c) { return data.ambiguous_date(c); }))
        return as_read.values();
    const CsvData in_order = csv_with_formula_dates(data, formula, order);
    return CsvFormula(in_order, formula).values();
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
            const bool px4 = ulog_ && binding->scheme == BindingScheme::Ulog;
            if (!px4 && !logs_)
                return unresolved("no log is open in this window");
            {
                BindingResult result =
                    px4 ? ulog_->bind_ulog(binding->source, binding->field, series)
                        : logs_(*binding, series, figure_id, axes_index);
                if (result.status != BindingStatus::Bound || binding->steps.empty())
                    return result;
                std::vector<double> x  = absolute(detail::stored_x(series), series.x_offset());
                std::vector<double> y  = absolute(detail::stored_y(series), series.y_offset());
                const bool          ok = apply_steps(binding->steps, x, y, error);
                if (!ok)
                {
                    x.clear();
                    y.clear();
                }
                set_samples(series, x, y);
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

std::vector<CsvSeries> series_of_csv(std::span<Figure* const> figures, const std::string& path)
{
    const std::string      source = fs::path(path).generic_string();
    std::vector<CsvSeries> found;
    for (Figure* figure : figures)
        for (Axes* axes : axes_with_twins(*figure))
            for (const auto& series : axes->series())
            {
                const auto binding = series ? parse_data_binding(series->data_binding())
                                            : std::optional<DataBinding>{};
                if (binding && binding->scheme == BindingScheme::Csv
                    && same_csv_source(binding->source, source))
                    found.push_back({figure, axes, series.get()});
            }
    return found;
}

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
        const std::string error = CsvFormula(data, binding.x_formula).error();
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

// The csv:// sources of the series on @p axes.
std::vector<std::string> csv_sources(const Axes& axes)
{
    std::vector<std::string> out;
    for (const auto& series : axes.series())
        if (const auto b = series ? parse_data_binding(series->data_binding()) : std::nullopt;
            b && b->scheme == BindingScheme::Csv)
            out.push_back(b->source);
    return out;
}

}   // namespace

CsvReload reload_csv(UndoManager*                   undo,
                     std::span<Figure* const>       figures,
                     const std::string&             path,
                     std::shared_ptr<const CsvData> data)
{
    return replace_csv(undo, figures, path, path, std::move(data));
}

CsvReload replace_csv(UndoManager*                      undo,
                      std::span<Figure* const>          figures,
                      const std::string&                from,
                      const std::string&                to,
                      std::shared_ptr<const CsvData>    data,
                      const CsvData*                    was,
                      const std::vector<std::uint64_t>* only)
{
    CsvReload         result;
    const std::string source  = fs::path(to).generic_string();
    const bool        another = fs::path(from).generic_string() != source;
    auto              found   = series_of_csv(figures, from);
    if (only)
        std::erase_if(found,
                      [&](const CsvSeries& s)
                      { return std::ranges::find(*only, s.series->instance_id()) == only->end(); });
    if (found.empty() || !data || !data->error.empty())
        return result;

    std::vector<Figure*> changed;
    std::vector<Axes*>   axes;
    std::vector<Axes*>   fitted;   // showing all of their data: they go on doing so
    for (const CsvSeries& s : found)
    {
        if (std::find(changed.begin(), changed.end(), s.figure) == changed.end())
            changed.push_back(s.figure);
        if (std::find(axes.begin(), axes.end(), s.axes) != axes.end())
            continue;
        axes.push_back(s.axes);
        if (!view_differs_from_fit(*s.axes))
            fitted.push_back(s.axes);
    }

    const std::string     from_name = fs::path(from).filename().string();
    const std::string     to_name   = fs::path(to).filename().string();
    OneCsvFile            file(to, std::move(data));
    const BindingResolver resolver(nullptr, &file);
    edit_structure(undo,
                   changed,
                   another ? "Replace " + from_name + " with " + to_name : "Reload " + from_name,
                   [&](StructureChange& told)
                   {
                       for (const CsvSeries& s : found)
                       {
                           std::string uri     = s.series->data_binding();
                           auto        binding = *parse_data_binding(uri);
                           const auto  old     = binding.source;
                           if (another)
                           {
                               binding.source = source;
                               if (was)
                                   keep_date_order(binding, *was);
                               uri = format_data_binding(binding);
                           }
                           keep_samples(*s.series);
                           const BindingResult read =
                               resolver.resolve(uri, *s.series, 0, 0, {}, s.axes);
                           if (read.status != BindingStatus::Bound)
                           {
                               ++result.kept;
                               if (result.failed.empty())
                                   result.failed = s.series->label() + ": " + read.message;
                               continue;
                           }
                           told.resampled.push_back(s.series);
                           ++result.series;
                           if (!another)
                               continue;
                           s.series->set_data_binding(uri);
                           s.series->label(csv_label_of_file(s.series->label(),
                                                             binding.field,
                                                             old,
                                                             source,
                                                             csv_sources(*s.axes)));
                       }
                       for (Axes* ax : axes)
                       {
                           if (std::find(fitted.begin(), fitted.end(), ax) != fitted.end())
                               ax->auto_fit();
                           else
                               show_data(*ax, false);
                       }
                   });
    result.other_tables = file.other_tables();
    return result;
}

}   // namespace spectra
