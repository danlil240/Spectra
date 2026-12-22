#include "core/stored_samples.hpp"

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

}   // namespace spectra::detail
