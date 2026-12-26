#include "draw/state_bands.hpp"

#include <algorithm>
#include <cmath>

#include "core/legend_layout.hpp"

namespace spectra
{

namespace
{
constexpr double MIN_BAND_PX    = 2.0;
constexpr float  NAME_PADDING   = 3.0f;
constexpr float  FILL_STRENGTH  = 0.5f;
constexpr size_t SAMPLE_COLOURS = 3;
}   // namespace

std::vector<StateBand> state_bands(const StateStrip& strip, const DataMap2D& map, bool whole_pixels)
{
    std::vector<StateBand> bands;
    const StateSeries&     s     = *strip.series;
    const auto             runs  = s.runs();
    const double           left  = strip.row.x;
    const double           right = left + strip.row.w;
    if (runs.empty() || !(right - left > MIN_BAND_PX) || !(strip.row.h > 0.0f))
        return bands;

    // From left to right on a reversed axis too: that one is mirrored.
    const bool reversed = map.x_max < map.x_min;
    const auto pixel    = [&](double x)
    {
        const double at = map.map_x(x + s.x_offset());
        if (std::isnan(at))   // zero and below on a log axis
            return left - 1.0;
        return std::clamp(reversed ? left + right - at : at, left - 1.0, right + 1.0);
    };
    const auto snap = [whole_pixels](double at) { return whole_pixels ? std::round(at) : at; };

    double pen = left;
    for (auto it = runs.begin(); pen < right;)
    {
        it = std::partition_point(it,
                                  runs.end(),
                                  [&](const StateRun& r)
                                  {
                                      const double end = pixel(r.end);
                                      return end < pen || (end == pen && pixel(r.begin) < pen);
                                  });
        if (it == runs.end())
            break;
        const double begin = pixel(it->begin);
        if (begin > right)
            break;
        const double x0 = std::min(std::max(begin, pen), right - MIN_BAND_PX);
        const double x1 = std::min(std::max(pixel(it->end), x0 + MIN_BAND_PX), right);
        pen             = std::max(x1, pen + 1e-3);
        const double a  = snap(x0);
        const double b  = std::max(snap(x1), a + (whole_pixels ? 1.0 : 0.0));
        if (!bands.empty() && bands.back().state == it->state
            && bands.back().box.x + bands.back().box.w >= static_cast<float>(a) - 0.01f)
            bands.back().box.w = static_cast<float>(b) - bands.back().box.x;
        else
            bands.push_back(
                {Rect{static_cast<float>(a), strip.row.y, static_cast<float>(b - a), strip.row.h},
                 it->state});
    }
    if (reversed)
        for (StateBand& band : bands)
            band.box.x = static_cast<float>(left + right) - band.box.x - band.box.w;
    return bands;
}

bool state_name_fits(const StateBand& band, float width, float line_height)
{
    return width + 2.0f * NAME_PADDING <= band.box.w && line_height <= band.box.h;
}

Color state_fill(const Color& state, const Color& background)
{
    const auto mixed = [](float c, float under) { return under + (c - under) * FILL_STRENGTH; };
    return {mixed(state.r, background.r),
            mixed(state.g, background.g),
            mixed(state.b, background.b),
            1.0f};
}

Color state_ink(const Color& fill, const Color& text)
{
    const Color ink = legend_layout::label_ink(text, fill, fill);
    if (legend_layout::wcag_contrast(ink, fill) >= legend_layout::LABEL_MIN_CONTRAST)
        return ink;
    // A fill of middle brightness: the inks of labels are not quite black and white.
    const Color black{0.0f, 0.0f, 0.0f, 1.0f};
    const Color white{1.0f, 1.0f, 1.0f, 1.0f};
    return legend_layout::wcag_contrast(black, fill) >= legend_layout::wcag_contrast(white, fill)
               ? black
               : white;
}

std::vector<Color> state_sample(const StateSeries& s, const Color& background)
{
    std::vector<Color> out;
    for (size_t i = 0; i < std::min(s.state_names().size(), SAMPLE_COLOURS); ++i)
        out.push_back(state_fill(s.state_color(i), background));
    return out;
}

}   // namespace spectra
