#include "core/surface_mesh.hpp"

#include <algorithm>
#include <cmath>

namespace spectra
{

bool has_surface(const SurfaceSeries& s)
{
    return s.rows() >= 2 && s.cols() >= 2
           && s.z_samples().size() == static_cast<size_t>(s.rows()) * static_cast<size_t>(s.cols());
}

std::vector<float> surface_vertices(const SurfaceSeries& s, const vec3& origin, bool slopes)
{
    if (!has_surface(s))
        return {};
    const auto         rows = static_cast<size_t>(s.rows());
    const auto         cols = static_cast<size_t>(s.cols());
    std::vector<float> out(rows * cols * 6);

    // The slopes are differences of samples: of the doubles, where there are any.
    const auto fill = [&]<typename Real>(const auto& xs, const auto& ys, const auto& zs, Real)
    {
        float* v = out.data();
        for (size_t i = 0; i < rows; ++i)
        {
            for (size_t j = 0; j < cols; ++j, v += 6)
            {
                v[0] = static_cast<float>(xs[j] - origin.x);
                v[1] = static_cast<float>(ys[i] - origin.y);
                v[2] = static_cast<float>(zs[i * cols + j] - origin.z);
                v[5] = 1.0f;
                if (!slopes)
                    continue;

                // Central differences in the interior, one-sided differences on the
                // grid border (neighbour indices clamped), so every vertex gets a
                // normal that follows the surface slope.
                const size_t j0 = j > 0 ? j - 1 : j;
                const size_t j1 = std::min(j + 1, cols - 1);
                const size_t i0 = i > 0 ? i - 1 : i;
                const size_t i1 = std::min(i + 1, rows - 1);

                const Real span_x = xs[j1] - xs[j0];
                const Real span_y = ys[i1] - ys[i0];

                Real dz_dx = 0;
                Real dz_dy = 0;
                if (span_x != 0)
                    dz_dx = (zs[i * cols + j1] - zs[i * cols + j0]) / span_x;
                if (span_y != 0)
                    dz_dy = (zs[i1 * cols + j] - zs[i0 * cols + j]) / span_y;
                if (!std::isfinite(dz_dx))
                    dz_dx = 0;
                if (!std::isfinite(dz_dy))
                    dz_dy = 0;

                const vec3 normal =
                    vec3_normalize(vec3_cross(vec3{1.0, 0.0, dz_dx}, vec3{0.0, 1.0, dz_dy}));
                v[3] = static_cast<float>(normal.x);
                v[4] = static_cast<float>(normal.y);
                v[5] = static_cast<float>(normal.z);
            }
        }
    };
    const SampleChunk xs = s.x_grid_samples();
    const SampleChunk ys = s.y_grid_samples();
    const SampleChunk zs = s.z_samples();
    if (xs.doubles().empty() && ys.doubles().empty() && zs.doubles().empty())
        fill(xs.floats(), ys.floats(), zs.floats(), 0.0f);
    else
        fill(xs, ys, zs, 0.0);
    return out;
}

size_t surface_triangle_indices(const SurfaceSeries& s)
{
    return has_surface(s)
               ? static_cast<size_t>(s.rows() - 1) * static_cast<size_t>(s.cols() - 1) * 6
               : 0;
}

std::vector<uint32_t> surface_triangles(const SurfaceSeries& s)
{
    std::vector<uint32_t> out(surface_triangle_indices(s));
    const auto            cols = static_cast<uint32_t>(s.cols());
    uint32_t*             to   = out.data();
    for (size_t cell = 0; cell < out.size() / 6; ++cell)
    {
        const auto     row    = static_cast<uint32_t>(cell / (cols - 1));
        const uint32_t at     = row * cols + static_cast<uint32_t>(cell % (cols - 1));
        const uint32_t six[6] = {at, at + cols, at + 1, at + 1, at + cols, at + cols + 1};
        to                    = std::copy_n(six, 6, to);
    }
    return out;
}

size_t surface_edge_indices(const SurfaceSeries& s)
{
    if (!has_surface(s))
        return 0;
    const auto rows = static_cast<size_t>(s.rows());
    const auto cols = static_cast<size_t>(s.cols());
    return 2 * (rows * (cols - 1) + cols * (rows - 1));
}

std::vector<uint32_t> surface_edges(const SurfaceSeries& s)
{
    std::vector<uint32_t> out;
    out.reserve(surface_edge_indices(s));
    if (!has_surface(s))
        return out;
    const auto rows = static_cast<uint32_t>(s.rows());
    const auto cols = static_cast<uint32_t>(s.cols());
    for (uint32_t i = 0; i < rows; ++i)
        for (uint32_t j = 0; j + 1 < cols; ++j)
            out.insert(out.end(), {i * cols + j, i * cols + j + 1});
    for (uint32_t j = 0; j < cols; ++j)
        for (uint32_t i = 0; i + 1 < rows; ++i)
            out.insert(out.end(), {i * cols + j, (i + 1) * cols + j});
    return out;
}

}   // namespace spectra
