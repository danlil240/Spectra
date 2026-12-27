#pragma once

// time_shift.hpp — moving what was recorded together along x: a file has one time shift
// (Series::time_shift()), that all of its curves have in every figure; a curve that is
// from no file has its own.

#include <cstddef>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

namespace spectra
{

class UndoManager;

struct ShiftGroup
{
    struct Curve
    {
        Figure* figure = nullptr;
        Axes*   axes   = nullptr;
        Series* series = nullptr;
        // Its x unit in those of the first curve: a file with Unix times in ms is shown
        // in seconds on a date axis.
        double unit = 1.0;
    };
    std::string        name;   // "run2.csv", or the label of the curve
    bool               is_file = false;
    std::vector<Curve> curves;        // the one asked for first
    std::size_t        figures = 0;   // that have one of them

    explicit operator bool() const { return !curves.empty(); }
    double   shift() const;
};

/// Whether @p series can be moved: a curve (align::is_curve()) or a strip of states.
bool can_shift_in_time(const Series& series);

/// What moves with @p series: the curves and strips of @p figures that show its file over
/// the same x, no spectra.  Empty when no figure has it, or it cannot be moved.
ShiftGroup shift_group(std::span<Figure* const> figures, const Series& series);

/// The same for the file at @p path: over the x that most of its curves have.
ShiftGroup shift_group_of_file(std::span<Figure* const> figures, const std::string& path);

/// Gives the curves the shift @p shift, in x units of the first one, as one undo step.
/// A plot that shows all of its data goes on doing so.  False when they had it already.
bool set_time_shift(UndoManager* undo, const ShiftGroup& group, double shift);

/// Gives @p made, which was just plotted on @p axes, the shift of its file.
void take_shift_of_file(std::span<Figure* const> figures, Axes& axes, Series& made);

}   // namespace spectra
