#include "csv_loader.hpp"

#include "core/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <unordered_set>

namespace spectra
{

namespace
{

std::string_view trim_view(std::string_view s)
{
    size_t begin = 0;
    while (begin < s.size() && std::isspace(static_cast<unsigned char>(s[begin])))
        ++begin;
    size_t end = s.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    return s.substr(begin, end - begin);
}

// strtod over a view (the buffer is not NUL-terminated per field).  The whole
// field must be consumed.
bool try_parse_double(std::string_view s, double& out)
{
    if (s.empty())
        return false;
    char        stack[64];
    std::string heap;
    const char* text = nullptr;
    if (s.size() < sizeof(stack))
    {
        std::memcpy(stack, s.data(), s.size());
        stack[s.size()] = '\0';
        text            = stack;
    }
    else
    {
        heap.assign(s);
        text = heap.c_str();
    }
    char*        end = nullptr;
    const double val = std::strtod(text, &end);
    if (end == text || *end != '\0')
        return false;
    out = val;
    return true;
}

// "1,5" in a file whose separator is not the comma: a decimal comma.
bool try_parse_decimal_comma(std::string_view s, double& out)
{
    const size_t comma = s.find(',');
    if (comma == std::string_view::npos || s.find(',', comma + 1) != std::string_view::npos
        || s.size() >= 63)
        return false;
    char buf[64];
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()] = '\0';
    buf[comma]    = '.';
    return try_parse_double(std::string_view(buf, s.size()), out);
}

// True when float storage would round `value` by more than half a unit in the
// last decimal written in `field` ("47.3977419": 5e-8; float spacing there is
// 3.8e-6), i.e. the column needs a double base to keep the digits it was
// written with.  "102.9989" or "0.1" are held well enough by float.
bool float_loses_written_digits(std::string_view field, double value)
{
    const double err = std::abs(static_cast<double>(static_cast<float>(value)) - value);
    if (err == 0.0)
        return false;
    const size_t     e        = field.find_first_of("eE");
    std::string_view mantissa = field.substr(0, e);
    int              exp10    = 0;
    if (e != std::string_view::npos)
    {
        // The field already parsed as a number, so the exponent is digits.
        const std::string_view ex  = field.substr(e + 1);
        const bool             neg = !ex.empty() && ex.front() == '-';
        for (char c : ex)
            if (c >= '0' && c <= '9')
                exp10 = std::min(exp10 * 10 + (c - '0'), 400);
        if (neg)
            exp10 = -exp10;
    }
    int          decimals = 0;
    const size_t dot      = mantissa.find_first_of(".,");
    if (dot != std::string_view::npos)
        for (char c : mantissa.substr(dot + 1))
            decimals += (c >= '0' && c <= '9') ? 1 : 0;
    // 10^k from a table: this runs for every value of a column whose decimals
    // float can't hold exactly, so std::pow showed in the load time.
    static constexpr double kPow10[] = {
        1e-24, 1e-23, 1e-22, 1e-21, 1e-20, 1e-19, 1e-18, 1e-17, 1e-16, 1e-15, 1e-14, 1e-13, 1e-12,
        1e-11, 1e-10, 1e-9,  1e-8,  1e-7,  1e-6,  1e-5,  1e-4,  1e-3,  1e-2,  1e-1,  1e0,   1e1,
        1e2,   1e3,   1e4,   1e5,   1e6,   1e7,   1e8,   1e9,   1e10,  1e11,  1e12,  1e13,  1e14,
        1e15,  1e16,  1e17,  1e18,  1e19,  1e20,  1e21,  1e22,  1e23,  1e24};
    const int    k    = exp10 - decimals;
    const double unit = (k >= -24 && k <= 24) ? kPow10[k + 24] : std::pow(10.0, k);
    return err > 0.5 * unit;
}

bool parse_fixed_width_int(std::string_view s, size_t pos, size_t width, int& out)
{
    if (pos + width > s.size())
        return false;

    int value = 0;
    for (size_t i = 0; i < width; ++i)
    {
        const auto ch = static_cast<unsigned char>(s[pos + i]);
        if (!std::isdigit(ch))
            return false;
        value = value * 10 + static_cast<int>(ch - '0');
    }

    out = value;
    return true;
}

bool starts_with_four_digits(std::string_view s)
{
    return s.size() >= 4 && std::isdigit(static_cast<unsigned char>(s[0])) != 0
           && std::isdigit(static_cast<unsigned char>(s[1])) != 0
           && std::isdigit(static_cast<unsigned char>(s[2])) != 0
           && std::isdigit(static_cast<unsigned char>(s[3])) != 0;
}

bool looks_like_datetime_candidate(std::string_view s)
{
    if (!starts_with_four_digits(s))
        return false;

    for (size_t i = 4; i < s.size(); ++i)
    {
        const char c = s[i];
        if (c == '-' || c == '/' || c == '.' || c == 'T' || c == 't' || c == '_' || c == 'Z'
            || c == 'z' || c == ' ' || c == ':' || c == '+' || c == ',')
        {
            return true;
        }
    }

    return s.size() >= 14;
}

bool is_date_separator(char c)
{
    return c == '-' || c == '/' || c == '.';
}

bool is_time_separator(char c)
{
    return c == ':' || c == '-';
}

bool is_fraction_separator(char c)
{
    return c == '.' || c == ',' || c == '_';
}

void skip_spaces(std::string_view s, size_t& pos)
{
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos])))
        ++pos;
}

bool parse_fractional_part(std::string_view s, size_t& pos, double& out)
{
    if (pos >= s.size() || !is_fraction_separator(s[pos]))
        return true;

    ++pos;
    if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos])))
        return false;

    double scale = 0.1;
    while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos])))
    {
        out += static_cast<double>(s[pos] - '0') * scale;
        scale *= 0.1;
        ++pos;
    }
    return true;
}

bool parse_date_part(std::string_view s, size_t& pos, int& year, int& month, int& day)
{
    if (!parse_fixed_width_int(s, 0, 4, year))
        return false;

    if (s.size() >= 10 && is_date_separator(s[4]) && s[7] == s[4])
    {
        if (!parse_fixed_width_int(s, 5, 2, month) || !parse_fixed_width_int(s, 8, 2, day))
            return false;
        pos = 10;
        return true;
    }

    if (s.size() >= 8 && std::isdigit(static_cast<unsigned char>(s[4]))
        && std::isdigit(static_cast<unsigned char>(s[5]))
        && std::isdigit(static_cast<unsigned char>(s[6]))
        && std::isdigit(static_cast<unsigned char>(s[7])))
    {
        if (!parse_fixed_width_int(s, 4, 2, month) || !parse_fixed_width_int(s, 6, 2, day))
            return false;
        pos = 8;
        return true;
    }

    return false;
}

bool parse_time_part(std::string_view s,
                     size_t&          pos,
                     int&             hour,
                     int&             minute,
                     int&             second,
                     double&          fractional_second)
{
    if (!parse_fixed_width_int(s, pos, 2, hour))
        return false;
    pos += 2;

    if (pos >= s.size())
        return false;

    if (is_time_separator(s[pos]))
    {
        const char sep = s[pos];
        ++pos;

        if (!parse_fixed_width_int(s, pos, 2, minute))
            return false;
        pos += 2;

        if (pos < s.size() && s[pos] == sep)
        {
            ++pos;
            if (!parse_fixed_width_int(s, pos, 2, second))
                return false;
            pos += 2;

            if (!parse_fractional_part(s, pos, fractional_second))
                return false;
        }

        return true;
    }

    if (!std::isdigit(static_cast<unsigned char>(s[pos])))
        return false;

    if (!parse_fixed_width_int(s, pos, 2, minute))
        return false;
    pos += 2;

    if (pos + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))
        && std::isdigit(static_cast<unsigned char>(s[pos + 1])))
    {
        if (!parse_fixed_width_int(s, pos, 2, second))
            return false;
        pos += 2;

        if (!parse_fractional_part(s, pos, fractional_second))
            return false;
    }

    return true;
}

bool parse_timezone_part(std::string_view s,
                         size_t&          pos,
                         bool&            has_timezone,
                         int&             timezone_sign,
                         int&             timezone_hours,
                         int&             timezone_minutes)
{
    skip_spaces(s, pos);
    if (pos >= s.size())
        return true;

    if (s[pos] == 'Z' || s[pos] == 'z')
    {
        has_timezone = true;
        ++pos;
        return true;
    }

    if (s[pos] != '+' && s[pos] != '-')
        return false;

    has_timezone  = true;
    timezone_sign = (s[pos] == '+') ? 1 : -1;
    ++pos;

    if (!parse_fixed_width_int(s, pos, 2, timezone_hours))
        return false;
    pos += 2;

    if (pos < s.size() && (s[pos] == ':' || s[pos] == '_'))
    {
        ++pos;
        if (!parse_fixed_width_int(s, pos, 2, timezone_minutes))
            return false;
        pos += 2;
        return true;
    }

    if (pos + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))
        && std::isdigit(static_cast<unsigned char>(s[pos + 1])))
    {
        if (!parse_fixed_width_int(s, pos, 2, timezone_minutes))
            return false;
        pos += 2;
    }

    return true;
}

bool try_parse_datetime(std::string_view view, double& out)
{
    view = trim_view(view);
    if (view.empty())
        return false;

    int    year_value  = 0;
    int    month_value = 0;
    int    day_value   = 0;
    size_t pos         = 0;
    if (!parse_date_part(view, pos, year_value, month_value, day_value))
        return false;

    int    hour_value        = 0;
    int    minute_value      = 0;
    int    second_value      = 0;
    double fractional_second = 0.0;
    bool   has_timezone      = false;
    int    timezone_sign     = 1;
    int    timezone_hours    = 0;
    int    timezone_minutes  = 0;

    if (pos < view.size())
    {
        if (view[pos] == 'T' || view[pos] == 't' || view[pos] == '_')
            ++pos;
        else if (std::isspace(static_cast<unsigned char>(view[pos])))
            skip_spaces(view, pos);
        else if (pos != 8 || !std::isdigit(static_cast<unsigned char>(view[pos])))
            return false;

        if (pos >= view.size())
            return false;

        if (!parse_time_part(view, pos, hour_value, minute_value, second_value, fractional_second))
            return false;

        if (!parse_timezone_part(view,
                                 pos,
                                 has_timezone,
                                 timezone_sign,
                                 timezone_hours,
                                 timezone_minutes))
            return false;

        skip_spaces(view, pos);
        if (pos != view.size())
            return false;
    }

    if (hour_value > 23 || minute_value > 59 || second_value > 59 || timezone_hours > 23
        || timezone_minutes > 59)
    {
        return false;
    }

    using namespace std::chrono;

    const year_month_day ymd{year{year_value},
                             month{static_cast<unsigned>(month_value)},
                             day{static_cast<unsigned>(day_value)}};
    if (!ymd.ok())
        return false;

    double seconds = duration<double>(sys_days{ymd}.time_since_epoch()).count();
    seconds += static_cast<double>(hour_value * 3600 + minute_value * 60 + second_value);
    seconds += fractional_second;

    if (has_timezone)
    {
        const auto timezone_offset =
            static_cast<double>(timezone_sign * (timezone_hours * 3600 + timezone_minutes * 60));
        seconds -= timezone_offset;
    }

    out = seconds;
    return true;
}

// Next line of `text` from `pos` (which moves past it), without its line end.
std::string_view next_line(std::string_view text, size_t& pos)
{
    const size_t     nl   = text.find('\n', pos);
    const size_t     end  = nl == std::string_view::npos ? text.size() : nl;
    std::string_view line = text.substr(pos, end - pos);
    pos                   = nl == std::string_view::npos ? text.size() : nl + 1;
    if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
    return line;
}

// Blank lines and '#' / '//' comment lines carry no data.
bool is_skippable_line(std::string_view line)
{
    const std::string_view t = trim_view(line);
    return t.empty() || t.front() == '#' || (t.size() >= 2 && t[0] == '/' && t[1] == '/');
}

// Number of `delim` separators in `line` outside double quotes.
int count_delimiters(std::string_view line, char delim)
{
    int  n         = 0;
    bool in_quotes = false;
    for (char c : line)
    {
        if (c == '"')
            in_quotes = !in_quotes;
        else if (c == delim && !in_quotes)
            ++n;
    }
    return n;
}

// ' ' as the separator stands for runs of spaces and tabs ("t  x  y").
bool is_whitespace_sep(char c)
{
    return c == ' ' || c == '\t';
}

// Number of whitespace runs between fields of `line` outside double quotes.
int count_whitespace_runs(std::string_view line)
{
    line          = trim_view(line);
    int  n        = 0;
    bool in_quote = false;
    bool in_run   = false;
    for (char c : line)
    {
        if (c == '"')
            in_quote = !in_quote;
        const bool sep = !in_quote && is_whitespace_sep(c);
        if (sep && !in_run)
            ++n;
        in_run = sep;
    }
    return n;
}

// Separator vote over the first data lines: the candidate that splits the most
// lines into the same (non-zero) number of fields wins.  On a tie a tab,
// semicolon or pipe beats the comma, because those files often carry decimal
// commas ("1,5;2,5") while the reverse is rare.  When none of them splits
// every line alike, runs of spaces and tabs separate the fields (' ') if they
// do ("t x y" / "0.1 1 1").
char detect_delimiter(const std::vector<std::string_view>& sample)
{
    static constexpr char CANDIDATES[] = {'\t', ';', '|', ','};
    char                  best         = ',';
    int                   best_lines   = 0;
    for (char cand : CANDIDATES)
    {
        std::vector<int> counts;
        counts.reserve(sample.size());
        for (std::string_view line : sample)
            counts.push_back(count_delimiters(line, cand));
        int agree = 0;
        for (int target : counts)
        {
            if (target == 0)
                continue;
            const int same = static_cast<int>(std::count(counts.begin(), counts.end(), target));
            agree          = std::max(agree, same);
        }
        if (agree > best_lines)
        {
            best_lines = agree;
            best       = cand;
        }
    }
    if (static_cast<size_t>(best_lines) < sample.size() && !sample.empty())
    {
        // Every line must split alike, and a line that is one date and time
        // ("2024-01-02 09:30:00") is a single field.
        const int target = count_whitespace_runs(sample.front());
        bool      alike  = target > 0;
        for (std::string_view line : sample)
        {
            double when = 0.0;
            if (!alike || count_whitespace_runs(line) != target
                || try_parse_datetime(trim_view(line), when))
            {
                alike = false;
                break;
            }
        }
        if (alike)
            return ' ';
    }
    return best;
}

// Splits one line.  Fields are trimmed; double quotes group text that holds
// the separator and "" inside quotes is a literal quote.  Views point into
// `line` or into `scratch` (which must outlive them and not reallocate: it is
// reserved up front).
void split_line(std::string_view               line,
                char                           delim,
                std::vector<std::string_view>& fields,
                std::string&                   scratch)
{
    fields.clear();
    scratch.clear();
    if (scratch.capacity() < line.size() + 1)
        scratch.reserve(line.size() + 1);
    // ' ': fields are separated by runs of spaces and tabs.
    const bool whitespace = delim == ' ';
    if (whitespace)
        line = trim_view(line);
    auto is_sep = [&](char c) { return whitespace ? is_whitespace_sep(c) : c == delim; };

    size_t pos = 0;
    while (true)
    {
        size_t end        = pos;
        bool   in_quotes  = false;
        bool   has_quotes = false;
        while (end < line.size() && (in_quotes || !is_sep(line[end])))
        {
            if (line[end] == '"')
            {
                in_quotes  = !in_quotes;
                has_quotes = true;
            }
            ++end;
        }
        std::string_view raw = line.substr(pos, end - pos);
        if (has_quotes)
        {
            const size_t start = scratch.size();
            bool         open  = false;
            for (size_t i = 0; i < raw.size(); ++i)
            {
                if (raw[i] != '"')
                {
                    scratch += raw[i];
                    continue;
                }
                if (open && i + 1 < raw.size() && raw[i + 1] == '"')
                {
                    scratch += '"';
                    ++i;
                    continue;
                }
                open = !open;
            }
            raw = std::string_view(scratch).substr(start);
        }
        fields.push_back(trim_view(raw));
        if (end >= line.size())
            break;
        pos = end + 1;
        while (whitespace && pos < line.size() && is_whitespace_sep(line[pos]))
            ++pos;
    }
}

}   // namespace

bool CsvData::plottable(size_t column) const
{
    if (column >= num_cols || column >= columns.size())
        return false;
    return column >= column_is_text.size() || column_is_text[column] == 0;
}

std::string CsvData::header(size_t column) const
{
    if (column < headers.size() && !headers[column].empty())
        return headers[column];
    return "Column " + std::to_string(column + 1);
}

static void disambiguate_headers(std::vector<std::string>& headers)
{
    // "t,value,value" -> "t", "value", "value (2)": the picker, legend and
    // Data sidebar can tell the columns apart.  Empty names stay empty
    // (header() shows "Column N" for them).
    std::unordered_set<std::string> taken(headers.begin(), headers.end());
    std::unordered_set<std::string> seen;
    for (auto& h : headers)
    {
        if (h.empty() || seen.insert(h).second)
            continue;
        for (int n = 2;; ++n)
        {
            std::string name = h + " (" + std::to_string(n) + ")";
            if (taken.insert(name).second)
            {
                h = std::move(name);
                seen.insert(h);
                break;
            }
        }
    }
}

CsvData parse_csv(const std::string& path, std::atomic<float>* progress)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        CsvData result;
        result.error = "Cannot open file: " + path;
        return result;
    }
    std::string text;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size > 0)
    {
        text.resize(static_cast<size_t>(size));
        file.read(text.data(), size);
        text.resize(static_cast<size_t>(std::max<std::streamsize>(file.gcount(), 0)));
    }
    else
    {
        // Pipes and special files report no size: read to the end.
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    return parse_csv_text(text, progress);
}

CsvData parse_csv_text(std::string_view text, std::atomic<float>* progress)
{
    CsvData result;
    if (progress)
        progress->store(0.0f, std::memory_order_relaxed);

    // A NUL byte means a binary file (an image renamed to .csv, UTF-16...).
    if (std::memchr(text.data(), '\0', std::min<size_t>(text.size(), 1 << 16)) != nullptr)
    {
        result.error = "Not a text file (it contains binary data)";
        return result;
    }
    // UTF-8 byte order mark.
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF")
        text.remove_prefix(3);
    // Not UTF-8: read it as Windows-1252 / Latin-1 (Excel and older tools
    // save "Temp \xB0C" that way), so headers show "Temp \u00B0C" and no raw
    // bytes reach labels, layouts or automation JSON.
    std::string transcoded;
    if (!utf8_valid(text))
    {
        transcoded = cp1252_to_utf8(text);
        text       = transcoded;
    }

    // Leading comments and blank lines are skipped; the next line decides the
    // header.  An Excel "sep=;" line names the separator outright.
    size_t pos            = 0;
    char   forced_delim   = 0;
    size_t first_line_pos = text.size();
    while (pos < text.size())
    {
        const size_t           line_start = pos;
        const std::string_view line       = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        const std::string_view t = trim_view(line);
        if (forced_delim == 0 && t.size() == 5 && t.substr(0, 4) == "sep=")
        {
            forced_delim = t[4];
            continue;
        }
        first_line_pos = line_start;
        break;
    }
    if (first_line_pos >= text.size())
    {
        result.error = "File is empty";
        return result;
    }

    // Sample the first lines for the separator vote.
    static constexpr size_t       SAMPLE_LINES = 20;
    std::vector<std::string_view> sample;
    for (size_t p = first_line_pos; p < text.size() && sample.size() < SAMPLE_LINES;)
    {
        const std::string_view line = next_line(text, p);
        if (!is_skippable_line(line))
            sample.push_back(line);
    }
    const char delim = forced_delim != 0 ? forced_delim : detect_delimiter(sample);
    result.delimiter = delim;

    std::vector<std::string_view> fields;
    std::string                   scratch;
    split_line(sample.front(), delim, fields, scratch);

    // Header row: at least one field that is neither a number nor a datetime.
    bool has_header = false;
    for (std::string_view f : fields)
    {
        double dummy = 0.0;
        if (!f.empty() && !try_parse_double(f, dummy) && !try_parse_datetime(f, dummy)
            && !(delim != ',' && try_parse_decimal_comma(f, dummy)))
        {
            has_header = true;
            break;
        }
    }

    result.num_cols = fields.size();
    if (has_header)
    {
        for (std::string_view f : fields)
            result.headers.emplace_back(f);
        disambiguate_headers(result.headers);
    }
    else
    {
        // Without a header a short first row must not hide later columns.
        std::vector<std::string_view> probe;
        std::string                   probe_scratch;
        for (std::string_view line : sample)
        {
            split_line(line, delim, probe, probe_scratch);
            result.num_cols = std::max(result.num_cols, probe.size());
        }
        for (size_t i = 0; i < result.num_cols; ++i)
            result.headers.push_back("Column " + std::to_string(i + 1));
    }
    if (result.num_cols == 0)
    {
        result.error = "No columns detected";
        return result;
    }
    const size_t ncols = result.num_cols;

    // Rows are parsed straight from the buffer into float columns.
    pos = first_line_pos;
    if (has_header)
        next_line(text, pos);
    const size_t row_estimate =
        static_cast<size_t>(
            std::count(text.begin() + static_cast<std::ptrdiff_t>(pos), text.end(), '\n'))
        + 1;
    result.columns.resize(ncols);
    for (auto& col : result.columns)
        col.reserve(row_estimate);

    // Per-column double base for values that exceed float precision
    // (datetimes, large numbers, and values written with more digits than
    // float holds, such as GPS latitude 47.3977419 or pressure 101325.123).
    // It is chosen at the first such value and the rows stored before it are
    // rebased, so every row of a column is relative to the same base:
    // absolute = column_offsets[c] + columns[c][i].
    std::vector<double>  base(ncols, 0.0);
    std::vector<uint8_t> has_base(ncols, 0);
    std::vector<size_t>  numeric_cells(ncols, 0);
    std::vector<size_t>  datetime_cells(ncols, 0);
    std::vector<size_t>  text_cells(ncols, 0);
    const float          nan = std::numeric_limits<float>::quiet_NaN();

    auto store = [&](size_t c, double value, bool force_base, std::string_view field)
    {
        auto& col = result.columns[c];
        if (has_base[c] == 0 && std::isfinite(value)
            && (force_base || std::abs(value) > 1e6 || float_loses_written_digits(field, value)))
        {
            has_base[c] = 1;
            base[c]     = value;
            for (float& earlier : col)
                earlier = static_cast<float>(static_cast<double>(earlier) - value);
        }
        col.push_back(static_cast<float>(value - base[c]));
    };

    static constexpr size_t PREVIEW_ROWS = 8;
    size_t                  rows         = 0;
    while (pos < text.size())
    {
        const std::string_view line = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        split_line(line, delim, fields, scratch);
        if (rows < PREVIEW_ROWS)
        {
            auto& row = result.preview.emplace_back(ncols);
            for (size_t c = 0; c < ncols && c < fields.size(); ++c)
                row[c].assign(fields[c]);
        }
        for (size_t c = 0; c < ncols; ++c)
        {
            const std::string_view field = c < fields.size() ? fields[c] : std::string_view{};
            double                 value = 0.0;
            if (field.empty())
            {
                // Missing cell: a gap in the line, never a zero.
                result.columns[c].push_back(nan);
            }
            else if (looks_like_datetime_candidate(field) && try_parse_datetime(field, value))
            {
                ++numeric_cells[c];
                ++datetime_cells[c];
                store(c, value, true, field);
            }
            else if (try_parse_double(field, value)
                     || (delim != ',' && try_parse_decimal_comma(field, value)))
            {
                ++numeric_cells[c];
                store(c, value, false, field);
            }
            else
            {
                ++text_cells[c];
                result.columns[c].push_back(nan);
            }
        }
        ++rows;
        if (progress && (rows & 0xFFF) == 0)
            progress->store(static_cast<float>(pos) / static_cast<float>(text.size()),
                            std::memory_order_relaxed);
    }

    result.num_rows       = rows;
    result.column_offsets = std::move(base);
    result.column_is_text.resize(ncols, 0);
    result.column_is_datetime.resize(ncols, 0);
    size_t total_numeric = 0;
    for (size_t c = 0; c < ncols; ++c)
    {
        total_numeric += numeric_cells[c];
        // Mostly words (or nothing at all): a text column, not plottable.
        result.column_is_text[c]     = (numeric_cells[c] == 0 || text_cells[c] > numeric_cells[c]);
        result.column_is_datetime[c] = (datetime_cells[c] * 2 > numeric_cells[c]);
    }
    if (progress)
        progress->store(1.0f, std::memory_order_relaxed);

    if (rows == 0)
        result.error = has_header ? "No data rows below the header" : "File is empty";
    else if (total_numeric == 0 && ncols == 1)
        result.error = "No numeric values found in its one column. Separate the columns with "
                       "commas, semicolons, tabs, pipes or spaces";
    else if (total_numeric == 0)
        result.error = "No numeric values found";
    return result;
}

std::vector<std::string> list_csv_files(const std::string& directory)
{
    std::vector<std::string> files;
    try
    {
        for (const auto& entry : std::filesystem::directory_iterator(directory))
        {
            if (!entry.is_regular_file())
                continue;
            auto ext = entry.path().extension().string();
            // Case-insensitive .csv check
            std::transform(ext.begin(),
                           ext.end(),
                           ext.begin(),
                           [](unsigned char c) { return std::tolower(c); });
            if (ext == ".csv" || ext == ".tsv" || ext == ".txt")
                files.push_back(entry.path().string());
        }
        std::sort(files.begin(), files.end());
    }
    catch (const std::exception&)
    {
        // Directory not accessible — return empty
    }
    return files;
}

}   // namespace spectra
