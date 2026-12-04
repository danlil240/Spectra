#include "scene/scene_manager.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace spectra::adapters::ros2
{

namespace
{
bool ray_intersects_aabb(const spectra::Ray& ray, const SceneBounds& bounds, double& t_out)
{
    if (!bounds.valid)
        return false;

    double t_min = 0.0;
    double t_max = std::numeric_limits<double>::infinity();

    for (int axis = 0; axis < 3; ++axis)
    {
        const double origin    = ray.origin[axis];
        const double direction = ray.direction[axis];
        const double slab_min  = bounds.min[axis];
        const double slab_max  = bounds.max[axis];

        if (std::abs(direction) < 1e-12)
        {
            if (origin < slab_min || origin > slab_max)
                return false;
            continue;
        }

        double t1 = (slab_min - origin) / direction;
        double t2 = (slab_max - origin) / direction;
        if (t1 > t2)
            std::swap(t1, t2);

        t_min = std::max(t_min, t1);
        t_max = std::min(t_max, t2);
        if (t_min > t_max)
            return false;
    }

    t_out = t_min;
    return true;
}
}   // namespace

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

std::optional<size_t> SceneManager::pick(const spectra::Ray& ray) const
{
    std::optional<size_t> best_index;
    double                best_t = std::numeric_limits<double>::infinity();

    for (size_t i = 0; i < entities_.size(); ++i)
    {
        SceneBounds bounds = scene_entity_bounds(entities_[i]);
        bounds.expand(0.05);   // thin and flat things stay clickable
        double t = 0.0;
        if (!ray_intersects_aabb(ray, bounds, t))
            continue;
        if (t < best_t)
        {
            best_t     = t;
            best_index = i;
        }
    }

    return best_index;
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
