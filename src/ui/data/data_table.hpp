#pragma once

// data_table.hpp — the rows, columns and values of the Data Table panel, without ImGui.
//
// The table shows the curves of a figure, or a CSV file.  The first column is x.  The
// rows of a figure are the samples of one curve, the row curve.  A curve with the same x
// values is read sample by sample, another one at the x of the row, the way the
// crosshair reads it: between two samples or at the nearest one (CellKind).
//
// A strip of states and a text column of a file are columns of words.  A state holds
// until the next sample, so that is what is read between two.
//
// Nothing is copied to show it: cells are read from the series when they are asked for.
// Sorting and filtering a long table run on a worker thread, which gets copies of the
// columns (they share their memory with the series).  The rows shown stay until the
// new ones are there.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/data/clipboard_export.hpp"
#include "ui/overlay/series_probe.hpp"

namespace spectra
{

class AxisLinkManager;
class ExpressionEngine;
struct CsvData;

namespace ui
{

enum class CellKind : std::uint8_t
{
    Blank,          // no value there
    Sample,         // a sample, exactly
    Interpolated,   // on the line between two samples
    Nearest,        // the sample nearest to the x of the row
    Held,           // the state since the sample before
};

struct TableCell
{
    CellKind kind   = CellKind::Blank;
    double   value  = std::numeric_limits<double>::quiet_NaN();
    double   stored = value;   // without the offset of the column
    double   step   = 0.0;     // between the two samples of an interpolated value
};

struct TableColumn
{
    std::uint64_t        key = 0;   // of this curve (column of a file) and no other
    std::string          title;
    std::string          name;    // in a filter
    std::string          where;   // the title of its plot
    std::optional<Color> color;   // none of words: each state has its own
    bool                 dates      = false;
    const TimeZone*      zone       = nullptr;   // of the dates; null: as they are in the data
    bool                 right_axis = false;
    bool                 numbers    = false;   // the row numbers of a file, from 0
    bool                 same_x     = true;    // has a sample for every row
    bool                 settled    = true;    // that is known

    // Where the values are.
    data::SampleView x;
    data::SampleView y;
    double           x_offset = 0.0;
    double           y_offset = 0.0;
    std::uint64_t    edition  = 0;   // StreamPosition
    std::uint64_t    first    = 0;
    // Of a column of words, whose y is an index into them (NaN for none).  They belong
    // to the series or the file.
    const std::vector<std::string>* words = nullptr;
    // How a curve is read at the x of a row.
    const Series*    series    = nullptr;
    bool             ascending = true;    // x is sorted
    bool             cloud     = false;   // points in no order: no value at an x
    probe::ProbeMode mode      = probe::ProbeMode::Interpolate;
    ScaleType        xscale    = ScaleType::Linear;
    ScaleType        yscale    = ScaleType::Linear;
};

// A block of cells, all inclusive.  Rows are those shown.
struct CellRange
{
    std::size_t              first_row = 0;
    std::size_t              last_row  = 0;
    std::vector<std::size_t> columns;   // from the left

    bool operator==(const CellRange&) const = default;
};

// Of the finite values in some cells; words are none.
struct CellSummary
{
    std::size_t count = 0;
    double      sum   = 0.0;
    double      min   = std::numeric_limits<double>::infinity();
    double      max   = -std::numeric_limits<double>::infinity();
    // The columns that count: x does only without another one.
    std::vector<std::size_t> columns;
    double                   done = 0.0;   // 0..1

    bool   complete() const { return done >= 1.0; }
    double mean() const { return count > 0 ? sum / static_cast<double>(count) : 0.0; }
};

class DataTable
{
   public:
    using Clock = std::chrono::steady_clock;

    // What the calling thread sorts and filters itself, in cells read: 1 to 2 ms.
    static constexpr std::size_t EFFORT = 20'000;

    DataTable();
    ~DataTable();
    DataTable(const DataTable&)            = delete;
    DataTable& operator=(const DataTable&) = delete;

    /// Allow the worker thread.  @p wake is called on it when a result is there.
    /// Without this the calling thread does everything.
    void set_background(std::function<void()> wake, std::size_t effort = EFFORT);

    // ─── What is shown ───────────────────────────────────────────────────

    /// The curves of @p figure (may be null).  Call this or show_file() once a frame,
    /// before anything below.  @p mode: how a curve is read between its samples.
    void show_figure(const Figure*          figure,
                     const AxisLinkManager* links = nullptr,
                     probe::ProbeMode       mode  = probe::ProbeMode::Interpolate,
                     Clock::time_point      now   = Clock::now());
    /// A CSV file; @p x_column is its x, -1 for the row number.  @p growing: rows are
    /// added to @p file, and taken from its start, between two calls.
    void show_file(const std::shared_ptr<const CsvData>& file,
                   int                                   x_column,
                   bool                                  growing = false,
                   Clock::time_point                     now     = Clock::now());

    /// Column 0 is x.  Empty when there is nothing to show.
    const std::vector<TableColumn>& columns() const { return columns_; }
    std::optional<std::size_t>      column_of(std::uint64_t key) const;
    /// The plot of the row curve; null for a file.
    const Axes* axes() const;
    /// Changes with the figure or the file.
    std::uint64_t source() const { return source_; }
    /// What is not listed: curves of plots with another x axis, text columns of a
    /// file with too many different words, and what is more than MAX_COLUMNS.
    static constexpr std::size_t MAX_COLUMNS = 500;
    std::size_t                  other_x() const { return other_x_; }
    std::size_t                  texts() const { return texts_; }
    std::size_t                  too_many() const { return too_many_; }

    /// Take the samples of this curve (TableColumn::key) for the rows.  0: the first.
    void          set_row_curve(std::uint64_t key) { wanted_rows_ = key; }
    std::uint64_t row_curve() const { return row_key_; }
    /// The curves to choose from: the row curve and those with other x values.
    /// Empty when all have the same.
    std::vector<std::size_t> row_choices() const;

    // ─── Rows ────────────────────────────────────────────────────────────

    std::size_t all_rows() const { return all_rows_; }
    std::size_t rows() const { return ordered_ ? order_.size() : all_rows_; }
    /// The sample (row of the file) in row @p row.
    std::size_t sample_of(std::size_t row) const;
    /// A sample keeps this number when older ones are dropped.
    std::uint64_t id_of(std::size_t row) const { return first_ + sample_of(row); }
    /// The row that shows it, if one does.
    std::optional<std::size_t> row_of(std::uint64_t id) const;

    double x_of(std::size_t row) const;
    /// The row of the sample nearest to @p x; nothing when a filter hides that one, or
    /// when x is in no order and long.
    std::optional<std::size_t> row_at(double x) const;
    /// The row shown whose x is nearest to @p x.
    std::optional<std::size_t> nearest_row(double x) const;

    TableCell   cell(std::size_t row, std::size_t column) const;
    std::string text(std::size_t row, std::size_t column) const;
    std::string text(const TableCell& cell, std::size_t column) const;

    // ─── Sort and filter ─────────────────────────────────────────────────

    struct Sort
    {
        std::uint64_t key        = 0;   // of the column
        bool          descending = false;

        bool operator==(const Sort&) const = default;
    };
    /// Rows without a value there come last.  Words are in the order of the alphabet.
    void                       sort_by(std::optional<Sort> sort) { sort_ = sort; }
    const std::optional<Sort>& sorted_by() const { return sort_; }

    /// A condition such as "current_a > 8" over TableColumn::name (its end is enough
    /// when only one has it), t or x, and i, the number of the sample from 0.  Rows
    /// where it is not 0 stay.  Words are compared with == and !=: state == "FAULT".
    /// "" shows all.
    void               set_filter(std::string text) { filter_ = std::move(text); }
    const std::string& filter() const { return filter_; }
    /// Why the filter does not work; all rows are shown then.
    const std::string& filter_error() const { return filter_error_; }

    /// The rows shown are not the ones asked for yet.
    bool   working() const { return job_ != nullptr; }
    double progress() const;
    /// Changes when the rows shown are others than before, not when some are added.
    std::uint64_t order_version() const { return order_version_; }

    /// True when a call in the next frame gets further.
    bool wants_frame() const;

    // ─── Of some cells ───────────────────────────────────────────────────

    /// Reads for about @p budget: call it again until complete().
    const CellSummary& summarize(const CellRange&          range,
                                 std::chrono::microseconds budget = std::chrono::milliseconds(3));
    /// Tab-separated, with the titles above when @p header.  Nothing when it would be
    /// longer than @p max_bytes.
    std::optional<std::string> tsv(const CellRange& range,
                                   bool             header,
                                   std::size_t      max_bytes) const;

    /// What the dates of a column are in, "UTC+2"; empty without a time zone.
    std::string zone_text(std::size_t column) const;
    /// The title of a column with that: "time (UTC+2)".
    std::string heading(std::size_t column) const;
    /// The x that a text means: "12.5", or on a date axis a date or a time of day, in
    /// its time zone unless the text has another one.
    std::optional<double> parse_x(std::string_view text) const;

   private:
    struct Job;
    struct Rows;
    // How far the x values of a curve were found equal to those of the row curve.
    struct SameX
    {
        std::uint64_t rows_edition = 0;
        std::uint64_t edition      = 0;
        std::uint64_t shift        = 0;   // between the first samples
        std::uint64_t checked      = 0;   // stream index of the row curve
        bool          differ       = false;
    };
    struct Format
    {
        ExportColumnFormat how;
        std::uint64_t      edition = 0;
        std::size_t        samples = 0;
        bool               days    = false;   // of dates: no time of day
        int                digits  = 0;       // of the seconds
        double             lowest  = 0.0;     // of dates in a time zone
        double             highest = 0.0;
    };

    void set_source(std::uint64_t source);
    void add_names();
    void check_same_x(TableColumn& column);
    bool compile_filter();
    void update_order(Clock::time_point now);
    void show_all();
    void start_job(Rows                       rows,
                   std::vector<std::uint64_t> key,
                   std::vector<std::uint64_t> counts,
                   Clock::time_point          now);
    void take_result(Job& job, Clock::time_point now);
    void stop_job();
    void reap(Clock::time_point now);
    bool filter_new_rows();
    void settle(const Rows& rows);
    Rows rows_to_order(bool filtered, std::optional<std::size_t> sort_column) const;

    const Format& format_of(std::size_t column) const;
    TableCell     read(std::size_t sample, std::size_t column) const;
    // Tells @p engine which numbers the words in the filter are.  What does not fit.
    std::string bind_words(ExpressionEngine& engine) const;

    std::function<void()> wake_;
    std::size_t           effort_ = EFFORT;

    std::uint64_t                  source_ = 0;
    std::shared_ptr<const CsvData> file_;
    int                            file_x_       = -1;
    bool                           file_growing_ = false;
    std::uint64_t                  files_        = 0;
    std::uint64_t                  axes_         = 0;   // of the row curve
    std::vector<TableColumn>       columns_;
    std::uint64_t                  wanted_rows_ = 0;
    std::uint64_t                  row_key_     = 0;
    std::uint64_t                  edition_     = 0;   // of the row curve
    std::uint64_t                  first_       = 0;
    std::size_t                    all_rows_    = 0;
    std::size_t                    other_x_     = 0;
    std::size_t                    texts_       = 0;
    std::size_t                    too_many_    = 0;

    std::unordered_map<std::uint64_t, SameX>          same_x_;
    std::size_t                                       checks_left_ = 0;
    bool                                              checking_    = false;
    mutable std::unordered_map<std::uint64_t, Format> formats_;
    mutable probe::XIndex                             index_;
    // Of the x columns of a file: whether they never go back, up to row `end`.
    struct Ascending
    {
        bool          holds = true;
        std::uint64_t end   = 0;
        double        last  = -std::numeric_limits<double>::infinity();
    };
    std::unordered_map<std::uint64_t, Ascending> ascending_;

    std::optional<Sort>               sort_;
    std::string                       filter_;
    std::string                       filter_error_;
    std::unique_ptr<ExpressionEngine> engine_;
    std::string                       compiled_;
    std::string                       compile_error_;
    // The columns the filter reads, in the order of its variables, or ROW_NUMBER.
    static constexpr std::size_t ROW_NUMBER = static_cast<std::size_t>(-1);
    std::vector<std::size_t>     filter_columns_;

    // The rows shown, as samples counted from order_first_.  Not used (ordered_ is
    // false) when they are simply all.
    bool                       ordered_         = false;
    bool                       reversed_        = false;   // the last one on top, in both cases
    bool                       order_by_column_ = false;
    std::vector<std::uint32_t> order_;
    std::uint64_t              order_first_ = 0;
    std::vector<std::uint64_t> order_key_;           // what it was made of
    std::vector<std::uint64_t> order_counts_;        // how many samples there were
    std::size_t                order_settled_ = 0;   // rows before this stay as they are
    std::uint64_t              order_version_ = 0;

    std::unique_ptr<Job>              job_;
    std::vector<std::unique_ptr<Job>> stopped_;
    std::vector<std::uint64_t>        job_key_;
    std::vector<std::uint64_t>        job_counts_;
    std::vector<std::uint64_t>        failed_key_;
    Clock::time_point                 job_started_;
    Clock::time_point                 next_job_;
    bool                              job_waits_ = false;

    mutable std::uint64_t              found_id_      = 0;   // row_of() of a long sorted table
    mutable std::uint64_t              found_version_ = 0;
    mutable std::optional<std::size_t> found_row_;

    CellRange                  summary_range_;
    std::vector<std::uint64_t> summary_key_;
    std::size_t                summary_at_   = 0;     // cells read
    double                     summary_lost_ = 0.0;   // in the sum, by rounding
    CellSummary                summary_;
};

}   // namespace ui
}   // namespace spectra
