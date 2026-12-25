// handlers_capture.cpp — capture_screenshot, capture_window,
//                        get_screenshot_base64 handlers.

#include "../automation_handler.hpp"
#include "../automation_json.hpp"
#include "../automation_security.hpp"
#include "../automation_server.hpp"

#include <spectra/app.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include "render/backend.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/figures/figure_manager.hpp"

#include "ui/app/window_png_export.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace spectra
{

namespace
{
// The picture of the window; false with an answer, or to be called again after
// the next frame, which leaves the copy to read.
bool window_picture(AutomationRequest&    req,
                    App*                  app,
                    std::vector<uint8_t>& pixels,
                    uint32_t&             w,
                    uint32_t&             h)
{
    Backend* backend = app->backend();
    w                = backend->swapchain_width();
    h                = backend->swapchain_height();
    if (w == 0 || h == 0)
    {
        req.response_json = json_error(req.id, "Swapchain not ready");
        return false;
    }
    pixels.resize(static_cast<size_t>(w) * h * 4);
    if (backend->read_window_copy(pixels.data(), w, h))
        return true;
    SessionRuntime* session = app->session();
    if (session && req.calls < 300)
    {
        session->redraw_tracker().mark_dirty("window picture");
        req.call_again = true;
    }
    else
    {
        req.response_json = json_error(req.id, "Framebuffer readback failed");
    }
    return false;
}

// The file that a call wants its image in.  A name without an ending gets
// ".png"; another format is refused, as only PNG files are written.
bool capture_file(const AutomationRequest& req,
                  const std::string&       default_name,
                  std::string&             path,
                  std::string&             error)
{
    std::string name = json_get_string(req.params_json, "path");
    std::string ext  = std::filesystem::path(name).extension().string();
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!ext.empty() && ext != ".png")
    {
        error = "Images are saved as .png, not " + ext;
        return false;
    }
    if (!name.empty() && ext.empty())
        name += ".png";
    // Output is confined to the capture directory (see SECURITY.md).
    return automation_security::resolve_capture_path(name, default_name, path, error);
}

}   // namespace

std::string image_answer(uint64_t id, const std::string& path, const std::string& error)
{
    if (!error.empty())
        return json_error(id, "The image was not saved: " + error);
    // The size is at a fixed place in every PNG file.
    std::array<char, 24> head{};
    std::ifstream        in(path, std::ios::binary);
    if (!in.read(head.data(), head.size()))
        return json_error(id, "The image was not saved: " + path);
    const auto number = [&](size_t at)
    {
        uint32_t v = 0;
        for (size_t i = at; i < at + 4; ++i)
            v = (v << 8) | static_cast<uint8_t>(head[i]);
        return std::to_string(v);
    };
    return json_ok(id,
                   R"({"path":")" + json_escape(path) + R"(","width":)" + number(16)
                       + ",\"height\":" + number(20) + "}");
}

std::vector<AutomationHandlerEntry> make_capture_handlers()
{
    using Ctx = AutomationContextFlag;
    std::vector<AutomationHandlerEntry> entries;

    entries.push_back(automation_handler(
        "capture_screenshot",
        "Capture the active figure as a PNG file inside the capture directory "
        "($SPECTRA_CAPTURE_DIR).",
        Ctx::None,
        {},
        [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
        {
            std::string path;
            std::string path_error;
            if (!capture_file(req, "spectra_auto_screenshot.png", path, path_error))
            {
                req.response_json = json_error(req.id, path_error);
                return;
            }

            FigureId active_id = INVALID_FIGURE_ID;
#ifdef SPECTRA_USE_IMGUI
            if (ui_ctx && ui_ctx->fig_mgr)
                active_id = ui_ctx->fig_mgr->active_index();
#endif
            Figure* fig = app->figure_registry().get(active_id);
            if (!fig)
            {
                auto ids = app->figure_registry().all_ids();
                if (!ids.empty())
                    fig = app->figure_registry().get(ids[0]);
            }
            if (!fig)
            {
                req.response_json = json_error(req.id, "No figure to capture");
                return;
            }
            if (!fig->save_png(path))
            {
                req.response_json = image_answer(req.id, path, "cannot write " + path);
                return;
            }
            if (!app->is_headless())
            {
                req.wait_image = path;   // the window writes it after its frame
                return;
            }
            // Without windows nothing is written before the end: do it now, with
            // what else waits in this figure.
            std::error_code ec;
            std::filesystem::remove(path, ec);
            while (service_offscreen_png_request(*fig, ui_ctx ? ui_ctx->theme_mgr : nullptr))
                fig->promote_queued_export();
            req.response_json = image_answer(req.id, path, "");
        }));

    entries.push_back(automation_handler(
        "capture_window",
        "Capture the full window framebuffer as a PNG file inside the capture "
        "directory ($SPECTRA_CAPTURE_DIR).",
        Ctx::Backend,
        {},
        [](AutomationRequest& req, App* app, WindowUIContext* /*ui_ctx*/)
        {
            std::string path;
            std::string path_error;
            if (!capture_file(req, "spectra_auto_window.png", path, path_error))
            {
                req.response_json = json_error(req.id, path_error);
                return;
            }

            std::vector<uint8_t> pixels;
            uint32_t             w = 0;
            uint32_t             h = 0;
            if (!window_picture(req, app, pixels, w, h))
                return;

            if (!ImageExporter::write_png(path, pixels.data(), w, h))
            {
                req.response_json = json_error(req.id, "PNG write failed");
                return;
            }

            SPECTRA_LOG_INFO("automation", "Window screenshot saved: " + path);
            req.response_json =
                json_ok(req.id,
                        R"({"path":")" + json_escape(path) + R"(","width":)" + std::to_string(w)
                            + ",\"height\":" + std::to_string(h) + "}");
        }));

    entries.push_back(automation_handler(
        "get_screenshot_base64",
        "Capture the window framebuffer and return PNG data as base64.",
        Ctx::Backend,
        {},
        [](AutomationRequest& req, App* app, WindowUIContext* /*ui_ctx*/)
        {
            std::vector<uint8_t> pixels;
            uint32_t             w = 0;
            uint32_t             h = 0;
            if (!window_picture(req, app, pixels, w, h))
                return;

            auto png_data = ImageExporter::write_png_to_memory(pixels.data(), w, h);
            if (png_data.empty())
            {
                req.response_json = json_error(req.id, "PNG encoding failed");
                return;
            }

            static constexpr const char* kB64 =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string b64;
            b64.reserve((png_data.size() + 2) / 3 * 4);
            for (size_t i = 0; i < png_data.size(); i += 3)
            {
                uint32_t n = static_cast<uint32_t>(png_data[i]) << 16;
                if (i + 1 < png_data.size())
                    n |= static_cast<uint32_t>(png_data[i + 1]) << 8;
                if (i + 2 < png_data.size())
                    n |= static_cast<uint32_t>(png_data[i + 2]);
                b64 += kB64[(n >> 18) & 0x3F];
                b64 += kB64[(n >> 12) & 0x3F];
                b64 += (i + 1 < png_data.size()) ? kB64[(n >> 6) & 0x3F] : '=';
                b64 += (i + 2 < png_data.size()) ? kB64[n & 0x3F] : '=';
            }

            req.response_json =
                json_ok(req.id,
                        "{\"width\":" + std::to_string(w) + ",\"height\":" + std::to_string(h)
                            + R"(,"format":"png","data":")" + b64 + "\"}");
        }));

    return entries;
}

}   // namespace spectra
