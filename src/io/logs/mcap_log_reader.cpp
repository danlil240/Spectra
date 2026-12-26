#include "mcap_log_reader.hpp"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <filesystem>
#include <numeric>
#include <unordered_map>
#include <utility>

#ifdef SPECTRA_HAS_MCAP
    #include <cstdio>
    #include <cstring>
    #include <deque>
    #include <fstream>
    #include <limits>
    #include <memory>
    #include <stdexcept>

    #include "core/utf8_path.hpp"

    #define MCAP_IMPLEMENTATION
    #include <mcap/mcap.hpp>
    #include <nlohmann/json.hpp>

    #include "log_texts.hpp"
    #include "ros2msg_cdr.hpp"
#endif

namespace spectra::logs
{

namespace
{

void sort_by_time(LogSeries& s)
{
    std::vector<size_t> order(s.time.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(),
                     order.end(),
                     [&](size_t a, size_t b) { return s.time[a] < s.time[b]; });
    LogSeries sorted;
    sorted.names = std::move(s.names);
    sorted.time.reserve(order.size());
    sorted.values.reserve(order.size());
    for (size_t i : order)
    {
        sorted.time.push_back(s.time[i]);
        sorted.values.push_back(s.values[i]);
    }
    s = std::move(sorted);
}

}   // namespace

bool McapLogReader::has_magic(std::span<const uint8_t> head)
{
    static constexpr uint8_t MAGIC[] = {0x89, 'M', 'C', 'A', 'P', '0', '\r', '\n'};
    return head.size() >= sizeof(MAGIC) && std::equal(MAGIC, MAGIC + sizeof(MAGIC), head.begin());
}

void McapLogReader::Column::append(uint32_t message, double value)
{
    const size_t n = size();
    if (n == 0)
        first_ = message;
    // A message without the field, or a field twice in one: say which from now on.
    if (messages_.empty() && message != first_ + n)
    {
        messages_.resize(n);
        std::iota(messages_.begin(), messages_.end(), first_);
        messages_.push_back(message);
    }
    else if (!messages_.empty())
    {
        messages_.push_back(message);
    }

    const float narrow = static_cast<float>(value);
    const bool  fits   = static_cast<double>(narrow) == value || std::isnan(value);
    if (wide_.empty() && fits)
    {
        narrow_.push_back(narrow);
        return;
    }
    if (wide_.empty())
    {
        wide_.assign(narrow_.begin(), narrow_.end());
        std::vector<float>().swap(narrow_);
    }
    wide_.push_back(value);
}

bool McapLogReader::read(size_t field_index, LogSeries& out) const
{
    if (field_index >= columns_.size())
        return fail("Field index out of range");
    const Column&              column = columns_[field_index].column;
    const std::vector<double>& times  = times_[columns_[field_index].topic];
    const size_t               n      = column.size();
    out.time.resize(n);
    out.values.resize(n);
    bool sorted = true;
    for (size_t i = 0; i < n; ++i)
    {
        out.time[i]   = times[column.message(i)];
        out.values[i] = column.value(i);
        sorted        = sorted && (i == 0 || out.time[i] >= out.time[i - 1]);
    }
    out.names = columns_[field_index].names;
    if (!sorted)
        sort_by_time(out);
    return true;
}

#ifndef SPECTRA_HAS_MCAP

bool McapLogReader::open(const std::string& path)
{
    path_ = path;
    fields_.clear();
    columns_.clear();
    times_.clear();
    return fail("Spectra was built without MCAP support (SPECTRA_USE_MCAP=OFF)");
}

#else

namespace
{

constexpr size_t MAX_WARNINGS     = 16;
constexpr int    MAX_JSON_NESTING = 64;

// The file as the library reads it, but for damaged chunks: it allocates
// whatever size a chunk says it unpacks to.
class LogFile final : public mcap::IReadable
{
   public:
    explicit LogFile(std::ifstream& stream) : file_(stream) {}

    uint64_t size() const override { return file_.size(); }

    uint64_t read(std::byte** output, uint64_t offset, uint64_t size) override
    {
        const uint64_t n = file_.read(output, offset, size);
        // First the type and length of a record are read, then the record.
        if (offset == chunk_at_ && !sizes_fit({*output, static_cast<size_t>(n)}))
            throw std::runtime_error("A chunk of this file is damaged");
        const bool chunk = size == RECORD_HEAD && n == RECORD_HEAD
                           && mcap::OpCode(**output) == mcap::OpCode::Chunk;
        chunk_at_ = chunk ? offset + RECORD_HEAD : 0;
        return n;
    }

   private:
    static constexpr uint64_t RECORD_HEAD = 1 + 8;

    static bool sizes_fit(std::span<const std::byte> chunk)
    {
        static constexpr size_t   SIZE_AT          = 8 + 8;             // after two times
        static constexpr size_t   COMPRESSION_AT   = SIZE_AT + 8 + 4;   // after a checksum
        static constexpr uint64_t ALWAYS_FINE      = 64ull << 20;
        static constexpr uint64_t BEST_COMPRESSION = 1000;
        const auto                number           = [&](size_t at, size_t bytes)
        {
            uint64_t v = 0;
            for (size_t i = bytes; i-- > 0;)
                v = v << 8 | std::to_integer<uint64_t>(chunk[at + i]);
            return v;
        };
        if (chunk.size() < COMPRESSION_AT + 4 + 8)
            return true;   // the library says what is wrong with it
        const uint64_t size = number(SIZE_AT, 8);
        if (number(COMPRESSION_AT, 4) == 0)
            return size <= number(COMPRESSION_AT + 4, 8);
        return size <= std::max<uint64_t>(ALWAYS_FINE, uint64_t{chunk.size()} * BEST_COMPRESSION);
    }

    mcap::FileStreamReader file_;
    uint64_t               chunk_at_ = 0;   // the chunk whose head was read last
};

struct FieldColumn
{
    std::string           path;
    std::string           type;
    McapLogReader::Column data;
    // Set while all values are texts; `data` then has their indices.
    std::unique_ptr<LogTexts>                   texts;
    std::vector<std::pair<double, std::string>> value_names;
};

struct ChannelState
{
    enum class Kind
    {
        Skip,
        Json,
        Ros2Cdr,
    };

    Kind                                    kind = Kind::Skip;
    mcap::ChannelPtr                        channel;
    mcap::SchemaPtr                         message_schema;
    std::string                             topic;   // tells channels of one topic apart
    ros2msg::Schema                         schema;
    std::vector<FieldColumn>                columns;   // first-seen order
    std::unordered_map<std::string, size_t> by_path;
    size_t                                  next = 0;   // where the next value goes, probably
    std::vector<double>                     times;      // one per message
    // Those too long to list: path and most values.
    std::vector<std::pair<std::string, size_t>> skipped_arrays;
    size_t                                      decode_failures = 0;
    std::string                                 first_failure;

    FieldColumn& column(std::string_view path, std::string_view type, bool text = false)
    {
        // Messages of a topic list their fields in the same order, as a rule.
        if (next >= columns.size() || columns[next].path != path)
        {
            const auto [it, added] = by_path.try_emplace(std::string(path), columns.size());
            if (added)
            {
                columns.push_back(FieldColumn{std::string(path), std::string(type), {}, {}, {}});
                if (text)
                    columns.back().texts = std::make_unique<LogTexts>();
            }
            next = it->second;
        }
        return columns[next++];
    }

    void begin_message(double time)
    {
        times.push_back(time);
        next = 0;
    }

    // A value of the message that began last.
    FieldColumn& append(std::string_view path, std::string_view type, double v)
    {
        FieldColumn& c = column(path, type);
        if (c.texts)
            c = FieldColumn{std::string(path), std::string(type), {}, {}, {}};
        c.data.append(static_cast<uint32_t>(times.size() - 1), v);
        return c;
    }

    // A text among numbers ("n/a") is no value.
    void append_text(std::string_view path, std::string_view text)
    {
        FieldColumn& c = column(path, "string", true);
        if (!c.texts)
            return;
        const double index = c.texts->add(text);
        if (c.texts->blocked().empty())
            c.data.append(static_cast<uint32_t>(times.size() - 1), index);
        else
            c.data = {};
    }

    void skip_array(std::string_view path, size_t values)
    {
        const auto it = std::find_if(skipped_arrays.begin(),
                                     skipped_arrays.end(),
                                     [&](const auto& a) { return a.first == path; });
        if (it != skipped_arrays.end())
            it->second = std::max(it->second, values);
        else if (skipped_arrays.size() < 64)
            skipped_arrays.emplace_back(path, values);
    }
};

// False when it is nested too deeply; the values above that are listed.
bool flatten_json(const nlohmann::json& j,
                  std::string&          path,
                  size_t                max_array,
                  ChannelState&         state,
                  int                   depth = 0)
{
    if (depth > MAX_JSON_NESTING)
        return false;
    bool ok = true;
    switch (j.type())
    {
        case nlohmann::json::value_t::number_integer:
        case nlohmann::json::value_t::number_unsigned:
        case nlohmann::json::value_t::number_float:
            state.append(path, "number", j.get<double>());
            break;
        case nlohmann::json::value_t::boolean:
            state.append(path, "bool", j.get<bool>() ? 1.0 : 0.0);
            break;
        case nlohmann::json::value_t::string:
            state.append_text(path, j.get_ref<const std::string&>());
            break;
        case nlohmann::json::value_t::object:
            for (auto it = j.begin(); it != j.end(); ++it)
            {
                const size_t mark = path.size();
                if (!path.empty())
                    path += '.';
                path += it.key();
                ok = flatten_json(it.value(), path, max_array, state, depth + 1) && ok;
                path.resize(mark);
            }
            break;
        case nlohmann::json::value_t::array:
            if (j.size() > max_array)
            {
                if (j.front().is_number() || j.front().is_structured())
                    state.skip_array(path, j.size());
                break;
            }
            for (size_t i = 0; i < j.size(); ++i)
            {
                if (j[i].is_string())
                    continue;   // a list of names, no states
                const size_t mark = path.size();
                path += '[' + std::to_string(i) + ']';
                ok = flatten_json(j[i], path, max_array, state, depth + 1) && ok;
                path.resize(mark);
            }
            break;
        default:   // null, binary, discarded
            break;
    }
    return ok;
}

// Base type of a ros2msg field for display: "float64[3]" → "float64".
std::string_view base_type_name(const ros2msg::FieldDef& f)
{
    const std::string_view name = f.type_name;
    return name.substr(0, name.find('['));
}

// A chunk codec this build cannot read ("unsupported compression: zstd"):
// say so in plain words, with the way out.  Other problems pass through.
std::string explain_problem(const std::string& message)
{
    static constexpr std::string_view MARKERS[] = {"unsupported compression",
                                                   "unhandled compression",
                                                   "unrecognized compression"};
    for (std::string_view marker : MARKERS)
    {
        const size_t at = message.find(marker);
        if (at == std::string::npos)
            continue;
        std::string codec = message.substr(at + marker.size());
        codec.erase(std::remove_if(codec.begin(),
                                   codec.end(),
                                   [](char c) { return c == ':' || c == '"' || c == ' '; }),
                    codec.end());
        if (codec.empty())
            codec = "a";
        return "This MCAP uses " + codec
               + " compression, which this build cannot read. Convert with `mcap convert "
                 "--compression none in.mcap out.mcap`.";
    }
    return message;
}

}   // namespace

bool McapLogReader::open(const std::string& path)
{
    path_ = path;
    fields_.clear();
    columns_.clear();
    times_.clear();
    warnings_.clear();
    left_out_.clear();
    error_.clear();

    auto warn = [this](std::string msg)
    {
        if (warnings_.size() < MAX_WARNINGS
            && std::find(warnings_.begin(), warnings_.end(), msg) == warnings_.end())
            warnings_.push_back(std::move(msg));
    };

    std::ifstream stream(path_from_utf8(path), std::ios::binary);
    if (!stream.is_open())
        return fail("Cannot open the file");
    LogFile          file(stream);
    mcap::McapReader reader;
    if (auto st = reader.open(file); !st.ok())
        return fail(st.message);

    // A recording that was cut off or never closed lacks the bytes at its end.
    std::byte* end   = nullptr;
    const bool whole = file.read(&end, file.size() - sizeof(mcap::Magic), sizeof(mcap::Magic))
                           == sizeof(mcap::Magic)
                       && std::memcmp(end, mcap::Magic, sizeof(mcap::Magic)) == 0;

    std::vector<std::string> problems;
    auto                     on_problem = [&](const mcap::Status& st)
    {
        // The record that goes past the end of such a file is no news.
        if (!whole && st.message.find("bytes remaining") != std::string::npos)
            return;
        if (problems.size() < 4 * MAX_WARNINGS)
            problems.push_back(explain_problem(st.message));
    };

    // The summary is optional: without one, readMessages() scans the file, so
    // that is no problem to report.  A scan for the summary first could not be
    // cancelled.
    (void)reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan, [](const mcap::Status&) {});

    std::unordered_map<mcap::ChannelId, ChannelState*> channels;
    std::deque<ChannelState>                           states;   // stay where they are
    ros2msg::DecodeOptions                             decode_opts;
    decode_opts.max_array_elements = options_.max_array_elements;

    auto state_for = [&](const mcap::MessageView& mv) -> ChannelState&
    {
        ChannelState*& known = channels[mv.channel->id];
        if (known)
            return *known;

        const auto& encoding = mv.channel->messageEncoding;
        const auto* schema   = mv.schema.get();
        // Each publisher of a topic may have a channel of its own: one list of
        // fields, unless their messages differ.
        const auto same_topic = [&](const ChannelState& s)
        { return s.channel->topic == mv.channel->topic; };
        const auto same_messages = [&](const ChannelState& s)
        {
            return same_topic(s) && s.channel->messageEncoding == encoding
                   && (s.message_schema == mv.schema
                       || (s.message_schema && schema && s.message_schema->name == schema->name
                           && s.message_schema->encoding == schema->encoding
                           && s.message_schema->data == schema->data));
        };
        if (const auto it = std::find_if(states.begin(), states.end(), same_messages);
            it != states.end())
        {
            known = &*it;
            return *known;
        }
        const auto    others = std::count_if(states.begin(), states.end(), same_topic);
        ChannelState& s      = states.emplace_back();
        known                = &s;
        s.channel            = mv.channel;
        s.message_schema     = mv.schema;
        s.topic              = mv.channel->topic;
        if (others > 0)
            s.topic += " (" + std::to_string(others + 1) + ")";
        const auto schema_enc = schema ? schema->encoding : std::string();
        if (encoding == "json")
        {
            s.kind = ChannelState::Kind::Json;
        }
        else if (encoding == "cdr" && schema_enc == "ros2msg")
        {
            std::string      err;
            std::string_view text(reinterpret_cast<const char*>(schema->data.data()),
                                  schema->data.size());
            if (s.schema.parse(schema->name, text, &err))
                s.kind = ChannelState::Kind::Ros2Cdr;
            else
                warn(s.topic + ": cannot parse ros2msg schema " + schema->name + ": " + err);
        }
        else
        {
            std::string what = "message encoding \"" + encoding + "\"";
            if (!schema_enc.empty())
                what += " with schema encoding \"" + schema_enc + "\"";
            warn(s.topic + ": skipped, " + what + " is not supported");
        }
        return s;
    };

    // How far it is: messages read of those the summary counts, or else the
    // place in the file (messages come in file order).
    std::error_code ec;
    const auto      file_size = static_cast<double>(std::filesystem::file_size(path, ec));
    const uint64_t  total     = reader.statistics() ? reader.statistics()->messageCount : 0;
    uint64_t        count     = 0;
    uint64_t        first_ns  = std::numeric_limits<uint64_t>::max();
    uint64_t        last_ns   = 0;

    std::string path_buf;
    auto        messages = reader.readMessages(on_problem);
    for (const auto& mv : messages)
    {
        if (hooks_.cancel && hooks_.cancel->load(std::memory_order_relaxed))
        {
            reader.close();
            return fail("cancelled");
        }
        if (++count; hooks_.bytes_read && !ec)
        {
            const uint64_t at =
                total > 0 ? static_cast<uint64_t>(file_size * static_cast<double>(count)
                                                  / static_cast<double>(total))
                          : mv.messageOffset.chunkOffset.value_or(mv.messageOffset.offset);
            hooks_.bytes_read->store(at, std::memory_order_relaxed);
        }
        first_ns = std::min(first_ns, mv.message.logTime);
        last_ns  = std::max(last_ns, mv.message.logTime);
        if (!mv.channel)
            continue;
        ChannelState& s = state_for(mv);
        if (s.kind == ChannelState::Kind::Skip)
            continue;

        s.begin_message(static_cast<double>(mv.message.logTime) * 1e-9);
        const auto*  bytes = mv.message.data;
        const size_t size  = static_cast<size_t>(mv.message.dataSize);

        std::string err;
        bool        ok = true;
        if (s.kind == ChannelState::Kind::Json)
        {
            const auto* begin = reinterpret_cast<const char*>(bytes);
            auto        j     = nlohmann::json::parse(begin, begin + size, nullptr, false);
            if (j.is_discarded())
            {
                ok  = false;
                err = "invalid JSON";
            }
            else
            {
                path_buf.clear();
                ok = flatten_json(j, path_buf, options_.max_array_elements, s);
                if (!ok)
                    err = "nested too deeply";
            }
        }
        else
        {
            decode_opts.on_skipped_array = [&s](std::string_view p, size_t n)
            { s.skip_array(p, n); };
            decode_opts.on_text =
                [&s](std::string_view p, std::string_view text, const ros2msg::FieldDef&)
            { s.append_text(p, text); };
            ok = ros2msg::decode_cdr(
                s.schema,
                std::span<const std::byte>(bytes, size),
                [&](std::string_view p, double v, const ros2msg::FieldDef& f)
                {
                    FieldColumn& c = s.append(p, base_type_name(f), v);
                    if (c.value_names.size() != f.value_names.size())
                        c.value_names = f.value_names;
                },
                decode_opts,
                &err);
        }
        if (!ok && s.decode_failures++ == 0)
            s.first_failure = err;
    }
    reader.close();

    if (!whole && count == 0)
        return fail("The file was cut off before its first message");
    if (!whole)
    {
        char at[32];
        std::snprintf(at, sizeof(at), "%.1f s", static_cast<double>(last_ns - first_ns) * 1e-9);
        warnings_.insert(warnings_.begin(),
                         "The recording is incomplete: it was read up to " + std::string(at)
                             + ". The file was cut off or never closed");
    }
    for (auto& p : problems)
        warn(p);

    // Topics sorted by name; fields in first-seen order within a topic.
    std::vector<ChannelState*> ordered;
    for (ChannelState& s : states)
        ordered.push_back(&s);
    std::sort(ordered.begin(),
              ordered.end(),
              [](const ChannelState* a, const ChannelState* b) { return a->topic < b->topic; });

    for (ChannelState* s : ordered)
    {
        if (s->decode_failures > 0)
            warn(s->topic + ": " + std::to_string(s->decode_failures)
                 + " message(s) could not be fully decoded (" + s->first_failure + ")");
        for (const auto& [array, values] : s->skipped_arrays)
            left_out_.push_back(
                {s->topic,
                 array,
                 "an array of " + std::to_string(values) + " values; those with more than "
                     + std::to_string(options_.max_array_elements) + " are not listed"});
        times_.push_back(std::move(s->times));
        for (auto& c : s->columns)
        {
            if (c.texts && !c.texts->blocked().empty())
                left_out_.push_back({s->topic, c.path, c.texts->blocked()});
            if (c.texts && (!c.texts->blocked().empty() || c.texts->names().empty()))
                continue;   // or it is always empty
            LogField f;
            f.topic        = s->topic;
            f.path         = c.path;
            f.type         = c.type;
            f.sample_count = c.data.size();
            f.text         = c.texts != nullptr;
            f.value_names  = std::move(c.value_names);
            fields_.push_back(std::move(f));
            columns_.push_back({times_.size() - 1,
                                std::move(c.data),
                                c.texts ? c.texts->names() : std::vector<std::string>()});
        }
    }

    if (fields_.empty() && !problems.empty())
        return fail(problems.front());
    return true;
}

#endif   // SPECTRA_HAS_MCAP

}   // namespace spectra::logs
