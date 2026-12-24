#include "adapters/px4/px4_launch.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string_view>

namespace spectra::px4
{

bool is_ulog_path(const std::string& path)
{
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".ulg" || ext == ".ulog";
}

Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out)
{
    Px4AppConfig cfg;

    static const char* const kUsage =
        "Usage: spectra-px4 [options] [FILE.ulg]\n"
        "  --ulog FILE         Open ULog file on launch\n"
        "  --compare FILE      Open a second ULog to compare with the first\n"
        "  --host HOST         Unused (kept for compatibility); the link listens on all "
        "interfaces\n"
        "  --port PORT         MAVLink UDP listen port (default 14540; 14550 = GCS link)\n"
        "  --connect           Auto-connect to MAVLink on launch\n"
        "  --link LINK         Connect to this MAVLink link on launch:\n"
        "                        udp://:PORT          listen for UDP (same as --port --connect)\n"
        "                        udpout://HOST:PORT   send to a UDP address\n"
        "                        tcp://HOST:PORT      TCP client\n"
        "                        serial://DEVICE:BAUD serial port (/dev/ttyACM0, COM3)\n"
        "  --heartbeat         Send a ground station heartbeat (the vehicle then counts this\n"
        "                      link as its data link; off by default)\n"
        "  --no-heartbeat      Do not send it, whatever the last session did\n"
        "  --no-rate-requests  Do not offer message rate requests\n"
        "  --window-s SEC      History window for real-time plots (default 60)\n"
        "  --chunked           Unused (kept for compatibility)\n"
        "  --budget BYTES      Unused (kept for compatibility)\n"
        "  --export-csv OUT    Write fields of LOG.ulg to OUT as CSV and exit (no window)\n"
        "  --topics T.F [...]  Fields to export as topic.field (vehicle_attitude.q[0],\n"
        "                      sensor_gps[1].lat), up to the next option\n"
        "  --t0 SEC --t1 SEC   Export only this range (seconds since the log start)\n"
        "  --resample HZ       Uniform grid with sample-and-hold (default: union of timestamps)\n"
        "  --boot-time         Times in seconds since boot, as logged\n"
        "  --help              Show this help\n";

    auto parse_number = [&error_out](const std::string& opt, const char* text, double& out)
    {
        char*        end = nullptr;
        const double v   = std::strtod(text, &end);
        if (end == text || *end != '\0' || !std::isfinite(v))
        {
            error_out = "Invalid number for " + opt + ": '" + text + "'";
            return false;
        }
        out = v;
        return true;
    };

    auto take_log = [&](const std::string& path)
    {
        if (!cfg.ulog_file.empty())
        {
            error_out = "Two logs given, " + cfg.ulog_file + " and " + path
                        + ": open the second one with --compare";
            return false;
        }
        cfg.ulog_file = path;
        return true;
    };

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];

        if (arg == "--help" || arg == "-h")
        {
            error_out = kUsage;
            return cfg;
        }

        if (arg == "--ulog" && i + 1 < argc)
        {
            if (!take_log(argv[++i]))
                return cfg;
        }
        else if (arg == "--compare")
        {
            if (i + 1 >= argc)
            {
                error_out = "--compare needs a ULog file";
                return cfg;
            }
            cfg.compare_file = argv[++i];
        }
        else if (arg == "--host" && i + 1 < argc)
        {
            cfg.host = argv[++i];
            cfg.unused_options.push_back(arg);
        }
        else if (arg == "--port" && i + 1 < argc)
        {
            double port = 0.0;
            if (!parse_number(arg, argv[++i], port))
                return cfg;
            if (port < 1.0 || port > 65535.0 || port != std::floor(port))
            {
                error_out = "--port needs a UDP port, 1 to 65535";
                return cfg;
            }
            cfg.port          = static_cast<uint16_t>(port);
            cfg.port_from_cli = true;
        }
        else if (arg == "--connect")
        {
            cfg.auto_connect = true;
        }
        else if (arg == "--link")
        {
            if (i + 1 >= argc)
            {
                error_out = "--link needs a connection, e.g. udp://:14540";
                return cfg;
            }
            std::string problem;
            cfg.link = parse_mavlink_endpoint(argv[++i], problem);
            if (!cfg.link)
            {
                error_out = "--link: " + problem;
                return cfg;
            }
            cfg.auto_connect = true;
        }
        else if (arg == "--heartbeat" || arg == "--no-heartbeat")
        {
            cfg.send_heartbeat          = arg == "--heartbeat";
            cfg.send_heartbeat_from_cli = true;
        }
        else if (arg == "--no-rate-requests")
        {
            cfg.rate_requests          = false;
            cfg.rate_requests_from_cli = true;
        }
        else if (arg == "--window-s" && i + 1 < argc)
        {
            double seconds = 0.0;
            if (!parse_number(arg, argv[++i], seconds))
                return cfg;
            if (seconds <= 0.0)
            {
                error_out = "--window-s needs a time above 0 seconds";
                return cfg;
            }
            cfg.time_window_s   = seconds;
            cfg.window_from_cli = true;
        }
        else if (arg == "--chunked")
        {
            cfg.use_chunked = true;
            cfg.unused_options.push_back(arg);
        }
        else if (arg == "--budget" && i + 1 < argc)
        {
            cfg.chunked_memory_budget = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
            cfg.unused_options.push_back(arg);
        }
        else if (arg == "--export-csv")
        {
            if (i + 1 >= argc)
            {
                error_out = "--export-csv needs an output file";
                return cfg;
            }
            cfg.export_csv_path = argv[++i];
        }
        else if (arg == "--topics")
        {
            while (i + 1 < argc && std::string_view(argv[i + 1]).substr(0, 2) != "--")
                cfg.export_csv.columns.emplace_back(argv[++i]);
        }
        else if (arg == "--t0" || arg == "--t1" || arg == "--resample")
        {
            if (i + 1 >= argc)
            {
                error_out = arg + " needs a number";
                return cfg;
            }
            double v = 0.0;
            if (!parse_number(arg, argv[++i], v))
                return cfg;
            if (arg == "--t0")
                cfg.export_csv.t0_s = v;
            else if (arg == "--t1")
                cfg.export_csv.t1_s = v;
            else if (v > 0.0)
                cfg.export_csv.resample_hz = v;
            else
            {
                error_out = "--resample needs a positive rate in Hz";
                return cfg;
            }
        }
        else if (arg == "--boot-time")
        {
            cfg.export_csv.boot_time = true;
        }
        else if (arg.size() > 1 && arg[0] == '-')
        {
            error_out = "Unknown or incomplete option: " + arg + "\n" + kUsage;
            return cfg;
        }
        else if (!is_ulog_path(arg))
        {
            error_out = "Not a ULog file (.ulg, .ulog): " + arg;
            return cfg;
        }
        else if (!take_log(arg))
        {
            return cfg;
        }
    }

    if (!cfg.compare_file.empty() && cfg.ulog_file.empty())
    {
        error_out = "--compare needs a log to compare with (FILE.ulg or --ulog FILE)";
        return cfg;
    }

    if (!cfg.export_csv_path.empty())
    {
        if (cfg.ulog_file.empty())
            error_out = "--export-csv needs a ULog file (FILE.ulg or --ulog FILE)";
        else if (cfg.export_csv.columns.empty())
            error_out = "--export-csv needs --topics topic.field [topic.field ...]";
        else if (cfg.export_csv.t0_s && cfg.export_csv.t1_s
                 && *cfg.export_csv.t0_s > *cfg.export_csv.t1_s)
            error_out = "--t0 must not be after --t1";
    }
    else if (!cfg.export_csv.columns.empty() || cfg.export_csv.t0_s || cfg.export_csv.t1_s
             || cfg.export_csv.resample_hz > 0.0 || cfg.export_csv.boot_time)
    {
        error_out = "--topics, --t0, --t1, --resample and --boot-time need --export-csv OUT";
    }

    return cfg;
}

Px4AppConfig parse_px4_args(const std::vector<std::string>& args, std::string& error_out)
{
    std::vector<std::string> copy = args;
    std::string              program("spectra-px4");
    std::vector<char*>       argv{program.data()};
    for (std::string& a : copy)
        argv.push_back(a.data());
    return parse_px4_args(static_cast<int>(argv.size()), argv.data(), error_out);
}

}   // namespace spectra::px4
