#pragma once

// The command line of spectra-px4, read by the program itself and by the PX4
// add-on when Spectra is started for it (spectra --addon PX4 ...).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/mavlink/mavlink_transport.hpp"

namespace spectra::px4
{

struct Px4AppConfig
{
    std::string ulog_file;      // optional: open this ULog on launch
    std::string compare_file;   // optional (--compare): second log shown against ulog_file
    std::string host{"127.0.0.1"};
    uint16_t    port{14540};
    bool        port_from_cli{false};   // --port was given: goes before the session's link
    // Connection string of --link; without it the link listens for UDP on `port`.
    std::optional<MavlinkEndpoint> link;

    bool auto_connect{false};

    // What the live link may send (see Px4Bridge).  The *_from_cli flags keep
    // the session from changing them.
    bool   send_heartbeat{false};
    bool   rate_requests{true};
    bool   send_heartbeat_from_cli{false};
    bool   rate_requests_from_cli{false};
    double time_window_s{60.0};

    // When true, use ChunkedLineSeries for plotting (efficient for large
    // ULog files and long-running live sessions).  Default: false.
    bool use_chunked{false};

    // Memory budget (bytes) for chunked series.  0 = unlimited.
    size_t chunked_memory_budget{0};

    // True when --window-s was given: the session's history window then does
    // not override it.
    bool window_from_cli{false};

    // --export-csv OUT: write the fields of `export_csv` from `ulog_file` to
    // OUT and exit without opening a window.  Empty means the normal app.
    std::string         export_csv_path;
    Px4CsvExportOptions export_csv;

    // Options that were given and that the PX4 add-on has no use for (--host,
    // --chunked, --budget): accepted, so old scripts keep working.
    std::vector<std::string> unused_options;
};

// Reads the options after argv[0].  `error_out` holds the usage text for
// --help, else what is wrong with the command line.
Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out);
// The same for the arguments alone, without a program name.
Px4AppConfig parse_px4_args(const std::vector<std::string>& args, std::string& error_out);

// True for the file name extensions of a ULog (.ulg, .ulog).
bool is_ulog_path(const std::string& path);

}   // namespace spectra::px4
