// app.cpp — Shared App code: figure(), run() dispatcher, window groups.
// Constructor and destructor are in app_step.cpp (pimpl pattern — AppRuntime
// must be a complete type for std::unique_ptr<AppRuntime> ctor/dtor).
// Mode-specific implementations live in app_inproc.cpp and app_multiproc.cpp.

#include <csignal>
#include <cstdlib>
#include <memory>
#include <spectra/app.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#include "ui/app/window_png_export.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/figures/figure_manager.hpp"

namespace spectra
{

Figure& App::figure(const FigureConfig& config)
{
    auto id = registry_.register_figure(std::make_unique<Figure>(config));
    if (default_style_)
        registry_.get(id)->apply_style(*default_style_);

    // If runtime is active, notify FigureManager so the new figure
    // appears as a tab and becomes the active figure.
    auto* ui = ui_context();
    if (ui && ui->fig_mgr)
    {
        ui->fig_mgr->add_figure(id, FigureState{});
    }

    return *registry_.get(id);
}

Figure& App::figure(Figure& sibling)
{
    FigureConfig cfg;
    cfg.width   = sibling.width();
    cfg.height  = sibling.height();
    auto new_id = registry_.register_figure(std::make_unique<Figure>(cfg));
    if (default_style_)
        registry_.get(new_id)->apply_style(*default_style_);

    // Record that the new figure should be a tab in the sibling's window
    FigureId sibling_id = registry_.find_id(&sibling);
    if (sibling_id != INVALID_FIGURE_ID)
        sibling_map_[new_id] = sibling_id;

    // If runtime is active, notify FigureManager so the new figure
    // appears as a tab and becomes the active figure.
    auto* ui = ui_context();
    if (ui && ui->fig_mgr)
    {
        ui->fig_mgr->add_figure(new_id, FigureState{});
    }

    return *registry_.get(new_id);
}

bool App::use_style(std::string_view name)
{
    const StyleSheet* s = style::find(name);
    if (!s)
        return false;
    default_style_ = *s;
    return true;
}

std::vector<std::vector<FigureId>> App::compute_window_groups() const
{
    auto all_ids = registry_.all_ids();
    // Build a union-find style grouping: for each figure, find its root
    // (the figure that has no sibling entry, i.e. the first figure in the window).
    std::unordered_map<FigureId, FigureId> root_map;
    for (auto id : all_ids)
    {
        FigureId cur = id;
        while (sibling_map_.contains(cur))
            cur = sibling_map_.at(cur);
        root_map[id] = cur;
    }

    // Group by root, preserving insertion order
    std::vector<std::vector<FigureId>>   groups;
    std::unordered_map<FigureId, size_t> root_to_group;
    for (auto id : all_ids)
    {
        FigureId root = root_map[id];
        auto     it   = root_to_group.find(root);
        if (it == root_to_group.end())
        {
            root_to_group[root] = groups.size();
            groups.push_back({id});
        }
        else
        {
            groups[it->second].push_back(id);
        }
    }
    return groups;
}

size_t App::flush_exports()
{
    if (config_.headless || !initialized_)
        return 0;
    size_t written = 0;
    for (auto id : registry_.all_ids())
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;
        if (!fig->export_req_.png_path.empty()
            && service_offscreen_png_request(*fig, theme_mgr_.get()))
            ++written;
        if (!fig->export_req_.svg_path.empty() && write_pending_svg(*fig, theme_mgr_.get()))
            ++written;
        if (!fig->export_req_.pdf_path.empty() && write_pending_pdf(*fig, theme_mgr_.get()))
            ++written;
    }
    return written;
}

void App::run()
{
    if (!initialized_)
    {
        size_t pending_exports = 0;
        for (auto id : registry_.all_ids())
        {
            if (const Figure* f = registry_.get(id))
            {
                const auto& req = f->export_req_;
                if (!req.png_path.empty() || !req.svg_path.empty() || !req.pdf_path.empty()
                    || !req.video_path.empty())
                    ++pending_exports;
            }
        }
        SPECTRA_LOG_ERROR("app",
                          "App::run(): Spectra failed to initialize its render backend; no window "
                          "will be shown and {} figure export request(s) will not be written",
                          pending_exports);
        return;
    }

    // Ctrl+C (SIGINT) and SIGTERM trigger a graceful shutdown through
    // shutdown_runtime() instead of killing the process mid-frame (which
    // would leak Vulkan resources and leave autosaves and the topic socket
    // behind).  With AppConfig::install_signal_handlers the handlers stay for
    // the life of the process.  Otherwise they are only installed where the
    // host left the default disposition (a host's own handler is never
    // replaced) and the default is restored when run() returns.
    using Handler                    = void (*)(int);
    const Handler graceful           = [](int) { App::request_exit(); };
    bool          restore_sigint     = false;
    bool          restore_sigterm    = false;
    auto          install_if_default = [&](int sig) -> bool
    {
        const Handler prev = std::signal(sig, graceful);
        if (prev == SIG_DFL)
            return true;
        if (prev != SIG_ERR)
            std::signal(sig, prev);
        return false;
    };
    if (config_.install_signal_handlers)
    {
        std::signal(SIGINT, graceful);
        std::signal(SIGTERM, graceful);
#ifndef _WIN32
        std::signal(SIGPIPE, SIG_IGN);
#endif
    }
    else
    {
        restore_sigint  = install_if_default(SIGINT);
        restore_sigterm = install_if_default(SIGTERM);
    }
    struct RestoreDefaultSignals
    {
        bool sigint;
        bool sigterm;
        ~RestoreDefaultSignals()
        {
            if (sigint)
                std::signal(SIGINT, SIG_DFL);
            if (sigterm)
                std::signal(SIGTERM, SIG_DFL);
        }
    } restore_signals{restore_sigint, restore_sigterm};

    bool multiproc = !config_.socket_path.empty();
    // An add-on's command line is for a window of this process.
    if (!multiproc && config_.addon_args.empty())
    {
        const char* env = std::getenv("SPECTRA_SOCKET");
        multiproc       = ((env != nullptr) && env[0] != '\0');
    }

    if (multiproc)
        run_multiproc();
    else
        run_inproc();
}

}   // namespace spectra
