#ifdef SPECTRA_USE_IMGUI

    #include "tooltip.hpp"

    #include <algorithm>
    #include <cmath>
    #include <cfloat>
    #include <format>
    #include <imgui.h>
    #include <span>
    #include <string_view>
    #include <spectra/axes3d.hpp>
    #include <spectra/series_image.hpp>
    #include <spectra/series_states.hpp>
    #include <spectra/series_stats.hpp>

    #include "axis_readout.hpp"
    #include "core/bidi.hpp"
    #include "core/mathtext.hpp"
    #include "core/series_columns.hpp"
    #include "measure_math.hpp"
    #include "overlay_text_fit.hpp"
    #include "readout_format.hpp"
    #include "time_cursors.hpp"
    #include "ui/data/series_statistics.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/overlay/overlay_scale.hpp"

namespace spectra
{

namespace overlay_fit = ui::overlay_fit;

namespace
{
// The axis a hit reference line is a position on, 'x' or 'y'; 0 for other series.
char reference_axis(const NearestPointResult& nearest)
{
    const auto* ref = dynamic_cast<const LineSeries*>(nearest.series.get());
    if (!ref || !ref->is_reference_line() || ref->point_count() != 2)
        return 0;
    const auto xs = x_samples(*ref);
    const auto ys = y_samples(*ref);
    return xs[0] == xs[1] ? 'x' : ys[0] == ys[1] ? 'y' : 0;
}

// A coordinate as it was stored: the shortest text of a float, 0.3 and not
// 0.300000012, when @p v is one plus the offset of its series.
std::string stored_text(const Axes* axes, char axis, double v, double offset)
{
    const auto which  = axis == 'x' ? ui::ReadoutAxis::X : ui::ReadoutAxis::Y;
    const auto single = static_cast<float>(v - offset);
    if ((axis != 'z' && ui::axis_is_datetime(axes, which))
        || static_cast<double>(single) + offset != v)
        return exact_text(axes, axis, v);
    return ui::format_sample(single, offset, true);
}
}   // namespace

std::vector<PointField> point_fields(const NearestPointResult& nearest)
{
    if (!nearest.found)
        return {};
    bool has_z = nearest.is_3d;
    switch (nearest.kind)
    {
        case HoverHitKind::Vertex:
        case HoverHitKind::Segment:
        case HoverHitKind::Gap:
        case HoverHitKind::Bar:
        case HoverHitKind::Bin:
            break;
        case HoverHitKind::Pixel:
        case HoverHitKind::Contour:
            has_z = nearest.has_value;
            break;
        case HoverHitKind::Box:
        case HoverHitKind::Violin:
        case HoverHitKind::Band:
        case HoverHitKind::State:
            return {};
    }

    const Series* const s         = nearest.series;
    const Axes* const   axes      = nearest.axes;
    const bool          between   = nearest.kind == HoverHitKind::Segment;
    const char          reference = nearest.is_3d ? '\0' : reference_axis(nearest);

    std::vector<PointField> fields;
    if (reference != 'y')
        fields.push_back({'x',
                          between && nearest.is_3d,
                          stored_text(axes, 'x', nearest.data_x, s ? s->x_offset() : 0.0)});
    if (reference != 'x')
        fields.push_back({'y',
                          between && !reference,
                          stored_text(axes, 'y', nearest.data_y, s ? s->y_offset() : 0.0)});
    if (has_z)
        fields.push_back(
            {'z',
             between,
             stored_text(nullptr, 'z', nearest.is_3d ? nearest.data_z : nearest.value, 0.0)});
    return fields;
}

std::string point_text(const std::vector<PointField>& fields)
{
    std::string out;
    for (const PointField& f : fields)
        out += (out.empty() ? "" : "\t") + f.text;
    return out;
}

std::vector<TooltipRow> tooltip_rows(const NearestPointResult& nearest)
{
    using ui::format_axis_value;
    using ui::ReadoutAxis;
    const Axes*             ax = nearest.axes;
    std::vector<TooltipRow> rows;
    const auto x_str = [&](double v) { return format_axis_value(ax, ReadoutAxis::X, v); };
    const auto y_str = [&](double v) { return format_axis_value(ax, ReadoutAxis::Y, v); };

    switch (nearest.kind)
    {
        case HoverHitKind::Vertex:
        case HoverHitKind::Segment:
            // A reference line (event marker, threshold) has one coordinate
            // that means something; where along the line the cursor sits is
            // not data, so no interpolated row and no slope.
            if (const char axis = reference_axis(nearest))
            {
                rows.push_back(axis == 'x' ? TooltipRow{"X", x_str(nearest.data_x)}
                                           : TooltipRow{"Y", y_str(nearest.data_y)});
                break;
            }
            {
                // The axes may name the values ("f [Hz]", "PSD [dB]") and turn
                // the slope off (a spectrum: dB per Hz means nothing).
                const Axes::Readout* r   = ax ? &ax->readout() : nullptr;
                const std::string x_name = r && !r->x_name.empty() ? r->x_name : std::string("X");
                const std::string y_name = r && !r->y_name.empty() ? r->y_name : std::string("Y");
                rows.push_back({x_name, x_str(nearest.data_x)});
                rows.push_back(
                    {nearest.kind == HoverHitKind::Segment ? y_name + " (interp.)" : y_name,
                     y_str(nearest.data_y)});
                if (nearest.dy_dx_valid && (!r || r->slope))
                    rows.push_back(
                        {"dy/dx", measure::slope_text(nearest.dy_dx, nearest.dy_dx_reach, ax)});
                break;
            }
        case HoverHitKind::Gap:
            // S3-22: say what the gap is, so +inf is not taken for missing data.
            rows.push_back({"X", x_str(nearest.data_x)});
            rows.push_back({"Y",
                            std::isnan(nearest.data_y) ? std::string("NaN (gap)")
                            : nearest.data_y > 0.0     ? std::string("+inf")
                                                       : std::string("-inf")});
            break;
        case HoverHitKind::Bar:
        {
            const auto* bars = dynamic_cast<const BarSeries*>(nearest.series.get());
            const bool  vert = !bars || bars->orientation() == BarOrientation::Vertical;
            std::string pos  = vert ? x_str(nearest.data_x) : y_str(nearest.data_y);
            if (bars && nearest.point_index < bars->categories().size()
                && !bars->categories()[nearest.point_index].empty())
                pos = bars->categories()[nearest.point_index];
            rows.push_back({vert ? "X" : "Y", pos});
            rows.push_back({"Value", ui::format_readout_value(nearest.value, 6)});
            break;
        }
        case HoverHitKind::Bin:
        {
            const auto* hist  = dynamic_cast<const HistogramSeries*>(nearest.series.get());
            const bool  last  = hist && nearest.point_index + 1 >= hist->bin_counts().size();
            const char* label = "Count";
            if (hist && hist->cumulative())
                label = hist->density() ? "Cum. fraction" : "Cum. count";
            else if (hist && hist->density())
                label = "Density";
            // With the digits that tell the edges apart.
            const double width  = nearest.range_hi - nearest.range_lo;
            const double digits = std::ceil(std::log10(
                std::max(std::abs(nearest.range_lo), std::abs(nearest.range_hi)) / width));
            const auto   edge   = [&](double v)
            {
                constexpr int DIGITS = 6;   // of x_str
                const int     needed = std::isfinite(digits) ? static_cast<int>(digits) + 2 : 0;
                return needed <= DIGITS || ui::axis_is_datetime(ax, ReadoutAxis::X)
                           ? x_str(v)
                           : std::format("{:.{}g}", v, std::min(needed, 15));
            };
            rows.push_back({"Bin",
                            "[" + edge(nearest.range_lo) + ", " + edge(nearest.range_hi)
                                + (last ? "]" : ")")});
            rows.push_back({label, ui::format_readout_value(nearest.value, 6)});
            break;
        }
        case HoverHitKind::Pixel:
        {
            const auto* img = dynamic_cast<const ImageSeries*>(nearest.series.get());
            std::string xs  = x_str(nearest.data_x);
            std::string ys  = y_str(nearest.data_y);
            if (img && nearest.cell_col < img->x_categories().size())
                xs = img->x_categories()[nearest.cell_col];
            if (img && nearest.cell_row < img->y_categories().size())
                ys = img->y_categories()[nearest.cell_row];
            rows.push_back({"X", xs});
            rows.push_back({"Y", ys});
            if (nearest.has_value)
            {
                rows.push_back({"Value", ui::format_readout_value(nearest.value, 6)});
            }
            else if (img && img->is_rgba())
            {
                const auto   px = img->data();
                const size_t ch = static_cast<size_t>(img->channels());
                const size_t at = (nearest.cell_row * img->cols() + nearest.cell_col) * ch;
                if (at + 2 < px.size())
                    rows.push_back(
                        {"RGB",
                         std::format("{:.3g}, {:.3g}, {:.3g}", px[at], px[at + 1], px[at + 2])});
            }
            rows.push_back(
                {"Cell", std::format("col {}, row {}", nearest.cell_col, nearest.cell_row)});
            break;
        }
        case HoverHitKind::Box:
            rows.push_back({"X", x_str(nearest.data_x)});
            if (const auto* boxes = dynamic_cast<const BoxPlotSeries*>(nearest.series.get());
                boxes && nearest.point_index < boxes->stats().size())
            {
                const BoxPlotStats& s    = boxes->stats()[nearest.point_index];
                const double        yoff = boxes->y_offset();
                float               lo   = s.whisker_low;
                float               hi   = s.whisker_high;
                for (float v : s.outliers)
                {
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
                rows.push_back({"Max", y_str(hi + yoff)});
                rows.push_back({"Q3", y_str(s.q3 + yoff)});
                rows.push_back({"Median", y_str(s.median + yoff)});
                rows.push_back({"Q1", y_str(s.q1 + yoff)});
                rows.push_back({"Min", y_str(lo + yoff)});
            }
            break;
        case HoverHitKind::Violin:
            rows.push_back({"X", x_str(nearest.data_x)});
            rows.push_back({"Y", y_str(nearest.data_y)});
            if (const auto* v = dynamic_cast<const ViolinSeries*>(nearest.series.get());
                v && nearest.point_index < v->violins().size())
                rows.push_back(
                    {"Samples", std::to_string(v->violins()[nearest.point_index].values.size())});
            break;
        case HoverHitKind::Band:
            rows.push_back({"X", x_str(nearest.data_x)});
            rows.push_back({"Upper", y_str(nearest.range_hi)});
            rows.push_back({"Lower", y_str(nearest.range_lo)});
            break;
        case HoverHitKind::State:
        {
            const auto* states = dynamic_cast<const StateSeries*>(nearest.series.get());
            if (states && nearest.point_index < states->state_names().size())
                rows.push_back({"State", states->state_names()[nearest.point_index]});
            rows.push_back({"From", x_str(nearest.range_lo)});
            rows.push_back({"To", x_str(nearest.range_hi)});
            if (ax)
                rows.push_back({"Lasts",
                                measure::x_difference_text(*ax,
                                                           nearest.range_lo,
                                                           nearest.range_hi,
                                                           cursors::x_unit(*ax))});
            break;
        }
        case HoverHitKind::Contour:
            rows.push_back({"Level", ui::format_readout_value(nearest.value, 6)});
            rows.push_back({"X", x_str(nearest.data_x)});
            rows.push_back({"Y", y_str(nearest.data_y)});
            break;
    }
    return rows;
}

void Tooltip::set_fonts(ImFont* body, ImFont* heading)
{
    font_body_    = body;
    font_heading_ = heading;
}

void Tooltip::fade_out_if_no_snap(const NearestPointResult& nearest, float dt)
{
    if (nearest.found)
        return;

    // No snap target — hide immediately. Do not keep full opacity during the
    // snap-radius hysteresis window; that drew a stale box at screen (0, 0).
    hysteresis_     = 0.0f;
    target_opacity_ = 0.0f;
    opacity_ += (target_opacity_ - opacity_) * std::min(1.0f, 10.0f * dt);
    if (std::abs(opacity_ - target_opacity_) < 0.01f)
        opacity_ = target_opacity_;
}

void Tooltip::draw(const NearestPointResult& nearest,
                   float                     window_width,
                   float                     window_height,
                   ImDrawList*               dl)
{
    if (!enabled_)
        return;

    // A context menu, menu-bar menu or modal is open: the readout would draw over
    // it (the overlay layer is not ordered against popups), so hide it and let it
    // fade back in once the popup closes.
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    {
        hysteresis_     = 0.0f;
        target_opacity_ = 0.0f;
        opacity_        = 0.0f;
        return;
    }

    float dt = ImGui::GetIO().DeltaTime;
    fade_out_if_no_snap(nearest, dt);
    if (!nearest.found)
        return;

    if (nearest.is_3d)
    {
        draw_3d(nearest, window_width, window_height, dl);
        return;
    }

    // Hysteresis: keep tooltip visible for 100ms after cursor leaves snap radius
    bool in_range = nearest.found && nearest.distance_px <= snap_radius();

    if (in_range)
    {
        hysteresis_     = 0.0f;
        target_opacity_ = 1.0f;
    }
    else
    {
        hysteresis_ += dt;
        if (hysteresis_ > 0.1f)   // 100ms hysteresis delay
            target_opacity_ = 0.0f;
    }

    // Asymmetric fade: 50ms in (speed=20), 100ms out (speed=10)
    float speed = (target_opacity_ > opacity_) ? 20.0f : 10.0f;
    opacity_ += (target_opacity_ - opacity_) * std::min(1.0f, speed * dt);
    if (std::abs(opacity_ - target_opacity_) < 0.01f)
        opacity_ = target_opacity_;

    if (opacity_ < 0.01f)
        return;

    const auto& colors = theme_mgr_->colors();

    // Label / value rows (date-time aware, per hit kind).
    const std::vector<TooltipRow> rows = tooltip_rows(nearest);

    const std::string series_name_str = tooltip_series_name(nearest);
    Color             series_color    = colors::gray;
    if (nearest.series)
        series_color = nearest.series->color();
    if (const auto* states = dynamic_cast<const StateSeries*>(nearest.series.get());
        states && nearest.kind == HoverHitKind::State)
        series_color = states->state_color(nearest.point_index);

    // Tooltip layout constants
    const float scale     = ui::overlay_scale();
    const float padding   = 10.0f * scale;
    const float swatch_r  = 5.0f * scale;    // circle radius for color dot
    const float col_gap   = 10.0f * scale;   // gap between label and value columns
    const float min_width = 140.0f * scale;

    ImFont* body_font = font_body_ ? font_body_ : ImGui::GetFont();
    float   font_sz   = ui::overlay_font_size(body_font);
    float   row_h     = font_sz + 4.0f * scale;

    // Fit the content to the window: values keep their full width, labels and
    // the series name (wrapped) share what is left.
    const overlay_fit::MeasureFn measure = [&](std::string_view s)
    { return body_font->CalcTextSizeA(font_sz, FLT_MAX, 0.0f, s.data(), s.data() + s.size()).x; };
    const float name_prefix_w = swatch_r * 2.0f + 6.0f;
    const float max_content_w = window_width - 2.0f * overlay_fit::WINDOW_MARGIN - padding * 2.0f;
    std::vector<std::string_view> labels_in;
    std::vector<std::string_view> values_in;
    for (const auto& r : rows)
    {
        labels_in.emplace_back(r.label);
        values_in.emplace_back(r.value);
    }
    const size_t n_rows    = rows.size();
    const auto   fit       = overlay_fit::fit_tooltip_content(series_name_str,
                                                      name_prefix_w,
                                                      std::span(labels_in),
                                                      std::span(values_in),
                                                      col_gap,
                                                      min_width,
                                                      max_content_w,
                                                      overlay_fit::MAX_NAME_LINES,
                                                      measure);
    const float  lbl_w     = fit.label_w;
    const float  content_w = fit.content_w;
    const int    name_rows = static_cast<int>(fit.name_lines.size());
    int          data_rows = static_cast<int>(n_rows);
    float        divider_h = 6.0f;
    float        tooltip_w = content_w + padding * 2.0f;
    float        tooltip_h = padding * 2.0f + row_h * static_cast<float>(name_rows)   // name rows
                      + divider_h   // separator gap
                      + row_h * static_cast<float>(data_rows);

    // Position: above-right of the snap point, flipped/clamped to the window.
    const overlay_fit::Box box      = overlay_fit::place_near_anchor(nearest.screen_x,
                                                                nearest.screen_y,
                                                                tooltip_w,
                                                                tooltip_h,
                                                                14.0f,
                                                                8.0f,
                                                                16.0f,
                                                                window_width,
                                                                window_height,
                                                                overlay_fit::WINDOW_MARGIN,
                                                                top_limit_);
    const float            tx       = box.x;
    const float            ty       = box.y;
    const float            header_h = row_h * static_cast<float>(name_rows);

    // Draw entirely on the foreground draw list — this renders above all ImGui windows,
    // including popups and open menus, since the foreground draw list is composited last.
    {
        ImDrawList* fg  = dl ? dl : ImGui::GetForegroundDrawList();
        float       rnd = ui::tokens::RADIUS_MD;

        // Shadow
        ImU32 sh_col = IM_COL32(0, 0, 0, static_cast<int>(40.0f * opacity_));
        fg->AddRectFilled(ImVec2(tx + 3.0f, ty + 3.0f),
                          ImVec2(tx + tooltip_w + 3.0f, ty + tooltip_h + 3.0f),
                          sh_col,
                          rnd + 2.0f);

        // Night-theme accent glow
        if (colors.glow_intensity > 0.01f)
        {
            ImU32 glow_col =
                ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                      series_color.g,
                                                      series_color.b,
                                                      0.10f * opacity_ * colors.glow_intensity));
            fg->AddRect(ImVec2(tx - 1.0f, ty - 1.0f),
                        ImVec2(tx + tooltip_w + 1.0f, ty + tooltip_h + 1.0f),
                        glow_col,
                        rnd + 2.0f,
                        0,
                        2.0f);
        }

        // Background
        ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                             colors.tooltip_bg.g,
                                                             colors.tooltip_bg.b,
                                                             colors.tooltip_bg.a * opacity_));
        fg->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + tooltip_w, ty + tooltip_h), bg_col, rnd);

        // Border
        ImU32 border_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_border.r,
                                                  colors.tooltip_border.g,
                                                  colors.tooltip_border.b,
                                                  colors.tooltip_border.a * opacity_));
        fg->AddRect(ImVec2(tx, ty),
                    ImVec2(tx + tooltip_w, ty + tooltip_h),
                    border_col,
                    rnd,
                    0,
                    0.75f);

        float ox = tx + padding;
        float oy = ty + padding;

        // ── Row 1: circle swatch + series name ──
        float cy_name = oy + (row_h - swatch_r * 2.0f) * 0.5f;
        fg->AddCircleFilled(ImVec2(ox + swatch_r, cy_name + swatch_r),
                            swatch_r,
                            ImGui::ColorConvertFloat4ToU32(
                                ImVec4(series_color.r, series_color.g, series_color.b, opacity_)));
        fg->AddCircle(ImVec2(ox + swatch_r, cy_name + swatch_r),
                      swatch_r,
                      ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.18f * opacity_)));

        const ImU32 name_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_primary.r,
                                                  colors.text_primary.g,
                                                  colors.text_primary.b,
                                                  colors.text_primary.a * opacity_));
        for (int i = 0; i < name_rows; ++i)
        {
            const std::string& line = fit.name_lines[static_cast<size_t>(i)];
            fg->AddText(body_font,
                        font_sz,
                        ImVec2(ox + name_prefix_w,
                               oy + row_h * static_cast<float>(i) + (row_h - font_sz) * 0.5f),
                        name_col,
                        visual_order(line).c_str());
        }

        // ── Divider ──
        {
            float div_y   = oy + header_h + divider_h * 0.5f - 0.5f;
            ImU32 div_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                                  colors.border_subtle.g,
                                                                  colors.border_subtle.b,
                                                                  0.35f * opacity_));
            fg->AddLine(ImVec2(ox, div_y), ImVec2(ox + content_w, div_y), div_col, 0.75f);
        }

        // ── Data rows: label (dim) + value (bright) ──
        auto draw_data_row = [&](int row_idx, const char* label, const char* value)
        {
            float ry = oy + header_h + divider_h + row_h * static_cast<float>(row_idx);
            fg->AddText(body_font,
                        font_sz,
                        ImVec2(ox, ry + (row_h - font_sz) * 0.5f),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_secondary.r,
                                                              colors.text_secondary.g,
                                                              colors.text_secondary.b,
                                                              opacity_)),
                        label);
            fg->AddText(body_font,
                        font_sz,
                        ImVec2(ox + lbl_w + col_gap, ry + (row_h - font_sz) * 0.5f),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_primary.r,
                                                              colors.text_primary.g,
                                                              colors.text_primary.b,
                                                              colors.text_primary.a * opacity_)),
                        value);
        };

        for (size_t i = 0; i < n_rows && i < fit.labels.size(); ++i)
            draw_data_row(static_cast<int>(i), fit.labels[i].c_str(), rows[i].value.c_str());
    }

    // Draw triangular arrow pointer toward data point
    if (nearest.found && nearest.distance_px <= snap_radius())
    {
        ImDrawList*     fg         = dl ? dl : ImGui::GetForegroundDrawList();
        ImU32           arrow_col  = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                                colors.tooltip_bg.g,
                                                                colors.tooltip_bg.b,
                                                                colors.tooltip_bg.a * opacity_));
        constexpr float arrow_size = 6.0f;

        // Determine which edge the arrow should appear on
        bool tooltip_above = (ty + tooltip_h < nearest.screen_y);
        bool tooltip_below = (ty > nearest.screen_y);

        float arrow_x = std::clamp(nearest.screen_x,
                                   tx + arrow_size + 4.0f,
                                   tx + tooltip_w - arrow_size - 4.0f);

        if (tooltip_above)
        {
            // Arrow points down from tooltip bottom
            fg->AddTriangleFilled(ImVec2(arrow_x - arrow_size, ty + tooltip_h),
                                  ImVec2(arrow_x + arrow_size, ty + tooltip_h),
                                  ImVec2(arrow_x, ty + tooltip_h + arrow_size),
                                  arrow_col);
        }
        else if (tooltip_below)
        {
            // Arrow points up from tooltip top
            fg->AddTriangleFilled(ImVec2(arrow_x - arrow_size, ty),
                                  ImVec2(arrow_x + arrow_size, ty),
                                  ImVec2(arrow_x, ty - arrow_size),
                                  arrow_col);
        }
    }

    // Draw snap indicator dot at the data point and connection line (a band of a strip
    // is no point)
    if (nearest.found && nearest.kind != HoverHitKind::State
        && nearest.distance_px <= snap_radius())
    {
        ImDrawList* fg        = dl ? dl : ImGui::GetForegroundDrawList();
        ImU32       dot_color = ImGui::ColorConvertFloat4ToU32(
            ImVec4(series_color.r, series_color.g, series_color.b, opacity_));
        ImU32 ring_color = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity_));

        // Connection line from tooltip to data point (dashed, subtle)
        {
            ImVec2 tooltip_center(tx + tooltip_w * 0.5f, ty + tooltip_h);
            ImVec2 data_point(nearest.screen_x, nearest.screen_y);

            // Only draw if there's meaningful distance
            float dx   = data_point.x - tooltip_center.x;
            float dy   = data_point.y - tooltip_center.y;
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > 20.0f)
            {
                ImU32 line_color =
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.crosshair.r,
                                                          colors.crosshair.g,
                                                          colors.crosshair.b,
                                                          colors.crosshair.a * 0.4f * opacity_));
                // Draw dashed connection line
                constexpr float dash_len = 4.0f;
                constexpr float gap_len  = 3.0f;
                float           nx       = dx / dist;
                float           ny       = dy / dist;
                float           pos      = 0.0f;
                while (pos < dist)
                {
                    float seg_start = pos;
                    float seg_end   = std::min(pos + dash_len, dist);
                    fg->AddLine(
                        ImVec2(tooltip_center.x + nx * seg_start,
                               tooltip_center.y + ny * seg_start),
                        ImVec2(tooltip_center.x + nx * seg_end, tooltip_center.y + ny * seg_end),
                        line_color,
                        1.0f);
                    pos = seg_end + gap_len;
                }
            }
        }

        // Night theme: series-colored glow halo around snap dot
        if (colors.glow_intensity > 0.01f)
        {
            // Outer soft bloom — large, very faint
            ImU32 glow_outer =
                ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                      series_color.g,
                                                      series_color.b,
                                                      0.12f * opacity_ * colors.glow_intensity));
            fg->AddCircleFilled(ImVec2(nearest.screen_x, nearest.screen_y), 12.0f, glow_outer, 24);
            // Inner bright bloom
            ImU32 glow_inner =
                ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                      series_color.g,
                                                      series_color.b,
                                                      0.30f * opacity_ * colors.glow_intensity));
            fg->AddCircleFilled(ImVec2(nearest.screen_x, nearest.screen_y), 7.0f, glow_inner, 16);
        }

        fg->AddCircleFilled(ImVec2(nearest.screen_x, nearest.screen_y), 4.5f, dot_color);
        fg->AddCircle(ImVec2(nearest.screen_x, nearest.screen_y), 4.5f, ring_color, 0, 1.0f);
    }
}

float Tooltip::scale() const
{
    return theme_mgr_ ? std::max(1.0f, theme_mgr_->ui_scale()) : 1.0f;
}

void Tooltip::draw_3d(const NearestPointResult& nearest,
                      float                     window_width,
                      float                     window_height,
                      ImDrawList*               dl)
{
    const float snap_radius = snap_radius_3d();

    float dt = ImGui::GetIO().DeltaTime;
    fade_out_if_no_snap(nearest, dt);
    if (!nearest.found)
        return;

    bool in_range = nearest.found && nearest.distance_px <= snap_radius;

    if (in_range)
    {
        hysteresis_     = 0.0f;
        target_opacity_ = 1.0f;
    }
    else
    {
        hysteresis_ += dt;
        if (hysteresis_ > 0.1f)
            target_opacity_ = 0.0f;
    }

    float speed = (target_opacity_ > opacity_) ? 20.0f : 10.0f;
    opacity_ += (target_opacity_ - opacity_) * std::min(1.0f, speed * dt);
    if (std::abs(opacity_ - target_opacity_) < 0.01f)
        opacity_ = target_opacity_;

    if (opacity_ < 0.01f)
        return;

    const auto& colors = theme_mgr_->colors();

    // A plain X / Y / Z table with the digits the axis spans resolve (S3-25).
    const Axes3D*     a3    = nearest.axes3d;
    auto              span  = [](AxisLimits l) { return std::abs(l.max - l.min); };
    const std::string x_buf = ui::format_3d_value(nearest.data_x, a3 ? span(a3->x_limits()) : 0.0);
    const std::string y_buf = ui::format_3d_value(nearest.data_y, a3 ? span(a3->y_limits()) : 0.0);
    const std::string z_buf = ui::format_3d_value(nearest.data_z, a3 ? span(a3->z_limits()) : 0.0);

    const std::string series_name_str = tooltip_series_name(nearest);
    Color             series_color    = colors::gray;
    if (nearest.series)
        series_color = nearest.series->color();

    std::string lbl_x = "X";
    std::string lbl_y = "Y";
    std::string lbl_z = "Z";
    if (nearest.axes3d)
    {
        if (!nearest.axes3d->xlabel().empty())
            lbl_x = mathtext::to_plain_text(nearest.axes3d->xlabel());
        if (!nearest.axes3d->ylabel().empty())
            lbl_y = mathtext::to_plain_text(nearest.axes3d->ylabel());
        if (!nearest.axes3d->zlabel().empty())
            lbl_z = mathtext::to_plain_text(nearest.axes3d->zlabel());
    }
    if (nearest.kind == HoverHitKind::Segment)
        for (std::string* label : {&lbl_x, &lbl_y, &lbl_z})
            *label += " (interp.)";

    const float scale     = ui::overlay_scale();
    const float padding   = 12.0f * scale;
    const float accent_w  = 4.0f * scale;
    const float swatch_r  = 5.0f * scale;
    const float col_gap   = 12.0f * scale;
    const float min_width = 168.0f * scale;

    ImFont* body_font = font_body_ ? font_body_ : ImGui::GetFont();
    float   font_sz   = ui::tokens::FONT_MONO * scale;
    float   row_h     = font_sz + 6.0f * scale;

    // Fit the content to the window (see the 2D path).  The name is drawn one
    // pixel larger than the rows, so it is measured at that size.
    const float                  name_sz = font_sz + 1.0f;
    const overlay_fit::MeasureFn measure = [&](std::string_view s)
    { return body_font->CalcTextSizeA(font_sz, FLT_MAX, 0.0f, s.data(), s.data() + s.size()).x; };
    const overlay_fit::MeasureFn measure_name = [&](std::string_view s)
    { return body_font->CalcTextSizeA(name_sz, FLT_MAX, 0.0f, s.data(), s.data() + s.size()).x; };
    const float name_prefix_w = swatch_r * 2.0f + 8.0f;
    const float max_content_w =
        window_width - 2.0f * overlay_fit::WINDOW_MARGIN - padding * 2.0f - accent_w;
    const std::string_view labels_in[] = {lbl_x, lbl_y, lbl_z};
    const std::string_view values_in[] = {x_buf, y_buf, z_buf};
    auto                   fit         = overlay_fit::fit_tooltip_content({},
                                                0.0f,
                                                labels_in,
                                                values_in,
                                                col_gap,
                                                min_width,
                                                max_content_w,
                                                overlay_fit::MAX_NAME_LINES,
                                                measure);
    fit.name_lines                     = overlay_fit::wrap_lines(series_name_str,
                                             std::max(0.0f, max_content_w - name_prefix_w),
                                             overlay_fit::MAX_NAME_LINES,
                                             measure_name);
    float name_w                       = 0.0f;
    for (const auto& line : fit.name_lines)
        name_w = std::max(name_w, measure_name(line));
    const float data_w = fit.label_w + col_gap + fit.value_w;
    const float lbl_w  = fit.label_w;
    const float content_w =
        std::max(std::min(std::max(name_w + name_prefix_w, fit.content_w), max_content_w), data_w);
    const int   name_rows = static_cast<int>(fit.name_lines.size());
    const float header_h  = row_h * static_cast<float>(name_rows);
    float       divider_h = 8.0f;
    float       tooltip_w = content_w + padding * 2.0f + accent_w;
    float       tooltip_h = padding * 2.0f + header_h + divider_h + row_h * 3.0f;

    const overlay_fit::Box box = overlay_fit::place_near_anchor(nearest.screen_x,
                                                                nearest.screen_y,
                                                                tooltip_w,
                                                                tooltip_h,
                                                                18.0f,
                                                                12.0f,
                                                                20.0f,
                                                                window_width,
                                                                window_height,
                                                                overlay_fit::WINDOW_MARGIN,
                                                                top_limit_);
    const float            tx  = box.x;
    const float            ty  = box.y;

    ImDrawList* fg  = dl ? dl : ImGui::GetForegroundDrawList();
    float       rnd = ui::tokens::RADIUS_MD;

    ImU32 sh_col = IM_COL32(0, 0, 0, static_cast<int>(48.0f * opacity_));
    fg->AddRectFilled(ImVec2(tx + 4.0f, ty + 4.0f),
                      ImVec2(tx + tooltip_w + 4.0f, ty + tooltip_h + 4.0f),
                      sh_col,
                      rnd + 2.0f);

    if (colors.glow_intensity > 0.01f)
    {
        ImU32 glow_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                  series_color.g,
                                                  series_color.b,
                                                  0.14f * opacity_ * colors.glow_intensity));
        fg->AddRect(ImVec2(tx - 1.0f, ty - 1.0f),
                    ImVec2(tx + tooltip_w + 1.0f, ty + tooltip_h + 1.0f),
                    glow_col,
                    rnd + 2.0f,
                    0,
                    2.0f);
    }

    ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                         colors.tooltip_bg.g,
                                                         colors.tooltip_bg.b,
                                                         colors.tooltip_bg.a * opacity_));
    fg->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + tooltip_w, ty + tooltip_h), bg_col, rnd);

    fg->AddRectFilled(ImVec2(tx, ty),
                      ImVec2(tx + accent_w, ty + tooltip_h),
                      ImGui::ColorConvertFloat4ToU32(
                          ImVec4(series_color.r, series_color.g, series_color.b, opacity_)),
                      rnd,
                      ImDrawFlags_RoundCornersLeft);

    ImU32 border_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_border.r,
                                                             colors.tooltip_border.g,
                                                             colors.tooltip_border.b,
                                                             colors.tooltip_border.a * opacity_));
    fg->AddRect(ImVec2(tx, ty), ImVec2(tx + tooltip_w, ty + tooltip_h), border_col, rnd, 0, 0.75f);

    float ox = tx + accent_w + padding;
    float oy = ty + padding;

    float cy_name = oy + (row_h - swatch_r * 2.0f) * 0.5f;
    fg->AddCircleFilled(ImVec2(ox + swatch_r, cy_name + swatch_r),
                        swatch_r,
                        ImGui::ColorConvertFloat4ToU32(
                            ImVec4(series_color.r, series_color.g, series_color.b, opacity_)));
    const ImU32 name_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_primary.r,
                                                                 colors.text_primary.g,
                                                                 colors.text_primary.b,
                                                                 colors.text_primary.a * opacity_));
    for (int i = 0; i < name_rows; ++i)
    {
        fg->AddText(body_font,
                    name_sz,
                    ImVec2(ox + name_prefix_w,
                           oy + row_h * static_cast<float>(i) + (row_h - name_sz) * 0.5f),
                    name_col,
                    visual_order(fit.name_lines[static_cast<size_t>(i)]).c_str());
    }

    {
        float div_y   = oy + header_h + divider_h * 0.5f - 0.5f;
        ImU32 div_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                              colors.border_subtle.g,
                                                              colors.border_subtle.b,
                                                              0.40f * opacity_));
        fg->AddLine(ImVec2(ox, div_y), ImVec2(ox + content_w, div_y), div_col, 0.75f);
    }

    // A plain table: no highlighted Z row and no unexplained depth bar under
    // it (S3-25).
    auto draw_coord_row = [&](int row_idx, const char* label, const char* value)
    {
        float ry = oy + header_h + divider_h + row_h * static_cast<float>(row_idx);
        fg->AddText(body_font,
                    font_sz,
                    ImVec2(ox, ry + (row_h - font_sz) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_secondary.r,
                                                          colors.text_secondary.g,
                                                          colors.text_secondary.b,
                                                          opacity_)),
                    label);
        fg->AddText(body_font,
                    font_sz,
                    ImVec2(ox + lbl_w + col_gap, ry + (row_h - font_sz) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_primary.r,
                                                          colors.text_primary.g,
                                                          colors.text_primary.b,
                                                          colors.text_primary.a * opacity_)),
                    value);
    };

    draw_coord_row(0, fit.labels[0].c_str(), x_buf.c_str());
    draw_coord_row(1, fit.labels[1].c_str(), y_buf.c_str());
    draw_coord_row(2, fit.labels[2].c_str(), z_buf.c_str());

    if (nearest.found && in_range)
    {
        float pulse = 0.5f + 0.5f * std::sin(ImGui::GetTime() * 6.0f);
        ImU32 pulse_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                  series_color.g,
                                                  series_color.b,
                                                  (0.15f + 0.20f * pulse) * opacity_));
        fg->AddCircle(ImVec2(nearest.screen_x, nearest.screen_y),
                      10.0f + pulse * 4.0f,
                      pulse_col,
                      32,
                      2.0f);

        ImU32 dot_color = ImGui::ColorConvertFloat4ToU32(
            ImVec4(series_color.r, series_color.g, series_color.b, opacity_));
        ImU32 ring_color = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity_));

        if (colors.glow_intensity > 0.01f)
        {
            ImU32 glow_outer =
                ImGui::ColorConvertFloat4ToU32(ImVec4(series_color.r,
                                                      series_color.g,
                                                      series_color.b,
                                                      0.14f * opacity_ * colors.glow_intensity));
            fg->AddCircleFilled(ImVec2(nearest.screen_x, nearest.screen_y), 14.0f, glow_outer, 24);
        }

        fg->AddCircleFilled(ImVec2(nearest.screen_x, nearest.screen_y), 5.0f, dot_color);
        fg->AddCircle(ImVec2(nearest.screen_x, nearest.screen_y), 5.0f, ring_color, 0, 1.25f);

        ImVec2 tooltip_anchor(tx + tooltip_w * 0.5f, ty + tooltip_h);
        ImVec2 data_point(nearest.screen_x, nearest.screen_y);
        float  dx   = data_point.x - tooltip_anchor.x;
        float  dy   = data_point.y - tooltip_anchor.y;
        float  dist = std::sqrt(dx * dx + dy * dy);
        if (dist > 24.0f)
        {
            ImU32 line_color = ImGui::ColorConvertFloat4ToU32(
                ImVec4(series_color.r, series_color.g, series_color.b, 0.45f * opacity_));
            constexpr float dash_len = 5.0f;
            constexpr float gap_len  = 4.0f;
            float           nx       = dx / dist;
            float           ny       = dy / dist;
            float           pos      = 0.0f;
            while (pos < dist)
            {
                float seg_start = pos;
                float seg_end   = std::min(pos + dash_len, dist);
                fg->AddLine(
                    ImVec2(tooltip_anchor.x + nx * seg_start, tooltip_anchor.y + ny * seg_start),
                    ImVec2(tooltip_anchor.x + nx * seg_end, tooltip_anchor.y + ny * seg_end),
                    line_color,
                    1.25f);
                pos = seg_end + gap_len;
            }
        }
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
