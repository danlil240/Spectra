#pragma once

// ─── 3D Shape Series ────────────────────────────────────────────────────────
//
// Renders 3D geometric primitives (boxes, spheres, cylinders, cones, arrows,
// planes) in a 3D axes.  Each shape generates MeshSeries-compatible vertex
// data ({x,y,z, nx,ny,nz} per vertex + triangle indices) and is rendered via
// the existing mesh3d pipeline with Phong lighting.
//
// Easy API:
//   auto& sh = spectra::shapes3d();
//   sh.box(0,0,0, 1,1,1).sphere(3,0,0, 0.5f).arrow3d(0,0,0, 2,2,2);
//
// Object API:
//   auto& sh = ax3d.shapes3d();
//   sh.box(x,y,z, sx,sy,sz).sphere(cx,cy,cz,r);
//
// Animation:
//   spectra::on_update([&](float dt, float t) {
//       sh.clear_shapes();
//       sh.sphere(cos(t)*2, sin(t)*2, 0, 0.5f);
//   });
//
// ─────────────────────────────────────────────────────────────────────────────

#include <cstdint>
#include <span>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <spectra/math3d.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

namespace spectra
{

struct ShapeDef3D
{
    enum class Type
    {
        Box,
        Sphere,
        Cylinder,
        Cone,
        Arrow3D,
        Plane,
    };

    Type  type = Type::Box;
    Color shape_color{0.0f, 0.0f, 0.0f, 0.0f};   // zero-alpha = use series color

    // Geometry params (meaning depends on type):
    //   Box:      cx, cy, cz, sx, sy, sz  (center + half-extents)
    //   Sphere:   cx, cy, cz, radius
    //   Cylinder: x1, y1, z1, x2, y2, z2, radius
    //   Cone:     x1, y1, z1, x2, y2, z2, radius (base)
    //   Arrow3D:  x1, y1, z1, x2, y2, z2, shaft_radius
    //   Plane:    cx, cy, cz, nx, ny, nz, half_size
    double params[7] = {};

    // Tessellation detail
    int segments = 32;

    // Arrow head sizing
    float arrow_head_length_frac = 0.2f;
    float arrow_head_radius_mult = 2.5f;
};

class ShapeSeries3D : public Series
{
   public:
    ShapeSeries3D() = default;

    // ── Shape creation (fluent, returns *this for chaining) ──

    // Add a box centered at (cx,cy,cz) with half-extents (sx,sy,sz).
    ShapeSeries3D& box(double cx, double cy, double cz, double sx, double sy, double sz);

    // Add a sphere at (cx,cy,cz) with radius r.
    ShapeSeries3D& sphere(double cx, double cy, double cz, double r);

    // Add a cylinder from (x1,y1,z1) to (x2,y2,z2) with given radius.
    ShapeSeries3D&
    cylinder(double x1, double y1, double z1, double x2, double y2, double z2, double radius);

    // Add a cone from base (x1,y1,z1) to apex (x2,y2,z2) with base radius.
    ShapeSeries3D&
    cone(double x1, double y1, double z1, double x2, double y2, double z2, double radius);

    // Add a 3D arrow from (x1,y1,z1) to (x2,y2,z2) with shaft radius.
    ShapeSeries3D& arrow3d(double x1,
                           double y1,
                           double z1,
                           double x2,
                           double y2,
                           double z2,
                           double shaft_radius = 0.02);

    // Add a plane at center (cx,cy,cz) with normal (nx,ny,nz) and half_size.
    ShapeSeries3D&
    plane(double cx, double cy, double cz, double nx, double ny, double nz, double half_size = 1.0);

    // ── Per-shape style modifiers (apply to the last added shape) ──

    ShapeSeries3D& shape_color(const Color& c);
    ShapeSeries3D& segments(int n);
    ShapeSeries3D& arrow_head(float length_frac, float radius_mult);

    // ── Bulk operations ──

    ShapeSeries3D& clear_shapes();
    size_t         shape_count() const { return shapes_.size(); }

    // The shape definitions, in the order they were added.
    const std::vector<ShapeDef3D>& shapes() const { return shapes_; }

    // Add a complete shape definition (e.g. one read back from shapes()).
    // Like segments(), fewer than 3 segments are raised to 3.
    ShapeSeries3D& add_shape(const ShapeDef3D& def);

    // ── Geometry access (for renderer — MeshSeries-compatible format) ──

    // Flat vertex data: {x,y,z, nx,ny,nz} per vertex
    // Geometry is generated lazily from the shape definitions on first access
    // after a change, so these are always current (no prior render needed).
    std::span<const float> vertices() const
    {
        ensure_geometry();
        return vertices_;
    }
    // The same with positions relative to `origin`, which keeps those far from
    // zero exact.
    std::vector<float> vertices_relative_to(const vec3& origin) const;
    size_t             vertex_count() const
    {
        ensure_geometry();
        return vertices_.size() / 6;
    }

    // Triangle indices
    std::span<const uint32_t> indices() const
    {
        ensure_geometry();
        return indices_;
    }
    size_t triangle_count() const
    {
        ensure_geometry();
        return indices_.size() / 3;
    }

    // Rebuild mesh geometry from shape definitions.
    void rebuild_geometry();

    // 3D bounds for auto_fit
    vec3 compute_centroid() const;
    void get_bounds(vec3& min_out, vec3& max_out) const;

    // Contiguous index ranges sharing one colour, built by rebuild_geometry()
    // (lazily, together with the geometry, so they always match indices()).
    // A range whose color has zero alpha inherits the series colour.  Adjacent
    // shapes with the same colour are merged, so a series without per-shape
    // colours yields a single range covering all indices.  Each range also
    // names the shapes it covers ([first_shape, first_shape + shape_count) in
    // shape_ranges()), so a translucent range can still be depth-ordered one
    // shape at a time against other series.
    struct DrawRange
    {
        uint32_t first_index = 0;
        uint32_t index_count = 0;
        Color    color{0.0f, 0.0f, 0.0f, 0.0f};
        uint32_t first_shape = 0;
        uint32_t shape_count = 0;

        bool inherits_series_color() const { return color.a <= 0.0f; }
    };
    std::span<const DrawRange> draw_ranges() const
    {
        ensure_geometry();
        return draw_ranges_;
    }

    // Contiguous index block of one generated shape (shapes that produce no
    // triangles are omitted).  Blocks are in shape order and tile indices().
    struct ShapeIndexRange
    {
        uint32_t first_index = 0;
        uint32_t index_count = 0;
    };
    std::span<const ShapeIndexRange> shape_ranges() const
    {
        ensure_geometry();
        return shape_ranges_;
    }

    // True if any shape carries an explicit colour with alpha below 0.99, so
    // the series needs the transparent (sorted, no depth write) path.
    bool has_transparent_shape() const;

    // Material properties (forwarded to pipeline push constants)
    ShapeSeries3D& ambient(float a)
    {
        ambient_ = a;
        return *this;
    }
    ShapeSeries3D& specular(float s)
    {
        specular_ = s;
        return *this;
    }
    ShapeSeries3D& shininess(float s)
    {
        shininess_ = s;
        return *this;
    }
    float ambient() const { return ambient_; }
    float specular() const { return specular_; }
    float shininess() const { return shininess_; }

    bool is_transparent() const { return (color_.a * style_.opacity) < 0.99f; }

    // Fluent setters (covariant return)
    using Series::color;
    using Series::label;
    using Series::opacity;
    ShapeSeries3D& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    ShapeSeries3D& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    ShapeSeries3D& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

   private:
    std::vector<ShapeDef3D> shapes_;

    // Generated mesh data (MeshSeries-compatible).  A cache derived from
    // shapes_, filled lazily by ensure_geometry() — hence mutable.
    mutable std::vector<float>    vertices_;   // {x,y,z, nx,ny,nz} per vertex
    mutable std::vector<uint32_t> indices_;    // triangle indices
    mutable bool                  geometry_stale_ = false;
    // Of the vertices, before they were rounded to float.
    vec3 centroid_, bounds_min_, bounds_max_;

    // Regenerate vertices_/indices_ if shapes_ changed since the last build.
    void ensure_geometry() const;

    float ambient_   = 0.0f;
    float specular_  = 0.0f;
    float shininess_ = 0.0f;

    // Per-colour index ranges (see draw_ranges()); part of the lazy geometry cache.
    mutable std::vector<DrawRange> draw_ranges_;
    // Per-shape index blocks (see shape_ranges()); same cache as draw_ranges_.
    mutable std::vector<ShapeIndexRange> shape_ranges_;

    // Fills vertices_ (relative to `origin`), indices_ and the ranges.
    void generate(const vec3& origin);
    void measure(const vec3& origin);

    // Geometry generators
    void generate_box(const ShapeDef3D& def);
    void generate_sphere(const ShapeDef3D& def);
    void generate_cylinder(const ShapeDef3D& def);
    void generate_cone(const ShapeDef3D& def);
    void generate_arrow3d(const ShapeDef3D& def);
    void generate_plane(const ShapeDef3D& def);

    // Helper: push a vertex {x,y,z, nx,ny,nz} and return its index
    uint32_t push_vertex(float x, float y, float z, float nx, float ny, float nz);

    // Helper: push a triangle from three vertex indices
    void push_tri(uint32_t a, uint32_t b, uint32_t c);

    // Helper: generate a capped cylinder/cone between two points
    void generate_tube(float x1,
                       float y1,
                       float z1,
                       float x2,
                       float y2,
                       float z2,
                       float r_bottom,
                       float r_top,
                       int   segs,
                       bool  cap_bottom,
                       bool  cap_top);
};

}   // namespace spectra
