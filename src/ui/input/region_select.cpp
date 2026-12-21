#ifdef SPECTRA_USE_IMGUI

    #include "region_select.hpp"

    #include <algorithm>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/series.hpp>

    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra
{

void RegionSelect::set_fonts(ImFont* body, ImFont* heading)
{
    font_body_    = body;
    font_heading_ = heading;
}

RegionPopupPos
region_popup_pos(float rx0, float ry0, float rx1, float ry1, float w, float h, const Rect& bounds)
{
    constexpr float GAP    = 8.0f;
    const float     top    = bounds.y;
    const float     bottom = bounds.y + bounds.h;
    RegionPopupPos  p;
    p.x = std::clamp((rx0 + rx1) * 0.5f - w * 0.5f,
                     bounds.x,
                     std::max(bounds.x, bounds.x + bounds.w - w));
    if (ry1 + GAP + h <= bottom)
    {
        p.y = ry1 + GAP;   // below the selection
        return p;
    }
    if (ry0 - GAP - h >= top)
    {
        p.y = ry0 - GAP - h;   // above it
        return p;
    }
    // A tall selection: beside it, else over it; top-aligned, inside bounds.
    p.y = std::max(top, std::min(ry0, bottom - h));
    if (rx1 + GAP + w <= bounds.x + bounds.w)
        p.x = rx1 + GAP;
    else if (rx0 - GAP - w >= bounds.x)
        p.x = rx0 - GAP - w;
    return p;
}

std::string format_region_value(double value, double spread)
{
    int digits = 4;
    if (std::isfinite(value) && std::isfinite(spread) && spread > 0.0 && value != 0.0)
    {
        const double ratio = std::abs(value) / spread;
        if (ratio > 1.0)
            digits += static_cast<int>(std::ceil(std::log10(ratio)));
    }
    return std::format("{:.{}g}", value, std::clamp(digits, 4, 15));
}

std::vector<std::string> region_stats_rows(const RegionStatistics& stats,
                                           double                  box_x0,
                                           double                  box_x1,
                                           double                  box_y0,
                                           double                  box_y1)
{
    std::vector<std::string> rows;
    if (stats.point_count == 0)
    {
        const double xs = box_x1 - box_x0;
        const double ys = box_y1 - box_y0;
        rows.push_back("0 points in region");
        rows.push_back(std::format("Box X: [{}, {}]  Y: [{}, {}]",
                                   format_region_value(box_x0, xs),
                                   format_region_value(box_x1, xs),
                                   format_region_value(box_y0, ys),
                                   format_region_value(box_y1, ys)));
        return rows;
    }

    const double xs = stats.x_max - stats.x_min;
    // "Min: v at X = x   Max: v at X = x": the value and where it is.
    auto extremes = [xs](double y_min, double x_min, double y_max, double x_max)
    {
        const double ys = y_max - y_min;
        return std::format("Min: {} at X = {}   Max: {} at X = {}",
                           format_region_value(y_min, ys),
                           format_region_value(x_min, xs),
                           format_region_value(y_max, ys),
                           format_region_value(x_max, xs));
    };

    if (stats.per_series.size() <= 1)
    {
        const std::string label =
            stats.per_series.empty() ? std::string{} : stats.per_series.front().label + ": ";
        rows.push_back(std::format("{}{} points", label, stats.point_count));
        rows.push_back(std::format("Mean: {}   Std: {:.4g}   RMS: {:.4g}",
                                   format_region_value(stats.y_mean, stats.y_max - stats.y_min),
                                   stats.y_std,
                                   stats.y_rms));
        rows.push_back(extremes(stats.y_min, stats.x_at_y_min, stats.y_max, stats.x_at_y_max));
        rows.push_back(std::format("X: [{}, {}]",
                                   format_region_value(stats.x_min, xs),
                                   format_region_value(stats.x_max, xs)));
        return rows;
    }

    rows.push_back(std::format("{} points ({} series)   X: [{}, {}]",
                               stats.point_count,
                               stats.per_series.size(),
                               format_region_value(stats.x_min, xs),
                               format_region_value(stats.x_max, xs)));
    const size_t max_show = std::min<size_t>(stats.per_series.size(), 6);
    for (size_t i = 0; i < max_show; ++i)
    {
        const auto& ps = stats.per_series[i];
        rows.push_back(std::format("{}: n={}  mean={}  std={:.4g}  rms={:.4g}",
                                   ps.label,
                                   ps.count,
                                   format_region_value(ps.y_mean, ps.y_max - ps.y_min),
                                   ps.y_std,
                                   ps.y_rms));
        rows.push_back("    " + extremes(ps.y_min, ps.x_at_y_min, ps.y_max, ps.x_at_y_max));
    }
    if (stats.per_series.size() > max_show)
        rows.push_back(std::format("... +{} more series", stats.per_series.size() - max_show));
    return rows;
}

// ─── Selection lifecycle ────────────────────────────────────────────────────

void RegionSelect::begin(double screen_x, double screen_y, const AxisMapping& map)
{
    dragging_      = true;
    has_selection_ = false;
    selected_points_.clear();
    stats_ = {};

    screen_start_x_ = screen_x;
    screen_start_y_ = screen_y;
    screen_end_x_   = screen_x;
    screen_end_y_   = screen_y;

    data_x0_ = map.to_data_x(screen_x);
    data_y0_ = map.to_data_y(screen_y);
    data_x1_ = data_x0_;
    data_y1_ = data_y0_;

    opacity_ = 0.0f;
}

void RegionSelect::update_drag(double screen_x, double screen_y, const AxisMapping& map)
{
    if (!dragging_)
        return;

    screen_end_x_ = screen_x;
    screen_end_y_ = screen_y;

    data_x1_ = map.to_data_x(screen_x);
    data_y1_ = map.to_data_y(screen_y);
}

void RegionSelect::finish(const Axes* axes)
{
    if (!dragging_)
        return;
    dragging_ = false;

    // Require minimum selection size in screen pixels (so nano-scale data plots work).
    const double spx = std::abs(screen_end_x_ - screen_start_x_);
    const double spy = std::abs(screen_end_y_ - screen_start_y_);
    if (spx < 4.0 && spy < 4.0)
    {
        dismiss();
        return;
    }

    has_selection_ = true;

    if (axes)
    {
        collect_points(axes);
        compute_statistics();
    }
}

void RegionSelect::dismiss()
{
    dragging_      = false;
    has_selection_ = false;
    selected_points_.clear();
    stats_   = {};
    opacity_ = 0.0f;
}

// ─── Point collection ───────────────────────────────────────────────────────

void RegionSelect::collect_points(const Axes* axes)
{
    selected_points_.clear();
    right_axis_series_.clear();
    if (!axes)
        return;

    const double xmin = std::min(data_x0_, data_x1_);
    const double xmax = std::max(data_x0_, data_x1_);
    collect_points(*axes, xmin, xmax, std::min(data_y0_, data_y1_), std::max(data_y0_, data_y1_));

    // The right Y axis (twinx) shares the plot area: its series inside the
    // same box, read on its own y scale.
    if (const Axes* tw = axes->twin())
    {
        const AxisMapping map(*tw);
        const double      y0 = map.to_data_y(screen_start_y_);
        const double      y1 = map.to_data_y(screen_end_y_);
        collect_points(*tw, xmin, xmax, std::min(y0, y1), std::max(y0, y1));
    }
}

void RegionSelect::collect_points(const Axes& axes,
                                  double      xmin,
                                  double      xmax,
                                  double      ymin,
                                  double      ymax)
{
    for (auto& series_ptr : axes.series())
    {
        if (!series_ptr || !series_ptr->visible())
            continue;
        if (axes.is_twin())
            right_axis_series_.push_back(series_ptr.get());

        const float* x_data = nullptr;
        const float* y_data = nullptr;
        size_t       count  = 0;

        if (auto* ls = dynamic_cast<LineSeries*>(series_ptr.get()))
        {
            x_data = ls->x_data().data();
            y_data = ls->y_data().data();
            count  = ls->point_count();
        }
        else if (auto* sc = dynamic_cast<ScatterSeries*>(series_ptr.get()))
        {
            x_data = sc->x_data().data();
            y_data = sc->y_data().data();
            count  = sc->point_count();
        }

        if (!x_data || !y_data || count == 0)
            continue;

        // Compare absolute values (stored float + double origin) so series
        // with an x/y offset are selected where they are drawn.
        const double xoff = series_ptr->x_offset();
        const double yoff = series_ptr->y_offset();
        for (size_t i = 0; i < count; ++i)
        {
            const double x = xoff + static_cast<double>(x_data[i]);
            const double y = yoff + static_cast<double>(y_data[i]);
            if (x >= xmin && x <= xmax && y >= ymin && y <= ymax)
                selected_points_.push_back({series_ptr.get(), i, x, y});
        }
    }
}

void RegionSelect::compute_statistics()
{
    stats_ = {};
    if (selected_points_.empty())
        return;

    stats_.point_count = selected_points_.size();
    stats_.x_min       = selected_points_[0].data_x;
    stats_.x_max       = selected_points_[0].data_x;
    stats_.y_min       = selected_points_[0].data_y;
    stats_.y_max       = selected_points_[0].data_y;
    stats_.x_at_y_min  = selected_points_[0].data_x;
    stats_.x_at_y_max  = selected_points_[0].data_x;

    double sum_y    = 0.0;
    double sum_sq_y = 0.0;
    for (const auto& pt : selected_points_)
    {
        if (!std::isfinite(pt.data_x) || !std::isfinite(pt.data_y))
            continue;
        stats_.x_min = std::min(stats_.x_min, pt.data_x);
        stats_.x_max = std::max(stats_.x_max, pt.data_x);
        if (pt.data_y < stats_.y_min)
        {
            stats_.y_min      = pt.data_y;
            stats_.x_at_y_min = pt.data_x;
        }
        if (pt.data_y > stats_.y_max)
        {
            stats_.y_max      = pt.data_y;
            stats_.x_at_y_max = pt.data_x;
        }
        sum_y += pt.data_y;
        sum_sq_y += pt.data_y * pt.data_y;
    }

    stats_.y_mean = sum_y / static_cast<double>(stats_.point_count);
    stats_.y_rms  = std::sqrt(sum_sq_y / static_cast<double>(stats_.point_count));

    // Standard deviation (sample)
    if (stats_.point_count > 1)
    {
        double sum_sq = 0.0;
        for (const auto& pt : selected_points_)
        {
            const double diff = pt.data_y - stats_.y_mean;
            sum_sq += diff * diff;
        }
        stats_.y_std = std::sqrt(sum_sq / static_cast<double>(stats_.point_count - 1));
    }

    // Per-series breakdown so multi-series plots don't silently blend unrelated signals.
    std::vector<const Series*> order;
    std::uint64_t              last_id = 0;   // a series' points are stored together:
    for (const auto& pt : selected_points_)   // look each series up about once
    {
        if (pt.series.id() == last_id)
            continue;
        last_id          = pt.series.id();
        const Series* sp = pt.series.get();
        if (sp == nullptr)
            continue;   // series gone: its points are not reported
        if (std::find(order.begin(), order.end(), sp) == order.end())
            order.push_back(sp);
    }
    stats_.per_series.clear();
    for (const Series* sp : order)
    {
        RegionStatistics::PerSeries ps;
        ps.label = (sp && !sp->label().empty()) ? sp->label() : "Series";
        const bool on_right =
            std::any_of(right_axis_series_.begin(),
                        right_axis_series_.end(),
                        [sp](const SeriesRef<const Series>& r) { return r.is(sp); });
        if (on_right)
            ps.label += " (R)";   // in the right Y axis' units
        double sy = 0.0, ssq = 0.0;
        bool   first = true;
        for (const auto& pt : selected_points_)
        {
            if (!pt.series.is(sp) || !std::isfinite(pt.data_y))
                continue;
            if (first || pt.data_y < ps.y_min)
            {
                ps.y_min      = pt.data_y;
                ps.x_at_y_min = pt.data_x;
            }
            if (first || pt.data_y > ps.y_max)
            {
                ps.y_max      = pt.data_y;
                ps.x_at_y_max = pt.data_x;
            }
            first = false;
            sy += pt.data_y;
            ssq += pt.data_y * pt.data_y;
            ++ps.count;
        }
        if (ps.count > 0)
        {
            ps.y_mean = sy / static_cast<double>(ps.count);
            ps.y_rms  = std::sqrt(ssq / static_cast<double>(ps.count));
            if (ps.count > 1)
            {
                double vsum = 0.0;
                for (const auto& pt : selected_points_)
                {
                    if (!pt.series.is(sp) || !std::isfinite(pt.data_y))
                        continue;
                    const double d = pt.data_y - ps.y_mean;
                    vsum += d * d;
                }
                ps.y_std = std::sqrt(vsum / static_cast<double>(ps.count - 1));
            }
            stats_.per_series.push_back(std::move(ps));
        }
    }
}

// ─── Drawing ────────────────────────────────────────────────────────────────

void RegionSelect::draw(const AxisMapping& map, float window_width, float window_height)
{
    // The target axes may have been destroyed since the selection was made:
    // resolve it once and reset the region if it is gone.
    Axes* axes = nullptr;
    if (target_axes_.id() != 0)
    {
        axes = target_axes_.get();
        if (!axes)
        {
            dismiss();
            return;
        }
    }

    const Rect& viewport = map.viewport();
    bool        visible  = dragging_ || has_selection_;

    // Animate opacity
    float target = visible ? 1.0f : 0.0f;
    float dt     = ImGui::GetIO().DeltaTime;
    opacity_ += (target - opacity_) * std::min(1.0f, 12.0f * dt);
    if (std::abs(opacity_ - target) < 0.01f)
        opacity_ = target;
    if (opacity_ < 0.01f)
        return;

    const auto& colors = theme_mgr_->colors();
    ImDrawList* fg     = ui::canvas_overlay_draw_list();

    // Convert data rect to screen rect
    const auto sx0 = static_cast<float>(map.to_screen_x(data_x0_));
    const auto sy0 = static_cast<float>(map.to_screen_y(data_y0_));
    const auto sx1 = static_cast<float>(map.to_screen_x(data_x1_));
    const auto sy1 = static_cast<float>(map.to_screen_y(data_y1_));

    // Normalize to min/max
    float rx0 = std::min(sx0, sx1);
    float ry0 = std::min(sy0, sy1);
    float rx1 = std::max(sx0, sx1);
    float ry1 = std::max(sy0, sy1);

    // Clamp to viewport
    rx0 = std::max(rx0, viewport.x);
    ry0 = std::max(ry0, viewport.y);
    rx1 = std::min(rx1, viewport.x + viewport.w);
    ry1 = std::min(ry1, viewport.y + viewport.h);

    // ROI fill using roi_fill theme token
    ImU32 fill_col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(colors.roi_fill.r, colors.roi_fill.g, colors.roi_fill.b, fill_alpha_ * opacity_));
    fg->AddRectFilled(ImVec2(rx0, ry0), ImVec2(rx1, ry1), fill_col);

    // ROI border — dashed using roi_border theme token
    ImU32 border_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.roi_border.r,
                                                             colors.roi_border.g,
                                                             colors.roi_border.b,
                                                             colors.roi_border.a * opacity_));
    {
        constexpr float DASH        = 6.0f;
        constexpr float GAP         = 4.0f;
        auto            draw_dashed = [&](float x0, float y0, float x1, float y1)
        {
            float dx  = x1 - x0;
            float dy  = y1 - y0;
            float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1.0f)
                return;
            float nx  = dx / len;
            float ny  = dy / len;
            float pos = 0.0f;
            while (pos < len)
            {
                float end = std::min(pos + DASH, len);
                fg->AddLine(ImVec2(x0 + nx * pos, y0 + ny * pos),
                            ImVec2(x0 + nx * end, y0 + ny * end),
                            border_col,
                            1.5f);
                pos += DASH + GAP;
            }
        };
        draw_dashed(rx0, ry0, rx1, ry0);   // top
        draw_dashed(rx1, ry0, rx1, ry1);   // right
        draw_dashed(rx1, ry1, rx0, ry1);   // bottom
        draw_dashed(rx0, ry1, rx0, ry0);   // left
    }

    // Night theme glow around ROI border
    if (colors.glow_intensity > 0.01f)
    {
        ImU32 glow_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.accent_glow.r,
                                                  colors.accent_glow.g,
                                                  colors.accent_glow.b,
                                                  colors.accent_glow.a * opacity_ * 0.25f));
        fg->AddRect(ImVec2(rx0 - 1, ry0 - 1), ImVec2(rx1 + 1, ry1 + 1), glow_col, 0.0f, 0, 2.0f);
    }

    // ─── Floating mini-toolbar (shown even when 0 points so user can dismiss/zoom) ──
    if (has_selection_ && !dragging_)
    {
        draw_mini_toolbar(rx0, ry0, rx1, ry1, viewport, window_width, window_height, axes);
    }
}

void RegionSelect::draw_mini_toolbar(float       rx0,
                                     float       ry0,
                                     float       rx1,
                                     float       ry1,
                                     const Rect& plot,
                                     float       window_width,
                                     float       window_height,
                                     Axes*       target)
{
    const auto& colors = theme_mgr_->colors();

    // Format statistics (handles 0 points gracefully, plus per-series breakdown)
    const double x_lo = data_x_min();
    const double x_hi = data_x_max();
    const double y_lo = data_y_min();
    const double y_hi = data_y_max();

    const std::vector<std::string> rows = region_stats_rows(stats_, x_lo, x_hi, y_lo, y_hi);

    // Sized from what is drawn: the rows and the button row in the current
    // font (the font the window draws with), so no button is cut off.
    const ImGuiStyle&        style = ImGui::GetStyle();
    const float              pad   = 10.0f;
    const ImVec2             btn_pad(6.0f, 2.0f);   // FramePadding pushed for the buttons
    std::vector<const char*> buttons = {"Copy Stats"};
    if (target && x_hi > x_lo && y_hi > y_lo)
        buttons.push_back("Zoom to ROI");
    if (on_action_)
    {
        buttons.push_back("Copy Data");
        buttons.push_back("Export CSV...");
    }
    buttons.push_back("Dismiss");
    float buttons_w = 0.0f;
    for (const char* b : buttons)
        buttons_w += ImGui::CalcTextSize(b).x + btn_pad.x * 2.0f;
    buttons_w += style.ItemSpacing.x * static_cast<float>(buttons.size() - 1);

    float content_w = std::max(210.0f, buttons_w);
    for (const auto& r : rows)
        content_w = std::max(content_w, ImGui::CalcTextSize(r.c_str()).x);
    const float toolbar_w = std::min(content_w + pad * 2.0f, std::max(0.0f, window_width - 8.0f));
    const float toolbar_h =
        pad * 2.0f + ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(rows.size())
        + style.ItemSpacing.y   // Spacing()
        + ImGui::GetFontSize() + btn_pad.y * 2.0f;

    // Below the selection, else above it, inside the plot area plus the
    // tick-label band under it: never under the tab strip or status bar.
    const float          left   = std::max(4.0f, plot.x - 60.0f);
    const float          right  = std::min(window_width - 4.0f, plot.x + plot.w + 60.0f);
    const float          top    = std::max(4.0f, plot.y);
    const float          bottom = std::min(window_height - 4.0f, plot.y + plot.h + 40.0f);
    const Rect           bounds{left, top, right - left, bottom - top};
    const RegionPopupPos pos = region_popup_pos(rx0, ry0, rx1, ry1, toolbar_w, toolbar_h, bounds);
    const float          tx  = pos.x;
    const float          ty  = pos.y;

    // Draw toolbar window
    ImGui::SetNextWindowPos(ImVec2(tx, ty));
    ImGui::SetNextWindowSize(ImVec2(toolbar_w, 0.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, opacity_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_MD);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(colors.border_default.r,
                                 colors.border_default.g,
                                 colors.border_default.b,
                                 colors.border_default.a));

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_AlwaysAutoResize;

    const bool open = ImGui::Begin("##region_stats", nullptr, flags);
    // Above the data tips and other canvas overlays (S3-04).
    ui::raise_current_window_to_canvas_overlay();
    if (open)
    {
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const ImVec4 col = (i == 0)
                                   ? ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f)
                                   : ImVec4(colors.text_primary.r,
                                            colors.text_primary.g,
                                            colors.text_primary.b,
                                            1.0f);
            ImGui::TextColored(col, "%s", rows[i].c_str());
        }

        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_SM);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, btn_pad);

        if (ImGui::SmallButton("Copy Stats"))
        {
            std::string clip;
            for (const auto& r : rows)
            {
                clip += r;
                clip += '\n';
            }
            ImGui::SetClipboardText(clip.c_str());
        }
        if (target && x_hi > x_lo && y_hi > y_lo)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Zoom to ROI"))
            {
                target->xlim(x_lo, x_hi);
                target->ylim(y_lo, y_hi);
                dismiss();
            }
        }
        if (on_action_)
        {
            // The rows of this subplot inside the rectangle's x-range.
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy Data"))
                on_action_(Action::Copy);
            ImGui::SameLine();
            if (ImGui::SmallButton("Export CSV..."))
                on_action_(Action::ExportCsv);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Dismiss"))
        {
            dismiss();
        }

        ImGui::PopStyleVar(2);
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
