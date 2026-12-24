// OffscreenPngQueue: PNG and clipboard images are rendered on a thread of
// their own, so the window that asked for one goes on drawing.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ui/app/offscreen_png_queue.hpp"
#include "ui/workspace/figure_copy.hpp"

using namespace spectra;

namespace
{
OffscreenPngQueue::Image image_of(uint64_t id)
{
    OffscreenPngQueue::Image image;
    image.figure_id = id;
    return image;
}
}   // namespace

TEST(OffscreenPngQueue, TheCallerDoesNotWaitForTheRender)
{
    OffscreenPngQueue  queue;
    std::promise<void> go;
    std::promise<void> woken;
    std::thread::id    renderer;
    queue.push(
        image_of(7),
        [&](OffscreenPngQueue::Image& image)
        {
            go.get_future().wait();
            renderer = std::this_thread::get_id();
            image.ok = true;
        },
        [&]() { woken.set_value(); });
    EXPECT_TRUE(queue.take_finished().empty());   // here while it renders
    go.set_value();
    ASSERT_EQ(woken.get_future().wait_for(std::chrono::seconds(10)), std::future_status::ready);

    const auto done = queue.take_finished();
    ASSERT_EQ(done.size(), 1u);
    EXPECT_EQ(done[0].figure_id, 7u);
    EXPECT_TRUE(done[0].ok);
    EXPECT_NE(renderer, std::this_thread::get_id());
    EXPECT_TRUE(queue.take_finished().empty());
}

// The copy of a figure shares its samples, and the figure does not lock: the copy
// goes on the figure's thread, also when nobody takes the images any more.
TEST(OffscreenPngQueue, TheFigureCopyIsLetGoOnTheThreadOfTheFigure)
{
    const Figure                 figure;
    std::vector<std::thread::id> let_go;   // only one thread at a time
    const auto                   push = [&](OffscreenPngQueue& queue)
    {
        OffscreenPngQueue::Image image;
        image.figure = {new FigureCopy(figure),
                        [&let_go](const FigureCopy* copy)
                        {
                            let_go.push_back(std::this_thread::get_id());
                            delete copy;
                        }};
        queue.push(std::move(image),
                   [](OffscreenPngQueue::Image& img) { img.ok = img.figure != nullptr; },
                   {});
    };
    {
        OffscreenPngQueue queue;
        push(queue);
        push(queue);
        queue.finish();
        EXPECT_TRUE(let_go.empty());
        for (const auto& image : queue.take_finished())
            EXPECT_TRUE(image.ok);
        EXPECT_EQ(let_go.size(), 2u);
        push(queue);
        push(queue);
    }
    EXPECT_EQ(let_go, std::vector<std::thread::id>(4, std::this_thread::get_id()));
}

TEST(OffscreenPngQueue, FinishRendersEverythingInOrder)
{
    OffscreenPngQueue queue;
    for (uint64_t id = 1; id <= 3 * OffscreenPngQueue::MAX_WAITING; ++id)
        queue.push(image_of(id), [](OffscreenPngQueue::Image& image) { image.ok = true; }, {});
    queue.finish();
    const auto done = queue.take_finished();
    ASSERT_EQ(done.size(), 3 * OffscreenPngQueue::MAX_WAITING);
    for (size_t i = 0; i < done.size(); ++i)
        EXPECT_EQ(done[i].figure_id, i + 1);

    // It can go on afterwards.
    queue.push(image_of(99), [](OffscreenPngQueue::Image&) {}, {});
    queue.finish();
    EXPECT_EQ(queue.take_finished().size(), 1u);
}
