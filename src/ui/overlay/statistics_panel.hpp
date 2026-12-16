#pragma once

// statistics_panel.hpp — Statistics window (Tools > Statistics..., palette
// "stats"): one row per visible series of the active figure, or of the
// selection, with n, min, max, mean, median, std, RMS, p5/p95 and the x range
// used.  Follows the x view ("Visible range") or uses every sample ("All
// data"), and is recomputed when the data, the view or the selection change.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "ui/data/series_statistics.hpp"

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
    void set_open(bool open) { open_ = open; }

    // Rows cover the x range each axes shows (default) or all the data.
    bool visible_range() const { return visible_range_; }
    void set_visible_range(bool v) { visible_range_ = v; }

    // Recomputes the rows when the figure, its series data, a view, the
    // selection or the range mode changed since the last call.  True when
    // it recomputed.  `selection` empty: every visible series.
    bool refresh(const Figure* fig, std::span<const Series* const> selection);

    const std::vector<StatisticsRow>& rows() const { return rows_; }
    // The rows as the Copy as TSV button puts them on the clipboard.
    std::string tsv() const { return statistics_tsv(rows_); }

    // The window (inside an ImGui frame); refreshes first.
    void draw(const Figure* fig, std::span<const Series* const> selection);

   private:
    // What the rows were computed from.
    std::vector<uint64_t> make_key(const Figure*                  fig,
                                   std::span<const Series* const> selection) const;

    bool                       open_           = false;
    bool                       visible_range_  = true;
    bool                       from_selection_ = false;
    std::vector<uint64_t>      key_;
    std::vector<StatisticsRow> rows_;
};

}   // namespace spectra::ui
