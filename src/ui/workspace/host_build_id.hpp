#pragma once

#include "ui/workspace/plugin_api.hpp"

// Build id of the running Spectra (see cmake/SpectraBuildId.cmake).  Exported
// by the spectra executable; a native plugin must carry the same id.
extern "C" SPECTRA_PLUGIN_API const char* spectra_host_build_id();
