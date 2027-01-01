#pragma once

// data_binding.hpp — layout data-binding URIs.
//
// A layout file (File > Save Layout) stores, for every series, where its data
// came from instead of the samples themselves.  The source is a URI:
//
//   topic://<topic name>                  live Spectra topic, e.g. topic://imu/accel_x
//   csv://<file name>[?x=<column>[&dates=dmy|mdy]]#<column>
//                                         y column of a CSV file (x column optional;
//                                         without it x is the row index; dates: the
//                                         order of x dates that read both ways)
//   ulog://<topic>[/<multi_id>].<field>   PX4 ULog field of the open log, e.g.
//                                         ulog://vehicle_attitude.q[0] or
//                                         ulog://sensor_gps/1.lat (instance 1)
//   log://<topic>.<field>                 field of another recording (MCAP, ROS 2
//                                         bag) that is open, e.g.
//                                         log:///imu.angular_velocity.x
//
// The fields of a log can name its file too: ulog://<topic>.<field>?file=<path>.
// Those of an open log do, and in a layout file those of a layout that uses several
// logs (keep_log_files()).
// x can be computed from columns: csv://<file name>?xformula=sec + nanosec / 1e9#<column>
// (ui/data/csv_x_formula.hpp).
// "read" of a CSV file says how to read it where the user chose that:
// csv://<file name>?read=header:6;separator:tab#<column> (csv_options_text()).
// "x" of a log is the field that is on x, of the same file:
// ulog://<topic>.<field>?x=<topic>.<field>. Without it x is the time. "z" is the third
// coordinate of a point, in the same way, or "time": ulog://<topic>.<field>?x=<topic>.<field>
// &z=<topic>.<field>.  A 2D plot that shows a 3D one flat has it too: "x" is the field on its x
// axis, the first one that on its y axis and "z" the one that it does not show
// (core/flat_view.hpp).  "steps" holds the transforms
// applied to the data since it was read (ui/commands/transform_steps.hpp): csv://<file
// name>?x=<column>&steps=Scale:2#<column>, ulog://<topic>.<field>?steps=Scale:2.
//
// Components are percent-encoded where needed ('%', '#', '?', '&', '=' and
// control characters), so file and column names may contain any character.
// While its series is open, a binding names the CSV file by its full path.  A
// layout file stores the name only, so a teammate's copy in another directory
// still matches; with a path where the name alone would find another file
// (keep_csv_files()).  See docs/layouts.md.

#include <optional>
#include <string>
#include <string_view>

namespace spectra
{

enum class BindingScheme
{
    Topic,
    Csv,
    Ulog,
    Log,
};

struct DataBinding
{
    BindingScheme scheme = BindingScheme::Topic;
    // topic: topic name.  csv: file name.  ulog, log: topic (message) name.
    std::string source;
    // csv: y column.  ulog, log: field path.  topic: unused.
    std::string field;
    // csv: x column ("" = row index).  ulog, log: the field on x, of x_source ("" = the time).
    std::string x_field;
    // csv: "dmy" or "mdy" when the dates of the x column can be read either way
    // (10/03/2024): how they were read.  "" otherwise.
    std::string x_dates;
    // csv, ulog, log: the transforms applied to the column.  "" = none.
    std::string steps{};
    // csv: the options the file is read with.  "" = automatic.
    std::string read{};
    // csv: x is computed from other columns with this formula, instead of x_field
    // (ui/data/csv_x_formula.hpp).
    std::string x_formula{};
    // ulog, log: the file, or its name.  "" = the log opened last that has the field.
    std::string file{};
    // ulog, log: the topic of the field on x.  "" = x is the time.
    std::string x_source{};
    // ulog, log: the field that is the third coordinate and its topic.  "" = none; the field
    // Z_TIME without a topic = the time.
    std::string z_field{};
    std::string z_source{};

    static constexpr const char* Z_TIME = "time";

    bool operator==(const DataBinding&) const = default;
};

// URI scheme name without "://" ("topic", "csv", "ulog", "log").
const char* binding_scheme_name(BindingScheme scheme);

// Parses a binding URI.  Returns nullopt (and a reason in *error) for an empty
// or malformed URI or an unknown scheme.
std::optional<DataBinding> parse_data_binding(std::string_view uri, std::string* error = nullptr);

// Formats a binding as a URI; parse_data_binding(format_data_binding(b)) == b.
std::string format_data_binding(const DataBinding& binding);

// Percent-encodes a component of such a text, and back: nothing when a '%' is not followed
// by two hex digits.
std::string                encode_component(std::string_view s);
std::optional<std::string> decode_component(std::string_view s);

// Shorthands for the bindings recorded when series are created.
std::string topic_binding_uri(std::string_view topic_name);
std::string csv_binding_uri(std::string_view file_name,
                            std::string_view x_column,
                            std::string_view y_column);

// "imu.csv" of "/runs/1/imu.csv", and "imu" of it.
std::string_view csv_file_name(std::string_view source);
std::string_view csv_file_stem(std::string_view source);
// True when two sources of csv:// bindings are one file: the same path, or the
// same name when one of them has no folder (files of earlier versions).
bool same_csv_source(std::string_view a, std::string_view b);
// The same for two binding URIs: same_csv_source() and all that follows it.
bool same_csv_binding(std::string_view a, std::string_view b);
// The file that a binding reads, a CSV file or a log; "" when it names none.
const std::string& binding_file(const DataBinding& binding);
// What it reads there, as the Data panel names it: a column, "gps[1].alt" of a log, or
// "gps.lat over gps.lon".
std::string binding_field(const DataBinding& binding);
// Whether it reads the file at @p path (with '/'); "": a log that it does not name.
bool reads_file(const DataBinding& binding, std::string_view path);

}   // namespace spectra
