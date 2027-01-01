#pragma once

// statistics_panel.hpp — Statistics window (Tools > Statistics..., palette
// "stats"): one row per visible series of the active figure, or of the
// selection, with n, min, max, mean, median, std, RMS, p5/p95 and the x range
// used.  Follows the x view ("Visible range"), the cursors A and B ("Between
// cursors") or uses every sample ("All data"), and is recomputed when the data, the view or the
// selection change; with many samples only once the view rests, so that a pan stays smooth.

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "ui/data/series_statistics.hpp"

struct ImVec2;

namespace spectra
{
class Figure;
class Series;
}   // namespace spectra

namespace spectra::ui
{

class StatisticsPanel
{
   public:
    bool is_open() const { return open_; }
    void set_open(bool open)
    {
        if (open && !open_)
            asked_.clear();   // no old numbers while it waits
        open_ = open;
    }

    // What the rows cover: the x range each axes shows (default), that between the
    // cursors A and B, or all the data.
    enum class Range : uint8_t
    {
        Visible,
        Cursors,
        All,
    };
    Range range() const { return range_; }
    void  set_range(Range r) { range_ = r; }
    bool  visible_range() const { return range_ == Range::Visible; }
    void  set_visible_range(bool v) { range_ = v ? Range::Visible : Range::All; }

    using Clock = std::chrono::steady_clock;

    // Recomputes the rows when the figure, its series data, a view, the
    // selection or the range mode changed since the last call.  True when
    // it recomputed.  `selection` empty: every visible series.  `between`: the range
    // of the cursors, nullptr without them.
    bool refresh(const Figure*                  fig,
                 std::span<const Series* const> selection,
                 Clock::time_point              now     = Clock::now(),
                 const CursorRange*             between = nullptr);
    // The rows are older than the view or the data: refresh() again soon.
    bool waiting() const { return waiting_; }

    const std::vector<StatisticsRow>& rows() const { return rows_; }
    // The rows as the Copy as TSV button puts them on the clipboard.
    std::string tsv() const { return statistics_tsv(rows_); }

    static constexpr const char* TITLE = "Statistics";
    static ImVec2                first_size();
    // The window (inside an ImGui frame); refreshes first.  True when the table was
    // copied to the clipboard.
    bool draw(const Figure*                  fig,
              std::span<const Series* const> selection,
              const CursorRange*             between = nullptr);

   private:
    bool  open_           = false;
    Range range_          = Range::Visible;
    bool  from_selection_ = false;
    // What the rows were computed from: the series asked for, their data, the views.
    std::vector<uint64_t>      asked_;
    std::vector<uint64_t>      data_;
    std::vector<uint64_t>      views_;
    std::vector<uint64_t>      seen_views_;   // of the last call
    Clock::time_point          moved_at_;     // when they changed
    Clock::time_point          computed_at_;
    bool                       waiting_ = false;
    std::vector<StatisticsRow> rows_;
};

}   // namespace spectra::ui
