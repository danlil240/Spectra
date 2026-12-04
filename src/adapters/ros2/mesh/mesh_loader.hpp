#pragma once

// Readers for the mesh files that robot descriptions and markers refer to: STL
// (binary and ASCII), OBJ (with the diffuse colours of its .mtl) and COLLADA
// (units, up axis, node transforms, diffuse colours).
//
// The files come from outside: every index and size is checked, and anything
// malformed or larger than the limits gives an error, never a partial mesh.

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "scene/scene_geometry.hpp"

namespace spectra::adapters::ros2
{

struct MeshLoadOptions
{
    size_t max_file_bytes{size_t{256} << 20};
    size_t max_triangles{2'000'000};
    // COLLADA only: take the vertices as they are instead of turning the file's
    // up axis to +Z.  RViz does that.
    bool ignore_up_axis{false};
};

struct MeshLoadResult
{
    bool        ok{false};
    std::string error;

    std::shared_ptr<const SceneMeshData> data;   // with the colours of the file
    // All white, for callers with a colour of their own.  The same object as
    // `data` when the file has no colours.
    std::shared_ptr<const SceneMeshData> plain;
    bool                                 has_colors{false};
};

// Reads a file an OBJ refers to; nullopt when there is none.
using MeshSideFileReader = std::function<std::optional<std::string>(const std::string& name)>;

MeshLoadResult parse_stl(std::string_view bytes, const MeshLoadOptions& options = {});
MeshLoadResult parse_obj(std::string_view          text,
                         const MeshLoadOptions&    options        = {},
                         const MeshSideFileReader& read_side_file = {});
MeshLoadResult parse_collada(std::string_view xml, const MeshLoadOptions& options = {});

// Picks the reader by the file's extension.
MeshLoadResult load_mesh_file(const std::string& path, const MeshLoadOptions& options = {});

}   // namespace spectra::adapters::ros2
