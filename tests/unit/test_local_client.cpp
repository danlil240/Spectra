// The backend inside the client's process (daemon::LocalClient): the requests
// of the Python and Rust clients, without a socket.

#include <gtest/gtest.h>

#include <spectra/series.hpp>
#include <spectra/spectra_embed_c.h>

#include <string>
#include <thread>
#include <vector>

#include "daemon/local_client.hpp"
#include "ipc/codec.hpp"
#include "support/series_samples.hpp"

using namespace spectra;
using ipc::MessageType;

namespace
{

class LocalClientTest : public ::testing::Test
{
   protected:
    // The one answer to a request.
    ipc::Message ask(MessageType type, std::vector<uint8_t> payload = {})
    {
        ipc::Message m;
        m.header.type       = type;
        m.header.request_id = ++id_;
        m.payload           = std::move(payload);
        auto replies        = client_.request(m);
        EXPECT_EQ(replies.size(), 1u);
        if (replies.empty())
            return {};
        EXPECT_EQ(replies[0].header.request_id, id_);
        EXPECT_EQ(replies[0].header.payload_len, replies[0].payload.size());
        return replies[0];
    }
    // The error code of an answer, 0 for none.
    static uint32_t code(const ipc::Message& m, std::string* why = nullptr)
    {
        if (m.header.type != MessageType::RESP_ERR)
            return 0;
        const auto e = ipc::decode_resp_err(m.payload);
        if (e && why)
            *why = e->message;
        return e ? e->code : ~0u;
    }
    uint64_t figure(const std::string& title)
    {
        ipc::ReqCreateFigurePayload p;
        p.title      = title;
        const auto r = ipc::decode_resp_figure_created(
            ask(MessageType::REQ_CREATE_FIGURE, ipc::encode_req_create_figure(p)).payload);
        EXPECT_TRUE(r);
        return r ? r->figure_id : 0;
    }
    // A line of the points (0, 1), (1, 3), in a new axes.
    uint32_t line(uint64_t fig)
    {
        ipc::ReqCreateAxesPayload a;
        a.figure_id   = fig;
        const auto ax = ipc::decode_resp_axes_created(
            ask(MessageType::REQ_CREATE_AXES, ipc::encode_req_create_axes(a)).payload);
        EXPECT_TRUE(ax);
        ipc::ReqAddSeriesPayload s;
        s.figure_id   = fig;
        s.axes_index  = ax ? ax->axes_index : 0;
        s.series_type = "line";
        const auto r  = ipc::decode_resp_series_added(
            ask(MessageType::REQ_ADD_SERIES, ipc::encode_req_add_series(s)).payload);
        EXPECT_TRUE(r);
        ipc::ReqSetSamplesPayload d;
        d.figure_id    = fig;
        d.series_index = r ? r->series_index : 0;
        d.samples      = test::samples_of<LineSeries>(
            [](auto& l)
            {
                const std::vector<float> x{0.f, 1.f}, y{1.f, 3.f};
                l.set_x(x);
                l.set_y(y);
            });
        EXPECT_EQ(code(ask(MessageType::REQ_SET_SAMPLES, ipc::encode_req_set_samples(d))), 0u);
        return d.series_index;
    }

    daemon::LocalClient client_;
    ipc::RequestId      id_ = 0;
};

}   // namespace

TEST_F(LocalClientTest, WelcomesAFigureClient)
{
    ipc::HelloPayload h;
    h.client_type = "python";
    const auto m  = ask(MessageType::HELLO, ipc::encode_hello(h));
    ASSERT_EQ(m.header.type, MessageType::WELCOME);
    const auto w = ipc::decode_welcome(m.payload);
    ASSERT_TRUE(w);
    EXPECT_EQ(w->mode, "local");
    EXPECT_NE(w->session_id, 0u);
    EXPECT_EQ(w->protocol_major, ipc::PROTOCOL_MAJOR);
}

TEST_F(LocalClientTest, RefusesOtherVersionsAndRoles)
{
    ipc::HelloPayload h;
    h.client_type    = "python";
    h.protocol_major = ipc::PROTOCOL_MAJOR + 1;
    EXPECT_EQ(code(ask(MessageType::HELLO, ipc::encode_hello(h))), ipc::ERR_PROTOCOL_VERSION);
    h.protocol_major = ipc::PROTOCOL_MAJOR;
    h.client_type    = "publisher";
    EXPECT_EQ(code(ask(MessageType::HELLO, ipc::encode_hello(h))), 501u);
}

TEST_F(LocalClientTest, HoldsTheFiguresTheClientMakes)
{
    const uint64_t a = figure("a"), b = figure("b");
    line(a);
    const auto list = ipc::decode_resp_figure_list(ask(MessageType::REQ_LIST_FIGURES).payload);
    ASSERT_TRUE(list);
    EXPECT_EQ(list->figure_ids.size(), 2u);

    ipc::ReqGetDocumentPayload g;
    g.figure_id    = a;
    g.samples      = true;
    const auto doc = ipc::decode_resp_document(
        ask(MessageType::REQ_GET_DOCUMENT, ipc::encode_req_get_document(g)).payload);
    ASSERT_TRUE(doc);
    EXPECT_EQ(doc->figure_id, a);
    EXPECT_FALSE(doc->doc.empty());
    EXPECT_EQ(doc->samples.size(), 1u);

    ipc::ReqDestroyFigurePayload d;
    d.figure_id = b;
    EXPECT_EQ(code(ask(MessageType::REQ_DESTROY_FIGURE, ipc::encode_req_destroy_figure(d))), 0u);
    g.figure_id = b;
    EXPECT_EQ(code(ask(MessageType::REQ_GET_DOCUMENT, ipc::encode_req_get_document(g))), 404u);
}

// What needs windows or another process says so; nothing goes unanswered.
TEST_F(LocalClientTest, SaysWhatItCannotDo)
{
    const uint64_t      fig = figure("a");
    ipc::ReqShowPayload show;
    show.figure_id = fig;
    std::string why;
    EXPECT_EQ(code(ask(MessageType::REQ_SHOW, ipc::encode_req_show(show)), &why), 501u);
    EXPECT_NE(why.find("no windows"), std::string::npos) << why;
    for (const MessageType t : {MessageType::REQ_LIST_TOPICS,
                                MessageType::REQ_DECLARE_TOPIC,
                                MessageType::REQ_CREATE_WINDOW,
                                MessageType::REQ_APPLY_OPS,
                                MessageType::STATE_SNAPSHOT})
        EXPECT_EQ(code(ask(t), &why), 501u) << static_cast<int>(t);
    EXPECT_NE(why.find("Spectra backend"), std::string::npos) << why;
}

TEST_F(LocalClientTest, SurvivesBrokenPayloads)
{
    const uint64_t             fig = figure("a");
    const std::vector<uint8_t> junk{0xFB, 0xFF, 0xFF, 0xFF, 0x7F, 1, 2, 3};
    for (int t = 0x0500; t <= 0x053F; ++t)
    {
        ipc::Message m;
        m.header.type       = static_cast<MessageType>(t);
        m.header.request_id = ++id_;
        m.payload           = junk;
        client_.request(m);
        m.payload.clear();
        client_.request(m);
    }
    line(fig);   // still works
}

TEST_F(LocalClientTest, KeepsItsFiguresAfterADisconnect)
{
    const uint64_t fig = figure("a");
    ipc::Message   m;
    m.header.type = MessageType::REQ_DISCONNECT;
    EXPECT_TRUE(client_.request(m).empty());
    line(fig);
}

TEST_F(LocalClientTest, TakesRequestsFromSeveralThreads)
{
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back(
            [this]
            {
                for (int i = 0; i < 50; ++i)
                {
                    ipc::Message m;
                    m.header.type       = MessageType::REQ_CREATE_FIGURE;
                    m.header.request_id = 1;
                    m.payload           = ipc::encode_req_create_figure({});
                    const auto r        = client_.request(m);
                    EXPECT_EQ(r.size(), 1u);
                }
            });
    for (auto& t : threads)
        t.join();
    const auto list = ipc::decode_resp_figure_list(ask(MessageType::REQ_LIST_FIGURES).payload);
    ASSERT_TRUE(list);
    EXPECT_EQ(list->figure_ids.size(), 200u);
}

// The same through the C functions the Python client uses.
TEST(LocalClientC, AnswersWholeMessagesOnly)
{
    SpectraClient* client = spectra_client_create();
    ASSERT_NE(client, nullptr);
    ipc::Message m;
    m.header.type       = MessageType::REQ_CREATE_FIGURE;
    m.header.request_id = 7;
    m.payload           = ipc::encode_req_create_figure({});
    const auto wire     = ipc::encode_message(m);

    size_t   size  = 0;
    uint8_t* reply = spectra_client_request(client, wire.data(), wire.size(), &size);
    ASSERT_NE(reply, nullptr) << spectra_last_error();
    const auto header = ipc::decode_header({reply, size});
    ASSERT_TRUE(header);
    EXPECT_EQ(header->type, MessageType::RESP_FIGURE_CREATED);
    EXPECT_EQ(header->request_id, 7u);
    EXPECT_EQ(size, ipc::HEADER_SIZE + header->payload_len);
    spectra_client_free_reply(reply);

    for (const size_t cut : {size_t{0}, size_t{10}, ipc::HEADER_SIZE, wire.size() - 1})
    {
        if (cut == wire.size())
            continue;
        EXPECT_EQ(spectra_client_request(client, wire.data(), cut, &size), nullptr) << cut;
        EXPECT_EQ(size, 0u);
        EXPECT_STRNE(spectra_last_error(), "");
    }
    EXPECT_EQ(spectra_client_request(nullptr, wire.data(), wire.size(), &size), nullptr);
    spectra_client_free_reply(nullptr);
    spectra_client_destroy(client);
    spectra_client_destroy(nullptr);
}
