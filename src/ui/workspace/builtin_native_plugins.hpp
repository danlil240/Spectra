#pragma once

// Built-in native plugins: add-ons compiled into a program instead of loaded
// from a shared library (the PX4 add-on in the spectra and spectra-window
// programs).  They use the same interface as loaded ones (native_plugin.hpp),
// are created in-process on every platform, and attach to every window like
// them.  The Plugins panel lists only the opt-in ones, which are off until the
// user switches them on there; the others are part of the program.
//
// A program registers them at start, before its App or window manager exists;
// App and the window agent create them through their NativePluginLoader.

#include <string>
#include <vector>

#include "ui/workspace/native_plugin.hpp"

namespace spectra
{

struct BuiltinNativePlugin
{
    std::string name;
    NativePluginCreateResult (*create)(NativePluginHost& host) = nullptr;
    bool opt_in = false;   // see NativePluginManifest
};

// Registers @p name once (a second registration of the name is ignored).
// Main thread, before the plugins are loaded.
void register_builtin_native_plugin(std::string name,
                                    NativePluginCreateResult (*create)(NativePluginHost& host),
                                    bool opt_in = false);

// In registration order.
const std::vector<BuiltinNativePlugin>& builtin_native_plugins();

}   // namespace spectra
