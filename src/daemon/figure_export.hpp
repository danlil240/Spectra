#pragma once

// figure_export.hpp — Render a backend-owned figure to a PNG / SVG file.
//
// Serves REQ_EXPORT_FIGURE (Python savefig): the figure's document is built
// into a spectra::Figure the way a window builds it, so the file shows what a
// window would, and drawn by a headless App (offscreen Vulkan; no window or
// display needed).

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../ipc/figure_document.hpp"
#include "../ipc/message.hpp"

namespace spectra
{
class App;
}

namespace spectra::daemon
{

// Largest PNG edge accepted from a client, in pixels.
inline constexpr uint32_t MAX_EXPORT_EDGE = 16384;

struct FigureExportResult
{
    uint32_t    code = 0;   // 0 = written; otherwise the RESP_ERR code (400, 500, 503)
    std::string message;

    bool ok() const { return code == 0; }
};

// "png" or "svg" from an explicit format (case-insensitive) or, when that is
// empty, from the path's extension (".svg" → svg, anything else → png).
// Returns "" for an unsupported explicit format.
std::string resolve_export_format(const std::string& format, const std::string& path);

// Check a request without rendering: absolute file path in an existing
// writable directory, supported format, PNG size within MAX_EXPORT_EDGE.
FigureExportResult validate_export_request(const ipc::ReqExportFigurePayload& req);

// Build the figure of @p document (with its samples) and write it to
// req.path.  The image is written to a temporary file next to the destination
// and renamed over it only once complete, so a failed export leaves an
// existing file untouched.  Blocks until done.
//
// The App that draws is taken from @p app, or made and left there when that is empty:
// starting one takes several times longer than drawing a small figure.  It belongs to the
// calling thread.  After a failure @p app is empty.
FigureExportResult export_figure(const ipc::FigureDocument&         document,
                                 const ipc::ReqExportFigurePayload& req,
                                 std::unique_ptr<App>&              app);
FigureExportResult export_figure(const ipc::FigureDocument&         document,
                                 const ipc::ReqExportFigurePayload& req);

// Exports one figure after the other on a thread of its own, so that the
// backend goes on serving its clients meanwhile.
class ExportQueue
{
   public:
    struct Job
    {
        ipc::FigureDocument         document;
        ipc::ReqExportFigurePayload request;
        uint64_t                    client_id  = 0;
        ipc::RequestId              request_id = 0;
    };
    struct Done
    {
        FigureExportResult result;
        uint64_t           figure_id  = 0;
        uint64_t           client_id  = 0;
        ipc::RequestId     request_id = 0;
    };

    // The App of an export serves the next ones too; it is let go after @p keep_app without any.
    explicit ExportQueue(std::chrono::milliseconds keep_app = std::chrono::seconds(30));
    ~ExportQueue();   // waits for the export that runs; those behind it are dropped
    ExportQueue(const ExportQueue&)            = delete;
    ExportQueue& operator=(const ExportQueue&) = delete;

    void add(Job job);
    // Whether an answer is still to come from take_done().
    bool              busy() const;
    std::vector<Done> take_done();

   private:
    void run();

    const std::chrono::milliseconds keep_app_;
    mutable std::mutex              mu_;
    std::condition_variable         wake_;
    std::deque<Job>                 jobs_;
    std::vector<Done>               done_;
    bool                            running_ = false;   // a job is being exported
    bool                            stop_    = false;
    std::thread                     worker_;   // started by the first job
};

}   // namespace spectra::daemon
