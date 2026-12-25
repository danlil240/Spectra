#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <spectra/series3d.hpp>

#include "contour.hpp"

namespace spectra
{

namespace
{

// Whether a float holds `v` (missing samples included).
bool float_exact(double v)
{
    return static_cast<double>(static_cast<float>(v)) == v || std::isnan(v);
}

// Removes the first @p n values of each.
void erase_first(size_t n, std::initializer_list<std::vector<float>*> values)
{
    for (std::vector<float>* v : values)
        v->erase(v->begin(), v->begin() + static_cast<std::ptrdiff_t>(std::min(n, v->size())));
}

// Mean of the finite values of one coordinate, so that a gap in the data does not
// lose the place of the whole series.
double finite_mean(const SampleChunk& values, size_t count, size_t first = 0, size_t stride = 1)
{
    double sum = 0.0;
    size_t n   = 0;
    for (size_t i = 0; i < count; ++i)
        if (const double v = values[first + i * stride]; std::isfinite(v))
        {
            sum += v;
            ++n;
        }
    return n > 0 ? sum / static_cast<double>(n) : 0.0;
}

// Bounds before the first finite value: a coordinate without any keeps them, and
// vec3_min() and vec3_max() then take the bounds of the other series.
constexpr double NO_BOUND = std::numeric_limits<double>::quiet_NaN();

// Widens [lo, hi] by a value.  A gap (NaN) or an infinite value has no place on an axis.
void add_finite(double v, double& lo, double& hi)
{
    if (!std::isfinite(v))
        return;
    lo = std::fmin(lo, v);
    hi = std::fmax(hi, v);
}

// Point i of a series of coordinates, or of interleaved vertices.
template <typename Point>
void get_bounds_of(size_t n, const Point& point, vec3& min_out, vec3& max_out)
{
    if (n == 0)
    {
        min_out = max_out = {0.0f, 0.0f, 0.0f};
        return;
    }
    min_out = max_out = {NO_BOUND, NO_BOUND, NO_BOUND};
    for (size_t i = 0; i < n; ++i)
    {
        const vec3 p = point(i);
        add_finite(p.x, min_out.x, max_out.x);
        add_finite(p.y, min_out.y, max_out.y);
        add_finite(p.z, min_out.z, max_out.z);
    }
}

template <typename S>
vec3 points_centroid(const S& s)
{
    const size_t n = s.point_count();
    return {finite_mean(s.x_samples(), n),
            finite_mean(s.y_samples(), n),
            finite_mean(s.z_samples(), n)};
}

template <typename S>
void points_bounds(const S& s, vec3& min_out, vec3& max_out)
{
    const SampleChunk x = s.x_samples();
    const SampleChunk y = s.y_samples();
    const SampleChunk z = s.z_samples();
    get_bounds_of(
        s.point_count(),
        [&](size_t i) { return vec3{x[i], y[i], z[i]}; },
        min_out,
        max_out);
}

}   // anonymous namespace

// ─── Coordinates ─────────────────────────────────────────────────────────────

void detail::Coordinates::assign(std::span<const float> values)
{
    floats_.fresh().assign(values.begin(), values.end());
    doubles_.fresh().clear();
    changed();
}

void detail::Coordinates::assign(std::span<const double> values)
{
    std::vector<float>& floats = floats_.fresh();
    floats.resize(values.size());
    std::transform(values.begin(),
                   values.end(),
                   floats.begin(),
                   [](double v) { return static_cast<float>(v); });
    if (std::all_of(values.begin(), values.end(), float_exact))
        doubles_.fresh().clear();
    else
        doubles_.fresh().assign(values.begin(), values.end());
    changed();
}

void detail::Coordinates::append(double value)
{
    std::vector<float>& floats = floats_.own();
    const bool          exact  = !doubles_.get().empty() || !float_exact(value);
    if (exact)
    {
        std::vector<double>& doubles = doubles_.own();
        if (doubles.empty())
            doubles.assign(floats.begin(), floats.end());
        doubles.push_back(value);
    }
    floats.push_back(static_cast<float>(value));
}

bool detail::Coordinates::set(size_t index, double value)
{
    if (index >= size())
        return false;
    std::vector<float>& floats = floats_.own();
    if (!doubles_.get().empty() || !float_exact(value))
    {
        std::vector<double>& doubles = doubles_.own();
        if (doubles.empty())
            doubles.assign(floats.begin(), floats.end());
        doubles[index] = value;
    }
    floats[index] = static_cast<float>(value);
    changed();
    return true;
}

void detail::Coordinates::erase_front(size_t count)
{
    const auto n = static_cast<std::ptrdiff_t>(std::min(count, size()));
    if (n == 0)
        return;
    std::vector<float>& floats = floats_.own();
    floats.erase(floats.begin(), floats.begin() + n);
    if (!doubles_.get().empty())
    {
        std::vector<double>& doubles = doubles_.own();
        doubles.erase(doubles.begin(), doubles.begin() + n);
    }
    first_ += static_cast<std::uint64_t>(n);
}

void detail::Coordinates::changed()
{
    static std::atomic<std::uint64_t> last{0};
    edition_ = ++last;
    first_   = 0;
}

// ─── LineSeries3D ────────────────────────────────────────────────────────────

LineSeries3D::LineSeries3D(std::span<const float> x,
                           std::span<const float> y,
                           std::span<const float> z)
{
    set_x(x);
    set_y(y);
    set_z(z);
}

void LineSeries3D::append(double x, double y, double z)
{
    x_.append(x);
    y_.append(y);
    z_.append(z);
    dirty_ = true;
}

size_t LineSeries3D::trim_to_max_points(size_t max_points)
{
    const size_t n = point_count();
    if (n <= max_points)
        return 0;
    for (detail::Coordinates* values : {&x_, &y_, &z_})
        values->erase_front(n - max_points);
    dirty_ = true;
    return n - max_points;
}

vec3 LineSeries3D::compute_centroid() const
{
    return points_centroid(*this);
}

void LineSeries3D::get_bounds(vec3& min_out, vec3& max_out) const
{
    points_bounds(*this, min_out, max_out);
}

// ─── ScatterSeries3D ─────────────────────────────────────────────────────────

ScatterSeries3D::ScatterSeries3D(std::span<const float> x,
                                 std::span<const float> y,
                                 std::span<const float> z)
{
    set_x(x);
    set_y(y);
    set_z(z);
}

void ScatterSeries3D::append(double x, double y, double z)
{
    x_.append(x);
    y_.append(y);
    z_.append(z);
    dirty_ = true;
}

size_t ScatterSeries3D::trim_to_max_points(size_t max_points)
{
    const size_t n = point_count();
    if (n <= max_points)
        return 0;
    if (color_values_.size() == n)
    {
        erase_first(n - max_points, {&color_values_});
        if (!colormap_set_)
            recompute_colormap_range();
    }
    if (sizes_.size() == n)
        erase_first(n - max_points, {&sizes_});
    for (detail::Coordinates* values : {&x_, &y_, &z_})
        values->erase_front(n - max_points);
    dirty_ = true;
    return n - max_points;
}

ScatterSeries3D& ScatterSeries3D::color_values(std::span<const float> values)
{
    color_values_.assign(values.begin(), values.end());
    if (!colormap_set_)
        recompute_colormap_range();
    dirty_ = true;
    return *this;
}

ScatterSeries3D& ScatterSeries3D::clear_colormap_range()
{
    colormap_set_ = false;
    recompute_colormap_range();
    dirty_.restyle();
    return *this;
}

void ScatterSeries3D::recompute_colormap_range()
{
    // Missing samples (NaN / inf) must not poison the range of every point.
    float lo = std::numeric_limits<float>::infinity();
    float hi = -std::numeric_limits<float>::infinity();
    for (float v : color_values_)
    {
        if (!std::isfinite(v))
            continue;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    colormap_min_ = lo <= hi ? lo : 0.0f;
    colormap_max_ = lo <= hi ? hi : 1.0f;
}

ScatterSeries3D& ScatterSeries3D::sizes(std::span<const float> sizes)
{
    sizes_.assign(sizes.begin(), sizes.end());
    dirty_ = true;
    return *this;
}

Color ScatterSeries3D::point_color(size_t i) const
{
    if (!has_colormap() || i >= color_values_.size() || !std::isfinite(color_values_[i]))
        return color_;
    const float range = colormap_max_ - colormap_min_;
    const float t = std::abs(range) > 1e-20f ? (color_values_[i] - colormap_min_) / range : 0.5f;
    Color       c = colormap_.sample(t);
    c.a *= color_.a;
    return c;
}

float ScatterSeries3D::point_size(size_t i) const
{
    if (!has_sizes() || i >= sizes_.size() || !std::isfinite(sizes_[i]))
        return point_size_;
    return std::max(0.0f, sizes_[i]);
}

float ScatterSeries3D::max_point_size() const
{
    if (!has_sizes())
        return point_size_;
    float m = 0.0f;
    for (size_t i = 0; i < sizes_.size(); ++i)
        m = std::max(m, point_size(i));
    return m;
}

vec3 ScatterSeries3D::compute_centroid() const
{
    return points_centroid(*this);
}

void ScatterSeries3D::get_bounds(vec3& min_out, vec3& max_out) const
{
    points_bounds(*this, min_out, max_out);
}

// ─── SurfaceSeries ───────────────────────────────────────────────────────────

SurfaceSeries::SurfaceSeries(std::span<const float> x_grid,
                             std::span<const float> y_grid,
                             std::span<const float> z_values)
{
    set_data(x_grid, y_grid, z_values);
}

void SurfaceSeries::set_data(std::span<const float> x_grid,
                             std::span<const float> y_grid,
                             std::span<const float> z_values)
{
    x_grid_.assign(x_grid);
    y_grid_.assign(y_grid);
    z_values_.assign(z_values);
    data_changed();
}

void SurfaceSeries::set_data_f64(std::span<const double> x_grid,
                                 std::span<const double> y_grid,
                                 std::span<const double> z_values)
{
    x_grid_.assign(x_grid);
    y_grid_.assign(y_grid);
    z_values_.assign(z_values);
    data_changed();
}

void SurfaceSeries::data_changed()
{
    cols_ = static_cast<int>(x_grid_.size());
    rows_ = static_cast<int>(y_grid_.size());

    // Finite data z range: the default colormap range.
    const SampleChunk zs  = z_values_.samples();
    bool              any = false;
    for (size_t i = 0; i < zs.size(); ++i)
    {
        const double z = zs[i];
        if (!std::isfinite(z))
            continue;
        if (!any)
        {
            z_min_ = z;
            z_max_ = z;
            any    = true;
        }
        z_min_ = std::min(z_min_, z);
        z_max_ = std::max(z_max_, z);
    }
    if (!any)
    {
        z_min_ = 0.0;
        z_max_ = 1.0;
    }

    mesh_generated_           = false;
    wireframe_mesh_generated_ = false;
    dirty_                    = true;
}

void SurfaceSeries::generate_mesh()
{
    if (cols_ < 2 || rows_ < 2)
    {
        mesh_generated_ = false;
        return;
    }

    mesh_.vertices.clear();
    mesh_.indices.clear();

    size_t expected_z_count = static_cast<size_t>(rows_) * static_cast<size_t>(cols_);
    if (z_values_.size() != expected_z_count)
    {
        mesh_generated_ = false;
        return;
    }

    mesh_.vertex_count = rows_ * cols_;
    mesh_.vertices.reserve(mesh_.vertex_count * 6);

    // The slopes are differences of samples: of the doubles, where there are any.
    const auto add_vertices =
        [&]<typename Real>(const auto& xs, const auto& ys, const auto& zs, Real)
    {
        for (int i = 0; i < rows_; ++i)
        {
            for (int j = 0; j < cols_; ++j)
            {
                const auto x = static_cast<float>(xs[j]);
                const auto y = static_cast<float>(ys[i]);
                const auto z = static_cast<float>(zs[i * cols_ + j]);

                // Central differences in the interior, one-sided differences on the
                // grid border (neighbour indices clamped), so every vertex gets a
                // normal that follows the surface slope.
                const int j0 = (j > 0) ? j - 1 : j;
                const int j1 = (j < cols_ - 1) ? j + 1 : j;
                const int i0 = (i > 0) ? i - 1 : i;
                const int i1 = (i < rows_ - 1) ? i + 1 : i;

                const Real span_x = xs[j1] - xs[j0];
                const Real span_y = ys[i1] - ys[i0];

                Real dz_dx = 0;
                Real dz_dy = 0;
                if (span_x != 0)
                    dz_dx = (zs[i * cols_ + j1] - zs[i * cols_ + j0]) / span_x;
                if (span_y != 0)
                    dz_dy = (zs[i1 * cols_ + j] - zs[i0 * cols_ + j]) / span_y;
                if (!std::isfinite(dz_dx))
                    dz_dx = 0;
                if (!std::isfinite(dz_dy))
                    dz_dy = 0;

                vec3 tangent_x{1.0, 0.0, dz_dx};
                vec3 tangent_y{0.0, 1.0, dz_dy};
                vec3 normal = vec3_normalize(vec3_cross(tangent_x, tangent_y));

                mesh_.vertices.push_back(x);
                mesh_.vertices.push_back(y);
                mesh_.vertices.push_back(z);
                mesh_.vertices.push_back(normal.x);
                mesh_.vertices.push_back(normal.y);
                mesh_.vertices.push_back(normal.z);
            }
        }
    };
    const SampleChunk xs = x_grid_.samples();
    const SampleChunk ys = y_grid_.samples();
    const SampleChunk zs = z_values_.samples();
    if (xs.doubles().empty() && ys.doubles().empty() && zs.doubles().empty())
        add_vertices(xs.floats(), ys.floats(), zs.floats(), 0.0f);
    else
        add_vertices(xs, ys, zs, 0.0);

    mesh_.triangle_count = (rows_ - 1) * (cols_ - 1) * 2;
    mesh_.indices.reserve(mesh_.triangle_count * 3);

    for (int i = 0; i < rows_ - 1; ++i)
    {
        for (int j = 0; j < cols_ - 1; ++j)
        {
            uint32_t idx0 = i * cols_ + j;
            uint32_t idx1 = i * cols_ + (j + 1);
            uint32_t idx2 = (i + 1) * cols_ + j;
            uint32_t idx3 = (i + 1) * cols_ + (j + 1);

            mesh_.indices.push_back(idx0);
            mesh_.indices.push_back(idx2);
            mesh_.indices.push_back(idx1);

            mesh_.indices.push_back(idx1);
            mesh_.indices.push_back(idx2);
            mesh_.indices.push_back(idx3);
        }
    }

    mesh_generated_ = true;
}

std::vector<float> SurfaceSeries::contour_segments(const vec3& origin) const
{
    std::vector<float> out;
    if (rows_ < 2 || cols_ < 2)
        return out;
    const auto uc = static_cast<size_t>(cols_);
    const auto ur = static_cast<size_t>(rows_);
    if (z_values_.size() != uc * ur || x_grid_.size() < uc || y_grid_.size() < ur)
        return out;

    // Fractional grid index -> grid coordinate (linear between nodes).
    auto grid_at = []<typename Real>(const auto& g, float f, Real from)
    {
        const float  cl = std::clamp(f, 0.0f, static_cast<float>(g.size() - 1));
        const auto   i0 = static_cast<size_t>(cl);
        const size_t i1 = std::min(i0 + 1, g.size() - 1);
        const float  t  = cl - static_cast<float>(i0);
        const Real   v  = g[i0] + (g[i1] - g[i0]) * t;
        return static_cast<float>(v - from);
    };
    auto push = [&](float x, float y, float level)
    { out.insert(out.end(), {x, y, level, 0.0f, 0.0f, 0.0f}); };

    // Floats as they are, or relative to the origin.
    const SampleChunk      xs    = x_grid_.samples();
    const SampleChunk      ys    = y_grid_.samples();
    const SampleChunk      zs    = z_values_.samples();
    const bool             plain = origin == vec3{} && xs.doubles().empty() && ys.doubles().empty();
    std::vector<float>     shifted;
    std::span<const float> z = z_values_.floats();
    if (origin.z != 0.0)
    {
        shifted.reserve(zs.size());
        for (size_t i = 0; i < zs.size(); ++i)
            shifted.push_back(static_cast<float>(zs[i] - origin.z));
        z = shifted;
    }

    for (const double value : contour::nice_levels(z_min_, z_max_, contour_levels_, false))
    {
        const auto level = static_cast<float>(value - origin.z);
        for (const auto& line : contour::trace(z, uc, ur, level))
        {
            const auto add = [&](size_t k)
            {
                if (plain)
                    push(grid_at(xs.floats(), line.x[k], 0.0f),
                         grid_at(ys.floats(), line.y[k], 0.0f),
                         level);
                else
                    push(grid_at(xs, line.x[k], origin.x), grid_at(ys, line.y[k], origin.y), level);
            };
            for (size_t k = 0; k + 1 < line.x.size() && k + 1 < line.y.size(); ++k)
            {
                add(k);
                add(k + 1);
            }
        }
    }
    return out;
}

void SurfaceSeries::generate_wireframe_mesh()
{
    if (cols_ < 2 || rows_ < 2)
    {
        wireframe_mesh_generated_ = false;
        return;
    }

    size_t expected_z_count = static_cast<size_t>(rows_) * static_cast<size_t>(cols_);
    if (z_values_.size() != expected_z_count)
    {
        wireframe_mesh_generated_ = false;
        return;
    }

    wireframe_mesh_.vertices.clear();
    wireframe_mesh_.indices.clear();

    // Reuse the same vertex layout as the solid mesh (position + normal)
    wireframe_mesh_.vertex_count = rows_ * cols_;
    wireframe_mesh_.vertices.reserve(wireframe_mesh_.vertex_count * 6);

    for (int i = 0; i < rows_; ++i)
    {
        for (int j = 0; j < cols_; ++j)
        {
            const float x = x_grid_.floats()[j];
            const float y = y_grid_.floats()[i];
            const float z = z_values_.floats()[i * cols_ + j];

            // Normal pointing up for wireframe (not used for lighting but needed for vertex layout)
            wireframe_mesh_.vertices.push_back(x);
            wireframe_mesh_.vertices.push_back(y);
            wireframe_mesh_.vertices.push_back(z);
            wireframe_mesh_.vertices.push_back(0.0f);
            wireframe_mesh_.vertices.push_back(0.0f);
            wireframe_mesh_.vertices.push_back(1.0f);
        }
    }

    // Generate line indices: horizontal lines + vertical lines
    // Each line segment = 2 indices
    for (int i = 0; i < rows_; ++i)
    {
        for (int j = 0; j < cols_ - 1; ++j)
        {
            wireframe_mesh_.indices.push_back(static_cast<uint32_t>(i * cols_ + j));
            wireframe_mesh_.indices.push_back(static_cast<uint32_t>(i * cols_ + j + 1));
        }
    }
    for (int j = 0; j < cols_; ++j)
    {
        for (int i = 0; i < rows_ - 1; ++i)
        {
            wireframe_mesh_.indices.push_back(static_cast<uint32_t>(i * cols_ + j));
            wireframe_mesh_.indices.push_back(static_cast<uint32_t>((i + 1) * cols_ + j));
        }
    }

    wireframe_mesh_.triangle_count = 0;   // Not triangles — line segments
    wireframe_mesh_generated_      = true;
}

vec3 SurfaceSeries::compute_centroid() const
{
    if (x_grid_.size() == 0 || y_grid_.size() == 0 || z_values_.size() == 0)
        return {0.0f, 0.0f, 0.0f};
    return {finite_mean(x_grid_.samples(), x_grid_.size()),
            finite_mean(y_grid_.samples(), y_grid_.size()),
            finite_mean(z_values_.samples(), z_values_.size())};
}

void SurfaceSeries::get_bounds(vec3& min_out, vec3& max_out) const
{
    min_out = max_out = {0.0f, 0.0f, 0.0f};
    if (x_grid_.size() == 0 || y_grid_.size() == 0 || z_values_.size() == 0)
        return;
    const auto range = [](const auto& values, double& lo, double& hi)
    {
        lo = hi = NO_BOUND;
        for (const double v : values)
            add_finite(v, lo, hi);
    };
    const auto of = [&](const detail::Coordinates& c, double& lo, double& hi)
    {
        if (const SampleChunk s = c.samples(); s.doubles().empty())
            range(s.floats(), lo, hi);
        else
            range(s.doubles(), lo, hi);
    };
    of(x_grid_, min_out.x, max_out.x);
    of(y_grid_, min_out.y, max_out.y);
    of(z_values_, min_out.z, max_out.z);
}

// ─── MeshSeries ──────────────────────────────────────────────────────────────

MeshSeries::MeshSeries(std::span<const float> vertices, std::span<const uint32_t> indices)
{
    set_vertices(vertices);
    set_indices(indices);
}

void MeshSeries::set_vertices(std::span<const float> vertices)
{
    // Vertices are interleaved {x, y, z, nx, ny, nz}; drop a trailing partial
    // vertex so every consumer can read vertices_[i * 6 + k] for
    // i < vertex_count() without running past the end.  Indices that referenced
    // only complete vertices stay valid because no complete vertex is removed.
    vertices_.assign(vertices.first(vertices.size() - vertices.size() % 6));
    rebuild_edges();
    dirty_ = true;
}

void MeshSeries::set_vertices_f64(std::span<const double> vertices)
{
    vertices = vertices.first(vertices.size() - vertices.size() % 6);
    // A rounded normal is good enough; a rounded position is not.
    bool exact = true;
    for (size_t i = 0; i < vertices.size() && exact; ++i)
        exact = i % 6 >= 3 || float_exact(vertices[i]);
    if (exact)
    {
        set_vertices(std::vector<float>(vertices.begin(), vertices.end()));
        return;
    }
    vertices_.assign(vertices);
    rebuild_edges();
    dirty_ = true;
}

void MeshSeries::set_indices(std::span<const uint32_t> indices)
{
    indices_.fresh().assign(indices.begin(), indices.end());
    rebuild_edges();
    dirty_ = true;
}

MeshSeries& MeshSeries::wireframe(bool w)
{
    wireframe_ = w;
    rebuild_edges();
    dirty_.restyle();
    return *this;
}

void MeshSeries::rebuild_edges()
{
    if (wireframe_)
        edge_indices_.fresh() = unique_edges(indices(), vertex_count());
    else
        edge_indices_.fresh().clear();
}

std::vector<uint32_t> MeshSeries::unique_edges(std::span<const uint32_t> tri_indices,
                                               size_t                    vertex_count)
{
    // Each edge as one 64-bit key (lower index in the high half), then sort +
    // unique: shared edges between neighbouring triangles collapse to one.
    std::vector<uint64_t> keys;
    keys.reserve(tri_indices.size());
    for (size_t t = 0; t + 2 < tri_indices.size(); t += 3)
    {
        const uint32_t v[3] = {tri_indices[t], tri_indices[t + 1], tri_indices[t + 2]};
        if (v[0] >= vertex_count || v[1] >= vertex_count || v[2] >= vertex_count)
            continue;
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t a = v[k];
            const uint32_t b = v[(k + 1) % 3];
            if (a == b)
                continue;
            const uint64_t lo = std::min(a, b);
            const uint64_t hi = std::max(a, b);
            keys.push_back((lo << 32) | hi);
        }
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

    std::vector<uint32_t> out;
    out.reserve(keys.size() * 2);
    for (const uint64_t k : keys)
    {
        out.push_back(static_cast<uint32_t>(k >> 32));
        out.push_back(static_cast<uint32_t>(k & 0xFFFFFFFFu));
    }
    return out;
}

vec3 MeshSeries::compute_centroid() const
{
    const SampleChunk v = vertex_samples();
    const size_t      n = vertex_count();
    return {finite_mean(v, n, 0, 6), finite_mean(v, n, 1, 6), finite_mean(v, n, 2, 6)};
}

void MeshSeries::get_bounds(vec3& min_out, vec3& max_out) const
{
    const SampleChunk v = vertex_samples();
    get_bounds_of(
        vertex_count(),
        [&](size_t i) { return vec3{v[i * 6], v[i * 6 + 1], v[i * 6 + 2]}; },
        min_out,
        max_out);
}

// ─── Colormap Support ─────────────────────────────────────────────────────────

SurfaceSeries& SurfaceSeries::colormap(const std::string& name)
{
    colormap_ = Colormap::from_name(name).value_or(Colormap{});
    dirty_.restyle();
    return *this;
}

Color SurfaceSeries::sample_colormap(ColormapType cm, float t)
{
    if (cm == ColormapType::None)
        return {0.5f, 0.5f, 0.5f, 1.0f};
    return Colormap(cm).sample(t);
}

}   // namespace spectra
