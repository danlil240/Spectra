#include "core/stored_samples.hpp"

#include <algorithm>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>
#include <tuple>
#include <type_traits>
#include <limits>
#include <utility>
#include <vector>

#include "core/pending_series_data.hpp"
#include "core/series_columns.hpp"

namespace spectra::detail
{

std::shared_ptr<const void> StoredSamples::share(const Series& s)
{
    const auto keep = [](const auto&... arrays) -> std::shared_ptr<const void>
    { return std::make_shared<std::tuple<decltype(arrays.share())...>>(arrays.share()...); };
    if (const auto* line = dynamic_cast<const LineSeries3D*>(&s))
        return keep(line->x_, line->y_, line->z_);
    if (const auto* cloud = dynamic_cast<const ScatterSeries3D*>(&s))
        return keep(cloud->x_, cloud->y_, cloud->z_);
    if (const auto* surface = dynamic_cast<const SurfaceSeries*>(&s))
        return keep(surface->x_grid_, surface->y_grid_, surface->z_values_);
    if (const auto* mesh = dynamic_cast<const MeshSeries*>(&s))
        return keep(mesh->vertices_, mesh->indices_, mesh->edge_indices_);
    if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
        return keep(stem->x_, stem->y_);
    if (const auto* contour = dynamic_cast<const ContourSeries*>(&s))
        return keep(contour->line_x_, contour->line_y_);
    return nullptr;
}

StreamPosition StoredSamples::position(const Series& s)
{
    const auto of_3d = [](const auto& p) -> StreamPosition
    {
        if (p.x_.first() != p.y_.first() || p.x_.first() != p.z_.first())
            return {};
        // Editions count up: the largest one changes with each of them.
        return {std::max({p.x_.edition(), p.y_.edition(), p.z_.edition()}) + 1, p.x_.first()};
    };
    StreamPosition at;
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        at = stream_position(*line);
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        at = stream_position(*scatter);
    else if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        at = {states->columns_->edition(), states->columns_->x().first_index()};
    else if (const auto* line3d = dynamic_cast<const LineSeries3D*>(&s))
        at = of_3d(*line3d);
    else if (const auto* cloud = dynamic_cast<const ScatterSeries3D*>(&s))
        at = of_3d(*cloud);
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        return position(*chunked);
    // The top bit keeps the two counters apart.
    return at.edition != 0 ? at : StreamPosition{s.change_generation() | (1ULL << 63), 0};
}

static void replace_columns(SeriesColumns&               columns,
                            const StoredSamples::Values& x,
                            const StoredSamples::Values& y)
{
    if (x.doubles.empty())
        columns.set_x(x.floats);
    else
        columns.set_x(x.doubles);
    if (y.doubles.empty())
        columns.set_y(y.floats);
    else
        columns.set_y(y.doubles);
}

template <typename S>
void StoredSamples::set_columns(S& s, const Values& x, const Values& y)
{
    if (s.thread_safe_ && s.pending_)
    {
        const auto queue = [](const Values& v)
        {
            std::vector<double> out(size_of(v));
            for (std::size_t i = 0; i < out.size(); ++i)
                out[i] = value_at(v, i);
            return out;
        };
        s.pending_->replace_stored(queue(x), queue(y));
        return;
    }
    replace_columns(*s.columns_, x, y);
    s.dirty_ = true;
}

template <typename S>
void StoredSamples::append_columns(S& s, const Values& x, const Values& y)
{
    const std::size_t n       = size_of(x);
    const bool        doubles = !x.doubles.empty() || !y.doubles.empty();
    for (std::size_t i = 0; i < n; ++i)
    {
        if (s.thread_safe_ && s.pending_)
            s.pending_->append_stored(value_at(x, i), value_at(y, i));
        else if (doubles)
            s.columns_->append(value_at(x, i), value_at(y, i));
        else
            s.columns_->append(x.floats[i], y.floats[i]);
    }
    if (n > 0 && !(s.thread_safe_ && s.pending_))
        s.dirty_ = true;
}

template <typename S>
bool StoredSamples::set_columns_point(S& s, std::size_t index, double x, double y)
{
    if (index >= s.columns_->point_count())
        return false;
    s.columns_->set_x_at(index, x);
    s.columns_->set_y_at(index, y);
    s.mark_dirty();
    return true;
}

template <typename S>
void StoredSamples::append_columns(S& s, const Values& x, const Values& y, const Values& depth)
{
    if ((s.thread_safe_ && s.pending_) || size_of(depth) != size_of(x))
    {
        append_columns(s, x, y);
        return;
    }
    for (std::size_t i = 0; i < size_of(x); ++i)
        s.columns_->append(value_at(x, i), value_at(y, i), value_at(depth, i));
    if (size_of(x) > 0)
        s.dirty_ = true;
}

void StoredSamples::append(LineSeries& s, const Values& x, const Values& y, const Values& depth)
{
    append_columns(s, x, y, depth);
}

void StoredSamples::append(ScatterSeries& s, const Values& x, const Values& y, const Values& depth)
{
    append_columns(s, x, y, depth);
}

void StoredSamples::set_depth(LineSeries& s, data::Column depth)
{
    s.columns_->set_depth(std::move(depth));
}

void StoredSamples::set_depth(ScatterSeries& s, data::Column depth)
{
    s.columns_->set_depth(std::move(depth));
}

void StoredSamples::set_depth(Series& s, data::Column depth)
{
    if (depth.empty())
        return;
    if (auto* line = dynamic_cast<LineSeries*>(&s))
        set_depth(*line, std::move(depth));
    else if (auto* dots = dynamic_cast<ScatterSeries*>(&s))
        set_depth(*dots, std::move(depth));
}

void StoredSamples::set(LineSeries& s, const Values& x, const Values& y)
{
    set_columns(s, x, y);
}

void StoredSamples::set(ScatterSeries& s, const Values& x, const Values& y)
{
    set_columns(s, x, y);
}

void StoredSamples::set(StateSeries&                   s,
                        const Values&                  x,
                        const Values&                  y,
                        std::vector<std::string>       names,
                        std::span<const std::uint32_t> slots)
{
    replace_columns(*s.columns_, x, y);
    s.set_names(std::move(names), slots);
    s.dirty_ = true;
}

void StoredSamples::share_x(LineSeries& s, const LineSeries& from)
{
    s.columns_->share_x(*from.columns_);
    s.x_offset_ = from.x_offset_;
    s.mark_dirty();
}

void StoredSamples::source_x_offset(Series& s, double offset)
{
    s.x_offset_ = offset;
    s.dirty_    = true;
}

void StoredSamples::append(LineSeries& s, const Values& x, const Values& y)
{
    append_columns(s, x, y);
}

void StoredSamples::append(ScatterSeries& s, const Values& x, const Values& y)
{
    append_columns(s, x, y);
}

void StoredSamples::append(StateSeries&                    s,
                           std::span<const double>         x,
                           std::span<const double>         states,
                           const std::vector<std::string>& names)
{
    static constexpr double UNSEEN = -1.0;
    std::vector<double>     index(names.size(), UNSEEN);   // of the names, in `s`
    for (std::size_t i = 0; i < std::min(x.size(), states.size()); ++i)
    {
        double state = std::numeric_limits<double>::quiet_NaN();
        if (states[i] >= 0.0 && states[i] < static_cast<double>(names.size()))
        {
            const auto n = static_cast<std::size_t>(states[i]);
            if (index[n] == UNSEEN)
                index[n] = s.index_of(names[n]);
            state = index[n];
        }
        s.columns_->append_absolute_x(x[i], state, s.x_offset_);
    }
    s.dirty_ = true;
}

bool StoredSamples::set_point(LineSeries& s, std::size_t index, double x, double y)
{
    return set_columns_point(s, index, x, y);
}

bool StoredSamples::set_point(ScatterSeries& s, std::size_t index, double x, double y)
{
    return set_columns_point(s, index, x, y);
}

StoredSamples::Columns StoredSamples::columns(const LineSeries& s)
{
    return {s.columns_->x(), s.columns_->y()};
}

StoredSamples::Columns StoredSamples::columns(const ScatterSeries& s)
{
    return {s.columns_->x(), s.columns_->y()};
}

StoredSamples::Columns StoredSamples::columns(const StateSeries& s)
{
    return {s.columns_->x(), s.columns_->y()};
}

StoredSamples::Lent<float> StoredSamples::values(const ImageSeries& s)
{
    return s.values_.share();
}

StoredSamples::Lent<float> StoredSamples::values(const ContourSeries& s)
{
    return s.z_.share();
}

StoredSamples::Lent3D StoredSamples::points(const LineSeries3D& s)
{
    return {s.x_.share(), s.y_.share(), s.z_.share()};
}

StoredSamples::Lent3D StoredSamples::points(const ScatterSeries3D& s)
{
    return {s.x_.share(), s.y_.share(), s.z_.share()};
}

StoredSamples::Lent3D StoredSamples::points(const SurfaceSeries& s)
{
    return {s.x_grid_.share(), s.y_grid_.share(), s.z_values_.share()};
}

Coordinates::Shared StoredSamples::vertices(const MeshSeries& s)
{
    return s.vertices_.share();
}

StoredSamples::Lent<std::uint32_t> StoredSamples::indices(const MeshSeries& s)
{
    return s.indices_.share();
}

SampleCopy::SampleCopy(std::vector<double> values)
{
    if (std::all_of(values.begin(), values.end(), data::fits_float))
        floats.assign(values.begin(), values.end());
    else
        doubles = std::move(values);
}

data::Column column_of(const data::SampleView& v, double offset)
{
    data::Column out;
    v.for_each_run(0,
                   v.size(),
                   [&](auto run, std::size_t)
                   {
                       if (offset == 0.0)
                       {
                           out.append(run);
                           return;
                       }
                       for (const auto value : run)
                           out.push_back(offset + static_cast<double>(value));
                   });
    return out;
}

data::Column column_of(const StoredSamples::Values& v)
{
    data::Column out;
    if (v.doubles.empty())
        out.assign(v.floats);
    else
        out.assign(v.doubles);
    return out;
}

SampleCopy::SampleCopy(const data::SampleView& v)
{
    bool exact = true;
    if (v.has_doubles())
        v.for_each_run(0,
                       v.size(),
                       [&exact](auto run, std::size_t)
                       { exact = exact && std::all_of(run.begin(), run.end(), data::fits_float); });
    const auto copy = [&v](auto& out)
    {
        out.reserve(v.size());
        v.for_each_run(
            0,
            v.size(),
            [&out](auto run, std::size_t)
            {
                for (const auto value : run)
                    out.push_back(static_cast<std::decay_t<decltype(out)>::value_type>(value));
            });
    };
    if (exact)
        copy(floats);
    else
        copy(doubles);
}

data::SampleView stored_x(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return x_samples(*line);
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return x_samples(*scatter);
    return {};
}

data::SampleView stored_y(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return y_samples(*line);
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return y_samples(*scatter);
    return {};
}

}   // namespace spectra::detail
