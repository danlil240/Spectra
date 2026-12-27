#include "platform/file_lock.hpp"

#include <utility>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#elif !defined(__EMSCRIPTEN__)
    #include <fcntl.h>
    #include <sys/file.h>
    #include <unistd.h>
#endif

namespace spectra::platform
{

std::optional<FileLock> FileLock::take(const std::filesystem::path& path)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(),
                                    GENERIC_READ | GENERIC_WRITE,
                                    0,   // shared with nobody
                                    nullptr,
                                    OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return std::nullopt;
    return FileLock(file);
#elif defined(__EMSCRIPTEN__)
    (void)path;
    return std::nullopt;
#else
    const int file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (file < 0)
        return std::nullopt;
    if (::flock(file, LOCK_EX | LOCK_NB) != 0)
    {
        ::close(file);
        return std::nullopt;
    }
    return FileLock(file);
#endif
}

FileLock::FileLock(FileLock&& other) noexcept : file_(std::exchange(other.file_, NONE)) {}

FileLock& FileLock::operator=(FileLock&& other) noexcept
{
    std::swap(file_, other.file_);
    return *this;
}

FileLock::~FileLock()
{
    if (file_ == NONE)
        return;
#ifdef _WIN32
    CloseHandle(file_);
#elif !defined(__EMSCRIPTEN__)
    ::close(file_);
#endif
}

}   // namespace spectra::platform
