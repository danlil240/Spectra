#include "core/time_zone.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <utility>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "core/datetime_ticks.hpp"

#if defined(_MSC_VER) && defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
    #include <chrono>
    #include <stdexcept>
    #define SPECTRA_CHRONO_ZONES
#endif

namespace spectra
{

namespace
{

constexpr int SECONDS_PER_DAY = 86400;
// Daylight saving rules are written out up to this year.
constexpr int LAST_RULE_YEAR = 2100;

struct RawZone
{
    int                                 first_offset = 0;
    std::vector<std::pair<double, int>> changes;   // time, offset from then on
};

// "+02:00", "-0930", "+2": seconds east of UTC.
std::optional<int> fixed_offset(std::string_view s)
{
    if (s.size() < 2 || (s[0] != '+' && s[0] != '-'))
        return std::nullopt;
    std::string digits;
    for (char c : s.substr(1))
    {
        if (c == ':' && digits.size() == 2)
            continue;
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return std::nullopt;
        digits += c;
    }
    if (digits.size() > 4 || digits.size() == 3)
        return std::nullopt;
    if (digits.size() < 3)
        digits += "00";
    if (digits.size() == 3)
        digits.insert(0, "0");
    const int hours   = (digits[0] - '0') * 10 + (digits[1] - '0');
    const int minutes = (digits[2] - '0') * 10 + (digits[3] - '0');
    if (hours > 18 || minutes > 59)
        return std::nullopt;
    const int seconds = hours * 3600 + minutes * 60;
    return s[0] == '-' ? -seconds : seconds;
}

#ifndef SPECTRA_CHRONO_ZONES

// ─── The files of the time zone database (RFC 8536) ─────────────────────────

// Names come from saved files too: only names, never a path elsewhere.
bool is_zone_name(std::string_view name)
{
    if (name.empty() || name.size() > 64 || name.front() == '/' || name.front() == '.'
        || name.find("..") != std::string_view::npos)
        return false;
    return std::all_of(name.begin(),
                       name.end(),
                       [](char c)
                       {
                           return std::isalnum(static_cast<unsigned char>(c)) || c == '_'
                                  || c == '-' || c == '+' || c == '/';
                       });
}

const std::filesystem::path& zone_dir()
{
    static const std::filesystem::path DIR = []() -> std::filesystem::path
    {
    #if defined(__linux__) || defined(__APPLE__) || defined(__unix__)
        for (const char* dir :
             {"/usr/share/zoneinfo", "/usr/share/lib/zoneinfo", "/usr/lib/zoneinfo"})
        {
            std::error_code ec;
            if (std::filesystem::is_directory(dir, ec))
                return dir;
        }
    #endif
        return {};
    }();
    return DIR;
}

int64_t big_endian(const char* p, int bytes)
{
    uint64_t v = static_cast<unsigned char>(p[0]) & 0x80 ? ~uint64_t{0} : 0;
    for (int i = 0; i < bytes; ++i)
        v = (v << 8) | static_cast<unsigned char>(p[i]);
    return static_cast<int64_t>(v);
}

// Reads the rule at the end of a file, "CET-1CEST,M3.5.0,M10.5.0/3": what the
// clock does after the last change listed (POSIX TZ).
class RuleReader
{
   public:
    explicit RuleReader(std::string_view s) : s_(s) {}

    // One switch of the clock: the day of the year and the wall time.
    struct Switch
    {
        char kind = 'M';   // M: month, week, weekday; J: day 1..365; N: day 0..365
        int  a    = 0;
        int  b    = 0;
        int  c    = 0;
        int  time = 7200;

        double at(int year) const
        {
            const int64_t jan1 = days_from_civil(year, 1, 1);
            int64_t       day  = 0;
            if (kind == 'M')
            {
                const int64_t first = days_from_civil(year, a, 1);
                const int64_t next =
                    a == 12 ? days_from_civil(year + 1, 1, 1) : days_from_civil(year, a + 1, 1);
                const int weekday = static_cast<int>(((first + 4) % 7 + 7) % 7);   // 0: Sunday
                day               = first + (c - weekday + 7) % 7 + 7 * (b - 1);
                while (day >= next)
                    day -= 7;
            }
            else
            {
                const bool leap = days_from_civil(year + 1, 1, 1) - jan1 == 366;
                day             = kind == 'J' ? jan1 + a - 1 + (leap && a >= 60 ? 1 : 0) : jan1 + a;
            }
            return static_cast<double>(day) * SECONDS_PER_DAY + time;
        }
    };

    int    standard = 0;   // seconds east of UTC
    int    daylight = 0;
    Switch begin;   // of daylight saving
    Switch end;

    // False when the text is damaged; has_daylight() says whether it switches.
    bool read()
    {
        if (!name() || !clock(standard))
            return false;
        standard = -standard;   // written west of UTC
        if (s_.empty())
            return true;
        if (!name())
            return false;
        daylight = standard + 3600;
        if (!s_.empty() && s_.front() != ',')
        {
            if (!clock(daylight))
                return false;
            daylight = -daylight;
        }
        has_daylight_ = rule(begin) && rule(end) && s_.empty();
        return has_daylight_;
    }
    bool has_daylight() const { return has_daylight_; }

   private:
    bool take(char c)
    {
        if (s_.empty() || s_.front() != c)
            return false;
        s_.remove_prefix(1);
        return true;
    }
    bool name()
    {
        size_t n = 0;
        if (take('<'))
        {
            n = s_.find('>');
            if (n == std::string_view::npos)
                return false;
            s_.remove_prefix(n + 1);
            return true;
        }
        while (n < s_.size() && std::isalpha(static_cast<unsigned char>(s_[n])))
            ++n;
        s_.remove_prefix(n);
        return n > 0;
    }
    bool number(int& v)
    {
        size_t n = 0;
        v        = 0;
        for (; n < s_.size() && n < 4 && std::isdigit(static_cast<unsigned char>(s_[n])); ++n)
            v = v * 10 + (s_[n] - '0');
        s_.remove_prefix(n);
        return n > 0;
    }
    // [+-]h[:mm[:ss]]
    bool clock(int& seconds)
    {
        const bool minus = take('-');
        if (!minus)
            take('+');
        int h = 0;
        int m = 0;
        int s = 0;
        if (!number(h) || (take(':') && (!number(m) || (take(':') && !number(s)))))
            return false;
        seconds = h * 3600 + m * 60 + s;
        if (minus)
            seconds = -seconds;
        return true;
    }
    bool rule(Switch& r)
    {
        if (!take(','))
            return false;
        if (take('M'))
        {
            r.kind = 'M';
            if (!number(r.a) || !take('.') || !number(r.b) || !take('.') || !number(r.c) || r.a < 1
                || r.a > 12 || r.b < 1 || r.b > 5 || r.c > 6)
                return false;
        }
        else
        {
            r.kind = take('J') ? 'J' : 'N';
            if (!number(r.a) || r.a > 366)
                return false;
        }
        return !take('/') || clock(r.time);
    }

    std::string_view s_;
    bool             has_daylight_ = false;
};

void add_rule(RawZone& zone, std::string_view text)
{
    RuleReader rule(text);
    if (text.empty() || !rule.read() || !rule.has_daylight())
        return;
    const double last =
        zone.changes.empty() ? -std::numeric_limits<double>::infinity() : zone.changes.back().first;
    const int from = zone.changes.empty() ? 1970 : static_cast<int>(civil_from_epoch(last).year);
    for (int year = from; year <= LAST_RULE_YEAR; ++year)
    {
        std::array<std::pair<double, int>, 2> both = {
            std::pair{rule.begin.at(year) - rule.standard, rule.daylight},
            std::pair{rule.end.at(year) - rule.daylight, rule.standard}};
        std::ranges::sort(both);
        for (const auto& change : both)
            if (change.first > last)
                zone.changes.push_back(change);
    }
}

std::optional<RawZone> read_zone_file(const std::filesystem::path& path)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    std::string   data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

    constexpr size_t HEADER = 44;
    size_t           pos    = 0;
    int              wide   = 4;   // bytes of a time
    struct
    {
        size_t isut = 0, isstd = 0, leap = 0, time = 0, type = 0, chars = 0;
    } n;
    const auto header = [&]() -> bool
    {
        if (data.size() < pos + HEADER || data.compare(pos, 4, "TZif") != 0)
            return false;
        const auto count = [&](int i)
        { return static_cast<size_t>(big_endian(data.data() + pos + 20 + 4 * i, 4)) & 0xFFFFFF; };
        n = {count(0), count(1), count(2), count(3), count(4), count(5)};
        return true;
    };
    const auto body = [&]
    { return n.time * (wide + 1) + n.type * 6 + n.chars + n.leap * (wide + 4) + n.isstd + n.isut; };
    if (!header())
        return std::nullopt;
    const bool has_wide = data[pos + 4] >= '2';
    if (has_wide)   // the same again with times of 8 bytes
    {
        pos += HEADER + body();
        if (!header())
            return std::nullopt;
        wide = 8;
    }
    const size_t start = pos + HEADER;
    if (n.type == 0 || data.size() < start + body())
        return std::nullopt;

    const char* times = data.data() + start;
    const char* index = times + n.time * static_cast<size_t>(wide);
    const char* types = index + n.time;
    const auto  utoff = [&](size_t type)
    { return static_cast<int>(big_endian(types + type * 6, 4)); };

    RawZone zone;
    zone.first_offset = utoff(0);
    for (size_t i = 0; i < n.time; ++i)
    {
        const auto type = static_cast<unsigned char>(index[i]);
        if (type >= n.type)
            return std::nullopt;
        zone.changes.emplace_back(
            static_cast<double>(big_endian(times + i * static_cast<size_t>(wide), wide)),
            utoff(type));
    }
    if (has_wide)
    {
        std::string_view rule = std::string_view(data).substr(start + body());
        if (!rule.empty() && rule.front() == '\n')
        {
            rule.remove_prefix(1);
            add_rule(zone, rule.substr(0, rule.find('\n')));
        }
    }
    return zone;
}

std::optional<RawZone> read_zone(const std::string& name)
{
    if (!is_zone_name(name) || zone_dir().empty())
        return std::nullopt;
    return read_zone_file(zone_dir() / name);
}

std::string system_zone_name()
{
    const auto after_dir = [](const std::string& path) -> std::string
    {
        constexpr std::string_view DIR = "zoneinfo/";
        const size_t               at  = path.rfind(DIR);
        return at == std::string::npos ? std::string() : path.substr(at + DIR.size());
    };
    #if defined(__linux__) || defined(__APPLE__) || defined(__unix__)
    if (const char* env = std::getenv("TZ"); env && *env)
    {
        std::string name = *env == ':' ? env + 1 : env;
        if (!name.empty() && name.front() == '/')
            name = after_dir(name);
        return name;
    }
    std::error_code ec;
    if (const auto link = std::filesystem::read_symlink("/etc/localtime", ec); !ec)
        if (std::string name = after_dir(link.string()); !name.empty())
            return name;
    if (std::ifstream in("/etc/timezone"); in)
    {
        std::string name;
        std::getline(in, name);
        return name;
    }
    #endif
    return {};
}

std::vector<std::string> read_names()
{
    std::vector<std::string> out;
    // Country, place and name, separated by tabs.
    for (const char* file : {"zone1970.tab", "zone.tab"})
    {
        std::ifstream in(zone_dir() / file);
        for (std::string line; std::getline(in, line);)
        {
            if (line.empty() || line.front() == '#')
                continue;
            std::istringstream fields(line);
            std::string        name;
            for (int i = 0; i < 3; ++i)
                std::getline(fields, name, '\t');
            if (is_zone_name(name))
                out.push_back(name);
        }
    }
    return out;
}

#else

// ─── std::chrono, which has the database of Windows ─────────────────────────

std::optional<RawZone> read_zone(const std::string& name)
{
    using namespace std::chrono;
    try
    {
        const std::chrono::time_zone* tz = locate_zone(name);
        RawZone                       zone;
        const sys_seconds             first = sys_days{year{1900} / 1 / 1};
        const sys_seconds             last  = sys_days{year{LAST_RULE_YEAR} / 12 / 31};
        sys_info                      info  = tz->get_info(first);
        zone.first_offset                   = static_cast<int>(info.offset.count());
        while (info.end < last)
        {
            const sys_seconds at = info.end;
            info                 = tz->get_info(at);
            zone.changes.emplace_back(static_cast<double>(at.time_since_epoch().count()),
                                      static_cast<int>(info.offset.count()));
            if (info.end <= at)
                break;
        }
        return zone;
    }
    catch (const std::runtime_error&)   // no such zone, or no database (old Windows)
    {
        return std::nullopt;
    }
}

std::string system_zone_name()
{
    try
    {
        return std::string(std::chrono::current_zone()->name());
    }
    catch (const std::runtime_error&)
    {
        return {};
    }
}

std::vector<std::string> read_names()
{
    std::vector<std::string> out;
    try
    {
        for (const auto& zone : std::chrono::get_tzdb().zones)
            if (zone.name().find('/') != std::string_view::npos && !zone.name().starts_with("Etc/"))
                out.emplace_back(zone.name());
    }
    catch (const std::runtime_error&)
    {
    }
    return out;
}

#endif

int system_offset_now()
{
    const std::time_t now = std::time(nullptr);
    std::tm           local{};
#ifdef _WIN32
    if (localtime_s(&local, &now) != 0)
        return 0;
#else
    if (!localtime_r(&now, &local))
        return 0;
#endif
    const double wall =
        static_cast<double>(days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday))
            * SECONDS_PER_DAY
        + local.tm_hour * 3600.0 + local.tm_min * 60.0 + local.tm_sec;
    return static_cast<int>(std::lround((wall - static_cast<double>(now)) / 60.0)) * 60;
}

std::string offset_text(int seconds, bool leading_zero)
{
    const int  a    = std::abs(seconds);
    const char sign = seconds < 0 ? '-' : '+';
    if (leading_zero)
        return std::format("{}{:02}:{:02}", sign, a / 3600, a / 60 % 60);
    std::string out = std::format("{}{}", sign, a / 3600);
    if (a % 3600 != 0)
        out += std::format(":{:02}", a / 60 % 60);
    if (a % 60 != 0)
        out += std::format(":{:02}", a % 60);
    return out;
}

}   // namespace

namespace
{
std::string& default_time_zone()
{
    static std::string name = "UTC";
    return name;
}
}   // namespace

void set_default_time_zone(std::string name)
{
    default_time_zone() = std::move(name);
}

void use_default_time_zone(Figure& fig)
{
    if (!fig.time_zone().empty()
        || std::ranges::any_of(fig.axes(),
                               [](const auto& ax)
                               { return ax && (ax->xaxis_datetime() || ax->yaxis_datetime()); }))
        return;
    const std::string& name = default_time_zone();
    fig.time_zone(name == "local" ? TimeZone::local_name() : name);
}

std::string utc_offset_label(int seconds)
{
    return seconds == 0 ? "UTC" : "UTC" + offset_text(seconds, false);
}

const TimeZone* TimeZone::load(const std::string& name)
{
    if (name == "UTC")
        return new TimeZone(0);
    if (const auto offset = fixed_offset(name))
        return new TimeZone(*offset);
    const auto raw = read_zone(name);
    if (!raw)
        return nullptr;
    auto* zone = new TimeZone(raw->first_offset);
    int   now  = raw->first_offset;
    for (const auto& [at, offset] : raw->changes)
    {
        if (offset == now || (!zone->changes_.empty() && at <= zone->changes_.back().at))
            continue;   // only its name changed, or out of order
        zone->changes_.push_back({at, offset});
        now = offset;
    }
    return zone;
}

const TimeZone* TimeZone::find(std::string_view name)
{
    // Never freed: axes keep plain pointers, and there are few.
    static std::mutex mutex;
    static auto&      known = *new std::map<std::string, const TimeZone*, std::less<>>();
    std::lock_guard   lock(mutex);
    if (const auto it = known.find(name); it != known.end())
        return it->second;
    const std::string key(name);
    return known.emplace(key, load(key)).first->second;
}

const TimeZone* TimeZone::of_figure(std::string_view name)
{
    if (name.empty())
        return nullptr;
    const TimeZone* zone = find(name);
    return zone ? zone : find("UTC");
}

std::string TimeZone::local_name()
{
    const std::string name = system_zone_name();
    if (name == "Etc/UTC" || name == "UTC0" || name == "Etc/UCT" || name == "Universal")
        return "UTC";
    if (!name.empty() && find(name))
        return name;
    const int offset = system_offset_now();
    return offset == 0 ? "UTC" : offset_text(offset, true);
}

const std::vector<std::string>& TimeZone::names()
{
    static const std::vector<std::string> NAMES = []
    {
        std::vector<std::string> out = read_names();
        std::ranges::sort(out);
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }();
    return NAMES;
}

size_t TimeZone::index_after(double t) const
{
    return static_cast<size_t>(std::upper_bound(changes_.begin(),
                                                changes_.end(),
                                                t,
                                                [](double value, const Change& c)
                                                { return value < c.at; })
                               - changes_.begin());
}

int TimeZone::offset(double t) const
{
    return std::isfinite(t) ? offset_before(index_after(t)) : first_offset_;
}

double TimeZone::from_wall(double wall) const
{
    if (!std::isfinite(wall))
        return wall;
    // Offsets are less than a day, so the changes near it are those around the
    // wall time read as UTC.
    for (size_t i = index_after(wall - 2.0 * SECONDS_PER_DAY);; ++i)
    {
        const double t = wall - offset_before(i);
        if (i >= changes_.size() || t < changes_[i].at)
            return i > 0 ? std::max(t, changes_[i - 1].at) : t;
    }
}

bool TimeZone::repeats(double t) const
{
    const size_t next = index_after(t);
    if (next > 0)
    {
        const Change& c    = changes_[next - 1];
        const int     back = offset_before(next - 1) - c.offset;
        if (back > 0 && t < c.at + back)
            return true;
    }
    if (next < changes_.size())
    {
        const Change& c    = changes_[next];
        const int     back = offset_before(next) - c.offset;
        if (back > 0 && t >= c.at - back)
            return true;
    }
    return false;
}

std::vector<double> TimeZone::changes(double lo, double hi) const
{
    std::vector<double> out;
    for (size_t i = index_after(lo); i < changes_.size() && changes_[i].at <= hi; ++i)
        out.push_back(changes_[i].at);
    return out;
}

std::string TimeZone::label(double lo, double hi) const
{
    std::vector<int> offsets{offset(lo)};
    for (double at : changes(lo, hi))
        if (std::ranges::find(offsets, offset(at)) == offsets.end())
            offsets.push_back(offset(at));
    std::string out = utc_offset_label(offsets.front());
    if (offsets.size() == 1)
        return out;
    if (offsets.size() == 2)
        return out + "/" + offset_text(offsets[1], false);
    // Many over the years: from the lowest to the highest.
    const auto [low, high] = std::ranges::minmax(offsets);
    return "UTC" + offset_text(low, false) + "\xE2\x80\xA6" + offset_text(high, false);
}

}   // namespace spectra
