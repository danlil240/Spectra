#pragma once

#include <cmath>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <string>

namespace spectra::ui
{

// Format a data coordinate for tooltips, data labels and crosshair labels.
// Large values (Unix timestamps, 1e7 + small variations) use fixed notation
// with up to three decimals, because the short %g form would print the same
// "1e+07" for every point; trailing zeros are dropped, so an integer reads
// 3577567, not 3577567.000 (S3-38).  Other values use `sig_digits`
// significant digits.
inline std::string format_readout_value(double v, int sig_digits)
{
    const double av = std::abs(v);
    if (av >= 1e6 && av < 1e12)
    {
        std::string out = std::format("{:.3f}", v);
        out.erase(out.find_last_not_of('0') + 1);
        if (out.back() == '.')
            out.pop_back();
        return out;
    }
    return std::format("{:.{}g}", v, sig_digits);
}

// Shortest text that reads back as the sample it shows: @p stored + @p offset,
// @p stored kept as a float when @p single.  0.3f reads 0.3, not 0.30000001.
inline std::string format_sample(double stored, double offset = 0.0, bool single = false)
{
    const double v = stored + offset;
    if (!std::isfinite(v))
        return format_readout_value(v, 8);
    const double av        = std::abs(v);
    const bool   fixed     = av == 0.0 || (av >= 1e-4 && av < 1e15);
    const auto   same_text = [&](const std::string& text)
    {
        const double read = std::strtod(text.c_str(), nullptr);
        if (single)
            return static_cast<float>(read - offset) == static_cast<float>(stored);
        return read == v;
    };
    for (int digits = 0; digits <= 17; ++digits)
    {
        std::string text =
            fixed ? std::format("{:.{}f}", v, digits) : std::format("{:.{}e}", v, digits);
        if (same_text(text))
            return text;
    }
    return std::format("{:.17g}", v);
}

// Compact data coordinate for crosshair axis labels, which sit in a small box
// on the plot edge.  `resolution` is the data distance one screen pixel spans
// at the value (0 = unknown); the label carries just enough digits to resolve
// it, %.6g-style otherwise.  The result never exceeds `max_chars` characters:
// fixed notation when it fits, else scientific with the mantissa shortened, so
// epoch-sized values (1.7e9) cannot overflow the label.
inline std::string format_compact_value(double v, double resolution = 0.0, size_t max_chars = 12)
{
    if (std::isnan(v))
        return "nan";
    if (std::isinf(v))
        return v > 0.0 ? "inf" : "-inf";
    if (v == 0.0)
        return "0";
    max_chars = std::max<size_t>(max_chars, 7);   // room for "-1e+300"

    int sig = 6;
    if (resolution > 0.0 && std::isfinite(resolution))
    {
        // Fixed notation with as many decimals as one pixel needs.
        const int decimals =
            std::max(0, static_cast<int>(std::ceil(-std::log10(resolution) - 1e-9)));
        // Closer to zero than a pixel resolves (e.g. 1e-17 at a zero crossing): zero.
        if (std::abs(v) < resolution * 0.5)
            return decimals <= 6 ? std::format("{:.{}f}", 0.0, decimals) : "0";
        if (decimals <= 6 && std::abs(v) >= 1e-4)
        {
            const std::string fixed = std::format("{:.{}f}", v, decimals);
            if (fixed.size() <= max_chars)
                return fixed;
        }
        const double digits = std::log10(std::abs(v) / resolution);
        sig                 = std::clamp(static_cast<int>(std::ceil(digits)) + 1, 3, 15);
    }
    for (int s = sig; s >= 1; --s)
    {
        std::string out = std::format("{:.{}g}", v, s);
        if (out.size() <= max_chars)
            return out;
    }
    return std::format("{:.0e}", v);
}

// A 3D coordinate (3D hover tooltip, status bar): the digits that one part
// in a thousand of the axis span @p span resolves (0.051 on a -1..1 axis, not
// 0.0512822, S3-25); five significant digits when the span is unknown (0).
inline std::string format_3d_value(double v, double span)
{
    if (span > 0.0 && std::isfinite(span))
        return format_compact_value(v, span * 1e-3, 16);
    return format_readout_value(v, 5);
}

// Status-bar cursor readout: "X: …  Y: …" over a 2D axes, "X: …  Y: …  Z: …"
// over a 3D one (the picked point, digits from the axis spans when known),
// dashes when there is nothing to read.
inline std::string format_status_cursor(bool   valid,
                                        bool   is_3d,
                                        double x,
                                        double y,
                                        double z,
                                        double x_span = 0.0,
                                        double y_span = 0.0,
                                        double z_span = 0.0)
{
    if (is_3d)
    {
        if (!valid)
            return "X: —  Y: —  Z: —";
        return std::format("X: {}  Y: {}  Z: {}",
                           format_3d_value(x, x_span),
                           format_3d_value(y, y_span),
                           format_3d_value(z, z_span));
    }
    if (!valid)
        return "X: —  Y: —";
    return std::format("X: {:.4f}  Y: {:.4f}", x, y);
}

}   // namespace spectra::ui
