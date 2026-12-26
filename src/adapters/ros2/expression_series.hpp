#pragma once

// ExpressionSeries — a computed series: an expression over message fields,
// evaluated once per message.
//
// This is the evaluation core, with no ROS, ImGui or plotting in it.  The
// plot manager feeds it the samples of the fields the expression names and
// takes the output points; a bag feeds it whole loaded series.
//
// Evaluation rule
//   The expression's variables are the `$topic.field` references in the order
//   they first appear.  The FIRST variable drives the output: every time it
//   receives a sample, one output point is produced, stamped with that
//   sample's time.  The other variables are sampled and held: they contribute
//   the latest value at or before that time, also when a later one was already
//   evaluated (topics arrive with different delays).  An input whose samples are
//   all more than kMaxSkewSeconds ahead is on another clock (a header stamp
//   against a receive time): its newest value is held.  Samples that carry the
//   same time (fields of one message) are applied together before the point
//   is computed, so `$a.x - $a.y` never mixes two messages.  No point is
//   produced until every variable has received a first sample.  Results that are
//   not finite (NaN, infinity: a division by zero, `$v > 5 ? nan : $v`) give one
//   NaN point for all in a row, where the line breaks, and none before the first
//   finite one.
//
// State
//   Functions that look back (deriv, mean ...) keep their history here.  reset() forgets it, and
//   it is forgotten on its own when the driving variable's time goes backwards
//   (a restarted clock, a bag seek).
//
// Thread-safety: not thread-safe; the owner calls everything from one thread
// (the UI thread).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "math/expression_engine.hpp"

namespace spectra::adapters::ros2
{

// One variable of an expression bound to a field of a topic.
struct ExpressionInput
{
    std::string variable;     // "$/imu.linear_acceleration.x"
    std::string topic;        // "/imu"
    std::string field_path;   // "linear_acceleration.x", "position[3]"
    std::string type_name;    // "sensor_msgs/msg/Imu"; empty = look it up
};

// One output sample.
struct ExpressionPoint
{
    double t{0.0};   // seconds, the time of the driving sample
    double value{0.0};
};

// ---------------------------------------------------------------------------
// Variable names → (topic, field)
// ---------------------------------------------------------------------------

struct ResolvedVariable
{
    std::string topic;        // as discovery names it, e.g. "/imu"
    std::string field_path;   // e.g. "linear_acceleration.x"
};

// Split a variable into a topic and a field path against the known topics.
// Accepted forms (the leading '/' of the topic may be left out):
//   $/imu.linear_acceleration.x     $/imu/linear_acceleration.x
//   $imu.linear_acceleration.x      $/ns/topic.field
// The longest topic that is a prefix of the name and is followed by '.' or '/'
// wins; with `field_ok`, the longest one whose field it accepts.  A '/'
// between the field's own segments reads as '.'.  nullopt when no topic fits.
std::optional<ResolvedVariable> resolve_expression_variable(
    const std::string&                                                 variable,
    const std::vector<std::string>&                                    topics,
    const std::function<bool(const std::string&, const std::string&)>& field_ok = {});

// ---------------------------------------------------------------------------
// ExpressionSeries
// ---------------------------------------------------------------------------

class ExpressionSeries
{
   public:
    // Samples of one input, as time and value columns.
    struct InputSeries
    {
        std::span<const double> t;
        std::span<const double> v;
    };

    CompileResult compile(const std::string& expression);

    bool               compiled() const { return engine_.is_compiled(); }
    const std::string& expression() const { return engine_.expression(); }

    // The variables, in order of first appearance; input i of push() is
    // variables()[i].  The driving variable is variables()[0].
    const std::vector<std::string>& variables() const { return engine_.variables(); }

    // Queue one sample of variable `var`.  Out-of-range `var` and non-finite
    // times are ignored; a NaN value is a value, which the expression gets.
    void push(size_t var, double t, double value);

    // Evaluate everything queued, in time order, appending the output points
    // to `out`.  Clears the queue.
    void evaluate_pending(std::vector<ExpressionPoint>& out);

    // Queued samples not yet evaluated.
    size_t pending_count() const { return pending_.size(); }

    // Forget the history of functions that look back, the held values and the
    // queue.
    void reset();

    // Evaluate whole series (one per variable, each sorted by time) after a
    // reset(): the points `out` receives are what the streaming path would
    // have produced for the same samples.
    void evaluate_series(std::span<const InputSeries> inputs, std::vector<ExpressionPoint>& out);

    // How far ahead of the driving variable another input may run.
    static constexpr double kMaxSkewSeconds = 10.0;

   private:
    struct Sample
    {
        double t;
        double value;
    };

    void hold(size_t var, double t, double value);
    bool value_at(size_t var, double t, double& out);

    struct Event
    {
        double   t;
        uint32_t var;
        double   value;
    };

    ExpressionEngine    engine_;
    std::vector<double> held_;   // the values of the point being evaluated
    // Recent samples of each variable in time order, so that a driving sample that arrives
    // late still meets the values of its own time.
    std::vector<std::deque<Sample>> history_;
    std::vector<Event>              pending_;
    double                          last_t_{0.0};
    bool                            has_last_{false};
    bool                            in_line_{false};   // the last result was finite
};

}   // namespace spectra::adapters::ros2
