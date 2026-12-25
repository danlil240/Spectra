#include "scene/scene_draw_list.hpp"

#include <algorithm>
#include <cmath>

namespace spectra::adapters::ros2
{

namespace
{
constexpr float          kOpaqueAlpha = 0.999f;
constexpr float          kHighlight   = 0.6f;
constexpr spectra::Color kHighlightColor{1.0f, 0.9f, 0.3f, 1.0f};   // as in the shaders

std::array<float, 12> matrix_rows(const spectra::Transform& transform,
                                  const spectra::vec3&      scale = {1.0, 1.0, 1.0})
{
    const spectra::mat4 m = transform.to_mat4();   // column-major
    const double        s[3]{scale.x, scale.y, scale.z};

    std::array<float, 12> rows{};
    for (size_t row = 0; row < 3; ++row)
    {
        for (size_t column = 0; column < 3; ++column)
            rows[row * 4 + column] = m.m[column * 4 + row] * static_cast<float>(s[column]);
        rows[row * 4 + 3] = m.m[12 + row];
    }
    return rows;
}

spectra::SeriesPushConstants push_constants(const std::array<float, 12>& rows,
                                            const spectra::Color&        color,
                                            uint32_t                     flags,
                                            uint32_t                     first_point,
                                            bool                         selected)
{
    const float rgba[4]{color.r, color.g, color.b, color.a};
    return spectra::scene_push_constants(rows,
                                         rgba,
                                         1.0f,
                                         flags,
                                         first_point,
                                         selected ? kHighlight : 0.0f);
}

std::array<float, 12> identity_rows()
{
    return matrix_rows(spectra::Transform{});
}

// The rotation that takes +Z to a unit vector.
spectra::quat rotation_from_z(const spectra::vec3& direction)
{
    if (direction.z < -0.999999)
        return {1.0f, 0.0f, 0.0f, 0.0f};   // half a turn about X
    return spectra::quat_normalize({static_cast<float>(-direction.y),
                                    static_cast<float>(direction.x),
                                    0.0f,
                                    static_cast<float>(1.0 + direction.z)});
}

SceneBuiltinMesh builtin_mesh(ScenePrimitive primitive)
{
    switch (primitive)
    {
        case ScenePrimitive::Sphere:
            return SceneBuiltinMesh::Sphere;
        case ScenePrimitive::Cylinder:
            return SceneBuiltinMesh::Cylinder;
        case ScenePrimitive::Cone:
            return SceneBuiltinMesh::Cone;
        case ScenePrimitive::None:
        case ScenePrimitive::Cube:
            break;
    }
    return SceneBuiltinMesh::Cube;
}
}   // namespace

void SceneDrawList::build(const SceneManager::EntityList& entities,
                          std::optional<size_t>           selected,
                          const spectra::vec3&            camera_position)
{
    opaque_.clear();
    transparent_.clear();
    blended_.clear();
    points_.clear();
    instances_.clear();
    vertices_.clear();
    indices_.clear();
    images_.clear();
    for (auto& batch : batches_)
        batch.clear();

    for (size_t i = 0; i < entities.size(); ++i)
    {
        const size_t first = blended_.size();
        add_entity(entities[i], selected.has_value() && *selected == i, camera_position);
        for (size_t added = first; added < blended_.size(); ++added)
        {
            const spectra::Transform& at   = entities[i].transform;
            Blended&                  item = blended_[added];
            const bool level = std::abs(spectra::quat_rotate(at.rotation, {0, 0, 1}).z) > 0.9;
            item.height      = at.translation.z;
            item.map         = item.draw.kind == SceneDraw::Kind::Image && level;
        }
    }

    for (size_t mesh = 0; mesh < batches_.size(); ++mesh)
    {
        const auto& batch = batches_[mesh];
        if (batch.empty())
            continue;
        SceneDraw draw;
        draw.kind    = SceneDraw::Kind::Mesh;
        draw.builtin = static_cast<SceneBuiltinMesh>(mesh);
        if (draw.builtin == SceneBuiltinMesh::Sphere && batch.size() > kMaxFineSpheres)
            draw.builtin = SceneBuiltinMesh::SphereCoarse;
        draw.pc    = push_constants(identity_rows(), {1.0f, 1.0f, 1.0f, 1.0f}, 0, 0, false);
        draw.first = static_cast<uint32_t>(instances_.size());
        draw.count = static_cast<uint32_t>(batch.size());
        instances_.insert(instances_.end(), batch.begin(), batch.end());
        opaque_.push_back(draw);
    }

    sort_blended(camera_position.z);
    for (auto& item : blended_)
    {
        if (!item.has_instance)
        {
            transparent_.push_back(item.draw);
            continue;
        }

        const auto index = static_cast<uint32_t>(instances_.size());
        instances_.push_back(item.instance);
        // Neighbours in depth order that share a mesh are one draw.
        const bool built_in = item.draw.mesh == nullptr && item.draw.index_count == 0;
        if (built_in && !transparent_.empty())
        {
            SceneDraw& last = transparent_.back();
            if (last.kind == SceneDraw::Kind::Mesh && last.mesh == nullptr && last.index_count == 0
                && last.instances == nullptr && last.builtin == item.draw.builtin
                && last.first + last.count == index)
            {
                ++last.count;
                continue;
            }
        }
        item.draw.first = index;
        item.draw.count = 1;
        transparent_.push_back(item.draw);
    }
}

// Back to front by the distance of the centres.  A map is as wide as the scene, and the
// distance of its centre says nothing of what it covers: before it comes what is on its far
// side, after it what is on the side of the camera.
void SceneDrawList::sort_blended(double eye_height)
{
    // The farthest first; within a millimetre in the order they were submitted.
    std::vector<Blended*> maps;
    for (auto& item : blended_)
    {
        if (item.map)
            maps.push_back(&item);
    }
    const auto away = [&](const Blended* map)
    { return std::round(std::abs(eye_height - map->height) * 1000.0); };
    std::stable_sort(maps.begin(),
                     maps.end(),
                     [&](const Blended* a, const Blended* b) { return away(a) > away(b); });

    for (auto& item : blended_)
    {
        if (item.map)
            continue;
        const auto covering =
            std::find_if(maps.begin(),
                         maps.end(),
                         [&](const Blended* map)
                         {
                             const double above = item.height - map->height;
                             return eye_height > map->height ? above < -1e-3 : above > 1e-3;
                         });
        item.slot = static_cast<size_t>(covering - maps.begin());
    }
    for (size_t i = 0; i < maps.size(); ++i)
        maps[i]->slot = i;

    std::sort(blended_.begin(),
              blended_.end(),
              [](const Blended& a, const Blended& b)
              {
                  if (a.slot != b.slot)
                      return a.slot < b.slot;
                  if (a.map != b.map)
                      return b.map;   // what it covers comes first
                  return a.distance != b.distance ? a.distance > b.distance : a.order < b.order;
              });
}

void SceneDrawList::add_draw(const SceneDraw& draw, bool transparent, double distance)
{
    if (!transparent)
    {
        opaque_.push_back(draw);
        return;
    }
    Blended item;
    item.distance = distance;
    item.order    = blended_.size();
    item.draw     = draw;
    blended_.push_back(item);
}

void SceneDrawList::add_builtin(SceneBuiltinMesh          mesh,
                                const spectra::Transform& transform,
                                const spectra::vec3&      scale,
                                const spectra::Color&     color,
                                bool                      selected,
                                double                    distance)
{
    spectra::Color shown = color;
    if (selected)
    {
        shown.r += (kHighlightColor.r - shown.r) * kHighlight;
        shown.g += (kHighlightColor.g - shown.g) * kHighlight;
        shown.b += (kHighlightColor.b - shown.b) * kHighlight;
    }

    spectra::SceneInstanceGpu instance;
    const auto                rows = matrix_rows(transform, scale);
    std::copy(rows.begin(), rows.end(), std::begin(instance.rows));
    instance.rgba = pack_scene_rgba(shown);

    if (color.a >= kOpaqueAlpha)
    {
        batches_[static_cast<size_t>(mesh)].push_back(instance);
        return;
    }

    Blended item;
    item.distance     = distance;
    item.order        = blended_.size();
    item.has_instance = true;
    item.instance     = instance;
    item.draw.kind    = SceneDraw::Kind::Mesh;
    item.draw.builtin = mesh;
    item.draw.pc      = push_constants(identity_rows(), {1.0f, 1.0f, 1.0f, 1.0f}, 0, 0, false);
    blended_.push_back(item);
}

void SceneDrawList::add_arrow(const SceneEntity&    entity,
                              const SceneArrow&     arrow,
                              const spectra::Color& color,
                              bool                  selected,
                              double                distance)
{
    if (!(spectra::vec3_length_sq(arrow.direction) > 0.0))
        return;
    const spectra::vec3 direction = spectra::vec3_normalize(arrow.direction);
    const spectra::quat rotation  = rotation_from_z(direction);

    if (arrow.shaft_length > 0.0)
    {
        const spectra::Transform shaft{arrow.origin + direction * (arrow.shaft_length * 0.5),
                                       rotation};
        add_builtin(SceneBuiltinMesh::Cylinder,
                    entity.transform.compose(shaft),
                    {arrow.shaft_width, arrow.shaft_width, arrow.shaft_length},
                    color,
                    selected,
                    distance);
    }
    if (arrow.head_length > 0.0)
    {
        const spectra::Transform head{
            arrow.origin + direction * (arrow.shaft_length + arrow.head_length * 0.5),
            rotation};
        add_builtin(SceneBuiltinMesh::Cone,
                    entity.transform.compose(head),
                    {arrow.head_width, arrow.head_width, arrow.head_length},
                    color,
                    selected,
                    distance);
    }
}

void SceneDrawList::add_entity(const SceneEntity&   entity,
                               bool                 selected,
                               const spectra::vec3& camera_position)
{
    if (entity.color.a <= 0.0f)
        return;

    const double distance = spectra::vec3_length_sq(entity.transform.translation - camera_position);
    const bool   color_blends = entity.color.a < kOpaqueAlpha;

    if (entity.instances.has_value())
    {
        const auto& source = *entity.instances;
        if (source.data && !source.data->instances.empty())
        {
            const auto& items = source.data->instances;
            SceneDraw   draw;
            draw.kind    = SceneDraw::Kind::Mesh;
            draw.builtin = builtin_mesh(entity.primitive);
            if (draw.builtin == SceneBuiltinMesh::Sphere && items.size() > kMaxFineSpheres)
                draw.builtin = SceneBuiltinMesh::SphereCoarse;
            draw.pc = push_constants(matrix_rows(entity.transform), entity.color, 0, 0, selected);
            draw.count = static_cast<uint32_t>(items.size());
            if (items.size() <= kMaxPackedInstances)
            {
                draw.first = static_cast<uint32_t>(instances_.size());
                instances_.insert(instances_.end(), items.begin(), items.end());
            }
            else
            {
                draw.instances = source.data.get();
                draw.data_id   = source.id;
            }
            add_draw(draw, color_blends || source.data->transparent, distance);
        }
    }
    else if (entity.primitive != ScenePrimitive::None)
    {
        add_builtin(builtin_mesh(entity.primitive),
                    entity.transform,
                    entity.scale,
                    entity.color,
                    selected,
                    distance);
    }

    if (entity.arrow.has_value())
        add_arrow(entity, *entity.arrow, entity.color, selected, distance);

    if (entity.axes.has_value() && entity.axes->length > 0.0)
    {
        const double length = entity.axes->length;
        SceneArrow   axis;
        axis.shaft_length = length * 0.8;
        axis.head_length  = length * 0.2;
        axis.shaft_width  = length * 0.05;
        axis.head_width   = length * 0.13;

        axis.direction = {1.0, 0.0, 0.0};
        add_arrow(entity, axis, {0.9f, 0.2f, 0.2f, 1.0f}, selected, distance);
        axis.direction = {0.0, 1.0, 0.0};
        add_arrow(entity, axis, {0.2f, 0.8f, 0.3f, 1.0f}, selected, distance);
        axis.direction = {0.0, 0.0, 1.0};
        add_arrow(entity, axis, {0.3f, 0.5f, 0.9f, 1.0f}, selected, distance);
    }

    if (entity.mesh.has_value() && entity.mesh->data && !entity.mesh->data->indices.empty())
    {
        const SceneMeshData& mesh = *entity.mesh->data;
        SceneDraw            draw;
        draw.kind = SceneDraw::Kind::Mesh;
        draw.pc   = push_constants(matrix_rows(entity.transform, entity.scale),
                                 entity.color,
                                 0,
                                 0,
                                 selected);
        if (mesh.vertices.size() <= kMaxPackedVertices
            && mesh.indices.size() <= kMaxPackedVertices * 3)
        {
            draw.first_index   = static_cast<uint32_t>(indices_.size());
            draw.index_count   = static_cast<uint32_t>(mesh.indices.size());
            draw.vertex_offset = static_cast<int32_t>(vertices_.size());
            vertices_.insert(vertices_.end(), mesh.vertices.begin(), mesh.vertices.end());
            indices_.insert(indices_.end(), mesh.indices.begin(), mesh.indices.end());
        }
        else
        {
            draw.mesh        = &mesh;
            draw.mesh_id     = entity.mesh->id;
            draw.index_count = static_cast<uint32_t>(mesh.indices.size());
        }
        // The transform is in the push constants: one identity, white instance.
        draw.first = static_cast<uint32_t>(instances_.size());
        draw.count = 1;
        instances_.emplace_back();
        add_draw(draw, color_blends || mesh.transparent, distance);
    }

    if (entity.point_set.has_value() && entity.point_set->point_count() > 0)
    {
        const auto& source = *entity.point_set;
        SceneDraw   draw;
        draw.kind      = SceneDraw::Kind::Points;
        uint32_t flags = 0;
        if (source.per_point_color)
            flags |= spectra::SceneDrawPerPointColor;
        if (source.size_in_metres)
            flags |= spectra::SceneDrawSizeInMetres;
        draw.pc = push_constants(matrix_rows(entity.transform), entity.color, flags, 0, selected);
        draw.pc.point_size = source.point_size;
        draw.count         = static_cast<uint32_t>(source.data->points.size());
        if (source.data->points.size() <= kMaxPackedPoints)
        {
            draw.first = static_cast<uint32_t>(points_.size());
            points_.insert(points_.end(), source.data->points.begin(), source.data->points.end());
        }
        else
        {
            draw.points  = source.data.get();
            draw.data_id = source.id;
        }
        add_draw(draw,
                 color_blends || (source.per_point_color && source.data->transparent),
                 distance);
    }

    if (entity.polyline.has_value() && entity.polyline->point_count() >= 2)
    {
        const auto& source = *entity.polyline;
        const bool  blends = color_blends || (source.per_point_color && source.data->transparent);
        SceneDraw   draw;
        draw.kind  = SceneDraw::Kind::Line;
        draw.count = static_cast<uint32_t>(source.data->points.size());
        if (source.data->points.size() <= kMaxPackedLine)
        {
            draw.first = static_cast<uint32_t>(points_.size());
            points_.insert(points_.end(), source.data->points.begin(), source.data->points.end());
        }
        else
        {
            draw.points  = source.data.get();
            draw.data_id = source.id;
        }
        uint32_t flags = 0;
        if (source.per_point_color)
            flags |= spectra::SceneDrawPerPointColor;
        if (source.width_in_metres)
            flags |= spectra::SceneDrawSizeInMetres;
        if (source.segments)
            flags |= spectra::SceneDrawSegments;
        if (blends)
            flags |= spectra::SceneDrawButtCaps;
        draw.pc            = push_constants(matrix_rows(entity.transform),
                                 entity.color,
                                 flags,
                                 draw.first,
                                 selected);
        draw.pc.line_width = source.width;
        add_draw(draw, blends, distance);
    }

    if (entity.image.has_value() && entity.image->data && entity.image->data->width > 0
        && entity.image->data->height > 0)
    {
        SceneDraw draw;
        draw.kind     = SceneDraw::Kind::Image;
        draw.image_id = entity.image->id;
        draw.pc       = push_constants(matrix_rows(entity.transform, entity.scale),
                                 entity.color,
                                 entity.image->flip_v ? spectra::SceneDrawFlipV : 0u,
                                 0,
                                 false);
        images_.push_back({entity.image->id, entity.image->data});
        // Pixels may have any alpha, so images always go with the blended draws.
        add_draw(draw, true, distance);
    }
}

}   // namespace spectra::adapters::ros2
