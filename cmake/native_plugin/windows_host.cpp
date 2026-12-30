// Part of every native plugin on Windows (spectra_native_plugin_usage()).
//
// A DLL names the program its symbols come from, here spectra.exe, but the same
// plugin also runs in spectra-window.exe.  The plugin is therefore linked with
// /DELAYLOAD:spectra.exe, and the hook below answers with the running program.

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// After windows.h.
#include <delayimp.h>

#include <cstddef>
#include <new>

#ifndef SPECTRA_PLUGIN_HOST_PROGRAM
    #error \
        "SPECTRA_PLUGIN_HOST_PROGRAM must be the file name of the program the plugin is linked to"
#endif

namespace
{

char g_missing[1024];

FARPROC WINAPI use_running_program(unsigned event, PDelayLoadInfo info)
{
    if (event == dliNotePreLoadLibrary && lstrcmpiA(info->szDll, SPECTRA_PLUGIN_HOST_PROGRAM) == 0)
        return reinterpret_cast<FARPROC>(::GetModuleHandleW(nullptr));
    return nullptr;
}

int note_missing(const EXCEPTION_POINTERS* e)
{
    const EXCEPTION_RECORD& record = *e->ExceptionRecord;
    if (record.ExceptionCode != VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
        && record.ExceptionCode != VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND))
        return EXCEPTION_CONTINUE_SEARCH;
    const auto* info = reinterpret_cast<const DelayLoadInfo*>(record.ExceptionInformation[0]);
    lstrcpynA(g_missing,
              info->dlp.fImportByName ? info->dlp.szProcName : info->szDll,
              static_cast<int>(sizeof(g_missing)));
    return EXCEPTION_EXECUTE_HANDLER;
}

}   // namespace

extern "C" const PfnDliHook __pfnDliNotifyHook2 = use_running_program;

// Looks up everything the plugin takes from the program.  The name of the first
// symbol that is not there, or null.
extern "C" __declspec(dllexport) const char* spectra_native_plugin_missing_symbol()
{
    __try
    {
        if (FAILED(__HrLoadAllImportsForDll(SPECTRA_PLUGIN_HOST_PROGRAM)))
            return SPECTRA_PLUGIN_HOST_PROGRAM;
    }
    __except (note_missing(GetExceptionInformation()))
    {
        return g_missing;
    }
    return nullptr;
}

// The plugin and the program each carry a C++ runtime, and objects made in one
// are freed in the other: both use the program's memory.
extern "C" void* spectra_host_allocate(std::size_t size);
extern "C" void  spectra_host_free(void* memory);

void* operator new(std::size_t size)
{
    if (void* memory = spectra_host_allocate(size))
        return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept
{
    spectra_host_free(memory);
}
void operator delete(void* memory, std::size_t) noexcept
{
    spectra_host_free(memory);
}
