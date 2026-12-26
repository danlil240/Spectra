#pragma once

// array_table.hpp — a table from the arrays of a file (NumPy, MATLAB).  Arrays of
// one length make a table; a file with arrays of several lengths has several.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "io/inflate.hpp"
#include "ui/data/table_readers.hpp"

namespace spectra
{

// Numbers in the memory of the file: an array, or one field of its records.
struct TableArray
{
    enum class Kind : uint8_t
    {
        Integer,
        Unsigned,
        Real,
        Text,           // Latin-1
        WideText,       // UTF-32
        Date,           // whole units since 1970
        CalendarDate,   // years or months since 1970
        Duration,
    };

    std::string name;
    std::string suffix{};   // ".real"
    Kind        kind       = Kind::Real;
    size_t      bytes      = 8;   // of one value
    bool        big_endian = false;
    // A date or duration of n is n * unit / per_second seconds; a calendar date
    // n * unit months.
    int64_t unit       = 1;
    int64_t per_second = 1;

    size_t rows   = 1;
    size_t cols   = 1;
    bool   vector = true;   // one column with the name of the array

    // Where value (r, c) is: offset + r * row_step + c * col_step in the bytes of
    // `source`, as ReadArrayBytes knows it.
    size_t source   = 0;
    size_t offset   = 0;
    size_t row_step = 0;
    size_t col_step = 0;
};

// The names that the columns of a matrix get.
enum class ArrayNames : uint8_t
{
    Python,   // pos[:,0], or pos[0] for a row
    Matlab,   // pos(:,1), or pos(1,:)
};

// Gives the bytes of a source, or at least the first `want` of them.  `go_on` is
// called with the bytes read so far; false stops.  On failure the reason is in
// `error`.
using ReadArrayBytes = std::function<bool(size_t                             source,
                                          size_t                             want,
                                          const std::function<bool(size_t)>& go_on,
                                          ByteBuffer&                        out,
                                          std::string&                       error)>;

// `left_out`: what else is in the file, for the user ("cube (3 dimensions)").
CsvData table_of_arrays(std::vector<TableArray>  arrays,
                        std::vector<std::string> left_out,
                        ArrayNames               names,
                        const ReadArrayBytes&    read,
                        const TableRead&         how);

// a * b, or false when that is too large.
bool multiply(size_t a, size_t b, size_t& out);

}   // namespace spectra
