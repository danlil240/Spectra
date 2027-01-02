#include "ui/figures/spectrum_figure.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <utility>
#include <vector>

#include "core/live_objects.hpp"
#include "core/stored_samples.hpp"
#include "math/spectrum_view.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/input/region_select.hpp"
#include "ui/overlay/axis_readout.hpp"
#include "core/data_binding.hpp"

namespace spectra
{

namespace
{

// The series' samples: time = x (with its data origin, so large timestamps
// keep their precision) in seconds, value = y.  A y data origin only moves the
// 0 Hz bin, so the values are taken relative to it.  With `range` only those in it.
bool series_samples(const Series&        series,
                    double               seconds_per_x,
                    const AxisLimits*    range,
                    std::vector<double>& t,
                    std::vector<float>&  v,
                    std::string&         error)
{
    if (!dynamic_cast<const LineSeries*>(&series) && !dynamic_cast<const ScatterSeries*>(&series))
    {
        error = "only line and scatter series have a spectrum";
        return false;
    }
    const auto   xs     = detail::stored_x(series);
    const auto   ys     = detail::stored_y(series);
    const size_t n      = std::min(xs.size(), ys.size());
    const double origin = series.x_offset();
    t.clear();
    v.clear();
    t.reserve(range ? 0 : n);
    v.reserve(range ? 0 : n);
    for (size_t i = 0; i < n; ++i)
    {
        const double x = origin + xs[i];
        if (range && !(x >= range->min && x <= range->max))
            continue;
        t.push_back(x * seconds_per_x);
        v.push_back(static_cast<float>(ys[i]));
    }
    return true;
}

// " (x in ms)" when x is not in seconds.
std::string unit_note(SpectrumTimeUnit unit)
{
    if (unit == SpectrumTimeUnit::Auto || unit == SpectrumTimeUnit::Seconds)
        return {};
    return std::string(" (x in ") + spectrum_time_unit_symbol(unit) + ")";
}

std::string in_brackets(const std::string& note)
{
    return note.empty() ? note : " (" + note + ")";
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The PSD of a signal in "unit" is in unit^2/Hz; in dB it is relative to 1 unit^2/Hz.
constexpr const char* PSD_UNIT = "unit\xC2\xB2/Hz";   // U+00B2 superscript two

std::string psd_db_label()
{
    return std::string("PSD [dB re 1 ") + PSD_UNIT + "]";
}

// Keeps the samples of every series of `fig` (2D and 3D axes), so a change
// that clears and rebuilds them (a spectrum redraw) still inverts: the step's
// document before keeps the samples the change destroys (doc_edit.hpp).
void keep_figure_samples(Figure& fig)
{
    // A widened grid leaves empty slots; a series kept twice is kept once.
    const auto keep = [](const AxesBase* ax)
    {
        if (!ax)
            return;
        for (const auto& s : ax->series())
            if (s)
                keep_samples(*s);
    };
    for (const auto& ax : fig.axes())
        keep(ax.get());
    for (const auto& ax : fig.all_axes())
        keep(ax.get());
}

// The series label, with the stem of the file it was read from when the
// label does not name it yet: spectra of "sig" from two files are told apart
// by their tab and legend, "sig (logA_200hz)" and "sig (logB_50hz)" (S5-13).
std::string series_name(const Series& series)
{
    std::string name = series.label().empty() ? std::string("series") : series.label();
    const auto  b    = parse_data_binding(series.data_binding());
    if (!b || binding_file(*b).empty())
        return name;
    const std::string& file = binding_file(*b);
    // Named already: "sig (logA)", or "sig (run1/log.csv)".
    if (name.ends_with(std::string(csv_file_name(file)) + ")"))
        return name;
    const std::string tag = " (" + std::string(csv_file_stem(file)) + ")";
    if (name.find(tag) == std::string::npos)
        name += tag;
    return name;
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

const char* spectrum_time_unit_name(SpectrumTimeUnit unit)
{
    switch (unit)
    {
        case SpectrumTimeUnit::Seconds:
            return "Seconds (s)";
        case SpectrumTimeUnit::Milliseconds:
            return "Milliseconds (ms)";
        case SpectrumTimeUnit::Microseconds:
            return "Microseconds (\xC2\xB5s)";
        case SpectrumTimeUnit::Nanoseconds:
            return "Nanoseconds (ns)";
        case SpectrumTimeUnit::Auto:
            break;
    }
    return "Auto";
}

SpectrumTimeUnit x_time_unit(const Axes* axes, SpectrumTimeUnit picked)
{
    if (picked != SpectrumTimeUnit::Auto)
        return picked;
    if (axes && axes->is_twin())
        axes = axes->twin_host();
    if (!axes || axes->xaxis_datetime())
        return SpectrumTimeUnit::Seconds;
    if (axes->xlabel().empty())
        for (const Axes* other : axes->shared_x_axes())
            if (!other->xlabel().empty())
                return guess_spectrum_time_unit(other->xlabel());
    return guess_spectrum_time_unit(axes->xlabel());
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

const char* spectral_window_name(SpectralWindow window)
{
    switch (window)
    {
        case SpectralWindow::Hann:
            return "Hann";
        case SpectralWindow::Hamming:
            return "Hamming";
        case SpectralWindow::Rectangular:
            return "Rectangular";
    }
    return "Hann";
}

const char* spectral_detrend_name(SpectralDetrend detrend)
{
    switch (detrend)
    {
        case SpectralDetrend::Mean:
            return "Mean";
        case SpectralDetrend::Linear:
            return "Linear trend";
        case SpectralDetrend::None:
            return "Nothing";
    }
    return "Mean";
}

bool spectrum_source(const Series&                series,
                     SpectrumView                 view,
                     SpectrumTimeUnit             unit,
                     SpectrumSource&              out,
                     std::string&                 error,
                     std::optional<SpectrumRange> range)
{
    error.clear();
    out = SpectrumSource{};
    if (!series_samples(series,
                        spectrum_seconds_per_unit(unit),
                        range ? &range->x : nullptr,
                        out.t,
                        out.v,
                        error))
        return false;
    constexpr size_t MIN_SAMPLES = 64;   // of a spectrum (math/spectrum_view.hpp)
    if (range && out.t.size() < MIN_SAMPLES)
    {
        error = std::format("it needs at least {} samples, and {} has {}: zoom out",
                            MIN_SAMPLES,
                            range->text,
                            out.t.size());
        return false;
    }
    // Values in another order than time (an x-y curve, unsorted rows) have no
    // spectrum: the FFT would read them as a time series.
    for (size_t i = 1; i < out.t.size(); ++i)
    {
        if (out.t[i] < out.t[i - 1])
        {
            error = "x is not in time order (it goes back at point " + std::to_string(i)
                    + "); a spectrum needs the samples sorted by time";
            return false;
        }
    }
    out.name      = series_name(series);
    out.view      = view;
    out.unit      = unit;
    out.series_id = series.instance_id();
    out.range     = std::move(range);
    return true;
}

FigureSpectrum figure_spectrum(const SpectrumSource& source, const SpectrumSettings& settings)
{
    FigureSpectrum sp;
    sp.view      = static_cast<std::uint8_t>(source.view);
    sp.window    = static_cast<std::uint8_t>(settings.window);
    sp.nperseg   = settings.nperseg;
    sp.overlap   = settings.overlap;
    sp.linear    = settings.linear;
    sp.amplitude = settings.amplitude;
    sp.detrend   = static_cast<std::uint8_t>(settings.detrend);
    sp.unit      = static_cast<std::uint8_t>(source.unit);
    sp.source    = source.name;
    sp.live      = source.live;
    sp.taken     = source.taken;
    return sp;
}

SpectrumSettings spectrum_settings_of(const FigureSpectrum& spectrum)
{
    SpectrumSettings settings;
    settings.window    = static_cast<SpectralWindow>(spectrum.window);
    settings.nperseg   = spectrum.nperseg;
    settings.overlap   = spectrum.overlap;
    settings.linear    = spectrum.linear;
    settings.amplitude = spectrum.amplitude;
    settings.detrend   = static_cast<SpectralDetrend>(spectrum.detrend);
    return settings;
}

std::string spectrum_snapshot_note(const SpectrumSource& source)
{
    if (!source.live)
        return {};
    const double span = source.t.size() >= 2 ? source.t.back() - source.t.front() : 0.0;
    std::string  note = " (snapshot: " + std::format("{:.1f}", span) + " s of data";
    if (!source.taken.empty())
        note += ", taken " + source.taken;
    return note + ")";
}

bool build_spectrum_figure(Figure&                 figure,
                           const SpectrumSource&   source,
                           std::string&            error,
                           const SpectrumSettings& settings)
{
    error.clear();
    SpectrumOptions opts;
    opts.window  = settings.window;
    opts.overlap = std::clamp(settings.overlap, 0.0, 0.9);
    opts.nperseg = settings.nperseg;
    opts.detrend = settings.detrend;
    // A segment longer than the series: the longest power of two that fits.
    if (opts.nperseg > source.v.size())
    {
        size_t p = 1;
        while (p * 2 <= source.v.size())
            p *= 2;
        opts.nperseg = p;
    }

    // " (Hann, 1024 samples, 50 % overlap)" when not the defaults.
    auto settings_note = [&](size_t nperseg)
    {
        if (settings == SpectrumSettings{})
            return std::string();
        return std::string(" (") + spectral_window_name(opts.window) + ", "
               + std::to_string(nperseg) + "-sample segments, "
               + std::to_string(static_cast<int>(std::lround(opts.overlap * 100.0))) + " % overlap"
               + (settings.detrend == SpectralDetrend::Linear ? ", linear trend removed"
                  : settings.detrend == SpectralDetrend::None ? ", mean kept"
                                                              : "")
               + ")";
    };

    const std::string& name = source.name;
    // " (x 12 to 18)" when the samples are only those that were in view.
    const std::string part = in_brackets(source.range ? source.range->text : std::string());
    Axes&             ax   = figure.subplot(1, 1, 1);
    if (source.view == SpectrumView::Spectrum)
    {
        const SpectrumSeries sp = spectrum_series(source.t, source.v, opts);
        if (!sp.ok())
        {
            error = sp.error;
            return false;
        }
        ax.clear_series();
        auto& line = ax.line();
        line.set_x(std::span<const double>(sp.frequency_hz));
        if (settings.amplitude)
            line.set_y(std::span<const double>(sp.amplitude));
        else if (settings.linear)
            line.set_y(std::span<const double>(sp.psd));
        else
            line.set_y(std::span<const float>(sp.db));
        line.label(name);
        ax.title("Spectrum of " + name + part + unit_note(source.unit) + settings_note(sp.nperseg)
                 + in_brackets(sampling_note(sp.sampling)) + spectrum_snapshot_note(source));
        ax.xlabel("Frequency [Hz]");
        ax.ylabel(settings.amplitude ? std::string("Amplitude [unit]")
                  : settings.linear  ? std::string("PSD [") + PSD_UNIT + "]"
                                     : psd_db_label());
        // Hover and data tips: "f [Hz]" / "PSD [dB]", no dy/dx (S5-15).
        ax.readout({"f [Hz]",
                    settings.amplitude ? "Amplitude"
                    : settings.linear  ? "PSD"
                                       : "PSD [dB]",
                    false});
        ax.auto_fit();
        figure.set_tab_title("Spectrum: " + name);
        figure.set_spectrum(figure_spectrum(source, settings));
        return true;
    }

    const SpectrogramImage img = spectrogram_image(source.t, source.v, opts);
    if (!img.ok())
    {
        error = img.error;
        return false;
    }
    ax.clear_series();
    auto& image = ax.imshow(img.db, img.cols, img.rows);
    image.extent(img.t0, img.t1, img.f0, img.f1);
    image.colormap_range(img.db_min, img.db_max);
    image.label(name + " [dB]");
    image.set_show_in_legend(false);   // the colorbar says what the colours mean
    ax.show_colorbar(true);
    ax.set_colorbar_label(psd_db_label());
    std::string note = sampling_note(img.sampling);
    if (img.segments > img.cols)
        note += (note.empty() ? "" : "; ") + std::to_string(img.segments) + " segments in "
                + std::to_string(img.cols) + " columns";
    ax.title("Spectrogram of " + name + part + unit_note(source.unit) + settings_note(img.nperseg)
             + in_brackets(note) + spectrum_snapshot_note(source));
    ax.xlabel("Time [s]");
    ax.ylabel("Frequency [Hz]");
    ax.auto_fit();
    figure.set_tab_title("Spectrogram: " + name);
    figure.set_spectrum(figure_spectrum(source, settings));
    return true;
}

bool build_spectrum_figure(Figure&                 figure,
                           const Series&           series,
                           SpectrumView            view,
                           std::string&            error,
                           SpectrumTimeUnit        unit,
                           const SpectrumSettings& settings)
{
    SpectrumSource source;
    if (!spectrum_source(series, view, unit, source, error))
        return false;
    return build_spectrum_figure(figure, source, error, settings);
}

bool redraw_spectrum(UndoManager*            undo,
                     Figure&                 figure,
                     const SpectrumSource&   source,
                     const SpectrumSettings& settings,
                     const std::string&      label,
                     std::string&            error)
{
    error.clear();
    bool drawn = false;
    // One structure step: the samples are kept first, so the build that
    // clears and redraws them inverts.  edit_structure() runs the change even
    // without a manager (undo == nullptr), it just pushes no step.
    edit_structure(undo,
                   figure,
                   label,
                   [&](StructureChange&)
                   {
                       keep_figure_samples(figure);
                       drawn = build_spectrum_figure(figure, source, error, settings);
                   });
    return drawn;
}

FigureId open_spectrum_figure(FigureManager&          figures,
                              SpectrumSource          source,
                              std::string&            error,
                              const SpectrumSettings& settings,
                              SpectrumSource*         source_out)
{
    const FigureId previous = figures.active_index();
    const FigureId id       = figures.create_figure(FigureConfig{});
    Figure*        figure   = figures.get_figure(id);
    if (!figure)
    {
        error = "could not create a figure";
        return INVALID_FIGURE_ID;
    }
    if (!build_spectrum_figure(*figure, source, error, settings))
    {
        // No empty tab is left behind, and the user stays on the figure they were on.
        figures.close_figure(id, true);
        if (figures.get_figure(previous))
            figures.switch_to(previous);
        return INVALID_FIGURE_ID;
    }
    // create_figure() named the tab "Figure N", which wins over the figure's own title.
    figures.set_numbered_title(id, figure->tab_title());
    figures.switch_to(id);
    if (source_out)
    {
        *source_out       = std::move(source);
        source_out->drawn = spectrum_revisions(*figure);
    }
    return id;
}

std::vector<std::uint64_t> spectrum_revisions(const Figure& figure)
{
    std::vector<std::uint64_t> out;
    figure.for_each_axes(
        [&](const AxesBase* ax)
        {
            for (const auto& s : ax->series())
                if (s)
                    out.push_back(s->data_revision());
        });
    return out;
}

std::optional<SpectrumRange> spectrum_range(const Axes* axes, const Series& series)
{
    if (!axes || axes->has_presented_buffer())
        return std::nullopt;
    const AxisLimits at = axes->x_limits();
    const AxisLimits x{std::min(at.min, at.max), std::max(at.min, at.max)};
    const auto       stored = detail::stored_x(series);
    const auto       hidden = [&](double v)
    {
        v += series.x_offset();
        return v < x.min || v > x.max;
    };
    bool part = false;
    for (size_t i = 0; i < stored.size() && !part; ++i)
        part = hidden(stored[i]);
    if (!part)
        return std::nullopt;
    const double span = x.max - x.min;
    const auto   text = [&](double v)
    {
        return ui::axis_is_datetime(axes, ui::ReadoutAxis::X)
                   ? format_datetime_readout(v, span / 1000.0, axes->date_zone())
                   : format_region_value(v, span);
    };
    return SpectrumRange{x, "x " + text(x.min) + " to " + text(x.max)};
}

FigureId show_spectrum(FigureManager&                      figures,
                       std::map<FigureId, SpectrumSource>& open,
                       SpectrumSource                      source,
                       const SpectrumSettings&             settings,
                       UndoManager*                        undo,
                       std::string&                        error)
{
    std::erase_if(open, [&](const auto& tab) { return !figures.get_figure(tab.first); });
    for (auto& [id, shown] : open)
    {
        Figure*    figure     = figures.get_figure(id);
        const bool same_range = shown.range.has_value() == source.range.has_value()
                                && (!shown.range
                                    || (shown.range->x.min == source.range->x.min
                                        && shown.range->x.max == source.range->x.max));
        if (shown.series_id != source.series_id || shown.view != source.view
            || shown.unit != source.unit || !same_range || !figure->spectrum()
            || !(spectrum_settings_of(*figure->spectrum()) == settings))
            continue;
        if (shown.t != source.t || shown.v != source.v || shown.name != source.name
            || shown.drawn != spectrum_revisions(*figure))
        {
            if (!redraw_spectrum(undo, *figure, source, settings, "Refresh spectrum", error))
                return INVALID_FIGURE_ID;
            shown       = std::move(source);
            shown.drawn = spectrum_revisions(*figure);
        }
        figures.switch_to(id);
        return id;
    }
    const FigureId id = open_spectrum_figure(figures, std::move(source), error, settings, &source);
    if (id != INVALID_FIGURE_ID)
        open[id] = std::move(source);
    return id;
}

bool refresh_spectrum_source(SpectrumSource&    source,
                             const std::string& taken_now,
                             std::string&       error)
{
    // The series by its id: live_series() gives nullptr once it is destroyed
    // (or for an id of 0), so this is also the check that it still exists.
    Series* series = live_series(source.series_id);
    if (!series)
    {
        error = "its source series is gone";
        return false;
    }
    SpectrumSource fresh;
    if (!spectrum_source(*series, source.view, source.unit, fresh, error, source.range))
        return false;
    fresh.live  = source.live;
    fresh.taken = taken_now;
    source      = std::move(fresh);
    return true;
}

}   // namespace spectra
