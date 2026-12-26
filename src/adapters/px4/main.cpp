// spectra-px4 — Spectra started for PX4: flight logs (.ulg) and live MAVLink.
//
// The program is the main app with the PX4 add-on (px4_plugin.hpp), which
// reads this command line (px4_launch.cpp, `spectra-px4 --help`).  Only what
// needs no window is done here: --help, a command line that cannot be read,
// and --export-csv.
//
// Where the add-on is a library that spectra loads (Linux), this starts
// `spectra --addon PX4 ...`.  Elsewhere the add-on and the app are linked in.

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/px4_launch.hpp"
#include "adapters/px4/px4_plugin.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#ifdef SPECTRA_PX4_START_SPECTRA
    #include <cerrno>
    #include <cstring>
    #include <filesystem>
    #include <system_error>
    #include <unistd.h>
#else
    #include <spectra/app.hpp>
    #include <spectra/logger.hpp>

    #include "ui/native_dialog_policy.hpp"
#endif

namespace
{

#ifdef SPECTRA_PX4_START_SPECTRA
// Replaces this process with the spectra beside it, else the one on PATH.
// Returns only when that fails.
int start(const std::vector<std::string>& args)
{
    std::string                 program = "spectra";
    std::error_code             ec;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec)
    {
        const std::string beside = (self.parent_path() / "spectra").string();
        if (::access(beside.c_str(), X_OK) == 0)
            program = beside;
    }

    std::vector<std::string> command{program, "--addon", spectra::px4::kPx4PluginName};
    command.insert(command.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (std::string& arg : command)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    ::execvp(program.c_str(), argv.data());
    std::cerr << "spectra-px4: cannot start " << program << ": " << std::strerror(errno) << "\n";
    return 1;
}
#else
int start(const std::vector<std::string>& args)
{
    spectra::setup_dual_logging(spectra::default_console_log_level(spectra::LogLevel::Info),
                                spectra::default_file_log_level());
    spectra::px4::register_px4_builtin_plugin();

    spectra::AppConfig cfg;
    cfg.install_signal_handlers = true;   // Ctrl+C / SIGTERM → graceful shutdown
    cfg.remember_window         = true;
    cfg.addon_args              = {spectra::px4::kPx4PluginName};
    cfg.addon_args.insert(cfg.addon_args.end(), args.begin(), args.end());
    spectra::App app(cfg);
    if (!app.ok())
        return 1;
    app.run();
    return app.window_failed() ? 1 : 0;
}
#endif

}   // namespace

int main(int argc, char** argv)
{
#ifndef SPECTRA_PX4_START_SPECTRA
    spectra::init_native_dialog_policy(argc, argv);
#endif
    std::string                      error;
    const spectra::px4::Px4AppConfig cfg = spectra::px4::parse_px4_args(argc, argv, error);
    if (!error.empty())
    {
        const bool help = error.starts_with("Usage:");
        std::fputs((error + "\n").c_str(), help ? stdout : stderr);
        return help ? 0 : 1;
    }
    if (!cfg.export_csv_path.empty())
        return spectra::px4::px4_export_csv_file(cfg.ulog_file,
                                                 cfg.export_csv_path,
                                                 cfg.export_csv,
                                                 std::cerr);
    return start({argv + 1, argv + argc});
}
