#pragma once

// The built-in 3D series modules (one .cpp each) and what they share.

#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>

#include "draw/series/modules.hpp"
#include "draw/series3d_module.hpp"

namespace spectra
{

extern const Series3DModule LINE3D_MODULE;
extern const Series3DModule MESH_MODULE;
extern const Series3DModule SCATTER3D_MODULE;
extern const Series3DModule SHAPES3D_MODULE;
extern const Series3DModule SURFACE_MODULE;

namespace series_module
{

template <typename T>
vec3 centroid(const Series& s)
{
    return static_cast<const T&>(s).compute_centroid();
}

// One coordinate of the first n points, relative to `origin`; `own` holds the
// result unless the series' floats already are it.
inline std::span<const float> relative(std::span<const float> floats,
                                       const SampleChunk&     values,
                                       size_t                 n,
                                       double                 origin,
                                       std::vector<float>&    own)
{
    if (origin == 0.0)
        return floats.first(n);
    own.resize(n);
    for (size_t i = 0; i < n; ++i)
        own[i] = static_cast<float>(values[i] - origin);
    return own;
}

// The points of a line or scatter.
template <typename T>
void set_points(Series3DGeometry& g, const T& s, const vec3& origin)
{
    const size_t n = s.point_count();
    g.x            = relative(s.x_data(), s.x_samples(), n, origin.x, g.own[0]);
    g.y            = relative(s.y_data(), s.y_samples(), n, origin.y, g.own[1]);
    g.z            = relative(s.z_data(), s.z_samples(), n, origin.z, g.own[2]);
}

inline Series3DPrimitive& add(std::vector<Series3DPrimitive>& out,
                              Series3DPrimitive::Kind         kind,
                              const char*                     name,
                              size_t                          count,
                              const Color&                    color)
{
    Series3DPrimitive& p = out.emplace_back();
    p.kind               = kind;
    p.name               = name;
    p.count              = static_cast<uint32_t>(count);
    p.color              = color;
    return p;
}

template <typename T>
void light(Series3DPrimitive& p, const T& series)
{
    p.lit      = true;
    p.material = {series.ambient(), series.specular(), series.shininess()};
}

}   // namespace series_module

}   // namespace spectra
