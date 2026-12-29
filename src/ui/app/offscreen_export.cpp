#include "offscreen_export.hpp"

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "core/text_metrics.hpp"
#include "io/html_export.hpp"
#include "platform/clipboard_image.hpp"
#include "render/backend.hpp"
#include "stb_image.h"
#include "ui/app/window_png_export.hpp"
#include "ui/data/xy_plot.hpp"
#include "ui/overlay/axis_mapping.hpp"
#include "ui/workspace/figure_copy.hpp"
#include "ui/workspace/figure_serializer.hpp"

#ifdef _WIN32
    #include <process.h>
    #define SPECTRA_GETPID _getpid
#else
    #include <unistd.h>
    #define SPECTRA_GETPID getpid
#endif

namespace spectra
{

namespace fs = std::filesystem;

std::string offscreen_temp_path(const std::string& extension)
{
    static std::atomic<uint64_t> counter{0};
    std::error_code              ec;
    fs::path                     dir = fs::temp_directory_path(ec);
    if (ec)
        dir = ".";
    const auto stamp =
        static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string name = "spectra-export-" + std::to_string(SPECTRA_GETPID()) + "-"
                             + std::to_string(stamp) + "-" + std::to_string(counter.fetch_add(1))
                             + "." + extension;
    return (dir / name).string();
}

uint32_t full_export_height(const Figure& figure)
{
    return figure.needs_scroll(static_cast<float>(figure.height()))
               ? static_cast<uint32_t>(std::lround(figure.content_height()))
               : 0;
}

void render_offscreen_image(OffscreenExportJob job, OffscreenPngQueue::Image& image)
{
    job.figure           = image.figure.get();
    const bool temporary = image.request.png_path.empty();
    job.out_path         = temporary ? offscreen_temp_path("png") : image.request.png_path;
    image.ok             = run_offscreen_export(job, &image.error);
    if (image.ok && image.request.copy_to_clipboard)
    {
        std::ifstream in(job.out_path, std::ios::binary);
        image.clipboard_png.assign(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    if (temporary)
        fs::remove(job.out_path, ec);
}

bool deliver_offscreen_image(OffscreenPngQueue::Image& image)
{
    const FigureExportRequest& req = image.request;
    if (!image.ok)
        return false;
    if (!req.png_path.empty())
        SPECTRA_LOG_INFO("export", "Saved: " + req.png_path);
    if (!req.copy_to_clipboard)
        return true;
    std::string why;
    if (!image.clipboard_png.empty()
        && platform::copy_image_to_clipboard(image.clipboard_png.data(),
                                             image.clipboard_png.size(),
                                             &why))
    {
        SPECTRA_LOG_INFO("export", "Figure copied to clipboard");
        return true;
    }
    image.error = why.empty() ? "the clipboard did not accept the image" : why;
    if (req.png_path.empty())
        return false;
    SPECTRA_LOG_WARN("export", "Clipboard image copy failed: {}", image.error);
    return true;
}

namespace
{

constexpr float NOTE_FONT_PX = 14.0f;   // of a text annotation without a size
constexpr float NOTE_LINE_H  = 18.0f;
constexpr float NOTE_PAD_X   = 8.0f;
constexpr float NOTE_PAD_Y   = 5.0f;
constexpr float NOTE_WRAP_W  = 400.0f;   // as in the window
constexpr float TIP_DISTANCE = 20.0f;    // from the point to the box

float note_width(std::string_view text)
{
    return inter_mathtext_width(text, inter_em_px(NOTE_FONT_PX));
}

// Words of `text` in lines of at most max_w pixels, `$` as it is.
std::vector<std::string> note_lines(std::string_view text, float max_w)
{
    std::vector<std::string> lines(1);
    std::string              word;
    auto                     add_word = [&]
    {
        std::string& line   = lines.back();
        std::string  longer = line.empty() ? word : line + " " + word;
        if (line.empty() || note_width(longer) <= max_w)
            line = std::move(longer);
        else
            lines.push_back(word);
        word.clear();
    };
    for (const char c : text)
    {
        if (c == ' ' || c == '\n')
            add_word();
        else if (c == '$')
            word += "\\$";
        else if (c != '\r')
            word += c;
        if (c == '\n')
            lines.emplace_back();
    }
    add_word();
    std::erase_if(lines, [](const std::string& l) { return l.empty(); });
    return lines;
}

// Draws the window's notes and data tips as annotations of the figure, which
// has the size of the export.
class NoteDrawer
{
   public:
    explicit NoteDrawer(Axes& axes) : axes_(axes), map_(axes) {}

    void note(const OverlaySnapshot::AnnotationEntry& n)
    {
        const std::vector<std::string> lines = note_lines(n.text, wrap_width());
        const Anchor                   at    = anchor(map_, n.data_x, n.data_y);
        if (lines.empty() || !at.seen)
            return;
        const Rect           box = sized(lines);
        std::optional<Color> ink;
        if (n.text_color.a > 0.0f)
            ink = n.text_color;
        draw(lines,
             ink,
             n.color,
             at,
             at.x + n.offset_x - box.w * 0.5f,
             at.y + n.offset_y - box.h * 0.5f,
             box);
    }

    void tip(const OverlaySnapshot::MarkerEntry& m)
    {
        const size_t  hosted = axes_.series().size();
        const auto    index  = static_cast<size_t>(std::max(0, m.series_index));
        const Axes*   side   = &axes_;
        const Series* series = nullptr;
        if (m.series_index >= 0 && index < hosted)
            series = axes_.series()[index].get();
        else if (m.series_index >= 0 && axes_.twin()
                 && index - hosted < axes_.twin()->series().size())
        {
            side   = axes_.twin();
            series = side->series()[index - hosted].get();
        }
        const AxisMapping map(axes_.viewport(),
                              axes_.x_limits(),
                              side->y_limits(),
                              axes_.xscale(),
                              side->yscale());
        const Anchor      at = anchor(map, m.data_x, m.data_y);
        if (!at.seen)
            return;
        std::vector<std::string> lines = note_lines(m.series_label, wrap_width());
        if (lines.size() > 1)
            lines.resize(1);
        for (std::string& l : note_lines(m.readout, wrap_width()))
            lines.push_back(std::move(l));
        if (lines.empty())
            return;
        // Above the point, below it where there is no room or another tip.
        const Rect  box   = sized(lines);
        const float left  = at.x - box.w * 0.5f;
        const float above = at.y - TIP_DISTANCE - box.h;
        const float below = at.y + TIP_DISTANCE;
        const Rect& vp    = axes_.viewport();
        const bool  fits  = below + box.h <= vp.y + vp.h;
        const bool  flip  = above < vp.y || (fits && covers_tip(left, above, box));
        draw(lines,
             std::nullopt,
             series ? std::optional<Color>(series->color()) : std::nullopt,
             at,
             left,
             flip ? below : above,
             box);
    }

   private:
    struct Anchor
    {
        float x = 0.0f, y = 0.0f;
        bool  seen = false;   // in the plot
    };

    float wrap_width() const
    {
        return std::clamp(axes_.viewport().w - 2.0f * NOTE_PAD_X, 40.0f, NOTE_WRAP_W);
    }

    Anchor anchor(const AxisMapping& map, double x, double y) const
    {
        const Rect& vp = axes_.viewport();
        if (!map.x_drawable(x) || !map.y_drawable(y))
            return {};
        const auto px = static_cast<float>(map.to_screen_x(x));
        const auto py = static_cast<float>(map.to_screen_y(y));
        return {px, py, px >= vp.x && px <= vp.x + vp.w && py >= vp.y && py <= vp.y + vp.h};
    }

    static Rect sized(const std::vector<std::string>& lines)
    {
        float w = 0.0f;
        for (const std::string& l : lines)
            w = std::max(w, note_width(l));
        return {0.0f,
                0.0f,
                w + 2.0f * NOTE_PAD_X,
                static_cast<float>(lines.size()) * NOTE_LINE_H + 2.0f * NOTE_PAD_Y};
    }

    bool covers_tip(float left, float top, const Rect& box) const
    {
        return std::ranges::any_of(drawn_,
                                   [&](const Rect& d) {
                                       return left < d.x + d.w && left + box.w > d.x
                                              && top < d.y + d.h && top + box.h > d.y;
                                   });
    }

    TextAnnotation& text_at(float px, float py, std::string_view text)
    {
        using Coord = decltype(std::declval<const TextAnnotation&>().x());
        return axes_
            .text(static_cast<Coord>(map_.to_data_x(px)),
                  static_cast<Coord>(map_.to_data_y(py)),
                  text)
            .halign(TextAnnotation::HAlign::Center)
            .valign(TextAnnotation::VAlign::Middle);
    }

    void draw(const std::vector<std::string>& lines,
              const std::optional<Color>&     ink,
              const std::optional<Color>&     edge,
              const Anchor&                   at,
              float                           left,
              float                           top,
              Rect                            box)
    {
        using Coord    = decltype(std::declval<const TextAnnotation&>().x());
        const Rect& vp = axes_.viewport();
        box.x          = std::clamp(left, vp.x, std::max(vp.x, vp.x + vp.w - box.w));
        box.y          = std::clamp(top, vp.y, std::max(vp.y, vp.y + vp.h - box.h));
        const float cx = box.x + box.w * 0.5f;
        const float cy = box.y + box.h * 0.5f;

        // One box behind all lines: an annotation is one line, so its text is
        // spaces as wide as the box needs beside its padding.
        TextAnnotation::Box background;
        background.pad        = (box.h - NOTE_LINE_H) * 0.5f;
        background.edge       = edge;
        const float     gap   = std::max(0.1f, note_width(" "));
        const float     w     = std::max(gap, box.w - 2.0f * background.pad);
        const auto      n     = static_cast<size_t>(std::ceil(w / gap));
        TextAnnotation& frame = text_at(cx, cy, std::string(n, ' '));
        frame.bbox(background)
            .arrow_to(static_cast<Coord>(map_.to_data_x(at.x)),
                      static_cast<Coord>(map_.to_data_y(at.y)));
        if (edge)
            frame.color(*edge);
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const float     y = box.y + NOTE_PAD_Y + (static_cast<float>(i) + 0.5f) * NOTE_LINE_H;
            TextAnnotation& l = text_at(cx, y, lines[i]);
            if (ink)
                l.color(*ink);
        }
        drawn_.push_back(box);
    }

    Axes&             axes_;
    AxisMapping       map_;
    std::vector<Rect> drawn_;
};

// A track that the window shows all of has the scale of the window's shape.
void tracks_to_scale(Figure& fig)
{
    const auto is_track = [](const auto& ax) { return ax && shows_all_to_scale(*ax); };
    if (std::ranges::none_of(fig.axes(), is_track))
        return;
    // Other limits have other numbers beside the axis: the second time that is settled.
    for (int i = 0; i < 2; ++i)
    {
        fig.compute_layout();
        for (const auto& ax : fig.axes_mut())
            if (ax)
                keep_to_scale(*ax);
    }
}

// Legends where the window has them, and its notes and data tips.
void add_window_overlay(Figure& fig, const OverlaySnapshot& overlay, bool notes)
{
    std::vector<AxesBase*> all;
    for (const auto& ax : fig.axes_mut())
        all.push_back(ax.get());
    for (const auto& ax : fig.all_axes_mut())
        all.push_back(ax.get());
    for (size_t i = 0; i < all.size() && i < overlay.legend_corners.size(); ++i)
        if (all[i] && overlay.legend_corners[i] != LegendPosition::None)
            all[i]->set_shown_legend({.corner = overlay.legend_corners[i]});
    for (const auto& le : overlay.legends)
    {
        AxesBase* ax = le.axes_index < all.size() ? all[le.axes_index] : nullptr;
        if (!ax)
            continue;
        AxesBase::ShownLegend shown = ax->shown_legend();
        shown.dx                    = le.dx;
        shown.dy                    = le.dy;
        ax->set_shown_legend(shown);
        // As DataInteraction::append_overlay_snapshot().
        if (le.outside && fig.legend().position == LegendPosition::Best)
            ax->set_viewport(Rect{0.0f, 0.0f, 100.0f, 100.0f}, 1.0f);
    }
    tracks_to_scale(fig);
    if (!notes || (overlay.annotations.empty() && overlay.markers.empty()))
        return;

    fig.compute_layout();
    for (size_t i = 0; i < fig.axes_mut().size(); ++i)
    {
        Axes* ax = fig.axes_mut()[i].get();
        if (!ax || !(ax->viewport().w > 0.0f) || !(ax->viewport().h > 0.0f))
            continue;
        NoteDrawer drawer(*ax);
        for (const auto& m : overlay.markers)
            if (!m.is_3d && m.axes_index == i)
                drawer.tip(m);
        for (const auto& n : overlay.annotations)
            if (n.axes_index == i)
                drawer.note(n);
    }
}

// Notes and data tips of 2D plots, and linked axes, for an HTML page.
std::shared_ptr<const HtmlExtras> html_extras(const OverlaySnapshot& overlay,
                                              bool                   notes,
                                              const Figure&          fig)
{
    auto       out      = std::make_shared<HtmlExtras>();
    const auto lines_of = [](const std::string& text)
    {
        std::vector<std::string> lines;
        std::istringstream       in(text);
        for (std::string line; std::getline(in, line);)
            if (std::erase(line, '\r'); !line.empty())
                lines.push_back(line);
        return lines;
    };
    out->linked_x = overlay.linked_x;
    if (!notes)
        return out;
    for (const auto& n : overlay.annotations)
    {
        HtmlExtras::Note note;
        note.axes  = n.axes_index;
        note.x     = n.data_x;
        note.y     = n.data_y;
        note.dx    = n.offset_x;
        note.dy    = n.offset_y;
        note.edge  = n.color;
        note.lines = lines_of(n.text);
        if (n.text_color.a > 0.0f)
            note.ink = n.text_color;
        out->notes.push_back(std::move(note));
    }
    for (const auto& m : overlay.markers)
    {
        if (m.is_3d || m.axes_index >= fig.axes().size() || !fig.axes()[m.axes_index])
            continue;
        HtmlExtras::Note tip;
        tip.axes = m.axes_index;
        tip.x    = m.data_x;
        tip.y    = m.data_y;
        // Series of the right axis are counted after those of the left one.
        const auto hosted = static_cast<int>(fig.axes()[m.axes_index]->series().size());
        tip.right         = m.series_index >= hosted && fig.axes()[m.axes_index]->twin();
        tip.series        = tip.right ? m.series_index - hosted : m.series_index;
        tip.lines         = lines_of(m.series_label);
        if (tip.lines.size() > 1)
            tip.lines.resize(1);
        for (std::string& l : lines_of(m.readout))
            tip.lines.push_back(std::move(l));
        out->notes.push_back(std::move(tip));
    }
    return out;
}

}   // namespace

bool run_offscreen_export(const OffscreenExportJob& job, std::string* error)
{
    // The Export dialogs, their previews and the window exports each have a
    // thread: one App at a time, from its first Vulkan call to its last.
    static std::mutex one_at_a_time;
    std::lock_guard   lock(one_at_a_time);

    auto fail = [&](const std::string& msg)
    {
        if (error)
            *error = msg;
        SPECTRA_LOG_ERROR("export", "{}", msg);
        return false;
    };

    // Headless: renders offscreen even when SPECTRA_SOCKET is set.  The user's
    // settings are not read, unless the job says so: it carries the theme and palette.
    AppConfig cfg;
    cfg.headless          = true;
    cfg.theme             = job.app_theme;
    cfg.data_palette      = job.app_palette;
    cfg.use_user_settings = job.user_settings;
    App app(cfg, job.device_of);
    if (!app.ok())
        return fail("Export: no render backend available (Vulkan failed to initialize)");

    const uint32_t edge     = std::max(job.size.pixel_width, job.size.pixel_height);
    const uint32_t max_edge = app.backend()->max_offscreen_edge();
    if (job.format == ui::settings::ExportFormat::Png && edge > max_edge)
        return fail("Export: the picture would be " + std::to_string(job.size.pixel_width) + " x "
                    + std::to_string(job.size.pixel_height) + " px, and this GPU draws at most "
                    + std::to_string(max_edge) + " px per edge");

    auto fig = std::make_unique<Figure>();
    if (!job.figure || !FigureSerializer::load(*job.figure, *fig))
        return fail("Export: could not copy the figure");
    if (!job.style.empty() && !fig->apply_style(job.style))
        return fail("Export: unknown plot style '" + job.style + "'");
    fig->set_size(job.size.layout_width, job.size.layout_height);
    // A file is one frame: never let a live figure keep the runtime spinning.
    fig->anim_ = FigureAnimState{};
    // The page draws the notes itself: they stay at their points while it zooms.
    if (job.figure->overlay)
        add_window_overlay(*fig,
                           *job.figure->overlay,
                           job.notes && job.format != ui::settings::ExportFormat::Html);
    else
        tracks_to_scale(*fig);

    ExportOptions opts;
    opts.theme        = job.export_theme;
    opts.transparent  = job.transparent;
    opts.vectors_only = job.vectors_only;
    bool queued       = false;
    switch (job.format)
    {
        case ui::settings::ExportFormat::Svg:
            queued = fig->save_svg(job.out_path, opts);
            break;
        case ui::settings::ExportFormat::Pdf:
            queued = fig->save_pdf(job.out_path, opts);
            break;
        case ui::settings::ExportFormat::Html:
            queued = fig->save_html(job.out_path, opts);
            if (queued && job.figure->overlay)
                fig->export_req_.html_extras = html_extras(*job.figure->overlay, job.notes, *fig);
            break;
        case ui::settings::ExportFormat::Png:
        default:
            opts.width  = job.size.pixel_width;
            opts.height = job.size.pixel_height;
            opts.dpi    = job.size.dpi;
            queued      = fig->save_png(job.out_path, opts);
            break;
    }
    if (!queued)
        return fail("Export: cannot write to '" + job.out_path + "'");
    app.figure_registry().register_figure(std::move(fig));
    // Not run(): that handles Ctrl+C for the whole process, and stops before the
    // first frame when the program that waits for this image is told to exit.
    app.init_runtime();
    while (!app.step().should_exit)
    {
    }
    app.shutdown_runtime();

    std::error_code ec;
    if (!fs::exists(job.out_path, ec) || fs::file_size(job.out_path, ec) == 0 || ec)
        return fail("Export: rendering or writing '" + job.out_path + "' failed");
    return true;
}

PreviewImage render_offscreen_preview(OffscreenExportJob job, uint32_t max_w, uint32_t max_h)
{
    PreviewImage out;
    if (max_w == 0 || max_h == 0)
        return out;
    // The preview is the PNG at its layout size (pixel scale 1): the same
    // layout, text and line proportions as the file, at a fraction of the cost.
    job.format            = ui::settings::ExportFormat::Png;
    job.out_path          = offscreen_temp_path("png");
    job.size.pixel_width  = job.size.layout_width;
    job.size.pixel_height = job.size.layout_height;
    job.size.pixel_scale  = 1.0f;
    if (run_offscreen_export(job))
    {
        int      w = 0, h = 0, n = 0;
        uint8_t* px = stbi_load(job.out_path.c_str(), &w, &h, &n, 4);
        if (px && w > 0 && h > 0)
        {
            const double s =
                std::min(1.0,
                         std::min(static_cast<double>(max_w) / w, static_cast<double>(max_h) / h));
            out.width  = std::max(1u, static_cast<uint32_t>(w * s));
            out.height = std::max(1u, static_cast<uint32_t>(h * s));
            out.rgba.resize(static_cast<size_t>(out.width) * out.height * 4);
            fit_rgba_image(px,
                           static_cast<uint32_t>(w),
                           static_cast<uint32_t>(h),
                           out.rgba.data(),
                           out.width,
                           out.height);
        }
        if (px)
            stbi_image_free(px);
    }
    std::error_code ec;
    fs::remove(job.out_path, ec);
    return out;
}

}   // namespace spectra
