#pragma once

// Whether the cells of a heatmap show their values, for the renderer and the
// vector export.

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "draw/axes_labels.hpp"

namespace spectra
{

class ImageSeries;

// Pixels of the smallest of `cells` equal cells between two data values: on a log or
// sqrt axis they differ in size, and the smallest is at one of the ends.
template <typename DataToPixel>
float image_cell_px(double v0, double v1, size_t cells, DataToPixel&& to_px)
{
    const double step = (v1 - v0) / static_cast<double>(cells);
    return static_cast<float>(
        std::min(std::abs(to_px(v0 + step) - to_px(v0)), std::abs(to_px(v1) - to_px(v1 - step))));
}

// Every finite cell of `img` is labelled, or none is: true when the widest label
// its values can have fits a cell of cell_w x cell_h pixels.  It does not depend on
// which cells are in view, so labels do not come and go while panning.
bool image_cell_labels_fit(const ImageSeries& img,
                           float              cell_w,
                           float              cell_h,
                           const TextMeasure& font);

}   // namespace spectra
