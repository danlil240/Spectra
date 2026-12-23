#pragma once

// ULogReader — PX4 ULog binary file reader for Spectra.
//
// Parses the ULog binary format (v1/v2) used by PX4 autopilot for flight log
// recording.  Extracts message definitions, parameters, info messages, logged
// data, and dropout records.
//
// ULog format reference:
//   https://docs.px4.io/main/en/dev_log/ulog_file_format.html
//
// Usage:
//   ULogReader reader;
//   if (!reader.open("/path/to/log.ulg")) {
//       // handle error via reader.last_error()
//   }
//   auto& meta = reader.metadata();
//   auto& msgs = reader.message_formats();
//
//   // Iterate logged data for a specific topic:
//   auto data = reader.data_for("vehicle_attitude");
//   for (auto& ts_row : data) {
//       double roll = ts_row.field<float>("roll");
//   }
//
// Thread-safety:
//   NOT thread-safe.  All methods must be called from the same thread.

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace spectra::logs
{

// ---------------------------------------------------------------------------
// ULog field type descriptors
// ---------------------------------------------------------------------------

enum class ULogFieldType : uint8_t
{
    Int8,
    UInt8,
    Int16,
    UInt16,
    Int32,
    UInt32,
    Int64,
    UInt64,
    Float,
    Double,
    Bool,
    Char,
    Nested,   // another ULog message type
};

// Size in bytes of a primitive ULog field type.
size_t ulog_field_size(ULogFieldType t);

// Parse a ULog type string (e.g. "float", "uint32_t", "float[3]").
// Returns the base type and array_size (1 for scalars).
ULogFieldType parse_ulog_type(const std::string& type_str, int& array_size);

// ---------------------------------------------------------------------------
// ULogField — one field in a message format definition.
// ---------------------------------------------------------------------------

struct ULogField
{
    std::string   name;
    std::string   type_str;   // original type string, e.g. "float[3]"
    ULogFieldType base_type{ULogFieldType::Float};
    int           array_size{1};   // 1 for scalars, >1 for arrays
    size_t        offset{0};       // byte offset within the message payload
    std::string   nested_type;     // non-empty if base_type == Nested
};

// ---------------------------------------------------------------------------
// ULogMessageFormat — parsed FORMAT message.
// ---------------------------------------------------------------------------

struct ULogMessageFormat
{
    std::string            name;   // e.g. "vehicle_attitude"
    std::vector<ULogField> fields;
    size_t                 byte_size{0};   // total size of one record (excluding timestamp)
    size_t min_byte_size{0};   // byte_size without trailing padding, which writers may omit
};

// ---------------------------------------------------------------------------
// ULogSubscription — maps a msg_id to a message name + multi_id.
// ---------------------------------------------------------------------------

struct ULogSubscription
{
    uint16_t    msg_id{0};
    uint8_t     multi_id{0};    // instance ID for multi-instance messages
    std::string message_name;   // references a ULogMessageFormat
};

// ---------------------------------------------------------------------------
// ULogDataRow — one timestamped data record (a view into the columnar store).
//
// Valid while the owning ULogTimeSeries is alive and unchanged.  `payload`
// holds the raw record after the msg_id (so field offsets from the FORMAT
// definition index it directly), always exactly the series stride long:
// records the log trimmed short are zero-padded.
// ---------------------------------------------------------------------------

struct ULogDataRow
{
    uint64_t                 timestamp_us{0};   // microseconds since boot
    std::span<const uint8_t> payload;           // raw field data (incl. timestamp field)

    // Extract a typed field value at byte offset within payload.
    template <typename T>
    T field_at(size_t byte_offset) const
    {
        T val{};
        if (byte_offset + sizeof(T) <= payload.size())
            std::memcpy(&val, payload.data() + byte_offset, sizeof(T));
        return val;
    }
};

// ---------------------------------------------------------------------------
// ULogRows — the records of one subscription, stored in columns: one
// timestamp vector and one contiguous byte arena with a fixed stride (the
// message size).  No per-record allocation.  operator[] and iteration return
// ULogDataRow views by value.
// ---------------------------------------------------------------------------

class ULogRows
{
   public:
    class const_iterator
    {
       public:
        using iterator_category = std::input_iterator_tag;
        using value_type        = ULogDataRow;
        using difference_type   = std::ptrdiff_t;
        using pointer           = void;
        using reference         = ULogDataRow;

        const_iterator() = default;
        const_iterator(const ULogRows* rows, size_t i) : rows_(rows), i_(i) {}

        ULogDataRow     operator*() const { return (*rows_)[i_]; }
        const_iterator& operator++()
        {
            ++i_;
            return *this;
        }
        const_iterator operator++(int)
        {
            const_iterator t = *this;
            ++i_;
            return t;
        }
        bool operator==(const const_iterator& o) const { return i_ == o.i_; }
        bool operator!=(const const_iterator& o) const { return i_ != o.i_; }

       private:
        const ULogRows* rows_{nullptr};
        size_t          i_{0};
    };

    size_t size() const noexcept { return timestamps_.size(); }
    bool   empty() const noexcept { return timestamps_.empty(); }

    ULogDataRow operator[](size_t i) const
    {
        return {timestamps_[i], std::span<const uint8_t>(arena_.data() + i * stride_, stride_)};
    }
    ULogDataRow front() const { return (*this)[0]; }
    ULogDataRow back() const { return (*this)[size() - 1]; }

    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }

    // Bytes per record in the arena (0 until the first record).
    size_t stride() const noexcept { return stride_; }

    // The timestamp column.
    std::span<const uint64_t> timestamps() const noexcept { return timestamps_; }

    // Heap bytes held by the two columns (capacity, not size).
    size_t memory_bytes() const noexcept
    {
        return timestamps_.capacity() * sizeof(uint64_t) + arena_.capacity();
    }

   private:
    friend class ULogReader;

    // Append one record.  The first call fixes the stride to `stride_hint`
    // (or `len` when the hint is 0); longer records are cut and shorter ones
    // zero-padded to the stride.
    void append(uint64_t ts, const uint8_t* data, size_t len, size_t stride_hint)
    {
        if (stride_ == 0)
            stride_ = stride_hint != 0 ? stride_hint : len;
        timestamps_.push_back(ts);
        const size_t at = arena_.size();
        arena_.resize(at + stride_);   // value-initialised: zero padding
        if (len != 0 && stride_ != 0)
            std::memcpy(arena_.data() + at, data, len < stride_ ? len : stride_);
    }

    // Room for `rows` records in all, so that a long topic is not copied as it grows.
    void reserve(size_t rows, size_t stride)
    {
        timestamps_.reserve(rows);
        arena_.reserve(rows * stride);
    }

    void shrink_to_fit()
    {
        timestamps_.shrink_to_fit();
        arena_.shrink_to_fit();
    }

    std::vector<uint64_t> timestamps_;
    std::vector<uint8_t>  arena_;
    size_t                stride_{0};
};

// ---------------------------------------------------------------------------
// ULogTimeSeries — all data rows for one subscription (topic + multi_id).
// ---------------------------------------------------------------------------

struct ULogTimeSeries
{
    std::string              message_name;
    uint8_t                  multi_id{0};
    const ULogMessageFormat* format{nullptr};   // non-owning pointer
    ULogRows                 rows;

    // Convenience: extract a named float field as parallel arrays.
    // Returns {timestamps_sec, values}.  Empty if field not found.
    std::pair<std::vector<float>, std::vector<float>> extract_field(
        const std::string& field_name) const;

    // Extract an array field element (e.g. "q[0]" from float[4] q).
    std::pair<std::vector<float>, std::vector<float>> extract_array_element(
        const std::string& field_name,
        int                index) const;
};

// ---------------------------------------------------------------------------
// ULogInfoMessage — key-value info from the log header.
// ---------------------------------------------------------------------------

using ULogValue =
    std::variant<int32_t, uint32_t, int64_t, uint64_t, float, double, bool, std::string>;

struct ULogInfoMessage
{
    std::string key;
    std::string type_str;   // e.g. "char[40]", "uint32_t"
    ULogValue   value;

    // Convenience accessors.
    std::string as_string() const;
    int64_t     as_int() const;
    double      as_double() const;
};

// ---------------------------------------------------------------------------
// ULogParameter — logged parameter (initial or changed).
// ---------------------------------------------------------------------------

struct ULogParameter
{
    std::string key;
    float       value_float{0.0f};
    int32_t     value_int{0};
    bool        is_float{true};
    uint64_t    timestamp_us{0};   // 0 for initial parameters
};

// ---------------------------------------------------------------------------
// ULogDropout — logged data dropout event.
// ---------------------------------------------------------------------------

struct ULogDropout
{
    uint16_t duration_ms{0};
    uint64_t timestamp_us{0};   // last data timestamp seen before the dropout
};

// ---------------------------------------------------------------------------
// ULogParameterDefault — default values from a parameter-default ('Q') record.
// ---------------------------------------------------------------------------

struct ULogParameterDefault
{
    bool    is_float{true};
    float   system_float{0.0f};
    int32_t system_int{0};
    bool    has_system{false};   // bit 0 of default_types
    float   airframe_float{0.0f};
    int32_t airframe_int{0};
    bool    has_airframe{false};   // bit 1 of default_types
};

// ---------------------------------------------------------------------------
// ULogLogMessage — text log entry from the flight controller.
// ---------------------------------------------------------------------------

struct ULogLogMessage
{
    uint64_t    timestamp_us{0};
    uint8_t     log_level{0};   // '0'=EMERG .. '7'=DEBUG
    uint16_t    tag{0};         // 0 for untagged records
    std::string message;

    // Severity name.
    const char* level_name() const;
};

// ---------------------------------------------------------------------------
// ULogMetadata — summary information about the log file.
// ---------------------------------------------------------------------------

struct ULogMetadata
{
    std::string path;
    uint8_t     version{0};         // ULog version (1 or 2)
    uint64_t    timestamp_us{0};    // logging start time (microseconds)
    uint64_t    start_time_us{0};   // first data timestamp, not before the header's
    uint64_t    end_time_us{0};     // last data timestamp
    uint64_t    duration_us{0};     // end - start

    size_t   message_count{0};      // total data messages
    size_t   dropout_count{0};      // number of dropout events
    uint32_t total_dropout_ms{0};   // cumulative dropout time

    // Flag Bits record ('B'); all zero when the log has none.
    std::array<uint8_t, 8> compat_flags{};
    std::array<uint8_t, 8> incompat_flags{};

    // File offsets where appended data (a crash dump, say) starts; empty for
    // most logs.
    std::vector<uint64_t> appended_offsets;
    bool                  appended_offsets_invalid{false};   // some pointed outside the file

    // Bytes skipped because they are not valid ULog records, and the number of
    // separate places.  The record next to a damaged block is skipped with it.
    uint64_t corrupt_bytes{0};
    size_t   corrupt_blocks{0};

    // Unfinished last record of the log (or of a section before appended data).
    // Normal for a log that stopped with the power, so not damage.
    uint64_t truncated_bytes{0};

    bool damaged() const noexcept { return corrupt_bytes > 0 || appended_offsets_invalid; }

    // One sentence on the damage for the user; empty when !damaged().
    std::string damage_summary() const;

    double duration_sec() const noexcept { return static_cast<double>(duration_us) * 1e-6; }

    double start_time_sec() const noexcept { return static_cast<double>(start_time_us) * 1e-6; }

    double end_time_sec() const noexcept { return static_cast<double>(end_time_us) * 1e-6; }
};

// ---------------------------------------------------------------------------
// ULogReader — main ULog file reader.
// ---------------------------------------------------------------------------

class ULogReader
{
   public:
    ULogReader();
    ~ULogReader();

    // Non-copyable, movable.
    ULogReader(const ULogReader&)            = delete;
    ULogReader& operator=(const ULogReader&) = delete;
    ULogReader(ULogReader&&)                 = default;
    ULogReader& operator=(ULogReader&&)      = default;

    // ------------------------------------------------------------------
    // Open / Close
    // ------------------------------------------------------------------

    // Open a ULog file at `file_path`.
    // Returns true on success; on failure sets last_error() and returns false.
    bool open(const std::string& file_path);

    // Close the currently open log and release all resources.
    void close();

    // True if a log file is currently open and parsed.
    bool is_open() const noexcept;

    // Incremented whenever the loaded content is replaced (close() / open()),
    // so caches derived from it (e.g. a sorted parameter order) can tell a
    // re-opened file from the one they were built for, even at the same path.
    uint64_t generation() const noexcept { return generation_; }

    // Make generation() greater than `g`.  Used when this reader replaces
    // another one by move assignment, so a cache built for the replaced
    // content never matches the new content.
    void ensure_generation_above(uint64_t g) noexcept
    {
        if (generation_ <= g)
            generation_ = g + 1;
    }

    // Optional hooks for open() on a worker thread (both may be null).
    // `bytes_parsed` receives the parsed byte offset per message (relaxed
    // stores, no locking) and the file size once parsing completes.  Setting
    // `*cancel` makes open() stop promptly and fail with last_error()
    // "cancelled".  The pointers are used only during open() and are cleared
    // when it returns; they must outlive that call.
    void set_load_hooks(std::atomic<uint64_t>*   bytes_parsed,
                        const std::atomic<bool>* cancel) noexcept
    {
        progress_ = bytes_parsed;
        cancel_   = cancel;
    }

    // ------------------------------------------------------------------
    // Metadata
    // ------------------------------------------------------------------

    const ULogMetadata& metadata() const noexcept;

    // ------------------------------------------------------------------
    // Message formats
    // ------------------------------------------------------------------

    // All parsed FORMAT definitions, keyed by message name.
    const std::unordered_map<std::string, ULogMessageFormat>& message_formats() const noexcept;

    // Lookup a specific format by name.
    const ULogMessageFormat* format(const std::string& name) const;

    // ------------------------------------------------------------------
    // Subscriptions (topics)
    // ------------------------------------------------------------------

    // All subscription records (msg_id → topic + multi_id).
    const std::vector<ULogSubscription>& subscriptions() const noexcept;

    // List of unique topic names that have logged data.
    std::vector<std::string> topic_names() const;

    // True if the log contains data for the given topic name.
    bool has_topic(const std::string& name) const;

    // Data records skipped because their msg_id had no (or a removed)
    // subscription, counted over the last open().
    size_t unknown_msg_id_count() const noexcept { return unknown_msg_id_count_; }

    // Number of distinct topics.
    size_t topic_count() const noexcept;

    // ------------------------------------------------------------------
    // Data access
    // ------------------------------------------------------------------

    // Get the time series for a given topic + multi_id (default 0).
    const ULogTimeSeries* data_for(const std::string& topic, uint8_t multi_id = 0) const;

    // Get all time series (keyed by "topic_name" or "topic_name[multi_id]").
    const std::map<std::string, ULogTimeSeries>& all_data() const noexcept;

    // ------------------------------------------------------------------
    // Info messages / parameters
    // ------------------------------------------------------------------

    const std::vector<ULogInfoMessage>& info_messages() const noexcept;
    const std::vector<ULogParameter>&   parameters() const noexcept;
    const std::vector<ULogParameter>&   changed_parameters() const noexcept;
    const std::vector<ULogDropout>&     dropouts() const noexcept;
    const std::vector<ULogLogMessage>&  log_messages() const noexcept;

    // Default value recorded for a parameter ('Q' record); nullptr if none.
    const ULogParameterDefault* parameter_default(const std::string& name) const;

    // Lookup a specific info key (e.g. "sys_name", "ver_hw").
    std::optional<ULogInfoMessage> info(const std::string& key) const;

    // Convenience: get info key as string (empty if not found).
    std::string info_string(const std::string& key) const;

    // ------------------------------------------------------------------
    // Error handling
    // ------------------------------------------------------------------

    const std::string& last_error() const noexcept;
    void               clear_error() noexcept;

   private:
    bool open_impl(const std::string& file_path);

    // Internal parsing stages.
    bool parse_header(const uint8_t* data, size_t size);
    bool parse_flag_bits(const uint8_t* payload, uint16_t len);
    bool parse_definitions(const uint8_t* data, size_t size, size_t& offset);

    // Parses the data records in [offset, limit).  False only when cancelled.
    bool parse_data_section(const uint8_t* data, size_t limit, size_t offset);
    void dispatch_data_record(uint8_t type, const uint8_t* payload, uint16_t len);

    // ── Record framing (damaged logs) ──
    //
    // ULog records have no checksum, so a record is taken as real when the
    // headers from it onwards make sense.  Strong: the type's own rules hold
    // (known msg_id with the exact record size, a key in the right form, the
    // sync magic, ...).  Weak: possible, e.g. an unknown record type, which a
    // reader must accept.  Bad: cannot be a record.
    enum class Framing : uint8_t
    {
        Bad,
        Weak,
        Strong,
    };

    Framing classify_record(const uint8_t* data, size_t offset, size_t limit) const;

    // True when the records from `offset` lead to a Strong one (or to the end)
    // without meeting a Bad one.  The chain walked is remembered, so calling
    // this for every record stays linear.
    bool framed(const uint8_t* data, size_t offset, size_t limit);

    // First offset >= from where records start again: at or after a sync
    // magic, or where several Strong records follow each other.  `limit` when
    // there is none.  One pass over the bytes.
    size_t find_next_record(const uint8_t* data, size_t from, size_t limit) const;

    // Handles damage at `offset`: finds where records start again, counts the
    // bytes skipped and returns the new offset (`limit` when nothing follows).
    size_t skip_damage(const uint8_t* data, size_t offset, size_t limit);

    bool cancelled();

    bool parse_format_message(const uint8_t* payload, uint16_t len);
    bool parse_info_message(const uint8_t* payload, uint16_t len);
    bool parse_multi_info_message(const uint8_t* payload, uint16_t len);
    bool parse_parameter_message(const uint8_t* payload, uint16_t len, bool is_initial);
    bool parse_parameter_default_message(const uint8_t* payload, uint16_t len);
    bool parse_logging_tagged_message(const uint8_t* payload, uint16_t len);
    bool parse_subscription_message(const uint8_t* payload, uint16_t len);
    bool parse_unsubscription_message(const uint8_t* payload, uint16_t len);
    bool parse_data_message(const uint8_t* payload, uint16_t len);
    bool parse_logging_message(const uint8_t* payload, uint16_t len);
    bool parse_dropout_message(const uint8_t* payload, uint16_t len);

    // Resolve field offsets for a message format after all formats are parsed
    // (nested formats first; `depth` bounds the recursion).
    void resolve_field_offsets(ULogMessageFormat& fmt, int depth = 0);

    // Build a lookup key for data access.
    static std::string make_data_key(const std::string& name, uint8_t multi_id);

    ULogMetadata metadata_;

    // Parsed content.
    std::unordered_map<std::string, ULogMessageFormat> formats_;
    std::vector<ULogSubscription>                      subscriptions_;
    std::map<std::string, ULogTimeSeries>              data_;

    // msg_id → series (nullptr when unsubscribed); points into data_ nodes.
    std::vector<ULogTimeSeries*> by_msg_id_;
    // While reading: how many records each message ID has, as far as the file is undamaged.
    std::vector<size_t> rows_by_msg_id_;
    void                count_rows(const uint8_t* data, size_t limit, size_t offset);
    size_t                       unknown_msg_id_count_{0};

    std::vector<ULogInfoMessage> info_messages_;
    std::vector<ULogParameter>   initial_params_;
    std::vector<ULogParameter>   changed_params_;
    std::vector<ULogDropout>     dropouts_;
    std::vector<ULogLogMessage>  log_messages_;

    std::unordered_map<std::string, ULogParameterDefault> parameter_defaults_;
    uint64_t                                              last_data_timestamp_us_{0};
    size_t framed_until_{0};   // framed() has accepted the chain up to here

    std::atomic<uint64_t>*   progress_{nullptr};   // see set_load_hooks()
    const std::atomic<bool>* cancel_{nullptr};

    bool        open_{false};
    uint64_t    generation_{0};
    std::string last_error_;
};

}   // namespace spectra::logs
