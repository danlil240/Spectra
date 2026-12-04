#pragma once

// CPU-side geometry that scene entities share with the renderer.
//
// Geometry is immutable once built and held by shared_ptr<const ...>.  Its
// SceneResourceId says which GPU buffer belongs to it: `key` is stable for one
// source (a display, one marker of a display, a robot link), `generation`
// grows whenever the content changes.  The renderer uploads a key only when it
// sees a new generation, and frees its buffers once the key is no longer
// submitted.

#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

#include "render/scene_pipelines.hpp"

namespace spectra::adapters::ros2
{

struct SceneResourceId
{
    uint64_t key{0};   // 0: no identity, uploaded on every frame
    uint64_t generation{0};

    bool operator==(const SceneResourceId&) const = default;
};

// A process-unique key.  Take one per geometry source and keep it.
uint64_t next_scene_key();

// Axis-aligned box; empty until a point is included.
struct SceneBounds
{
    spectra::vec3 min{
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
    };
    spectra::vec3 max{
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
    };
    bool valid{false};

    void include(const spectra::vec3& point);
    void include(const SceneBounds& other);
    void expand(double radius);
    // The box around this one after a transform (its eight corners).
    SceneBounds transformed(const spectra::Transform& transform,
                            const spectra::vec3&      scale = {1.0, 1.0, 1.0}) const;
};

// Points of a cloud or vertices of a polyline.
struct ScenePointData
{
    std::vector<spectra::ScenePointGpu> points;
    SceneBounds                         bounds;
    bool                                transparent{false};   // some point colour has alpha < 1
};

// An indexed triangle mesh.
struct SceneMeshData
{
    std::vector<spectra::SceneMeshVertex> vertices;
    std::vector<uint32_t>                 indices;
    SceneBounds                           bounds;
    bool                                  transparent{false};   // some vertex has alpha < 1
};

// Placements of one mesh.
struct SceneInstanceData
{
    std::vector<spectra::SceneInstanceGpu> instances;
    SceneBounds                            bounds;   // of the instance origins and extents
    bool                                   transparent{false};
};

// Straight (not premultiplied) RGBA8 pixels, row 0 first.
struct SceneImageData
{
    uint32_t             width{0};
    uint32_t             height{0};
    std::vector<uint8_t> rgba;
};

// R in the lowest byte (0xAABBGGRR); components are clamped to 0..1.
uint32_t       pack_scene_rgba(const spectra::Color& color);
spectra::Color unpack_scene_rgba(uint32_t rgba);

// Builders.  They compute the bounds, and drop what cannot be drawn: points
// with a non-finite coordinate, both ends of a segment that has one.
std::shared_ptr<const ScenePointData> make_scene_points(std::vector<spectra::ScenePointGpu> points);
std::shared_ptr<const ScenePointData> make_scene_segments(
    std::vector<spectra::ScenePointGpu> points);

// vertices/indices as given; indices out of range make an empty mesh.
std::shared_ptr<const SceneMeshData> make_scene_mesh(std::vector<spectra::SceneMeshVertex> vertices,
                                                     std::vector<uint32_t>                 indices);

// Unindexed triangles with flat normals.  colors may be empty, one per vertex,
// or one per triangle.  Degenerate and non-finite triangles are dropped.
std::shared_ptr<const SceneMeshData> make_scene_triangles(
    const std::vector<spectra::vec3>&  corners,
    const std::vector<spectra::Color>& colors);

// Identical shapes of size `scale` at `centres` (local frame, no rotation).
// colors is used when it has one entry per centre, otherwise `color`.
std::shared_ptr<const SceneInstanceData> make_scene_instances(
    const std::vector<spectra::vec3>&  centres,
    const std::vector<spectra::Color>& colors,
    const spectra::Color&              color,
    const spectra::vec3&               scale);

}   // namespace spectra::adapters::ros2
