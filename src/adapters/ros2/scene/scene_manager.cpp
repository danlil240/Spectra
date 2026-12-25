#include "scene/scene_manager.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "scene/scene_pick.hpp"

namespace spectra::adapters::ros2
{

SceneBounds scene_entity_bounds(const SceneEntity& entity)
{
    SceneBounds bounds;

    SceneBounds unit;
    unit.include({-0.5, -0.5, -0.5});
    unit.include({0.5, 0.5, 0.5});

    if (entity.instances.has_value())
    {
        if (entity.instances->data)
            bounds.include(entity.instances->data->bounds.transformed(entity.transform));
    }
    else if (entity.primitive != ScenePrimitive::None)
    {
        bounds.include(unit.transformed(entity.transform, entity.scale));
    }

    if (entity.mesh.has_value() && entity.mesh->data)
        bounds.include(entity.mesh->data->bounds.transformed(entity.transform, entity.scale));
    if (entity.polyline.has_value() && entity.polyline->data)
        bounds.include(entity.polyline->data->bounds.transformed(entity.transform));
    if (entity.point_set.has_value() && entity.point_set->data)
        bounds.include(entity.point_set->data->bounds.transformed(entity.transform));

    if (entity.arrow.has_value())
    {
        const auto&         arrow     = *entity.arrow;
        const spectra::vec3 direction = spectra::vec3_normalize(arrow.direction);
        const spectra::vec3 tip =
            arrow.origin + direction * (arrow.shaft_length + arrow.head_length);
        SceneBounds box;
        box.include(entity.transform.transform_point(arrow.origin));
        box.include(entity.transform.transform_point(tip));
        box.expand(std::max(arrow.shaft_width, arrow.head_width) * 0.5);
        bounds.include(box);
    }

    if (entity.axes.has_value())
    {
        SceneBounds box;
        box.include({0.0, 0.0, 0.0});
        box.include({entity.axes->length, entity.axes->length, entity.axes->length});
        bounds.include(box.transformed(entity.transform));
    }

    if (entity.image.has_value())
    {
        SceneBounds box;
        box.include({-0.5, -0.5, 0.0});
        box.include({0.5, 0.5, 0.0});
        bounds.include(box.transformed(entity.transform, entity.scale));
    }
    else if (entity.billboard.has_value())
    {
        SceneBounds box;
        box.include({-entity.billboard->width * 0.5, -entity.billboard->height * 0.5, 0.0});
        box.include({entity.billboard->width * 0.5, entity.billboard->height * 0.5, 0.0});
        bounds.include(box.transformed(entity.transform));
    }

    // Labels and entities without geometry are still somewhere.
    if (!bounds.valid)
        bounds.include(entity.transform.translation);
    return bounds;
}

SceneBounds scene_content_bounds(const SceneManager::EntityList& entities)
{
    SceneBounds content;
    SceneBounds grid;
    for (const auto& entity : entities)
        (entity.type == "grid" ? grid : content).include(scene_entity_bounds(entity));
    return content.valid ? content : grid;
}

bool SceneManager::SelectionKey::matches(const SceneEntity& entity) const
{
    return entity.label == label && entity.type == type && entity.topic == topic
           && entity.frame_id == frame_id && entity.display_name == display_name;
}

void SceneManager::clear()
{
    entities_.storage_.clear();
    selected_index_.reset();
}

size_t SceneManager::add_entity(SceneEntity entity)
{
    return add_entity(std::make_shared<const SceneEntity>(std::move(entity)));
}

size_t SceneManager::add_entity(std::shared_ptr<const SceneEntity> entity)
{
    const size_t index = entities_.size();
    if (!entity)
        return index;
    if (selected_key_.has_value() && selected_key_->matches(*entity))
        selected_index_ = index;
    entities_.storage_.push_back(std::move(entity));
    return index;
}

std::optional<size_t> SceneManager::pick(const spectra::Ray& ray, const ScenePixel& pixel) const
{
    using Kind = ScenePickHit::Kind;

    std::vector<std::pair<size_t, ScenePickHit>> hits;
    double                                       map = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < entities_.size(); ++i)
    {
        if (const auto hit = pick_scene_entity(entities_[i], ray, pixel))
        {
            hits.emplace_back(i, *hit);
            if (hit->kind == Kind::Map)
                map = std::min(map, hit->distance);
        }
    }
    // What lies on a map is as far away as the map, or a little farther when the ray comes
    // in flat; what is under it is not seen.
    std::erase_if(hits,
                  [&](const auto& item)
                  {
                      const double at = item.second.distance;
                      return item.second.kind < Kind::Map && at > map + 0.05 + 25.0 * pixel.at(at);
                  });

    const auto best = std::min_element(hits.begin(),
                                       hits.end(),
                                       [](const auto& a, const auto& b)
                                       {
                                           return a.second.kind != b.second.kind
                                                      ? a.second.kind < b.second.kind
                                                      : a.second.distance < b.second.distance;
                                       });
    return best != hits.end() ? std::optional<size_t>(best->first) : std::nullopt;
}

void SceneManager::set_selected_index(std::optional<size_t> index)
{
    if (!index.has_value())
    {
        clear_selection();
        return;
    }
    if (*index >= entities_.size())
        return;
    const SceneEntity& entity = entities_[*index];
    selected_index_           = index;
    selected_key_ =
        SelectionKey{entity.type, entity.display_name, entity.topic, entity.frame_id, entity.label};
}

void SceneManager::clear_selection()
{
    selected_index_.reset();
    selected_key_.reset();
}

const SceneEntity* SceneManager::selected_entity() const
{
    if (!selected_index_.has_value() || *selected_index_ >= entities_.size())
        return nullptr;
    return &entities_[*selected_index_];
}

}   // namespace spectra::adapters::ros2
