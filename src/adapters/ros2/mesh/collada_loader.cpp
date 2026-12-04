#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <unordered_map>

#include <tinyxml2.h>

#include "mesh/mesh_builder.hpp"

namespace spectra::adapters::ros2
{

namespace
{
using tinyxml2::XMLElement;

constexpr size_t kMaxNodeDepth = 64;
constexpr size_t kMaxNodes     = 100'000;   // visited, so instances count each time

// Rows of a 3x4 matrix.
struct Affine
{
    std::array<double, 12> m{1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0};

    Affine operator*(const Affine& b) const
    {
        Affine out;
        for (size_t row = 0; row < 3; ++row)
        {
            for (size_t column = 0; column < 4; ++column)
            {
                double sum = column == 3 ? m[row * 4 + 3] : 0.0;
                for (size_t k = 0; k < 3; ++k)
                    sum += m[row * 4 + k] * b.m[k * 4 + column];
                out.m[row * 4 + column] = sum;
            }
        }
        return out;
    }

    spectra::vec3 point(const spectra::vec3& p) const
    {
        return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3],
                m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
                m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
    }

    // The inverse transpose up to a factor: the cofactors.
    spectra::vec3 normal(const spectra::vec3& n) const
    {
        const spectra::vec3 a{m[0], m[1], m[2]};
        const spectra::vec3 b{m[4], m[5], m[6]};
        const spectra::vec3 c{m[8], m[9], m[10]};
        const spectra::vec3 ra = spectra::vec3_cross(b, c);
        const spectra::vec3 rb = spectra::vec3_cross(c, a);
        const spectra::vec3 rc = spectra::vec3_cross(a, b);
        const spectra::vec3 out{spectra::vec3_dot(ra, n),
                                spectra::vec3_dot(rb, n),
                                spectra::vec3_dot(rc, n)};
        // A mirrored node turns the cofactors inside out.
        return spectra::vec3_dot(a, ra) < 0.0 ? -out : out;
    }
};

struct Source
{
    std::vector<float> values;
    uint64_t           offset{0};   // both below 2^32, as are the indices:
    uint64_t           stride{3};   // read() cannot overflow

    bool read(uint64_t index, spectra::vec3& out) const
    {
        const uint64_t at = offset + index * stride;
        if (at + 3 > values.size())
            return false;
        out = {values[at], values[at + 1], values[at + 2]};
        return true;
    }
};

// Triangles of one material, three corners each, in the geometry's frame.
struct Primitive
{
    std::string                symbol;
    std::vector<spectra::vec3> corners;
    std::vector<spectra::vec3> normals;   // empty or one per corner
};

using Geometry = std::vector<Primitive>;
using Elements = std::unordered_map<std::string, const XMLElement*>;

std::string attribute(const XMLElement* element, const char* name)
{
    const char* value = element != nullptr ? element->Attribute(name) : nullptr;
    return value != nullptr ? value : "";
}

// "#id" without the '#'.  Other documents are not read.
std::string reference(const XMLElement* element, const char* name)
{
    const std::string value = attribute(element, name);
    return !value.empty() && value.front() == '#' ? value.substr(1) : std::string{};
}

std::string_view text_of(const XMLElement* element)
{
    const char* text = element != nullptr ? element->GetText() : nullptr;
    return text != nullptr ? std::string_view(text) : std::string_view{};
}

const XMLElement* child(const XMLElement* element, const char* name)
{
    return element != nullptr ? element->FirstChildElement(name) : nullptr;
}

const XMLElement* find(const Elements& elements, const std::string& id)
{
    const auto it = elements.find(id);
    return it != elements.end() ? it->second : nullptr;
}

template <typename T>
bool parse_list(std::string_view text, std::vector<T>& out)
{
    for (std::string_view token = next_mesh_token(text); !token.empty();
         token                  = next_mesh_token(text))
    {
        T value{};
        if (!parse_mesh_number(token, value))
            return false;
        out.push_back(value);
    }
    return true;
}

template <size_t N>
bool parse_fixed(const XMLElement* element, std::array<double, N>& out)
{
    std::string_view text = text_of(element);
    for (double& value : out)
    {
        if (!parse_mesh_number(next_mesh_token(text), value) || !std::isfinite(value))
            return false;
    }
    return true;
}

class ColladaReader
{
   public:
    explicit ColladaReader(const MeshLoadOptions& options) : options_(options), builder_(options) {}

    MeshLoadResult read(std::string_view xml)
    {
        if (document_.Parse(xml.data(), xml.size()) != tinyxml2::XML_SUCCESS)
            return MeshBuilder::error(std::string("Invalid XML: ") + document_.ErrorName());
        const XMLElement* root = document_.FirstChildElement("COLLADA");
        if (root == nullptr)
            return MeshBuilder::error("Not a COLLADA file");

        collect(root, "library_geometries", "geometry", geometries_);
        collect(root, "library_materials", "material", materials_);
        collect(root, "library_effects", "effect", effects_);
        collect(root, "library_visual_scenes", "visual_scene", scenes_);
        for (const XMLElement* library = child(root, "library_nodes"); library != nullptr;
             library                   = library->NextSiblingElement("library_nodes"))
            collect_nodes(library, 0);
        for (const auto& [id, scene] : scenes_)
            collect_nodes(scene, 0);

        const Affine      base     = root_transform(root);
        const XMLElement* instance = child(child(root, "scene"), "instance_visual_scene");
        const XMLElement* scene    = find(scenes_, reference(instance, "url"));
        if (scene == nullptr)
            scene = child(child(root, "library_visual_scenes"), "visual_scene");

        bool ok = true;
        if (scene != nullptr)
        {
            for (const XMLElement* node = child(scene, "node"); ok && node != nullptr;
                 node                   = node->NextSiblingElement("node"))
                ok = add_node(node, base, 0);
        }
        else
        {
            // No scene: every geometry, untransformed.
            for (const XMLElement* library = child(root, "library_geometries"); library != nullptr;
                 library                   = library->NextSiblingElement("library_geometries"))
            {
                for (const XMLElement* geometry = child(library, "geometry");
                     ok && geometry != nullptr;
                     geometry = geometry->NextSiblingElement("geometry"))
                    ok = add_geometry(geometry, nullptr, base);
            }
        }
        return ok ? builder_.finish(has_colors_) : MeshBuilder::error(error_);
    }

   private:
    bool fail(std::string error)
    {
        error_ = std::move(error);
        return false;
    }

    static void collect(const XMLElement* root,
                        const char*       library,
                        const char*       item,
                        Elements&         out)
    {
        for (const XMLElement* list = child(root, library); list != nullptr;
             list                   = list->NextSiblingElement(library))
        {
            for (const XMLElement* element = child(list, item); element != nullptr;
                 element                   = element->NextSiblingElement(item))
                out.emplace(attribute(element, "id"), element);
        }
    }

    void collect_nodes(const XMLElement* parent, size_t depth)
    {
        if (depth > kMaxNodeDepth)
            return;
        for (const XMLElement* node = child(parent, "node"); node != nullptr;
             node                   = node->NextSiblingElement("node"))
        {
            nodes_.emplace(attribute(node, "id"), node);
            collect_nodes(node, depth + 1);
        }
    }

    Affine root_transform(const XMLElement* root) const
    {
        const XMLElement* asset = child(root, "asset");
        double            metre = 1.0;
        if (!parse_mesh_number(attribute(child(asset, "unit"), "meter"), metre)
            || !std::isfinite(metre) || metre <= 0.0)
            metre = 1.0;

        std::string_view       text = text_of(child(asset, "up_axis"));
        const std::string_view up   = next_mesh_token(text);
        Affine                 out;
        if (!options_.ignore_up_axis && up == "X_UP")
            out.m = {0.0, -1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 1.0, 0.0, 0.0, 0.0};
        else if (!options_.ignore_up_axis && up != "Z_UP")   // Y_UP is the default
            out.m = {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
        for (double& value : out.m)
            value *= metre;
        return out;
    }

    // `out` times the node's transform elements, in document order.
    bool node_transform(const XMLElement* node, Affine& out)
    {
        for (const XMLElement* element = node->FirstChildElement(); element != nullptr;
             element                   = element->NextSiblingElement())
        {
            const std::string_view name = element->Name();
            Affine                 step;
            bool                   valid = true;
            if (name == "matrix")
            {
                std::array<double, 16> v{};
                valid = parse_fixed(element, v);
                std::copy_n(v.begin(), 12, step.m.begin());
            }
            else if (name == "translate")
            {
                std::array<double, 3> v{};
                valid = parse_fixed(element, v);
                for (size_t i = 0; i < 3; ++i)
                    step.m[i * 4 + 3] = v[i];
            }
            else if (name == "scale")
            {
                std::array<double, 3> v{};
                valid = parse_fixed(element, v);
                for (size_t i = 0; i < 3; ++i)
                    step.m[i * 5] = v[i];
            }
            else if (name == "rotate")
            {
                std::array<double, 4> v{};
                valid = parse_fixed(element, v);
                const spectra::quat q =
                    spectra::quat_from_axis_angle({v[0], v[1], v[2]},
                                                  v[3] * std::numbers::pi / 180.0);
                const spectra::vec3 columns[3]{spectra::quat_rotate(q, {1.0, 0.0, 0.0}),
                                               spectra::quat_rotate(q, {0.0, 1.0, 0.0}),
                                               spectra::quat_rotate(q, {0.0, 0.0, 1.0})};
                for (size_t i = 0; i < 3; ++i)
                {
                    step.m[i]     = columns[i].x;
                    step.m[4 + i] = columns[i].y;
                    step.m[8 + i] = columns[i].z;
                }
            }
            else if (name == "lookat" || name == "skew")
            {
                return fail("COLLADA <" + std::string(name) + "> is not supported");
            }
            else
            {
                continue;
            }
            if (!valid)
                return fail("Invalid COLLADA <" + std::string(name) + ">");
            out = out * step;
        }
        return true;
    }

    bool add_node(const XMLElement* node, const Affine& parent, size_t depth)
    {
        if (depth > kMaxNodeDepth)
            return fail("COLLADA nodes are nested too deeply");
        if (++nodes_visited_ > kMaxNodes)
            return fail("Too many COLLADA nodes");

        Affine transform = parent;
        if (!node_transform(node, transform))
            return false;
        for (const XMLElement* element = node->FirstChildElement(); element != nullptr;
             element                   = element->NextSiblingElement())
        {
            const std::string_view name = element->Name();
            if (name == "node")
            {
                if (!add_node(element, transform, depth + 1))
                    return false;
            }
            else if (name == "instance_node")
            {
                const XMLElement* target = find(nodes_, reference(element, "url"));
                if (target != nullptr && !add_node(target, transform, depth + 1))
                    return false;
            }
            else if (name == "instance_geometry")
            {
                if (++nodes_visited_ > kMaxNodes)
                    return fail("Too many COLLADA nodes");
                const XMLElement* target = find(geometries_, reference(element, "url"));
                if (target == nullptr)
                    return fail("COLLADA geometry '" + attribute(element, "url") + "' is missing");
                if (!add_geometry(target, element, transform))
                    return false;
            }
        }
        return true;
    }

    // The diffuse colour of the material bound to `symbol`.
    std::optional<spectra::Color> bound_color(const XMLElement*  instance,
                                              const std::string& symbol) const
    {
        std::string       material = symbol;   // without bindings, the id itself
        const XMLElement* binds    = child(child(instance, "bind_material"), "technique_common");
        for (const XMLElement* bind = child(binds, "instance_material"); bind != nullptr;
             bind                   = bind->NextSiblingElement("instance_material"))
        {
            if (attribute(bind, "symbol") == symbol)
                material = reference(bind, "target");
        }
        const XMLElement* use       = child(find(materials_, material), "instance_effect");
        const XMLElement* effect    = find(effects_, reference(use, "url"));
        const XMLElement* technique = child(child(effect, "profile_COMMON"), "technique");
        for (const char* shading : {"phong", "lambert", "blinn"})
        {
            const XMLElement* color = child(child(child(technique, shading), "diffuse"), "color");
            std::array<double, 3> rgb{};
            if (color != nullptr && parse_fixed(color, rgb))
                return spectra::Color{static_cast<float>(rgb[0]),
                                      static_cast<float>(rgb[1]),
                                      static_cast<float>(rgb[2]),
                                      1.0f};
        }
        return std::nullopt;
    }

    bool add_geometry(const XMLElement* element,
                      const XMLElement* instance,
                      const Affine&     transform)
    {
        auto it = parsed_.find(element);
        if (it == parsed_.end())
        {
            Geometry geometry;
            if (!parse_geometry(element, geometry))
                return false;
            it = parsed_.emplace(element, std::move(geometry)).first;
        }
        for (const Primitive& primitive : it->second)
        {
            const auto     color = bound_color(instance, primitive.symbol);
            const uint32_t rgba  = color ? pack_scene_rgba(*color) : 0xFFFFFFFFu;
            has_colors_          = has_colors_ || color.has_value();
            for (size_t i = 0; i + 2 < primitive.corners.size(); i += 3)
            {
                spectra::vec3 corners[3];
                spectra::vec3 normals[3];
                for (size_t k = 0; k < 3; ++k)
                {
                    corners[k] = transform.point(primitive.corners[i + k]);
                    if (!primitive.normals.empty())
                        normals[k] = transform.normal(primitive.normals[i + k]);
                }
                if (!builder_.add_triangle(corners,
                                           primitive.normals.empty() ? nullptr : normals,
                                           rgba))
                    return fail(builder_.too_many().error);
            }
        }
        return true;
    }

    bool parse_source(const XMLElement* element, Source& out)
    {
        if (!parse_list(text_of(child(element, "float_array")), out.values))
            return fail("Invalid number in a COLLADA <float_array>");
        const XMLElement* accessor = child(child(element, "technique_common"), "accessor");
        const auto        number   = [&](const char* name, uint32_t fallback)
        {
            uint32_t value = 0;
            return parse_mesh_number(attribute(accessor, name), value) ? value : fallback;
        };
        out.offset = number("offset", 0);
        out.stride = number("stride", 3);
        return true;
    }

    bool parse_geometry(const XMLElement* element, Geometry& out)
    {
        const XMLElement* mesh = child(element, "mesh");
        if (mesh == nullptr)
            return true;   // splines and the like

        std::unordered_map<std::string, Source> sources;
        for (const XMLElement* source = child(mesh, "source"); source != nullptr;
             source                   = source->NextSiblingElement("source"))
        {
            if (child(source, "float_array") != nullptr
                && !parse_source(source, sources[attribute(source, "id")]))
                return false;
        }
        const auto source_of = [&](const XMLElement* input) -> const Source*
        {
            const auto it = sources.find(reference(input, "source"));
            return it != sources.end() ? &it->second : nullptr;
        };

        // <vertices> stands for the sources indexed by VERTEX.
        const Source*     vertex_positions = nullptr;
        const Source*     vertex_normals   = nullptr;
        const XMLElement* vertices         = child(mesh, "vertices");
        for (const XMLElement* input = child(vertices, "input"); input != nullptr;
             input                   = input->NextSiblingElement("input"))
        {
            if (attribute(input, "semantic") == "POSITION")
                vertex_positions = source_of(input);
            else if (attribute(input, "semantic") == "NORMAL")
                vertex_normals = source_of(input);
        }

        for (const XMLElement* list = mesh->FirstChildElement(); list != nullptr;
             list                   = list->NextSiblingElement())
        {
            const std::string_view kind = list->Name();
            if (kind != "triangles" && kind != "polylist" && kind != "polygons"
                && kind != "tristrips" && kind != "trifans")
                continue;
            if (vertex_positions == nullptr)
                return fail("COLLADA mesh without positions");
            out.emplace_back();
            if (!parse_primitive(list,
                                 kind,
                                 *vertex_positions,
                                 vertex_normals,
                                 source_of,
                                 out.back()))
                return false;
        }
        return true;
    }

    template <typename SourceOf>
    bool parse_primitive(const XMLElement* element,
                         std::string_view  kind,
                         const Source&     positions,
                         const Source*     normals,   // of <vertices>, or null
                         const SourceOf&   source_of,
                         Primitive&        out)
    {
        out.symbol = attribute(element, "material");

        size_t stride        = 1;
        size_t vertex_offset = 0;
        size_t normal_offset = 0;
        bool   own_normals   = false;
        for (const XMLElement* input = child(element, "input"); input != nullptr;
             input                   = input->NextSiblingElement("input"))
        {
            uint32_t offset = 0;
            if (!parse_mesh_number(attribute(input, "offset"), offset) || offset > 64)
                return fail("Invalid offset of a COLLADA <input>");
            stride = std::max(stride, size_t{offset} + 1);
            if (attribute(input, "semantic") == "VERTEX")
            {
                vertex_offset = offset;
                if (!own_normals)
                    normal_offset = offset;
            }
            else if (attribute(input, "semantic") == "NORMAL")
            {
                own_normals   = true;
                normals       = source_of(input);
                normal_offset = offset;
            }
        }

        std::vector<uint32_t> p;
        const auto            corner = [&](size_t index)
        {
            spectra::vec3 value;
            if (!positions.read(p[index * stride + vertex_offset], value))
                return fail("COLLADA index out of range");
            out.corners.push_back(value);
            if (normals == nullptr)
                return true;
            if (!normals->read(p[index * stride + normal_offset], value))
                return fail("COLLADA index out of range");
            out.normals.push_back(value);
            return true;
        };
        const auto triangle = [&](size_t a, size_t b, size_t c)
        {
            if (++parsed_triangles_ > builder_.max_triangles())
                return fail(builder_.too_many().error);
            return corner(a) && corner(b) && corner(c);
        };
        const auto fan = [&](size_t first, size_t count)
        {
            for (size_t i = 2; i < count; ++i)
            {
                if (!triangle(first, first + i - 1, first + i))
                    return false;
            }
            return true;
        };

        std::vector<uint32_t> counts;
        if (kind == "polylist" && !parse_list(text_of(child(element, "vcount")), counts))
            return fail("Invalid COLLADA <vcount>");

        for (const XMLElement* list = child(element, "p"); list != nullptr;
             list                   = list->NextSiblingElement("p"))
        {
            p.clear();
            if (!parse_list(text_of(list), p))
                return fail("Invalid index in a COLLADA <p>");
            const size_t corners = p.size() / stride;
            if (kind == "triangles")
            {
                for (size_t i = 0; i + 2 < corners; i += 3)
                {
                    if (!triangle(i, i + 1, i + 2))
                        return false;
                }
            }
            else if (kind == "polylist")
            {
                size_t first = 0;
                for (const uint32_t count : counts)
                {
                    if (count > corners - first)
                        return fail("COLLADA <vcount> does not match <p>");
                    if (!fan(first, count))
                        return false;
                    first += count;
                }
            }
            else if (kind == "tristrips")
            {
                for (size_t i = 2; i < corners; ++i)
                {
                    const bool odd = i % 2 == 1;
                    if (!triangle(odd ? i - 1 : i - 2, odd ? i - 2 : i - 1, i))
                        return false;
                }
            }
            else if (!fan(0, corners))   // polygons, trifans
            {
                return false;
            }
        }
        return true;
    }

    const MeshLoadOptions& options_;
    MeshBuilder            builder_;
    tinyxml2::XMLDocument  document_;
    std::string            error_;
    bool                   has_colors_{false};
    size_t                 nodes_visited_{0};
    size_t                 parsed_triangles_{0};

    Elements                                        geometries_;
    Elements                                        materials_;
    Elements                                        effects_;
    Elements                                        scenes_;
    Elements                                        nodes_;
    std::unordered_map<const XMLElement*, Geometry> parsed_;
};
}   // namespace

MeshLoadResult parse_collada(std::string_view xml, const MeshLoadOptions& options)
{
    return ColladaReader(options).read(xml);
}

}   // namespace spectra::adapters::ros2
