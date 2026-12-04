#include "display/marker_scene.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>
#include <vector>

namespace spectra::adapters::ros2
{

namespace
{
bool has_point_colors(const MarkerData& marker)
{
    return !marker.colors.empty() && marker.colors.size() == marker.points.size();
}

std::vector<spectra::ScenePointGpu> marker_points(const MarkerData& marker)
{
    const bool                          colored = has_point_colors(marker);
    std::vector<spectra::ScenePointGpu> points;
    points.reserve(marker.points.size());
    for (size_t i = 0; i < marker.points.size(); ++i)
    {
        const spectra::vec3& p = marker.points[i];
        points.push_back({static_cast<float>(p.x),
                          static_cast<float>(p.y),
                          static_cast<float>(p.z),
                          colored ? pack_scene_rgba(marker.colors[i]) : 0xFFFFFFFFu});
    }
    return points;
}

SceneArrow marker_arrow(const MarkerData& marker)
{
    SceneArrow arrow;
    if (marker.points.size() >= 2)
    {
        // From the first point to the second; scale is the shaft diameter, the
        // head diameter and the head length (0 for a proportional head).
        const spectra::vec3 span   = marker.points[1] - marker.points[0];
        const double        length = spectra::vec3_length(span);
        arrow.origin               = marker.points[0];
        arrow.direction            = span;
        arrow.head_length = std::min(length, marker.scale.z > 0.0 ? marker.scale.z : length * 0.23);
        arrow.shaft_length = length - arrow.head_length;
        arrow.shaft_width  = marker.scale.x;
        arrow.head_width   = marker.scale.y;
        return arrow;
    }
    // Along +X; scale is the length and the shaft diameter.
    arrow.shaft_length = marker.scale.x * 0.77;
    arrow.head_length  = marker.scale.x * 0.23;
    arrow.shaft_width  = marker.scale.y;
    arrow.head_width   = marker.scale.y * 2.0;
    return arrow;
}

std::vector<spectra::vec3> scaled_points(const MarkerData& marker)
{
    std::vector<spectra::vec3> points = marker.points;
    for (auto& point : points)
        point = {point.x * marker.scale.x, point.y * marker.scale.y, point.z * marker.scale.z};
    return points;
}
}   // namespace

std::shared_ptr<SceneEntity> build_marker_entity(const MarkerData&  marker,
                                                 SceneResourceId    id,
                                                 const std::string& display_name)
{
    auto entity          = std::make_shared<SceneEntity>();
    entity->type         = "marker";
    entity->label        = marker.ns.empty() ? "Marker " + std::to_string(marker.id)
                                             : marker.ns + "/" + std::to_string(marker.id);
    entity->display_name = display_name;
    entity->topic        = marker.topic;
    entity->frame_id     = marker.frame_id;
    entity->transform    = marker.pose;
    entity->scale        = marker.scale;
    entity->stamp_ns     = marker.stamp_ns;
    entity->color        = marker.color;

    // Per-point colours replace the marker's colour.
    const spectra::Color white{1.0f, 1.0f, 1.0f, 1.0f};
    const bool           colored = has_point_colors(marker);

    switch (marker.primitive)
    {
        case MarkerPrimitive::Cube:
            entity->primitive = ScenePrimitive::Cube;
            break;
        case MarkerPrimitive::Sphere:
            entity->primitive = ScenePrimitive::Sphere;
            break;
        case MarkerPrimitive::Cylinder:
            entity->primitive = ScenePrimitive::Cylinder;
            break;
        case MarkerPrimitive::Arrow:
            entity->arrow = marker_arrow(marker);
            break;
        case MarkerPrimitive::TextViewFacing:
            entity->text = marker.text;
            break;

        case MarkerPrimitive::LineStrip:
        case MarkerPrimitive::LineList:
        {
            const bool    segments = marker.primitive == MarkerPrimitive::LineList;
            ScenePolyline polyline;
            polyline.id              = id;
            polyline.data            = segments ? make_scene_segments(marker_points(marker))
                                                : make_scene_points(marker_points(marker));
            polyline.width           = static_cast<float>(marker.scale.x);
            polyline.width_in_metres = true;
            polyline.segments        = segments;
            polyline.per_point_color = colored;
            entity->polyline         = std::move(polyline);
            entity->scale            = {1.0, 1.0, 1.0};
            if (colored)
                entity->color = white;
            break;
        }

        case MarkerPrimitive::Points:
        {
            ScenePointSet point_set;
            point_set.id              = id;
            point_set.data            = make_scene_points(marker_points(marker));
            point_set.point_size      = static_cast<float>(marker.scale.x);
            point_set.size_in_metres  = true;
            point_set.per_point_color = colored;
            entity->point_set         = std::move(point_set);
            entity->scale             = {1.0, 1.0, 1.0};
            if (colored)
                entity->color = white;
            break;
        }

        case MarkerPrimitive::CubeList:
        case MarkerPrimitive::SphereList:
            entity->primitive = marker.primitive == MarkerPrimitive::CubeList
                                    ? ScenePrimitive::Cube
                                    : ScenePrimitive::Sphere;
            entity->instances = SceneInstances{
                id,
                make_scene_instances(marker.points, marker.colors, marker.color, marker.scale)};
            entity->scale = {1.0, 1.0, 1.0};
            entity->color = white;   // in the instances
            break;

        case MarkerPrimitive::TriangleList:
            entity->mesh =
                SceneMesh{id, make_scene_triangles(scaled_points(marker), marker.colors)};
            entity->scale = {1.0, 1.0, 1.0};
            if (!marker.colors.empty()
                && (colored || marker.colors.size() == marker.points.size() / 3))
                entity->color = white;
            break;

        case MarkerPrimitive::MeshResource:
            // The colour tints the materials of the file, unless it is not set.
            if (marker.mesh_use_embedded_materials && marker.color.r == 0.0f
                && marker.color.g == 0.0f && marker.color.b == 0.0f && marker.color.a == 0.0f)
                entity->color = white;
            break;

        case MarkerPrimitive::Unknown:
            break;
    }

    entity->properties = {
        {"primitive", marker_primitive_name(marker.primitive)},
        {"namespace", marker.ns.empty() ? "(none)" : marker.ns},
        {"id", std::to_string(marker.id)},
        {"points", std::to_string(marker.points.size())},
        {"frame_locked", marker.frame_locked ? "true" : "false"},
        {"color",
         std::format("{:.3f}, {:.3f}, {:.3f}, {:.3f}",
                     marker.color.r,
                     marker.color.g,
                     marker.color.b,
                     marker.color.a)},
    };
    if (!marker.text.empty())
        entity->properties.push_back({"text", marker.text});
    if (!marker.mesh_resource.empty())
        entity->properties.push_back({"mesh", marker.mesh_resource});
    return entity;
}

}   // namespace spectra::adapters::ros2
