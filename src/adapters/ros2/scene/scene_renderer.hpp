#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "render/backend.hpp"
#include "scene/scene_draw_list.hpp"
#include "scene/scene_gpu_cache.hpp"

namespace spectra
{
class Camera;
class Renderer;
struct Rect;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class SceneManager;

// Draws the SceneManager's entities with the backend's scene pipelines
// (Marker3D, PointCloud, SceneLine3D, Image3D).
//
// All draws of a frame share one frame UBO: transforms travel in push constants
// or in instance data.  Geometry is uploaded through a SceneBufferCache, so an
// unchanged point cloud costs a draw call and nothing else.
class SceneRenderer
{
   public:
    // Frames without render() after which the GPU buffers are freed.
    static constexpr uint32_t kIdleFramesBeforeRelease = 120;

    // Draws the scene and its labels.  Call inside the render pass.
    // `background_rgba` fills the viewport first (skipped when alpha is 0).
    // `images` provides the textures of image entities.
    void render(Renderer&                   renderer,
                SceneManager&               scene,
                const Camera&               camera,
                const Rect&                 viewport,
                const std::array<float, 4>& background_rgba,
                SceneImageStore&            images);

    // The part of render() without labels.  Calls images.sync().  Lines and points
    // are drawn `stroke_scale` times as thick (Renderer::stroke_scale()).
    void render_geometry(Backend&                    backend,
                         const SceneManager&         scene,
                         const Camera&               camera,
                         const Rect&                 viewport,
                         const std::array<float, 4>& background_rgba,
                         SceneImageStore&            images,
                         float                       stroke_scale = 1.0f);

    // Call instead of render() in frames that do not show the scene.
    void idle(Backend& backend);

    // Destroys every pipeline and buffer this renderer made (the backend
    // defers the destruction until no frame in flight uses them).  Safe to
    // call twice; a later render() makes them again.
    void release(Backend& backend);

    const SceneBufferCache& buffers() const { return buffers_; }

   private:
    // False while a buffer every scene needs could not be created.
    bool ensure_pipelines(Backend& backend);
    void create_pipelines(Backend& backend);
    void render_background(Backend&                    backend,
                           const Rect&                 viewport,
                           const std::array<float, 4>& background_rgba);
    void upload_packed(Backend& backend);
    void draw(Backend& backend, const SceneDraw& draw, bool transparent, SceneImageStore& images);

    struct BuiltinRange
    {
        uint32_t first_index{0};
        uint32_t index_count{0};
        int32_t  vertex_offset{0};
    };

    PipelineHandle marker_pipeline_;
    PipelineHandle marker_transparent_pipeline_;
    PipelineHandle points_pipeline_;
    PipelineHandle points_transparent_pipeline_;
    PipelineHandle line_pipeline_;
    PipelineHandle line_transparent_pipeline_;
    PipelineHandle image_pipeline_;
    PipelineHandle overlay_pipeline_;
    BufferHandle   frame_ubo_;
    BufferHandle   background_vbo_;
    BufferHandle   image_quad_vbo_;
    bool           pipelines_ready_{false};

    // All built-in meshes in one vertex and one index buffer.
    BufferHandle                                                           builtin_vbo_;
    BufferHandle                                                           builtin_ibo_;
    std::array<BuiltinRange, static_cast<size_t>(SceneBuiltinMesh::Count)> builtin_ranges_{};

    SceneDrawList    draw_list_;
    SceneBufferCache buffers_;
    uint32_t         idle_frames_{0};

    // Buffers of the draw list's packed arrays: rewritten every frame, so they
    // go through the cache with the frame number as generation.
    uint64_t     frame_{0};
    uint64_t     packed_points_key_{next_scene_key()};
    uint64_t     packed_instances_key_{next_scene_key()};
    uint64_t     packed_mesh_key_{next_scene_key()};
    BufferHandle packed_points_;
    BufferHandle packed_instances_;
    BufferHandle packed_vertices_;
    BufferHandle packed_indices_;

    // Bindings of the last draw, to skip redundant ones.
    struct Bound
    {
        uint64_t pipeline{0};
        uint64_t storage{0};
        uint64_t vertices{0};
        uint64_t indices{0};
    };
    void  bind_pipeline(Backend& backend, PipelineHandle pipeline);
    void  bind_storage(Backend& backend, BufferHandle buffer);
    void  bind_vertices(Backend& backend, BufferHandle buffer);
    void  bind_indices(Backend& backend, BufferHandle buffer);
    Bound bound_;
};

}   // namespace spectra::adapters::ros2
