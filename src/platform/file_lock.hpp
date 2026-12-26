#pragma once

#include <filesystem>
#include <optional>

namespace spectra::platform
{

// A file that no other program can lock while this one has it.  The system lets go
// of it when the program ends, however that happens.  The file itself stays.
class FileLock
{
   public:
    // Nothing when another FileLock has the file, when it cannot be made, and in a
    // browser.
    static std::optional<FileLock> take(const std::filesystem::path& path);

    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;
    FileLock(const FileLock&)            = delete;
    FileLock& operator=(const FileLock&) = delete;
    ~FileLock();

   private:
#ifdef _WIN32
    using File                 = void*;   // HANDLE
    static constexpr File NONE = nullptr;
#else
    using File                 = int;
    static constexpr File NONE = -1;
#endif
    explicit FileLock(File file) : file_(file) {}

    File file_ = NONE;
};

}   // namespace spectra::platform
