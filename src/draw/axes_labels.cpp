#include "draw/axes_labels.hpp"

#include <algorithm>
#include <cmath>
#include <spectra/axes.hpp>
#include <vector>

#include "core/axis_text_style.hpp"
#include "core/label_layout.hpp"

namespace spectra
{

namespace
{

// The room the labels drawn along one axis take.  Ticks come in any order: they
// run backwards on a reversed axis, and fixed ones as they were given.
class LabelRow
{
   public:
    explicit LabelRow(float gap) : gap_(gap) {}

    // Takes the room of a label 2 * half long around `at`, unless one is in it.
    bool take(float at, float half)
    {
        for (const Label& l : drawn_)
            if (std::abs(at - l.at) < half + l.half + gap_)
                return false;
        drawn_.push_back({at, half});
        return true;
    }

   private:
    struct Label
    {
        float at   = 0.0f;
        float half = 0.0f;
    };
    std::vector<Label> drawn_;
    float              gap_ = 0.0f;
};

}   // namespace

TickLabels tick_labels(const Axes&        axes,
                       const DataMap2D&   map,
                       const AxesTicks&   axes_ticks,
                       const TextMeasure& font)
{
    TickLabels            out;
    const Rect&           vp    = axes.viewport();
    const AxisTextMetrics tm    = axis_text_metrics(axes);
    const bool            twin  = axes.is_twin();   // y labels on the right, no x labels
    const float           pad   = tm.tick_length + tm.px(5.0f);
    const float           below = vp.y + vp.h + pad;
    out.x_label_row             = below + font.line_height + tm.px(4.0f);

    // Inner axes of a shared column / row draw no tick labels (figure layout).
    if (!twin && axes.x_tick_labels_visible())
    {
        const TickResult& ticks = axes_ticks.x;
        const size_t      n     = std::min(ticks.positions.size(), ticks.labels.size());
        LabelRow          row(tm.px(6.0f));
        for (size_t i = 0; i < n; ++i)
        {
            const float x    = static_cast<float>(map.map_x(ticks.positions[i]));
            const float half = font.width(ticks.labels[i]) * 0.5f;
            if (row.take(x, half))
                out.texts.push_back({ticks.labels[i], x, below, HAlign::Center, VAlign::Top});
        }
        if (!ticks.offset_label.empty())
        {
            out.x_offset_reserve = offset_annotation_reserve(font.width(ticks.offset_label));
            out.texts.push_back(
                {ticks.offset_label, vp.x + vp.w, out.x_label_row, HAlign::Right, VAlign::Top});
        }
    }
    if (axes.y_tick_labels_visible())
    {
        const TickResult& ticks = axes_ticks.y;
        const size_t      n     = std::min(ticks.positions.size(), ticks.labels.size());
        const float       x     = twin ? vp.x + vp.w + pad : vp.x - pad;
        const float       half  = font.line_height * 0.5f;
        LabelRow          row(tm.px(4.0f));
        for (size_t i = n; i-- > 0;)   // from the top of the axis down
        {
            const float y = static_cast<float>(map.map_y(ticks.positions[i]));
            if (!row.take(y, half))
                continue;
            out.texts.push_back(
                {ticks.labels[i], x, y, twin ? HAlign::Left : HAlign::Right, VAlign::Middle});
            out.y_labels_width = std::max(out.y_labels_width, font.width(ticks.labels[i]));
        }
        if (!ticks.offset_label.empty())
        {
            out.y_offset_reserve = offset_annotation_reserve(font.width(ticks.offset_label));
            out.texts.push_back({ticks.offset_label,
                                 twin ? vp.x + vp.w : vp.x,
                                 vp.y - tm.px(4.0f),
                                 twin ? HAlign::Right : HAlign::Left,
                                 VAlign::Bottom});
        }
    }
    return out;
}

}   // namespace spectra
