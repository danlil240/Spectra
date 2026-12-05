#include "ui/workspace/host_build_id.hpp"

#include "spectra/build_id.hpp"

extern "C" SPECTRA_HOST_BUILD_ID_API const char* spectra_host_build_id()
{
    return SPECTRA_BUILD_ID;
}
