#include "platform/running_program.hpp"

#include <cstdint>
#include <string>
#include <system_error>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#elif defined(__APPLE__)
    #include <mach-o/dyld.h>
#endif

namespace spectra::platform
{

std::filesystem::path running_program()
{
#ifdef _WIN32
    std::wstring self(32768, L'\0');
    self.resize(::GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    return self;
#else
    std::error_code ec;
    #ifdef __APPLE__
    uint32_t size = 0;
    ::_NSGetExecutablePath(nullptr, &size);
    std::string self(size, '\0');
    if (::_NSGetExecutablePath(self.data(), &size) != 0)
        return {};
    auto path = std::filesystem::canonical(self.c_str(), ec);
    #else
    auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
    #endif
    return ec ? std::filesystem::path{} : path;
#endif
}

}   // namespace spectra::platform
