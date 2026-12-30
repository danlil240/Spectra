#include "ui/workspace/host_build_id.hpp"

#include <new>

#include "spectra/build_id.hpp"

extern "C" SPECTRA_HOST_BUILD_ID_API const char* spectra_host_build_id()
{
    return SPECTRA_BUILD_ID;
}

#ifdef _WIN32
extern "C" void* spectra_host_allocate(std::size_t size)
{
    return ::operator new(size, std::nothrow);
}

extern "C" void spectra_host_free(void* memory)
{
    ::operator delete(memory);
}
#endif
