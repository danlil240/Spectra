#include "adapters/px4/logs/px4_events.hpp"

#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/logs/xz_decoder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <type_traits>
#include <utility>
#include <variant>

namespace spectra::px4
{

namespace
{

using json = nlohmann::json;

// The dictionaries of today are 0.16 MB.
constexpr size_t kMaxDictionaryBytes = size_t{8} << 20;
// PX4 writes a text and its event one after the other, mostly within 1 ms.
constexpr uint64_t kSameMomentUs = 20'000;
// Levels above debug: reports for the ground station, not for people.
constexpr int kLastLevel = 7;

const json* member(const json& object, const char* key)
{
    if (!object.is_object())
        return nullptr;
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}

std::string text_of(const json& object, const char* key)
{
    const json* v = member(object, key);
    return v && v->is_string() ? v->get<std::string>() : std::string();
}

std::optional<uint64_t> whole_number(const std::string& text)
{
    if (text.empty() || text.size() > 19
        || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return std::nullopt;
    return std::strtoull(text.c_str(), nullptr, 10);
}

// ─── Arguments ───────────────────────────────────────────────────────────

struct Value
{
    enum class Kind
    {
        Signed,
        Unsigned,
        Real,
        Text
    };
    Kind        kind{Kind::Text};
    int64_t     i{0};
    uint64_t    u{0};
    double      d{0.0};
    std::string text{"?"};   // also what stands for a value that is not there
};

template <typename T>
bool take(std::span<const uint8_t>& bytes, T& out)
{
    if (bytes.size() < sizeof(T))
        return false;
    std::memcpy(&out, bytes.data(), sizeof(T));
    bytes = bytes.subspan(sizeof(T));
    return true;
}

template <typename T>
bool take_number(std::span<const uint8_t>& bytes, Value& out)
{
    T v{};
    if (!take(bytes, v))
        return false;
    if constexpr (std::is_floating_point_v<T>)
    {
        out.kind = Value::Kind::Real;
        out.d    = static_cast<double>(v);
    }
    else if constexpr (std::is_signed_v<T>)
    {
        out.kind = Value::Kind::Signed;
        out.i    = v;
    }
    else
    {
        out.kind = Value::Kind::Unsigned;
        out.u    = v;
    }
    return true;
}

// Takes a value of `type` off `bytes`.  False for an unknown type, or too few bytes.
bool take_value(std::string_view type, std::span<const uint8_t>& bytes, Value& out)
{
    if (type == "uint8_t")
        return take_number<uint8_t>(bytes, out);
    if (type == "int8_t")
        return take_number<int8_t>(bytes, out);
    if (type == "uint16_t")
        return take_number<uint16_t>(bytes, out);
    if (type == "int16_t")
        return take_number<int16_t>(bytes, out);
    if (type == "uint32_t")
        return take_number<uint32_t>(bytes, out);
    if (type == "int32_t")
        return take_number<int32_t>(bytes, out);
    if (type == "uint64_t")
        return take_number<uint64_t>(bytes, out);
    if (type == "int64_t")
        return take_number<int64_t>(bytes, out);
    if (type == "float")
        return take_number<float>(bytes, out);
    return false;
}

// ─── Texts ───────────────────────────────────────────────────────────────

std::string unit_text(std::string_view unit)
{
    if (unit.empty())
        return {};
    if (unit == "m" || unit == "m_v")   // horizontal, vertical
        return " m";
    if (unit == "m^2")
        return " m\xC2\xB2";
    if (unit == "C")
        return " \xC2\xB0"
               "C";
    return " " + std::string(unit);
}

// `spec` is what follows the number of the argument: ":.1m/s", "m_v" or nothing.
std::string value_text(const Value& value, std::string_view spec)
{
    int decimals = -1;
    if (spec.size() >= 3 && spec.starts_with(":.") && spec[2] >= '0' && spec[2] <= '9')
    {
        decimals = spec[2] - '0';
        spec.remove_prefix(3);
    }
    switch (value.kind)
    {
        case Value::Kind::Signed:
            return std::to_string(value.i) + unit_text(spec);
        case Value::Kind::Unsigned:
            return std::to_string(value.u) + unit_text(spec);
        case Value::Kind::Real:
            return (decimals < 0 ? std::format("{:g}", value.d)
                                 : std::format("{:.{}f}", value.d, decimals))
                   + unit_text(spec);
        case Value::Kind::Text:
            break;
    }
    return value.text;
}

// The message with its values, as one line: "RTL: start return at {1m_v}".  Tags such as
// <param>NAME</param> go, what is between them stays; \< is a <.
std::string fill_in(std::string_view message, const std::vector<Value>& values)
{
    std::string out;
    for (size_t i = 0; i < message.size(); ++i)
    {
        const char c = message[i];
        if (c == '\\' && i + 1 < message.size())
        {
            out += message[++i] == 'n' ? ' ' : message[i];
            continue;
        }
        if (c == '<')
        {
            const size_t end  = message.find('>', i);
            const auto   name = message.substr(i + 1, end == message.npos ? 0 : end - i - 1);
            const auto   tag  = name.starts_with('/') ? name.substr(1) : name;
            if (tag == "param" || tag == "a" || tag.starts_with("a ") || tag.starts_with("profile"))
            {
                i = end;
                continue;
            }
        }
        if (c == '{')
        {
            size_t at     = i + 1;
            size_t number = 0;
            while (at < message.size() && at < i + 4 && message[at] >= '0' && message[at] <= '9')
                number = number * 10 + static_cast<size_t>(message[at++] - '0');
            const size_t end = message.find('}', at);
            if (number > 0 && end != message.npos)
            {
                out += value_text(number <= values.size() ? values[number - 1] : Value{},
                                  message.substr(at, end - at));
                i = end;
                continue;
            }
        }
        out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    // An enum value can have an empty text.
    std::string line;
    for (const char c : out)
        if (c != ' ' || (!line.empty() && line.back() != ' '))
            line += c;
    while (!line.empty() && line.back() == ' ')
        line.pop_back();
    return line;
}

std::string lower(std::string_view text)
{
    std::string out(text);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// What a text message says, to compare it with an event: "[health_and_arming_checks] Preflight
// Fail: low battery\t" is "low battery".
std::string bare_text(std::string_view message)
{
    std::string_view           text   = split_log_module(message).second;
    constexpr std::string_view PREFIX = "Preflight Fail: ";
    if (text.starts_with(PREFIX))
        text.remove_prefix(PREFIX.size());
    const auto end = text.find_last_not_of(" \t\r\n");
    return lower(text.substr(0, end == text.npos ? 0 : end + 1));
}

// ─── The topic ───────────────────────────────────────────────────────────

const ULogField* find_field(const ULogTimeSeries& series, const char* name)
{
    if (series.format)
        for (const ULogField& f : series.format->fields)
            if (f.name == name)
                return &f;
    return nullptr;
}

struct LoggedEvent
{
    uint64_t    t_us{0};
    int         level{0};   // 0 emergency .. 7 debug
    std::string text;
    std::string module;   // "[failsafe]"
    bool        check{false};
    bool        known{false};
    bool        listed{true};
    bool        replaces{false};   // a text message that ended in a tab
};

// vehicle_status.nav_state over time.
class FlightModes
{
   public:
    explicit FlightModes(const ULogReader& reader)
    {
        const ULogTimeSeries* status = reader.data_for("vehicle_status");
        const ULogField*      mode   = status ? find_field(*status, "nav_state") : nullptr;
        if (!mode || mode->base_type != ULogFieldType::UInt8)
            return;
        for (const ULogDataRow row : status->rows)
        {
            const auto state = row.field_at<uint8_t>(mode->offset);
            if (changes_.empty() || changes_.back().second != state)
                changes_.emplace_back(row.timestamp_us, state);
        }
    }

    // Whether a check for `modes` matters in the mode flown at `t_us`; before the first one
    // known, in that.  One for no mode is about the vehicle.  Without a known mode every check
    // matters.
    bool concerns(uint32_t modes, uint64_t t_us) const
    {
        if (changes_.empty() || modes == 0)
            return true;
        auto next = std::upper_bound(changes_.begin(),
                                     changes_.end(),
                                     t_us,
                                     [](uint64_t t, const auto& c) { return t < c.first; });
        if (next != changes_.begin())
            --next;
        return next->second >= 32 || ((modes >> next->second) & 1u) != 0;
    }

   private:
    std::vector<std::pair<uint64_t, uint8_t>> changes_;
};

std::vector<LoggedEvent> read_events(const ULogReader&         reader,
                                     const ULogTimeSeries&     topic,
                                     const Px4EventDictionary& dictionary)
{
    std::vector<LoggedEvent> out;
    const ULogField* const   id        = find_field(topic, "id");
    const ULogField* const   arguments = find_field(topic, "arguments");
    const ULogField* const   levels    = find_field(topic, "log_levels");
    if (!id || id->base_type != ULogFieldType::UInt32 || !arguments
        || arguments->base_type != ULogFieldType::UInt8 || !levels
        || levels->base_type != ULogFieldType::UInt8)
        return out;

    const FlightModes     modes(reader);
    std::set<std::string> before;   // the checks of the report before this one
    std::set<std::string> now;
    for (const ULogDataRow row : topic.rows)
    {
        // One level for the ground station and one for the log.  "Low battery level, return
        // advised" is a warning for the one and an information for the other.
        const auto both  = row.field_at<uint8_t>(levels->offset);
        const int  level = std::min(both & 0x0F, both >> 4);

        const size_t at    = std::min(arguments->offset, row.payload.size());
        const size_t bytes = std::min(static_cast<size_t>(std::max(arguments->array_size, 0)),
                                      row.payload.size() - at);
        Px4EventDictionary::Text said =
            dictionary.describe(row.field_at<uint32_t>(id->offset), row.payload.subspan(at, bytes));
        if (level > kLastLevel)
        {
            if (said.group == "arming_check")   // the head of a report
                before = std::exchange(now, {});
            continue;
        }
        LoggedEvent ev;
        ev.t_us  = row.timestamp_us;
        ev.level = level;
        ev.text  = std::move(said.text);
        ev.known = said.known;
        ev.check = !said.check.empty();
        if (ev.check)
        {
            if (!modes.concerns(said.modes, ev.t_us))
                continue;
            ev.listed = !before.contains(said.check) && now.insert(said.check).second;
            now.insert(std::move(said.check));
        }
        out.push_back(std::move(ev));
    }
    std::stable_sort(out.begin(),
                     out.end(),
                     [](const LoggedEvent& a, const LoggedEvent& b) { return a.t_us < b.t_us; });
    return out;
}

// The event of `events` (by time) nearest to `t_us` that `fits`; null when none is near.
template <typename Fits>
LoggedEvent* nearest(std::vector<LoggedEvent>& events, uint64_t t_us, Fits&& fits)
{
    const uint64_t from = t_us > kSameMomentUs ? t_us - kSameMomentUs : 0;
    LoggedEvent*   best = nullptr;
    uint64_t       away = std::numeric_limits<uint64_t>::max();
    for (auto it = std::lower_bound(events.begin(),
                                    events.end(),
                                    from,
                                    [](const LoggedEvent& e, uint64_t t) { return e.t_us < t; });
         it != events.end() && it->t_us <= t_us + kSameMomentUs;
         ++it)
    {
        const uint64_t d = it->t_us > t_us ? it->t_us - t_us : t_us - it->t_us;
        if (d < away && fits(*it))
        {
            best = &*it;
            away = d;
        }
    }
    return best;
}

}   // namespace

// ─── Px4EventDictionary ──────────────────────────────────────────────────

bool Px4EventDictionary::parse_xz(std::string_view xz, std::string& error)
{
    std::vector<uint8_t>       text;
    const std::vector<uint8_t> bytes(xz.begin(), xz.end());
    return xz_decompress(bytes, kMaxDictionaryBytes, text, error)
           && parse_json({reinterpret_cast<const char*>(text.data()), text.size()}, error);
}

bool Px4EventDictionary::parse_json(std::string_view text, std::string& error)
{
    enums_.clear();
    events_.clear();
    const json  root       = json::parse(text.begin(), text.end(), nullptr, false);
    const json* components = member(root, "components");
    if (!components || !components->is_object())
    {
        error = "not a dictionary of events";
        return false;
    }
    for (const auto& [component_key, component] : components->items())
    {
        const auto        component_id = whole_number(component_key);
        const std::string space        = text_of(component, "namespace") + "::";
        if (const json* enums = member(component, "enums"); enums && enums->is_object())
            for (const auto& [name, e] : enums->items())
            {
                Enum        out;
                const json* bits    = member(e, "is_bitfield");
                const json* entries = member(e, "entries");
                out.type            = text_of(e, "type");
                out.bitfield        = bits && bits->is_boolean() && bits->get<bool>();
                if (entries && entries->is_object())
                    for (const auto& [value, entry] : entries->items())
                        if (const auto v = whole_number(value))
                            out.entries.emplace(*v, text_of(entry, "description"));
                enums_.insert_or_assign(space + name, std::move(out));
            }
        const json* groups = member(component, "event_groups");
        if (!component_id || *component_id > 0xFF || !groups || !groups->is_object())
            continue;
        for (const auto& [group, g] : groups->items())
        {
            const json* events = member(g, "events");
            if (!events || !events->is_object())
                continue;
            for (const auto& [key, e] : events->items())
            {
                const auto id = whole_number(key);
                if (!id || *id > 0xFFFFFF)
                    continue;
                Event out;
                out.group   = group;
                out.message = text_of(e, "message");
                if (const json* arguments = member(e, "arguments");
                    arguments && arguments->is_array())
                    for (const json& a : *arguments)
                    {
                        const std::string type = text_of(a, "type");
                        if (out.types.empty())
                            out.check = (group == "arming_check" || group == "health")
                                        && text_of(a, "name") == "modes";
                        // An enum without a namespace is one of its component, or a common one.
                        std::string full = type;
                        for (const std::string& name : {space + type, "common::" + type})
                            if (full == type && enums_.contains(name))
                                full = name;
                        out.types.push_back(std::move(full));
                    }
                events_.insert_or_assign(static_cast<uint32_t>(*component_id << 24 | *id),
                                         std::move(out));
            }
        }
    }
    if (events_.empty())
    {
        error = "a dictionary without events";
        return false;
    }
    return true;
}

Px4EventDictionary::Text Px4EventDictionary::describe(uint32_t                 id,
                                                      std::span<const uint8_t> arguments) const
{
    Text       out;
    const auto it = events_.find(id);
    if (it == events_.end() || it->second.message.empty())
    {
        out.text = std::format("Unknown event {}", id);
        return out;
    }
    const Event&       event = it->second;
    std::vector<Value> values;
    if (event.check)
        out.check = std::to_string(id);
    for (const std::string& type : event.types)
    {
        Value      v;
        const auto en = enums_.find(type);
        if (!take_value(en == enums_.end() ? type : en->second.type, arguments, v))
            break;   // nobody knows where the next one starts: they are "?"
        if (event.check && values.empty())
            out.modes = static_cast<uint32_t>(v.u);
        else if (event.check && v.kind != Value::Kind::Real)
            out.check += "/" + value_text(v, {});
        if (en != enums_.end() && v.kind == Value::Kind::Unsigned)
        {
            const Enum& e = en->second;
            std::string name;
            if (const auto entry = e.entries.find(v.u); entry != e.entries.end())
                name = entry->second;
            else if (e.bitfield && v.u != 0)
            {
                for (uint64_t bit = 1; bit != 0; bit <<= 1)
                    if (const auto part = e.entries.find(bit);
                        (v.u & bit) != 0 && part != e.entries.end())
                        name += (name.empty() ? "" : ", ") + part->second;
            }
            else
                name = std::to_string(v.u);
            v.text = std::move(name);
            v.kind = Value::Kind::Text;
        }
        values.push_back(std::move(v));
    }
    out.known = true;
    out.group = event.group;
    out.text  = fill_in(event.message, values);
    return out;
}

// ─── Messages ────────────────────────────────────────────────────────────

Px4Messages px4_messages(const ULogReader& reader)
{
    Px4Messages out;
    if (!reader.is_open())
        return out;
    const auto&           texts   = reader.log_messages();
    const ULogTimeSeries* topic   = reader.data_for("event");
    const auto            packed  = reader.info("metadata_events");
    const auto*           xz_data = packed ? std::get_if<std::string>(&packed->value) : nullptr;
    Px4EventDictionary    dictionary;
    std::string           error;
    if (!topic || topic->rows.empty() || !xz_data)
    {
        out.lines = texts;
        return out;
    }
    if (!dictionary.parse_xz(*xz_data, error))
    {
        out.lines   = texts;
        out.problem = "The texts of PX4's events in this log are damaged (" + error + ").";
        return out;
    }
    std::vector<LoggedEvent> events = read_events(reader, *topic, dictionary);

    // First the texts that say the same as an event, then those PX4 marks as repeating one: they
    // end in a tab.
    std::vector<bool> repeats(texts.size(), false);
    const auto        replace = [&](size_t i, LoggedEvent& ev)
    {
        repeats[i] = true;
        if (ev.module.empty())
            ev.module = split_log_module(texts[i].message).first;
    };
    for (size_t i = 0; i < texts.size(); ++i)
    {
        const std::string said = bare_text(texts[i].message);
        if (LoggedEvent* ev =
                nearest(events,
                        texts[i].timestamp_us,
                        [&](const LoggedEvent& e) { return e.known && lower(e.text) == said; }))
        {
            replace(i, *ev);
            ev->replaces = true;
        }
    }
    for (size_t i = 0; i < texts.size(); ++i)
    {
        if (repeats[i] || !texts[i].message.ends_with('\t'))
            continue;
        LoggedEvent* ev = nearest(events,
                                  texts[i].timestamp_us,
                                  [](const LoggedEvent& e) { return !e.check && !e.replaces; });
        if (!ev)
            continue;
        ev->replaces = true;
        if (ev->known)
            replace(i, *ev);
        else
            ev->listed = false;   // the text says it better
    }

    // By time.  The texts keep their order: some have no time, or an earlier one.
    auto       next              = events.begin();
    const auto add_events_before = [&](uint64_t t_us)
    {
        for (; next != events.end() && next->t_us < t_us; ++next)
        {
            if (!next->listed)
                continue;
            ULogLogMessage m;
            m.timestamp_us = next->t_us;
            m.log_level    = static_cast<uint8_t>('0' + next->level);
            m.message      = next->module.empty() ? next->text : next->module + " " + next->text;
            out.lines.push_back(std::move(m));
        }
    };
    for (size_t i = 0; i < texts.size(); ++i)
    {
        if (repeats[i])
            continue;
        add_events_before(texts[i].timestamp_us);
        out.lines.push_back(texts[i]);
    }
    add_events_before(std::numeric_limits<uint64_t>::max());
    return out;
}

}   // namespace spectra::px4
