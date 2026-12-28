// The backend's handlers refuse a request that names a figure an app draws
// (403) or no figure at all (404), with a reason, and change nothing.  The
// handlers run here as the backend runs them, on a DaemonContext, with the
// clients on socket pairs: no window and no backend process.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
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
#include "support/series_samples.hpp"
#include "sockets.hpp"

using namespace spectra;
using spectra::test::roomy_socketpair;

namespace
{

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

        // An app's figure, as the backend takes one: its snapshot, then its document.
        Figure app;
        app.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        ipc::StateSnapshotPayload snap;
        ipc::SnapshotFigureState  sf;
        snap.figures.push_back(sf);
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

    std::vector<uint8_t> document(uint64_t id)
    {
        const auto docs = feed.documents({id});
        return docs.empty() ? std::vector<uint8_t>{} : docs[0].doc;
    }
};

constexpr uint64_t NO_FIGURE = 987654321;

// A REQ_SET_PROPERTIES change: the title of axes @p axes.
ipc::PropertyChange axes_title(uint64_t figure_id, const std::string& text, uint32_t axes = 0)
{
    doc::fb::AxesStateT st;
    st.title = text;
    ipc::PropertyChange c;
    c.figure_id = figure_id;
    c.node      = ipc::PropertyNode::Axes;
    c.index     = axes;
    c.props     = {static_cast<uint16_t>(doc::AxesProp::Title)};
    c.state     = doc::encode(st);
    return c;
}

// REQ_ADD_ANNOTATION: "note" at (1, 2) on axes @p axes.
ipc::ReqAddAnnotationPayload note(uint64_t figure_id, uint32_t axes = 0)
{
    doc::fb::AnnotationStateT st;
    st.x    = 1.0f;
    st.y    = 2.0f;
    st.text = "note";
    ipc::ReqAddAnnotationPayload p;
    p.figure_id  = figure_id;
    p.axes_index = axes;
    p.props      = {static_cast<uint16_t>(doc::AnnotationProp::X),
                    static_cast<uint16_t>(doc::AnnotationProp::Y),
                    static_cast<uint16_t>(doc::AnnotationProp::Text)};
    p.state      = doc::encode(st);
    return p;
}

std::string axes_title_of(daemon::FigureStore& model, uint64_t figure_id)
{
    const Figure* fig = model.live_figure(figure_id);
    return fig && !fig->axes().empty() && fig->axes()[0] ? fig->axes()[0]->get_title() : "";
}

// A line series' samples: two points.
std::vector<uint8_t> line_samples()
{
    return spectra::test::samples_of<spectra::LineSeries>(
        [](auto& s)
        {
            const std::vector<float> x{0.f, 1.f}, y{1.f, 2.f};
            s.set_x(x);
            s.set_y(y);
        });
}

}   // namespace

// Each kind of change a client asks for: refused for an app's figure (403) and
// for an unknown one (404), with the reason, and the app's figure unchanged.
TEST(DaemonRefusals, AnAppsFigureAndAnUnknownOne)
{
    FakeBackend b;
    const auto  before = b.document(b.app_figure);
    ASSERT_FALSE(before.empty());

    using Handler =
        daemon::HandleResult (*)(daemon::DaemonContext&, daemon::ClientSlot&, const ipc::Message&);
    struct Case
    {
        const char*                                   what;
        ipc::MessageType                              type;
        Handler                                       handler;
        std::function<std::vector<uint8_t>(uint64_t)> payload;
    };
    const std::vector<Case> cases{
        {"REQ_SET_PROPERTIES",
         ipc::MessageType::REQ_SET_PROPERTIES,
         daemon::handle_req_set_properties,
         [](uint64_t id)
         {
             ipc::ReqSetPropertiesPayload p;
             p.changes.push_back(axes_title(id, "x"));
             return ipc::encode_req_set_properties(p);
         }},
        {"REQ_ADD_SERIES",
         ipc::MessageType::REQ_ADD_SERIES,
         daemon::handle_req_add_series,
         [](uint64_t id)
         {
             ipc::ReqAddSeriesPayload p;
             p.figure_id   = id;
             p.series_type = "line";
             return ipc::encode_req_add_series(p);
         }},
        {"REQ_CREATE_AXES",
         ipc::MessageType::REQ_CREATE_AXES,
         daemon::handle_req_create_axes,
         [](uint64_t id)
         {
             ipc::ReqCreateAxesPayload p;
             p.figure_id  = id;
             p.grid_rows  = 1;
             p.grid_cols  = 2;
             p.grid_index = 2;
             return ipc::encode_req_create_axes(p);
         }},
        {"REQ_APPEND_DATA",
         ipc::MessageType::REQ_APPEND_DATA,
         daemon::handle_req_append_data,
         [](uint64_t id)
         {
             ipc::ReqAppendDataPayload p;
             p.figure_id = id;
             p.data      = {2.f, 3.f};
             return ipc::encode_req_append_data(p);
         }},
        {"REQ_SUBSCRIBE_TOPIC",
         ipc::MessageType::REQ_SUBSCRIBE_TOPIC,
         daemon::handle_req_subscribe_topic,
         [](uint64_t id)
         {
             ipc::ReqSubscribeTopicPayload p;
             p.name      = "sensor/x";
             p.figure_id = id;
             return ipc::encode_req_subscribe_topic(p);
         }},
        {"REQ_SET_COLOR_VALUES",
         ipc::MessageType::REQ_SET_COLOR_VALUES,
         daemon::handle_req_set_color_values,
         [](uint64_t id)
         {
             ipc::ReqSetColorValuesPayload p;
             p.figure_id = id;
             p.values    = {0.f, 1.f};
             return ipc::encode_req_set_color_values(p);
         }},
        {"REQ_SET_SAMPLES",
         ipc::MessageType::REQ_SET_SAMPLES,
         daemon::handle_req_set_samples,
         [](uint64_t id)
         {
             ipc::ReqSetSamplesPayload p;
             p.figure_id    = id;
             p.series_index = 0;
             p.samples      = line_samples();
             return ipc::encode_req_set_samples(p);
         }},
        {"REQ_APPLY_STYLE",
         ipc::MessageType::REQ_APPLY_STYLE,
         daemon::handle_req_apply_style,
         [](uint64_t id)
         {
             ipc::ReqApplyStylePayload p;
             p.figure_id = id;
             p.style     = "paper";
             return ipc::encode_req_apply_style(p);
         }},
        {"REQ_ADD_ANNOTATION",
         ipc::MessageType::REQ_ADD_ANNOTATION,
         daemon::handle_req_add_annotation,
         [](uint64_t id) { return ipc::encode_req_add_annotation(note(id)); }},
        {"REQ_CLEAR_ANNOTATIONS",
         ipc::MessageType::REQ_CLEAR_ANNOTATIONS,
         daemon::handle_req_clear_annotations,
         [](uint64_t id)
         {
             ipc::ReqClearAnnotationsPayload p;
             p.figure_id = id;
             return ipc::encode_req_clear_annotations(p);
         }},
        {"REQ_ADD_KNOB",
         ipc::MessageType::REQ_ADD_KNOB,
         daemon::handle_req_add_knob,
         [](uint64_t id)
         {
             ipc::ReqAddKnobPayload p;
             p.figure_id = id;
             p.name      = "gain";
             p.value     = 0.5f;
             return ipc::encode_req_add_knob(p);
         }},
    };

    for (const auto& c : cases)
    {
        std::string why;
        c.handler(b.ctx, b.clients[0], b.request(c.type, c.payload(b.app_figure)));
        EXPECT_EQ(b.answer(&why), 403u) << c.what;
        EXPECT_NE(why.find("drawn by the app"), std::string::npos) << c.what << ": " << why;

        why.clear();
        c.handler(b.ctx, b.clients[0], b.request(c.type, c.payload(NO_FIGURE)));
        EXPECT_EQ(b.answer(&why), 404u) << c.what;
        EXPECT_NE(why.find("not found"), std::string::npos) << c.what << ": " << why;
    }
    EXPECT_EQ(b.document(b.app_figure), before) << "a refused request changed the app's figure";

    // The same requests on the client's own figure are applied: the refusals
    // above are the handlers' own.
    const auto                   own = b.document(b.backend_figure);
    ipc::ReqSetPropertiesPayload p;
    p.changes.push_back(axes_title(b.backend_figure, "applied"));
    daemon::handle_req_set_properties(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_SET_PROPERTIES, ipc::encode_req_set_properties(p)));
    EXPECT_EQ(b.answer(), 0u);
    EXPECT_NE(b.document(b.backend_figure), own);
}

// REQ_ADD_ANNOTATION adds the annotation whole or not at all: a state that
// does not apply (a series' table, a property an annotation lacks) or a 3D
// or missing axes adds nothing.
TEST(DaemonRefusals, AnAnnotationIsAddedWholeOrNotAtAll)
{
    FakeBackend b;
    auto        add = [&](const ipc::ReqAddAnnotationPayload& p)
    {
        daemon::handle_req_add_annotation(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_ADD_ANNOTATION, ipc::encode_req_add_annotation(p)));
        std::string why;
        const auto  code = b.answer(&why);
        return std::make_pair(code, why);
    };

    auto bad      = note(b.backend_figure);
    bad.props     = {static_cast<uint16_t>(doc::AnnotationProp::Text), 200};
    auto [c, why] = add(bad);
    EXPECT_EQ(c, 400u);
    EXPECT_NE(why.find("does not verify"), std::string::npos) << why;
    auto no_axes = note(b.backend_figure, 3);
    EXPECT_EQ(add(no_axes).first, 400u);
    EXPECT_EQ(b.model.annotation_count(b.backend_figure, 0), 0u);

    EXPECT_EQ(add(note(b.backend_figure)).first, 0u);
    ASSERT_EQ(b.model.annotation_count(b.backend_figure, 0), 1u);
    const Figure* fig = b.model.live_figure(b.backend_figure);
    ASSERT_TRUE(fig);
    const auto* ax = dynamic_cast<const Axes*>(fig->axes()[0].get());
    ASSERT_TRUE(ax);
    const auto& a = *ax->annotations()[0];
    EXPECT_EQ(a.text(), "note");
    EXPECT_EQ(a.x(), 1.0f);
    EXPECT_EQ(a.y(), 2.0f);
}

// REQ_SET_PROPERTIES with several changes: one to an app's figure refuses
// the whole request, as a batch does.
TEST(DaemonRefusals, PropertyChangesWithAnAppsFigureAreRefusedWhole)
{
    FakeBackend b;
    const auto  app_before     = b.document(b.app_figure);
    const auto  backend_before = b.document(b.backend_figure);

    ipc::ReqSetPropertiesPayload p;
    p.changes = {axes_title(b.backend_figure, "applied?"), axes_title(b.app_figure, "refused")};
    auto send = [&]
    {
        daemon::handle_req_set_properties(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_SET_PROPERTIES, ipc::encode_req_set_properties(p)));
    };
    send();
    std::string why;
    EXPECT_EQ(b.answer(&why), 403u);
    EXPECT_NE(why.find("drawn by the app"), std::string::npos) << why;
    EXPECT_EQ(b.document(b.app_figure), app_before);
    EXPECT_EQ(b.document(b.backend_figure), backend_before);

    p.changes.pop_back();
    send();
    EXPECT_EQ(b.answer(), 0u);
    EXPECT_EQ(axes_title_of(b.model, b.backend_figure), "applied?");
}

// Otherwise the changes apply in order up to the first one refused: the ones
// before it stay, the error names it, and the ones after it are not applied.
TEST(DaemonRefusals, PropertyChangesStopAtTheFirstOneRefused)
{
    FakeBackend                  b;
    ipc::ReqSetPropertiesPayload p;
    p.changes = {axes_title(b.backend_figure, "first"),
                 axes_title(b.backend_figure, "no such axes", 5),
                 axes_title(b.backend_figure, "third")};
    daemon::handle_req_set_properties(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_SET_PROPERTIES, ipc::encode_req_set_properties(p)));
    std::string why;
    EXPECT_EQ(b.answer(&why), 400u);
    EXPECT_NE(why.find("Change 1 of 3"), std::string::npos) << why;
    EXPECT_NE(why.find("no axes 5"), std::string::npos) << why;
    EXPECT_EQ(axes_title_of(b.model, b.backend_figure), "first");

    // An empty request, and a change without properties, are refused.
    for (auto bad :
         {ipc::ReqSetPropertiesPayload{}, ipc::ReqSetPropertiesPayload{{ipc::PropertyChange{}}}})
    {
        daemon::handle_req_set_properties(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_SET_PROPERTIES, ipc::encode_req_set_properties(bad)));
        EXPECT_EQ(b.answer(), 400u);
    }
    EXPECT_EQ(axes_title_of(b.model, b.backend_figure), "first");
}

// A knob added while a window is open reaches it: windows read the knobs only
// from their first snapshot, so one plotted later had no slider.
namespace
{

// Connects a window agent to @p b that shows @p figures; returns its end.
std::unique_ptr<ipc::Connection> open_window(FakeBackend&                 b,
                                             ipc::WindowId&               wid,
                                             const std::vector<uint64_t>& figures)
{
    int fds[2] = {-1, -1};
    EXPECT_TRUE(roomy_socketpair(fds));
    auto               window = std::make_unique<ipc::Connection>(fds[1]);
    daemon::ClientSlot slot;
    slot.conn           = std::make_unique<ipc::Connection>(fds[0]);
    slot.handshake_done = true;
    slot.client_type    = daemon::ClientType::AGENT;
    wid                 = b.graph.add_agent(0, fds[0]);
    slot.window_id      = wid;
    b.clients.push_back(std::move(slot));
    for (uint64_t id : figures)
        EXPECT_TRUE(b.graph.assign_figure(id, wid));
    return window;
}

void destroy_figure(FakeBackend& b, uint64_t id)
{
    ipc::ReqDestroyFigurePayload p;
    p.figure_id = id;
    daemon::handle_req_destroy_figure(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_DESTROY_FIGURE, ipc::encode_req_destroy_figure(p)));
    EXPECT_EQ(b.answer(), 0u);
}

}   // namespace

// A destroyed figure leaves the screen: its window closes when it showed
// nothing else.
TEST(DaemonDestroyFigure, ItsWindowCloses)
{
    FakeBackend   b;
    ipc::WindowId wid    = ipc::INVALID_WINDOW;
    auto          window = open_window(b, wid, {b.backend_figure});
    destroy_figure(b, b.backend_figure);
    EXPECT_FALSE(b.model.has_figure(b.backend_figure));

    b.clients[1].conn.reset();   // end of what the window gets
    auto m = window->recv();
    ASSERT_TRUE(m) << "the window was told nothing";
    EXPECT_EQ(m->header.type, ipc::MessageType::CMD_CLOSE_WINDOW);
}

// The other figures of the window stay.
TEST(DaemonDestroyFigure, AWindowWithOtherFiguresKeepsThem)
{
    FakeBackend   b;
    ipc::WindowId wid    = ipc::INVALID_WINDOW;
    auto          window = open_window(b, wid, {b.backend_figure, b.app_figure});
    destroy_figure(b, b.backend_figure);

    b.clients[1].conn.reset();
    bool assigned = false, snapshot = false;
    while (auto m = window->recv())
    {
        EXPECT_NE(m->header.type, ipc::MessageType::CMD_CLOSE_WINDOW);
        if (m->header.type == ipc::MessageType::CMD_ASSIGN_FIGURES)
        {
            const auto p = ipc::decode_cmd_assign_figures(m->payload);
            ASSERT_TRUE(p);
            EXPECT_EQ(p->figure_ids, std::vector<uint64_t>{b.app_figure});
            EXPECT_EQ(p->active_figure_id, b.app_figure);
            assigned = true;
        }
        if (m->header.type == ipc::MessageType::STATE_SNAPSHOT)
        {
            const auto p = ipc::decode_state_snapshot(m->payload);
            ASSERT_TRUE(p);
            ASSERT_EQ(p->figures.size(), 1u);
            EXPECT_EQ(p->figures[0].figure_id, b.app_figure);
            snapshot = true;
        }
    }
    EXPECT_TRUE(assigned);
    EXPECT_TRUE(snapshot);
}

// Closing the window of a figure that is a tab next to others takes only that
// figure away; the figure stays in the backend.
TEST(DaemonCloseFigure, AWindowWithOtherFiguresKeepsThem)
{
    FakeBackend   b;
    ipc::WindowId wid    = ipc::INVALID_WINDOW;
    auto          window = open_window(b, wid, {b.backend_figure, b.app_figure});
    const auto    close  = [&b](uint64_t id)
    {
        ipc::ReqCloseFigurePayload p;
        p.figure_id = id;
        daemon::handle_req_close_figure(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_CLOSE_FIGURE, ipc::encode_req_close_figure(p)));
    };
    close(b.backend_figure);
    EXPECT_TRUE(b.model.has_figure(b.backend_figure));
    EXPECT_EQ(b.graph.figures_for_window(wid), std::vector<uint64_t>{b.app_figure});
    auto told = b.python->recv();   // the script hears that its figure is in no window
    ASSERT_TRUE(told);
    ASSERT_EQ(told->header.type, ipc::MessageType::EVT_WINDOW_CLOSED);
    EXPECT_EQ(ipc::decode_evt_window_closed(told->payload)->figure_id, b.backend_figure);
    EXPECT_EQ(b.answer(), 0u);

    auto m = window->recv();
    ASSERT_TRUE(m);
    ASSERT_EQ(m->header.type, ipc::MessageType::CMD_ASSIGN_FIGURES);
    EXPECT_EQ(ipc::decode_cmd_assign_figures(m->payload)->figure_ids,
              std::vector<uint64_t>{b.app_figure});

    // The last one closes the window, and the script hears that too.
    close(b.app_figure);
    told = b.python->recv();
    ASSERT_TRUE(told);
    ASSERT_EQ(told->header.type, ipc::MessageType::EVT_WINDOW_CLOSED);
    EXPECT_EQ(ipc::decode_evt_window_closed(told->payload)->figure_id, b.app_figure);
    EXPECT_EQ(b.answer(), 0u);
    b.clients[1].conn.reset();
    bool closed = false;
    while (auto next = window->recv())
        closed = closed || next->header.type == ipc::MessageType::CMD_CLOSE_WINDOW;
    EXPECT_TRUE(closed);
}

// A window whose process has not connected yet closes when it says HELLO.
TEST(DaemonDestroyFigure, AWindowThatIsStillStartingClosesToo)
{
    FakeBackend         b;
    const ipc::WindowId wid = b.graph.add_agent(0, -1);
    ASSERT_TRUE(b.graph.assign_figure(b.backend_figure, wid));
    destroy_figure(b, b.backend_figure);
    EXPECT_EQ(b.ctx.closing_windows.count(wid), 1u);
}

// The client hears at once that its window closed, whatever the window's process
// does: until then an animation of the figure goes on.  The process may not have
// connected yet, or have connected and still be starting.
TEST(DaemonCloseFigure, TheClientHearsItBeforeTheWindowIsGone)
{
    for (const bool connected : {false, true})
    {
        SCOPED_TRACE(connected ? "connected" : "not connected yet");
        FakeBackend                      b;
        std::unique_ptr<ipc::Connection> window;
        ipc::WindowId                    wid = ipc::INVALID_WINDOW;
        if (connected)
            window = open_window(b, wid, {b.backend_figure});
        else
        {
            wid = b.graph.add_agent(0, -1);
            ASSERT_TRUE(b.graph.assign_figure(b.backend_figure, wid));
        }
        ipc::ReqCloseFigurePayload p;
        p.figure_id = b.backend_figure;
        daemon::handle_req_close_figure(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_CLOSE_FIGURE, ipc::encode_req_close_figure(p)));

        auto told = b.python->recv();
        ASSERT_TRUE(told);
        ASSERT_EQ(told->header.type, ipc::MessageType::EVT_WINDOW_CLOSED);
        const auto evt = ipc::decode_evt_window_closed(told->payload);
        EXPECT_EQ(evt->figure_id, b.backend_figure);
        EXPECT_EQ(evt->window_id, wid);
        EXPECT_EQ(b.answer(), 0u);
        EXPECT_TRUE(b.model.has_figure(b.backend_figure));

        // The window itself is told to close, or is when it connects, and its end
        // is no second event.
        if (connected)
            EXPECT_EQ(window->recv()->header.type, ipc::MessageType::CMD_CLOSE_WINDOW);
        else
            EXPECT_EQ(b.ctx.closing_windows.count(wid), 1u);
        EXPECT_TRUE(b.graph.remove_agent(wid).empty());
    }
}

// A figure shown as a tab of another window leaves no empty window behind.
TEST(DaemonShow, TheWindowAFigureMovesFromCloses)
{
    FakeBackend   b;
    ipc::WindowId from = ipc::INVALID_WINDOW, to = ipc::INVALID_WINDOW;
    auto          old_window = open_window(b, from, {b.backend_figure});
    auto          new_window = open_window(b, to, {b.app_figure});
    b.ctx.has_windows        = true;
    const auto show          = [&]
    {
        ipc::ReqShowPayload p;
        p.figure_id = b.backend_figure;
        p.window_id = to;
        daemon::handle_req_show(b.ctx,
                                b.clients[0],
                                b.request(ipc::MessageType::REQ_SHOW, ipc::encode_req_show(p)));
        EXPECT_EQ(b.answer(), 0u);
    };
    show();
    show();   // it is there already: nothing closes
    EXPECT_EQ(b.graph.figures_for_window(to),
              (std::vector<uint64_t>{b.app_figure, b.backend_figure}));

    const auto closes = [&](size_t client, ipc::Connection& window)
    {
        b.clients[client].conn.reset();
        bool closed = false;
        while (auto m = window.recv())
            closed |= m->header.type == ipc::MessageType::CMD_CLOSE_WINDOW;
        return closed;
    };
    EXPECT_TRUE(closes(1, *old_window));
    EXPECT_FALSE(closes(2, *new_window));
}

TEST(DaemonKnobs, AnOpenWindowIsToldAboutANewKnob)
{
    FakeBackend b;
    int         fds[2] = {-1, -1};
    ASSERT_TRUE(roomy_socketpair(fds));
    ipc::Connection    window(fds[1]);
    daemon::ClientSlot slot;
    slot.conn           = std::make_unique<ipc::Connection>(fds[0]);
    slot.handshake_done = true;
    slot.client_type    = daemon::ClientType::AGENT;
    slot.window_id      = 7;
    b.clients.push_back(std::move(slot));

    const auto add = [&](const std::string& name, float value)
    {
        ipc::ReqAddKnobPayload p;
        p.figure_id = b.backend_figure;
        p.name      = name;
        p.value     = value;
        p.lower     = -2.0f;
        p.upper     = 2.0f;
        daemon::handle_req_add_knob(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_ADD_KNOB, ipc::encode_req_add_knob(p)));
        EXPECT_EQ(b.answer(), 0u);
    };
    add("a", 0.5f);
    add("a", 1.5f);   // taken: ignored, and not sent
    add("b", 1.0f);

    for (const auto& [name, value] : {std::pair{"a", 0.5}, std::pair{"b", 1.0}})
    {
        auto m = window.recv();
        ASSERT_TRUE(m);
        ASSERT_EQ(m->header.type, ipc::MessageType::STATE_DIFF);
        const auto diff = ipc::decode_state_diff(m->payload);
        ASSERT_TRUE(diff);
        ASSERT_EQ(diff->ops.size(), 1u);
        const auto& op = diff->ops[0];
        EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_KNOB_VALUE);
        EXPECT_EQ(op.figure_id, b.backend_figure);
        EXPECT_EQ(op.str_val, name);
        EXPECT_EQ(op.f1, value);
        EXPECT_EQ(op.f2, -2.0);
        EXPECT_EQ(op.f3, 2.0);
    }
}

// Two figures with a knob "gain" shared one, also when two programs had made
// them, and it outlived its figure.
TEST(DaemonKnobs, AKnobBelongsToItsFigure)
{
    daemon::FigureStore store;
    const uint64_t      first  = store.create_figure("first", 640, 480);
    const uint64_t      second = store.create_figure("second", 640, 480);

    ipc::SnapshotKnobState knob;
    knob.name      = "gain";
    const auto add = [&](uint64_t figure, float value)
    {
        knob.figure_id = figure;
        knob.value     = value;
        return store.add_knob(knob);
    };
    EXPECT_TRUE(add(first, 0.25f));
    EXPECT_TRUE(add(second, 0.75f));
    EXPECT_FALSE(add(second, 0.5f));
    EXPECT_TRUE(add(0, 0.125f));   // an app's: every figure's window has it

    ipc::DiffOp op;
    op.type      = ipc::DiffOp::Type::SET_KNOB_VALUE;
    op.figure_id = second;
    op.str_val   = "gain";
    op.f1        = 1.0;
    EXPECT_TRUE(store.apply_diff_op(op));

    // As a window gets them, over the wire.
    const auto values = [](const ipc::StateSnapshotPayload& snap)
    {
        std::vector<std::pair<uint64_t, float>> found;
        const auto decoded = ipc::decode_state_snapshot(ipc::encode_state_snapshot(snap));
        if (decoded)
        {
            for (const auto& k : decoded->knobs)
                found.emplace_back(k.figure_id, k.value);
        }
        return found;
    };
    using Found = std::vector<std::pair<uint64_t, float>>;
    EXPECT_EQ(values(store.snapshot({first})), (Found{{first, 0.25f}, {0, 0.125f}}));
    EXPECT_EQ(values(store.snapshot()), (Found{{first, 0.25f}, {second, 1.0f}, {0, 0.125f}}));

    store.remove_figure(second);
    EXPECT_EQ(values(store.snapshot()), (Found{{first, 0.25f}, {0, 0.125f}}));
}

namespace
{

// A figure made by client @p slot (REQ_CREATE_FIGURE).
uint64_t create_figure(FakeBackend& b, daemon::ClientSlot& slot)
{
    const auto before = b.model.all_figure_ids();
    daemon::handle_req_create_figure(
        b.ctx,
        slot,
        b.request(ipc::MessageType::REQ_CREATE_FIGURE, ipc::encode_req_create_figure({})));
    b.python->recv();
    for (const uint64_t id : b.model.all_figure_ids())
        if (std::find(before.begin(), before.end(), id) == before.end())
            return id;
    ADD_FAILURE() << "no figure was made";
    return 0;
}

void end_client(FakeBackend& b, bool says_goodbye)
{
    if (says_goodbye)
        daemon::handle_req_disconnect(b.ctx,
                                      b.clients[0],
                                      b.request(ipc::MessageType::REQ_DISCONNECT, {}));
    daemon::release_client_slot(b.ctx, b.clients[0], "disconnected");
    daemon::drop_ended_figures(b.ctx);
}

}   // namespace

// The figures of a script that ended go when no window shows them: nobody could
// show them again, and their data stayed until the backend ended.
TEST(DaemonEndedScript, ItsFiguresGoWithTheirWindow)
{
    FakeBackend    b;
    const uint64_t hidden = create_figure(b, b.clients[0]);
    const uint64_t shown  = create_figure(b, b.clients[0]);
    ipc::WindowId  wid    = ipc::INVALID_WINDOW;
    auto           window = open_window(b, wid, {shown});
    end_client(b, true);
    EXPECT_FALSE(b.model.has_figure(hidden));
    EXPECT_TRUE(b.model.has_figure(shown)) << "its window still shows it";
    EXPECT_TRUE(b.model.has_figure(b.app_figure));

    daemon::release_client_slot(b.ctx, b.clients[1], "user_close");
    daemon::drop_ended_figures(b.ctx);
    EXPECT_FALSE(b.model.has_figure(shown));
}

// A script whose connection was lost can come back for them (REQ_RECONNECT).
TEST(DaemonEndedScript, ALostConnectionCanBeMadeAgain)
{
    FakeBackend    b;
    const uint64_t id = create_figure(b, b.clients[0]);
    end_client(b, false);
    ASSERT_TRUE(b.model.has_figure(id));
    ASSERT_EQ(b.ctx.ended_figures.size(), 1u);
    EXPECT_GT(b.ctx.ended_figures[0].keep_until, std::chrono::steady_clock::now());

    b.clients[0].client_id = 2;   // connected again
    daemon::handle_req_reconnect(
        b.ctx,
        b.clients[0],
        b.request(ipc::MessageType::REQ_RECONNECT, ipc::encode_req_reconnect({})));
    EXPECT_TRUE(b.ctx.ended_figures.empty());
    end_client(b, true);
    EXPECT_FALSE(b.model.has_figure(id));

    // Not for ever.
    b.clients[0].finished = false;
    const uint64_t lost   = create_figure(b, b.clients[0]);
    end_client(b, false);
    ASSERT_EQ(b.ctx.ended_figures.size(), 1u);
    b.ctx.ended_figures[0].keep_until = std::chrono::steady_clock::now();
    daemon::drop_ended_figures(b.ctx);
    EXPECT_FALSE(b.model.has_figure(lost));
}

// Samples come only from the client that declared the topic.
TEST(DaemonTopics, SamplesOfAnotherClientAreRefused)
{
    FakeBackend b;
    b.clients[0].client_id = 7;
    const auto publish     = [&b](std::string* why = nullptr)
    {
        ipc::ReqPublishTopicSamplesPayload p;
        p.name    = "t";
        p.samples = {0.0, 1.0};
        daemon::handle_req_publish_topic_samples(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_PUBLISH_TOPIC_SAMPLES,
                      ipc::encode_req_publish_topic_samples(p)));
        return b.answer(why);
    };
    b.topics.declare("t", ipc::TopicKind::Scalar2D, "", 16, 8);
    std::string why;
    EXPECT_EQ(publish(&why), 409u);
    EXPECT_NE(why.find("another client"), std::string::npos) << why;
    EXPECT_EQ(b.topics.snapshot().at(0).total_samples, 0u);

    b.topics.on_client_disconnect(8);
    b.topics.declare("t", ipc::TopicKind::Scalar2D, "", 16, 7);
    EXPECT_EQ(publish(), 0u);
}

// A client that is newer than the backend gets an answer to what the backend
// does not know, instead of waiting for its time limit.
TEST(DaemonRequests, AnUnknownOneIsAnswered)
{
    FakeBackend b;
    const auto  m = b.request(static_cast<ipc::MessageType>(0x7777), {1, 2, 3});
    daemon::refuse_unknown_request(*b.clients[0].conn, b.graph.session_id(), m);
    std::string why;
    EXPECT_EQ(b.answer(&why), 501u);
    EXPECT_NE(why.find("0x7777"), std::string::npos) << why;
}

namespace
{

// The bytes of a table whose field @p slot (a union's type) is 1 and that has
// no other field: a union that names a type and has no value.
std::vector<uint8_t> union_without_value(flatbuffers::voffset_t slot)
{
    flatbuffers::FlatBufferBuilder fbb;
    const auto                     start = fbb.StartTable();
    fbb.AddElement<uint8_t>(slot, 1, 0);
    fbb.Finish(flatbuffers::Offset<void>(fbb.EndTable(start)));
    return {fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize()};
}

}   // namespace

// FlatBuffers' verifier accepts a union that names a type and has no value;
// reading it went through a null pointer and ended the backend.
TEST(DaemonRefusals, AUnionWithoutItsValue)
{
    FakeBackend b;
    {
        ipc::ReqSetSamplesPayload p;
        p.figure_id = b.backend_figure;
        p.samples   = union_without_value(doc::fb::SeriesData::VT_SAMPLES_TYPE);
        daemon::handle_req_set_samples(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_SET_SAMPLES, ipc::encode_req_set_samples(p)));
        EXPECT_EQ(b.answer(), 400u);
    }
    {
        ipc::PropertyChange c;
        c.figure_id = b.backend_figure;
        c.node      = ipc::PropertyNode::Series;
        c.props     = {static_cast<uint16_t>(doc::SeriesProp::Color)};
        c.state     = union_without_value(doc::fb::SeriesState::VT_COLOR_TYPE);
        ipc::ReqSetPropertiesPayload p;
        p.changes.push_back(c);
        daemon::handle_req_set_properties(
            b.ctx,
            b.clients[0],
            b.request(ipc::MessageType::REQ_SET_PROPERTIES, ipc::encode_req_set_properties(p)));
        EXPECT_NE(b.answer(), 0u);
    }
    EXPECT_FALSE(doc::decode<doc::fb::ScatterStateT>(
        union_without_value(doc::fb::ScatterState::VT_COLORMAP_TYPE)));
}
