#pragma once

// Size of a bag on disk, for bags whose metadata carries no size.
//
// A bag is either a single storage file (.db3 / .mcap) or a directory holding
// metadata.yaml and one or more storage files.  A single storage file that sits
// in a bag directory counts with its siblings, because a split bag is one bag.

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace spectra::adapters::ros2
{

inline bool is_bag_storage_file(const std::filesystem::path& p)
{
    std::string ext = p.extension().string();
    for (auto& c : ext)
        c = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    return ext == ".db3" || ext == ".mcap" || ext == ".zstd";
}

// Total bytes of the bag's storage files; 0 when the path does not exist.
inline uint64_t bag_size_on_disk(const std::string& path)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path        p(path);
    if (p.empty() || !fs::exists(p, ec))
        return 0;

    fs::path dir;
    if (fs::is_directory(p, ec))
        dir = p;
    else if (fs::exists(p.parent_path() / "metadata.yaml", ec))
        dir = p.parent_path();
    else
    {
        const auto sz = fs::file_size(p, ec);
        return ec ? 0 : static_cast<uint64_t>(sz);
    }

    uint64_t total = 0;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code fec;
        if (!it->is_regular_file(fec) || !is_bag_storage_file(it->path()))
            continue;
        const auto sz = it->file_size(fec);
        if (!fec)
            total += static_cast<uint64_t>(sz);
    }
    return total;
}

}   // namespace spectra::adapters::ros2
