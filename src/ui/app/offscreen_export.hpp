#pragma once

// offscreen_export.hpp — export a copy of a figure with a headless App.
//
// The Export options dialog (file.export_dialog) needs what a window capture
// cannot give: any size / DPI, a transparent background, another theme or
// plot style, and a preview of all that.  Like the daemon's REQ_EXPORT_FIGURE
// (daemon/figure_export.cpp) it draws a copy of the figure with a headless App
// (offscreen Vulkan), through the same export path as Figure::save_png /
// save_svg / save_pdf in a headless program.  The copy is made with
// FigureSerializer (a .spectra file), so plugin series are not included.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ui/app/offscreen_png_queue.hpp"
#include "ui/settings/export_settings.hpp"

namespace spectra
{

class Figure;
class VulkanBackend;

struct OffscreenExportJob
{
    std::string                figure_file;   ///< .spectra copy of the figure (snapshot_figure)
    std::string                out_path;      ///< file to write
    ui::settings::ExportFormat format = ui::settings::ExportFormat::Png;
    ui::settings::ResolvedExportSize size;
    std::string app_theme;      ///< theme the headless app starts with ("current")
    std::string app_palette;    ///< data palette it starts with
    std::string export_theme;   ///< ExportOptions::theme ("" = app_theme)
    std::string style;          ///< plot style to apply first ("" = keep)
    bool        transparent  = false;
    bool        vectors_only = false;   ///< ExportOptions::vectors_only
    /// The backend of the windows: rendering on its device does not stop them,
    /// starting another one can.  It must outlive the job.  Null: a new device.
    const VulkanBackend* device_of = nullptr;
};

/// Write a .spectra copy of `figure` to `path` (UI thread).
bool snapshot_figure(const Figure& figure, const std::string& path);

/// The same to a temporary file, set as the job's figure_file.
bool snapshot_offscreen_job(const Figure& figure, OffscreenExportJob& job);

/// A unique temporary file path with the given extension (no file is created).
std::string offscreen_temp_path(const std::string& extension);

/// Load the copy, apply the job's size / style and export it.  Blocks; safe to
/// run on a worker thread (it owns its own App, renderer and GPU device).
/// Returns false and sets `error` on failure.
bool run_offscreen_export(const OffscreenExportJob& job, std::string* error = nullptr);

/// Render `job` for `image`: to the file it asks for, or the bytes for the
/// clipboard.  Deletes the job's copy of the figure.  Blocks; any thread.
void render_offscreen_image(OffscreenExportJob job, OffscreenPngQueue::Image& image);

/// Then, on the main thread: put the bytes on the clipboard.  False, with
/// image.error set, when nothing of the request could be done.
bool deliver_offscreen_image(OffscreenPngQueue::Image& image);

struct PreviewImage
{
    std::vector<uint8_t> rgba;
    uint32_t             width  = 0;
    uint32_t             height = 0;
};

/// Render the job as a PNG (format and out_path are ignored) and return it
/// shrunk to fit max_w x max_h.  Empty image on failure.
PreviewImage render_offscreen_preview(OffscreenExportJob job, uint32_t max_w, uint32_t max_h);

}   // namespace spectra
