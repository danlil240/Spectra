// The entry point of libspectra_px4, the PX4 add-on as a loadable plugin.  In
// Python wheels the add-on is built in instead (register_px4_builtin_plugin).

#include "adapters/px4/px4_plugin.hpp"
#include "spectra/build_id.hpp"

namespace
{
const spectra::SpectraNativePluginEntry kEntry{SPECTRA_BUILD_ID, &spectra::px4::create_px4_plugin};
}   // namespace

extern "C" SPECTRA_PLUGIN_API const spectra::SpectraNativePluginEntry* spectra_native_plugin_entry()
{
    return &kEntry;
}
