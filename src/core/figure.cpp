#include <algorithm>
#include <atomic>
#include <cassert>
#include <cctype>
#include <filesystem>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <stdexcept>
#include <system_error>

#include "axes3d.hpp"
#include "core/figure_layout.hpp"
#include "core/time_zone.hpp"
#include "layout.hpp"
#include "utf8_path.hpp"

#ifdef _WIN32
    #include <io.h>
#else
    #include <unistd.h>
#endif

namespace spectra
{

namespace
{

// Validate that `path` names a file we can plausibly create: non-empty, not an
// existing directory, and its parent directory exists and is writable.
bool export_path_is_writable(const std::string& path, const char* what)
{
    namespace fs = std::filesystem;
    if (path.empty())
    {
        SPECTRA_LOG_ERROR("export", "{} export: empty output path", what);
        return false;
    }

    std::error_code ec;
    const fs::path  p = path_from_utf8(path);
    if (fs::is_directory(p, ec))
    {
        SPECTRA_LOG_ERROR("export", "{} export: '{}' is a directory", what, path);
        return false;
    }

    ec.clear();
    fs::path dir = p.parent_path();
    if (dir.empty())
        dir = fs::current_path(ec);
    if (ec || !fs::is_directory(dir, ec))
    {
        SPECTRA_LOG_ERROR("export",
                          "{} export: directory '{}' does not exist",
                          what,
                          path_to_utf8(dir));
        return false;
    }

#ifdef _WIN32
    const bool writable = ::_waccess(dir.c_str(), 2) == 0;
#else
    const bool writable = ::access(dir.c_str(), W_OK) == 0;
#endif
    if (!writable)
    {
        SPECTRA_LOG_ERROR("export",
                          "{} export: directory '{}' is not writable",
                          what,
                          path_to_utf8(dir));
        return false;
    }
    return true;
}

}   // namespace

// --- AnimationBuilder ---

AnimationBuilder::AnimationBuilder(Figure& fig) : figure_(fig) {}

AnimationBuilder& AnimationBuilder::fps(float target_fps)
{
    target_fps_ = target_fps;
    return *this;
}

AnimationBuilder& AnimationBuilder::duration(float seconds)
{
    duration_ = seconds;
    return *this;
}

AnimationBuilder& AnimationBuilder::on_frame(std::function<void(Frame&)> callback)
{
    on_frame_ = std::move(callback);
    return *this;
}

AnimationBuilder& AnimationBuilder::loop(bool enabled)
{
    loop_ = enabled;
    return *this;
}

void AnimationBuilder::play()
{
    figure_.anim_.fps      = target_fps_;
    figure_.anim_.duration = duration_;
    figure_.anim_.loop     = loop_;
    figure_.anim_.on_frame = on_frame_;
    // Actual playback is driven by App.
}

void AnimationBuilder::record(const std::string& output_path)
{
    figure_.anim_.fps              = target_fps_;
    figure_.anim_.duration         = duration_;
    figure_.anim_.loop             = false;
    figure_.anim_.on_frame         = on_frame_;
    figure_.export_req_.video_path = output_path;
}

// --- Figure ---

std::uint64_t detail::FigureInstanceId::next()
{
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

Figure::Figure(const FigureConfig& config) : config_(config) {}

Axes& Figure::subplot(int rows, int cols, int index)
{
    if (rows <= 0 || cols <= 0 || index < 1 || index > rows * cols)
    {
        throw std::out_of_range("subplot(" + std::to_string(rows) + ", " + std::to_string(cols)
                                + ", " + std::to_string(index)
                                + "): the position is 1-based and must be in 1.."
                                + std::to_string(rows > 0 && cols > 0 ? rows * cols : 0));
    }

    // Update grid dimensions to the maximum seen
    if (rows > grid_rows_)
        grid_rows_ = rows;
    if (cols > grid_cols_)
        grid_cols_ = cols;

    // Ensure we have enough axes slots (1-based index)
    auto idx = static_cast<size_t>(index - 1);
    if (idx >= axes_.size())
    {
        axes_.resize(idx + 1);
    }

    if (!axes_[idx])
    {
        axes_[idx] = std::make_unique<Axes>();
        axes_[idx]->date_zone(TimeZone::of_figure(time_zone_));
        if (style_sheet_)
            axes_[idx]->apply_style(*style_sheet_);
        if (share_x_ != ShareAxes::None || share_y_ != ShareAxes::None)
            apply_share_modes(share_x_ != ShareAxes::None, share_y_ != ShareAxes::None);
    }

    return *axes_[idx];
}

void Figure::time_zone(std::string_view name)
{
    time_zone_           = std::string(name);
    const TimeZone* zone = TimeZone::of_figure(name);
    for (auto& ax : axes_)
        if (ax)
            ax->date_zone(zone);
}

void Figure::share_x(ShareAxes mode)
{
    share_x_ = mode;
    apply_share_modes(true, false);
}

void Figure::share_y(ShareAxes mode)
{
    share_y_ = mode;
    apply_share_modes(false, true);
}

void Figure::apply_share_modes(bool x, bool y)
{
    const auto cols = static_cast<size_t>(std::max(1, grid_cols_));
    // Group key of slot i for a mode: one group for All, the row or column otherwise.
    auto key = [cols](ShareAxes mode, size_t i) -> size_t
    {
        switch (mode)
        {
            case ShareAxes::Row:
                return i / cols;
            case ShareAxes::Col:
                return i % cols;
            default:
                return 0;
        }
    };
    auto regroup = [&](ShareAxes mode, bool x_axis)
    {
        std::vector<std::pair<size_t, Axes*>> leaders;
        for (size_t i = 0; i < axes_.size(); ++i)
        {
            Axes* a = axes_[i].get();
            if (!a)
                continue;
            if (x_axis)
                a->unshare_x();
            else
                a->unshare_y();
            if (mode == ShareAxes::None)
                continue;
            const size_t k  = key(mode, i);
            auto         it = std::find_if(leaders.begin(),
                                   leaders.end(),
                                   [k](const auto& l) { return l.first == k; });
            if (it == leaders.end())
                leaders.emplace_back(k, a);
            else if (x_axis)
                a->sharex(*it->second);
            else
                a->sharey(*it->second);
        }
    };
    if (x)
    {
        regroup(share_x_, true);
        // A twin always shares its host's x axis (and so the host's group).
        for (auto& a : axes_)
        {
            if (a && a->twin())
                a->twin()->sharex(*a);
        }
    }
    if (y)
        regroup(share_y_, false);
}

Axes3D& Figure::subplot3d(int rows, int cols, int index)
{
    if (rows <= 0 || cols <= 0 || index < 1 || index > rows * cols)
    {
        throw std::out_of_range("subplot3d(" + std::to_string(rows) + ", " + std::to_string(cols)
                                + ", " + std::to_string(index)
                                + "): the position is 1-based and must be in 1.."
                                + std::to_string(rows > 0 && cols > 0 ? rows * cols : 0));
    }

    if (rows > grid_rows_)
        grid_rows_ = rows;
    if (cols > grid_cols_)
        grid_cols_ = cols;

    auto idx = static_cast<size_t>(index - 1);
    if (idx >= all_axes_.size())
    {
        all_axes_.resize(idx + 1);
    }

    if (!all_axes_[idx])
    {
        all_axes_[idx] = std::make_unique<Axes3D>();
        if (style_sheet_)
            all_axes_[idx]->apply_style(*style_sheet_);
    }

    return *static_cast<Axes3D*>(all_axes_[idx].get());
}

void Figure::show()
{
    // Driven by App. This is a placeholder that computes layout.
    compute_layout();
}

namespace
{

// A file name that says it is another format than the one being written:
// "plot.jpg" given to save_png() would be a PNG with a .jpg name.  Names with
// no extension or an unknown one are left alone.
bool export_extension_matches(const std::string& path, const char* want, const char* func)
{
    std::string ext = path_to_utf8(path_from_utf8(path).extension());
    if (!ext.empty())
        ext.erase(0, 1);
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == want)
        return true;
    static const char* const other_formats[] = {"png",
                                                "svg",
                                                "pdf",
                                                "html",
                                                "jpg",
                                                "jpeg",
                                                "bmp",
                                                "gif",
                                                "tif",
                                                "tiff",
                                                "webp",
                                                "eps",
                                                "ps"};
    for (const char* other : other_formats)
    {
        if (ext == other)
        {
            SPECTRA_LOG_ERROR(
                "export",
                "cannot save '{}' files with {}(): '{}' needs a .{} name "
                "(Spectra writes .png, .svg, .pdf and .html; savefig() picks the format "
                "from the extension)",
                ext,
                func,
                path,
                want);
            return false;
        }
    }
    return true;
}

}   // namespace

bool Figure::save_png(const std::string& path)
{
    return save_png(path, 0, 0);
}

bool Figure::save_png(const std::string& path, uint32_t export_width, uint32_t export_height)
{
    return save_png(path, ExportOptions{export_width, export_height, {}, false, 0.0f});
}

bool Figure::save_png(const std::string& path, const ExportOptions& options)
{
    if (!export_path_is_writable(path, "PNG") || !export_extension_matches(path, "png", "save_png"))
        return false;
    // A second save_png() before the first was written must not replace it.
    FigureExportRequest* req = &export_req_;
    if (!export_req_.png_path.empty() && export_req_.png_path != path)
        req = &queued_exports_.emplace_back();
    req->png_path        = path;
    req->png_width       = options.width;
    req->png_height      = options.height;
    req->png_theme       = options.theme;
    req->png_transparent = options.transparent;
    req->png_dpi         = options.dpi;
    compute_layout();
    return true;
}

bool Figure::save_svg(const std::string& path)
{
    return save_svg(path, ExportOptions{});
}

bool Figure::save_svg(const std::string& path, const ExportOptions& options)
{
    if (!export_path_is_writable(path, "SVG") || !export_extension_matches(path, "svg", "save_svg"))
        return false;
    FigureExportRequest* req = &export_req_;
    if (!export_req_.svg_path.empty() && export_req_.svg_path != path)
        req = &queued_exports_.emplace_back();
    req->svg_path         = path;
    req->svg_theme        = options.theme;
    req->svg_transparent  = options.transparent;
    req->svg_vectors_only = options.vectors_only;
    req->svg_embed_font   = options.embed_font;
    compute_layout();
    return true;
}

bool Figure::save_pdf(const std::string& path)
{
    return save_pdf(path, ExportOptions{});
}

bool Figure::save_pdf(const std::string& path, const ExportOptions& options)
{
    if (!export_path_is_writable(path, "PDF") || !export_extension_matches(path, "pdf", "save_pdf"))
        return false;
    FigureExportRequest* req = &export_req_;
    if (!export_req_.pdf_path.empty() && export_req_.pdf_path != path)
        req = &queued_exports_.emplace_back();
    req->pdf_path         = path;
    req->pdf_theme        = options.theme;
    req->pdf_transparent  = options.transparent;
    req->pdf_vectors_only = options.vectors_only;
    compute_layout();
    return true;
}

bool Figure::save_html(const std::string& path)
{
    return save_html(path, ExportOptions{});
}

bool Figure::save_html(const std::string& path, const ExportOptions& options)
{
    if (!export_path_is_writable(path, "HTML")
        || !export_extension_matches(path, "html", "save_html"))
        return false;
    FigureExportRequest* req = &export_req_;
    if (!export_req_.html_path.empty() && export_req_.html_path != path)
        req = &queued_exports_.emplace_back();
    req->html_path  = path;
    req->html_theme = options.theme;
    req->html_extras.reset();
    compute_layout();
    return true;
}

bool Figure::promote_queued_export()
{
    if (queued_exports_.empty() || !export_req_.png_path.empty() || !export_req_.svg_path.empty()
        || !export_req_.pdf_path.empty() || !export_req_.html_path.empty())
        return false;
    FigureExportRequest next = std::move(queued_exports_.front());
    queued_exports_.erase(queued_exports_.begin());
    // The clipboard and video requests are not file requests: keep them.
    next.copy_to_clipboard = export_req_.copy_to_clipboard;
    next.video_path        = std::move(export_req_.video_path);
    export_req_            = std::move(next);
    return true;
}

bool Figure::advance_export_queue()
{
    export_req_.png_path.clear();
    export_req_.svg_path.clear();
    export_req_.pdf_path.clear();
    export_req_.html_path.clear();
    return promote_queued_export();
}

void Figure::copy_to_clipboard()
{
    export_req_.copy_to_clipboard = true;
}

AnimationBuilder Figure::animate()
{
    return AnimationBuilder(*this);
}

void Figure::compute_layout()
{
    // The figure's own style margins (matching what the Spectra app uses via
    // ImGui layout) around the whole grid.
    Margins fig_margins;
    fig_margins.left   = style_.margin_left;
    fig_margins.right  = style_.margin_right;
    fig_margins.top    = style_.margin_top;
    fig_margins.bottom = style_.margin_bottom;

    layout_figure(
        *this,
        Rect{0.0f, 0.0f, static_cast<float>(config_.width), static_cast<float>(config_.height)},
        fig_margins);
}

}   // namespace spectra
