#pragma once

#include <cstddef>

// Build id of the running Spectra (see cmake/SpectraBuildId.cmake).  Exported
// by what native plugins take Spectra's symbols from: the programs that load
// them (spectra_export_host_symbols() in cmake/SpectraBuildId.cmake), or on
// Linux the libspectra_runtime.so they link.  A native plugin must carry the
// same id.  Not dllexport on Windows: every program linked with Spectra would
// export it, and only one that exports the rest too can load plugins.
#ifdef _WIN32
    #define SPECTRA_HOST_BUILD_ID_API
#else
    #define SPECTRA_HOST_BUILD_ID_API __attribute__((visibility("default")))
#endif

extern "C" SPECTRA_HOST_BUILD_ID_API const char* spectra_host_build_id();

#ifdef _WIN32
// Memory for native plugins, which carry a C++ runtime of their own on Windows
// (cmake/native_plugin/windows_host.cpp).  Null when there is none left.
extern "C" void* spectra_host_allocate(std::size_t size);
extern "C" void  spectra_host_free(void* memory);
#endif
