#pragma once

// shape3d_sort.hpp — CPU back-to-front triangle sort for translucent 3D
// triangles.
//
// The 3D pass already orders translucent ranges against each other by their
// centroid (renderer.cpp).  Inside one range the triangles were drawn in
// generation order, so a translucent sphere or box blended its far faces over
// its near ones whenever the camera looked from the "wrong" side.  This sorts
// the triangles of each translucent range back to front for the current
// camera; the index layout (range offsets and sizes) is unchanged, so the
// sorted array is a drop-in replacement for ShapeSeries3D::indices().

#include <spectra/math3d.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace spectra
{

// Where the camera is, in the world space that `model` maps data to.  `forward`
// is its unit view direction.  Perspective ranks triangles by distance from the
// eye; orthographic by depth along `forward`.
struct TriangleSortView
{
    mat4 model;
    vec3 eye;
    vec3 forward;
    bool orthographic = false;
};

// Sorts the triangles of one series again and again as the camera moves: keeps
// their centres and its work memory in between.
class TriangleSorter
{
   public:
    // The geometry of the next sorts.  `vertices` has 6 floats per vertex:
    // position then normal.
    void set_geometry(std::span<const uint32_t> indices, std::span<const float> vertices)
    {
        const size_t ntri   = indices.size() / 3;
        const size_t nverts = vertices.size() / 6;
        centres_.resize(ntri);
        for (size_t t = 0; t < ntri; ++t)
        {
            Centre& c = centres_[t];
            c         = {NAN, NAN, NAN};
            const std::span<const uint32_t, 3> v(&indices[t * 3], 3);
            if (v[0] >= nverts || v[1] >= nverts || v[2] >= nverts)
                continue;
            const float* a = &vertices[size_t{v[0]} * 6];
            const float* b = &vertices[size_t{v[1]} * 6];
            const float* d = &vertices[size_t{v[2]} * 6];
            c              = {static_cast<float>((double{a[0]} + b[0] + d[0]) / 3.0),
                              static_cast<float>((double{a[1]} + b[1] + d[1]) / 3.0),
                              static_cast<float>((double{a[2]} + b[2] + d[2]) / 3.0)};
        }
    }

    // Writes the triangles [first, first + count) of `indices`, the geometry's,
    // to the same place in `out`, the farthest first.
    void sort(std::span<const uint32_t> indices,
              size_t                    first,
              size_t                    count,
              const TriangleSortView&   view,
              std::span<uint32_t>       out)
    {
        const size_t ntri = std::min({centres_.size(), indices.size() / 3, out.size() / 3});
        if (first >= ntri)
            return;
        count = std::min(count, ntri - first);

        depths_.resize(count);
        items_.resize(count);
        const auto& m        = view.model.m;
        double      nearest  = std::numeric_limits<double>::infinity();
        double      farthest = -nearest;
        for (size_t i = 0; i < count; ++i)
        {
            const Centre& c = centres_[first + i];
            const double  x = m[0] * c.x + m[4] * c.y + m[8] * c.z + m[12] - view.eye.x;
            const double  y = m[1] * c.x + m[5] * c.y + m[9] * c.z + m[13] - view.eye.y;
            const double  z = m[2] * c.x + m[6] * c.y + m[10] * c.z + m[14] - view.eye.z;
            const double  d = view.orthographic
                                  ? x * view.forward.x + y * view.forward.y + z * view.forward.z
                                  : x * x + y * y + z * z;
            depths_[i]      = d;
            nearest         = d < nearest ? d : nearest;
            farthest = d > farthest && d < std::numeric_limits<double>::infinity() ? d : farthest;
        }

        // Ranks of 22 bits: depths of the same rank cannot be told apart.
        const double scale = farthest > nearest ? (RANKS - 1) / (farthest - nearest) : 0.0;
        for (size_t i = 0; i < count; ++i)
        {
            // A triangle with a NaN corner is not drawn, but needs a place.
            const double behind = (farthest - depths_[i]) * scale;
            items_[i]           = {behind > 0.0 ? static_cast<uint32_t>(behind) : 0u,
                         static_cast<uint32_t>(first + i)};
        }
        sort_items();

        for (size_t i = 0; i < count; ++i)
            std::copy_n(&indices[size_t{items_[i].triangle} * 3], 3, &out[(first + i) * 3]);
    }

   private:
    static constexpr uint32_t DIGIT = 1u << 11;
    static constexpr uint32_t RANKS = DIGIT * DIGIT;
    struct Centre
    {
        float x, y, z;
    };
    struct Item
    {
        uint32_t rank;
        uint32_t triangle;
    };

    // By rank; triangles of the same rank keep their order.
    void sort_items()
    {
        if (items_.size() < DIGIT)
        {
            std::stable_sort(items_.begin(),
                             items_.end(),
                             [](const Item& a, const Item& b) { return a.rank < b.rank; });
            return;
        }
        // Two passes over 11 bits each, several times faster than comparing.
        std::array<std::array<uint32_t, DIGIT>, 2> at{};
        for (const Item& item : items_)
        {
            ++at[0][item.rank % DIGIT];
            ++at[1][item.rank / DIGIT];
        }
        for (auto& digit : at)
        {
            uint32_t next = 0;
            for (uint32_t& n : digit)
                next += std::exchange(n, next);
        }
        scratch_.resize(items_.size());
        for (const Item& item : items_)
            scratch_[at[0][item.rank % DIGIT]++] = item;
        for (const Item& item : scratch_)
            items_[at[1][item.rank / DIGIT]++] = item;
    }

    std::vector<Centre> centres_;
    std::vector<double> depths_;
    std::vector<Item>   items_;
    std::vector<Item>   scratch_;
};

}   // namespace spectra
