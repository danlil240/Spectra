#include "ulog_log_reader.hpp"

#include <algorithm>
#include <string_view>

namespace spectra::logs
{

namespace
{

constexpr int MAX_NESTING = 8;

const char* ulog_type_name(ULogFieldType t)
{
    switch (t)
    {
        case ULogFieldType::Int8:
            return "int8_t";
        case ULogFieldType::UInt8:
            return "uint8_t";
        case ULogFieldType::Int16:
            return "int16_t";
        case ULogFieldType::UInt16:
            return "uint16_t";
        case ULogFieldType::Int32:
            return "int32_t";
        case ULogFieldType::UInt32:
            return "uint32_t";
        case ULogFieldType::Int64:
            return "int64_t";
        case ULogFieldType::UInt64:
            return "uint64_t";
        case ULogFieldType::Float:
            return "float";
        case ULogFieldType::Double:
            return "double";
        case ULogFieldType::Bool:
            return "bool";
        case ULogFieldType::Char:
            return "char";
        case ULogFieldType::Nested:
            break;
    }
    return "";
}

double value_at(const ULogDataRow& row, size_t offset, ULogFieldType type)
{
    switch (type)
    {
        case ULogFieldType::Int8:
            return static_cast<double>(row.field_at<int8_t>(offset));
        case ULogFieldType::UInt8:
            return static_cast<double>(row.field_at<uint8_t>(offset));
        case ULogFieldType::Int16:
            return static_cast<double>(row.field_at<int16_t>(offset));
        case ULogFieldType::UInt16:
            return static_cast<double>(row.field_at<uint16_t>(offset));
        case ULogFieldType::Int32:
            return static_cast<double>(row.field_at<int32_t>(offset));
        case ULogFieldType::UInt32:
            return static_cast<double>(row.field_at<uint32_t>(offset));
        case ULogFieldType::Int64:
            return static_cast<double>(row.field_at<int64_t>(offset));
        case ULogFieldType::UInt64:
            return static_cast<double>(row.field_at<uint64_t>(offset));
        case ULogFieldType::Float:
            return static_cast<double>(row.field_at<float>(offset));
        case ULogFieldType::Double:
            return row.field_at<double>(offset);
        case ULogFieldType::Bool:
            return row.field_at<uint8_t>(offset) ? 1.0 : 0.0;
        case ULogFieldType::Char:
        case ULogFieldType::Nested:
            break;
    }
    return 0.0;
}

}   // namespace

bool ULogLogReader::has_magic(std::span<const uint8_t> head)
{
    static constexpr uint8_t MAGIC[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
    if (head.size() < sizeof(MAGIC))
        return false;
    for (size_t i = 0; i < sizeof(MAGIC); ++i)
    {
        if (head[i] != MAGIC[i])
            return false;
    }
    return true;
}

bool ULogLogReader::open(const std::string& path)
{
    fields_.clear();
    slots_.clear();
    warnings_.clear();
    left_out_.clear();
    error_.clear();
    path_ = path;

    source_ = &reader_;
    reader_.set_load_hooks(hooks_.bytes_read, hooks_.cancel);
    if (!reader_.open(path))
        return fail(reader_.last_error());

    index_source();
    return true;
}

void ULogLogReader::attach(const ULogReader& source)
{
    fields_.clear();
    slots_.clear();
    warnings_.clear();
    left_out_.clear();
    error_.clear();
    path_.clear();

    source_ = &source;
    index_source();
}

void ULogLogReader::index_source()
{
    if (source_->metadata().damaged())
        warnings_.push_back(source_->metadata().damage_summary());

    // all_data() is a std::map, so topics come out sorted by name.
    for (const auto& [key, series] : source_->all_data())
    {
        if (!series.format || series.rows.empty())
            continue;
        add_fields(key, series, *series.format, "", 0, 0);
    }
}

void ULogLogReader::add_fields(const std::string&       topic,
                               const ULogTimeSeries&    series,
                               const ULogMessageFormat& format,
                               const std::string&       prefix,
                               size_t                   base_offset,
                               int                      depth)
{
    for (const auto& f : format.fields)
    {
        if (f.name.rfind("_padding", 0) == 0)
            continue;
        // The top-level timestamp is the time axis, not a value.
        if (depth == 0 && f.name == "timestamp")
            continue;

        const size_t offset = base_offset + f.offset;
        const int    count  = f.array_size > 0 ? f.array_size : 1;

        if (f.base_type == ULogFieldType::Nested)
        {
            const ULogMessageFormat* nested = source_->format(f.nested_type);
            // One without a byte has no fields either, however long the array.
            if (!nested || nested->byte_size == 0 || depth >= MAX_NESTING)
                continue;
            for (int i = 0; i < count; ++i)
            {
                std::string name = prefix + f.name;
                if (count > 1)
                    name += "[" + std::to_string(i) + "]";
                add_fields(topic,
                           series,
                           *nested,
                           name + ".",
                           offset + static_cast<size_t>(i) * nested->byte_size,
                           depth + 1);
            }
            continue;
        }

        if (f.base_type == ULogFieldType::Char)
        {
            const Slot     slot{&series, offset, f.base_type, static_cast<size_t>(count)};
            const LogTexts texts = read_texts(slot, nullptr);
            if (!texts.blocked().empty())
                left_out_.push_back({topic, prefix + f.name, texts.blocked()});
            if (!texts.blocked().empty() || texts.names().empty())
                continue;
            LogField lf;
            lf.topic        = topic;
            lf.path         = prefix + f.name;
            lf.type         = "char[" + std::to_string(count) + "]";
            lf.sample_count = series.rows.size();
            lf.text         = true;
            fields_.push_back(std::move(lf));
            slots_.push_back(slot);
            continue;
        }

        const size_t elem = ulog_field_size(f.base_type);
        for (int i = 0; i < count; ++i)
        {
            LogField lf;
            lf.topic = topic;
            lf.path  = prefix + f.name;
            if (count > 1)
                lf.path += "[" + std::to_string(i) + "]";
            lf.type         = ulog_type_name(f.base_type);
            lf.sample_count = series.rows.size();
            fields_.push_back(std::move(lf));
            slots_.push_back(Slot{&series, offset + static_cast<size_t>(i) * elem, f.base_type});
        }
    }
}

bool ULogLogReader::read(size_t field_index, LogSeries& out) const
{
    if (field_index >= slots_.size())
        return fail("Field index out of range");

    const Slot& slot = slots_[field_index];
    const auto& rows = slot.series->rows;
    const bool  text = slot.type == ULogFieldType::Char;
    out.time.resize(rows.size());
    out.values.resize(text ? 0 : rows.size());
    out.names.clear();
    for (size_t i = 0; i < rows.size(); ++i)
    {
        out.time[i] = static_cast<double>(rows[i].timestamp_us) * 1e-6;
        if (!text)
            out.values[i] = value_at(rows[i], slot.offset, slot.type);
    }
    if (text)
        out.names = read_texts(slot, &out.values).names();
    return true;
}

LogTexts ULogLogReader::read_texts(const Slot& slot, std::vector<double>* indices)
{
    LogTexts texts;
    for (const ULogDataRow row : slot.series->rows)
    {
        std::string_view text;
        if (slot.offset < row.payload.size())
            text = {reinterpret_cast<const char*>(row.payload.data() + slot.offset),
                    std::min(slot.length, row.payload.size() - slot.offset)};
        const double index = texts.add(text.substr(0, text.find('\0')));
        if (indices)
            indices->push_back(index);
        else if (!texts.blocked().empty())
            break;   // only that is asked for
    }
    return texts;
}

}   // namespace spectra::logs
