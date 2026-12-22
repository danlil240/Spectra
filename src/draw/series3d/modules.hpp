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
