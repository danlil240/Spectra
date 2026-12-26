#ifdef SPECTRA_USE_IMGUI

    #include "export_options_dialog.hpp"

    #include <imgui.h>
    #include <spectra/figure.hpp>
    #include <spectra/logger.hpp>
    #include <spectra/style.hpp>

    #include <algorithm>
    #include <chrono>
    #include <cmath>
    #include <filesystem>
    #include <format>
    #include <utility>

    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/workspace/figure_copy.hpp"

namespace spectra
{

namespace
{

using ui::settings::ExportDialogSettings;
using ui::settings::ExportFormat;
using ui::settings::ExportSizeUnit;

constexpr float OPTIONS_WIDTH  = 300.0f;
constexpr float PREVIEW_WIDTH  = 360.0f;
constexpr float PREVIEW_HEIGHT = 260.0f;
// Preview render bounds: twice the shown size so it stays crisp on HiDPI.
constexpr auto   PREVIEW_RENDER_W  = static_cast<uint32_t>(PREVIEW_WIDTH * 2.0f);
constexpr auto   PREVIEW_RENDER_H  = static_cast<uint32_t>(PREVIEW_HEIGHT * 2.0f);
constexpr double PREVIEW_DEBOUNCE  = 0.3;   // seconds after the last change
constexpr int    TEXTURE_KEEPALIVE = 4;     // frames a released preview stays alive

const char* const FORMAT_LABELS[] = {"PNG", "SVG", "PDF", "Interactive HTML"};
const char* const THEME_LABELS[]  = {"Current", "Light", "Dark"};
const char* const THEME_IDS[]     = {"current", "light", "dark"};
const char* const UNIT_LABELS[]   = {"Pixels", "Inches"};
const float       SCALES[]        = {1.0f, 2.0f, 3.0f, 4.0f};
const char* const SCALE_LABELS[]  = {"1x", "2x", "3x", "4x"};

int index_of_theme(const std::string& theme)
{
    for (int i = 0; i < 3; ++i)
        if (theme == THEME_IDS[i])
            return i;
    return 0;
}

}   // namespace

ExportOptionsDialog::~ExportOptionsDialog()
{
    take_unfinished().finish();
}

ExportOptionsDialog::Unfinished ExportOptionsDialog::take_unfinished()
{
    Unfinished rest{std::move(exports_), std::move(preview_figure_), std::move(preview_job_)};
    exports_ = std::make_unique<OffscreenPngQueue>();
    running_ = 0;
    return rest;
}

bool ExportOptionsDialog::Unfinished::busy() const
{
    return (exports && exports->busy())
           || (preview.valid()
               && preview.wait_for(std::chrono::seconds(0)) != std::future_status::ready);
}

void ExportOptionsDialog::Unfinished::finish()
{
    if (preview.valid())
        preview.wait();
    if (!exports)
        return;
    exports->finish();
    // An image copied just before the window closed still reaches the
    // clipboard; there is nobody left to tell.
    for (OffscreenPngQueue::Image& image : exports->take_finished())
        deliver_offscreen_image(image);
}

ExportDialogSettings ExportOptionsDialog::stored_settings() const
{
    return store_ ? ui::settings::sanitized(store_->data().export_dialog) : ExportDialogSettings{};
}

void ExportOptionsDialog::open(std::optional<ExportFormat> format)
{
    settings_ = stored_settings();
    if (format)
        settings_.format = *format;
    pending_export_path_.clear();
    open_          = true;
    first_frame_   = true;
    preview_dirty_ = true;
    dirty_since_   = -1.0;   // render the first preview right away
    status_.clear();
    status_error_ = false;
}

void ExportOptionsDialog::close()
{
    if (open_)
        remember_settings();
    open_ = false;
    exporting_path_.clear();   // still written, and reported by on_exported
    release_preview_texture();
}

void ExportOptionsDialog::set_settings(const ExportDialogSettings& s)
{
    settings_      = ui::settings::sanitized(s);
    preview_dirty_ = true;
}

void ExportOptionsDialog::remember_settings()
{
    if (!store_)
        return;
    if (store_->data().export_dialog == settings_)
        return;
    store_->data_mut().export_dialog = settings_;
    store_->notify_change();
}

OffscreenExportJob ExportOptionsDialog::make_job(const Figure& figure) const
{
    return make_job(figure, settings_);
}

OffscreenExportJob ExportOptionsDialog::make_job(const Figure&               figure,
                                                 const ExportDialogSettings& s) const
{
    OffscreenExportJob job;
    job.device_of = backend_;
    job.format    = s.format;
    job.size      = ui::settings::resolve_export_size(s,
                                                 figure.width(),
                                                 figure.height(),
                                                 full_export_height(figure));
    if (theme_mgr_)
    {
        job.app_theme   = theme_mgr_->current_theme_name();
        job.app_palette = theme_mgr_->current_data_palette_name();
    }
    job.export_theme = ui::settings::export_theme_name(s);
    job.style        = s.style;
    job.transparent  = s.transparent && s.format != ExportFormat::Html;
    job.vectors_only = s.vectors_only;
    job.notes        = s.notes;
    return job;
}

std::shared_ptr<const FigureCopy> ExportOptionsDialog::copy_of(const Figure& figure) const
{
    if (!overlay_fn_)
        return std::make_shared<const FigureCopy>(figure);
    const OverlaySnapshot overlay = overlay_fn_(figure);
    return std::make_shared<const FigureCopy>(figure, &overlay);
}

void ExportOptionsDialog::start_export(const Figure&               figure,
                                       const ExportDialogSettings& s,
                                       const std::string&          path)
{
    start_job(figure, make_job(figure, s), path);
}

void ExportOptionsDialog::start_copy(const Figure& figure, const ExportDialogSettings& s)
{
    ExportDialogSettings png = s;
    png.format               = ExportFormat::Png;
    start_job(figure, make_job(figure, png), {});
}

void ExportOptionsDialog::start_job(const Figure&      figure,
                                    OffscreenExportJob job,
                                    const std::string& path)
{
    OffscreenPngQueue::Image image;
    image.figure_id                 = figure_id_fn_ ? figure_id_fn_(figure) : 0;
    image.request.png_path          = path;
    image.request.copy_to_clipboard = path.empty();
    image.request.png_width         = job.size.pixel_width;
    image.request.png_height        = job.size.pixel_height;
    ++running_;
    image.figure = copy_of(figure);
    // No wake function: wants_frames() keeps frames coming until it is ready.
    exports_->push(std::move(image),
                   [job](OffscreenPngQueue::Image& img) { render_offscreen_image(job, img); },
                   {});
}

void ExportOptionsDialog::poll_exports()
{
    for (OffscreenPngQueue::Image& image : exports_->take_finished())
        finish_job(image);
}

void ExportOptionsDialog::finish_job(OffscreenPngQueue::Image& image)
{
    --running_;
    const std::string& path = image.request.png_path;
    const bool         ok   = deliver_offscreen_image(image);
    if (ok && path.empty())
    {
        if (on_copied_)
            on_copied_(image.request.png_width, image.request.png_height);
    }
    else if (ok)
    {
        if (on_exported_)
            on_exported_(path, image.figure_id);
    }
    else if (on_error_)
    {
        on_error_(path.empty()
                      ? std::string("Could not copy the figure")
                      : "Could not export " + std::filesystem::path(path).filename().string(),
                  image.error.empty() ? std::string("Export failed") : image.error);
    }

    if (path.empty() || path != exporting_path_)
        return;
    exporting_path_.clear();
    status_error_ = !ok;
    if (ok)
    {
        status_ = "Saved " + path;
        close();
    }
    else
    {
        status_ = image.error.empty() ? "Export failed" : image.error;
    }
}

std::string ExportOptionsDialog::default_file_name(ExportFormat format) const
{
    std::string stem = default_name_fn_ ? default_name_fn_() : std::string();
    if (stem.empty())
        stem = "spectra_export";
    return stem + "." + ui::settings::export_format_extension(format);
}

void ExportOptionsDialog::release_preview_texture()
{
    if (preview_texture_id_ != 0 || preview_texture_)
        retired_.push_back({preview_texture_, preview_texture_id_, ImGui::GetFrameCount()});
    preview_texture_    = {};
    preview_texture_id_ = 0;
    preview_w_          = 0;
    preview_h_          = 0;
}

void ExportOptionsDialog::request_preview(Figure& figure)
{
    if (preview_job_.valid())
        return;   // one at a time; the dirty flag stays set until it can start
    if (!create_texture_)
    {
        preview_dirty_ = false;
        return;
    }
    preview_figure_        = copy_of(figure);
    OffscreenExportJob job = make_job(figure);
    job.figure             = preview_figure_.get();
    preview_dirty_         = false;
    preview_job_           = std::async(
        std::launch::async,
        [job]() { return render_offscreen_preview(job, PREVIEW_RENDER_W, PREVIEW_RENDER_H); });
}

void ExportOptionsDialog::poll_preview()
{
    if (!preview_job_.valid()
        || preview_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    PreviewImage img = preview_job_.get();
    preview_figure_.reset();
    if (!open_ || img.rgba.empty() || !create_texture_)
        return;
    TextureHandle tex;
    uint64_t      id = 0;
    if (!create_texture_(img, &tex, &id))
        return;
    release_preview_texture();
    preview_texture_    = tex;
    preview_texture_id_ = id;
    preview_w_          = img.width;
    preview_h_          = img.height;
}

void ExportOptionsDialog::do_export(Figure& figure)
{
    (void)figure;
    const ExportFormat fmt            = settings_.format;
    const char*        ext            = ui::settings::export_format_extension(fmt);
    const char* const  descriptions[] = {"PNG Image", "SVG Image", "PDF Document", "HTML Page"};
    remember_settings();
    // Non-blocking: the chosen path arrives on a later frame (draw() then
    // exports the figure that is active at that point).
    ask_save_path_async("Export Figure",
                        default_file_name(fmt),
                        {std::string("*.") + ext},
                        descriptions[static_cast<int>(fmt)],
                        start_dir_fn_ ? start_dir_fn_() : std::string(),
                        [this, fmt](const std::string& path)
                        {
                            std::string target = path;
                            if (std::filesystem::path(target).extension().empty())
                                target = ui::settings::with_export_extension(target, fmt);
                            pending_export_path_ = target;
                        });
}

void ExportOptionsDialog::draw(Figure* figure)
{
    // Free released preview textures once no frame in flight can use them.
    if (!retired_.empty())
    {
        const int now = ImGui::GetFrameCount();
        auto      it  = retired_.begin();
        while (it != retired_.end())
        {
            if (now - it->frame >= TEXTURE_KEEPALIVE)
            {
                if (destroy_texture_)
                    destroy_texture_(it->texture, it->id);
                it = retired_.erase(it);
            }
            else
                ++it;
        }
    }
    poll_preview();
    if (!open_)
    {
        pending_export_path_.clear();
        return;
    }
    if (!figure)
    {
        close();
        return;
    }
    if (!pending_export_path_.empty())
    {
        remember_settings();
        exporting_path_ = std::exchange(pending_export_path_, {});
        status_         = "Exporting...";
        status_error_   = false;
        start_export(*figure, settings_, exporting_path_);
    }

    const auto&  c       = ui::theme();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    // Small windows (1280x720 and below): the options and preview scroll
    // inside the dialog so the buttons never end up off-screen.
    const float ui_s       = ui::overlay_scale();
    const float options_w  = OPTIONS_WIDTH * ui_s;
    const float preview_w  = PREVIEW_WIDTH * ui_s;
    const float gap        = 16.0f * ui_s;
    const float chrome_h   = 150.0f * ui_s;   // title bar, padding, status line, buttons
    const float max_body_h = std::max(160.0f, display.y - 2.0f * 16.0f - chrome_h);
    const float body_h     = std::min(body_content_h_, max_body_h);
    const bool  scrolls    = body_content_h_ > max_body_h + 0.5f;
    if (first_frame_)
        ImGui::SetNextWindowFocus();
    // Centred when it opens and again when its height class changes.  The
    // automatic size is known only some frames later.
    if (first_frame_ || scrolls != body_scrolled_)
    {
        centring_ = true;
        width_ = height_ = 0.0f;
    }
    first_frame_   = false;
    body_scrolled_ = scrolls;
    if (centring_)
        ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f),
                                ImGuiCond_Always,
                                ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::to_imvec4(c.bg_elevated));
    ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(c.border_default));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * ui_s, 14.0f * ui_s));
    bool keep_open = true;
    if (ImGui::Begin("Export Figure###spectra_export_options",
                     &keep_open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize
                         | ImGuiWindowFlags_NoSavedSettings))
    {
        ui::use_keyboard_in_dialog();
        const ExportDialogSettings before = settings_;

        const ImVec2 size = ImGui::GetWindowSize();
        centring_         = centring_ && (size.x != width_ || size.y != height_);
        width_            = size.x;
        height_           = size.y;
        if (!centring_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            const ImVec2 at  = ImGui::GetWindowPos();
            const ImVec2 fit = ui::shell::keep_on_screen(at, size, display);
            if (fit.x != at.x || fit.y != at.y)
                ImGui::SetWindowPos(fit);
        }

        const float scrollbar_w = scrolls ? ImGui::GetStyle().ScrollbarSize : 0.0f;
        ImGui::BeginChild("##export_body",
                          ImVec2(options_w + gap + preview_w + scrollbar_w, body_h),
                          ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground
                              | (scrolls ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoScrollbar));
        ImGui::BeginGroup();
        // Fixed width, height follows the rows (pixel and inch modes differ).
        ImGui::BeginChild("##export_opts",
                          ImVec2(options_w, 0.0f),
                          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        draw_options(*figure);
        ImGui::EndChild();
        ImGui::EndGroup();

        ImGui::SameLine(0.0f, gap);
        draw_preview(*figure);
        body_content_h_ = ImGui::GetCursorPosY();
        ImGui::EndChild();

        if (!(settings_ == before))
        {
            preview_dirty_ = true;
            dirty_since_   = ImGui::GetTime();
        }

        ImGui::Spacing();
        if (!status_.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ui::to_imvec4(status_error_ ? c.error : c.text_secondary));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + options_w + preview_w);
            ImGui::TextUnformatted(status_.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }

        // Buttons, right-aligned.
        const float button_w = 96.0f * ui_s;
        const float avail    = options_w + gap + preview_w;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - 2.0f * button_w - 8.0f * ui_s);
        if (ImGui::Button("Cancel", ImVec2(button_w, 0.0f)))
            keep_open = false;
        ImGui::SameLine(0.0f, 8.0f * ui_s);
        ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(c.accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::to_imvec4(c.accent_hover));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_inverse));
        ImGui::BeginDisabled(!exporting_path_.empty());
        const bool do_it =
            ImGui::Button("Export...", ImVec2(button_w, 0.0f))
            || (exporting_path_.empty() && !ui::list_had_keys() && !ImGui::GetIO().WantTextInput
                && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)
                && ui::default_button_key_pressed());
        ImGui::EndDisabled();
        ImGui::PopStyleColor(3);
        if (ui::dialog_escape_pressed())
            keep_open = false;
        if (do_it)
            do_export(*figure);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);

    if (!keep_open)
    {
        close();
        return;
    }
    if (open_ && preview_dirty_ && ImGui::GetTime() - dirty_since_ >= PREVIEW_DEBOUNCE)
        request_preview(*figure);
}

void ExportOptionsDialog::draw_options(const Figure& figure)
{
    ExportDialogSettings& s = settings_;

    int fmt = static_cast<int>(s.format);
    if (ui::widgets::combo_field("Format", fmt, FORMAT_LABELS, 4))
        s.format = static_cast<ExportFormat>(std::clamp(fmt, 0, 3));

    int theme_idx = index_of_theme(s.theme);
    if (ui::widgets::combo_field("Theme", theme_idx, THEME_LABELS, 3))
        s.theme = THEME_IDS[std::clamp(theme_idx, 0, 2)];

    // Plot style: the figure's own, or a built-in preset for this file only.
    {
        std::vector<std::string> names = style::available();
        std::vector<std::string> labels;
        labels.push_back("Figure's own");
        for (const auto& n : names)
            labels.push_back(style::display_name(n));
        std::vector<const char*> items;
        for (const auto& l : labels)
            items.push_back(l.c_str());
        int cur = 0;
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == s.style)
                cur = static_cast<int>(i) + 1;
        if (ui::widgets::combo_field("Style", cur, items.data(), static_cast<int>(items.size())))
            s.style = cur <= 0 ? std::string() : names[static_cast<size_t>(cur - 1)];
    }

    if (s.format == ExportFormat::Html)
    {
        draw_html_options(figure);
        return;
    }

    const bool raster = s.format == ExportFormat::Png;
    ui::widgets::small_spacing();
    int unit = static_cast<int>(s.unit);
    if (ui::widgets::combo_field("Size in", unit, UNIT_LABELS, 2))
        s.unit = unit == 1 ? ExportSizeUnit::Inches : ExportSizeUnit::Pixels;

    const uint32_t full = full_export_height(figure);
    if (s.unit == ExportSizeUnit::Pixels)
    {
        int w = s.width_px > 0 ? static_cast<int>(s.width_px) : static_cast<int>(figure.width());
        int h = static_cast<int>(s.height_px > 0 ? s.height_px : std::max(figure.height(), full));
        if (ui::widgets::int_drag_field("Width", w, 4, 16, 16384, "%d px"))
            s.width_px = static_cast<uint32_t>(std::max(16, w));
        if (ui::widgets::int_drag_field("Height", h, 4, 16, 16384, "%d px"))
            s.height_px = static_cast<uint32_t>(std::max(16, h));
        if (s.width_px > 0 || s.height_px > 0)
        {
            if (ImGui::SmallButton(full > 0 ? "Fit all plots" : "Use window size"))
            {
                s.width_px  = 0;
                s.height_px = 0;
            }
        }
    }
    else
    {
        ui::widgets::drag_field("Width", s.width_in, 0.05f, 0.5f, 100.0f, "%.2f in");
        ui::widgets::drag_field("Height", s.height_in, 0.05f, 0.5f, 100.0f, "%.2f in");
        // DPI only sets the pixel count of a PNG; a vector page has none.
        ImGui::BeginDisabled(!raster);
        ui::widgets::drag_field("DPI", s.dpi, 1.0f, 36.0f, 1200.0f, "%.0f");
        ImGui::EndDisabled();
    }

    // Scale multiplies a pixel size (HiDPI).  In inches the DPI is the one
    // resolution control, so Scale is not shown (and not applied).
    if (s.unit == ExportSizeUnit::Pixels)
    {
        ImGui::BeginDisabled(!raster);
        int scale_idx = 0;
        for (int i = 0; i < 4; ++i)
            if (std::abs(s.scale - SCALES[i]) < 1e-3f)
                scale_idx = i;
        if (ui::widgets::combo_field("Scale", scale_idx, SCALE_LABELS, 4))
            s.scale = SCALES[std::clamp(scale_idx, 0, 3)];
        ImGui::EndDisabled();
    }

    ui::widgets::checkbox_field("Transparent background", s.transparent);
    ui::widgets::checkbox_field("Notes and data tips", s.notes);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draw the notes and the data tips of 2D plots.\n"
                          "Data tips of 3D plots are only drawn in the window.");
    ImGui::BeginDisabled(raster);
    ui::widgets::checkbox_field("Large series as shapes", s.vectors_only);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Off: a series with more than 100,000 shapes is embedded as a picture");
    ImGui::EndDisabled();

    s = ui::settings::sanitized(s);

    // What the file will be.
    ui::widgets::small_spacing();
    const auto  r = ui::settings::resolve_export_size(s,
                                                     figure.width(),
                                                     figure.height(),
                                                     full_export_height(figure));
    std::string summary;
    if (raster && s.unit == ExportSizeUnit::Inches)
        summary = std::format("{} x {} px at {:.0f} dpi", r.pixel_width, r.pixel_height, r.dpi);
    else if (raster)
        summary = std::format("{} x {} px", r.pixel_width, r.pixel_height);
    else
        summary = std::format("{:.2f} x {:.2f} in page ({} x {} px)",
                              r.layout_width / ui::settings::LAYOUT_PX_PER_INCH,
                              r.layout_height / ui::settings::LAYOUT_PX_PER_INCH,
                              r.layout_width,
                              r.layout_height);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
    ImGui::TextUnformatted(summary.c_str());
    ImGui::PopStyleColor();
    if (r.layout_height < std::min(full, ui::settings::MAX_EXPORT_PIXELS))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().warning));
        ImGui::TextWrapped("The plots are squeezed: on screen they are %u px high in all.", full);
        ImGui::PopStyleColor();
        if (s.unit == ExportSizeUnit::Inches && ImGui::SmallButton("Fit all plots"))
            s.height_in = static_cast<float>(full) / ui::settings::LAYOUT_PX_PER_INCH;
    }
}

// A page has no size: it fills the window of the browser.
void ExportOptionsDialog::draw_html_options(const Figure& figure)
{
    ui::widgets::small_spacing();
    ui::widgets::checkbox_field("Notes and data tips", settings_.notes);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show the notes and the data tips of 2D plots in the page");
    ui::widgets::small_spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
    ImGui::TextWrapped("One file for any browser: zoom, pan and read values, also offline.");
    ImGui::Spacing();
    ImGui::TextWrapped("It holds the data of all curves, also of hidden ones.");
    const bool plots_3d = std::ranges::any_of(figure.all_axes(), [](const auto& a) { return !!a; });
    if (plots_3d)
    {
        ImGui::Spacing();
        ImGui::TextWrapped("3D plots are pictures in it: they do not turn or zoom.");
    }
    ImGui::PopStyleColor();
}

void ExportOptionsDialog::draw_preview(Figure& figure)
{
    const auto& c = ui::theme();
    ImGui::BeginGroup();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary));
    ImGui::TextUnformatted("Preview");
    ImGui::PopStyleColor();

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 size(PREVIEW_WIDTH * ui::overlay_scale(), PREVIEW_HEIGHT * ui::overlay_scale());
    ImGui::InvisibleButton("##export_preview", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui::to_imu32(c.bg_secondary), 4.0f);

    if (preview_texture_id_ != 0 && preview_w_ > 0 && preview_h_ > 0)
    {
        const float  s = std::min(size.x / preview_w_, size.y / preview_h_);
        const ImVec2 img(preview_w_ * s, preview_h_ * s);
        const ImVec2 a(p0.x + (size.x - img.x) * 0.5f, p0.y + (size.y - img.y) * 0.5f);
        const ImVec2 b(a.x + img.x, a.y + img.y);
        if (settings_.transparent && settings_.format != ExportFormat::Html)
        {
            // Checkerboard behind a transparent export.
            constexpr float cell = 8.0f;
            dl->PushClipRect(a, b, true);
            for (float y = a.y; y < b.y; y += cell)
                for (float x = a.x; x < b.x; x += cell)
                {
                    const bool odd =
                        (static_cast<int>((x - a.x) / cell) + static_cast<int>((y - a.y) / cell))
                        % 2;
                    dl->AddRectFilled(ImVec2(x, y),
                                      ImVec2(x + cell, y + cell),
                                      ui::to_imu32(odd ? c.bg_tertiary : c.bg_primary));
                }
            dl->PopClipRect();
        }
        dl->AddImage(static_cast<ImTextureID>(preview_texture_id_), a, b);
        dl->AddRect(a, b, ui::to_imu32(c.border_subtle));
    }
    if (preview_job_.valid() || (preview_dirty_ && preview_texture_id_ == 0))
    {
        const char*  msg = "Rendering preview...";
        const ImVec2 ts  = ImGui::CalcTextSize(msg);
        const ImVec2 at(p0.x + (size.x - ts.x) * 0.5f, p0.y + size.y - ts.y - 8.0f);
        dl->AddRectFilled(ImVec2(at.x - 6.0f, at.y - 3.0f),
                          ImVec2(at.x + ts.x + 6.0f, at.y + ts.y + 3.0f),
                          ui::to_imu32(c.bg_elevated, 0.9f),
                          4.0f);
        dl->AddText(at, ui::to_imu32(c.text_secondary), msg);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click to refresh the preview");
    if (ImGui::IsItemClicked())
    {
        preview_dirty_ = true;
        dirty_since_   = -1.0;
    }
    (void)figure;
    ImGui::EndGroup();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
