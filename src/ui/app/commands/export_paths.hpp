// export_paths.hpp — Which folder an export's save dialog starts in.

#pragma once

#include <filesystem>
#include <string>

namespace spectra
{

// The folder an export's save dialog starts in (QA S6-06), first that is set:
//   1. the folder of the last export from this window (@p last_export_dir),
//   2. the folder of the data on screen (@p data_folder),
//   3. the folder of the window's .spectra file (@p document_path),
//   4. the folder of the last export in an earlier session (@p remembered).
// Empty: the dialog's default (the home folder).
inline std::string choose_export_start_dir(const std::string& last_export_dir,
                                           const std::string& data_folder,
                                           const std::string& document_path,
                                           const std::string& remembered)
{
    if (!last_export_dir.empty())
        return last_export_dir;
    if (!data_folder.empty())
        return data_folder;
    if (!document_path.empty())
    {
        std::string dir = std::filesystem::path(document_path).parent_path().string();
        if (!dir.empty())
            return dir;
    }
    return remembered;
}

}   // namespace spectra
