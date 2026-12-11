#pragma once

// "Show Spectrum" / "Show Spectrogram" of a plotted series in the main app:
// the series' x is taken as its time in seconds, and the result opens in a new
// figure.  The data step is math/spectrum_view.hpp, shared with spectra-px4.

#include <spectra/fwd.hpp>
#include <string>

namespace spectra
{

class FigureManager;

enum class SpectrumView
{
    Spectrum,      // X = frequency [Hz], Y = Welch PSD [dB]
    Spectrogram,   // X = time [s], Y = frequency [Hz], colour = PSD [dB]
};

// Draws the spectrum or spectrogram of `series` (a line or scatter series) into
// an empty `figure`.  False with `error` set when the series has another type
// or too few samples (at least 64).
bool build_spectrum_figure(Figure&       figure,
                           const Series& series,
                           SpectrumView  view,
                           std::string&  error);

// Opens a new figure with build_spectrum_figure() and switches to it.  On
// failure no figure is left behind: returns INVALID_FIGURE_ID with `error` set.
FigureId open_spectrum_figure(FigureManager& figures,
                              const Series&  series,
                              SpectrumView   view,
                              std::string&   error);

}   // namespace spectra
