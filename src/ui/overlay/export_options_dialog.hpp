#pragma once

// export_options_dialog.hpp — the Export options dialog (command file.export_dialog).
//
// Format (PNG / SVG / PDF / interactive HTML), theme, plot style, size in pixels or inches + DPI,
// PNG scale, transparent background, and a live preview of the result.  The
// choices are remembered in settings.json (SettingsData::export_dialog).  The
// file is written by a headless copy of the figure (ui/app/offscreen_export),
// so every option applies to all formats the same way.

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <functional>
    #include <future>
    #include <memory>
    #include <optional>
    #include <string>
    #include <vector>

    #include "render/backend.hpp"
    #include "ui/app/offscreen_export.hpp"
    #include "ui/app/offscreen_png_queue.hpp"
    #include "ui/settings/export_settings.hpp"
    #include "ui/workspace/overlay_snapshot.hpp"

namespace spectra
{

class VulkanBackend;
class Figure;

namespace ui
{
class ThemeManager;
namespace settings
{
class SettingsStore;
}
}   // namespace ui

class ExportOptionsDialog
{
   public:
    ExportOptionsDialog() = default;
    ~ExportOptionsDialog();

    ExportOptionsDialog(const ExportOptionsDialog&)            = delete;
    ExportOptionsDialog& operator=(const ExportOptionsDialog&) = delete;

    void set_settings_store(ui::settings::SettingsStore* store) { store_ = store; }
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }
    /// The windows' backend: images are rendered on its device.
    void set_backend(const VulkanBackend* backend) { backend_ = backend; }
    /// Folder the save dialog starts in (asked each time it opens).
    void set_start_dir_fn(std::function<std::string()> fn) { start_dir_fn_ = std::move(fn); }
    /// File name (no extension) suggested in the save dialog, e.g. the figure
    /// tab title or the data file's stem.  Empty / unset: "spectra_export".
    void set_default_name_fn(std::function<std::string()> fn) { default_name_fn_ = std::move(fn); }
    /// That name (no extension) for the active figure; "" when unset.
    std::string default_stem() const
    {
        return default_name_fn_ ? default_name_fn_() : std::string();
    }
    /// The id on_exported gets for a figure.
    void set_figure_id_fn(std::function<uint64_t(const Figure&)> fn)
    {
        figure_id_fn_ = std::move(fn);
    }
    /// What the window draws over a figure: its notes, data tips and legends.
    void set_overlay_fn(std::function<OverlaySnapshot(const Figure&)> fn)
    {
        overlay_fn_ = std::move(fn);
    }
    /// Called after every successful export (dialog or start_export()) with
    /// the written path and the id of the figure in it.
    void set_on_exported(std::function<void(const std::string&, uint64_t)> fn)
    {
        on_exported_ = std::move(fn);
    }
    /// Called when a copied image is on the clipboard, with its size.
    void set_on_copied(std::function<void(uint32_t, uint32_t)> fn) { on_copied_ = std::move(fn); }
    /// Reports a failed export or copy (title, detail); the dialog also shows it.
    void set_on_error(std::function<void(const std::string&, const std::string&)> fn)
    {
        on_error_ = std::move(fn);
    }

    /// Upload / release an RGBA preview image as an ImGui texture (the window's
    /// ImGuiIntegration).  Without them the preview is not shown.
    using CreateTextureFn  = std::function<bool(const PreviewImage&, TextureHandle*, uint64_t*)>;
    using DestroyTextureFn = std::function<void(TextureHandle, uint64_t)>;
    void set_texture_functions(CreateTextureFn create, DestroyTextureFn destroy)
    {
        create_texture_  = std::move(create);
        destroy_texture_ = std::move(destroy);
    }

    /// Open for the active figure (loads the remembered choices).  @p format
    /// preselects a format (File > Export > PNG Image...).
    void open(std::optional<ui::settings::ExportFormat> format = std::nullopt);
    void close();
    bool is_open() const { return open_; }
    /// True while a preview is waiting to start, or a preview or an export is
    /// still rendering: the app must keep drawing frames so they are collected.
    bool wants_frames() const
    {
        return running_ > 0 || (open_ && (preview_dirty_ || preview_job_.valid()));
    }

    /// Exports, copies and the preview still being rendered.  A window that
    /// closes hands them over, so that nothing waits for them.
    struct Unfinished
    {
        std::unique_ptr<OffscreenPngQueue> exports;
        std::shared_ptr<const FigureCopy>  preview_figure;   // outlives the preview
        std::future<PreviewImage>          preview;

        /// False once everything is rendered.
        bool busy() const;
        /// Waits for the rest and puts copied images on the clipboard.  Call it,
        /// and destroy this, on the figures' thread: it holds copies of them.
        void finish();
    };
    Unfinished take_unfinished();

    /// Reports the exports and copies that are ready.  Once per frame, also
    /// when the window shows no figure.
    void poll_exports();

    /// Draw (once per ImGui frame) for `figure`, the window's active figure.
    void draw(Figure* figure);

    /// Current choices (tests / automation).
    const ui::settings::ExportDialogSettings& settings() const { return settings_; }
    void set_settings(const ui::settings::ExportDialogSettings& s);

    /// Build the job that exports `figure` with the current choices (the
    /// caller fills figure / out_path).
    OffscreenExportJob make_job(const Figure& figure) const;

    /// The choices remembered in settings.json (the last export's), whether or
    /// not the dialog is open.
    ui::settings::ExportDialogSettings stored_settings() const;
    /// Job for `figure` with explicit choices.
    OffscreenExportJob make_job(const Figure&                             figure,
                                const ui::settings::ExportDialogSettings& s) const;
    /// Export `figure`, as it is now, to `path` with `s`.  Returns at once: the
    /// file is rendered on another thread, then on_exported or on_error follows.
    void start_export(const Figure&                             figure,
                      const ui::settings::ExportDialogSettings& s,
                      const std::string&                        path);
    /// The same as a PNG for the clipboard (format ignored); on_copied follows.
    void start_copy(const Figure& figure, const ui::settings::ExportDialogSettings& s);
    /// Suggested file name (with extension) for `format`.
    std::string default_file_name(ui::settings::ExportFormat format) const;

   private:
    void draw_options(const Figure& figure);
    void draw_html_options(const Figure& figure);
    void draw_preview(Figure& figure);
    void request_preview(Figure& figure);
    void poll_preview();
    void release_preview_texture();
    void remember_settings();
    void do_export(Figure& figure);
    void start_job(const Figure& figure, OffscreenExportJob job, const std::string& path);
    void finish_job(OffscreenPngQueue::Image& image);
    std::shared_ptr<const FigureCopy> copy_of(const Figure& figure) const;

    ui::settings::SettingsStore*                                store_     = nullptr;
    ui::ThemeManager*                                           theme_mgr_ = nullptr;
    const VulkanBackend*                                        backend_   = nullptr;
    std::function<std::string()>                                start_dir_fn_;
    std::function<std::string()>                                default_name_fn_;
    std::function<uint64_t(const Figure&)>                      figure_id_fn_;
    std::function<OverlaySnapshot(const Figure&)>               overlay_fn_;
    std::function<void(const std::string&, uint64_t)>           on_exported_;
    std::function<void(uint32_t, uint32_t)>                     on_copied_;
    std::function<void(const std::string&, const std::string&)> on_error_;
    // Path chosen in the (non-blocking) save dialog, exported on the next draw.
    std::string      pending_export_path_;
    CreateTextureFn  create_texture_;
    DestroyTextureFn destroy_texture_;

    ui::settings::ExportDialogSettings settings_;
    bool                               open_        = false;
    bool                               first_frame_ = false;
    // Height of the options + preview body last frame, and whether it scrolls.
    float body_content_h_ = 320.0f;
    bool  body_scrolled_  = false;
    // Centred until its automatic size has settled.
    bool        centring_      = true;
    float       width_         = 0.0f;   // in the last frame
    float       height_        = 0.0f;
    bool        preview_dirty_ = true;
    double      dirty_since_   = 0.0;
    std::string status_;
    bool        status_error_ = false;
    // The file the dialog is waiting for; empty: none.
    std::string exporting_path_;

    // Exports and copies being rendered, and how many were not reported yet.
    std::unique_ptr<OffscreenPngQueue> exports_ = std::make_unique<OffscreenPngQueue>();
    size_t                             running_ = 0;

    // Preview: one background render at a time; its texture is shown until
    // the next one is ready.  Released textures wait a few frames (in-flight
    // command buffers may still sample them).
    std::shared_ptr<const FigureCopy> preview_figure_;   // what the job renders
    std::future<PreviewImage>         preview_job_;
    TextureHandle                     preview_texture_;
    uint64_t                          preview_texture_id_ = 0;
    uint32_t                          preview_w_          = 0;
    uint32_t                          preview_h_          = 0;
    struct RetiredTexture
    {
        TextureHandle texture;
        uint64_t      id    = 0;
        int           frame = 0;
    };
    std::vector<RetiredTexture> retired_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
