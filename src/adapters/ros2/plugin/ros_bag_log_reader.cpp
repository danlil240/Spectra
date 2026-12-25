#include "ros_bag_log_reader.hpp"

#include <cstring>
#include <utility>

#include "bag_reader.hpp"
#include "bag_series_loader.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "message_introspector.hpp"

namespace spectra::adapters::ros2
{

RosBagLogReader::RosBagLogReader() : intr_(std::make_unique<MessageIntrospector>()) {}

RosBagLogReader::~RosBagLogReader() = default;

bool RosBagLogReader::open(const std::string& path)
{
    fields_.clear();
    warnings_.clear();
    path_ = path;

    BagReader reader;
    if (!reader.open(path))
        return fail(reader.last_error().empty() ? "Not a ROS 2 bag: " + path : reader.last_error());

#ifdef SPECTRA_ROS2_BAG
    if (std::string text = cut_off_text(path); !text.empty())
        warnings_.push_back(std::move(text));
#endif
    reader.check_types();
    for (const BagTopicInfo& topic : reader.metadata().topics)
    {
        if (topic.other_definition)
            warnings_.push_back(topic.name + ": recorded with another definition of " + topic.type
                                + " than the installed one, its values can be wrong");
        const auto schema = intr_->introspect(topic.type);
        if (!schema)
        {
            warnings_.push_back(topic.name + ": the type " + topic.type
                                + " is not available on this machine");
            continue;
        }
        for (const std::string& field_path : schema->numeric_paths())
        {
            logs::LogField f;
            f.topic = topic.name;
            f.path  = field_path;
            if (const FieldDescriptor* fd = schema->find_field(field_path))
                f.type = field_type_name(fd->type);
            f.sample_count = static_cast<size_t>(topic.message_count);
            fields_.push_back(std::move(f));
        }
    }
    return true;
}

bool RosBagLogReader::read(size_t field_index, logs::LogSeries& out) const
{
    out.time.clear();
    out.values.clear();
    if (field_index >= fields_.size())
        return fail("No such field");
    const logs::LogField& f = fields_[field_index];

    BagSeriesLoader loader(*intr_);
    loader.request(path_, {BagSeriesRequest{f.topic, f.path, TimeSource::Receive}});
    loader.wait_idle();
    std::vector<BagSeriesResult> results = loader.take_results();
    if (results.empty())
        return fail("Nothing read from " + path_);
    BagSeriesResult& r = results.front();
    if (!r.ok())
        return fail(r.error);
    out.time   = std::move(r.x);
    out.values = std::move(r.y);
    return true;
}

void register_ros_bag_log_reader(logs::LogReaderRegistry& registry)
{
    static constexpr char kMagic[16] =
        {'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', '\0'};
    registry.register_format(
        {kRosBagLogFormat, {"db3"}},
        [] { return std::make_unique<RosBagLogReader>(); },
        [](std::span<const uint8_t> head) {
            return head.size() >= sizeof(kMagic)
                   && std::memcmp(head.data(), kMagic, sizeof(kMagic)) == 0;
        });
}

bool unregister_ros_bag_log_reader(logs::LogReaderRegistry& registry)
{
    return registry.unregister_format(kRosBagLogFormat);
}

}   // namespace spectra::adapters::ros2
