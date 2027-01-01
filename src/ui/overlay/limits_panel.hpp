#pragma once

// limits_panel.hpp — the Limits window: the warning and alarm levels of one series, to
// set, and every time that a series of the figure went beyond its own.

#include <array>
#include <optional>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <utility>
#include <vector>

#include "core/live_objects.hpp"
#include "ui/overlay/limit_monitor.hpp"

struct ImVec2;

namespace spectra
{
class UndoManager;
}

namespace spectra::ui
{

class LimitsPanel
{
   public:
    static constexpr const char* TITLE = "Limits";
    static ImVec2                first_size();

    /// A violation to show in its plot.
    struct GoTo
    {
        Axes*  axes  = nullptr;
        double start = 0.0;
        double end   = 0.0;
        bool   keep  = false;   // do not show it: keep it as an event
    };

    bool is_open() const { return open_; }
    void set_open(bool open) { open_ = open; }
    /// Opens the window on @p series.  When null, on the only one of the figure, or the
    /// only one with limits, or to choose one.
    void open(Series* series);

    /// The violation that was clicked, if any.  Limits set here are one undo step in
    /// @p undo each.
    std::optional<GoTo> draw(Figure* figure, const limits::Monitor& monitor, UndoManager* undo);

    /// The list was copied since the last call.
    bool take_copied() { return std::exchange(copied_, false); }

   private:
    struct Entry
    {
        Axes*                    axes   = nullptr;
        Series*                  series = nullptr;
        const limits::SeriesLog* log    = nullptr;
    };
    struct Row
    {
        const Entry*             entry     = nullptr;
        const limits::Violation* violation = nullptr;
    };

    // Of @p chosen; fields that take nothing when null.
    void                draw_levels(Figure& figure, Series* chosen, UndoManager* undo);
    std::optional<GoTo> draw_list(const std::vector<Row>& rows);

    bool                                open_   = false;
    bool                                copied_ = false;
    SeriesRef<Series>                   series_;
    std::array<std::array<char, 40>, 4> text_{};   // of the four fields
};

}   // namespace spectra::ui
