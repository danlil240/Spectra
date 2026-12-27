#pragma once

// window_png_export.hpp — services Figure::save_png() / copy_to_clipboard()
// requests in windowed mode (inproc App::step and the multiproc window agent).
//
// Figure::save_png() / copy_to_clipboard() write the figure alone: it is
// rendered offscreen by a headless copy (export_figure_png_offscreen), so no
// menus, toasts or status bar end up in the image and explicit sizes, themes
// and a transparent background all apply.  A window screenshot is only taken
// when the request asks for one (FigureExportRequest::png_window_capture,
// Tools > Screenshot (Window)), when the figure holds plugin series (which
// the copy cannot carry) or when no second render device is available.
//
// A window screenshot is read back from the swapchain image of a later frame, right
// before it is presented.  The window can change size between the request and
// that frame (minimum-size enforcement after the first frame, a user resize, a
// DPI change), so the capture size is resolved when the capture executes, from
// the image that frame actually rendered.  A default-sized export is written at
// that size; an explicitly sized export is scaled to the requested size
// (aspect preserved) instead of being cropped or padded.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ui/app/offscreen_png_queue.hpp"

namespace spectra
{

class Figure;
class FigureRegistry;
struct SvgExportHost;
class VulkanBackend;
struct WindowContext;
class WindowManager;

namespace ui
{
class ThemeManager;
}

// Scale a tightly packed RGBA8 image of src_w x src_h into a dst_w x dst_h
// buffer.  The image is scaled uniformly to fit (area-averaged when shrinking,
// bilinear when enlarging) and centered; uncovered pixels are transparent
// (all zero).  @p dst must hold dst_w * dst_h * 4 bytes.
void fit_rgba_image(const uint8_t* src,
                    uint32_t       src_w,
                    uint32_t       src_h,
                    uint8_t*       dst,
                    uint32_t       dst_w,
                    uint32_t       dst_h);

class WindowPngExport
{
   public:
    // True while a request is scheduled or its capture is waiting to be written.
    bool active() const { return active_; }
    // True while the capture has been requested but not yet collected; the
    // next rendered frame is the one that is read back.
    bool awaiting_capture() const { return active_ && awaiting_gpu_capture_; }
    // Per-export theme of the scheduled capture (empty = app theme).
    const std::string& theme() const { return theme_; }

    // Write the finished capture of a previous frame (PNG file or clipboard).
    // Does nothing while the capture is still pending.  Call once per step,
    // after the frame has been rendered.
    void collect(VulkanBackend* vk);

    // Schedule a capture for the pending PNG / clipboard request of @p fig, if
    // any and none is active.  @p target_window is the window showing @p fig
    // (null = the next frame of any window).  Returns true when scheduled; the
    // figure's request is consumed either way once it is examined.
    bool schedule(Figure& fig, VulkanBackend* vk, WindowContext* target_window);

    // Renders the pending PNG / clipboard request of @p fig, if any, from a copy
    // of the figure on another thread; collect_offscreen() ends it.  Leaves a
    // request that needs a window capture.  @p wake: the image is ready.
    void render_offscreen(Figure&               fig,
                          uint64_t              figure_id,
                          const VulkanBackend*  vk,
                          ui::ThemeManager*     theme_mgr,
                          std::function<void()> wake);
    // Puts finished images on the clipboard; asks for a window capture where
    // the offscreen render failed.  Returns how many images were delivered.
    size_t collect_offscreen(FigureRegistry& registry);
    // Waits for the images that are still being rendered, then collects them.
    size_t finish_offscreen(FigureRegistry& registry)
    {
        offscreen_.finish();
        return collect_offscreen(registry);
    }

    // Files that could not be written since the last service_window_exports()
    // call began.
    const std::vector<std::string>& failed_saves() const { return failed_saves_; }

    // PNG files that were asked for and are written now, or failed for good, since
    // that call began.
    struct FinishedPng
    {
        std::string path;
        std::string error;   // empty: the file is there
    };
    const std::vector<FinishedPng>& finished_pngs() const { return finished_pngs_; }

   private:
    friend bool service_window_exports(WindowPngExport&,
                                       FigureRegistry&,
                                       uint64_t,
                                       VulkanBackend*,
                                       WindowManager*,
                                       ui::ThemeManager*,
                                       const SvgExportHost*);

    void reset();

    OffscreenPngQueue offscreen_;

    std::vector<std::string> failed_saves_;
    std::vector<FinishedPng> finished_pngs_;

    std::string path_;
    std::string theme_;
    uint32_t    requested_width_      = 0;   // 0 = size of the rendered frame
    uint32_t    requested_height_     = 0;
    bool        active_               = false;
    bool        copy_to_clipboard_    = false;
    bool        awaiting_gpu_capture_ = false;
};

// True if any axes of @p fig holds a plugin (custom) series.
bool figure_has_plugin_series(const Figure& fig);

// Serve the pending PNG / clipboard request of @p fig with the offscreen
// render.  Returns true when the request was consumed (written or failed for
// good); false leaves it for a window capture.  Blocks for the duration of the
// render.
bool service_offscreen_png_request(Figure& fig, ui::ThemeManager* theme_mgr);

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
// The window whose assigned figures contain @p fig_id, or null.
WindowContext* find_window_for_figure(WindowManager* window_mgr, uint64_t fig_id);
#endif

// Write the pending SVG request of @p fig (if any) and clear it.  Returns false
// only when a write was attempted and failed.
// @p svg_host (optional) supplies host services such as plugin series export.
bool write_pending_svg(Figure&              fig,
                       ui::ThemeManager*    theme_mgr,
                       const SvgExportHost* svg_host = nullptr);

// Same for the pending PDF request (one page).
bool write_pending_pdf(Figure&              fig,
                       ui::ThemeManager*    theme_mgr,
                       const SvgExportHost* svg_host = nullptr);

// Same for the pending HTML request, with its FigureExportRequest::html_extras.
bool write_pending_html(Figure&              fig,
                        ui::ThemeManager*    theme_mgr,
                        const SvgExportHost* svg_host = nullptr);

// One frame of windowed export servicing, shared by App::step() (inproc) and
// the multiproc window agent, called after the frame has been rendered:
//  - writes a finished PNG / clipboard capture,
//  - renders every figure's pending PNG / clipboard request with the offscreen
//    figure render: on another thread when there is a @p window_mgr (a later
//    call delivers it), else before returning; a request that asks for (or
//    needs) a window screenshot is scheduled as a capture of the active
//    figure's window,
//  - writes every figure's pending SVG / PDF request right away,
//  - says in the window (a toast) which file could not be written.
// @p active_id may be INVALID / unknown (no PNG scheduled).  Returns true when
// a PNG capture was scheduled or a failure is shown: the caller must make the
// next frame render.
bool service_window_exports(WindowPngExport&     png_export,
                            FigureRegistry&      registry,
                            uint64_t             active_id,
                            VulkanBackend*       vk,
                            WindowManager*       window_mgr,
                            ui::ThemeManager*    theme_mgr,
                            const SvgExportHost* svg_host = nullptr);

}   // namespace spectra
