// spectra-ros — starts Spectra for ROS 2: `spectra --addon "ROS 2" ARGS...`.
//
// It checks the options, prints the help and errors, and becomes the spectra
// program it finds near itself.  Without ROS and Spectra libraries, so --help
// works in any shell.

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include "plugin/ros_start_config.hpp"

namespace fs = std::filesystem;

namespace
{
// The folder of this program, links resolved.
fs::path program_dir(const char* argv0)
{
    std::error_code ec;
    fs::path        self = fs::read_symlink("/proc/self/exe", ec);
    if (ec)
        self = fs::canonical(argv0, ec);
    return self.parent_path();
}

// Beside this program, above it (a build folder) or in the bin folder of the
// installation this program's lib/spectra/ros is in; else empty.
fs::path find_spectra(const fs::path& dir)
{
    for (const fs::path& candidate : {dir / "spectra",
                                      dir / "../spectra",
                                      dir / "../../../bin/spectra",
                                      dir / "../../../../bin/spectra"})
    {
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec) && ::access(candidate.c_str(), X_OK) == 0)
            return fs::canonical(candidate, ec);
    }
    return {};
}
}   // namespace

int main(int argc, char** argv)
{
    using namespace spectra::adapters::ros2;

    const std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
    const RosStartArgs             start = parse_ros_start_args(args);
    if (start.help)
    {
        std::fputs(ros_start_usage("spectra-ros").c_str(), stdout);
        return 0;
    }
    if (!start.error.empty())
    {
        std::fprintf(stderr, "spectra-ros: %s (see spectra-ros --help)\n", start.error.c_str());
        return 1;
    }

    const fs::path spectra = find_spectra(program_dir(argc > 0 ? argv[0] : ""));
    if (spectra.empty())
    {
        std::fputs("spectra-ros: the spectra program was not found near this one; install the "
                   "spectra package\n",
                   stderr);
        return 127;
    }
    std::vector<char*> command;
    std::string        program = spectra.string();
    std::string        option  = "--addon";
    std::string        name    = kRosAddonName;
    command.push_back(program.data());
    command.push_back(option.data());
    command.push_back(name.data());
    for (int i = 1; i < argc; ++i)
        command.push_back(argv[i]);
    command.push_back(nullptr);
    ::execv(program.c_str(), command.data());
    std::perror(("spectra-ros: " + program).c_str());
    return 126;
}
