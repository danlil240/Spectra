#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace spectra
{

// The .desktop file of an app, from the name of its program: desktops match a
// window to it, for the icon and to list all windows of the app together.
inline std::string desktop_app_id(std::string_view program)
{
    for (const std::string_view app : {"spectra-ros", "spectra-px4"})
        if (program == app)
            return std::string(app);
    return "spectra";
}

// The X11 class of the windows (StartupWMClass in the .desktop file).
inline std::string window_class(std::string_view app_id)
{
    return app_id == "spectra" ? "Spectra" : std::string(app_id);
}

inline std::string this_desktop_app_id()
{
    std::error_code ec;
    const auto      program = std::filesystem::read_symlink("/proc/self/exe", ec);
    return desktop_app_id(ec ? std::string() : program.filename().string());
}

}   // namespace spectra
