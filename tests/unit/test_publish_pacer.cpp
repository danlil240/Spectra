// A client's changes reach the windows paced (PublishPacer): a figure sent
// in the last interval waits, and what changes meanwhile goes in one update
// that brings a window's copy level with the backend's figure.  The handlers
// run on a DaemonContext as in the backend, with the client and a window on
// socket pairs and the pacer on a clock the test moves.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <thread>
#include <vector>

#include "daemon/agent_message_handler.hpp"
#include "daemon/daemon_server.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/process_manager.hpp"
#include "daemon/publish_pacer.hpp"
#include "daemon/python_message_handler.hpp"
#include "daemon/session_graph.hpp"
#include "daemon/topic_registry.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/transport.hpp"
#include "support/series_samples.hpp"
#include "sockets.hpp"

using namespace spectra;
using spectra::test::roomy_socketpair;
using namespace std::chrono_literals;
using daemon::PublishPacer;
using spectra::test::samples_of;

namespace
{

using Clock = PublishPacer::Clock;

// What a window does with the documents and samples it gets.
struct WindowCopy
{
    std::unique_ptr<Figure> figure;
    ipc::FigureDocument     cache;
    ipc::DocumentReceiver   receiver;
    int                     documents = 0;   // full or properties-only
    int                     samples   = 0;

    void feed(const ipc::Message& m)
    {
        auto event = receiver.receive(m);
        if (!event)
            return;
        using Kind = ipc::DocumentReceiver::Event::Kind;
        switch (event->kind)
        {
            case Kind::Full:
                if (event->series_from)
                {
                    ASSERT_TRUE(ipc::keep_samples(cache, event->document, *event->series_from));
                }
                cache  = std::move(event->document);
                figure = ipc::build_figure(cache);
                ASSERT_TRUE(figure);
                ++documents;
                break;
            case Kind::Properties:
            {
                ASSERT_TRUE(figure);
                const auto before = cache.doc;
                cache.doc         = event->document.doc;
                if (!ipc::update_figure(*figure, before, cache.doc))
                    figure = ipc::build_figure(cache);
                ++documents;
                break;
            }
            case Kind::Samples:
                ASSERT_TRUE(figure);
                cache.store(event->samples);
                if (!ipc::apply_figure_samples(*figure, event->samples))
                    figure = ipc::build_figure(cache);
                ++samples;
                break;
        }
    }
};

bool readable(int fd)
{
    ipc::PollSocket socket{.fd = fd};
    return ipc::poll_sockets({&socket, 1}, 0) == 1 && socket.readable;
}

struct PacedBackend
{
    daemon::SessionGraph            graph;
    daemon::FigureStore             model;
    daemon::WindowFeed              feed{model};
    daemon::ProcessManager          processes;
    std::vector<daemon::ClientSlot> clients;
    std::atomic<bool>               running{true};
    daemon::TopicRegistry           topics;
    PublishPacer                    pacer;
    daemon::DaemonContext
        ctx{graph, model, feed, processes, clients, running, topics, false, nullptr, {}, &pacer};

    Clock::time_point t{};   // the pacer's clock

    std::unique_ptr<ipc::Connection> python;              // the client's end (clients[0])
    std::unique_ptr<ipc::Connection> window;              // the window's end (clients[1])
    int                              window_fd    = -1;   // the backend's end of it
    ipc::RequestId                   next_request = 0;
    uint64_t                         figure       = 0;
    WindowCopy                       copy;

    PacedBackend()
    {
        pacer.now      = [this] { return t; };
        python         = pair(daemon::ClientType::PYTHON, ipc::INVALID_WINDOW);
        const auto wid = graph.add_agent(0, -1);
        window         = pair(daemon::ClientType::AGENT, wid);
        window_fd      = clients.back().conn->fd();

        figure = model.create_figure("paced");
        graph.register_figure(figure, "paced");
        model.add_axes(figure);
        for (int i = 0; i < 3; ++i)
        {
            uint32_t s = 0;
            model.add_series_with_diff(figure, "s" + std::to_string(i), "line", 0, s);
            model.set_series_points(figure, s, {0.f, float(i), 1.f, float(i + 1)});
        }
        graph.assign_figure(figure, wid);
        // The window has the figure, as it gets it on REQ_SHOW.
        for (const auto& m : ipc::document_messages(feed.documents({figure}).at(0), 1, 1, 1))
            copy.feed(m);
    }

    std::unique_ptr<ipc::Connection> pair(daemon::ClientType type, ipc::WindowId wid)
    {
        int fds[2] = {-1, -1};
        EXPECT_TRUE(roomy_socketpair(fds));
        daemon::ClientSlot slot;
        slot.conn = std::make_unique<ipc::Connection>(fds[0]);
        slot.conn->set_buffered_send({});
        slot.handshake_done = true;
        slot.client_type    = type;
        slot.window_id      = wid;
        clients.push_back(std::move(slot));
        return std::make_unique<ipc::Connection>(fds[1]);
    }

    // A client request, handled as the backend's loop handles it; true when
    // the backend did not refuse it.
    bool request(ipc::MessageType     type,
                 std::vector<uint8_t> payload,
                 daemon::HandleResult (*handler)(daemon::DaemonContext&,
                                                 daemon::ClientSlot&,
                                                 const ipc::Message&))
    {
        ipc::Message m;
        m.header.type        = type;
        m.header.request_id  = ++next_request;
        m.header.payload_len = static_cast<uint32_t>(payload.size());
        m.payload            = std::move(payload);
        {
            daemon::PublishScope scope(ctx, type);
            handler(ctx, clients[0], m);
        }
        auto answer = python->recv();
        return answer && answer->header.type != ipc::MessageType::RESP_ERR;
    }

    bool title(const std::string& text)
    {
        doc::fb::AxesStateT st;
        st.title = text;
        ipc::PropertyChange c;
        c.figure_id = figure;
        c.node      = ipc::PropertyNode::Axes;
        c.props     = {static_cast<uint16_t>(doc::AxesProp::Title)};
        c.state     = doc::encode(st);
        ipc::ReqSetPropertiesPayload p;
        p.changes.push_back(std::move(c));
        return request(ipc::MessageType::REQ_SET_PROPERTIES,
                       ipc::encode_req_set_properties(p),
                       daemon::handle_req_set_properties);
    }

    bool x_limits(float min, float max)
    {
        doc::fb::AxesStateT st;
        st.x_limits = std::make_unique<doc::fb::Limits>(min, max);
        ipc::PropertyChange c;
        c.figure_id = figure;
        c.node      = ipc::PropertyNode::Axes;
        c.props     = {static_cast<uint16_t>(doc::AxesProp::XLimits)};
        c.state     = doc::encode(st);
        ipc::ReqSetPropertiesPayload p;
        p.changes.push_back(std::move(c));
        return request(ipc::MessageType::REQ_SET_PROPERTIES,
                       ipc::encode_req_set_properties(p),
                       daemon::handle_req_set_properties);
    }

    bool set_data(uint32_t index, const std::vector<float>& xy)
    {
        ipc::ReqSetSamplesPayload p;
        p.figure_id    = figure;
        p.series_index = index;
        p.samples      = samples_of<spectra::LineSeries>(
            [&](auto& s)
            {
                std::vector<float> x, y;
                for (size_t i = 0; i + 1 < xy.size(); i += 2)
                {
                    x.push_back(xy[i]);
                    y.push_back(xy[i + 1]);
                }
                s.set_x(x);
                s.set_y(y);
            });
        return request(ipc::MessageType::REQ_SET_SAMPLES,
                       ipc::encode_req_set_samples(p),
                       daemon::handle_req_set_samples);
    }

    bool add_series(const std::string& label)
    {
        ipc::ReqAddSeriesPayload p;
        p.figure_id   = figure;
        p.series_type = "line";
        p.label       = label;
        return request(ipc::MessageType::REQ_ADD_SERIES,
                       ipc::encode_req_add_series(p),
                       daemon::handle_req_add_series);
    }

    bool remove_series(uint32_t index)
    {
        ipc::ReqRemoveSeriesPayload p;
        p.figure_id    = figure;
        p.series_index = index;
        return request(ipc::MessageType::REQ_REMOVE_SERIES,
                       ipc::encode_req_remove_series(p),
                       daemon::handle_req_remove_series);
    }

    // The loop sleeps for @p time, then sends what is due.
    void pass(Clock::duration time)
    {
        t += time;
        daemon::flush_due(ctx);
    }

    // Every message waiting for the window, fed to its copy; how many.  The
    // backend sends the rest of a long one meanwhile.
    int read_window()
    {
        int   n       = 0;
        auto& backend = *clients[1].conn;
        while (backend.flush() && readable(window->fd()))
        {
            auto m = test::receive(*window, backend);
            if (!m)
                break;
            copy.feed(*m);
            ++n;
        }
        return n;
    }

    // The same in the window's own thread, while another one runs the backend.
    int read_window_only()
    {
        int n = 0;
        while (readable(window->fd()))
        {
            auto m = window->recv();
            if (!m)
                break;
            copy.feed(*m);
            ++n;
        }
        return n;
    }

    std::string backend_title() { return model.live_figure(figure)->axes().at(0)->title(); }
    std::string window_title() { return copy.figure->axes().at(0)->title(); }

    // The window's copy holds what the backend's figure holds.
    void expect_level()
    {
        ASSERT_TRUE(copy.figure);
        EXPECT_EQ(copy.cache.doc, feed.documents({figure}).at(0).doc);
        const auto mine   = ipc::figure_series(*copy.figure);
        const auto theirs = ipc::figure_series(*model.live_figure(figure));
        ASSERT_EQ(mine.size(), theirs.size());
        for (size_t i = 0; i < mine.size(); ++i)
        {
            EXPECT_EQ(mine[i]->label(), theirs[i]->label()) << i;
            const auto* a = dynamic_cast<const LineSeries*>(mine[i]);
            const auto* b = dynamic_cast<const LineSeries*>(theirs[i]);
            ASSERT_TRUE(a && b) << i;
            EXPECT_EQ(std::vector<float>(a->x_data().begin(), a->x_data().end()),
                      std::vector<float>(b->x_data().begin(), b->x_data().end()))
                << i;
            EXPECT_EQ(std::vector<float>(a->y_data().begin(), a->y_data().end()),
                      std::vector<float>(b->y_data().begin(), b->y_data().end()))
                << i;
        }
    }
};

}   // namespace

TEST(PublishPacer, AFigureSentInTheIntervalWaitsTillItEnds)
{
    PublishPacer            p;
    const Clock::time_point t0{};
    const auto              only = [](uint64_t id) { return std::vector<uint64_t>{id}; };
    p.changed(1, t0);
    EXPECT_EQ(p.due(t0), only(1));   // nothing sent yet: at once
    p.sent(1, t0);
    p.changed(1, t0 + 1ms);   // in the interval: waits
    p.changed(1, t0 + 2ms);
    p.changed(2, t0 + 2ms);
    EXPECT_EQ(p.due(t0 + 2ms), only(2));   // figures are paced apart
    p.sent(2, t0 + 2ms);
    EXPECT_EQ(p.waiting(), only(1));
    EXPECT_TRUE(p.due(t0 + 15ms).empty());
    ASSERT_TRUE(p.next_due(t0 + 15ms));
    EXPECT_EQ(*p.next_due(t0 + 15ms), t0 + PublishPacer::INTERVAL);
    EXPECT_EQ(p.due(t0 + PublishPacer::INTERVAL), only(1));
    p.sent(1, t0 + PublishPacer::INTERVAL);
    EXPECT_TRUE(p.waiting().empty());
    EXPECT_FALSE(p.next_due(t0));
    // A change after the interval goes at once again.
    p.changed(1, t0 + 40ms);
    EXPECT_EQ(p.due(t0 + 40ms), only(1));
}

// A frame is new samples, then the limits.  The samples went first and the
// limits an interval later: the curve jumped back and forth.
TEST(PublishPacer, SamplesAndLimitsOfOneFrameGoTogether)
{
    PacedBackend b;
    for (int frame = 1; frame <= 5; ++frame)
    {
        b.t += 33ms;
        const float x = float(frame);
        ASSERT_TRUE(b.set_data(0, {x, 0.f, x + 1.f, 1.f}));
        b.pass(500us);
        ASSERT_TRUE(b.x_limits(x, x + 1.f));
        EXPECT_EQ(b.read_window(), 0) << "half a frame";
        b.pass(PublishPacer::SETTLE);
        EXPECT_EQ(b.read_window(), 2);
        EXPECT_EQ(b.copy.figure->axes().at(0)->x_limits().min, double(x));
        b.expect_level();
    }
}

// The same without a pause between the frames, limits first.
TEST(PublishPacer, AWindowGetsWholeFramesOfAClientThatDoesNotPause)
{
    PacedBackend b;
    int          updates = 0;
    for (int frame = 1; frame <= 200; ++frame)
    {
        const float x = float(frame);
        ASSERT_TRUE(b.x_limits(x, x + 1.f));
        b.pass(500us);
        ASSERT_TRUE(b.set_data(0, {x, 0.f, x + 1.f, 1.f}));
        b.pass(500us);
        if (b.read_window() == 0)
            continue;
        ++updates;
        const auto* line =
            dynamic_cast<const LineSeries*>(ipc::figure_series(*b.copy.figure).at(0));
        ASSERT_EQ(b.copy.figure->axes().at(0)->x_limits().min, double(line->x_data()[0])) << frame;
    }
    EXPECT_GE(updates, 9);   // 200 ms
    EXPECT_LE(updates, 13);
}

// clear(), then imshow(): the plot was empty in between.
TEST(PublishPacer, AReplacedSeriesIsNeverGone)
{
    PacedBackend b;
    for (int frame = 0; frame < 5; ++frame)
    {
        b.t += 33ms;
        for (uint32_t s = 3; s-- > 0;)
            ASSERT_TRUE(b.remove_series(s));
        b.pass(40ms);   // the client computes the next picture
        for (uint32_t s = 0; s < 3; ++s)
        {
            ASSERT_TRUE(b.add_series("new"));
            b.pass(20ms);
            ASSERT_TRUE(b.set_data(s, {0.f, float(frame), 1.f, 2.f}));
            b.pass(1ms);
            EXPECT_EQ(b.read_window(), 0);
        }
        b.pass(PublishPacer::SETTLE);
        EXPECT_GT(b.read_window(), 0);
        b.expect_level();
    }
    // A client that adds without a pause.
    int seen = 0;
    for (int i = 0; i < 1500; ++i)
    {
        ASSERT_TRUE(b.add_series("more"));
        ASSERT_TRUE(b.set_data(3 + i, {0.f, 1.f}));
        b.pass(1ms);
        seen += b.read_window() > 0;
    }
    EXPECT_GE(seen, 1);
    // Removed and nothing after it: the window hears of it all the same.
    b.t += 33ms;
    ASSERT_TRUE(b.remove_series(0));
    EXPECT_GE(daemon::publish_timeout_ms(b.ctx), 100);
    b.pass(PublishPacer::HOLD);
    EXPECT_GT(b.read_window(), 0);
    b.expect_level();
}

// The stall this fixes: changes as fast as the client sends them each sent
// the whole document, and a window drawing a frame filled its socket.  Now
// the first goes at once, the rest in one update when the interval is up.
TEST(PublishPacer, ABurstOfChangesReachesTheWindowAsTwoUpdates)
{
    PacedBackend b;
    for (int i = 0; i < 50; ++i)
        ASSERT_TRUE(b.title("t" + std::to_string(i))) << i;
    EXPECT_EQ(b.read_window(), 1);   // the first change
    EXPECT_EQ(b.window_title(), "t0");
    EXPECT_EQ(b.backend_title(), "t49");   // the reply: applied to the backend's figure

    b.t += PublishPacer::INTERVAL - 1ms;
    daemon::flush_due(b.ctx);
    EXPECT_EQ(b.read_window(), 0);
    EXPECT_GE(daemon::publish_timeout_ms(b.ctx), 1);

    b.t += 1ms;
    EXPECT_EQ(daemon::publish_timeout_ms(b.ctx), 0);
    daemon::flush_due(b.ctx);
    EXPECT_EQ(b.read_window(), 1);   // the other 49, as one document
    EXPECT_EQ(b.window_title(), "t49");
    b.expect_level();
    EXPECT_EQ(daemon::publish_timeout_ms(b.ctx), -1);
}

// Structure changes and samples that wait add up: the window gets one
// document with the index map from what it has, then the samples.
TEST(PublishPacer, AddRemoveAddAndAppendsBeforeOneSend)
{
    PacedBackend b;
    ASSERT_TRUE(b.title("first"));
    b.pass(PublishPacer::SETTLE);   // sent: what follows waits
    ASSERT_EQ(b.read_window(), 1);

    auto append = [&](uint32_t index, std::vector<float> xy)
    {
        ipc::ReqAppendDataPayload p;
        p.figure_id    = b.figure;
        p.series_index = index;
        p.data.assign(xy.begin(), xy.end());
        EXPECT_TRUE(b.request(ipc::MessageType::REQ_APPEND_DATA,
                              ipc::encode_req_append_data(p),
                              daemon::handle_req_append_data));
    };

    append(1, {2.f, 5.f});            // s1, before the structure changes
    EXPECT_TRUE(b.add_series("c"));   // index 3
    EXPECT_TRUE(b.set_data(3, {0.f, 7.f, 1.f, 8.f}));
    EXPECT_TRUE(b.remove_series(0));   // s0: s1 is now 0, c is 2
    EXPECT_TRUE(b.add_series("d"));    // index 3
    EXPECT_TRUE(b.set_data(3, {0.f, 9.f}));
    append(0, {3.f, 6.f});           // s1 again: both appends add up
    append(2, {2.f, 9.f});           // c, new since the last send
    EXPECT_EQ(b.read_window(), 0);   // all of it waits

    b.t += PublishPacer::INTERVAL;
    daemon::flush_due(b.ctx);
    EXPECT_GE(b.read_window(), 2);    // the document, then samples
    EXPECT_EQ(b.copy.documents, 3);   // REQ_SHOW's, the title's, this one
    b.expect_level();
}

// A window that does not read: replies do not wait for it, its socket full
// holds a due update back (without blocking, however long it takes), and once
// it reads the update goes.
TEST(PublishPacer, AWindowThatDoesNotReadHoldsNoClientUp)
{
#ifndef __linux__
    GTEST_SKIP() << "fills the window's socket by its send buffer, as Linux counts it "
                    "(macOS counts the peer's receive buffer)";
#else
    PacedBackend b;
    int          small = 4096;
    ASSERT_EQ(::setsockopt(b.window_fd, SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)), 0);
    for (int i = 0; i < 200; ++i)
        ASSERT_TRUE(b.title("t" + std::to_string(i))) << i;

    // Fill what is left of the window's socket.
    std::vector<uint8_t> junk(1024, 0);
    size_t               filled = 0;
    for (;;)
    {
        const ssize_t n = ::send(b.window_fd, junk.data(), junk.size(), MSG_DONTWAIT);
        if (n <= 0)
            break;
        filled += static_cast<size_t>(n);
    }
    b.t += PublishPacer::INTERVAL;
    daemon::flush_due(b.ctx);   // due, but the window cannot take it
    EXPECT_EQ(b.pacer.waiting(), std::vector<uint64_t>{b.figure});
    EXPECT_EQ(daemon::publish_timeout_ms(b.ctx), -1) << "the loop waits for the socket";
    EXPECT_TRUE(daemon::waits_to_send(b.ctx, b.clients[1]));
    EXPECT_FALSE(daemon::waits_to_send(b.ctx, b.clients[0]));
    b.t += 1h;
    daemon::flush_due(b.ctx);
    EXPECT_EQ(b.pacer.waiting(), std::vector<uint64_t>{b.figure});

    // The window reads: the first title, then the junk.
    auto first = b.window->recv();
    ASSERT_TRUE(first);
    b.copy.feed(*first);
    std::vector<uint8_t> sink(filled);
    ASSERT_EQ(::recv(b.window->fd(), sink.data(), filled, MSG_WAITALL),
              static_cast<ssize_t>(filled));
    EXPECT_EQ(b.window_title(), "t0");

    daemon::flush_due(b.ctx);
    EXPECT_TRUE(b.pacer.waiting().empty());
    EXPECT_EQ(b.read_window(), 1);
    EXPECT_EQ(b.window_title(), "t199");
    b.expect_level();
#endif
}

// A window's change sends what waits first, so the windows get both in the
// model's order; a heartbeat or a poll of the snapshot sends nothing.
TEST(PublishPacer, AWindowsChangeSendsWhatWaitsFirst)
{
    PacedBackend b;
    ASSERT_TRUE(b.title("a"));
    ASSERT_TRUE(b.title("b"));
    EXPECT_EQ(b.read_window(), 1);
    EXPECT_FALSE(b.pacer.waiting().empty());
    {
        daemon::PublishScope scope(b.ctx, ipc::MessageType::EVT_HEARTBEAT);
    }
    EXPECT_FALSE(b.pacer.waiting().empty());
    const auto apply_ops = [&](uint64_t figure)
    {
        ipc::ReqApplyOpsPayload p;
        p.figure_id = figure;
        ipc::Message m;
        m.header.type = ipc::MessageType::REQ_APPLY_OPS;
        m.payload     = ipc::encode_req_apply_ops(p);
        daemon::PublishScope scope(b.ctx, m.header.type);
        daemon::handle_req_apply_ops(b.ctx, b.clients[1], m);
    };
    // Another figure's does not: it is streamed at its own pace.
    apply_ops(b.model.create_figure("other"));
    EXPECT_FALSE(b.pacer.waiting().empty());
    apply_ops(b.figure);
    EXPECT_TRUE(b.pacer.waiting().empty());
    EXPECT_GE(b.read_window(), 1);
    EXPECT_EQ(b.window_title(), "b");

    // Without a pacer (as before) every change goes at once.
    b.ctx.pacer = nullptr;
    ASSERT_TRUE(b.title("c"));
    ASSERT_TRUE(b.title("d"));
    EXPECT_EQ(b.read_window(), 2);
    EXPECT_EQ(b.window_title(), "d");
}

// A series update larger than the socket takes: the request is answered while
// the window has read nothing, and later changes add nothing to what it has to
// read but one update with the newest state.
TEST(PublishPacer, ABusyWindowGetsTheNewestStateNotEveryChange)
{
    PacedBackend b;
    auto         set_data = [&](float value)
    {
        ipc::ReqSetSamplesPayload p;
        p.figure_id    = b.figure;
        p.series_index = 0;
        p.samples      = samples_of<spectra::LineSeries>(
            [value](auto& s)
            {
                const std::vector<float> v(1'000'000, value);
                s.set_x(v);
                s.set_y(v);
            });
        return b.request(ipc::MessageType::REQ_SET_SAMPLES,
                         ipc::encode_req_set_samples(p),
                         daemon::handle_req_set_samples);
    };
    ASSERT_TRUE(set_data(0.f));
    b.pass(PublishPacer::SETTLE);
    const size_t unsent = b.clients[1].conn->unsent();
    ASSERT_GT(unsent, size_t{1} << 20) << "the test needs an update that does not fit";
    for (int i = 1; i <= 5; ++i)
    {
        b.t += 1s;
        ASSERT_TRUE(set_data(float(i))) << i;
        daemon::flush_due(b.ctx);
    }
    EXPECT_EQ(b.clients[1].conn->unsent(), unsent);
    b.t += PublishPacer::SETTLE;

    // The window reads what it was sent, then the newest state.
    std::atomic<bool> stop{false};
    std::thread       window(
        [&]
        {
            while (!stop)
                if (b.read_window_only() == 0)
                    std::this_thread::sleep_for(1ms);
        });
    const auto end = std::chrono::steady_clock::now() + 20s;
    while ((!b.pacer.waiting().empty() || b.clients[1].conn->unsent() > 0)
           && std::chrono::steady_clock::now() < end)
    {
        b.clients[1].conn->flush();
        daemon::flush_due(b.ctx);
        std::this_thread::sleep_for(1ms);
    }
    std::this_thread::sleep_for(50ms);
    stop = true;
    window.join();
    b.read_window();
    EXPECT_EQ(b.copy.samples, 2);
    b.expect_level();
}

// A 3D trajectory, and a scatter with a rolling window, sent every point again
// for each point that was added.
TEST(PublishPacer, OnlyTheNewPointsAreSent)
{
    PacedBackend   b;
    const uint32_t box  = b.model.add_axes(b.figure, 0.0, 1.0, 0.0, 1.0, true);
    const auto     last = [](const Figure& f)
    { return doc::encode_samples(*ipc::figure_series(f).back()); };
    uint32_t   index  = 0;
    const auto append = [&](size_t dims, size_t points, uint32_t max_points)
    {
        ipc::ReqAppendDataPayload p;
        p.figure_id    = b.figure;
        p.series_index = index;
        p.max_points   = max_points;
        for (size_t i = 0; i < points * dims; ++i)
            p.data.push_back(double(i % 97));
        ASSERT_TRUE(b.request(ipc::MessageType::REQ_APPEND_DATA,
                              ipc::encode_req_append_data(p),
                              daemon::handle_req_append_data));
    };
    for (const std::string type : {"line", "scatter", "line3d", "scatter3d"})
    {
        SCOPED_TRACE(type);
        const size_t dims = type.ends_with("3d") ? 3 : 2;
        b.model.add_series_with_diff(b.figure, "s", type, dims == 3 ? box : 0, index);
        append(dims, 20'000, 20'000);
        b.pass(1s);
        b.read_window();
        EXPECT_EQ(last(*b.copy.figure), last(*b.model.live_figure(b.figure)));

        size_t bytes = 0;
        for (int i = 0; i < 5; ++i)
        {
            append(dims, 1, 20'000);
            b.pass(1s);
            while (readable(b.window->fd()))
            {
                auto m = b.window->recv();
                ASSERT_TRUE(m);
                bytes += m->payload.size();
                b.copy.feed(*m);
            }
        }
        EXPECT_GT(bytes, 0u);
        EXPECT_LT(bytes, 5'000u);
        EXPECT_EQ(last(*b.copy.figure), last(*b.model.live_figure(b.figure)));

        // The window's copy to build the figure from is the same, and as short.
        const auto again = ipc::build_figure(b.copy.cache);
        ASSERT_TRUE(again);
        EXPECT_EQ(last(*again), last(*b.model.live_figure(b.figure)));

        // Fewer, then all again, before the window hears of either.
        append(dims, 1, 10);
        append(dims, 5, 0);
        b.pass(1s);
        b.read_window();
        EXPECT_EQ(last(*b.copy.figure), last(*b.model.live_figure(b.figure)));
    }
}
