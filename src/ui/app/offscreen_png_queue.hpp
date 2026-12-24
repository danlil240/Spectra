#pragma once

// offscreen_png_queue.hpp — renders the PNG and clipboard images of a windowed
// app on a thread of its own: each one starts a second renderer, which kept the
// window frozen for its whole start-up.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <spectra/figure.hpp>

namespace spectra
{

struct FigureCopy;

class OffscreenPngQueue
{
   public:
    struct Image
    {
        uint64_t            figure_id = 0;
        FigureExportRequest request;   // what was asked for
        // What to render.  The queue's thread only reads it: it comes back with
        // take_finished(), to be let go on the figure's thread.
        std::shared_ptr<const FigureCopy> figure;
        bool                              ok = false;
        std::string                       error;
        std::vector<uint8_t>              clipboard_png;   // for a clipboard request
    };
    // Fills in ok, error and clipboard_png.  Runs on the queue's thread, and must
    // not hold on to the image's figure.
    using Render = std::function<void(Image&)>;

    OffscreenPngQueue() = default;
    ~OffscreenPngQueue() { finish(); }

    OffscreenPngQueue(const OffscreenPngQueue&)            = delete;
    OffscreenPngQueue& operator=(const OffscreenPngQueue&) = delete;

    // Images are rendered one after the other, in the order of the calls.
    // Waits while MAX_WAITING are not started yet, so a program that saves an
    // image per frame cannot fill the memory with copies of its figure.
    // @p wake runs on the queue's thread when the image is ready to be taken.
    void push(Image image, Render render, std::function<void()> wake);

    // Finished images, oldest first.  Call it, and destroy the queue, on the
    // thread of the figures.
    std::vector<Image> take_finished();

    // Whether an image is waiting or being rendered.
    bool busy();

    // Renders what is left and joins the thread.
    void finish();

    static constexpr size_t MAX_WAITING = 4;

   private:
    struct Job
    {
        Image                 image;
        Render                render;
        std::function<void()> wake;
    };
    void run();

    std::mutex              mutex_;
    std::condition_variable changed_;
    std::deque<Job>         waiting_;
    std::vector<Image>      finished_;
    bool                    rendering_ = false;
    bool                    stop_      = false;
    std::thread             thread_;
};

}   // namespace spectra
