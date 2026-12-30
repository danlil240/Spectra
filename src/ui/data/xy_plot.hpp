#pragma once

// xy_plot.hpp — curves of a log whose x is another field of it instead of the time
// (DataBinding::x_source), and drawing them to scale.

#include <spectra/fwd.hpp>
#include <string>
#include <vector>

namespace spectra
{

struct AxisLimits;
struct DataBinding;

namespace logs
{
class LogReader;
}

/// Whether the x of @p series is a field of a log.
bool reads_xy(const Series& series);
/// Whether @p axes has such a curve.
bool shows_xy(const Axes& axes);
/// Whether it has no others, so that its x can be a field.  Also for an empty plot.
bool has_only_xy(const Axes& axes);

/// Whether x and y of @p binding are two components of one thing, by their names: pos.x and
/// pos.y, vx and vy, position[0] and position[1].
bool has_one_unit(const DataBinding& binding);

/// Whether all curves of @p axes are of such fields: a unit is as long on y as on x then.
bool is_to_scale(const Axes& axes);
/// Whether (x, y) are the limits that fit all data, @p fit_x and @p fit_y, to a plot of any
/// shape at one scale: one of them fits, the other is wider on both sides.
bool is_scaled_fit(const AxisLimits& fit_x,
                   const AxisLimits& fit_y,
                   const AxisLimits& x,
                   const AxisLimits& y);
/// Whether @p axes is to scale and shows all of its data, without a zoom.
bool shows_all_to_scale(const Axes& axes);
/// The limits that fit all data of @p axes (Axes::fitted_limits()), wider on one axis when it
/// is to scale.
void fitted_view(const Axes& axes, AxisLimits& x, AxisLimits& y);
/// Once per frame: gives a plot that is to scale and shows all of its data the limits for its
/// present shape.  A part that the user zoomed to stays as it is.
void keep_to_scale(Axes& axes);

/// The samples of a field over another.
struct XySamples
{
    std::vector<double> x;
    std::vector<double> y;
    std::vector<double> time;   // of each
};
/// Reads field @p y_field of @p reader over @p x_field.  Fields of two topics are matched by
/// time: x is interpolated at the times of y, a whole number (a mode, a counter) keeps the
/// value logged last.  Samples of y without an x are left out, or are a gap in the middle.
/// Returns why it cannot, "" when it did.
std::string read_xy_samples(const logs::LogReader& reader,
                            size_t                 x_field,
                            size_t                 y_field,
                            XySamples&             out);
/// The values of field @p field at the times @p at of such a curve, matched in the same way: its
/// third coordinate.  None (NaN) before the first and after the last one.
std::string read_z_samples(const logs::LogReader&     reader,
                           size_t                     field,
                           const std::vector<double>& at,
                           std::vector<double>&       out);

}   // namespace spectra
