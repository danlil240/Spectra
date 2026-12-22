#include "draw/series_module.hpp"

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// Named here, not self-registered: a static library would drop a module whose
// file nothing refers to.
constexpr const SeriesModule* MODULES[] = {
    &LINE_MODULE,
    &SCATTER_MODULE,
    &BAR_MODULE,
    &HISTOGRAM_MODULE,
    &BOX_PLOT_MODULE,
    &VIOLIN_MODULE,
    &BAND_MODULE,
    &STEM_MODULE,
    &SHAPE_MODULE,
    &CONTOUR_MODULE,
    &IMAGE_MODULE,
    &CHUNKED_LINE_MODULE,
};

}   // namespace

const SeriesModule* find_series_module(const Series& series)
{
    for (const SeriesModule* m : MODULES)
        if (m->matches(series))
            return m;
    return nullptr;
}

}   // namespace spectra
