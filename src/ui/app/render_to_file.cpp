// render_to_file.cpp — spectra::render_to_file(): draw a copy of a figure with
// a headless App and write it as PNG / SVG / PDF / HTML, without a window.

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <sstream>
#include <system_error>
#include <thread>

#include "ui/app/render_to_file.hpp"
#include "ui/workspace/figure_serializer.hpp"

namespace spectra
{

namespace
{

namespace fs = std::filesystem;

bool render_copy(const std::string&   figure_data,
                 const std::string&   path,
                 const std::string&   ext,
                 const ExportOptions& options)
{
    AppConfig cfg;
    cfg.headless = true;
    App app(cfg);
    if (!app.ok())
    {
        SPECTRA_LOG_ERROR("export",
                          "savefig: no render backend available (Vulkan failed to initialize)");
        return false;
    }

    auto               fig = std::make_unique<Figure>();
    std::istringstream in(figure_data, std::ios::binary);
    if (!FigureSerializer::load(in, *fig))
    {
        SPECTRA_LOG_ERROR("export", "savefig: could not copy the figure");
        return false;
    }
    // A file is one frame: never let a live figure keep the runtime running.
    fig->anim_ = FigureAnimState{};

    bool queued = false;
    if (ext == "svg")
        queued = fig->save_svg(path, options);
    else if (ext == "pdf")
        queued = fig->save_pdf(path, options);
    else if (ext == "html")
        queued = fig->save_html(path, options);
    else
        queued = fig->save_png(path, options);
    if (!queued)
        return false;

    std::error_code ec;
    fs::remove(path, ec);   // so a failed render cannot pass for an old file
    app.figure_registry().register_figure(std::move(fig));
    app.run();

    ec.clear();
    if (!fs::exists(path, ec) || ec || fs::file_size(path, ec) == 0 || ec)
    {
        SPECTRA_LOG_ERROR("export", "savefig: rendering or writing '{}' failed", path);
        return false;
    }
    return true;
}

}   // namespace

bool render_figure_copy(const Figure&        figure,
                        const std::string&   path,
                        const std::string&   format,
                        const ExportOptions& options)
{
    std::ostringstream copy(std::ios::binary);
    if (!FigureSerializer::save(copy, figure))
    {
        SPECTRA_LOG_ERROR("export", "savefig: could not copy the figure");
        return false;
    }
    const std::string figure_data = copy.str();

    // The copy is drawn by its own headless App (own renderer and GPU device)
    // on a worker thread, so the calling thread's App, if any, keeps its theme
    // manager and render state.
    bool        ok = false;
    std::thread worker([&] { ok = render_copy(figure_data, path, format, options); });
    worker.join();
    return ok;
}

bool render_to_file(const Figure& figure, const std::string& path, const ExportOptions& options)
{
    std::string ext = fs::path(path).extension().string();
    if (!ext.empty())
        ext.erase(0, 1);
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "htm")
        ext = "html";
    if (ext != "png" && ext != "svg" && ext != "pdf" && ext != "html")
    {
        SPECTRA_LOG_ERROR("export",
                          "cannot save '{}' files; use a .png, .svg, .pdf or .html name ('{}')",
                          ext,
                          path);
        return false;
    }
    ExportOptions opts = options;
    if (opts.theme.empty())
        opts.theme = "light";
    return render_figure_copy(figure, path, ext, opts);
}

}   // namespace spectra
