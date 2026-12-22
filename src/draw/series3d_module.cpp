#include "draw/series3d_module.hpp"

#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

// Named here for the reason given in series_module.cpp.
constexpr const Series3DModule* MODULES[] = {
    &LINE3D_MODULE,
    &SCATTER3D_MODULE,
    &SURFACE_MODULE,
    &MESH_MODULE,
    &SHAPES3D_MODULE,
};

}   // namespace

const Series3DModule* find_series3d_module(const Series& series)
{
    for (const Series3DModule* m : MODULES)
        if (m->matches(series))
            return m;
    return nullptr;
}

}   // namespace spectra
