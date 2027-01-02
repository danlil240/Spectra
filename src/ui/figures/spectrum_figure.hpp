#pragma once

// "Show Spectrum" / "Show Spectrogram" of a plotted series in the main app:
// the series' x is its time in a SpectrumTimeUnit (seconds unless told
// otherwise), and the result opens in a new figure.  The data step is
// math/spectrum_view.hpp.

#include <spectra/fwd.hpp>
#include <spectra/figure.hpp>
#include <cstdint>
#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "math/data_transform.hpp"

namespace spectra
{

class FigureManager;

enum class SpectrumView
{
    Spectrum,      // X = frequency [Hz], Y = Welch PSD [dB]
    Spectrogram,   // X = time [s], Y = frequency [Hz], colour = PSD [dB]
};

// The unit of a series' x.  The frequency axis is in Hz whatever it is.
enum class SpectrumTimeUnit
{
    Auto,   // guess_spectrum_time_unit() of the x axis label
    Seconds,
    Milliseconds,
    Microseconds,
    Nanoseconds,
};

// "s", "ms", "µs" (UTF-8), "ns"; "auto" for Auto.
const char* spectrum_time_unit_symbol(SpectrumTimeUnit unit);

// Seconds per unit: 1, 1e-3, 1e-6, 1e-9 (Auto: 1).
double spectrum_seconds_per_unit(SpectrumTimeUnit unit);

// "Seconds (s)", "Milliseconds (ms)", ... as a menu offers it; "Auto" for Auto.
const char* spectrum_time_unit_name(SpectrumTimeUnit unit);

// The unit an x axis label names at its end: "time_ms", "Time (ms)", "t [us]",
// "stamp_ns" ...  Seconds when it names none.
SpectrumTimeUnit guess_spectrum_time_unit(std::string_view x_label);

// The unit the x of a series on `axes` is read in by what works with time
// (spectra, the FFT transform, deriv / integ / lowpass in a formula): `picked`,
// or for Auto the one its x axis tells.  A right Y axis has the x axis of its
// plot, and of plots that share x often only the lowest has a label; the x of a date
// axis are seconds.  Never Auto.
SpectrumTimeUnit x_time_unit(const Axes* axes, SpectrumTimeUnit picked = SpectrumTimeUnit::Auto);

// Spectrum Options (S5-10): how the Welch PSD / STFT is computed and shown.
struct SpectrumSettings
{
    SpectralWindow window{SpectralWindow::Hann};
    size_t         nperseg{0};      // samples per segment; 0 = automatic
    double         overlap{0.5};    // fraction of a segment, 0 .. 0.9
    bool           linear{false};   // Spectrum: PSD in units^2/Hz instead of dB
    // Spectrum: the amplitude of a sine in units, instead of a PSD.
    bool            amplitude{false};
    SpectralDetrend detrend{SpectralDetrend::Mean};

    bool operator==(const SpectrumSettings&) const = default;
};

// "Hann", "Hamming", "Rectangular".
const char* spectral_window_name(SpectralWindow window);

// "Mean", "Linear trend", "Nothing".
const char* spectral_detrend_name(SpectralDetrend detrend);

// A part of the x axis, as its plot shows it, and what the title says of it: "x 12 to 18".
struct SpectrumRange
{
    AxisLimits  x;
    std::string text;
};

// The samples a spectrum is made from: time in seconds and values.
struct SpectrumSource
{
    std::vector<double> t;
    std::vector<float>  v;
    std::string         name;
    SpectrumView        view{SpectrumView::Spectrum};
    SpectrumTimeUnit    unit{SpectrumTimeUnit::Seconds};
    // The instance id of the series the samples were read from, to read it
    // again (Refresh Spectrum); 0 when unknown.  Resolved with live_series()
    // while the series lives (refresh_spectrum_source()).
    std::uint64_t series_id{0};
    // Read from a live series (its axes follow new data): the spectrum is a
    // snapshot, and the title says of how much data and when ("taken" is a
    // clock time such as "12:01:03", set by the caller).
    bool        live{false};
    std::string taken;
    // The samples outside it are left out (Refresh Spectrum too).
    std::optional<SpectrumRange> range{};
    // The data revisions of the figure that was drawn from it (spectrum_revisions()).
    std::vector<std::uint64_t> drawn{};
};

// The data revisions of the series of `figure`: other ones than when it was drawn mean that
// it shows something else, as after an undo.
std::vector<std::uint64_t> spectrum_revisions(const Figure& figure);

// What `axes` shows of `series` when that is not all of it.  Nothing for a live plot,
// whose view moves on.
std::optional<SpectrumRange> spectrum_range(const Axes* axes, const Series& series);

// " (snapshot: 40.0 s of data, taken 12:01:03)" for a live source, else "".
std::string spectrum_snapshot_note(const SpectrumSource& source);

// The samples of `series` (a line or scatter series) with x read in `unit`.
// False with `error` set for another series type, or when x goes back in time
// somewhere: a spectrum needs samples in time order (S5-09).  With `range` only of the
// samples in it, and false when those are too few.
bool spectrum_source(const Series&                series,
                     SpectrumView                 view,
                     SpectrumTimeUnit             unit,
                     SpectrumSource&              out,
                     std::string&                 error,
                     std::optional<SpectrumRange> range = {});

// The figure's record of how `source` was drawn with `settings` (what
// build_spectrum_figure() stores in the figure): the view, unit, source name,
// live flag and taken time from the source, the settings from `settings`.
FigureSpectrum figure_spectrum(const SpectrumSource& source, const SpectrumSettings& settings);

// The settings a figure's spectrum record was made with: its window, nperseg,
// overlap, scale and detrending (the inverse of figure_spectrum() for those).
SpectrumSettings spectrum_settings_of(const FigureSpectrum& spectrum);

// Draws the spectrum or spectrogram of `source` into `figure`, replacing what
// its first axes held.  False with `error` set when there are too few samples
// (at least 64).
bool build_spectrum_figure(Figure&                 figure,
                           const SpectrumSource&   source,
                           std::string&            error,
                           const SpectrumSettings& settings = {});

// Draws the spectrum or spectrogram of `series` (a line or scatter series) into
// an empty `figure`, with x read in `unit` (Auto counts as seconds).  False with
// `error` set when the series has another type, x out of time order or too few
// samples (at least 64).
bool build_spectrum_figure(Figure&                 figure,
                           const Series&           series,
                           SpectrumView            view,
                           std::string&            error,
                           SpectrumTimeUnit        unit     = SpectrumTimeUnit::Seconds,
                           const SpectrumSettings& settings = {});

// Redraws `figure` from `source` with `settings` as one undo step named
// `label`: the figure's samples are kept first, so the step inverts (the
// Spectrum Options and Refresh Spectrum redraw).  False with `error` set when
// the build fails; the figure then keeps what it held before.  A null `undo`
// still draws (edit_structure() runs the change without a manager).
bool redraw_spectrum(UndoManager*            undo,
                     Figure&                 figure,
                     const SpectrumSource&   source,
                     const SpectrumSettings& settings,
                     const std::string&      label,
                     std::string&            error);

// Opens a new figure with build_spectrum_figure() and switches to it, from
// samples already read (spectrum_source()).  On failure no figure is left
// behind: returns INVALID_FIGURE_ID with `error` set.  `source_out`, when
// given, receives the samples (to redraw with other settings).
FigureId open_spectrum_figure(FigureManager&          figures,
                              SpectrumSource          source,
                              std::string&            error,
                              const SpectrumSettings& settings   = {},
                              SpectrumSource*         source_out = nullptr);

// Shows the spectrum of `source`: in the tab of `open` that has it already, which is
// drawn again (one undo step) when the samples have changed or it does not show them, else
// in a new one, added to `open`.  INVALID_FIGURE_ID with `error` set when it cannot be made.
FigureId show_spectrum(FigureManager&                      figures,
                       std::map<FigureId, SpectrumSource>& open,
                       SpectrumSource                      source,
                       const SpectrumSettings&             settings,
                       UndoManager*                        undo,
                       std::string&                        error);

// Reads the source series again (Refresh Spectrum: a live series has new
// samples), keeping the view, time unit and live flag; `taken` becomes
// `taken_now`.  The series is found by its id (live_series()), so this is also
// the check that it still exists.  False with `error` set, `source` unchanged,
// when the series is gone or can no longer be read.
bool refresh_spectrum_source(SpectrumSource&    source,
                             const std::string& taken_now,
                             std::string&       error);

}   // namespace spectra
