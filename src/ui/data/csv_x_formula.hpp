#pragma once

// csv_x_formula.hpp — an x column made from other columns of a CSV file, such as
// the seconds and nanoseconds of a time stamp: "sec + nanosec / 1e9".
//
// The formula language is that of ExpressionEngine.  A column's name in it is its
// header as series_formula_name() writes it ("header.stamp.sec" is
// header_stamp_sec), or its number: col3 is the third column, unless a header says
// otherwise.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "math/expression_engine.hpp"
#include "ui/data/csv_loader.hpp"

namespace spectra
{

// The name of each column of the file in a formula.  Columns whose header cannot
// be one (empty, "e", the same as another's) have their number: "col3".
std::vector<std::string> csv_formula_names(const CsvData& data);

// A word in quotes that its column does not have, as in state == "STABLE".
enum class CsvNewWord : uint8_t
{
    Error,     // for who types the formula
    MayCome,   // no cell is equal to it: the file may have it later, or never
};

// A formula over the columns of `data`, which must outlive it.  A text column is only
// compared with the words it has.
class CsvFormula
{
   public:
    CsvFormula(const CsvData&     data,
               const std::string& formula,
               CsvNewWord         new_word = CsvNewWord::Error);

    // Why it cannot be used, for the user; "" when it can.
    const std::string& error() const { return error_; }
    // The columns it reads, in the order it names them.
    const std::vector<size_t>& columns() const { return columns_; }
    // It reads dates and gives dates.  The time between two dates is none.
    bool is_datetime() const { return is_datetime_; }

    // The result in one row, NaN when there is none.
    double at(size_t row);
    // In every row; empty with an error().
    std::vector<double> values();

   private:
    std::string bind_words(CsvNewWord new_word);
    bool        gives_dates();

    const CsvData*      data_;
    ExpressionEngine    engine_;
    std::string         error_;
    std::vector<size_t> columns_;
    std::vector<double> cells_;   // of one row
    bool                is_datetime_ = false;
};

// `data` with the dates that `formula` reads and that read both ways (03/04/2024)
// all in one order: in `order`, or, for None, day first when one of them is.
CsvData csv_with_formula_dates(CsvData            data,
                               const std::string& formula,
                               CsvDateOrder       order = CsvDateOrder::None);

// `data` with the result as its last column, called `label` ("": as the formula).
// It takes the place of an earlier one.  `error`: why `data` stayed as it was.
CsvData csv_with_x_formula(CsvData            data,
                           const std::string& formula,
                           const std::string& label,
                           std::string*       error    = nullptr,
                           CsvNewWord         new_word = CsvNewWord::Error);

// ─── Seconds in one column, the rest in another ─────────────────────────────

enum class CsvFractionUnit : uint8_t
{
    Seconds,   // 0.25
    Milliseconds,
    Microseconds,
    Nanoseconds,
};

struct CsvSecondsFraction
{
    int             seconds  = 0;   // column
    int             fraction = 0;   // column
    CsvFractionUnit unit     = CsvFractionUnit::Nanoseconds;

    bool operator==(const CsvSecondsFraction&) const = default;
};

// The two columns, told by their names: sec and nanosec, secs and nsecs, ...
std::optional<CsvSecondsFraction> find_seconds_fraction(const CsvData& data);

// What a column of fractions counts: by its name, else by its largest value.
CsvFractionUnit guess_fraction_unit(const CsvData& data, size_t column);

// "sec + nanosec / 1e9"
std::string seconds_fraction_formula(const CsvData& data, const CsvSecondsFraction& columns);

}   // namespace spectra
