#pragma once

// flat_view.hpp — what a 2D plot that was made from a 3D one keeps of it: the plane it shows,
// and the 3D axes to go back to (camera, limits, labels, lighting).  The third coordinate of
// each curve is in its columns (detail::SeriesColumns::depth()).

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <spectra/series3d.hpp>

namespace spectra
{

class Axes3D;

// The two axes of the 3D plot that the 2D plot shows: x right and the other up, or y right
// and z up.
enum class FlatPlane : uint8_t
{
    XY,
    XZ,
    YZ,
};
inline constexpr FlatPlane ALL_FLAT_PLANES[] = {FlatPlane::XY, FlatPlane::XZ, FlatPlane::YZ};

// "XY", "XZ", "YZ".
const char* flat_plane_name(FlatPlane plane);
// The coordinates (0 = x, 1 = y, 2 = z) on the horizontal axis and on the vertical one, and
// the one that is not shown.
std::array<int, 3> flat_plane_axes(FlatPlane plane);

// The Series::data_binding() of a 3D curve for the 2D one that shows it on @p plane, and back.
// "" when it cannot say what is on the axes then: only a field of a log can, with a z unless
// @p plane is XY.
std::string flat_binding(const std::string& uri, FlatPlane plane);
std::string raised_binding(const std::string& uri, FlatPlane plane);

namespace detail
{

// What only the 3D form of a series has.
struct FlatCurve
{
    std::uint64_t id          = 0;   // Series::node_id()
    BlendMode     blend_mode  = BlendMode::Alpha;
    bool          depth_shade = false;
};

struct FlatView
{
    FlatPlane                     plane = FlatPlane::XY;
    std::shared_ptr<const Axes3D> axes;   // without series; never null in Axes::flat_view()
    std::vector<FlatCurve>        curves;
};

}   // namespace detail

}   // namespace spectra
