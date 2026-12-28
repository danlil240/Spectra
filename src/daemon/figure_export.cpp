#include "figure_export.hpp"

#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <exception>
#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>

#include "../core/utf8_path.hpp"
#include "../render/renderer.hpp"

#ifdef _WIN32
    #include <io.h>
#else
    #include <unistd.h>
#endif

namespace spectra::daemon
{

namespace
{

namespace fs = std::filesystem;

std::string lower(std::string s)
{
    std::transform(s.begin(),
                   s.end(),
                   s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

FigureExportResult fail(uint32_t code, std::string message)
{
    return FigureExportResult{code, std::move(message)};
}

bool dir_is_writable(const fs::path& dir)
{
#ifdef _WIN32
    return ::_waccess(dir.c_str(), 2) == 0;
#else
    return ::access(dir.c_str(), W_OK) == 0;
#endif
}

// Unique temporary path next to `dest` that keeps the format's extension.
fs::path temp_path_for(const fs::path& dest, const std::string& format)
{
    static std::atomic<uint64_t> counter{0};
    const auto                   stamp =
        static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    std::string name = "." + path_to_utf8(dest.filename()) + ".spectra-" + std::to_string(stamp)
                       + "-" + std::to_string(counter.fetch_add(1)) + "." + format;
    return dest.parent_path() / path_from_utf8(name);
}

// Why @p name cannot be the theme of a file; empty when it can.
std::string unknown_theme(const std::vector<std::string>& known, const std::string& name)
{
    const auto is_known = [&known](const std::string& n)
    { return std::find(known.begin(), known.end(), n) != known.end(); };
    if (name.empty() || is_known(name) || is_known(lower(name)))
        return {};
    std::string all;
    for (const std::string& n : known)
        all += (all.empty() ? "" : ", ") + n;
    return "export: unknown theme '" + name + "' (known: " + all + ")";
}

}   // namespace

std::string resolve_export_format(const std::string& format, const std::string& path)
{
    if (!format.empty())
    {
        const std::string f = lower(format);
        return (f == "png" || f == "svg" || f == "pdf" || f == "html") ? f : std::string{};
    }
    const std::string ext = lower(path_to_utf8(path_from_utf8(path).extension()));
    if (ext == ".svg")
        return "svg";
    if (ext == ".pdf")
        return "pdf";
    if (ext == ".html" || ext == ".htm")
        return "html";
    return "png";
}

FigureExportResult validate_export_request(const ipc::ReqExportFigurePayload& req)
{
    if (req.path.empty())
        return fail(400, "export: empty path");
    const fs::path p = path_from_utf8(req.path);
    // The backend's working directory is not the client's: relative paths
    // would land somewhere unexpected, so the client resolves them first.
    if (!p.is_absolute())
        return fail(400, "export: path must be absolute: " + req.path);
    if (resolve_export_format(req.format, req.path).empty())
        return fail(400,
                    "export: unsupported format '" + req.format + "' (use png, svg, pdf or html)");
    if (req.width > MAX_EXPORT_EDGE || req.height > MAX_EXPORT_EDGE)
        return fail(400, "export: width/height must be at most " + std::to_string(MAX_EXPORT_EDGE));

    std::error_code ec;
    if (fs::is_directory(p, ec))
        return fail(400, "export: '" + req.path + "' is a directory");
    const fs::path dir = p.parent_path();
    ec.clear();
    if (!fs::is_directory(dir, ec))
        return fail(400, "export: directory '" + path_to_utf8(dir) + "' does not exist");
    if (!dir_is_writable(dir))
        return fail(400, "export: directory '" + path_to_utf8(dir) + "' is not writable");
    return {};
}

FigureExportResult export_figure(const ipc::FigureDocument&         document,
                                 const ipc::ReqExportFigurePayload& req)
{
    std::unique_ptr<App> app;
    return export_figure(document, req, app);
}

FigureExportResult export_figure(const ipc::FigureDocument&         document,
                                 const ipc::ReqExportFigurePayload& req,
                                 std::unique_ptr<App>&              kept)
{
    FigureExportResult valid = validate_export_request(req);
    if (!valid.ok())
        return valid;
    const std::string format = resolve_export_format(req.format, req.path);
    const fs::path    dest   = path_from_utf8(req.path);
    const fs::path    tmp    = temp_path_for(dest, format);

    std::unique_ptr<Figure> fig = ipc::build_figure(document);
    if (!fig)
        return fail(500, "export: the figure's document does not build");
    if (format == "png")
    {
        const uint32_t width  = req.width > 0 ? req.width : fig->width();
        const uint32_t height = req.height > 0 ? req.height : fig->height();
        if (std::max(width, height) > MAX_EXPORT_EDGE)
            return fail(400,
                        "export: the picture would be " + std::to_string(width) + " x "
                            + std::to_string(height) + " pixels; width and height must be at most "
                            + std::to_string(MAX_EXPORT_EDGE) + " (figsize is in inches)");
    }
    // A file is one frame: never let a live-streaming figure keep the
    // headless runtime spinning.
    fig->anim_ = FigureAnimState{};
    ExportOptions opts;
    opts.width        = req.width;
    opts.height       = req.height;
    opts.theme        = req.theme;
    opts.transparent  = req.transparent;
    opts.vectors_only = req.vectors_only;
    opts.embed_font   = req.embed_font;
    bool queued       = false;
    if (format == "svg")
        queued = fig->save_svg(path_to_utf8(tmp), opts);
    else if (format == "pdf")
        queued = fig->save_pdf(path_to_utf8(tmp), opts);
    else if (format == "html")
        queued = fig->save_html(path_to_utf8(tmp), opts);
    else
        queued = fig->save_png(path_to_utf8(tmp), opts);
    if (!queued)
        return fail(400, "export: cannot write to '" + req.path + "'");

    // Held here while it draws, so that a failure of any kind does not leave a broken one.
    std::unique_ptr<App> app = std::move(kept);
    if (!app)
    {
        // Headless: renders offscreen even when SPECTRA_SOCKET is set.  The
        // user's saved theme and palette apply so the file matches their
        // windows; ExportOptions::theme overrides the theme for this file.
        AppConfig cfg;
        cfg.headless          = true;
        cfg.use_user_settings = true;
        app                   = std::make_unique<App>(cfg);
    }
    if (!app->ok())
        return fail(503, "export: no render backend available (Vulkan failed to initialize)");
    Figure&        shown = *fig;
    const FigureId id    = app->figure_registry().register_figure(std::move(fig));
    // Not run(): it takes SIGINT and SIGTERM over, which belong to the process
    // that exports (a Python program with a local session).
    app->init_runtime();
    const std::string unknown = unknown_theme(app->themes(), req.theme);
    while (unknown.empty() && !app->step().should_exit)
    {
    }
    app->shutdown_runtime();
    app->renderer()->notify_figure_removed(&shown);
    app->figure_registry().unregister_figure(id);
    app->renderer()->flush_all_deletions();
    std::error_code ec;
    if (!unknown.empty())
    {
        fs::remove(tmp, ec);   // shutdown_runtime() has written it, in another theme
        kept = std::move(app);
        return fail(400, unknown);
    }

    if (!fs::exists(tmp, ec) || fs::file_size(tmp, ec) == 0 || ec)
    {
        fs::remove(tmp, ec);
        return fail(500, "export: rendering or writing '" + req.path + "' failed");
    }
#ifdef _WIN32
    fs::remove(dest, ec);   // rename() does not replace an existing file on Windows
#endif
    ec.clear();
    fs::rename(tmp, dest, ec);
    if (ec)
    {
        std::error_code ignore;
        fs::remove(tmp, ignore);
        return fail(500, "export: cannot move the image to '" + req.path + "': " + ec.message());
    }
    kept = std::move(app);
    SPECTRA_LOG_INFO("daemon", "Exported figure {} to {}", document.figure_id, req.path);
    return {};
}

ExportQueue::ExportQueue(std::chrono::milliseconds keep_app) : keep_app_(keep_app) {}

ExportQueue::~ExportQueue()
{
    {
        std::lock_guard lock(mu_);
        stop_ = true;
        jobs_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable())
        worker_.join();
}

void ExportQueue::add(Job job)
{
    {
        std::lock_guard lock(mu_);
        jobs_.push_back(std::move(job));
    }
    if (!worker_.joinable())
        worker_ = std::thread(&ExportQueue::run, this);
    wake_.notify_all();
}

bool ExportQueue::busy() const
{
    std::lock_guard lock(mu_);
    return running_ || !jobs_.empty() || !done_.empty();
}

std::vector<ExportQueue::Done> ExportQueue::take_done()
{
    std::lock_guard lock(mu_);
    return std::exchange(done_, {});
}

void ExportQueue::run()
{
    std::unique_ptr<App> app;
    std::unique_lock     lock(mu_);
    const auto           has_work = [this] { return stop_ || !jobs_.empty(); };
    while (true)
    {
        if (app && !wake_.wait_for(lock, keep_app_, has_work))
        {
            lock.unlock();
            app.reset();
            lock.lock();
        }
        wake_.wait(lock, has_work);
        if (stop_)
        {
            lock.unlock();   // the App goes without it
            return;
        }
        const Job job = std::move(jobs_.front());
        jobs_.pop_front();
        running_ = true;
        lock.unlock();
        Done done;
        done.figure_id  = job.document.figure_id;
        done.client_id  = job.client_id;
        done.request_id = job.request_id;
        try
        {
            done.result = export_figure(job.document, job.request, app);
        }
        catch (const std::exception& e)
        {
            done.result = fail(500, std::string("export: ") + e.what());
        }
        lock.lock();
        running_ = false;
        done_.push_back(std::move(done));
    }
}

}   // namespace spectra::daemon
