#include "draw/image_labels.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <spectra/series_image.hpp>
#include <string>

namespace spectra
{

bool image_cell_labels_fit(const ImageSeries& img,
                           float              cell_w,
                           float              cell_h,
                           const TextMeasure& font)
{
    constexpr size_t MAX_LABELLED_CELLS = 40000;
    if (!img.show_values() || !img.has_colormap() || img.cols() * img.rows() > MAX_LABELLED_CELLS)
        return false;
    if (!(cell_w >= 12.0f) || !(cell_h >= font.line_height + 2.0f))
        return false;

    float lo = std::numeric_limits<float>::max();
    float hi = std::numeric_limits<float>::lowest();
    for (float v : img.data())
    {
        if (!std::isfinite(v))
            continue;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    if (lo > hi)
        return false;

    // No label has more characters than those of the smallest and the largest
    // value.  Digits differ in width, so count each as the widest one.
    char  widest   = '0';
    float widest_w = 0.0f;
    for (char d = '0'; d <= '9'; ++d)
    {
        const float w = font.width(std::string(1, d));
        if (w > widest_w)
        {
            widest   = d;
            widest_w = w;
        }
    }
    for (float v : {lo, hi})
    {
        std::string text = std::format("{:.{}f}", v, img.value_decimals());
        for (char& c : text)
            if (c >= '0' && c <= '9')
                c = widest;
        if (font.width(text) > cell_w - 2.0f)
            return false;
    }
    return true;
}

}   // namespace spectra
