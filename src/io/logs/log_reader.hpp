#pragma once

// LogReader — format-neutral access to recorded log files (ULog, MCAP, ...).
//
// A reader opens one file and exposes every plottable scalar and every text with
// few different values (a state) it contains as a
// LogField: a topic (message / channel name) plus a field path inside it,
// using "." for nested messages and "[i]" for array elements, e.g.
//   topic "vehicle_attitude", path "q[0]"
//   topic "/imu",             path "angular_velocity.x"
// read() returns the field's samples as timestamps in seconds (double, so
// epoch and boot times keep full precision) and values as double (GPS degrees,
// counters and 32-bit integers do not fit a float).
//
// Readers report failures through return values and last_error().  Only open()
// may throw, when memory runs out for example: try_open() does not.  Not
// thread-safe: use one reader from one thread at a time.

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra::logs
{

struct LogField
{
    std::string topic;                  // message / channel name (first tree level)
    std::string path;                   // field inside the topic: "a.b", "arr[2]"
    std::string type;                   // source type name, e.g. "float", "uint32_t", "float64"
    std::string unit;                   // empty when the format carries no units
    size_t      sample_count = 0;       // number of samples read() returns
    bool        text         = false;   // words: LogSeries::names
    // What the numbers of an enum are called, where the format says so.
    std::vector<std::pair<double, std::string>> value_names{};

    // "topic/path" — used as the default series label.
    std::string full_name() const;
};

// A field that is in the file but not in fields(), and why.
struct LeftOutField
{
    std::string topic;
    std::string path;
    std::string reason;
};

struct LogSeries
{
    std::vector<double> time;     // seconds; non-decreasing per field
    std::vector<double> values;   // same length as time
    // Of a text field: the different texts.  A value is an index into them, NaN where the
    // text is empty.
    std::vector<std::string> names;
};

// For an open() that runs on a worker thread; either pointer may be null, and
// both must outlive the call.
struct LoadHooks
{
    // Receives how far open() is, in bytes of the file.
    std::atomic<uint64_t>* bytes_read = nullptr;
    // Once set, open() stops soon and fails with last_error() "cancelled".
    const std::atomic<bool>* cancel = nullptr;
};

class LogReader
{
   public:
    virtual ~LogReader() = default;

    // Short format name, e.g. "ULog".
    virtual std::string_view format_name() const = 0;

    // Open and index `path`.  Returns false and sets last_error() on failure.
    virtual bool open(const std::string& path) = 0;

    // The same, and also false when open() throws.
    bool try_open(const std::string& path);

    // Used by the next open().  A reader may ignore them.
    void set_load_hooks(LoadHooks hooks) { hooks_ = hooks; }

    // Every plottable field, grouped by topic (topics appear contiguously).
    virtual const std::vector<LogField>& fields() const = 0;

    // Read all samples of fields()[field_index] into `out` (replacing its
    // contents).  Returns false and sets last_error() if the index is invalid
    // or the data cannot be decoded.
    virtual bool read(size_t field_index, LogSeries& out) const = 0;

    // Samples with t0 <= time <= t1.  The default reads the whole field and
    // filters; readers with an index can do better.
    virtual bool read_range(size_t field_index, double t0, double t1, LogSeries& out) const;

    // What open() could not read, e.g. channels skipped because their message
    // encoding is not supported.  Shown in the log browser.
    const std::vector<std::string>& warnings() const { return warnings_; }

    // Fields that are not listed on purpose, e.g. long arrays.  Sorted by
    // topic, and so are the fields() of a reader that leaves some out.
    const std::vector<LeftOutField>& left_out() const { return left_out_; }

    const std::string& path() const { return path_; }
    const std::string& last_error() const { return error_; }

    // Index of the field with this topic and path, if any.
    std::optional<size_t> find_field(std::string_view topic, std::string_view path) const;
    // The same, when it holds numbers (not LogField::text).
    std::optional<size_t> find_number_field(std::string_view topic, std::string_view path) const;

   protected:
    bool fail(std::string message) const
    {
        error_ = std::move(message);
        return false;
    }

    std::string               path_;
    std::vector<std::string>  warnings_;
    std::vector<LeftOutField> left_out_;
    mutable std::string       error_;
    LoadHooks                 hooks_;
};

// Whether LogField::type is an integer or bool type of a ULog ("uint8_t", "bool").
bool is_whole_number_type(std::string_view type);

// ─── Field tree (for browsers) ──────────────────────────────────────────────

// A node of the topic → path-segment tree built from LogReader::fields().
// Path segments are split on "." (array suffixes stay on their segment, so
// "poses[0].position.x" becomes poses[0] → position → x).
struct LogFieldNode
{
    std::string               name;                // segment label (topic name at depth 1)
    int                       field_index  = -1;   // leaf: index into fields(); -1 for groups
    size_t                    sample_count = 0;    // leaf: field's count; group: max of children
    std::vector<LogFieldNode> children;            // in first-seen order
};

// Root node (empty name) whose children are the topics.
LogFieldNode build_field_tree(const std::vector<LogField>& fields);

// Case-insensitive match of `filter` against "topic/path": every
// whitespace-separated word of it must occur.  An empty filter matches
// everything.
bool field_matches_filter(const LogField& field, std::string_view filter);

}   // namespace spectra::logs
