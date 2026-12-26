#pragma once

// time_align.hpp — how far one curve has to be moved along x so that it lines up with
// another one: by its first sample, by the moment it first passes a value, or by the
// best match of the two shapes.  All x are as shown (Series::x_offset() included).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <spectra/fwd.hpp>
#include <utility>
#include <vector>

namespace spectra::align
{

enum class Edge : std::uint8_t
{
    Rise,
    Fall,
};

/// Whether @p series is a curve over x that these functions read: a line or a scatter
/// with samples, no reference line.
bool is_curve(const Series& series);

/// The lowest and the highest x, also of a strip of states.
std::optional<std::pair<double, double>> x_range(const Series& series);

/// The x of the first sample with a value (or a state), in order of x.
std::optional<double> first_x(const Series& series);

/// Where @p series first goes from below @p level to it or above (Fall: from above to it
/// or below), between two samples as the line is drawn.  Across missing values: at the
/// first sample after them.
std::optional<double> first_crossing(const Series& series, double level, Edge edge);

/// The lowest and the highest value.
std::optional<std::pair<double, double>> value_range(const Series& series);

/// The values of a curve on an even grid.
struct Grid
{
    double                    start = 0.0;   // x of the first point
    double                    step  = 0.0;
    std::vector<double>       y;
    std::vector<std::uint8_t> known;   // 0: missing values there
};

/// What a search needs of the two curves: read once, on the thread that owns them.
struct Curves
{
    Grid moving, fixed;             // the whole curves
    Grid fine_moving, fine_fixed;   // the same in more detail, if there is more
};
Curves read_curves(const Series& moving, const Series& fixed);

struct Match
{
    double shift   = 0.0;   // to add to the x of the moving curve
    double quality = 0.0;   // correlation there: 1 = the same shape, 0 = nothing in common
    /// The nearest other shift that fits almost as well (a signal that repeats).
    std::optional<double> other{};
    /// Shifts all around fit almost as well (a slow ramp).
    bool vague = false;
};

/// The shift at which the shapes of the curves are most alike; their mean and size do not
/// count.  At least half of the shorter one has to lie on the other.  Nothing when a curve
/// is flat or has no samples, or when @p cancel is set meanwhile.
std::optional<Match> best_match(const Curves& curves, const std::atomic<bool>* cancel = nullptr);

}   // namespace spectra::align
