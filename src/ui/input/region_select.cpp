#ifdef SPECTRA_USE_IMGUI

    #include "region_select.hpp"

    #include <algorithm>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/series.hpp>

    #include "core/series_content_key.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/series_probe.hpp"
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

namespace
{
// Both ends of a range, with the same number of decimals: "18.250" and "22.483".  With the
// digits that tell them apart, or values `spread` apart when they are the same.
std::pair<std::string, std::string> format_region_range(double lo, double hi, double spread = 0.0)
{
    if (lo != hi)
        spread = std::abs(hi - lo);
    std::string a        = format_region_value(lo, spread);
    std::string b        = format_region_value(hi, spread);
    const auto  is_fixed = [](const std::string& s)
    { return s.find_first_not_of("-0123456789.") == std::string::npos; };
    if (!is_fixed(a) || !is_fixed(b))
        return {a, b};
    const auto decimals = [](const std::string& s)
    {
        const size_t dot = s.find('.');
        return dot == std::string::npos ? size_t{0} : s.size() - dot - 1;
    };
    const size_t n   = std::max(decimals(a), decimals(b));
    const auto   pad = [&](std::string& s)
    {
        const size_t have = decimals(s);
        if (have == 0 && n > 0)
            s += '.';
        s.append(n - have, '0');
    };
    pad(a);
    pad(b);
    return {a, b};
}
}   // namespace

std::vector<std::string> region_stats_rows(const RegionStatistics& stats,
                                           double                  box_x0,
                                           double                  box_x1,
                                           double                  box_y0,
                                           double                  box_y1)
{
    std::vector<std::string> rows;
    if (stats.point_count == 0)
    {
        const auto [x0, x1] = format_region_range(box_x0, box_x1);
        const auto [y0, y1] = format_region_range(box_y0, box_y1);
        rows.push_back("0 points in region");
        rows.push_back(std::format("Box X: [{}, {}]  Y: [{}, {}]", x0, x1, y0, y1));
        return rows;
    }

    const auto [x_lo, x_hi] = format_region_range(stats.x_min, stats.x_max);
    // "Min: v at X = x   Max: v at X = x": the value and where it is.
    const double x_span   = stats.x_max - stats.x_min;
    auto         extremes = [x_span](double y_min, double x_min, double y_max, double x_max)
    {
        const auto [lo, hi]       = format_region_range(y_min, y_max);
        const auto [lo_at, hi_at] = format_region_range(x_min, x_max, x_span);
        return std::format("Min: {} at X = {}   Max: {} at X = {}", lo, lo_at, hi, hi_at);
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
        rows.push_back(std::format("X: [{}, {}]", x_lo, x_hi));
        return rows;
    }

    rows.push_back(std::format("{} points ({} series)   X: [{}, {}]",
                               stats.point_count,
                               stats.per_series.size(),
                               x_lo,
                               x_hi));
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
    stats_         = {};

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

    // The box ends at the edge of the plot.
    const Rect& vp = map.viewport();
    screen_end_x_  = std::clamp<double>(screen_x, vp.x, static_cast<double>(vp.x) + vp.w);
    screen_end_y_  = std::clamp<double>(screen_y, vp.y, static_cast<double>(vp.y) + vp.h);

    data_x1_ = map.to_data_x(screen_end_x_);
    data_y1_ = map.to_data_y(screen_end_y_);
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
        compute_statistics(*axes);
}

bool RegionSelect::animating() const
{
    return (opacity_ != target_ || stats_old_) && drawn_ == ImGui::GetFrameCount();
}

void RegionSelect::dismiss()
{
    dragging_      = false;
    has_selection_ = false;
    stats_         = {};
    stats_old_     = false;
    opacity_       = 0.0f;
}

// ─── Statistics ─────────────────────────────────────────────────────────────

namespace
{
// Running statistics of y (Welford), and where its extremes are.
struct RunningStats
{
    size_t count      = 0;
    double mean       = 0.0;
    double spread     = 0.0;   // sum of squared differences from the mean
    double sum_sq     = 0.0;
    double x_min      = 0.0;
    double x_max      = 0.0;
    double y_min      = 0.0;
    double y_max      = 0.0;
    double x_at_y_min = 0.0;
    double x_at_y_max = 0.0;

    void add(double x, double y)
    {
        const bool   first = count++ == 0;
        const double d     = y - mean;
        mean += d / static_cast<double>(count);
        spread += d * (y - mean);
        sum_sq += y * y;
        x_min = first ? x : std::min(x_min, x);
        x_max = first ? x : std::max(x_max, x);
        if (first || y < y_min)
        {
            y_min      = y;
            x_at_y_min = x;
        }
        if (first || y > y_max)
        {
            y_max      = y;
            x_at_y_max = x;
        }
    }

    // RegionStatistics and its PerSeries name these alike.
    template <typename Out>
    void write_y(Out& out) const
    {
        out.y_min      = y_min;
        out.y_max      = y_max;
        out.x_at_y_min = x_at_y_min;
        out.x_at_y_max = x_at_y_max;
        out.y_mean     = mean;
        out.y_rms      = std::sqrt(sum_sq / static_cast<double>(count));
        out.y_std      = count > 1 ? std::sqrt(spread / static_cast<double>(count - 1)) : 0.0;
    }
};
}   // namespace

AxisLimits RegionSelect::right_box(const Axes& axes) const
{
    if (!axes.twin())
        return {};
    const AxisMapping left(axes);
    const AxisMapping right(*axes.twin());
    const double      y0 = right.to_data_y(left.to_screen_y(data_y0_));
    const double      y1 = right.to_data_y(left.to_screen_y(data_y1_));
    return {std::min(y0, y1), std::max(y0, y1)};
}

bool RegionSelect::up_to_date(const Axes& axes) const
{
    if (!detail::series_content_key_matches(stats_of_, axes.series()))
        return false;
    const Axes* right = axes.twin();
    if (!right)
        return stats_of_right_.empty();
    // The right axis moves along with the left one, up to rounding.
    const AxisLimits now = right_box(axes);
    const double     tol = 1e-6 * (now.max - now.min);
    return detail::series_content_key_matches(stats_of_right_, right->series())
           && std::abs(now.min - stats_box_right_.min) <= tol
           && std::abs(now.max - stats_box_right_.max) <= tol;
}

void RegionSelect::refresh(const Axes& axes, double now)
{
    constexpr double INTERVAL = 0.25;
    stats_old_                = has_selection_ && !up_to_date(axes);
    if (!stats_old_ || now - stats_time_ < INTERVAL)
        return;
    compute_statistics(axes);
    stats_time_ = now;
    stats_old_  = false;
}

void RegionSelect::compute_statistics(const Axes& axes)
{
    const Axes* tw = axes.twin();
    stats_         = {};
    stats_of_      = detail::make_series_content_key(axes.series());
    stats_of_right_.clear();
    if (tw)
        stats_of_right_ = detail::make_series_content_key(tw->series());
    stats_box_right_ = right_box(axes);
    RunningStats all;
    const double x0 = data_x_min();
    const double x1 = data_x_max();

    const auto add_axes = [&](const Axes& ax, double y0, double y1)
    {
        for (const auto& series : ax.series())
        {
            if (!series || !series->visible())
                continue;
            RunningStats one;
            probe::visit_samples(*series,
                                 x0,
                                 x1,
                                 [&](size_t, double x, double y)
                                 {
                                     if (x >= x0 && x <= x1 && y >= y0 && y <= y1)
                                     {
                                         one.add(x, y);
                                         all.add(x, y);
                                     }
                                     return true;
                                 });
            if (one.count == 0)
                continue;
            RegionStatistics::PerSeries ps;
            ps.label = series->label().empty() ? "Series" : series->label();
            if (ax.is_twin())
                ps.label += " (R)";   // in the right Y axis' units
            ps.count = one.count;
            one.write_y(ps);
            stats_.per_series.push_back(std::move(ps));
        }
    };
    add_axes(axes, data_y_min(), data_y_max());
    // The right Y axis (twinx) shares the plot area: its series inside the
    // same box, read on its own y scale.
    if (tw)
        add_axes(*tw, stats_box_right_.min, stats_box_right_.max);

    if (all.count == 0)
        return;
    stats_.point_count = all.count;
    stats_.x_min       = all.x_min;
    stats_.x_max       = all.x_max;
    all.write_y(stats_);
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

    if (axes)
        refresh(*axes, ImGui::GetTime());

    const Rect& viewport = map.viewport();
    bool        visible  = dragging_ || has_selection_;

    // Animate opacity
    float target = visible ? 1.0f : 0.0f;
    float dt     = ImGui::GetIO().DeltaTime;
    target_      = target;
    drawn_       = ImGui::GetFrameCount();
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
        buttons.push_back("Keep as Event...");
        buttons.push_back("Copy x range");
        buttons.push_back("Export x range...");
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
                Axes* const      ax = target;
                const AxisLimits x{x_lo, x_hi};
                const AxisLimits y{y_lo, y_hi};
                dismiss();
                if (on_zoom_)
                {
                    on_zoom_(ax, x, y);
                }
                else
                {
                    ax->xlim(x.min, x.max);
                    ax->ylim(y.min, y.max);
                }
            }
        }
        if (on_action_)
        {
            // The rows of this subplot inside the rectangle's x range: every
            // series, also what lies above or below the box.
            ImGui::SameLine();
            if (ImGui::SmallButton("Keep as Event..."))
                on_action_(Action::KeepEvent);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Name this x range and mark it in the plots");
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy x range"))
                on_action_(Action::Copy);
            ImGui::SameLine();
            if (ImGui::SmallButton("Export x range..."))
            {
                if (several_plots_)
                    ImGui::OpenPopup("##export_which");
                else
                    on_action_(Action::ExportCsv);
            }
            if (ImGui::BeginPopup("##export_which"))
            {
                if (ImGui::MenuItem("This Subplot..."))
                    on_action_(Action::ExportCsv);
                if (ImGui::MenuItem("All Subplots..."))
                    on_action_(Action::ExportCsvAll);
                ImGui::EndPopup();
            }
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
