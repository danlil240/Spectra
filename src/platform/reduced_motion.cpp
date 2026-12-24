#include "reduced_motion.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#elif defined(__APPLE__)
    #include <CoreFoundation/CoreFoundation.h>
#endif

namespace spectra::platform
{

std::string_view ini_value(std::string_view ini, std::string_view key)
{
    const auto trim = [](std::string_view s)
    {
        constexpr std::string_view SPACE = " \t\r";
        const size_t               first = s.find_first_not_of(SPACE);
        if (first == std::string_view::npos)
            return std::string_view{};
        return s.substr(first, s.find_last_not_of(SPACE) - first + 1);
    };
    while (!ini.empty())
    {
        const size_t           end  = ini.find('\n');
        const std::string_view line = ini.substr(0, end);
        ini             = end == std::string_view::npos ? std::string_view{} : ini.substr(end + 1);
        const size_t eq = line.find('=');
        if (eq != std::string_view::npos && trim(line.substr(0, eq)) == key)
            return trim(line.substr(eq + 1));
    }
    return {};
}

#if defined(_WIN32)

bool system_prefers_reduced_motion()
{
    BOOL animations = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) && !animations;
}

#elif defined(__APPLE__)

bool system_prefers_reduced_motion()
{
    Boolean known = false;
    return CFPreferencesGetAppBooleanValue(CFSTR("reduceMotion"),
                                           CFSTR("com.apple.universalaccess"),
                                           &known)
           && known;
}

#else

namespace
{
std::string env(const char* name)
{
    const char* v = std::getenv(name);
    return v ? v : "";
}

std::string file_text(const std::string& path)
{
    std::ifstream f(path);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
}   // namespace

bool system_prefers_reduced_motion()
{
    const std::string home   = env("HOME");
    std::string       config = env("XDG_CONFIG_HOME");
    if (config.empty())
        config = home + "/.config";
    const std::string desktop = env("XDG_CURRENT_DESKTOP");

    if (desktop.find("KDE") != std::string::npos)
    {
        const std::string text   = file_text(config + "/kdeglobals");
        const std::string factor = std::string(ini_value(text, "AnimationDurationFactor"));
        return !factor.empty() && std::strtod(factor.c_str(), nullptr) <= 0.0;
    }
    if (desktop.find("GNOME") != std::string::npos || desktop.find("Unity") != std::string::npos)
    {
        // GNOME keeps it in its settings database.
        std::string out;
        if (FILE* p = popen("gsettings get org.gnome.desktop.interface enable-animations "
                            "2>/dev/null",
                            "r"))
        {
            char buf[32];
            while (std::fgets(buf, sizeof(buf), p))
                out += buf;
            pclose(p);
        }
        return out.starts_with("false");
    }
    for (const char* gtk : {"/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini"})
    {
        const std::string text = file_text(config + gtk);
        const auto        on   = ini_value(text, "gtk-enable-animations");
        if (!on.empty())
            return on == "false" || on == "0";
    }
    return false;
}

#endif

}   // namespace spectra::platform
