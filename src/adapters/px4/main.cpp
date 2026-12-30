// spectra-px4 — Spectra started for PX4: flight logs (.ulg) and live MAVLink.
//
// The program is the main app with the PX4 add-on (px4_plugin.hpp), which
// reads this command line (px4_launch.cpp, `spectra-px4 --help`).  Only what
// needs no window is done here: --help, a command line that cannot be read,
// and --export-csv.
//
// The add-on is a library that spectra loads: this starts
// `spectra --addon PX4 ...`.  Built with SPECTRA_PX4_PLUGIN_LOADABLE off, the
// add-on and the app are linked in.

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/px4_launch.hpp"
#include "adapters/px4/px4_plugin.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#ifdef SPECTRA_PX4_START_SPECTRA
    #include <filesystem>
    #include <system_error>

    #include "platform/running_program.hpp"
    #ifdef _WIN32
        #ifndef NOMINMAX
            #define NOMINMAX
        #endif
        #ifndef WIN32_LEAN_AND_MEAN
            #define WIN32_LEAN_AND_MEAN
        #endif
        #include <cstdlib>
        #include <windows.h>

        #include "platform/win32_process.hpp"
    #else
        #include <cerrno>
        #include <cstring>
        #include <unistd.h>
    #endif
#else
    #include <spectra/app.hpp>
    #include <spectra/logger.hpp>

    #include "ui/native_dialog_policy.hpp"
#endif

namespace
{

#ifdef SPECTRA_PX4_START_SPECTRA
    #ifdef _WIN32
// The spectra.exe beside this program, where Spectra's installer put it (it is a
// 32-bit program, which has a registry view of its own), or on PATH.  Empty when
// there is none.
std::filesystem::path find_spectra()
{
    std::error_code             ec;
    const std::filesystem::path name   = L"spectra.exe";
    const std::filesystem::path beside = spectra::platform::running_program().parent_path() / name;
    if (std::filesystem::is_regular_file(beside, ec))
        return beside;
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER})
    {
        wchar_t dir[4096];
        DWORD   size = sizeof(dir);
        if (::RegGetValueW(root,
                           L"Software\\spectra-plot\\Spectra",
                           nullptr,
                           RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY,
                           nullptr,
                           dir,
                           &size)
            != ERROR_SUCCESS)
            continue;
        const std::filesystem::path installed = std::filesystem::path(dir) / L"bin" / name;
        if (std::filesystem::is_regular_file(installed, ec))
            return installed;
    }
    return spectra::platform::find_on_path(name.wstring());
}

// Says why it does not start.  Started from the Start menu, its console closes
// with it, so then in a message box.
int cannot_start(const std::string& why)
{
    std::cerr << "spectra-px4: " << why << "\n";
    DWORD       processes[2];
    const char* quiet = std::getenv("SPECTRA_NO_NATIVE_DIALOGS");
    if (::GetConsoleProcessList(processes, 2) <= 1 && !(quiet && *quiet && *quiet != '0'))
        ::MessageBoxA(nullptr, why.c_str(), "Spectra PX4", MB_OK | MB_ICONERROR);
    return 1;
}

// Starts spectra, waits for it and passes on its exit code: there is no exec().
int start(const std::vector<std::string>& args)
{
    const std::filesystem::path program = find_spectra();
    if (program.empty())
        return cannot_start("Spectra is not installed. The PX4 add-on needs it: install "
                            "Spectra of the same version.");
    std::vector<std::string> command{"--addon", spectra::px4::kPx4PluginName};
    command.insert(command.end(), args.begin(), args.end());
    const auto child = spectra::platform::start_program(program, command);
    if (!child)
        return cannot_start("cannot start " + program.string());
    return spectra::platform::wait_for_exit(child);
}
    #else
// Replaces this process with the spectra beside it, else the one on PATH.
// Returns only when that fails.
int start(const std::vector<std::string>& args)
{
    std::string                 program = "spectra";
    const std::filesystem::path beside =
        spectra::platform::running_program().parent_path() / program;
    if (::access(beside.c_str(), X_OK) == 0)
        program = beside.string();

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
    #endif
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
