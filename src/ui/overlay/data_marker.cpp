#ifdef SPECTRA_USE_IMGUI

    #include "data_marker.hpp"

    #include <algorithm>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes3d.hpp>

    #include "axes3d_pick.hpp"
    #include "axis_readout.hpp"
    #include "measure_math.hpp"
    #include "readout_format.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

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

// dy/dx, unless the axes say a slope means nothing there (a spectrum).
bool marker_shows_slope(const DataMarker& m)
{
    const Axes* ax = m.axes.get();
    return m.dy_dx_valid && (!ax || ax->readout().slope);
}
}   // namespace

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

void DataMarkerManager::add_3d(float         data_x,
                               float         data_y,
                               float         data_z,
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
    m.color        = series ? series->color() : colors::white;
    m.series_label = series ? series->label() : std::string();
    m.axes3d       = axes3d;
    m.is_3d        = true;
    markers_.push_back(m);
}

bool DataMarkerManager::toggle_or_add_3d(float         data_x,
                                         float         data_y,
                                         float         data_z,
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

void DataMarkerManager::remove_for_series(const Series* series)
{
    markers_.erase(std::remove_if(markers_.begin(),
                                  markers_.end(),
                                  [series](const DataMarker& m) { return m.series.is(series); }),
                   markers_.end());
}

void DataMarkerManager::remove_for_axes(const Axes* axes)
{
    if (!axes)
        return;
    markers_.erase(std::remove_if(markers_.begin(),
                                  markers_.end(),
                                  [axes](const DataMarker& m) { return m.axes.is(axes); }),
                   markers_.end());
}

void DataMarkerManager::retarget_series_axes(const Series* series, const Axes* from, const Axes* to)
{
    for (auto& m : markers_)
        if (m.series.is(series) && m.axes.is(from))
            m.axes = to;
}

void DataMarkerManager::remove_for_axes3d(const Axes3D* axes3d)
{
    if (!axes3d)
        return;
    markers_.erase(std::remove_if(markers_.begin(),
                                  markers_.end(),
                                  [axes3d](const DataMarker& m) { return m.axes3d.is(axes3d); }),
                   markers_.end());
}

void DataMarkerManager::prune()
{
    std::erase_if(markers_, [](const DataMarker& m) { return !marker_targets_alive(m); });
}

void DataMarkerManager::refresh_from_series()
{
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
                m.dy_dx_valid =
                    measure::point_derivative(*s,
                                              m.point_index,
                                              m.dy_dx,
                                              measure::slope_half_window(m.axes.get(), x));
                if (!m.dy_dx_valid)
                    m.dy_dx = 0.0f;
            }
        }
        else if (const auto* ls3 = dynamic_cast<const LineSeries3D*>(s))
        {
            if (m.point_index < ls3->point_count())
            {
                m.data_x = ls3->x_data()[m.point_index];
                m.data_y = ls3->y_data()[m.point_index];
                m.data_z = ls3->z_data()[m.point_index];
            }
        }
        else if (const auto* ss3 = dynamic_cast<const ScatterSeries3D*>(s))
        {
            if (m.point_index < ss3->point_count())
            {
                m.data_x = ss3->x_data()[m.point_index];
                m.data_y = ss3->y_data()[m.point_index];
                m.data_z = ss3->z_data()[m.point_index];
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
    m.data_x      = x;
    m.data_y      = y;
    m.point_index = point_index;
    m.dy_dx_valid = measure::point_derivative(*s,
                                              point_index,
                                              m.dy_dx,
                                              measure::slope_half_window(m.axes.get(), x));
    if (!m.dy_dx_valid)
        m.dy_dx = 0.0f;
    return true;
}

void DataMarkerManager::draw(const AxisMapping& map,
                             float              opacity,
                             const Axes*        filter_axes,
                             ImDrawList*        dl)
{
    const Rect& viewport = map.viewport();
    if (markers_.empty())
        return;

    const auto& colors   = theme_mgr_->colors();
    ImDrawList* fg       = dl ? dl : ImGui::GetForegroundDrawList();
    ImFont*     font     = ImGui::GetFont();
    const float fs       = font->LegacySize;
    const float fs_sm    = fs;     // body size: tips are read, not glanced at
    const float pad_x    = 8.0f;   // horizontal padding inside box
    const float pad_y    = 5.0f;   // vertical padding inside box
    const float arrow_h  = 7.0f;   // height of the arrow triangle
    const float arrow_w  = 7.0f;   // half-width of the arrow base
    const float corner_r = 8.0f;   // r8: consistent with tooltips
    const float dot_r    = 4.5f;   // marker dot radius
    const float ring_r   = 6.0f;   // outer ring radius
    const float gap      = 4.0f;   // gap between dot and arrow tip

    std::vector<Rect> placed;   // label boxes drawn so far (collision avoidance)
    placed.reserve(markers_.size());

    for (const auto& m : markers_)
    {
        if (m.is_3d)
            continue;

        // A tip whose series or axes is gone is never drawn.
        if (!marker_targets_alive(m))
            continue;

        // Filter by axes when requested (multi-subplot support)
        if (filter_axes && !m.axes.is(filter_axes))
            continue;

        // Points a log axis cannot draw (x or y <= 0) have no screen position.
        if (!map.x_drawable(m.data_x) || !map.y_drawable(m.data_y))
            continue;
        const auto sx = static_cast<float>(map.to_screen_x(m.data_x));
        const auto sy = static_cast<float>(map.to_screen_y(m.data_y));

        // Skip if outside viewport
        if (sx < viewport.x || sx > viewport.x + viewport.w || sy < viewport.y
            || sy > viewport.y + viewport.h)
            continue;

        // ── Marker dot ──────────────────────────────────────────────────
        ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), ring_r, ring_col);

        ImU32 fill_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(m.color.r, m.color.g, m.color.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r, fill_col);

        ImU32 border_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_default.r,
                                                                 colors.border_default.g,
                                                                 colors.border_default.b,
                                                                 opacity * 0.4f));
        fg->AddCircle(ImVec2(sx, sy), ring_r, border_col, 0, 1.0f);
        if (m.selected)
        {
            // Selected (arrow keys step it, two selected show a delta).
            fg->AddCircle(ImVec2(sx, sy),
                          ring_r + 3.0f,
                          ui::to_imu32(colors.accent, opacity),
                          0,
                          2.0f);
        }

        // ── Build label text ────────────────────────────────────────────
        // Large values (epoch timestamps, big offsets) use fixed notation.
        const std::string coord_buf = marker_coord_text(m);

        std::string deriv_buf;
        bool        has_deriv = marker_shows_slope(m);
        if (has_deriv)
            deriv_buf = std::format("dy/dx: {:.4g}", m.dy_dx);

        bool has_name = !m.series_label.empty();

        // Measure text sizes
        ImVec2 name_sz = has_name ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, m.series_label.c_str())
                                  : ImVec2(0, 0);
        ImVec2 coord_sz = font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, coord_buf.c_str());
        ImVec2 deriv_sz =
            has_deriv ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, deriv_buf.c_str()) : ImVec2(0, 0);

        float text_w = std::max({name_sz.x, coord_sz.x, deriv_sz.x});
        float text_h = coord_sz.y + (has_name ? (name_sz.y + 3.0f) : 0.0f)
                       + (has_deriv ? (deriv_sz.y + 3.0f) : 0.0f);

        float box_w = text_w + pad_x * 2.0f;
        float box_h = text_h + pad_y * 2.0f;

        // ── Position the box above the point; below when it would leave the
        // plot at the top or cover a tip label already drawn this frame.
        const float box_cx    = sx;   // centered horizontally on point
        const float above_top = sy - ring_r - gap - arrow_h - box_h;
        const float below_top = sy + ring_r + gap + arrow_h;
        const auto  overlaps  = [&](float top)
        {
            const float l = box_cx - box_w * 0.5f;
            const float r = box_cx + box_w * 0.5f;
            for (const Rect& p : placed)
            {
                if (l < p.x + p.w && r > p.x && top < p.y + p.h && top + box_h > p.y)
                    return true;
            }
            return false;
        };
        const bool above_fits = above_top >= viewport.y;
        const bool below_fits = below_top + box_h <= viewport.y + viewport.h;
        bool       flip       = !above_fits;
        if (above_fits && below_fits && overlaps(above_top) && !overlaps(below_top))
            flip = true;
        else if (!above_fits && below_fits && overlaps(below_top) && !overlaps(above_top)
                 && above_top >= viewport.y - box_h * 0.5f)
            flip = false;
        float box_top     = NAN;
        float box_bot     = NAN;
        float arrow_tip_y = NAN;

        if (!flip)
        {
            // Box above point
            arrow_tip_y = sy - ring_r - gap;
            box_bot     = arrow_tip_y - arrow_h;
            box_top     = box_bot - box_h;
        }
        else
        {
            // Box below point
            arrow_tip_y = sy + ring_r + gap;
            box_top     = arrow_tip_y + arrow_h;
            box_bot     = box_top + box_h;
        }

        float box_left  = box_cx - box_w * 0.5f;
        float box_right = box_cx + box_w * 0.5f;

        // Clamp horizontally within viewport
        if (box_left < viewport.x + 2.0f)
        {
            float shift = (viewport.x + 2.0f) - box_left;
            box_left += shift;
            box_right += shift;
        }
        if (box_right > viewport.x + viewport.w - 2.0f)
        {
            float shift = box_right - (viewport.x + viewport.w - 2.0f);
            box_left -= shift;
            box_right -= shift;
        }

        placed.push_back(Rect{box_left, box_top, box_right - box_left, box_bot - box_top});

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
        if (!flip)
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_bot),
                                  ImVec2(acx + arrow_w, box_bot),
                                  ImVec2(acx, arrow_tip_y),
                                  bg_col);
        }
        else
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_top),
                                  ImVec2(acx + arrow_w, box_top),
                                  ImVec2(acx, arrow_tip_y),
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

        float tx = box_left + pad_x;
        float ty = box_top + pad_y;

        if (has_name)
        {
            fg->AddText(font, fs_sm, ImVec2(tx, ty), text_col, m.series_label.c_str());
            ty += name_sz.y + 3.0f;
        }
        fg->AddText(font, fs_sm, ImVec2(tx, ty), text_dim, coord_buf.c_str());
        if (has_deriv)
        {
            ty += coord_sz.y + 3.0f;
            fg->AddText(font, fs_sm, ImVec2(tx, ty), text_dim, deriv_buf.c_str());
        }
    }
}

int DataMarkerManager::hit_test(float              screen_x,
                                float              screen_y,
                                const AxisMapping& map,
                                float              radius_px,
                                const Axes*        filter_axes) const
{
    const Rect& viewport = map.viewport();
    // Constants matching draw() for label box geometry
    ImFont*     font    = ImGui::GetFont();
    const float fs      = font->LegacySize;
    const float fs_sm   = fs;
    const float pad_x   = 8.0f;
    const float pad_y   = 5.0f;
    const float arrow_h = 7.0f;
    const float ring_r  = 6.0f;
    const float gap     = 4.0f;

    for (size_t i = 0; i < markers_.size(); ++i)
    {
        const auto& m = markers_[i];

        if (m.is_3d)
            continue;

        // A tip whose series or axes is gone is never hit-tested.
        if (!marker_targets_alive(m))
            continue;

        // Filter by axes when requested
        if (filter_axes && !m.axes.is(filter_axes))
            continue;

        // Points a log axis cannot draw (x or y <= 0) have no screen position.
        if (!map.x_drawable(m.data_x) || !map.y_drawable(m.data_y))
            continue;
        const auto sx = static_cast<float>(map.to_screen_x(m.data_x));
        const auto sy = static_cast<float>(map.to_screen_y(m.data_y));

        // 1) Check the dot itself
        float dx = screen_x - sx;
        float dy = screen_y - sy;
        if (dx * dx + dy * dy <= radius_px * radius_px)
        {
            return static_cast<int>(i);
        }

        // 2) Check the label box (replicate geometry from draw)
        const std::string coord_buf = marker_coord_text(m);

        std::string deriv_buf;
        bool        has_deriv = marker_shows_slope(m);
        if (has_deriv)
            deriv_buf = std::format("dy/dx: {:.4g}", m.dy_dx);

        bool   has_name = !m.series_label.empty();
        ImVec2 name_sz = has_name ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, m.series_label.c_str())
                                  : ImVec2(0, 0);
        ImVec2 coord_sz = font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, coord_buf.c_str());
        ImVec2 deriv_sz =
            has_deriv ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, deriv_buf.c_str()) : ImVec2(0, 0);

        float text_w = std::max({name_sz.x, coord_sz.x, deriv_sz.x});
        float text_h = coord_sz.y + (has_name ? (name_sz.y + 3.0f) : 0.0f)
                       + (has_deriv ? (deriv_sz.y + 3.0f) : 0.0f);
        float box_w = text_w + pad_x * 2.0f;
        float box_h = text_h + pad_y * 2.0f;

        bool  flip    = (sy - ring_r - gap - arrow_h - box_h) < viewport.y;
        float box_top = NAN;
        float box_bot = NAN;
        if (!flip)
        {
            float arrow_tip_y = sy - ring_r - gap;
            box_bot           = arrow_tip_y - arrow_h;
            box_top           = box_bot - box_h;
        }
        else
        {
            float arrow_tip_y = sy + ring_r + gap;
            box_top           = arrow_tip_y + arrow_h;
            box_bot           = box_top + box_h;
        }

        float box_left  = sx - box_w * 0.5f;
        float box_right = sx + box_w * 0.5f;

        // Apply same horizontal clamping as draw()
        if (box_left < viewport.x + 2.0f)
        {
            float shift = (viewport.x + 2.0f) - box_left;
            box_left += shift;
            box_right += shift;
        }
        if (box_right > viewport.x + viewport.w - 2.0f)
        {
            float shift = box_right - (viewport.x + viewport.w - 2.0f);
            box_left -= shift;
            box_right -= shift;
        }

        // Expand hit area slightly for easier clicking
        constexpr float hit_margin = 2.0f;
        if (screen_x >= box_left - hit_margin && screen_x <= box_right + hit_margin
            && screen_y >= std::min(box_top, box_bot) - hit_margin
            && screen_y <= std::max(box_top, box_bot) + hit_margin)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void DataMarkerManager::draw_3d(const Axes3D& axes3d, float opacity, ImDrawList* dl)
{
    if (markers_.empty())
        return;

    const auto& colors   = theme_mgr_->colors();
    ImDrawList* fg       = dl ? dl : ImGui::GetForegroundDrawList();
    ImFont*     font     = ImGui::GetFont();
    const float fs_sm    = font->LegacySize * 0.72f;
    const float pad_x    = 6.0f;
    const float pad_y    = 3.0f;
    const float arrow_h  = 5.0f;
    const float arrow_w  = 5.0f;
    const float corner_r = 6.0f;
    const float dot_r    = 3.5f;
    const float ring_r   = 5.0f;
    const float gap      = 3.0f;

    const Rect& viewport = axes3d.viewport();

    for (const auto& m : markers_)
    {
        if (!m.is_3d || !m.axes3d.is(&axes3d))
            continue;
        if (!marker_targets_alive(m))
            continue;

        const Projected3DPoint proj =
            project_axes3d_data_point(axes3d, {m.data_x, m.data_y, m.data_z});
        if (!proj.visible)
            continue;

        const float sx = proj.screen_x;
        const float sy = proj.screen_y;
        if (sx < viewport.x || sx > viewport.x + viewport.w || sy < viewport.y
            || sy > viewport.y + viewport.h)
            continue;

        ImU32 ring_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), ring_r, ring_col);
        ImU32 fill_col =
            ImGui::ColorConvertFloat4ToU32(ImVec4(m.color.r, m.color.g, m.color.b, opacity));
        fg->AddCircleFilled(ImVec2(sx, sy), dot_r, fill_col);

        const std::string coord_buf =
            std::format("{:.6g}, {:.6g}, {:.6g}", m.data_x, m.data_y, m.data_z);
        bool has_name = !m.series_label.empty();

        ImVec2 name_sz = has_name ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, m.series_label.c_str())
                                  : ImVec2(0, 0);
        ImVec2 coord_sz = font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, coord_buf.c_str());

        float text_w = std::max(name_sz.x, coord_sz.x);
        float text_h = coord_sz.y + (has_name ? (name_sz.y + 2.0f) : 0.0f);
        float box_w  = text_w + pad_x * 2.0f;
        float box_h  = text_h + pad_y * 2.0f;

        bool  flip        = (sy - ring_r - gap - arrow_h - box_h) < viewport.y;
        float box_top     = NAN;
        float box_bot     = NAN;
        float arrow_tip_y = NAN;
        if (!flip)
        {
            arrow_tip_y = sy - ring_r - gap;
            box_bot     = arrow_tip_y - arrow_h;
            box_top     = box_bot - box_h;
        }
        else
        {
            arrow_tip_y = sy + ring_r + gap;
            box_top     = arrow_tip_y + arrow_h;
            box_bot     = box_top + box_h;
        }

        float box_left  = sx - box_w * 0.5f;
        float box_right = sx + box_w * 0.5f;
        if (box_left < viewport.x + 2.0f)
        {
            float shift = (viewport.x + 2.0f) - box_left;
            box_left += shift;
            box_right += shift;
        }
        if (box_right > viewport.x + viewport.w - 2.0f)
        {
            float shift = box_right - (viewport.x + viewport.w - 2.0f);
            box_left -= shift;
            box_right -= shift;
        }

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
        if (!flip)
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_bot),
                                  ImVec2(acx + arrow_w, box_bot),
                                  ImVec2(acx, arrow_tip_y),
                                  bg_col);
        }
        else
        {
            fg->AddTriangleFilled(ImVec2(acx - arrow_w, box_top),
                                  ImVec2(acx + arrow_w, box_top),
                                  ImVec2(acx, arrow_tip_y),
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

        float tx = box_left + pad_x;
        float ty = box_top + pad_y;
        if (has_name)
        {
            fg->AddText(font, fs_sm, ImVec2(tx, ty), text_col, m.series_label.c_str());
            ty += name_sz.y + 2.0f;
        }
        fg->AddText(font, fs_sm, ImVec2(tx, ty), text_dim, coord_buf.c_str());
    }
}

int DataMarkerManager::hit_test_3d(float         screen_x,
                                   float         screen_y,
                                   const Axes3D& axes3d,
                                   float         radius_px) const
{
    ImFont*     font     = ImGui::GetFont();
    const float fs_sm    = font->LegacySize * 0.72f;
    const float pad_x    = 6.0f;
    const float pad_y    = 3.0f;
    const float arrow_h  = 5.0f;
    const float ring_r   = 5.0f;
    const float gap      = 3.0f;
    const Rect& viewport = axes3d.viewport();

    for (size_t i = 0; i < markers_.size(); ++i)
    {
        const auto& m = markers_[i];
        if (!m.is_3d || !m.axes3d.is(&axes3d))
            continue;
        if (!marker_targets_alive(m))
            continue;

        const Projected3DPoint proj =
            project_axes3d_data_point(axes3d, {m.data_x, m.data_y, m.data_z});
        if (!proj.visible)
            continue;

        const float sx = proj.screen_x;
        const float sy = proj.screen_y;

        float dx = screen_x - sx;
        float dy = screen_y - sy;
        if (dx * dx + dy * dy <= radius_px * radius_px)
            return static_cast<int>(i);

        const std::string coord_buf =
            std::format("{:.6g}, {:.6g}, {:.6g}", m.data_x, m.data_y, m.data_z);
        bool   has_name = !m.series_label.empty();
        ImVec2 name_sz = has_name ? font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, m.series_label.c_str())
                                  : ImVec2(0, 0);
        ImVec2 coord_sz = font->CalcTextSizeA(fs_sm, 300.0f, 0.0f, coord_buf.c_str());
        float  text_w   = std::max(name_sz.x, coord_sz.x);
        float  text_h   = coord_sz.y + (has_name ? (name_sz.y + 2.0f) : 0.0f);
        float  box_w    = text_w + pad_x * 2.0f;
        float  box_h    = text_h + pad_y * 2.0f;

        bool  flip    = (sy - ring_r - gap - arrow_h - box_h) < viewport.y;
        float box_top = NAN;
        float box_bot = NAN;
        if (!flip)
        {
            float arrow_tip_y = sy - ring_r - gap;
            box_bot           = arrow_tip_y - arrow_h;
            box_top           = box_bot - box_h;
        }
        else
        {
            float arrow_tip_y = sy + ring_r + gap;
            box_top           = arrow_tip_y + arrow_h;
            box_bot           = box_top + box_h;
        }

        float box_left  = sx - box_w * 0.5f;
        float box_right = sx + box_w * 0.5f;

        constexpr float hit_margin = 2.0f;
        if (screen_x >= box_left - hit_margin && screen_x <= box_right + hit_margin
            && screen_y >= std::min(box_top, box_bot) - hit_margin
            && screen_y <= std::max(box_top, box_bot) + hit_margin)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
