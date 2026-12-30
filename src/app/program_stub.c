/* A program whose code is in libspectra_runtime.so (see program_main.hpp).
   Plain C, so that it needs no C++ runtime of its own. */

int SPECTRA_PROGRAM_ENTRY(int argc, char* argv[]);

int main(int argc, char* argv[])
{
    return SPECTRA_PROGRAM_ENTRY(argc, argv);
}
