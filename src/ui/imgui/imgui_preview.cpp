#ifdef SPECTRA_USE_IMGUI

    #include "imgui_integration_internal.hpp"
    #include "core/axis_scale.hpp"
    #include "ui/window/window_placement.hpp"

namespace spectra
{

void ImGuiIntegration::build_preview_ui(const std::string& title, Figure* figure)
{
    const auto& theme = theme_mgr_->colors();
    ImDrawList* dl    = ImGui::GetBackgroundDrawList();
    ImVec2      disp  = ImGui::GetIO().DisplaySize;

    float w = disp.x;
    float h = disp.y;

    const float scale  = display_scale_;
    const float RADIUS = 10.0f * scale;
    const float TB_H   = TEAR_OFF_CARD_TITLE_H * scale;
    const float PAD    = 8.0f * scale;

    // Card background (fills entire window)
    dl->AddRectFilled(ImVec2(0, 0),
                      ImVec2(w, h),
                      IM_COL32(static_cast<uint8_t>(theme.bg_primary.r * 255),
                               static_cast<uint8_t>(theme.bg_primary.g * 255),
                               static_cast<uint8_t>(theme.bg_primary.b * 255),
                               255),
                      RADIUS);

    // Border
    dl->AddRect(ImVec2(0, 0),
                ImVec2(w, h),
                IM_COL32(static_cast<uint8_t>(theme.accent.r * 255),
                         static_cast<uint8_t>(theme.accent.g * 255),
                         static_cast<uint8_t>(theme.accent.b * 255),
                         180),
                RADIUS,
                0,
                2.0f * scale);

    // Title bar
    dl->AddRectFilled(ImVec2(scale, scale),
                      ImVec2(w - scale, TB_H),
                      IM_COL32(static_cast<uint8_t>(theme.bg_tertiary.r * 255),
                               static_cast<uint8_t>(theme.bg_tertiary.g * 255),
                               static_cast<uint8_t>(theme.bg_tertiary.b * 255),
                               255),
                      RADIUS,
                      ImDrawFlags_RoundCornersTop);

    // Title text centered
    ImVec2 tsz = ImGui::CalcTextSize(title.c_str());
    dl->AddText(ImVec2((w - tsz.x) * 0.5f, (TB_H - tsz.y) * 0.5f),
                IM_COL32(static_cast<uint8_t>(theme.text_primary.r * 255),
                         static_cast<uint8_t>(theme.text_primary.g * 255),
                         static_cast<uint8_t>(theme.text_primary.b * 255),
                         255),
                title.c_str());

    // Separator line below title bar
    dl->AddLine(ImVec2(scale, TB_H),
                ImVec2(w - scale, TB_H),
                IM_COL32(static_cast<uint8_t>(theme.border_subtle.r * 255),
                         static_cast<uint8_t>(theme.border_subtle.g * 255),
                         static_cast<uint8_t>(theme.border_subtle.b * 255),
                         200),
                scale);

    // Plot area
    float px = PAD;
    float py = TB_H + PAD * 0.5f;
    float pw = w - PAD * 2.0f;
    float ph = h - TB_H - PAD * 1.5f;

    // The first plot with points that this card can draw.  None (3D, a heatmap,
    // an empty figure): only the name.
    const auto points_of = [](const Series& s) -> size_t
    {
        if (!s.visible())
            return 0;
        if (const auto* line = dynamic_cast<const LineSeries*>(&s))
            return line->point_count() >= 2 ? line->point_count() : 0;
        const auto* scatter = dynamic_cast<const ScatterSeries*>(&s);
        return scatter ? scatter->point_count() : 0;
    };
    const Axes* shown = nullptr;
    if (figure)
        for (const auto& ax : figure->axes())
            if (!shown && ax
                && std::ranges::any_of(ax->series(),
                                       [&](const auto& s) { return s && points_of(*s) > 0; }))
                shown = ax.get();
    if (!shown || pw <= 10.0f || ph <= 10.0f)
        return;

    // Plot background
    dl->AddRectFilled(ImVec2(px, py),
                      ImVec2(px + pw, py + ph),
                      IM_COL32(static_cast<uint8_t>(theme.bg_secondary.r * 255),
                               static_cast<uint8_t>(theme.bg_secondary.g * 255),
                               static_cast<uint8_t>(theme.bg_secondary.b * 255),
                               200),
                      4.0f * scale);

    // Grid lines
    uint8_t ga = 30;
    for (int gi = 1; gi < 4; ++gi)
    {
        float gy = py + ph * (static_cast<float>(gi) / 4.0f);
        dl->AddLine(ImVec2(px, gy), ImVec2(px + pw, gy), IM_COL32(128, 128, 128, ga), scale);
    }
    for (int gi = 1; gi < 5; ++gi)
    {
        float gx = px + pw * (static_cast<float>(gi) / 5.0f);
        dl->AddLine(ImVec2(gx, py), ImVec2(gx, py + ph), IM_COL32(128, 128, 128, ga), scale);
    }

    const Axes&      ax = *shown;
    const AxisLimits xl = axis_space_limits(ax.xscale(), ax.x_limits());
    const AxisLimits yl = axis_space_limits(ax.yscale(), ax.y_limits());
    // Negative on a reversed axis.
    const double x_range = xl.max != xl.min ? xl.max - xl.min : 1.0;
    const double y_range = yl.max != yl.min ? yl.max - yl.min : 1.0;

    // Clip to plot area
    dl->PushClipRect(ImVec2(px, py), ImVec2(px + pw, py + ph), true);

    for (const auto& s : ax.series())
    {
        const size_t n = s ? points_of(*s) : 0;
        if (n == 0)
            continue;

        const Color& sc  = s->color();
        const ImU32  col = IM_COL32(static_cast<uint8_t>(sc.r * 255),
                                   static_cast<uint8_t>(sc.g * 255),
                                   static_cast<uint8_t>(sc.b * 255),
                                   static_cast<uint8_t>(sc.a * s->opacity() * 220));

        const auto* line = dynamic_cast<const LineSeries*>(s.get());
        const auto  xd   = line ? line->x_data() : dynamic_cast<const ScatterSeries&>(*s).x_data();
        const auto  yd   = line ? line->y_data() : dynamic_cast<const ScatterSeries&>(*s).y_data();
        const auto  at   = [&](size_t i)
        {
            const double x = to_axis_space(ax.xscale(), s->x_offset() + xd[i]);
            const double y = to_axis_space(ax.yscale(), s->y_offset() + yd[i]);
            return ImVec2(px + static_cast<float>((x - xl.min) / x_range) * pw,
                          py + ph - static_cast<float>((y - yl.min) / y_range) * ph);
        };
        const auto drawable = [](ImVec2 p) { return std::isfinite(p.x) && std::isfinite(p.y); };

        // Downsample to fit the preview width
        const size_t step = std::max<size_t>(1, n / (line ? 200 : 150));
        if (line)
        {
            for (size_t i = 0; i + step < n; i += step)
            {
                const ImVec2 a = at(i);
                const ImVec2 b = at(std::min(i + step, n - 1));
                if (drawable(a) && drawable(b))
                    dl->AddLine(a, b, col, 1.5f * scale);
            }
            continue;
        }
        const float r = std::clamp(pw / 100.0f, 1.5f * scale, 3.0f * scale);
        for (size_t i = 0; i < n; i += step)
            if (const ImVec2 p = at(i); drawable(p))
                dl->AddCircleFilled(p, r, col);
    }

    dl->PopClipRect();
}

// ─── Knobs Panel ────────────────────────────────────────────────────────────
// Draws an overlay panel on the canvas with interactive parameter controls.
// Positioned at top-right of the canvas area, semi-transparent background.

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
