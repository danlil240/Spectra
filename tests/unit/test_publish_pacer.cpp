// A client's changes reach the windows paced (PublishPacer): a figure sent
// in the last interval waits, and what changes meanwhile goes in one update
// that brings a window's copy level with the backend's figure.  The handlers
// run on a DaemonContext as in the backend, with the client and a window on
// socket pairs and the pacer on a clock the test moves.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <poll.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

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

using namespace spectra;
using namespace std::chrono_literals;
using daemon::PublishPacer;
using spectra::test::samples_of;

namespace
{

using Clock = PublishPacer::Clock;

// A socket pair for a backend end (fds[0]) and a peer this one thread reads
// later: buffers large enough for the documents a test sends before it reads
// (macOS starts at 8 KB), and a send timeout, so a send that would block
// fails the test instead of hanging it.
bool roomy_socketpair(int fds[2])
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return false;
    const int big = 1 << 20;
    for (int i = 0; i < 2; ++i)
    {
        ::setsockopt(fds[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
        ::setsockopt(fds[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
    }
    timeval limit{10, 0};
    return ::setsockopt(fds[0], SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) == 0;
}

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
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, 0) == 1 && (p.revents & POLLIN) != 0;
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
        slot.conn           = std::make_unique<ipc::Connection>(fds[0]);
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

    // Every message waiting for the window, fed to its copy; how many.
    int read_window()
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
    EXPECT_TRUE(p.admit(1, t0));          // nothing sent yet: at once
    EXPECT_FALSE(p.admit(1, t0 + 1ms));   // in the interval: waits
    EXPECT_FALSE(p.admit(1, t0 + 2ms));
    EXPECT_TRUE(p.admit(2, t0 + 2ms));   // figures are paced apart
    EXPECT_EQ(p.waiting(), std::vector<uint64_t>{1});
    EXPECT_TRUE(p.due(t0 + 15ms).empty());
    ASSERT_TRUE(p.next_due());
    EXPECT_EQ(*p.next_due(), t0 + PublishPacer::INTERVAL);
    const auto due = p.due(t0 + PublishPacer::INTERVAL);
    ASSERT_EQ(due.size(), 1u);
    EXPECT_EQ(due[0].id, 1u);
    EXPECT_FALSE(due[0].forced);
    p.sent(1, t0 + PublishPacer::INTERVAL);
    EXPECT_TRUE(p.waiting().empty());
    EXPECT_FALSE(p.next_due());
    // A change after the interval goes at once again.
    EXPECT_TRUE(p.admit(1, t0 + 40ms));
}

TEST(PublishPacer, AWaitingFigureIsForcedAtTheCap)
{
    PublishPacer            p;
    const Clock::time_point t0{};
    EXPECT_TRUE(p.admit(7, t0));
    EXPECT_FALSE(p.admit(7, t0 + 5ms));   // waits from t0 + 5 ms
    ASSERT_TRUE(p.next_cap());
    EXPECT_EQ(*p.next_cap(), t0 + 5ms + PublishPacer::CAP);
    // Due after the interval but not forced: a busy window may hold it ...
    ASSERT_EQ(p.due(t0 + 100ms).size(), 1u);
    EXPECT_FALSE(p.due(t0 + 100ms)[0].forced);
    // ... until the cap.
    ASSERT_EQ(p.due(t0 + 5ms + PublishPacer::CAP).size(), 1u);
    EXPECT_TRUE(p.due(t0 + 5ms + PublishPacer::CAP)[0].forced);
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
    ASSERT_TRUE(b.title("first"));   // sent at once: what follows waits
    ASSERT_EQ(b.read_window(), 1);

    auto add = [&](const std::string& label)
    {
        ipc::ReqAddSeriesPayload p;
        p.figure_id   = b.figure;
        p.series_type = "line";
        p.label       = label;
        EXPECT_TRUE(b.request(ipc::MessageType::REQ_ADD_SERIES,
                              ipc::encode_req_add_series(p),
                              daemon::handle_req_add_series));
    };
    auto set_data = [&](uint32_t index, std::vector<float> xy)
    {
        const auto buf = samples_of<spectra::LineSeries>(
            [xy](auto& s)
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
        ipc::ReqSetSamplesPayload p;
        p.figure_id    = b.figure;
        p.series_index = index;
        p.samples      = buf;
        EXPECT_TRUE(b.request(ipc::MessageType::REQ_SET_SAMPLES,
                              ipc::encode_req_set_samples(p),
                              daemon::handle_req_set_samples));
    };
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

    append(1, {2.f, 5.f});   // s1, before the structure changes
    add("c");                // index 3
    set_data(3, {0.f, 7.f, 1.f, 8.f});
    {
        ipc::ReqRemoveSeriesPayload p;
        p.figure_id    = b.figure;
        p.series_index = 0;   // s0: s1 is now 0, c is 2
        EXPECT_TRUE(b.request(ipc::MessageType::REQ_REMOVE_SERIES,
                              ipc::encode_req_remove_series(p),
                              daemon::handle_req_remove_series));
    }
    add("d");   // index 3
    set_data(3, {0.f, 9.f});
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
// holds a due update back (without blocking), and once it reads the update
// goes.  On the code before the pacer the second request blocked.
TEST(PublishPacer, AWindowThatDoesNotReadHoldsNoClientUp)
{
#ifndef __linux__
    GTEST_SKIP() << "fills the window's socket by its send buffer, as Linux counts it "
                    "(macOS counts the peer's receive buffer)";
#endif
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
    EXPECT_EQ(daemon::publish_timeout_ms(b.ctx), 2);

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
}

// Any message other than a client's change sends what waits first, so a
// window's change, a show or a snapshot keeps its order with it.
TEST(PublishPacer, AnyOtherMessageSendsWhatWaitsFirst)
{
    PacedBackend b;
    ASSERT_TRUE(b.title("a"));
    ASSERT_TRUE(b.title("b"));
    EXPECT_EQ(b.read_window(), 1);
    EXPECT_FALSE(b.pacer.waiting().empty());
    {
        daemon::PublishScope scope(b.ctx, ipc::MessageType::REQ_SHOW);
    }
    EXPECT_TRUE(b.pacer.waiting().empty());
    EXPECT_EQ(b.read_window(), 1);
    EXPECT_EQ(b.window_title(), "b");

    // Without a pacer (as before) every change goes at once.
    b.ctx.pacer = nullptr;
    ASSERT_TRUE(b.title("c"));
    ASSERT_TRUE(b.title("d"));
    EXPECT_EQ(b.read_window(), 2);
    EXPECT_EQ(b.window_title(), "d");
}
