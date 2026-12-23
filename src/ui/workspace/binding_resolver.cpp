#include "binding_resolver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <spectra/series.hpp>
#include <system_error>

#include "core/data_origin.hpp"
#include "data_binding.hpp"
#include "math/data_transform.hpp"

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

void FileCsvBindingProvider::set_file(const std::string& file_name, const std::string& path)
{
    picked_[file_name] = path;
    cache_.erase(path);   // re-read: the user may have picked an updated file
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
            return candidate.string();
    }
    return {};
}

const CsvData& FileCsvBindingProvider::load(const std::string& path)
{
    auto it = cache_.find(path);
    if (it == cache_.end())
        it = cache_.emplace(path, parse_csv(path)).first;
    return it->second;
}

bool FileCsvBindingProvider::ready(const std::string& path)
{
    if (cache_.count(path) != 0)
        return true;
    if (jobs_.count(path) == 0)
    {
        std::error_code ec;
        const auto      size = fs::file_size(path, ec);
        if (ec || size < BACKGROUND_BYTES)
            return true;
        auto job    = std::make_unique<Job>();
        job->result = std::async(std::launch::async,
                                 [path, progress = &job->progress]
                                 { return parse_csv(path, progress); });
        jobs_.emplace(path, std::move(job));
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
    const auto& [path, job] = *jobs_.begin();
    return Loading{path, job->progress.load(std::memory_order_relaxed)};
}

// ─── Transforms ─────────────────────────────────────────────────────────────

void apply_transform_steps(std::span<const LayoutTransformStep> steps,
                           std::vector<float>&                  x,
                           std::vector<float>&                  y,
                           double*                              y_origin)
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
        if (y_origin && *y_origin != 0.0)
        {
            const auto origin = transform.result_origin(*y_origin);
            if (!origin)   // it needs the values themselves
            {
                for (float& v : y)
                    v = static_cast<float>(*y_origin + static_cast<double>(v));
            }
            *y_origin = origin.value_or(0.0);
        }
        std::vector<float> x_out;
        std::vector<float> y_out;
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
    return -1;
}

BindingResult unresolved(std::string msg)
{
    return {BindingStatus::Unresolved, std::move(msg)};
}

}   // namespace

BindingResult BindingResolver::resolve(const std::string&                   uri,
                                       Series&                              series,
                                       FigureId                             figure_id,
                                       uint32_t                             axes_index,
                                       std::span<const LayoutTransformStep> steps) const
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
            auto* line    = dynamic_cast<LineSeries*>(&series);
            auto* scatter = dynamic_cast<ScatterSeries*>(&series);
            if (!line && !scatter)
                return unresolved("only line and scatter series can take CSV data");

            const std::string path = csv_->locate(binding->source);
            if (path.empty())
                return unresolved("file " + binding->source + " not found");
            if (!csv_->ready(path))
                return {BindingStatus::Waiting, "loading " + binding->source};
            const CsvData& data = csv_->load(path);
            if (!data.error.empty())
                return unresolved(binding->source + ": " + data.error);

            const int y_col = find_column(data, binding->field);
            if (y_col < 0)
                return unresolved("no column '" + binding->field + "' in " + binding->source);
            int x_col = -1;
            if (!binding->x_field.empty())
            {
                x_col = find_column(data, binding->x_field);
                if (x_col < 0)
                    return unresolved("no column '" + binding->x_field + "' in " + binding->source);
            }

            std::vector<double> y = data.columns[static_cast<size_t>(y_col)];
            std::vector<double> x;
            if (x_col >= 0)
            {
                // Dates that read both ways: as they were read when it was saved.
                const auto xc    = static_cast<size_t>(x_col);
                const auto order = binding->x_dates == "dmy"   ? CsvDateOrder::DayFirst
                                   : binding->x_dates == "mdy" ? CsvDateOrder::MonthFirst
                                                               : CsvDateOrder::None;
                const bool other = data.ambiguous_date(xc) && order != CsvDateOrder::None
                                   && order != data.date_order(xc);
                x = other ? csv_with_date_order(data, xc, order).columns[xc] : data.columns[xc];
            }
            else
            {
                x.resize(y.size());
                for (size_t i = 0; i < x.size(); ++i)
                    x[i] = static_cast<double>(i);
            }

            const auto set = [&](auto xs, auto ys)
            {
                if (line)
                    line->set_x(xs).set_y(ys);
                else
                    scatter->set_x(xs).set_y(ys);
            };
            if (steps.empty())
            {
                set(std::span<const double>(x), std::span<const double>(y));
            }
            else
            {
                // Transforms work on floats, relative to origins that keep the
                // digits.  The frequencies of an FFT have no origin.
                double             x_origin = detail::choose_data_origin(x);
                double             y_origin = detail::choose_data_origin(y);
                std::vector<float> xs       = detail::to_float_offsets(x, x_origin);
                std::vector<float> ys       = detail::to_float_offsets(y, y_origin);
                apply_transform_steps(steps, xs, ys, &y_origin);
                if (std::any_of(steps.begin(),
                                steps.end(),
                                [](const LayoutTransformStep& s) {
                                    return s.enabled
                                           && s.type == static_cast<int>(TransformType::FFT);
                                }))
                    x_origin = 0.0;
                set(std::span<const float>(xs), std::span<const float>(ys));
                series.x_offset(x_origin);
                series.y_offset(y_origin);
            }
            return {BindingStatus::Bound, std::to_string(y.size()) + " points from " + path};
        }

        case BindingScheme::Ulog:
            if (!ulog_)
                return unresolved("no ULog is open in this window");
            return ulog_->bind_ulog(binding->source, binding->field, series);
    }
    return unresolved("unknown binding");
}

}   // namespace spectra
