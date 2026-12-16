// Unit tests for the spectra-px4 derived signals and user formulas: the pure
// math (quaternion to Euler, resampling, norms, tracking error), the built-in
// derived-signal table, the formula parser and evaluator, and their use through
// Px4PlotManager, the built-in Attitude Tracking preset, the session file and
// Px4AppShell::add_formula.
//
// No GPU, no ImGui context, no network.

#include <gtest/gtest.h>

#include "px4_app_shell.hpp"
#include "adapters/px4/logs/px4_derived.hpp"
#include "px4_plot_manager.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "ulog_builder.hpp"
#include "ulog_reader.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace spectra::adapters::px4;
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

Px4AppConfig make_config(const TempDir& dir)
{
    Px4AppConfig cfg;
    cfg.recent_files_path = dir.path("px4_recent.json");
    cfg.session_path      = dir.path("px4_session.json");
    cfg.presets_dir       = dir.path("presets");
    return cfg;
}

bool pump_until_loaded(Px4AppShell& shell)
{
    for (int i = 0; i < 5000; ++i)
    {
        shell.poll();
        if (!shell.loading())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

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
    const std::vector<float>  v{10.0f, 20.0f, 40.0f};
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
    const std::vector<float>  v{10.0f, 20.0f, 40.0f};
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
    const std::vector<float>  v{0.0f, 1.0f, 2.0f};
    const std::vector<double> dst{base + 0.0005, base + 0.0015};
    const auto                out = resample_linear({t, v}, dst);
    EXPECT_NEAR(out[0], 0.5f, 1e-4f);
    EXPECT_NEAR(out[1], 1.5f, 1e-4f);
}

TEST(Px4DerivedMath, AlignToFirstUsesTheFirstOperandsTimes)
{
    const std::vector<double> ta{0.0, 1.0, 2.0};
    const std::vector<float>  va{1.0f, 2.0f, 3.0f};
    const std::vector<double> tb{0.5, 1.5, 2.5};
    const std::vector<float>  vb{10.0f, 20.0f, 30.0f};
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
    const std::vector<float>  x{3.0f, 0.0f};
    const std::vector<float>  y{4.0f, 0.0f};
    const std::vector<float>  z{12.0f, 2.0f};
    std::vector<double>       out_t;
    std::vector<float>        out_v;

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
    const std::vector<float>  ve{1.0f, 1.0f, 2.0f, 2.0f};
    const std::vector<double> ts{0.5, 2.5};
    const std::vector<float>  vs{10.0f, 20.0f};
    std::vector<double>       t;
    std::vector<float>        v;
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
    const std::vector<float>  est{-179.0f, 170.0f};
    const std::vector<float>  sp{179.0f, -170.0f};
    std::vector<double>       out_t;
    std::vector<float>        out_v;
    tracking_error({t, est}, {t, sp}, true, out_t, out_v);
    ASSERT_EQ(out_v.size(), 2u);
    EXPECT_NEAR(out_v[0], -2.0f, 1e-4f);
    EXPECT_NEAR(out_v[1], 20.0f, 1e-4f);
}

TEST(Px4DerivedMath, DropNonFiniteKeepsTimesAndValuesAligned)
{
    std::vector<double> t{0.0, 1.0, 2.0, 3.0};
    std::vector<float>  v{1.0f, std::nanf(""), 3.0f, INFINITY};
    drop_non_finite(t, v);
    EXPECT_EQ(t, (std::vector<double>{0.0, 2.0}));
    EXPECT_EQ(v, (std::vector<float>{1.0f, 3.0f}));
}

TEST(Px4DerivedMath, EulerSeriesFollowsTheFirstComponentsTimes)
{
    // Components with their own time vectors: the result is on w's times.
    const std::vector<double> tw{0.0, 1.0, 2.0};
    const std::vector<double> tx{0.0, 1.0, 2.0};
    std::vector<float>        w;
    std::vector<float>        x;
    std::vector<float>        y;
    std::vector<float>        z;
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
    std::vector<float>  roll;
    std::vector<float>  pitch;
    std::vector<float>  yaw;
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
    std::map<std::string, std::pair<std::vector<double>, std::vector<float>>> data;
    const auto put_quat = [&](const std::string&         topic,
                              const std::string&         base,
                              const std::vector<double>& t,
                              double                     roll)
    {
        const auto q = quat_f(roll, 0.0, 0.0);
        for (size_t k = 0; k < 4; ++k)
            data[topic + "/" + base + "[" + std::to_string(k) + "]"] = {
                t,
                std::vector<float>(t.size(), q[k])};
    };
    put_quat("vehicle_attitude", "q", {1.0, 2.0}, 10.0);
    put_quat("vehicle_attitude_setpoint", "q_d", {0.5, 1.5}, 25.0);
    data["vehicle_local_position/vx"] = {{0.0, 1.0}, {3.0f, 6.0f}};
    data["vehicle_local_position/vy"] = {{0.0, 1.0}, {4.0f, 8.0f}};

    const FieldReader read = [&](const std::string& topic,
                                 uint8_t,
                                 const std::string&   path,
                                 std::vector<double>& t,
                                 std::vector<float>&  v)
    {
        const auto it = data.find(topic + "/" + path);
        if (it == data.end())
            return false;
        t = it->second.first;
        v = it->second.second;
        return true;
    };

    std::vector<double> t;
    std::vector<float>  v;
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
                                std::vector<float>&  v)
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
    std::vector<float>  v;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0, 3.0}));
    EXPECT_FLOAT_EQ(v[0], 2.0f + 10.0f);
    EXPECT_FLOAT_EQ(v[1], 4.0f + 20.0f);
    EXPECT_FLOAT_EQ(v[2], 6.0f + 30.0f);
}

TEST(Px4DerivedFormula, DropsNonFiniteSamplesAndSupportsFunctionsAndTime)
{
    std::string err;

    ParsedFormula f;
    ASSERT_TRUE(parse_formula("1 / a.x", f, err)) << err;
    const FieldReader read = [](const std::string&,
                                uint8_t,
                                const std::string&   path,
                                std::vector<double>& t,
                                std::vector<float>&  v)
    {
        if (path != "x")
            return false;
        t = {10.0, 11.0, 12.0};
        v = {2.0f, 0.0f, 4.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<float>  v;
    ASSERT_TRUE(evaluate_formula(f, read, {}, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{10.0, 12.0}));   // 1/0 is dropped
    EXPECT_FLOAT_EQ(v[0], 0.5f);
    EXPECT_FLOAT_EQ(v[1], 0.25f);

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
                                std::vector<float>&  v)
    {
        if (path != "x")
            return false;
        t = {100.0, 100.5, 101.5};
        v = {0.0f, 1.0f, 4.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<float>  v;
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
                                std::vector<float>&  v)
    {
        if (topic != "a")
            return false;
        t = {0.0};
        v = {1.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<float>  v;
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
                                 std::vector<float>&  v)
    {
        asked.push_back(multi);
        t = {0.0};
        v = {1.0f};
        return true;
    };
    std::vector<double> t;
    std::vector<float>  v;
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
// Through the plot manager (a real log layout: quaternions only)
// ---------------------------------------------------------------------------

TEST(Px4DerivedManager, DerivedSignalsAreListedAndExtracted)
{
    TempDir    dir("manager");
    ULogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"))));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    const auto att = mgr.topic_fields("vehicle_attitude");
    EXPECT_TRUE(contains(att, "q[0]"));
    EXPECT_TRUE(contains(att, "roll_deg"));
    EXPECT_TRUE(contains(att, "pitch_deg"));
    EXPECT_TRUE(contains(att, "yaw_deg"));
    EXPECT_TRUE(contains(att, "roll_error_deg"));
    EXPECT_TRUE(contains(mgr.topic_fields("vehicle_attitude_setpoint"), "roll_deg"));
    EXPECT_TRUE(contains(mgr.topic_fields("vehicle_local_position"), "speed_3d"));
    EXPECT_TRUE(contains(mgr.topic_fields("vehicle_thrust_setpoint"), "thrust_norm"));
    EXPECT_TRUE(mgr.has_ulog_field("vehicle_attitude", 0, "roll_deg"));
    EXPECT_FALSE(mgr.has_ulog_field("vehicle_attitude", 0, "speed_h"));

    std::vector<double> t;
    std::vector<float>  v;
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "roll_deg", -1, 0, t, v));
    ASSERT_EQ(v.size(), 3u);
    EXPECT_NEAR(v[0], 10.0f, 1e-3f);
    EXPECT_NEAR(v[2], 30.0f, 1e-3f);

    // The time axis is exactly the log's, in double.
    std::vector<double> qt;
    std::vector<float>  qv;
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "q", 0, 0, qt, qv));
    EXPECT_EQ(t, qt);

    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "pitch_deg", -1, 0, t, v));
    EXPECT_NEAR(v[1], 5.0f, 1e-3f);
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "yaw_deg", -1, 0, t, v));
    EXPECT_NEAR(v[1], 50.0f, 1e-3f);
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude_setpoint", "roll_deg", -1, 0, t, v));
    EXPECT_EQ(t, (std::vector<double>{0.5, 1.5, 2.5}));
    EXPECT_NEAR(v[1], 15.0f, 1e-3f);

    // setpoint - estimate on the estimate's timestamps: roll 5-10, 15-20, 25-30.
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "roll_error_deg", -1, 0, t, v));
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0, 3.0}));
    for (float e : v)
        EXPECT_NEAR(e, -5.0f, 1e-3f);
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "pitch_error_deg", -1, 0, t, v));
    EXPECT_NEAR(v[0], -5.0f, 1e-3f);

    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_local_position", "speed_h", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 5.0f);
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_local_position", "speed_3d", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 13.0f);
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_local_position", "x_error", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 1.0f);   // x setpoint 2 held from 0.5 s, x = 1
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_thrust_setpoint", "thrust_norm", -1, 0, t, v));
    EXPECT_NEAR(v[0], 0.5f, 1e-6f);

    // add_field plots a derived signal like any logged one.
    const size_t idx = mgr.add_field("vehicle_attitude", "roll_deg");
    EXPECT_EQ(mgr.fields()[idx].values.size(), 3u);
}

TEST(Px4DerivedManager, SignalsWithoutTheirInputsAreAbsent)
{
    TempDir    dir("manager_missing");
    ULogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"), true, false)));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    const auto att = mgr.topic_fields("vehicle_attitude");
    EXPECT_TRUE(contains(att, "roll_deg"));
    EXPECT_FALSE(contains(att, "roll_error_deg"));   // no setpoint in this log
    std::vector<double> t;
    std::vector<float>  v;
    EXPECT_FALSE(mgr.extract_ulog_field("vehicle_attitude", "roll_error_deg", -1, 0, t, v));
    EXPECT_FALSE(mgr.extract_ulog_field("vehicle_attitude_setpoint", "roll_deg", -1, 0, t, v));
}

TEST(Px4DerivedManager, ARealFieldOfTheSameNameWins)
{
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float roll_deg");
    b.add_subscription(0, 1, "vehicle_attitude");
    add_row(b, 1, 1.0, std::array<float, 1>{7.0f});
    add_row(b, 1, 2.0, std::array<float, 1>{8.0f});
    TempDir    dir("manager_real");
    ULogReader reader;
    ASSERT_TRUE(reader.open(b.write_to_file(dir.path("real.ulg"))));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    EXPECT_EQ(mgr.topic_fields("vehicle_attitude"), (std::vector<std::string>{"roll_deg"}));
    std::vector<double> t;
    std::vector<float>  v;
    ASSERT_TRUE(mgr.extract_ulog_field("vehicle_attitude", "roll_deg", -1, 0, t, v));
    EXPECT_FLOAT_EQ(v[0], 7.0f);
}

TEST(Px4DerivedManager, FormulaThroughTheManager)
{
    TempDir    dir("manager_formula");
    ULogReader reader;
    ASSERT_TRUE(reader.open(write_flight_log(dir.path("flight.ulg"))));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    std::vector<double> t;
    std::vector<float>  v;
    std::string         err;
    // Operands on different time bases: the setpoint x (2, 3, 4 at 0.5, 1.5, 2.5 s) is
    // linearly interpolated onto x's times (1, 2, 3 s); t = 3 s is past the last
    // setpoint sample, so it is dropped rather than extrapolated.
    const std::string expr = "vehicle_local_position.x - vehicle_local_position_setpoint.x";
    ASSERT_TRUE(mgr.evaluate_formula_text(expr, t, v, err)) << err;
    EXPECT_EQ(t, (std::vector<double>{1.0, 2.0}));
    for (float e : v)
        EXPECT_NEAR(e, -1.5f, 1e-5f);

    EXPECT_TRUE(mgr.has_ulog_field(kFormulaTopic, 0, expr));
    EXPECT_FALSE(mgr.has_ulog_field(kFormulaTopic, 0, "vehicle_local_position.nope * 2"));
    EXPECT_FALSE(mgr.has_ulog_field(kFormulaTopic, 0, "((("));
    ASSERT_TRUE(mgr.extract_ulog_field(kFormulaTopic, expr, -1, 0, t, v));
    EXPECT_EQ(v.size(), 2u);

    // A formula may use a derived signal.
    ASSERT_TRUE(mgr.evaluate_formula_text("vehicle_attitude.roll_deg / 10", t, v, err)) << err;
    EXPECT_NEAR(v[1], 2.0f, 1e-4f);

    EXPECT_FALSE(mgr.evaluate_formula_text("vehicle_local_position.nope * 2", t, v, err));
    EXPECT_NE(err.find("nope"), std::string::npos);
    EXPECT_FALSE(mgr.evaluate_formula_text("1 +", t, v, err));
    EXPECT_FALSE(err.empty());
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
    TempDir         dir("preset");
    const auto      log = write_flight_log(dir.path("flight.ulg"));
    Px4AppShell     shell(make_config(dir));
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    shell.close_all_plots();
    ASSERT_TRUE(shell.apply_builtin_preset("Attitude Tracking"));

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
    TempDir         dir("preset_missing");
    const auto      log = write_flight_log(dir.path("flight.ulg"), false, false);
    Px4AppShell     shell(make_config(dir));
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    shell.close_all_plots();

    EXPECT_FALSE(shell.apply_builtin_preset("Attitude Tracking"));   // a notice, no crash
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

// ---------------------------------------------------------------------------
// Px4AppShell::add_formula
// ---------------------------------------------------------------------------

TEST(Px4DerivedShell, AddFormulaPlotsANewSubplot)
{
    TempDir         dir("shell_formula");
    const auto      log = write_flight_log(dir.path("flight.ulg"));
    Px4AppShell     shell(make_config(dir));
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());

    std::string err;
    EXPECT_FALSE(shell.add_formula("early", "vehicle_local_position.vx", err));   // no log yet
    EXPECT_FALSE(err.empty());

    ASSERT_TRUE(shell.open_ulog_blocking(log));
    shell.close_all_plots();
    ASSERT_TRUE(shell.add_formula("twice vx + vy",
                                  "  vehicle_local_position.vx * 2 + vehicle_local_position.vy ",
                                  err))
        << err;
    const auto* line = find_line(fig, "twice vx + vy");
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->y_data().size(), 3u);
    EXPECT_FLOAT_EQ(y_at(*line, 0), 10.0f);

    // The same formula twice is refused; an empty label falls back to the text.
    EXPECT_FALSE(shell.add_formula("again",
                                   "vehicle_local_position.vx * 2 + vehicle_local_position.vy",
                                   err));
    EXPECT_NE(err.find("already"), std::string::npos);
    ASSERT_TRUE(shell.add_formula("", "vehicle_local_position.vz / 4", err)) << err;
    // Without a label it is named by its fields (QA S7-12).
    EXPECT_NE(find_line(fig, "vz / 4"), nullptr);

    // Errors add nothing.
    const size_t groups = shell.capture_session().groups.size();
    EXPECT_FALSE(shell.add_formula("bad", "vehicle_local_position.vx +", err));
    EXPECT_FALSE(err.empty());
    EXPECT_FALSE(shell.add_formula("bad", "vehicle_local_position.nope * 2", err));
    EXPECT_NE(err.find("nope"), std::string::npos);
    EXPECT_FALSE(shell.add_formula("bad", "2 + 3", err));
    EXPECT_EQ(shell.capture_session().groups.size(), groups);
}

TEST(Px4DerivedShell, FormulaSeriesSurviveTheSessionFile)
{
    TempDir           dir("shell_formula_session");
    const auto        log  = write_flight_log(dir.path("flight.ulg"));
    const auto        cfg  = make_config(dir);
    const std::string expr = "vehicle_local_position.vx * 2 + vehicle_local_position.vy";
    {
        Px4AppShell     shell(cfg);
        spectra::Figure fig({.width = 800, .height = 600});
        shell.set_canvas_figure(&fig);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(log));
        shell.close_all_plots();
        std::string err;
        ASSERT_TRUE(shell.add_formula("mix", expr, err)) << err;
        ASSERT_TRUE(shell.save_session());
    }

    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(pump_until_loaded(shell));
    ASSERT_TRUE(shell.reader().is_open());

    bool found = false;
    for (const auto& g : shell.capture_session().groups)
        for (const auto& f : g.fields)
            if (f.topic == kFormulaTopic && f.key().path() == expr && f.label == "mix")
                found = true;
    EXPECT_TRUE(found);
    const auto* line = find_line(fig, "mix");
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->y_data().size(), 3u);
    EXPECT_FLOAT_EQ(y_at(*line, 2), 10.0f);
    EXPECT_EQ(shell.last_layout_result().missing, 0u);
}
