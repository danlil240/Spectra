#include "ui/workspace/native_library.hpp"

#include <filesystem>

#include "core/utf8_path.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <system_error>
    #include <windows.h>
#elif !defined(__EMSCRIPTEN__)
    #include <dlfcn.h>
#endif

namespace spectra
{

#ifdef _WIN32

bool program_hosts_native_plugins()
{
    return ::GetProcAddress(::GetModuleHandleW(nullptr), "spectra_host_build_id") != nullptr;
}

void* open_native_library(const std::string& path, std::string& error)
{
    // The plugin's own folder and the system's: not the current folder or PATH.
    const std::filesystem::path full = std::filesystem::absolute(path_from_utf8(path));
    HMODULE                     library =
        ::LoadLibraryExW(full.c_str(),
                         nullptr,
                         LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!library)
    {
        error = std::system_category().message(static_cast<int>(::GetLastError()));
        return nullptr;
    }
    // The symbols it takes from this program are looked up at their first use.
    // Look them all up now (cmake/native_plugin/windows_host.cpp).
    using MissingSymbolFn = const char* (*)();
    if (const auto missing = reinterpret_cast<MissingSymbolFn>(
            ::GetProcAddress(library, "spectra_native_plugin_missing_symbol")))
    {
        if (const char* name = missing())
        {
            error = std::string("undefined symbol: ") + name;
            return nullptr;
        }
    }
    return library;
}

void* find_native_library(const std::string& path)
{
    return ::GetModuleHandleW(std::filesystem::absolute(path_from_utf8(path)).c_str());
}

void* native_library_symbol(void* library, const char* name)
{
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(library), name));
}

#elif defined(__EMSCRIPTEN__)

bool program_hosts_native_plugins()
{
    return false;
}
void* open_native_library(const std::string&, std::string& error)
{
    error = "native plugins are not supported here";
    return nullptr;
}
void* find_native_library(const std::string&)
{
    return nullptr;
}
void* native_library_symbol(void*, const char*)
{
    return nullptr;
}

#else

bool program_hosts_native_plugins()
{
    #ifdef __APPLE__
    // Every program exports what it has, but only one that has all of Spectra
    // says so (cmake/native_plugin/macos_host.cpp).
    return dlsym(RTLD_MAIN_ONLY, "spectra_native_plugin_host") != nullptr;
    #else
    return dlsym(RTLD_DEFAULT, "spectra_host_build_id") != nullptr;
    #endif
}

void* open_native_library(const std::string& path, std::string& error)
{
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    if (!library)
    {
        const char* why = dlerror();
        error           = why ? why : path;
    }
    return library;
}

void* find_native_library(const std::string& path)
{
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (library)
        dlclose(library);   // only the reference taken here
    return library;
}

void* native_library_symbol(void* library, const char* name)
{
    return dlsym(library, name);
}

#endif

}   // namespace spectra
