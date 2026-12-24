#pragma once

#include <string_view>

namespace spectra::platform
{

/// True when the user asked the system for less motion: Windows' "Animation
/// effects", macOS' "Reduce motion", GNOME's and KDE's animation settings.
/// Asks the system each time (on GNOME a child process): keep the answer.
bool system_prefers_reduced_motion();

/// The value of @p key in an INI file such as GTK's settings.ini or KDE's
/// kdeglobals ("key=value" lines, in any section); empty when it is not there.
std::string_view ini_value(std::string_view ini, std::string_view key);

}   // namespace spectra::platform
