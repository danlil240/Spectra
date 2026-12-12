#include "ui/figures/spectrum_figure.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include <cctype>
#include <cstddef>
#include <span>
#include <vector>

#include "math/spectrum_view.hpp"
#include "ui/figures/figure_manager.hpp"

namespace spectra
{

namespace
{

// The series' samples: time = x (with its data origin, so large timestamps
// keep their precision) in seconds, value = y.  A y data origin only moves the
// 0 Hz bin, so the values are taken relative to it.
bool series_samples(const Series&        series,
                    double               seconds_per_x,
                    std::vector<double>& t,
                    std::vector<float>&  v,
                    std::string&         error)
{
    std::span<const float> xs;
    std::span<const float> ys;
    if (auto* line = dynamic_cast<const LineSeries*>(&series))
    {
        xs = line->x_data();
        ys = line->y_data();
    }
    else if (auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
    {
        xs = scatter->x_data();
        ys = scatter->y_data();
    }
    else
    {
        error = "only line and scatter series have a spectrum";
        return false;
    }
    const size_t n      = std::min(xs.size(), ys.size());
    const double origin = series.x_offset();
    t.resize(n);
    v.assign(ys.begin(), ys.begin() + static_cast<std::ptrdiff_t>(n));
    for (size_t i = 0; i < n; ++i)
        t[i] = (origin + static_cast<double>(xs[i])) * seconds_per_x;
    return true;
}

// " (x in ms)" when x is not in seconds.
std::string unit_note(SpectrumTimeUnit unit)
{
    if (unit == SpectrumTimeUnit::Auto || unit == SpectrumTimeUnit::Seconds)
        return {};
    return std::string(" (x in ") + spectrum_time_unit_symbol(unit) + ")";
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string series_name(const Series& series)
{
    return series.label().empty() ? std::string("series") : series.label();
}

}   // namespace

const char* spectrum_time_unit_symbol(SpectrumTimeUnit unit)
{
    switch (unit)
    {
        case SpectrumTimeUnit::Auto:
            return "auto";
        case SpectrumTimeUnit::Seconds:
            return "s";
        case SpectrumTimeUnit::Milliseconds:
            return "ms";
        case SpectrumTimeUnit::Microseconds:
            return "\xC2\xB5s";
        case SpectrumTimeUnit::Nanoseconds:
            return "ns";
    }
    return "s";
}

double spectrum_seconds_per_unit(SpectrumTimeUnit unit)
{
    switch (unit)
    {
        case SpectrumTimeUnit::Milliseconds:
            return 1e-3;
        case SpectrumTimeUnit::Microseconds:
            return 1e-6;
        case SpectrumTimeUnit::Nanoseconds:
            return 1e-9;
        default:
            return 1.0;
    }
}

SpectrumTimeUnit guess_spectrum_time_unit(std::string_view x_label)
{
    std::string label = lower(x_label);
    while (!label.empty() && std::isspace(static_cast<unsigned char>(label.back())))
        label.pop_back();
    // "Time (ms)", "t [us]": the unit in a trailing bracket.
    if (!label.empty() && (label.back() == ')' || label.back() == ']'))
    {
        const size_t open = label.find_last_of(label.back() == ')' ? '(' : '[');
        if (open == std::string::npos)
            return SpectrumTimeUnit::Seconds;
        label = label.substr(open + 1, label.size() - open - 2);
    }
    else
    {
        // "time_ms", "stamp.us", "t ms": the last word.
        const size_t sep = label.find_last_of("_ .-");
        if (sep != std::string::npos)
            label = label.substr(sep + 1);
    }
    struct Name
    {
        const char*      name;
        SpectrumTimeUnit unit;
    };
    static constexpr Name NAMES[] = {
        {"ms", SpectrumTimeUnit::Milliseconds},
        {"msec", SpectrumTimeUnit::Milliseconds},
        {"millis", SpectrumTimeUnit::Milliseconds},
        {"us", SpectrumTimeUnit::Microseconds},
        {"usec", SpectrumTimeUnit::Microseconds},
        {"\xC2\xB5s", SpectrumTimeUnit::Microseconds},   // micro sign
        {"\xCE\xBCs", SpectrumTimeUnit::Microseconds},   // Greek mu
        {"micros", SpectrumTimeUnit::Microseconds},
        {"ns", SpectrumTimeUnit::Nanoseconds},
        {"nsec", SpectrumTimeUnit::Nanoseconds},
        {"nanos", SpectrumTimeUnit::Nanoseconds},
    };
    for (const Name& n : NAMES)
    {
        if (label == n.name)
            return n.unit;
    }
    return SpectrumTimeUnit::Seconds;
}

bool build_spectrum_figure(Figure&          figure,
                           const Series&    series,
                           SpectrumView     view,
                           std::string&     error,
                           SpectrumTimeUnit unit)
{
    error.clear();
    std::vector<double> t;
    std::vector<float>  v;
    if (!series_samples(series, spectrum_seconds_per_unit(unit), t, v, error))
        return false;

    const std::string name = series_name(series);
    if (view == SpectrumView::Spectrum)
    {
        const SpectrumSeries sp = spectrum_series(t, v);
        if (!sp.ok())
        {
            error = sp.error;
            return false;
        }
        Axes& ax   = figure.subplot(1, 1, 1);
        auto& line = ax.line();
        line.set_x(std::span<const double>(sp.frequency_hz));
        line.set_y(std::span<const float>(sp.db));
        line.label(name);
        ax.title(
            "Spectrum of " + name + unit_note(unit)
            + (sp.irregular_sampling ? " (irregular sampling: rate from the median step)" : ""));
        ax.xlabel("Frequency [Hz]");
        ax.ylabel("PSD [dB]");
        ax.auto_fit();
        figure.set_tab_title("Spectrum: " + name);
        return true;
    }

    const SpectrogramImage img = spectrogram_image(t, v);
    if (!img.ok())
    {
        error = img.error;
        return false;
    }
    Axes& ax    = figure.subplot(1, 1, 1);
    auto& image = ax.imshow(img.db, img.cols, img.rows);
    image.extent(img.t0, img.t1, img.f0, img.f1);
    image.colormap_range(img.db_min, img.db_max);
    image.label(name + " [dB]");
    image.set_show_in_legend(false);   // the colorbar says what the colours mean
    ax.show_colorbar(true);
    ax.title("Spectrogram of " + name + unit_note(unit));
    ax.xlabel("Time [s]");
    ax.ylabel("Frequency [Hz]");
    ax.auto_fit();
    figure.set_tab_title("Spectrogram: " + name);
    return true;
}

FigureId open_spectrum_figure(FigureManager&   figures,
                              const Series&    series,
                              SpectrumView     view,
                              std::string&     error,
                              SpectrumTimeUnit unit)
{
    const FigureId previous = figures.active_index();
    const FigureId id       = figures.create_figure(FigureConfig{});
    Figure*        figure   = figures.get_figure(id);
    if (!figure)
    {
        error = "could not create a figure";
        return INVALID_FIGURE_ID;
    }
    if (!build_spectrum_figure(*figure, series, view, error, unit))
    {
        // No empty tab is left behind, and the user stays on the figure they were on.
        figures.close_figure(id, true);
        if (figures.get_figure(previous))
            figures.switch_to(previous);
        return INVALID_FIGURE_ID;
    }
    // create_figure() named the tab "Figure N", which wins over the figure's own title.
    figures.set_title(id, figure->tab_title());
    figures.switch_to(id);
    return id;
}

}   // namespace spectra
