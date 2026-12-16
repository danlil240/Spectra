#pragma once

// Text the status bar shows while a bag is open: which bag, and where the
// playhead is in it.

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

namespace spectra::adapters::ros2
{

// The name of the bag: the folder name for a bag folder, otherwise the file
// name.  A storage file inside a bag folder (folder/bag_0.db3) is named after
// the folder, because that is what the user opened.
inline std::string bag_display_name(const std::string& path)
{
    namespace fs = std::filesystem;
    if (path.empty())
        return {};

    fs::path p(path);
    while (p.has_filename() == false && p.has_parent_path() && p != p.root_path())
        p = p.parent_path();   // drop a trailing separator

    std::error_code ec;
    if (!fs::is_directory(p, ec) && fs::exists(p.parent_path() / "metadata.yaml", ec))
    {
        const std::string folder = p.parent_path().filename().string();
        if (!folder.empty())
            return folder;
    }
    return p.filename().string();
}

// "t=29.94 / 59.00 s": playhead and total length, in seconds from the bag start.
inline std::string bag_position_text(double playhead_sec, double duration_sec)
{
    return std::format("t={:.2f} / {:.2f} s", playhead_sec, duration_sec);
}

// "2 plots · 126 msgs", singular for one ("1 plot · 1 msg").
inline std::string plot_message_count_text(int plots, uint64_t messages)
{
    return std::format("{} plot{} \xC2\xB7 {} msg{}",
                       plots,
                       plots == 1 ? "" : "s",
                       messages,
                       messages == 1 ? "" : "s");
}

}   // namespace spectra::adapters::ros2
