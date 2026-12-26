#pragma once

// offscreen_export.hpp — export a copy of a figure with a headless App.
//
// The Export options dialog (file.export_dialog) needs what a window capture
// cannot give: any size / DPI, a transparent background, another theme or
// plot style, and a preview of all that.  Like the daemon's REQ_EXPORT_FIGURE
// (daemon/figure_export.cpp) it draws a copy of the figure with a headless App
// (offscreen Vulkan), through the same export path as Figure::save_png /
// save_svg / save_pdf in a headless program.  The copy is a FigureCopy: the
// window only takes it, everything else happens on the export's thread.  Plugin
// series are not included.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ui/app/offscreen_png_queue.hpp"
#include "ui/settings/export_settings.hpp"

namespace spectra
{

class Figure;
struct FigureCopy;
class VulkanBackend;

struct OffscreenExportJob
{
    /// The figure to export, only read.  Who starts the job keeps the copy until
    /// it is done, and lets go of it on the figure's thread (doc::SamplesCopy).
    const FigureCopy*                figure = nullptr;
    std::string                      out_path;   ///< file to write
    ui::settings::ExportFormat       format = ui::settings::ExportFormat::Png;
    ui::settings::ResolvedExportSize size;
    std::string app_theme;      ///< theme the headless app starts with ("current")
    std::string app_palette;    ///< data palette it starts with
    std::string export_theme;   ///< ExportOptions::theme ("" = app_theme)
    std::string style;          ///< plot style to apply first ("" = keep)
    bool        transparent  = false;
    bool        vectors_only = false;   ///< ExportOptions::vectors_only
    /// Read the user's settings and themes too, as savefig() in Python does.
    bool user_settings = false;
    /// Draw the notes and the data tips of 2D plots that figure->overlay holds.
    bool notes = true;
    /// The backend of the windows: rendering on its device does not stop them,
    /// starting another one can.  It must outlive the job.  Null: a new device.
    const VulkanBackend* device_of = nullptr;
};

/// The height that shows all plots of a figure that scrolls in its window; 0
/// when they fit.
uint32_t full_export_height(const Figure& figure);

/// A unique temporary file path with the given extension (no file is created).
std::string offscreen_temp_path(const std::string& extension);

/// Load the copy, apply the job's size / style and export it.  Blocks; safe to
/// run on a worker thread (it owns its own App, renderer and GPU device).
/// Returns false and sets `error` on failure.
bool run_offscreen_export(const OffscreenExportJob& job, std::string* error = nullptr);

/// Render image.figure with the options of `job` for `image`: to the file it
/// asks for, or the bytes for the clipboard.  Blocks; any thread.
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
