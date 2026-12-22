#include <spectra/series_image.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// The grid is not made of points: outputs take it from the primitive.
SeriesGeometry geometry(const Series&)
{
    return {};
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<ImageSeries>(view);
    if (!s.empty())
        out.image("image", s, view.opacity);
}

}   // namespace

const SeriesModule IMAGE_MODULE = {
    .name     = "image",
    .matches  = series_module::matches<ImageSeries>,
    .geometry = geometry,
    .build    = build,
};

}   // namespace spectra
