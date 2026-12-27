// ExpressionEngine — implementation.
//
// Recursive-descent parser for an arithmetic language with variables
// ($topic.field.path, or plain names such as x when the caller allows them).

#include "math/expression_engine.hpp"

#include "math/expression_memory.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

// ---------------------------------------------------------------------------
// AST node
// ---------------------------------------------------------------------------

enum class NodeKind
{
    Number,       // literal double
    Variable,     // $topic.field, or a plain name
    Constant,     // named constant: pi, e, inf, nan
    BinOp,        // + - * / % ^, the comparisons, && and ||
    UnaryMinus,   // -expr
    Function1,    // f(arg)
    Function2,    // f(arg, arg)
    FunctionN,    // f(arg, ...) — norm, clamp and the quaternion angles
    Stateful,     // deriv / integ / lowpass / highpass: remember the last sample
    Memory,       // delay, mean, ...: look further back (expression_memory.hpp)
    Ternary,      // args: condition, value if true, value if false
    StateName,    // "FAULT", only while parsing
    StateTest,    // left == "FAULT" or left != "FAULT"
};

enum class BinOpKind
{
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Pow,
    Lt,
    Le,
    Gt,
    Ge,
    Eq,
    Ne,
    And,
    Or,
};
enum class Func1Kind
{
    Sqrt,
    Cbrt,
    Abs,
    Sign,
    Sin,
    Cos,
    Tan,
    Asin,
    Acos,
    Atan,
    Sinh,
    Cosh,
    Tanh,
    Log,
    Log2,
    Log10,
    Exp,
    Floor,
    Ceil,
    Round,
    Deg,
    Rad,
};
enum class Func2Kind
{
    Atan2,
    Pow,
    Fmod,
    Min,
    Max,
};
enum class FuncNKind
{
    Norm,    // norm(a, b, ...)           Euclidean length
    Roll,    // roll(qx, qy, qz, qw)      radians
    Pitch,   // pitch(qx, qy, qz, qw)     radians
    Yaw,     // yaw(qx, qy, qz, qw)       radians
    Clamp,   // clamp(x, lo, hi)          bounds in either order
};
enum class StatefulKind
{
    Deriv,      // deriv(x)             per second, from the sample times
    Integ,      // integ(x)             trapezoid rule, starts at 0
    Lowpass,    // lowpass(x, cutoff)   first order, cutoff in Hz
    Highpass,   // highpass(x, cutoff)  what lowpass takes out
};

// What a stateful node remembers about the previous sample.
struct NodeState
{
    bool   has_prev{false};
    double t{0.0};
    double x{0.0};
    double y{0.0};   // output (integ: the running sum)
};

struct ExpressionEngine::AstNode
{
    NodeKind kind{};

    // Number
    double number{0.0};

    // Variable / Constant name
    std::string name;

    // Variable: position in ExpressionEngine::variables() (set after parsing).
    int var_index{-1};

    // StateTest: the name is `name`, and its position in state_tests().
    int state_test{-1};

    // BinOp, StateTest
    BinOpKind binop{BinOpKind::Add};

    // Function
    Func1Kind    func1{Func1Kind::Sqrt};
    Func2Kind    func2{Func2Kind::Atan2};
    FuncNKind    funcn{FuncNKind::Norm};
    StatefulKind stateful{StatefulKind::Deriv};

    // Children
    std::unique_ptr<AstNode> left;
    std::unique_ptr<AstNode> right;

    // FunctionN / Stateful: every argument (left/right unused).
    std::vector<std::unique_ptr<AstNode>> args;

    // Stateful: history.  Evaluation is const, the history is not.
    mutable NodeState state;

    // Memory: the function with its constant arguments; args has the first one.
    MemoryKind                        memory_kind{MemoryKind::Delay};
    std::unique_ptr<ExpressionMemory> memory;
};

// Values one evaluation reads.
struct ExpressionEngine::EvalContext
{
    const double* values{nullptr};   // by variables() index
    size_t        count{0};
    double        t{0.0};   // time of the sample, seconds
};

// ---------------------------------------------------------------------------
// ExpressionPreset serialization
// ---------------------------------------------------------------------------

// Minimal JSON helpers (no external dependency).

static std::string json_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s)
    {
        if (c == '"')
            out += "\\\"";
        else if (c == '\\')
            out += "\\\\";
        else if (c == '\n')
            out += "\\n";
        else if (c == '\r')
            out += "\\r";
        else if (c == '\t')
            out += "\\t";
        else
            out += c;
    }
    return out;
}

static std::string json_unescape(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '\\' && i + 1 < s.size())
        {
            ++i;
            switch (s[i])
            {
                case '"':
                    out += '"';
                    break;
                case '\\':
                    out += '\\';
                    break;
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                default:
                    out += s[i];
                    break;
            }
        }
        else
        {
            out += s[i];
        }
    }
    return out;
}

// Extract the value of a JSON string field named `key` from a flat JSON object string.
static std::string json_get_string(const std::string& json, const std::string& key)
{
    std::string search = "\"" + key + "\"";
    size_t      pos    = json.find(search);
    if (pos == std::string::npos)
        return {};
    pos += search.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':'))
        ++pos;
    if (pos >= json.size() || json[pos] != '"')
        return {};
    ++pos;   // skip opening quote
    std::string val;
    while (pos < json.size() && json[pos] != '"')
    {
        if (json[pos] == '\\' && pos + 1 < json.size())
        {
            val += '\\';
            val += json[pos + 1];
            pos += 2;
        }
        else
        {
            val += json[pos++];
        }
    }
    return json_unescape(val);
}

// Extract a JSON array of strings for a field named `key`.
static std::vector<std::string> json_get_string_array(const std::string& json,
                                                      const std::string& key)
{
    std::vector<std::string> out;
    std::string              search = "\"" + key + "\"";
    size_t                   pos    = json.find(search);
    if (pos == std::string::npos)
        return out;
    pos += search.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':'))
        ++pos;
    if (pos >= json.size() || json[pos] != '[')
        return out;
    ++pos;   // skip '['
    while (pos < json.size() && json[pos] != ']')
    {
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == ','))
            ++pos;
        if (pos >= json.size() || json[pos] == ']')
            break;
        if (json[pos] == '"')
        {
            ++pos;
            std::string s;
            while (pos < json.size() && json[pos] != '"')
            {
                if (json[pos] == '\\' && pos + 1 < json.size())
                {
                    s += '\\';
                    s += json[pos + 1];
                    pos += 2;
                }
                else
                {
                    s += json[pos++];
                }
            }
            if (pos < json.size())
                ++pos;   // skip closing quote
            out.push_back(json_unescape(s));
        }
        else
        {
            ++pos;
        }
    }
    return out;
}

std::string ExpressionPreset::serialize() const
{
    std::string j = R"({"name":")" + json_escape(name) + R"(","expression":")"
                    + json_escape(expression) + R"(","variables":[)";
    for (size_t i = 0; i < variables.size(); ++i)
    {
        if (i)
            j += ',';
        j += '"';
        j += json_escape(variables[i]);
        j += '"';
    }
    j += "]}";
    return j;
}

ExpressionPreset ExpressionPreset::deserialize(const std::string& json)
{
    ExpressionPreset p;
    p.name       = json_get_string(json, "name");
    p.expression = json_get_string(json, "expression");
    p.variables  = json_get_string_array(json, "variables");
    return p;
}

// ---------------------------------------------------------------------------
// ParseState helpers
// ---------------------------------------------------------------------------

char ExpressionEngine::ParseState::peek() const
{
    if (pos >= len)
        return '\0';
    return src[pos];
}

char ExpressionEngine::ParseState::peek_at(size_t offset) const
{
    if (pos + offset >= len)
        return '\0';
    return src[pos + offset];
}

void ExpressionEngine::ParseState::advance()
{
    if (pos < len)
        ++pos;
}

void ExpressionEngine::ParseState::skip_whitespace()
{
    while (pos < len && std::isspace(static_cast<unsigned char>(src[pos])))
        ++pos;
}

bool ExpressionEngine::ParseState::at_end() const
{
    return pos >= len;
}

// ---------------------------------------------------------------------------
// Constructor / Destructor / Move
// ---------------------------------------------------------------------------

ExpressionEngine::ExpressionEngine()  = default;
ExpressionEngine::~ExpressionEngine() = default;

ExpressionEngine::ExpressionEngine(ExpressionEngine&&) noexcept            = default;
ExpressionEngine& ExpressionEngine::operator=(ExpressionEngine&&) noexcept = default;

// ---------------------------------------------------------------------------
// compile()
// ---------------------------------------------------------------------------

CompileResult ExpressionEngine::compile(const std::string&    expression,
                                        const CompileOptions& options)
{
    expression_ = expression;
    root_.reset();
    variables_.clear();
    read_as_number_.clear();
    state_tests_.clear();
    state_values_.clear();
    var_values_.clear();

    if (expression.empty())
    {
        CompileResult r;
        r.ok    = false;
        r.error = "Expression is empty";
        return r;
    }

    ParseState ps;
    ps.src         = expression.c_str();
    ps.len         = expression.size();
    ps.pos         = 0;
    ps.plain_names = options.plain_names;
    ps.state_names = options.state_names;

    AstNodePtr node = parse_expr(ps);

    if (!node)
    {
        CompileResult r;
        r.ok        = false;
        r.error     = ps.error.empty() ? "Parse error" : ps.error;
        r.error_col = ps.error_col;
        return r;
    }

    ps.skip_whitespace();
    if (!ps.at_end())
    {
        CompileResult r;
        r.ok        = false;
        r.error     = "Unexpected character '" + std::string(1, ps.peek()) + "'";
        r.error_col = static_cast<int>(ps.pos);
        return r;
    }

    // Collect variable references.
    std::vector<std::string> vars_raw;
    collect_variables(*node, vars_raw);
    // Deduplicate while preserving order.
    std::vector<std::string> vars_dedup;
    for (auto& v : vars_raw)
    {
        if (std::find(vars_dedup.begin(), vars_dedup.end(), v) == vars_dedup.end())
            vars_dedup.push_back(v);
    }
    variables_ = std::move(vars_dedup);
    read_as_number_.assign(variables_.size(), false);
    assign_variable_indices(*node);
    root_ = std::move(node);

    CompileResult r;
    r.ok = true;
    return r;
}

// ---------------------------------------------------------------------------
// Variable management
// ---------------------------------------------------------------------------

void ExpressionEngine::set_state_value(size_t test, double value)
{
    if (test < state_values_.size())
        state_values_[test] = value;
}

void ExpressionEngine::set_variable(const std::string& key, double value)
{
    var_values_[key] = value;
}

double ExpressionEngine::get_variable(const std::string& key) const
{
    auto it = var_values_.find(key);
    if (it == var_values_.end())
        return std::numeric_limits<double>::quiet_NaN();
    return it->second;
}

void ExpressionEngine::set_variables(const std::unordered_map<std::string, double>& vals)
{
    for (auto& kv : vals)
        var_values_[kv.first] = kv.second;
}

void ExpressionEngine::reset_variables()
{
    var_values_.clear();
    for (const auto& name : variables_)
        var_values_[name] = 0.0;
}

// ---------------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------------

double ExpressionEngine::evaluate() const
{
    return evaluate_with_map(nullptr);
}

double ExpressionEngine::evaluate(const std::unordered_map<std::string, double>& vars) const
{
    return evaluate_with_map(&vars);
}

double ExpressionEngine::evaluate_with_map(
    const std::unordered_map<std::string, double>* overlay) const
{
    if (!root_)
        return std::numeric_limits<double>::quiet_NaN();

    // The variables by index; one that was never set is NaN.  A supplied map
    // wins over the stored values for this call only.
    std::vector<double> values(variables_.size(), std::numeric_limits<double>::quiet_NaN());
    for (size_t i = 0; i < variables_.size(); ++i)
    {
        if (overlay)
        {
            const auto it = overlay->find(variables_[i]);
            if (it != overlay->end())
            {
                values[i] = it->second;
                continue;
            }
        }
        const auto it = var_values_.find(variables_[i]);
        if (it != var_values_.end())
            values[i] = it->second;
    }

    EvalContext ctx;
    ctx.values = values.data();
    ctx.count  = values.size();
    ctx.t      = time_sec_;
    return eval_node(*root_, ctx);
}

double ExpressionEngine::evaluate_values(std::span<const double> values, double t_sec) const
{
    if (!root_ || values.size() < variables_.size())
        return std::numeric_limits<double>::quiet_NaN();

    EvalContext ctx;
    ctx.values = values.data();
    ctx.count  = values.size();
    ctx.t      = t_sec;
    return eval_node(*root_, ctx);
}

void ExpressionEngine::reset_state()
{
    if (root_)
        reset_node_state(*root_);
}

bool ExpressionEngine::is_stateful() const
{
    return root_ && node_is_stateful(*root_);
}

bool ExpressionEngine::uses_time() const
{
    return root_ && node_uses_time(*root_);
}

bool ExpressionEngine::node_uses_time(const AstNode& n) const
{
    const bool any_time = n.memory_kind == MemoryKind::CumMax || n.memory_kind == MemoryKind::CumMin
                          || n.memory_kind == MemoryKind::Hold;
    return n.kind == NodeKind::Stateful || (n.kind == NodeKind::Memory && !any_time)
           || (n.left && node_uses_time(*n.left)) || (n.right && node_uses_time(*n.right))
           || std::any_of(n.args.begin(),
                          n.args.end(),
                          [this](const AstNodePtr& a) { return node_uses_time(*a); });
}

void ExpressionEngine::reset_node_state(const AstNode& n) const
{
    n.state = NodeState{};
    if (n.memory)
        n.memory->reset();
    if (n.left)
        reset_node_state(*n.left);
    if (n.right)
        reset_node_state(*n.right);
    for (const auto& a : n.args)
        reset_node_state(*a);
}

bool ExpressionEngine::node_is_stateful(const AstNode& n) const
{
    if (n.kind == NodeKind::Stateful || n.kind == NodeKind::Memory)
        return true;
    if (n.left && node_is_stateful(*n.left))
        return true;
    if (n.right && node_is_stateful(*n.right))
        return true;
    for (const auto& a : n.args)
    {
        if (node_is_stateful(*a))
            return true;
    }
    return false;
}

void ExpressionEngine::assign_variable_indices(AstNode& n)
{
    const auto index_of = [this](const std::string& name)
    {
        const auto it = std::find(variables_.begin(), variables_.end(), name);
        return it == variables_.end() ? -1 : static_cast<int>(it - variables_.begin());
    };
    if (n.kind == NodeKind::StateTest)
    {
        n.left->var_index = index_of(n.left->name);
        n.state_test      = static_cast<int>(state_tests_.size());
        state_tests_.push_back({n.left->name, n.name});
        state_values_.push_back(std::numeric_limits<double>::quiet_NaN());
        return;
    }
    if (n.kind == NodeKind::Variable)
    {
        n.var_index = index_of(n.name);
        if (n.var_index >= 0)
            read_as_number_[static_cast<size_t>(n.var_index)] = true;
        return;
    }
    if (n.left)
        assign_variable_indices(*n.left);
    if (n.right)
        assign_variable_indices(*n.right);
    for (auto& a : n.args)
        assign_variable_indices(*a);
}

namespace
{

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool is_true(double v)
{
    return v != 0.0 && !std::isnan(v);
}

// A sample earlier than the previous one means time went backwards (a
// restarted clock, a bag seek): the history no longer applies.  Nor does it
// after a missing sample: there is no slope over a gap.
double stateful_deriv(NodeState& st, double t, double x)
{
    if (!std::isfinite(x))
        st.has_prev = false;
    if (!std::isfinite(t) || !std::isfinite(x))
        return kNaN;
    if (!st.has_prev || t < st.t)
    {
        st = NodeState{true, t, x, kNaN};
        return kNaN;
    }
    if (t == st.t)
        return st.y;
    st.y = (x - st.x) / (t - st.t);
    st.t = t;
    st.x = x;
    return st.y;
}

double stateful_integ(NodeState& st, double t, double x)
{
    if (!std::isfinite(t) || !std::isfinite(x))
        return kNaN;
    if (!st.has_prev || t < st.t)
    {
        st = NodeState{true, t, x, 0.0};
        return 0.0;
    }
    if (t == st.t)
        return st.y;
    st.y += 0.5 * (x + st.x) * (t - st.t);
    st.t = t;
    st.x = x;
    return st.y;
}

double stateful_lowpass(NodeState& st, double t, double x, double cutoff_hz)
{
    if (!std::isfinite(t) || !std::isfinite(x) || !std::isfinite(cutoff_hz) || cutoff_hz <= 0.0)
        return kNaN;
    if (!st.has_prev || t < st.t)
    {
        st = NodeState{true, t, x, x};
        return x;
    }
    if (t == st.t)
        return st.y;
    const double dt    = t - st.t;
    const double rc    = 1.0 / (2.0 * M_PI * cutoff_hz);
    const double alpha = dt / (rc + dt);
    st.y += alpha * (x - st.y);
    st.t = t;
    st.x = x;
    return st.y;
}

// Unit quaternion (x, y, z, w) from the four values; false when it has no
// direction (all zero or not finite).
bool normalized_quaternion(double& x, double& y, double& z, double& w)
{
    const double n = std::sqrt(x * x + y * y + z * z + w * w);
    if (!std::isfinite(n) || n <= 0.0)
        return false;
    x /= n;
    y /= n;
    z /= n;
    w /= n;
    return true;
}

}   // namespace

double ExpressionEngine::eval_node(const AstNode& n, const EvalContext& ctx) const
{
    switch (n.kind)
    {
        case NodeKind::Number:
            return n.number;

        case NodeKind::Variable:
        {
            if (n.var_index < 0 || static_cast<size_t>(n.var_index) >= ctx.count)
                return kNaN;
            return ctx.values[n.var_index];
        }

        case NodeKind::Constant:
        {
            if (n.name == "pi")
                return M_PI;
            if (n.name == "e")
                return M_E;
            if (n.name == "inf")
                return std::numeric_limits<double>::infinity();
            return kNaN;
        }

        case NodeKind::StateTest:
        {
            const double state = eval_node(*n.left, ctx);
            if (std::isnan(state) || n.state_test < 0)
                return kNaN;
            const bool same = state == state_values_[static_cast<size_t>(n.state_test)];
            return same == (n.binop == BinOpKind::Eq) ? 1.0 : 0.0;
        }

        case NodeKind::StateName:
            return kNaN;

        case NodeKind::UnaryMinus:
            return -eval_node(*n.left, ctx);

        case NodeKind::BinOp:
        {
            double lv = eval_node(*n.left, ctx);
            double rv = eval_node(*n.right, ctx);
            switch (n.binop)
            {
                case BinOpKind::Add:
                    return lv + rv;
                case BinOpKind::Sub:
                    return lv - rv;
                case BinOpKind::Mul:
                    return lv * rv;
                case BinOpKind::Div:
                    if (rv == 0.0)
                        return kNaN;
                    return lv / rv;
                case BinOpKind::Mod:
                    if (rv == 0.0)
                        return kNaN;
                    return std::fmod(lv, rv);
                case BinOpKind::Pow:
                    return std::pow(lv, rv);
                case BinOpKind::Lt:
                    return lv < rv ? 1.0 : 0.0;
                case BinOpKind::Le:
                    return lv <= rv ? 1.0 : 0.0;
                case BinOpKind::Gt:
                    return lv > rv ? 1.0 : 0.0;
                case BinOpKind::Ge:
                    return lv >= rv ? 1.0 : 0.0;
                case BinOpKind::Eq:
                    return lv == rv ? 1.0 : 0.0;
                case BinOpKind::Ne:
                    return lv != rv ? 1.0 : 0.0;
                case BinOpKind::And:
                    return is_true(lv) && is_true(rv) ? 1.0 : 0.0;
                case BinOpKind::Or:
                    return is_true(lv) || is_true(rv) ? 1.0 : 0.0;
            }
            break;
        }

        case NodeKind::Ternary:
        {
            if (n.args.size() != 3)
                return kNaN;
            const bool take = is_true(eval_node(*n.args[0], ctx));
            return eval_node(*n.args[take ? 1 : 2], ctx);
        }

        case NodeKind::Function1:
        {
            double a = eval_node(*n.left, ctx);
            switch (n.func1)
            {
                case Func1Kind::Sqrt:
                    return a >= 0.0 ? std::sqrt(a) : kNaN;
                case Func1Kind::Cbrt:
                    return std::cbrt(a);
                case Func1Kind::Abs:
                    return std::fabs(a);
                case Func1Kind::Sign:
                    return a > 0.0 ? 1.0 : (a < 0.0 ? -1.0 : (std::isnan(a) ? kNaN : 0.0));
                case Func1Kind::Sin:
                    return std::sin(a);
                case Func1Kind::Cos:
                    return std::cos(a);
                case Func1Kind::Tan:
                    return std::tan(a);
                case Func1Kind::Asin:
                    return std::asin(a);
                case Func1Kind::Acos:
                    return std::acos(a);
                case Func1Kind::Atan:
                    return std::atan(a);
                case Func1Kind::Sinh:
                    return std::sinh(a);
                case Func1Kind::Cosh:
                    return std::cosh(a);
                case Func1Kind::Tanh:
                    return std::tanh(a);
                case Func1Kind::Log:
                    return a > 0.0 ? std::log(a) : kNaN;
                case Func1Kind::Log2:
                    return a > 0.0 ? std::log2(a) : kNaN;
                case Func1Kind::Log10:
                    return a > 0.0 ? std::log10(a) : kNaN;
                case Func1Kind::Exp:
                    return std::exp(a);
                case Func1Kind::Floor:
                    return std::floor(a);
                case Func1Kind::Ceil:
                    return std::ceil(a);
                case Func1Kind::Round:
                    return std::round(a);
                case Func1Kind::Deg:
                    return a * (180.0 / M_PI);
                case Func1Kind::Rad:
                    return a * (M_PI / 180.0);
            }
            break;
        }

        case NodeKind::Function2:
        {
            double a = eval_node(*n.left, ctx);
            double b = eval_node(*n.right, ctx);
            switch (n.func2)
            {
                case Func2Kind::Atan2:
                    return std::atan2(a, b);
                case Func2Kind::Pow:
                    return std::pow(a, b);
                case Func2Kind::Fmod:
                    return std::fmod(a, b);
                // std::min and std::max give the first argument when one is NaN.
                case Func2Kind::Min:
                    return std::isnan(b) ? b : std::min(a, b);
                case Func2Kind::Max:
                    return std::isnan(b) ? b : std::max(a, b);
            }
            break;
        }

        case NodeKind::FunctionN:
        {
            if (n.funcn == FuncNKind::Clamp)
            {
                if (n.args.size() != 3)
                    return kNaN;
                const double v  = eval_node(*n.args[0], ctx);
                double       lo = eval_node(*n.args[1], ctx);
                double       hi = eval_node(*n.args[2], ctx);
                if (std::isnan(v) || std::isnan(lo) || std::isnan(hi))
                    return kNaN;
                // std::clamp requires !(hi < lo): accept the bounds in either order.
                if (hi < lo)
                    std::swap(lo, hi);
                return std::clamp(v, lo, hi);
            }
            if (n.funcn == FuncNKind::Norm)
            {
                double sum = 0.0;
                for (const auto& arg : n.args)
                {
                    const double v = eval_node(*arg, ctx);
                    sum += v * v;
                }
                return std::sqrt(sum);
            }

            if (n.args.size() != 4)
                return kNaN;
            double qx = eval_node(*n.args[0], ctx);
            double qy = eval_node(*n.args[1], ctx);
            double qz = eval_node(*n.args[2], ctx);
            double qw = eval_node(*n.args[3], ctx);
            if (!normalized_quaternion(qx, qy, qz, qw))
                return kNaN;
            switch (n.funcn)
            {
                case FuncNKind::Roll:
                    return std::atan2(2.0 * (qw * qx + qy * qz), 1.0 - 2.0 * (qx * qx + qy * qy));
                case FuncNKind::Pitch:
                {
                    const double s = std::clamp(2.0 * (qw * qy - qz * qx), -1.0, 1.0);
                    return std::asin(s);
                }
                case FuncNKind::Yaw:
                    return std::atan2(2.0 * (qw * qz + qx * qy), 1.0 - 2.0 * (qy * qy + qz * qz));
                case FuncNKind::Norm:
                case FuncNKind::Clamp:
                    break;
            }
            break;
        }

        case NodeKind::Stateful:
        {
            if (n.args.empty())
                return kNaN;
            const double x = eval_node(*n.args[0], ctx);
            switch (n.stateful)
            {
                case StatefulKind::Deriv:
                    return stateful_deriv(n.state, ctx.t, x);
                case StatefulKind::Integ:
                    return stateful_integ(n.state, ctx.t, x);
                case StatefulKind::Lowpass:
                {
                    if (n.args.size() < 2)
                        return kNaN;
                    const double cutoff = eval_node(*n.args[1], ctx);
                    return stateful_lowpass(n.state, ctx.t, x, cutoff);
                }
                case StatefulKind::Highpass:
                {
                    if (n.args.size() < 2)
                        return kNaN;
                    const double cutoff = eval_node(*n.args[1], ctx);
                    return x - stateful_lowpass(n.state, ctx.t, x, cutoff);
                }
            }
            break;
        }

        case NodeKind::Memory:
        {
            const double x = eval_node(*n.args[0], ctx);
            // A condition is true when it is not zero and not NaN.
            if (n.memory_kind == MemoryKind::Since)
                return n.memory->next(ctx.t, x != 0.0 && !std::isnan(x) ? 1.0 : 0.0);
            return n.memory->next(ctx.t, x);
        }
    }
    return kNaN;
}

// ---------------------------------------------------------------------------
// collect_variables()
// ---------------------------------------------------------------------------

void ExpressionEngine::collect_variables(const AstNode& n, std::vector<std::string>& out) const
{
    if (n.kind == NodeKind::Variable)
    {
        out.push_back(n.name);
        return;
    }
    if (n.left)
        collect_variables(*n.left, out);
    if (n.right)
        collect_variables(*n.right, out);
    for (const auto& a : n.args)
        collect_variables(*a, out);
}

// ---------------------------------------------------------------------------
// Presets
// ---------------------------------------------------------------------------

void ExpressionEngine::save_preset(const std::string& name)
{
    ExpressionPreset p;
    p.name       = name;
    p.expression = expression_;
    p.variables  = variables_;

    for (auto& existing : presets_)
    {
        if (existing.name == name)
        {
            existing = p;
            return;
        }
    }
    presets_.push_back(std::move(p));
}

bool ExpressionEngine::load_preset(const std::string& name)
{
    for (const auto& p : presets_)
    {
        if (p.name == name)
        {
            auto r = compile(p.expression);
            return r.ok;
        }
    }
    return false;
}

bool ExpressionEngine::remove_preset(const std::string& name)
{
    auto it = std::find_if(presets_.begin(),
                           presets_.end(),
                           [&name](const ExpressionPreset& p) { return p.name == name; });
    if (it == presets_.end())
        return false;
    presets_.erase(it);
    return true;
}

std::vector<ExpressionPreset> ExpressionEngine::presets() const
{
    return presets_;
}

std::string ExpressionEngine::serialize_presets() const
{
    std::string j = "[";
    for (size_t i = 0; i < presets_.size(); ++i)
    {
        if (i)
            j += ',';
        j += presets_[i].serialize();
    }
    j += "]";
    return j;
}

void ExpressionEngine::deserialize_presets(const std::string& json)
{
    presets_.clear();
    // Find array bounds.
    size_t start = json.find('[');
    if (start == std::string::npos)
        return;
    ++start;

    // Walk through top-level objects.
    size_t pos = start;
    while (pos < json.size())
    {
        while (pos < json.size() && json[pos] != '{' && json[pos] != ']')
            ++pos;
        if (pos >= json.size() || json[pos] == ']')
            break;
        // Find matching '}'
        int    depth     = 0;
        size_t obj_start = pos;
        size_t obj_end   = pos;
        while (pos < json.size())
        {
            if (json[pos] == '{')
                ++depth;
            else if (json[pos] == '}')
            {
                --depth;
                if (depth == 0)
                {
                    obj_end = pos;
                    ++pos;
                    break;
                }
            }
            ++pos;
        }
        std::string      obj = json.substr(obj_start, obj_end - obj_start + 1);
        ExpressionPreset p   = ExpressionPreset::deserialize(obj);
        if (!p.name.empty())
            presets_.push_back(std::move(p));
    }
}

// ---------------------------------------------------------------------------
// Static utilities
// ---------------------------------------------------------------------------

// Characters of a variable name outside an array index.
static bool is_variable_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '/';
}

// `text[pos]` starts "[digits]": the position after the ']'.  `pos` otherwise.
static size_t array_index_end(const std::string& text, size_t pos)
{
    if (pos >= text.size() || text[pos] != '[')
        return pos;
    size_t i = pos + 1;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])))
        ++i;
    if (i == pos + 1 || i >= text.size() || text[i] != ']')
        return pos;
    return i + 1;
}

std::vector<std::string> ExpressionEngine::extract_variables(const std::string& expression)
{
    std::vector<std::string> out;
    const size_t             len = expression.size();
    size_t                   i   = 0;
    while (i < len)
    {
        if (expression[i] == '$')
        {
            size_t start = i;
            ++i;
            // Variable: letters, digits, '_', '.', '/', and array indexes "[3]".
            while (i < len)
            {
                if (is_variable_char(expression[i]))
                {
                    ++i;
                    continue;
                }
                const size_t close = array_index_end(expression, i);
                if (close == i)
                    break;
                i = close;
            }
            std::string v = expression.substr(start, i - start);
            if (v.size() > 1)
                out.push_back(v);
        }
        else if (expression[i] == '"' || expression[i] == '\'')
        {
            // The name of a state.
            const size_t close = expression.find(expression[i], i + 1);
            i                  = close == std::string::npos ? len : close + 1;
        }
        else
        {
            ++i;
        }
    }
    // Deduplicate.
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool ExpressionEngine::is_valid_variable(const std::string& name)
{
    if (name.empty() || name[0] != '$')
        return false;
    if (name.size() < 2)
        return false;
    for (size_t i = 1; i < name.size();)
    {
        if (is_variable_char(name[i]))
        {
            ++i;
            continue;
        }
        const size_t close = array_index_end(name, i);
        if (close == i)
            return false;
        i = close;
    }
    return true;
}

const char* ExpressionEngine::syntax_help()
{
    return "Operators:  + - * / % ^ (power)   < <= > >= == !=   && ||   cond ? a : b\n"
           "Constants:  pi  e  inf  nan\n"
           "Functions:  sqrt  cbrt  abs  sign  exp  log (=ln)  log2  log10\n"
           "            sin  cos  tan  asin  acos  atan  sinh  cosh  tanh  deg  rad\n"
           "            floor  ceil  round  min(a,b)  max(a,b)  pow(a,b)  mod(a,b)\n"
           "            atan2(y,x)  clamp(x,lo,hi)  norm(a,b,...)\n"
           "            roll(qx,qy,qz,qw)  pitch(...)  yaw(...)  [radians]\n"
           "            deriv(x)  integ(x)  lowpass(x, cutoff_hz)  [use the sample time]\n"
           "            highpass(x, cutoff_hz)  bandstop(x, hz, width_hz)\n"
           "            mean(x, s)  median(x, s)  rmin(x, s)  rmax(x, s)  rstd(x, s)\n"
           "            delay(x, s)  since(cond)  hold(x)  cummax(x)  cummin(x)\n"
           "Grouping:   ( expr )";
}

std::span<const ExpressionEngine::FunctionRef> ExpressionEngine::function_reference()
{
    static constexpr FunctionRef kRefs[] = {
        {"Signal", "deriv(y)", "derivative per second, from the sample times; none over a gap"},
        {"Signal",
         "integ(y)",
         "running integral over time (trapezoid), starts at 0; a straight line over gaps"},
        {"Signal", "lowpass(y, 5)", "first-order low-pass, cutoff in Hz"},
        {"Signal", "highpass(y, 5)", "what lowpass takes out"},
        {"Signal", "bandstop(y, 50, 5)", "takes out 50 Hz, in a band 5 Hz wide"},
        {"Over time", "mean(y, 2)", "mean of the last 2 seconds"},
        {"Over time", "median(y, 2)", ""},
        {"Over time", "rmin(y, 2)", "lowest value of the last 2 seconds; rmax the highest"},
        {"Over time", "rmax(y, 2)", ""},
        {"Over time", "rstd(y, 2)", "standard deviation (n - 1) of the last 2 seconds"},
        {"Over time", "delay(y, 0.5)", "y as it was 0.5 seconds before"},
        {"Over time", "cummax(y)", "highest value so far; cummin the lowest"},
        {"Over time", "cummin(y)", ""},
        {"Over time", "hold(y)", "the last value goes on over gaps"},
        {"Over time", "since(y > 0)", "seconds since the condition became true"},
        {"Trigonometric", "sin(x)", "sine (radians); also cos, tan"},
        {"Trigonometric", "cos(x)", ""},
        {"Trigonometric", "tan(x)", ""},
        {"Trigonometric", "asin(y)", "inverse sine; also acos, atan"},
        {"Trigonometric", "acos(y)", ""},
        {"Trigonometric", "atan(y)", ""},
        {"Trigonometric", "atan2(y, x)", "angle of (x, y)"},
        {"Hyperbolic", "sinh(x)", ""},
        {"Hyperbolic", "cosh(x)", ""},
        {"Hyperbolic", "tanh(x)", ""},
        {"Exponential", "exp(x)", ""},
        {"Exponential", "log(y)", "natural log; ln is the same"},
        {"Exponential", "ln(y)", ""},
        {"Exponential", "log2(y)", ""},
        {"Exponential", "log10(y)", ""},
        {"Power", "sqrt(y)", ""},
        {"Power", "cbrt(y)", ""},
        {"Power", "pow(y, 2)", "also y^2"},
        {"Rounding", "abs(y)", ""},
        {"Rounding", "sign(y)", ""},
        {"Rounding", "floor(y)", ""},
        {"Rounding", "ceil(y)", ""},
        {"Rounding", "round(y)", ""},
        {"Rounding", "mod(y, 360)", "remainder (fmod is the same; also y % 360)"},
        {"Rounding", "fmod(y, 360)", ""},
        {"Comparison", "min(y, 0)", "a gap stays a gap; also in max and clamp"},
        {"Comparison", "max(y, 0)", ""},
        {"Comparison", "clamp(y, 0, 1)", "limit to [lo, hi]"},
        {"Vector", "norm(s0_y, s1_y, s2_y)", "length sqrt(a^2 + b^2 + ...) of 1 to 16 values"},
        {"Attitude", "roll(s0_y, s1_y, s2_y, s3_y)", "Euler angle of quaternion (x, y, z, w), rad"},
        {"Attitude", "pitch(s0_y, s1_y, s2_y, s3_y)", ""},
        {"Attitude", "yaw(s0_y, s1_y, s2_y, s3_y)", ""},
        {"Conversion", "deg(y)", "radians to degrees"},
        {"Conversion", "rad(y)", "degrees to radians"},
    };
    return kRefs;
}

// ---------------------------------------------------------------------------
// Recursive-descent parser
// ---------------------------------------------------------------------------
// Grammar (standard math precedence; unary minus binds looser than '^'):
//   expr         → ternary
//   ternary      → or ('?' ternary ':' ternary)?   (right-associative)
//   or           → and ('||' and)*
//   and          → comparison ('&&' comparison)*
//   comparison   → additive (('<' | '<=' | '>' | '>=' | '==' | '!=') additive)*
//                | variable ('==' | '!=') state     (CompileOptions::state_names only)
//   state        → '"' any '"' | "'" any "'"        (on either side of the variable)
//   additive     → multiplicative (('+' | '-') multiplicative)*
//   multiplicative → unary (('*' | '/' | '%') unary)*
//   unary        → ('-' | '+') unary | power
//   power        → primary ('^' unary)?    (right-associative: 2^3^2 = 2^9, -x^2 = -(x^2))
//   primary      → number | variable | constant | func_call | '(' expr ')'
//   func_call    → name '(' expr (',' expr)* ')'
//   variable     → '$' (alnum | '_' | '.' | '/' | '[' digit+ ']')+
//                | name                     (CompileOptions::plain_names only)
//   number       → digit* ('.' digit*)? (('e'|'E') ['+'|'-'] digit+)?
// ---------------------------------------------------------------------------

bool ExpressionEngine::ParseState::room_for_depth()
{
    constexpr int kMaxDepth = 500;   // about 250 brackets in each other
    if (depth <= kMaxDepth)
        return true;
    error     = "Expression is nested too deeply";
    error_col = static_cast<int>(pos);
    return false;
}

bool ExpressionEngine::ParseState::room_for_terms(size_t terms)
{
    constexpr size_t kMaxTerms = 1000;
    if (terms <= kMaxTerms)
        return true;
    error     = "Expression has too many terms in a row";
    error_col = static_cast<int>(pos);
    return false;
}

namespace
{
struct DepthGuard
{
    explicit DepthGuard(int& d) : depth(d) { ++depth; }
    ~DepthGuard() { --depth; }
    DepthGuard(const DepthGuard&)            = delete;
    DepthGuard& operator=(const DepthGuard&) = delete;
    int&        depth;
};
}   // namespace

ExpressionEngine::AstNodePtr ExpressionEngine::parse_expr(ParseState& ps)
{
    return parse_ternary(ps);
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_ternary(ParseState& ps)
{
    const DepthGuard guard(ps.depth);
    if (!ps.room_for_depth())
        return nullptr;
    auto cond = parse_or(ps);
    if (!cond)
        return nullptr;

    ps.skip_whitespace();
    if (ps.at_end() || ps.peek() != '?')
        return cond;
    ps.advance();   // consume '?'

    auto if_true = parse_ternary(ps);
    if (!if_true)
        return nullptr;
    ps.skip_whitespace();
    if (ps.at_end() || ps.peek() != ':')
    {
        ps.error     = "Expected ':' in a conditional (cond ? a : b)";
        ps.error_col = static_cast<int>(ps.pos);
        return nullptr;
    }
    ps.advance();   // consume ':'
    auto if_false = parse_ternary(ps);
    if (!if_false)
        return nullptr;

    auto node  = std::make_unique<AstNode>();
    node->kind = NodeKind::Ternary;
    node->args.push_back(std::move(cond));
    node->args.push_back(std::move(if_true));
    node->args.push_back(std::move(if_false));
    return node;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_or(ParseState& ps)
{
    auto lhs = parse_and(ps);
    if (!lhs)
        return nullptr;

    ps.skip_whitespace();
    for (size_t terms = 1; ps.peek() == '|' && ps.peek_at(1) == '|'; ++terms)
    {
        ps.advance();
        ps.advance();
        auto rhs = ps.room_for_terms(terms) ? parse_and(ps) : nullptr;
        if (!rhs)
            return nullptr;

        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = BinOpKind::Or;
        node->left  = std::move(lhs);
        node->right = std::move(rhs);
        lhs         = std::move(node);
        ps.skip_whitespace();
    }
    return lhs;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_and(ParseState& ps)
{
    auto lhs = parse_comparison(ps);
    if (!lhs)
        return nullptr;

    ps.skip_whitespace();
    for (size_t terms = 1; ps.peek() == '&' && ps.peek_at(1) == '&'; ++terms)
    {
        ps.advance();
        ps.advance();
        auto rhs = ps.room_for_terms(terms) ? parse_comparison(ps) : nullptr;
        if (!rhs)
            return nullptr;

        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = BinOpKind::And;
        node->left  = std::move(lhs);
        node->right = std::move(rhs);
        lhs         = std::move(node);
        ps.skip_whitespace();
    }
    return lhs;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_state_name(ParseState& ps)
{
    const size_t start = ps.pos;
    const char   quote = ps.peek();
    ps.advance();
    while (!ps.at_end() && ps.peek() != quote)
        ps.advance();
    if (ps.at_end() || !ps.state_names)
    {
        ps.error     = ps.state_names ? std::string("A closing ") + quote + " is missing"
                                      : "Names in quotes are not supported here";
        ps.error_col = static_cast<int>(start);
        return nullptr;
    }
    auto node  = std::make_unique<AstNode>();
    node->kind = NodeKind::StateName;
    node->name.assign(ps.src + start + 1, ps.pos - start - 1);
    ps.advance();
    return node;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_comparison(ParseState& ps)
{
    const auto parse_side = [&]
    {
        ps.skip_whitespace();
        return ps.peek() == '"' || ps.peek() == '\'' ? parse_state_name(ps) : parse_additive(ps);
    };
    ps.skip_whitespace();
    const size_t start = ps.pos;
    auto         lhs   = parse_side();
    if (!lhs)
        return nullptr;

    // Two-character operators first, so "<=" is not read as "<" then "=".
    struct Comparison
    {
        char      first;
        char      second;   // '\0' for a one-character operator
        BinOpKind op;
    };
    static constexpr Comparison kComparisons[] = {
        {'<', '=', BinOpKind::Le},
        {'>', '=', BinOpKind::Ge},
        {'=', '=', BinOpKind::Eq},
        {'!', '=', BinOpKind::Ne},
        {'<', '\0', BinOpKind::Lt},
        {'>', '\0', BinOpKind::Gt},
    };

    for (size_t terms = 1;; ++terms)
    {
        ps.skip_whitespace();
        const Comparison* found = nullptr;
        for (const Comparison& c : kComparisons)
        {
            if (ps.peek() == c.first && (c.second == '\0' || ps.peek_at(1) == c.second))
            {
                found = &c;
                break;
            }
        }
        if (!found)
            break;
        ps.advance();
        if (found->second != '\0')
            ps.advance();

        auto rhs = ps.room_for_terms(terms) ? parse_side() : nullptr;
        if (!rhs)
            return nullptr;
        if (lhs->kind == NodeKind::StateName)
            std::swap(lhs, rhs);
        if (rhs->kind == NodeKind::StateName)
        {
            const bool equality = found->op == BinOpKind::Eq || found->op == BinOpKind::Ne;
            if (!equality || lhs->kind != NodeKind::Variable)
            {
                ps.error = equality ? "Only a series of states can be compared with \"" + rhs->name
                                          + "\", as in state == \"" + rhs->name + "\""
                                    : "States can only be compared with == and !=";
                ps.error_col = static_cast<int>(start);
                return nullptr;
            }
            rhs->kind  = NodeKind::StateTest;
            rhs->binop = found->op;
            rhs->left  = std::move(lhs);
            lhs        = std::move(rhs);
            continue;
        }
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = found->op;
        node->left  = std::move(lhs);
        node->right = std::move(rhs);
        lhs         = std::move(node);
    }
    if (lhs->kind == NodeKind::StateName)
    {
        ps.error =
            "Compare \"" + lhs->name + "\" with a series, as in state == \"" + lhs->name + "\"";
        ps.error_col = static_cast<int>(start);
        return nullptr;
    }
    return lhs;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_additive(ParseState& ps)
{
    auto lhs = parse_multiplicative(ps);
    if (!lhs)
        return nullptr;

    ps.skip_whitespace();
    for (size_t terms = 1; !ps.at_end() && (ps.peek() == '+' || ps.peek() == '-'); ++terms)
    {
        char op = ps.peek();
        ps.advance();
        ps.skip_whitespace();
        auto rhs = ps.room_for_terms(terms) ? parse_multiplicative(ps) : nullptr;
        if (!rhs)
            return nullptr;

        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = (op == '+') ? BinOpKind::Add : BinOpKind::Sub;
        node->left  = std::move(lhs);
        node->right = std::move(rhs);
        lhs         = std::move(node);
        ps.skip_whitespace();
    }
    return lhs;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_multiplicative(ParseState& ps)
{
    auto lhs = parse_unary(ps);
    if (!lhs)
        return nullptr;

    ps.skip_whitespace();
    for (size_t terms = 1;
         !ps.at_end() && (ps.peek() == '*' || ps.peek() == '/' || ps.peek() == '%');
         ++terms)
    {
        char op = ps.peek();
        ps.advance();
        ps.skip_whitespace();
        auto rhs = ps.room_for_terms(terms) ? parse_unary(ps) : nullptr;
        if (!rhs)
            return nullptr;

        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = op == '*' ? BinOpKind::Mul : (op == '/' ? BinOpKind::Div : BinOpKind::Mod);
        node->left  = std::move(lhs);
        node->right = std::move(rhs);
        lhs         = std::move(node);
        ps.skip_whitespace();
    }
    return lhs;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_power(ParseState& ps)
{
    auto base = parse_primary(ps);
    if (!base)
        return nullptr;

    ps.skip_whitespace();
    if (!ps.at_end() && ps.peek() == '^')
    {
        ps.advance();
        ps.skip_whitespace();
        // Right-associative, and the exponent may carry a sign (2^-1).
        auto exp = parse_unary(ps);
        if (!exp)
            return nullptr;

        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::BinOp;
        node->binop = BinOpKind::Pow;
        node->left  = std::move(base);
        node->right = std::move(exp);
        return node;
    }
    return base;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_unary(ParseState& ps)
{
    const DepthGuard guard(ps.depth);
    if (!ps.room_for_depth())
        return nullptr;
    ps.skip_whitespace();
    if (!ps.at_end() && ps.peek() == '-')
    {
        ps.advance();
        ps.skip_whitespace();
        auto operand = parse_unary(ps);
        if (!operand)
            return nullptr;

        auto node  = std::make_unique<AstNode>();
        node->kind = NodeKind::UnaryMinus;
        node->left = std::move(operand);
        return node;
    }
    if (!ps.at_end() && ps.peek() == '+')
    {
        ps.advance();
        return parse_unary(ps);
    }
    return parse_power(ps);
}

namespace
{
// Every function name compile() knows.
constexpr const char* kFunctionNames[] = {
    "sqrt",    "cbrt",     "abs",      "sign",  "sin",  "cos",    "tan",  "asin",  "acos",
    "atan",    "sinh",     "cosh",     "tanh",  "log",  "ln",     "log2", "log10", "exp",
    "floor",   "ceil",     "round",    "deg",   "rad",  "atan2",  "pow",  "mod",   "fmod",
    "min",     "max",      "clamp",    "norm",  "roll", "pitch",  "yaw",  "deriv", "integ",
    "lowpass", "highpass", "bandstop", "delay", "mean", "median", "rmin", "rmax",  "rstd",
    "cummax",  "cummin",   "hold",     "since",
};

size_t edit_distance(std::string_view a, std::string_view b)
{
    std::vector<size_t> row(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j)
        row[j] = j;
    for (size_t i = 1; i <= a.size(); ++i)
    {
        size_t diag = row[0];
        row[0]      = i;
        for (size_t j = 1; j <= b.size(); ++j)
        {
            const size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diag   = up;
        }
    }
    return row[b.size()];
}

// What to write instead of an unknown function: "if" is the ?: operator, a
// typo gets the closest name, anything else the list of functions (S5-28).
std::string unknown_function_hint(const std::string& name)
{
    std::string lower = name;
    for (char& ch : lower)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower == "if" || lower == "ifelse" || lower == "iif" || lower == "where")
        return ": for a condition write cond ? a : b, e.g. y > 0 ? y : 0";
    const char* best      = nullptr;
    size_t      best_dist = 3;   // at most 2 edits
    for (const char* f : kFunctionNames)
    {
        const size_t d = edit_distance(lower, f);
        if (d < best_dist && d < std::max<size_t>(lower.size(), 2))
        {
            best      = f;
            best_dist = d;
        }
    }
    if (best)
        return std::string(": did you mean ") + best + "?";
    std::string list;
    for (const char* f : kFunctionNames)
        list += (list.empty() ? "" : ", ") + std::string(f);
    return ": the functions are " + list;
}
}   // namespace

ExpressionEngine::AstNodePtr ExpressionEngine::parse_primary(ParseState& ps)
{
    ps.skip_whitespace();
    if (ps.at_end())
    {
        ps.error     = "Unexpected end of expression: a value is missing after the last "
                       "operator or '('";
        ps.error_col = static_cast<int>(ps.pos);
        return nullptr;
    }

    const char c = ps.peek();

    // Parenthesised sub-expression.
    if (c == '(')
    {
        const size_t open = ps.pos;
        ps.advance();
        auto inner = parse_expr(ps);
        if (!inner)
            return nullptr;
        ps.skip_whitespace();
        if (ps.at_end() || ps.peek() != ')')
        {
            ps.error     = "Expected ')' to close the '(' at column " + std::to_string(open + 1);
            ps.error_col = static_cast<int>(ps.pos);
            return nullptr;
        }
        ps.advance();
        return inner;
    }

    // Variable reference.
    if (c == '$')
        return parse_variable(ps);

    // Numeric literal.
    if (std::isdigit(static_cast<unsigned char>(c)) || c == '.')
        return parse_number(ps);

    // Identifier: named constant or function call.
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
    {
        size_t start = ps.pos;
        while (!ps.at_end()
               && (std::isalnum(static_cast<unsigned char>(ps.peek())) || ps.peek() == '_'))
        {
            ps.advance();
        }
        std::string ident = std::string(ps.src + start, ps.pos - start);
        ps.skip_whitespace();

        // Named constant?
        if (ident == "pi" || ident == "e" || ident == "inf" || ident == "nan")
        {
            auto node  = std::make_unique<AstNode>();
            node->kind = NodeKind::Constant;
            node->name = ident;
            return node;
        }

        // Function call?
        if (!ps.at_end() && ps.peek() == '(')
            return parse_function_call(ps, ident);

        if (ps.plain_names)
        {
            auto node  = std::make_unique<AstNode>();
            node->kind = NodeKind::Variable;
            node->name = ident;
            return node;
        }

        ps.error     = "Unknown identifier '" + ident + "'";
        ps.error_col = static_cast<int>(start);
        return nullptr;
    }

    ps.error     = c == '"' || c == '\'' ? "A name in quotes can only stand next to == or !="
                                         : std::string("Unexpected character '") + c + "'";
    ps.error_col = static_cast<int>(ps.pos);
    return nullptr;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_number(ParseState& ps)
{
    size_t start = ps.pos;

    // Integer part.
    while (!ps.at_end() && std::isdigit(static_cast<unsigned char>(ps.peek())))
        ps.advance();

    // Decimal part.
    if (!ps.at_end() && ps.peek() == '.')
    {
        ps.advance();
        while (!ps.at_end() && std::isdigit(static_cast<unsigned char>(ps.peek())))
            ps.advance();
    }

    // Exponent part.
    if (!ps.at_end() && (ps.peek() == 'e' || ps.peek() == 'E'))
    {
        ps.advance();
        if (!ps.at_end() && (ps.peek() == '+' || ps.peek() == '-'))
            ps.advance();
        if (ps.at_end() || !std::isdigit(static_cast<unsigned char>(ps.peek())))
        {
            ps.error     = "Expected digits in exponent";
            ps.error_col = static_cast<int>(ps.pos);
            return nullptr;
        }
        while (!ps.at_end() && std::isdigit(static_cast<unsigned char>(ps.peek())))
            ps.advance();
    }

    std::string num_str(ps.src + start, ps.pos - start);
    if (num_str.empty() || num_str == ".")
    {
        ps.error     = "Invalid number";
        ps.error_col = static_cast<int>(start);
        return nullptr;
    }

    // strtod: a literal out of range is infinity (or 0), not an error.
    const double val = std::strtod(num_str.c_str(), nullptr);

    auto node    = std::make_unique<AstNode>();
    node->kind   = NodeKind::Number;
    node->number = val;
    return node;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_variable(ParseState& ps)
{
    size_t start = ps.pos;
    ps.advance();   // consume '$'

    // Variable body: alnum, '_', '.', '/'
    size_t body_start = ps.pos;
    while (!ps.at_end())
    {
        if (is_variable_char(ps.peek()))
        {
            ps.advance();
            continue;
        }
        // An array element: "position[3]".
        const std::string text(ps.src, ps.len);
        const size_t      close = array_index_end(text, ps.pos);
        if (close == ps.pos)
            break;
        ps.pos = close;
    }

    if (ps.pos == body_start)
    {
        ps.error     = "Empty variable name after '$'";
        ps.error_col = static_cast<int>(start);
        return nullptr;
    }

    std::string var_name(ps.src + start, ps.pos - start);   // includes '$'
    auto        node = std::make_unique<AstNode>();
    node->kind       = NodeKind::Variable;
    node->name       = std::move(var_name);
    return node;
}

ExpressionEngine::AstNodePtr ExpressionEngine::parse_function_call(ParseState&        ps,
                                                                   const std::string& name)
{
    // pos is at '('
    const int call_col = static_cast<int>(ps.pos);
    ps.advance();   // consume '('
    ps.skip_whitespace();

    std::vector<AstNodePtr> args;
    auto                    first = parse_expr(ps);
    if (!first)
        return nullptr;
    args.push_back(std::move(first));
    ps.skip_whitespace();
    while (!ps.at_end() && ps.peek() == ',')
    {
        ps.advance();   // consume ','
        ps.skip_whitespace();
        auto next = parse_expr(ps);
        if (!next)
            return nullptr;
        args.push_back(std::move(next));
        ps.skip_whitespace();
    }
    if (ps.at_end() || ps.peek() != ')')
    {
        ps.error     = "Expected ')' after the arguments of " + name;
        ps.error_col = static_cast<int>(ps.pos);
        return nullptr;
    }
    ps.advance();   // consume ')'

    const auto arity_error = [&](const char* expected) -> AstNodePtr
    {
        ps.error     = name + " requires " + expected;
        ps.error_col = call_col;
        return nullptr;
    };

    // Two-argument functions (atan takes one or two).
    struct Function2Name
    {
        const char* name;
        Func2Kind   kind;
    };
    static constexpr Function2Name kFunctions2[] = {
        {"atan2", Func2Kind::Atan2},
        {"pow", Func2Kind::Pow},
        {"mod", Func2Kind::Fmod},
        {"fmod", Func2Kind::Fmod},
        {"min", Func2Kind::Min},
        {"max", Func2Kind::Max},
    };
    for (const Function2Name& f : kFunctions2)
    {
        const bool two_arg_atan = name == "atan" && args.size() == 2 && f.kind == Func2Kind::Atan2;
        if (name != f.name && !two_arg_atan)
            continue;
        if (args.size() != 2)
            return arity_error("two arguments");
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::Function2;
        node->func2 = f.kind;
        node->left  = std::move(args[0]);
        node->right = std::move(args[1]);
        return node;
    }

    if (name == "clamp")
    {
        if (args.size() != 3)
            return arity_error("three arguments (x, lo, hi)");
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::FunctionN;
        node->funcn = FuncNKind::Clamp;
        node->args  = std::move(args);
        return node;
    }

    // N-argument functions.
    if (name == "norm")
    {
        if (args.empty() || args.size() > 16)
            return arity_error("1 to 16 arguments");
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::FunctionN;
        node->funcn = FuncNKind::Norm;
        node->args  = std::move(args);
        return node;
    }
    if (name == "roll" || name == "pitch" || name == "yaw")
    {
        if (args.size() != 4)
            return arity_error("four arguments (qx, qy, qz, qw)");
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::FunctionN;
        node->funcn = name == "roll" ? FuncNKind::Roll
                                     : (name == "pitch" ? FuncNKind::Pitch : FuncNKind::Yaw);
        node->args  = std::move(args);
        return node;
    }

    // Functions with memory.
    if (name == "deriv" || name == "integ")
    {
        if (args.size() != 1)
            return arity_error("one argument");
        auto node      = std::make_unique<AstNode>();
        node->kind     = NodeKind::Stateful;
        node->stateful = name == "deriv" ? StatefulKind::Deriv : StatefulKind::Integ;
        node->args     = std::move(args);
        return node;
    }
    if (name == "lowpass" || name == "highpass")
    {
        if (args.size() != 2)
            return arity_error("two arguments (x, cutoff_hz)");
        auto node      = std::make_unique<AstNode>();
        node->kind     = NodeKind::Stateful;
        node->stateful = name == "lowpass" ? StatefulKind::Lowpass : StatefulKind::Highpass;
        node->args     = std::move(args);
        return node;
    }

    // Functions that look further back.  A window is worth its memory only when
    // it is one length: the arguments after the first are numbers.
    struct MemoryName
    {
        const char* name;
        MemoryKind  kind;
        size_t      numbers;
    };
    static constexpr MemoryName kMemory[] = {
        {"delay", MemoryKind::Delay, 1},
        {"mean", MemoryKind::Mean, 1},
        {"rstd", MemoryKind::Deviation, 1},
        {"rmin", MemoryKind::Min, 1},
        {"rmax", MemoryKind::Max, 1},
        {"median", MemoryKind::Median, 1},
        {"cummax", MemoryKind::CumMax, 0},
        {"cummin", MemoryKind::CumMin, 0},
        {"hold", MemoryKind::Hold, 0},
        {"since", MemoryKind::Since, 0},
        {"bandstop", MemoryKind::BandStop, 2},
    };
    for (const MemoryName& f : kMemory)
    {
        if (name != f.name)
            continue;
        if (args.size() != f.numbers + 1)
            return arity_error(f.numbers == 0   ? "one argument"
                               : f.numbers == 1 ? "two arguments (x, seconds)"
                                                : "three arguments (x, hz, width_hz)");
        double numbers[2] = {0.0, 0.0};
        for (size_t k = 0; k < f.numbers; ++k)
        {
            std::vector<std::string> variables;
            collect_variables(*args[k + 1], variables);
            const bool fixed = variables.empty() && !node_is_stateful(*args[k + 1]);
            numbers[k]       = fixed ? eval_node(*args[k + 1], EvalContext{}) : 0.0;
            if (std::isfinite(numbers[k]) && numbers[k] > 0.0)
                continue;
            ps.error     = f.numbers == 1
                               ? name + " needs a number of seconds above 0, such as " + name + "(y, 2)"
                               : name + " needs numbers above 0, such as " + name + "(y, 50, 5)";
            ps.error_col = call_col;
            return nullptr;
        }
        args.resize(1);
        auto node         = std::make_unique<AstNode>();
        node->kind        = NodeKind::Memory;
        node->memory_kind = f.kind;
        node->memory      = ExpressionMemory::make(f.kind, numbers[0], numbers[1]);
        node->args        = std::move(args);
        return node;
    }

    // One-argument functions.
    struct Function1Name
    {
        const char* name;
        Func1Kind   kind;
    };
    static constexpr Function1Name kFunctions1[] = {
        {"sqrt", Func1Kind::Sqrt},   {"cbrt", Func1Kind::Cbrt},   {"abs", Func1Kind::Abs},
        {"sign", Func1Kind::Sign},   {"sin", Func1Kind::Sin},     {"cos", Func1Kind::Cos},
        {"tan", Func1Kind::Tan},     {"asin", Func1Kind::Asin},   {"acos", Func1Kind::Acos},
        {"atan", Func1Kind::Atan},   {"sinh", Func1Kind::Sinh},   {"cosh", Func1Kind::Cosh},
        {"tanh", Func1Kind::Tanh},   {"log", Func1Kind::Log},     {"ln", Func1Kind::Log},
        {"log2", Func1Kind::Log2},   {"log10", Func1Kind::Log10}, {"exp", Func1Kind::Exp},
        {"floor", Func1Kind::Floor}, {"ceil", Func1Kind::Ceil},   {"round", Func1Kind::Round},
        {"deg", Func1Kind::Deg},     {"rad", Func1Kind::Rad},
    };
    for (const Function1Name& f : kFunctions1)
    {
        if (name != f.name)
            continue;
        if (args.size() != 1)
            return arity_error("one argument");
        auto node   = std::make_unique<AstNode>();
        node->kind  = NodeKind::Function1;
        node->func1 = f.kind;
        node->left  = std::move(args[0]);
        return node;
    }

    // The column of the name, not of its '(' (there may be spaces between).
    size_t name_col = static_cast<size_t>(call_col);
    while (name_col > 0 && std::isspace(static_cast<unsigned char>(ps.src[name_col - 1])))
        --name_col;
    ps.error     = "Unknown function '" + name + "'" + unknown_function_hint(name);
    ps.error_col = static_cast<int>(name_col >= name.size() ? name_col - name.size() : 0);
    return nullptr;
}

}   // namespace spectra
