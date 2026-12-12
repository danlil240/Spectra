#include "math/spectrum_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace spectra
{

size_t default_spectrum_segment(size_t n)
{
    constexpr size_t kMinSamples = 64;
    constexpr size_t kMaxSegment = 8192;
    if (n < kMinSamples)
        return 0;
    size_t p = 1;
    while (p * 2 <= n / 4 && p * 2 <= kMaxSegment)
        p *= 2;
    return p;
}

namespace
{

size_t resolve_nperseg(size_t n, const SpectrumOptions& opts)
{
    return opts.nperseg != 0 ? opts.nperseg : default_spectrum_segment(n);
}

}   // namespace

PsdResult series_psd(std::span<const double> t_s,
                     std::span<const float>  values,
                     const SpectrumOptions&  opts)
{
    const size_t nperseg = resolve_nperseg(values.size(), opts);
    if (nperseg == 0)
    {
        PsdResult r;
        r.error = "too few samples for a spectrum (need at least 64, have "
                  + std::to_string(values.size()) + ")";
        return r;
    }
    return welch_psd(t_s, values, nperseg, opts.overlap, opts.window);
}

SpectrogramResult series_spectrogram(std::span<const double> t_s,
                                     std::span<const float>  values,
                                     const SpectrumOptions&  opts)
{
    const size_t nperseg = resolve_nperseg(values.size(), opts);
    if (nperseg == 0)
    {
        SpectrogramResult r;
        r.error = "too few samples for a spectrogram (need at least 64, have "
                  + std::to_string(values.size()) + ")";
        return r;
    }
    return spectrogram(t_s, values, nperseg, opts.overlap, opts.window);
}

// ---------------------------------------------------------------------------
// Spectrum
// ---------------------------------------------------------------------------

SpectrumSeries spectrum_series(std::span<const double> t_seconds,
                               std::span<const float>  values,
                               const SpectrumOptions&  opts)
{
    SpectrumSeries  out;
    const PsdResult psd = series_psd(t_seconds, values, opts);
    if (!psd.ok())
    {
        out.error = psd.error.empty() ? std::string("no spectrum") : psd.error;
        return out;
    }
    out.irregular_sampling = psd.irregular_sampling;
    out.frequency_hz       = psd.frequency_hz;
    out.psd                = psd.psd;
    out.nperseg            = psd.nperseg;
    out.db.resize(psd.psd.size());
    for (size_t i = 0; i < psd.psd.size(); ++i)
    {
        const double p = psd.psd[i];
        const double d = p > 0.0 ? 10.0 * std::log10(p) : static_cast<double>(kSpectrumFloorDb);
        out.db[i] =
            std::isfinite(d) ? std::max(static_cast<float>(d), kSpectrumFloorDb) : kSpectrumFloorDb;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Spectrogram
// ---------------------------------------------------------------------------

size_t spectrogram_nperseg(size_t n)
{
    if (n < 64)
        return 0;
    const double target = 2.0 * std::sqrt(static_cast<double>(n));
    size_t       p      = 16;
    while (p < 4096 && static_cast<double>(p * 2) <= target)
        p *= 2;
    return p;
}

std::pair<std::vector<double>, std::vector<float>> mark_gaps(std::span<const double> t,
                                                             std::span<const float>  v,
                                                             double                  samples)
{
    const size_t        n = std::min(t.size(), v.size());
    std::vector<double> steps;
    for (size_t i = 1; i < n; ++i)
        if (t[i] > t[i - 1])
            steps.push_back(t[i] - t[i - 1]);
    double longest = std::numeric_limits<double>::infinity();
    if (!steps.empty())
    {
        const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
        std::nth_element(steps.begin(), mid, steps.end());
        longest = *mid * samples;
    }
    std::pair<std::vector<double>, std::vector<float>> out;
    out.first.reserve(n);
    out.second.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        if (i > 0 && t[i] - t[i - 1] > longest)
        {
            out.first.push_back(0.5 * (t[i - 1] + t[i]));
            out.second.push_back(std::numeric_limits<float>::quiet_NaN());
        }
        out.first.push_back(t[i]);
        out.second.push_back(v[i]);
    }
    return out;
}

SpectrogramImage spectrogram_image(std::span<const double> t_seconds,
                                   std::span<const float>  values,
                                   const SpectrumOptions&  options)
{
    SpectrogramImage out;
    SpectrumOptions  opts = options;
    if (opts.nperseg == 0)
        opts.nperseg = spectrogram_nperseg(values.size());
    const auto [gap_t, gap_v] =
        mark_gaps(t_seconds, values, 0.5 * static_cast<double>(opts.nperseg));
    const SpectrogramResult r = series_spectrogram(gap_t, gap_v, opts);
    if (!r.ok())
    {
        out.error = r.error.empty() ? std::string("no spectrogram") : r.error;
        return out;
    }

    // The columns of the result are one segment apart in samples, not in time: after a dropout
    // they are further apart.  The image has columns of equal width, so a gap stays a gap.
    const double step  = static_cast<double>(r.nperseg) * (1.0 - opts.overlap) / r.sample_rate_hz;
    const double first = r.time_s.front();
    const double span  = std::max(0.0, r.time_s.back() - first);
    const double want  = std::floor(span / step + 0.5) + 1.0;
    out.cols = want < static_cast<double>(kSpectrogramMaxColumns) ? static_cast<size_t>(want)
                                                                  : kSpectrogramMaxColumns;
    const double width = out.cols > 1 ? span / static_cast<double>(out.cols - 1) : step;
    out.rows           = r.rows;
    out.nperseg        = r.nperseg;
    out.t0             = first - 0.5 * width;
    out.t1             = first + (static_cast<double>(out.cols) - 0.5) * width;
    const double df    = r.sample_rate_hz / static_cast<double>(r.nfft);
    out.f0             = -0.5 * df;
    out.f1             = r.frequency_hz.front() + 0.5 * df;

    out.db.assign(out.rows * out.cols, std::numeric_limits<float>::quiet_NaN());
    size_t src = 0;
    for (size_t c = 0; c < out.cols; ++c)
    {
        const double t = first + static_cast<double>(c) * width;
        while (src + 1 < r.cols && std::abs(r.time_s[src + 1] - t) <= std::abs(r.time_s[src] - t))
            ++src;
        if (std::abs(r.time_s[src] - t) > std::max(width, step))
            continue;
        for (size_t row = 0; row < out.rows; ++row)
            out.db[row * out.cols + c] = r.db[row * r.cols + src];
    }

    // Colours from the 5th percentile to the maximum: a constant stretch is at the -300 dB
    // floor and would leave no contrast for the rest.
    std::vector<float> sorted;
    sorted.reserve(out.db.size());
    for (float v : out.db)
        if (std::isfinite(v))
            sorted.push_back(v);
    if (sorted.empty())
    {
        out.error = "no spectrogram";
        return out;
    }
    const auto low = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 20);
    std::nth_element(sorted.begin(), low, sorted.end());
    const float p5 = *low;
    out.db_max     = *std::max_element(low, sorted.end());
    out.db_min     = std::max(p5, out.db_max - kSpectrogramRangeDb);
    if (!(out.db_min < out.db_max))
        out.db_min = out.db_max - 1.0f;
    return out;
}

}   // namespace spectra
