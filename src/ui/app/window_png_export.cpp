#include "window_png_export.hpp"

#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <spectra/custom_series.hpp>
#include <system_error>
#include <utility>

#include "platform/clipboard_image.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "io/html_export.hpp"
#include "io/pdf_export_internal.hpp"
#include "io/svg_export_internal.hpp"
#include "ui/theme/svg_style.hpp"
#include "ui/theme/theme.hpp"
#include "window_ui_context.hpp"

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
#endif
#ifdef SPECTRA_USE_IMGUI
    #include "ui/app/offscreen_export.hpp"
    #include "ui/workspace/figure_copy.hpp"
#endif

namespace spectra
{

namespace
{

// Resample one channel-interleaved RGBA8 image into a cw x ch block of dst
// (row stride dst_w) starting at (ox, oy).
void resample_rgba(const uint8_t* src,
                   uint32_t       src_w,
                   uint32_t       src_h,
                   uint8_t*       dst,
                   uint32_t       dst_w,
                   uint32_t       ox,
                   uint32_t       oy,
                   uint32_t       cw,
                   uint32_t       ch)
{
    const double sx         = static_cast<double>(src_w) / static_cast<double>(cw);
    const double sy         = static_cast<double>(src_h) / static_cast<double>(ch);
    const size_t src_stride = static_cast<size_t>(src_w) * 4;

    for (uint32_t y = 0; y < ch; ++y)
    {
        uint8_t* drow = dst + (static_cast<size_t>(oy) + y) * dst_w * 4 + ox * 4;
        for (uint32_t x = 0; x < cw; ++x)
        {
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            if (sx > 1.0 || sy > 1.0)
            {
                // Shrinking (on at least one axis): average the covered source area.
                const double x0   = x * sx;
                const double x1   = std::min<double>(src_w, x0 + std::max(sx, 1.0));
                const double y0   = y * sy;
                const double y1   = std::min<double>(src_h, y0 + std::max(sy, 1.0));
                double       wsum = 0.0;
                for (auto yi = static_cast<uint32_t>(y0); yi < src_h && yi < y1; ++yi)
                {
                    const double wy = std::min<double>(yi + 1, y1) - std::max<double>(yi, y0);
                    if (wy <= 0.0)
                        continue;
                    const uint8_t* srow = src + yi * src_stride;
                    for (auto xi = static_cast<uint32_t>(x0); xi < src_w && xi < x1; ++xi)
                    {
                        const double wx = std::min<double>(xi + 1, x1) - std::max<double>(xi, x0);
                        if (wx <= 0.0)
                            continue;
                        const double w = wx * wy;
                        for (int c = 0; c < 4; ++c)
                            acc[c] += w * srow[xi * 4 + c];
                        wsum += w;
                    }
                }
                if (wsum > 0.0)
                    for (double& a : acc)
                        a /= wsum;
            }
            else
            {
                // Enlarging: bilinear between the nearest source pixel centers.
                const double fx  = std::clamp((x + 0.5) * sx - 0.5, 0.0, src_w - 1.0);
                const double fy  = std::clamp((y + 0.5) * sy - 0.5, 0.0, src_h - 1.0);
                const auto   x0  = static_cast<uint32_t>(fx);
                const auto   y0  = static_cast<uint32_t>(fy);
                const auto   x1  = std::min(x0 + 1, src_w - 1);
                const auto   y1  = std::min(y0 + 1, src_h - 1);
                const double tx  = fx - x0;
                const double ty  = fy - y0;
                const auto*  p00 = src + y0 * src_stride + x0 * 4;
                const auto*  p10 = src + y0 * src_stride + x1 * 4;
                const auto*  p01 = src + y1 * src_stride + x0 * 4;
                const auto*  p11 = src + y1 * src_stride + x1 * 4;
                for (int c = 0; c < 4; ++c)
                {
                    const double top = p00[c] + (p10[c] - p00[c]) * tx;
                    const double bot = p01[c] + (p11[c] - p01[c]) * tx;
                    acc[c]           = top + (bot - top) * ty;
                }
            }
            for (int c = 0; c < 4; ++c)
                drow[x * 4 + c] = static_cast<uint8_t>(std::clamp(std::lround(acc[c]), 0L, 255L));
        }
    }
}

}   // namespace

void fit_rgba_image(const uint8_t* src,
                    uint32_t       src_w,
                    uint32_t       src_h,
                    uint8_t*       dst,
                    uint32_t       dst_w,
                    uint32_t       dst_h)
{
    if (!dst || dst_w == 0 || dst_h == 0)
        return;
    std::fill(dst, dst + static_cast<size_t>(dst_w) * dst_h * 4, uint8_t{0});
    if (!src || src_w == 0 || src_h == 0)
        return;

    if (src_w == dst_w && src_h == dst_h)
    {
        std::copy(src, src + static_cast<size_t>(src_w) * src_h * 4, dst);
        return;
    }

    const double scale =
        std::min(static_cast<double>(dst_w) / src_w, static_cast<double>(dst_h) / src_h);
    const auto cw = std::clamp(static_cast<uint32_t>(std::lround(src_w * scale)), 1u, dst_w);
    const auto ch = std::clamp(static_cast<uint32_t>(std::lround(src_h * scale)), 1u, dst_h);
    resample_rgba(src, src_w, src_h, dst, dst_w, (dst_w - cw) / 2, (dst_h - ch) / 2, cw, ch);
}

void WindowPngExport::reset()
{
    path_.clear();
    theme_.clear();
    requested_width_      = 0;
    requested_height_     = 0;
    active_               = false;
    copy_to_clipboard_    = false;
    awaiting_gpu_capture_ = false;
}

void WindowPngExport::collect(VulkanBackend* vk)
{
    if (!active_)
        return;
    if (awaiting_gpu_capture_ && vk && vk->has_pending_capture())
        return;   // The frame that reads it back has not run yet.
    awaiting_gpu_capture_ = false;

    std::vector<uint8_t> pixels;
    uint32_t             w = 0;
    uint32_t             h = 0;
    if (!vk || !vk->take_surface_capture(pixels, w, h) || w == 0 || h == 0)
    {
        SPECTRA_LOG_ERROR("export",
                          "PNG export failed: the window frame could not be read back ({})",
                          copy_to_clipboard_ ? std::string("clipboard") : path_);
        if (!path_.empty())
            finished_pngs_.push_back({path_, "the window could not be read back"});
        reset();
        return;
    }

    // An explicit size is honoured by scaling the rendered frame, never by
    // cropping it to (or padding it from) its top-left corner.
    const uint32_t out_w = requested_width_ > 0 ? requested_width_ : w;
    const uint32_t out_h = requested_height_ > 0 ? requested_height_ : h;
    if (out_w != w || out_h != h)
    {
        std::vector<uint8_t> fitted(static_cast<size_t>(out_w) * out_h * 4);
        fit_rgba_image(pixels.data(), w, h, fitted.data(), out_w, out_h);
        pixels = std::move(fitted);
    }

    if (copy_to_clipboard_)
    {
        auto        png = ImageExporter::write_png_to_memory(pixels.data(), out_w, out_h);
        std::string why;
        if (!png.empty() && platform::copy_image_to_clipboard(png.data(), png.size(), &why))
            SPECTRA_LOG_INFO("export", "Figure copied to clipboard");
        else
            SPECTRA_LOG_WARN("export", "Clipboard image copy failed: " + why);
    }
    else if (!path_.empty())
    {
        if (ImageExporter::write_png(path_, pixels.data(), out_w, out_h))
        {
            SPECTRA_LOG_INFO("export", "Saved PNG: " + path_);
            finished_pngs_.push_back({path_, ""});
        }
        else
        {
            SPECTRA_LOG_ERROR("export", "Failed to write PNG: " + path_);
            failed_saves_.push_back(path_);
            finished_pngs_.push_back({path_, "cannot write " + path_});
        }
    }
    reset();
}

bool WindowPngExport::schedule(Figure& fig, VulkanBackend* vk, WindowContext* target_window)
{
    auto& req = fig.export_req_;
    if (active_ || (req.png_path.empty() && !req.copy_to_clipboard))
        return false;

    path_                 = req.png_path;
    theme_                = req.png_theme;
    requested_width_      = req.png_width;
    requested_height_     = req.png_height;
    copy_to_clipboard_    = req.copy_to_clipboard;
    active_               = true;
    awaiting_gpu_capture_ = true;

    if (req.png_transparent)
        SPECTRA_LOG_WARN("export",
                         "Transparent background is not available for a window capture; "
                         "{} is written opaque (use the Export dialog or a headless app)",
                         path_.empty() ? std::string("the clipboard image") : path_);
    req.png_path.clear();
    req.png_theme.clear();
    req.png_transparent    = false;
    req.png_width          = 0;
    req.png_height         = 0;
    req.copy_to_clipboard  = false;
    req.png_window_capture = false;

    if (!vk)
    {
        SPECTRA_LOG_ERROR("export", "Windowed PNG export needs the Vulkan backend");
        if (!path_.empty())
            finished_pngs_.push_back({path_, "needs the Vulkan backend"});
        reset();
        return false;
    }
    // Size is resolved when the capture runs (see request_surface_capture).
    vk->request_surface_capture(target_window);
    return true;
}

bool figure_has_plugin_series(const Figure& fig)
{
    auto holds = [](const auto& axes_list)
    {
        for (const auto& ax : axes_list)
        {
            if (!ax)
                continue;
            for (const auto& sp : ax->series())
                if (dynamic_cast<const CustomSeries*>(sp.get()))
                    return true;
        }
        return false;
    };
    return holds(fig.axes()) || holds(fig.all_axes());
}

#ifdef SPECTRA_USE_IMGUI
namespace
{

// How to render @p req of @p fig.
OffscreenExportJob make_offscreen_job(const Figure&              fig,
                                      const FigureExportRequest& req,
                                      ui::ThemeManager*          theme_mgr)
{
    OffscreenExportJob job;
    job.format             = ui::settings::ExportFormat::Png;
    job.size.layout_width  = std::max(1u, fig.width());
    job.size.layout_height = std::max(1u, fig.height());
    job.size.pixel_width   = req.png_width > 0 ? req.png_width : job.size.layout_width;
    job.size.pixel_height  = req.png_height > 0 ? req.png_height : job.size.layout_height;
    job.size.dpi           = req.png_dpi;   // 0: no pHYs chunk
    if (theme_mgr)
    {
        job.app_theme   = theme_mgr->current_theme_name();
        job.app_palette = theme_mgr->current_data_palette_name();
    }
    job.export_theme = req.png_theme;
    job.transparent  = req.png_transparent;
    return job;
}

// The PNG and clipboard part of a figure's request, taken out of it.
FigureExportRequest take_png_request(Figure& fig)
{
    FigureExportRequest& req = fig.export_req_;
    FigureExportRequest  png;
    png.png_path          = std::exchange(req.png_path, {});
    png.png_theme         = std::exchange(req.png_theme, {});
    png.png_width         = std::exchange(req.png_width, 0u);
    png.png_height        = std::exchange(req.png_height, 0u);
    png.png_dpi           = std::exchange(req.png_dpi, 0.0f);
    png.png_transparent   = std::exchange(req.png_transparent, false);
    png.copy_to_clipboard = std::exchange(req.copy_to_clipboard, false);
    return png;
}

// No second render device (or the copy failed): a window screenshot is better
// than nothing.  Asked for again with that option.
void capture_window_instead(Figure& fig, FigureExportRequest png, const std::string& error)
{
    SPECTRA_LOG_WARN("export",
                     "Offscreen figure render unavailable ({}); capturing the window instead",
                     error);
    png.png_window_capture   = true;
    FigureExportRequest& req = fig.export_req_;
    if (!req.png_path.empty() || req.copy_to_clipboard)
    {
        // A newer request is there: the file waits behind it, the clipboard
        // gets its image.
        req.copy_to_clipboard |= png.copy_to_clipboard;
        if (!png.png_path.empty())
            fig.queued_exports_.push_back(std::move(png));
        return;
    }
    req.png_path           = std::move(png.png_path);
    req.png_theme          = std::move(png.png_theme);
    req.png_width          = png.png_width;
    req.png_height         = png.png_height;
    req.png_dpi            = png.png_dpi;
    req.png_transparent    = png.png_transparent;
    req.copy_to_clipboard  = png.copy_to_clipboard;
    req.png_window_capture = true;
}

}   // namespace
#endif

// True when the pending PNG / clipboard request of @p fig is one for the
// offscreen render.
static bool wants_offscreen_png(const Figure& fig)
{
    const auto& req = fig.export_req_;
    return (!req.png_path.empty() || req.copy_to_clipboard) && !req.png_window_capture
           && !figure_has_plugin_series(fig);
}

bool service_offscreen_png_request(Figure& fig, ui::ThemeManager* theme_mgr)
{
    if (!wants_offscreen_png(fig))
        return false;
#ifdef SPECTRA_USE_IMGUI
    OffscreenPngQueue::Image image;
    image.request = take_png_request(fig);
    image.figure  = std::make_shared<const FigureCopy>(fig);
    render_offscreen_image(make_offscreen_job(fig, image.request, theme_mgr), image);
    if (deliver_offscreen_image(image))
        return true;
    capture_window_instead(fig, std::move(image.request), image.error);
#else
    (void)theme_mgr;
    SPECTRA_LOG_WARN("export", "Offscreen figure export is not built in; capturing the window");
    fig.export_req_.png_window_capture = true;
#endif
    return false;
}

void WindowPngExport::render_offscreen(Figure&               fig,
                                       uint64_t              figure_id,
                                       const VulkanBackend*  vk,
                                       ui::ThemeManager*     theme_mgr,
                                       std::function<void()> wake)
{
    if (!wants_offscreen_png(fig))
        return;
#ifdef SPECTRA_USE_IMGUI
    OffscreenPngQueue::Image image;
    image.figure_id = figure_id;
    image.request   = take_png_request(fig);
    // Taken now: the image shows the figure as it was when it was asked for.
    image.figure           = std::make_shared<const FigureCopy>(fig);
    OffscreenExportJob job = make_offscreen_job(fig, image.request, theme_mgr);
    job.device_of          = vk;
    offscreen_.push(
        std::move(image),
        [job](OffscreenPngQueue::Image& img) { render_offscreen_image(job, img); },
        std::move(wake));
#else
    (void)figure_id;
    (void)vk;
    (void)wake;
    service_offscreen_png_request(fig, theme_mgr);
#endif
}

size_t WindowPngExport::collect_offscreen(FigureRegistry& registry)
{
    size_t delivered = 0;
#ifdef SPECTRA_USE_IMGUI
    for (OffscreenPngQueue::Image& image : offscreen_.take_finished())
    {
        if (deliver_offscreen_image(image))
        {
            ++delivered;
            if (!image.request.png_path.empty())
                finished_pngs_.push_back({image.request.png_path, ""});
        }
        else if (Figure* fig = registry.get(image.figure_id))
            capture_window_instead(*fig, std::move(image.request), image.error);
        else
        {
            SPECTRA_LOG_ERROR("export", "The image was not written: {}", image.error);
            if (!image.request.png_path.empty())
            {
                failed_saves_.push_back(image.request.png_path);
                finished_pngs_.push_back({image.request.png_path, image.error});
            }
        }
    }
#else
    (void)registry;
#endif
    return delivered;
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
WindowContext* find_window_for_figure(WindowManager* window_mgr, uint64_t fig_id)
{
    if (!window_mgr)
        return nullptr;
    for (auto* wctx : window_mgr->windows())
    {
        if (!wctx)
            continue;
        const auto& figs = wctx->assigned_figures;
        if (std::find(figs.begin(), figs.end(), fig_id) != figs.end())
            return wctx;
    }
    return nullptr;
}
#endif

namespace
{

// Runs `write(style)` for a vector export of `f` drawn with `theme` (empty: the
// active one): the figure is laid out and coloured as the GPU path would draw it.
template <typename Write>
bool write_vector_export(Figure&            f,
                         ui::ThemeManager*  theme_mgr,
                         const std::string& theme,
                         bool               transparent,
                         bool               vectors_only,
                         Write&&            write)
{
    ui::ScopedExportTheme export_theme(theme_mgr, theme);
    f.compute_layout();
    // Same plot surface as the GPU path: the figure's background override (if
    // any) decides ink, letter shades and palette.
    if (theme_mgr)
    {
        const ui::ThemeColors surface = theme_mgr->plot_surface_colors(f.style());
        ui::resolve_auto_series_colors(f,
                                       theme_mgr->plot_surface_data_palette(f.style()),
                                       ui::is_light_plot_background(surface),
                                       ui::effective_figure_background(f.style(), surface));
    }
    SvgStyle style = theme_mgr ? ui::svg_style_from_theme(theme_mgr->plot_surface_colors(f.style()))
                               : SvgStyle{};
    style.transparent_background = transparent;
    style.vectors_only           = vectors_only;
    return write(style);
}

}   // namespace

bool write_pending_svg(Figure& f, ui::ThemeManager* theme_mgr, const SvgExportHost* svg_host)
{
    if (f.export_req_.svg_path.empty())
        return true;
    const std::string path         = std::move(f.export_req_.svg_path);
    const std::string theme        = std::move(f.export_req_.svg_theme);
    const bool        transparent  = f.export_req_.svg_transparent;
    const bool        vectors_only = f.export_req_.svg_vectors_only;
    const bool        embed_font   = f.export_req_.svg_embed_font;
    f.export_req_.svg_path.clear();
    f.export_req_.svg_theme.clear();
    f.export_req_.svg_transparent  = false;
    f.export_req_.svg_vectors_only = false;
    f.export_req_.svg_embed_font   = false;

    // Plugin series are drawn by their type's vector export callback when the
    // caller supplies one (in-proc App); otherwise they become XML comments.
    const bool ok = write_vector_export(f,
                                        theme_mgr,
                                        theme,
                                        transparent,
                                        vectors_only,
                                        [&](SvgStyle& style)
                                        {
                                            style.embed_font = embed_font;
                                            return svg_host
                                                       ? svg_export_write(path, f, style, *svg_host)
                                                       : SvgExporter::write_svg(path, f, style);
                                        });
    if (!ok)
        SPECTRA_LOG_ERROR("app", "Failed to write SVG: {}", path);
    return ok;
}

bool write_pending_pdf(Figure& f, ui::ThemeManager* theme_mgr, const SvgExportHost* svg_host)
{
    if (f.export_req_.pdf_path.empty())
        return true;
    const std::string path         = std::move(f.export_req_.pdf_path);
    const std::string theme        = std::move(f.export_req_.pdf_theme);
    const bool        transparent  = f.export_req_.pdf_transparent;
    const bool        vectors_only = f.export_req_.pdf_vectors_only;
    f.export_req_.pdf_path.clear();
    f.export_req_.pdf_theme.clear();
    f.export_req_.pdf_transparent  = false;
    f.export_req_.pdf_vectors_only = false;

    const bool ok =
        write_vector_export(f,
                            theme_mgr,
                            theme,
                            transparent,
                            vectors_only,
                            [&](const SvgStyle& style)
                            {
                                const PdfPage page{&f, style};
                                return pdf_export_write(path,
                                                        std::span<const PdfPage>(&page, 1),
                                                        svg_host ? *svg_host : SvgExportHost{});
                            });
    if (!ok)
        SPECTRA_LOG_ERROR("app", "Failed to write PDF: {}", path);
    return ok;
}

bool write_pending_html(Figure& f, ui::ThemeManager* theme_mgr, const SvgExportHost* svg_host)
{
    if (f.export_req_.html_path.empty())
        return true;
    const std::string path   = std::exchange(f.export_req_.html_path, {});
    const std::string theme  = std::exchange(f.export_req_.html_theme, {});
    const auto        extras = std::exchange(f.export_req_.html_extras, nullptr);

    const bool ok =
        write_vector_export(f,
                            theme_mgr,
                            theme,
                            /*transparent=*/false,
                            /*vectors_only=*/false,
                            [&](const SvgStyle& style)
                            {
                                return html_export_write(path,
                                                         f,
                                                         style,
                                                         svg_host ? *svg_host : SvgExportHost{},
                                                         extras ? *extras : HtmlExtras{});
                            });
    if (!ok)
        SPECTRA_LOG_ERROR("app", "Failed to write HTML: {}", path);
    return ok;
}

// Says in the window with @p active_id (else in the first one) which files could
// not be written.  False without a window.
static bool show_failed_saves(const std::vector<std::string>& files,
                              WindowManager*                  window_mgr,
                              uint64_t                        active_id)
{
#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
    if (files.empty() || !window_mgr)
        return false;
    WindowContext* window = find_window_for_figure(window_mgr, active_id);
    if (!window && !window_mgr->windows().empty())
        window = window_mgr->windows().front();
    if (!window || !window->ui_ctx)
        return false;
    for (const std::string& file : files)
        window->ui_ctx->toasts.error("Could not save the image", file);
    return true;
#else
    (void)files;
    (void)window_mgr;
    (void)active_id;
    return false;
#endif
}

bool service_window_exports(WindowPngExport&     png_export,
                            FigureRegistry&      registry,
                            uint64_t             active_id,
                            VulkanBackend*       vk,
                            WindowManager*       window_mgr,
                            ui::ThemeManager*    theme_mgr,
                            const SvgExportHost* svg_host)
{
    png_export.failed_saves_.clear();
    png_export.finished_pngs_.clear();
    png_export.collect(vk);
    png_export.collect_offscreen(registry);

    // Further save_png() / save_svg() / save_pdf() requests of a figure take
    // their turn once its previous ones were scheduled or written.
    for (auto id : registry.all_ids())
    {
        if (Figure* fig = registry.get(id))
            fig->promote_queued_export();
    }

    // Figure-only PNG / clipboard images, for every figure (not just the one
    // on screen): rendered offscreen.  With windows that happens on another
    // thread, or they would freeze; without, before this call returns.
    for (auto id : registry.all_ids())
    {
        Figure* fig = registry.get(id);
        if (!fig)
            continue;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (window_mgr)
        {
            png_export.render_offscreen(*fig, id, vk, theme_mgr, window_mgr->waker());
            continue;
        }
#endif
        service_offscreen_png_request(*fig, theme_mgr);
    }

    bool scheduled = false;
    if (Figure* active = registry.get(active_id); active && !png_export.active())
    {
        WindowContext* target_wctx = nullptr;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // Target the window that owns this figure so multi-window captures
        // read the correct swapchain image.
        target_wctx = find_window_for_figure(window_mgr, active_id);
#else
        (void)window_mgr;
#endif
        scheduled = png_export.schedule(*active, vk, target_wctx);
    }

    // SVG / PDF / HTML are CPU exports of the figure model: write them now, not at shutdown.
    for (auto id : registry.all_ids())
    {
        Figure* fig = registry.get(id);
        if (!fig)
            continue;
        const std::string svg  = fig->export_req_.svg_path;
        const std::string pdf  = fig->export_req_.pdf_path;
        const std::string html = fig->export_req_.html_path;
        if (!svg.empty() && !write_pending_svg(*fig, theme_mgr, svg_host))
            png_export.failed_saves_.push_back(svg);
        if (!pdf.empty() && !write_pending_pdf(*fig, theme_mgr, svg_host))
            png_export.failed_saves_.push_back(pdf);
        if (!html.empty() && !write_pending_html(*fig, theme_mgr, svg_host))
            png_export.failed_saves_.push_back(html);
    }
    const bool shown = show_failed_saves(png_export.failed_saves_, window_mgr, active_id);
    return scheduled || shown;
}

}   // namespace spectra
