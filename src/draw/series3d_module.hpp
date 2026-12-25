#pragma once

// 3D series modules: what each 3D series type draws, in one file per type
// (draw/series3d/), for the renderer and the SVG / PDF export.
//
// The renderer draws the primitives from the series' uploaded buffers and
// leaves hidden parts to the depth buffer.  The export has none: it lights,
// clips and sorts them on the CPU.  2D types: draw/series_module.hpp.

#include <cstdint>
#include <memory>
#include <span>
#include <spectra/color.hpp>
#include <spectra/colormap.hpp>
#include <spectra/math3d.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "draw/series_module.hpp"

namespace spectra
{

// How strongly points and lines with depth_shade() fade with their distance.
inline constexpr float DEPTH_SHADE_STRENGTH = 0.55f;

// Lighting of faces, as set on the series; 0 is the default of mesh3d.frag and
// surface3d.frag.
struct Material3D
{
    float ambient   = 0.0f;
    float specular  = 0.0f;
    float shininess = 0.0f;
};

struct Series3DPrimitive
{
    enum class Kind : uint8_t
    {
        Polyline,     // through points [first, first + count), broken at NaN
        Markers,      // at points [first, first + count)
        Triangles,    // of `triangles` [first, first + count)
        Edges,        // one pixel lines between the vertex pairs of `edges` [first, first + count)
        FloorLines,   // all of the module's floor_lines, on the floor of the box
    };

    Kind     kind  = Kind::Triangles;
    uint32_t first = 0;
    uint32_t count = 0;

    Color     color;                // as drawn, alpha included
    float     size        = 1.0f;   // pixels: line width or marker size
    LineStyle line        = LineStyle::Solid;
    float     depth_shade = 0.0f;   // fade into the background with the distance, 0..1

    // Lines and markers are flat.  So that what they lie on does not cut them, they
    // are drawn nearer: by their width, and by this many pixels more.
    float lift = 0.0f;

    // Markers.  Points with a value or size of their own use those.
    MarkerStyle marker = MarkerStyle::FilledCircle;
    bool        flat   = false;   // all in `color`, whatever their values
    float       grow   = 0.0f;    // pixels added to every marker

    // Vertices take their colour from the map by their data z, unless it is
    // none (the series color).  Null: a series without a colormap.  Markers
    // only say that they have one; the colours are in `point_color`.
    const Colormap* colormap    = nullptr;
    double          value_min   = 0.0;
    double          value_max   = 1.0;
    bool            value_alpha = false;   // so does their alpha
    float           alpha_min   = 1.0f;
    float           alpha_max   = 1.0f;

    bool       lit = false;
    Material3D material;
    bool       over_faces = false;   // edges on faces of the same series: drawn over them

    // What this part is, e.g. "surface-edges": the class of its SVG elements.
    const char* name = "";

    // Blends with what is behind it, so it is drawn after everything opaque.
    [[nodiscard]] bool translucent() const
    {
        const bool by_value =
            kind != Kind::Markers && (value_alpha || (colormap && colormap->has_transparency()));
        return color.a < 0.99f || by_value;
    }

    // Place of data value `z` in the colormap, 0..1 (as surface3d.frag).
    [[nodiscard]] float value_position(double z) const
    {
        const double range = value_max - value_min;
        if (!(range > 1e-30 || range < -1e-30))
            return 0.5f;
        const double t = (z - value_min) / range;
        return t > 0.0 ? (t < 1.0 ? static_cast<float>(t) : 1.0f) : 0.0f;
    }

    // Colour at data value `z`, alpha included.
    [[nodiscard]] Color color_at(double z) const
    {
        const float t = value_position(z);
        Color       c = color;
        if (colormap && !colormap->is_none())
        {
            c = colormap->sample(t);
            c.a *= color.a;
        }
        if (value_alpha)
            c.a *= alpha_min + (alpha_max - alpha_min) * t;
        return c;
    }
};

// The arrays the primitives index, with positions relative to the origin that was
// asked for.  Spans borrow from the series or from `own`.
struct Series3DGeometry
{
    Series3DGeometry()                                   = default;
    Series3DGeometry(Series3DGeometry&&)                 = default;
    Series3DGeometry& operator=(Series3DGeometry&&)      = default;
    Series3DGeometry(const Series3DGeometry&)            = delete;
    Series3DGeometry& operator=(const Series3DGeometry&) = delete;

    // Points.
    std::span<const float> x, y, z;
    std::vector<Color>     point_color;   // per point, alpha relative to the
                                          // series'; alpha < 0: the series colour
    std::vector<float> point_size;        // per point, or empty

    // Vertices {x, y, z, nx, ny, nz}; a zero normal means the face's.
    std::span<const float>    vertices;
    std::span<const uint32_t> triangles;
    std::span<const uint32_t> edges;

    std::vector<float> own[3];
};

struct Series3DModule
{
    const char* name;

    bool (*matches)(const Series&);
    vec3 (*centroid)(const Series&);
    Series3DGeometry (*geometry)(const Series&, const vec3& origin);
    // Lists what the series draws, in drawing order.
    void (*build)(const SeriesView&, std::vector<Series3DPrimitive>&);

    // Optional (null: not needed by the type).

    // Lines on the floor of the box: vertex pairs laid out like
    // Series3DGeometry::vertices, with the data value for a z.  Costly.
    std::vector<float> (*floor_lines)(const Series&, const vec3& origin) = nullptr;
    // Makes what geometry() lends from the series' data.
    void (*prepare)(Series&) = nullptr;
    // A prepared copy when the series itself is not (an export can run before
    // the first render), else null.
    std::unique_ptr<Series> (*prepared_copy)(const Series&) = nullptr;
    // Accent highlight drawn over the selected series; view.color is the accent.
    void (*halo)(const SeriesView&, std::vector<Series3DPrimitive>&) = nullptr;
};

// The module that draws `series`, or null.
const Series3DModule* find_series3d_module(const Series& series);

}   // namespace spectra
