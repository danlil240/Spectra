#pragma once

#include <array>
#include <optional>

#include <spectra/math3d.hpp>

namespace spectra::adapters::ros2
{

// The one-sigma ellipsoid of a position covariance.
struct CovarianceEllipsoid
{
    spectra::quat rotation{};   // of the principal axes
    spectra::vec3 sigma{};      // standard deviation along them, metres; largest first
};

// `covariance` is the 6x6 row-major one of a pose message.  An axis with a huge
// variance, which is how many estimators say "not measured", and a negative one
// count as zero.  nullopt when nothing is left to draw or a value is not finite.
std::optional<CovarianceEllipsoid> position_covariance_ellipsoid(
    const std::array<double, 36>& covariance);

}   // namespace spectra::adapters::ros2
