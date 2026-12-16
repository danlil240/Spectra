#pragma once

// Built-in native plugins: add-ons compiled into a program instead of loaded
// from a shared library (the PX4 add-on in the spectra and spectra-window
// programs).  They use the same interface as loaded ones (native_plugin.hpp),
// are created in-process on every platform, and attach to every window like
// them.  The Plugins panel does not list them: they are part of the program.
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
};

// Registers @p name once (a second registration of the name is ignored).
// Main thread, before the plugins are loaded.
void register_builtin_native_plugin(std::string name,
                                    NativePluginCreateResult (*create)(NativePluginHost& host));

// In registration order.
const std::vector<BuiltinNativePlugin>& builtin_native_plugins();

}   // namespace spectra
