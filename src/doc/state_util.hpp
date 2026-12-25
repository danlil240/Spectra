#pragma once

// Conversions shared by the mapping files (src/doc/*_state.cpp and
// generated/doc_state_mapping.cpp).

#include <memory>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

#include "doc/doc_state.hpp"

namespace spectra::doc::detail
{

inline fb::Color color_state(const Color& c)
{
    return fb::Color(c.r, c.g, c.b, c.a);
}

inline Color color_of(const fb::Color& c)
{
    return Color{c.r(), c.g(), c.b(), c.a()};
}

// An optional colour: absent means the theme's.
inline std::unique_ptr<fb::Color> color_state(const std::optional<Color>& c)
{
    return c ? std::make_unique<fb::Color>(color_state(*c)) : nullptr;
}

inline std::optional<Color> color_of(const std::unique_ptr<fb::Color>& c)
{
    return c ? std::optional<Color>(color_of(*c)) : std::nullopt;
}

inline std::unique_ptr<fb::Limits> limits_state(const std::optional<AxisLimits>& l)
{
    return l ? std::make_unique<fb::Limits>(l->min, l->max) : nullptr;
}

inline std::unique_ptr<fb::Limits> limits_state(const std::optional<std::pair<double, double>>& l)
{
    return l ? std::make_unique<fb::Limits>(l->first, l->second) : nullptr;
}

inline fb::Vec3 vec3_state(const vec3& v)
{
    return fb::Vec3(v.x, v.y, v.z);
}

inline vec3 vec3_of(const fb::Vec3& v)
{
    return vec3{v.x(), v.y(), v.z()};
}

}   // namespace spectra::doc::detail
