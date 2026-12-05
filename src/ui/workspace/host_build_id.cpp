#include "ui/workspace/host_build_id.hpp"

#include "spectra/build_id.hpp"

extern "C" SPECTRA_PLUGIN_API const char* spectra_host_build_id()
{
    return SPECTRA_BUILD_ID;
}
