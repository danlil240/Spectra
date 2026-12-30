#pragma once

// SPECTRA_PROGRAM_MAIN names the entry point of spectra, spectra-backend and
// spectra-window.
//
// With SPECTRA_SHARED_RUNTIME (CMakeLists.txt) their code is in
// libspectra_runtime.so, under the names CMake gives as SPECTRA_PROGRAM_ENTRY,
// and each program is only src/app/program_stub.c, which calls its entry.
// The library then also holds the one copy of a statically linked C++ runtime.
#ifdef SPECTRA_PROGRAM_ENTRY
    #define SPECTRA_PROGRAM_MAIN extern "C" int SPECTRA_PROGRAM_ENTRY
#else
    #define SPECTRA_PROGRAM_MAIN int main
#endif
