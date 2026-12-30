#pragma once

// The built-in series modules (one .cpp each) and what they share.

#include <algorithm>
#include <memory>

#include "draw/series_module.hpp"
#include "draw/stat_fill_style.hpp"

namespace spectra
{

extern const SeriesModule BAND_MODULE;
extern const SeriesModule BAR_MODULE;
extern const SeriesModule BOX_PLOT_MODULE;
extern const SeriesModule CHUNKED_LINE_MODULE;
extern const SeriesModule CONTOUR_MODULE;
extern const SeriesModule HISTOGRAM_MODULE;
extern const SeriesModule IMAGE_MODULE;
extern const SeriesModule LINE_MODULE;
extern const SeriesModule SCATTER_MODULE;
extern const SeriesModule SHAPE_MODULE;
extern const SeriesModule STEM_MODULE;
extern const SeriesModule VIOLIN_MODULE;

namespace series_module
{

// SeriesModule functions for a series class T.

template <typename T>
bool matches(const Series& s)
{
    return dynamic_cast<const T*>(&s) != nullptr;
}

template <typename T>
const T& as(const SeriesView& view)
{
    return static_cast<const T&>(view.series);
}

template <typename T>
void rebuild(Series& s)
{
    static_cast<T&>(s).rebuild_geometry();
}

template <typename T>
std::unique_ptr<Series> rebuilt_copy(const Series& s, const PixelScale&)
{
    if (!s.is_dirty())
        return nullptr;
    auto copy = std::make_unique<T>(static_cast<const T&>(s));
    copy->rebuild_geometry();
    return copy;
}

// Points and fill vertices, for the classes that have both.
template <typename T>
SeriesGeometry outline_and_fill(const Series& s)
{
    const auto&    t = static_cast<const T&>(s);
    SeriesGeometry g;
    g.x    = t.x_data();
    g.y    = t.y_data();
    g.fill = t.fill_verts();
    return g;
}

inline Color faded(Color c, float alpha)
{
    c.a *= alpha;
    return c;
}

// Flat fill at the style's alpha, then the first `outline_points` points as a
// thin edge in the style's edge colour (by default a shade of the fill that
// contrasts with the canvas).  Parts `part_px` wide (0: not known) lose the default
// edge when it would cover them.
inline void stat_fill(SeriesDraws&         out,
                      const char*          name,
                      const SeriesView&    view,
                      const StatFillStyle& style,
                      size_t               fill_vertices,
                      size_t               outline_points,
                      double               part_px = 0.0)
{
    float edge_shown = 1.0f;
    if (part_px > 0.0 && style.fill_alpha > 0.0f && !style.edge_color && style.edge_width > 0.0f)
        edge_shown =
            static_cast<float>(std::clamp(part_px / (2.0 * style.edge_width) - 1.0, 0.0, 1.0));
    if (style.fill_alpha > 0.0f)
        out.fill(name, 0, fill_vertices, faded(view.color, style.fill_alpha));
    if (style.edge_width > 0.0f && edge_shown > 0.0f && outline_points > 1)
    {
        const Color& c = view.color;
        Color        edge =
            stat_edge_color(style, Color{c.r, c.g, c.b}, stat_relative_luminance(view.background));
        edge.a = c.a * edge.a * edge_shown;
        out.polyline(name, 0, outline_points, edge, style.edge_width);
    }
}

inline constexpr float HALO_EXTRA_PX = 6.0f;

// Highlight under a line: a wider line, and dots on the samples while they are
// few enough to be told apart (always when there is no line to widen).
inline void line_halo(SeriesDraws&            out,
                      const Color&            color,
                      size_t                  points,
                      float                   width,
                      bool                    has_line,
                      DrawStyle               steps    = DrawStyle::Default,
                      const data::SampleView& sorted_x = {})
{
    constexpr uint32_t MAX_DOTS = 300;
    if (points < 2)
        return;
    const float halo = width + HALO_EXTRA_PX;
    if (has_line)
    {
        auto& p    = out.polyline("halo", 0, points, color, halo);
        p.samples  = true;
        p.steps    = steps;
        p.sorted_x = sorted_x;
    }
    if (steps == DrawStyle::Default)
    {
        auto& p    = out.markers("halo", 0, points, color, halo + 3.0f, MarkerStyle::FilledCircle);
        p.samples  = true;
        p.sorted_x = sorted_x;
        p.max_in_view = has_line ? MAX_DOTS : 0;
    }
}

}   // namespace series_module

}   // namespace spectra
