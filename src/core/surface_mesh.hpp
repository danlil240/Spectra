#pragma once

// surface_mesh.hpp — the arrays a surface is drawn from, made from its grid.
//
// They take six to twelve times the memory of the grid, so nobody keeps them: the
// renderer makes them for an upload.

#include <cstdint>
#include <spectra/series3d.hpp>
#include <vector>

namespace spectra
{

// Has the grid at least one cell, and a z for each of its points?
bool has_surface(const SurfaceSeries& surface);

// {x, y, z, nx, ny, nz} for each point of the grid, row by row, relative to
// @p origin.  Without @p slopes all normals are +z.
std::vector<float> surface_vertices(const SurfaceSeries& surface, const vec3& origin, bool slopes);

// Vertices of the triangles, two for each cell.
size_t                surface_triangle_indices(const SurfaceSeries& surface);
std::vector<uint32_t> surface_triangles(const SurfaceSeries& surface);

// Pairs of vertices: the lines of the grid.
size_t                surface_edge_indices(const SurfaceSeries& surface);
std::vector<uint32_t> surface_edges(const SurfaceSeries& surface);

}   // namespace spectra
