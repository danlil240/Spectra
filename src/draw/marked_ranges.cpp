#include "draw/marked_ranges.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

#include "core/label_layout.hpp"

namespace spectra
{

namespace
{

// Rows of names below the top of the plot: a name goes into the first one with room.
class NameRows
{
   public:
    explicit NameRows(std::size_t rows) : used_(rows) {}

    // The row that is free from @p x0 to @p x1, or the number of rows.
    std::size_t take(float x0, float x1)
    {
        for (std::size_t r = 0; r < used_.size(); ++r)
            if (std::ranges::none_of(used_[r],
                                     [&](const auto& u) { return x0 < u.second && x1 > u.first; }))
            {
                used_[r].emplace_back(x0, x1);
                return r;
            }
        return used_.size();
    }

   private:
    std::vector<std::vector<std::pair<float, float>>> used_;
};

}   // namespace

std::vector<MarkedBand> marked_bands(const Axes&        axes,
                                     const DataMap2D&   map,
                                     const Color&       usual,
                                     const TextMeasure& font)
{
    std::vector<MarkedBand> out;
    const Rect&             vp = axes.viewport();
    if (axes.marked_ranges().empty() || !(vp.w > 0.0f) || !(vp.h > 0.0f))
        return out;
    const float left  = vp.x;
    const float right = vp.x + vp.w;
    for (std::size_t i = 0; i < axes.marked_ranges().size(); ++i)
    {
        const MarkedRange& r = axes.marked_ranges()[i];
        double             a = map.map_x(r.start);
        double             b = map.map_x(r.end);
        if (!std::isfinite(a) || !std::isfinite(b))
            continue;
        if (a > b)
            std::swap(a, b);   // the axis runs backwards
        if (b < left || a > right)
            continue;
        MarkedBand band;
        band.index  = i;
        band.starts = a >= left;
        band.ends   = b <= right;
        band.x0     = static_cast<float>(std::max<double>(a, left));
        band.x1     = static_cast<float>(std::min<double>(b, right));
        band.color  = r.color.value_or(usual);
        out.push_back(std::move(band));
    }

    // The names, from the left: inside their band, or beside a narrow one.
    const float line = font.line_height * 1.25f;
    const float gap  = font.line_height * 0.35f;
    if (!(line > 0.0f))
        return out;
    NameRows rows(static_cast<std::size_t>(std::clamp(vp.h * 0.4f / line, 0.0f, 6.0f)));
    std::vector<std::size_t> order(out.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::stable_sort(order, {}, [&](std::size_t k) { return out[k].x0; });
    for (const std::size_t k : order)
    {
        MarkedBand&       band = out[k];
        const FittedLabel fit  = fit_label_to_width(
            axes.marked_ranges()[band.index].name,
            vp.w * 0.5f,
            LabelFont::Label,
            LabelFont::Label,
            [&](const std::string& t, LabelFont) { return font.width(t); },
            LABEL_ELLIPSIS);
        if (fit.text.empty())
            continue;
        const float w = font.width(fit.text);
        float       x = band.x0 + gap;
        if (x + w + gap > band.x1 && band.x1 + gap + w <= right)
            x = band.x1 + gap;
        else if (x + w > right)
            x = band.x0 - gap - w >= left ? band.x0 - gap - w : right - w;
        const std::size_t row = rows.take(x - gap, x + w + gap);
        band.name.y           = vp.y + gap + static_cast<float>(row) * line;
        if (band.name.y + line > vp.y + vp.h * 0.5f)
            continue;
        band.name.text = fit.text;
        band.name.x    = x;
    }
    return out;
}

}   // namespace spectra
