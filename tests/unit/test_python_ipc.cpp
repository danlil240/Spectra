#include <gtest/gtest.h>

#include <spectra/series.hpp>

#include "daemon/client_router.hpp"
#include "daemon/figure_model.hpp"
#include "daemon/topic_registry.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"

using namespace spectra::ipc;
using namespace spectra::daemon;

namespace doc = spectra::doc;
namespace fb  = doc::fb;

using spectra::test::samples_in;
using spectra::test::samples_of;
using spectra::test::series_data;

// ─── Client classification ───────────────────────────────────────────────────

TEST(ClientRouter, ClassifyPython)
{
    HelloPayload hello;
    hello.client_type = "python";
    EXPECT_EQ(classify_client(hello), ClientType::PYTHON);
}

TEST(ClientRouter, ClassifyAgent)
{
    HelloPayload hello;
    hello.client_type = "agent";
    EXPECT_EQ(classify_client(hello), ClientType::AGENT);
}

TEST(ClientRouter, ClassifyLegacyAgent)
{
    HelloPayload hello;
    // No client_type set — should default to AGENT
    EXPECT_EQ(classify_client(hello), ClientType::AGENT);
}

TEST(ClientRouter, ClassifyApp)
{
    HelloPayload hello;
    hello.agent_build = "spectra-app v0.1";
    EXPECT_EQ(classify_client(hello), ClientType::APP);
}

TEST(ClientRouter, IsPythonRequest)
{
    EXPECT_TRUE(is_python_request(MessageType::REQ_CREATE_FIGURE));
    EXPECT_TRUE(is_python_request(MessageType::REQ_SET_SAMPLES));
    EXPECT_TRUE(is_python_request(MessageType::REQ_APPEND_DATA));
    EXPECT_TRUE(is_python_request(MessageType::REQ_SHOW));
    EXPECT_TRUE(is_python_request(MessageType::REQ_DISCONNECT));
    EXPECT_FALSE(is_python_request(MessageType::HELLO));
    EXPECT_FALSE(is_python_request(MessageType::RESP_FIGURE_CREATED));
}

TEST(ClientRouter, IsPythonResponse)
{
    EXPECT_TRUE(is_python_response(MessageType::RESP_FIGURE_CREATED));
    EXPECT_TRUE(is_python_response(MessageType::RESP_AXES_CREATED));
    EXPECT_TRUE(is_python_response(MessageType::EVT_WINDOW_CLOSED));
    EXPECT_FALSE(is_python_response(MessageType::HELLO));
    EXPECT_FALSE(is_python_response(MessageType::REQ_CREATE_FIGURE));
}

// ─── Hello with client_type ──────────────────────────────────────────────────

TEST(HelloClientType, EncodeDecodeRoundtrip)
{
    HelloPayload orig;
    orig.protocol_major = 1;
    orig.protocol_minor = 0;
    orig.agent_build    = "test";
    orig.capabilities   = 0;
    orig.client_type    = "python";

    auto encoded = encode_hello(orig);
    auto decoded = decode_hello(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->client_type, "python");
    EXPECT_EQ(decoded->agent_build, "test");
    EXPECT_EQ(decoded->protocol_major, 1);
}

TEST(HelloClientType, EmptyClientType)
{
    HelloPayload orig;
    orig.client_type = "";   // legacy

    auto encoded = encode_hello(orig);
    auto decoded = decode_hello(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->client_type, "");
}

// ─── Python request payload round-trips ──────────────────────────────────────

TEST(PythonPayloads, ReqCreateFigure)
{
    ReqCreateFigurePayload orig;
    orig.title  = "Test Figure";
    orig.width  = 800;
    orig.height = 600;

    auto encoded = encode_req_create_figure(orig);
    auto decoded = decode_req_create_figure(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->title, "Test Figure");
    EXPECT_EQ(decoded->width, 800u);
    EXPECT_EQ(decoded->height, 600u);
}

TEST(PythonPayloads, ReqDestroyFigure)
{
    ReqDestroyFigurePayload orig;
    orig.figure_id = 42;

    auto encoded = encode_req_destroy_figure(orig);
    auto decoded = decode_req_destroy_figure(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 42u);
}

TEST(PythonPayloads, ReqCreateAxes)
{
    ReqCreateAxesPayload orig;
    orig.figure_id  = 1;
    orig.grid_rows  = 2;
    orig.grid_cols  = 3;
    orig.grid_index = 4;

    auto encoded = encode_req_create_axes(orig);
    auto decoded = decode_req_create_axes(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 1u);
    EXPECT_EQ(decoded->grid_rows, 2);
    EXPECT_EQ(decoded->grid_cols, 3);
    EXPECT_EQ(decoded->grid_index, 4);
}

TEST(PythonPayloads, ReqAddSeries)
{
    ReqAddSeriesPayload orig;
    orig.figure_id   = 10;
    orig.axes_index  = 0;
    orig.series_type = "scatter";
    orig.label       = "data points";

    auto encoded = encode_req_add_series(orig);
    auto decoded = decode_req_add_series(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 10u);
    EXPECT_EQ(decoded->axes_index, 0u);
    EXPECT_EQ(decoded->series_type, "scatter");
    EXPECT_EQ(decoded->label, "data points");
}

TEST(PythonPayloads, ReqRemoveSeries)
{
    ReqRemoveSeriesPayload orig;
    orig.figure_id    = 5;
    orig.series_index = 2;

    auto encoded = encode_req_remove_series(orig);
    auto decoded = decode_req_remove_series(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 5u);
    EXPECT_EQ(decoded->series_index, 2u);
}

TEST(PythonPayloads, ReqSetSamples)
{
    ReqSetSamplesPayload orig;
    orig.figure_id    = 1;
    orig.series_index = 0;
    orig.samples      = {1, 2, 3, 4, 5, 6};

    auto encoded = encode_req_set_samples(orig);
    auto decoded = decode_req_set_samples(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 1u);
    EXPECT_EQ(decoded->series_index, 0u);
    ASSERT_EQ(decoded->samples.size(), 6u);
    EXPECT_EQ(decoded->samples[0], 1);
    EXPECT_EQ(decoded->samples[5], 6);
}

TEST(PythonPayloads, ReqSetSamplesEmpty)
{
    ReqSetSamplesPayload orig;
    orig.figure_id    = 1;
    orig.series_index = 0;
    // samples is empty

    auto encoded = encode_req_set_samples(orig);
    auto decoded = decode_req_set_samples(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_TRUE(decoded->samples.empty());
}

TEST(PythonPayloads, ReqAppendData)
{
    ReqAppendDataPayload orig;
    orig.figure_id    = 42;
    orig.series_index = 1;
    orig.data         = {1.0f, 10.0f, 2.0f, 20.0f, 3.0f, 30.0f};

    auto encoded = encode_req_append_data(orig);
    auto decoded = decode_req_append_data(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 42u);
    EXPECT_EQ(decoded->series_index, 1u);
    ASSERT_EQ(decoded->data.size(), 6u);
    EXPECT_FLOAT_EQ(decoded->data[0], 1.0f);
    EXPECT_FLOAT_EQ(decoded->data[1], 10.0f);
    EXPECT_FLOAT_EQ(decoded->data[5], 30.0f);
}

TEST(PythonPayloads, ReqAppendDataEmpty)
{
    ReqAppendDataPayload orig;
    orig.figure_id    = 1;
    orig.series_index = 0;
    // data is empty

    auto encoded = encode_req_append_data(orig);
    auto decoded = decode_req_append_data(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 1u);
    EXPECT_TRUE(decoded->data.empty());
}

TEST(PythonPayloads, ReqAppendDataSinglePoint)
{
    ReqAppendDataPayload orig;
    orig.figure_id    = 99;
    orig.series_index = 3;
    orig.data         = {5.0f, 10.0f};

    auto encoded = encode_req_append_data(orig);
    auto decoded = decode_req_append_data(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 99u);
    EXPECT_EQ(decoded->series_index, 3u);
    ASSERT_EQ(decoded->data.size(), 2u);
    EXPECT_FLOAT_EQ(decoded->data[0], 5.0f);
    EXPECT_FLOAT_EQ(decoded->data[1], 10.0f);
}

TEST(PythonPayloads, ReqShow)
{
    ReqShowPayload orig;
    orig.figure_id = 7;

    auto encoded = encode_req_show(orig);
    auto decoded = decode_req_show(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 7u);
}

TEST(PythonPayloads, ReqCloseFigure)
{
    ReqCloseFigurePayload orig;
    orig.figure_id = 99;

    auto encoded = encode_req_close_figure(orig);
    auto decoded = decode_req_close_figure(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 99u);
}

TEST(PythonPayloads, ReqReconnect)
{
    ReqReconnectPayload orig;
    orig.session_id    = 42;
    orig.session_token = "abc123";

    auto encoded = encode_req_reconnect(orig);
    auto decoded = decode_req_reconnect(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->session_id, 42u);
    EXPECT_EQ(decoded->session_token, "abc123");
}

// ─── Python response payload round-trips ─────────────────────────────────────

TEST(PythonPayloads, RespFigureCreated)
{
    RespFigureCreatedPayload orig;
    orig.request_id = 10;
    orig.figure_id  = 42;

    auto encoded = encode_resp_figure_created(orig);
    auto decoded = decode_resp_figure_created(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->request_id, 10u);
    EXPECT_EQ(decoded->figure_id, 42u);
}

TEST(PythonPayloads, RespAxesCreated)
{
    RespAxesCreatedPayload orig;
    orig.request_id = 11;
    orig.axes_index = 3;

    auto encoded = encode_resp_axes_created(orig);
    auto decoded = decode_resp_axes_created(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->request_id, 11u);
    EXPECT_EQ(decoded->axes_index, 3u);
}

TEST(PythonPayloads, RespSeriesAdded)
{
    RespSeriesAddedPayload orig;
    orig.request_id   = 12;
    orig.series_index = 5;

    auto encoded = encode_resp_series_added(orig);
    auto decoded = decode_resp_series_added(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->request_id, 12u);
    EXPECT_EQ(decoded->series_index, 5u);
}

TEST(PythonPayloads, RespFigureList)
{
    RespFigureListPayload orig;
    orig.request_id = 13;
    orig.figure_ids = {100, 200, 300};

    auto encoded = encode_resp_figure_list(orig);
    auto decoded = decode_resp_figure_list(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->request_id, 13u);
    ASSERT_EQ(decoded->figure_ids.size(), 3u);
    EXPECT_EQ(decoded->figure_ids[0], 100u);
    EXPECT_EQ(decoded->figure_ids[1], 200u);
    EXPECT_EQ(decoded->figure_ids[2], 300u);
}

TEST(PythonPayloads, RespFigureListEmpty)
{
    RespFigureListPayload orig;
    orig.request_id = 14;

    auto encoded = encode_resp_figure_list(orig);
    auto decoded = decode_resp_figure_list(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->request_id, 14u);
    EXPECT_TRUE(decoded->figure_ids.empty());
}

// ─── Python event payload round-trips ────────────────────────────────────────

TEST(PythonPayloads, EvtWindowClosed)
{
    EvtWindowClosedPayload orig;
    orig.figure_id = 1;
    orig.window_id = 2;
    orig.reason    = "user_close";

    auto encoded = encode_evt_window_closed(orig);
    auto decoded = decode_evt_window_closed(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 1u);
    EXPECT_EQ(decoded->window_id, 2u);
    EXPECT_EQ(decoded->reason, "user_close");
}

TEST(PythonPayloads, EvtFigureDestroyed)
{
    EvtFigureDestroyedPayload orig;
    orig.figure_id = 99;
    orig.reason    = "timeout";

    auto encoded = encode_evt_figure_destroyed(orig);
    auto decoded = decode_evt_figure_destroyed(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->figure_id, 99u);
    EXPECT_EQ(decoded->reason, "timeout");
}

// ─── Large data transfer ─────────────────────────────────────────────────────

TEST(PythonPayloads, ReqSetSamplesLarge)
{
    ReqSetSamplesPayload orig;
    orig.figure_id    = 1;
    orig.series_index = 0;

    // 100K points (200K floats for x,y interleaved), as buffer bytes.
    orig.samples.resize(800000);
    for (size_t i = 0; i < orig.samples.size(); ++i)
        orig.samples[i] = static_cast<uint8_t>(i);

    auto encoded = encode_req_set_samples(orig);
    auto decoded = decode_req_set_samples(encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->samples.size(), 800000u);
    EXPECT_EQ(decoded->samples[0], 0);
    EXPECT_EQ(decoded->samples[799999], static_cast<uint8_t>(799999));
}

// ─── DiffOp round-trip for new types ─────────────────────────────────────────

TEST(DiffOpRoundTrip, SetAxisXlabel)
{
    StateDiffPayload orig;
    orig.base_revision = 1;
    orig.new_revision  = 2;
    DiffOp op;
    op.type       = DiffOp::Type::SET_AXIS_XLABEL;
    op.figure_id  = 42;
    op.axes_index = 0;
    op.str_val    = "Time (s)";
    orig.ops.push_back(op);

    auto encoded = encode_state_diff(orig);
    auto decoded = decode_state_diff(encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->ops.size(), 1u);
    EXPECT_EQ(decoded->ops[0].type, DiffOp::Type::SET_AXIS_XLABEL);
    EXPECT_EQ(decoded->ops[0].figure_id, 42u);
    EXPECT_EQ(decoded->ops[0].axes_index, 0u);
    EXPECT_EQ(decoded->ops[0].str_val, "Time (s)");
}

TEST(DiffOpRoundTrip, SetAxisYlabel)
{
    StateDiffPayload orig;
    orig.base_revision = 1;
    orig.new_revision  = 2;
    DiffOp op;
    op.type       = DiffOp::Type::SET_AXIS_YLABEL;
    op.figure_id  = 42;
    op.axes_index = 1;
    op.str_val    = "Amplitude";
    orig.ops.push_back(op);

    auto encoded = encode_state_diff(orig);
    auto decoded = decode_state_diff(encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->ops.size(), 1u);
    EXPECT_EQ(decoded->ops[0].type, DiffOp::Type::SET_AXIS_YLABEL);
    EXPECT_EQ(decoded->ops[0].axes_index, 1u);
    EXPECT_EQ(decoded->ops[0].str_val, "Amplitude");
}

TEST(DiffOpRoundTrip, SetAxisTitle)
{
    StateDiffPayload orig;
    orig.base_revision = 5;
    orig.new_revision  = 6;
    DiffOp op;
    op.type       = DiffOp::Type::SET_AXIS_TITLE;
    op.figure_id  = 1;
    op.axes_index = 0;
    op.str_val    = "Sensor Data";
    orig.ops.push_back(op);

    auto encoded = encode_state_diff(orig);
    auto decoded = decode_state_diff(encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->ops.size(), 1u);
    EXPECT_EQ(decoded->ops[0].type, DiffOp::Type::SET_AXIS_TITLE);
    EXPECT_EQ(decoded->ops[0].str_val, "Sensor Data");
}

TEST(DiffOpRoundTrip, SetSeriesLabel)
{
    StateDiffPayload orig;
    orig.base_revision = 10;
    orig.new_revision  = 11;
    DiffOp op;
    op.type         = DiffOp::Type::SET_SERIES_LABEL;
    op.figure_id    = 1;
    op.series_index = 2;
    op.str_val      = "sin(x)";
    orig.ops.push_back(op);

    auto encoded = encode_state_diff(orig);
    auto decoded = decode_state_diff(encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->ops.size(), 1u);
    EXPECT_EQ(decoded->ops[0].type, DiffOp::Type::SET_SERIES_LABEL);
    EXPECT_EQ(decoded->ops[0].series_index, 2u);
    EXPECT_EQ(decoded->ops[0].str_val, "sin(x)");
}

// ─── FigureModel unit tests ─────────────────────────────────────────────────

TEST(FigureModel, CreateFigureAndAddAxes)
{
    spectra::daemon::FigureModel model;
    auto                         fig_id = model.create_figure("Test Figure");
    EXPECT_NE(fig_id, 0u);
    EXPECT_EQ(model.figure_count(), 1u);
    EXPECT_TRUE(model.has_figure(fig_id));

    auto axes_idx = model.add_axes(fig_id, 1, 1, 1);
    EXPECT_EQ(axes_idx, 0u);
}

TEST(FigureModel, AddSeriesAndSetSamples)
{
    spectra::daemon::FigureModel model;
    auto                         fig_id = model.create_figure("Test");
    model.add_axes(fig_id, 1, 1, 1);
    auto series_idx = model.add_series(fig_id, "line1", "line");
    EXPECT_EQ(series_idx, 0u);

    const auto buf = samples_of<spectra::LineSeries>(
        [](auto& s)
        {
            const std::vector<float> x{1.0f, 2.0f}, y{3.0f, 4.0f};
            s.set_x(x);
            s.set_y(y);
        });
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig_id, series_idx, buf, &why)) << why;
    const auto got = samples_in(model, fig_id, series_idx);
    ASSERT_TRUE(got);
    const auto* l = got->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x, (std::vector<float>{1.0f, 2.0f}));
    EXPECT_EQ(l->y, (std::vector<float>{3.0f, 4.0f}));
}

TEST(FigureModel, AppendSeriesData)
{
    spectra::daemon::FigureModel model;
    auto                         fig_id = model.create_figure("Test");
    model.add_axes(fig_id, 1, 1, 1);
    model.add_series(fig_id, "line1", "line");

    const auto buf = samples_of<spectra::LineSeries>(
        [](auto& s)
        {
            const std::vector<float> x{1.0f}, y{2.0f};
            s.set_x(x);
            s.set_y(y);
        });
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig_id, 0, buf, &why)) << why;
    auto op = model.append_series_data(fig_id, 0, {3.0f, 4.0f});
    // The op carries the appended point; the model has both.
    EXPECT_EQ(op.type, DiffOp::Type::APPEND_SERIES_DATA);
    ASSERT_EQ(op.data.size(), 2u);
    EXPECT_FLOAT_EQ(op.data[0], 3.0f);
    EXPECT_EQ(op.f4, 2.0);
    const auto* l = dynamic_cast<const spectra::LineSeries*>(
        model.live_figure(fig_id)->axes()[0]->series()[0].get());
    ASSERT_NE(l, nullptr);
    const std::vector<float> x(l->x_data().begin(), l->x_data().end());
    const std::vector<float> y(l->y_data().begin(), l->y_data().end());
    ASSERT_EQ(x.size(), 2u);
    ASSERT_EQ(y.size(), 2u);
    EXPECT_FLOAT_EQ(x[0], 1.0f);
    EXPECT_FLOAT_EQ(y[0], 2.0f);
    EXPECT_FLOAT_EQ(x[1], 3.0f);
    EXPECT_FLOAT_EQ(y[1], 4.0f);
}

// Python sends epoch-sized values as offsets inside the samples buffer: the
// origins land in the series with their double precision.
TEST(FigureModel, SetSeriesSamplesKeepsOffsets)
{
    spectra::daemon::FigureModel model;
    auto                         fig_id = model.create_figure("Test");
    model.add_axes(fig_id, 1, 1, 1);
    model.add_series(fig_id, "epoch", "line");

    fb::SeriesDataT sd;
    sd.x_offset = 1.7e9 + 0.5;
    sd.y_offset = -3.0;
    fb::LineDataT line;
    line.x = {-0.25f, 0.25f};
    line.y = {1.0f, 2.0f};
    sd.samples.Set(line);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig_id, 0, series_data(sd), &why)) << why;

    const auto got = samples_in(model, fig_id, 0);
    ASSERT_TRUE(got);
    EXPECT_DOUBLE_EQ(got->x_offset, 1.7e9 + 0.5);
    EXPECT_DOUBLE_EQ(got->y_offset, -3.0);
    const auto* l = got->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x, (std::vector<float>{-0.25f, 0.25f}));
    EXPECT_EQ(l->y, (std::vector<float>{1.0f, 2.0f}));

    const auto* s = dynamic_cast<const spectra::LineSeries*>(
        model.live_figure(fig_id)->axes()[0]->series()[0].get());
    ASSERT_NE(s, nullptr);
    EXPECT_DOUBLE_EQ(s->x_offset(), 1.7e9 + 0.5);
    EXPECT_DOUBLE_EQ(s->y_offset(), -3.0);

    // New samples without offsets reset the origin (the client re-sends one
    // when needed).
    fb::SeriesDataT plain;
    fb::LineDataT   plain_line;
    plain_line.x = {0.0f};
    plain_line.y = {1.0f};
    plain.samples.Set(plain_line);
    ASSERT_TRUE(model.set_series_samples(fig_id, 0, series_data(plain), &why)) << why;
    const auto g2 = samples_in(model, fig_id, 0);
    ASSERT_TRUE(g2);
    EXPECT_DOUBLE_EQ(g2->x_offset, 0.0);
    EXPECT_DOUBLE_EQ(g2->y_offset, 0.0);

    // Unknown series: refused, nothing changes.
    int code = 0;
    EXPECT_FALSE(model.set_series_samples(fig_id, 7, series_data(sd), &why, &code));
    EXPECT_EQ(code, 404);
}

TEST(FigureModel, AppendSeriesDataCarriesAxesIndexForSubplots)
{
    spectra::daemon::FigureModel model;
    auto                         fig_id = model.create_figure("Test");
    model.add_axes(fig_id, 0, 1, 0, 1);
    model.add_axes(fig_id, 0, 1, 0, 1);
    uint32_t series_idx = 0;
    model.add_series_with_diff(fig_id, "line2", "line", 1, series_idx);

    auto op = model.append_series_data(fig_id, series_idx, {1.0f, 2.0f});
    EXPECT_EQ(op.type, DiffOp::Type::APPEND_SERIES_DATA);
    EXPECT_EQ(op.axes_index, 1u);
}

TEST(TopicRegistry, SubscribeReturnsRetainedSamplesForLateSubscriber)
{
    spectra::daemon::TopicRegistry registry;
    ASSERT_EQ(registry.declare("demo", TopicKind::Scalar2D, "m", 2, 100),
              spectra::daemon::TopicRegistry::DeclareResult::Created);

    TopicKind                                       kind = TopicKind::Scalar3D;
    std::vector<spectra::daemon::TopicSubscription> subs;
    ASSERT_TRUE(registry.publish("demo", {1.0, 10.0, 2.0, 20.0, 3.0, 30.0}, &kind, &subs));
    EXPECT_EQ(kind, TopicKind::Scalar2D);
    EXPECT_TRUE(subs.empty());

    spectra::daemon::TopicSubscription sub;
    sub.figure_id    = 7;
    sub.axes_index   = 1;
    sub.series_index = 2;
    std::vector<double> retained;
    kind = TopicKind::Scalar3D;
    ASSERT_TRUE(registry.subscribe("demo", sub, &kind, &retained));

    EXPECT_EQ(kind, TopicKind::Scalar2D);
    ASSERT_EQ(retained.size(), 4u);
    EXPECT_DOUBLE_EQ(retained[0], 2.0);
    EXPECT_DOUBLE_EQ(retained[1], 20.0);
    EXPECT_DOUBLE_EQ(retained[2], 3.0);
    EXPECT_DOUBLE_EQ(retained[3], 30.0);
}

TEST(FigureModel, RevisionBumpsOnMutation)
{
    spectra::daemon::FigureModel model;
    auto                         r0     = model.revision();
    auto                         fig_id = model.create_figure("Test");
    auto                         r1     = model.revision();
    EXPECT_GT(r1, r0);

    model.add_axes(fig_id, 1, 1, 1);
    auto r2 = model.revision();
    EXPECT_GT(r2, r1);

    ASSERT_TRUE(spectra::test::set_axis_xlabel(model, fig_id, 0, "x"));
    auto r3 = model.revision();
    EXPECT_GT(r3, r2);
}

// ─── Message type range ──────────────────────────────────────────────────────

TEST(PythonMessageTypes, RangeCheck)
{
    // All Python message types should be in 0x0500-0x05FF
    auto check = [](MessageType t)
    {
        auto v = static_cast<uint16_t>(t);
        return v >= 0x0500 && v <= 0x05FF;
    };

    EXPECT_TRUE(check(MessageType::REQ_CREATE_FIGURE));
    EXPECT_TRUE(check(MessageType::REQ_DESTROY_FIGURE));
    EXPECT_TRUE(check(MessageType::REQ_CREATE_AXES));
    EXPECT_TRUE(check(MessageType::REQ_ADD_SERIES));
    EXPECT_TRUE(check(MessageType::REQ_REMOVE_SERIES));
    EXPECT_TRUE(check(MessageType::REQ_SET_SAMPLES));
    EXPECT_TRUE(check(MessageType::REQ_SHOW));
    EXPECT_TRUE(check(MessageType::REQ_CLOSE_FIGURE));
    EXPECT_TRUE(check(MessageType::REQ_APPEND_DATA));
    EXPECT_TRUE(check(MessageType::REQ_GET_SNAPSHOT));
    EXPECT_TRUE(check(MessageType::REQ_LIST_FIGURES));
    EXPECT_TRUE(check(MessageType::REQ_RECONNECT));
    EXPECT_TRUE(check(MessageType::REQ_DISCONNECT));
    EXPECT_TRUE(check(MessageType::RESP_FIGURE_CREATED));
    EXPECT_TRUE(check(MessageType::RESP_AXES_CREATED));
    EXPECT_TRUE(check(MessageType::RESP_SERIES_ADDED));
    EXPECT_TRUE(check(MessageType::RESP_SNAPSHOT));
    EXPECT_TRUE(check(MessageType::RESP_FIGURE_LIST));
    EXPECT_TRUE(check(MessageType::REQ_GET_DOCUMENT));
    EXPECT_TRUE(check(MessageType::RESP_DOCUMENT));
    EXPECT_TRUE(check(MessageType::EVT_WINDOW_CLOSED));
    EXPECT_TRUE(check(MessageType::EVT_FIGURE_DESTROYED));
}
