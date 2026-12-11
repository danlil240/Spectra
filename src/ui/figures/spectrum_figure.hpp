#pragma once

// "Show Spectrum" / "Show Spectrogram" of a plotted series in the main app:
// the series' x is its time in a SpectrumTimeUnit (seconds unless told
// otherwise), and the result opens in a new figure.  The data step is
// math/spectrum_view.hpp, shared with spectra-px4.

#include <spectra/fwd.hpp>
#include <string>
#include <string_view>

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

// The unit an x axis label names at its end: "time_ms", "Time (ms)", "t [us]",
// "stamp_ns" ...  Seconds when it names none.
SpectrumTimeUnit guess_spectrum_time_unit(std::string_view x_label);

// Draws the spectrum or spectrogram of `series` (a line or scatter series) into
// an empty `figure`, with x read in `unit` (Auto counts as seconds).  False with
// `error` set when the series has another type or too few samples (at least 64).
bool build_spectrum_figure(Figure&          figure,
                           const Series&    series,
                           SpectrumView     view,
                           std::string&     error,
                           SpectrumTimeUnit unit = SpectrumTimeUnit::Seconds);

// Opens a new figure with build_spectrum_figure() and switches to it.  On
// failure no figure is left behind: returns INVALID_FIGURE_ID with `error` set.
FigureId open_spectrum_figure(FigureManager&   figures,
                              const Series&    series,
                              SpectrumView     view,
                              std::string&     error,
                              SpectrumTimeUnit unit = SpectrumTimeUnit::Seconds);

}   // namespace spectra
