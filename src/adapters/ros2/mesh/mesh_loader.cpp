#include "mesh/mesh_loader.hpp"

#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <unordered_map>

#include "mesh/mesh_builder.hpp"

namespace spectra::adapters::ros2
{

namespace
{
constexpr size_t kMaxColladaBytes  = size_t{128} << 20;   // the XML tree is several times larger
constexpr size_t kMaxMaterialBytes = size_t{4} << 20;

uint32_t read_u32(const char* bytes)
{
    uint32_t value = 0;
    for (int i = 3; i >= 0; --i)
        value = (value << 8) | static_cast<uint8_t>(bytes[i]);
    return value;
}

MeshLoadResult parse_binary_stl(std::string_view       bytes,
                                uint32_t               triangles,
                                const MeshLoadOptions& options)
{
    MeshBuilder builder(options);
    for (size_t t = 0; t < triangles; ++t)
    {
        // Normal, three corners, two attribute bytes.  The normal is often zero
        // or wrong, so it is computed from the corners.
        const char*   record = bytes.data() + 84 + t * 50;
        spectra::vec3 corners[3];
        for (size_t i = 0; i < 3; ++i)
        {
            const auto value = [&](size_t axis) {
                return static_cast<double>(
                    std::bit_cast<float>(read_u32(record + 12 + i * 12 + axis * 4)));
            };
            corners[i] = {value(0), value(1), value(2)};
        }
        if (!builder.add_triangle(corners, nullptr))
            return builder.too_many();
    }
    return builder.finish(false);
}

MeshLoadResult parse_ascii_stl(std::string_view text, const MeshLoadOptions& options)
{
    MeshBuilder   builder(options);
    spectra::vec3 corners[3];
    size_t        count   = 0;
    bool          in_loop = false;
    for (std::string_view token = next_mesh_token(text); !token.empty();
         token                  = next_mesh_token(text))
    {
        if (token == "loop")
        {
            in_loop = true;
            count   = 0;
        }
        else if (token == "vertex" && in_loop)
        {
            spectra::vec3 corner;
            if (!parse_mesh_number(next_mesh_token(text), corner.x)
                || !parse_mesh_number(next_mesh_token(text), corner.y)
                || !parse_mesh_number(next_mesh_token(text), corner.z))
                return MeshBuilder::error("Invalid vertex in ASCII STL");
            if (count == 3)
                return MeshBuilder::error("ASCII STL facet with more than three vertices");
            corners[count++] = corner;
        }
        else if (token == "endloop")
        {
            if (!in_loop || count != 3)
                return MeshBuilder::error("ASCII STL facet without three vertices");
            in_loop = false;
            if (!builder.add_triangle(corners, nullptr))
                return builder.too_many();
        }
    }
    if (in_loop)
        return MeshBuilder::error("ASCII STL file is truncated");
    return builder.finish(false);
}

struct ObjMaterial
{
    spectra::Color color{1.0f, 1.0f, 1.0f, 1.0f};
    bool           has_color{false};
};

std::string_view next_line(std::string_view& text)
{
    const size_t           end  = text.find('\n');
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    return line;
}

// What is left of a line, without the spaces around it: names may have spaces.
std::string rest_of_line(std::string_view line)
{
    while (!line.empty() && is_mesh_space(line.front()))
        line.remove_prefix(1);
    while (!line.empty() && is_mesh_space(line.back()))
        line.remove_suffix(1);
    return std::string(line);
}

void parse_mtl(std::string_view text, std::unordered_map<std::string, ObjMaterial>& materials)
{
    ObjMaterial* current = nullptr;
    while (!text.empty())
    {
        std::string_view       line  = next_line(text);
        const std::string_view token = next_mesh_token(line);
        if (token == "newmtl")
        {
            current = &materials[rest_of_line(line)];
        }
        else if (current != nullptr && token == "Kd")
        {
            float r = 0.0f;
            float g = 0.0f;
            float b = 0.0f;
            if (parse_mesh_number(next_mesh_token(line), r)
                && parse_mesh_number(next_mesh_token(line), g)
                && parse_mesh_number(next_mesh_token(line), b) && std::isfinite(r + g + b))
            {
                current->color     = {r, g, b, current->color.a};
                current->has_color = true;
            }
        }
        else if (current != nullptr && token == "d")
        {
            float alpha = 1.0f;
            if (parse_mesh_number(next_mesh_token(line), alpha) && alpha > 0.0f)
                current->color.a = std::min(alpha, 1.0f);
        }
    }
}

// A 1-based or negative (from the end) OBJ index as an index into `size` items.
bool resolve_obj_index(std::string_view token, size_t size, size_t& out)
{
    int64_t value = 0;
    if (!parse_mesh_number(token, value) || value == 0)
        return false;
    const auto count = static_cast<int64_t>(size);
    if (value < -count || value > count)
        return false;
    out = static_cast<size_t>(value > 0 ? value - 1 : count + value);
    return true;
}

std::optional<std::string> read_file(const std::filesystem::path& path,
                                     size_t                       max_bytes,
                                     std::string&                 error)
{
    // Only regular files: a device or a pipe could block or never end.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        error = "Not a file: " + path.string();
        return std::nullopt;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "Cannot open " + path.string();
        return std::nullopt;
    }
    std::string       bytes;
    std::vector<char> chunk(size_t{1} << 16);
    while (file.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) || file.gcount() > 0)
    {
        bytes.append(chunk.data(), static_cast<size_t>(file.gcount()));
        if (bytes.size() > max_bytes)
        {
            error = path.string() + " is larger than " + std::to_string(max_bytes >> 20) + " MiB";
            return std::nullopt;
        }
    }
    return bytes;
}
}   // namespace

MeshLoadResult parse_stl(std::string_view bytes, const MeshLoadOptions& options)
{
    // "solid" at the start does not make a file ASCII: many binary files have
    // it too.  The size decides.
    const bool     has_header = bytes.size() >= 84;
    const uint32_t triangles  = has_header ? read_u32(bytes.data() + 80) : 0;
    const uint64_t expected   = 84 + static_cast<uint64_t>(triangles) * 50;
    if (has_header && expected == bytes.size())
        return parse_binary_stl(bytes, triangles, options);

    std::string_view start = bytes;
    if (next_mesh_token(start) == "solid"
        && bytes.substr(0, 4096).find("facet") != std::string_view::npos)
        return parse_ascii_stl(bytes, options);

    if (!has_header || expected > bytes.size())
        return MeshBuilder::error("STL file is truncated");
    return parse_binary_stl(bytes, triangles, options);   // with trailing bytes
}

MeshLoadResult parse_obj(std::string_view          text,
                         const MeshLoadOptions&    options,
                         const MeshSideFileReader& read_side_file)
{
    struct Corner
    {
        size_t position{0};
        size_t normal{0};
        bool   has_normal{false};
    };

    MeshBuilder                                  builder(options);
    std::vector<spectra::vec3>                   positions;
    std::vector<spectra::vec3>                   normals;
    std::unordered_map<std::string, ObjMaterial> materials;
    std::vector<Corner>                          face;
    uint32_t                                     rgba       = 0xFFFFFFFFu;
    bool                                         has_colors = false;
    size_t                                       number     = 0;

    while (!text.empty())
    {
        std::string_view       line  = next_line(text);
        const std::string_view token = next_mesh_token(line);
        ++number;
        if (token == "v" || token == "vn")
        {
            spectra::vec3 value;
            if (!parse_mesh_number(next_mesh_token(line), value.x)
                || !parse_mesh_number(next_mesh_token(line), value.y)
                || !parse_mesh_number(next_mesh_token(line), value.z))
                return MeshBuilder::error("Invalid vertex in OBJ line " + std::to_string(number));
            (token == "v" ? positions : normals).push_back(value);
        }
        else if (token == "f")
        {
            face.clear();
            for (std::string_view item = next_mesh_token(line); !item.empty();
                 item                  = next_mesh_token(line))
            {
                Corner       corner;   // v, v/vt, v//vn or v/vt/vn
                const size_t first  = item.find('/');
                const size_t second = first == std::string_view::npos ? std::string_view::npos
                                                                      : item.find('/', first + 1);
                bool         valid =
                    resolve_obj_index(item.substr(0, first), positions.size(), corner.position);
                if (valid && second != std::string_view::npos && second + 1 < item.size())
                {
                    valid =
                        resolve_obj_index(item.substr(second + 1), normals.size(), corner.normal);
                    corner.has_normal = true;
                }
                if (!valid)
                    return MeshBuilder::error("Invalid face in OBJ line " + std::to_string(number));
                face.push_back(corner);
            }
            for (size_t i = 2; i < face.size(); ++i)
            {
                const Corner* const fan[3]{&face[0], &face[i - 1], &face[i]};
                spectra::vec3       corners[3];
                spectra::vec3       corner_normals[3];
                bool                smooth = true;
                for (size_t k = 0; k < 3; ++k)
                {
                    corners[k] = positions[fan[k]->position];
                    smooth     = smooth && fan[k]->has_normal;
                    if (fan[k]->has_normal)
                        corner_normals[k] = normals[fan[k]->normal];
                }
                if (!builder.add_triangle(corners, smooth ? corner_normals : nullptr, rgba))
                    return builder.too_many();
            }
        }
        else if (token == "mtllib" && read_side_file)
        {
            if (const auto library = read_side_file(rest_of_line(line)))
                parse_mtl(*library, materials);
        }
        else if (token == "usemtl")
        {
            const auto found = materials.find(rest_of_line(line));
            const bool known = found != materials.end() && found->second.has_color;
            rgba             = known ? pack_scene_rgba(found->second.color) : 0xFFFFFFFFu;
            has_colors       = has_colors || known;
        }
    }
    return builder.finish(has_colors);
}

MeshLoadResult load_mesh_file(const std::string& path, const MeshLoadOptions& options)
{
    const std::filesystem::path file(path);
    std::string                 extension = file.extension().string();
    std::transform(extension.begin(),
                   extension.end(),
                   extension.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    if (extension != ".stl" && extension != ".obj" && extension != ".dae")
        return MeshBuilder::error("Unsupported mesh format '" + extension
                                  + "' (STL, OBJ and DAE are supported)");

    const size_t max_bytes = extension == ".dae"
                                 ? std::min(options.max_file_bytes, kMaxColladaBytes)
                                 : options.max_file_bytes;
    std::string  error;
    const auto   bytes = read_file(file, max_bytes, error);
    if (!bytes)
        return MeshBuilder::error(error);

    if (extension == ".stl")
        return parse_stl(*bytes, options);
    if (extension == ".dae")
        return parse_collada(*bytes, options);

    size_t libraries = 0;
    return parse_obj(
        *bytes,
        options,
        [&](const std::string& name) -> std::optional<std::string>
        {
            // Next to the OBJ or below it.
            const std::filesystem::path relative(name);
            if (++libraries > 16 || name.empty() || relative.is_absolute()
                || name.find("..") != std::string::npos)
                return std::nullopt;
            std::string ignored;
            return read_file(file.parent_path() / relative, kMaxMaterialBytes, ignored);
        });
}

}   // namespace spectra::adapters::ros2
