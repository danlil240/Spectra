#pragma once

// time_shift_finder.hpp — what the Shift in Time window offers and finds, without ImGui:
// which curves a curve can be lined up with, and how far it has to be moved.

#include <cstdint>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "ui/commands/time_shift.hpp"
#include "ui/data/time_align.hpp"
#include "ui/overlay/data_marker.hpp"
#include "ui/overlay/time_cursors.hpp"

namespace spectra::align
{

enum class By : std::uint8_t
{
    Rise,
    Fall,
    Start,
    BestMatch,
    Cursors,
    DataTips,
};
inline constexpr By ALL_WAYS[] =
    {By::Rise, By::Fall, By::Start, By::BestMatch, By::Cursors, By::DataTips};

/// Why the values of a strip of states cannot be compared.
inline constexpr const char* NO_VALUES =
    "States have no values to line up by: use the first sample, cursors or data tips.";

const char* by_name(By by);   // "First rise through a value"

/// A curve to choose, with a name that says its file.
struct Choice
{
    Axes*       axes   = nullptr;
    Series*     series = nullptr;
    std::string name;
};

/// The curves of @p figures, in plot order.
std::vector<Choice> curves_of(std::span<Figure* const> figures);

/// The curves of @p all that @p group can be lined up with: they do not move with it, and
/// an x is the same on their plots.  First the one that shows the same signal of another
/// file, then the ones on the same plot.
std::vector<Choice> partners(const std::vector<Choice>& all,
                             const ShiftGroup&          group,
                             const AxisLinkManager*     links);

/// The curve to begin with when none is chosen: the first of the second file (or the
/// second curve), else the first one.
Series* curve_to_move(const std::vector<Choice>& all, std::span<Figure* const> figures);

/// A value that both curves pass (@p fixed may be null): the middle of the range they share.
std::optional<double> shared_level(const Series& moving, const Series* fixed);

struct Question
{
    By            by      = By::Rise;
    const Series* moving  = nullptr;
    const Series* fixed   = nullptr;   // the curve that stays
    bool          to_zero = false;     // the moment goes to x = 0 instead
    double        level   = 0.0;       // Rise and Fall
    // Cursors and DataTips: the one on a curve that moves goes to the other one; of two
    // cursors that are on none, A to B.
    const ShiftGroup*           group   = nullptr;
    const CursorPair*           cursors = nullptr;
    std::span<const DataMarker> tips{};
};

struct Answer
{
    std::optional<double> add{};            // to the shift that the curve has now
    bool                  b_to_a = false;   // Cursors
    std::string           why_not{};        // when there is none, in a sentence
};

/// For every way but BestMatch, which takes longer (best_match()).
Answer find_shift(const Question& question);

/// What to know about a match before it is used: that it is poor, or not the only one.
/// "" when there is nothing.  @p shift: what the curve has with it.
std::string match_warning(const Match& match, double shift, std::string_view unit);

}   // namespace spectra::align
