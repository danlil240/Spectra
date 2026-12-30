#pragma once

#include <string>

namespace spectra
{

// The library of a native plugin, on Linux, macOS and Windows.

// True when this program exports Spectra's symbols, so that a native plugin can
// use them (spectra_export_host_symbols() in cmake/SpectraBuildId.cmake).
bool program_hosts_native_plugins();

// Opens the library at @p path (UTF-8) for the rest of the process: it is never
// closed.  Null and the reason in @p error when it cannot be opened, or when it
// needs something that this program does not export.
void* open_native_library(const std::string& path, std::string& error);

// The library at @p path if this process opened it already, else null.
void* find_native_library(const std::string& path);

// An exported function of an open library, else null.
void* native_library_symbol(void* library, const char* name);

}   // namespace spectra
