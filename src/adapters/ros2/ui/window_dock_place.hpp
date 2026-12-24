#pragma once

// Where a tool window is docked, in terms that still mean something in the next run, when
// Dear ImGui numbers its dock nodes anew.

#ifdef SPECTRA_USE_IMGUI
    #include <optional>
    #include <string>

namespace spectra::adapters::ros2
{

class ConfigReader;
class ConfigWriter;

struct WindowDockPlace
{
    // The side of the plots the window is on, as an ImGuiDir, and its part of that split in
    // thousandths.  -1: not in the main window's dock space.
    int side  = -1;
    int share = 0;
    // The window it shares tabs with (neighbour_side -1), or the one on the other side of
    // the innermost split.  Empty when that is the plots.
    std::string neighbour;
    int         neighbour_side  = -1;
    int         neighbour_share = 0;

    bool operator==(const WindowDockPlace&) const = default;

    void                                  write(ConfigWriter& out) const;
    static std::optional<WindowDockPlace> read(const ConfigReader& in);
};

// The place of the window between ImGui::Begin() and End().  `last` is what it was before:
// it is returned again while only the sizes changed a little, as they do with the main window.
std::optional<WindowDockPlace> current_window_dock_place(
    const std::optional<WindowDockPlace>& last);

// Docks the window between ImGui::Begin() and End() at `place`, from the next frame on.
// `attempt` counts the frames since it was first tried: its neighbour may not be there yet.
// True when that is over: the window is docked, and its neighbours are too, or it stays
// where it is.
bool dock_current_window(const WindowDockPlace& place, int attempt);

}   // namespace spectra::adapters::ros2

#endif
