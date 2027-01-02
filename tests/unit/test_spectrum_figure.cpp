// "Show Spectrum" / "Show Spectrogram" of a plotted series in the main app
// (ui/figures/spectrum_figure.hpp).

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "ui/commands/undo_manager.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "core/data_binding.hpp"

using namespace spectra;

namespace
{

// `n` samples of a `hz` sine at `rate` Hz, starting at t = 0 in the series' own clock.
void sine(std::vector<float>& x, std::vector<float>& y, size_t n, double rate, double hz)
{
    x.resize(n);
    y.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        const double t = static_cast<double>(i) / rate;
        x[i]           = static_cast<float>(t);
        y[i]           = static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * t));
    }
}

}   // namespace

TEST(SpectrumFigure, ASecondSpectrumOfACurveGetsANumber)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("gyro");
    SpectrumSource samples;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Auto, samples, error))
        << error;
    FigureRegistry registry;
    FigureManager  figures(registry);
    const FigureId first  = open_spectrum_figure(figures, samples, error);
    const FigureId second = open_spectrum_figure(figures, samples, error);
    ASSERT_NE(second, INVALID_FIGURE_ID) << error;
    EXPECT_EQ(figures.get_title(second), figures.get_title(first) + " (2)");
}

TEST(SpectrumFigure, SpectrumPeaksAtTheToneFrequency)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("gyro");
    series.x_offset(1.7e9);   // an epoch time origin must not change the spectrum

    Figure      out;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out, series, SpectrumView::Spectrum, error)) << error;
    EXPECT_TRUE(error.empty());

    ASSERT_EQ(out.axes().size(), 1u);
    const Axes& ax = *out.axes().front();
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series().front().get());
    ASSERT_NE(line, nullptr);
    const auto fx = line->x_data();
    const auto db = line->y_data();
    ASSERT_GT(db.size(), 2u);
    size_t peak = 0;
    for (size_t i = 1; i < db.size(); ++i)
        if (db[i] > db[peak])
            peak = i;
    const double peak_hz = line->x_offset() + static_cast<double>(fx[peak]);
    const double df      = static_cast<double>(fx[1] - fx[0]);
    EXPECT_NEAR(peak_hz, 12.5, df);
    EXPECT_NEAR(line->x_offset() + static_cast<double>(fx.back()), 100.0, df);   // Nyquist

    EXPECT_EQ(ax.xlabel(), "Frequency [Hz]");
    // S5-15: the hover tooltip says "f [Hz]" / "PSD [dB]" and shows no dy/dx.
    EXPECT_EQ(ax.readout().x_name, "f [Hz]");
    EXPECT_EQ(ax.readout().y_name, "PSD [dB]");
    EXPECT_FALSE(ax.readout().slope);
    EXPECT_EQ(ax.title(), "Spectrum of gyro");
    EXPECT_EQ(out.tab_title(), "Spectrum: gyro");
}

// S5-08: x in milliseconds gives the same spectrum as x in seconds, in Hz.
TEST(SpectrumFigure, XInMillisecondsGivesHz)
{
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    std::vector<float> x_ms(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        x_ms[i] = x[i] * 1000.0f;
    Figure source;
    auto&  in_s  = source.subplot(1, 2, 1).line(x, y);
    auto&  in_ms = source.subplot(1, 2, 2).line(x_ms, y);
    in_ms.label("sig");

    Figure      out_s, out_ms;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out_s, in_s, SpectrumView::Spectrum, error)) << error;
    ASSERT_TRUE(build_spectrum_figure(out_ms,
                                      in_ms,
                                      SpectrumView::Spectrum,
                                      error,
                                      SpectrumTimeUnit::Milliseconds))
        << error;
    const auto* a = dynamic_cast<const LineSeries*>(out_s.axes().front()->series().front().get());
    const auto* b = dynamic_cast<const LineSeries*>(out_ms.axes().front()->series().front().get());
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    ASSERT_EQ(a->x_data().size(), b->x_data().size());
    for (size_t i = 0; i < a->x_data().size(); i += 37)
    {
        EXPECT_NEAR(a->x_offset() + a->x_data()[i], b->x_offset() + b->x_data()[i], 0.01) << i;
        EXPECT_NEAR(a->y_data()[i], b->y_data()[i], 0.01) << i;   // dB
    }
    const Axes& ax = *out_ms.axes().front();
    EXPECT_EQ(ax.xlabel(), "Frequency [Hz]");
    EXPECT_EQ(ax.title(), "Spectrum of sig (x in ms)");

    // The spectrogram's time axis is in seconds too.
    Figure gram;
    ASSERT_TRUE(build_spectrum_figure(gram,
                                      in_ms,
                                      SpectrumView::Spectrogram,
                                      error,
                                      SpectrumTimeUnit::Milliseconds))
        << error;
    EXPECT_LT(gram.axes().front()->x_limits().max, 25.0);
}

TEST(SpectrumFigure, TimeUnitFromTheAxisLabel)
{
    EXPECT_EQ(guess_spectrum_time_unit("time_ms"), SpectrumTimeUnit::Milliseconds);
    EXPECT_EQ(guess_spectrum_time_unit("Time (ms)"), SpectrumTimeUnit::Milliseconds);
    EXPECT_EQ(guess_spectrum_time_unit("t [us]"), SpectrumTimeUnit::Microseconds);
    EXPECT_EQ(guess_spectrum_time_unit("t (\xC2\xB5s)"), SpectrumTimeUnit::Microseconds);
    EXPECT_EQ(guess_spectrum_time_unit("stamp_ns "), SpectrumTimeUnit::Nanoseconds);
    EXPECT_EQ(guess_spectrum_time_unit("Time (s)"), SpectrumTimeUnit::Seconds);
    EXPECT_EQ(guess_spectrum_time_unit("timestamp"), SpectrumTimeUnit::Seconds);
    EXPECT_EQ(guess_spectrum_time_unit("status"), SpectrumTimeUnit::Seconds);
    EXPECT_EQ(guess_spectrum_time_unit(""), SpectrumTimeUnit::Seconds);
    EXPECT_STREQ(spectrum_time_unit_symbol(SpectrumTimeUnit::Microseconds), "\xC2\xB5s");
}

// The columns of a CSV file below each other: only the lowest plot has the label of x.
TEST(SpectrumFigure, TimeUnitFromTheLabelOfThePlotsThatShareX)
{
    Figure fig;
    Axes&  top    = fig.subplot(2, 1, 1);
    Axes&  bottom = fig.subplot(2, 1, 2);
    bottom.xlabel("time_ms");
    EXPECT_EQ(x_time_unit(&top), SpectrumTimeUnit::Seconds);
    fig.share_x(ShareAxes::All);
    EXPECT_EQ(x_time_unit(&top), SpectrumTimeUnit::Milliseconds);
    EXPECT_EQ(x_time_unit(&bottom), SpectrumTimeUnit::Milliseconds);
    EXPECT_EQ(x_time_unit(&top, SpectrumTimeUnit::Seconds), SpectrumTimeUnit::Seconds);
    top.xlabel("Time (s)");   // its own comes first
    EXPECT_EQ(x_time_unit(&top), SpectrumTimeUnit::Seconds);
}

TEST(SpectrumFigure, SpectrogramIsAnImageWithAColorbar)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 30.0);
    auto& series = source.subplot(1, 1, 1).scatter(x, y);

    Figure      out;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out, series, SpectrumView::Spectrogram, error)) << error;

    const Axes& ax = *out.axes().front();
    EXPECT_TRUE(ax.colorbar_visible());
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* image = dynamic_cast<const ImageSeries*>(ax.series().front().get());
    ASSERT_NE(image, nullptr);
    EXPECT_FALSE(image->empty());
    EXPECT_TRUE(image->colormap_range_set());
    EXPECT_LT(image->vmin(), image->vmax());
    // Time across, frequency up to Nyquist (plus half a bin) up.
    EXPECT_LT(image->x0(), 1.0);
    EXPECT_GT(image->x1(), 19.0);
    EXPECT_NEAR(image->y1(), 100.0, 5.0);
    EXPECT_EQ(ax.ylabel(), "Frequency [Hz]");
    // S5-11: the colorbar says what its colours are.
    EXPECT_EQ(ax.colorbar_label(), "PSD [dB re 1 unit\xC2\xB2/Hz]");
    EXPECT_EQ(out.tab_title(), "Spectrogram: series");   // no label
}

// S5-13: spectra of the same column from two CSV files are told apart by
// the file, in the tab, the title and the legend.
TEST(SpectrumFigure, NamedByTheCsvFileItCameFrom)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& a = source.subplot(1, 1, 1).line(x, y);
    a.label("sig");
    a.set_data_binding(csv_binding_uri("logA_200hz.csv", "t", "sig"));
    auto& b = source.subplot(1, 1, 1).line(x, y);
    b.label("sig (logB_50hz)");   // already named by its file (S5-19)
    b.set_data_binding(csv_binding_uri("logB_50hz.csv", "t", "sig"));

    Figure      out_a;
    Figure      out_b;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out_a, a, SpectrumView::Spectrum, error)) << error;
    ASSERT_TRUE(build_spectrum_figure(out_b, b, SpectrumView::Spectrogram, error)) << error;
    EXPECT_EQ(out_a.tab_title(), "Spectrum: sig (logA_200hz)");
    EXPECT_EQ(out_a.axes().front()->title(), "Spectrum of sig (logA_200hz)");
    EXPECT_EQ(out_a.axes().front()->series().front()->label(), "sig (logA_200hz)");
    EXPECT_EQ(out_b.tab_title(), "Spectrogram: sig (logB_50hz)");
}

// QA S5-13: so are spectra of the same field of two open logs.
TEST(SpectrumFigure, NamedByTheLogItCameFrom)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    const auto bind = [](BindingScheme scheme, const char* file)
    {
        DataBinding b;
        b.scheme = scheme;
        b.file   = file;
        b.source = "sensor_gyro";
        b.field  = "x";
        return format_data_binding(b);
    };
    auto& ulog = source.subplot(1, 1, 1).line(x, y);
    ulog.label("sensor_gyro.x");
    ulog.set_data_binding(bind(BindingScheme::Ulog, "logs/flight1.ulg"));
    auto& mcap = source.subplot(1, 1, 1).line(x, y);
    mcap.label("sensor_gyro.x");
    mcap.set_data_binding(bind(BindingScheme::Log, "logs/run2.mcap"));
    // Without a file named (one log open) there is nothing to tell apart.
    auto& plain = source.subplot(1, 1, 1).line(x, y);
    plain.label("sensor_gyro.x");
    plain.set_data_binding(bind(BindingScheme::Ulog, ""));

    const auto tab = [](const Series& s)
    {
        Figure      out;
        std::string error;
        EXPECT_TRUE(build_spectrum_figure(out, s, SpectrumView::Spectrum, error)) << error;
        return out.tab_title();
    };
    EXPECT_EQ(tab(ulog), "Spectrum: sensor_gyro.x (flight1)");
    EXPECT_EQ(tab(mcap), "Spectrum: sensor_gyro.x (run2)");
    EXPECT_EQ(tab(plain), "Spectrum: sensor_gyro.x");
}

TEST(SpectrumFigure, TooFewSamplesIsAnError)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 20, 100.0, 5.0);
    auto& series = source.subplot(1, 1, 1).line(x, y);

    for (SpectrumView view : {SpectrumView::Spectrum, SpectrumView::Spectrogram})
    {
        Figure      out;
        std::string error;
        EXPECT_FALSE(build_spectrum_figure(out, series, view, error));
        EXPECT_NE(error.find("too few samples"), std::string::npos) << error;
        EXPECT_TRUE(out.axes().empty() || out.axes().front()->series().empty());
    }
}

TEST(SpectrumFigure, OtherSeriesTypesAreAnError)
{
    Figure             source;
    std::vector<float> grid(64 * 64, 1.0f);
    auto&              image = source.subplot(1, 1, 1).imshow(grid, 64, 64);

    Figure      out;
    std::string error;
    EXPECT_FALSE(build_spectrum_figure(out, image, SpectrumView::Spectrum, error));
    EXPECT_FALSE(error.empty());
}

// S5-09: x that goes back in time (unsorted rows, an x-y curve) has no
// spectrum; the samples would be read as a time series in the wrong order.
TEST(SpectrumFigure, XOutOfTimeOrderIsAnError)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    std::swap(x[100], x[2000]);
    auto& series = source.subplot(1, 1, 1).line(x, y);

    for (SpectrumView view : {SpectrumView::Spectrum, SpectrumView::Spectrogram})
    {
        Figure      out;
        std::string error;
        EXPECT_FALSE(build_spectrum_figure(out, series, view, error));
        EXPECT_NE(error.find("not in time order"), std::string::npos) << error;
        EXPECT_NE(error.find("point 101"), std::string::npos) << error;
    }

    // Repeated time stamps are no reason to refuse.
    std::vector<float> xs, ys;
    sine(xs, ys, 400, 100.0, 5.0);
    xs[11]            = xs[10];
    auto&       steps = source.subplot(1, 1, 1).line(xs, ys);
    Figure      out;
    std::string error;
    EXPECT_TRUE(build_spectrum_figure(out, steps, SpectrumView::Spectrum, error)) << error;
}

// S5-10: window, segment length, overlap and scale are options.
TEST(SpectrumFigure, SettingsChangeTheSpectrum)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("sig");

    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
        << error;

    auto bins = [](const Figure& fig)
    { return dynamic_cast<const LineSeries*>(fig.axes().front()->series().front().get()); };

    Figure fig;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error)) << error;
    EXPECT_EQ(bins(fig)->y_data().size(), 257u);   // 512-sample segments
    // S5-11: the dB scale names its reference.
    EXPECT_EQ(fig.axes().front()->ylabel(), "PSD [dB re 1 unit\xC2\xB2/Hz]");
    EXPECT_EQ(fig.axes().front()->title(), "Spectrum of sig");

    // Redrawn in place with 256-sample Hamming segments, linear PSD.
    SpectrumSettings s;
    s.window  = SpectralWindow::Hamming;
    s.nperseg = 256;
    s.overlap = 0.75;
    s.linear  = true;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error, s)) << error;
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes().front()->series().size(), 1u);
    const auto* line = bins(fig);
    ASSERT_EQ(line->y_data().size(), 129u);
    EXPECT_EQ(fig.axes().front()->ylabel(), "PSD [unit\xC2\xB2/Hz]");
    EXPECT_NE(fig.axes().front()->title().find("Hamming, 256-sample segments, 75 % overlap"),
              std::string::npos)
        << fig.axes().front()->title();
    for (float v : line->y_data())
        EXPECT_GE(v, 0.0f);   // linear PSD, not dB

    // A segment longer than the series uses the longest that fits.
    s.nperseg = 16384;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error, s)) << error;
    EXPECT_EQ(bins(fig)->y_data().size(), 1025u);   // 2048-sample segments

    // The spectrogram takes the segment length too.
    src.view  = SpectrumView::Spectrogram;
    s         = SpectrumSettings{};
    s.nperseg = 64;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error, s)) << error;
    const auto* image =
        dynamic_cast<const ImageSeries*>(fig.axes().front()->series().front().get());
    ASSERT_NE(image, nullptr);
    EXPECT_EQ(image->rows(), 33u);
}

// On the amplitude scale the peak of a sine is its amplitude, whatever the window.
TEST(SpectrumFigure, TheAmplitudeScaleReadsTheAmplitudeOfASine)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);   // the middle of a bin of 512 samples
    for (float& v : y)
        v = 4.0f + 2.5f * v;
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("sig");
    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
        << error;
    for (const SpectralWindow window :
         {SpectralWindow::Hann, SpectralWindow::Hamming, SpectralWindow::Rectangular})
    {
        SCOPED_TRACE(spectral_window_name(window));
        SpectrumSettings s;
        s.window    = window;
        s.amplitude = true;
        Figure fig;
        ASSERT_TRUE(build_spectrum_figure(fig, src, error, s)) << error;
        const Axes& ax   = *fig.axes().front();
        const auto* line = dynamic_cast<const LineSeries*>(ax.series().front().get());
        ASSERT_NE(line, nullptr);
        EXPECT_NEAR(*std::ranges::max_element(line->y_data()), 2.5f, 0.025f);
        EXPECT_EQ(ax.ylabel(), "Amplitude [unit]");
        EXPECT_EQ(spectrum_settings_of(*fig.spectrum()), s);
    }
}

// A drifting signal: taking off the mean leaves the drift in the lowest bins, a line takes it
// off too, and without either the 0 Hz bin holds the offset.
TEST(SpectrumFigure, DetrendTakesOffTheMeanALineOrNothing)
{
    Figure             source;
    std::vector<float> x(4000), y(4000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i) / 200.0f;
        y[i] = 5.0f + 3.0f * x[i];
    }
    auto&          series = source.subplot(1, 1, 1).line(x, y);
    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
        << error;
    const auto bins = [&](SpectralDetrend detrend)
    {
        SpectrumSettings s;
        s.window  = SpectralWindow::Rectangular;
        s.linear  = true;
        s.detrend = detrend;
        Figure fig;
        EXPECT_TRUE(build_spectrum_figure(fig, src, error, s)) << error;
        EXPECT_EQ(spectrum_settings_of(*fig.spectrum()), s);
        const auto y_data =
            dynamic_cast<const LineSeries&>(*fig.axes().front()->series().front()).y_data();
        return std::vector<float>(y_data.begin(), y_data.end());
    };
    const auto none = bins(SpectralDetrend::None);
    const auto mean = bins(SpectralDetrend::Mean);
    const auto line = bins(SpectralDetrend::Linear);
    EXPECT_GT(none[0], 100.0f);
    EXPECT_LT(mean[0], 1e-6f);
    EXPECT_GT(mean[1], 0.1f);
    EXPECT_LT(*std::ranges::max_element(line), 1e-6f);
    EXPECT_EQ(SpectrumSettings{}.detrend, SpectralDetrend::Mean);
}

// The title tells what of the series the spectrum is made of.
TEST(SpectrumFigure, TheTitleTellsOfPausesAndUnevenSamples)
{
    std::vector<double> x, y;
    for (int i = 0; i < 4000; ++i)
    {
        if (i % 12 == 5)
            continue;   // a lost sample
        const double t = i / 200.0;
        x.push_back(i < 1000 ? t : t + 5.0);
        y.push_back(std::sin(2.0 * std::numbers::pi * 12.5 * t));
    }
    Figure source;
    auto&  series = source.subplot(1, 1, 1).line(x, y);
    series.label("gyro");

    Figure      out;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out, series, SpectrumView::Spectrum, error)) << error;
    EXPECT_EQ(out.axes().front()->title(),
              "Spectrum of gyro (20.0 of 25.0 s used, 1 pause; uneven sampling, resampled at "
              "200 Hz)");
    Figure image;
    ASSERT_TRUE(build_spectrum_figure(image, series, SpectrumView::Spectrogram, error)) << error;
    EXPECT_NE(image.axes().front()->title().find("1 pause; uneven sampling"), std::string::npos)
        << image.axes().front()->title();
}

// S5-32: the spectrum of a live series says it is a snapshot (how much data,
// taken when), and Refresh reads the series again with its new samples.
TEST(SpectrumFigure, LiveSourceIsASnapshotThatRefreshes)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);   // 20 s at 200 Hz
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("roll");

    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
        << error;
    EXPECT_EQ(src.series_id, series.instance_id());
    EXPECT_EQ(spectrum_snapshot_note(src), "");   // a file: no note

    src.live  = true;
    src.taken = "12:01:03";
    Figure fig;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error)) << error;
    EXPECT_EQ(fig.axes().front()->title(),
              "Spectrum of roll (snapshot: 20.0 s of data, taken 12:01:03)");

    // 20 s more data arrive; Refresh reads all 40 s.
    std::vector<float> x2, y2;
    sine(x2, y2, 8000, 200.0, 12.5);
    series.set_x(x2);
    series.set_y(y2);
    ASSERT_TRUE(refresh_spectrum_source(src, "12:01:30", error)) << error;
    EXPECT_EQ(src.t.size(), 8000u);
    EXPECT_TRUE(src.live);
    EXPECT_EQ(src.series_id, series.instance_id());
    ASSERT_TRUE(build_spectrum_figure(fig, src, error)) << error;
    EXPECT_EQ(fig.axes().front()->title(),
              "Spectrum of roll (snapshot: 40.0 s of data, taken 12:01:30)");
}

// The figure records how it was made in its document (FigureSpectrum): a
// successful build stores the view, the settings and the source name; a
// failed build leaves the record as it was.
TEST(SpectrumFigure, BuildRecordsTheSpectrumInTheFigure)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("gyro");

    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Milliseconds, src, error))
        << error;

    SpectrumSettings settings;
    settings.window  = SpectralWindow::Hamming;
    settings.nperseg = 256;
    settings.overlap = 0.75;
    settings.linear  = true;

    Figure fig;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error, settings)) << error;
    ASSERT_TRUE(fig.spectrum().has_value());
    const FigureSpectrum sp = *fig.spectrum();
    EXPECT_EQ(sp.view, static_cast<std::uint8_t>(SpectrumView::Spectrum));
    EXPECT_EQ(sp.window, static_cast<std::uint8_t>(SpectralWindow::Hamming));
    EXPECT_EQ(sp.nperseg, 256u);
    EXPECT_DOUBLE_EQ(sp.overlap, 0.75);
    EXPECT_TRUE(sp.linear);
    EXPECT_EQ(sp.unit, static_cast<std::uint8_t>(SpectrumTimeUnit::Milliseconds));
    EXPECT_EQ(sp.source, "gyro");
    EXPECT_FALSE(sp.live);
    EXPECT_TRUE(sp.taken.empty());

    // Too few samples: the build fails and the figure's record stays unset.
    std::vector<float> xf, yf;
    sine(xf, yf, 20, 100.0, 5.0);
    Figure         short_source;
    auto&          short_series = short_source.subplot(1, 1, 1).line(xf, yf);
    SpectrumSource few;
    ASSERT_TRUE(spectrum_source(short_series,
                                SpectrumView::Spectrum,
                                SpectrumTimeUnit::Seconds,
                                few,
                                error))
        << error;
    Figure out;
    EXPECT_FALSE(build_spectrum_figure(out, few, error)) << error;
    EXPECT_FALSE(out.spectrum().has_value());
}

// Spectrum Options redraws in one undo step: the step holds the settings and
// the samples of both redraws, and undo() brings back the first ones.
TEST(SpectrumFigure, RedrawIsOneUndoStepThatRestoresSettings)
{
    Figure             source;
    std::vector<float> x, y;
    sine(x, y, 4000, 200.0, 12.5);
    auto& series = source.subplot(1, 1, 1).line(x, y);
    series.label("sig");

    SpectrumSource src;
    std::string    error;
    ASSERT_TRUE(
        spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
        << error;

    auto bins = [](const Figure& fig)
    { return dynamic_cast<const LineSeries*>(fig.axes().front()->series().front().get()); };

    Figure      fig;
    UndoManager undo;
    ASSERT_TRUE(build_spectrum_figure(fig, src, error)) << error;
    const auto first_bins = bins(fig)->y_data();   // 512-sample segments
    ASSERT_EQ(first_bins.size(), 257u);
    const std::vector<float> first(first_bins.begin(), first_bins.end());

    SpectrumSettings s;
    s.window  = SpectralWindow::Hamming;
    s.nperseg = 256;
    s.overlap = 0.75;
    ASSERT_TRUE(redraw_spectrum(&undo, fig, src, s, "Spectrum options", error)) << error;
    ASSERT_TRUE(fig.spectrum().has_value());
    EXPECT_EQ(spectrum_settings_of(*fig.spectrum()), s);
    ASSERT_EQ(undo.undo_count(), 1u);
    ASSERT_EQ(bins(fig)->y_data().size(), 129u);   // 256-sample segments

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(undo.undo_count(), 0u);
    ASSERT_TRUE(fig.spectrum().has_value());
    EXPECT_EQ(spectrum_settings_of(*fig.spectrum()), SpectrumSettings{});
    const auto* line = bins(fig);
    ASSERT_NE(line, nullptr);
    const auto yb = line->y_data();
    ASSERT_EQ(yb.size(), first.size());
    for (size_t i = 0; i < yb.size(); ++i)
        EXPECT_FLOAT_EQ(yb[i], first[i]) << i;

    // Without a manager the redraw still draws (edit_structure runs it).
    EXPECT_TRUE(redraw_spectrum(nullptr, fig, src, s, "Spectrum options", error)) << error;
    EXPECT_EQ(undo.undo_count(), 0u);
}

// Refresh finds the source series by its id: once its figure (and the series
// with it) is destroyed, the refresh fails.
TEST(SpectrumFigure, RefreshFailsOnceTheSourceIsGone)
{
    SpectrumSource src;
    {
        Figure             source;
        std::vector<float> x, y;
        sine(x, y, 4000, 200.0, 12.5);
        auto&       series = source.subplot(1, 1, 1).line(x, y);
        std::string error;
        ASSERT_TRUE(
            spectrum_source(series, SpectrumView::Spectrum, SpectrumTimeUnit::Seconds, src, error))
            << error;
        EXPECT_NE(src.series_id, 0u);
    }   // the figure and its series are destroyed here

    std::string error;
    EXPECT_FALSE(refresh_spectrum_source(src, "12:01:30", error));
    EXPECT_EQ(error, "its source series is gone");
}

// 24 hours into a 1 kHz stream the times, as floats, are 1/128 s apart: eight
// samples at once.
TEST(SpectrumFigure, LongStreamsKeepTheirSampleRate)
{
    Figure source;
    auto&  series = source.subplot(1, 1, 1).line();
    series.append(1.7e9, 0.0);   // the origin
    for (int i = 0; i < 4000; ++i)
        series.append(1.7e9 + 86'400.0 + i * 1e-3,
                      std::sin(2.0 * std::numbers::pi * 50.0 * i * 1e-3));
    series.trim_to_max_points(4000);

    Figure      out;
    std::string error;
    ASSERT_TRUE(build_spectrum_figure(out, series, SpectrumView::Spectrum, error)) << error;
    const auto& line = dynamic_cast<const LineSeries&>(*out.axes().front()->series().front());
    const auto  db   = line.y_data();
    const auto  peak = std::max_element(db.begin(), db.end()) - db.begin();
    EXPECT_NEAR(line.x_offset() + line.x_data()[static_cast<size_t>(peak)], 50.0, 1.0);
    EXPECT_NEAR(line.x_offset() + line.x_data().back(), 500.0, 1.0);   // Nyquist
}

namespace
{
// 20 s at 200 Hz: a 10 Hz tone, then from 10 s on one of 40 Hz.
struct TwoTones
{
    std::vector<double> x, y;
    Figure              fig;
    Axes&               ax = fig.subplot(1, 1, 1);
    LineSeries*         line;

    TwoTones()
    {
        for (int i = 0; i < 4000; ++i)
        {
            x.push_back(i * 0.005);
            y.push_back(std::sin(2.0 * std::numbers::pi * (x[i] < 10.0 ? 10.0 : 40.0) * x[i]));
        }
        line = &ax.line(x, y);
        line->label("gyro");
    }
    SpectrumSource source(SpectrumView view = SpectrumView::Spectrum)
    {
        SpectrumSource out;
        std::string    error;
        EXPECT_TRUE(spectrum_source(*line,
                                    view,
                                    SpectrumTimeUnit::Seconds,
                                    out,
                                    error,
                                    spectrum_range(&ax, *line)))
            << error;
        return out;
    }
};

double peak_hz(const Figure& spectrum)
{
    const auto*  s  = dynamic_cast<const LineSeries*>(spectrum.axes()[0]->series()[0].get());
    const auto   db = s->y_data();
    const size_t at = std::max_element(db.begin(), db.end()) - db.begin();
    return s->x_offset() + s->x_data()[at];
}
}   // namespace

// QA S7-16: of a plot that is zoomed in, the spectrum is of the samples in view.
TEST(SpectrumFigure, UsesTheSamplesInView)
{
    TwoTones    p;
    std::string error;
    p.ax.xlim(-1.0, 21.0);
    EXPECT_EQ(p.source().t.size(), 4000u);
    EXPECT_FALSE(p.source().range.has_value());

    p.ax.xlim(18.0, 12.0);   // from high to low shows the same samples
    SpectrumSource part = p.source();
    ASSERT_TRUE(part.range.has_value());
    EXPECT_EQ(part.t.size(), 1201u);
    Figure out;
    ASSERT_TRUE(build_spectrum_figure(out, part, error)) << error;
    EXPECT_NEAR(peak_hz(out), 40.0, 1.0);
    EXPECT_EQ(out.axes()[0]->title(), "Spectrum of gyro (x 12 to 18)");

    // Refresh reads the same part, wherever the plot is now.
    p.ax.xlim(0.0, 5.0);
    ASSERT_TRUE(refresh_spectrum_source(part, "", error)) << error;
    EXPECT_EQ(part.t.size(), 1201u);
    EXPECT_EQ(part.range->text, "x 12 to 18");

    // Too few in view says what to do.
    p.ax.xlim(5.0, 5.1);
    SpectrumSource few;
    EXPECT_FALSE(spectrum_source(*p.line,
                                 SpectrumView::Spectrum,
                                 SpectrumTimeUnit::Seconds,
                                 few,
                                 error,
                                 spectrum_range(&p.ax, *p.line)));
    EXPECT_NE(error.find("zoom out"), std::string::npos) << error;

    // The view of a live plot moves on: all of its samples.
    p.ax.presented_buffer(5.0f);
    EXPECT_FALSE(spectrum_range(&p.ax, *p.line).has_value());

    // That of a recording in such a plot (a ROS bag), or of a paused one, does not.
    p.ax.presented_buffer(0.0f);
    EXPECT_FALSE(spectrum_range(&p.ax, *p.line).has_value());   // all of it is in view
    p.ax.xlim(12.0, 18.0);
    const auto in_view = spectrum_range(&p.ax, *p.line);
    ASSERT_TRUE(in_view.has_value());
    EXPECT_EQ(in_view->text, "x 12 to 18");
}

// QA S7-20: the same spectrum again is the tab that is open, not a copy of it.
TEST(SpectrumFigure, ShownAgainGoesToItsTab)
{
    TwoTones                           p;
    FigureRegistry                     registry;
    FigureManager                      figures(registry);
    std::map<FigureId, SpectrumSource> open;
    UndoManager                        undo;
    std::string                        error;
    const auto show = [&](SpectrumView view = SpectrumView::Spectrum, SpectrumSettings with = {})
    { return show_spectrum(figures, open, p.source(view), with, &undo, error); };

    const size_t   before = figures.count();
    const FigureId whole  = show();
    ASSERT_NE(whole, INVALID_FIGURE_ID) << error;
    const FigureId image = show(SpectrumView::Spectrogram);
    EXPECT_NE(image, whole);
    EXPECT_EQ(show(), whole);
    EXPECT_EQ(figures.active_index(), whole);
    EXPECT_EQ(figures.count(), before + 2);
    EXPECT_FALSE(undo.can_undo()) << "nothing was drawn again";

    // Another part, or other settings, is another spectrum.
    p.ax.xlim(12.0, 18.0);
    EXPECT_NE(show(), whole);
    p.ax.clear_xlim();
    EXPECT_NE(show(SpectrumView::Spectrum, {.linear = true}), whole);
    EXPECT_EQ(figures.count(), before + 4);

    // New samples are drawn in the open tab.
    for (size_t i = 0; i < p.y.size(); ++i)
        p.y[i] = std::sin(2.0 * std::numbers::pi * 25.0 * p.x[i]);
    p.line->set_y(std::span<const double>(p.y));
    EXPECT_EQ(show(), whole);
    EXPECT_NEAR(peak_hz(*figures.get_figure(whole)), 25.0, 1.0);
    EXPECT_TRUE(undo.can_undo());

    // After an undo the tab shows the old samples: drawn again, but not after a redo.
    ASSERT_TRUE(undo.undo());
    EXPECT_GT(std::abs(peak_hz(*figures.get_figure(whole)) - 25.0), 5.0);
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(show(), whole);
    EXPECT_EQ(undo.undo_count(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(show(), whole);
    EXPECT_NEAR(peak_hz(*figures.get_figure(whole)), 25.0, 1.0);

    // A closed one opens again.
    figures.close_figure(whole);
    const FigureId again = show();
    EXPECT_NE(again, whole);
    EXPECT_NE(figures.get_figure(again), nullptr);
}
