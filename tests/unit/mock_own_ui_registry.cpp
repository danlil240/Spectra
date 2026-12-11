// Plays a C plugin that carries its own copy of Spectra (on Windows every C
// plugin links spectra statically): spectra_register_panel then runs the
// plugin's copy of PluginUiRegistry::add_panel, so whatever add_panel creates
// may point into the plugin's code.  Built with hidden visibility so this
// library keeps its own copy and can be unloaded.

#include "ui/workspace/plugin_ui_registry.hpp"

extern "C" __attribute__((visibility("default"))) int mock_own_add_panel(
    spectra::PluginUiRegistry*       registry,
    const spectra::SpectraPanelDesc* desc,
    const void*                      owner)
{
    return registry->add_panel(desc, owner);
}
