#include "draw/axes_labels.hpp"

#include <algorithm>
#include <spectra/axes.hpp>

#include "core/axis_text_style.hpp"
#include "core/label_layout.hpp"

namespace spectra
{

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
        float             right = 0.0f;   // of the last label drawn
        for (size_t i = 0; i < n; ++i)
        {
            const float x    = static_cast<float>(map.map_x(ticks.positions[i]));
            const float half = font.width(ticks.labels[i]) * 0.5f;
            if (i > 0 && x - half < right + tm.px(6.0f))
                continue;
            out.texts.push_back({ticks.labels[i], x, below, HAlign::Center, VAlign::Top});
            right = x + half;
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
        const TickResult& ticks  = axes_ticks.y;
        const size_t      n      = std::min(ticks.positions.size(), ticks.labels.size());
        const float       x      = twin ? vp.x + vp.w + pad : vp.x - pad;
        const float       half   = font.line_height * 0.5f;
        float             bottom = 0.0f;   // of the last label drawn
        for (size_t i = n; i-- > 0;)       // from the top of the axis down
        {
            const float y = static_cast<float>(map.map_y(ticks.positions[i]));
            if (i + 1 < n && y - half < bottom + tm.px(4.0f))
                continue;
            out.texts.push_back(
                {ticks.labels[i], x, y, twin ? HAlign::Left : HAlign::Right, VAlign::Middle});
            bottom             = y + half;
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
