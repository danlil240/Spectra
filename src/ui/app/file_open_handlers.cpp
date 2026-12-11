#include "ui/app/file_open_handlers.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

#include "ui/app/launch_files.hpp"

namespace spectra
{

uint64_t FileOpenHandlers::add(std::vector<std::string> extensions, bool directories, Fn fn)
{
    for (auto& ext : extensions)
    {
        if (!ext.empty() && ext.front() == '.')
            ext.erase(ext.begin());
        std::transform(ext.begin(),
                       ext.end(),
                       ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    }
    const uint64_t id = next_id_++;
    entries_.push_back({id, std::move(extensions), directories, std::move(fn)});
    return id;
}

bool FileOpenHandlers::remove(uint64_t id)
{
    return std::erase_if(entries_, [id](const Entry& e) { return e.id == id; }) > 0;
}

bool FileOpenHandlers::matches(const Entry& e, const std::string& path, bool is_dir) const
{
    if (is_dir)
        return e.directories;
    const std::string ext = open_file_extension(path);
    return !ext.empty()
           && std::find(e.extensions.begin(), e.extensions.end(), ext) != e.extensions.end();
}

bool FileOpenHandlers::open(uint32_t window_id, const std::string& path) const
{
    std::error_code ec;
    const bool      is_dir = std::filesystem::is_directory(path, ec);
    // Newest first; a copy, so a handler may add or remove handlers.
    const auto entries = entries_;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it)
    {
        if (it->fn && matches(*it, path, is_dir) && it->fn(window_id, path))
            return true;
    }
    return false;
}

bool FileOpenHandlers::handles(const std::string& path) const
{
    std::error_code ec;
    const bool      is_dir = std::filesystem::is_directory(path, ec);
    return std::any_of(entries_.begin(),
                       entries_.end(),
                       [&](const Entry& e) { return matches(e, path, is_dir); });
}

}   // namespace spectra
