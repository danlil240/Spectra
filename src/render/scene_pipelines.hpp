#pragma once

// GPU data layouts of the 3D scene pipelines: Marker3D, PointCloud, SceneLine3D
// and Image3D.  They differ from the plot pipelines in that the model matrix
// travels in the push constants instead of the frame UBO, so one UBO upload
// serves any number of draws.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "render/backend.hpp"

namespace spectra
{

// Vertex of a Marker3D mesh.  rgba is R in the lowest byte (0xAABBGGRR) and
// multiplies the instance colour.
struct SceneMeshVertex
{
    float    position[3]{};
    float    normal[3]{0.0f, 0.0f, 1.0f};
    uint32_t rgba{0xFFFFFFFFu};
};
static_assert(sizeof(SceneMeshVertex) == 28);

// One instance of a Marker3D mesh (std430, set 1 binding 0): the rows of a 3x4
// transform and a colour.
struct SceneInstanceGpu
{
    float    rows[12]{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    uint32_t rgba{0xFFFFFFFFu};
    uint32_t _pad[3]{};
};
static_assert(sizeof(SceneInstanceGpu) == 64);

// Point of a PointCloud or SceneLine3D draw (std430, set 1 binding 0).
struct ScenePointGpu
{
    float    x{0.0f};
    float    y{0.0f};
    float    z{0.0f};
    uint32_t rgba{0xFFFFFFFFu};
};
static_assert(sizeof(ScenePointGpu) == 16);

// Values of SeriesPushConstants::line_style for the scene pipelines.
enum SceneDrawFlags : uint32_t
{
    SceneDrawPerPointColor = 1u << 0,   // multiply color by the point's rgba
    SceneDrawSizeInMetres  = 1u << 1,   // line_width / point_size are world sizes
    SceneDrawSegments      = 1u << 2,   // lines: point pairs, not a strip
    SceneDrawButtCaps      = 1u << 3,   // lines: no round caps (they overlap when blended)
    SceneDrawFlipV         = 1u << 4,   // images: row 0 at the bottom
    SceneDrawCore          = 1u << 5,   // lines: hard edge, for the pass that writes depth
};

// Builds the push constants of a scene draw.  rows is a row-major 3x4 matrix
// and takes the place of the dash fields.  first_point is the index of a
// line's first point in its SSBO; highlight (0..1) tints towards the selection
// colour.
inline SeriesPushConstants scene_push_constants(const std::array<float, 12>& rows,
                                                const float (&color)[4],
                                                float    opacity,
                                                uint32_t flags,
                                                uint32_t first_point = 0,
                                                float    highlight   = 0.0f)
{
    static_assert(offsetof(SeriesPushConstants, dash_pattern) == 48);
    static_assert(sizeof(SeriesPushConstants) == 96);

    SeriesPushConstants pc{};
    std::memcpy(pc.color, color, sizeof(pc.color));
    pc.opacity     = opacity;
    pc.line_style  = flags;
    pc.marker_type = first_point;
    pc.marker_size = highlight;
    std::memcpy(pc.dash_pattern, rows.data(), sizeof(pc.dash_pattern));
    pc.dash_total = rows[8];
    std::memcpy(&pc.dash_count, &rows[9], sizeof(pc.dash_count));
    pc._pad2[0] = rows[10];
    pc._pad2[1] = rows[11];
    return pc;
}

}   // namespace spectra
