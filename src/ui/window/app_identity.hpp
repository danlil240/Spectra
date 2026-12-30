#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace spectra
{

// The .desktop file of an app, from the name of its program and the add-on it was
// started for: desktops match a window to it, for the icon and to list all windows
// of the app together.  On Linux spectra-px4 and spectra-ros start spectra, so the
// program alone does not say which app it is.
inline std::string desktop_app_id(std::string_view program, std::string_view addon = {})
{
    struct AddonApp
    {
        std::string_view app;
        std::string_view addon;
    };
    const auto same = [](std::string_view a, std::string_view b)
    {
        return std::ranges::equal(a,
                                  b,
                                  [](unsigned char x, unsigned char y)
                                  { return std::tolower(x) == std::tolower(y); });
    };
    for (const AddonApp& a : {AddonApp{"spectra-ros", "ROS 2"}, AddonApp{"spectra-px4", "PX4"}})
        if (program == a.app || same(addon, a.addon))
            return std::string(a.app);
    return "spectra";
}

// The add-on the App of this process was started for ("" for none).  Each App sets
// it before its first window is made.
inline std::string& started_for_addon()
{
    static std::string addon;
    return addon;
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
    return desktop_app_id(ec ? std::string() : program.filename().string(), started_for_addon());
}

}   // namespace spectra
