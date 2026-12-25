#include "scene/scene_pick.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace spectra::adapters::ros2
{

namespace
{
using spectra::Ray;
using spectra::vec3;

constexpr double kInf          = std::numeric_limits<double>::infinity();
constexpr double kBesidePixels = 5.0;   // how far beside a thin thing a click still counts
constexpr double kPointPixels  = 2.0;   // less in a cloud, which has points everywhere
constexpr double kMinDirection = 1e-12;

// The nearest hits of one entity.
struct Hits
{
    double on{kInf};
    double beside{kInf};
};

// Where a ray enters the box, 0 from inside.
bool hits_box(const Ray& ray, const vec3& low, const vec3& high, double& t)
{
    double t_min = 0.0;
    double t_max = kInf;
    for (int axis = 0; axis < 3; ++axis)
    {
        const double origin    = ray.origin[axis];
        const double direction = ray.direction[axis];
        if (std::abs(direction) < kMinDirection)
        {
            if (origin < low[axis] || origin > high[axis])
                return false;
            continue;
        }
        const double t1 = (low[axis] - origin) / direction;
        const double t2 = (high[axis] - origin) / direction;
        t_min           = std::max(t_min, std::min(t1, t2));
        t_max           = std::min(t_max, std::max(t1, t2));
        if (!(t_min <= t_max))
            return false;
    }
    t = t_min;
    return true;
}

// The nearest t >= 0 of a t^2 + 2 b t + c = 0 that `valid` accepts.
template <typename Valid>
void quadratic_hit(double a, double b, double c, const Valid& valid, double& best)
{
    const double root = b * b - a * c;
    if (std::abs(a) < kMinDirection || root < 0.0)
        return;
    for (const double t : {(-b - std::sqrt(root)) / a, (-b + std::sqrt(root)) / a})
    {
        if (t >= 0.0 && t < best && valid(t))
            best = t;
    }
}

// The built-in meshes, one unit across.  t is kInf when the ray passes by.
double hit_primitive(ScenePrimitive primitive, const Ray& ray)
{
    const vec3& o    = ray.origin;
    const vec3& d    = ray.direction;
    double      best = kInf;

    const auto z_at   = [&](double t) { return o.z + d.z * t; };
    const auto inside = [&](double t) { return std::abs(z_at(t)) <= 0.5; };
    const auto cap    = [&](double z)
    {
        if (std::abs(d.z) < kMinDirection)
            return;
        const double t = (z - o.z) / d.z;
        const double x = o.x + d.x * t;
        const double y = o.y + d.y * t;
        if (t >= 0.0 && t < best && x * x + y * y <= 0.25)
            best = t;
    };

    switch (primitive)
    {
        case ScenePrimitive::None:
            break;
        case ScenePrimitive::Cube:
            if (double t = 0.0; hits_box(ray, {-0.5, -0.5, -0.5}, {0.5, 0.5, 0.5}, t))
                best = t;
            break;
        case ScenePrimitive::Sphere:
            quadratic_hit(
                spectra::vec3_dot(d, d),
                spectra::vec3_dot(o, d),
                spectra::vec3_dot(o, o) - 0.25,
                [](double) { return true; },
                best);
            break;
        case ScenePrimitive::Cylinder:
            quadratic_hit(d.x * d.x + d.y * d.y,
                          o.x * d.x + o.y * d.y,
                          o.x * o.x + o.y * o.y - 0.25,
                          inside,
                          best);
            cap(-0.5);
            cap(0.5);
            break;
        case ScenePrimitive::Cone:
        {
            // The radius is half the way down from the tip.
            const double down = 0.5 - o.z;
            quadratic_hit(d.x * d.x + d.y * d.y - d.z * d.z * 0.25,
                          o.x * d.x + o.y * d.y + down * d.z * 0.25,
                          o.x * o.x + o.y * o.y - down * down * 0.25,
                          inside,
                          best);
            cap(-0.5);
            break;
        }
    }
    return best;
}

// The ray in the space of a 3x4 affine transform; distances along it stay the same.
std::optional<Ray> into(const std::array<double, 12>& m, const Ray& ray)
{
    const vec3   x{m[0], m[4], m[8]};
    const vec3   y{m[1], m[5], m[9]};
    const vec3   z{m[2], m[6], m[10]};
    const vec3   yz  = spectra::vec3_cross(y, z);
    const double det = spectra::vec3_dot(x, yz);
    if (!std::isfinite(det) || det == 0.0)
        return std::nullopt;
    const vec3 zx    = spectra::vec3_cross(z, x);
    const vec3 xy    = spectra::vec3_cross(x, y);
    const auto solve = [&](const vec3& v)
    {
        return vec3{spectra::vec3_dot(yz, v) / det,
                    spectra::vec3_dot(zx, v) / det,
                    spectra::vec3_dot(xy, v) / det};
    };
    return Ray{solve(ray.origin - vec3{m[3], m[7], m[11]}), solve(ray.direction)};
}

// A flat marker has a scale of 0; it still has a front.
double not_zero(double scale)
{
    return std::abs(scale) < 1e-6 ? 1e-6 : scale;
}

double hit_triangle(const Ray& ray, const vec3& a, const vec3& b, const vec3& c)
{
    const vec3   ab  = b - a;
    const vec3   ac  = c - a;
    const vec3   p   = spectra::vec3_cross(ray.direction, ac);
    const double det = spectra::vec3_dot(ab, p);
    if (det == 0.0)
        return kInf;
    const vec3   from_a = ray.origin - a;
    const double u      = spectra::vec3_dot(from_a, p) / det;
    if (!(u >= 0.0 && u <= 1.0))
        return kInf;
    const vec3   q = spectra::vec3_cross(from_a, ab);
    const double v = spectra::vec3_dot(ray.direction, q) / det;
    if (!(v >= 0.0 && u + v <= 1.0))
        return kInf;
    const double t = spectra::vec3_dot(ac, q) / det;
    return t >= 0.0 ? t : kInf;
}

// A line from a to b, `radius` metres thick to each side.  The ray's direction is a unit
// vector.
void hit_segment(const Ray&        ray,
                 const vec3&       a,
                 const vec3&       b,
                 double            radius,
                 double            radius_pixels,
                 double            beside_pixels,
                 const ScenePixel& pixel,
                 Hits&             hits)
{
    const vec3   ab       = b - a;
    const vec3   from     = a - ray.origin;
    const double along    = spectra::vec3_dot(ab, ray.direction);
    const double length   = spectra::vec3_dot(ab, ab);
    const double a_at     = spectra::vec3_dot(from, ray.direction);
    const double divisor  = length - along * along;
    double       fraction = 0.0;   // where on the segment the ray is nearest
    if (divisor > length * 1e-9)
        fraction = std::clamp((a_at * along - spectra::vec3_dot(from, ab)) / divisor, 0.0, 1.0);

    const vec3   point = from + ab * fraction;
    const double t     = spectra::vec3_dot(point, ray.direction);
    if (!(t >= 0.0))
        return;
    const double distance = spectra::vec3_length(point - ray.direction * t);
    const double size     = pixel.at(t);
    const double thick    = std::max(radius, radius_pixels * size);
    if (distance <= thick)
        hits.on = std::min(hits.on, t);
    else if (distance <= thick + beside_pixels * size)
        hits.beside = std::min(hits.beside, t);
}

// A rectangle in the XY plane, one unit wide and high, in its own space.
double hit_picture(const Ray& ray, const SceneImage* image)
{
    if (std::abs(ray.direction.z) < kMinDirection)
        return kInf;
    const double t = -ray.origin.z / ray.direction.z;
    const double u = ray.origin.x + ray.direction.x * t + 0.5;
    const double v = ray.origin.y + ray.direction.y * t + 0.5;
    if (!(t >= 0.0 && u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0))
        return kInf;
    if (image != nullptr && image->data && image->data->width > 0 && image->data->height > 0)
    {
        // Nothing is seen of a pixel without colour.
        const auto&  data   = *image->data;
        const auto   column = std::min(static_cast<size_t>(u * data.width), size_t{data.width} - 1);
        const double down   = image->flip_v ? v : 1.0 - v;
        const auto row = std::min(static_cast<size_t>(down * data.height), size_t{data.height} - 1);
        const size_t byte = (row * data.width + column) * 4 + 3;
        if (byte < data.rgba.size() && data.rgba[byte] == 0)
            return kInf;
    }
    return t;
}
}   // namespace

std::optional<ScenePickHit> pick_scene_entity(const SceneEntity& entity,
                                              const Ray&         world,
                                              const ScenePixel&  pixel)
{
    if (entity.color.a <= 0.0f)
        return std::nullopt;

    // Out of the way of most entities, and what makes the tiny ones clickable.
    const SceneBounds box = scene_entity_bounds(entity);
    if (!box.valid)
        return std::nullopt;
    const vec3   middle    = (box.min + box.max) * 0.5;
    const double half_size = spectra::vec3_length(box.max - middle);
    const double box_at    = spectra::vec3_dot(middle - world.origin, world.direction);
    const double past      = spectra::vec3_length(world.origin + world.direction * box_at - middle);
    const double margin    = kBesidePixels * pixel.at(std::max(box_at + half_size, 0.0));
    if (!std::isfinite(half_size) || past > half_size + margin || box_at + half_size < 0.0)
        return std::nullopt;

    // The entity's own space, without its scale: metres stay metres.
    const spectra::Transform inverse = entity.transform.inverse();
    const Ray                ray{inverse.transform_point(world.origin),
                  spectra::vec3_normalize(spectra::quat_rotate(inverse.rotation, world.direction))};
    const auto               scaled = into({not_zero(entity.scale.x),
                                            0,
                                            0,
                                            0,
                                            0,
                                            not_zero(entity.scale.y),
                                            0,
                                            0,
                                            0,
                                            0,
                                            not_zero(entity.scale.z),
                                            0},
                             ray);

    Hits hits;
    bool shape = false;   // it has more than a label

    if (entity.instances.has_value())
    {
        shape = true;
        if (entity.instances->data)
        {
            for (const auto& instance : entity.instances->data->instances)
            {
                std::array<double, 12> rows{};
                std::copy(std::begin(instance.rows), std::end(instance.rows), rows.begin());
                if (const auto local = into(rows, ray))
                    hits.on = std::min(hits.on, hit_primitive(entity.primitive, *local));
            }
        }
    }
    else if (entity.primitive != ScenePrimitive::None)
    {
        shape = true;
        if (scaled)
            hits.on = std::min(hits.on, hit_primitive(entity.primitive, *scaled));
    }

    if (entity.mesh.has_value() && entity.mesh->data)
    {
        shape = true;
        if (scaled)
        {
            const auto& mesh   = *entity.mesh->data;
            const auto  corner = [&](size_t i)
            {
                const auto& p = mesh.vertices[mesh.indices[i]].position;
                return vec3{p[0], p[1], p[2]};
            };
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
                hits.on = std::min(hits.on,
                                   hit_triangle(*scaled, corner(i), corner(i + 1), corner(i + 2)));
        }
    }

    if (entity.arrow.has_value())
    {
        shape               = true;
        const auto& arrow   = *entity.arrow;
        const vec3  forward = spectra::vec3_normalize(arrow.direction);
        const vec3  neck    = arrow.origin + forward * arrow.shaft_length;
        hit_segment(ray,
                    arrow.origin,
                    neck,
                    arrow.shaft_width * 0.5,
                    0.0,
                    kBesidePixels,
                    pixel,
                    hits);
        // The cone at half its height is half as wide.
        hit_segment(ray,
                    neck,
                    neck + forward * arrow.head_length,
                    arrow.head_width * 0.25,
                    0.0,
                    kBesidePixels,
                    pixel,
                    hits);
    }

    if (entity.axes.has_value())
    {
        shape               = true;
        const double length = entity.axes->length;
        for (const vec3& tip : {vec3{length, 0, 0}, vec3{0, length, 0}, vec3{0, 0, length}})
            hit_segment(ray, {}, tip, length * 0.025, 0.0, kBesidePixels, pixel, hits);
    }

    if (entity.polyline.has_value() && entity.polyline->data)
    {
        shape              = true;
        const auto&  line  = *entity.polyline;
        const auto&  items = line.data->points;
        const double half  = line.width * 0.5;
        for (size_t i = 0; i + 1 < items.size(); i += line.segments ? 2 : 1)
            hit_segment(ray,
                        {items[i].x, items[i].y, items[i].z},
                        {items[i + 1].x, items[i + 1].y, items[i + 1].z},
                        line.width_in_metres ? half : 0.0,
                        line.width_in_metres ? 0.0 : half,
                        kBesidePixels,
                        pixel,
                        hits);
    }

    if (entity.point_set.has_value() && entity.point_set->data)
    {
        shape             = true;
        const auto&  set  = *entity.point_set;
        const double half = set.point_size * 0.5;
        for (const auto& item : set.data->points)
        {
            const vec3 at{item.x, item.y, item.z};
            hit_segment(ray,
                        at,
                        at,
                        set.size_in_metres ? half : 0.0,
                        set.size_in_metres ? 0.0 : half,
                        kPointPixels,
                        pixel,
                        hits);
        }
    }

    // Tiny on the screen, or only a label.
    if (hits.on == kInf && (!shape || half_size <= margin) && !entity.image.has_value())
        hits.beside = std::min(hits.beside, std::max(box_at, 0.0));

    if (entity.image.has_value() || entity.billboard.has_value())
    {
        const vec3   size = entity.image.has_value()
                                ? entity.scale
                                : vec3{entity.billboard->width, entity.billboard->height, 1.0};
        const auto   flat = into({size.x, 0, 0, 0, 0, size.y, 0, 0, 0, 0, 1.0, 0}, ray);
        const double t = flat ? hit_picture(*flat, entity.image ? &*entity.image : nullptr) : kInf;
        if (t < kInf && hits.on == kInf && hits.beside == kInf)
            return ScenePickHit{ScenePickHit::Kind::Map, t};
    }

    if (hits.on == kInf && hits.beside == kInf)
        return std::nullopt;
    if (entity.type == "grid")
        return ScenePickHit{ScenePickHit::Kind::Grid, std::min(hits.on, hits.beside)};
    if (hits.on < kInf)
        return ScenePickHit{ScenePickHit::Kind::On, hits.on};
    return ScenePickHit{ScenePickHit::Kind::Beside, hits.beside};
}

}   // namespace spectra::adapters::ros2
