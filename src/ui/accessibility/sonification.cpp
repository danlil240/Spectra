#include "sonification.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

#include <spectra/series.hpp>

#include "core/series_columns.hpp"

#ifndef M_PI
    #define M_PI 3.14159265358979323846
#endif

namespace spectra
{

namespace
{

// Write a little-endian integer of `bytes` width to a stream.
template <typename T>
static void write_le(std::ostream& out, T value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
    {
        char b = static_cast<char>(value & 0xFF);
        out.write(&b, 1);
        value >>= 8;
    }
}

}   // anonymous namespace

namespace
{

// Both types store x and y the same way; empty views for any other series.
std::pair<data::SampleView, data::SampleView> samples_of(const Series* series)
{
    if (const auto* l = dynamic_cast<const LineSeries*>(series))
        return {x_samples(*l), y_samples(*l)};
    if (const auto* s = dynamic_cast<const ScatterSeries*>(series))
        return {x_samples(*s), y_samples(*s)};
    return {};
}

struct Point
{
    double at;   // x, or the number of the sample; later the audio sample
    double y;    // NaN: a gap
};

// The samples of `series` in the x range `view`, or all of them when it has
// none there.
std::vector<Point> points_in_view(const Series& series, const AxisLimits& view)
{
    const auto [xs, ys] = samples_of(&series);
    const size_t n      = std::min(xs.size(), ys.size());
    const bool   limit  = std::isfinite(view.min) && std::isfinite(view.max) && view.max > view.min;

    std::vector<Point> points;
    const auto         collect = [&](bool all)
    {
        bool sounds = false;
        points.clear();
        for (size_t i = 0; i < n; ++i)
        {
            const double x = xs[i] + series.x_offset();
            if (!std::isfinite(x) || (!all && (x < view.min || x > view.max)))
                continue;
            points.push_back({x, ys[i] + series.y_offset()});
            sounds = sounds || std::isfinite(points.back().y);
        }
        return sounds;
    };
    if (!(limit && collect(false)) && !collect(true))
        return {};

    // Time follows x.  A cloud has no order of its own; a line that goes back
    // in x (a track) keeps its order, one sample after the other.
    const auto by_x = [](const Point& a, const Point& b) { return a.at < b.at; };
    if (!std::is_sorted(points.begin(), points.end(), by_x))
    {
        if (dynamic_cast<const ScatterSeries*>(&series))
            std::stable_sort(points.begin(), points.end(), by_x);
        else
            for (size_t i = 0; i < points.size(); ++i)
                points[i].at = static_cast<double>(i);
    }
    return points;
}

}   // anonymous namespace

const Series* sonified_series(const Axes& axes)
{
    for (const auto& s : axes.series())
    {
        if (!s || !s->visible())
            continue;
        const data::SampleView ys = samples_of(s.get()).second;
        for (size_t i = 0; i < ys.size(); ++i)
            if (std::isfinite(ys[i]))
                return s.get();
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// sonify_axes
// ---------------------------------------------------------------------------
std::vector<int16_t> sonify_axes(const Axes&               axes,
                                 const SonificationParams& params,
                                 const Series*             series)
{
    if (!series)
        series = sonified_series(axes);
    if (!series)
        return {};
    const Axes&        plot   = axes.is_twin() ? *axes.twin_host() : axes;
    std::vector<Point> points = points_in_view(*series, plot.x_limits());

    const auto total_samples =
        static_cast<uint32_t>(params.duration_sec * static_cast<float>(params.sample_rate));
    if (points.empty() || total_samples == 0)
        return {};

    // x to audio samples.
    const double first = points.front().at;
    const double span  = points.back().at - first;
    double       ymin  = std::numeric_limits<double>::infinity();
    double       ymax  = -ymin;
    for (Point& p : points)
    {
        p.at = span > 0.0 ? (p.at - first) / span * static_cast<double>(total_samples - 1) : 0.0;
        if (std::isfinite(p.y))
        {
            ymin = std::min(ymin, p.y);
            ymax = std::max(ymax, p.y);
        }
    }

    constexpr double     nan  = std::numeric_limits<double>::quiet_NaN();
    const uint32_t       step = std::max(1u, params.sample_rate / 50u);            // 20 ms
    const float          fade = 500.0f / static_cast<float>(params.sample_rate);   // 2 ms
    std::vector<int16_t> pcm(total_samples, 0);
    size_t               next  = 0;     // the first point after the current sample
    double               phase = 0.0;   // accumulated phase in radians
    double               freq  = 0.0;
    float                gain  = 0.0f;

    for (uint32_t start = 0; start < total_samples; start += step)
    {
        const uint32_t end = std::min(total_samples, start + step);

        // Too many points to hear each: the lowest and the highest, half a step
        // each, in the order they come in.
        const Point* low   = nullptr;
        const Point* high  = nullptr;
        size_t       count = 0;
        for (size_t i = next; i < points.size() && points[i].at < end; ++i)
        {
            const Point& p = points[i];
            if (!std::isfinite(p.y))
                continue;
            low  = !low || p.y < low->y ? &p : low;
            high = !high || p.y > high->y ? &p : high;
            ++count;
        }

        for (uint32_t si = start; si < end; ++si)
        {
            while (next < points.size() && points[next].at <= si)
                ++next;
            double y = nan;
            if (count > 2)
            {
                const bool first_half = si < start + step / 2;
                y                     = (first_half ? std::min(low, high) : std::max(low, high))->y;
            }
            else if (next > 0 && std::isfinite(points[next - 1].y))
            {
                // Between two points on the line; a point before a gap for half
                // a step, so that one alone is heard.
                const Point& p = points[next - 1];
                if (next < points.size() && std::isfinite(points[next].y))
                    y = p.y + (points[next].y - p.y) * (si - p.at) / (points[next].at - p.at);
                else if (next == points.size() || si - p.at < step / 2)
                    y = p.y;
            }

            // Map y to frequency (linear); a gap fades out, without a click.
            const bool sounds = std::isfinite(y);
            if (sounds)
            {
                const double norm = ymax > ymin ? (y - ymin) / (ymax - ymin) : 0.0;
                freq              = static_cast<double>(params.freq_lo_hz)
                       + norm * static_cast<double>(params.freq_hi_hz - params.freq_lo_hz);
            }
            gain = std::clamp(gain + (sounds ? fade : -fade), 0.0f, 1.0f);

            // Advance phase and generate sample.
            phase = std::fmod(phase + 2.0 * M_PI * freq / static_cast<double>(params.sample_rate),
                              2.0 * M_PI);
            const float sample = params.amplitude * gain * static_cast<float>(std::sin(phase));
            pcm[si]            = static_cast<int16_t>(sample * 32767.0f);
        }
    }

    return pcm;
}

// ---------------------------------------------------------------------------
// write_wav
// ---------------------------------------------------------------------------
bool write_wav(const std::string& path, const std::vector<int16_t>& pcm, uint32_t sample_rate)
{
    if (pcm.empty())
        return false;

    std::ofstream f(path, std::ios::binary);
    if (!f.is_open())
        return false;

    constexpr uint16_t channels    = 1;
    constexpr uint16_t bit_depth   = 16;
    uint32_t           byte_rate   = sample_rate * channels * (bit_depth / 8u);
    auto               block_align = static_cast<uint16_t>(channels * (bit_depth / 8u));
    uint32_t           data_bytes  = static_cast<uint32_t>(pcm.size()) * sizeof(int16_t);
    uint32_t           riff_size   = 36u + data_bytes;

    // RIFF chunk descriptor
    f.write("RIFF", 4);
    write_le(f, riff_size, 4);
    f.write("WAVE", 4);

    // fmt sub-chunk
    f.write("fmt ", 4);
    write_le(f, uint32_t{16}, 4);   // PCM sub-chunk size
    write_le(f, uint16_t{1}, 2);    // PCM format
    write_le(f, channels, 2);
    write_le(f, sample_rate, 4);
    write_le(f, byte_rate, 4);
    write_le(f, block_align, 2);
    write_le(f, bit_depth, 2);

    // data sub-chunk
    f.write("data", 4);
    write_le(f, data_bytes, 4);
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_bytes));

    return f.good();
}

// ---------------------------------------------------------------------------
// sonify_axes_to_wav
// ---------------------------------------------------------------------------
bool sonify_axes_to_wav(const Axes&               axes,
                        const std::string&        path,
                        const SonificationParams& params,
                        const Series*             series)
{
    auto pcm = sonify_axes(axes, params, series);
    if (pcm.empty())
        return false;
    return write_wav(path, pcm, params.sample_rate);
}

}   // namespace spectra
