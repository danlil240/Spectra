#pragma once

// Derived signals of spectra-px4: plotted "fields" that are computed from
// logged fields.  No ImGui: the math takes spans and returns
// vectors, so it is tested directly.
//
// Naming.  A derived signal is a pseudo-field of the topic it describes, so it
// is addressed like any logged field ("topic" + field path) in presets,
// sessions, the topic tree and drag and drop:
//
//   vehicle_attitude.roll_deg / pitch_deg / yaw_deg          from q[0..3]
//   vehicle_attitude_setpoint.roll_deg / pitch_deg / yaw_deg from q_d[0..3]
//   vehicle_attitude.roll_error_deg / pitch_error_deg / yaw_error_deg
//                                  setpoint minus estimate, on the estimate's times
//       (of a tailsitter that flies as a plane: q turned by 90 degrees of pitch)
//   vehicle_local_position.speed_h / speed_3d                from vx, vy, vz
//   vehicle_local_position.x_error / y_error / z_error       setpoint minus estimate
//   vehicle_thrust_setpoint.thrust_norm                      from xyz[0..2]
//
// A real field of the same name always wins.  A user formula is the pseudo
// topic `formula` whose field is the expression text, e.g.
// `vehicle_local_position.vx * 2 + vehicle_local_position.vy`.
//
// Times (seconds) and values stay in double end to end: a latitude or a
// microsecond counter does not fit a float.

#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace spectra::px4
{

// Pseudo topic of user formulas.
inline constexpr const char* kFormulaTopic = "formula";

// ---------------------------------------------------------------------------
// Pure math
// ---------------------------------------------------------------------------

struct EulerDeg
{
    double roll{0.0};
    double pitch{0.0};
    double yaw{0.0};
};

// ZYX (yaw-pitch-roll) Euler angles in degrees of the quaternion q = [w, x, y,
// z] (PX4 body-to-NED convention).  The quaternion is normalised first; a zero
// or non-finite quaternion gives NaN angles.  roll and yaw are in (-180, 180],
// pitch in [-90, 90].
EulerDeg quaternion_to_euler_deg(double w, double x, double y, double z);

// Wraps an angle in degrees into (-180, 180].
double wrap_deg(double degrees);

// A sampled signal: strictly or weakly increasing times and one value each.
struct SignalView
{
    std::span<const double> t;
    std::span<const double> v;
};

// `src` sampled at the times `dst_t`.
//  - resample_hold: sample and hold.  The value of the latest sample at or
//    before each time; NaN before the first sample, the last value after the
//    last sample.
//  - resample_linear: linear interpolation; NaN outside [first, last] (no
//    extrapolation).
//  - resample_angle: resample_linear() the shorter way round, for an angle
//    that wraps at `full_turn`.
std::vector<double> resample_hold(SignalView src, std::span<const double> dst_t);
std::vector<double> resample_linear(SignalView src, std::span<const double> dst_t);
std::vector<double> resample_angle(SignalView src, std::span<const double> dst_t, double full_turn);

// Sample count of a view (the shorter of times and values).
size_t signal_size(SignalView s);

// Puts every operand on the first operand's time base (linear interpolation).
// Returns one column per operand, all of the first operand's length.
std::vector<std::vector<double>> align_to_first(std::span<const SignalView> operands);

// Euclidean norm of the aligned operands, sample by sample, on the first
// operand's times.
void vector_norm(std::span<const SignalView> operands,
                 std::vector<double>&        out_t,
                 std::vector<double>&        out_v);

// Tracking error = setpoint - estimate, on the estimate's timestamps.  The
// setpoint is held (sample and hold: a setpoint is constant until the next
// one).  With `wrap_angle` the result is wrapped into (-180, 180] degrees.
// Without a setpoint in use (before the first one, after one that is NaN, or when a
// steady setpoint topic has been silent for several samples) there is no error: the
// result has no samples there, and a break between two parts.
void tracking_error(SignalView           estimate,
                    SignalView           setpoint,
                    bool                 wrap_angle,
                    std::vector<double>& out_t,
                    std::vector<double>& out_v);

// Roll, pitch and yaw (degrees) of four quaternion component series
// (w, x, y, z), on the first component's times.
void euler_from_quaternion_series(std::span<const SignalView> wxyz,
                                  std::vector<double>&        out_t,
                                  std::vector<double>&        roll,
                                  std::vector<double>&        pitch,
                                  std::vector<double>&        yaw);

// Removes the samples whose value or time is not finite.
void drop_non_finite(std::vector<double>& t, std::vector<double>& v);
// Leaves one NaN sample, which breaks a line, for each run of values that are not finite;
// none at the start and the end.
void non_finite_to_breaks(std::vector<double>& t, std::vector<double>& v);

// Breaks the line of an angle where it wraps (180 to -180 degrees), which would be drawn
// as a line over the full height.  For drawing: it adds a NaN sample between the two.
void break_at_angle_wraps(std::vector<double>& t, std::vector<double>& v, double full_turn);
// One turn in the unit of the field when it is an angle that wraps, else 0.
double angle_full_turn(std::string_view topic, std::string_view path);

// ---------------------------------------------------------------------------
// Built-in derived signals
// ---------------------------------------------------------------------------

enum class DerivedKind
{
    Euler,        // one Euler angle of the quaternion array `path_a` of the same topic
    EulerError,   // Euler angle of (topic, path_a) estimate vs (topic_b, path_b) setpoint
    Norm,         // norm of count_a scalar paths of the same topic
    ValueError,   // setpoint (topic_b, path_b) - estimate (topic, path_a), scalars
};

struct DerivedSignalDef
{
    const char* topic;   // the topic it is a pseudo-field of
    const char* name;    // the pseudo-field name
    const char* unit;
    DerivedKind kind;
    int         axis;            // 0 roll, 1 pitch, 2 yaw (Euler kinds)
    const char* path_a;          // array or scalar path
    const char* topic_b;         // setpoint topic (error kinds)
    const char* path_b;          // setpoint array or scalar path
    int         norm_count;      // Norm: how many of norm_paths are used
    const char* norm_paths[3];   // Norm: scalar paths of the same topic
};

std::span<const DerivedSignalDef> derived_signal_defs();
const DerivedSignalDef* find_derived_signal(std::string_view topic, std::string_view name);

// A field a derived signal reads: topic, instance and path.
struct DerivedInput
{
    std::string topic;
    uint8_t     multi_id{0};
    std::string path;
};

// The fields `def` reads when asked on instance `multi_id` of its topic (the
// setpoint topic of an error signal is always read at instance 0).
std::vector<DerivedInput> derived_inputs(const DerivedSignalDef& def, uint8_t multi_id);

// Reads one logged (or derived) field: times in seconds and values.
using FieldReader = std::function<bool(const std::string&   topic,
                                       uint8_t              multi_id,
                                       const std::string&   path,
                                       std::vector<double>& t,
                                       std::vector<double>& v)>;
// Does the log hold this field?
using FieldPresence =
    std::function<bool(const std::string& topic, uint8_t multi_id, const std::string& path)>;

// The names of the derived signals of `topic` (instance `multi_id`) whose inputs
// `has` accepts, in table order.
std::vector<std::string> available_derived_signals(std::string_view     topic,
                                                   uint8_t              multi_id,
                                                   const FieldPresence& has);

// The Euler angles of the quaternions computed so far, by topic, instance and
// path: a preset asks for roll, pitch and yaw of the same few quaternions.
struct EulerCache
{
    struct Angles
    {
        std::vector<double> t;
        std::vector<double> rpy[3];   // deg
    };
    std::map<std::tuple<std::string, uint8_t, std::string>, Angles> angles;
};

// Computes `def`.  False when an input cannot be read or no sample is left.
// With `cache`, a quaternion is read and converted once for all its signals.
bool compute_derived_signal(const DerivedSignalDef& def,
                            uint8_t                 multi_id,
                            const FieldReader&      read,
                            std::vector<double>&    t,
                            std::vector<double>&    v,
                            EulerCache*             cache = nullptr);

// ---------------------------------------------------------------------------
// User formulas
// ---------------------------------------------------------------------------

// One logged field a formula reads.  `multi_id` is -1 when the formula named
// no instance ("topic.field"); "topic[1].field" names instance 1.
struct FormulaOperand
{
    std::string topic;
    int         multi_id{-1};
    std::string path;
    std::string variable;   // the evaluator variable the text was rewritten to
};

struct ParsedFormula
{
    std::string                 text;        // as typed
    std::string                 rewritten;   // operands replaced by variables
    std::vector<FormulaOperand> operands;    // first = the time base
};

// Finds the logged-field operands of `text` ("topic.path" with a dotted path,
// "topic[N].path"; plain names are functions, constants or t / i / n) and
// checks the expression with the shared engine (src/math/expression_engine.hpp).
// Arithmetic: + - * / ^ %; functions sin, cos, sqrt, abs, atan2, min, max, norm,
// roll/pitch/yaw of a quaternion, and deriv / integ / lowpass over the time of
// the samples, ...
// False with `error` set when the text is empty, has no operand, names an
// unknown variable or does not parse.
bool parse_formula(const std::string& text, ParsedFormula& out, std::string& error);

// Default label of a formula: its text with each operand written as its field path
// ("battery_status.voltage_v * battery_status.current_a" -> "voltage_v * current_a").  The
// whole text when two operands have the same path or the formula does not parse.
std::string formula_short_label(const std::string& text);

// True for a field that holds a state, a flag or a counter (any whole-number type).
using FieldIsState = std::function<bool(const std::string& topic, const std::string& path)>;

// Evaluates a parsed formula.  Operands are linearly resampled onto the first
// operand's times, an angle the shorter way round; one that `is_state` keeps the
// value logged last.  Samples where an operand is missing or the result is not
// finite leave a break.  `t` inside a formula is the time since the first sample
// in seconds.  `best_instance` picks the instance of an operand that named
// none (empty: instance 0).  Samples without a result break the line.
bool evaluate_formula(const ParsedFormula&                              formula,
                      const FieldReader&                                read,
                      const std::function<uint8_t(const std::string&)>& best_instance,
                      std::vector<double>&                              t,
                      std::vector<double>&                              v,
                      std::string&                                      error,
                      const FieldIsState&                               is_state = {});

}   // namespace spectra::px4
