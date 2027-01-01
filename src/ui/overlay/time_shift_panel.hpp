#pragma once

// time_shift_panel.hpp — the Shift in Time window: how far the curves of a file are moved
// along x, to type or to find from what the curves show.

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "core/live_objects.hpp"
#include "ui/data/time_align.hpp"
#include "ui/overlay/time_shift_finder.hpp"

struct ImVec2;

namespace spectra
{
class UndoManager;
}

namespace spectra::ui
{

class TimeShiftPanel
{
   public:
    static constexpr const char* TITLE = "Shift in Time";
    static ImVec2                first_size();

    struct Context
    {
        Figure*                     figure = nullptr;   // the one shown
        std::span<Figure* const>    figures{};          // all that a file can be plotted in
        const CursorPair*           cursors = nullptr;
        std::span<const DataMarker> tips{};
        const AxisLinkManager*      links = nullptr;
        UndoManager*                undo  = nullptr;
    };

    TimeShiftPanel() = default;
    ~TimeShiftPanel();
    TimeShiftPanel(const TimeShiftPanel&)            = delete;
    TimeShiftPanel& operator=(const TimeShiftPanel&) = delete;

    bool is_open() const { return open_; }
    void set_open(bool open) { open_ = open; }
    /// Opens the window on @p series; null: on a curve of the figure shown, the one it had
    /// or the first of a second file.
    void open(Series* series);

    void draw(const Context& context);

    /// The best match is searched for: the window has to be drawn again.
    bool searching() const { return job_ != nullptr; }

   private:
    // What an answer was found for.  The shift of the moving curve does not count: the
    // answer, a total shift, stays the same.
    struct Key
    {
        align::By             by           = align::By::Rise;
        bool                  to_zero      = false;
        std::uint64_t         moving       = 0;   // instance_id()
        std::uint64_t         fixed        = 0;
        double                fixed_offset = 0.0;
        double                level        = 0.0;
        std::array<double, 2> cursors{};

        bool operator==(const Key&) const = default;
    };
    struct Found
    {
        std::optional<double> total;   // the shift of the moving curve then
        std::string           text;    // why there is none, or what to know about it
        std::optional<double> quality{};
        bool                  warning = false;
    };
    struct Job
    {
        std::atomic<bool>                        cancel{false};
        std::future<std::optional<align::Match>> result;
        double                                   shift = 0.0;   // of the moving curve then
    };
    using Clock = std::chrono::steady_clock;

    void draw_amount(const ShiftGroup& group, const std::string& unit, UndoManager* undo);
    void draw_finder(const Context& context, const ShiftGroup& group, const std::string& unit);
    void find(const Context& context, const Key& key, const ShiftGroup& group);
    void poll(const std::string& unit);
    void stop_job();

    bool                         open_        = false;
    bool                         figure_only_ = false;   // opened on no curve, not drawn yet
    SeriesRef<Series>            moving_;
    SeriesRef<Series>            fixed_;
    bool                         to_zero_ = false;   // instead of to another curve
    align::By                    by_      = align::By::Rise;
    std::optional<double>        level_;        // typed; else one that fits the curves
    std::array<std::uint64_t, 2> level_of_{};   // the curves that suggested_ is for
    double                       suggested_ = 0.0;
    std::array<char, 40>         amount_text_{};
    std::array<char, 40>         level_text_{};
    std::optional<Key>           key_;
    std::array<std::uint64_t, 2> data_{};   // the samples that found_ is for
    Clock::time_point            found_at_{};
    Clock::duration              took_{};
    Found                        found_;
    std::unique_ptr<Job>         job_;
};

}   // namespace spectra::ui
