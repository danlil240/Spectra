#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "ui/dialogs/file_dialog.hpp"

namespace spectra
{

/// Opens a native save-file dialog and waits for it (legacy, blocking call
/// sites; new code uses ask_save_path_async() from ui/dialogs/file_dialog.hpp,
/// which never blocks the UI and falls back to an in-app path prompt).
/// Returns the chosen absolute path, or std::nullopt if the user cancelled,
/// no native dialog is available, or native dialogs are off (automation).
/// Updates \p last_dir to the parent of the chosen path for next use.
///
/// Goes through FileDialogService: zenity, then kdialog on Linux (spawned
/// with a minimal environment so a workspace LD_LIBRARY_PATH never crashes a
/// snap-packaged helper), the OS dialog on Windows and macOS.
inline std::optional<std::string> ask_export_path(const char*        title,
                                                  const char*        default_name,
                                                  int                num_patterns,
                                                  const char* const* patterns,
                                                  const char*        description,
                                                  std::string&       last_dir)
{
    FileDialogRequest req;
    req.kind         = FileDialogRequest::Kind::Save;
    req.title        = title ? title : "";
    req.default_name = default_name ? default_name : "";
    req.start_dir    = last_dir;
    req.description  = description ? description : "";
    for (int i = 0; patterns != nullptr && i < num_patterns; ++i)
        req.patterns.emplace_back(patterns[i]);
    auto path = FileDialogService::instance().run_blocking(req);
    if (path)
        last_dir = std::filesystem::path(*path).parent_path().string();
    return path;
}

}   // namespace spectra
