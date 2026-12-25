#include "csv_loader.hpp"

#include "core/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string_view>
#include <tuple>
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
    char*       text = nullptr;
    if (s.size() < sizeof(stack))
    {
        std::memcpy(stack, s.data(), s.size());
        stack[s.size()] = '\0';
        text            = stack;
    }
    else
    {
        heap.assign(s);
        text = heap.data();
    }
    char*  end = nullptr;
    double val = std::strtod(text, &end);
    // The host program may have set a locale with another decimal point.
    // (No std::from_chars: Apple's libc++ lacks it for floating point.)
    if (*end == '.')
    {
        const std::lconv* locale = std::localeconv();
        if (locale->decimal_point[0] != '.' && locale->decimal_point[1] == '\0')
        {
            *end = locale->decimal_point[0];
            val  = std::strtod(text, &end);
        }
    }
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
    // "15 Jan 2024", "Jan 15, 2024": the shortest is "5-Jan-24".
    if (s.size() >= 8
        && std::ranges::any_of(s.substr(0, 8), [](unsigned char c) { return std::isalpha(c); }))
        return true;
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

// Up to `max_digits` digits at `pos`, which moves past them.
bool parse_number(std::string_view s, size_t& pos, size_t max_digits, int& out)
{
    size_t width = 0;
    while (width < max_digits && pos + width < s.size()
           && std::isdigit(static_cast<unsigned char>(s[pos + width])))
        ++width;
    if (width == 0 || !parse_fixed_width_int(s, pos, width, out))
        return false;
    pos += width;
    return true;
}

bool parse_date_part(std::string_view s, size_t& pos, int& year, int& month, int& day)
{
    if (!parse_fixed_width_int(s, 0, 4, year))
        return false;

    if (s.size() >= 8 && is_date_separator(s[4]))
    {
        pos = 5;
        if (!parse_number(s, pos, 2, month) || pos >= s.size() || s[pos] != s[4])
            return false;
        ++pos;
        return parse_number(s, pos, 2, day);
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
    // Two digits, or one before a colon: "9:30".
    const size_t start = pos;
    if (!parse_number(s, pos, 2, hour) || pos >= s.size() || (pos - start == 1 && s[pos] != ':'))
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

bool same_word(std::string_view a, std::string_view b)
{
    return std::ranges::equal(a,
                              b,
                              [](unsigned char x, unsigned char y)
                              { return std::tolower(x) == std::tolower(y); });
}

// "UTC" and "GMT" say what a time without a zone is taken for.
void skip_utc(std::string_view s, size_t& pos)
{
    if (same_word(s.substr(pos, 3), "UTC") || same_word(s.substr(pos, 3), "GMT"))
        pos += 3;
}

// "AM" or "PM" after a time, if there is one: false when the hour is none.
bool parse_am_pm(std::string_view s, size_t& pos, int& hour)
{
    const std::string_view word = s.substr(pos, 2);
    const bool             pm   = same_word(word, "PM");
    if (!pm && !same_word(word, "AM"))
        return true;
    if (hour < 1 || hour > 12)
        return false;
    hour = hour % 12 + (pm ? 12 : 0);
    pos += 2;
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
    skip_utc(s, pos);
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

bool epoch_day(int year, int month, int day, double& out)
{
    using namespace std::chrono;
    const year_month_day ymd{std::chrono::year{year},
                             std::chrono::month{static_cast<unsigned>(month)},
                             std::chrono::day{static_cast<unsigned>(day)}};
    if (!ymd.ok())
        return false;
    out = duration<double>(sys_days{ymd}.time_since_epoch()).count();
    return true;
}

// An English month name or its short form, at `pos`, which moves past it.
bool parse_month_name(std::string_view s, size_t& pos, int& month)
{
    static constexpr std::string_view NAMES[] = {"January",
                                                 "February",
                                                 "March",
                                                 "April",
                                                 "May",
                                                 "June",
                                                 "July",
                                                 "August",
                                                 "September",
                                                 "October",
                                                 "November",
                                                 "December"};
    size_t                            end     = pos;
    while (end < s.size() && std::isalpha(static_cast<unsigned char>(s[end])))
        ++end;
    const std::string_view word = s.substr(pos, end - pos);
    for (size_t i = 0; i < std::size(NAMES); ++i)
    {
        if (!same_word(word, NAMES[i]) && !same_word(word, NAMES[i].substr(0, 3))
            && !(i == 8 && same_word(word, "Sept")))
            continue;
        month = static_cast<int>(i) + 1;
        pos   = end;
        return true;
    }
    return false;
}

// A date with the name of its month: "15 Jan 2024", "15-Jan-24", "Jan 15, 2024",
// "2024-Jan-15", also after the day of the week ("Mon, 15 Jan 2024").
bool parse_named_date(std::string_view s, size_t& pos, int& year, int& month, int& day)
{
    const auto skip_separator = [&]
    {
        const size_t before = pos;
        if (pos < s.size() && (is_date_separator(s[pos]) || s[pos] == ','))
            ++pos;
        skip_spaces(s, pos);
        return pos > before;
    };
    for (const char* weekday : {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"})
        if (same_word(s.substr(0, 3), weekday))
        {
            pos = 3;
            if (!skip_separator())
                return false;
            break;
        }
    const auto parse_year = [&](size_t at)
    {
        if (!parse_number(s, pos, 4, year) || (pos - at != 4 && pos - at != 2))
            return false;
        if (pos - at == 2)
            year += year < 69 ? 2000 : 1900;
        return true;
    };
    if (parse_month_name(s, pos, month))
        return skip_separator() && parse_number(s, pos, 2, day) && skip_separator()
               && parse_year(pos);
    const bool year_first = starts_with_four_digits(s.substr(pos));
    if (year_first ? !parse_year(pos) : !parse_number(s, pos, 2, day))
        return false;
    return skip_separator() && parse_month_name(s, pos, month) && skip_separator()
           && (year_first ? parse_number(s, pos, 2, day) : parse_year(pos));
}

bool try_parse_datetime(std::string_view view, double& out)
{
    view = trim_view(view);
    if (view.empty())
        return false;

    int        year_value  = 0;
    int        month_value = 0;
    int        day_value   = 0;
    size_t     pos         = 0;
    const bool in_digits   = parse_date_part(view, pos, year_value, month_value, day_value);
    if (!in_digits)
        pos = 0;
    if (!in_digits && !parse_named_date(view, pos, year_value, month_value, day_value))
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
        skip_spaces(view, pos);
        if (!parse_am_pm(view, pos, hour_value))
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

    // Second 60 is a leap second.
    if (hour_value > 23 || minute_value > 59 || second_value > 60 || timezone_hours > 23
        || timezone_minutes > 59)
    {
        return false;
    }

    double seconds = 0.0;
    if (!epoch_day(year_value, month_value, day_value, seconds))
        return false;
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

// The rest of `s` from `pos` as a clock time: "9:30", "09:30:15.250",
// "3:04 PM", "09:30Z".  Seconds since midnight.
bool parse_clock(std::string_view s, size_t pos, int max_hour, double& out)
{
    int    hour     = 0;
    int    minute   = 0;
    int    second   = 0;
    double fraction = 0.0;
    if (!parse_number(s, pos, 3, hour) || pos >= s.size() || s[pos] != ':')
        return false;
    ++pos;
    if (!parse_fixed_width_int(s, pos, 2, minute))
        return false;
    pos += 2;
    if (pos < s.size() && s[pos] == ':')
    {
        ++pos;
        if (!parse_fixed_width_int(s, pos, 2, second))
            return false;
        pos += 2;
        if (pos < s.size() && (s[pos] == '.' || s[pos] == ',')
            && !parse_fractional_part(s, pos, fraction))
            return false;
    }
    skip_spaces(s, pos);
    if (!parse_am_pm(s, pos, hour))
        return false;
    skip_spaces(s, pos);
    skip_utc(s, pos);
    if (pos + 1 == s.size() && (s[pos] == 'Z' || s[pos] == 'z'))
        ++pos;
    if (pos != s.size() || hour > max_hour || minute > 59 || second > 60)
        return false;
    out = static_cast<double>(hour * 3600 + minute * 60 + second) + fraction;
    return true;
}

// A date that ends with the year, alone or with a time.
struct ShortDate
{
    int    first     = 0;   // day or month: the column decides
    int    second    = 0;
    int    year      = 0;
    double time      = 0.0;   // seconds since midnight
    char   separator = '.';
};

bool try_parse_short_date(std::string_view s, ShortDate& out)
{
    size_t pos = 0;
    if (!parse_number(s, pos, 2, out.first) || pos >= s.size() || !is_date_separator(s[pos]))
        return false;
    out.separator = s[pos++];
    if (!parse_number(s, pos, 2, out.second) || pos >= s.size() || s[pos] != out.separator)
        return false;
    ++pos;
    if (!parse_fixed_width_int(s, pos, 4, out.year))
        return false;
    pos += 4;
    out.time = 0.0;
    if (pos == s.size())
        return true;
    if (s[pos] == 'T' || s[pos] == ',')
        ++pos;
    else if (!std::isspace(static_cast<unsigned char>(s[pos])))
        return false;
    skip_spaces(s, pos);
    return parse_clock(s, pos, 23, out.time);
}

bool short_date_value(const ShortDate& d, CsvDateOrder order, double& out)
{
    const bool day_first = order == CsvDateOrder::DayFirst;
    if (!epoch_day(d.year, day_first ? d.second : d.first, day_first ? d.first : d.second, out))
        return false;
    out += d.time;
    return true;
}

// Text that is one date, time or both in any of the forms a cell may have.
bool is_date_or_time(std::string_view s)
{
    s               = trim_view(s);
    double    value = 0.0;
    ShortDate date;
    return try_parse_datetime(s, value) || parse_clock(s, 0, 999, value)
           || (try_parse_short_date(s, date)
               && (short_date_value(date, CsvDateOrder::DayFirst, value)
                   || short_date_value(date, CsvDateOrder::MonthFirst, value)));
}

// A date whose day and month could be each other, with the two exchanged; any
// other date is returned as it is.
double exchange_day_and_month(double t)
{
    using namespace std::chrono;
    if (!(std::abs(t) < 1e12))   // also NaN: an empty cell
        return t;
    const double         day = std::floor(t / 86400.0);
    const year_month_day ymd{sys_days{days{static_cast<int>(day)}}};
    double               exchanged = 0.0;
    if (static_cast<unsigned>(ymd.day()) > 12
        || !epoch_day(static_cast<int>(ymd.year()),
                      static_cast<int>(static_cast<unsigned>(ymd.day())),
                      static_cast<int>(static_cast<unsigned>(ymd.month())),
                      exchanged))
        return t;
    return exchanged + (t - day * 86400.0);
}

bool in_order(const std::vector<double>& values)
{
    double prev = -std::numeric_limits<double>::infinity();
    for (double v : values)
    {
        if (!std::isfinite(v))
            continue;
        if (v < prev)
            return false;
        prev = v;
    }
    return true;
}

// The dates and times of one column, counted while its cells are read.
struct DateColumn
{
    enum class Form : uint8_t
    {
        None,
        YearFirst,
        Short,
        Clock,
    };
    // The first date of a column sets its form; one of another form is no
    // date of this column (its cell stays empty).
    bool accept(Form f)
    {
        if (form == Form::None)
            form = f;
        return form == f;
    }

    Form   form             = Form::None;
    char   separator        = '.';
    size_t day_first_only   = 0;   // dates that cannot start with the month
    size_t month_first_only = 0;
    // "20240310093015" is a date and a number.  It is read as a date until the
    // column shows a number that is none: then all of them are numbers.
    bool   has_numbers = false;
    size_t bare_dates  = 0;
    size_t bare_end    = 0;   // position in the text after the last of them
};

// 1900 to 2199: digits that make a date of another year are just a number.
bool in_plausible_year(double t)
{
    return t >= -2208988800.0 && t < 7258118400.0;
}

// The order of a column's short dates.  `values` were read day first, those
// that cannot be so month first, and are brought into the order found.
CsvDateOrder settle_date_order(const DateColumn&    dates,
                               std::vector<double>& values,
                               bool&                ambiguous)
{
    using enum CsvDateOrder;
    ambiguous = false;
    if (dates.day_first_only != dates.month_first_only)
    {
        // Both kinds in one column: no order fits, the more common one wins.
        ambiguous = dates.day_first_only > 0 && dates.month_first_only > 0;
        if (dates.day_first_only > dates.month_first_only)
            return DayFirst;
        for (double& v : values)
            v = exchange_day_and_month(v);
        return MonthFirst;
    }
    // Dots are used day first only.
    if (dates.separator == '.')
        return DayFirst;

    // Nothing in the dates decides.  Rows are mostly in order of time; else
    // slashes are read as in US files and dashes day first.
    ambiguous                       = true;
    std::vector<double> month_first = values;
    for (double& v : month_first)
        v = exchange_day_and_month(v);
    const bool d_ok = in_order(values);
    const bool m_ok = in_order(month_first);
    if (d_ok != m_ok ? d_ok : dates.separator != '/')
        return DayFirst;
    values = std::move(month_first);
    return MonthFirst;
}

// Times alone that pass midnight go on into the next day, when that puts the
// whole column in order.
void unroll_midnights(std::vector<double>& values)
{
    std::vector<double> unrolled = values;
    double              days     = 0.0;
    double              prev     = std::numeric_limits<double>::quiet_NaN();
    for (double& v : unrolled)
    {
        if (!std::isfinite(v))
            continue;
        if (v < prev - 43200.0)
            days += 86400.0;
        prev = v;
        v += days;
    }
    if (days > 0.0 && in_order(unrolled))
        values = std::move(unrolled);
}

// Blank lines and '#' / '//' comment lines carry no data.
bool is_skippable_line(std::string_view line)
{
    const std::string_view t = trim_view(line);
    return t.empty() || t.front() == '#' || (t.size() >= 2 && t[0] == '/' && t[1] == '/');
}

// Where the row that starts `text` ends: at the first line end outside a quoted
// field, so a field may span lines.  Only a quote where a field starts opens
// one, and only a quote where a field ends closes it.  Anything else (5" pipe,
// a quote that is never closed) is no such field: the row then ends with its
// first line, and no later row is lost.
size_t find_row_end(std::string_view text)
{
    static constexpr size_t           MAX_QUOTED_FIELD = 64 * 1024;
    static constexpr std::string_view AROUND_FIELDS    = ",;|\t \r\n";

    auto is_sep = [](char c) { return AROUND_FIELDS.find(c) != std::string_view::npos; };

    const size_t           first_nl = std::min(text.find('\n'), text.size());
    const std::string_view first    = text.substr(0, first_nl);
    if (first.find('"') == std::string_view::npos || is_skippable_line(first))
        return first_nl;

    size_t i = 0;
    while (i < text.size() && text[i] != '\n')
    {
        if (text[i] != '"' || (i > 0 && !is_sep(text[i - 1])))
        {
            ++i;
            continue;
        }
        const size_t limit = std::min(text.size(), i + MAX_QUOTED_FIELD);
        size_t       close = i + 1;
        while (close < limit)
        {
            if (text[close] != '"')
                ++close;
            else if (close + 1 < limit && text[close + 1] == '"')
                close += 2;   // "" is a quote inside the field
            else
                break;
        }
        if (close >= limit || (close + 1 < text.size() && !is_sep(text[close + 1])))
            return first_nl;
        i = close + 1;
    }
    return i;
}

// Next row of `text` from `pos` (which moves past it), without its line end.
std::string_view next_line(std::string_view text, size_t& pos)
{
    const size_t     end  = pos + find_row_end(text.substr(pos));
    std::string_view line = text.substr(pos, end - pos);
    pos                   = std::min(end + 1, text.size());
    if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
    return line;
}

// The text of a cell on one line, for names and the preview.
std::string single_line(std::string_view cell)
{
    std::string out(cell);
    std::erase(out, '\r');
    std::replace(out.begin(), out.end(), '\n', ' ');
    return out;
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
            if (!alike || count_whitespace_runs(line) != target || is_date_or_time(line))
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

constexpr std::pair<char, std::string_view> SEPARATOR_NAMES[] = {{',', "comma"},
                                                                 {';', "semicolon"},
                                                                 {'\t', "tab"},
                                                                 {'|', "pipe"},
                                                                 {' ', "space"}};

// Words that mean "no value here".
bool says_no_value(std::string_view field)
{
    std::string word(field);
    std::transform(word.begin(),
                   word.end(),
                   word.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* none : {"na", "n/a", "nan", "null", "none", "nil", "-", "--", "?"})
        if (word == none)
            return true;
    return false;
}

// A number with the decimal sign `point`.  The other sign may stand between
// groups of three digits: "1.234,5".
bool try_parse_grouped(std::string_view s, char point, double& out)
{
    const char  group = point == ',' ? '.' : ',';
    std::string text;
    size_t      digits  = 0;   // since the start or the last group sign
    bool        grouped = false;
    bool        whole   = true;   // before the decimal sign
    for (const char c : s)
    {
        const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0;
        if (whole && !digit && grouped && digits != 3)
            return false;
        if (c == group)
        {
            if (!whole || digits < 1 || digits > 3)
                return false;
            grouped = true;
            digits  = 0;
            continue;
        }
        if (digit)
            ++digits;
        else if (c != '-' && c != '+')
            whole = false;
        text += c == point ? '.' : c;
    }
    return (!whole || !grouped || digits == 3) && try_parse_double(text, out);
}

// What separates the cells of a file and the digits of its numbers.
struct Format
{
    char delim   = ',';
    char decimal = 0;   // CsvOptions::decimal
};

bool parse_number_cell(std::string_view field, const Format& format, double& value)
{
    if (format.decimal != 0)
        return try_parse_grouped(field, format.decimal, value);
    return try_parse_double(field, value)
           || (format.delim != ',' && try_parse_decimal_comma(field, value));
}

bool is_value(std::string_view field, const Format& format)
{
    double value = 0.0;
    return parse_number_cell(field, format, value) || is_date_or_time(field);
}

// One of the first rows of a file.
struct SampleRow
{
    std::string_view text;
    size_t           pos         = 0;   // in the file
    size_t           line        = 1;   // its number, from 1
    bool             after_blank = false;
    // By split_sample():
    std::vector<std::string> cells;
    size_t                   values = 0;   // numbers, dates and times
    size_t                   words  = 0;   // other text; "NA" is neither
};

void split_sample(std::vector<SampleRow>& rows, const Format& format)
{
    std::vector<std::string_view> fields;
    std::string                   scratch;
    for (SampleRow& row : rows)
    {
        split_line(row.text, format.delim, fields, scratch);
        row.cells.assign(fields.begin(), fields.end());
        row.values = row.words = 0;
        for (const std::string_view f : fields)
        {
            if (f.empty() || says_no_value(f))
                continue;
            ++(is_value(f, format) ? row.values : row.words);
        }
    }
}

// True when row `at` holds the names of the columns: it has a word.  Not so for
// a first sample such as "0,FAIL,0.0", which starts with a number and has its
// words above words.
bool holds_names(const std::vector<SampleRow>& rows, size_t at, const Format& format)
{
    const SampleRow& row = rows[at];
    if (row.words == 0)
        return false;
    if (row.cells.empty() || !is_value(row.cells[0], format))
        return true;
    static constexpr size_t LOOK_AT = 10;
    const size_t            end     = std::min(rows.size(), at + 1 + LOOK_AT);
    for (size_t c = 0; c < row.cells.size(); ++c)
    {
        const std::string& cell = row.cells[c];
        if (cell.empty() || says_no_value(cell) || is_value(cell, format))
            continue;
        bool above_words = false;
        for (size_t r = at + 1; r < end; ++r)
        {
            if (c >= rows[r].cells.size() || rows[r].cells[c].empty()
                || says_no_value(rows[r].cells[c]))
                continue;
            if (is_value(rows[r].cells[c], format))
                return true;
            above_words = true;
        }
        if (!above_words)
            return true;
    }
    return false;
}

// Where the table of a file begins.  Rows count from the first one that is
// neither empty nor a comment.
struct TableStart
{
    bool   found      = false;   // rows of numbers
    bool   has_header = false;
    size_t row        = 0;   // the names, or the first data without them
};

TableStart find_table(const std::vector<SampleRow>& rows, bool complete, const Format& format)
{
    // Three rows that have the same number of cells and are mostly numbers (or
    // as many as the file has).
    static constexpr size_t RUN     = 3;
    const auto              numbers = [&](size_t r)
    { return rows[r].cells.size() >= 2 && rows[r].values > rows[r].words; };
    TableStart table;
    size_t     start = 0;
    for (size_t run = 0; start < rows.size(); start += std::max<size_t>(run, 1))
    {
        run = 0;
        while (start + run < rows.size() && numbers(start + run)
               && rows[start + run].cells.size() == rows[start].cells.size())
            ++run;
        table.found = run >= RUN || (complete && run > 0 && start + run == rows.size());
        if (table.found)
            break;
    }
    const auto first_row = [&](size_t row)
    {
        table.row        = row;
        table.has_header = holds_names(rows, row, format);
        return table;
    };
    // One title above the table is no header, whatever else stands there.
    if (!table.found || start == 0 || (start == 1 && rows[0].cells.size() > 1))
        return first_row(0);

    // The names stand above the numbers, and units may be below them.  A line
    // of this many words higher up belongs to something else.
    const size_t cells = rows[start].cells.size();
    const auto   names = [&](size_t r)
    {
        const size_t n = rows[r].cells.size();
        // A separator at the end of the line makes an empty cell more.
        return rows[r].values == 0 && rows[r].words >= 2 && rows[r].words + 1 >= n
               && (n == cells || (n + 1 == cells && rows[start].cells.back().empty())
                   || (n == cells + 1 && rows[r].cells.back().empty()));
    };
    size_t header = start;
    while (header > 0 && names(header - 1) && (header == start || !rows[header].after_blank))
        --header;
    // Rows of mostly words can also be the start of the table.
    size_t top = start;
    while (top > 0 && rows[top - 1].cells.size() == cells && !rows[top].after_blank)
        --top;
    if (top == 0 && (header == start || cells > 2))
        return first_row(0);
    if (header == start)
        return first_row(top);
    table.row        = header;
    table.has_header = true;
    return table;
}

}   // namespace

std::string csv_options_text(const CsvOptions& options)
{
    std::string out;
    const auto  add = [&](std::string_view key, std::string_view value)
    {
        out += out.empty() ? "" : ";";
        out.append(key).append(":").append(value);
    };
    if (options.header_line != CsvOptions::AUTO_HEADER)
        add("header", std::to_string(options.header_line));
    for (const auto& [sign, name] : SEPARATOR_NAMES)
        if (options.separator == sign)
            add("separator", name);
    if (options.decimal != 0)
        add("decimal", options.decimal == ',' ? "comma" : "point");
    return out;
}

CsvOptions csv_options_from_text(std::string_view text)
{
    CsvOptions options;
    while (!text.empty())
    {
        const size_t           end   = std::min(text.find(';'), text.size());
        const std::string_view item  = text.substr(0, end);
        const size_t           colon = std::min(item.find(':'), item.size());
        const std::string_view key   = item.substr(0, colon);
        const std::string_view value = item.substr(std::min(colon + 1, item.size()));
        text.remove_prefix(std::min(end + 1, text.size()));
        size_t digits = 0;
        int    line   = 0;
        if (key == "header" && parse_number(value, digits, 9, line) && digits == value.size())
            options.header_line = line;
        if (key == "decimal" && (value == "comma" || value == "point"))
            options.decimal = value == "comma" ? ',' : '.';
        for (const auto& [sign, name] : SEPARATOR_NAMES)
            if (key == "separator" && value == name)
                options.separator = sign;
    }
    return options;
}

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

static bool is_set(const std::atomic<bool>* flag)
{
    return flag && flag->load(std::memory_order_relaxed);
}

static CsvData cancelled_csv()
{
    CsvData result;
    result.error = "Cancelled";
    return result;
}

CsvData parse_csv(const std::string&       path,
                  std::atomic<float>*      progress,
                  const std::atomic<bool>* cancel,
                  const CsvOptions&        options)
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
        // In pieces, so that a cancel does not wait for a slow disk.
        static constexpr std::streamoff PIECE = 16 * 1024 * 1024;
        text.resize(static_cast<size_t>(size));
        std::streamoff read = 0;
        while (read < size && file.read(text.data() + read, std::min(PIECE, size - read)))
        {
            read += file.gcount();
            if (is_set(cancel))
                return cancelled_csv();
        }
        if (!file)
            read += file.gcount();
        text.resize(static_cast<size_t>(read));
    }
    else
    {
        // Pipes and special files report no size: read to the end.
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    return parse_csv_text(text, progress, cancel, options);
}

CsvData parse_csv_text(std::string_view         text,
                       std::atomic<float>*      progress,
                       const std::atomic<bool>* cancel,
                       const CsvOptions&        options)
{
    CsvData result;
    result.options = options;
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

    // The first rows show the separator and where the table begins.  Comments and
    // blank lines are skipped.  An Excel "sep=;" line names the separator.
    static constexpr size_t SAMPLE_ROWS   = 200;
    static constexpr size_t LISTED_LINES  = 40;
    static constexpr size_t LISTED_LENGTH = 100;
    std::vector<SampleRow>  sample;
    char                    forced_delim = options.separator;
    size_t                  pos          = 0;
    size_t                  next_number  = 1;
    bool                    after_blank  = false;
    while (pos < text.size() && sample.size() < SAMPLE_ROWS)
    {
        SampleRow row;
        row.pos         = pos;
        row.line        = next_number;
        row.after_blank = after_blank;
        row.text        = next_line(text, pos);
        next_number +=
            static_cast<size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(row.pos),
                                           text.begin() + static_cast<std::ptrdiff_t>(pos),
                                           '\n'));
        const std::string_view t = trim_view(row.text);
        after_blank              = t.empty();
        if (!after_blank && result.first_lines.size() < LISTED_LINES)
        {
            std::string shown = single_line(t.substr(0, LISTED_LENGTH));
            while (!utf8_valid(shown))
                shown.pop_back();
            result.first_lines.emplace_back(row.line, std::move(shown));
        }
        if (is_skippable_line(row.text))
            continue;
        if (sample.empty() && t.size() == 5 && t.starts_with("sep="))
        {
            if (forced_delim == 0)
                forced_delim = t[4];
            continue;
        }
        sample.push_back(std::move(row));
    }
    if (sample.empty())
    {
        result.error = "File is empty";
        return result;
    }

    static constexpr size_t VOTERS    = 20;
    const bool              complete  = pos >= text.size();
    const auto              find_with = [&](std::span<const SampleRow> voters)
    {
        std::vector<std::string_view> lines;
        for (const SampleRow& row : voters)
            lines.push_back(row.text);
        const Format format{forced_delim != 0 ? forced_delim : detect_delimiter(lines),
                            options.decimal};
        split_sample(sample, format);
        return std::pair(format, find_table(sample, complete, format));
    };
    auto [format, table] = find_with(std::span(sample).first(std::min(sample.size(), VOTERS)));
    if (!table.found)
    {
        // Below a long text the first lines say nothing about the separator.
        const auto later =
            find_with(std::span(sample).last(std::min((sample.size() + 1) / 2, VOTERS)));
        if (later.second.found)
            std::tie(format, table) = later;
        else
            split_sample(sample, format);
    }

    // The names of the columns, then the rows.
    std::string_view header_text;
    size_t           data_start = sample[table.row].pos;
    if (options.header_line > 0)
    {
        size_t number = 1;
        for (pos = 0; pos < text.size() && header_text.empty();)
        {
            const size_t start = pos;
            header_text        = next_line(text, pos);
            result.header_line = number;
            number +=
                static_cast<size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(start),
                                               text.begin() + static_cast<std::ptrdiff_t>(pos),
                                               '\n'));
            if (number <= static_cast<size_t>(options.header_line))
                header_text = {};
        }
        // "# time,value"
        header_text = trim_view(header_text);
        header_text.remove_prefix(
            std::min(header_text.find_first_not_of("#/ \t"), header_text.size()));
        if (header_text.empty())
        {
            result.error = "Line " + std::to_string(options.header_line) + " has no column names";
            return result;
        }
        data_start = pos;
    }
    else if (options.header_line == CsvOptions::AUTO_HEADER && table.has_header)
    {
        header_text        = sample[table.row].text;
        result.header_line = sample[table.row].line;
        pos                = data_start;
        next_line(text, pos);
        data_start = pos;
    }

    result.delimiter      = format.delim;
    const char delim      = format.delim;
    const bool has_header = result.header_line > 0;

    std::vector<std::string_view> fields;
    std::string                   scratch;
    if (has_header)
    {
        split_line(header_text, delim, fields, scratch);
        result.num_cols = fields.size();
        for (std::string_view f : fields)
            result.headers.push_back(single_line(f));
        disambiguate_headers(result.headers);
    }
    else
    {
        // Without a header a short first row must not hide later columns.
        for (size_t r = table.row; r < sample.size(); ++r)
            result.num_cols = std::max(result.num_cols, sample[r].cells.size());
        for (size_t i = 0; i < result.num_cols; ++i)
            result.headers.push_back("Column " + std::to_string(i + 1));
    }
    if (result.num_cols == 0)
    {
        result.error = "No columns detected";
        return result;
    }
    const size_t ncols = result.num_cols;

    // Rows are parsed straight from the buffer into the columns.
    pos = data_start;
    const size_t row_estimate =
        static_cast<size_t>(
            std::count(text.begin() + static_cast<std::ptrdiff_t>(pos), text.end(), '\n'))
        + 1;
    result.columns.resize(ncols);
    for (auto& col : result.columns)
        col.reserve(row_estimate);

    std::vector<DateColumn> dates(ncols);
    std::vector<size_t>     numeric_cells(ncols, 0);
    std::vector<size_t>     datetime_cells(ncols, 0);
    std::vector<size_t>     text_cells(ncols, 0);
    std::vector<size_t>     unreadable_cells(ncols, 0);
    std::vector<size_t>     first_unreadable(ncols, 0);   // position in the text
    size_t                  first_long_row = 0;
    const double            nan            = std::numeric_limits<double>::quiet_NaN();

    // A date that starts with the year.  Bare digits only come here while the
    // column may still be one of dates.
    auto parse_year_first = [&](DateColumn& col, std::string_view field, double& value)
    {
        if (!looks_like_datetime_candidate(field) || !try_parse_datetime(field, value))
            return false;
        const bool bare = std::isdigit(static_cast<unsigned char>(field[4])) != 0
                          && std::all_of(field.begin() + 5,
                                         field.end(),
                                         [delim](char ch) {
                                             return (ch >= '0' && ch <= '9') || ch == '.'
                                                    || (ch == ',' && delim != ',');
                                         });
        if ((bare && !in_plausible_year(value)) || !col.accept(DateColumn::Form::YearFirst))
            return false;
        if (bare)
        {
            ++col.bare_dates;
            col.bare_end = pos;
        }
        return true;
    };

    // A date that ends with the year, or a time alone.
    auto parse_other_date = [&](DateColumn& col, std::string_view field, double& value)
    {
        using enum CsvDateOrder;
        ShortDate date;
        if (parse_clock(field, 0, 999, value))
            return col.accept(DateColumn::Form::Clock);
        if (!try_parse_short_date(field, date))
            return false;
        const bool day_first = short_date_value(date, DayFirst, value);
        if ((!day_first && !short_date_value(date, MonthFirst, value))
            || !col.accept(DateColumn::Form::Short))
            return false;
        col.separator = date.separator;
        if (!day_first)
            ++col.month_first_only;
        else if (date.first > 12)
            ++col.day_first_only;
        return true;
    };

    static constexpr size_t PREVIEW_ROWS = 8;
    size_t                  rows         = 0;
    while (pos < text.size())
    {
        const size_t           line_start = pos;
        const std::string_view line       = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        split_line(line, delim, fields, scratch);
        // A delimiter at the end of a row makes one empty cell more.
        if (fields.size() > ncols
            && std::any_of(fields.begin() + static_cast<std::ptrdiff_t>(ncols),
                           fields.end(),
                           [](const auto& f) { return !f.empty(); })
            && result.long_rows++ == 0)
            first_long_row = line_start;
        if (rows < PREVIEW_ROWS)
        {
            auto& row = result.preview.emplace_back(ncols);
            for (size_t c = 0; c < ncols && c < fields.size(); ++c)
                row[c] = single_line(fields[c]);
        }
        for (size_t c = 0; c < ncols; ++c)
        {
            const std::string_view field = c < fields.size() ? fields[c] : std::string_view{};
            double                 value = 0.0;
            // In a column of numbers digits are no date.
            const bool is_number = dates[c].has_numbers && parse_number_cell(field, format, value);
            if (field.empty())
            {
                // Missing cell: a gap in the line, never a zero.
                result.columns[c].push_back(nan);
            }
            else if (!is_number && parse_year_first(dates[c], field, value))
            {
                ++numeric_cells[c];
                ++datetime_cells[c];
                result.columns[c].push_back(value);
            }
            else if (is_number || parse_number_cell(field, format, value))
            {
                ++numeric_cells[c];
                if (!std::isnan(value))
                    dates[c].has_numbers = true;
                result.columns[c].push_back(value);
            }
            else if (parse_other_date(dates[c], field, value))
            {
                ++numeric_cells[c];
                ++datetime_cells[c];
                result.columns[c].push_back(value);
            }
            else
            {
                ++text_cells[c];
                if (!says_no_value(field) && unreadable_cells[c]++ == 0)
                    first_unreadable[c] = line_start;
                result.columns[c].push_back(nan);
            }
        }
        ++rows;
        if ((rows & 0xFFF) != 0)
            continue;
        if (is_set(cancel))
            return cancelled_csv();
        if (progress)
            progress->store(static_cast<float>(pos) / static_cast<float>(text.size()),
                            std::memory_order_relaxed);
    }

    // Digits read as dates before their column turned out to hold numbers.
    auto   read_too_soon = [](const DateColumn& d) { return d.has_numbers && d.bare_dates > 0; };
    size_t reread_end    = 0;
    for (size_t c = 0; c < ncols; ++c)
    {
        if (!read_too_soon(dates[c]))
            continue;
        datetime_cells[c] -= dates[c].bare_dates;
        reread_end = std::max(reread_end, dates[c].bare_end);
    }
    pos = data_start;
    for (size_t row = 0; pos < reread_end;)
    {
        const std::string_view line = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        split_line(line, delim, fields, scratch);
        for (size_t c = 0; c < ncols && c < fields.size(); ++c)
            if (read_too_soon(dates[c]))
                parse_number_cell(fields[c], format, result.columns[c][row]);
        if ((++row & 0xFFF) == 0 && is_set(cancel))
            return cancelled_csv();
    }

    result.num_rows = rows;
    result.column_date_order.resize(ncols, CsvDateOrder::None);
    result.column_date_ambiguous.resize(ncols, 0);
    result.column_is_text.resize(ncols, 0);
    result.column_is_datetime.resize(ncols, 0);
    size_t total_numeric       = 0;
    size_t first_unreadable_at = 0;
    for (size_t c = 0; c < ncols; ++c)
    {
        total_numeric += numeric_cells[c];
        // Mostly words (or nothing at all): a text column, not plottable.
        result.column_is_text[c]     = (numeric_cells[c] == 0 || text_cells[c] > numeric_cells[c]);
        result.column_is_datetime[c] = (datetime_cells[c] * 2 > numeric_cells[c]);
        if (result.column_is_text[c] == 0 && unreadable_cells[c] > 0)
        {
            if (result.unreadable_cells == 0 || first_unreadable[c] < first_unreadable_at)
                first_unreadable_at = first_unreadable[c];
            result.unreadable_cells += unreadable_cells[c];
        }
        if (result.column_is_datetime[c] == 0)
            continue;
        if (dates[c].form == DateColumn::Form::Short)
        {
            bool ambiguous              = false;
            result.column_date_order[c] = settle_date_order(dates[c], result.columns[c], ambiguous);
            result.column_date_ambiguous[c] = ambiguous ? 1 : 0;
        }
        else if (dates[c].form == DateColumn::Form::Clock)
        {
            unroll_midnights(result.columns[c]);
        }
    }
    if (progress)
        progress->store(1.0f, std::memory_order_relaxed);

    const auto line_number = [text](size_t at)
    {
        return static_cast<size_t>(
                   std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n'))
               + 1;
    };
    if (result.unreadable_cells > 0)
        result.first_unreadable_line = line_number(first_unreadable_at);
    if (result.long_rows > 0)
        result.first_long_line = line_number(first_long_row);

    if (rows == 0)
        result.error = has_header ? "No data rows below the header" : "File is empty";
    else if (total_numeric == 0 && ncols == 1)
        result.error = "No numeric values found in its one column. Separate the columns with "
                       "commas, semicolons, tabs, pipes or spaces";
    else if (total_numeric == 0)
        result.error = "No numeric values found";
    return result;
}

std::string csv_problems(const CsvData& data)
{
    std::string out;
    if (const size_t n = data.unreadable_cells; n > 0)
        out = std::to_string(n) + (n == 1 ? " cell is" : " cells are")
              + " not a number and left as " + (n == 1 ? "a gap (line " : "gaps (first in line ")
              + std::to_string(data.first_unreadable_line) + ").";
    if (const size_t n = data.long_rows; n > 0)
        out += (out.empty() ? "" : " ") + std::to_string(n) + (n == 1 ? " row has" : " rows have")
               + " more cells than there are columns (" + (n == 1 ? "line " : "first in line ")
               + std::to_string(data.first_long_line) + "): the rest is ignored.";
    return out;
}

CsvData csv_with_date_order(CsvData data, size_t column, CsvDateOrder order)
{
    if (!data.ambiguous_date(column) || order == CsvDateOrder::None
        || order == data.date_order(column))
        return data;
    for (double& v : data.columns[column])
        v = exchange_day_and_month(v);
    data.column_date_order[column] = order;
    return data;
}

}   // namespace spectra
