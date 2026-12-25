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
#include "scene_recording_backend.hpp"
#include "scene/scene_draw_list.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_renderer.hpp"

using namespace spectra::adapters::ros2;
using scene_test::RecordingBackend;

namespace
{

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

// On a display at 200 % the shaders see the same viewport with two pixels to its
// unit, so lines and points are twice as thick.
TEST(SceneRenderer, LinesHaveTheScaleOfTheDisplay)
{
    const auto ubo = [](float scale)
    {
        SceneFixture f;
        SceneEntity  path;
        path.polyline.emplace();
        path.polyline->data = make_points(10, 1.0f);
        f.scene.add_entity(path);
        f.renderer.render_geometry(f.backend,
                                   f.scene,
                                   f.camera,
                                   {10.0f * scale, 20.0f * scale, 400.0f * scale, 300.0f * scale},
                                   {0.0f, 0.0f, 0.0f, 1.0f},
                                   f.images,
                                   scale);
        spectra::FrameUBO out{};
        for (const auto& [id, buffer] : f.backend.buffers)
            if (buffer.usage == spectra::BufferUsage::Uniform)
                std::memcpy(&out, buffer.bytes.data(), sizeof(out));
        return out;
    };
    const auto at_1 = ubo(1.0f);
    const auto at_2 = ubo(2.0f);
    EXPECT_FLOAT_EQ(at_1.viewport_width, 400.0f);
    EXPECT_FLOAT_EQ(at_2.viewport_width, at_1.viewport_width);
    EXPECT_FLOAT_EQ(at_2.viewport_height, at_1.viewport_height);
    EXPECT_FLOAT_EQ(at_2.viewport_x, at_1.viewport_x);
    EXPECT_FLOAT_EQ(at_2.viewport_y, at_1.viewport_y);
    EXPECT_FLOAT_EQ(at_1.pixel_scale, 1.0f);
    EXPECT_FLOAT_EQ(at_2.pixel_scale, 2.0f);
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

// A window's 3D Scene panel goes away while the plugin stays loaded: every
// GPU object the renderer made is handed back, and only once.
TEST(SceneRenderer, ReleaseDestroysEveryBufferAndPipeline)
{
    SceneFixture f;
    f.scene.add_entity(cube_entity({0.0f, 0.0f, 0.0f}));
    f.scene.add_entity(cloud_entity({next_scene_key(), 1}, make_points(kRetained, 1.0f)));
    f.render();
    ASSERT_FALSE(f.backend.buffers.empty());
    ASSERT_GT(f.backend.live_pipelines(), 0u);

    f.renderer.release(f.backend);
    EXPECT_TRUE(f.backend.buffers.empty());
    EXPECT_EQ(f.backend.live_pipelines(), 0u);
    EXPECT_EQ(f.renderer.buffers().buffer_count(), 0u);
    std::set<uint64_t> unique(f.backend.destroyed_buffers.begin(),
                              f.backend.destroyed_buffers.end());
    EXPECT_EQ(unique.size(), f.backend.destroyed_buffers.size());

    const size_t buffers_freed   = f.backend.destroyed_buffers.size();
    const size_t pipelines_freed = f.backend.destroyed_pipelines.size();
    f.renderer.release(f.backend);
    EXPECT_EQ(f.backend.destroyed_buffers.size(), buffers_freed);
    EXPECT_EQ(f.backend.destroyed_pipelines.size(), pipelines_freed);

    f.backend.next_frame();
    f.render();
    EXPECT_FALSE(f.backend.draws_of(spectra::PipelineType::Marker3D).empty());
    EXPECT_FALSE(f.backend.draws_of(spectra::PipelineType::PointCloud).empty());
}

TEST(SceneRenderer, ASceneWithoutGpuMemoryIsDrawnOnceThereIsSome)
{
    SceneFixture f;
    f.scene.add_entity(cube_entity({}));
    f.backend.out_of_memory = true;
    f.render();
    EXPECT_TRUE(f.backend.draws.empty()) << "nothing to draw from";

    f.backend.out_of_memory = false;
    f.backend.next_frame();
    f.render();
    EXPECT_EQ(f.backend.draws_of(spectra::PipelineType::Overlay).size(), 1u);
    EXPECT_EQ(f.backend.draws_of(spectra::PipelineType::Marker3D).size(), 1u);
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

// The centre of a map is near while a marker over its edge is far away.
TEST(SceneDrawList, MapsAreDrawnUnderWhatLiesOnThem)
{
    const auto map = [](double z, float alpha)
    {
        SceneEntity entity;
        entity.transform.translation.z = z;
        entity.scale                   = {10.0, 8.0, 1.0};
        entity.color.a                 = alpha;
        auto pixels                    = std::make_shared<SceneImageData>();
        pixels->width = pixels->height = 1;
        pixels->rgba.assign(4, 200);
        entity.image = SceneImage{{next_scene_key(), 1}, pixels};
        return entity;
    };
    const auto kinds = [](const SceneManager& scene, const spectra::vec3& eye)
    {
        SceneDrawList list;
        list.build(scene.entities(), std::nullopt, eye);
        std::string order;
        for (const auto& draw : list.transparent())
        {
            if (draw.kind == SceneDraw::Kind::Image)
                order += draw.pc.color[3] < 0.5f ? "costmap " : "map ";
            else
                order += std::to_string(draw.count) + " ";
        }
        return order;
    };

    SceneManager scene;
    scene.add_entity(cube_entity({4.0, 3.0, 0.3}, 0.9f));
    scene.add_entity(cube_entity({4.0, -3.0, 0.3}, 0.9f));
    scene.add_entity(cube_entity({-4.0, 3.0, 0.0}, 0.9f));   // on the map itself
    scene.add_entity(map(0.0, 0.85f));
    scene.add_entity(map(1e-9, 0.3f));   // as high as the map: in the order of the displays
    scene.add_entity(cube_entity({0.0, 0.0, -2.0}, 0.9f));   // under the map
    for (const double height : {5.0, 8.0, 36.0})
        EXPECT_EQ(kinds(scene, {0.0, 0.0, height}), "1 map costmap 3 ") << height;
    // Seen from below, the map covers the markers on it.
    EXPECT_EQ(kinds(scene, {0.0, 0.0, -9.0}), "2 map costmap 2 ");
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
