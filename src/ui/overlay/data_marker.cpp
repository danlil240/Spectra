#ifdef SPECTRA_USE_IMGUI

    #include "data_marker.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes3d.hpp>

    #include "axes3d_pick.hpp"
    #include "axis_readout.hpp"
    #include "core/label_layout.hpp"
    #include "core/stored_samples.hpp"
    #include "measure_math.hpp"
    #include "readout_format.hpp"
    #include "core/bidi.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/overlay/overlay_scale.hpp"

namespace spectra
{

namespace
{
// True while every object a marker points at is still alive (an unset ref is
// fine: it never pointed at anything).
bool marker_targets_alive(const DataMarker& m)
{
    return !(m.series.id() != 0 && !m.series.get()) && !(m.axes.id() != 0 && !m.axes.get())
           && !(m.axes3d.id() != 0 && !m.axes3d.get());
}

// "X: 1.5   Y: 2", or with the axes' readout names ("f [Hz]: 12.5   PSD [dB]: -3").
std::string marker_coord_text(const DataMarker& m)
{
    const Axes*          ax = m.axes.get();
    const Axes::Readout* r  = ax ? &ax->readout() : nullptr;
    const std::string    x  = r && !r->x_name.empty() ? r->x_name : std::string("X");
    const std::string    y  = r && !r->y_name.empty() ? r->y_name : std::string("Y");
    return x + ": " + ui::format_axis_value(ax, ui::ReadoutAxis::X, m.data_x, 6) + "   " + y + ": "
           + ui::format_axis_value(ax, ui::ReadoutAxis::Y, m.data_y, 6);
}

// How many samples a series dropped at its front so far.
std::uint64_t dropped_samples(const Series* series)
{
    return series ? detail::StoredSamples::position(*series).first : 0;
}

void measure_slope(DataMarker& m, const Series& series, double x)
{
    if (!(m.slope_window > 0.0))
        m.slope_window = measure::slope_half_window(m.axes.get(), x);
    m.dy_dx_valid =
        measure::point_derivative(series, m.point_index, m.dy_dx, m.slope_window, &m.dy_dx_reach);
    if (!m.dy_dx_valid)
        m.dy_dx = 0.0f;
}

// dy/dx, unless the axes say a slope means nothing there (a spectrum).
bool marker_shows_slope(const DataMarker& m)
{
    const Axes* ax = m.axes.get();
    return m.dy_dx_valid && (!ax || ax->readout().slope);
}

std::string marker_slope_text(const DataMarker& m)
{
    return "dy/dx: " + measure::slope_text(m.dy_dx, m.dy_dx_reach, m.axes.get());
}
}   // namespace

std::string marker_tip_text(const DataMarker& m)
{
    std::string text = marker_coord_text(m);
    if (marker_shows_slope(m))
        text += "\n" + marker_slope_text(m);
    return text;
}

void DataMarkerManager::add(double        data_x,
                            double        data_y,
                            const Series* series,
                            size_t        index,
                            const Axes*   axes,
                            float         dy_dx,
                            bool          dy_dx_valid)
{
    DataMarker m;
    m.data_x       = data_x;
    m.data_y       = data_y;
    m.series       = series;
    m.point_index  = index;
    m.dropped      = dropped_samples(series);
    m.color        = series ? series->color() : colors::white;
    m.series_label = series ? series->label() : std::string();
    m.axes         = axes;
    m.dy_dx        = dy_dx;
    m.dy_dx_valid  = dy_dx_valid;
    markers_.push_back(m);
}

bool DataMarkerManager::toggle_or_add(double        data_x,
                                      double        data_y,
                                      const Series* series,
                                      size_t        index,
                                      const Axes*   axes,
                                      float         dy_dx,
                                      bool          dy_dx_valid)
{
    int existing = find_duplicate(series, index);
    if (existing >= 0)
    {
        remove(static_cast<size_t>(existing));
        return false;
    }
    add(data_x, data_y, series, index, axes, dy_dx, dy_dx_valid);
    return true;
}

void DataMarkerManager::add_3d(double        data_x,
                               double        data_y,
                               double        data_z,
                               const Series* series,
                               size_t        index,
                               const Axes3D* axes3d)
{
    DataMarker m;
    m.data_x       = data_x;
    m.data_y       = data_y;
    m.data_z       = data_z;
    m.series       = series;
    m.point_index  = index;
    m.dropped      = dropped_samples(series);
    m.color        = series ? series->color() : colors::white;
    m.series_label = series ? series->label() : std::string();
    m.axes3d       = axes3d;
    m.is_3d        = true;
    markers_.push_back(m);
}

bool DataMarkerManager::toggle_or_add_3d(double        data_x,
                                         double        data_y,
                                         double        data_z,
                                         const Series* series,
                                         size_t        index,
                                         const Axes3D* axes3d)
{
    int existing = find_duplicate(series, index);
    if (existing >= 0)
    {
        remove(static_cast<size_t>(existing));
        return false;
    }
    add_3d(data_x, data_y, data_z, series, index, axes3d);
    return true;
}

int DataMarkerManager::find_duplicate(const Series* series, size_t point_index) const
{
    for (size_t i = 0; i < markers_.size(); ++i)
    {
        if (markers_[i].series.is(series) && markers_[i].point_index == point_index)
            return static_cast<int>(i);
    }
    return -1;
}

// The remove_for_* calls may get a pointer to an object already destroyed
// (is() never reads it); they also drop every marker whose target is gone.
void DataMarkerManager::remove_for_series(const Series* series)
{
    std::erase_if(markers_,
                  [series](const DataMarker& m)
                  { return m.series.is(series) || !marker_targets_alive(m); });
}

void DataMarkerManager::remove_for_axes(const Axes* axes)
{
    std::erase_if(markers_,
                  [axes](const DataMarker& m)
                  { return m.axes.is(axes) || !marker_targets_alive(m); });
}

void DataMarkerManager::retarget_series_axes(const Series* series, const Axes* from, const Axes* to)
{
    for (auto& m : markers_)
        if (m.series.is(series) && m.axes.is(from))
            m.axes = to;
}

void DataMarkerManager::remove_for_axes3d(const Axes3D* axes3d)
{
    std::erase_if(markers_,
                  [axes3d](const DataMarker& m)
                  { return m.axes3d.is(axes3d) || !marker_targets_alive(m); });
}

void DataMarkerManager::prune()
{
    std::erase_if(markers_, [](const DataMarker& m) { return !marker_targets_alive(m); });
}

void DataMarkerManager::refresh_from_series()
{
    // A live series dropped its oldest samples: a tip stays on its sample, and
    // goes with it.
    for (size_t i = 0; i < markers_.size();)
    {
        DataMarker&         m    = markers_[i];
        const std::uint64_t now  = dropped_samples(m.series.get());
        const std::uint64_t gone = now > m.dropped ? now - m.dropped : 0;
        m.dropped                = now;
        if (gone > m.point_index)
        {
            remove(i);
            continue;
        }
        m.point_index -= static_cast<size_t>(gone);
        ++i;
    }
    for (auto& m : markers_)
    {
        const Series* s = m.series.get();
        if (!s)
            continue;
        m.color        = s->color();
        m.series_label = s->label();
        if (!m.is_3d)
        {
            double x = 0.0;
            double y = 0.0;
            if (measure::point_at(*s, m.point_index, x, y))
            {
                m.data_x = x;
                m.data_y = y;
                measure_slope(m, *s, x);
            }
        }
        else if (const auto* ls3 = dynamic_cast<const LineSeries3D*>(s))
        {
            if (m.point_index < ls3->point_count())
            {
                m.data_x = ls3->x_samples()[m.point_index];
                m.data_y = ls3->y_samples()[m.point_index];
                m.data_z = ls3->z_samples()[m.point_index];
            }
        }
        else if (const auto* ss3 = dynamic_cast<const ScatterSeries3D*>(s))
        {
            if (m.point_index < ss3->point_count())
            {
                m.data_x = ss3->x_samples()[m.point_index];
                m.data_y = ss3->y_samples()[m.point_index];
                m.data_z = ss3->z_samples()[m.point_index];
            }
        }
    }
}

void DataMarkerManager::remove(size_t marker_index)
{
    if (marker_index < markers_.size())
    {
        markers_.erase(markers_.begin() + static_cast<std::ptrdiff_t>(marker_index));
    }
}

void DataMarkerManager::clear()
{
    markers_.clear();
}

void DataMarkerManager::insert(size_t marker_index, DataMarker marker)
{
    marker_index = std::min(marker_index, markers_.size());
    markers_.insert(markers_.begin() + static_cast<std::ptrdiff_t>(marker_index),
                    std::move(marker));
}

void DataMarkerManager::select_only(size_t idx)
{
    for (size_t i = 0; i < markers_.size(); ++i)
        markers_[i].selected = (i == idx);
}

void DataMarkerManager::toggle_selected(size_t idx)
{
    if (idx < markers_.size())
        markers_[idx].selected = !markers_[idx].selected;
}

bool DataMarkerManager::clear_selection()
{
    bool any = false;
    for (auto& m : markers_)
    {
        any        = any || m.selected;
        m.selected = false;
    }
    return any;
}

void DataMarkerManager::set_reference(const std::vector<size_t>& rows, size_t idx)
{
    for (const size_t i : rows)
        if (DataMarker* m = marker(i))
            m->reference = i == idx;
}

size_t DataMarkerManager::selected_count() const
{
    return static_cast<size_t>(std::count_if(markers_.begin(),
                                             markers_.end(),
                                             [](const DataMarker& m) { return m.selected; }));
}

bool DataMarkerManager::move_to_point(size_t idx, size_t point_index)
{
    if (idx >= markers_.size())
        return false;
    DataMarker&   m = markers_[idx];
    const Series* s = m.series.get();
    if (!s || m.is_3d)
        return false;
    double x = 0.0;
    double y = 0.0;
    if (!measure::point_at(*s, point_index, x, y))
        return false;
    m.data_x       = x;
    m.data_y       = y;
    m.point_index  = point_index;
    m.dropped      = dropped_samples(s);
    m.slope_window = 0.0;
    measure_slope(m, *s, x);
    return true;
}

bool DataMarkerManager::move_to_sample(size_t idx, std::uint64_t sample)
{
    if (idx >= markers_.size())
        return false;
    const std::uint64_t dropped = dropped_samples(markers_[idx].series.get());
    return sample >= dropped && move_to_point(idx, static_cast<size_t>(sample - dropped));
}

namespace
{

// Sizes of a tip, in pixels.
struct TipMetrics
{
    float font_size;
    float pad_x;   // padding inside the box
    float pad_y;
    float line_gap;   // between the text lines
    float arrow_h;    // height of the arrow triangle
    float ring_r;     // outer ring radius of the dot
    float gap;        // between the dot and the arrow tip
};

TipMetrics tip_metrics_2d()
{
    // Body size: tips are read, not glanced at.
    const float s = ui::overlay_scale();
    return {ui::overlay_font_size(ImGui::GetFont()),
            8.0f * s,
            5.0f * s,
            3.0f * s,
            7.0f * s,
            6.0f * s,
            4.0f * s};
}

TipMetrics tip_metrics_3d()
{
    const float s = ui::overlay_scale();
    return {ui::overlay_font_size(ImGui::GetFont(), 0.72f),
            6.0f * s,
            3.0f * s,
            2.0f * s,
            5.0f * s,
            5.0f * s,
            3.0f * s};
}

// Where one tip is on screen.  Drawing and hit-testing both use it, so a
// click reaches exactly the tips that are visible, where they are visible.
struct TipBox
{
    size_t      index = 0;              // into the marker list
    float       sx = 0.0f, sy = 0.0f;   // the point
    std::string name;                   // cut to fit when long; empty: no name line
    std::string coord;
    std::string deriv;   // empty: no slope line
    float       name_h = 0.0f, coord_h = 0.0f;
    float       left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
    float       arrow_tip_y = 0.0f;
    bool        flip        = false;   // below the point

    bool hit(float x, float y, float dot_radius) const
    {
        const float dx = x - sx;
        const float dy = y - sy;
        if (dx * dx + dy * dy <= dot_radius * dot_radius)
            return true;
        constexpr float margin = 2.0f;   // slightly larger for easier clicking
        return x >= left - margin && x <= right + margin && y >= top - margin
               && y <= bottom + margin;
    }
};

bool in_viewport(float x, float y, const Rect& vp)
{
    return x >= vp.x && x <= vp.x + vp.w && y >= vp.y && y <= vp.y + vp.h;
}

// Widest tip text, unscaled: longer names are cut in the middle.
constexpr float MAX_TIP_TEXT_W = 300.0f;

// Measure the texts and position the box above the point; below it when it
// would leave the plot at the top or cover a box in @p placed.
void place_tip(TipBox&                    t,
               const std::string&         name,
               const TipMetrics&          k,
               const Rect&                viewport,
               const std::vector<TipBox>& placed)
{
    ImFont*    font = ImGui::GetFont();
    const auto size = [&](const std::string& text)
    {
        return text.empty() ? ImVec2(0, 0)
                            : font->CalcTextSizeA(k.font_size, FLT_MAX, 0.0f, text.c_str());
    };
    const float max_w = std::min(MAX_TIP_TEXT_W * ui::overlay_scale(),
                                 std::max(0.0f, viewport.w - 4.0f - k.pad_x * 2.0f));
    t.name            = fit_label_middle(name,
                              max_w,
                              LabelFont::Label,
                              [&](const std::string& s, LabelFont) { return size(s).x; })
                 .text;
    const ImVec2 name_sz  = size(t.name);
    const ImVec2 coord_sz = size(t.coord);
    const ImVec2 deriv_sz = size(t.deriv);
    t.name_h              = name_sz.y;
    t.coord_h             = coord_sz.y;

    const float text_h = coord_sz.y + (t.name.empty() ? 0.0f : name_sz.y + k.line_gap)
                         + (t.deriv.empty() ? 0.0f : deriv_sz.y + k.line_gap);
    const float box_w = std::max({name_sz.x, coord_sz.x, deriv_sz.x}) + k.pad_x * 2.0f;
    const float box_h = text_h + k.pad_y * 2.0f;

    const float above_top = t.sy - k.ring_r - k.gap - k.arrow_h - box_h;
    const float below_top = t.sy + k.ring_r + k.gap + k.arrow_h;
    const auto  overlaps  = [&](float top)
    {
        const float l = t.sx - box_w * 0.5f;
        const float r = t.sx + box_w * 0.5f;
        for (const TipBox& p : placed)
        {
            if (l < p.right && r > p.left && top < p.bottom && top + box_h > p.top)
                return true;
        }
        return false;
    };
    const bool above_fits = above_top >= viewport.y;
    const bool below_fits = below_top + box_h <= viewport.y + viewport.h;
    t.flip                = !above_fits;
    if (above_fits && below_fits && overlaps(above_top) && !overlaps(below_top))
        t.flip = true;
    else if (!above_fits && below_fits && overlaps(below_top) && !overlaps(above_top)
             && above_top >= viewport.y - box_h * 0.5f)
        t.flip = false;

    t.arrow_tip_y = t.flip ? t.sy + k.ring_r + k.gap : t.sy - k.ring_r - k.gap;
    t.top         = t.flip ? t.arrow_tip_y + k.arrow_h : t.arrow_tip_y - k.arrow_h - box_h;
    t.bottom      = t.top + box_h;

    // Clamp horizontally within the viewport.
    t.left  = t.sx - box_w * 0.5f;
    t.right = t.sx + box_w * 0.5f;
    if (t.left < viewport.x + 2.0f)
    {
        const float shift = (viewport.x + 2.0f) - t.left;
        t.left += shift;
        t.right += shift;
    }
    if (t.right > viewport.x + viewport.w - 2.0f)
    {
        const float shift = t.right - (viewport.x + viewport.w - 2.0f);
        t.left -= shift;
        t.right -= shift;
    }
}

// The visible tips of a 2D plot, in drawing order.
std::vector<TipBox> visible_tips(const std::vector<DataMarker>& markers,
                                 const AxisMapping&             map,
                                 const Axes*                    filter_axes)
{
    std::vector<TipBox> tips;
    if (markers.empty())
        return tips;
    const TipMetrics k = tip_metrics_2d();
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const DataMarker& m = markers[i];
        // A tip whose series or axes is gone is never drawn.
        if (m.is_3d || !marker_targets_alive(m))
            continue;
        // Filter by axes when requested (multi-subplot support)
        if (filter_axes && !m.axes.is(filter_axes))
            continue;
        // Points a log axis cannot draw (x or y <= 0) have no screen position.
        if (!map.x_drawable(m.data_x) || !map.y_drawable(m.data_y))
            continue;
        TipBox t;
        t.index = i;
        t.sx    = static_cast<float>(map.to_screen_x(m.data_x));
        t.sy    = static_cast<float>(map.to_screen_y(m.data_y));
        if (!in_viewport(t.sx, t.sy, map.viewport()))
            continue;
        // Large values (epoch timestamps, big offsets) use fixed notation.
        t.coord = marker_coord_text(m);
        if (marker_shows_slope(m))
            t.deriv = marker_slope_text(m);
        place_tip(t, m.series_label, k, map.viewport(), tips);
        tips.push_back(std::move(t));
    }
    return tips;
}

// The visible tips of a 3D plot, in drawing order.
std::vector<TipBox> visible_tips_3d(const std::vector<DataMarker>& markers, const Axes3D& axes3d)
{
    std::vector<TipBox> tips;
    if (markers.empty())
        return tips;
    const TipMetrics k = tip_metrics_3d();
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const DataMarker& m = markers[i];
        if (!m.is_3d || !m.axes3d.is(&axes3d) || !marker_targets_alive(m))
            continue;
        const Projected3DPoint proj =
            project_axes3d_data_point(axes3d, {m.data_x, m.data_y, m.data_z});
        if (!proj.visible || !in_viewport(proj.screen_x, proj.screen_y, axes3d.viewport()))
            continue;
        TipBox t;
        t.index = i;
        t.sx    = proj.screen_x;
        t.sy    = proj.screen_y;
        // Digits enough to tell two points of the axes apart.
        const auto text = [](double v, AxisLimits l)
        {
            const double span   = std::max(std::abs(l.max - l.min), 1e-300);
            const int    digits = static_cast<int>(std::ceil(std::log10(std::abs(v) / span))) + 4;
            return std::format("{:.{}g}", v, v != 0.0 ? std::clamp(digits, 6, 15) : 6);
        };
        t.coord = text(m.data_x, axes3d.x_limits()) + ", " + text(m.data_y, axes3d.y_limits())
                  + ", " + text(m.data_z, axes3d.z_limits());
        place_tip(t, m.series_label, k, axes3d.viewport(), {});
        tips.push_back(std::move(t));
    }
    return tips;
}

int hit_tip(const std::vector<TipBox>& tips, float x, float y, float radius_px)
{
    const float radius = radius_px * ui::overlay_scale();
    for (const TipBox& t : tips)
    {
        if (t.hit(x, y, radius))
            return static_cast<int>(t.index);
    }
    return -1;
}

}   // namespace

void DataMarkerManager::draw(const AxisMapping& map,
                             float              opacity,
                             const Axes*        filter_axes,
                             ImDrawList*        dl)
{
    if (markers_.empty())
        return;

    const TipMetrics k        = tip_metrics_2d();
    const float      scale    = ui::overlay_scale();
    const auto&      colors   = theme_mgr_->colors();
    ImDrawList*      fg       = dl ? dl : ImGui::GetForegroundDrawList();
    const float      arrow_w  = 7.0f * scale;   // half-width of the arrow base
    const float      corner_r = 8.0f * scale;   // r8: consistent with tooltips
    const float      dot_r    = 4.5f * scale;   // marker dot radius

    for (const TipBox& tip : visible_tips(markers_, map, filter_axes))
    {
        const DataMarker& m  = markers_[tip.index];
        const float       sx = tip.sx;
        const float       sy = tip.sy;

        // ── Marker dot ──────────────────────────────────────────────────
        ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), k.ring_r, ring_col);

        ImU32 fill_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(m.color.r, m.color.g, m.color.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r, fill_col);

        ImU32 border_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_default.r,
                                                                 colors.border_default.g,
                                                                 colors.border_default.b,
                                                                 opacity * 0.4f));
        fg->AddCircle(ImVec2(sx, sy), k.ring_r, border_col, 0, 1.0f);
        if (m.selected)
        {
            // Selected (arrow keys step it, two selected show a delta).
            fg->AddCircle(ImVec2(sx, sy),
                          k.ring_r + 3.0f,
                          ui::to_imu32(colors.accent, opacity),
                          0,
                          2.0f);
        }

        const float box_left = tip.left, box_right = tip.right;
        const float box_top = tip.top, box_bot = tip.bottom;

        // ── Draw shadow ─────────────────────────────────────────────
        ImU32 shadow_col = ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.12f * opacity));
        fg->AddRectFilled(ImVec2(box_left + 1.0f, box_top + 2.0f),
                          ImVec2(box_right + 1.0f, box_bot + 2.0f),
                          shadow_col,
                          corner_r);

        // ── Draw box background — glass-like, matches tooltip_bg ──────────
        ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                             colors.tooltip_bg.g,
                                                             colors.tooltip_bg.b,
                                                             colors.tooltip_bg.a * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top), ImVec2(box_right, box_bot), bg_col, corner_r);

        // ── Draw arrow triangle connecting box to point ─────────────────
        float acx = std::clamp(sx, box_left + corner_r, box_right - corner_r);
        if (!tip.flip)
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_bot),
                                  ImVec2(acx + arrow_w, box_bot),
                                  ImVec2(acx, tip.arrow_tip_y),
                                  bg_col);
        }
        else
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_top),
                                  ImVec2(acx + arrow_w, box_top),
                                  ImVec2(acx, tip.arrow_tip_y),
                                  bg_col);
        }

        // ── Draw box border — hairline, matches tooltip_border ────────────
        ImU32 box_border =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_border.r,
                                                  colors.tooltip_border.g,
                                                  colors.tooltip_border.b,
                                                  colors.tooltip_border.a * opacity));
        fg->AddRect(ImVec2(box_left, box_top),
                    ImVec2(box_right, box_bot),
                    box_border,
                    corner_r,
                    0,
                    0.5f);

        // ── Color accent bar on left edge ─────────────────────────────────
        ImU32 accent_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(m.color.r, m.color.g, m.color.b, 0.85f * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top + corner_r),
                          ImVec2(box_left + 2.5f, box_bot - corner_r),
                          accent_col);

        // ── Draw text ───────────────────────────────────────────────────
        ImU32 text_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, opacity));
        ImU32 text_dim = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_secondary.r,
                                                               colors.text_secondary.g,
                                                               colors.text_secondary.b,
                                                               opacity));

        ImFont*     font = ImGui::GetFont();
        const float tx   = box_left + k.pad_x;
        float       ty   = box_top + k.pad_y;
        if (!tip.name.empty())
        {
            const std::string shown = spectra::visual_order(tip.name);
            fg->AddText(font, k.font_size, ImVec2(tx, ty), text_col, shown.c_str());
            ty += tip.name_h + k.line_gap;
        }
        fg->AddText(font, k.font_size, ImVec2(tx, ty), text_dim, tip.coord.c_str());
        if (!tip.deriv.empty())
        {
            ty += tip.coord_h + k.line_gap;
            fg->AddText(font, k.font_size, ImVec2(tx, ty), text_dim, tip.deriv.c_str());
        }
    }
}

int DataMarkerManager::hit_test(float              screen_x,
                                float              screen_y,
                                const AxisMapping& map,
                                float              radius_px,
                                const Axes*        filter_axes) const
{
    return hit_tip(visible_tips(markers_, map, filter_axes), screen_x, screen_y, radius_px);
}

void DataMarkerManager::draw_3d(const Axes3D& axes3d, float opacity, ImDrawList* dl)
{
    if (markers_.empty())
        return;

    const TipMetrics k        = tip_metrics_3d();
    const float      scale    = ui::overlay_scale();
    const auto&      colors   = theme_mgr_->colors();
    ImDrawList*      fg       = dl ? dl : ImGui::GetForegroundDrawList();
    const float      arrow_w  = 5.0f * scale;
    const float      corner_r = 6.0f * scale;
    const float      dot_r    = 3.5f * scale;

    for (const TipBox& tip : visible_tips_3d(markers_, axes3d))
    {
        const DataMarker& m  = markers_[tip.index];
        const float       sx = tip.sx;
        const float       sy = tip.sy;

        ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), k.ring_r, ring_col);
        ImU32 fill_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(m.color.r, m.color.g, m.color.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r, fill_col);

        const float box_left = tip.left, box_right = tip.right;
        const float box_top = tip.top, box_bot = tip.bottom;

        ImU32 shadow_col = ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.10f * opacity));
        fg->AddRectFilled(ImVec2(box_left + 1.0f, box_top + 1.0f),
                          ImVec2(box_right + 1.0f, box_bot + 1.0f),
                          shadow_col,
                          corner_r);

        ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_bg.r,
                                                             colors.tooltip_bg.g,
                                                             colors.tooltip_bg.b,
                                                             colors.tooltip_bg.a * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top), ImVec2(box_right, box_bot), bg_col, corner_r);

        float acx = std::clamp(sx, box_left + corner_r, box_right - corner_r);
        if (!tip.flip)
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_bot),
                                  ImVec2(acx + arrow_w, box_bot),
                                  ImVec2(acx, tip.arrow_tip_y),
                                  bg_col);
        }
        else
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_top),
                                  ImVec2(acx + arrow_w, box_top),
                                  ImVec2(acx, tip.arrow_tip_y),
                                  bg_col);
        }

        ImU32 box_border =
            ImGui::ColorConvertFloat4ToU32(ImVec4(colors.tooltip_border.r,
                                                  colors.tooltip_border.g,
                                                  colors.tooltip_border.b,
                                                  colors.tooltip_border.a * opacity));
        fg->AddRect(ImVec2(box_left, box_top),
                    ImVec2(box_right, box_bot),
                    box_border,
                    corner_r,
                    0,
                    0.5f);

        ImU32 accent_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(m.color.r, m.color.g, m.color.b, 0.85f * opacity));
        fg->AddRectFilled(ImVec2(box_left, box_top + corner_r),
                          ImVec2(box_left + 2.0f, box_bot - corner_r),
                          accent_col);

        ImU32 text_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, opacity));
        ImU32 text_dim = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_secondary.r,
                                                               colors.text_secondary.g,
                                                               colors.text_secondary.b,
                                                               opacity));

        ImFont*     font = ImGui::GetFont();
        const float tx   = box_left + k.pad_x;
        float       ty   = box_top + k.pad_y;
        if (!tip.name.empty())
        {
            const std::string shown = spectra::visual_order(tip.name);
            fg->AddText(font, k.font_size, ImVec2(tx, ty), text_col, shown.c_str());
            ty += tip.name_h + k.line_gap;
        }
        fg->AddText(font, k.font_size, ImVec2(tx, ty), text_dim, tip.coord.c_str());
    }
}

int DataMarkerManager::hit_test_3d(float         screen_x,
                                   float         screen_y,
                                   const Axes3D& axes3d,
                                   float         radius_px) const
{
    return hit_tip(visible_tips_3d(markers_, axes3d), screen_x, screen_y, radius_px);
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
