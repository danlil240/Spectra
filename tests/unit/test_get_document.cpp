// A client asks the backend for one figure's document (REQ_GET_DOCUMENT): the
// codec round-trips the request and the answer, the handler answers
// RESP_DOCUMENT with the document and, when asked, the samples, 404 for an
// unknown figure and 400 for a bad payload, and reading a figure leaves what
// the windows were sent alone.  The handler runs here as the backend runs it,
// on a DaemonContext, with the client on a socket pair: no window and no
// backend process.

#include <gtest/gtest.h>

#include <atomic>
#include <functional>
#include <memory>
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
#include "daemon/python_message_handler.hpp"
#include "daemon/session_graph.hpp"
#include "daemon/topic_message_handler.hpp"
#include "daemon/topic_registry.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/transport.hpp"
#include "model_edits.hpp"

using namespace spectra;

namespace
{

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

struct FakeBackend
{
    daemon::SessionGraph            graph;
    daemon::FigureStore             model;
    daemon::WindowFeed              feed{model};
    daemon::ProcessManager          processes;
    std::vector<daemon::ClientSlot> clients;
    std::atomic<bool>               running{true};
    daemon::TopicRegistry           topics;
    daemon::DaemonContext
        ctx{graph, model, feed, processes, clients, running, topics, false, nullptr, {}, nullptr};

    // The Python client's end; the backend's end is clients[0].
    std::unique_ptr<ipc::Connection> python;
    ipc::RequestId                   next_request = 0;

    uint64_t app_figure     = 0;   // drawn by its app
    uint64_t backend_figure = 0;   // made by a client

    FakeBackend()
    {
        int fds[2] = {-1, -1};
        EXPECT_TRUE(roomy_socketpair(fds));
        python = std::make_unique<ipc::Connection>(fds[1]);
        daemon::ClientSlot slot;
        slot.conn           = std::make_unique<ipc::Connection>(fds[0]);
        slot.handshake_done = true;
        slot.client_type    = daemon::ClientType::PYTHON;
        clients.push_back(std::move(slot));

        // An app's figure, as the backend takes one: the snapshot names it with
        // a stub, then its document fills it.
        Figure app;
        app.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        ipc::StateSnapshotPayload snap;
        snap.figures.emplace_back();
        const auto ids = model.load_snapshot(snap);
        EXPECT_EQ(ids.size(), 1u);
        if (ids.empty())
            return;
        app_figure = ids[0];
        auto doc   = ipc::capture_figure_document(app, app_figure);
        EXPECT_TRUE(doc && model.attach_document(app_figure, *doc));
        graph.register_figure(app_figure, "app");

        backend_figure = model.create_figure("client");
        model.add_axes(backend_figure);
        uint32_t s = 0;
        model.add_series_with_diff(backend_figure, "line", "line", 0, s);
        graph.register_figure(backend_figure, "client");
    }

    ipc::Message request(ipc::MessageType type, std::vector<uint8_t> payload)
    {
        ipc::Message m;
        m.header.type        = type;
        m.header.request_id  = ++next_request;
        m.header.payload_len = static_cast<uint32_t>(payload.size());
        m.payload            = std::move(payload);
        return m;
    }

    // The backend's answer to the last request: 0 for RESP_OK, else the error code.
    uint32_t answer(std::string* why = nullptr)
    {
        auto m = python->recv();
        EXPECT_TRUE(m);
        if (!m)
            return 0;
        EXPECT_EQ(m->header.request_id, next_request);
        if (m->header.type == ipc::MessageType::RESP_OK)
            return 0;
        EXPECT_EQ(m->header.type, ipc::MessageType::RESP_ERR);
        const auto err = ipc::decode_resp_err(m->payload);
        EXPECT_TRUE(err);
        if (!err)
            return 0;
        if (why)
            *why = err->message;
        return err->code;
    }

    // The next message the backend sent, whatever its type: for a test that
    // checks a RESP_DOCUMENT payload (answer() only reads OK / ERR).
    std::optional<ipc::Message> next_message() { return python->recv(); }
};

constexpr uint64_t NO_FIGURE = 987654321;

// A REQ_GET_DOCUMENT for figure @p figure_id, @p samples included.
std::vector<uint8_t> get_document_req(uint64_t figure_id, bool samples)
{
    ipc::ReqGetDocumentPayload p;
    p.figure_id = figure_id;
    p.samples   = samples;
    return ipc::encode_req_get_document(p);
}

}   // namespace

// The request and the answer round-trip through the codec, field for field.
TEST(GetDocument, CodecRoundTrips)
{
    ipc::ReqGetDocumentPayload req;
    req.figure_id       = 42;
    req.samples         = true;
    const auto req_back = ipc::decode_req_get_document(ipc::encode_req_get_document(req));
    ASSERT_TRUE(req_back);
    EXPECT_EQ(req_back->figure_id, 42u);
    EXPECT_TRUE(req_back->samples);

    ipc::StateSamplesPayload s1;
    s1.figure_id    = 7;
    s1.series_index = 0;
    s1.append       = false;
    s1.keep_points  = 0;
    s1.data         = {9, 8, 7, 6};
    ipc::StateSamplesPayload s2;
    s2.figure_id    = 7;
    s2.series_index = 3;
    s2.append       = true;
    s2.keep_points  = 5;
    s2.data         = {4, 5};
    ipc::RespDocumentPayload resp;
    resp.figure_id    = 7;
    resp.doc          = {1, 2, 3};
    resp.samples      = {s1, s2};
    resp.window_group = 4;
    resp.live_fps     = 30.0f;

    const auto resp_back = ipc::decode_resp_document(ipc::encode_resp_document(resp));
    ASSERT_TRUE(resp_back);
    EXPECT_EQ(resp_back->figure_id, 7u);
    EXPECT_EQ(resp_back->doc, resp.doc);
    EXPECT_EQ(resp_back->window_group, 4u);
    EXPECT_EQ(resp_back->live_fps, 30.0f);
    ASSERT_EQ(resp_back->samples.size(), 2u);
    EXPECT_EQ(resp_back->samples[0].figure_id, 7u);
    EXPECT_EQ(resp_back->samples[0].series_index, 0u);
    EXPECT_FALSE(resp_back->samples[0].append);
    EXPECT_EQ(resp_back->samples[0].keep_points, 0u);
    EXPECT_EQ(resp_back->samples[0].data, s1.data);
    EXPECT_EQ(resp_back->samples[1].figure_id, 7u);
    EXPECT_EQ(resp_back->samples[1].series_index, 3u);
    EXPECT_TRUE(resp_back->samples[1].append);
    EXPECT_EQ(resp_back->samples[1].keep_points, 5u);
    EXPECT_EQ(resp_back->samples[1].data, s2.data);

    const std::vector<uint8_t> garbage{0xDE, 0xAD, 0xBE, 0xEF, 0xC0, 0xFF};
    EXPECT_FALSE(ipc::decode_req_get_document(garbage));
    EXPECT_FALSE(ipc::decode_resp_document(garbage));
}

// Without samples the answer is the document alone, and it builds a figure.
TEST(GetDocument, TheDocWithoutSamples)
{
    FakeBackend b;
    // The figure has data; the answer must still leave the samples out.
    b.model.set_series_points(b.backend_figure, 0, {0.f, 1.f, 1.f, 2.f});

    daemon::handle_req_get_document(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_GET_DOCUMENT, get_document_req(b.backend_figure, false)));

    auto m = b.next_message();
    ASSERT_TRUE(m);
    EXPECT_EQ(m->header.request_id, b.next_request);
    EXPECT_EQ(m->header.type, ipc::MessageType::RESP_DOCUMENT);
    const auto resp = ipc::decode_resp_document(m->payload);
    ASSERT_TRUE(resp);
    EXPECT_EQ(resp->figure_id, b.backend_figure);
    EXPECT_TRUE(resp->samples.empty());

    const auto want = b.model.document(b.backend_figure, false);
    ASSERT_TRUE(want);
    EXPECT_EQ(resp->doc, want->doc);

    ipc::FigureDocument d;
    d.figure_id = b.backend_figure;
    d.doc       = resp->doc;
    EXPECT_NE(ipc::build_figure(d), nullptr);
}

// With samples the answer carries them, and the document plus the samples
// build the app's figure back: its line has the 2 points it was drawn with.
TEST(GetDocument, TheDocWithSamples)
{
    FakeBackend b;
    const auto  want = b.model.document(b.app_figure, true);
    ASSERT_TRUE(want);

    daemon::handle_req_get_document(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_GET_DOCUMENT, get_document_req(b.app_figure, true)));

    auto m = b.next_message();
    ASSERT_TRUE(m);
    EXPECT_EQ(m->header.request_id, b.next_request);
    EXPECT_EQ(m->header.type, ipc::MessageType::RESP_DOCUMENT);
    const auto resp = ipc::decode_resp_document(m->payload);
    ASSERT_TRUE(resp);
    EXPECT_EQ(resp->figure_id, b.app_figure);
    EXPECT_EQ(resp->doc, want->doc);
    ASSERT_FALSE(resp->samples.empty());
    ASSERT_EQ(resp->samples.size(), want->samples.size());
    for (size_t i = 0; i < resp->samples.size(); ++i)
    {
        EXPECT_EQ(resp->samples[i].figure_id, b.app_figure);
        EXPECT_EQ(resp->samples[i].series_index, want->samples[i].series_index);
        EXPECT_EQ(resp->samples[i].append, want->samples[i].append);
        EXPECT_EQ(resp->samples[i].keep_points, want->samples[i].keep_points);
        EXPECT_EQ(resp->samples[i].data, want->samples[i].data);
    }

    ipc::FigureDocument d;
    d.figure_id = b.app_figure;
    d.doc       = resp->doc;
    for (const auto& s : resp->samples)
    {
        ipc::FigureSamples fs;
        fs.series_index = s.series_index;
        fs.append       = s.append;
        fs.data         = s.data;
        fs.keep_points  = s.keep_points;
        d.samples.push_back(std::move(fs));
    }
    auto fig = ipc::build_figure(d);
    ASSERT_TRUE(fig);
    const auto& axes = fig->axes();
    ASSERT_EQ(axes.size(), 1u);
    ASSERT_TRUE(axes[0]);
    const auto& series = axes[0]->series();
    ASSERT_EQ(series.size(), 1u);
    auto* line = dynamic_cast<LineSeries*>(series[0].get());
    ASSERT_TRUE(line);
    EXPECT_EQ(line->point_count(), 2u);
}

// An unknown figure is 404 with or without samples; a bad payload is 400.
TEST(GetDocument, UnknownFigureAndBadPayload)
{
    FakeBackend b;
    for (const bool samples : {false, true})
    {
        daemon::handle_req_get_document(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_GET_DOCUMENT, get_document_req(NO_FIGURE, samples)));
        EXPECT_EQ(b.answer(), 404u);
    }
    daemon::handle_req_get_document(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_GET_DOCUMENT,
                  std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF, 0xC0, 0xFF}));
    EXPECT_EQ(b.answer(), 400u);
}

// A client reading a figure does not record it as sent to the windows: the
// change a request made still reaches them as a properties document.
TEST(GetDocument, AReadLeavesWhatTheWindowsWereSentAlone)
{
    FakeBackend b;
    // The windows have the figure as it is now.
    ASSERT_EQ(b.feed.documents({b.backend_figure}).size(), 1u);
    ASSERT_TRUE(test::set_axis_xlabel(b.model, b.backend_figure, 0, "x"));
    EXPECT_TRUE(b.model.document(b.backend_figure, true));

    ipc::StateDiffPayload rest;
    const uint64_t        changed[] = {b.backend_figure};
    const auto updates = b.feed.window_updates({}, 1, rest, [](uint64_t) { return true; }, changed);
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates[0].figure_id, b.backend_figure);
    EXPECT_TRUE(updates[0].properties_first);
    ASSERT_EQ(updates[0].messages.size(), 1u);
    EXPECT_EQ(updates[0].messages[0].header.type, ipc::MessageType::STATE_DOCUMENT);
    EXPECT_TRUE(rest.ops.empty());
}
