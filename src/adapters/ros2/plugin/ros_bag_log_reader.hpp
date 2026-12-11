#pragma once

// RosBagLogReader — a ROS 2 bag in the main app's Log Browser.
//
// Lists every numeric field of every topic of the bag (a .db3 or .mcap file,
// or a bag folder), with the topic's message count, and reads one field as a
// whole series: seconds from the bag start (record time) and the values.  The
// plugin registers it for .db3 files as kRosBagLogFormat; .mcap files keep the
// app's own MCAP reader.
//
// It has its own message introspector, so a reader the Log Browser keeps does
// not depend on the plugin's ROS state.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/logs/log_reader.hpp"

namespace spectra::logs
{
class LogReaderRegistry;
}

namespace spectra::adapters::ros2
{

class MessageIntrospector;

inline constexpr const char* kRosBagLogFormat = "ROS 2 bag (SQLite)";

class RosBagLogReader final : public logs::LogReader
{
   public:
    RosBagLogReader();
    ~RosBagLogReader() override;

    std::string_view                   format_name() const override { return "ROS 2 bag"; }
    bool                               open(const std::string& path) override;
    const std::vector<logs::LogField>& fields() const override { return fields_; }
    bool read(size_t field_index, logs::LogSeries& out) const override;

   private:
    std::unique_ptr<MessageIntrospector> intr_;
    std::vector<logs::LogField>          fields_;
};

// Registers RosBagLogReader for .db3 (SQLite magic "SQLite format 3\0").
void register_ros_bag_log_reader(logs::LogReaderRegistry& registry);
bool unregister_ros_bag_log_reader(logs::LogReaderRegistry& registry);

}   // namespace spectra::adapters::ros2
