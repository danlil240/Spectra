#pragma once

// ExpressionEngine — the one expression parser and evaluator of Spectra.
//
// Used by the main app's plot formulas (custom transforms, function overlays),
// the derived fields of the PX4 add-on and the computed lines of the ROS 2 one.
// Works in double precision.
//
// Supported syntax:
//   Numbers       : 3.14, -1, 1e-3, .5  (out of range: inf)
//   Variables     : $imu.linear_acceleration.x
//                   $/ns/topic.field  (topics with namespace prefix)
//                   $/joint_states.position[3]  (one element of an array)
//                   x, y, s0_y, _op0  (names without '$': only with
//                   CompileOptions::plain_names; see expression_points.hpp)
//   Operators     : + - * / % ^ (right-associative power; -x^2 is -(x^2))
//   Comparisons   : < <= > >= == !=   (1 or 0)
//   And, or       : a > 1 && b < 2 || c == 0   (1 or 0; && binds tighter; a
//                   side is true when non-zero and not NaN)
//   States        : state == "FAULT", state != "OK"   (1 or 0, NaN in a gap; one side
//                   is a variable with names; CompileOptions::state_names only)
//   Conditional   : cond ? a : b      (cond is true when non-zero and not NaN)
//   Unary         : -expr  +expr
//   Functions     : sqrt cbrt abs sign sin cos tan asin acos atan sinh cosh tanh
//                   exp log ln log2 log10 floor ceil round deg rad
//                   atan2(y,x) atan(y,x) pow(a,b) mod(a,b) fmod(a,b) min(a,b) max(a,b)
//                   clamp(x, lo, hi)
//                   norm(a, b, ...)                    Euclidean length
//                   roll/pitch/yaw(qx, qy, qz, qw)     radians, ROS quaternion order
//   With memory   : deriv(x)             per second, from the time of the samples
//                                        starts anew after a missing sample
//                   integ(x)             trapezoid rule, starts at 0; a straight
//                                        line over missing samples
//                   lowpass(x, cutoff)   first order, cutoff in Hz
//                   highpass(x, cutoff)  what lowpass takes out
//                   bandstop(x, f, w)    second order: takes out f Hz, in a band
//                                        w Hz wide; NaN when the samples are too
//                                        far apart for f
//                   mean, median, rmin, rmax, rstd (x, s)
//                                        of the samples of the last s seconds,
//                                        (t - s, t]; fewer at the start
//                   delay(x, s)          x at t - s, on a straight line between
//                                        two samples; NaN where some are missing
//                   cummax(x) cummin(x)  highest and lowest value so far
//                   hold(x)              the last value, also over missing ones
//                   since(cond)          seconds since cond became true; NaN
//                                        before.  It counts on when cond is false.
//                   f, w and s are numbers, not variables.  They use the past
//                   only.  A missing sample gives NaN (hold and delay: see above)
//                   and is left out of the windows.
//                   Each call keeps its own history; it needs the time of the
//                   sample (evaluate_values / set_time) and is forgotten by
//                   reset_state() or when time goes backwards.  A call in the
//                   branch a conditional does not take sees no sample.
//   Parentheses   : ( expr )
//   Constants     : pi e inf nan
//
// Invalid input gives NaN: division or modulo by zero, the log of a value that
// is not positive, the square root of a negative value.  A missing value (NaN)
// gives NaN too, in min, max and clamp whichever argument it is; only a
// comparison with one is 0, so "x == x ? x : 0" fills gaps.
//
// Typical usage:
//   ExpressionEngine eng;
//   auto result = eng.compile("sqrt($imu.linear_acceleration.x^2 + $imu.linear_acceleration.y^2)");
//   if (!result.ok) { /* result.error contains message */ }
//
//   // Each frame, set variable values then evaluate:
//   eng.set_variable("$imu.linear_acceleration.x", 0.5);
//   eng.set_variable("$imu.linear_acceleration.y", -1.2);
//   double val = eng.evaluate();  // returns NaN on error
//
// Preset format (JSON-like, stored as string):
//   { "name": "...", "expression": "...", "variables": ["$a.b", ...] }
//
// Thread-safety:
//   Not thread-safe.  Use one engine per thread.

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace spectra
{

// ---------------------------------------------------------------------------
// CompileResult — returned by compile()
// ---------------------------------------------------------------------------

struct CompileResult
{
    bool        ok{false};
    std::string error;           // empty when ok == true
    int         error_col{-1};   // 0-based column in the expression string, -1 if unknown
};

// ---------------------------------------------------------------------------
// CompileOptions — passed to compile()
// ---------------------------------------------------------------------------

struct CompileOptions
{
    // A name without '$' that is neither a constant nor a function call is a
    // variable (x, y, s0_y, ...).  Off: such a name is an "Unknown identifier"
    // error, so a missing '$' is reported where it was typed.
    bool plain_names{false};
    // A name in quotes next to == or != is a state of the variable on the other
    // side.  state_tests() lists them, and set_state_value() says what number the
    // variable has then.  Off: an error.
    bool state_names{false};
};

// state == "FAULT"
struct StateTest
{
    std::string variable;
    std::string state;
};

// a - b > 1, with its two sides as they are written.  A side that is only the name of a
// variable is that name.
struct NumberComparison
{
    std::string left;
    std::string right;
    char        op = '=';   // '>' also for >=, '<' also for <=, '=' for == and !=
};

// ---------------------------------------------------------------------------
// ExpressionPreset — a named expression with its variable list
// ---------------------------------------------------------------------------

struct ExpressionPreset
{
    std::string              name;
    std::string              expression;
    std::vector<std::string> variables;   // extracted variable names (e.g. "$imu.acc.x")

    // Serialize to/from a compact JSON string.
    std::string             serialize() const;
    static ExpressionPreset deserialize(const std::string& json);
};

// ---------------------------------------------------------------------------
// ExpressionEngine — main class
// ---------------------------------------------------------------------------

class ExpressionEngine
{
   public:
    ExpressionEngine();
    ~ExpressionEngine();

    // Non-copyable, movable.
    ExpressionEngine(const ExpressionEngine&)            = delete;
    ExpressionEngine& operator=(const ExpressionEngine&) = delete;
    ExpressionEngine(ExpressionEngine&&) noexcept;
    ExpressionEngine& operator=(ExpressionEngine&&) noexcept;

    // ------------------------------------------------------------------
    // Compilation
    // ------------------------------------------------------------------

    // Parse and compile an expression string.
    // Extracts variable names (stored internally) and builds an AST.
    // Returns CompileResult describing success or the first parse error.
    // After a successful compile(), variables() returns the list of
    // identifiers the expression references, in order of first use.
    CompileResult compile(const std::string& expression, const CompileOptions& options = {});

    // True when a valid expression has been compiled.
    bool is_compiled() const { return root_ != nullptr; }

    // The expression string most recently passed to compile().
    const std::string& expression() const { return expression_; }

    // ------------------------------------------------------------------
    // Variables
    // ------------------------------------------------------------------

    // Variable names extracted during compile (e.g. "$imu.acc.x", or "x").
    // Populated only when is_compiled() == true.
    const std::vector<std::string>& variables() const { return variables_; }

    // Every comparison with a name in quotes, in the order of the expression.
    const std::vector<StateTest>& state_tests() const { return state_tests_; }
    // The number that state_tests()[test].variable has in that state.  NaN, no
    // number, before.
    void set_state_value(size_t test, double value);
    // Whether variables()[index] is read as a number too, not only compared with names.
    bool read_as_number(size_t index) const { return read_as_number_[index]; }

    // The comparisons of numbers that the expression is, or joins with && and ||, in order:
    // not one inside another term, nor one with a name in quotes.
    std::vector<NumberComparison> comparisons() const;

    // Set the current value of a variable.
    // key must match one of the names in variables() (exact string).
    // Safe to call with unknown keys (no-op).
    void set_variable(const std::string& key, double value);

    // Get the stored value for a variable.  Returns NaN if not found.
    double get_variable(const std::string& key) const;

    // Set all variables from a map at once.
    void set_variables(const std::unordered_map<std::string, double>& vals);

    // Reset all variable values to 0.0.
    void reset_variables();

    // ------------------------------------------------------------------
    // Evaluation
    // ------------------------------------------------------------------

    // Evaluate the compiled expression with the current variable values.
    // Returns NaN if the engine is not compiled or an arithmetic error occurs.
    double evaluate() const;

    // Evaluate with a one-shot variable map (does not persist).
    double evaluate(const std::unordered_map<std::string, double>& vars) const;

    // Time (seconds) the map-based evaluate() calls give to deriv / integ /
    // lowpass.  Default 0.
    void   set_time(double t_sec) { time_sec_ = t_sec; }
    double time() const { return time_sec_; }

    // Fast path for a stream of samples: `values` holds one value per entry of
    // variables(), in that order; `t_sec` is the time of the sample.  NaN when
    // not compiled or `values` is too short.
    double evaluate_values(std::span<const double> values, double t_sec) const;

    // Forget what deriv, mean and the others remember (a cleared plot, a restart).
    void reset_state();

    // True when the expression has a function with memory.
    bool is_stateful() const;
    // True when one of them counts seconds: not with only hold, cummax and cummin.
    bool uses_time() const;

    // ------------------------------------------------------------------
    // Presets
    // ------------------------------------------------------------------

    // Save the current expression + variable names as a named preset.
    // Overwrites any existing preset with the same name.
    void save_preset(const std::string& name);

    // Load a preset: calls compile(preset.expression).
    // Returns false if compile fails.
    bool load_preset(const std::string& name);

    // Remove a preset by name.  Returns false if not found.
    bool remove_preset(const std::string& name);

    // All stored presets (snapshot).
    std::vector<ExpressionPreset> presets() const;

    // Serialize all presets to a JSON array string.
    std::string serialize_presets() const;

    // Deserialize presets from a JSON array string (replaces existing).
    void deserialize_presets(const std::string& json);

    // ------------------------------------------------------------------
    // Static utilities
    // ------------------------------------------------------------------

    // Extract all $variable references from an expression string
    // without full compilation.  Useful for validation previews.
    static std::vector<std::string> extract_variables(const std::string& expression);

    // Returns true if `name` is a valid $variable identifier.
    static bool is_valid_variable(const std::string& name);

    // Human-readable description of the operators, constants and functions.
    // Each user of the engine describes its own variables.
    static const char* syntax_help();

    // Every function the engine knows, by group, for a function reference:
    // `insert` is a call with example arguments (x, y, s0_y ...) that compiles
    // with CompileOptions::plain_names, `note` says what it does.
    struct FunctionRef
    {
        const char* group;
        const char* insert;
        const char* note;
    };
    static std::span<const FunctionRef> function_reference();

   private:
    // ------------------------------------------------------------------
    // AST node types (forward declarations)
    // ------------------------------------------------------------------
    struct AstNode;
    using AstNodePtr = std::unique_ptr<AstNode>;

    // ------------------------------------------------------------------
    // Parser state
    // ------------------------------------------------------------------
    struct ParseState
    {
        const char* src{nullptr};
        size_t      pos{0};
        size_t      len{0};
        std::string error;
        int         error_col{-1};
        bool        plain_names{false};
        bool        state_names{false};
        int         depth{0};   // calls of the parser in each other

        char peek() const;
        char peek_at(size_t offset) const;
        void advance();
        void skip_whitespace();
        bool at_end() const;
        // False, with the error set, when a formula would use up the stack:
        // nested too deeply, or too many terms in a row (each is a step deeper
        // to evaluate).
        bool room_for_depth();
        bool room_for_terms(size_t terms);
    };

    // Recursive-descent parsing methods (each returns nullptr on error).
    AstNodePtr parse_expr(ParseState& ps);
    AstNodePtr parse_ternary(ParseState& ps);
    AstNodePtr parse_or(ParseState& ps);
    AstNodePtr parse_and(ParseState& ps);
    AstNodePtr parse_comparison(ParseState& ps);
    AstNodePtr parse_additive(ParseState& ps);
    AstNodePtr parse_multiplicative(ParseState& ps);
    AstNodePtr parse_power(ParseState& ps);
    AstNodePtr parse_unary(ParseState& ps);
    AstNodePtr parse_primary(ParseState& ps);
    AstNodePtr parse_number(ParseState& ps);
    AstNodePtr parse_variable(ParseState& ps);
    AstNodePtr parse_function_call(ParseState& ps, const std::string& name);
    // "FAULT" or 'FAULT', the reading position is at the quote.
    AstNodePtr parse_state_name(ParseState& ps);

    struct EvalContext;

    // Evaluate a compiled node.  The history of stateful nodes is mutable.
    double eval_node(const AstNode& node, const EvalContext& ctx) const;

    double evaluate_with_map(const std::unordered_map<std::string, double>* overlay) const;
    void   reset_node_state(const AstNode& node) const;
    bool   node_is_stateful(const AstNode& node) const;
    bool   node_uses_time(const AstNode& node) const;
    void   assign_variable_indices(AstNode& node);

    // Collect all variable name references from the compiled AST.
    void collect_variables(const AstNode& node, std::vector<std::string>& out) const;

    // ------------------------------------------------------------------
    // Members
    // ------------------------------------------------------------------
    std::string              expression_;
    AstNodePtr               root_;
    std::vector<std::string> variables_;
    std::vector<bool>        read_as_number_;   // per variable
    std::vector<StateTest>   state_tests_;
    std::vector<double>      state_values_;   // per test

    // Current variable values (set_variable).
    mutable std::unordered_map<std::string, double> var_values_;

    // Time handed to stateful functions by the map-based evaluate().
    double time_sec_{0.0};

    // Named presets.
    std::vector<ExpressionPreset> presets_;
};

}   // namespace spectra
