#include "scene/scene_geometry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace spectra::adapters::ros2
{

namespace
{
bool finite(const spectra::vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite(const spectra::ScenePointGpu& p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

spectra::vec3 position(const spectra::ScenePointGpu& p)
{
    return {static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
}

void finish_points(ScenePointData& data, std::vector<spectra::ScenePointGpu> points)
{
    for (const auto& point : points)
    {
        data.bounds.include(position(point));
        data.transparent = data.transparent || (point.rgba >> 24) != 0xFFu;
    }
    data.points = std::move(points);
}
}   // namespace

uint64_t next_scene_key()
{
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

void SceneBounds::include(const spectra::vec3& point)
{
    min   = spectra::vec3_min(min, point);
    max   = spectra::vec3_max(max, point);
    valid = true;
}

void SceneBounds::include(const SceneBounds& other)
{
    if (!other.valid)
        return;
    include(other.min);
    include(other.max);
}

void SceneBounds::expand(double radius)
{
    if (radius <= 0.0 || !valid)
        return;
    const spectra::vec3 r{radius, radius, radius};
    min -= r;
    max += r;
}

SceneBounds SceneBounds::transformed(const spectra::Transform& transform,
                                     const spectra::vec3&      scale) const
{
    SceneBounds out;
    if (!valid)
        return out;
    for (int corner = 0; corner < 8; ++corner)
    {
        const spectra::vec3 p{
            ((corner & 1) != 0 ? max.x : min.x) * scale.x,
            ((corner & 2) != 0 ? max.y : min.y) * scale.y,
            ((corner & 4) != 0 ? max.z : min.z) * scale.z,
        };
        out.include(transform.transform_point(p));
    }
    return out;
}

uint32_t pack_scene_rgba(const spectra::Color& color)
{
    const auto byte = [](float v)
    { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return byte(color.r) | (byte(color.g) << 8) | (byte(color.b) << 16) | (byte(color.a) << 24);
}

spectra::Color unpack_scene_rgba(uint32_t rgba)
{
    const auto unit = [rgba](int shift)
    { return static_cast<float>((rgba >> shift) & 0xFFu) / 255.0f; };
    return {unit(0), unit(8), unit(16), unit(24)};
}

std::shared_ptr<const ScenePointData> make_scene_points(std::vector<spectra::ScenePointGpu> points)
{
    auto data = std::make_shared<ScenePointData>();
    std::erase_if(points, [](const spectra::ScenePointGpu& p) { return !finite(p); });
    finish_points(*data, std::move(points));
    return data;
}

std::shared_ptr<const ScenePointData> make_scene_segments(
    std::vector<spectra::ScenePointGpu> points)
{
    auto   data = std::make_shared<ScenePointData>();
    size_t kept = 0;
    for (size_t i = 0; i + 1 < points.size(); i += 2)
    {
        if (!finite(points[i]) || !finite(points[i + 1]))
            continue;
        points[kept++] = points[i];
        points[kept++] = points[i + 1];
    }
    points.resize(kept);
    finish_points(*data, std::move(points));
    return data;
}

std::shared_ptr<const SceneMeshData> make_scene_mesh(std::vector<spectra::SceneMeshVertex> vertices,
                                                     std::vector<uint32_t>                 indices)
{
    auto       data = std::make_shared<SceneMeshData>();
    const bool in_range =
        std::all_of(indices.begin(),
                    indices.end(),
                    [&](uint32_t index) { return static_cast<size_t>(index) < vertices.size(); });
    if (!in_range)
        return data;

    for (const auto& vertex : vertices)
    {
        data->bounds.include({vertex.position[0], vertex.position[1], vertex.position[2]});
        data->transparent = data->transparent || (vertex.rgba >> 24) != 0xFFu;
    }
    data->vertices = std::move(vertices);
    data->indices  = std::move(indices);
    return data;
}

std::shared_ptr<const SceneMeshData> make_scene_triangles(const std::vector<spectra::vec3>& corners,
                                                          const std::vector<spectra::Color>& colors)
{
    const size_t triangles    = corners.size() / 3;
    const bool   per_vertex   = !colors.empty() && colors.size() == corners.size();
    const bool   per_triangle = !per_vertex && !colors.empty() && colors.size() == triangles;

    std::vector<spectra::SceneMeshVertex> vertices;
    std::vector<uint32_t>                 indices;
    vertices.reserve(triangles * 3);
    indices.reserve(triangles * 3);

    for (size_t t = 0; t < triangles; ++t)
    {
        const spectra::vec3& a = corners[t * 3];
        const spectra::vec3& b = corners[t * 3 + 1];
        const spectra::vec3& c = corners[t * 3 + 2];
        if (!finite(a) || !finite(b) || !finite(c))
            continue;
        const spectra::vec3 cross  = spectra::vec3_cross(b - a, c - a);
        const double        length = spectra::vec3_length(cross);
        if (!(length > 0.0))
            continue;
        const spectra::vec3 normal = cross / length;

        for (size_t corner = 0; corner < 3; ++corner)
        {
            const size_t             source = t * 3 + corner;
            const spectra::vec3&     p      = corners[source];
            spectra::SceneMeshVertex vertex;
            vertex.position[0] = static_cast<float>(p.x);
            vertex.position[1] = static_cast<float>(p.y);
            vertex.position[2] = static_cast<float>(p.z);
            vertex.normal[0]   = static_cast<float>(normal.x);
            vertex.normal[1]   = static_cast<float>(normal.y);
            vertex.normal[2]   = static_cast<float>(normal.z);
            if (per_vertex)
                vertex.rgba = pack_scene_rgba(colors[source]);
            else if (per_triangle)
                vertex.rgba = pack_scene_rgba(colors[t]);
            indices.push_back(static_cast<uint32_t>(vertices.size()));
            vertices.push_back(vertex);
        }
    }
    return make_scene_mesh(std::move(vertices), std::move(indices));
}

std::shared_ptr<const SceneInstanceData> make_scene_instances(
    const std::vector<spectra::vec3>&  centres,
    const std::vector<spectra::Color>& colors,
    const spectra::Color&              color,
    const spectra::vec3&               scale)
{
    auto       data      = std::make_shared<SceneInstanceData>();
    const bool per_point = !colors.empty() && colors.size() == centres.size();

    data->instances.reserve(centres.size());
    for (size_t i = 0; i < centres.size(); ++i)
    {
        if (!finite(centres[i]))
            continue;
        spectra::SceneInstanceGpu instance;
        instance.rows[0]  = static_cast<float>(scale.x);
        instance.rows[5]  = static_cast<float>(scale.y);
        instance.rows[10] = static_cast<float>(scale.z);
        instance.rows[3]  = static_cast<float>(centres[i].x);
        instance.rows[7]  = static_cast<float>(centres[i].y);
        instance.rows[11] = static_cast<float>(centres[i].z);
        instance.rgba     = pack_scene_rgba(per_point ? colors[i] : color);
        data->transparent = data->transparent || (instance.rgba >> 24) != 0xFFu;
        data->instances.push_back(instance);
        data->bounds.include(centres[i]);
    }
    data->bounds.expand(std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)}) * 0.5);
    return data;
}

}   // namespace spectra::adapters::ros2
