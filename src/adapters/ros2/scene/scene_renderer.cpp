#include "scene/scene_renderer.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include <spectra/camera.hpp>
#include <spectra/math3d.hpp>
#include <spectra/series.hpp>

#include "render/pixel_scale.hpp"
#include "render/renderer.hpp"
#include "render/text_renderer.hpp"
#include "scene/mesh_primitives.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

namespace
{
// Appends a generated mesh.  The generators build cylinders and cones along Y;
// the scene has them along Z.
void append_builtin(const PrimitiveMesh&                   mesh,
                    bool                                   y_to_z,
                    std::vector<spectra::SceneMeshVertex>& vertices,
                    std::vector<uint32_t>&                 indices)
{
    for (size_t v = 0; v < mesh.vertex_count(); ++v)
    {
        const float*             in = mesh.vertices.data() + v * 6;
        spectra::SceneMeshVertex out;
        for (size_t axis = 0; axis < 3; ++axis)
        {
            out.position[axis] = in[axis];
            out.normal[axis]   = in[3 + axis];
        }
        if (y_to_z)   // quarter turn about X
        {
            out.position[1] = -in[2];
            out.position[2] = in[1];
            out.normal[1]   = -in[5];
            out.normal[2]   = in[4];
        }
        vertices.push_back(out);
    }
    indices.insert(indices.end(), mesh.indices.begin(), mesh.indices.end());
}

void set_region(Backend& backend, const Rect& viewport)
{
    backend.set_viewport(viewport.x, viewport.y, viewport.w, viewport.h);
    backend.set_scissor(static_cast<int32_t>(viewport.x),
                        static_cast<int32_t>(viewport.y),
                        static_cast<uint32_t>(viewport.w),
                        static_cast<uint32_t>(viewport.h));
}

// The place for a label: moved up over those already placed, a few lines at most.
float free_label_top(std::vector<Rect>& placed, Rect label)
{
    constexpr int    kMaxLines  = 6;
    constexpr size_t kMaxLabels = 200;   // more than anyone reads
    const float      wanted     = label.y;
    if (placed.size() >= kMaxLabels)
        return wanted;
    const auto covers = [&](const Rect& other)
    {
        return label.x < other.x + other.w && other.x < label.x + label.w
               && label.y < other.y + other.h && other.y < label.y + label.h;
    };
    auto hit = std::find_if(placed.begin(), placed.end(), covers);
    for (int line = 0; line < kMaxLines && hit != placed.end(); ++line)
    {
        label.y = hit->y - label.h;
        hit     = std::find_if(placed.begin(), placed.end(), covers);
    }
    if (hit != placed.end())
        label.y = wanted;
    placed.push_back(label);
    return label.y;
}
}   // namespace

void SceneRenderer::create_pipelines(Backend& backend)
{
    marker_pipeline_             = backend.create_pipeline(PipelineType::Marker3D);
    marker_transparent_pipeline_ = backend.create_pipeline(PipelineType::Marker3D_Transparent);
    points_pipeline_             = backend.create_pipeline(PipelineType::PointCloud);
    points_transparent_pipeline_ = backend.create_pipeline(PipelineType::PointCloud_Transparent);
    line_pipeline_               = backend.create_pipeline(PipelineType::SceneLine3D);
    line_transparent_pipeline_   = backend.create_pipeline(PipelineType::SceneLine3D_Transparent);
    image_pipeline_              = backend.create_pipeline(PipelineType::Image3D);
    overlay_pipeline_            = backend.create_pipeline(PipelineType::Overlay);
    pipelines_ready_             = true;
}

bool SceneRenderer::ensure_pipelines(Backend& backend)
{
    const auto have_buffers = [&]
    { return frame_ubo_ && background_vbo_ && image_quad_vbo_ && builtin_vbo_ && builtin_ibo_; };
    if (pipelines_ready_ && have_buffers())
        return true;
    if (!pipelines_ready_)
        create_pipelines(backend);

    // Static geometry, written once before anything draws it.  What the GPU had
    // no memory for is tried again in the next frame.
    const auto create = [&](BufferHandle& buffer, BufferUsage usage, const void* data, size_t bytes)
    {
        if (buffer)
            return;
        buffer = backend.create_buffer(usage, bytes);
        if (buffer && data != nullptr)
            backend.upload_buffer(buffer, data, bytes);
    };
    create(frame_ubo_, BufferUsage::Uniform, nullptr, sizeof(FrameUBO));

    const float
        background[12]{0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
    create(background_vbo_, BufferUsage::Vertex, background, sizeof(background));

    // {x, y, z, u, v}; row 0 of the image is at +Y.
    const float quad[30]{-0.5f, -0.5f, 0.0f, 0.0f, 1.0f, 0.5f,  -0.5f, 0.0f, 1.0f, 1.0f,
                         0.5f,  0.5f,  0.0f, 1.0f, 0.0f, -0.5f, -0.5f, 0.0f, 0.0f, 1.0f,
                         0.5f,  0.5f,  0.0f, 1.0f, 0.0f, -0.5f, 0.5f,  0.0f, 0.0f, 0.0f};
    create(image_quad_vbo_, BufferUsage::Vertex, quad, sizeof(quad));

    std::vector<spectra::SceneMeshVertex> vertices;
    std::vector<uint32_t>                 indices;
    for (size_t i = 0; i < builtin_ranges_.size(); ++i)
    {
        BuiltinRange& range = builtin_ranges_[i];
        range.first_index   = static_cast<uint32_t>(indices.size());
        range.vertex_offset = static_cast<int32_t>(vertices.size());
        switch (static_cast<SceneBuiltinMesh>(i))
        {
            case SceneBuiltinMesh::Cube:
                append_builtin(generate_cube(), false, vertices, indices);
                break;
            case SceneBuiltinMesh::Sphere:
                append_builtin(generate_sphere(16, 24), true, vertices, indices);
                break;
            case SceneBuiltinMesh::SphereCoarse:
                append_builtin(generate_sphere(6, 10), true, vertices, indices);
                break;
            case SceneBuiltinMesh::Cylinder:
                append_builtin(generate_cylinder(24), true, vertices, indices);
                break;
            case SceneBuiltinMesh::Cone:
                append_builtin(generate_cone(24), true, vertices, indices);
                break;
            case SceneBuiltinMesh::Count:
                break;
        }
        range.index_count = static_cast<uint32_t>(indices.size()) - range.first_index;
    }
    create(builtin_vbo_,
           BufferUsage::Vertex,
           vertices.data(),
           vertices.size() * sizeof(spectra::SceneMeshVertex));
    create(builtin_ibo_, BufferUsage::Index, indices.data(), indices.size() * sizeof(uint32_t));
    return have_buffers();
}

void SceneRenderer::render_background(Backend&                    backend,
                                      const Rect&                 viewport,
                                      const std::array<float, 4>& background_rgba)
{
    if (!overlay_pipeline_ || background_rgba[3] <= 0.0f)
        return;

    // Unit quad in viewport-local [0,1]^2, mapped onto the whole viewport.
    FrameUBO ubo{};
    ubo.projection[0]  = 2.0f;
    ubo.projection[5]  = backend.clip_y_down() ? 2.0f : -2.0f;
    ubo.projection[10] = -1.0f;
    ubo.projection[12] = -1.0f;
    ubo.projection[13] = backend.clip_y_down() ? -1.0f : 1.0f;
    ubo.projection[15] = 1.0f;
    for (int d = 0; d < 16; d += 5)   // identity view/model diagonals
    {
        ubo.view[d]  = 1.0f;
        ubo.model[d] = 1.0f;
    }
    ubo.viewport_width  = viewport.w;
    ubo.viewport_height = viewport.h;
    backend.upload_buffer(frame_ubo_, &ubo, sizeof(FrameUBO));

    bind_pipeline(backend, overlay_pipeline_);
    SeriesPushConstants pc{};
    std::copy(background_rgba.begin(), background_rgba.end(), std::begin(pc.color));
    backend.push_constants(pc);
    bind_vertices(backend, background_vbo_);
    backend.draw(6);
}

void SceneRenderer::bind_pipeline(Backend& backend, PipelineHandle pipeline)
{
    if (bound_.pipeline == pipeline.id)
        return;
    backend.bind_pipeline(pipeline);
    backend.bind_buffer(frame_ubo_, 0);
    bound_.pipeline = pipeline.id;
    bound_.storage  = 0;   // the layouts may differ in set 1
}

void SceneRenderer::bind_storage(Backend& backend, BufferHandle buffer)
{
    if (bound_.storage == buffer.id)
        return;
    backend.bind_buffer(buffer, 0);
    bound_.storage = buffer.id;
}

void SceneRenderer::bind_vertices(Backend& backend, BufferHandle buffer)
{
    if (bound_.vertices == buffer.id)
        return;
    backend.bind_buffer(buffer, 0);
    bound_.vertices = buffer.id;
}

void SceneRenderer::bind_indices(Backend& backend, BufferHandle buffer)
{
    if (bound_.indices == buffer.id)
        return;
    backend.bind_index_buffer(buffer);
    bound_.indices = buffer.id;
}

void SceneRenderer::upload_packed(Backend& backend)
{
    const auto upload = [&](uint64_t key, BufferUsage usage, const auto& items)
    {
        return buffers_.acquire(backend,
                                {key, frame_},
                                usage,
                                items.data(),
                                items.size() * sizeof(items[0]));
    };
    packed_points_ = upload(packed_points_key_, BufferUsage::Storage, draw_list_.packed_points());
    packed_instances_ =
        upload(packed_instances_key_, BufferUsage::Storage, draw_list_.packed_instances());
    packed_vertices_ = upload(packed_mesh_key_, BufferUsage::Vertex, draw_list_.packed_vertices());
    packed_indices_  = upload(packed_mesh_key_, BufferUsage::Index, draw_list_.packed_indices());
}

void SceneRenderer::draw(Backend&         backend,
                         const SceneDraw& draw,
                         bool             transparent,
                         SceneImageStore& images)
{
    switch (draw.kind)
    {
        case SceneDraw::Kind::Mesh:
        {
            BufferHandle vertices = builtin_vbo_;
            BufferHandle indices  = builtin_ibo_;
            BuiltinRange range    = builtin_ranges_[static_cast<size_t>(draw.builtin)];
            if (draw.mesh != nullptr)
            {
                const SceneMeshData& mesh = *draw.mesh;
                vertices                  = buffers_.acquire(backend,
                                            draw.mesh_id,
                                            BufferUsage::Vertex,
                                            mesh.vertices.data(),
                                            mesh.vertices.size() * sizeof(mesh.vertices[0]));
                indices                   = buffers_.acquire(backend,
                                           draw.mesh_id,
                                           BufferUsage::Index,
                                           mesh.indices.data(),
                                           mesh.indices.size() * sizeof(mesh.indices[0]));
                range                     = {0, draw.index_count, 0};
            }
            else if (draw.index_count > 0)
            {
                vertices = packed_vertices_;
                indices  = packed_indices_;
                range    = {draw.first_index, draw.index_count, draw.vertex_offset};
            }

            BufferHandle instances = packed_instances_;
            uint32_t     first     = draw.first;
            if (draw.instances != nullptr)
            {
                const auto& items = draw.instances->instances;
                instances         = buffers_.acquire(backend,
                                             draw.data_id,
                                             BufferUsage::Storage,
                                             items.data(),
                                             items.size() * sizeof(items[0]));
                first             = 0;
            }
            if (!vertices || !indices || !instances)
                return;

            bind_pipeline(backend, transparent ? marker_transparent_pipeline_ : marker_pipeline_);
            bind_storage(backend, instances);
            bind_vertices(backend, vertices);
            bind_indices(backend, indices);
            backend.push_constants(draw.pc);
            backend.draw_indexed_instanced(range.index_count,
                                           draw.count,
                                           range.first_index,
                                           range.vertex_offset,
                                           first);
            return;
        }

        case SceneDraw::Kind::Points:
        case SceneDraw::Kind::Line:
        {
            BufferHandle points = packed_points_;
            if (draw.points != nullptr)
            {
                const auto& items = draw.points->points;
                points            = buffers_.acquire(backend,
                                          draw.data_id,
                                          BufferUsage::Storage,
                                          items.data(),
                                          items.size() * sizeof(items[0]));
            }
            if (!points)
                return;

            if (draw.kind == SceneDraw::Kind::Points)
            {
                bind_pipeline(backend,
                              transparent ? points_transparent_pipeline_ : points_pipeline_);
                bind_storage(backend, points);
                backend.push_constants(draw.pc);
                backend.draw(draw.count, draw.first);
                return;
            }
            const bool     pairs = (draw.pc.line_style & SceneDrawSegments) != 0u;
            const uint32_t count = pairs ? draw.count / 2 : draw.count - 1;
            bind_pipeline(backend, transparent ? line_transparent_pipeline_ : line_pipeline_);
            bind_storage(backend, points);
            SeriesPushConstants pc = draw.pc;
            if (!transparent)
                pc.line_style |= SceneDrawCore;
            backend.push_constants(pc);
            backend.draw(count * 6);
            return;
        }

        case SceneDraw::Kind::Image:
        {
            const TextureHandle texture = images.texture(draw.image_id.key);
            if (!texture)
                return;
            bind_pipeline(backend, image_pipeline_);
            bind_vertices(backend, image_quad_vbo_);
            backend.bind_texture(texture, 0);
            backend.push_constants(draw.pc);
            backend.draw(6);
            return;
        }
    }
}

void SceneRenderer::render_geometry(Backend&                    backend,
                                    const SceneManager&         scene,
                                    const Camera&               camera,
                                    const Rect&                 viewport,
                                    const std::array<float, 4>& background_rgba,
                                    SceneImageStore&            images,
                                    float                       stroke_scale)
{
    idle_frames_ = 0;
    if (viewport.w < 1.0f || viewport.h < 1.0f)
    {
        images.sync(backend);
        return;
    }

    if (!ensure_pipelines(backend))
    {
        images.sync(backend);
        return;
    }
    bound_ = {};
    ++frame_;

    draw_list_.build(scene.entities(), scene.selected_index(), camera.position);
    for (const auto& request : draw_list_.images())
        images.request(request.id, request.data);
    images.sync(backend);

    set_region(backend, viewport);

    // The ImGui canvas does not paint over the GPU scene, so the scene owns
    // the viewport background (the Scene Viewport "Background" colour).
    render_background(backend, viewport, background_rgba);

    buffers_.begin_frame(backend);
    if (!draw_list_.opaque().empty() || !draw_list_.transparent().empty())
    {
        const mat4 projection = camera.projection_matrix(viewport.w / viewport.h);
        const mat4 view       = camera.view_matrix();

        FrameUBO ubo{};
        std::memcpy(ubo.projection, projection.m, sizeof(ubo.projection));
        std::memcpy(ubo.view, view.m, sizeof(ubo.view));
        for (int d = 0; d < 16; d += 5)
            ubo.model[d] = 1.0f;
        // The shaders size lines and points in these pixels.
        ubo.viewport_width  = viewport.w / stroke_scale;
        ubo.viewport_height = viewport.h / stroke_scale;
        ubo.viewport_x      = viewport.x / stroke_scale;
        ubo.viewport_y      = viewport.y / stroke_scale;
        ubo.pixel_scale     = backend.pixel_scale() * stroke_scale;
        ubo.camera_pos[0]   = static_cast<float>(camera.position.x);
        ubo.camera_pos[1]   = static_cast<float>(camera.position.y);
        ubo.camera_pos[2]   = static_cast<float>(camera.position.z);
        ubo.light_dir[0]    = 0.5f;
        ubo.light_dir[1]    = 0.7f;
        ubo.light_dir[2]    = 1.0f;
        ubo.near_plane      = camera.near_clip;
        ubo.far_plane       = camera.far_clip;
        backend.upload_buffer(frame_ubo_, &ubo, sizeof(FrameUBO));
        bound_ = {};   // the UBO upload moved to a new slot: bind it again

        upload_packed(backend);
        for (const SceneDraw& item : draw_list_.opaque())
            draw(backend, item, false, images);
        // The soft edges of opaque lines, without depth writes.
        for (const SceneDraw& item : draw_list_.opaque())
        {
            if (item.kind == SceneDraw::Kind::Line)
                draw(backend, item, true, images);
        }
        for (const SceneDraw& item : draw_list_.transparent())
            draw(backend, item, true, images);
    }
    buffers_.end_frame(backend);
}

void SceneRenderer::render(Renderer&                   renderer,
                           SceneManager&               scene,
                           const Camera&               camera,
                           const Rect&                 viewport,
                           const std::array<float, 4>& background_rgba,
                           SceneImageStore&            images)
{
    const float stroke_scale = renderer.stroke_scale();
    render_geometry(renderer.backend(),
                    scene,
                    camera,
                    viewport,
                    background_rgba,
                    images,
                    stroke_scale);

    // Depth-tested labels (TF frame names, text markers).
    auto& text_renderer = renderer.text_renderer();
    if (!text_renderer.is_initialized() || viewport.w < 1.0f || viewport.h < 1.0f)
        return;

    const mat4 vp =
        mat4_mul(camera.projection_matrix(viewport.w / viewport.h), camera.view_matrix());
    std::vector<Rect> placed;
    for (const auto& entity : scene.entities())
    {
        if (entity.text.empty() || entity.color.a <= 0.0f)
            continue;

        const vec3& world = entity.transform.translation;
        const vec4  clip  = mat4_mul_vec4(vp, {world, 1.0});
        if (clip.w <= 0.0f)
            continue;   // behind camera

        const float x = viewport.x + (clip.x / clip.w * 0.5f + 0.5f) * viewport.w;
        // The camera's projection already points clip-space Y down.
        const float y     = viewport.y + (clip.y / clip.w * 0.5f + 0.5f) * viewport.h;
        const float depth = std::clamp(static_cast<float>(clip.z / clip.w), 0.0f, 1.0f);
        if (x < viewport.x || x > viewport.x + viewport.w || y < viewport.y
            || y > viewport.y + viewport.h)
            continue;

        const auto  size = text_renderer.measure_text(entity.text, FontSize::Tick, stroke_scale);
        const float top  = free_label_top(placed,
                                          {x - size.width * 0.5f,
                                           y - 14.0f * stroke_scale - size.height,
                                           size.width,
                                           size.height});
        const auto  draw = [&](float dx, float dy, const Color& color)
        {
            text_renderer.draw_text_depth(entity.text,
                                          x + dx,
                                          top + size.height + dy,
                                          depth,
                                          FontSize::Tick,
                                          pack_scene_rgba(color),
                                          TextAlign::Center,
                                          TextVAlign::Bottom,
                                          stroke_scale);
        };
        // An outline that is dark around light text: it is read on a white map too.
        const Color& color = entity.color;
        const float  light = 0.3f * color.r + 0.59f * color.g + 0.11f * color.b;
        const float  shade = light > 0.4f ? 0.0f : 1.0f;
        const Color  outline{shade, shade, shade, color.a * 0.8f};
        for (const float dx : {-stroke_scale, stroke_scale})
        {
            for (const float dy : {-stroke_scale, stroke_scale})
                draw(dx, dy, outline);
        }
        draw(0.0f, 0.0f, color);
    }

    // The window flushes plot text only while a plot canvas is visible, so the
    // labels are flushed here, clipped to the 3D view.
    Backend&    backend = renderer.backend();
    const float scale   = backend.pixel_scale();
    const float width   = static_cast<float>(logical_extent(backend.swapchain_width(), scale));
    const float height  = static_cast<float>(logical_extent(backend.swapchain_height(), scale));
    set_region(backend, viewport);
    backend.set_viewport(0.0f, 0.0f, width, height);
    text_renderer.flush_depth(backend, width, height);
}

void SceneRenderer::release(Backend& backend)
{
    buffers_.release_all(backend);
    packed_points_    = {};
    packed_instances_ = {};
    packed_vertices_  = {};
    packed_indices_   = {};
    bound_            = {};
    idle_frames_      = 0;
    if (!pipelines_ready_)
        return;
    for (PipelineHandle* pipeline : {&marker_pipeline_,
                                     &marker_transparent_pipeline_,
                                     &points_pipeline_,
                                     &points_transparent_pipeline_,
                                     &line_pipeline_,
                                     &line_transparent_pipeline_,
                                     &image_pipeline_,
                                     &overlay_pipeline_})
    {
        backend.destroy_pipeline(*pipeline);
        *pipeline = {};
    }
    for (BufferHandle* buffer :
         {&frame_ubo_, &background_vbo_, &image_quad_vbo_, &builtin_vbo_, &builtin_ibo_})
    {
        if (*buffer)
            backend.destroy_buffer(*buffer);
        *buffer = {};
    }
    pipelines_ready_ = false;
}

void SceneRenderer::idle(Backend& backend)
{
    if (idle_frames_ >= kIdleFramesBeforeRelease)
        return;
    if (++idle_frames_ == kIdleFramesBeforeRelease)
        buffers_.release_all(backend);
}

}   // namespace spectra::adapters::ros2
