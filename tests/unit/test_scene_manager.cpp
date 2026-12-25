#include <gtest/gtest.h>

#include "scene/scene_manager.hpp"

using namespace spectra::adapters::ros2;

TEST(SceneManager, PickReturnsNearestHitAlongRay)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{
        .type      = "marker",
        .label     = "Near",
        .transform = spectra::Transform{{0.0, 0.0, -2.0}, spectra::quat_identity()},
        .scale     = {1.0, 1.0, 1.0},
        .primitive = ScenePrimitive::Cube,
    });
    scene.add_entity(SceneEntity{
        .type      = "marker",
        .label     = "Far",
        .transform = spectra::Transform{{0.0, 0.0, -5.0}, spectra::quat_identity()},
        .scale     = {1.0, 1.0, 1.0},
        .primitive = ScenePrimitive::Cube,
    });

    const auto picked = scene.pick(spectra::Ray{{0.0, 0.0, 0.0}, {0.0, 0.0, -1.0}});
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(*picked, 0u);
}

TEST(SceneManager, PickUsesPolylineBounds)
{
    SceneManager scene;
    SceneEntity  path;
    path.type                  = "path";
    path.label                 = "/plan";
    path.transform.translation = {0.0, 0.0, -3.0};
    path.polyline.emplace();
    path.polyline->data = make_scene_points({{-1.0f, 0.0f, 0.0f, ~0u}, {1.0f, 0.0f, 0.0f, ~0u}});
    scene.add_entity(std::move(path));

    const auto picked = scene.pick(spectra::Ray{{0.5, 0.0, 0.0}, {0.0, 0.0, -1.0}});
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(*picked, 0u);
}

TEST(SceneManager, PickMissReturnsNullopt)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{
        .type      = "marker",
        .label     = "OffAxis",
        .transform = spectra::Transform{{3.0, 0.0, -2.0}, spectra::quat_identity()},
        .scale     = {0.5, 0.5, 0.5},
        .primitive = ScenePrimitive::Cube,
    });

    EXPECT_FALSE(scene.pick(spectra::Ray{{0.0, 0.0, 0.0}, {0.0, 0.0, -1.0}}).has_value());
}

TEST(SceneManager, SelectionPersistsByStableIdentityAcrossRebuild)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{
        .type         = "marker",
        .label        = "Marker",
        .display_name = "Markers",
        .topic        = "/markers_a",
    });
    scene.add_entity(SceneEntity{
        .type         = "marker",
        .label        = "Marker",
        .display_name = "Markers",
        .topic        = "/markers_b",
    });
    scene.set_selected_index(1u);

    scene.clear();
    scene.add_entity(SceneEntity{
        .type         = "marker",
        .label        = "Marker",
        .display_name = "Markers",
        .topic        = "/markers_a",
    });
    scene.add_entity(SceneEntity{
        .type         = "marker",
        .label        = "Marker",
        .display_name = "Markers",
        .topic        = "/markers_b",
    });

    ASSERT_TRUE(scene.selected_index().has_value());
    EXPECT_EQ(*scene.selected_index(), 1u);
    ASSERT_NE(scene.selected_entity(), nullptr);
    EXPECT_EQ(scene.selected_entity()->topic, "/markers_b");
}

// --- Phase 6 expanded coverage ---

TEST(SceneManager, StartsEmpty)
{
    SceneManager scene;
    EXPECT_EQ(scene.entity_count(), 0u);
    EXPECT_TRUE(scene.entities().empty());
    EXPECT_FALSE(scene.selected_index().has_value());
    EXPECT_EQ(scene.selected_entity(), nullptr);
}

TEST(SceneManager, AddEntityReturnsIndex)
{
    SceneManager scene;
    const size_t idx0 = scene.add_entity(SceneEntity{.type = "grid", .label = "G0"});
    const size_t idx1 = scene.add_entity(SceneEntity{.type = "marker", .label = "M0"});
    EXPECT_EQ(idx0, 0u);
    EXPECT_EQ(idx1, 1u);
    EXPECT_EQ(scene.entity_count(), 2u);
}

TEST(SceneManager, ClearSelectionDropsSelection)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{.type = "grid", .label = "G"});
    scene.set_selected_index(0u);
    ASSERT_TRUE(scene.selected_index().has_value());

    scene.clear_selection();
    EXPECT_FALSE(scene.selected_index().has_value());
    EXPECT_EQ(scene.selected_entity(), nullptr);
}

TEST(SceneManager, SetSelectedIndexNulloptClearsSelection)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{.type = "grid", .label = "G"});
    scene.set_selected_index(0u);
    scene.set_selected_index(std::nullopt);
    EXPECT_FALSE(scene.selected_index().has_value());
}

TEST(SceneManager, SelectedEntityNullWhenEmpty)
{
    SceneManager scene;
    EXPECT_EQ(scene.selected_entity(), nullptr);
    scene.set_selected_index(0u);
    EXPECT_EQ(scene.selected_entity(), nullptr);
}

TEST(SceneManager, PickArrowEntityByBounds)
{
    SceneManager scene;
    SceneEntity  arrow_ent;
    arrow_ent.type                  = "pose";
    arrow_ent.label                 = "PoseArrow";
    arrow_ent.transform.translation = {0.0, 0.0, -3.0};
    arrow_ent.arrow                 = SceneArrow{
                        .origin       = {0.0, 0.0, 0.0},
                        .direction    = {1.0, 0.0, 0.0},
                        .shaft_length = 1.0,
                        .head_length  = 0.2,
                        .head_width   = 0.15,
    };
    scene.add_entity(std::move(arrow_ent));

    const auto picked = scene.pick(spectra::Ray{{0.0, 0.0, 0.0}, {0.0, 0.0, -1.0}});
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(*picked, 0u);
}

TEST(SceneManager, PickPointSetEntityByItsPoints)
{
    SceneManager scene;
    SceneEntity  ps_ent;
    ps_ent.type                  = "pointcloud";
    ps_ent.label                 = "PC";
    ps_ent.transform.translation = {0.0, 0.0, -4.0};
    ps_ent.point_set.emplace();
    ps_ent.point_set->data = make_scene_points({{-0.5f, 0.0f, 0.0f, ~0u}, {0.5f, 0.0f, 0.0f, ~0u}});
    scene.add_entity(std::move(ps_ent));

    EXPECT_EQ(scene.pick(spectra::Ray{{0.5, 0.0, 0.0}, {0.0, 0.0, -1.0}}), 0u);
    // Between the points there is nothing.
    EXPECT_EQ(scene.pick(spectra::Ray{{0.0, 0.0, 0.0}, {0.0, 0.0, -1.0}}), std::nullopt);
}

namespace
{
const spectra::Ray kDown{{0.0, 0.0, 10.0}, {0.0, 0.0, -1.0}};

spectra::Ray down_at(double x, double y)
{
    return {{x, y, 10.0}, {0.0, 0.0, -1.0}};
}

SceneEntity shape(ScenePrimitive primitive, spectra::vec3 at, spectra::vec3 scale)
{
    SceneEntity entity;
    entity.type                  = "marker";
    entity.primitive             = primitive;
    entity.transform.translation = at;
    entity.scale                 = scale;
    return entity;
}

// 41 x 41 points on the ground and as many 3 m above it, half a metre apart.
SceneEntity cloud_around()
{
    std::vector<spectra::ScenePointGpu> points;
    for (int x = -20; x <= 20; ++x)
    {
        for (int y = -20; y <= 20; ++y)
        {
            for (const float z : {0.0f, 3.0f})
                points.push_back({x * 0.5f + 0.25f, y * 0.5f + 0.25f, z, ~0u});
        }
    }
    SceneEntity cloud;
    cloud.type = "pointcloud";
    cloud.point_set.emplace();
    cloud.point_set->data = make_scene_points(std::move(points));
    return cloud;
}

SceneEntity map_10x8()
{
    SceneEntity map;
    map.type       = "occupancy_grid";
    map.scale      = {10.0, 8.0, 1.0};
    map.billboard  = SceneBillboard{10.0, 8.0};
    auto pixels    = std::make_shared<SceneImageData>();
    pixels->width  = 2;
    pixels->height = 1;
    pixels->rgba   = {255, 255, 255, 255, 0, 0, 0, 0};   // the right half is empty
    map.image      = SceneImage{{next_scene_key(), 1}, pixels, true};
    return map;
}
}   // namespace

// The box around a cloud or a map holds everything that stands in it.
TEST(SceneManager, PickFindsWhatStandsInACloudOnAMap)
{
    SceneManager scene;
    scene.add_entity(map_10x8());
    scene.add_entity(cloud_around());
    scene.add_entity(shape(ScenePrimitive::Cube, {0.0, 0.0, 0.5}, {0.4, 0.4, 1.0}));

    EXPECT_EQ(scene.pick(kDown), 2u);                         // the robot
    EXPECT_EQ(scene.pick(down_at(-1.25, 0.25)), 1u);          // a point
    EXPECT_EQ(scene.pick(down_at(-1.0, 0.0)), 0u);            // the map between the points
    EXPECT_EQ(scene.pick(down_at(1.0, 0.0)), std::nullopt);   // nothing drawn there
    // From inside the cloud, looking away from the ground.
    EXPECT_EQ(scene.pick(spectra::Ray{{0.0, 0.0, 2.0}, {0.0, 0.0, 1.0}}), std::nullopt);
}

TEST(SceneManager, PickTakesWhatLiesOnTheMapNotWhatIsUnderIt)
{
    SceneManager scene;
    SceneEntity  grid;
    grid.type = "grid";
    grid.polyline.emplace();
    grid.polyline->segments = true;
    grid.polyline->data = make_scene_segments({{-9.0f, 0.0f, 0.0f, ~0u}, {9.0f, 0.0f, 0.0f, ~0u}});
    scene.add_entity(grid);
    scene.add_entity(map_10x8());
    SceneEntity path    = grid;
    path.type           = "path";
    path.polyline->data = make_scene_points({{-3.0f, 1.0f, 0.0f, ~0u}, {-1.0f, 1.0f, 0.0f, ~0u}});
    scene.add_entity(path);
    scene.add_entity(shape(ScenePrimitive::Sphere, {-2.0, -2.0, -3.0}, {1.0, 1.0, 1.0}));

    EXPECT_EQ(scene.pick(down_at(-2.0, 0.0)), 1u);
    EXPECT_EQ(scene.pick(down_at(-2.0, 1.02)), 2u);
    EXPECT_EQ(scene.pick(down_at(-2.0, -2.0)), 1u);
    EXPECT_EQ(scene.pick(down_at(7.0, 0.0)), 0u);   // beside the map only the grid
}

// The corner of the box is not the shape.
TEST(SceneManager, PickTestsTheShape)
{
    using enum ScenePrimitive;
    const auto hit = [](SceneEntity entity, double x, double y)
    {
        SceneManager scene;
        scene.add_entity(std::move(entity));
        return scene.pick(down_at(x, y)).has_value();
    };
    for (const auto primitive : {Cube, Sphere, Cylinder, Cone})
    {
        const auto entity = shape(primitive, {1.0, 2.0, 0.0}, {2.0, 2.0, 2.0});
        EXPECT_TRUE(hit(entity, 1.0, 2.0)) << static_cast<int>(primitive);
        EXPECT_TRUE(hit(entity, 1.9, 2.0)) << static_cast<int>(primitive);
        EXPECT_EQ(hit(entity, 1.9, 2.9), primitive == Cube) << static_cast<int>(primitive);
        EXPECT_FALSE(hit(entity, 2.2, 2.0)) << static_cast<int>(primitive);
        // Flat, as many markers are.
        EXPECT_TRUE(hit(shape(primitive, {1.0, 2.0, 0.0}, {2.0, 2.0, 0.0}), 1.1, 2.0))
            << static_cast<int>(primitive);
    }

    // Seen from the side a cone is a triangle with its tip up.
    SceneManager scene;
    scene.add_entity(shape(Cone, {0.0, 0.0, 0.0}, {2.0, 2.0, 2.0}));
    EXPECT_TRUE(scene.pick(spectra::Ray{{0.8, -9.0, -0.9}, {0.0, 1.0, 0.0}}).has_value());
    EXPECT_FALSE(scene.pick(spectra::Ray{{0.8, -9.0, 0.9}, {0.0, 1.0, 0.0}}).has_value());

    // A quarter turn about Z: long along Y.
    SceneEntity turned        = shape(Cube, {0.0, 0.0, 0.0}, {4.0, 0.2, 0.2});
    turned.transform.rotation = {0.0f, 0.0f, 0.70710678f, 0.70710678f};
    EXPECT_TRUE(hit(turned, 0.0, 1.9));
    EXPECT_FALSE(hit(turned, 1.9, 0.0));

    SceneEntity spheres = shape(Sphere, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0});
    spheres.instances   = SceneInstances{
          {next_scene_key(), 1},
        make_scene_instances({{-3.0, 0.0, 0.0}, {3.0, 0.0, 0.0}}, {}, {}, {1.0, 1.0, 1.0})};
    EXPECT_TRUE(hit(spheres, 3.2, 0.0));
    EXPECT_FALSE(hit(spheres, 0.0, 0.0));

    SceneEntity mesh;
    mesh.scale = {2.0, 2.0, 2.0};
    mesh.mesh  = SceneMesh{{next_scene_key(), 1},
                          make_scene_triangles({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {})};
    EXPECT_TRUE(hit(mesh, 0.9, 0.9));
    EXPECT_FALSE(hit(mesh, 1.2, 1.2));
}

// A line of two pixels is hit from five pixels beside it, near or far.
TEST(SceneManager, PickCountsPixelsNotMetres)
{
    SceneManager scene;
    SceneEntity  line;
    line.type = "path";
    line.polyline.emplace();
    line.polyline->width = 2.0f;
    line.polyline->data  = make_scene_points({{0.0f, -1.0f, 0.0f, ~0u}, {0.0f, 1.0f, 0.0f, ~0u}});
    scene.add_entity(line);
    const ScenePixel pixel{0.0, 0.001};
    for (const double height : {1.0, 100.0})
    {
        const auto at = [&](double pixels)
        {
            const spectra::Ray ray{{pixels * 0.001 * height, 0.0, height}, {0.0, 0.0, -1.0}};
            return scene.pick(ray, pixel).has_value();
        };
        EXPECT_TRUE(at(5.5)) << height;
        EXPECT_FALSE(at(6.5)) << height;
    }
}

TEST(SceneManager, PickBillboardEntityByBounds)
{
    SceneManager scene;
    SceneEntity  bb_ent;
    bb_ent.type                  = "image";
    bb_ent.label                 = "Cam";
    bb_ent.transform.translation = {0.0, 0.0, -2.0};
    bb_ent.billboard             = SceneBillboard{.width = 2.0, .height = 2.0};
    scene.add_entity(std::move(bb_ent));

    const auto picked = scene.pick(spectra::Ray{{0.0, 0.0, 0.0}, {0.0, 0.0, -1.0}});
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(*picked, 0u);
}

// The grid is there to be seen, not to be looked at.
TEST(SceneManager, TheViewIsFittedToWhatIsOnTheGrid)
{
    SceneManager scene;
    SceneEntity  grid = shape(ScenePrimitive::Cube, {0.0, 0.0, 0.0}, {20.0, 20.0, 0.0});
    grid.type         = "grid";
    scene.add_entity(grid);
    EXPECT_NEAR(scene_content_bounds(scene.entities()).max.x, 10.0, 1e-9);
    scene.add_entity(shape(ScenePrimitive::Cube, {1.0, 0.0, 0.0}, {2.0, 2.0, 2.0}));
    EXPECT_NEAR(scene_content_bounds(scene.entities()).max.x, 2.0, 1e-9);
}

TEST(SceneManager, EntitiesPreserveInsertionOrder)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{.type = "grid", .label = "First"});
    scene.add_entity(SceneEntity{.type = "marker", .label = "Second"});
    scene.add_entity(SceneEntity{.type = "path", .label = "Third"});

    ASSERT_EQ(scene.entity_count(), 3u);
    EXPECT_EQ(scene.entities()[0].label, "First");
    EXPECT_EQ(scene.entities()[1].label, "Second");
    EXPECT_EQ(scene.entities()[2].label, "Third");
}

TEST(SceneManager, ClearDoesNotAffectNewEntities)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{.type = "grid", .label = "Old"});
    scene.clear();
    scene.add_entity(SceneEntity{.type = "marker", .label = "New"});

    EXPECT_EQ(scene.entity_count(), 1u);
    EXPECT_EQ(scene.entities()[0].label, "New");
}

TEST(SceneManager, SelectionOutOfBoundsGivesNullEntity)
{
    SceneManager scene;
    scene.add_entity(SceneEntity{.type = "grid", .label = "G"});
    scene.set_selected_index(999u);
    // selected_entity should return nullptr for out of bounds
    EXPECT_EQ(scene.selected_entity(), nullptr);
}

TEST(SceneManager, EntityPropertiesPreserved)
{
    SceneManager scene;
    SceneEntity  ent;
    ent.type  = "marker";
    ent.label = "M";
    ent.properties.push_back({"key1", "val1"});
    ent.properties.push_back({"key2", "val2"});
    scene.add_entity(std::move(ent));

    const auto& e = scene.entities()[0];
    ASSERT_EQ(e.properties.size(), 2u);
    EXPECT_EQ(e.properties[0].key, "key1");
    EXPECT_EQ(e.properties[1].value, "val2");
}
