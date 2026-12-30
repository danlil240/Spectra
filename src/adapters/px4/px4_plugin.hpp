#pragma once

// The PX4 add-on as a native plugin of the main app (and of the window agent
// that Python and Rust programs open windows with).  On Linux it is a library
// they load (plugin/, package spectra-px4); on platforms without a plugin
// loader, and in Python wheels, spectra and spectra-window link it and register
// it at start (register_px4_builtin_plugin).  Either way it is opt-in: Spectra
// has nothing of PX4 until the user switches the plugin on in the Plugins panel,
// or starts Spectra for it (spectra-px4).  Per window it adds, through the
// WindowHost:
//
//   * the ULog view of the Log Browser (Px4LogFileView): flight modes and
//     events on the plots, the ULog panel, presets, CSV export, and the drop
//     target of its field drags (on plots and on the empty window);
//   * live MAVLink (MavlinkLive): the MAVLink panel and its command, the
//     MAVLink source of the data sidebar, and the feed of live series (each
//     frame for the figure on screen, and in the background tick for all).
//
// Plain ULog and MCAP reading stays in core (io/logs).

#include "ui/workspace/native_plugin.hpp"

namespace spectra::px4
{

// Also the name in the manifest: a program never runs both.
inline constexpr const char* kPx4PluginName = "PX4";

// Creates the plugin (the entry of the library and the built-in registration).
NativePluginCreateResult create_px4_plugin(NativePluginHost& host);

// Registers the plugin with register_builtin_native_plugin().  Call once at
// program start, before the App or window manager is created.  A no-op in
// builds without ImGui (there is no window UI to extend).
void register_px4_builtin_plugin();

}   // namespace spectra::px4
