#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

// Lightweight CSV parser for numeric data.
//  - Separator: comma, semicolon, tab or pipe, voted over the first 20 lines;
//    runs of spaces when no line holds any of them (delimiter ' ').
//  - Leading '#' / '//' comment lines and blank lines are skipped.
//  - The first remaining row is a header if it contains a non-numeric field.
//    Lines above the table (the model and settings of an instrument) are
//    skipped: the names are then just above the first rows of numbers.  Without
//    a header the last comment above the rows gives the names ("# time,a,b"),
//    when it has as many as there are columns.
//  - Units in the row under the names ("s,V" or "(s),(V)") are kept beside the
//    names and are no data.
//  - UTF-8, UTF-16 with a byte order mark, else Windows-1252.
//  - Missing or unreadable cells are NaN (drawn as gaps), never 0.
//  - Dates: 2024-03-10, 20240310, 10 Mar 2024, 10.03.2024, 10/03/2024 and
//    3/10/2024, each alone or with a time (09:30, 9:30:15.250, 9:30 PM, 09:30
//    UTC), and times alone.
//    Digits alone are a number.  Only 14 (20240310093015) are a date, when every
//    number of the column reads as one from 1900 to 2199.

// Which number of a date such as 10/03/2024 is the day.
enum class CsvDateOrder : uint8_t
{
    None,   // no such dates: numbers, text, or dates that start with the year
    DayFirst,
    MonthFirst,
};

// How to read a file for which the automatic choice is wrong.
struct CsvOptions
{
    static constexpr int AUTO_HEADER = -1;
    static constexpr int NO_HEADER   = 0;

    int  header_line = AUTO_HEADER;   // line of the file with the column names, from 1
    char separator   = 0;             // 0: automatic, ' ': runs of spaces and tabs
    // 0: a point, or also a comma when it does not separate the columns.  '.' or
    // ',': only this one; the other may stand between groups of three digits.
    char decimal = 0;
    // Which table of a file with several (CsvData::tables).  "": the first with numbers.
    std::string table{};

    bool operator==(const CsvOptions&) const = default;
};

// "header:6;separator:tab;decimal:comma;table:Sheet2" for the options that are
// not automatic, and back (what cannot be read stays automatic).
std::string csv_options_text(const CsvOptions& options);
CsvOptions  csv_options_from_text(std::string_view text);

// What a table was read from.
enum class CsvSource : uint8_t
{
    Text,
    Sheet,    // of an Excel workbook
    Arrays,   // NumPy, MATLAB
};

// One of the tables of a file: a sheet, or the arrays of one length.
struct CsvTable
{
    std::string name;    // as in CsvOptions::table
    std::string label;   // for the user: "Sheet2", "t, x, y  (1000 rows, 3 columns)"
};

struct CsvData
{
    std::vector<std::string>         headers;   // Column names (generated if no header row)
    std::vector<std::vector<double>> columns;   // Column-major data, as written in the file
    // From a row of units under the names: "s", also for "(s)", and "" for a column
    // without one.  Empty when the file has no such row.
    std::vector<std::string> units{};
    // 1 for columns parsed from date/time text (values are Unix seconds; a
    // time alone counts from 1970-01-01): plot them with
    // Axes::xaxis_datetime(true).
    std::vector<uint8_t> column_is_datetime;
    // 1 where every one of those texts says which zone it is in ("...Z", "+02:00").
    std::vector<uint8_t> column_has_zone;
    // How the dates of a column were read.  The whole column decides: one 13
    // or more settles it.  When nothing does (every date reads both ways) the
    // column is ambiguous: the order is a guess that the user has to see and
    // can change (csv_with_date_order()).
    std::vector<CsvDateOrder> column_date_order;
    std::vector<uint8_t>      column_date_ambiguous;
    // 1 for columns where most cells are words (or none is a number): not
    // plottable() as numbers.
    std::vector<uint8_t> column_is_text;
    // The different words of a text column in the order of the file; `columns` has
    // the index of each cell's, NaN for an empty one.  Empty for other columns and
    // for one with more than StateSeries::MAX_PLOTTED_STATES, whose cells are NaN.
    std::vector<std::vector<std::string>> column_words;
    std::vector<uint8_t>                  column_many_words;   // 1: it has more
    // Raw cell text of the first rows, [row][column], for previews.
    std::vector<std::vector<std::string>> preview;
    size_t                                num_rows = 0;
    size_t                                num_cols = 0;
    // Rows of the file above the first one here: old ones that were let go, or
    // the ones that were there before these (CsvTail::more()).
    size_t                rows_before = 0;
    char                  delimiter   = ',';
    CsvOptions            options;   // the data was read with these
    CsvSource             source = CsvSource::Text;
    std::vector<CsvTable> tables{};   // when the file has several
    // What else is in the file and cannot be plotted, for the user: "fs = 100, cube
    // (3 dimensions)".
    std::string left_out{};
    size_t      header_line      = 0;       // of the names, 0 without them
    bool        names_in_comment = false;   // header_line is a comment ("# time,a,b")
    // The first lines of the file that are not empty, with their numbers, to
    // choose the header from.
    std::vector<std::pair<size_t, std::string>> first_lines;
    // Cells of number and date columns that are neither (drawn as gaps; empty
    // ones and "NA" are not counted), and rows with more cells than columns
    // (the rest is ignored).  The first of each by line of the file, from 1.
    size_t unreadable_cells      = 0;
    size_t first_unreadable_line = 0;
    size_t long_rows             = 0;
    size_t first_long_line       = 0;
    // The last column was made from the others with this formula
    // (csv_with_x_formula()).  "": all columns are the file's.
    std::string x_formula{};
    std::string error;   // Non-empty on parse failure

    // False for text columns and out-of-range indices.
    bool plottable(size_t column) const;
    // True for a text column with few different words: plotted as states.
    bool has_states(size_t column) const
    {
        return column < column_words.size() && !column_words[column].empty();
    }
    // True for a text column with any words in it.
    bool holds_words(size_t column) const
    {
        return has_states(column)
               || (column < column_many_words.size() && column_many_words[column] != 0);
    }
    // Why a column cannot be plotted, for the user; "" when it can.
    std::string blocked_reason(size_t column) const;
    bool        is_datetime(size_t column) const
    {
        return column < column_is_datetime.size() && column_is_datetime[column] != 0;
    }
    bool has_zone(size_t column) const
    {
        return is_datetime(column) && column < column_has_zone.size()
               && column_has_zone[column] != 0;
    }
    CsvDateOrder date_order(size_t column) const
    {
        return column < column_date_order.size() ? column_date_order[column] : CsvDateOrder::None;
    }
    bool ambiguous_date(size_t column) const
    {
        return column < column_date_ambiguous.size() && column_date_ambiguous[column] != 0;
    }
    bool is_computed(size_t column) const { return !x_formula.empty() && column + 1 == num_cols; }
    // Header of a column, "Column N" when it has none.
    std::string header(size_t column) const;
    // The column that layouts of Spectra 0.9.0 and earlier call `name`, "Column N":
    // they did not read names in a comment.  npos for anything else.
    size_t column_before_names(std::string_view name) const;
};

// Parse a file with a table from disk: text, or one of the formats of
// table_file.hpp.  `progress` (optional) is updated from 0 to 1 while parsing,
// so a worker thread can report "Loading... N%".  Once `*cancel` is set,
// parsing stops soon with the error "Cancelled" and no data.
CsvData parse_csv(const std::string&       path,
                  std::atomic<float>*      progress = nullptr,
                  const std::atomic<bool>* cancel   = nullptr,
                  const CsvOptions&        options  = {});

// Parse CSV text held in memory.
CsvData parse_csv_text(std::string_view         text,
                       std::atomic<float>*      progress = nullptr,
                       const std::atomic<bool>* cancel   = nullptr,
                       const CsvOptions&        options  = {});

// Reads a file that grows: start() what is there, more() the rows that came
// since.  Together they are what parse_csv_text() reads in the whole file.
class CsvTail
{
   public:
    explicit CsvTail(const CsvOptions& options = {});
    ~CsvTail();
    CsvTail(CsvTail&&) noexcept;
    CsvTail& operator=(CsvTail&&) noexcept;

    // Reads `text`, the file from its first byte on.  A last row that is not
    // complete yet is left out, unless the file `ended` there.
    CsvData start(std::string_view         text,
                  bool                     ended    = false,
                  std::atomic<float>*      progress = nullptr,
                  const std::atomic<bool>* cancel   = nullptr);
    // Reads `text`, which goes on where the last one was read to (taken()).  Gives
    // the new rows alone; what CsvData says about the columns, and how many cells
    // could not be read, is of the whole file.  Nothing when the rows before them
    // have to be read another way now (dates that turn out to start with the month,
    // names where there were none): then start() again with the whole file.
    std::optional<CsvData> more(std::string_view text, bool ended = false);

    // Bytes of the text given last that were read.
    size_t taken() const;
    // Rows read since start().
    size_t rows() const;
    // Bytes of the file above its first row of data; 0 while that is not sure yet.
    size_t data_start() const;

   private:
    struct State;
    std::unique_ptr<State> state_;
};

// Puts the rows that CsvTail::more() gave below those of `data`.
void csv_add_rows(CsvData& data, const CsvData& more);
// Lets go of the first `count` rows.
void csv_drop_rows(CsvData& data, size_t count);

// The first rows of a CSV file (whole ones), enough for its columns.
std::string read_csv_head(const std::string& path);
// Parse only the first rows of a file with a table, for its columns.
CsvData parse_csv_head(const std::string& path, const CsvOptions& options = {});

// "t,value,value" -> "t", "value", "value (2)".  Empty names stay empty.
void disambiguate_headers(std::vector<std::string>& headers);

// What of the file did not make it into the data, for the user; "" when all did.
std::string csv_problems(const CsvData& data);

// The same data with the dates of an ambiguous column read in `order`.  Other
// columns, and orders the column already has, are left as they are.
CsvData csv_with_date_order(CsvData data, size_t column, CsvDateOrder order);

}   // namespace spectra
