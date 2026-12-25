#include "draw/axes3d_frame.hpp"

#include <algorithm>

#include "core/axis_text_style.hpp"

namespace spectra
{

namespace
{

vec3 to_vec3(const double p[3])
{
    return {p[0], p[1], p[2]};
}

}   // namespace

Axes3DTicks axes3d_ticks(const Axes3D& axes)
{
    if (!axes.axes_visible())
        return {};
    return {axes.compute_x_ticks(), axes.compute_y_ticks(), axes.compute_z_ticks()};
}

std::vector<Line3D> grid_lines(const Axes3D& axes, const Axes3DView& view, const Axes3DTicks& ticks)
{
    std::vector<Line3D> out;
    if (!axes.grid_enabled())
        return out;
    // The lines at the ticks of axis `a`, across axis `b`, on the back face
    // perpendicular to `normal`.
    auto add = [&](int a, int b, int normal)
    {
        double p[3];
        p[normal] = axes3d_box::back_plane(view.faces, normal, view.lo, view.hi);
        for (const double tick : ticks[static_cast<size_t>(a)].positions)
        {
            p[a]            = tick;
            p[b]            = view.lo[b];
            const vec3 from = to_vec3(p);
            p[b]            = view.hi[b];
            out.push_back({from, to_vec3(p)});
        }
    };
    using Plane       = Axes3D::GridPlane;
    const auto planes = axes.grid_planes();
    if ((planes & Plane::XY) != Plane::None)
    {
        add(0, 1, 2);
        add(1, 0, 2);
    }
    if ((planes & Plane::XZ) != Plane::None)
    {
        add(0, 2, 1);
        add(2, 0, 1);
    }
    if ((planes & Plane::YZ) != Plane::None)
    {
        add(1, 2, 0);
        add(2, 1, 0);
    }
    return out;
}

std::vector<Line3D> box_lines(const Axes3D& axes, const Axes3DView& view)
{
    std::vector<Line3D> out;
    if (!axes.axes_visible())
        return out;
    const uint16_t edges = axes3d_box::edge_mask(axes.box_style(), view.faces);
    for (int e = 0; e < axes3d_box::EDGE_COUNT; ++e)
    {
        if (!(edges & (1u << e)))
            continue;
        Line3D& l = out.emplace_back();
        axes3d_box::edge_endpoints(e, view.lo, view.hi, l.from, l.to);
    }
    return out;
}

std::vector<Line3D> tick_marks(const Axes3DView& view, const Axes3DTicks& ticks)
{
    constexpr double LENGTH = 0.02;   // of the range of the axis the mark points along

    std::vector<Line3D> out;
    for (int a = 0; a < 3; ++a)
    {
        const axes3d_box::TickEdge edge = axes3d_box::tick_edge(view.faces, a);
        const int                  dir  = edge.out_axis;
        const double               len =
            (view.hi[dir] - view.lo[dir]) * LENGTH * (edge.out_positive ? 1.0 : -1.0);
        double p[3];
        for (int i = 0; i < 3; ++i)
            p[i] = edge.corner_hi[static_cast<size_t>(i)] ? view.hi[i] : view.lo[i];
        const double base = p[dir];
        for (const double tick : ticks[static_cast<size_t>(a)].positions)
        {
            p[a]            = tick;
            p[dir]          = base;
            const vec3 from = to_vec3(p);
            p[dir]          = base + len;
            out.push_back({from, to_vec3(p)});
        }
    }
    return out;
}

std::vector<AxisArrow> axis_arrows(const Axes3D& axes, const Axes3DView& view, const Rect& cell)
{
    if (!axes.axes_visible())
        return {};
    constexpr double LENGTH    = 0.18;   // of the range of the axis
    constexpr double SHORTEST  = 0.2;    // of LENGTH
    constexpr Color  COLORS[3] = {
        {0.902f, 0.275f, 0.275f, 0.88f},   // red
        {0.275f, 0.784f, 0.275f, 0.88f},   // green
        {0.314f, 0.510f, 1.000f, 0.88f},   // blue
    };
    const float room = std::min(axis_text_metrics(axes).px(20.0f), 0.1f * std::min(cell.w, cell.h));
    Rect        space{cell.x + room, cell.y + room, cell.w - 2.0f * room, cell.h - 2.0f * room};
    if (!axes.get_title().empty() && space.y < view.viewport.y)   // it is above the plot area
    {
        space.h -= view.viewport.y - space.y;
        space.y = view.viewport.y;
    }
    const auto inside = [&](const vec3& p, const Rect& r)
    {
        const auto s = view.project(p);
        return s && s->x >= r.x && s->x <= r.x + r.w && s->y >= r.y && s->y <= r.y + r.h;
    };
    std::vector<AxisArrow> out;
    for (int a = 0; a < 3; ++a)
    {
        double p[3] = {view.lo[0], view.lo[1], view.lo[2]};
        if (a == view.faces.up_axis)   // on the edge with its ticks, which is always drawn
        {
            for (int i = 0; i < 3; ++i)
                if (view.faces.up_corner_hi[static_cast<size_t>(i)])
                    p[i] = view.hi[i];
        }
        p[a]            = view.hi[a];
        const vec3 from = to_vec3(p);
        const auto tip  = [&](double length)
        {
            p[a] = view.hi[a] + (view.hi[a] - view.lo[a]) * LENGTH * length;
            return to_vec3(p);
        };
        double length = 1.0;
        if (inside(from, cell) && !inside(tip(1.0), space))
        {
            double fits = 0.0;
            for (int i = 0; i < 12; ++i)
            {
                const double middle                          = (fits + length) * 0.5;
                (inside(tip(middle), space) ? fits : length) = middle;
            }
            length = std::max(fits, SHORTEST);
        }
        out.push_back({{from, tip(length)}, COLORS[a]});
    }
    return out;
}

}   // namespace spectra
