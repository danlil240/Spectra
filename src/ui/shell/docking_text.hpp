#pragma once

#include <span>
#include <string>
#include <string_view>

namespace spectra::ui::shell
{

// The part of Dear ImGui's settings (ImGui::SaveIniSettingsToMemory()) that says
// where the panels are: the docking, the windows that are docked, also those of
// add-ons that are not there now, and the windows with a title in @p panels.
// Empty when no panel has a place.
std::string docking_text(std::string_view settings, std::span<const std::string> panels);

// The same with every size times @p factor, for another scale of the interface.
std::string scaled_docking_text(std::string_view text, float factor);

}   // namespace spectra::ui::shell
