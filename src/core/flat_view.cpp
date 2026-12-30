#include "core/flat_view.hpp"

#include <utility>

#include "core/data_binding.hpp"

namespace spectra
{

namespace
{

// A field of a log, or the time.
struct Coordinate
{
    std::string source;   // "" = the time
    std::string field;
};

// The binding with its three coordinates, given and returned in the order x, y, z, arranged
// by @p arrange.  "" when it has no z, or the time would be on the vertical axis.
template <typename F>
std::string rearranged(const std::string& uri, FlatPlane plane, const F& arrange)
{
    auto b = parse_data_binding(uri);
    if (!b || (b->scheme != BindingScheme::Ulog && b->scheme != BindingScheme::Log))
        return {};
    if (plane == FlatPlane::XY)
        return uri;
    // What was done to the values of a curve since they were read (steps) was done to its y.
    if (b->z_field.empty() || !b->steps.empty())
        return {};
    std::array<Coordinate, 3> at = {
        Coordinate{b->x_source, b->x_field},
        Coordinate{b->source, b->field},
        b->z_source.empty() ? Coordinate{} : Coordinate{b->z_source, b->z_field}};
    at = arrange(at);
    if (at[1].source.empty())
        return {};
    b->x_source = at[0].source;
    b->x_field  = at[0].field;
    b->source   = at[1].source;
    b->field    = at[1].field;
    b->z_source = at[2].source;
    b->z_field  = at[2].source.empty() ? DataBinding::Z_TIME : at[2].field;
    return format_data_binding(*b);
}

}   // namespace

const char* flat_plane_name(FlatPlane plane)
{
    switch (plane)
    {
        case FlatPlane::XY:
            return "XY";
        case FlatPlane::XZ:
            return "XZ";
        case FlatPlane::YZ:
            return "YZ";
    }
    return "XY";
}

std::array<int, 3> flat_plane_axes(FlatPlane plane)
{
    switch (plane)
    {
        case FlatPlane::XY:
            return {0, 1, 2};
        case FlatPlane::XZ:
            return {0, 2, 1};
        case FlatPlane::YZ:
            return {1, 2, 0};
    }
    return {0, 1, 2};
}

std::string flat_binding(const std::string& uri, FlatPlane plane)
{
    const auto from = flat_plane_axes(plane);
    return rearranged(uri,
                      plane,
                      [&](std::array<Coordinate, 3>& at)
                      {
                          std::array<Coordinate, 3> out;
                          for (size_t i = 0; i < 3; ++i)
                              out[i] = std::move(at[static_cast<size_t>(from[i])]);
                          return out;
                      });
}

std::string raised_binding(const std::string& uri, FlatPlane plane)
{
    const auto to = flat_plane_axes(plane);
    return rearranged(uri,
                      plane,
                      [&](std::array<Coordinate, 3>& at)
                      {
                          std::array<Coordinate, 3> out;
                          for (size_t i = 0; i < 3; ++i)
                              out[static_cast<size_t>(to[i])] = std::move(at[i]);
                          return out;
                      });
}

}   // namespace spectra
