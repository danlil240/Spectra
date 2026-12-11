// "Show Spectrum" / "Show Spectrogram" of a plotted series in the main app
// (ui/figures/spectrum_figure.hpp).

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "ui/figures/spectrum_figure.hpp"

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
    EXPECT_EQ(ax.title(), "Spectrum of gyro");
    EXPECT_EQ(out.tab_title(), "Spectrum: gyro");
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
    EXPECT_EQ(out.tab_title(), "Spectrogram: series");   // no label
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
