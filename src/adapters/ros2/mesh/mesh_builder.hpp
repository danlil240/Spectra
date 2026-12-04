#pragma once

// Shared by the mesh readers.

#include <charconv>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "mesh/mesh_loader.hpp"

namespace spectra::adapters::ros2
{

inline bool is_mesh_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

// Removes and returns the next whitespace-separated token; empty at the end.
inline std::string_view next_mesh_token(std::string_view& text)
{
    size_t begin = 0;
    while (begin < text.size() && is_mesh_space(text[begin]))
        ++begin;
    size_t end = begin;
    while (end < text.size() && !is_mesh_space(text[end]))
        ++end;
    const std::string_view token = text.substr(begin, end - begin);
    text.remove_prefix(end);
    return token;
}

// The whole token as a number, whatever the locale.
template <typename T>
bool parse_mesh_number(std::string_view token, T& out)
{
    if (!token.empty() && token.front() == '+')
        token.remove_prefix(1);
    const char* end    = token.data() + token.size();
    const auto  result = std::from_chars(token.data(), end, out);
    return !token.empty() && result.ec == std::errc{} && result.ptr == end;
}

// Collects triangles with three vertices of their own each.
class MeshBuilder
{
   public:
    explicit MeshBuilder(const MeshLoadOptions& options) : max_triangles_(options.max_triangles) {}

    // normals may be null or have unusable entries: the face normal is used
    // then.  False when there are too many triangles.  Triangles that cannot be
    // drawn are dropped.
    bool add_triangle(const spectra::vec3 (&corners)[3],
                      const spectra::vec3* normals,
                      uint32_t             rgba = 0xFFFFFFFFu)
    {
        if (++triangles_seen_ > max_triangles_)
            return false;
        const spectra::vec3 cross =
            spectra::vec3_cross(corners[1] - corners[0], corners[2] - corners[0]);
        const double        area = spectra::vec3_length(cross);
        const spectra::vec3 face = area > 0.0 ? cross / area : spectra::vec3{0.0, 0.0, 1.0};

        spectra::SceneMeshVertex out[3];
        for (size_t i = 0; i < 3; ++i)
        {
            spectra::vec3 normal = face;
            if (normals != nullptr)
            {
                const double length = spectra::vec3_length(normals[i]);
                if (std::isfinite(length) && length > 1e-30)
                    normal = normals[i] / length;
            }
            out[i].position[0] = static_cast<float>(corners[i].x);
            out[i].position[1] = static_cast<float>(corners[i].y);
            out[i].position[2] = static_cast<float>(corners[i].z);
            out[i].normal[0]   = static_cast<float>(normal.x);
            out[i].normal[1]   = static_cast<float>(normal.y);
            out[i].normal[2]   = static_cast<float>(normal.z);
            out[i].rgba        = rgba;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                if (!std::isfinite(out[i].position[axis]) || !std::isfinite(out[i].normal[axis]))
                    return true;
            }
        }
        for (const auto& vertex : out)
        {
            indices_.push_back(static_cast<uint32_t>(vertices_.size()));
            vertices_.push_back(vertex);
        }
        return true;
    }

    size_t max_triangles() const { return max_triangles_; }

    MeshLoadResult finish(bool has_colors)
    {
        if (vertices_.empty())
            return error("The file has no triangles");

        MeshLoadResult result;
        result.has_colors = has_colors;
        if (has_colors)
        {
            std::vector<spectra::SceneMeshVertex> white = vertices_;
            for (auto& vertex : white)
                vertex.rgba = 0xFFFFFFFFu;
            result.plain = make_scene_mesh(std::move(white), indices_);
        }
        result.data = make_scene_mesh(std::move(vertices_), std::move(indices_));
        if (!has_colors)
            result.plain = result.data;
        result.ok = true;
        return result;
    }

    MeshLoadResult too_many() const
    {
        return error("More than " + std::to_string(max_triangles_) + " triangles");
    }

    static MeshLoadResult error(std::string text)
    {
        MeshLoadResult result;
        result.error = std::move(text);
        return result;
    }

   private:
    size_t                                max_triangles_;
    size_t                                triangles_seen_{0};
    std::vector<spectra::SceneMeshVertex> vertices_;
    std::vector<uint32_t>                 indices_;
};

}   // namespace spectra::adapters::ros2
