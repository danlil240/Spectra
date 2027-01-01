#include "limit_draws.hpp"

#include "draw/data_palette.hpp"

namespace spectra
{

LimitColors limit_colors(const Color& warning,
                         const Color& alarm,
                         const Color& series,
                         const Color& canvas)
{
    const Color shown_alarm = ui::shade_apart_from(alarm, series, warning, canvas);
    return {.warning = ui::shade_apart_from(warning, series, shown_alarm, canvas),
            .alarm   = shown_alarm};
}

void split_at_limits(const Series& series, const LimitColors& colors, SeriesDraws& draws)
{
    if (!checks_limits(series))
        return;
    const LimitBands bands = limit_bands(series.value_limits());
    if (bands.count == 1 && bands.begin()->level == LimitLevel::Normal)
        return;

    std::vector<SeriesPrimitive> split;
    split.reserve(draws.items().size() * bands.count);
    for (const LimitBand& band : bands)
        for (SeriesPrimitive p : draws.items())
        {
            p.band = band;
            if (band.level != LimitLevel::Normal)
            {
                const Color& c = band.level == LimitLevel::Alarm ? colors.alarm : colors.warning;
                p.color        = Color{c.r, c.g, c.b, p.color.a};
                p.flat         = true;   // not through the colormap
                // Few samples among many: they are not to fade with the others.
                p.density = false;
            }
            split.push_back(p);
        }
    draws.replace(std::move(split));
}

}   // namespace spectra
