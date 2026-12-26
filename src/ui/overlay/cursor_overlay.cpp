#ifdef SPECTRA_USE_IMGUI

    #include "cursor_overlay.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <string>

    #include "axis_mapping.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/overlay_text_fit.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra
{

namespace
{

ImU32 to_u32(const ui::Color& c, float alpha = 1.0f)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a * alpha));
}

const ui::Color& color_of(CursorId id)
{
    return id == CursorId::A ? ui::theme().accent : ui::theme().warning;
}

}   // namespace

void CursorOverlay::draw(const Figure&          figure,
                         const CursorPair&      pair,
                         const AxisLinkManager* links,
                         probe::ProbeMode       mode,
                         bool                   editing,
                         ImDrawList*            dl)
{
    ImDrawList* const fg      = dl ? dl : ImGui::GetForegroundDrawList();
    const auto&       colors  = ui::theme();
    const float       scale   = ui::overlay_scale();
    ImFont* const     font    = ImGui::GetFont();
    const float       font_sz = ui::overlay_font_size(font, 0.85f);
    const float       pad     = 4.0f * scale;
    const auto        size_of = [&](const std::string& s)
    { return font->CalcTextSizeA(font_sz, FLT_MAX, 0.0f, s.c_str()); };

    bool difference_shown = false;
    for (const Axes* axes : cursors::crossed_axes(figure, pair, links))
    {
        const Rect& vp = axes->viewport();
        if (vp.w <= 0.0f || vp.h <= 0.0f)
            continue;
        const AxisMapping map(*axes);
        const float       right  = vp.x + vp.w;
        const float       bottom = vp.y + vp.h;
        const auto        place  = [&](const std::optional<TimeCursor>& c) -> std::optional<float>
        {
            if (!c || !map.x_drawable(c->x))
                return std::nullopt;
            // Far outside, a float has no place for it.
            return static_cast<float>(
                std::clamp(map.to_screen_x(c->x), vp.x - 1.0e4, right + 1.0e4));
        };
        const std::optional<float> xa = place(pair.a);
        const std::optional<float> xb = place(pair.b);

        if (xa && xb)
        {
            const float lo = std::max(std::min(*xa, *xb), vp.x);
            const float hi = std::min(std::max(*xa, *xb), right);
            if (lo < hi)
                fg->AddRectFilled(ImVec2(lo, vp.y),
                                  ImVec2(hi, bottom),
                                  to_u32(colors.accent, 0.07f));
        }

        const float flag_h = size_of("A").y + pad;
        for (const CursorId id : {CursorId::A, CursorId::B})
        {
            const std::optional<float>& sx = id == CursorId::A ? xa : xb;
            if (!sx || *sx < vp.x - 0.5f || *sx > right + 0.5f)
                continue;
            const bool        chosen = editing && pair.active == id;
            const ui::Color&  color  = color_of(id);
            const std::string name   = id == CursorId::A ? "A" : "B";
            fg->AddLine(ImVec2(*sx, vp.y),
                        ImVec2(*sx, bottom),
                        to_u32(color, chosen || !editing ? 1.0f : 0.7f),
                        (chosen ? 2.0f : 1.0f) * scale);

            // Where the curves are there.
            const double x         = pair.at(id)->x;
            const Axes*  twin      = axes->twin();
            const auto   right_map = twin ? AxisMapping(*twin) : map;
            for (const probe::CompareRow& r :
                 probe::compare_at_x_both_axes(*axes, x, mode, probe::CompareSort::Legend, &index_))
            {
                const AxisMapping& m = r.right_axis ? right_map : map;
                if (!std::isfinite(r.sample.y) || !m.y_drawable(r.sample.y))
                    continue;
                const double sy = m.to_screen_y(r.sample.y);
                if (sy < vp.y || sy > bottom)
                    continue;
                const ImVec2 at(*sx, static_cast<float>(sy));
                const Color& c = r.series->color();
                fg->AddCircleFilled(at, 5.0f * scale, to_u32(colors.bg_canvas), 16);
                fg->AddCircleFilled(at,
                                    3.5f * scale,
                                    ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 1.0f)),
                                    16);
            }

            const ImVec2 text = size_of(name);
            const float  w    = text.x + pad * 2.0f;
            const float  x0   = ui::overlay_fit::clamp_span(*sx - w * 0.5f, w, vp.x, right);
            fg->AddRectFilled(ImVec2(x0, vp.y),
                              ImVec2(x0 + w, vp.y + flag_h),
                              to_u32(color),
                              3.0f * scale);
            fg->AddText(font,
                        font_sz,
                        ImVec2(x0 + pad, vp.y + pad * 0.5f),
                        to_u32(colors.text_inverse),
                        name.c_str());
        }

        // The difference, once: between the lines, or beside them when they are close.
        if (difference_shown || !xa || !xb)
            continue;
        const float lo = std::min(*xa, *xb);
        const float hi = std::max(*xa, *xb);
        if (hi < vp.x || lo > right)
            continue;
        difference_shown = true;
        std::string label;
        for (const std::string& line : cursors::difference_lines(*axes, pair.a->x, pair.b->x))
            label += (label.empty() ? "" : "   ") + line;
        const ImVec2 text     = size_of(label);
        const float  w        = text.x + pad * 2.0f;
        const float  flag_w   = size_of("B").x + pad * 2.0f;
        const float  shown_lo = std::max(lo, vp.x);
        const float  shown_hi = std::min(hi, right);
        const bool   fits     = shown_hi - shown_lo >= w + flag_w + pad * 2.0f;
        float        x0       = fits ? (shown_lo + shown_hi - w) * 0.5f : hi + flag_w * 0.5f + pad;
        if (!fits && x0 + w > right)
            x0 = lo - flag_w * 0.5f - pad - w;
        x0 = ui::overlay_fit::clamp_span(x0, w, vp.x, right);
        fg->AddRectFilled(ImVec2(x0, vp.y),
                          ImVec2(x0 + w, vp.y + flag_h),
                          to_u32(colors.tooltip_bg),
                          3.0f * scale);
        fg->AddText(font,
                    font_sz,
                    ImVec2(x0 + pad, vp.y + pad * 0.5f),
                    to_u32(colors.text_primary),
                    label.c_str());
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
