// test_bugfix_app_topic.cpp — Regression tests for the inproc topic server.
//
//  - Published samples are queued by the server thread and only applied to
//    series on the owning thread via drain_pending() (no worker-side access to
//    Figure / Axes / Series).
//  - Subscriptions survive series index shifts and are dropped when their
//    series is removed; a new series at its address gets none of its samples.
//  - A wired TopicsPanel unwires itself on destruction, so later topic
//    changes never call into a freed panel.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <string>
#include <thread>

#include "app/inproc_topic_server.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/topics/topics_panel.hpp"
#include "sockets.hpp"

using namespace spectra;
using spectra::test::ScopedRuntimeDir;

namespace
{

// Minimal raw publisher speaking the publisher subset of the protocol.
class RawPublisher
{
   public:
    bool connect(const std::string& path)
    {
        conn_ = ipc::Client::connect(path);
        if (!conn_ || !conn_->is_open())
            return false;
        conn_->set_recv_timeout_ms(2000);
        conn_->set_stall_timeout_ms(2000);
        ipc::HelloPayload hello;
        hello.client_type = "publisher";
        if (!send(ipc::MessageType::HELLO, ipc::encode_hello(hello)))
            return false;
        auto reply = conn_->recv();
        return reply && reply->header.type == ipc::MessageType::WELCOME;
    }

    bool declare(const std::string& name)
    {
        ipc::ReqDeclareTopicPayload p;
        p.name = name;
        return send(ipc::MessageType::REQ_DECLARE_TOPIC, ipc::encode_req_declare_topic(p))
               && expect_ok();
    }

    bool publish(const std::string& name, std::vector<double> samples)
    {
        ipc::ReqPublishTopicSamplesPayload p;
        p.name    = name;
        p.samples = std::move(samples);
        return send(ipc::MessageType::REQ_PUBLISH_TOPIC_SAMPLES,
                    ipc::encode_req_publish_topic_samples(p))
               && expect_ok();
    }

    // Sends a batch and leaves the answer unread.
    bool publish_unread(const std::string& name, std::vector<double> samples)
    {
        ipc::ReqPublishTopicSamplesPayload p;
        p.name    = name;
        p.samples = std::move(samples);
        return send(ipc::MessageType::REQ_PUBLISH_TOPIC_SAMPLES,
                    ipc::encode_req_publish_topic_samples(p));
    }

    // The header of a message whose payload does not follow.
    bool send_part_of_a_message()
    {
        ipc::Message m;
        m.header.type = ipc::MessageType::REQ_LIST_TOPICS;
        m.payload.resize(1000);
        auto wire = ipc::encode_message(m);
        return spectra::test::send_raw(conn_->fd(), wire.data(), 100);
    }

    bool request(ipc::MessageType type, std::vector<uint8_t> payload)
    {
        return send(type, std::move(payload)) && expect_ok();
    }

    // The last RESP_ERR.
    const ipc::RespErrPayload& last_error() const { return error_; }

    void close() { conn_.reset(); }

   private:
    bool send(ipc::MessageType type, std::vector<uint8_t> payload)
    {
        ipc::Message m;
        m.header.type        = type;
        m.header.request_id  = ++req_id_;
        m.payload            = std::move(payload);
        m.header.payload_len = static_cast<uint32_t>(m.payload.size());
        return conn_->send(m);
    }

    bool expect_ok()
    {
        auto reply = conn_->recv();
        if (reply && reply->header.type == ipc::MessageType::RESP_ERR)
            error_ = ipc::decode_resp_err(reply->payload).value_or(ipc::RespErrPayload{});
        return reply && reply->header.type == ipc::MessageType::RESP_OK;
    }

    ipc::RespErrPayload error_;

    std::unique_ptr<ipc::Connection> conn_;
    ipc::RequestId                   req_id_ = 0;
};

uint32_t subscriber_count(const InprocTopicServer& srv, const std::string& name)
{
    for (const auto& t : srv.topic_snapshot())
        if (t.name == name)
            return t.subscriber_count;
    return 0;
}

LineSeries* line_at(Axes& ax, size_t i)
{
    return dynamic_cast<LineSeries*>(ax.series()[i].get());
}

// Destroys the series and makes a new one at its address.
LineSeries* replace_in_place(LineSeries* s)
{
    std::destroy_at(s);
    return std::construct_at(s);
}

// Drain into the series and apply the thread-safe pending buffers, as the
// main loop does each frame.
void drain_and_commit(InprocTopicServer& srv, Axes& ax)
{
    srv.drain_pending();
    for (const auto& s : ax.series())
        s->commit_pending();
}

class InprocTopicServerTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        auto fig = std::make_unique<Figure>();
        ax_      = &fig->subplot(1, 1, 1);
        fig_id_  = registry_.register_figure(std::move(fig));
        path_    = server_.start(&registry_);
        ASSERT_FALSE(path_.empty());
        panel_ = std::make_unique<ui::topics::TopicsPanel>();
        server_.wire_topics_panel(*panel_, &registry_);
        ASSERT_TRUE(pub_.connect(path_));
    }

    void TearDown() override
    {
        pub_.close();
        server_.stop();
        panel_.reset();
    }

    ScopedRuntimeDir                         runtime_dir_;
    FigureRegistry                           registry_;
    InprocTopicServer                        server_;
    std::unique_ptr<ui::topics::TopicsPanel> panel_;
    RawPublisher                             pub_;
    Axes*                                    ax_     = nullptr;
    uint64_t                                 fig_id_ = 0;
    std::string                              path_;
};

}   // namespace

TEST_F(InprocTopicServerTest, SamplesAreQueuedUntilDrainedOnOwnerThread)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    ASSERT_EQ(ax_->series().size(), 1u);
    LineSeries* ls = line_at(*ax_, 0);
    ASSERT_NE(ls, nullptr);

    ASSERT_TRUE(pub_.publish("a", {1.0, 10.0, 2.0, 20.0, 3.0, 30.0}));
    // RESP_OK is sent after queueing, so the batch is already pending.
    EXPECT_EQ(server_.pending_point_count(), 3u);
    ls->commit_pending();
    EXPECT_EQ(ls->point_count(), 0u) << "server thread must not append to series";

    drain_and_commit(server_, *ax_);
    EXPECT_EQ(server_.pending_point_count(), 0u);
    ASSERT_EQ(ls->point_count(), 3u);
    EXPECT_FLOAT_EQ(ls->x_data()[2], 3.0f);
    EXPECT_FLOAT_EQ(ls->y_data()[2], 30.0f);
}

TEST_F(InprocTopicServerTest, SubscriptionFollowsSeriesAfterIndexShift)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(pub_.declare("b"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    ASSERT_TRUE(panel_->submit_subscribe("b", fig_id_, 0));
    ASSERT_EQ(ax_->series().size(), 2u);
    LineSeries* lb = line_at(*ax_, 1);

    // Remove "a"'s series: "b"'s series moves from index 1 to 0.
    ASSERT_TRUE(ax_->remove_series(0));
    ASSERT_EQ(ax_->series().size(), 1u);
    ASSERT_EQ(line_at(*ax_, 0), lb);

    ASSERT_TRUE(pub_.publish("a", {1.0, 1.0}));
    ASSERT_TRUE(pub_.publish("b", {5.0, 50.0, 6.0, 60.0}));
    drain_and_commit(server_, *ax_);

    // Only "b"'s samples land in "b"'s series.
    ASSERT_EQ(lb->point_count(), 2u);
    EXPECT_FLOAT_EQ(lb->y_data()[0], 50.0f);

    // The orphaned "a" subscription was dropped; "b" stays.
    EXPECT_EQ(subscriber_count(server_, "a"), 0u);
    EXPECT_EQ(subscriber_count(server_, "b"), 1u);
}

// The allocator often gives a new series the address of the one just deleted.
TEST_F(InprocTopicServerTest, ASeriesAtADeletedOnesAddressGetsNoneOfItsSamples)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(pub_.declare("b"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    // "a"'s samples are on their way when its series goes.
    ASSERT_TRUE(pub_.publish("a", {1.0, 1.0}));
    LineSeries* own = replace_in_place(line_at(*ax_, 0));
    own->append(5.0, 50.0);
    drain_and_commit(server_, *ax_);
    ASSERT_TRUE(pub_.publish("a", {2.0, 2.0}));
    drain_and_commit(server_, *ax_);
    ASSERT_EQ(own->point_count(), 1u);
    EXPECT_FLOAT_EQ(own->y_data()[0], 50.0f);

    // The same with another topic's series there.
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    LineSeries* b = replace_in_place(line_at(*ax_, 1));
    ASSERT_EQ(server_.bind_topic("b", fig_id_, 0, *b), TopicBindingProvider::Result::Subscribed);
    ASSERT_TRUE(pub_.publish("a", {3.0, 3.0}));
    ASSERT_TRUE(pub_.publish("b", {6.0, 60.0}));
    drain_and_commit(server_, *ax_);
    ASSERT_EQ(b->point_count(), 1u);
    EXPECT_FLOAT_EQ(b->y_data()[0], 60.0f);
    EXPECT_EQ(subscriber_count(server_, "a"), 0u);
    EXPECT_EQ(subscriber_count(server_, "b"), 1u);
}

// Also when its publisher is silent: the next frame notices, not the next sample.
TEST_F(InprocTopicServerTest, ADeletedSeriesIsUnsubscribedWithoutANewSample)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    EXPECT_EQ(subscriber_count(server_, "a"), 2u);

    ASSERT_TRUE(ax_->remove_series(0));
    server_.drain_pending();
    EXPECT_EQ(subscriber_count(server_, "a"), 1u);

    registry_.unregister_figure(fig_id_);
    ax_ = nullptr;
    server_.drain_pending();
    EXPECT_EQ(subscriber_count(server_, "a"), 0u);
}

// Undo of the delete puts the line back as it was, as a series of its own: with
// its samples and those that came since, live again, and without those of a line
// plotted meanwhile or later.
TEST_F(InprocTopicServerTest, UndoOfADeletedSeriesIsLiveAgain)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(pub_.declare("b"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    ASSERT_TRUE(pub_.publish("a", {1.0, 10.0, 2.0, 20.0}));
    drain_and_commit(server_, *ax_);

    UndoManager      undo;
    series_ops::Host host;
    host.undo       = &undo;
    host.figure_ids = [this] { return std::vector<FigureId>{fig_id_}; };
    host.figure     = [this](FigureId id) { return registry_.get(id); };
    host.remove     = [](AxesBase* owner, Series* series)
    {
        for (size_t i = 0; i < owner->series().size(); ++i)
            if (owner->series()[i].get() == series)
            {
                owner->remove_series(i);
                return;
            }
    };
    ASSERT_EQ(series_ops::remove_series(host, {{{fig_id_, ax_}, line_at(*ax_, 0)}}, "Delete"), 1u);
    ASSERT_TRUE(ax_->series().empty());
    drain_and_commit(server_, *ax_);   // the next frame
    ASSERT_TRUE(panel_->submit_subscribe("b", fig_id_, 0));
    ASSERT_TRUE(pub_.publish("a", {2.5, 25.0}));
    drain_and_commit(server_, *ax_);
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(ax_->series().size(), 2u);
    LineSeries* a = line_at(*ax_, 0);
    LineSeries* b = line_at(*ax_, 1);
    EXPECT_EQ(a->label(), "a");
    EXPECT_EQ(a->data_binding(), "topic://a");
    drain_and_commit(server_, *ax_);
    EXPECT_EQ(subscriber_count(server_, "a"), 1u);

    ASSERT_TRUE(pub_.publish("a", {3.0, 30.0}));
    ASSERT_TRUE(pub_.publish("b", {5.0, 50.0}));
    drain_and_commit(server_, *ax_);
    ASSERT_EQ(a->point_count(), 4u);
    EXPECT_FLOAT_EQ(a->y_data()[1], 20.0f);
    EXPECT_FLOAT_EQ(a->y_data()[2], 25.0f);
    EXPECT_FLOAT_EQ(a->y_data()[3], 30.0f);
    ASSERT_EQ(b->point_count(), 1u);
    EXPECT_FLOAT_EQ(b->y_data()[0], 50.0f);
}

// A second program with the same topic name is told so, and neither it nor a
// client that declared nothing gets samples into the plot of the first.
TEST_F(InprocTopicServerTest, OnlyThePublisherThatDeclaredATopicPublishesToIt)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    RawPublisher second;
    ASSERT_TRUE(second.connect(path_));
    EXPECT_FALSE(second.declare("a"));
    EXPECT_EQ(second.last_error().code, 409u);
    EXPECT_NE(second.last_error().message.find("'a'"), std::string::npos)
        << second.last_error().message;
    EXPECT_FALSE(second.publish("a", {9.0, 9.0}));
    EXPECT_EQ(second.last_error().code, 409u);

    ASSERT_TRUE(pub_.publish("a", {1.0, 10.0}));
    drain_and_commit(server_, *ax_);
    EXPECT_EQ(line_at(*ax_, 0)->point_count(), 1u);

    // Free again once the first one is gone.
    pub_.close();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool       taken    = false;
    while (!(taken = second.declare("a")) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_TRUE(taken);
    EXPECT_TRUE(second.publish("a", {2.0, 20.0}));
}

// A publisher that starts again and counts x from 0: no line back from the
// last old sample to the first new one.
TEST_F(InprocTopicServerTest, AGapBeforeThePublisherThatStartsAgain)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    ASSERT_TRUE(pub_.publish("a", {8.0, 80.0, 9.0, 90.0}));
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(pub_.publish("a", {0.0, 1.0}));
    ASSERT_TRUE(pub_.publish("a", {1.0, 2.0}));
    drain_and_commit(server_, *ax_);
    LineSeries* ls = line_at(*ax_, 0);
    ASSERT_EQ(ls->point_count(), 5u);
    EXPECT_FLOAT_EQ(ls->y_data()[1], 90.0f);
    EXPECT_TRUE(std::isnan(ls->y_data()[2]));
    EXPECT_FLOAT_EQ(ls->y_data()[3], 1.0f);
}

// A client that does not read its answers, or stops in the middle of a message,
// holds up neither the other publishers nor stop().
TEST_F(InprocTopicServerTest, ASilentClientHoldsNobodyUp)
{
    RawPublisher deaf;
    ASSERT_TRUE(deaf.connect(path_));
    ASSERT_TRUE(deaf.declare("deaf"));
    std::atomic<bool> sent{false};
    std::thread       flood(
        [&]
        {
            // Many times what a socket holds of the answers.
            for (int i = 0; i < 20000; ++i)
                if (!deaf.publish_unread("deaf", {double(i), 1.0}))
                    break;
            sent = true;
        });
    RawPublisher half;
    ASSERT_TRUE(half.connect(path_));
    ASSERT_TRUE(half.send_part_of_a_message());

    ASSERT_TRUE(pub_.declare("a"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!sent && std::chrono::steady_clock::now() < deadline)
    {
        const auto t0 = std::chrono::steady_clock::now();
        ASSERT_TRUE(pub_.publish("a", {1.0, 1.0}));
        EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(1));
    }
    EXPECT_TRUE(sent);
    const auto t0 = std::chrono::steady_clock::now();
    server_.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(2));
    flood.join();
}

TEST_F(InprocTopicServerTest, AnUnknownRequestIsAnswered)
{
    EXPECT_FALSE(pub_.request(static_cast<ipc::MessageType>(0x7777), {}));
    EXPECT_EQ(pub_.last_error().code, 501u);
}

TEST_F(InprocTopicServerTest, UnregisteredFigureDropsSubscription)
{
    ASSERT_TRUE(pub_.declare("a"));
    ASSERT_TRUE(panel_->submit_subscribe("a", fig_id_, 0));
    EXPECT_EQ(subscriber_count(server_, "a"), 1u);

    registry_.unregister_figure(fig_id_);
    ax_ = nullptr;

    ASSERT_TRUE(pub_.publish("a", {1.0, 1.0}));
    server_.drain_pending();   // must not touch the freed figure
    EXPECT_EQ(subscriber_count(server_, "a"), 0u);
}

TEST_F(InprocTopicServerTest, PanelIsUpdatedAndUnwiredOnDestruction)
{
    std::atomic<int> calls{0};
    auto             count = [&]() { calls.fetch_add(1); };

    ASSERT_TRUE(pub_.declare("a"));
    EXPECT_TRUE(panel_->has_subscribe_callback());

    // Destroy the panel while the server keeps running (window closed).
    panel_.reset();

    // Further topic changes on the worker must not call into the freed panel.
    ASSERT_TRUE(pub_.declare("b"));
    pub_.close();   // disconnect -> notify on the worker thread

    // The server still accepts a new change callback after unwiring.
    server_.set_topic_changed_fn(count);
    RawPublisher p2;
    ASSERT_TRUE(p2.connect(path_));
    ASSERT_TRUE(p2.declare("c"));
    // notify runs on the worker right after RESP_OK; wait for it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (calls.load() == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_GE(calls.load(), 1);
    p2.close();
    server_.stop();
}

// The rows had the order of a hash table, and another one after each new topic.
TEST(TopicsPanel, TopicsAreSortedByName)
{
    ui::topics::TopicsPanel          panel;
    std::vector<ipc::TopicInfoEntry> topics(3);
    topics[0].name = "motor/speed";
    topics[1].name = "imu/accel_y";
    topics[2].name = "imu/accel_x";
    panel.set_topics(topics);
    EXPECT_EQ(panel.topic_names(),
              (std::vector<std::string>{"imu/accel_x", "imu/accel_y", "motor/speed"}));
}

// The open panel is drawn once a second also in a window at rest.
TEST(TopicsPanel, AsksForARedrawWhileItIsOpen)
{
    ui::topics::TopicsPanel panel;
    panel.set_list_request_callback([] {});
    EXPECT_FALSE(panel.take_redraw()) << "closed";
    panel.set_visible(true);
    EXPECT_TRUE(panel.take_redraw());
    EXPECT_FALSE(panel.take_redraw()) << "not every frame";
}

TEST_F(InprocTopicServerTest, StopUnwiresLivePanel)
{
    server_.stop();
    EXPECT_FALSE(panel_->has_subscribe_callback());
    // Destroying the panel after stop() must not call back into the server.
    panel_.reset();
}

TEST_F(InprocTopicServerTest, PanelSubscriptionRecordsTopicBinding)
{
    ASSERT_TRUE(pub_.declare("imu/accel_x"));
    ASSERT_TRUE(panel_->submit_subscribe("imu/accel_x", fig_id_, 0));
    ASSERT_EQ(ax_->series().size(), 1u);
    EXPECT_EQ(ax_->series()[0]->data_binding(), "topic://imu/accel_x");
}

// Layout bindings: a series opened from a layout before its publisher starts
// receives samples once the topic is declared (pending subscription).
TEST_F(InprocTopicServerTest, LayoutBindingWaitsForTopicDeclare)
{
    LineSeries& ls = ax_->line();
    EXPECT_EQ(server_.bind_topic("late", fig_id_, 0, ls), TopicBindingProvider::Result::Pending);
    EXPECT_EQ(ax_->series().size(), 1u) << "bind_topic must reuse the series, not add one";

    ASSERT_TRUE(pub_.declare("late"));
    EXPECT_EQ(subscriber_count(server_, "late"), 1u);
    ASSERT_TRUE(pub_.publish("late", {1.0, 10.0, 2.0, 20.0}));
    drain_and_commit(server_, *ax_);
    ASSERT_EQ(ls.point_count(), 2u);
    EXPECT_FLOAT_EQ(ls.y_data()[1], 20.0f);
}

TEST_F(InprocTopicServerTest, LayoutBindingToDeclaredTopicGetsRetainedSamples)
{
    ASSERT_TRUE(pub_.declare("now"));
    ASSERT_TRUE(pub_.publish("now", {1.0, 5.0}));
    LineSeries& ls = ax_->line();
    EXPECT_EQ(server_.bind_topic("now", fig_id_, 0, ls), TopicBindingProvider::Result::Subscribed);
    ls.commit_pending();
    ASSERT_EQ(ls.point_count(), 1u);
    EXPECT_FLOAT_EQ(ls.y_data()[0], 5.0f);

    // A series that is not in the figure cannot be bound.
    LineSeries stray;
    EXPECT_EQ(server_.bind_topic("now", fig_id_, 0, stray),
              TopicBindingProvider::Result::Unavailable);
    EXPECT_EQ(server_.bind_topic("now", 9999, 0, ls), TopicBindingProvider::Result::Unavailable);
}

// An idle main loop is told once that samples wait, and again after it took them.
TEST_F(InprocTopicServerTest, WakesTheOwnerWhenSamplesArrive)
{
    std::atomic<int>  wakes{0};
    InprocTopicServer server;
    server.set_wake_fn([&]() { ++wakes; });
    server_.stop();
    const std::string path = server.start(&registry_);
    ASSERT_FALSE(path.empty());
    ui::topics::TopicsPanel panel;
    server.wire_topics_panel(panel, &registry_);
    RawPublisher pub;
    ASSERT_TRUE(pub.connect(path));
    ASSERT_TRUE(pub.declare("a"));
    ASSERT_TRUE(pub.publish("a", {1.0, 1.0}));
    EXPECT_EQ(wakes, 0) << "nobody shows this topic";

    ASSERT_TRUE(panel.submit_subscribe("a", fig_id_, 0));
    drain_and_commit(server, *ax_);
    ASSERT_TRUE(pub.publish("a", {2.0, 2.0}));
    ASSERT_TRUE(pub.publish("a", {3.0, 3.0}));
    EXPECT_EQ(wakes, 1);
    drain_and_commit(server, *ax_);
    ASSERT_TRUE(pub.publish("a", {4.0, 4.0}));
    EXPECT_EQ(wakes, 2);
    pub.close();
    server.stop();
}
