#include "io/shared_file.hpp"

#include <algorithm>

#include "core/utf8_path.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

namespace spectra
{

#ifdef _WIN32

SharedFile::SharedFile(const std::string& path)
    : file_(CreateFileW(path_from_utf8(path).c_str(),
                        GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr,
                        OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL,
                        nullptr))
{
}

SharedFile::~SharedFile()
{
    if (is_open())
        CloseHandle(file_);
}

bool SharedFile::is_open() const
{
    return file_ != INVALID_HANDLE_VALUE;
}

std::optional<std::string> SharedFile::read(std::uintmax_t from, std::size_t size)
{
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(from);
    if (!is_open() || !SetFilePointerEx(file_, at, nullptr, FILE_BEGIN))
        return std::nullopt;
    static constexpr std::size_t MOST_AT_ONCE = 1u << 30;   // a DWORD says how many
    std::string                  bytes(size, '\0');
    std::size_t                  read = 0;
    while (read < size)
    {
        DWORD      got   = 0;
        const auto piece = static_cast<DWORD>(std::min(size - read, MOST_AT_ONCE));
        if (!ReadFile(file_, bytes.data() + read, piece, &got, nullptr))
            return std::nullopt;
        if (got == 0)
            break;
        read += got;
    }
    bytes.resize(read);
    return bytes;
}

#else

SharedFile::SharedFile(const std::string& path) : file_(path_from_utf8(path), std::ios::binary) {}

SharedFile::~SharedFile() = default;

bool SharedFile::is_open() const
{
    return file_.is_open();
}

std::optional<std::string> SharedFile::read(std::uintmax_t from, std::size_t size)
{
    file_.clear();   // the last read may have come to the end
    if (!is_open() || !file_.seekg(static_cast<std::streamoff>(from)))
        return std::nullopt;
    std::string bytes(size, '\0');
    file_.read(bytes.data(), static_cast<std::streamsize>(size));
    if (file_.bad())
        return std::nullopt;
    bytes.resize(static_cast<std::size_t>(std::max<std::streamsize>(file_.gcount(), 0)));
    return bytes;
}

#endif

}   // namespace spectra
