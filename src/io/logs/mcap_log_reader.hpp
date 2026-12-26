#pragma once

// McapLogReader — LogReader for MCAP files (https://mcap.dev), built on the
// vendored foxglove/mcap C++ library (SPECTRA_USE_MCAP).
//
// Topics are MCAP channel topics.  Supported message encodings:
//   - "json": numbers and bools become fields, objects nest with ".",
//     arrays expand to "[i]"; strings and nulls are skipped.
//   - "cdr" with a "ros2msg" schema: decoded by ros2msg_cdr.hpp from the
//     schema text stored in the file, no ROS install needed.
// Other encodings are skipped and listed in warnings().  Timestamps are the
// messages' log times.  Chunk compression (zstd, lz4) is read when the build
// found the system libraries (see CMakeLists.txt); otherwise such a file is
// reported with a hint to convert it (`mcap convert --compression none`).
//
// open() decodes the whole file once and keeps every field's samples in
// memory, so read() does not touch the file.  The times are kept once per topic
// and values that fit a float as floats: 4 bytes for most samples.  Arrays
// longer than Options::max_array_elements are not expanded, left_out() names
// them.

#include "log_reader.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::logs
{

class McapLogReader final : public LogReader
{
   public:
    struct Options
    {
        size_t max_array_elements = 64;
    };

    McapLogReader() = default;
    explicit McapLogReader(Options options) : options_(options) {}

    std::string_view format_name() const override { return "MCAP"; }

    bool                         open(const std::string& path) override;
    const std::vector<LogField>& fields() const override { return fields_; }
    bool                         read(size_t field_index, LogSeries& out) const override;

    // "\x89MCAP0\r\n".
    static bool has_magic(std::span<const uint8_t> head);

    // Samples of one field.  Its times are those of the topic's messages.
    class Column
    {
       public:
        // @p message counts the topic's messages, from 0, and never goes back.
        void   append(uint32_t message, double value);
        size_t size() const { return wide_.empty() ? narrow_.size() : wide_.size(); }
        double value(size_t i) const
        {
            return wide_.empty() ? static_cast<double>(narrow_[i]) : wide_[i];
        }
        uint32_t message(size_t i) const
        {
            return messages_.empty() ? first_ + static_cast<uint32_t>(i) : messages_[i];
        }

       private:
        uint32_t              first_ = 0;
        std::vector<uint32_t> messages_;   // empty: one sample in each message from first_
        std::vector<float>    narrow_;     // while every value is a float exactly,
        std::vector<double>   wide_;       // then all of them move here
    };

   private:
    struct Stored
    {
        size_t                   topic = 0;   // index into times_
        Column                   column;
        std::vector<std::string> names;   // LogSeries::names
    };

    Options                          options_;
    std::vector<LogField>            fields_;
    std::vector<Stored>              columns_;   // parallel to fields_
    std::vector<std::vector<double>> times_;     // per topic, one per message
};

}   // namespace spectra::logs
