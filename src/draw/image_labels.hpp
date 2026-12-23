#pragma once

// Whether the cells of a heatmap show their values, for the renderer and the
// vector export.

#include "draw/axes_labels.hpp"

namespace spectra
{

class ImageSeries;

// Every finite cell of `img` is labelled, or none is: true when the widest label
// its values can have fits a cell of cell_w x cell_h pixels.  It does not depend on
// which cells are in view, so labels do not come and go while panning.
bool image_cell_labels_fit(const ImageSeries& img,
                           float              cell_w,
                           float              cell_h,
                           const TextMeasure& font);

}   // namespace spectra
