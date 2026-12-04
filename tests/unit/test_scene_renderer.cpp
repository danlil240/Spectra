// The 3D scene from entities to backend calls: draw list, buffer and texture
// caches, and SceneRenderer, all against a backend that records what it is told.

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <spectra/camera.hpp>
#include <spectra/series.hpp>

#include "render/backend.hpp"
#include "scene/scene_draw_list.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_renderer.hpp"

using namespace spectra::adapters::ros2;

namespace
{

// Keeps buffer contents the way a host-visible Vulkan buffer does: a draw reads
// what the buffer holds when the GPU runs, not when the draw was recorded.
class RecordingBackend : public spectra::Backend
{
   public:
    struct Buffer
    {
        spectra::BufferUsage usage{};
        std::vector<uint8_t> bytes;
        int                  uploads{0};
    };
    struct Texture
    {
        uint32_t             width{0};
        uint32_t             height{0};
        std::vector<uint8_t> rgba;
    };
    struct Draw
    {
        spectra::PipelineType        pipeline{};
        uint64_t                     storage{0};
        uint64_t                     vertices{0};
        uint64_t                     indices{0};
        uint64_t                     texture{0};
        uint32_t                     count{0};
        uint32_t                     instances{1};
        uint32_t                     first{0};
        spectra::SeriesPushConstants pc{};
    };

    std::map<uint64_t, Buffer>  buffers;
    std::map<uint64_t, Texture> textures;
    std::vector<Draw>           draws;
    uint32_t                    slots{2};
    bool                        updates_in_place{true};
    int                         created_textures{0};
    int                         updated_textures{0};
    int                         wait_idles{0};

    // Ends the frame and starts the next one.
    void next_frame()
    {
        slot_ = (slot_ + 1) % slots;
        draws.clear();
        for (auto& [id, buffer] : buffers)
            buffer.uploads = 0;
    }

    int uploads(spectra::BufferUsage usage) const
    {
        int count = 0;
        for (const auto& [id, buffer] : buffers)
            count += buffer.usage == usage ? buffer.uploads : 0;
        return count;
    }

    std::vector<Draw> draws_of(spectra::PipelineType pipeline) const
    {
        std::vector<Draw> found;
        std::copy_if(draws.begin(),
                     draws.end(),
                     std::back_inserter(found),
                     [&](const Draw& draw) { return draw.pipeline == pipeline; });
        return found;
    }

    bool init(bool) override { return true; }
    void shutdown() override {}
    void wait_idle() override { ++wait_idles; }
    bool create_surface(void*) override { return true; }
    bool create_swapchain(uint32_t, uint32_t) override { return true; }
    bool recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }

    spectra::PipelineHandle create_pipeline(spectra::PipelineType type) override
    {
        spectra::PipelineHandle handle;
        handle.id             = ++next_id_;
        pipelines_[handle.id] = type;
        return handle;
    }
    spectra::BufferHandle create_buffer(spectra::BufferUsage usage, size_t size) override
    {
        spectra::BufferHandle handle;
        handle.id          = ++next_id_;
        buffers[handle.id] = {usage, std::vector<uint8_t>(size), 0};
        return handle;
    }
    void destroy_buffer(spectra::BufferHandle handle) override { buffers.erase(handle.id); }
    void upload_buffer(spectra::BufferHandle handle,
                       const void*           data,
                       size_t                size,
                       size_t                offset) override
    {
        Buffer& buffer = buffers.at(handle.id);
        ASSERT_LE(offset + size, buffer.bytes.size());
        std::memcpy(buffer.bytes.data() + offset, data, size);
        ++buffer.uploads;
    }
    spectra::TextureHandle create_texture(uint32_t       width,
                                          uint32_t       height,
                                          const uint8_t* rgba) override
    {
        spectra::TextureHandle handle;
        handle.id           = ++next_id_;
        textures[handle.id] = {width,
                               height,
                               {rgba, rgba + static_cast<size_t>(width) * height * 4}};
        ++created_textures;
        return handle;
    }
    void destroy_texture(spectra::TextureHandle handle) override { textures.erase(handle.id); }
    bool update_texture(spectra::TextureHandle handle,
                        uint32_t               width,
                        uint32_t               height,
                        const uint8_t*         rgba) override
    {
        if (!updates_in_place)
            return false;
        textures.at(handle.id).rgba.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
        ++updated_textures;
        return true;
    }
    uint64_t imgui_texture_id(spectra::TextureHandle handle) const override
    {
        return handle.id + 1'000'000;
    }

    bool begin_frame(spectra::FrameProfiler*) override { return true; }
    void end_frame(spectra::FrameProfiler*) override {}
    void begin_render_pass(const spectra::Color&) override {}
    void end_render_pass() override {}

    void bind_pipeline(spectra::PipelineHandle handle) override
    {
        state_.pipeline = pipelines_.at(handle.id);
    }
    void bind_buffer(spectra::BufferHandle handle, uint32_t) override
    {
        const auto usage = buffers.at(handle.id).usage;
        if (usage == spectra::BufferUsage::Storage)
            state_.storage = handle.id;
        else if (usage == spectra::BufferUsage::Vertex)
            state_.vertices = handle.id;
    }
    void bind_index_buffer(spectra::BufferHandle handle) override { state_.indices = handle.id; }
    void bind_texture(spectra::TextureHandle handle, uint32_t) override
    {
        state_.texture = handle.id;
    }
    void push_constants(const spectra::SeriesPushConstants& pc) override { state_.pc = pc; }
    void set_viewport(float, float, float, float) override {}
    void set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void set_line_width(float) override {}
    void draw(uint32_t count, uint32_t first) override { record(count, 1, first); }
    void draw_instanced(uint32_t count, uint32_t instances, uint32_t first, uint32_t) override
    {
        record(count, instances, first);
    }
    void draw_indexed(uint32_t count, uint32_t, int32_t) override { record(count, 1, 0); }
    void draw_indexed_instanced(uint32_t count,
                                uint32_t instances,
                                uint32_t,
                                int32_t,
                                uint32_t first_instance) override
    {
        record(count, instances, first_instance);
    }

    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 800; }
    uint32_t swapchain_height() const override { return 600; }
    uint32_t current_flight_frame() const override { return slot_; }
    uint32_t max_frames_in_flight() const override { return slots; }

   private:
    void record(uint32_t count, uint32_t instances, uint32_t first)
    {
        Draw draw      = state_;
        draw.count     = count;
        draw.instances = instances;
        draw.first     = first;
        draws.push_back(draw);
    }

    uint64_t                                  next_id_{0};
    uint32_t                                  slot_{0};
    std::map<uint64_t, spectra::PipelineType> pipelines_;
    Draw                                      state_;
};

std::shared_ptr<const ScenePointData> make_points(size_t count, float value)
{
    std::vector<spectra::ScenePointGpu> points(count, {value, value, value, 0xFFFFFFFFu});
    return make_scene_points(std::move(points));
}

SceneEntity cloud_entity(SceneResourceId id, std::shared_ptr<const ScenePointData> data)
{
    SceneEntity entity;
    entity.type = "pointcloud";
    entity.point_set.emplace();
    entity.point_set->id   = id;
    entity.point_set->data = std::move(data);
    return entity;
}

SceneEntity cube_entity(const spectra::vec3& position, float alpha = 1.0f)
{
    SceneEntity entity;
    entity.type                  = "marker";
    entity.primitive             = ScenePrimitive::Cube;
    entity.transform.translation = position;
    entity.color                 = {1.0f, 0.5f, 0.25f, alpha};
    return entity;
}

float first_float(const RecordingBackend& backend, uint64_t buffer)
{
    float value = 0.0f;
    std::memcpy(&value, backend.buffers.at(buffer).bytes.data(), sizeof(value));
    return value;
}

// The 3x4 model matrix that scene_push_constants() stores in the last 48 bytes.
std::array<float, 12> model_rows(const spectra::SeriesPushConstants& pc)
{
    std::array<float, 12> rows{};
    std::memcpy(rows.data(), reinterpret_cast<const uint8_t*>(&pc) + 48, sizeof(rows));
    return rows;
}

struct SceneFixture
{
    RecordingBackend backend;
    SceneManager     scene;
    SceneRenderer    renderer;
    SceneImageStore  images;
    spectra::Camera  camera;

    void render()
    {
        renderer.render_geometry(backend,
                                 scene,
                                 camera,
                                 {0.0f, 0.0f, 400.0f, 300.0f},
                                 {0.0f, 0.0f, 0.0f, 1.0f},
                                 images);
    }
};

constexpr size_t kRetained = SceneDrawList::kMaxPackedPoints + 1;

}   // namespace

TEST(SceneRenderer, CloudsOfOneFrameKeepTheirOwnGeometry)
{
    SceneFixture f;
    f.scene.add_entity(cloud_entity({next_scene_key(), 1}, make_points(kRetained, 1.0f)));
    f.scene.add_entity(cloud_entity({next_scene_key(), 1}, make_points(kRetained + 5, 2.0f)));
    f.render();

    const auto draws = f.backend.draws_of(spectra::PipelineType::PointCloud);
    ASSERT_EQ(draws.size(), 2u);
    EXPECT_NE(draws[0].storage, draws[1].storage);
    EXPECT_EQ(draws[0].count, kRetained);
    EXPECT_EQ(draws[1].count, kRetained + 5);
    EXPECT_FLOAT_EQ(first_float(f.backend, draws[0].storage), 1.0f);
    EXPECT_FLOAT_EQ(first_float(f.backend, draws[1].storage), 2.0f);
}

TEST(SceneRenderer, UnchangedCloudIsUploadedOnceAndMovesWithPushConstants)
{
    SceneFixture f;
    const auto   data   = make_points(10'000, 1.0f);
    auto         entity = std::make_shared<SceneEntity>(cloud_entity({next_scene_key(), 1}, data));
    f.scene.add_entity(entity);
    f.render();
    EXPECT_EQ(f.renderer.buffers().upload_count(), 1u);

    for (int frame = 1; frame < 6; ++frame)
    {
        f.backend.next_frame();
        f.scene.clear();
        entity->transform.translation.x = frame;
        f.scene.add_entity(entity);
        f.render();

        EXPECT_EQ(f.backend.uploads(spectra::BufferUsage::Storage), 0);
        const auto draws = f.backend.draws_of(spectra::PipelineType::PointCloud);
        ASSERT_EQ(draws.size(), 1u);
        EXPECT_FLOAT_EQ(model_rows(draws[0].pc)[3], static_cast<float>(frame));
    }
    EXPECT_EQ(f.renderer.buffers().upload_count(), 1u);
}

// The pass that writes depth has hard edges: soft ones would punch holes into
// the neighbouring segments of a dense path.
TEST(SceneRenderer, OpaqueLinesAreACorePassAndAFringePass)
{
    SceneFixture f;
    SceneEntity  path;
    path.polyline.emplace();
    path.polyline->data = make_points(10, 1.0f);
    f.scene.add_entity(path);
    f.render();

    const auto core   = f.backend.draws_of(spectra::PipelineType::SceneLine3D);
    const auto fringe = f.backend.draws_of(spectra::PipelineType::SceneLine3D_Transparent);
    ASSERT_EQ(core.size(), 1u);
    ASSERT_EQ(fringe.size(), 1u);
    EXPECT_NE(core[0].pc.line_style & spectra::SceneDrawCore, 0u);
    EXPECT_EQ(fringe[0].pc.line_style & spectra::SceneDrawCore, 0u);
    EXPECT_EQ(core[0].count, 9u * 6u);
    EXPECT_EQ(fringe[0].count, core[0].count);
    EXPECT_EQ(fringe[0].storage, core[0].storage);
}

TEST(SceneRenderer, OneUniformUploadServesThousandsOfMarkers)
{
    SceneFixture f;
    for (int i = 0; i < 5000; ++i)
        f.scene.add_entity(cube_entity({static_cast<double>(i), 0.0, 0.0}));
    f.render();

    // Background and scene.
    EXPECT_EQ(f.backend.uploads(spectra::BufferUsage::Uniform), 2);
    const auto draws = f.backend.draws_of(spectra::PipelineType::Marker3D);
    ASSERT_EQ(draws.size(), 1u);
    EXPECT_EQ(draws[0].instances, 5000u);
}

TEST(SceneRenderer, BuffersOfRemovedEntitiesAreFreed)
{
    SceneFixture f;
    f.scene.add_entity(cloud_entity({next_scene_key(), 1}, make_points(kRetained, 1.0f)));
    f.render();
    const size_t with_cloud = f.backend.buffers.size();
    ASSERT_EQ(f.renderer.buffers().buffer_count(), 1u);

    f.backend.next_frame();
    f.scene.clear();
    f.render();
    EXPECT_EQ(f.renderer.buffers().buffer_count(), 0u);
    EXPECT_EQ(f.backend.buffers.size(), with_cloud - 1);
}

TEST(SceneRenderer, HiddenSceneReleasesItsBuffers)
{
    SceneFixture f;
    f.scene.add_entity(cloud_entity({next_scene_key(), 1}, make_points(kRetained, 1.0f)));
    f.render();
    for (uint32_t i = 0; i < SceneRenderer::kIdleFramesBeforeRelease; ++i)
        f.renderer.idle(f.backend);
    EXPECT_EQ(f.renderer.buffers().buffer_count(), 0u);

    f.render();
    EXPECT_EQ(f.renderer.buffers().buffer_count(), 1u);
}

TEST(SceneRenderer, DrawsAnIndexedMeshByKey)
{
    SceneFixture                          f;
    const size_t                          count = SceneDrawList::kMaxPackedVertices + 3;
    std::vector<spectra::SceneMeshVertex> vertices(count);
    std::vector<uint32_t>                 indices;
    for (uint32_t i = 0; i + 2 < count; ++i)
        indices.insert(indices.end(), {i, i + 1, i + 2});

    SceneEntity entity;
    entity.mesh = SceneMesh{{next_scene_key(), 1}, make_scene_mesh(vertices, indices)};
    f.scene.add_entity(entity);
    entity.transform.translation.x = 5.0;   // the same mesh in a second place
    f.scene.add_entity(entity);
    f.render();

    const auto draws = f.backend.draws_of(spectra::PipelineType::Marker3D);
    ASSERT_EQ(draws.size(), 2u);
    EXPECT_EQ(draws[0].count, indices.size());
    EXPECT_EQ(draws[0].vertices, draws[1].vertices);
    EXPECT_EQ(draws[0].indices, draws[1].indices);

    f.backend.next_frame();
    f.render();
    EXPECT_EQ(f.backend.uploads(spectra::BufferUsage::Vertex), 0);
    EXPECT_EQ(f.backend.uploads(spectra::BufferUsage::Index), 0);
}

TEST(SceneRenderer, ImageEntityDrawsItsTexture)
{
    SceneFixture f;
    auto         data = std::make_shared<SceneImageData>();
    data->width       = 2;
    data->height      = 1;
    data->rgba.assign(8, 200);
    SceneEntity entity;
    entity.image = SceneImage{{next_scene_key(), 1}, data, false};
    f.scene.add_entity(entity);
    f.render();

    const auto draws = f.backend.draws_of(spectra::PipelineType::Image3D);
    ASSERT_EQ(draws.size(), 1u);
    EXPECT_EQ(f.backend.textures.at(draws[0].texture).rgba, data->rgba);
}

TEST(SceneBufferCache, NewGenerationNeverOverwritesABufferInFlight)
{
    RecordingBackend      backend;
    SceneBufferCache      cache;
    const uint64_t        key = next_scene_key();
    std::vector<uint64_t> last;   // buffers of the previous frames, newest last
    for (uint64_t generation = 1; generation < 20; ++generation)
    {
        const float value = static_cast<float>(generation);
        cache.begin_frame(backend);
        const auto buffer = cache.acquire(backend,
                                          {key, generation},
                                          spectra::BufferUsage::Storage,
                                          &value,
                                          sizeof(value));
        cache.end_frame(backend);
        ASSERT_TRUE(buffer);
        if (!last.empty())
        {
            EXPECT_NE(buffer.id, last.back());   // the frame before may still run
        }
        EXPECT_FLOAT_EQ(first_float(backend, buffer.id), value);
        last.push_back(buffer.id);
        backend.next_frame();
    }
    // A handful of buffers, reused.
    EXPECT_LE(std::set<uint64_t>(last.begin(), last.end()).size(), 3u);
    EXPECT_EQ(cache.upload_count(), 19u);
}

TEST(SceneBufferCache, TwoGenerationsInOneFrameUseTwoBuffers)
{
    RecordingBackend backend;
    SceneBufferCache cache;
    const uint64_t   key = next_scene_key();
    const float      a   = 1.0f;
    const float      b   = 2.0f;
    cache.begin_frame(backend);
    const auto first =
        cache.acquire(backend, {key, 1}, spectra::BufferUsage::Storage, &a, sizeof(a));
    const auto second =
        cache.acquire(backend, {key, 2}, spectra::BufferUsage::Storage, &b, sizeof(b));
    EXPECT_NE(first.id, second.id);
    EXPECT_FLOAT_EQ(first_float(backend, first.id), 1.0f);
    EXPECT_FLOAT_EQ(first_float(backend, second.id), 2.0f);
    cache.end_frame(backend);
    cache.release_all(backend);
    EXPECT_TRUE(backend.buffers.empty());
}

TEST(SceneImageStore, UploadsOnlyNewGenerationsInPlace)
{
    RecordingBackend backend;
    SceneImageStore  store;
    const uint64_t   key  = next_scene_key();
    auto             data = std::make_shared<SceneImageData>();
    data->width           = 4;
    data->height          = 2;
    data->rgba.assign(32, 10);

    EXPECT_EQ(store.imgui_texture_id(key), 0u);
    for (int frame = 0; frame < 5; ++frame)
    {
        store.request({key, 1}, data);
        store.sync(backend);
    }
    EXPECT_EQ(backend.created_textures, 1);
    EXPECT_EQ(store.upload_count(), 1u);
    const uint64_t id = store.imgui_texture_id(key);
    EXPECT_NE(id, 0u);

    auto next = std::make_shared<SceneImageData>(*data);
    next->rgba.assign(32, 20);
    store.request({key, 2}, next);
    store.sync(backend);
    EXPECT_EQ(backend.created_textures, 1);
    EXPECT_EQ(backend.updated_textures, 1);
    EXPECT_EQ(store.imgui_texture_id(key), id);
    EXPECT_EQ(backend.textures.begin()->second.rgba[0], 20);

    // Another size needs another texture.
    auto wide   = std::make_shared<SceneImageData>();
    wide->width = wide->height = 8;
    wide->rgba.assign(256, 30);
    store.request({key, 3}, wide);
    store.sync(backend);
    EXPECT_EQ(backend.created_textures, 2);
    EXPECT_EQ(backend.textures.size(), 1u);
    EXPECT_EQ(backend.wait_idles, 0);
}

TEST(SceneImageStore, RecreatesWhenTheBackendCannotUpdate)
{
    RecordingBackend backend;
    backend.updates_in_place = false;
    SceneImageStore store;
    const uint64_t  key  = next_scene_key();
    auto            data = std::make_shared<SceneImageData>();
    data->width = data->height = 1;
    data->rgba.assign(4, 1);
    store.request({key, 1}, data);
    store.sync(backend);
    store.request({key, 2}, data);
    store.sync(backend);
    EXPECT_EQ(backend.created_textures, 2);
    EXPECT_EQ(backend.textures.size(), 1u);
}

TEST(SceneImageStore, FreesTexturesNobodyAsksFor)
{
    RecordingBackend backend;
    SceneImageStore  store;
    auto             data = std::make_shared<SceneImageData>();
    data->width = data->height = 1;
    data->rgba.assign(4, 1);
    store.request({next_scene_key(), 1}, data);
    store.sync(backend);
    ASSERT_EQ(store.texture_count(), 1u);
    for (uint64_t i = 0; i <= SceneImageStore::kKeepFrames; ++i)
        store.sync(backend);
    EXPECT_EQ(store.texture_count(), 0u);
    EXPECT_TRUE(backend.textures.empty());
}

TEST(SceneDrawList, TransparentDrawsFollowOpaqueOnesBackToFront)
{
    SceneManager scene;
    scene.add_entity(cube_entity({0.0, 0.0, 2.0}, 0.5f));   // nearer
    scene.add_entity(cube_entity({0.0, 0.0, 9.0}, 0.5f));   // farther
    scene.add_entity(cube_entity({0.0, 0.0, 5.0}));
    SceneEntity cloud             = cloud_entity({next_scene_key(), 1}, make_points(3, 0.0f));
    cloud.transform.translation.z = 4.0;
    cloud.color.a                 = 0.3f;
    scene.add_entity(cloud);

    SceneDrawList list;
    list.build(scene.entities(), std::nullopt, {0.0, 0.0, 0.0});

    ASSERT_EQ(list.opaque().size(), 1u);
    EXPECT_EQ(list.opaque()[0].count, 1u);
    // Far cube, cloud, near cube: the cloud keeps the cubes from merging.
    ASSERT_EQ(list.transparent().size(), 3u);
    EXPECT_EQ(list.transparent()[0].kind, SceneDraw::Kind::Mesh);
    EXPECT_EQ(list.transparent()[1].kind, SceneDraw::Kind::Points);
    EXPECT_EQ(list.transparent()[2].kind, SceneDraw::Kind::Mesh);
    const auto& far_cube = list.packed_instances()[list.transparent()[0].first];
    EXPECT_FLOAT_EQ(far_cube.rows[11], 9.0f);
}

TEST(SceneDrawList, NeighbouringTransparentMarkersAreOneDraw)
{
    SceneManager scene;
    for (int i = 0; i < 2000; ++i)
        scene.add_entity(cube_entity({0.0, 0.0, 1.0 + i}, 0.5f));
    SceneDrawList list;
    list.build(scene.entities(), std::nullopt, {0.0, 0.0, 0.0});
    ASSERT_EQ(list.transparent().size(), 1u);
    EXPECT_EQ(list.transparent()[0].count, 2000u);
}

TEST(SceneDrawList, SmallGeometryIsPackedAndLargeGeometryRetained)
{
    SceneManager scene;
    scene.add_entity(
        cloud_entity({next_scene_key(), 1}, make_points(SceneDrawList::kMaxPackedPoints, 1.0f)));
    scene.add_entity(cloud_entity({next_scene_key(), 1},
                                  make_points(SceneDrawList::kMaxPackedPoints + 1, 2.0f)));
    SceneDrawList list;
    list.build(scene.entities(), std::nullopt, {0.0, 0.0, 0.0});
    ASSERT_EQ(list.opaque().size(), 2u);
    EXPECT_EQ(list.opaque()[0].points, nullptr);
    EXPECT_EQ(list.packed_points().size(), SceneDrawList::kMaxPackedPoints);
    EXPECT_NE(list.opaque()[1].points, nullptr);
}

TEST(SceneDrawList, TransformGoesIntoThePushConstants)
{
    SceneManager scene;
    SceneEntity  cloud          = cloud_entity({next_scene_key(), 1}, make_points(kRetained, 1.0f));
    cloud.transform.translation = {7.0, 8.0, 9.0};
    scene.add_entity(cloud);
    SceneDrawList list;
    list.build(scene.entities(), std::nullopt, {0.0, 0.0, 0.0});

    const auto rows = model_rows(list.opaque().at(0).pc);
    EXPECT_FLOAT_EQ(rows[3], 7.0f);
    EXPECT_FLOAT_EQ(rows[7], 8.0f);
    EXPECT_FLOAT_EQ(rows[11], 9.0f);
    EXPECT_FLOAT_EQ(rows[0], 1.0f);
}

TEST(SceneDrawList, ArrowIsAShaftAndAHeadWithTheTipAtTheEnd)
{
    SceneManager scene;
    SceneEntity  entity;
    entity.arrow               = SceneArrow{};
    entity.arrow->direction    = {1.0, 0.0, 0.0};
    entity.arrow->shaft_length = 2.0;
    entity.arrow->head_length  = 0.5;
    scene.add_entity(entity);
    SceneDrawList list;
    list.build(scene.entities(), std::nullopt, {0.0, 0.0, 0.0});
    ASSERT_EQ(list.packed_instances().size(), 2u);   // cylinder, cone

    const auto& cone = list.packed_instances()[1];
    // The local tip (0, 0, 0.5) lands at x = 2.5.
    EXPECT_NEAR(cone.rows[2] * 0.5f + cone.rows[3], 2.5f, 1e-5f);
    EXPECT_NEAR(scene_entity_bounds(scene.entities()[0]).max.x, 2.5, 0.1);
}

TEST(SceneGeometry, BuildersDropWhatCannotBeDrawn)
{
    const float nan    = std::numeric_limits<float>::quiet_NaN();
    const auto  points = make_scene_points({{0, 0, 0, ~0u}, {nan, 0, 0, ~0u}, {2, 0, 0, ~0u}});
    EXPECT_EQ(points->points.size(), 2u);
    EXPECT_DOUBLE_EQ(points->bounds.max.x, 2.0);
    EXPECT_FALSE(points->transparent);

    const auto segments = make_scene_segments(
        {{0, 0, 0, ~0u}, {nan, 0, 0, ~0u}, {2, 0, 0, 0x80FFFFFFu}, {3, 0, 0, ~0u}});
    ASSERT_EQ(segments->points.size(), 2u);
    EXPECT_FLOAT_EQ(segments->points[0].x, 2.0f);
    EXPECT_TRUE(segments->transparent);

    // An index out of range makes an empty mesh.
    EXPECT_TRUE(
        make_scene_mesh(std::vector<spectra::SceneMeshVertex>(3), {0, 1, 3})->indices.empty());

    // One good triangle and one without area.
    const auto triangles =
        make_scene_triangles({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 0}, {1, 0, 0}, {2, 0, 0}},
                             {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}});
    ASSERT_EQ(triangles->vertices.size(), 3u);
    EXPECT_FLOAT_EQ(triangles->vertices[0].normal[2], 1.0f);
    EXPECT_EQ(triangles->vertices[2].rgba, 0xFF0000FFu);
}
