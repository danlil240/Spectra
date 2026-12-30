#pragma once

// Build id of the running Spectra (see cmake/SpectraBuildId.cmake).  Exported
// by the spectra executable, or the libspectra_runtime.so it links, on Linux
// (cmake/spectra_app_exports.map); a native plugin must carry the same id.  Not
// dllexport on Windows: an executable that exports anything gets an import
// library, and spectra.exe's would be spectra.lib, the name of the Spectra
// library.
#ifdef _WIN32
    #define SPECTRA_HOST_BUILD_ID_API
#else
    #define SPECTRA_HOST_BUILD_ID_API __attribute__((visibility("default")))
#endif

extern "C" SPECTRA_HOST_BUILD_ID_API const char* spectra_host_build_id();
