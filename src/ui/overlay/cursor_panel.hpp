#pragma once

// cursor_panel.hpp — the Cursors window: where the cursors A and B are, the
// difference, and what every visible series reads at them and between them.  It is
// there once both are placed: before, it would cover the plot for the second click.

#include <array>
#include <optional>
#include <utility>

#include "ui/overlay/time_cursors.hpp"

namespace spectra::ui
{

class CursorPanel
{
   public:
    static constexpr const char* TITLE = "Cursors";

    enum class Action : uint8_t
    {
        None,
        ZoomTo,
        Copied,
        Clear,
    };

    // A place that was typed for a cursor.
    struct Typed
    {
        CursorId id = CursorId::A;
        double   x  = 0.0;
    };

    bool is_open() const { return open_; }
    // A cursor was put down: opens the window, unless the user closed it since the tool
    // was picked.
    void cursor_placed() { open_ = open_ || !closed_by_user_; }
    void close_by_user()
    {
        open_           = false;
        closed_by_user_ = true;
    }
    // The Cursors tool was picked: shows the cursors there are.
    void tool_picked()
    {
        closed_by_user_ = false;
        open_           = true;
    }

    // Shows nothing without a figure that has both cursors.  @p corner: the lower right one
    // of the canvas, where the window is the first time.
    Action draw(const Figure*          figure,
                const CursorPair*      pair,
                const AxisLinkManager* links,
                probe::ProbeMode       mode,
                float                  corner_x,
                float                  corner_y);

    // What was typed since the last call.
    std::optional<Typed> take_typed() { return std::exchange(typed_, std::nullopt); }

    // More frames are needed for the final numbers.
    bool wants_frame() const { return open_ && shown_ && table_.wants_frame(); }

    const cursors::Table& table() const { return table_; }

   private:
    bool                                open_           = false;
    bool                                closed_by_user_ = false;
    bool                                shown_          = false;
    cursors::Table                      table_;
    std::array<std::array<char, 48>, 2> text_{};   // of the fields for A and B
    std::optional<Typed>                typed_;
};

}   // namespace spectra::ui
