// Writes the module definition (.def) of the Windows programs that load native
// plugins: every function of Spectra and Dear ImGui in the given libraries.
//   usage: spectra_windows_exports OUT.def LIBRARY.lib...
// Data is left out: a plugin cannot use data of the program that loads it.

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>
// After windows.h.
#include <dbghelp.h>

#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include "coff_functions.hpp"

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::fputs("usage: spectra_windows_exports OUT.def LIBRARY.lib...\n", stderr);
        return 2;
    }
    std::set<std::string> functions;
    for (int i = 2; i < argc; ++i)
    {
        std::ifstream     in(argv[i], std::ios::binary);
        const std::string library{std::istreambuf_iterator<char>(in), {}};
        try
        {
            coff::add_archive_functions(library, functions);
        }
        catch (const std::exception& e)
        {
            std::fprintf(stderr, "error: %s: %s\n", argv[i], e.what());
            return 1;
        }
    }
    size_t        count = 0;
    std::ofstream out(argv[1]);
    out << "EXPORTS\n";
    for (const std::string& name : functions)
    {
        char qualified[4096] = {};
        if (name.starts_with('?')
            && ::UnDecorateSymbolName(name.c_str(), qualified, sizeof(qualified), UNDNAME_NAME_ONLY)
                   == 0)
            continue;
        if (!coff::is_for_plugins(name, qualified))
            continue;
        out << "    " << name << "\n";
        ++count;
    }
    // A program can export no more; a plugin would miss some of them.
    if (count == 0 || count > 65535)
    {
        std::fprintf(stderr, "error: %zu functions to export\n", count);
        return 1;
    }
    std::printf("%zu functions exported to native plugins\n", count);
    out.close();
    return out ? 0 : 1;
}
