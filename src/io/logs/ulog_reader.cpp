#include "ulog_reader.hpp"

#include <cmath>

#include <algorithm>
#include <cstring>
#include <exception>
#include <fstream>
#include <optional>
#include <sstream>

#include "data/mapped_file.hpp"

namespace spectra::logs
{

// ---------------------------------------------------------------------------
// ULog binary format constants
// ---------------------------------------------------------------------------

static constexpr uint8_t k_magic[]     = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
static constexpr size_t  k_magic_size  = sizeof(k_magic);
static constexpr size_t  k_header_size = k_magic_size + 1 + 8;   // magic + version + timestamp

// Message types (ULog spec).
static constexpr uint8_t MSG_FORMAT         = 'F';
static constexpr uint8_t MSG_DATA           = 'D';
static constexpr uint8_t MSG_INFO           = 'I';
static constexpr uint8_t MSG_INFO_MULTIPLE  = 'M';
static constexpr uint8_t MSG_PARAMETER      = 'P';
static constexpr uint8_t MSG_PARAMETER_DEF  = 'Q';
static constexpr uint8_t MSG_ADD_LOGGED_MSG = 'A';
static constexpr uint8_t MSG_REMOVE_LOGGED  = 'R';
static constexpr uint8_t MSG_SYNC           = 'S';
static constexpr uint8_t MSG_DROPOUT        = 'O';
static constexpr uint8_t MSG_LOGGING        = 'L';
static constexpr uint8_t MSG_LOGGING_TAGGED = 'C';
static constexpr uint8_t MSG_FLAG_BITS      = 'B';

// Message header: 2-byte size + 1-byte type.
static constexpr size_t MSG_HEADER_SIZE = 3;

// Content of every sync record; the place to resume after damage.
static constexpr uint8_t k_sync_magic[] = {0x2F, 0x73, 0x13, 0x20, 0x25, 0x0C, 0xBB, 0x12};

// Flag Bits: the only incompatible feature defined so far.
static constexpr uint8_t INCOMPAT_DATA_APPENDED = 0x01;

// Strong records that must follow each other before bytes after a damaged
// block are trusted again.
static constexpr int RESYNC_CHAIN = 3;

// Longest run of Weak records framed() looks through in one go.
static constexpr int WEAK_CHAIN = 64;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static uint16_t read_u16(const uint8_t* p)
{
    uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}

static uint32_t read_u32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

static uint64_t read_u64(const uint8_t* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

static int32_t read_i32(const uint8_t* p)
{
    int32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

static float read_f32(const uint8_t* p)
{
    float v = NAN;
    std::memcpy(&v, p, 4);
    return v;
}

// ---------------------------------------------------------------------------
// ULogFieldType helpers
// ---------------------------------------------------------------------------

size_t ulog_field_size(ULogFieldType t)
{
    switch (t)
    {
        case ULogFieldType::Int8:
        case ULogFieldType::UInt8:
        case ULogFieldType::Bool:
        case ULogFieldType::Char:
            return 1;
        case ULogFieldType::Int16:
        case ULogFieldType::UInt16:
            return 2;
        case ULogFieldType::Float:
        case ULogFieldType::Int32:
        case ULogFieldType::UInt32:
            return 4;
        case ULogFieldType::Double:
        case ULogFieldType::Int64:
        case ULogFieldType::UInt64:
            return 8;
        case ULogFieldType::Nested:
            return 0;   // depends on nested format
    }
    return 0;
}

ULogFieldType parse_ulog_type(const std::string& type_str, int& array_size)
{
    // Strip array suffix: "float[3]" → "float", array_size = 3.
    std::string base = type_str;
    array_size       = 1;

    auto bracket = base.find('[');
    if (bracket != std::string::npos)
    {
        auto close = base.find(']', bracket);
        if (close != std::string::npos)
        {
            std::string num_str = base.substr(bracket + 1, close - bracket - 1);
            array_size          = std::max(1, std::atoi(num_str.c_str()));
        }
        base = base.substr(0, bracket);
    }

    if (base == "int8_t")
        return ULogFieldType::Int8;
    if (base == "uint8_t")
        return ULogFieldType::UInt8;
    if (base == "int16_t")
        return ULogFieldType::Int16;
    if (base == "uint16_t")
        return ULogFieldType::UInt16;
    if (base == "int32_t")
        return ULogFieldType::Int32;
    if (base == "uint32_t")
        return ULogFieldType::UInt32;
    if (base == "int64_t")
        return ULogFieldType::Int64;
    if (base == "uint64_t")
        return ULogFieldType::UInt64;
    if (base == "float")
        return ULogFieldType::Float;
    if (base == "double")
        return ULogFieldType::Double;
    if (base == "bool")
        return ULogFieldType::Bool;
    if (base == "char")
        return ULogFieldType::Char;

    // Anything else is a nested type reference.
    return ULogFieldType::Nested;
}

// ---------------------------------------------------------------------------
// ULogMetadata
// ---------------------------------------------------------------------------

std::string ULogMetadata::damage_summary() const
{
    std::string text;
    if (corrupt_bytes > 0)
        text = "This log is damaged: " + std::to_string(corrupt_bytes) + " bytes in "
               + std::to_string(corrupt_blocks) + (corrupt_blocks == 1 ? " place" : " places")
               + " could not be read and were skipped";
    if (appended_offsets_invalid)
        text += text.empty() ? "This log is damaged: the data appended to it is missing"
                             : "; the data appended to it is missing";
    return text;
}

// ---------------------------------------------------------------------------
// ULogLogMessage
// ---------------------------------------------------------------------------

const char* ULogLogMessage::level_name() const
{
    switch (log_level)
    {
        case '0':
            return "EMERG";
        case '1':
            return "ALERT";
        case '2':
            return "CRIT";
        case '3':
            return "ERROR";
        case '4':
            return "WARN";
        case '5':
            return "NOTICE";
        case '6':
            return "INFO";
        case '7':
            return "DEBUG";
        default:
            return "UNKNOWN";
    }
}

// ---------------------------------------------------------------------------
// ULogInfoMessage helpers
// ---------------------------------------------------------------------------

std::string ULogInfoMessage::as_string() const
{
    if (auto* s = std::get_if<std::string>(&value))
        return *s;
    if (auto* i = std::get_if<int32_t>(&value))
        return std::to_string(*i);
    if (auto* u = std::get_if<uint32_t>(&value))
        return std::to_string(*u);
    if (auto* i64 = std::get_if<int64_t>(&value))
        return std::to_string(*i64);
    if (auto* u64 = std::get_if<uint64_t>(&value))
        return std::to_string(*u64);
    if (auto* f = std::get_if<float>(&value))
        return std::to_string(*f);
    if (auto* d = std::get_if<double>(&value))
        return std::to_string(*d);
    if (auto* b = std::get_if<bool>(&value))
        return *b ? "true" : "false";
    return {};
}

int64_t ULogInfoMessage::as_int() const
{
    if (auto* i = std::get_if<int32_t>(&value))
        return *i;
    if (auto* u = std::get_if<uint32_t>(&value))
        return static_cast<int64_t>(*u);
    if (auto* i64 = std::get_if<int64_t>(&value))
        return *i64;
    if (auto* u64 = std::get_if<uint64_t>(&value))
        return static_cast<int64_t>(*u64);
    return 0;
}

double ULogInfoMessage::as_double() const
{
    if (auto* f = std::get_if<float>(&value))
        return *f;
    if (auto* d = std::get_if<double>(&value))
        return *d;
    if (auto* i = std::get_if<int32_t>(&value))
        return *i;
    if (auto* u = std::get_if<uint32_t>(&value))
        return *u;
    return 0.0;
}

// ---------------------------------------------------------------------------
// ULogTimeSeries
// ---------------------------------------------------------------------------

std::pair<std::vector<float>, std::vector<float>> ULogTimeSeries::extract_field(
    const std::string& field_name) const
{
    if (!format)
        return {};

    // Find the field.
    const ULogField* target = nullptr;
    for (auto& f : format->fields)
    {
        if (f.name == field_name)
        {
            target = &f;
            break;
        }
    }
    if (!target)
        return {};

    std::vector<float> times;
    std::vector<float> values;
    times.reserve(rows.size());
    values.reserve(rows.size());

    for (const auto row : rows)
    {
        times.push_back(static_cast<float>(row.timestamp_us) * 1e-6f);

        switch (target->base_type)
        {
            case ULogFieldType::Float:
                values.push_back(row.field_at<float>(target->offset));
                break;
            case ULogFieldType::Double:
                values.push_back(static_cast<float>(row.field_at<double>(target->offset)));
                break;
            case ULogFieldType::Int32:
                values.push_back(static_cast<float>(row.field_at<int32_t>(target->offset)));
                break;
            case ULogFieldType::UInt32:
                values.push_back(static_cast<float>(row.field_at<uint32_t>(target->offset)));
                break;
            case ULogFieldType::Int16:
                values.push_back(static_cast<float>(row.field_at<int16_t>(target->offset)));
                break;
            case ULogFieldType::UInt16:
                values.push_back(static_cast<float>(row.field_at<uint16_t>(target->offset)));
                break;
            case ULogFieldType::Int8:
                values.push_back(static_cast<float>(row.field_at<int8_t>(target->offset)));
                break;
            case ULogFieldType::UInt8:
                values.push_back(static_cast<float>(row.field_at<uint8_t>(target->offset)));
                break;
            case ULogFieldType::Int64:
                values.push_back(static_cast<float>(row.field_at<int64_t>(target->offset)));
                break;
            case ULogFieldType::UInt64:
                values.push_back(static_cast<float>(row.field_at<uint64_t>(target->offset)));
                break;
            case ULogFieldType::Bool:
                values.push_back(row.field_at<uint8_t>(target->offset) ? 1.0f : 0.0f);
                break;
            default:
                values.push_back(0.0f);
                break;
        }
    }

    return {std::move(times), std::move(values)};
}

std::pair<std::vector<float>, std::vector<float>> ULogTimeSeries::extract_array_element(
    const std::string& field_name,
    int                index) const
{
    if (!format || index < 0)
        return {};

    const ULogField* target = nullptr;
    for (auto& f : format->fields)
    {
        if (f.name == field_name && index < f.array_size)
        {
            target = &f;
            break;
        }
    }
    if (!target)
        return {};

    size_t elem_size   = ulog_field_size(target->base_type);
    size_t elem_offset = target->offset + static_cast<size_t>(index) * elem_size;

    std::vector<float> times;
    std::vector<float> values;
    times.reserve(rows.size());
    values.reserve(rows.size());

    for (const auto row : rows)
    {
        times.push_back(static_cast<float>(row.timestamp_us) * 1e-6f);

        switch (target->base_type)
        {
            case ULogFieldType::Float:
                values.push_back(row.field_at<float>(elem_offset));
                break;
            case ULogFieldType::Double:
                values.push_back(static_cast<float>(row.field_at<double>(elem_offset)));
                break;
            case ULogFieldType::Int32:
                values.push_back(static_cast<float>(row.field_at<int32_t>(elem_offset)));
                break;
            case ULogFieldType::UInt32:
                values.push_back(static_cast<float>(row.field_at<uint32_t>(elem_offset)));
                break;
            default:
                values.push_back(0.0f);
                break;
        }
    }

    return {std::move(times), std::move(values)};
}

// ---------------------------------------------------------------------------
// ULogReader — construction / destruction
// ---------------------------------------------------------------------------

ULogReader::ULogReader()  = default;
ULogReader::~ULogReader() = default;

// ---------------------------------------------------------------------------
// open
// ---------------------------------------------------------------------------

bool ULogReader::open(const std::string& file_path)
{
    const bool ok = open_impl(file_path);
    // The hooks are for this call only; a reader that is moved afterwards
    // must not keep pointers into a job that may be gone.
    progress_ = nullptr;
    cancel_   = nullptr;
    return ok;
}

bool ULogReader::open_impl(const std::string& file_path)
{
    close();

    // Map the file so the raw bytes are not copied; fall back to reading it
    // into a buffer when mapping is not possible.
    std::optional<spectra::data::MappedFile> mapped;
    std::vector<uint8_t>                     buffer;
    const uint8_t*                           file_data = nullptr;
    size_t                                   file_size = 0;
    try
    {
        mapped.emplace(file_path);
        file_data = static_cast<const uint8_t*>(mapped->data());
        file_size = mapped->size();
    }
    catch (const std::exception&)
    {
        mapped.reset();
    }

    if (!mapped)
    {
        std::ifstream ifs(file_path, std::ios::binary | std::ios::ate);
        if (!ifs.is_open())
        {
            last_error_ = "ULogReader: cannot open file: " + file_path;
            return false;
        }

        file_size = static_cast<size_t>(ifs.tellg());
        if (file_size >= k_header_size)
        {
            buffer.resize(file_size);
            ifs.seekg(0, std::ios::beg);
            ifs.read(reinterpret_cast<char*>(buffer.data()),
                     static_cast<std::streamsize>(file_size));
            if (!ifs.good())
            {
                last_error_ = "ULogReader: failed to read file: " + file_path;
                return false;
            }
            file_data = buffer.data();
        }
    }

    if (file_size < k_header_size || file_data == nullptr)
    {
        last_error_ = "ULogReader: file too small to be a valid ULog: " + file_path;
        return false;
    }

    metadata_.path = file_path;

    // Parse header.
    if (!parse_header(file_data, file_size))
        return false;

    // Parse definitions section (starts after header).
    size_t data_offset = k_header_size;
    if (!parse_definitions(file_data, file_size, data_offset))
        return false;

    // Resolve field offsets now that all formats are known.
    for (auto& [name, fmt] : formats_)
        resolve_field_offsets(fmt);

    // Parse the data section, then the sections appended to the log.  The
    // last record before an appended section may be cut short, so each section
    // is parsed on its own.
    std::vector<uint64_t> offsets;
    for (uint64_t at : metadata_.appended_offsets)
    {
        if (at >= file_size || at < data_offset || (!offsets.empty() && at <= offsets.back()))
            metadata_.appended_offsets_invalid = true;
        else
            offsets.push_back(at);
    }
    metadata_.appended_offsets = std::move(offsets);

    size_t begin = data_offset;
    for (uint64_t at : metadata_.appended_offsets)
    {
        count_rows(file_data, static_cast<size_t>(at), begin);
        begin = static_cast<size_t>(at);
    }
    count_rows(file_data, file_size, begin);

    begin = data_offset;
    for (uint64_t at : metadata_.appended_offsets)
    {
        if (!parse_data_section(file_data, static_cast<size_t>(at), begin))
            return false;
        begin = static_cast<size_t>(at);
    }
    if (!parse_data_section(file_data, file_size, begin))
        return false;
    if (progress_)
        progress_->store(file_size, std::memory_order_relaxed);

    // Compute metadata summary.
    metadata_.message_count = 0;
    metadata_.start_time_us = UINT64_MAX;
    metadata_.end_time_us   = 0;

    for (auto& [key, ts] : data_)
    {
        metadata_.message_count += ts.rows.size();
        if (!ts.rows.empty())
        {
            auto first_ts = ts.rows.front().timestamp_us;
            auto last_ts  = ts.rows.back().timestamp_us;
            if (first_ts < metadata_.start_time_us)
                metadata_.start_time_us = first_ts;
            if (last_ts > metadata_.end_time_us)
                metadata_.end_time_us = last_ts;
        }
    }

    if (metadata_.start_time_us == UINT64_MAX)
        metadata_.start_time_us = metadata_.timestamp_us;
    if (metadata_.end_time_us == 0)
        metadata_.end_time_us = metadata_.start_time_us;

    // A topic published once before logging started (a latched status, say) is
    // logged with its old timestamp, which can be many seconds before the first
    // live sample.  The header holds the time logging started, so the log does
    // not start before that.
    if (metadata_.timestamp_us > metadata_.start_time_us
        && metadata_.timestamp_us <= metadata_.end_time_us)
        metadata_.start_time_us = metadata_.timestamp_us;

    metadata_.duration_us      = metadata_.end_time_us - metadata_.start_time_us;
    metadata_.dropout_count    = dropouts_.size();
    metadata_.total_dropout_ms = 0;
    for (auto& d : dropouts_)
        metadata_.total_dropout_ms += d.duration_ms;

    for (auto& [key, ts] : data_)
        ts.rows.shrink_to_fit();
    rows_by_msg_id_ = {};

    open_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// close
// ---------------------------------------------------------------------------

void ULogReader::close()
{
    metadata_ = {};
    formats_.clear();
    subscriptions_.clear();
    by_msg_id_.clear();
    rows_by_msg_id_.clear();
    data_.clear();
    unknown_msg_id_count_ = 0;
    info_messages_.clear();
    initial_params_.clear();
    changed_params_.clear();
    dropouts_.clear();
    log_messages_.clear();
    parameter_defaults_.clear();
    last_data_timestamp_us_ = 0;
    framed_until_           = 0;
    open_                   = false;
    last_error_.clear();
    ++generation_;
}

bool ULogReader::is_open() const noexcept
{
    return open_;
}

const ULogMetadata& ULogReader::metadata() const noexcept
{
    return metadata_;
}

const std::unordered_map<std::string, ULogMessageFormat>& ULogReader::message_formats()
    const noexcept
{
    return formats_;
}

const ULogMessageFormat* ULogReader::format(const std::string& name) const
{
    auto it = formats_.find(name);
    return it != formats_.end() ? &it->second : nullptr;
}

const std::vector<ULogSubscription>& ULogReader::subscriptions() const noexcept
{
    return subscriptions_;
}

std::vector<std::string> ULogReader::topic_names() const
{
    std::vector<std::string> names;
    names.reserve(data_.size());
    for (auto& [key, ts] : data_)
        names.push_back(key);
    return names;
}

bool ULogReader::has_topic(const std::string& name) const
{
    return data_.find(name) != data_.end() || data_.find(make_data_key(name, 0)) != data_.end();
}

size_t ULogReader::topic_count() const noexcept
{
    return data_.size();
}

const ULogTimeSeries* ULogReader::data_for(const std::string& topic, uint8_t multi_id) const
{
    auto key = make_data_key(topic, multi_id);
    auto it  = data_.find(key);
    return it != data_.end() ? &it->second : nullptr;
}

const std::map<std::string, ULogTimeSeries>& ULogReader::all_data() const noexcept
{
    return data_;
}

const std::vector<ULogInfoMessage>& ULogReader::info_messages() const noexcept
{
    return info_messages_;
}

const std::vector<ULogParameter>& ULogReader::parameters() const noexcept
{
    return initial_params_;
}

const std::vector<ULogParameter>& ULogReader::changed_parameters() const noexcept
{
    return changed_params_;
}

const ULogParameterDefault* ULogReader::parameter_default(const std::string& name) const
{
    auto it = parameter_defaults_.find(name);
    return it == parameter_defaults_.end() ? nullptr : &it->second;
}

const std::vector<ULogDropout>& ULogReader::dropouts() const noexcept
{
    return dropouts_;
}

const std::vector<ULogLogMessage>& ULogReader::log_messages() const noexcept
{
    return log_messages_;
}

std::optional<ULogInfoMessage> ULogReader::info(const std::string& key) const
{
    for (auto& im : info_messages_)
    {
        if (im.key == key)
            return im;
    }
    return std::nullopt;
}

std::string ULogReader::info_string(const std::string& key) const
{
    auto im = info(key);
    return im ? im->as_string() : std::string{};
}

const std::string& ULogReader::last_error() const noexcept
{
    return last_error_;
}
void ULogReader::clear_error() noexcept
{
    last_error_.clear();
}

// ---------------------------------------------------------------------------
// parse_header
// ---------------------------------------------------------------------------

bool ULogReader::parse_header(const uint8_t* data, size_t size)
{
    if (size < k_header_size)
    {
        last_error_ = "ULogReader: file too small for header";
        return false;
    }

    // Check magic bytes.
    if (std::memcmp(data, k_magic, k_magic_size) != 0)
    {
        last_error_ = "this is not a ULog file";
        return false;
    }

    metadata_.version      = data[k_magic_size];
    metadata_.timestamp_us = read_u64(data + k_magic_size + 1);

    return true;
}

// ---------------------------------------------------------------------------
// parse_flag_bits ('B')
// ---------------------------------------------------------------------------

bool ULogReader::parse_flag_bits(const uint8_t* payload, uint16_t len)
{
    // compat_flags (8) + incompat_flags (8) + appended_offsets (3 x uint64);
    // later versions of the format may add fields after these.
    if (len < 40)
        return true;

    std::memcpy(metadata_.compat_flags.data(), payload, 8);
    std::memcpy(metadata_.incompat_flags.data(), payload + 8, 8);

    auto unknown = metadata_.incompat_flags;
    unknown[0]   = static_cast<uint8_t>(unknown[0] & ~INCOMPAT_DATA_APPENDED);
    if (std::any_of(unknown.begin(), unknown.end(), [](uint8_t b) { return b != 0; }))
    {
        static constexpr char k_hex[] = "0123456789abcdef";
        std::string           hex;
        for (uint8_t b : metadata_.incompat_flags)
        {
            hex += k_hex[b >> 4];
            hex += k_hex[b & 0x0F];
        }
        last_error_ = "ULogReader: this log uses ULog features Spectra does not support "
                      "(incompatible flag bits "
                      + hex + ")";
        return false;
    }

    if (metadata_.incompat_flags[0] & INCOMPAT_DATA_APPENDED)
    {
        for (int i = 0; i < 3; ++i)
        {
            const uint64_t at = read_u64(payload + 16 + 8 * i);
            if (at != 0)
                metadata_.appended_offsets.push_back(at);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Record framing
// ---------------------------------------------------------------------------

static bool is_name_char(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'
           || c == '-' || c == '/';
}

// "type name" or "type[len] name", the key of I, M, P and Q records.
static bool is_typed_key(const uint8_t* p, size_t len)
{
    size_t i = 0;
    while (i < len && (is_name_char(p[i]) || p[i] == '[' || p[i] == ']'))
        ++i;
    if (i == 0 || i + 1 >= len || p[i] != ' ')
        return false;
    for (++i; i < len; ++i)
        if (!is_name_char(p[i]) && p[i] != '[' && p[i] != ']')
            return false;
    return true;
}

static bool is_known_type(uint8_t type)
{
    switch (type)
    {
        case MSG_FORMAT:
        case MSG_DATA:
        case MSG_INFO:
        case MSG_INFO_MULTIPLE:
        case MSG_PARAMETER:
        case MSG_PARAMETER_DEF:
        case MSG_ADD_LOGGED_MSG:
        case MSG_REMOVE_LOGGED:
        case MSG_SYNC:
        case MSG_DROPOUT:
        case MSG_LOGGING:
        case MSG_LOGGING_TAGGED:
        case MSG_FLAG_BITS:
            return true;
        default:
            return false;
    }
}

// Text of a log message: no control characters, except line ends, tabs, colour
// codes and zeros at the end.
static bool is_message_text(const uint8_t* p, size_t len)
{
    while (len > 0 && p[len - 1] == 0)
        --len;
    return std::all_of(
        p,
        p + len,
        [](uint8_t c)
        { return (c >= 0x20 && c != 0x7F) || c == '\n' || c == '\r' || c == '\t' || c == 0x1B; });
}

// Every byte of a format definition ("name:type field;...").
static bool is_format_text(const uint8_t* p, size_t len)
{
    return std::all_of(
        p,
        p + len,
        [](uint8_t c)
        { return is_name_char(c) || c == ':' || c == ';' || c == ' ' || c == '[' || c == ']'; });
}

// True when a record header with `avail` bytes of its body behind it can be all
// that is left of the last record of a log.  With more than that its type's own
// rules would have recognised it.
static bool is_cut_record(uint8_t type, size_t avail)
{
    constexpr size_t longest_key = 2 + 255;
    return is_known_type(type) && avail < (type == MSG_DATA ? 2 : longest_key);
}

ULogReader::Framing ULogReader::classify_record(const uint8_t* data,
                                                size_t         offset,
                                                size_t         limit) const
{
    const size_t   size  = read_u16(data + offset);
    const uint8_t  type  = data[offset + 2];
    const uint8_t* body  = data + offset + MSG_HEADER_SIZE;
    const size_t   avail = std::min(size, limit - offset - MSG_HEADER_SIZE);

    auto strong_if = [](bool ok) { return ok ? Framing::Strong : Framing::Weak; };
    // Key of `key_len` bytes whose length byte is at `at`.
    auto typed_key = [&](size_t at)
    {
        if (avail <= at)
            return false;
        const size_t key_len = body[at];
        return at + 1 + key_len <= avail && is_typed_key(body + at + 1, key_len);
    };

    switch (type)
    {
        case MSG_DATA:
        {
            if (avail < 2)
                return Framing::Weak;
            const uint16_t        id = read_u16(body);
            const ULogTimeSeries* ts = id < by_msg_id_.size() ? by_msg_id_[id] : nullptr;
            if (!ts || !ts->format || ts->format->byte_size == 0)
                return Framing::Weak;
            return strong_if(size - 2 <= ts->format->byte_size
                             && size - 2 >= ts->format->min_byte_size);
        }
        case MSG_SYNC:
            return strong_if(size == sizeof(k_sync_magic) && avail == size
                             && std::memcmp(body, k_sync_magic, sizeof(k_sync_magic)) == 0);
        case MSG_DROPOUT:
        case MSG_REMOVE_LOGGED:
            return strong_if(size == 2);
        case MSG_LOGGING:
            return strong_if(size >= 9 && avail >= 9 && body[0] >= '0' && body[0] <= '7'
                             && is_message_text(body + 9, avail - 9));
        case MSG_LOGGING_TAGGED:
            return strong_if(size >= 11 && avail >= 11 && body[0] >= '0' && body[0] <= '7'
                             && is_message_text(body + 11, avail - 11));
        case MSG_INFO:
        case MSG_PARAMETER:
            return strong_if(typed_key(0));
        case MSG_INFO_MULTIPLE:
        case MSG_PARAMETER_DEF:
            return strong_if(typed_key(1));
        case MSG_FLAG_BITS:
            return strong_if(size >= 40 && offset == k_header_size);
        case MSG_FORMAT:
        {
            size_t i = 0;
            while (i < avail && is_name_char(body[i]))
                ++i;
            return strong_if(i > 0 && i < avail && body[i] == ':' && is_format_text(body, avail));
        }
        case MSG_ADD_LOGGED_MSG:
        {
            if (size < 4 || size > 3 + 255 || avail != size)
                return Framing::Weak;
            std::string name(reinterpret_cast<const char*>(body + 3), size - 3);
            while (!name.empty() && name.back() == '\0')
                name.pop_back();
            return strong_if(formats_.contains(name));
        }
        default:
            // Record types added later must be skipped, not rejected.
            return (type >= 'A' && type <= 'Z') || (type >= 'a' && type <= 'z')
                           || (type >= '0' && type <= '9')
                       ? Framing::Weak
                       : Framing::Bad;
    }
}

bool ULogReader::framed(const uint8_t* data, size_t offset, size_t limit)
{
    if (offset <= framed_until_)
        return true;

    size_t at = offset;
    for (int i = 0; i < WEAK_CHAIN; ++i)
    {
        if (at + MSG_HEADER_SIZE > limit)
            break;
        const Framing f = classify_record(data, at, limit);
        if (f == Framing::Bad)
            return false;
        if (f == Framing::Strong)
            break;
        const size_t end = at + MSG_HEADER_SIZE + read_u16(data + at);
        if (end > limit)
        {
            if (!is_cut_record(data[at + 2], limit - at - MSG_HEADER_SIZE))
                return false;
            break;   // the log ends inside this record
        }
        at = end;
    }
    framed_until_ = at;
    return true;
}

size_t ULogReader::find_next_record(const uint8_t* data, size_t from, size_t limit) const
{
    auto chain_at = [&](size_t at)
    {
        for (int i = 0; i < RESYNC_CHAIN; ++i)
        {
            if (at + MSG_HEADER_SIZE > limit)
                return i > 0;
            if (classify_record(data, at, limit) != Framing::Strong)
                return false;
            if (data[at + 2] == MSG_SYNC)
                return true;   // the magic is proof enough
            const size_t end = at + MSG_HEADER_SIZE + read_u16(data + at);
            if (end > limit)
                return i > 0;
            at = end;
        }
        return true;
    };

    for (size_t at = from; at + MSG_HEADER_SIZE <= limit; ++at)
    {
        if ((at & 0xFFFFF) == 0 && cancel_ && cancel_->load(std::memory_order_relaxed))
            return limit;   // the caller notices

        // A sync magic whose record header is damaged: resume behind it.
        if (data[at] == k_sync_magic[0] && at + sizeof(k_sync_magic) <= limit
            && std::memcmp(data + at, k_sync_magic, sizeof(k_sync_magic)) == 0)
        {
            const size_t next = at + sizeof(k_sync_magic);
            if (next + MSG_HEADER_SIZE > limit
                || classify_record(data, next, limit) != Framing::Bad)
                return next;
        }

        if (is_known_type(data[at + 2]) && chain_at(at))
            return at;
    }
    return limit;
}

size_t ULogReader::skip_damage(const uint8_t* data, size_t offset, size_t limit)
{
    const size_t next = find_next_record(data, offset + 1, limit);

    // A last record that is fine except that the log stops inside it.
    if (next >= limit && offset + MSG_HEADER_SIZE <= limit && is_known_type(data[offset + 2])
        && offset + MSG_HEADER_SIZE + read_u16(data + offset) > limit)
    {
        metadata_.truncated_bytes += limit - offset;
        return limit;
    }

    metadata_.corrupt_bytes += next - offset;
    ++metadata_.corrupt_blocks;
    framed_until_ = 0;
    return next;
}

bool ULogReader::cancelled()
{
    if (!cancel_ || !cancel_->load(std::memory_order_relaxed))
        return false;
    last_error_ = "ULogReader: cancelled";
    return true;
}

// ---------------------------------------------------------------------------
// parse_definitions
// ---------------------------------------------------------------------------

bool ULogReader::parse_definitions(const uint8_t* data, size_t size, size_t& offset)
{
    // Flag bits come first, at a fixed place.  They decide whether the rest can
    // be read at all.
    if (offset + MSG_HEADER_SIZE <= size && data[offset + 2] == MSG_FLAG_BITS)
    {
        const uint16_t len = read_u16(data + offset);
        if (offset + MSG_HEADER_SIZE + len <= size
            && !parse_flag_bits(data + offset + MSG_HEADER_SIZE, len))
            return false;
    }

    // The definitions section contains FLAG_BITS, FORMAT, INFO, INFO_MULTIPLE,
    // PARAMETER and PARAMETER_DEFAULT records.  It ends at the first record
    // that belongs to the data section.
    while (offset + MSG_HEADER_SIZE <= size)
    {
        if (cancelled())
            return false;

        const uint16_t msg_size = read_u16(data + offset);
        const uint8_t  msg_type = data[offset + 2];
        const uint8_t* payload  = data + offset + MSG_HEADER_SIZE;
        const size_t   end      = offset + MSG_HEADER_SIZE + msg_size;

        const bool good = framed(data, offset, size);
        if (good)
        {
            switch (msg_type)
            {
                case MSG_ADD_LOGGED_MSG:
                case MSG_REMOVE_LOGGED:
                case MSG_DATA:
                case MSG_LOGGING:
                case MSG_LOGGING_TAGGED:
                case MSG_SYNC:
                case MSG_DROPOUT:
                    return true;
                default:
                    break;
            }
        }

        // What follows a format can depend on it, so a format that is sound by
        // itself is read before looking ahead.
        const bool proven = good && msg_type == MSG_FORMAT && end <= size
                            && classify_record(data, offset, size) == Framing::Strong;

        if (!good || end > size || (!proven && !framed(data, end, size)))
        {
            const uint64_t truncated = metadata_.truncated_bytes;
            offset                   = skip_damage(data, offset, size);
            if (metadata_.truncated_bytes != truncated)
            {
                last_error_ = "ULogReader: the log ends inside its definitions section";
                return false;
            }
            continue;
        }

        switch (msg_type)
        {
            case MSG_FORMAT:
                if (!parse_format_message(payload, msg_size))
                {
                    metadata_.corrupt_bytes += MSG_HEADER_SIZE + msg_size;
                    ++metadata_.corrupt_blocks;
                }
                break;

            case MSG_INFO:
                parse_info_message(payload, msg_size);
                break;

            case MSG_INFO_MULTIPLE:
                parse_multi_info_message(payload, msg_size);
                break;

            case MSG_PARAMETER:
                parse_parameter_message(payload, msg_size, true);
                break;

            case MSG_PARAMETER_DEF:
                parse_parameter_default_message(payload, msg_size);
                break;

            default:
                break;   // flag bits (read above) or a record type added later
        }

        offset = end;
    }

    return true;
}

// ---------------------------------------------------------------------------
// parse_data_section
// ---------------------------------------------------------------------------

void ULogReader::count_rows(const uint8_t* data, size_t limit, size_t offset)
{
    while (offset + MSG_HEADER_SIZE <= limit)
    {
        const size_t len = read_u16(data + offset);
        const size_t end = offset + MSG_HEADER_SIZE + len;
        if (end > limit || cancelled())
            return;
        if (data[offset + 2] == MSG_DATA && len >= 10)
        {
            const size_t id = read_u16(data + offset + MSG_HEADER_SIZE);
            if (rows_by_msg_id_.size() <= id)
                rows_by_msg_id_.resize(id + 1);
            ++rows_by_msg_id_[id];
        }
        offset = end;
    }
}

bool ULogReader::parse_data_section(const uint8_t* data, size_t limit, size_t offset)
{
    framed_until_ = 0;
    while (offset + MSG_HEADER_SIZE <= limit)
    {
        if (cancelled())
            return false;
        if (progress_)
            progress_->store(offset, std::memory_order_relaxed);

        const uint16_t msg_size = read_u16(data + offset);
        const uint8_t  msg_type = data[offset + 2];
        const uint8_t* payload  = data + offset + MSG_HEADER_SIZE;
        const size_t   end      = offset + MSG_HEADER_SIZE + msg_size;

        if (end > limit || !framed(data, offset, limit))
        {
            offset = skip_damage(data, offset, limit);
            continue;
        }

        // These carry their own proof, and a subscription decides how the data
        // records behind it look: handle them before looking ahead.
        const bool proven = (msg_type == MSG_SYNC || msg_type == MSG_ADD_LOGGED_MSG)
                            && classify_record(data, offset, limit) == Framing::Strong;

        // Nothing sensible behind this record: part of it is probably missing
        // or overwritten, so its content cannot be trusted either.
        if (!proven && !framed(data, end, limit))
        {
            offset = skip_damage(data, offset, limit);
            continue;
        }

        dispatch_data_record(msg_type, payload, msg_size);
        offset = end;
    }

    if (offset < limit)
        metadata_.truncated_bytes += limit - offset;   // not even a whole header
    return true;
}

void ULogReader::dispatch_data_record(uint8_t type, const uint8_t* payload, uint16_t len)
{
    switch (type)
    {
        case MSG_ADD_LOGGED_MSG:
            parse_subscription_message(payload, len);
            break;

        case MSG_REMOVE_LOGGED:
            parse_unsubscription_message(payload, len);
            break;

        case MSG_DATA:
            parse_data_message(payload, len);
            break;

        case MSG_LOGGING:
            parse_logging_message(payload, len);
            break;

        case MSG_LOGGING_TAGGED:
            parse_logging_tagged_message(payload, len);
            break;

        case MSG_PARAMETER_DEF:
            parse_parameter_default_message(payload, len);
            break;

        case MSG_DROPOUT:
            parse_dropout_message(payload, len);
            break;

        case MSG_PARAMETER:
            parse_parameter_message(payload, len, false);
            break;

        case MSG_INFO:
            parse_info_message(payload, len);
            break;

        case MSG_INFO_MULTIPLE:
            parse_multi_info_message(payload, len);
            break;

        default:
            // Sync records only matter after damage; unknown types are skipped.
            break;
    }
}

// ---------------------------------------------------------------------------
// parse_format_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_format_message(const uint8_t* payload, uint16_t len)
{
    // Format: "name:field1_type field1_name;field2_type field2_name;..."
    std::string content(reinterpret_cast<const char*>(payload), len);

    auto colon = content.find(':');
    if (colon == std::string::npos)
    {
        last_error_ = "ULogReader: FORMAT message missing colon separator";
        return false;
    }

    ULogMessageFormat fmt;
    fmt.name = content.substr(0, colon);

    std::string fields_str = content.substr(colon + 1);

    // Split by ';'
    std::istringstream ss(fields_str);
    std::string        field_def;

    while (std::getline(ss, field_def, ';'))
    {
        if (field_def.empty())
            continue;

        // Trim whitespace.
        while (!field_def.empty() && field_def.front() == ' ')
            field_def.erase(field_def.begin());
        while (!field_def.empty() && field_def.back() == ' ')
            field_def.pop_back();

        if (field_def.empty())
            continue;

        // Split into type and name: "float[4] q" or "uint64_t timestamp"
        auto space = field_def.find(' ');
        if (space == std::string::npos)
            continue;

        ULogField f;
        f.type_str = field_def.substr(0, space);
        f.name     = field_def.substr(space + 1);

        // Padding fields ("_padding0") are kept so the offsets of the fields
        // after them, and the size of nested types, stay right; field lists
        // shown to users skip them.

        int arr_size = 1;
        f.base_type  = parse_ulog_type(f.type_str, arr_size);
        f.array_size = arr_size;

        if (f.base_type == ULogFieldType::Nested)
            f.nested_type = f.type_str.substr(0, f.type_str.find('['));

        fmt.fields.push_back(std::move(f));
    }

    formats_[fmt.name] = std::move(fmt);
    return true;
}

// ---------------------------------------------------------------------------
// parse_info_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_info_message(const uint8_t* payload, uint16_t len)
{
    if (len < 2)
        return true;   // empty info message, skip

    // Format: key_len (1 byte) + key (key_len bytes) + value (remaining)
    uint8_t key_len = payload[0];
    if (static_cast<uint16_t>(1 + key_len) > len)
        return true;

    // Key includes type prefix: "char[40] sys_name"
    std::string key_with_type(reinterpret_cast<const char*>(payload + 1), key_len);

    // Split type and key name.
    auto space = key_with_type.find(' ');
    if (space == std::string::npos)
        return true;

    std::string type_str = key_with_type.substr(0, space);
    std::string key_name = key_with_type.substr(space + 1);

    const uint8_t* val_ptr = payload + 1 + key_len;
    uint16_t       val_len = len - 1 - key_len;

    ULogInfoMessage info;
    info.key      = key_name;
    info.type_str = type_str;

    // Parse value based on type.
    if (type_str == "int32_t" && val_len >= 4)
    {
        info.value = read_i32(val_ptr);
    }
    else if (type_str == "uint32_t" && val_len >= 4)
    {
        info.value = read_u32(val_ptr);
    }
    else if (type_str == "int64_t" && val_len >= 8)
    {
        info.value = static_cast<int64_t>(read_u64(val_ptr));
    }
    else if (type_str == "uint64_t" && val_len >= 8)
    {
        info.value = read_u64(val_ptr);
    }
    else if (type_str == "float" && val_len >= 4)
    {
        info.value = read_f32(val_ptr);
    }
    else if (type_str == "bool" && val_len >= 1)
    {
        info.value = (val_ptr[0] != 0);
    }
    else
    {
        // Unknown type — store as string of raw bytes.
        info.value = std::string(reinterpret_cast<const char*>(val_ptr), val_len);
    }

    info_messages_.push_back(std::move(info));
    return true;
}

// ---------------------------------------------------------------------------
// parse_multi_info_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_multi_info_message(const uint8_t* payload, uint16_t len)
{
    if (len < 3)
        return true;

    // Format: is_continued (1 byte) + key_len (1 byte) + key + value
    uint8_t is_continued = payload[0];
    uint8_t key_len      = payload[1];

    if (static_cast<uint16_t>(2 + key_len) > len)
        return true;

    std::string key_with_type(reinterpret_cast<const char*>(payload + 2), key_len);

    auto space = key_with_type.find(' ');
    if (space == std::string::npos)
        return true;

    std::string type_str = key_with_type.substr(0, space);
    std::string key_name = key_with_type.substr(space + 1);

    const uint8_t* val_ptr = payload + 2 + key_len;
    uint16_t       val_len = len - 2 - key_len;

    std::string part(reinterpret_cast<const char*>(val_ptr), val_len);

    // A continued part extends the previous part with the same key.
    if (is_continued != 0)
    {
        for (auto it = info_messages_.rbegin(); it != info_messages_.rend(); ++it)
        {
            if (it->key != key_name)
                continue;
            if (auto* s = std::get_if<std::string>(&it->value))
            {
                *s += part;
                return true;
            }
            break;
        }
    }

    ULogInfoMessage info;
    info.key      = key_name;
    info.type_str = type_str;
    info.value    = std::move(part);

    info_messages_.push_back(std::move(info));
    return true;
}

// ---------------------------------------------------------------------------
// parse_parameter_default_message ('Q')
// ---------------------------------------------------------------------------

bool ULogReader::parse_parameter_default_message(const uint8_t* payload, uint16_t len)
{
    // Format: default_types (1) + key_len (1) + key ("type name") + value
    if (len < 3)
        return true;

    uint8_t default_types = payload[0];
    uint8_t key_len       = payload[1];
    if (static_cast<uint16_t>(2 + key_len) > len)
        return true;

    std::string key_with_type(reinterpret_cast<const char*>(payload + 2), key_len);
    auto        space = key_with_type.find(' ');
    if (space == std::string::npos)
        return true;

    std::string    type_str = key_with_type.substr(0, space);
    std::string    key_name = key_with_type.substr(space + 1);
    const uint8_t* val_ptr  = payload + 2 + key_len;
    uint16_t       val_len  = len - 2 - key_len;

    if (val_len < 4)
        return true;

    auto& def = parameter_defaults_[key_name];
    if (type_str == "float")
    {
        def.is_float = true;
        if (default_types & 0x01)
        {
            def.has_system   = true;
            def.system_float = read_f32(val_ptr);
        }
        if (default_types & 0x02)
        {
            def.has_airframe   = true;
            def.airframe_float = read_f32(val_ptr);
        }
    }
    else if (type_str == "int32_t")
    {
        def.is_float = false;
        if (default_types & 0x01)
        {
            def.has_system = true;
            def.system_int = read_i32(val_ptr);
        }
        if (default_types & 0x02)
        {
            def.has_airframe = true;
            def.airframe_int = read_i32(val_ptr);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// parse_parameter_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_parameter_message(const uint8_t* payload, uint16_t len, bool is_initial)
{
    if (len < 2)
        return true;

    uint8_t key_len = payload[0];
    if (static_cast<uint16_t>(1 + key_len) > len)
        return true;

    std::string key_with_type(reinterpret_cast<const char*>(payload + 1), key_len);

    auto space = key_with_type.find(' ');
    if (space == std::string::npos)
        return true;

    std::string type_str = key_with_type.substr(0, space);
    std::string key_name = key_with_type.substr(space + 1);

    const uint8_t* val_ptr = payload + 1 + key_len;
    uint16_t       val_len = len - 1 - key_len;

    ULogParameter param;
    param.key = key_name;

    if (type_str == "float" && val_len >= 4)
    {
        param.is_float    = true;
        param.value_float = read_f32(val_ptr);
    }
    else if (type_str == "int32_t" && val_len >= 4)
    {
        param.is_float  = false;
        param.value_int = read_i32(val_ptr);
    }

    if (is_initial)
    {
        initial_params_.push_back(std::move(param));
    }
    else
    {
        param.timestamp_us = last_data_timestamp_us_;
        changed_params_.push_back(std::move(param));
    }

    return true;
}

// ---------------------------------------------------------------------------
// parse_subscription_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_subscription_message(const uint8_t* payload, uint16_t len)
{
    // Format: multi_id (1 byte) + msg_id (2 bytes) + message_name (remaining)
    if (len < 4)
        return true;

    ULogSubscription sub;
    sub.multi_id = payload[0];
    sub.msg_id   = read_u16(payload + 1);

    // Message name is null-terminated.
    size_t name_len  = len - 3;
    sub.message_name = std::string(reinterpret_cast<const char*>(payload + 3), name_len);

    // Strip trailing null bytes.
    while (!sub.message_name.empty() && sub.message_name.back() == '\0')
        sub.message_name.pop_back();

    // Register subscription.
    subscriptions_.push_back(sub);

    // Create time series entry.
    auto  key       = make_data_key(sub.message_name, sub.multi_id);
    auto& ts        = data_[key];
    ts.message_name = sub.message_name;
    ts.multi_id     = sub.multi_id;

    // Link to format definition.
    auto fmt_it = formats_.find(sub.message_name);
    if (fmt_it != formats_.end())
        ts.format = &fmt_it->second;

    if (by_msg_id_.size() <= sub.msg_id)
        by_msg_id_.resize(static_cast<size_t>(sub.msg_id) + 1, nullptr);
    by_msg_id_[sub.msg_id] = &ts;

    return true;
}

// ---------------------------------------------------------------------------
// parse_unsubscription_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_unsubscription_message(const uint8_t* payload, uint16_t len)
{
    if (len < 2)
        return true;

    uint16_t msg_id = read_u16(payload);
    if (msg_id < by_msg_id_.size())
        by_msg_id_[msg_id] = nullptr;
    return true;
}

// ---------------------------------------------------------------------------
// parse_data_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_data_message(const uint8_t* payload, uint16_t len)
{
    if (len < 10)   // msg_id (2) + timestamp (8) minimum
        return true;

    uint16_t msg_id    = read_u16(payload);
    uint64_t timestamp = read_u64(payload + 2);

    last_data_timestamp_us_ = timestamp;

    ULogTimeSeries* ts = msg_id < by_msg_id_.size() ? by_msg_id_[msg_id] : nullptr;
    if (!ts)
    {
        ++unknown_msg_id_count_;
        return true;   // unknown subscription, skip
    }

    // Store the full field data (starting after msg_id), including the
    // timestamp field.  This way, field offsets from the FORMAT definition
    // map directly into the record.
    const size_t stride = ts->format && ts->format->byte_size != 0
                              ? static_cast<size_t>(ts->format->byte_size)
                              : static_cast<size_t>(len - 2);
    if (ts->rows.empty() && msg_id < rows_by_msg_id_.size())
        ts->rows.reserve(rows_by_msg_id_[msg_id], stride);
    ts->rows.append(timestamp, payload + 2, len - 2, ts->format ? ts->format->byte_size : 0);
    return true;
}

// ---------------------------------------------------------------------------
// parse_logging_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_logging_message(const uint8_t* payload, uint16_t len)
{
    if (len < 9)   // log_level (1) + timestamp (8) minimum
        return true;

    ULogLogMessage msg;
    msg.log_level    = payload[0];
    msg.timestamp_us = read_u64(payload + 1);

    size_t text_len = len - 9;
    if (text_len > 0)
        msg.message = std::string(reinterpret_cast<const char*>(payload + 9), text_len);

    // Strip trailing null bytes.
    while (!msg.message.empty() && msg.message.back() == '\0')
        msg.message.pop_back();

    log_messages_.push_back(std::move(msg));
    return true;
}

// ---------------------------------------------------------------------------
// parse_dropout_message
// ---------------------------------------------------------------------------

bool ULogReader::parse_dropout_message(const uint8_t* payload, uint16_t len)
{
    if (len < 2)
        return true;

    ULogDropout dropout;
    dropout.duration_ms  = read_u16(payload);
    dropout.timestamp_us = last_data_timestamp_us_;
    dropouts_.push_back(dropout);
    return true;
}

// ---------------------------------------------------------------------------
// parse_logging_tagged_message ('C')
// ---------------------------------------------------------------------------

bool ULogReader::parse_logging_tagged_message(const uint8_t* payload, uint16_t len)
{
    // log_level (1) + tag (2) + timestamp (8) + message
    if (len < 11)
        return true;

    ULogLogMessage msg;
    msg.log_level    = payload[0];
    msg.tag          = read_u16(payload + 1);
    msg.timestamp_us = read_u64(payload + 3);

    size_t text_len = len - 11;
    if (text_len > 0)
        msg.message = std::string(reinterpret_cast<const char*>(payload + 11), text_len);
    while (!msg.message.empty() && msg.message.back() == '\0')
        msg.message.pop_back();

    log_messages_.push_back(std::move(msg));
    return true;
}

// ---------------------------------------------------------------------------
// resolve_field_offsets
// ---------------------------------------------------------------------------

void ULogReader::resolve_field_offsets(ULogMessageFormat& fmt, int depth)
{
    size_t offset = 0;
    size_t used   = 0;   // end of the last field that is not padding
    for (auto& f : fmt.fields)
    {
        f.offset = offset;

        if (f.base_type == ULogFieldType::Nested)
        {
            // Lookup nested format to determine size.  Resolve it first: the
            // formats are visited in hash order, so a nested type may not have
            // been sized yet (the depth bound stops self-referencing formats).
            auto it = formats_.find(f.nested_type);
            if (it != formats_.end() && depth < 16)
                resolve_field_offsets(it->second, depth + 1);
            if (it != formats_.end())
                offset += it->second.byte_size * static_cast<size_t>(f.array_size);
            else
                offset += 0;   // unknown nested type
        }
        else
        {
            offset += ulog_field_size(f.base_type) * static_cast<size_t>(f.array_size);
        }
        if (!f.name.starts_with("_padding"))
            used = offset;
    }
    fmt.byte_size     = offset;
    fmt.min_byte_size = used;
}

// ---------------------------------------------------------------------------
// make_data_key
// ---------------------------------------------------------------------------

std::string ULogReader::make_data_key(const std::string& name, uint8_t multi_id)
{
    if (multi_id == 0)
        return name;
    return name + "[" + std::to_string(multi_id) + "]";
}

}   // namespace spectra::logs
