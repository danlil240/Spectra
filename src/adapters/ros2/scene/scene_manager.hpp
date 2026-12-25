#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

#include "scene/scene_geometry.hpp"

namespace spectra::adapters::ros2
{

struct SceneProperty
{
    std::string key;
    std::string value;
};

// Built-in meshes, one unit across and centred on the origin.  Cylinder and
// cone stand along Z (the cone's tip at +Z), as in ROS markers and URDF.
enum class ScenePrimitive : uint8_t
{
    None,
    Cube,
    Sphere,
    Cylinder,
    Cone,
};

// A connected line, or with `segments` independent point pairs.
struct ScenePolyline
{
    SceneResourceId                       id;
    std::shared_ptr<const ScenePointData> data;
    float                                 width{2.5f};   // pixels, or metres
    bool                                  width_in_metres{false};
    bool                                  segments{false};
    bool per_point_color{false};   // multiply the entity colour by the points' rgba

    size_t point_count() const { return data ? data->points.size() : 0; }
};

// A solid arrow: a cylinder followed by a cone, in metres.  The tip is
// shaft_length + head_length away from the origin.
struct SceneArrow
{
    spectra::vec3 origin{};
    spectra::vec3 direction{1.0, 0.0, 0.0};
    double        shaft_length{1.0};
    double        shaft_width{0.05};
    double        head_length{0.2};
    double        head_width{0.15};
};

// Red, green and blue arrows along X, Y and Z.
struct SceneAxes
{
    double length{0.25};
};

struct SceneBillboard
{
    double width{1.0};
    double height{1.0};
};

struct ScenePointSet
{
    SceneResourceId                       id;
    std::shared_ptr<const ScenePointData> data;
    float                                 point_size{3.0f};   // pixels, or metres
    bool                                  size_in_metres{false};
    bool per_point_color{false};   // multiply the entity colour by the points' rgba

    size_t point_count() const { return data ? data->points.size() : 0; }
};

// Many copies of the entity's primitive, each with its own transform and colour.
struct SceneInstances
{
    SceneResourceId                          id;
    std::shared_ptr<const SceneInstanceData> data;
};

// A triangle mesh, scaled by the entity's scale and multiplied by its colour.
struct SceneMesh
{
    SceneResourceId                      id;
    std::shared_ptr<const SceneMeshData> data;
};

// A textured rectangle in the XY plane, entity scale wide and high, centred on
// the entity's origin.  Row 0 is at +Y, or at -Y with flip_v.
struct SceneImage
{
    SceneResourceId                       id;
    std::shared_ptr<const SceneImageData> data;
    bool                                  flip_v{false};
};

// One thing in the scene.  Drawn are the members that are set: the primitive
// (through `instances` when present), arrow, axes, polyline, point_set, mesh,
// image and text.  `color` applies to all of them except axes and is
// white for "as in the data".  `scale` applies to the primitive, the mesh and
// the image only.  `properties` is text for the inspector; nothing is drawn
// from it.
struct SceneEntity
{
    std::string                   type{};
    std::string                   label{};
    std::string                   display_name{};
    std::string                   topic{};
    std::string                   frame_id{};
    spectra::Transform            transform{};
    spectra::vec3                 scale{1.0, 1.0, 1.0};
    uint64_t                      stamp_ns{0};
    spectra::Color                color{1.0f, 1.0f, 1.0f, 1.0f};
    ScenePrimitive                primitive{ScenePrimitive::None};
    std::string                   text{};   // label drawn above the origin
    std::optional<ScenePolyline>  polyline{};
    std::optional<SceneArrow>     arrow{};
    std::optional<SceneAxes>      axes{};
    std::optional<SceneBillboard> billboard{};
    std::optional<ScenePointSet>  point_set{};
    std::optional<SceneInstances> instances{};
    std::optional<SceneMesh>      mesh{};
    std::optional<SceneImage>     image{};
    std::vector<SceneProperty>    properties{};
};

// World-space box around what an entity draws.  Uses the bounds stored with
// the geometry, so the cost does not depend on the number of points.
SceneBounds scene_entity_bounds(const SceneEntity& entity);

// The size of a screen pixel at a distance from the eye, in metres.
struct ScenePixel
{
    double base{0.01};
    double per_metre{0.0};   // 0 without perspective

    double at(double distance) const { return base + per_metre * distance; }
};

class SceneManager
{
   public:
    // Read-only list of the submitted entities.
    class EntityList
    {
       public:
        using Storage = std::vector<std::shared_ptr<const SceneEntity>>;

        class Iterator
        {
           public:
            using iterator_category = std::forward_iterator_tag;
            using value_type        = SceneEntity;
            using difference_type   = std::ptrdiff_t;
            using pointer           = const SceneEntity*;
            using reference         = const SceneEntity&;

            Iterator() = default;
            explicit Iterator(Storage::const_iterator it) : it_(it) {}

            reference operator*() const { return **it_; }
            pointer   operator->() const { return it_->get(); }
            Iterator& operator++()
            {
                ++it_;
                return *this;
            }
            Iterator operator++(int)
            {
                Iterator old = *this;
                ++it_;
                return old;
            }
            bool operator==(const Iterator&) const = default;

           private:
            Storage::const_iterator it_;
        };

        size_t             size() const { return storage_.size(); }
        bool               empty() const { return storage_.empty(); }
        const SceneEntity& operator[](size_t index) const { return *storage_[index]; }
        const SceneEntity& front() const { return *storage_.front(); }
        const SceneEntity& back() const { return *storage_.back(); }
        Iterator           begin() const { return Iterator(storage_.begin()); }
        Iterator           end() const { return Iterator(storage_.end()); }

       private:
        friend class SceneManager;
        Storage storage_;
    };

    void clear();

    // Submit an entity for this frame.  A display that keeps its entity between
    // frames passes the shared_ptr, which costs no copy; it may change the
    // entity again once the scene has been cleared.
    size_t add_entity(SceneEntity entity);
    size_t add_entity(std::shared_ptr<const SceneEntity> entity);

    size_t            entity_count() const { return entities_.size(); }
    const EntityList& entities() const { return entities_; }
    // The entity that is drawn where the ray, whose direction is a unit vector, meets the
    // scene.  Lines, points and tiny things count from a few pixels away; a map or the grid
    // only where nothing lies on it.
    std::optional<size_t> pick(const spectra::Ray& ray, const ScenePixel& pixel = {}) const;
    void                  set_selected_index(std::optional<size_t> index);
    void                  clear_selection();
    std::optional<size_t> selected_index() const { return selected_index_; }
    const SceneEntity*    selected_entity() const;

   private:
    // What identifies an entity across frames.
    struct SelectionKey
    {
        std::string type;
        std::string display_name;
        std::string topic;
        std::string frame_id;
        std::string label;

        bool matches(const SceneEntity& entity) const;
    };

    EntityList                  entities_;
    std::optional<size_t>       selected_index_;
    std::optional<SelectionKey> selected_key_;
};

// The box to fit the view to: of all but the grid, or of the grid when there is nothing else.
SceneBounds scene_content_bounds(const SceneManager::EntityList& entities);

}   // namespace spectra::adapters::ros2
