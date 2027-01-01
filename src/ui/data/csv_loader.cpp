#include "csv_loader.hpp"

#include "core/utf8.hpp"
#include "ui/data/table_file.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <charconv>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <spectra/series_states.hpp>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_set>

namespace spectra
{

namespace
{

bool is_set(const std::atomic<bool>* flag)
{
    return flag && flag->load(std::memory_order_relaxed);
}

std::string_view trim_view(std::string_view s)
{
    // Not std::isspace(): this runs for every cell.
    const auto is_space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    size_t     begin    = 0;
    while (begin < s.size() && is_space(s[begin]))
        ++begin;
    size_t end = s.size();
    while (end > begin && is_space(s[end - 1]))
        --end;
    return s.substr(begin, end - begin);
}

// strtod over a view (the buffer is not NUL-terminated per field).  The whole
// field must be consumed.
bool try_parse_double(std::string_view s, double& out)
{
    if (s.empty())
        return false;
#ifdef __cpp_lib_to_chars
    // Several times faster than strtod, with the same result.  What it does not
    // take ("+5", "0x1F", "1e999") goes on below.  Apple's libc++ has none.
    if (const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
        error == std::errc{} && end == s.data() + s.size())
        return true;
#endif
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

bool try_parse_datetime(std::string_view view, double& out, bool* zoned = nullptr)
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

    if (zoned)
        *zoned = has_timezone;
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
    size_t zoned       = 0;   // dates that say their zone

    bool read_too_soon() const { return has_numbers && bare_dates > 0; }
    bool agrees_with(const DateColumn& other) const
    {
        return form == Form::None || other.form == Form::None || form == other.form;
    }
    // `later`: of the rows below.
    void add(const DateColumn& later)
    {
        if (later.form == Form::Short)
            separator = later.separator;
        if (form == Form::None)
            form = later.form;
        day_first_only += later.day_first_only;
        month_first_only += later.month_first_only;
        has_numbers = has_numbers || later.has_numbers;
        bare_dates += later.bare_dates;
        zoned += later.zoned;
    }
};

// 1900 to 2199: digits that make a date of another year are just a number.
bool in_plausible_year(double t)
{
    return t >= -2208988800.0 && t < 7258118400.0;
}

// The order of a column's short dates.  `rows_in_order(order)`: the rows are in
// order of time when the dates are read so.
template <typename InOrder>
CsvDateOrder find_date_order(const DateColumn& dates, const InOrder& rows_in_order, bool& ambiguous)
{
    using enum CsvDateOrder;
    ambiguous = false;
    if (dates.day_first_only != dates.month_first_only)
    {
        // Both kinds in one column: no order fits, the more common one wins.
        ambiguous = dates.day_first_only > 0 && dates.month_first_only > 0;
        return dates.day_first_only > dates.month_first_only ? DayFirst : MonthFirst;
    }
    // Dots are used day first only.
    if (dates.separator == '.')
        return DayFirst;

    // Nothing in the dates decides.  Rows are mostly in order of time; else
    // slashes are read as in US files and dashes day first.
    ambiguous       = true;
    const bool d_ok = rows_in_order(DayFirst);
    const bool m_ok = rows_in_order(MonthFirst);
    return (d_ok != m_ok ? d_ok : dates.separator != '/') ? DayFirst : MonthFirst;
}

// `values` were read day first, those that cannot be so month first, and are
// brought into the order found.
CsvDateOrder settle_date_order(const DateColumn&    dates,
                               std::vector<double>& values,
                               bool&                ambiguous)
{
    std::vector<double> month_first;
    const auto          exchange = [&]
    {
        month_first = values;
        for (double& v : month_first)
            v = exchange_day_and_month(v);
    };
    const auto rows_in_order = [&](CsvDateOrder order)
    {
        if (order == CsvDateOrder::DayFirst)
            return in_order(values);
        exchange();
        return in_order(month_first);
    };
    const CsvDateOrder order = find_date_order(dates, rows_in_order, ambiguous);
    if (order == CsvDateOrder::DayFirst)
        return order;
    if (month_first.empty())
        exchange();
    values = std::move(month_first);
    return order;
}

// Values that come one after the other: in_order() of those so far.
struct Ascending
{
    double last = -std::numeric_limits<double>::infinity();
    bool   ok   = true;

    void add(double v)
    {
        if (!std::isfinite(v))
            return;
        ok   = ok && v >= last;
        last = v;
    }
};

// Times alone that pass midnight go on into the next day, when that puts the
// whole column in order.
struct Midnights
{
    double    days = 0.0;   // passed so far, in seconds
    double    prev = std::numeric_limits<double>::quiet_NaN();
    Ascending unrolled{};

    bool apply() const { return days > 0.0 && unrolled.ok; }

    // Goes on with the rows below.
    void unroll(std::vector<double>& values)
    {
        std::vector<double> out = values;
        for (double& v : out)
        {
            if (!std::isfinite(v))
                continue;
            if (v < prev - 43200.0)
                days += 86400.0;
            prev = v;
            v += days;
            unrolled.add(v);
        }
        if (apply())
            values = std::move(out);
    }
};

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
// first line, and no later row is lost.  `open`: the text ends inside a quoted field.
size_t find_row_end(std::string_view text, bool* open = nullptr)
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
        {
            if (open)
                *open = close >= limit && limit == text.size();
            return first_nl;
        }
        i = close + 1;
    }
    return i;
}

// Next row of `text` from `pos` (which moves past it), without its line end.
std::string_view next_line(std::string_view text, size_t& pos, bool* open = nullptr)
{
    const size_t     end  = pos + find_row_end(text.substr(pos), open);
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
    size_t           comments    = 0;   // how many comment lines are above it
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

// "(s)" and "[s]" are "s".
std::string_view without_brackets(std::string_view unit)
{
    if (unit.size() < 2
        || !((unit.front() == '(' && unit.back() == ')')
             || (unit.front() == '[' && unit.back() == ']')))
        return unit;
    const std::string_view inner = trim_view(unit.substr(1, unit.size() - 2));
    return inner.find_first_of("()[]") == std::string_view::npos ? inner : unit;   // "(m)/(s)"
}

struct UnitsRow
{
    size_t                   end = 0;   // position below it, 0 when there is none
    std::vector<std::string> units{};
    bool                     sure = false;   // rows that come later change nothing
};

// The units in the first row at `begin`, where the rows under the names start.
// Only words that stand above numbers are units.  A mixed row is one too when it has
// nothing ("s;V;", "s;V;-") above a column of words: a word there ("s;V;OK") makes all of
// it data, as the first state must not get lost.
UnitsRow find_units(std::string_view text, size_t begin, const Format& format, size_t columns)
{
    static constexpr size_t LOOK_AT = 50;
    static constexpr size_t LONGEST = 24;   // more is a remark
    std::vector<SampleRow>  rows;
    size_t                  end = 0;
    for (size_t pos = begin; pos < text.size() && rows.size() <= LOOK_AT;)
    {
        bool                   open = false;
        const std::string_view line = next_line(text, pos, &open);
        if (open)
            break;
        if (is_skippable_line(line))
            continue;
        if (rows.empty())
            end = pos;
        rows.emplace_back().text = line;
    }
    split_sample(rows, format);
    UnitsRow found{.sure = rows.size() > LOOK_AT};
    if (rows.size() < 2 || rows[0].values > 0 || rows[0].words == 0 || rows[1].values == 0)
        return found;

    std::vector<std::string> units(columns);
    bool                     above_numbers = false;
    for (size_t c = 0; c < rows[0].cells.size(); ++c)
    {
        const std::string& unit = rows[0].cells[c];
        if (unit.empty() || says_no_value(unit))
            continue;
        if (c >= columns || unit.size() > LONGEST)
            return found;
        size_t values = 0;
        size_t words  = 0;
        for (size_t r = 1; r < rows.size(); ++r)
        {
            if (c >= rows[r].cells.size())
                continue;
            const std::string& cell = rows[r].cells[c];
            if (cell == unit)
                return found;   // a state that comes again
            if (!cell.empty() && !says_no_value(cell))
                ++(is_value(cell, format) ? values : words);
        }
        if (words > values)
            return found;
        above_numbers               = above_numbers || values > 0;
        const std::string_view bare = without_brackets(unit);
        if (!says_no_value(bare))
            units[c] = single_line(bare);
    }
    if (above_numbers)
    {
        found.end   = end;
        found.units = std::move(units);
    }
    return found;
}

// "# time,a,b" above rows of three cells: the names in it, none when it holds
// something else.
std::vector<std::string> names_in_comment(std::string_view line,
                                          size_t           columns,
                                          const Format&    format)
{
    line.remove_prefix(std::min(line.find_first_not_of("#/ \t"), line.size()));
    std::vector<std::string_view> fields;
    std::string                   scratch;
    // numpy.savetxt(header="time,a,b") writes commas above rows with spaces.
    for (const char delim : {format.delim, ',', '\t', ';', '|', ' '})
    {
        // "made on Monday" above rows with commas.
        if (delim == ' ' && format.delim != ' ' && format.delim != '\t')
            continue;
        split_line(line, delim, fields, scratch);
        const auto is_name = [](std::string_view f)
        { return !f.empty() && std::string_view(",;|").find(f.back()) == std::string_view::npos; };
        // One word names one column, a sentence does not.
        if (fields.size() == columns && std::ranges::all_of(fields, is_name)
            && !is_value(fields[0], format)
            && (columns > 1 || line.find_first_of(" \t") == std::string_view::npos))
            return {fields.begin(), fields.end()};
    }
    return {};
}

using CommentLine = std::pair<size_t, std::string_view>;   // its number and text

// The names in the last of `comments`, and its index.  Units may stand below
// the names: "# time,a,b" and "# [s],[m],[m]", or "# s,m,m".
std::vector<std::string> names_above(std::span<const CommentLine> comments,
                                     size_t                       columns,
                                     const Format&                format,
                                     size_t&                      at)
{
    if (comments.empty())
        return {};
    at                                   = comments.size() - 1;
    std::vector<std::string> names       = names_in_comment(comments[at].second, columns, format);
    const auto               in_brackets = [](const std::string& name)
    {
        return (name.front() == '[' && name.back() == ']')
               || (name.front() == '(' && name.back() == ')');
    };
    const std::unordered_set<std::string> different(names.begin(), names.end());
    if (names.empty() || at == 0
        || (different.size() == names.size() && !std::ranges::all_of(names, in_brackets)))
        return names;
    std::vector<std::string> above = names_in_comment(comments[at - 1].second, columns, format);
    if (above.empty())
        return names;
    --at;
    return above;
}

// UTF-16 text, which starts with a byte order mark, as UTF-8.  Others are left as
// they are, and false is returned.
bool decode_utf16(std::string_view text, std::string& out)
{
    const bool little = text.starts_with("\xFF\xFE");
    if (!little && !text.starts_with("\xFE\xFF"))
        return false;
    out = utf16_to_utf8(text.substr(2), !little);
    return true;
}

// What was counted while the cells of one column were read.
struct ColumnCounts
{
    DateColumn dates;
    size_t     numeric          = 0;   // dates and times too
    size_t     datetime         = 0;
    size_t     text             = 0;
    size_t     unreadable       = 0;   // text that is not "NA"
    size_t     first_unreadable = 0;   // position in the text

    // `later`: of the rows below.
    void add(const ColumnCounts& later)
    {
        dates.add(later.dates);
        if (unreadable == 0)
            first_unreadable = later.first_unreadable;
        numeric += later.numeric;
        datetime += later.datetime;
        text += later.text;
        unreadable += later.unreadable;
    }
};

constexpr size_t PREVIEW_ROWS = 8;

// Some of the rows of a file, and what was read there.
struct Piece
{
    size_t begin     = 0;   // positions in the text
    size_t end       = 0;
    size_t max_rows  = 0;   // lines
    size_t first_row = 0;   // where its rows go in the columns

    size_t                                rows           = 0;
    size_t                                long_rows      = 0;
    size_t                                first_long_row = 0;   // position in the text
    bool                                  crosses_end    = false;
    std::optional<size_t>                 open_row{};   // where a row starts that is not complete
    std::vector<ColumnCounts>             columns{};
    std::vector<std::vector<std::string>> preview{};
    std::vector<std::vector<std::string>> words{};   // of the text columns (read_words())
};

// Calls fn(item) for every item, on up to `threads` threads.
template <typename Items, typename Fn>
void for_each_at_once(Items& items, size_t threads, const Fn& fn)
{
    const size_t n     = std::clamp<size_t>(threads, 1, std::max<size_t>(items.size(), 1));
    const auto   share = [&](size_t first)
    {
        for (size_t i = first; i < items.size(); i += n)
            fn(items[i]);
    };
    std::vector<std::future<void>> others;
    for (size_t t = 1; t < n; ++t)
    {
        try
        {
            others.push_back(std::async(std::launch::async, share, t));
        }
        catch (const std::system_error&)   // no more threads
        {
            share(t);
        }
    }
    share(0);
    for (auto& other : others)
        other.get();
}

// The rows of `text` from `begin` on, cut at line ends.
std::vector<Piece> cut_into_pieces(std::string_view text, size_t begin)
{
    static constexpr size_t MIN_PIECE  = 1024 * 1024;
    static constexpr size_t MAX_PIECES = 8;
    const size_t            cores      = std::max(1u, std::thread::hardware_concurrency());
    const size_t            n =
        std::clamp<size_t>((text.size() - begin) / MIN_PIECE, 1, std::min(cores, MAX_PIECES));
    const size_t       step = (text.size() - begin) / n;
    std::vector<Piece> pieces;
    for (size_t i = 0; i < n && begin < text.size(); ++i)
    {
        Piece& piece = pieces.emplace_back();
        piece.begin  = begin;
        piece.end    = text.size();
        if (i + 1 < n)
            piece.end = std::min(text.find('\n', begin + step), text.size() - 1) + 1;
        begin = piece.end;
    }
    if (pieces.empty())
        pieces.push_back({.begin = begin, .end = begin});
    for_each_at_once(pieces,
                     pieces.size(),
                     [text](Piece& piece)
                     {
                         const auto rows = text.substr(piece.begin, piece.end - piece.begin);
                         piece.max_rows =
                             static_cast<size_t>(std::count(rows.begin(), rows.end(), '\n')) + 1;
                     });
    return pieces;
}

// Reads the rows of a piece into the columns.
struct RowReader
{
    std::string_view                  text;
    Format                            format;
    size_t                            ncols;
    std::vector<std::vector<double>>& columns;
    const std::atomic<bool>*          cancel;
    std::atomic<float>*               progress;
    std::atomic<size_t>&              bytes_read;           // by all pieces
    bool                              whole_rows = false;   // the text may end inside a row

    void read(Piece& piece) const;
    void read_digits_again(const Piece& piece, const std::vector<ColumnCounts>& counts) const;
    void read_words(Piece& piece, std::vector<uint8_t> is_text) const;

    // A date that starts with the year or has a month name.  Bare digits only
    // come here while the column may still be one of dates.
    bool parse_year_first(DateColumn&      col,
                          std::string_view field,
                          size_t           row_end,
                          double&          value) const
    {
        bool zoned = false;
        if (!looks_like_datetime_candidate(field) || !try_parse_datetime(field, value, &zoned))
            return false;
        const bool bare = std::isdigit(static_cast<unsigned char>(field[4])) != 0
                          && std::all_of(field.begin() + 5,
                                         field.end(),
                                         [this](char ch) {
                                             return (ch >= '0' && ch <= '9') || ch == '.'
                                                    || (ch == ',' && format.delim != ',');
                                         });
        if ((bare && !in_plausible_year(value)) || !col.accept(DateColumn::Form::YearFirst))
            return false;
        if (zoned)
            ++col.zoned;
        if (bare)
        {
            ++col.bare_dates;
            col.bare_end = row_end;
        }
        return true;
    }

    // A date that ends with the year, or a time alone.
    static bool parse_other_date(DateColumn& col, std::string_view field, double& value)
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
    }

    // NaN for a cell that is no number: a gap in the line, never a zero.
    double read_cell(ColumnCounts&    column,
                     std::string_view field,
                     size_t           row_start,
                     size_t           row_end) const
    {
        static constexpr double NOTHING = std::numeric_limits<double>::quiet_NaN();
        if (field.empty())
            return NOTHING;
        double value = 0.0;
        // In a column of numbers digits are no date.
        const bool is_number = column.dates.has_numbers && parse_number_cell(field, format, value);
        if (!is_number && parse_year_first(column.dates, field, row_end, value))
        {
            ++column.numeric;
            ++column.datetime;
            return value;
        }
        if (is_number || parse_number_cell(field, format, value))
        {
            ++column.numeric;
            if (!std::isnan(value))
                column.dates.has_numbers = true;
            return value;
        }
        if (parse_other_date(column.dates, field, value))
        {
            ++column.numeric;
            ++column.datetime;
            return value;
        }
        ++column.text;
        if (!says_no_value(field) && column.unreadable++ == 0)
            column.first_unreadable = row_start;
        return NOTHING;
    }
};

void RowReader::read(Piece& piece) const
{
    piece.columns.resize(ncols);
    std::vector<std::string_view> fields;
    std::string                   scratch;
    size_t                        reported = piece.begin;
    size_t                        pos      = piece.begin;
    while (pos < piece.end)
    {
        const size_t           row_start = pos;
        bool                   open      = false;
        const std::string_view line      = next_line(text, pos, &open);
        if (open && whole_rows)
        {
            piece.open_row = row_start;
            return;
        }
        if (is_skippable_line(line))
            continue;
        split_line(line, format.delim, fields, scratch);
        // A delimiter at the end of a row makes one empty cell more.
        if (fields.size() > ncols
            && std::any_of(fields.begin() + static_cast<std::ptrdiff_t>(ncols),
                           fields.end(),
                           [](const auto& f) { return !f.empty(); })
            && piece.long_rows++ == 0)
            piece.first_long_row = row_start;
        if (piece.rows < PREVIEW_ROWS)
        {
            auto& row = piece.preview.emplace_back(ncols);
            for (size_t c = 0; c < ncols && c < fields.size(); ++c)
                row[c] = single_line(fields[c]);
        }
        for (size_t c = 0; c < ncols; ++c)
            columns[c][piece.first_row + piece.rows] =
                read_cell(piece.columns[c],
                          c < fields.size() ? fields[c] : std::string_view{},
                          row_start,
                          pos);
        ++piece.rows;
        if ((piece.rows & 0xFFF) != 0)
            continue;
        if (is_set(cancel))
            return;
        const size_t all = bytes_read.fetch_add(pos - reported) + pos - reported;
        if (progress)
            progress->store(
                std::min(1.0f, static_cast<float>(all) / static_cast<float>(text.size())),
                std::memory_order_relaxed);
        reported = pos;
    }
    piece.crosses_end = pos > piece.end;
}

void RowReader::read_digits_again(const Piece& piece, const std::vector<ColumnCounts>& counts) const
{
    size_t end = 0;
    for (size_t c = 0; c < ncols; ++c)
        if (counts[c].dates.read_too_soon())
            end = std::max(end, piece.columns[c].dates.bare_end);
    std::vector<std::string_view> fields;
    std::string                   scratch;
    size_t                        pos = piece.begin;
    for (size_t row = piece.first_row; pos < end;)
    {
        const std::string_view line = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        split_line(line, format.delim, fields, scratch);
        for (size_t c = 0; c < ncols && c < fields.size(); ++c)
            if (counts[c].dates.read_too_soon())
                parse_number_cell(fields[c], format, columns[c][row]);
        if ((++row & 0xFFF) == 0 && is_set(cancel))
            return;
    }
}

// "None" is a word here: a fault column has it for a state.
bool is_empty_word(std::string_view field)
{
    return field.empty()
           || (says_no_value(field) && !same_word(field, "none") && !same_word(field, "nil"));
}

// Most words of a column that is still plotted as states.
constexpr size_t MAX_WORDS = StateSeries::MAX_PLOTTED_STATES;

// Gives every cell of the text columns the index of its word in piece.words.  A column
// with too many of them is left where that shows.
void RowReader::read_words(Piece& piece, std::vector<uint8_t> is_text) const
{
    piece.words.assign(ncols, {});
    size_t left = static_cast<size_t>(std::count(is_text.begin(), is_text.end(), 1));
    std::vector<std::string_view> fields;
    std::string                   scratch;
    size_t                        pos = piece.begin;
    for (size_t row = piece.first_row; pos < piece.end && left > 0;)
    {
        const std::string_view line = next_line(text, pos);
        if (is_skippable_line(line))
            continue;
        split_line(line, format.delim, fields, scratch);
        for (size_t c = 0; c < ncols && c < fields.size(); ++c)
        {
            if (is_text[c] == 0 || is_empty_word(fields[c]))
                continue;
            auto& words = piece.words[c];
            auto  known = std::find(words.begin(), words.end(), fields[c]);
            if (known == words.end())
            {
                words.emplace_back(fields[c]);
                known = words.end() - 1;
                if (words.size() > MAX_WORDS)
                {
                    is_text[c] = 0;
                    --left;
                }
            }
            columns[c][row] = static_cast<double>(known - words.begin());
        }
        if ((++row & 0xFFF) == 0 && is_set(cancel))
            return;
    }
}

// The words of a text column from all pieces, and its cells numbered by them.
std::vector<std::string> join_words(std::vector<double>&      column,
                                    const std::vector<Piece>& pieces,
                                    size_t                    c)
{
    std::vector<std::string>         all;
    std::vector<std::vector<double>> index(pieces.size());
    for (size_t i = 0; i < pieces.size(); ++i)
        for (const std::string& word : pieces[i].words[c])
        {
            auto known = std::find(all.begin(), all.end(), word);
            if (known == all.end())
            {
                all.push_back(word);
                known = all.end() - 1;
            }
            index[i].push_back(static_cast<double>(known - all.begin()));
        }
    const bool too_many = all.size() > MAX_WORDS;
    for (size_t i = 0; i < pieces.size(); ++i)
        for (double& cell : std::span(column).subspan(pieces[i].first_row, pieces[i].rows))
            cell = too_many || std::isnan(cell) ? std::numeric_limits<double>::quiet_NaN()
                                                : index[i][static_cast<size_t>(cell)];
    return too_many ? std::vector<std::string>{} : all;
}

// True when the pieces read the file as one reader does from top to bottom.
bool fit_together(const std::vector<Piece>& pieces)
{
    std::vector<ColumnCounts> above = pieces[0].columns;
    for (size_t i = 0; i < pieces.size(); ++i)
    {
        if (pieces[i].crosses_end || (pieces[i].open_row && i + 1 < pieces.size()))
            return false;
        for (size_t c = 0; i > 0 && c < above.size(); ++c)
        {
            const ColumnCounts& here = pieces[i].columns[c];
            // Dates of another form are none, once the column has some.
            if (!above[c].dates.agrees_with(here.dates))
                return false;
            // After a number, digits make no column of dates: they may not have
            // kept out what came after them.
            if (above[c].dates.has_numbers && here.dates.bare_dates > 0
                && (here.unreadable > 0 || here.datetime != here.dates.bare_dates))
                return false;
            above[c].add(here);
        }
    }
    return true;
}

// What decides how the rows of a growing file are read, after the ones so far.
struct TailState
{
    // The first rows are enough to know the separator, the names and the columns.
    bool   settled    = false;
    bool   latin1     = false;   // the text is not UTF-8
    size_t taken      = 0;       // bytes of the text given last that were read
    size_t data_start = 0;       // bytes above the first row of data
    size_t rows       = 0;
    size_t lines      = 0;   // line ends before the next row
    size_t long_rows  = 0;
    size_t long_line  = 0;   // of the first one
    Format format{};

    std::vector<std::string> headers{};
    std::vector<std::string> units{};
    size_t                   header_line = 0;

    struct Column
    {
        ColumnCounts counts{};
        size_t       unreadable_line = 0;   // of the first one
        // The dates in order of time, read either way.
        Ascending day_first{};
        Ascending month_first{};
        Midnights midnights{};
        // Of a text column: CsvData::column_words and column_many_words.
        std::vector<std::string> words{};
        bool                     many_words = false;
    };
    std::vector<Column> columns{};
};

// `values`: the dates of new rows, read in `order`.
void add_dates(const std::vector<double>& values, CsvDateOrder order, TailState::Column& column)
{
    const bool day_first = order != CsvDateOrder::MonthFirst;
    for (const double v : values)
    {
        const double other = exchange_day_and_month(v);
        column.day_first.add(day_first ? v : other);
        column.month_first.add(day_first ? other : v);
    }
}

size_t count_lines(std::string_view text)
{
    return static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
}

// The bytes that `text` had before it was read as Windows-1252.
size_t bytes_before_utf8(std::string_view text)
{
    return static_cast<size_t>(
        std::count_if(text.begin(), text.end(), [](char c) { return (c & 0xC0) != 0x80; }));
}

// `text` up to the end of its last line.
std::string_view whole_lines(std::string_view text)
{
    return text.substr(0, text.find_last_of('\n') + 1);   // npos + 1: none of it
}

bool is_text_column(const ColumnCounts& counts)
{
    // Mostly words (or nothing at all): a text column, not plottable.
    return counts.numeric == 0 || counts.text > counts.numeric;
}

bool is_date_column(const ColumnCounts& counts)
{
    return counts.datetime * 2 > counts.numeric;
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
    if (!options.table.empty())
    {
        std::string name;
        for (const char c : options.table)
            name += c == '%' ? "%25" : c == ';' ? "%3B" : std::string(1, c);
        add("table", name);
    }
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
        if (key == "table")
            for (size_t i = 0; i < value.size(); ++i)
            {
                const std::string_view code = value.substr(i, 3);
                options.table += code == "%25" ? '%' : code == "%3B" ? ';' : value[i];
                i += code == "%25" || code == "%3B" ? 2 : 0;
            }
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

std::string CsvData::blocked_reason(size_t column) const
{
    if (plottable(column) || has_states(column))
        return {};
    if (column >= num_cols)
        return "Not in this file";
    if (column >= column_many_words.size() || column_many_words[column] == 0)
        return "This column is empty";
    return "This column has more than " + std::to_string(StateSeries::MAX_PLOTTED_STATES)
           + " different texts, too many to plot as states";
}

std::string CsvData::header(size_t column) const
{
    if (column < headers.size() && !headers[column].empty())
        return headers[column];
    return "Column " + std::to_string(column + 1);
}

size_t CsvData::column_before_names(std::string_view name) const
{
    static constexpr std::string_view COLUMN = "Column ";
    size_t                            pos    = COLUMN.size();
    int                               number = 0;
    if (!names_in_comment || !name.starts_with(COLUMN) || !parse_number(name, pos, 9, number)
        || pos != name.size() || number < 1 || static_cast<size_t>(number) > num_cols)
        return std::string::npos;
    return static_cast<size_t>(number) - 1;
}

void disambiguate_headers(std::vector<std::string>& headers)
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

static CsvData cancelled_csv()
{
    CsvData result;
    result.error = "Cancelled";
    return result;
}

// `tail`: what is needed to go on with rows that come later.  A last row that is
// not complete is left out then, unless the file `ended` there.
static CsvData parse_table(std::string_view         text,
                           std::atomic<float>*      progress,
                           const std::atomic<bool>* cancel,
                           const CsvOptions&        options,
                           TailState*               tail  = nullptr,
                           bool                     ended = true);

static CsvData parse_file(const std::string&       path,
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
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size <= 0)
    {
        // Pipes and special files report no size: read to the end.
        const std::string text{std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>()};
        return parse_table(text, progress, cancel, options);
    }
    // Read, not mapped: a program may write the file again while it is parsed.
    // In pieces, so that a cancel does not wait for a slow disk.
    static constexpr std::streamoff PIECE = 16 * 1024 * 1024;
    const std::unique_ptr<char[]>   text(new char[static_cast<size_t>(size)]);
    std::streamoff                  read = 0;
    while (read < size && file.read(text.get() + read, std::min(PIECE, size - read)))
    {
        read += file.gcount();
        if (is_set(cancel))
            return cancelled_csv();
    }
    if (!file)
        read += file.gcount();
    return parse_table({text.get(), static_cast<size_t>(read)}, progress, cancel, options);
}

template <typename Fn>
static CsvData within_memory(const Fn& fn)
{
    try
    {
        return fn();
    }
    catch (const std::bad_alloc&)
    {
        CsvData result;
        result.error = "Not enough memory to read this file";
        return result;
    }
}

CsvData parse_csv(const std::string&       path,
                  std::atomic<float>*      progress,
                  const std::atomic<bool>* cancel,
                  const CsvOptions&        options)
{
    return within_memory(
        [&]
        {
            std::string why;
            if (const TableReader read = find_table_reader(path, why))
            {
                CsvData result =
                    read(path, {.options = options, .progress = progress, .cancel = cancel});
                if (!result.error.empty())
                    result.options = options;   // which table it is about
                return result;
            }
            return why.empty() ? parse_file(path, progress, cancel, options) : table_error(why);
        });
}

CsvData parse_csv_head(const std::string& path, const CsvOptions& options)
{
    static constexpr size_t HEAD_ROWS = 1000;
    return within_memory(
        [&]
        {
            std::string why;
            if (const TableReader read = find_table_reader(path, why))
                return read(path, {.options = options, .max_rows = HEAD_ROWS});
            return why.empty() ? parse_table(read_csv_head(path), nullptr, nullptr, options)
                               : table_error(why);
        });
}

CsvData parse_csv_text(std::string_view         text,
                       std::atomic<float>*      progress,
                       const std::atomic<bool>* cancel,
                       const CsvOptions&        options)
{
    return within_memory([&] { return parse_table(text, progress, cancel, options); });
}

static CsvData parse_table(std::string_view         text,
                           std::atomic<float>*      progress,
                           const std::atomic<bool>* cancel,
                           const CsvOptions&        options,
                           TailState*               tail,
                           bool                     ended)
{
    CsvData result;
    result.options = options;
    if (progress)
        progress->store(0.0f, std::memory_order_relaxed);

    std::string decoded;
    if (decode_utf16(text, decoded))
        text = decoded;
    // A NUL byte means a binary file (an image renamed to .csv...).
    if (std::memchr(text.data(), '\0', std::min<size_t>(text.size(), 1 << 16)) != nullptr)
    {
        result.error = "Not a text file (it contains binary data)";
        return result;
    }
    if (!ended)
        text = whole_lines(text);
    // UTF-8 byte order mark.
    const size_t size_with_mark = text.size();
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF")
        text.remove_prefix(3);
    const size_t mark = size_with_mark - text.size();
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
    static constexpr size_t  SAMPLE_ROWS   = 200;
    static constexpr size_t  LISTED_LINES  = 40;
    static constexpr size_t  LISTED_LENGTH = 100;
    std::vector<SampleRow>   sample;
    std::vector<CommentLine> comments;
    char                     forced_delim = options.separator;
    size_t                   pos          = 0;
    size_t                   next_number  = 1;
    bool                     after_blank  = false;
    while (pos < text.size() && sample.size() < SAMPLE_ROWS)
    {
        SampleRow row;
        bool      open  = false;
        row.pos         = pos;
        row.line        = next_number;
        row.after_blank = after_blank;
        row.text        = next_line(text, pos, &open);
        if (open && !ended)
        {
            text = text.substr(0, row.pos);
            pos  = row.pos;
            break;
        }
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
        {
            if (!t.empty())
                comments.emplace_back(row.line, t);
            continue;
        }
        row.comments = comments.size();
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
        if (options.header_line == CsvOptions::AUTO_HEADER)
        {
            const size_t first = table.row > 0 ? sample[table.row - 1].comments : 0;
            size_t       at    = 0;
            result.headers =
                names_above(std::span(comments).subspan(first, sample[table.row].comments - first),
                            result.num_cols,
                            format,
                            at);
            result.names_in_comment = !result.headers.empty();
            if (result.names_in_comment)
                result.header_line = comments[first + at].first;
            disambiguate_headers(result.headers);
        }
        for (size_t i = result.headers.size(); i < result.num_cols; ++i)
            result.headers.push_back("Column " + std::to_string(i + 1));
    }
    if (result.num_cols == 0)
    {
        result.error = "No columns detected";
        return result;
    }
    const size_t ncols = result.num_cols;

    bool units_sure = true;
    if (has_header)
    {
        UnitsRow row = find_units(text, data_start, format, ncols);
        units_sure   = row.sure;
        if (row.end > 0)
            data_start = row.end;
        result.units = std::move(row.units);
    }

    // Rows are parsed straight from the buffer into the columns, a large file in
    // several pieces at once.
    const std::string_view body     = text.substr(data_start);
    std::vector<Piece>     pieces   = cut_into_pieces(text, data_start);
    size_t                 max_rows = 0;
    for (Piece& piece : pieces)
    {
        piece.first_row = max_rows;
        max_rows += piece.max_rows;
    }
    // Missing cells take memory too.
    static constexpr size_t MANY_CELLS     = 1'000'000;
    static constexpr size_t CELLS_PER_BYTE = 64;
    if (max_rows > MANY_CELLS / ncols && max_rows / CELLS_PER_BYTE > body.size() / ncols)
    {
        result.error =
            "Most rows have far fewer cells than there are columns (" + std::to_string(ncols) + ")";
        return result;
    }
    result.columns.resize(ncols);
    for_each_at_once(result.columns,
                     pieces.size(),
                     [max_rows](std::vector<double>& column) { column.resize(max_rows); });

    std::atomic<size_t> bytes_read{0};
    const RowReader     reader{.text       = text,
                               .format     = format,
                               .ncols      = ncols,
                               .columns    = result.columns,
                               .cancel     = cancel,
                               .progress   = progress,
                               .bytes_read = bytes_read,
                               .whole_rows = !ended};
    const auto          read = [&](Piece& piece) { reader.read(piece); };
    for_each_at_once(pieces, pieces.size(), read);
    if (pieces.size() > 1 && !is_set(cancel) && !fit_together(pieces))
    {
        // A field over the cut, or dates that the rows before decide.
        pieces.resize(1);
        pieces[0] = Piece{.begin = data_start, .end = text.size(), .max_rows = max_rows};
        pieces[0].columns.resize(ncols);
        bytes_read = 0;
        reader.read(pieces[0]);
    }
    std::vector<ColumnCounts> counts = pieces[0].columns;
    for (size_t i = 1; i < pieces.size(); ++i)
        for (size_t c = 0; c < ncols; ++c)
            counts[c].add(pieces[i].columns[c]);

    // Digits read as dates before their column turned out to hold numbers.
    for (size_t c = 0; c < ncols; ++c)
        if (counts[c].dates.read_too_soon())
            counts[c].datetime -= counts[c].dates.bare_dates;
    for_each_at_once(pieces,
                     pieces.size(),
                     [&](const Piece& piece) { reader.read_digits_again(piece, counts); });

    // Mostly words (or nothing at all): a text column.
    result.column_is_text.resize(ncols, 0);
    for (size_t c = 0; c < ncols; ++c)
    {
        result.column_is_text[c] = is_text_column(counts[c]);
        // Its few numbers are words too.
        if (result.column_is_text[c] != 0 && counts[c].numeric > 0)
            std::ranges::fill(result.columns[c], std::numeric_limits<double>::quiet_NaN());
    }
    for_each_at_once(pieces,
                     pieces.size(),
                     [&](Piece& piece) { reader.read_words(piece, result.column_is_text); });
    if (is_set(cancel))
        return cancelled_csv();
    result.column_words.resize(ncols);
    result.column_many_words.resize(ncols, 0);
    for (size_t c = 0; c < ncols; ++c)
    {
        if (result.column_is_text[c] == 0)
            continue;
        result.column_words[c] = join_words(result.columns[c], pieces, c);
        result.column_many_words[c] =
            result.column_words[c].empty()
            && std::ranges::any_of(pieces, [c](const Piece& p) { return !p.words[c].empty(); });
    }

    // Blank lines and comments left room between the pieces.
    size_t rows           = 0;
    size_t first_long_row = 0;
    for (const Piece& piece : pieces)
    {
        if (piece.first_row != rows)
            for (auto& column : result.columns)
                std::copy_n(column.begin() + static_cast<std::ptrdiff_t>(piece.first_row),
                            piece.rows,
                            column.begin() + static_cast<std::ptrdiff_t>(rows));
        rows += piece.rows;
        if (result.long_rows == 0)
            first_long_row = piece.first_long_row;
        result.long_rows += piece.long_rows;
        for (const auto& row : piece.preview)
            if (result.preview.size() < PREVIEW_ROWS)
                result.preview.push_back(row);
    }
    for (auto& column : result.columns)
        column.resize(rows);

    result.num_rows = rows;
    result.column_date_order.resize(ncols, CsvDateOrder::None);
    result.column_date_ambiguous.resize(ncols, 0);
    result.column_is_datetime.resize(ncols, 0);
    result.column_has_zone.resize(ncols, 0);
    if (tail)
        tail->columns.resize(ncols);
    size_t total_numeric       = 0;
    size_t first_unreadable_at = 0;
    for (size_t c = 0; c < ncols; ++c)
    {
        total_numeric += counts[c].numeric;
        result.column_is_datetime[c] = result.column_is_text[c] == 0 && is_date_column(counts[c]);
        result.column_has_zone[c]    = counts[c].dates.zoned == counts[c].numeric;
        if (result.column_is_text[c] == 0 && counts[c].unreadable > 0)
        {
            if (result.unreadable_cells == 0 || counts[c].first_unreadable < first_unreadable_at)
                first_unreadable_at = counts[c].first_unreadable;
            result.unreadable_cells += counts[c].unreadable;
        }
        if (result.column_is_datetime[c] == 0)
            continue;
        if (counts[c].dates.form == DateColumn::Form::Short)
        {
            bool ambiguous = false;
            result.column_date_order[c] =
                settle_date_order(counts[c].dates, result.columns[c], ambiguous);
            result.column_date_ambiguous[c] = ambiguous ? 1 : 0;
            if (tail)
                add_dates(result.columns[c], result.column_date_order[c], tail->columns[c]);
        }
        else if (counts[c].dates.form == DateColumn::Form::Clock)
        {
            Midnights midnights;
            midnights.unroll(result.columns[c]);
            if (tail)
                tail->columns[c].midnights = midnights;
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
    if (!tail)
        return result;

    const std::string_view done    = text.substr(0, pieces.back().open_row.value_or(text.size()));
    const auto             in_file = [&](std::string_view part)
    { return mark + (tail->latin1 ? bytes_before_utf8(part) : part.size()); };
    tail->settled     = !complete && units_sure;
    tail->latin1      = !transcoded.empty();
    tail->taken       = in_file(done);
    tail->data_start  = in_file(text.substr(0, data_start));
    tail->rows        = rows;
    tail->lines       = count_lines(done);
    tail->long_rows   = result.long_rows;
    tail->long_line   = result.first_long_line;
    tail->format      = format;
    tail->headers     = result.headers;
    tail->units       = result.units;
    tail->header_line = result.header_line;
    for (size_t c = 0; c < ncols; ++c)
    {
        ColumnCounts& kept = tail->columns[c].counts;
        kept               = counts[c];
        if (kept.unreadable > 0)
            tail->columns[c].unreadable_line = line_number(kept.first_unreadable);
        // Those digits are numbers now.
        if (kept.dates.read_too_soon())
            kept.dates.bare_dates = 0;
        tail->columns[c].words      = result.column_words[c];
        tail->columns[c].many_words = result.column_many_words[c] != 0;
    }
    return result;
}

// ─── A file that grows ───────────────────────────────────────────────────────

struct CsvTail::State
{
    CsvOptions options;
    TailState  read{};
    // While the first rows still decide how the file is read, all of it is read
    // again: what there was of it, and what that gave.
    std::string text{};
    CsvData     data{};
};

CsvTail::CsvTail(const CsvOptions& options) : state_(std::make_unique<State>(State{options})) {}
CsvTail::~CsvTail()                             = default;
CsvTail::CsvTail(CsvTail&&) noexcept            = default;
CsvTail& CsvTail::operator=(CsvTail&&) noexcept = default;

size_t CsvTail::taken() const
{
    return state_->read.taken;
}

size_t CsvTail::rows() const
{
    return state_->read.rows;
}

size_t CsvTail::data_start() const
{
    return state_->read.settled ? state_->read.data_start : 0;
}

CsvData CsvTail::start(std::string_view         text,
                       bool                     ended,
                       std::atomic<float>*      progress,
                       const std::atomic<bool>* cancel)
{
    *state_ = State{state_->options};
    if (text.starts_with("\xFF\xFE") || text.starts_with("\xFE\xFF"))
    {
        CsvData none;
        none.error = "It is UTF-16 text, which cannot be followed";
        return none;
    }
    TailState read;
    CsvData   data = within_memory(
        [&] { return parse_table(text, progress, cancel, state_->options, &read, ended); });
    if (!data.error.empty())
        return data;
    state_->read = std::move(read);
    if (!state_->read.settled)
    {
        state_->text = text.substr(0, state_->read.taken);
        state_->data = data;
    }
    return data;
}

// The rows of `before` are the first ones of `now`, read the same way.
static bool goes_on(const CsvData& before, const CsvData& now)
{
    if (before.headers != now.headers || before.units != now.units
        || before.delimiter != now.delimiter || before.header_line != now.header_line
        || before.num_rows > now.num_rows
        || before.column_date_ambiguous != now.column_date_ambiguous)
        return false;
    for (size_t c = 0; c < before.columns.size(); ++c)
    {
        bool any = false;
        for (size_t r = 0; r < before.num_rows; ++r)
        {
            const double was = before.columns[c][r];
            const double is  = now.columns[c][r];
            if (was != is && !(std::isnan(was) && std::isnan(is)))
                return false;
            any = any || !std::isnan(is);
        }
        if (any
            && (before.column_is_datetime[c] != now.column_is_datetime[c]
                || before.has_states(c) != now.has_states(c)))
            return false;
    }
    return true;
}

// The words of text column `c` of the rows of `piece`, which come after those of
// `column`, numbered after the ones that it has.  False when all of them together are
// too many: then those before are none either.
static bool add_words(TailState::Column& column, Piece& piece, std::vector<double>& cells, size_t c)
{
    std::vector<double> index;
    for (std::string& word : piece.words[c])
    {
        auto known = std::ranges::find(column.words, word);
        if (known == column.words.end())
        {
            column.words.push_back(std::move(word));
            known = column.words.end() - 1;
        }
        index.push_back(static_cast<double>(known - column.words.begin()));
    }
    for (double& cell : cells)
        if (!std::isnan(cell))
            cell = index[static_cast<size_t>(cell)];
    return column.words.size() <= MAX_WORDS;
}

// The rows of `text` after those that `state` is about.
static std::optional<CsvData> parse_rows(std::string_view  text,
                                         const CsvOptions& options,
                                         TailState&        state,
                                         bool              ended)
{
    if (!ended)
        text = whole_lines(text);
    std::string transcoded;
    if (state.latin1 || !utf8_valid(text))
    {
        transcoded = cp1252_to_utf8(text);
        text       = transcoded;
    }

    const size_t ncols = state.columns.size();
    CsvData      result;
    result.options     = options;
    result.headers     = state.headers;
    result.units       = state.units;
    result.header_line = state.header_line;
    result.delimiter   = state.format.delim;
    result.num_cols    = ncols;
    result.rows_before = state.rows;
    Piece piece{.end = text.size(), .max_rows = count_lines(text) + 1};
    result.columns.assign(ncols, std::vector<double>(piece.max_rows));
    for (const TailState::Column& column : state.columns)
    {
        ColumnCounts& counts = piece.columns.emplace_back(column.counts);
        counts.unreadable    = 0;   // the new ones, to find the first
    }
    std::atomic<size_t> bytes_read{0};
    const RowReader     reader{.text       = text,
                               .format     = state.format,
                               .ncols      = ncols,
                               .columns    = result.columns,
                               .cancel     = nullptr,
                               .progress   = nullptr,
                               .bytes_read = bytes_read,
                               .whole_rows = !ended};
    reader.read(piece);
    text = text.substr(0, piece.open_row.value_or(text.size()));

    const auto line_number = [&](size_t at)
    { return state.lines + count_lines(text.substr(0, at)) + 1; };
    result.num_rows = piece.rows;
    result.column_date_order.resize(ncols, CsvDateOrder::None);
    result.column_date_ambiguous.resize(ncols, 0);
    result.column_is_text.resize(ncols, 0);
    result.column_is_datetime.resize(ncols, 0);
    result.column_has_zone.resize(ncols, 0);
    result.column_words.resize(ncols);
    result.column_many_words.resize(ncols, 0);
    std::vector<uint8_t> has_words(ncols, 0);
    for (size_t c = 0; c < ncols; ++c)
    {
        TailState::Column&   column = state.columns[c];
        ColumnCounts&        now    = piece.columns[c];
        std::vector<double>& values = result.columns[c];
        values.resize(piece.rows);
        if (now.unreadable > 0 && column.counts.unreadable == 0)
            column.unreadable_line = line_number(now.first_unreadable);
        now.unreadable += column.counts.unreadable;

        const bool was_empty  = column.counts.numeric == 0;
        const bool was_words  = !column.words.empty() || column.many_words;
        const bool is_text    = is_text_column(now);
        const bool is_date    = !is_text && is_date_column(now);
        const bool was_number = !was_empty && !is_text_column(column.counts);
        // Its cells so far are numbers and would be words now, or the other way round.
        if (now.dates.read_too_soon() || (is_text ? was_number : was_words)
            || (was_number && is_date != is_date_column(column.counts)))
            return std::nullopt;
        result.column_is_datetime[c] = is_date;
        result.column_has_zone[c]    = now.dates.zoned == now.numeric;
        result.column_is_text[c]     = is_text;
        if (is_text)
            std::ranges::fill(values, std::numeric_limits<double>::quiet_NaN());
        has_words[c] = is_text && !column.many_words;
        if (is_date && now.dates.form == DateColumn::Form::Short)
        {
            using enum CsvDateOrder;
            const auto order_of = [&](const DateColumn& dates, bool& ambiguous)
            {
                return find_date_order(
                    dates,
                    [&](CsvDateOrder order)
                    { return order == DayFirst ? column.day_first.ok : column.month_first.ok; },
                    ambiguous);
            };
            bool               was_ambiguous = false;
            const CsvDateOrder was           = order_of(column.counts.dates, was_ambiguous);
            add_dates(values, DayFirst, column);   // as they are read before an order is found
            bool               ambiguous = false;
            const CsvDateOrder order     = order_of(now.dates, ambiguous);
            // Who chose the order of dates that read both ways has to see that it is settled.
            if (!was_empty && (order != was || ambiguous != was_ambiguous))
                return std::nullopt;
            if (order == MonthFirst)
                for (double& v : values)
                    v = exchange_day_and_month(v);
            result.column_date_order[c]     = order;
            result.column_date_ambiguous[c] = ambiguous ? 1 : 0;
        }
        else if (is_date && now.dates.form == DateColumn::Form::Clock)
        {
            const bool went_on = column.midnights.apply();
            column.midnights.unroll(values);
            if (went_on && !column.midnights.apply())
                return std::nullopt;
        }
        column.counts = now;
        if (result.column_is_text[c] == 0 && now.unreadable > 0)
        {
            result.unreadable_cells += now.unreadable;
            result.first_unreadable_line =
                result.first_unreadable_line == 0
                    ? column.unreadable_line
                    : std::min(result.first_unreadable_line, column.unreadable_line);
        }
    }
    piece.end = text.size();
    reader.read_words(piece, has_words);
    for (size_t c = 0; c < ncols; ++c)
    {
        TailState::Column& column = state.columns[c];
        if (has_words[c] != 0 && !add_words(column, piece, result.columns[c], c))
            return std::nullopt;
        result.column_words[c]      = column.words;
        result.column_many_words[c] = column.many_words;
    }
    if (piece.long_rows > 0 && state.long_rows == 0)
        state.long_line = line_number(piece.first_long_row);
    state.long_rows += piece.long_rows;
    result.long_rows       = state.long_rows;
    result.first_long_line = state.long_line;

    state.taken = state.latin1 || !transcoded.empty() ? bytes_before_utf8(text) : text.size();
    state.rows += piece.rows;
    state.lines += count_lines(text);
    return result;
}

std::optional<CsvData> CsvTail::more(std::string_view text, bool ended)
{
    State& state = *state_;
    if (state.read.rows == 0)
        return std::nullopt;   // no table so far
    try
    {
        if (state.read.settled)
            return parse_rows(text, state.options, state.read, ended);

        CsvTail      again(state.options);
        const size_t had  = state.text.size();
        CsvData      data = again.start(state.text + std::string(text), ended);
        if (!data.error.empty() || again.taken() < had || !goes_on(state.data, data))
            return std::nullopt;
        const auto old = static_cast<std::ptrdiff_t>(state.data.num_rows);
        for (auto& column : data.columns)
            column.erase(column.begin(), column.begin() + old);
        data.num_rows -= state.data.num_rows;
        data.rows_before = state.data.num_rows;
        *this            = std::move(again);
        state_->read.taken -= had;
        return data;
    }
    catch (const std::bad_alloc&)
    {
        return std::nullopt;
    }
}

void csv_add_rows(CsvData& data, const CsvData& more)
{
    for (size_t c = 0; c < data.columns.size() && c < more.columns.size(); ++c)
        data.columns[c].insert(data.columns[c].end(),
                               more.columns[c].begin(),
                               more.columns[c].end());
    data.num_rows += more.num_rows;
    data.column_is_datetime    = more.column_is_datetime;
    data.column_date_order     = more.column_date_order;
    data.column_has_zone       = more.column_has_zone;
    data.column_date_ambiguous = more.column_date_ambiguous;
    data.column_is_text        = more.column_is_text;
    data.column_words          = more.column_words;
    data.column_many_words     = more.column_many_words;
    data.unreadable_cells      = more.unreadable_cells;
    data.first_unreadable_line = more.first_unreadable_line;
    data.long_rows             = more.long_rows;
    data.first_long_line       = more.first_long_line;
}

void csv_drop_rows(CsvData& data, size_t count)
{
    count = std::min(count, data.num_rows);
    for (auto& column : data.columns)
        column.erase(column.begin(), column.begin() + static_cast<std::ptrdiff_t>(count));
    data.num_rows -= count;
    data.rows_before += count;
}

std::string read_csv_head(const std::string& path)
{
    static constexpr size_t HEAD_BYTES = 256 * 1024;
    std::ifstream           in(path, std::ios::binary);
    std::string             text(HEAD_BYTES, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    const bool cut = static_cast<size_t>(in.gcount()) == text.size();
    text.resize(static_cast<size_t>(in.gcount()));
    if (std::string decoded; decode_utf16(text, decoded))
        text = std::move(decoded);
    // The last row may be half of one.
    if (const size_t end = text.find_last_of("\r\n"); cut && end != std::string::npos)
        text.resize(end + 1);
    return text;
}

std::string csv_problems(const CsvData& data)
{
    const std::string line = data.source == CsvSource::Sheet ? "row " : "line ";
    std::string       out;
    if (const size_t n = data.unreadable_cells; n > 0)
        out = std::to_string(n) + (n == 1 ? " cell is" : " cells are")
              + " not a number and left as " + (n == 1 ? "a gap (" : "gaps (first in ") + line
              + std::to_string(data.first_unreadable_line) + ").";
    if (const size_t n = data.long_rows; n > 0)
        out += (out.empty() ? "" : " ") + std::to_string(n) + (n == 1 ? " row has" : " rows have")
               + " more cells than there are columns (" + (n == 1 ? "" : "first in ") + line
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
