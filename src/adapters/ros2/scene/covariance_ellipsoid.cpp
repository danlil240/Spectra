#include "scene/covariance_ellipsoid.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace spectra::adapters::ros2
{

namespace
{
constexpr double kUnknownVariance = 1e4;   // 100 m
}

std::optional<CovarianceEllipsoid> position_covariance_ellipsoid(
    const std::array<double, 36>& covariance)
{
    // The symmetric part, without the axes that say nothing.
    double a[3][3];
    bool   known[3];
    for (size_t i = 0; i < 3; ++i)
    {
        const double variance = covariance[i * 6 + i];
        if (!std::isfinite(variance))
            return std::nullopt;
        known[i] = variance > 0.0 && variance < kUnknownVariance;
    }
    for (size_t i = 0; i < 3; ++i)
    {
        for (size_t j = 0; j < 3; ++j)
        {
            a[i][j] =
                known[i] && known[j] ? 0.5 * (covariance[i * 6 + j] + covariance[j * 6 + i]) : 0.0;
            if (!std::isfinite(a[i][j]))
                return std::nullopt;
        }
    }

    // Jacobi: rotate the off-diagonal elements away.  Columns of v become the
    // principal axes.
    double v[3][3]{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    for (int sweep = 0; sweep < 16; ++sweep)
    {
        const double off   = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        const double trace = a[0][0] + a[1][1] + a[2][2];
        if (off <= 1e-24 * trace * trace)
            break;
        for (const auto& [p, q] : {std::pair<size_t, size_t>{0, 1}, {0, 2}, {1, 2}})
        {
            if (a[p][q] == 0.0)
                continue;
            const double angle = 0.5 * std::atan2(2.0 * a[p][q], a[q][q] - a[p][p]);
            const double c     = std::cos(angle);
            const double s     = std::sin(angle);
            for (size_t k = 0; k < 3; ++k)
            {
                const double kp = a[k][p];
                const double kq = a[k][q];
                a[k][p]         = c * kp - s * kq;
                a[k][q]         = s * kp + c * kq;
            }
            for (size_t k = 0; k < 3; ++k)
            {
                const double pk = a[p][k];
                const double qk = a[q][k];
                a[p][k]         = c * pk - s * qk;
                a[q][k]         = s * pk + c * qk;
                const double vp = v[k][p];
                const double vq = v[k][q];
                v[k][p]         = c * vp - s * vq;
                v[k][q]         = s * vp + c * vq;
            }
        }
    }

    std::array<size_t, 3> order{0, 1, 2};
    std::sort(order.begin(), order.end(), [&](size_t l, size_t r) { return a[l][l] > a[r][r]; });
    if (!(a[order[0]][order[0]] > 0.0))
        return std::nullopt;

    const auto column     = [&](size_t i) -> spectra::vec3 { return {v[0][i], v[1][i], v[2][i]}; };
    const spectra::vec3 x = column(order[0]);
    const spectra::vec3 y = column(order[1]);
    const spectra::vec3 z = spectra::vec3_cross(x, y);   // right-handed

    spectra::mat4       matrix = spectra::mat4_identity();
    const spectra::vec3 axes[3]{x, y, z};
    for (size_t i = 0; i < 3; ++i)
    {
        matrix.m[i * 4 + 0] = static_cast<float>(axes[i].x);
        matrix.m[i * 4 + 1] = static_cast<float>(axes[i].y);
        matrix.m[i * 4 + 2] = static_cast<float>(axes[i].z);
    }

    const auto sigma = [&](size_t i) { return std::sqrt(std::max(0.0, a[order[i]][order[i]])); };
    CovarianceEllipsoid result;
    result.rotation = spectra::quat_normalize(spectra::quat_from_mat4(matrix));
    result.sigma    = {sigma(0), sigma(1), sigma(2)};
    return result;
}

}   // namespace spectra::adapters::ros2
