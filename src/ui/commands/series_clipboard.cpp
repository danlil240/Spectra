#include "series_clipboard.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "../workspace/series_color_source.hpp"
#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"

namespace spectra
{

namespace
{

using detail::SampleCopy;
using detail::StoredSamples;

void take_samples(SeriesSnapshot& snap, const Series& series)
{
    SampleCopy x(detail::stored_x(series));
    SampleCopy y(detail::stored_y(series));
    snap.x_data    = std::move(x.floats);
    snap.x_doubles = std::move(x.doubles);
    snap.y_data    = std::move(y.floats);
    snap.y_doubles = std::move(y.doubles);
}

template <class S>
S& with_samples(S& s, const SeriesSnapshot& snap)
{
    StoredSamples::set(s,
                       {.floats = snap.x_data, .doubles = snap.x_doubles},
                       {.floats = snap.y_data, .doubles = snap.y_doubles});
    return s;
}

// The samples of a 3D series, which are absolute.
template <class S>
void take_samples_3d(SeriesSnapshot& snap, const S& series)
{
    SampleCopy x(series.x_samples());
    SampleCopy y(series.y_samples());
    SampleCopy z(series.z_samples());
    snap.x_data    = std::move(x.floats);
    snap.x_doubles = std::move(x.doubles);
    snap.y_data    = std::move(y.floats);
    snap.y_doubles = std::move(y.doubles);
    snap.z_data    = std::move(z.floats);
    snap.z_doubles = std::move(z.doubles);
}

// Gives a 3D series the samples; those of a 2D one are on the plane z = 0.
template <class S>
S& with_samples_3d(S& s, const SeriesSnapshot& snap)
{
    const auto absolute =
        [](const std::vector<float>& floats, const std::vector<double>& doubles, double offset)
    {
        std::vector<double> out = doubles;
        if (doubles.empty())
            out.assign(floats.begin(), floats.end());
        for (double& v : out)
            v += offset;
        return out;
    };
    const auto x = absolute(snap.x_data, snap.x_doubles, snap.x_offset);
    const auto y = absolute(snap.y_data, snap.y_doubles, snap.y_offset);
    auto       z = absolute(snap.z_data, snap.z_doubles, 0.0);
    if (snap.is_2d())
        z.assign(x.size(), 0.0);
    s.set_x(x).set_y(y).set_z(z);
    return s;
}

}   // namespace

SeriesSnapshot SeriesClipboard::snapshot(const Series& series)
{
    SeriesSnapshot snap;
    snap.label = series.label();
    snap.color = series.color();
    // Keep where the colour comes from, so a pasted palette / format-letter
    // colour keeps following the theme instead of freezing its current RGB.
    snap.auto_color_index = series.auto_color_index();
    snap.color_letter     = series.color_letter();
    snap.style            = series.plot_style();
    snap.limits           = series.value_limits();
    snap.visible          = series.visible();
    snap.x_offset         = series.x_offset();
    snap.time_shift       = series.time_shift();
    snap.y_offset         = series.y_offset();
    // Of a topic only the curve that it was plotted as gets its samples.
    if (const auto from = parse_data_binding(series.data_binding());
        from && from->scheme != BindingScheme::Topic)
        snap.file_binding = series.data_binding();
    snap.computed_from = series.computed_from();
    if (const AxesBase* axes = StoredSamples::axes(series))
        snap.axes = axes->instance_id();

    // 2D types
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
    {
        snap.type       = SeriesSnapshot::Type::Line;
        snap.line_width = line->width();
        snap.draw_style = line->draw_style();
        take_samples(snap, series);
    }
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
    {
        snap.type       = SeriesSnapshot::Type::Scatter;
        snap.point_size = scatter->size();
        take_samples(snap, series);
    }
    // 3D types
    else if (const auto* line3d = dynamic_cast<const LineSeries3D*>(&series))
    {
        snap.type       = SeriesSnapshot::Type::Line3D;
        snap.line_width = line3d->width();
        take_samples_3d(snap, *line3d);
    }
    else if (const auto* scatter3d = dynamic_cast<const ScatterSeries3D*>(&series))
    {
        snap.type       = SeriesSnapshot::Type::Scatter3D;
        snap.point_size = scatter3d->size();
        take_samples_3d(snap, *scatter3d);
    }
    // Bars and histograms (S2-38: Plot as Bar / Histogram is undoable)
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&series))
    {
        snap.type              = SeriesSnapshot::Type::Bar;
        snap.fill              = bars->fill_style();
        snap.gradient          = bars->gradient();
        snap.bar_width         = bars->bar_width();
        snap.bar_baseline      = bars->baseline();
        snap.bar_orientation   = bars->orientation();
        snap.bar_categories    = bars->categories();
        snap.bar_bottoms       = bars->bottoms();
        snap.bar_corner_radius = bars->corner_radius();
        snap.x_data            = bars->bar_positions();
        snap.y_data            = bars->bar_heights();
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&series))
    {
        snap.type            = SeriesSnapshot::Type::Histogram;
        snap.fill            = hist->fill_style();
        snap.gradient        = hist->gradient();
        snap.hist_bins       = hist->bins();
        snap.hist_cumulative = hist->cumulative();
        snap.hist_density    = hist->density();
        snap.hist_range      = hist->bin_range();
        snap.y_data          = hist->raw_values();
    }
    else if (const auto* states = dynamic_cast<const StateSeries*>(&series))
    {
        snap.type = SeriesSnapshot::Type::States;
        SampleCopy x(data::SampleView(states->columns().x()));
        SampleCopy y(data::SampleView(states->columns().y()));
        snap.x_data      = std::move(x.floats);
        snap.x_doubles   = std::move(x.doubles);
        snap.y_data      = std::move(y.floats);
        snap.y_doubles   = std::move(y.doubles);
        snap.state_names = states->state_names();
        snap.state_slots.assign(states->state_slots().begin(), states->state_slots().end());
    }

    return snap;
}

// Apply common style properties to a newly created series
static void apply_style(Series& s, const SeriesSnapshot& snap)
{
    s.label(snap.label.empty() ? "Pasted" : snap.label);
    SeriesColorSource src;
    if (snap.auto_color_index >= 0)
        src = {SeriesColorSource::Kind::Palette, snap.auto_color_index};
    else if (format_colors::is_letter(snap.color_letter))
        src = {SeriesColorSource::Kind::Letter, static_cast<int32_t>(snap.color_letter)};
    apply_color_source(s, src, snap.color);
    s.line_style(snap.style.line_style);
    s.marker_style(snap.style.marker_style);
    s.marker_size(snap.style.marker_size);
    s.opacity(snap.style.opacity);
    s.visible(snap.visible);
    s.value_limits(snap.limits);
    s.time_shift(snap.time_shift).x_offset(snap.x_offset);
    s.y_offset(snap.y_offset);
    // A 3D curve names its columns in another way.
    const bool is_3d =
        dynamic_cast<const LineSeries3D*>(&s) || dynamic_cast<const ScatterSeries3D*>(&s);
    if (is_3d == snap.is_3d())
    {
        s.set_data_binding(snap.file_binding);
        s.set_computed_from(snap.computed_from);
    }
}

Series* SeriesClipboard::paste_to(AxesBase& axes_base, const SeriesSnapshot& snap)
{
    auto* axes_2d = dynamic_cast<Axes*>(&axes_base);
    auto* axes_3d = dynamic_cast<Axes3D*>(&axes_base);

    // ── Paste into 2D axes ──────────────────────────────────────────────
    if (axes_2d)
    {
        if (snap.type == SeriesSnapshot::Type::Line)
        {
            auto& s = with_samples(axes_2d->line(), snap);
            apply_style(s, snap);
            s.width(snap.line_width).draw_style(snap.draw_style);
            return &s;
        }
        if (snap.type == SeriesSnapshot::Type::Scatter)
        {
            auto& s = with_samples(axes_2d->scatter(), snap);
            apply_style(s, snap);
            s.size(snap.point_size);
            return &s;
        }
        // 3D → 2D: project by dropping z
        if (snap.type == SeriesSnapshot::Type::Line3D)
        {
            auto& s = with_samples(axes_2d->line(), snap);
            apply_style(s, snap);
            s.width(snap.line_width);
            return &s;
        }
        if (snap.type == SeriesSnapshot::Type::Scatter3D)
        {
            auto& s = with_samples(axes_2d->scatter(), snap);
            apply_style(s, snap);
            s.size(snap.point_size);
            return &s;
        }
        if (snap.type == SeriesSnapshot::Type::Bar)
        {
            auto& s = axes_2d->bar(snap.x_data, snap.y_data);
            apply_style(s, snap);
            s.bar_width(snap.bar_width)
                .baseline(snap.bar_baseline)
                .orientation(snap.bar_orientation)
                .gradient(snap.gradient)
                .bottoms(snap.bar_bottoms)
                .corner_radius(snap.bar_corner_radius);
            s.fill_style(snap.fill);
            if (!snap.bar_categories.empty())
                s.categories(snap.bar_categories);
            return &s;
        }
        if (snap.type == SeriesSnapshot::Type::Histogram)
        {
            auto& s = axes_2d->histogram(snap.y_data, snap.hist_bins);
            apply_style(s, snap);
            s.cumulative(snap.hist_cumulative).density(snap.hist_density).gradient(snap.gradient);
            if (snap.hist_range)
                s.bin_range(snap.hist_range->first, snap.hist_range->second);
            s.fill_style(snap.fill);
            return &s;
        }
        if (snap.type == SeriesSnapshot::Type::States)
        {
            auto& s = axes_2d->states();
            StoredSamples::set(s,
                               {.floats = snap.x_data, .doubles = snap.x_doubles},
                               {.floats = snap.y_data, .doubles = snap.y_doubles},
                               snap.state_names,
                               snap.state_slots);
            apply_style(s, snap);
            return &s;
        }
    }

    // ── Paste into 3D axes ──────────────────────────────────────────────
    if (axes_3d)
    {
        const auto finish = [&snap](Series& s)
        {
            apply_style(s, snap);
            s.time_shift(0.0).x_offset(0.0);   // the samples have it
            s.y_offset(0.0);
            return &s;
        };
        constexpr std::span<const float> none;
        if (snap.type == SeriesSnapshot::Type::Line3D || snap.type == SeriesSnapshot::Type::Line)
            return finish(
                with_samples_3d(axes_3d->line3d(none, none, none), snap).width(snap.line_width));
        if (snap.type == SeriesSnapshot::Type::Scatter3D
            || snap.type == SeriesSnapshot::Type::Scatter)
            return finish(
                with_samples_3d(axes_3d->scatter3d(none, none, none), snap).size(snap.point_size));
    }

    return nullptr;
}

void SeriesClipboard::copy(const Series& series)
{
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.clear();
    buffers_.push_back(snapshot(series));
    has_data_ = true;
    is_cut_   = false;
}

void SeriesClipboard::cut(const Series& series)
{
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.clear();
    buffers_.push_back(snapshot(series));
    has_data_ = true;
    is_cut_   = true;
}

void SeriesClipboard::copy_multi(const std::vector<const Series*>& series_list)
{
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.clear();
    for (const auto* s : series_list)
    {
        if (s)
            buffers_.push_back(snapshot(*s));
    }
    has_data_ = !buffers_.empty();
    is_cut_   = false;
}

void SeriesClipboard::cut_multi(const std::vector<const Series*>& series_list)
{
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.clear();
    for (const auto* s : series_list)
    {
        if (s)
            buffers_.push_back(snapshot(*s));
    }
    has_data_ = !buffers_.empty();
    is_cut_   = true;
}

Series* SeriesClipboard::paste(AxesBase& axes)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_data_ || buffers_.empty())
        return nullptr;

    Series* result = paste_to(axes, buffers_[0]);

    if (is_cut_)
    {
        is_cut_ = false;
    }

    return result;
}

std::vector<Series*> SeriesClipboard::paste_all(AxesBase& axes)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Series*>        results;
    if (!has_data_)
        return results;

    for (const auto& snap : buffers_)
    {
        Series* s = paste_to(axes, snap);
        if (s)
            results.push_back(s);
    }

    if (is_cut_)
    {
        is_cut_ = false;
    }

    return results;
}

bool SeriesClipboard::has_data() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return has_data_;
}

bool SeriesClipboard::is_cut() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return is_cut_;
}

size_t SeriesClipboard::count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return buffers_.size();
}

void SeriesClipboard::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.clear();
    has_data_ = false;
    is_cut_   = false;
}

const SeriesSnapshot* SeriesClipboard::peek() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return (has_data_ && !buffers_.empty()) ? buffers_.data() : nullptr;
}

const std::vector<SeriesSnapshot>& SeriesClipboard::peek_all() const
{
    // Note: caller must hold awareness that this is not atomic across calls.
    // For display purposes only.
    std::lock_guard<std::mutex> lock(mutex_);
    return buffers_;
}

}   // namespace spectra
