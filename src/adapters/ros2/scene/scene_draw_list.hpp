#pragma once

// Turns the scene's entities into an ordered list of draws.  Pure CPU work with
// no backend calls, so batching, packing and ordering can be unit tested.
//
// Large geometry is referenced by its SceneResourceId and stays in its own GPU
// buffer.  Small geometry (a marker of a few points, the transform of a
// primitive) would waste one buffer each, and drivers limit the number of
// allocations, so it is packed into four arrays that are uploaded once a frame.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <spectra/math3d.hpp>

#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

enum class SceneBuiltinMesh : uint8_t
{
    Cube,
    Sphere,
    SphereCoarse,   // for batches of many spheres
    Cylinder,
    Cone,
    Count,
};

struct SceneDraw
{
    enum class Kind : uint8_t
    {
        Mesh,
        Points,
        Line,
        Image,
    };

    Kind                         kind{Kind::Mesh};
    spectra::SeriesPushConstants pc{};

    // Kind::Mesh geometry: a retained mesh, a packed one (index_count > 0), or
    // a built-in one.
    const SceneMeshData* mesh{nullptr};
    SceneResourceId      mesh_id;
    uint32_t             first_index{0};
    uint32_t             index_count{0};
    int32_t              vertex_offset{0};
    SceneBuiltinMesh     builtin{SceneBuiltinMesh::Cube};

    // Points, line vertices or mesh instances: retained data, or the range
    // [first, first + count) of the packed points / instances.
    const ScenePointData*    points{nullptr};
    const SceneInstanceData* instances{nullptr};
    SceneResourceId          data_id;
    uint32_t                 first{0};
    uint32_t                 count{0};

    // Kind::Image
    SceneResourceId image_id;
};

struct SceneImageRequest
{
    SceneResourceId                       id;
    std::shared_ptr<const SceneImageData> data;
};

class SceneDrawList
{
   public:
    // Geometry up to these sizes is packed instead of retained.
    static constexpr size_t kMaxPackedPoints    = 64;    // point sets
    static constexpr size_t kMaxPackedLine      = 512;   // polylines
    static constexpr size_t kMaxPackedVertices  = 512;
    static constexpr size_t kMaxPackedInstances = 256;
    // Batches with more spheres than this use the coarse mesh.
    static constexpr size_t kMaxFineSpheres = 256;

    // The entities must outlive the use of the list: it points into them.
    void build(const SceneManager::EntityList& entities,
               std::optional<size_t>           selected,
               const spectra::vec3&            camera_position);

    // Opaque draws, then blended draws ordered back to front, maps by the side of them that
    // is seen.
    const std::vector<SceneDraw>& opaque() const { return opaque_; }
    const std::vector<SceneDraw>& transparent() const { return transparent_; }

    const std::vector<spectra::ScenePointGpu>&    packed_points() const { return points_; }
    const std::vector<spectra::SceneInstanceGpu>& packed_instances() const { return instances_; }
    const std::vector<spectra::SceneMeshVertex>&  packed_vertices() const { return vertices_; }
    const std::vector<uint32_t>&                  packed_indices() const { return indices_; }
    const std::vector<SceneImageRequest>&         images() const { return images_; }

   private:
    struct Blended
    {
        double                    distance{0.0};
        size_t                    order{0};
        double                    height{0.0};
        bool                      map{false};            // a picture that lies flat
        size_t                    slot{0};               // the maps it is drawn after
        bool                      has_instance{false};   // `instance` is still to be packed
        SceneDraw                 draw;
        spectra::SceneInstanceGpu instance;
    };

    void add_entity(const SceneEntity& entity, bool selected, const spectra::vec3& camera_position);
    // One copy of a built-in mesh.
    void add_builtin(SceneBuiltinMesh          mesh,
                     const spectra::Transform& transform,
                     const spectra::vec3&      scale,
                     const spectra::Color&     color,
                     bool                      selected,
                     double                    distance);
    void add_arrow(const SceneEntity&    entity,
                   const SceneArrow&     arrow,
                   const spectra::Color& color,
                   bool                  selected,
                   double                distance);
    void add_draw(const SceneDraw& draw, bool transparent, double distance);
    void sort_blended(double eye_height);

    std::vector<SceneDraw>                 opaque_;
    std::vector<SceneDraw>                 transparent_;
    std::vector<Blended>                   blended_;
    std::vector<spectra::ScenePointGpu>    points_;
    std::vector<spectra::SceneInstanceGpu> instances_;
    std::vector<spectra::SceneMeshVertex>  vertices_;
    std::vector<uint32_t>                  indices_;
    std::vector<SceneImageRequest>         images_;
    // Opaque built-in meshes, collected per mesh and drawn with one call each.
    std::array<std::vector<spectra::SceneInstanceGpu>, static_cast<size_t>(SceneBuiltinMesh::Count)>
        batches_;
};

}   // namespace spectra::adapters::ros2
