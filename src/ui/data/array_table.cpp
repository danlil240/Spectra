#include "ui/data/array_table.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

#include "core/datetime_ticks.hpp"
#include "core/utf8.hpp"
#include "ui/overlay/readout_format.hpp"

namespace spectra
{

namespace
{

using Kind = TableArray::Kind;

constexpr double           NAN_VALUE    = std::numeric_limits<double>::quiet_NaN();
constexpr size_t           PREVIEW_ROWS = 5;
constexpr size_t           MAX_COLUMNS  = 10'000;
constexpr std::string_view TURNED       = " (turned)";

// An array in a table: as it is, or with its rows as columns.
struct Part
{
    size_t array  = 0;
    bool   turned = false;
};

struct Group
{
    std::string       name;
    size_t            rows = 0;
    std::vector<Part> parts;
    bool              second = false;   // the other way to read a matrix of a group before
};

template <typename T>
T load(const uint8_t* p, bool big_endian)
{
    std::array<uint8_t, sizeof(T)> bytes;
    std::memcpy(bytes.data(), p, sizeof(T));
    if (big_endian != (std::endian::native == std::endian::big))
        std::ranges::reverse(bytes);
    return std::bit_cast<T>(bytes);
}

double half_to_double(uint16_t h)
{
    const int    exponent = (h >> 10) & 31;
    const int    mantissa = h & 1023;
    const double sign     = (h & 0x8000) != 0 ? -1.0 : 1.0;
    if (exponent == 31)
        return mantissa != 0 ? NAN_VALUE : sign * std::numeric_limits<double>::infinity();
    return exponent == 0 ? sign * std::ldexp(mantissa, -24)
                         : sign * std::ldexp(mantissa + 1024, exponent - 25);
}

// Dates and durations, in seconds.  The smallest number stands for "no date".
double to_seconds(const TableArray& a, int64_t n)
{
    if (n == std::numeric_limits<int64_t>::min())
        return NAN_VALUE;
    if (a.kind == Kind::CalendarDate)
    {
        const double months = static_cast<double>(n) * static_cast<double>(a.unit);
        if (std::abs(months) > 12.0 * 100'000.0)
            return NAN_VALUE;
        const auto    m    = static_cast<int64_t>(months);
        const int64_t year = 1970 + (m >= 0 ? m : m - 11) / 12;
        return static_cast<double>(
                   days_from_civil(year, static_cast<int>(m - (year - 1970) * 12) + 1, 1))
               * 86400.0;
    }
    // Whole seconds and the rest apart: nanoseconds since 1970 have more digits
    // than a double.
    const auto unit = static_cast<double>(a.unit);
    return static_cast<double>(n / a.per_second) * unit
           + static_cast<double>(n % a.per_second) * unit / static_cast<double>(a.per_second);
}

// Calls fn with a function that reads one value of the array at a place.
template <typename Fn>
void with_reader(const TableArray& a, const Fn& fn)
{
    const bool big    = a.big_endian;
    const auto number = [&]<typename T>(T)
    { fn([big](const uint8_t* p) { return static_cast<double>(load<T>(p, big)); }); };
    switch (a.kind)
    {
        case Kind::Real:
            if (a.bytes == 8)
                number(double{});
            else if (a.bytes == 4)
                number(float{});
            else
                fn([big](const uint8_t* p) { return half_to_double(load<uint16_t>(p, big)); });
            break;
        case Kind::Integer:
            if (a.bytes == 8)
                number(int64_t{});
            else if (a.bytes == 4)
                number(int32_t{});
            else if (a.bytes == 2)
                number(int16_t{});
            else
                number(int8_t{});
            break;
        case Kind::Unsigned:
            if (a.bytes == 8)
                number(uint64_t{});
            else if (a.bytes == 4)
                number(uint32_t{});
            else if (a.bytes == 2)
                number(uint16_t{});
            else
                number(uint8_t{});
            break;
        case Kind::Date:
        case Kind::CalendarDate:
        case Kind::Duration:
            fn([&](const uint8_t* p) { return to_seconds(a, load<int64_t>(p, big)); });
            break;
        case Kind::Text:
        case Kind::WideText:
            fn([](const uint8_t*) { return NAN_VALUE; });
            break;
    }
}

bool is_text(const TableArray& a)
{
    return a.kind == Kind::Text || a.kind == Kind::WideText;
}

bool is_date(const TableArray& a)
{
    return a.kind == Kind::Date || a.kind == Kind::CalendarDate;
}

std::string text_at(const TableArray& a, const uint8_t* p)
{
    std::string out;
    if (a.kind == Kind::Text)
    {
        const auto*      chars = reinterpret_cast<const char*>(p);
        std::string_view text(chars, a.bytes);
        text = text.substr(0, text.find('\0'));
        return utf8_valid(text) ? std::string(text) : cp1252_to_utf8(text);
    }
    for (size_t i = 0; i + 4 <= a.bytes; i += 4)
    {
        const auto letter = load<uint32_t>(p + i, a.big_endian);
        if (letter == 0)
            break;
        utf8_append(out, letter < 0x110000 ? letter : 0xFFFD);
    }
    return out;
}

std::string value_text(const TableArray& a, const uint8_t* p)
{
    if (is_text(a))
        return text_at(a, p);
    double value = NAN_VALUE;
    with_reader(a, [&](const auto& read) { value = read(p); });
    if (std::isnan(value))
        return "";
    return is_date(a) ? format_datetime_readout(value)
                      : ui::format_sample(value, 0.0, a.kind == Kind::Real && a.bytes == 4);
}

// The last bytes that the array takes, or false when that is too large.
bool end_of(const TableArray& a, size_t rows, size_t cols, size_t& end)
{
    size_t down   = 0;
    size_t across = 0;
    if (rows == 0 || cols == 0 || !multiply(rows - 1, a.row_step, down)
        || !multiply(cols - 1, a.col_step, across))
        return false;
    static constexpr size_t MOST = std::numeric_limits<size_t>::max() / 8;
    if (down > MOST || across > MOST || a.offset > MOST || a.bytes > MOST)
        return false;
    end = a.offset + down + across + a.bytes;
    return true;
}

// Time comes first in its table: the first column is offered as x.
bool is_time_like(const TableArray& a)
{
    if (a.kind == Kind::Date || a.kind == Kind::CalendarDate)
        return true;
    std::string name = a.name.substr(a.name.rfind('.') + 1);
    std::ranges::transform(name,
                           name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static constexpr std::string_view NAMES[] = {"t",
                                                 "ts",
                                                 "time",
                                                 "times",
                                                 "timestamp",
                                                 "timestamps",
                                                 "tout",
                                                 "t_s",
                                                 "t_ms",
                                                 "t_us",
                                                 "t_ns"};
    return std::ranges::find(NAMES, name) != std::end(NAMES) || name.starts_with("time_")
           || name.starts_with("timestamp_");
}

std::string column_name(const TableArray& a, const Part& part, size_t column, ArrayNames names)
{
    const std::string unit = a.kind == Kind::Duration ? " (s)" : "";
    if (a.vector && a.name.empty())   // of a .npy file: "", "real" and "imag"
        return a.suffix.substr(a.suffix.empty() ? 0 : 1);
    if (a.vector)
        return a.name + a.suffix + unit;
    if (a.name.empty())
        return (part.turned ? "Row " : "Column ") + std::to_string(column + 1) + a.suffix + unit;
    const std::string number =
        std::to_string(column + (names == ArrayNames::Matlab ? size_t{1} : size_t{0}));
    if (names == ArrayNames::Matlab)
        return a.name + (part.turned ? "(" + number + ",:)" : "(:," + number + ")") + a.suffix
               + unit;
    return a.name + (part.turned ? "[" + number + "]" : "[:," + number + "]") + a.suffix + unit;
}

std::vector<Group> group_arrays(const std::vector<TableArray>& arrays,
                                std::vector<std::string>&      left_out)
{
    std::vector<Group> groups;
    const auto         vectors = [&](size_t rows) {
        return std::ranges::any_of(arrays,
                                   [&](const auto& a) { return a.vector && a.rows == rows; });
    };
    const auto add = [&](const Part& part, size_t rows)
    {
        auto group = std::ranges::find(groups, rows, &Group::rows);
        if (group == groups.end())
            group = groups.insert(groups.end(), Group{.name{}, .rows = rows, .parts{}});
        group->parts.push_back(part);
    };
    std::vector<Part> others;   // the second way to read a wide matrix
    for (size_t i = 0; i < arrays.size(); ++i)
    {
        const TableArray& a    = arrays[i];
        const bool        wide = !a.vector && a.cols > a.rows;
        // Where arrays of both lengths are, the longer are the samples: x of 2 states
        // and 1000 times beside x0 of 2 and t of 1000.
        const bool   across = !a.vector && vectors(a.cols) && (wide || !vectors(a.rows));
        const bool   fits   = !a.vector && !across && vectors(a.rows);
        const bool   turned = across || (wide && !fits && a.cols > 100 && a.cols > 10 * a.rows);
        const size_t cols   = a.vector ? 1 : turned ? a.rows : a.cols;
        if (cols > MAX_COLUMNS)
        {
            left_out.push_back(a.name + " (" + std::to_string(cols) + " columns are too many)");
            continue;
        }
        add({i, turned}, turned ? a.cols : a.rows);
        if (wide && !fits && !across && (turned ? a.cols : a.rows) <= MAX_COLUMNS)
            others.push_back({i, !turned});
    }
    for (Group& group : groups)
        std::ranges::stable_partition(group.parts,
                                      [&](const Part& p) { return is_time_like(arrays[p.array]); });
    for (const Part& p : others)
        groups.push_back({.name{},
                          .rows   = p.turned ? arrays[p.array].cols : arrays[p.array].rows,
                          .parts  = {p},
                          .second = true});
    for (Group& group : groups)
    {
        const TableArray& a = arrays[group.parts[0].array];
        group.name          = (a.name.empty() ? "array" : a.name)
                     + (group.parts[0].turned ? std::string(TURNED) : "");
    }
    return groups;
}

std::string group_label(const std::vector<TableArray>& arrays, const Group& group)
{
    static constexpr size_t  LISTED = 3;
    size_t                   cols   = 0;
    std::string              names;
    std::vector<std::string> listed;
    for (const Part& p : group.parts)
    {
        const TableArray& a = arrays[p.array];
        cols += p.turned ? a.rows : a.cols;
        if (a.name.empty() || std::ranges::find(listed, a.name) != listed.end())
            continue;
        listed.push_back(a.name);
        if (listed.size() <= LISTED)
            names += (names.empty() ? "" : ", ") + a.name;
    }
    if (listed.size() > LISTED)
        names += " and " + std::to_string(listed.size() - LISTED) + " more";
    const std::string size = std::to_string(group.rows) + (group.rows == 1 ? " row, " : " rows, ")
                             + std::to_string(cols) + (cols == 1 ? " column" : " columns");
    return names.empty() ? size : names + "  (" + size + ")";
}

// The table called `name`: also by any of its arrays, as the first of them may be
// new.  -1 when there is none.
int find_group(const std::vector<TableArray>& arrays,
               const std::vector<Group>&      groups,
               std::string_view               name)
{
    for (size_t g = 0; g < groups.size(); ++g)
        if (groups[g].name == name)
            return static_cast<int>(g);
    const bool turned = name.ends_with(TURNED);
    if (turned)
        name.remove_suffix(TURNED.size());
    for (size_t g = 0; g < groups.size(); ++g)
        for (const Part& p : groups[g].parts)
            if (arrays[p.array].name == name && p.turned == turned)
                return static_cast<int>(g);
    return -1;
}

std::string joined(const std::vector<std::string>& items)
{
    static constexpr size_t LISTED = 6;
    std::string             out;
    for (size_t i = 0; i < items.size() && i < LISTED; ++i)
        out += (i == 0 ? "" : ", ") + items[i];
    if (items.size() > LISTED)
        out += " and " + std::to_string(items.size() - LISTED) + " more";
    return out;
}

}   // namespace

bool multiply(size_t a, size_t b, size_t& out)
{
    if (b != 0 && a > std::numeric_limits<size_t>::max() / b)
        return false;
    out = a * b;
    return true;
}

CsvData table_error(std::string error)
{
    CsvData result;
    result.error = std::move(error);
    return result;
}

CsvData table_of_arrays(std::vector<TableArray>  arrays,
                        std::vector<std::string> left_out,
                        ArrayNames               names,
                        const ReadArrayBytes&    read,
                        const TableRead&         how)
{
    std::erase_if(arrays,
                  [&](const TableArray& a)
                  {
                      if (a.rows > 0 && a.cols > 0 && a.bytes > 0)
                          return false;
                      left_out.push_back((a.name.empty() ? "The array" : a.name) + " (empty)");
                      return true;
                  });
    std::string error;
    const auto  read_part = [&](size_t source, size_t want, ByteBuffer& out)
    { return read(source, want, [&](size_t) { return !how.stopped(); }, out, error); };

    // Settings such as fs = 1000 next to arrays: one value is no curve.
    const auto one_value = [](const TableArray& a) { return a.rows == 1 && a.cols == 1; };
    if (!std::ranges::all_of(arrays, one_value))
    {
        std::erase_if(
            arrays,
            [&](const TableArray& a)
            {
                if (!one_value(a))
                    return false;
                size_t     end = 0;
                ByteBuffer bytes;
                const bool there =
                    end_of(a, 1, 1, end) && read_part(a.source, end, bytes) && bytes.size >= end;
                left_out.push_back(a.name + a.suffix + " = "
                                   + (there ? value_text(a, bytes.data.get() + a.offset) : "?"));
                return true;
            });
    }
    const std::vector<Group> groups = group_arrays(arrays, left_out);
    if (groups.empty())
        return table_error(left_out.empty()
                               ? "There is no array in it"
                               : "There is no array of numbers in it to plot: " + joined(left_out));

    CsvData result;
    result.source   = CsvSource::Arrays;
    result.options  = how.options;
    result.left_out = joined(left_out);
    int chosen      = 0;
    if (!how.options.table.empty())
    {
        chosen = find_group(arrays, groups, how.options.table);
        if (chosen < 0 && groups.size() == 1 && !how.options.table.ends_with(TURNED))
            chosen = 0;
        if (chosen < 0)
            return table_error("There is no table \"" + how.options.table + "\" in it");
    }
    else
    {
        // The longest that can be plotted.
        const auto plottable = [&](const Group& g) {
            return std::ranges::any_of(g.parts,
                                       [&](const Part& p) { return !is_text(arrays[p.array]); });
        };
        for (size_t g = 1; g < groups.size(); ++g)
        {
            const Group& best = groups[static_cast<size_t>(chosen)];
            if (!groups[g].second && plottable(groups[g])
                && (!plottable(best) || groups[g].rows > best.rows))
                chosen = static_cast<int>(g);
        }
    }
    const Group& group = groups[static_cast<size_t>(chosen)];
    result.options.table.clear();
    if (groups.size() > 1)
    {
        for (const Group& g : groups)
            result.tables.push_back({g.name, group_label(arrays, g)});
        result.options.table = group.name;
    }

    // The columns, and then their values, one source after another.
    struct Column
    {
        const TableArray* array;
        size_t            offset;
        size_t            step;
    };
    std::vector<Column> columns;
    std::vector<size_t> sources;
    const size_t        rows = std::min(group.rows, how.max_rows);
    for (const Part& p : group.parts)
    {
        const TableArray& a    = arrays[p.array];
        const size_t      cols = p.turned ? a.rows : a.cols;
        for (size_t c = 0; c < cols; ++c)
        {
            columns.push_back({&a,
                               a.offset + c * (p.turned ? a.row_step : a.col_step),
                               p.turned ? a.col_step : a.row_step});
            result.headers.push_back(column_name(a, p, c, names));
        }
        if (std::ranges::find(sources, a.source) == sources.end())
            sources.push_back(a.source);
    }
    if (columns.size() > MAX_COLUMNS)
        return table_error("It has too many columns (" + std::to_string(columns.size()) + ")");
    disambiguate_headers(result.headers);
    result.num_cols = columns.size();
    result.num_rows = rows;
    result.columns.resize(columns.size());
    result.column_is_datetime.resize(columns.size(), 0);
    result.column_is_text.resize(columns.size(), 0);
    result.column_date_order.resize(columns.size(), CsvDateOrder::None);
    result.column_date_ambiguous.resize(columns.size(), 0);
    result.preview.assign(std::min(rows, PREVIEW_ROWS), std::vector<std::string>(columns.size()));

    for (size_t s = 0; s < sources.size(); ++s)
    {
        size_t want = 0;
        for (const Part& p : group.parts)
        {
            const TableArray& a   = arrays[p.array];
            size_t            end = 0;
            if (a.source != sources[s])
                continue;
            if (!end_of(a, p.turned ? a.rows : rows, p.turned ? rows : a.cols, end))
                return table_error("It is damaged");
            want = std::max(want, end);
        }
        const auto part = [&](double of_source)
        { return (static_cast<double>(s) + of_source) / static_cast<double>(sources.size()); };
        ByteBuffer bytes;
        const bool there = read(
            sources[s],
            want,
            [&](size_t n)
            { return how.go_on(part(0.8 * static_cast<double>(n) / static_cast<double>(want))); },
            bytes,
            error);
        if (how.stopped())
            return table_error("Cancelled");
        if (!there)
            return table_error(error);
        if (bytes.size < want)
            return table_error("It is damaged or not complete");
        for (size_t c = 0; c < columns.size(); ++c)
        {
            const TableArray& a = *columns[c].array;
            if (a.source != sources[s])
                continue;
            const uint8_t* const from = bytes.data.get() + columns[c].offset;
            const size_t         step = columns[c].step;
            std::vector<double>& to   = result.columns[c];
            to.resize(rows);
            with_reader(a,
                        [&](const auto& value)
                        {
                            for (size_t r = 0; r < rows; ++r)
                                to[r] = value(from + r * step);
                        });
            for (size_t r = 0; r < result.preview.size(); ++r)
                result.preview[r][c] = value_text(a, from + r * step);
            result.column_is_text[c]     = is_text(a) ? 1 : 0;
            result.column_is_datetime[c] = is_date(a) ? 1 : 0;
            if (how.stopped())
                return table_error("Cancelled");
        }
        how.go_on(part(1.0));
    }
    if (std::ranges::all_of(result.column_is_text, [](uint8_t text) { return text != 0; }))
        result.error = "No numeric values found";
    return result;
}

}   // namespace spectra
