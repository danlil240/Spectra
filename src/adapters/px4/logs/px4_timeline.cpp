#include "adapters/px4/logs/px4_timeline.hpp"

#include "adapters/px4/logs/px4_events.hpp"
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "io/logs/log_reader.hpp"
#include "io/logs/ulog_log_reader.hpp"

#include <spectra/color.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>

namespace spectra::px4
{

namespace
{

constexpr int kArmingStateArmed = 2;   // vehicle_status ARMING_STATE_ARMED

bool read_field(const logs::ULogLogReader& index,
                const char*                topic,
                const char*                path,
                logs::LogSeries&           out)
{
    const auto idx = index.find_field(topic, path);
    return idx && index.read(*idx, out) && out.time.size() == out.values.size();
}

void add_parameter_events(const ULogReader& reader, Px4Timeline& tl)
{
    size_t count = 0;
    for (const ULogParameter& p : reader.changed_parameters())
    {
        if (count++ >= kPx4TimelineMaxEventsPerKind)
            break;
        char value[48];
        if (p.is_float)
            std::snprintf(value, sizeof(value), "%g", static_cast<double>(p.value_float));
        else
            std::snprintf(value, sizeof(value), "%d", static_cast<int>(p.value_int));
        Px4Event ev;
        ev.t    = static_cast<double>(p.timestamp_us) * 1e-6;
        ev.t1   = ev.t;
        ev.kind = Px4EventKind::ParameterChange;
        ev.text = "Parameter " + p.key + " = " + value;
        tl.events.push_back(std::move(ev));
    }
}

// A flag of failsafe_flags that went up: from no to yes, or to a worse battery warning.
struct FlagRise
{
    double      t{0.0};
    std::string field;
    std::string name;   // "battery critical"
};

std::vector<FlagRise> failsafe_flag_rises(const logs::ULogLogReader& index)
{
    std::vector<FlagRise> out;
    logs::LogSeries       flag;
    for (const auto& f : index.fields())
    {
        // mode_req_...: which modes need what, not what is wrong.
        if (f.topic != "failsafe_flags" || f.path.starts_with("mode_req_")
            || !read_field(index, "failsafe_flags", f.path.c_str(), flag))
            continue;
        for (size_t i = 1; i < flag.values.size(); ++i)
            if (flag.values[i] > flag.values[i - 1])
                out.push_back({flag.time[i], f.path, px4_flag_name(f.path, flag.values[i])});
    }
    std::stable_sort(out.begin(),
                     out.end(),
                     [](const FlagRise& a, const FlagRise& b) { return a.t < b.t; });
    return out;
}

// What a failsafe at `t` was for: the flags that went up in the second before it, the last one
// first.  "battery critical, GCS connection lost"; empty when there is none.
std::string failsafe_reason(const std::vector<FlagRise>& rises, double t)
{
    constexpr double kBefore = 1.0;   // seconds
    constexpr size_t kNames  = 3;

    std::vector<const FlagRise*> found;
    for (auto it = rises.rbegin(); it != rises.rend() && it->t >= t - kBefore; ++it)
        if (it->t <= t
            && std::none_of(found.begin(),
                            found.end(),
                            [&](const FlagRise* f) { return f->field == it->field; }))
            found.push_back(&*it);
    std::string out;
    for (size_t i = 0; i < std::min(found.size(), kNames); ++i)
        out += (i > 0 ? ", " : "") + found[i]->name;
    if (found.size() > kNames)
        out += " and " + std::to_string(found.size() - kNames) + " more";
    return out;
}

// The cause PX4 itself gives for a failsafe at `t`: "Critical battery level" of the message
// "[failsafe] Critical battery level: switching to RTL in 5 seconds".  Empty when it gives none.
std::string stated_failsafe_cause(const std::vector<ULogLogMessage>& messages, double t)
{
    constexpr double kBefore = 1.0;   // seconds; the status may be logged later than the message
    constexpr double kAfter  = 0.1;

    std::string out;
    double      best = -1.0;
    for (const ULogLogMessage& m : messages)
    {
        const double at = static_cast<double>(m.timestamp_us) * 1e-6;
        if (at < t - kBefore || at > t + kAfter || at < best)
            continue;
        const std::string_view text  = split_log_module(m.message).second;
        const size_t           colon = text.find(": ");
        // "Failsafe activated: switching to Hold" has no cause.
        if (colon == text.npos || text.starts_with("Failsafe")
            || text.substr(colon).find("switching to ") == text.npos)
            continue;
        out  = text.substr(0, colon);
        best = at;
    }
    return out;
}

void add_message_events(const ULogReader&                  reader,
                        const std::vector<ULogLogMessage>& messages,
                        const std::vector<FlagRise>&       flags,
                        Px4Timeline&                       tl)
{
    // PX4 logs events from before the log too: they are not on its plots.
    constexpr uint64_t kBeforeStartUs = 1'000'000;
    const uint64_t     start          = reader.metadata().start_time_us;

    std::vector<Px4Event> all;
    for (const ULogLogMessage& m : messages)
    {
        // The level is the ASCII digit '0' (emergency) .. '7' (debug).
        const int level = m.log_level >= '0' ? m.log_level - '0' : m.log_level;
        if (level > kPx4MessageMaxLevel || m.timestamp_us + kBeforeStartUs < start)
            continue;
        Px4Event ev;
        ev.t     = static_cast<double>(m.timestamp_us) * 1e-6;
        ev.t1    = ev.t;
        ev.kind  = Px4EventKind::Message;
        ev.text  = px4_message_event_text(m.level_name(), m.message);
        ev.level = level;
        if (m.message.find("Failsafe activated") != std::string::npos)
            if (const std::string why = failsafe_reason(flags, ev.t); !why.empty())
                ev.text += " (" + why + ")";
        all.push_back(std::move(ev));
    }
    for (Px4Event& ev : px4_select_message_events(all))
        tl.events.push_back(std::move(ev));
}

void add_mode_spans(const logs::LogSeries& nav, double log_end, Px4Timeline& tl)
{
    for (size_t i = 0; i < nav.time.size(); ++i)
    {
        const int state = static_cast<int>(std::lround(nav.values[i]));
        if (!tl.spans.empty() && tl.spans.back().nav_state == state)
            continue;   // same mode: the open span just goes on
        if (!tl.spans.empty())
            tl.spans.back().t1 = nav.time[i];
        Px4ModeSpan span;
        span.t0        = nav.time[i];
        span.t1        = nav.time[i];
        span.nav_state = state;
        span.name      = px4_nav_state_name(state);
        tl.spans.push_back(std::move(span));
    }
    if (!tl.spans.empty())
        tl.spans.back().t1 = std::max(log_end, tl.spans.back().t0);
}

void add_edge_events(const logs::LogSeries& s,
                     bool (*is_on)(double),
                     Px4EventKind on_kind,
                     Px4EventKind off_kind,
                     const char*  on_text,
                     const char*  off_text,
                     Px4Timeline& tl)
{
    // The first sample only reports a state that is already "on"; later
    // samples report every change.
    bool known = false;
    bool prev  = false;
    for (size_t i = 0; i < s.time.size(); ++i)
    {
        const bool on = is_on(s.values[i]);
        if ((known && on != prev) || (!known && on))
        {
            Px4Event ev;
            ev.t    = s.time[i];
            ev.t1   = ev.t;
            ev.kind = on ? on_kind : off_kind;
            ev.text = on ? on_text : off_text;
            tl.events.push_back(std::move(ev));
        }
        known = true;
        prev  = on;
    }
}

bool is_armed(double v)
{
    return std::lround(v) == kArmingStateArmed;
}

bool is_set(double v)
{
    return v != 0.0;
}

}   // namespace

std::string px4_nav_state_name(int nav_state)
{
    switch (nav_state)
    {
        case 0:
            return "Manual";
        case 1:
            return "Altitude";
        case 2:
            return "Position";
        case 3:
            return "Mission";
        case 4:
            return "Hold";
        case 5:
            return "Return";
        case 6:
            return "Position Slow";
        case 10:
            return "Acro";
        case 12:
            return "Descend";
        case 13:
            return "Termination";
        case 14:
            return "Offboard";
        case 15:
            return "Stabilized";
        case 17:
            return "Takeoff";
        case 18:
            return "Land";
        case 19:
            return "Follow Target";
        case 20:
            return "Precision Land";
        case 21:
            return "Orbit";
        case 22:
            return "VTOL Takeoff";
        case 23:
        case 24:
        case 25:
        case 26:
        case 27:
        case 28:
        case 29:
        case 30:   // modes of an external component, numbered from 1
            return "External " + std::to_string(nav_state - 22);
        default:
            return "mode " + std::to_string(nav_state);
    }
}

std::string px4_flag_name(std::string_view field, double value)
{
    if (field == "battery_warning")
        switch (static_cast<int>(value))
        {
            case 1:
                return "battery low";
            case 2:
                return "battery critical";
            case 3:
                return "battery emergency";
            default:
                return "battery warning";
        }
    if (field.starts_with("fd_"))   // of the failure detector
        field.remove_prefix(3);
    // "gcs_connection_lost" is "GCS connection lost".
    std::string out;
    while (!field.empty())
    {
        const size_t end = std::min(field.find('_'), field.size());
        std::string  word(field.substr(0, end));
        field.remove_prefix(std::min(end + 1, field.size()));
        for (const std::string_view name : {"gcs", "esc", "vtol", "gps", "pdop", "rc", "imu"})
            if (word == name)
                for (char& c : word)
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        out += (out.empty() || word.empty() ? "" : " ") + word;
    }
    return out;
}

int px4_mode_color_slot(int nav_state)
{
    const int n = static_cast<int>(palette::default_cycle_size);
    return ((nav_state % n) + n) % n;
}

std::string px4_message_event_text(std::string_view level, std::string_view message)
{
    // Blanks (tabs, line breaks) collapse to one space between words, other
    // control characters (NUL padding, escape) are dropped, both ends trimmed.
    std::string text;
    text.reserve(message.size());
    bool blank = false;
    for (const char ch : message)
    {
        const auto u = static_cast<unsigned char>(ch);
        if (ch == ' ' || (u >= '\t' && u <= '\r'))
        {
            blank = !text.empty();
            continue;
        }
        if (u < 0x20 || u == 0x7f)
            continue;
        if (blank)
            text += ' ';
        blank = false;
        text += ch;
    }
    if (text.empty())
        return std::string(level);
    // PX4 prefixes some messages with their level already ("WARN  [ekf2] ...").
    const auto same_char = [](char a, char b)
    {
        return std::toupper(static_cast<unsigned char>(a))
               == std::toupper(static_cast<unsigned char>(b));
    };
    if (!level.empty() && text.size() > level.size()
        && std::equal(level.begin(), level.end(), text.begin(), same_char)
        && (text[level.size()] == ' ' || text[level.size()] == ':'))
    {
        const auto rest = text.find_first_not_of(" :", level.size());
        if (rest != std::string::npos)
            text.erase(0, rest);
    }
    return std::string(level) + ": " + text;
}

int px4_event_color_slot(Px4EventKind kind)
{
    switch (kind)
    {
        case Px4EventKind::Armed:
            return 3;
        case Px4EventKind::Disarmed:
            return 1;
        case Px4EventKind::FailsafeOn:
            return 5;
        case Px4EventKind::FailsafeOff:
            return 7;
        case Px4EventKind::ParameterChange:
            return 4;
        case Px4EventKind::Message:
            return 2;
    }
    return 0;
}

namespace
{
// `text` with one '#' for each number.
std::string without_numbers(const std::string& text)
{
    std::string out;
    for (const char c : text)
    {
        if (c < '0' || c > '9')
            out += c;
        else if (out.empty() || out.back() != '#')
            out += '#';
    }
    return out;
}
}   // namespace

std::vector<Px4Event> px4_select_message_events(const std::vector<Px4Event>& messages,
                                                size_t                       max_count)
{
    // Merge runs of identical consecutive messages (same level and text), and the warnings
    // that say the same with other numbers wherever they are.
    std::vector<Px4Event>                   merged;
    std::vector<size_t>                     counts;
    std::vector<size_t>                     base_text_len;
    std::unordered_map<std::string, size_t> warnings;   // text without its numbers: where it is
    for (const Px4Event& m : messages)
    {
        if (m.level > kPx4MessageMaxLevel)
            continue;
        if (m.level == kPx4MessageMaxLevel)
        {
            const auto [at, first] = warnings.try_emplace(without_numbers(m.text), merged.size());
            if (!first)
            {
                ++counts[at->second];
                continue;
            }
        }
        else if (!merged.empty() && merged.back().level == m.level
                 && merged.back().text.compare(0, base_text_len.back(), m.text) == 0
                 && base_text_len.back() == m.text.size())
        {
            ++counts.back();
            continue;
        }
        merged.push_back(m);
        counts.push_back(1);
        base_text_len.push_back(m.text.size());
    }
    for (size_t i = 0; i < merged.size(); ++i)
        if (counts[i] > 1)
            merged[i].text += " (x" + std::to_string(counts[i]) + ")";

    if (merged.size() > max_count)
    {
        // Most severe first, then earliest (the input is ordered by t).
        std::stable_sort(merged.begin(),
                         merged.end(),
                         [](const Px4Event& a, const Px4Event& b) { return a.level < b.level; });
        merged.resize(max_count);
        std::stable_sort(merged.begin(),
                         merged.end(),
                         [](const Px4Event& a, const Px4Event& b) { return a.t < b.t; });
    }
    return merged;
}

std::vector<Px4Dropout> px4_dropouts(const ULogReader& reader)
{
    std::vector<Px4Dropout> out;
    for (const auto& d : reader.dropouts())
    {
        if (d.duration_ms == 0)
            continue;
        const double t0 = static_cast<double>(d.timestamp_us) * 1e-6;
        out.push_back({t0, t0 + static_cast<double>(d.duration_ms) * 1e-3});
    }
    std::stable_sort(out.begin(),
                     out.end(),
                     [](const Px4Dropout& a, const Px4Dropout& b) { return a.t0 < b.t0; });
    return out;
}

std::vector<Px4Dropout> px4_select_dropouts(const std::vector<Px4Dropout>& all, size_t max_count)
{
    std::vector<Px4Dropout> out;
    for (const Px4Dropout& d : all)
    {
        if (!out.empty() && d.t0 - out.back().t1 < 0.1)
            out.back().t1 = std::max(out.back().t1, d.t1);
        else
            out.push_back(d);
    }
    if (out.size() > max_count)
    {
        std::stable_sort(out.begin(),
                         out.end(),
                         [](const Px4Dropout& a, const Px4Dropout& b)
                         { return a.t1 - a.t0 > b.t1 - b.t0; });
        out.resize(max_count);
        std::sort(out.begin(),
                  out.end(),
                  [](const Px4Dropout& a, const Px4Dropout& b) { return a.t0 < b.t0; });
    }
    return out;
}

std::vector<size_t> px4_line_breaks(std::span<const double>        t,
                                    const std::vector<Px4Dropout>& dropouts)
{
    constexpr double kGapFactor = 5.0;
    constexpr double kMinGapS   = 0.5;
    constexpr size_t kMinSteps  = 8;   // fewer say nothing about the rate

    std::vector<double> steps;
    steps.reserve(t.size());
    for (size_t i = 1; i < t.size(); ++i)
        if (t[i] > t[i - 1])
            steps.push_back(t[i] - t[i - 1]);
    std::vector<size_t> out;
    if (steps.empty())
        return out;
    const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
    std::nth_element(steps.begin(), mid, steps.end());
    const double usual = *mid;
    const auto   uneven =
        std::count_if(steps.begin(), steps.end(), [&](double s) { return s > 2.0 * usual; });
    const bool steady =
        steps.size() >= kMinSteps && static_cast<size_t>(uneven) * 10 <= steps.size();

    size_t next = 0;   // the first dropout that ends after the sample before
    for (size_t i = 1; i < t.size(); ++i)
    {
        const double from = t[i - 1];
        const double step = t[i] - from;
        if (!(step > 2.0 * usual))
            continue;
        if (steady && step > std::max(kMinGapS, kGapFactor * usual))
        {
            out.push_back(i);
            continue;
        }
        while (next < dropouts.size() && dropouts[next].t1 <= from)
            ++next;
        double lost = 0.0;
        for (size_t d = next; d < dropouts.size() && dropouts[d].t0 < t[i]; ++d)
            lost += std::max(0.0, std::min(dropouts[d].t1, t[i]) - std::max(dropouts[d].t0, from));
        if (lost >= 0.5 * step)
            out.push_back(i);
    }
    return out;
}

void px4_break_at_gaps(std::vector<double>&           t,
                       std::vector<double>&           v,
                       const std::vector<Px4Dropout>& dropouts)
{
    if (t.size() != v.size())
        return;
    const std::vector<size_t> breaks = px4_line_breaks(t, dropouts);
    if (breaks.empty())
        return;
    std::vector<double> bt;
    std::vector<double> bv;
    bt.reserve(t.size() + breaks.size());
    bv.reserve(t.size() + breaks.size());
    size_t from = 0;
    for (const size_t i : breaks)
    {
        const auto a = static_cast<std::ptrdiff_t>(from);
        const auto b = static_cast<std::ptrdiff_t>(i);
        bt.insert(bt.end(), t.begin() + a, t.begin() + b);
        bv.insert(bv.end(), v.begin() + a, v.begin() + b);
        bt.push_back(0.5 * (t[i - 1] + t[i]));
        bv.push_back(std::numeric_limits<double>::quiet_NaN());
        from = i;
    }
    bt.insert(bt.end(), t.begin() + static_cast<std::ptrdiff_t>(from), t.end());
    bv.insert(bv.end(), v.begin() + static_cast<std::ptrdiff_t>(from), v.end());
    t = std::move(bt);
    v = std::move(bv);
}

Px4BandExtent px4_band_extent(double y_lo, double y_hi)
{
    if (!std::isfinite(y_lo) || !std::isfinite(y_hi))
    {
        y_lo = 0.0;
        y_hi = 1.0;
    }
    if (y_hi < y_lo)
        std::swap(y_lo, y_hi);
    double span = y_hi - y_lo;
    if (!(span > 0.0))
        span = std::max(1.0, std::fabs(y_lo));
    return {static_cast<float>(y_lo - span), static_cast<float>(y_hi + span)};
}

Px4BandRect px4_band_rect(double t0, double t1, double y_lo, double y_hi)
{
    if (t1 < t0)
        std::swap(t0, t1);
    const Px4BandExtent e = px4_band_extent(y_lo, y_hi);
    return {{static_cast<float>(t0), static_cast<float>(t1)},
            {e.lower, e.lower},
            {e.upper, e.upper}};
}

bool px4_band_needs_update(double cur_lo, double cur_hi, double y_lo, double y_hi)
{
    if (!std::isfinite(y_lo) || !std::isfinite(y_hi))
        return false;
    if (y_hi < y_lo)
        std::swap(y_lo, y_hi);
    if (!(cur_lo <= y_lo && cur_hi >= y_hi))
        return true;   // the view left the band
    const double span = y_hi - y_lo;
    return span > 0.0 && (cur_hi - cur_lo) > 8.0 * span;   // zoomed in a lot
}

std::vector<std::optional<Px4XRange>> px4_shared_x_ranges(const std::vector<Px4SubplotX>& subplots)
{
    std::vector<std::optional<Px4XRange>> out(subplots.size());

    std::optional<Px4XRange> anchor;
    for (const Px4SubplotX& sp : subplots)
        if (sp.has_data && !sp.fitted)
        {
            anchor = Px4XRange{sp.lo, sp.hi};
            break;
        }
    const bool any_primary =
        std::any_of(subplots.begin(),
                    subplots.end(),
                    [](const Px4SubplotX& sp) { return sp.has_data && sp.fitted && sp.primary; });
    if (!anchor)
    {
        for (const Px4SubplotX& sp : subplots)
        {
            if (!sp.has_data || !sp.fitted || (any_primary && !sp.primary))
                continue;
            if (!anchor)
                anchor = Px4XRange{sp.lo, sp.hi};
            else
            {
                anchor->lo = std::min(anchor->lo, sp.lo);
                anchor->hi = std::max(anchor->hi, sp.hi);
            }
        }
    }
    if (!anchor)
        return out;

    for (size_t i = 0; i < subplots.size(); ++i)
    {
        const Px4SubplotX& sp = subplots[i];
        if (sp.has_data && !sp.fitted)
            continue;
        if (sp.lo != anchor->lo || sp.hi != anchor->hi)
            out[i] = *anchor;
    }
    return out;
}

std::optional<Px4TimeSpan> px4_log_time_span(const ULogReader& reader)
{
    if (!reader.is_open())
        return std::nullopt;
    bool     any   = false;
    uint64_t first = UINT64_MAX;
    uint64_t last  = 0;
    for (const auto& [name, series] : reader.all_data())
    {
        const size_t n = series.rows.size();
        if (n == 0)
            continue;
        size_t i = 0;
        while (i + 1 < n && series.rows[i].timestamp_us == 0)
            ++i;
        const uint64_t t0 = series.rows[i].timestamp_us;
        const uint64_t t1 = series.rows[n - 1].timestamp_us;
        if (t1 == 0)
            continue;
        any   = true;
        first = std::min(first, t0);
        last  = std::max(last, t1);
    }
    if (!any)
        return std::nullopt;
    // PX4 starts a log with the last value of its slow topics, under their old timestamps.  The
    // header holds the time logging started (see ULogReader::open).
    const uint64_t started = reader.metadata().timestamp_us;
    if (started > first && started <= last)
        first = started;
    return Px4TimeSpan{static_cast<double>(first) * 1e-6, static_cast<double>(last) * 1e-6};
}

Px4Timeline build_px4_timeline(const ULogReader& reader)
{
    Px4Timeline tl;
    if (!reader.is_open())
        return tl;

    logs::ULogLogReader index;
    index.attach(reader);

    logs::LogSeries series;
    if (read_field(index, "vehicle_status", "nav_state", series))
        add_mode_spans(series, reader.metadata().end_time_sec(), tl);
    if (read_field(index, "vehicle_status", "arming_state", series))
        add_edge_events(series,
                        is_armed,
                        Px4EventKind::Armed,
                        Px4EventKind::Disarmed,
                        "Armed",
                        "Disarmed",
                        tl);
    if (read_field(index, "vehicle_status", "failsafe", series))
        add_edge_events(series,
                        is_set,
                        Px4EventKind::FailsafeOn,
                        Px4EventKind::FailsafeOff,
                        "Failsafe on",
                        "Failsafe off",
                        tl);

    // What PX4 says is sure; a flag that went up just before is only likely.
    const std::vector<ULogLogMessage> messages = px4_messages(reader).lines;
    const std::vector<FlagRise>       flags    = failsafe_flag_rises(index);
    for (Px4Event& ev : tl.events)
    {
        if (ev.kind != Px4EventKind::FailsafeOn)
            continue;
        std::string why = stated_failsafe_cause(messages, ev.t);
        if (why.empty())
            why = failsafe_reason(flags, ev.t);
        if (!why.empty())
            ev.text += ": " + why;
    }

    add_parameter_events(reader, tl);
    add_message_events(reader, messages, flags, tl);
    tl.dropouts = px4_select_dropouts(px4_dropouts(reader));

    std::stable_sort(tl.events.begin(),
                     tl.events.end(),
                     [](const Px4Event& a, const Px4Event& b) { return a.t < b.t; });
    return tl;
}

namespace
{

constexpr int64_t kUsPerDay = 86400ll * 1000000ll;

const ULogField* find_scalar_field(const ULogMessageFormat& fmt, const char* name)
{
    for (const ULogField& f : fmt.fields)
        if (f.name == name && f.array_size == 1)
            return &f;
    return nullptr;
}

struct UtcSample
{
    int64_t boot_us;
    int64_t utc_us;
};

// The first sample of `topic` that carries a UTC time.
std::optional<UtcSample> utc_sample_of(const ULogReader& reader,
                                       const char*       topic,
                                       uint8_t           instance)
{
    const ULogTimeSeries* ts = reader.data_for(topic, instance);
    if (!ts || !ts->format)
        return std::nullopt;
    const ULogField* utc = find_scalar_field(*ts->format, "time_utc_usec");
    if (!utc || utc->base_type != ULogFieldType::UInt64)
        return std::nullopt;
    const ULogField* fix = find_scalar_field(*ts->format, "fix_type");

    for (size_t i = 0; i < ts->rows.size(); ++i)
    {
        const ULogDataRow row    = ts->rows[i];
        const uint64_t    utc_us = row.field_at<uint64_t>(utc->offset);
        if (utc_us == 0)
            continue;
        if (fix && fix->base_type == ULogFieldType::UInt8 && row.field_at<uint8_t>(fix->offset) < 2)
            continue;
        return UtcSample{static_cast<int64_t>(row.timestamp_us), static_cast<int64_t>(utc_us)};
    }
    return std::nullopt;
}

// The same from the first instance that has one: the fix can come from the second receiver.
std::optional<UtcSample> utc_sample_of(const ULogReader& reader, const char* topic)
{
    std::vector<uint8_t> instances;
    for (const auto& [key, series] : reader.all_data())
        if (series.message_name == topic)
            instances.push_back(series.multi_id);
    std::sort(instances.begin(), instances.end());
    for (const uint8_t instance : instances)
        if (const auto sample = utc_sample_of(reader, topic, instance))
            return sample;
    return std::nullopt;
}

std::optional<UtcSample> utc_sample(const ULogReader& reader)
{
    if (!reader.is_open())
        return std::nullopt;
    if (const auto sample = utc_sample_of(reader, "vehicle_gps_position"))
        return sample;
    return utc_sample_of(reader, "sensor_gps");
}

}   // namespace

std::optional<double> origin_offset_s(const ULogReader&  reader,
                                      const Px4Timeline& timeline,
                                      TimeOrigin         origin)
{
    switch (origin)
    {
        case TimeOrigin::Boot:
            return 0.0;
        case TimeOrigin::LogStart:
            if (!reader.is_open())
                return std::nullopt;
            return reader.metadata().start_time_sec();
        case TimeOrigin::Arming:
            for (const Px4Event& ev : timeline.events)
                if (ev.kind == Px4EventKind::Armed)
                    return ev.t;
            return std::nullopt;
        case TimeOrigin::Utc:
            // Boot seconds minus UTC seconds of day.
            if (const auto s = utc_sample(reader))
                return static_cast<double>(s->boot_us - s->utc_us % kUsPerDay) * 1e-6;
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<int64_t> utc_at_us(const ULogReader& reader, double boot_s)
{
    const auto s = utc_sample(reader);
    if (!s)
        return std::nullopt;
    return s->utc_us + (static_cast<int64_t>(std::llround(boot_s * 1e6)) - s->boot_us);
}

const char* time_origin_name(TimeOrigin origin)
{
    switch (origin)
    {
        case TimeOrigin::Boot:
            return "Boot";
        case TimeOrigin::LogStart:
            return "Log start";
        case TimeOrigin::Arming:
            return "Arming";
        case TimeOrigin::Utc:
            return "UTC";
    }
    return "Boot";
}

const char* time_origin_axis_label(TimeOrigin origin)
{
    switch (origin)
    {
        case TimeOrigin::Boot:
            return "Time since boot (s)";
        case TimeOrigin::LogStart:
            return "Time since log start (s)";
        case TimeOrigin::Arming:
            return "Time since arming (s)";
        case TimeOrigin::Utc:
            return "UTC time of day";
    }
    return "Time since boot (s)";
}

const char* time_origin_key(TimeOrigin origin)
{
    switch (origin)
    {
        case TimeOrigin::Boot:
            return "boot";
        case TimeOrigin::LogStart:
            return "log_start";
        case TimeOrigin::Arming:
            return "arming";
        case TimeOrigin::Utc:
            return "utc";
    }
    return "boot";
}

TimeOrigin time_origin_from_key(const std::string& key)
{
    for (const TimeOrigin o : {TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
        if (key == time_origin_key(o))
            return o;
    return TimeOrigin::Boot;
}

}   // namespace spectra::px4
