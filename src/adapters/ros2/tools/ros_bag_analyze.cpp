#include "tools/ros_bag_analyze.hpp"

#include "bag_field_spec.hpp"
#include "bag_reader.hpp"
#include "cdr_field_decoder.hpp"
#include "message_introspector.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <unordered_map>

#include <spectra/logger.hpp>

namespace spectra::adapters::ros2
{

namespace
{

struct SeriesColumn
{
    BagFieldSpec                            spec;
    std::shared_ptr<const MessageSchema>    schema;
    FieldAccessor                           accessor;
    std::vector<std::pair<int64_t, double>> samples;   // record time in ns, value
};

// All columns that read the same topic share one decoder, so each message is
// deserialized once.
struct TopicDecode
{
    std::unique_ptr<CdrMessageDecoder> decoder;
    std::vector<size_t>                column_index;   // into the columns vector
    std::vector<FieldAccessor>         accessors;      // same order as column_index
    std::vector<double>                values;
    size_t                             skipped{0};
    uint64_t                           read{0};
};

BagAnalyzeResult fail(const std::string& msg)
{
    BagAnalyzeResult r;
    r.error = msg;
    return r;
}

}   // namespace

BagAnalyzeResult analyze_bag_to_csv(const BagAnalyzeConfig& config)
{
#ifndef SPECTRA_ROS2_BAG
    return fail("rosbag2 support not compiled (SPECTRA_ROS2_BAG=OFF)");
#else
    if (config.bag_path.empty())
        return fail("bag path is required");
    if (config.fields.empty())
        return fail("at least one --fields entry is required");
    if (config.csv_path.empty())
        return fail("csv output path is required");

    BagReader reader;
    if (!reader.open(config.bag_path))
        return fail("failed to open bag: " + reader.last_error());

    std::vector<std::string> bag_topics;
    bag_topics.reserve(reader.topics().size());
    for (const auto& t : reader.topics())
        bag_topics.push_back(t.name);

    MessageIntrospector                          intr;
    std::vector<SeriesColumn>                    columns;
    std::unordered_map<std::string, TopicDecode> groups;
    columns.reserve(config.fields.size());

    for (const auto& token : config.fields)
    {
        BagFieldSpec spec;
        if (!resolve_bag_field_spec(token, bag_topics, spec))
            return fail("could not resolve field spec '" + token + "' against bag topics");

        auto topic_info = reader.topic_info(spec.topic);
        if (!topic_info)
            return fail("topic not found in bag: " + spec.topic);

        auto schema = intr.introspect(topic_info->type);
        if (!schema)
            return fail("failed to introspect type for " + spec.topic + ": " + topic_info->type);

        FieldAccessor acc = intr.make_accessor(*schema, spec.field_path);
        if (!acc.valid())
            return fail("field not found: " + spec.column_name);

        // Boolean sequences are stored as std::vector<bool>, which the accessor
        // cannot read; the player and the series loader leave them out as well.
        const auto decodable = cdr_decodable_paths(*schema);
        if (std::find(decodable.begin(), decodable.end(), strip_field_path_indices(spec.field_path))
            == decodable.end())
            return fail("field cannot be exported (boolean sequence): " + spec.column_name);

        auto& group = groups[spec.topic];
        if (!group.decoder)
        {
            group.decoder = CdrMessageDecoder::create(topic_info->type);
            if (!group.decoder)
                return fail("no type support for " + spec.topic + ": " + topic_info->type);
        }
        group.column_index.push_back(columns.size());
        group.accessors.push_back(acc);

        SeriesColumn col;
        col.spec     = spec;
        col.schema   = schema;
        col.accessor = std::move(acc);
        columns.push_back(std::move(col));
    }
    for (auto& entry : groups)
        entry.second.values.assign(entry.second.accessors.size(), 0.0);

    const int64_t bag_start_ns     = reader.metadata().start_time_ns;
    size_t        skipped_messages = 0;

    BagMessage msg;
    while (reader.read_next(msg))
    {
        auto it = groups.find(msg.topic);
        if (it == groups.end())
            continue;
        TopicDecode& group = it->second;
        ++group.read;

        // One deserialization per message; every column of the topic reads it.
        if (!decode_cdr_fields(*group.decoder, msg.serialized_data, group.accessors, group.values))
        {
            if (group.skipped++ == 0)
                SPECTRA_LOG_WARN("ros",
                                 "bag topic '{}': skipping messages that cannot be decoded",
                                 msg.topic);
            ++skipped_messages;
            continue;
        }

        for (size_t i = 0; i < group.column_index.size(); ++i)
        {
            if (std::isnan(group.values[i]))
                continue;
            columns[group.column_index[i]].samples.emplace_back(msg.timestamp_ns, group.values[i]);
        }
    }

    if (!reader.last_error().empty() && columns.front().samples.empty())
        return fail("bag read error: " + reader.last_error());

    for (const auto& [topic, group] : groups)
    {
        const auto info = reader.topic_info(topic);
        if (info && group.read < info->message_count)
            SPECTRA_LOG_WARN("ros",
                             "only {} of {} messages of {} could be read: the bag is damaged",
                             group.read,
                             info->message_count,
                             topic);
    }

    std::vector<int64_t> row_times;
    for (auto& col : columns)
    {
        // As a bag has them, but for one that was put together from several.
        std::ranges::stable_sort(col.samples, {}, &std::pair<int64_t, double>::first);
        for (const auto& [t, _] : col.samples)
            row_times.push_back(t);
    }
    if (row_times.empty())
        return fail("no samples extracted for requested fields");

    std::sort(row_times.begin(), row_times.end());
    row_times.erase(std::unique(row_times.begin(), row_times.end()), row_times.end());

    std::ofstream out(config.csv_path);
    if (!out)
        return fail("failed to open csv output: " + config.csv_path);

    out << "timestamp_sec" << config.separator << "timestamp_nsec" << config.separator
        << "bag_time_sec";
    for (const auto& col : columns)
        out << config.separator << col.spec.column_name;
    out << '\n';

    out << std::fixed << std::setprecision(config.precision);

    std::vector<size_t> next(columns.size(), 0);   // sample of each column
    for (const int64_t t_ns : row_times)
    {
        out << t_ns / 1'000'000'000LL << config.separator << t_ns % 1'000'000'000LL
            << config.separator << static_cast<double>(t_ns - bag_start_ns) * 1e-9;

        for (size_t i = 0; i < columns.size(); ++i)
        {
            const auto& samples = columns[i].samples;
            size_t&     at      = next[i];
            out << config.separator;
            if (at < samples.size() && samples[at].first == t_ns)
                out << samples[at].second;
            while (at < samples.size() && samples[at].first <= t_ns)
                ++at;
        }
        out << '\n';
    }
    out.close();
    if (!out)
        return fail("could not write all of " + config.csv_path + ": is the disk full?");

    BagAnalyzeResult result;
    result.ok               = true;
    result.row_count        = row_times.size();
    result.column_count     = columns.size();
    result.skipped_messages = skipped_messages;
    return result;
#endif
}

}   // namespace spectra::adapters::ros2
