#include "core/stored_samples.hpp"

#include <algorithm>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/pending_series_data.hpp"
#include "core/series_columns.hpp"

namespace spectra::detail
{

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
    if (x.doubles.empty())
        s.columns_->set_x(x.floats);
    else
        s.columns_->set_x(x.doubles);
    if (y.doubles.empty())
        s.columns_->set_y(y.floats);
    else
        s.columns_->set_y(y.doubles);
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

void StoredSamples::set(LineSeries& s, const Values& x, const Values& y)
{
    set_columns(s, x, y);
}

void StoredSamples::set(ScatterSeries& s, const Values& x, const Values& y)
{
    set_columns(s, x, y);
}

void StoredSamples::append(LineSeries& s, const Values& x, const Values& y)
{
    append_columns(s, x, y);
}

void StoredSamples::append(ScatterSeries& s, const Values& x, const Values& y)
{
    append_columns(s, x, y);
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
