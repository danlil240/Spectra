#include "ros_start_config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <system_error>
#include <type_traits>

namespace spectra::adapters::ros2
{

namespace
{

struct Layout
{
    const char*              name;
    std::vector<const char*> panels;
};

const std::vector<Layout>& layouts()
{
    static const std::vector<Layout> all{
        {"default", {"ros.topic_list", "ros.topic_echo", "ros.topic_stats"}},
        {"plot-only", {}},
        {"debug", {"ros.topic_list", "ros.topic_echo", "ros.topic_stats", "ros.log_viewer"}},
        {"monitor", {"ros.topic_list", "ros.topic_stats", "ros.diagnostics"}},
        {"bag-review", {"ros.bag_playback", "ros.bag_info"}},
        {"rviz",
         {"ros.scene_viewport", "ros.displays", "ros.inspector", "ros.tf_tree", "ros.topic_list"}},
        {"rviz-plot",
         {"ros.scene_viewport",
          "ros.displays",
          "ros.inspector",
          "ros.tf_tree",
          "ros.topic_list",
          "ros.topic_stats"}},
    };
    return all;
}

template <class T>
bool parse_number(const std::string& text, T& out)
{
    const char* const end = text.data() + text.size();
    const auto [ptr, ec]  = std::from_chars(text.data(), end, out);
    if (ec != std::errc{} || ptr != end)
        return false;
    if constexpr (std::is_floating_point_v<T>)
        return std::isfinite(out);
    return true;
}

bool parse_bool(std::string text, bool& out)
{
    std::transform(text.begin(),
                   text.end(),
                   text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (text == "1" || text == "true" || text == "yes" || text == "on")
        out = true;
    else if (text == "0" || text == "false" || text == "no" || text == "off")
        out = false;
    else
        return false;
    return true;
}

std::string layout_list()
{
    std::string out;
    for (const std::string& name : ros_layout_names())
        out += (out.empty() ? "" : "|") + name;
    return out;
}

// "a,b" -> a, b: a launch file can pass several topics as one argument (no
// ROS name contains a comma).
void add_topics(const std::string& arg, std::vector<std::string>& out)
{
    std::stringstream in(arg);
    for (std::string topic; std::getline(in, topic, ',');)
    {
        if (!topic.empty())
            out.push_back(topic);
    }
}

}   // namespace

const std::vector<std::string>& ros_layout_names()
{
    static const std::vector<std::string> names = []
    {
        std::vector<std::string> out;
        for (const Layout& l : layouts())
            out.emplace_back(l.name);
        return out;
    }();
    return names;
}

std::vector<std::string> ros_layout_panels(std::string_view name)
{
    for (const Layout& l : layouts())
    {
        if (name == l.name)
            return {l.panels.begin(), l.panels.end()};
    }
    return {};
}

bool looks_like_ros_bag(const std::string& path)
{
    namespace fs = std::filesystem;
    if (path.empty())
        return false;
    std::string lower = path;
    std::transform(lower.begin(),
                   lower.end(),
                   lower.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower.ends_with(".db3") || lower.ends_with(".mcap"))
        return true;
    std::error_code ec;
    return fs::is_directory(path, ec) && fs::exists(fs::path(path) / "metadata.yaml", ec);
}

RosStartArgs parse_ros_start_args(const std::vector<std::string>& args)
{
    RosStartArgs    out;
    RosStartConfig& cfg = out.config;
    std::string     positional_bag;

    size_t i = 0;
    // The value of option args[i]; false with the error set when it has none.
    auto value = [&](std::string& v)
    {
        if (i + 1 >= args.size())
        {
            out.error = args[i] + " needs a value";
            return false;
        }
        v = args[++i];
        return true;
    };
    auto bad_value = [&](const std::string& option, const std::string& v, const std::string& want)
    { out.error = option + " " + v + ": " + want; };

    for (; i < args.size() && out.error.empty(); ++i)
    {
        const std::string arg = args[i];
        std::string       v;
        if (arg == "--help" || arg == "-h")
        {
            out.help = true;
            return out;
        }
        if (arg == "--ros-args")
        {
            // ROS's own arguments, up to a lone "--".
            while (i < args.size())
            {
                cfg.ros_args.push_back(args[i]);
                if (args[i] == "--")
                    break;
                ++i;
            }
        }
        else if (arg == "--topics" || arg == "-t")
        {
            const size_t before = cfg.topics.size();
            while (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-'
                   && !looks_like_ros_bag(args[i + 1]))
                add_topics(args[++i], cfg.topics);
            if (cfg.topics.size() == before)
                out.error = arg + " needs at least one topic";
        }
        else if (arg == "--bag" || arg == "-b")
            value(cfg.bag);
        else if (arg == "--rate")
        {
            double rate = 0.0;
            if (value(v))
            {
                if (parse_number(v, rate) && rate > 0.0)
                    cfg.bag_rate = rate;
                else
                    bad_value(arg, v, "a playback speed above 0 is needed");
            }
        }
        else if (arg == "--loop")
        {
            bool loop = false;
            if (value(v))
            {
                if (parse_bool(v, loop))
                    cfg.bag_loop = loop;
                else
                    bad_value(arg, v, "true or false is needed");
            }
        }
        else if (arg == "--sim-time")
            cfg.sim_time = true;
        else if (arg == "--session" || arg == "-s")
            value(cfg.session);
        else if (arg == "--no-restore")
            cfg.no_restore = true;
        else if (arg == "--layout" || arg == "-l")
        {
            if (value(v))
            {
                const auto& names = ros_layout_names();
                if (std::find(names.begin(), names.end(), v) != names.end())
                    cfg.layout = v;
                else
                    bad_value(arg, v, "no such layout (" + layout_list() + ")");
            }
        }
        else if (arg == "--window-s" || arg == "-w")
        {
            double seconds = 0.0;
            if (value(v))
            {
                if (parse_number(v, seconds) && seconds > 0.0)
                    cfg.window_s = std::clamp(seconds, kMinViewSeconds, kMaxViewSeconds);
                else
                    bad_value(arg, v, "a number of seconds is needed");
            }
        }
        else if (arg == "--node-name" || arg == "-n")
            value(cfg.node_name);
        else if (arg == "--rows" || arg == "--cols")
        {
            int n = 0;
            if (value(v))
            {
                if (parse_number(v, n) && n >= 1 && n <= kMaxGridCells)
                    (arg == "--rows" ? cfg.rows : cfg.cols) = n;
                else
                    bad_value(arg,
                              v,
                              "a number from 1 to " + std::to_string(kMaxGridCells) + " is needed");
            }
        }
        else if (arg == "--no-native-dialogs")
            continue;   // spectra's own, read by its main()
        else if (!arg.empty() && arg[0] == '-')
            out.error = "unknown option " + arg;
        else if (looks_like_ros_bag(arg) && positional_bag.empty())
            positional_bag = arg;
        else
            out.error = arg + " is not a ROS 2 bag (topics go after --topics)";
    }
    if (cfg.bag.empty())
        cfg.bag = positional_bag;
    return out;
}

std::string ros_start_usage(std::string_view program)
{
    std::string out = "Usage: " + std::string(program) + " [options] [BAG]\n\n";
    out += "  BAG                       open a bag: a .db3 or .mcap file, or its folder\n"
           "  -t, --topics T[:FIELD]... plot topics (a topic nobody publishes yet is waited for)\n"
           "  -b, --bag BAG             the same as BAG\n"
           "      --rate R              playback speed of the bag\n"
           "      --loop true|false     play the bag again when it ends\n"
           "      --sim-time            run on simulated time (/clock)\n"
           "  -s, --session FILE        open a .spectra-ros-session file\n"
           "      --no-restore          do not bring back the last session\n";
    out += "  -l, --layout NAME         panels to show: " + layout_list() + "\n";
    out += "  -w, --window-s SECONDS    time window of the live plots (default 30)\n"
           "  -n, --node-name NAME      name of the ROS node (default spectra_ros)\n"
           "      --rows N, --cols N    subplot grid; the topics fill it one by one\n"
           "      --no-native-dialogs   ask for files in the window, not with system dialogs\n"
           "      --ros-args ...        arguments for ROS itself (remappings, parameters)\n"
           "  -h, --help                show this text\n";
    return out;
}

}   // namespace spectra::adapters::ros2
