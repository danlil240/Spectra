// Regression tests for daemon fixes: series removal / topic re-indexing,
// subplot grid tracking, bounded topic streaming and topic stride validation.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include <cmath>
#include <span>
#include <vector>

#include "daemon/figure_store.hpp"
#include "daemon/topic_registry.hpp"

using spectra::daemon::FigureStore;
using spectra::daemon::TopicRegistry;
using spectra::daemon::TopicSubscription;
namespace ipc = spectra::ipc;

namespace
{

// A copy of a span of floats (std::vector has no span constructor).
std::vector<float> floats(std::span<const float> s)
{
    return std::vector<float>(s.begin(), s.end());
}

}   // namespace

// ─── FigureStore::remove_series ─────────────────────────────────────────────

TEST(BugfixDaemonAgent, RemoveSeriesInRangeShiftsAndBumpsRevision)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t a = 0;
    uint32_t b = 0;
    model.add_series_with_diff(fid, "a", "line", 0, a);
    model.add_series_with_diff(fid, "b", "line", 0, b);
    ASSERT_EQ(a, 0u);
    ASSERT_EQ(b, 1u);

    auto rev     = model.revision();
    bool removed = false;
    auto op      = model.remove_series(fid, 0, &removed);
    EXPECT_TRUE(removed);
    EXPECT_EQ(op.type, ipc::DiffOp::Type::REMOVE_SERIES);
    EXPECT_EQ(op.series_index, 0u);
    EXPECT_GT(model.revision(), rev);

    const auto* fig = model.live_figure(fid);
    ASSERT_NE(fig, nullptr);
    ASSERT_EQ(fig->axes().size(), 1u);
    ASSERT_EQ(fig->axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig->axes()[0]->series()[0]->label(), "b");
}

TEST(BugfixDaemonAgent, RemoveSeriesOutOfRangeIsNoOp)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_series(fid, "a", "line");

    auto rev     = model.revision();
    bool removed = true;
    model.remove_series(fid, 5, &removed);
    EXPECT_FALSE(removed);
    EXPECT_EQ(model.revision(), rev);

    removed = true;
    model.remove_series(fid + 100, 0, &removed);
    EXPECT_FALSE(removed);
    EXPECT_EQ(model.revision(), rev);

    // Default argument keeps the old call form source-compatible.
    model.remove_series(fid, 9);
    EXPECT_EQ(model.revision(), rev);
}

// ─── FigureStore::get_grid ──────────────────────────────────────────────────

TEST(BugfixDaemonAgent, GetGridReflectsGrownGrid)
{
    FigureStore model;
    auto        fid  = model.create_figure("f");
    int32_t     rows = 0;
    int32_t     cols = 0;
    ASSERT_TRUE(model.get_grid(fid, rows, cols));
    EXPECT_EQ(rows, 1);
    EXPECT_EQ(cols, 1);

    model.set_grid(fid, 2, 1);
    ASSERT_TRUE(model.get_grid(fid, rows, cols));
    EXPECT_EQ(rows, 2);
    EXPECT_EQ(cols, 1);

    EXPECT_FALSE(model.get_grid(fid + 1, rows, cols));
}

// ─── FigureStore::append_series_data rolling window ─────────────────────────

TEST(BugfixDaemonAgent, AppendSeriesDataUnboundedByDefault)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t si = 0;
    model.add_series_with_diff(fid, "s", "line", 0, si);

    for (int i = 0; i < 10; ++i)
        model.append_series_data(fid, si, {float(i), float(i)});
    auto op = model.append_series_data(fid, si, {10.0f, 10.0f});
    // The op carries the appended point; the model keeps all eleven.
    EXPECT_EQ(op.type, ipc::DiffOp::Type::APPEND_SERIES_DATA);
    EXPECT_EQ(op.data.size(), 2u);
    EXPECT_EQ(op.f3, 0.0);
    EXPECT_EQ(op.f4, 11.0);
    const auto* s = dynamic_cast<const spectra::LineSeries*>(
        model.live_figure(fid)->axes()[0]->series()[0].get());
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->x_data().size() + s->y_data().size(), 22u);
}

TEST(BugfixDaemonAgent, AppendSeriesDataTrimsToMaxPoints2D)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t si = 0;
    model.add_series_with_diff(fid, "s", "line", 0, si);

    ipc::DiffOp op;
    for (int i = 0; i < 10; ++i)
        op = model.append_series_data(fid, si, {float(i), float(i * 10)}, 4);

    EXPECT_EQ(op.data, (std::vector<float>{9, 90}));
    EXPECT_EQ(op.f3, 4.0);
    EXPECT_EQ(op.f4, 4.0);
    // Newest four points, still x/y aligned.
    const auto* s = dynamic_cast<const spectra::LineSeries*>(
        model.live_figure(fid)->axes()[0]->series()[0].get());
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->point_count(), 4u);
    EXPECT_EQ(floats(s->x_data()), (std::vector<float>{6, 7, 8, 9}));
    EXPECT_EQ(floats(s->y_data()), (std::vector<float>{60, 70, 80, 90}));
}

TEST(BugfixDaemonAgent, AppendSeriesDataTrimsToMaxPoints3D)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid, 0, 1, 0, 1, true);
    uint32_t si = 0;
    model.add_series_with_diff(fid, "s", "line3d", 0, si);

    // One call with 5 points, window of 2.
    model.append_series_data(fid, si, {0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4}, 2);
    const auto* s = dynamic_cast<const spectra::LineSeries3D*>(
        model.live_figure(fid)->all_axes()[0]->series()[0].get());
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(floats(s->x_data()), (std::vector<float>{3, 4}));
    EXPECT_EQ(floats(s->y_data()), (std::vector<float>{3, 4}));
    EXPECT_EQ(floats(s->z_data()), (std::vector<float>{3, 4}));
}

// ─── Topic-fed axes follow their data ───────────────────────────────────────

TEST(TopicFollow, FitsAxesOnlyWhileFollowing)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid);   // autoscaled, no explicit limits
    uint32_t si = 0;
    model.add_series_with_diff(fid, "s", "line", 0, si);
    model.append_series_data(fid, si, {0.0f, -2.0f, 10.0f, 8.0f});

    // Not following: no refit, the axes stays autoscaled.
    EXPECT_TRUE(model.fit_followed_axes(fid, 0).empty());

    model.set_follow_data(fid, 0, true);
    auto ops = model.fit_followed_axes(fid, 0);
    ASSERT_EQ(ops.size(), 1u);
    EXPECT_EQ(ops[0].type, ipc::DiffOp::Type::SET_AXIS_LIMITS);
    double x0, x1, y0, y1;
    ASSERT_TRUE(model.get_axis_limits(fid, 0, x0, x1, y0, y1));
    EXPECT_DOUBLE_EQ(x0, -0.5);   // 5% padding of 0..10
    EXPECT_DOUBLE_EQ(x1, 10.5);
    EXPECT_DOUBLE_EQ(y0, -2.5);   // 5% padding of -2..8
    EXPECT_DOUBLE_EQ(y1, 8.5);

    // Same data again: limits already fit, nothing to send.
    EXPECT_TRUE(model.fit_followed_axes(fid, 0).empty());

    // Setting limits by hand stops following.
    model.set_follow_data(fid, 0, false);
    EXPECT_FALSE(model.follows_data(fid, 0));
    model.append_series_data(fid, si, {100.0f, 100.0f});
    EXPECT_TRUE(model.fit_followed_axes(fid, 0).empty());
}

TEST(TopicFollow, Fits3DAxesIncludingZ)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid, true);   // autoscaled: z is fitted too
    uint32_t si = 0;
    model.add_series_with_diff(fid, "s", "line3d", 0, si);
    model.append_series_data(fid, si, {0, 0, 0, 2, 4, 6});
    model.set_follow_data(fid, 0, true);

    auto ops = model.fit_followed_axes(fid, 0);
    ASSERT_EQ(ops.size(), 2u);
    EXPECT_EQ(ops[1].type, ipc::DiffOp::Type::SET_AXIS_ZLIMITS);
    EXPECT_DOUBLE_EQ(ops[1].f1, -0.3);
    EXPECT_DOUBLE_EQ(ops[1].f2, 6.3);
}

TEST(TopicFollow, IgnoresOtherAxesAndNonFiniteData)
{
    FigureStore model;
    auto        fid = model.create_figure("f");
    model.add_axes(fid);
    model.add_axes(fid);
    uint32_t a = 0, b = 0;
    model.add_series_with_diff(fid, "a", "line", 0, a);
    model.add_series_with_diff(fid, "b", "line", 1, b);
    model.append_series_data(fid, a, {1.0f, 1.0f, NAN, 50.0f});
    model.append_series_data(fid, b, {1000.0f, 1000.0f});
    model.set_follow_data(fid, 0, true);

    ASSERT_EQ(model.fit_followed_axes(fid, 0).size(), 1u);
    double x0, x1, y0, y1;
    ASSERT_TRUE(model.get_axis_limits(fid, 0, x0, x1, y0, y1));
    // One finite x value; y spans 1..50. Axes 1's data is not included.
    EXPECT_DOUBLE_EQ(x0, 0.5);
    EXPECT_DOUBLE_EQ(x1, 1.5);
    EXPECT_LT(y1, 60.0);
}

// ─── TopicRegistry::on_series_removed ───────────────────────────────────────

TEST(BugfixDaemonAgent, SeriesRemovalReindexesTopicSubscriptions)
{
    TopicRegistry reg;
    reg.declare("t0", ipc::TopicKind::Scalar2D, "", 16, 1);
    reg.declare("t1", ipc::TopicKind::Scalar2D, "", 16, 1);
    reg.declare("other", ipc::TopicKind::Scalar2D, "", 16, 1);

    ASSERT_TRUE(reg.subscribe("t0", TopicSubscription{7, 0, 0}));
    ASSERT_TRUE(reg.subscribe("t1", TopicSubscription{7, 0, 1}));
    ASSERT_TRUE(reg.subscribe("other", TopicSubscription{8, 0, 1}));   // other figure

    reg.on_series_removed(7, 0);

    std::vector<TopicSubscription> subs;
    ASSERT_TRUE(reg.publish("t0", {1.0, 2.0}, nullptr, &subs));
    EXPECT_TRUE(subs.empty());   // removed series no longer receives data

    ASSERT_TRUE(reg.publish("t1", {1.0, 2.0}, nullptr, &subs));
    ASSERT_EQ(subs.size(), 1u);
    EXPECT_EQ(subs[0].figure_id, 7u);
    EXPECT_EQ(subs[0].series_index, 0u);   // shifted down with the model

    ASSERT_TRUE(reg.publish("other", {1.0, 2.0}, nullptr, &subs));
    ASSERT_EQ(subs.size(), 1u);
    EXPECT_EQ(subs[0].series_index, 1u);   // different figure untouched
}

// ─── TopicRegistry stride validation ────────────────────────────────────────

TEST(BugfixDaemonAgent, PublishRejectsMisalignedSamples)
{
    TopicRegistry reg;
    reg.declare("imu", ipc::TopicKind::Scalar2D, "", 16, 1);

    EXPECT_FALSE(reg.publish("imu", {1.0, 2.0, 3.0}, nullptr, nullptr));
    ASSERT_TRUE(reg.publish("imu", {1.0, 2.0}, nullptr, nullptr));

    std::vector<double> retained;
    ASSERT_TRUE(reg.subscribe("imu", TopicSubscription{1, 0, 0}, nullptr, &retained));
    EXPECT_EQ(retained, (std::vector<double>{1.0, 2.0}));

    auto infos = reg.snapshot();
    ASSERT_EQ(infos.size(), 1u);
    EXPECT_EQ(infos[0].total_samples, 1u);
}

TEST(BugfixDaemonAgent, RedeclareWithDifferentKindDropsRing)
{
    TopicRegistry reg;
    reg.declare("pos", ipc::TopicKind::Scalar2D, "", 16, 1);
    ASSERT_TRUE(reg.publish("pos", {1.0, 2.0, 3.0, 4.0}, nullptr, nullptr));
    reg.on_client_disconnect(1);

    // Reclaimed by a new publisher as a 3D topic: old 2D samples must not be
    // replayed with a stride of 3.
    EXPECT_EQ(reg.declare("pos", ipc::TopicKind::Scalar3D, "", 16, 2),
              TopicRegistry::DeclareResult::ReclaimedByOwner);
    std::vector<double> retained;
    ASSERT_TRUE(reg.subscribe("pos", TopicSubscription{1, 0, 0}, nullptr, &retained));
    EXPECT_TRUE(retained.empty());

    ASSERT_TRUE(reg.publish("pos", {1.0, 2.0, 3.0}, nullptr, nullptr));
    ASSERT_TRUE(reg.subscribe("pos", TopicSubscription{1, 0, 0}, nullptr, &retained));
    EXPECT_EQ(retained, (std::vector<double>{1.0, 2.0, 3.0}));
}

TEST(BugfixDaemonAgent, RedeclareSameKindKeepsRing)
{
    TopicRegistry reg;
    reg.declare("pos", ipc::TopicKind::Scalar2D, "", 16, 1);
    ASSERT_TRUE(reg.publish("pos", {1.0, 2.0}, nullptr, nullptr));
    reg.on_client_disconnect(1);
    reg.declare("pos", ipc::TopicKind::Scalar2D, "", 16, 2);

    std::vector<double> retained;
    ASSERT_TRUE(reg.subscribe("pos", TopicSubscription{1, 0, 0}, nullptr, &retained));
    EXPECT_EQ(retained, (std::vector<double>{1.0, 2.0}));
}

// A publisher that starts again behind the last sample of the one before gets a
// break before its first sample, once; one that goes on forward gets none.
TEST(BugfixDaemonAgent, RedeclareBehindTheLastSampleLeavesAGap)
{
    TopicRegistry reg;
    reg.declare("t", ipc::TopicKind::Scalar3D, "", 16, 1);
    std::vector<double> gap{1.0};
    ASSERT_TRUE(reg.publish("t", {8.0, 1.0, 1.0}, nullptr, nullptr, 0, &gap));
    EXPECT_TRUE(gap.empty());
    reg.declare("t", ipc::TopicKind::Scalar3D, "", 16, 1);
    ASSERT_TRUE(reg.publish("t", {9.0, 1.0, 1.0}, nullptr, nullptr, 0, &gap));
    EXPECT_TRUE(gap.empty());

    reg.on_client_disconnect(1);
    reg.declare("t", ipc::TopicKind::Scalar3D, "", 16, 2);
    ASSERT_TRUE(reg.publish("t", {0.5, 2.0, 2.0}, nullptr, nullptr, 0, &gap));
    ASSERT_EQ(gap.size(), 3u);
    EXPECT_EQ(gap[0], 0.5);
    EXPECT_TRUE(std::isnan(gap[1]) && std::isnan(gap[2]));
    ASSERT_TRUE(reg.publish("t", {0.2, 2.0, 2.0}, nullptr, nullptr, 0, &gap));
    EXPECT_TRUE(gap.empty());

    // A plot opened later has the break too.
    std::vector<double> retained;
    ASSERT_TRUE(reg.subscribe("t", TopicSubscription{1, 0, 0}, nullptr, &retained));
    ASSERT_EQ(retained.size(), 15u);
    EXPECT_TRUE(std::isnan(retained[7]));
    EXPECT_EQ(reg.snapshot()[0].total_samples, 4u);
}

TEST(BugfixDaemonAgent, RingCapacityQuery)
{
    TopicRegistry reg;
    EXPECT_FALSE(reg.ring_capacity_of("x").has_value());
    reg.declare("x", ipc::TopicKind::Scalar2D, "", 0, 1);
    EXPECT_EQ(reg.ring_capacity_of("x").value_or(0), 4096u);
    reg.declare("y", ipc::TopicKind::Scalar2D, "", 32, 1);
    EXPECT_EQ(reg.ring_capacity_of("y").value_or(0), 32u);
}
