#include "adapters/px4/logs/px4_log_helpers.hpp"

#include "core/label_layout.hpp"
#include "core/datetime_ticks.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <numeric>
#include <unordered_map>

namespace spectra::px4
{

double parameter_numeric_value(const ULogParameter& param) noexcept
{
    return param.is_float ? static_cast<double>(param.value_float)
                          : static_cast<double>(param.value_int);
}

const char* parameter_type_name(const ULogParameter& param) noexcept
{
    return param.is_float ? "float" : "int32";
}

namespace
{

// Three-way compare of two parameters on one column.
int compare_on(const ULogParameter& a, const ULogParameter& b, ParamSortColumn column)
{
    switch (column)
    {
        case ParamSortColumn::Name:
        {
            const int c = a.key.compare(b.key);
            return (c < 0) ? -1 : (c > 0 ? 1 : 0);
        }
        case ParamSortColumn::Type:
        {
            const std::string_view ta = parameter_type_name(a);
            const std::string_view tb = parameter_type_name(b);
            return (ta < tb) ? -1 : (tb < ta ? 1 : 0);
        }
        case ParamSortColumn::Value:
        {
            const double va = parameter_numeric_value(a);
            const double vb = parameter_numeric_value(b);
            return (va < vb) ? -1 : (vb < va ? 1 : 0);
        }
    }
    return 0;
}

}   // namespace

std::vector<size_t> sorted_parameter_indices(std::span<const ULogParameter> params,
                                             std::span<const ParamSortKey>  keys)
{
    std::vector<size_t> order(params.size());
    std::iota(order.begin(), order.end(), size_t{0});
    if (keys.empty())
        return order;

    std::stable_sort(order.begin(),
                     order.end(),
                     [&](size_t lhs, size_t rhs)
                     {
                         for (const auto& key : keys)
                         {
                             const int c = compare_on(params[lhs], params[rhs], key.column);
                             if (c != 0)
                                 return key.ascending ? (c < 0) : (c > 0);
                         }
                         return false;
                     });
    return order;
}

std::string stable_label(std::string_view display, std::string_view id)
{
    return std::format("{}###{}", display, id);
}

std::string live_channel_label(std::string_view channel, size_t field_count, double rate_hz)
{
    if (rate_hz < 0.0)
        return stable_label(std::format("{} ({} fields)", channel, field_count), channel);
    return stable_label(std::format("{} ({} fields, {:.1f} Hz)", channel, field_count, rate_hz),
                        channel);
}

std::string live_field_label(std::string_view field,
                             double           value,
                             std::string_view unit,
                             bool             whole)
{
    if (std::isnan(value))
        return stable_label(std::format("{} = n/a", field), field);
    return stable_label(
        std::format("{} = {:.{}f}{}{}", field, value, whole ? 0 : 4, unit.empty() ? "" : " ", unit),
        field);
}

namespace
{

bool contains_ignoring_case(std::string_view text, std::string_view part)
{
    const auto same = [](char a, char b)
    {
        return std::tolower(static_cast<unsigned char>(a))
               == std::tolower(static_cast<unsigned char>(b));
    };
    return std::search(text.begin(), text.end(), part.begin(), part.end(), same) != text.end();
}

// Every whitespace-separated word of `filter` occurs in `text` (QA S1-22).
bool contains_all_words(std::string_view text, std::string_view filter)
{
    const auto is_space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    size_t     i        = 0;
    while (i < filter.size())
    {
        while (i < filter.size() && is_space(filter[i]))
            ++i;
        size_t j = i;
        while (j < filter.size() && !is_space(filter[j]))
            ++j;
        if (j > i && !contains_ignoring_case(text, filter.substr(i, j - i)))
            return false;
        i = j;
    }
    return true;
}

}   // namespace

double topic_rate_hz(size_t samples, uint64_t first_us, uint64_t last_us) noexcept
{
    if (samples < 2 || last_us <= first_us)
        return 0.0;
    return static_cast<double>(samples - 1) * 1e6 / static_cast<double>(last_us - first_us);
}

std::string log_topic_label(std::string_view topic_key, size_t samples, double rate_hz)
{
    if (!(rate_hz > 0.0))
        return stable_label(std::format("{} ({})", topic_key, samples), topic_key);
    // Slow topics need the decimals: 0.04 Hz is one message in 25 seconds.
    const std::string rate =
        rate_hz < 1.0 ? std::format("{:.2f}", rate_hz) : std::format("{:.1f}", rate_hz);
    return stable_label(std::format("{} ({}, {} Hz)", topic_key, samples, rate), topic_key);
}

std::string log_field_type(const ULogReader&  reader,
                           const std::string& topic,
                           std::string_view   path)
{
    const ULogMessageFormat* fmt = reader.format(topic);
    if (!fmt)
        return {};
    const std::string_view name = path.substr(0, path.find_first_of("[."));
    for (const ULogField& f : fmt->fields)
    {
        if (f.name != name)
            continue;
        if (path.size() > name.size() && path[name.size()] == '.')
            return {};   // a field of a nested message: its type is in another format
        const std::string& t = f.base_type == ULogFieldType::Nested ? f.nested_type : f.type_str;
        return t.substr(0, t.find('['));
    }
    return {};
}

std::string log_field_summary(std::string_view        type,
                              std::span<const double> times,
                              std::span<const double> values,
                              std::string_view        unit)
{
    const size_t n    = std::min(times.size(), values.size());
    const double rate = n >= 2 && times[n - 1] > times[0]
                            ? static_cast<double>(n - 1) / (times[n - 1] - times[0])
                            : 0.0;
    std::string  text = std::format("{}, {} sample{}",
                                   type.empty() ? std::string_view("derived") : type,
                                   n,
                                   n == 1 ? "" : "s");
    if (rate > 0.0)
        text += rate < 1.0 ? std::format(", {:.2f} Hz", rate) : std::format(", {:.1f} Hz", rate);
    double lo  = 0.0;
    double hi  = 0.0;
    bool   any = false;
    for (size_t i = 0; i < n; ++i)
    {
        const double v = values[i];
        if (std::isnan(v))
            continue;
        lo  = any ? std::min(lo, v) : v;
        hi  = any ? std::max(hi, v) : v;
        any = true;
    }
    const std::string in = unit.empty() ? std::string() : std::format(" {}", unit);
    if (any)
        text += std::format("\nmin {:.6g}{}, max {:.6g}{}", lo, in, hi, in);
    return text;
}

TopicMatch match_topic(std::string_view             topic_key,
                       std::span<const std::string> fields,
                       std::string_view             filter)
{
    TopicMatch m;
    const bool whole = contains_all_words(topic_key, filter);
    for (size_t i = 0; i < fields.size(); ++i)
        if (whole || contains_all_words(std::format("{}.{}", topic_key, fields[i]), filter))
            m.fields.push_back(i);
    m.shown    = whole || !m.fields.empty();
    m.by_field = !whole && m.shown;
    return m;
}

LogSeverityTone log_severity_tone(uint8_t level) noexcept
{
    if (level >= '0' && level <= '3')
        return LogSeverityTone::Error;
    if (level == '4')
        return LogSeverityTone::Warning;
    if (level == '7')
        return LogSeverityTone::Muted;
    return LogSeverityTone::Normal;
}

std::pair<std::string_view, std::string_view> split_log_module(std::string_view message)
{
    const size_t end = message.starts_with('[') ? message.find(']') : std::string_view::npos;
    if (end == std::string_view::npos || end < 2)
        return {{}, message};
    const size_t text = message.find_first_not_of(" \t", end + 1);
    if (text == std::string_view::npos || message.find_first_of(" \t\r\n") < end)
        return {{}, message};
    return {message.substr(0, end + 1), message.substr(text)};
}

std::vector<size_t> visible_log_messages(std::span<const ULogLogMessage> messages,
                                         LogSeverityFilter               severity,
                                         std::string_view                text)
{
    uint8_t least = '7';   // highest level number shown
    switch (severity)
    {
        case LogSeverityFilter::All:
            break;
        case LogSeverityFilter::Info:
            least = '6';
            break;
        case LogSeverityFilter::Warning:
            least = '4';
            break;
        case LogSeverityFilter::Error:
            least = '3';
            break;
    }
    std::vector<size_t> rows;
    for (size_t i = 0; i < messages.size(); ++i)
    {
        const uint8_t level = messages[i].log_level;
        const bool    known = level >= '0' && level <= '7';
        if (known && level > least)
            continue;
        if (!text.empty() && !contains_ignoring_case(messages[i].message, text))
            continue;
        rows.push_back(i);
    }
    return rows;
}

Px4FieldDragPayload make_field_drag_payload(std::string_view topic,
                                            std::string_view field,
                                            int              array_idx,
                                            bool             live,
                                            uint8_t          multi_id,
                                            uint8_t          log_id)
{
    Px4FieldDragPayload p;
    const size_t        tn = std::min(topic.size(), sizeof(p.topic) - 1);
    const size_t        fn = std::min(field.size(), sizeof(p.field) - 1);
    std::copy_n(topic.data(), tn, p.topic);
    std::copy_n(field.data(), fn, p.field);
    p.array_idx = array_idx;
    p.live      = live;
    p.multi_id  = multi_id;
    p.log_id    = log_id;
    return p;
}

FieldKey parse_field_key(std::string_view key)
{
    const size_t open = key.find('[');
    if (open == std::string_view::npos)
        return {std::string(key), -1};
    const size_t close = key.find(']', open);
    int          idx   = -1;
    if (close != std::string_view::npos)
        std::from_chars(key.data() + open + 1, key.data() + close, idx);
    return {std::string(key.substr(0, open)), idx};
}

std::string fit_status_line(const std::vector<StatusItem>&                  items,
                            float                                           max_width,
                            const std::function<float(const std::string&)>& measure,
                            const std::string&                              separator)
{
    if (items.empty())
        return {};

    // Most important first; the display order breaks ties.
    std::vector<size_t> by_priority(items.size());
    std::iota(by_priority.begin(), by_priority.end(), size_t{0});
    std::stable_sort(by_priority.begin(),
                     by_priority.end(),
                     [&](size_t a, size_t b) { return items[a].priority < items[b].priority; });

    auto join = [&](const std::vector<char>& keep)
    {
        std::string line;
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (!keep[i])
                continue;
            if (!line.empty())
                line += separator;
            line += items[i].text;
        }
        return line;
    };

    std::vector<char> keep(items.size(), 0);
    keep[by_priority[0]] = 1;
    std::string line     = join(keep);
    if (measure(line) > max_width)
    {
        // Not even the first item fits: keep its start and end.
        return spectra::fit_label_middle(line,
                                         max_width,
                                         spectra::LabelFont::Label,
                                         [&](const std::string& t, spectra::LabelFont)
                                         { return measure(t); })
            .text;
    }
    for (size_t k = 1; k < by_priority.size(); ++k)
    {
        keep[by_priority[k]]  = 1;
        std::string candidate = join(keep);
        if (measure(candidate) > max_width)
            break;   // strict priority: nothing less important is shown instead
        line = std::move(candidate);
    }
    return line;
}

// ---------------------------------------------------------------------------
// Parameters table model
// ---------------------------------------------------------------------------

std::optional<double> parameter_default_value(const ULogParameterDefault& def) noexcept
{
    if (def.has_airframe)
        return def.is_float ? static_cast<double>(def.airframe_float)
                            : static_cast<double>(def.airframe_int);
    if (def.has_system)
        return def.is_float ? static_cast<double>(def.system_float)
                            : static_cast<double>(def.system_int);
    return std::nullopt;
}

std::vector<ParamRow> build_parameter_rows(std::span<const ULogParameter> initial,
                                           std::span<const ULogParameter> changes,
                                           const ParamDefaultLookup&      defaults,
                                           bool                           has_other_log,
                                           std::span<const ULogParameter> other_initial)
{
    struct Change
    {
        size_t   count{0};
        uint64_t first_us{0};
        double   last{0.0};
    };
    std::unordered_map<std::string, Change> changed;
    for (const auto& c : changes)
    {
        Change& e = changed[c.key];
        if (e.count++ == 0)
            e.first_us = c.timestamp_us;
        e.last = parameter_numeric_value(c);
    }

    std::unordered_map<std::string, double> other;
    if (has_other_log)
        for (const auto& p : other_initial)
            other[p.key] = parameter_numeric_value(p);

    std::unordered_map<std::string, bool> primary_keys;
    primary_keys.reserve(initial.size());

    std::vector<ParamRow> rows;
    rows.reserve(initial.size() + (has_other_log ? other_initial.size() : 0));
    for (size_t i = 0; i < initial.size(); ++i)
    {
        ParamRow row;
        row.index = i;
        row.param = initial[i];
        primary_keys.emplace(row.param.key, true);
        const double v  = parameter_numeric_value(row.param);
        row.final_value = v;

        if (defaults)
            if (const ULogParameterDefault* def = defaults(row.param.key))
                if (const auto dv = parameter_default_value(*def))
                {
                    row.has_default   = true;
                    row.default_value = *dv;
                    row.non_default   = (*dv != v);
                }

        if (const auto it = changed.find(row.param.key); it != changed.end())
        {
            row.changed         = true;
            row.change_count    = it->second.count;
            row.first_change_us = it->second.first_us;
            row.final_value     = it->second.last;
        }

        if (has_other_log)
        {
            if (const auto it = other.find(row.param.key); it != other.end())
            {
                row.has_other          = true;
                row.other_value        = it->second;
                row.differs_from_other = (it->second != v);
            }
            else
            {
                row.differs_from_other = true;
            }
        }
        rows.push_back(std::move(row));
    }

    // Outer-join A U B: include parameters present only in the comparison log.
    if (has_other_log)
    {
        for (const auto& op : other_initial)
        {
            if (primary_keys.find(op.key) != primary_keys.end())
                continue;
            ParamRow row;
            row.index              = rows.size();
            row.param              = op;
            row.missing_in_primary = true;
            row.has_other          = true;
            row.other_value        = parameter_numeric_value(op);
            row.differs_from_other = true;
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

namespace
{

bool contains_ci(std::string_view haystack, std::string_view needle)
{
    if (needle.empty())
        return true;
    auto lower = [](char c)
    { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    return std::search(haystack.begin(),
                       haystack.end(),
                       needle.begin(),
                       needle.end(),
                       [&](char a, char b) { return lower(a) == lower(b); })
           != haystack.end();
}

}   // namespace

bool parameter_row_visible(const ParamRow& row, const ParamFilter& filter)
{
    if (filter.non_default_only && !row.non_default)
        return false;
    if (filter.changed_only && !row.changed)
        return false;
    if (filter.differences_only && !row.differs_from_other)
        return false;
    return contains_ci(row.param.key, filter.text);
}

std::vector<size_t> filter_parameter_order(std::span<const ParamRow> rows,
                                           std::span<const size_t>   order,
                                           const ParamFilter&        filter)
{
    std::vector<size_t> out;
    out.reserve(order.size());
    for (const size_t idx : order)
        if (idx < rows.size() && parameter_row_visible(rows[idx], filter))
            out.push_back(idx);
    return out;
}

std::string parameter_value_text(double value, bool is_float)
{
    return is_float ? std::format("{:.7g}", value)
                    : std::format("{}", static_cast<long long>(std::llround(value)));
}

std::string px4_release_text(uint32_t v)
{
    if (v == 0)
        return {};
    std::string text = std::format("{}.{}.{}", v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF);
    // FIRMWARE_VERSION_TYPE of MAVLink: the release candidates end at 254, a release is 255.
    const uint32_t type = v & 0xFF;
    if (type < 64)
        text += " dev";
    else if (type < 128)
        text += std::format(" alpha {}", type - 64);
    else if (type < 192)
        text += std::format(" beta {}", type - 128);
    else if (type < 255)
        text += std::format(" rc {}", type - 192);
    return text;
}

std::string utc_text(int64_t utc_us)
{
    using namespace std::chrono;
    const sys_seconds       t   = floor<seconds>(sys_time<microseconds>(microseconds(utc_us)));
    const sys_days          day = floor<days>(t);
    const year_month_day    d(day);
    const hh_mm_ss<seconds> h(t - day);
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} UTC",
                       static_cast<int>(d.year()),
                       static_cast<unsigned>(d.month()),
                       static_cast<unsigned>(d.day()),
                       h.hours().count(),
                       h.minutes().count(),
                       h.seconds().count());
}

std::string info_value_text(const ULogInfoMessage& info)
{
    const auto* raw = std::get_if<std::string>(&info.value);
    if (raw && !info.type_str.starts_with("char"))
        return std::format("{} bytes", raw->size());
    return info.as_string();
}

std::string plot_time_text(double t, bool time_of_day)
{
    return time_of_day ? format_datetime_readout(t, 1e-3) : std::format("{:.3f} s", t);
}

std::string ruler_time_text(double t, bool time_of_day)
{
    std::string text = plot_time_text(t, time_of_day);
    if (const size_t at = text.find(".000"); at != std::string::npos)
        text.erase(at, 4);
    return text == "-0 s" ? "0 s" : text;
}

std::string parameter_change_text(const ParamRow& row, double time_offset_s, bool time_of_day)
{
    if (!row.changed)
        return {};
    std::string text;
    if (row.first_change_us == 0)
        text = "at log start";
    else
        text = plot_time_text(static_cast<double>(row.first_change_us) * 1e-6 - time_offset_s,
                              time_of_day);
    text += " -> " + parameter_value_text(row.final_value, row.param.is_float);
    if (row.change_count > 1)
        text += std::format(" ({} changes)", row.change_count);
    return text;
}

std::string format_qgc_params(std::span<const ULogParameter> params, std::string_view source)
{
    std::string out = "# Onboard parameters for Vehicle 1\n#\n";
    if (!source.empty())
        out += std::format("# Source: {}\n#\n", source);
    out += "# Vehicle-Id Component-Id Name Value Type\n";
    for (const auto& p : params)
    {
        if (p.is_float)
            out += std::format("1\t1\t{}\t{}\t9\n", p.key, p.value_float);
        else
            out += std::format("1\t1\t{}\t{}\t6\n", p.key, p.value_int);
    }
    return out;
}

}   // namespace spectra::px4
