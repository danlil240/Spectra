#include "draw/axes_frame.hpp"

#include <spectra/axes.hpp>

#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"
#include "core/figure_layout.hpp"

namespace spectra
{

namespace
{

// Minor values between the major ticks of an axis whose axis-space limits are
// lo and hi.
std::vector<double> minor_values(ScaleType                  scale,
                                 const std::vector<double>& majors,
                                 double                     lo,
                                 double                     hi)
{
    return minor_tick_values(scale, majors, from_axis_space(scale, lo), from_axis_space(scale, hi));
}

// Rounding may put the line of a tick at a limit just outside the plot area.
constexpr double EDGE_SLACK_PX = 0.5;

struct FramePixels
{
    const DataMap2D& map;
    double           left   = map.vp_x;
    double           right  = map.vp_x + map.vp_w;
    double           top    = map.vp_y;
    double           bottom = map.vp_y + map.vp_h;

    // Calls fn with the pixel of every value inside the plot area.
    template <typename Fn>
    void each_x(const std::vector<double>& values, Fn&& fn) const
    {
        for (double v : values)
        {
            const double px = map.map_x(v);
            if (px >= left - EDGE_SLACK_PX && px <= right + EDGE_SLACK_PX)
                fn(px);
        }
    }
    template <typename Fn>
    void each_y(const std::vector<double>& values, Fn&& fn) const
    {
        for (double v : values)
        {
            const double py = map.map_y(v);
            if (py >= top - EDGE_SLACK_PX && py <= bottom + EDGE_SLACK_PX)
                fn(py);
        }
    }
};

}   // namespace

DataMap2D axes_data_map(const Axes& axes)
{
    const Rect&      vp = axes.viewport();
    const AxisLimits x  = axis_space_limits(axes.xscale(), axes.x_limits());
    const AxisLimits y  = axis_space_limits(axes.yscale(), axes.y_limits());
    return {vp.x, vp.y, vp.w, vp.h, x.min, x.max, y.min, y.max, axes.xscale(), axes.yscale()};
}

AxesTicks axes_ticks(const Axes& axes)
{
    if (!axes_shown(axes))
        return {};
    return {axes.compute_x_ticks(), axes.compute_y_ticks()};
}

GridLines grid_lines(const Axes& axes, const DataMap2D& map, const AxesTicks& ticks)
{
    GridLines out;
    if (!axes.grid_enabled() || !axes_shown(axes))
        return out;
    const FramePixels px{map};
    auto              add = [&px](std::vector<FrameLine>&    lines,
                     const std::vector<double>& xs,
                     const std::vector<double>& ys)
    {
        px.each_x(xs, [&](double x) { lines.push_back({x, px.top, x, px.bottom}); });
        px.each_y(ys, [&](double y) { lines.push_back({px.left, y, px.right, y}); });
    };
    const auto& xs = ticks.x.positions;
    const auto& ys = ticks.y.positions;
    add(out.major, xs, ys);
    if (axes.minor_grid_enabled())
        add(out.minor,
            minor_values(map.xscale, xs, map.x_min, map.x_max),
            minor_values(map.yscale, ys, map.y_min, map.y_max));
    return out;
}

AxesFrame axes_frame(const Axes& axes, const DataMap2D& map, const AxesTicks& ticks)
{
    AxesFrame out;
    if (!axes_shown(axes))
        return out;
    const bool twin = axes.is_twin();   // draws its y axis on the right, and nothing else
    out.right_edge  = twin && axes.twin_host()->despined();
    if (axes.border_enabled())
        out.border = axes.despined() ? BorderKind::LeftBottom : BorderKind::Box;

    const float length = axis_text_metrics(axes).tick_length;
    if (length <= 0.0f)
        return out;
    const FramePixels px{map};
    const double      out_dir = axes.tick_direction() == TickDirection::In ? -1.0 : 1.0;
    const double      y_edge  = twin ? px.right : px.left;
    const double      y_dir   = twin ? out_dir : -out_dir;
    auto marks = [&](const std::vector<double>& xs, const std::vector<double>& ys, float len)
    {
        px.each_x(xs,
                  [&](double x)
                  { out.ticks.push_back({x, px.bottom, x, px.bottom + len * out_dir}); });
        px.each_y(ys, [&](double y) { out.ticks.push_back({y_edge, y, y_edge + len * y_dir, y}); });
    };
    const std::vector<double> none;
    const auto&               xs = twin ? none : ticks.x.positions;
    const auto&               ys = ticks.y.positions;
    marks(xs, ys, length);
    if (axes.minor_ticks_enabled())
        marks(twin ? none : minor_values(map.xscale, xs, map.x_min, map.x_max),
              minor_values(map.yscale, ys, map.y_min, map.y_max),
              length * MINOR_TICK_LENGTH_RATIO);
    return out;
}

}   // namespace spectra
