// Unit tests for the spectra-px4 derived signals and user formulas: the pure
// math (quaternion to Euler, resampling, norms, tracking error), the built-in
// derived-signal table, the formula parser and evaluator, and their use through
// Px4LogFields, the built-in Attitude Tracking preset and the session file.
//
// No GPU, no ImGui context, no network.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"
#include "ulog_builder.hpp"
#include "io/logs/ulog_log_reader.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

using namespace spectra::px4;
namespace fs = std::filesystem;

namespace
{

constexpr double kPi = 3.14159265358979323846;

// q = [w, x, y, z] of the ZYX Euler angles (degrees).
std::array<double, 4> quat_from_euler_deg(double roll, double pitch, double yaw)
{
    const double r  = roll * kPi / 360.0;
    const double p  = pitch * kPi / 360.0;
    const double y  = yaw * kPi / 360.0;
    const double cr = std::cos(r);
    const double sr = std::sin(r);
    const double cp = std::cos(p);
    const double sp = std::sin(p);
    const double cy = std::cos(y);
    const double sy = std::sin(y);
    return {cr * cp * cy + sr * sp * sy,
            sr * cp * cy - cr * sp * sy,
            cr * sp * cy + sr * cp * sy,
            cr * cp * sy - sr * sp * cy};
}

std::array<float, 4> quat_f(double roll, double pitch, double yaw)
{
    const auto q = quat_from_euler_deg(roll, pitch, yaw);
    return {static_cast<float>(q[0]),
            static_cast<float>(q[1]),
            static_cast<float>(q[2]),
            static_cast<float>(q[3])};
}

// A directory under the system temp dir, removed on destruction.
class TempDir
{
   public:
    explicit TempDir(const std::string& name)
        : dir_(fs::temp_directory_path() / ("spectra_px4_derived_" + name))
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    std::string path(const std::string& leaf) const { return (dir_ / leaf).string(); }

   private:
    fs::path dir_;
};

template <size_t N>
void add_row(ULogBuilder& b, uint16_t msg_id, double t_s, const std::array<float, N>& v)
{
    b.add_data(msg_id,
               static_cast<uint64_t>(std::llround(t_s * 1e6)),
               reinterpret_cast<const uint8_t*>(v.data()),
               sizeof(float) * N);
}

// A log with the topics a real PX4 flight logs: quaternions only (no Euler
// fields), a setpoint at other times, local position, thrust.
//   estimate  t = 1, 2, 3 s : roll 10, 20, 30; pitch 5; yaw 40, 50, 60
//   setpoint  t = 0.5, 1.5, 2.5 s: roll 5, 15, 25; pitch 0; yaw 40, 50, 60
std::string write_flight_log(const std::string& path,
                             bool               with_attitude = true,
                             bool               with_setpoint = true)
{
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float[4] q");
    b.add_format("vehicle_attitude_setpoint:uint64_t timestamp;float[4] q_d");
    b.add_format("vehicle_local_position:uint64_t timestamp;float x;float vx;float vy;float vz");
    b.add_format("vehicle_local_position_setpoint:uint64_t timestamp;float x");
    b.add_format("vehicle_thrust_setpoint:uint64_t timestamp;float[3] xyz");
    if (with_attitude)
        b.add_subscription(0, 1, "vehicle_attitude");
    if (with_setpoint)
        b.add_subscription(0, 2, "vehicle_attitude_setpoint");
    b.add_subscription(0, 3, "vehicle_local_position");
    b.add_subscription(0, 4, "vehicle_local_position_setpoint");
    b.add_subscription(0, 5, "vehicle_thrust_setpoint");
    for (int i = 0; i < 3; ++i)
    {
        const double fi = static_cast<double>(i);
        if (with_attitude)
            add_row(b, 1, 1.0 + fi, quat_f(10.0 + 10.0 * fi, 5.0, 40.0 + 10.0 * fi));
        if (with_setpoint)
            add_row(b, 2, 0.5 + fi, quat_f(5.0 + 10.0 * fi, 0.0, 40.0 + 10.0 * fi));
        add_row(b,
                3,
                1.0 + fi,
                std::array<float, 4>{1.0f + static_cast<float>(i), 3.0f, 4.0f, 12.0f});
        add_row(b, 4, 0.5 + fi, std::array<float, 1>{2.0f + static_cast<float>(i)});
        add_row(b, 5, 1.0 + fi, std::array<float, 3>{0.3f, 0.4f, 0.0f});
    }
    return b.write_to_file(path);
}

const spectra::LineSeries* find_line(const spectra::Figure& fig, const std::string& label)
{
    for (const auto& ax : fig.axes())
        if (ax)
            for (const auto& s : ax->series())
                if (auto* l = dynamic_cast<const spectra::LineSeries*>(s.get());
                    l && l->label() == label)
                    return l;
    return nullptr;
}

// Draws a built-in preset; returns how many subplots it made.
size_t draw_builtin(spectra::Figure& fig, const char* name, const Px4LogFields& log)
{
    Px4Session  s;
    std::string err;
    EXPECT_TRUE(s.from_json_text(find_builtin_preset(name)->json, err)) << err;
    return plot_px4_preset(fig, s.groups, log).groups;
}

float y_at(const spectra::LineSeries& l, size_t i)
{
    return l.y_offset() + l.y_data()[i];
}

bool contains(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

}   // namespace

// ---------------------------------------------------------------------------
// Pure math
// ---------------------------------------------------------------------------

TEST(Px4DerivedMath, IdentityQuaternionIsZeroEuler)
{
    const EulerDeg e = quaternion_to_euler_deg(1.0, 0.0, 0.0, 0.0);
    EXPECT_NEAR(e.roll, 0.0, 1e-12);
    EXPECT_NEAR(e.pitch, 0.0, 1e-12);
    EXPECT_NEAR(e.yaw, 0.0, 1e-12);
}

TEST(Px4DerivedMath, EulerRoundTripsThroughTheQuaternion)
{
    const double cases[][3] = {{30.0, 0.0, 0.0},
                               {0.0, -45.0, 0.0},
                               {0.0, 0.0, 90.0},
                               {10.0, 20.0, 30.0},
                               {-170.0, 15.0, 175.0},
                               {60.0, -80.0, -120.0}};
    for (const auto& c : cases)
    {
        const auto     q = quat_from_euler_deg(c[0], c[1], c[2]);
        const EulerDeg e = quaternion_to_euler_deg(q[0], q[1], q[2], q[3]);
        EXPECT_NEAR(e.roll, c[0], 1e-9) << c[0] << " " << c[1] << " " << c[2];
        EXPECT_NEAR(e.pitch, c[1], 1e-9) << c[0] << " " << c[1] << " " << c[2];
        EXPECT_NEAR(e.yaw, c[2], 1e-9) << c[0] << " " << c[1] << " " << c[2];
    }
}

TEST(Px4DerivedMath, QuaternionIsNormalisedAndPitchSaturates)
{
    // Not unit length: 2 * (cos 15, sin 15, 0, 0) is still a 30 deg roll.
    const auto     q = quat_from_euler_deg(30.0, 0.0, 0.0);
    const EulerDeg e = quaternion_to_euler_deg(2.0 * q[0], 2.0 * q[1], 2.0 * q[2], 2.0 * q[3]);
    EXPECT_NEAR(e.roll, 30.0, 1e-9);

    // Straight up: sin(pitch) rounds above 1 without the clamp.
    const EulerDeg up = quaternion_to_euler_deg(std::sqrt(0.5), 0.0, std::sqrt(0.5), 0.0);
    EXPECT_NEAR(up.pitch, 90.0, 1e-6);
    EXPECT_FALSE(std::isnan(up.pitch));

    const EulerDeg zero = quaternion_to_euler_deg(0.0, 0.0, 0.0, 0.0);
    EXPECT_TRUE(std::isnan(zero.roll));
    EXPECT_TRUE(std::isnan(zero.pitch));
    EXPECT_TRUE(std::isnan(zero.yaw));
}

TEST(Px4DerivedMath, WrapDegKeepsAnglesInHalfOpenRange)
{
    EXPECT_DOUBLE_EQ(wrap_deg(0.0), 0.0);
    EXPECT_DOUBLE_EQ(wrap_deg(190.0), -170.0);
    EXPECT_DOUBLE_EQ(wrap_deg(-190.0), 170.0);
    EXPECT_DOUBLE_EQ(wrap_deg(180.0), 180.0);
    EXPECT_DOUBLE_EQ(wrap_deg(-180.0), 180.0);
    EXPECT_DOUBLE_EQ(wrap_deg(720.0 + 10.0), 10.0);
    EXPECT_TRUE(std::isnan(wrap_deg(std::nan(""))));
}

TEST(Px4DerivedMath, ResampleHoldHoldsTheLatestSample)
{
    const std::vector<double> t{1.0, 2.0, 4.0};
    const std::vector<double> v{10.0f, 20.0f, 40.0f};
    const std::vector<double> dst{0.5, 1.0, 1.9, 2.0, 3.0, 4.0, 9.0};
    const auto                out = resample_hold({t, v}, dst);
    ASSERT_EQ(out.size(), dst.size());
    EXPECT_TRUE(std::isnan(out[0]));   // before the first sample
    EXPECT_FLOAT_EQ(out[1], 10.0f);
    EXPECT_FLOAT_EQ(out[2], 10.0f);
    EXPECT_FLOAT_EQ(out[3], 20.0f);
    EXPECT_FLOAT_EQ(out[4], 20.0f);
    EXPECT_FLOAT_EQ(out[5], 40.0f);
    EXPECT_FLOAT_EQ(out[6], 40.0f);   // held after the last sample
}

TEST(Px4DerivedMath, ResampleLinearInterpolatesAndDoesNotExtrapolate)
{
    const std::vector<double> t{1.0, 2.0, 4.0};
    const std::vector<double> v{10.0f, 20.0f, 40.0f};
    const std::vector<double> dst{0.5, 1.0, 1.5, 3.0, 4.0, 4.5};
    const auto                out = resample_linear({t, v}, dst);
    ASSERT_EQ(out.size(), dst.size());
    EXPECT_TRUE(std::isnan(out[0]));
    EXPECT_FLOAT_EQ(out[1], 10.0f);
    EXPECT_FLOAT_EQ(out[2], 15.0f);
    EXPECT_FLOAT_EQ(out[3], 30.0f);
    EXPECT_FLOAT_EQ(out[4], 40.0f);   // exactly the last sample
    EXPECT_TRUE(std::isnan(out[5]));

    EXPECT_TRUE(resample_linear({}, dst).size() == dst.size());
    EXPECT_TRUE(std::isnan(resample_linear({}, dst)[0]));
}

TEST(Px4DerivedMath, ResamplingKeepsLargeTimestampsInDouble)
{
    // Boot seconds beyond float resolution: 0.001 s steps at 100000 s.
    const double              base = 100000.0;
    const std::vector<double> t{base, base + 0.001, base + 0.002};
    const std::vector<double> v{0.0f, 1.0f, 2.0f};
    const std::vector<double> dst{base + 0.0005, base + 0.0015};
    const auto                out = resample_linear({t, v}, dst);
    EXPECT_NEAR(out[0], 0.5f, 1e-4f);
    EXPECT_NEAR(out[1], 1.5f, 1e-4f);
}

TEST(Px4DerivedMath, AlignToFirstUsesTheFirstOperandsTimes)
{
    const std::vector<double> ta{0.0, 1.0, 2.0};
    const std::vector<double> va{1.0f, 2.0f, 3.0f};
    const std::vector<double> tb{0.5, 1.5, 2.5};
    const std::vector<double> vb{10.0f, 20.0f, 30.0f};
    const SignalView          ops[] = {{ta, va}, {tb, vb}};
    const auto                cols  = align_to_first(ops);
    ASSERT_EQ(cols.size(), 2u);
    ASSERT_EQ(cols[0].size(), 3u);
    EXPECT_FLOAT_EQ(cols[0][1], 2.0f);
    EXPECT_TRUE(std::isnan(cols[1][0]));   // before b starts
    EXPECT_FLOAT_EQ(cols[1][1], 15.0f);
    EXPECT_FLOAT_EQ(cols[1][2], 25.0f);
}

TEST(Px4DerivedMath, VectorNormOfTwoAndThreeComponents)
{
    const std::vector<double> t{0.0, 1.0};
    const std::vector<double> x{3.0f, 0.0f};
    const std::vector<double> y{4.0f, 0.0f};
    const std::vector<double> z{12.0f, 2.0f};
    std::vector<double>       out_t;
    std::vector<double>       out_v;

    const SignalView xy[] = {{t, x}, {t, y}};
    vector_norm(xy, out_t, out_v);
    ASSERT_EQ(out_v.size(), 2u);
    EXPECT_FLOAT_EQ(out_v[0], 5.0f);
    EXPECT_FLOAT_EQ(out_v[1], 0.0f);

    const SignalView xyz[] = {{t, x}, {t, y}, {t, z}};
    vector_norm(xyz, out_t, out_v);
    ASSERT_EQ(out_v.size(), 2u);
    EXPECT_FLOAT_EQ(out_v[0], 13.0f);
    EXPECT_FLOAT_EQ(out_v[1], 2.0f);
    EXPECT_EQ(out_t, t);
}

TEST(Px4DerivedMath, TrackingErrorHoldsTheSetpointOnTheEstimatesTimes)
{
    const std::vector<double> te{0.0, 1.0, 2.0, 3.0};
    const std::vector<double> ve{1.0f, 1.0f, 2.0f, 2.0f};
    const std::vector<double> ts{0.5, 2.5};
    const std::vector<double> vs{10.0f, 20.0f};
    std::vector<double>       t;
    std::vector<double>       v;
    tracking_error({te, ve}, {ts, vs}, false, t, v);

    // t = 0 has no setpoint yet and is dropped; the setpoint is held, not
    // interpolated.
    ASSERT_EQ(t.size(), 3u);
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0, 3.0}));
    EXPECT_FLOAT_EQ(v[0], 10.0f - 1.0f);
    EXPECT_FLOAT_EQ(v[1], 10.0f - 2.0f);
    EXPECT_FLOAT_EQ(v[2], 20.0f - 2.0f);
}

TEST(Px4DerivedMath, AngleTrackingErrorTakesTheShortWay)
{
    const std::vector<double> t{0.0, 1.0};
    const std::vector<double> est{-179.0f, 170.0f};
    const std::vector<double> sp{179.0f, -170.0f};
    std::vector<double>       out_t;
    std::vector<double>       out_v;
    tracking_error({t, est}, {t, sp}, true, out_t, out_v);
    ASSERT_EQ(out_v.size(), 2u);
    EXPECT_NEAR(out_v[0], -2.0f, 1e-4f);
    EXPECT_NEAR(out_v[1], 20.0f, 1e-4f);
}

// PX4 writes NaN when a setpoint is not in use: the error ends there and starts again
// with the next setpoint.
TEST(Px4DerivedMath, TrackingErrorStopsWhileTheSetpointIsNotInUse)
{
    const std::vector<double> et{0.0, 1.0, 2.0, 3.0, 4.0, 5.0};
    const std::vector<double> ev(6, 1.0);
    const std::vector<double> st{0.0, 2.0, 5.0};
    const std::vector<double> sv{3.0, std::nan(""), 4.0};
    std::vector<double>       t;
    std::vector<double>       v;
    tracking_error({et, ev}, {st, sv}, false, t, v);
    ASSERT_EQ(t, (std::vector<double>{0.0, 1.0, 2.0, 5.0}));
    EXPECT_DOUBLE_EQ(v[1], 2.0);
    EXPECT_TRUE(std::isnan(v[2]));
    EXPECT_DOUBLE_EQ(v[3], 3.0);
}

// The setpoint topic falls silent when PX4 leaves the mode that publishes it.
TEST(Px4DerivedMath, TrackingErrorEndsWithASteadySetpointTopic)
{
    std::vector<double> et, ev, st, sv;
    for (int i = 0; i < 100; ++i)
    {
        et.push_back(0.1 * i);
        ev.push_back(1.0);
        if (i < 20 || i >= 80)
        {
            st.push_back(0.1 * i);
            sv.push_back(2.0);
        }
    }
    std::vector<double> t;
    std::vector<double> v;
    tracking_error({et, ev}, {st, sv}, false, t, v);
    const auto gap = std::find_if(v.begin(), v.end(), [](double x) { return std::isnan(x); });
    ASSERT_NE(gap, v.end());
    EXPECT_NEAR(t[static_cast<size_t>(gap - v.begin())], 2.5, 0.11);
    EXPECT_NEAR(t[static_cast<size_t>(gap - v.begin()) + 1], 8.0, 1e-9);
    EXPECT_NEAR(t.back(), 9.9, 1e-9);
}

TEST(Px4DerivedMath, AnAngleIsBrokenWhereItWraps)
{
    std::vector<double> t{0.0, 1.0, 2.0, 3.0};
    std::vector<double> v{170.0, 179.0, -179.0, -170.0};
    std::vector<double> same_t = t;
    std::vector<double> same_v = v;
    break_at_angle_wraps(same_t, same_v, 0.0);   // not an angle
    EXPECT_EQ(same_v, v);
    break_at_angle_wraps(t, v, 360.0);
    ASSERT_EQ(t, (std::vector<double>{0.0, 1.0, 1.5, 2.0, 3.0}));
    EXPECT_TRUE(std::isnan(v[2]));

    EXPECT_DOUBLE_EQ(angle_full_turn("vehicle_attitude", "yaw_deg"), 360.0);
    EXPECT_DOUBLE_EQ(angle_full_turn("vehicle_attitude", "pitch_deg"), 0.0);
    EXPECT_NEAR(angle_full_turn("vehicle_local_position", "heading"), 2.0 * kPi, 1e-12);
    EXPECT_DOUBLE_EQ(angle_full_turn("vehicle_local_position", "x"), 0.0);
}

TEST(Px4DerivedMath, DropNonFiniteKeepsTimesAndValuesAligned)
{
    std::vector<double> t{0.0, 1.0, 2.0, 3.0};
    std::vector<double> v{1.0f, std::nanf(""), 3.0f, INFINITY};
    drop_non_finite(t, v);
    EXPECT_EQ(t, (std::vector<double>{0.0, 2.0}));
    EXPECT_EQ(v, (std::vector<double>{1.0f, 3.0f}));
}

TEST(Px4DerivedMath, EulerSeriesFollowsTheFirstComponentsTimes)
{
    // Components with their own time vectors: the result is on w's times.
    const std::vector<double> tw{0.0, 1.0, 2.0};
    const std::vector<double> tx{0.0, 1.0, 2.0};
    std::vector<double>       w;
    std::vector<double>       x;
    std::vector<double>       y;
    std::vector<double>       z;
    for (int i = 0; i < 3; ++i)
    {
        const auto q = quat_f(10.0 * (i + 1), 0.0, 0.0);
        w.push_back(q[0]);
        x.push_back(q[1]);
        y.push_back(q[2]);
        z.push_back(q[3]);
    }
    const SignalView    comps[] = {{tw, w}, {tx, x}, {tx, y}, {tx, z}};
    std::vector<double> t;
    std::vector<double> roll;
    std::vector<double> pitch;
    std::vector<double> yaw;
    euler_from_quaternion_series(comps, t, roll, pitch, yaw);
    ASSERT_EQ(roll.size(), 3u);
    EXPECT_NEAR(roll[0], 10.0f, 1e-3f);
    EXPECT_NEAR(roll[2], 30.0f, 1e-3f);
    EXPECT_NEAR(pitch[1], 0.0f, 1e-3f);
    EXPECT_NEAR(yaw[1], 0.0f, 1e-3f);
    EXPECT_EQ(t, tw);
}

// ---------------------------------------------------------------------------
// The built-in table
// ---------------------------------------------------------------------------

TEST(Px4DerivedTable, SignalsAreAddressedByTopicAndName)
{
    EXPECT_NE(find_derived_signal("vehicle_attitude", "roll_deg"), nullptr);
    EXPECT_NE(find_derived_signal("vehicle_attitude_setpoint", "yaw_deg"), nullptr);
    EXPECT_NE(find_derived_signal("vehicle_attitude", "pitch_error_deg"), nullptr);
    EXPECT_NE(find_derived_signal("vehicle_local_position", "speed_h"), nullptr);
    EXPECT_NE(find_derived_signal("vehicle_local_position", "speed_3d"), nullptr);
    EXPECT_NE(find_derived_signal("vehicle_thrust_setpoint", "thrust_norm"), nullptr);
    EXPECT_EQ(find_derived_signal("vehicle_attitude", "speed_h"), nullptr);
    EXPECT_EQ(find_derived_signal("nope", "roll_deg"), nullptr);

    // Names are unique per topic.
    std::map<std::pair<std::string, std::string>, int> seen;
    for (const auto& d : derived_signal_defs())
    {
        const int count = ++seen[std::make_pair(std::string(d.topic), std::string(d.name))];
        EXPECT_EQ(count, 1) << d.topic << "." << d.name;
    }
}

TEST(Px4DerivedTable, InputsOfEachKind)
{
    const auto* roll = find_derived_signal("vehicle_attitude", "roll_deg");
    ASSERT_NE(roll, nullptr);
    const auto in = derived_inputs(*roll, 2);
    ASSERT_EQ(in.size(), 4u);
    EXPECT_EQ(in[0].topic, "vehicle_attitude");
    EXPECT_EQ(in[0].multi_id, 2);
    EXPECT_EQ(in[0].path, "q[0]");
    EXPECT_EQ(in[3].path, "q[3]");

    const auto* err = find_derived_signal("vehicle_attitude", "yaw_error_deg");
    ASSERT_NE(err, nullptr);
    const auto ein = derived_inputs(*err, 1);
    ASSERT_EQ(ein.size(), 8u);
    EXPECT_EQ(ein[0].multi_id, 1);
    EXPECT_EQ(ein[4].topic, "vehicle_attitude_setpoint");
    EXPECT_EQ(ein[4].multi_id, 0);
    EXPECT_EQ(ein[4].path, "q_d[0]");

    const auto* speed = find_derived_signal("vehicle_local_position", "speed_h");
    ASSERT_NE(speed, nullptr);
    const auto sin_ = derived_inputs(*speed, 0);
    ASSERT_EQ(sin_.size(), 2u);
    EXPECT_EQ(sin_[1].path, "vy");
}

TEST(Px4DerivedTable, OnlySignalsWhoseInputsExistAreAvailable)
{
    const FieldPresence has = [](const std::string& topic, uint8_t, const std::string& path)
    {
        return topic == "vehicle_attitude"
               && (path == "q[0]" || path == "q[1]" || path == "q[2]" || path == "q[3]");
    };
    const auto names = available_derived_signals("vehicle_attitude", 0, has);
    EXPECT_EQ(names, (std::vector<std::string>{"roll_deg", "pitch_deg", "yaw_deg"}));   // no error
    EXPECT_TRUE(available_derived_signals("vehicle_local_position", 0, has).empty());
}

TEST(Px4DerivedTable, ComputesEulerErrorAndNormsFromAReader)
{
    std::map<std::string, std::pair<std::vector<double>, std::vector<double>>> data;
    const auto put_quat = [&](const std::string&         topic,
                              const std::string&         base,
                              const std::vector<double>& t,
                              double                     roll)
    {
        const auto q = quat_f(roll, 0.0, 0.0);
        for (size_t k = 0; k < 4; ++k)
            data[topic + "/" + base + "[" + std::to_string(k) + "]"] = {
                t,
                std::vector<double>(t.size(), q[k])};
    };
    put_quat("vehicle_attitude", "q", {1.0, 2.0}, 10.0);
    put_quat("vehicle_attitude_setpoint", "q_d", {0.5, 1.5}, 25.0);
    data["vehicle_local_position/vx"] = {{0.0, 1.0}, {3.0f, 6.0f}};
    data["vehicle_local_position/vy"] = {{0.0, 1.0}, {4.0f, 8.0f}};

    const FieldReader read = [&](const std::string& topic,
                                 uint8_t,
                                 const std::string&   path,
                                 std::vector<double>& t,
                                 std::vector<double>& v)
    {
        const auto it = data.find(topic + "/" + path);
        if (it == data.end())
            return false;
        t = it->second.first;
        v = it->second.second;
        return true;
    };

    std::vector<double> t;
    std::vector<double> v;

    // One read of the quaternions serves all angles, with the same result.
    size_t            reads    = 0;
    const FieldReader counting = [&](const std::string&   topic,
                                     uint8_t              multi_id,
                                     const std::string&   path,
                                     std::vector<double>& ts,
                                     std::vector<double>& vs)
    {
        reads += topic.starts_with("vehicle_attitude") ? 1 : 0;
        return read(topic, multi_id, path, ts, vs);
    };
    EulerCache cache;
    for (const char* name : {"roll_deg", "pitch_deg", "yaw_deg", "roll_error_deg"})
    {
        const DerivedSignalDef& def = *find_derived_signal("vehicle_attitude", name);
        ASSERT_TRUE(compute_derived_signal(def, 0, counting, t, v, &cache)) << name;
        std::vector<double> t1;
        std::vector<double> v1;
        ASSERT_TRUE(compute_derived_signal(def, 0, read, t1, v1)) << name;
        EXPECT_EQ(t, t1) << name;
        EXPECT_EQ(v, v1) << name;
    }
    EXPECT_EQ(reads, 8u);

    ASSERT_TRUE(compute_derived_signal(*find_derived_signal("vehicle_attitude", "roll_error_deg"),
                                       0,
                                       read,
                                       t,
                                       v));
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0}));   // the estimate's times
    EXPECT_NEAR(v[0], 15.0f, 1e-3f);                 // 25 - 10, setpoint held from 0.5 s
    EXPECT_NEAR(v[1], 15.0f, 1e-3f);

    ASSERT_TRUE(compute_derived_signal(*find_derived_signal("vehicle_local_position", "speed_h"),
                                       0,
                                       read,
                                       t,
                                       v));
    EXPECT_FLOAT_EQ(v[0], 5.0f);
    EXPECT_FLOAT_EQ(v[1], 10.0f);

    // An input the reader lacks: no signal.
    EXPECT_FALSE(compute_derived_signal(*find_derived_signal("vehicle_local_position", "speed_3d"),
                                        0,
                                        read,
                                        t,
                                        v));
}

// PX4 logs the attitude of a tailsitter as that of the multicopter all the time, but the setpoint
// of the plane while it flies as one: they differed by 90 degrees of pitch.
TEST(Px4DerivedTable, ATailsitterInForwardFlightIsShownAsThePlane)
{
    // The plane at roll 20, pitch 10, yaw 70 as its multicopter frame: turned back by 90 degrees.
    const auto            plane = quat_from_euler_deg(20.0, 10.0, 70.0);
    const double          h     = std::sqrt(0.5);
    std::array<double, 4> logged{h * (plane[0] + plane[2]),
                                 h * (plane[1] + plane[3]),
                                 h * (plane[2] - plane[0]),
                                 h * (plane[3] - plane[1])};
    const auto            hover      = quat_from_euler_deg(3.0, 5.0, 70.0);
    double                tailsitter = 1.0;
    const FieldReader     read       = [&](const std::string& topic,
                                 uint8_t,
                                 const std::string&   path,
                                 std::vector<double>& t,
                                 std::vector<double>& v)
    {
        if (topic == "vehicle_status")
        {
            // A multicopter until 2 s and again from 4 s.
            t = {0.0, 2.0, 4.0};
            v = path == "vehicle_type" ? std::vector<double>{1.0, 2.0, 1.0}
                                       : std::vector<double>(3, tailsitter);
            return path == "vehicle_type" || path == "is_vtol_tailsitter";
        }
        const auto k = static_cast<size_t>(path[path.size() - 2] - '0');
        t            = {1.0, 3.0, 5.0};
        v            = {hover[k], topic == "vehicle_attitude" ? logged[k] : plane[k], hover[k]};
        return true;
    };
    std::vector<double> t;
    std::vector<double> v;
    const auto          value = [&](const char* name)
    {
        EXPECT_TRUE(
            compute_derived_signal(*find_derived_signal("vehicle_attitude", name), 0, read, t, v));
        EXPECT_EQ(v.size(), 3u);
        return v.size() == 3 ? v[1] : 0.0;
    };
    EXPECT_NEAR(value("roll_deg"), 20.0, 1e-9);
    EXPECT_NEAR(v[0], 3.0, 1e-9);
    EXPECT_NEAR(v[2], 3.0, 1e-9);
    EXPECT_NEAR(value("pitch_deg"), 10.0, 1e-9);
    EXPECT_NEAR(value("yaw_deg"), 70.0, 1e-9);
    EXPECT_NEAR(value("pitch_error_deg"), 0.0, 1e-9);
    // Every other vehicle is shown as logged.
    tailsitter = 0.0;
    EXPECT_NEAR(value("pitch_deg"),
                quaternion_to_euler_deg(logged[0], logged[1], logged[2], logged[3]).pitch,
                1e-9);
}

// ---------------------------------------------------------------------------
// Formulas
// ---------------------------------------------------------------------------

TEST(Px4DerivedFormula, FindsTheFieldOperands)
{
    ParsedFormula f;
    std::string   err;
    ASSERT_TRUE(parse_formula("sqrt(vehicle_local_position.vx ^ 2 + vehicle_local_position.vy ^ 2)"
                              " * 2.5e-1 + pi",
                              f,
                              err))
        << err;
    ASSERT_EQ(f.operands.size(), 2u);
    EXPECT_EQ(f.operands[0].topic, "vehicle_local_position");
    EXPECT_EQ(f.operands[0].path, "vx");
    EXPECT_EQ(f.operands[0].multi_id, -1);
    EXPECT_EQ(f.operands[1].path, "vy");
    EXPECT_NE(f.operands[0].variable, f.operands[1].variable);
    EXPECT_EQ(f.rewritten.find('.'), f.rewritten.find("2.5e-1") + 1);   // only the literal's dot
}

TEST(Px4DerivedFormula, ArrayElementsInstancesAndRepeatedOperands)
{
    ParsedFormula f;
    std::string   err;
    ASSERT_TRUE(parse_formula("vehicle_attitude.q[0] - battery_status[1].voltage_v"
                              " + vehicle_attitude.q[0]",
                              f,
                              err))
        << err;
    ASSERT_EQ(f.operands.size(), 2u);   // the repeated one is one operand
    EXPECT_EQ(f.operands[0].path, "q[0]");
    EXPECT_EQ(f.operands[1].topic, "battery_status");
    EXPECT_EQ(f.operands[1].multi_id, 1);
    EXPECT_EQ(f.operands[1].path, "voltage_v");

    ASSERT_TRUE(parse_formula("a.b.c + 1", f, err)) << err;
    EXPECT_EQ(f.operands[0].topic, "a");
    EXPECT_EQ(f.operands[0].path, "b.c");
}

// QA S7-12: a formula without a label was titled with its whole text, cut off.
TEST(Px4DerivedFormula, ShortLabelNamesTheFieldsOnly)
{
    EXPECT_EQ(formula_short_label("battery_status.voltage_v * battery_status.current_a"),
              "voltage_v * current_a");
    EXPECT_EQ(formula_short_label("  sqrt(vehicle_local_position.vx^2 + 1.5e-1)  "),
              "sqrt(vx^2 + 1.5e-1)");
    EXPECT_EQ(formula_short_label("vehicle_attitude.q[0] * battery_status[1].voltage_v"),
              "q[0] * voltage_v");
    // The same path on two topics stays whole, so the label tells them apart.
    EXPECT_EQ(formula_short_label("a.x - b.x"), "a.x - b.x");
    EXPECT_EQ(formula_short_label("2 *"), "2 *");
    EXPECT_EQ(formula_short_label("   "), "");
}

TEST(Px4DerivedFormula, ReportsErrorsInPlainWords)
{
    ParsedFormula f;
    std::string   err;
    EXPECT_FALSE(parse_formula("", f, err));
    EXPECT_FALSE(err.empty());
    EXPECT_FALSE(parse_formula("   ", f, err));

    EXPECT_FALSE(parse_formula("2 * 3", f, err));   // no logged field
    EXPECT_NE(err.find("topic.field"), std::string::npos);

    EXPECT_FALSE(parse_formula("vehicle_local_position.vx +", f, err));
    EXPECT_FALSE(err.empty());

    EXPECT_FALSE(parse_formula("vehicle_local_position.vx * gain", f, err));
    EXPECT_NE(err.find("gain"), std::string::npos);

    EXPECT_FALSE(parse_formula("nofunc(vehicle_local_position.vx)", f, err));
    EXPECT_FALSE(err.empty());

    EXPECT_FALSE(parse_formula("formula.x + 1", f, err));
}

TEST(Px4DerivedFormula, EvaluatesOnTheFirstOperandsTimeBase)
{
    ParsedFormula f;
    std::string   err;
    ASSERT_TRUE(parse_formula("a.x * 2 + b.y", f, err)) << err;

    const FieldReader read = [](const std::string& topic,
                                uint8_t,
                                const std::string&   path,
                                std::vector<double>& t,
                                std::vector<double>& v)
    {
        if (topic == "a" && path == "x")
        {
            t = {1.0, 2.0, 3.0};
            v = {1.0f, 2.0f, 3.0f};
            return true;
        }
        if (topic == "b" && path == "y")
        {
            t = {0.0, 2.0, 4.0};   // other stamps: linearly interpolated
            v = {0.0f, 20.0f, 40.0f};
            return true;
        }
        return false;
    };
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0, 3.0}));
    EXPECT_FLOAT_EQ(v[0], 2.0f + 10.0f);
    EXPECT_FLOAT_EQ(v[1], 4.0f + 20.0f);
    EXPECT_FLOAT_EQ(v[2], 6.0f + 30.0f);
}

TEST(Px4DerivedFormula, NonFiniteSamplesBreakTheLineAndSupportsFunctionsAndTime)
{
    std::string err;

    ParsedFormula f;
    ASSERT_TRUE(parse_formula("1 / a.x", f, err)) << err;
    const FieldReader read = [](const std::string&,
                                uint8_t,
                                const std::string&   path,
                                std::vector<double>& t,
                                std::vector<double>& v)
    {
        if (path != "x")
            return false;
        t = {10.0, 11.0, 12.0};
        v = {2.0f, 0.0f, 4.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{10.0, 11.0, 12.0}));
    EXPECT_FLOAT_EQ(v[0], 0.5f);
    EXPECT_TRUE(std::isnan(v[1]));   // 1/0 breaks the line
    EXPECT_FLOAT_EQ(v[2], 0.25f);

    ASSERT_TRUE(parse_formula("max(a.x, 1) + t", f, err)) << err;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    EXPECT_FLOAT_EQ(v[0], 2.0f + 0.0f);   // t = seconds since the first sample
    EXPECT_FLOAT_EQ(v[1], 1.0f + 1.0f);
    EXPECT_FLOAT_EQ(v[2], 4.0f + 2.0f);
}

// The shared expression engine brings deriv / integ / lowpass and the quaternion angles to
// PX4 formulas; they use the time of each sample.
TEST(Px4DerivedFormula, StatefulFunctionsUseTheSampleTimes)
{
    std::string   err;
    ParsedFormula f;
    ASSERT_TRUE(parse_formula("deriv(a.x)", f, err)) << err;
    const FieldReader read = [](const std::string&,
                                uint8_t,
                                const std::string&   path,
                                std::vector<double>& t,
                                std::vector<double>& v)
    {
        if (path != "x")
            return false;
        t = {100.0, 100.5, 101.5};
        v = {0.0f, 1.0f, 4.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    // The first sample has no derivative and is dropped.
    EXPECT_EQ(t, (std::vector<double>{100.5, 101.5}));
    EXPECT_FLOAT_EQ(v[0], 2.0f);
    EXPECT_FLOAT_EQ(v[1], 3.0f);

    ASSERT_TRUE(parse_formula("integ(a.x)", f, err)) << err;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    ASSERT_EQ(v.size(), 3u);
    EXPECT_FLOAT_EQ(v[2], 0.25f + 2.5f);   // trapezoids: 0.5 * 0.5 * 1, then 1 * 0.5 * 5
}

TEST(Px4DerivedFormula, MissingFieldIsReported)
{
    ParsedFormula f;
    std::string   err;
    ASSERT_TRUE(parse_formula("a.x + b.y", f, err)) << err;
    const FieldReader read = [](const std::string& topic,
                                uint8_t,
                                const std::string&,
                                std::vector<double>& t,
                                std::vector<double>& v)
    {
        if (topic != "a")
            return false;
        t = {0.0};
        v = {1.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<double> v;
    EXPECT_FALSE(evaluate_formula(f, read, {}, t, v, err));
    EXPECT_NE(err.find("b.y"), std::string::npos);
}

TEST(Px4DerivedFormula, UnqualifiedOperandsReadTheBestInstance)
{
    ParsedFormula f;
    std::string   err;
    ASSERT_TRUE(parse_formula("m.v + m[2].v", f, err)) << err;
    std::vector<uint8_t> asked;
    const FieldReader    read = [&](const std::string&,
                                 uint8_t multi,
                                 const std::string&,
                                 std::vector<double>& t,
                                 std::vector<double>& v)
    {
        asked.push_back(multi);
        t = {0.0};
        v = {1.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(evaluate_formula(
        f,
        read,
        [](const std::string&) { return uint8_t{1}; },
        t,
        v,
        err))
        << err;
    EXPECT_EQ(asked, (std::vector<uint8_t>{1, 2}));
}

// ---------------------------------------------------------------------------
// As fields of a log (a real log layout: quaternions only)
// ---------------------------------------------------------------------------

TEST(Px4DerivedFields, DerivedSignalsAreListedAndExtracted)
{
    TempDir                      dir("manager");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"))));
    const Px4LogFields log(reader);

    const auto att = log.topic_fields("vehicle_attitude");
    EXPECT_TRUE(contains(att, "q[0]"));
    EXPECT_TRUE(contains(att, "roll_deg"));
    EXPECT_TRUE(contains(att, "pitch_deg"));
    EXPECT_TRUE(contains(att, "yaw_deg"));
    EXPECT_TRUE(contains(att, "roll_error_deg"));
    EXPECT_TRUE(contains(log.topic_fields("vehicle_attitude_setpoint"), "roll_deg"));
    EXPECT_TRUE(contains(log.topic_fields("vehicle_local_position"), "speed_3d"));
    EXPECT_TRUE(contains(log.topic_fields("vehicle_thrust_setpoint"), "thrust_norm"));
    EXPECT_TRUE(log.has_field("vehicle_attitude", 0, "roll_deg"));
    EXPECT_FALSE(log.has_field("vehicle_attitude", 0, "speed_h"));

    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(log.read("vehicle_attitude", "roll_deg", -1, 0, t, v));
    ASSERT_EQ(v.size(), 3u);
    EXPECT_NEAR(v[0], 10.0f, 1e-3f);
    EXPECT_NEAR(v[2], 30.0f, 1e-3f);

    // The time axis is exactly the log's, in double.
    std::vector<double> qt;
    std::vector<double> qv;
    ASSERT_TRUE(log.read("vehicle_attitude", "q", 0, 0, qt, qv));
    EXPECT_EQ(t, qt);

    ASSERT_TRUE(log.read("vehicle_attitude", "pitch_deg", -1, 0, t, v));
    EXPECT_NEAR(v[1], 5.0f, 1e-3f);
    ASSERT_TRUE(log.read("vehicle_attitude", "yaw_deg", -1, 0, t, v));
    EXPECT_NEAR(v[1], 50.0f, 1e-3f);
    ASSERT_TRUE(log.read("vehicle_attitude_setpoint", "roll_deg", -1, 0, t, v));
    EXPECT_EQ(t, (std::vector<double>{0.5, 1.5, 2.5}));
    EXPECT_NEAR(v[1], 15.0f, 1e-3f);

    // setpoint - estimate on the estimate's timestamps: roll 5-10, 15-20, 25-30.
    ASSERT_TRUE(log.read("vehicle_attitude", "roll_error_deg", -1, 0, t, v));
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0, 3.0}));
    for (float e : v)
        EXPECT_NEAR(e, -5.0f, 1e-3f);
    ASSERT_TRUE(log.read("vehicle_attitude", "pitch_error_deg", -1, 0, t, v));
    EXPECT_NEAR(v[0], -5.0f, 1e-3f);

    ASSERT_TRUE(log.read("vehicle_local_position", "speed_h", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 5.0f);
    ASSERT_TRUE(log.read("vehicle_local_position", "speed_3d", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 13.0f);
    ASSERT_TRUE(log.read("vehicle_local_position", "x_error", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 1.0f);   // x setpoint 2 held from 0.5 s, x = 1
    ASSERT_TRUE(log.read("vehicle_thrust_setpoint", "thrust_norm", -1, 0, t, v));
    EXPECT_NEAR(v[0], 0.5f, 1e-6f);
}

// Yaw through south, and an attitude setpoint that is NaN for a while: no line over the
// full height and none across the part without a setpoint.
TEST(Px4DerivedFields, YawAndAMissingSetpointBreakThePlottedLine)
{
    TempDir     dir("breaks");
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float[4] q");
    b.add_format("vehicle_attitude_setpoint:uint64_t timestamp;float[4] q_d");
    b.add_subscription(0, 1, "vehicle_attitude");
    b.add_subscription(0, 2, "vehicle_attitude_setpoint");
    const float nan = std::nanf("");
    for (int i = 0; i < 20; ++i)
    {
        const double t = 1.0 + 0.1 * i;
        add_row(b, 1, t, quat_f(0.0, 0.0, wrap_deg(171.0 + 1.0 * i)));
        if (i >= 5 && i < 10)
            add_row(b, 2, t, std::array<float, 4>{nan, nan, nan, nan});
        else
            add_row(b, 2, t, quat_f(3.0, 0.0, 0.0));
    }
    const std::string            path = b.write_to_file(dir.path("breaks.ulg"));
    spectra::logs::ULogLogReader index;
    ASSERT_TRUE(index.open(path));
    const Px4LogFields log(index);

    const auto plotted = [&](const char* topic, const char* field)
    {
        spectra::Figure      fig;
        std::string          error;
        spectra::LineSeries* line =
            plot_px4_field(fig.subplot(1, 1, 1), log, topic, field, 0, error);
        EXPECT_NE(line, nullptr) << error;
        std::vector<float> y;
        if (line)
            y.assign(line->y_data().begin(), line->y_data().end());
        return y;
    };
    const auto breaks = [](const std::vector<float>& y)
    { return std::count_if(y.begin(), y.end(), [](float v) { return std::isnan(v); }); };

    EXPECT_EQ(breaks(plotted("vehicle_attitude", "yaw_deg")), 1);
    EXPECT_EQ(breaks(plotted("vehicle_attitude_setpoint", "roll_deg")), 1);
    EXPECT_EQ(breaks(plotted("vehicle_attitude", "roll_error_deg")), 1);
    // What is read (and exported) has no extra sample at the wrap.
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(log.read("vehicle_attitude", "yaw_deg", -1, 0, t, v));
    EXPECT_EQ(v.size(), 20u);
}

TEST(Px4DerivedFields, SignalsWithoutTheirInputsAreAbsent)
{
    TempDir                      dir("manager_missing");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"), true, false)));
    const Px4LogFields log(reader);

    const auto att = log.topic_fields("vehicle_attitude");
    EXPECT_TRUE(contains(att, "roll_deg"));
    EXPECT_FALSE(contains(att, "roll_error_deg"));   // no setpoint in this log
    std::vector<double> t;
    std::vector<double> v;
    EXPECT_FALSE(log.read("vehicle_attitude", "roll_error_deg", -1, 0, t, v));
    EXPECT_FALSE(log.read("vehicle_attitude_setpoint", "roll_deg", -1, 0, t, v));
}

TEST(Px4DerivedFields, ARealFieldOfTheSameNameWins)
{
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float roll_deg");
    b.add_subscription(0, 1, "vehicle_attitude");
    add_row(b, 1, 1.0, std::array<float, 1>{7.0f});
    add_row(b, 1, 2.0, std::array<float, 1>{8.0f});
    TempDir                      dir("manager_real");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(b.write_to_file(dir.path("real.ulg"))));
    const Px4LogFields log(reader);

    EXPECT_EQ(log.topic_fields("vehicle_attitude"), (std::vector<std::string>{"roll_deg"}));
    std::vector<double> t;
    std::vector<double> v;
    ASSERT_TRUE(log.read("vehicle_attitude", "roll_deg", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 7.0f);
}

TEST(Px4DerivedFields, FormulaOverALog)
{
    TempDir                      dir("manager_formula");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"))));
    const Px4LogFields log(reader);

    std::vector<double> t;
    std::vector<double> v;
    std::string         err;
    // Operands on different time bases: the setpoint x (2, 3, 4 at 0.5, 1.5, 2.5 s) is
    // linearly interpolated onto x's times (1, 2, 3 s); t = 3 s is past the last
    // setpoint sample, so it is dropped rather than extrapolated.
    const std::string expr = "vehicle_local_position.x - vehicle_local_position_setpoint.x";
    ASSERT_TRUE(log.evaluate_formula_text(expr, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0}));
    for (float e : v)
        EXPECT_NEAR(e, -1.5f, 1e-5f);

    EXPECT_TRUE(log.has_field(kFormulaTopic, 0, expr));
    EXPECT_FALSE(log.has_field(kFormulaTopic, 0, "vehicle_local_position.nope * 2"));
    EXPECT_FALSE(log.has_field(kFormulaTopic, 0, "((("));
    ASSERT_TRUE(log.read(kFormulaTopic, expr, -1, 0, t, v));
    EXPECT_EQ(v.size(), 2u);

    // A formula may use a derived signal.
    ASSERT_TRUE(log.evaluate_formula_text("vehicle_attitude.roll_deg / 10", t, v, err)) << err;
    EXPECT_NEAR(v[1], 2.0f, 1e-4f);

    EXPECT_FALSE(log.evaluate_formula_text("vehicle_local_position.nope * 2", t, v, err));
    EXPECT_NE(err.find("nope"), std::string::npos);
    EXPECT_FALSE(log.evaluate_formula_text("1 +", t, v, err));
    EXPECT_FALSE(err.empty());
}

// States were interpolated: "landed" took 0.25 and 0.75 between two samples, and a heading from
// 170 to -170 degrees passed through 0.
TEST(Px4DerivedFields, FormulasHoldStatesAndTurnAnglesTheShortWay)
{
    ULogBuilder b;
    b.add_format("vehicle_local_position:uint64_t timestamp;float z");
    b.add_format("vehicle_land_detected:uint64_t timestamp;bool landed;float height");
    b.add_format("vehicle_global_position:uint64_t timestamp;float yaw");
    b.add_subscription(0, 1, "vehicle_local_position");
    b.add_subscription(0, 2, "vehicle_land_detected");
    b.add_subscription(0, 3, "vehicle_global_position");
    for (int i = 0; i <= 8; ++i)
        add_row(b, 1, 1.0 + 0.25 * i, std::array<float, 1>{0.0f});
    for (int i = 0; i <= 2; ++i)
    {
        uint8_t     row[5] = {static_cast<uint8_t>(i % 2)};
        const float height = 4.0f * static_cast<float>(i % 2);
        std::memcpy(row + 1, &height, sizeof(height));
        b.add_data(2, static_cast<uint64_t>(1000000 * (1 + i)), row, sizeof(row));
        add_row(b, 3, 1.0 + i, std::array<float, 1>{i % 2 == 1 ? -3.0f : 3.0f});
    }
    TempDir                      dir("states");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(b.write_to_file(dir.path("states.ulg"))));
    const Px4LogFields  log(reader);
    std::vector<double> t;
    std::vector<double> v;
    std::string         err;
    const auto          with_z = [&](const std::string& field)
    {
        EXPECT_TRUE(log.evaluate_formula_text("vehicle_local_position.z * 0 + " + field, t, v, err))
            << err;
        return v;
    };
    EXPECT_EQ(with_z("vehicle_land_detected.landed"),
              (std::vector<double>{0, 0, 0, 0, 1, 1, 1, 1, 0}));
    EXPECT_EQ(with_z("vehicle_land_detected.height"),
              (std::vector<double>{0, 1, 2, 3, 4, 3, 2, 1, 0}));
    for (const double yaw : with_z("vehicle_global_position.yaw"))
        EXPECT_GE(std::abs(yaw), 3.0 - 1e-6);
}

// ---------------------------------------------------------------------------
// Preset and session
// ---------------------------------------------------------------------------

TEST(Px4DerivedPreset, AttitudeTrackingUsesTheDerivedEulerSignals)
{
    const BuiltinPreset* preset = find_builtin_preset("Attitude Tracking");
    ASSERT_NE(preset, nullptr);
    Px4Session  s;
    std::string err;
    ASSERT_TRUE(s.from_json_text(preset->json, err)) << err;

    std::vector<std::string> keys;
    for (const auto& g : s.groups)
        for (const auto& f : g.fields)
            keys.push_back(f.topic + "." + f.key().path());
    EXPECT_TRUE(contains(keys, "vehicle_attitude.roll_deg"));
    EXPECT_TRUE(contains(keys, "vehicle_attitude.pitch_deg"));
    EXPECT_TRUE(contains(keys, "vehicle_attitude.yaw_deg"));
    EXPECT_TRUE(contains(keys, "vehicle_attitude_setpoint.roll_deg"));
    EXPECT_TRUE(contains(keys, "vehicle_attitude_setpoint.yaw_deg"));
    EXPECT_TRUE(contains(keys, "vehicle_attitude.roll_error_deg"));
    EXPECT_FALSE(contains(keys, "vehicle_attitude_setpoint.roll_body"));
    for (const auto& g : s.groups)
        for (const auto& f : g.fields)
            if (f.key().path().ends_with("_deg"))
            {
                EXPECT_FLOAT_EQ(f.scale, 1.0f) << "derived angles are already in degrees";
            }
}

TEST(Px4DerivedPreset, AttitudeTrackingPlotsOnALogWithOnlyQuaternions)
{
    TempDir                      dir("preset");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"))));
    spectra::Figure fig({.width = 800, .height = 1200});
    EXPECT_GT(draw_builtin(fig, "Attitude Tracking", Px4LogFields(reader)), 0u);

    const auto* roll    = find_line(fig, "roll");
    const auto* roll_sp = find_line(fig, "roll sp");
    const auto* yaw     = find_line(fig, "yaw");
    const auto* err     = find_line(fig, "roll error");
    ASSERT_NE(roll, nullptr);
    ASSERT_NE(roll_sp, nullptr);
    ASSERT_NE(yaw, nullptr);
    ASSERT_NE(err, nullptr);
    ASSERT_EQ(roll->y_data().size(), 3u);
    EXPECT_NEAR(y_at(*roll, 0), 10.0f, 1e-3f);
    EXPECT_NEAR(y_at(*roll, 2), 30.0f, 1e-3f);
    EXPECT_NEAR(y_at(*roll_sp, 1), 15.0f, 1e-3f);
    EXPECT_NEAR(y_at(*yaw, 1), 50.0f, 1e-3f);
    EXPECT_NEAR(y_at(*err, 0), -5.0f, 1e-3f);
}

TEST(Px4DerivedPreset, AttitudeTrackingWithoutTheQuaternionTopicPlotsNothing)
{
    TempDir                      dir("preset_missing");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"), false, false)));
    spectra::Figure fig({.width = 800, .height = 1200});
    EXPECT_EQ(draw_builtin(fig, "Attitude Tracking", Px4LogFields(reader)), 0u);
    EXPECT_EQ(find_line(fig, "roll"), nullptr);
    EXPECT_EQ(find_line(fig, "roll error"), nullptr);
}

TEST(Px4DerivedSession, FormulaFieldsRoundTrip)
{
    Px4Session   s;
    SubplotGroup g;
    g.title = "mix";
    AutoPlotField f;
    f.topic = kFormulaTopic;
    f.field = "vehicle_attitude.q[0] * 2 + battery_status[1].voltage_v";
    f.label = "my signal";
    g.fields.push_back(f);
    AutoPlotField d;
    d.topic = "vehicle_attitude";
    d.field = "roll_deg";
    d.label = "roll";
    g.fields.push_back(d);
    s.groups.push_back(g);

    Px4Session  again;
    std::string err;
    ASSERT_TRUE(again.from_json_text(s.to_json_text(), err)) << err;
    ASSERT_EQ(again.groups.size(), 1u);
    ASSERT_EQ(again.groups[0].fields.size(), 2u);
    EXPECT_EQ(again.groups[0].fields[0].topic, kFormulaTopic);
    EXPECT_EQ(again.groups[0].fields[0].key().path(), f.field);
    EXPECT_EQ(again.groups[0].fields[0].label, "my signal");
    EXPECT_EQ(again.groups[0].fields[1].key().path(), "roll_deg");
}
