#include "mcap_log_reader.hpp"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <filesystem>
#include <numeric>
#include <unordered_map>

#ifdef SPECTRA_HAS_MCAP
    #define MCAP_IMPLEMENTATION
    #include <mcap/mcap.hpp>
    #include <nlohmann/json.hpp>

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

constexpr size_t MAX_WARNINGS = 16;

struct FieldColumn
{
    std::string           path;
    std::string           type;
    McapLogReader::Column data;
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
    std::string                             topic;
    ros2msg::Schema                         schema;
    std::vector<FieldColumn>                columns;   // first-seen order
    std::unordered_map<std::string, size_t> by_path;
    std::vector<double>                     times;            // one per message
    std::vector<std::string>                skipped_arrays;   // paths of those too long to list
    size_t                                  decode_failures = 0;
    std::string                             first_failure;

    FieldColumn& column(std::string_view path, std::string_view type)
    {
        auto it = by_path.find(std::string(path));
        if (it != by_path.end())
            return columns[it->second];
        by_path.emplace(std::string(path), columns.size());
        columns.push_back(FieldColumn{std::string(path), std::string(type), {}});
        return columns.back();
    }

    // A value of the message whose time was added to `times` last.
    void append(std::string_view path, std::string_view type, double v)
    {
        column(path, type).data.append(static_cast<uint32_t>(times.size() - 1), v);
    }

    void skip_array(std::string_view path)
    {
        if (skipped_arrays.size() < 64
            && std::find(skipped_arrays.begin(), skipped_arrays.end(), path)
                   == skipped_arrays.end())
            skipped_arrays.emplace_back(path);
    }
};

void flatten_json(const nlohmann::json& j, std::string& path, size_t max_array, ChannelState& state)
{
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
        case nlohmann::json::value_t::object:
            for (auto it = j.begin(); it != j.end(); ++it)
            {
                const size_t mark = path.size();
                if (!path.empty())
                    path += '.';
                path += it.key();
                flatten_json(it.value(), path, max_array, state);
                path.resize(mark);
            }
            break;
        case nlohmann::json::value_t::array:
            if (j.size() > max_array)
            {
                if (j.front().is_number() || j.front().is_structured())
                    state.skip_array(path);
                break;
            }
            for (size_t i = 0; i < j.size(); ++i)
            {
                const size_t mark = path.size();
                path += '[' + std::to_string(i) + ']';
                flatten_json(j[i], path, max_array, state);
                path.resize(mark);
            }
            break;
        default:   // string, null, binary, discarded
            break;
    }
}

// Base type of a ros2msg field for display: "float64[3]" → "float64".
std::string base_type_name(const ros2msg::FieldDef& f)
{
    auto lb = f.type_name.find('[');
    return lb == std::string::npos ? f.type_name : f.type_name.substr(0, lb);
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
    error_.clear();

    auto warn = [this](std::string msg)
    {
        if (warnings_.size() < MAX_WARNINGS
            && std::find(warnings_.begin(), warnings_.end(), msg) == warnings_.end())
            warnings_.push_back(std::move(msg));
    };

    mcap::McapReader reader;
    if (auto st = reader.open(path); !st.ok())
        return fail(st.message);

    std::vector<std::string> problems;
    auto                     on_problem = [&](const mcap::Status& st)
    {
        if (problems.size() < 4 * MAX_WARNINGS)
            problems.push_back(explain_problem(st.message));
    };

    // The summary is optional: without one, readMessages() scans the file, so
    // that is no problem to report.  A scan for the summary first could not be
    // cancelled.
    (void)reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan, [](const mcap::Status&) {});

    std::unordered_map<mcap::ChannelId, ChannelState> channels;
    ros2msg::DecodeOptions                            decode_opts;
    decode_opts.max_array_elements = options_.max_array_elements;

    auto state_for = [&](const mcap::MessageView& mv) -> ChannelState&
    {
        auto [it, inserted] = channels.try_emplace(mv.channel->id);
        ChannelState& s     = it->second;
        if (!inserted)
            return s;

        s.topic                = mv.channel->topic;
        const auto& encoding   = mv.channel->messageEncoding;
        const auto* schema     = mv.schema.get();
        const auto  schema_enc = schema ? schema->encoding : std::string();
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
        if (!mv.channel)
            continue;
        ChannelState& s = state_for(mv);
        if (s.kind == ChannelState::Kind::Skip)
            continue;

        s.times.push_back(static_cast<double>(mv.message.logTime) * 1e-9);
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
                flatten_json(j, path_buf, options_.max_array_elements, s);
            }
        }
        else
        {
            decode_opts.on_skipped_array = [&s](std::string_view p, size_t) { s.skip_array(p); };
            ok                           = ros2msg::decode_cdr(
                s.schema,
                std::span<const std::byte>(bytes, size),
                [&](std::string_view p, double v, const ros2msg::FieldDef& f)
                { s.append(p, base_type_name(f), v); },
                decode_opts,
                &err);
        }
        if (!ok && s.decode_failures++ == 0)
            s.first_failure = err;
    }
    reader.close();

    for (auto& p : problems)
        warn(p);

    // Topics sorted by name; fields in first-seen order within a topic.
    std::vector<ChannelState*> ordered;
    for (auto& [id, s] : channels)
        ordered.push_back(&s);
    std::sort(ordered.begin(),
              ordered.end(),
              [](const ChannelState* a, const ChannelState* b) { return a->topic < b->topic; });

    std::vector<std::string> left_out;
    for (ChannelState* s : ordered)
    {
        if (s->decode_failures > 0)
            warn(s->topic + ": " + std::to_string(s->decode_failures)
                 + " message(s) could not be fully decoded (" + s->first_failure + ")");
        if (!s->skipped_arrays.empty())
        {
            std::string names;
            for (size_t i = 0; i < s->skipped_arrays.size() && i < 4; ++i)
                names += (i ? ", " : "") + s->skipped_arrays[i];
            if (s->skipped_arrays.size() > 4)
                names += ", ...";
            left_out.push_back(s->topic + ": arrays with more than "
                               + std::to_string(options_.max_array_elements)
                               + " values are not listed (" + names + ")");
        }
        times_.push_back(std::move(s->times));
        for (auto& c : s->columns)
        {
            LogField f;
            f.topic        = s->topic;
            f.path         = c.path;
            f.type         = c.type;
            f.sample_count = c.data.size();
            fields_.push_back(std::move(f));
            columns_.push_back({times_.size() - 1, std::move(c.data)});
        }
    }
    for (auto& w : left_out)   // after the faults
        warn(w);

    if (fields_.empty() && !problems.empty())
        return fail(problems.front());
    return true;
}

#endif   // SPECTRA_HAS_MCAP

}   // namespace spectra::logs
