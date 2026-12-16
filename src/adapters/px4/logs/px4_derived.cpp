#include "adapters/px4/logs/px4_derived.hpp"

#include "math/expression_engine.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>

namespace spectra::px4
{

namespace
{

constexpr double kRadToDeg = 57.29577951308232;
constexpr float  kNaN      = std::numeric_limits<float>::quiet_NaN();

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool is_ident_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool is_ident_char(char c)
{
    return is_ident_start(c) || is_digit(c);
}

// Euler angle `axis` (0 roll, 1 pitch, 2 yaw) of four quaternion components.
void euler_axis_from_components(const std::vector<std::vector<double>>& times,
                                const std::vector<std::vector<float>>&  values,
                                int                                     axis,
                                std::vector<double>&                    out_t,
                                std::vector<float>&                     out_v)
{
    std::vector<SignalView> views;
    views.reserve(4);
    for (size_t k = 0; k < 4; ++k)
        views.push_back({times[k], values[k]});
    std::vector<float> roll;
    std::vector<float> pitch;
    std::vector<float> yaw;
    euler_from_quaternion_series(views, out_t, roll, pitch, yaw);
    out_v = axis == 0 ? std::move(roll) : (axis == 1 ? std::move(pitch) : std::move(yaw));
}

constexpr DerivedSignalDef euler_def(const char* topic,
                                     const char* name,
                                     int         axis,
                                     const char* quaternion)
{
    return {topic, name, "deg", DerivedKind::Euler, axis, quaternion, "", "", 0, {"", "", ""}};
}

constexpr DerivedSignalDef euler_error_def(const char* name, int axis)
{
    return {"vehicle_attitude",
            name,
            "deg",
            DerivedKind::EulerError,
            axis,
            "q",
            "vehicle_attitude_setpoint",
            "q_d",
            0,
            {"", "", ""}};
}

constexpr DerivedSignalDef norm_def(const char* topic,
                                    const char* name,
                                    const char* unit,
                                    int         count,
                                    const char* a,
                                    const char* b,
                                    const char* c)
{
    return {topic, name, unit, DerivedKind::Norm, 0, "", "", "", count, {a, b, c}};
}

constexpr DerivedSignalDef value_error_def(const char* name, const char* path)
{
    return {"vehicle_local_position",
            name,
            "m",
            DerivedKind::ValueError,
            0,
            path,
            "vehicle_local_position_setpoint",
            path,
            0,
            {"", "", ""}};
}

constexpr DerivedSignalDef kDefs[] = {
    euler_def("vehicle_attitude", "roll_deg", 0, "q"),
    euler_def("vehicle_attitude", "pitch_deg", 1, "q"),
    euler_def("vehicle_attitude", "yaw_deg", 2, "q"),
    euler_def("vehicle_attitude_setpoint", "roll_deg", 0, "q_d"),
    euler_def("vehicle_attitude_setpoint", "pitch_deg", 1, "q_d"),
    euler_def("vehicle_attitude_setpoint", "yaw_deg", 2, "q_d"),
    euler_error_def("roll_error_deg", 0),
    euler_error_def("pitch_error_deg", 1),
    euler_error_def("yaw_error_deg", 2),
    norm_def("vehicle_local_position", "speed_h", "m/s", 2, "vx", "vy", ""),
    norm_def("vehicle_local_position", "speed_3d", "m/s", 3, "vx", "vy", "vz"),
    value_error_def("x_error", "x"),
    value_error_def("y_error", "y"),
    value_error_def("z_error", "z"),
    norm_def("vehicle_thrust_setpoint", "thrust_norm", "", 3, "xyz[0]", "xyz[1]", "xyz[2]"),
};

std::string indexed(const char* base, int i)
{
    return std::string(base) + "[" + std::to_string(i) + "]";
}

}   // namespace

// ---------------------------------------------------------------------------
// Pure math
// ---------------------------------------------------------------------------

EulerDeg quaternion_to_euler_deg(double w, double x, double y, double z)
{
    const double norm = std::sqrt(w * w + x * x + y * y + z * z);
    if (!(norm > 0.0) || !std::isfinite(norm))
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        return {nan, nan, nan};
    }
    w /= norm;
    x /= norm;
    y /= norm;
    z /= norm;

    EulerDeg e;
    e.roll            = std::atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y));
    const double sinp = std::clamp(2.0 * (w * y - z * x), -1.0, 1.0);
    e.pitch           = std::asin(sinp);
    e.yaw             = std::atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z));
    e.roll *= kRadToDeg;
    e.pitch *= kRadToDeg;
    e.yaw *= kRadToDeg;
    return e;
}

double wrap_deg(double degrees)
{
    if (!std::isfinite(degrees))
        return degrees;
    double d = std::fmod(degrees, 360.0);
    if (d > 180.0)
        d -= 360.0;
    else if (d <= -180.0)
        d += 360.0;
    return d;
}

size_t signal_size(SignalView s)
{
    return std::min(s.t.size(), s.v.size());
}

std::vector<float> resample_hold(SignalView src, std::span<const double> dst_t)
{
    std::vector<float> out(dst_t.size(), kNaN);
    const size_t       n = signal_size(src);
    if (n == 0)
        return out;
    const auto first = src.t.begin();
    const auto last  = first + static_cast<std::ptrdiff_t>(n);
    for (size_t i = 0; i < dst_t.size(); ++i)
    {
        if (!std::isfinite(dst_t[i]))
            continue;
        const auto it = std::upper_bound(first, last, dst_t[i]);
        if (it == first)
            continue;   // before the first sample
        out[i] = src.v[static_cast<size_t>(it - first) - 1];
    }
    return out;
}

std::vector<float> resample_linear(SignalView src, std::span<const double> dst_t)
{
    std::vector<float> out(dst_t.size(), kNaN);
    const size_t       n = signal_size(src);
    if (n == 0)
        return out;
    const auto first = src.t.begin();
    const auto last  = first + static_cast<std::ptrdiff_t>(n);
    for (size_t i = 0; i < dst_t.size(); ++i)
    {
        const double t = dst_t[i];
        if (!std::isfinite(t))
            continue;
        const auto it  = std::upper_bound(first, last, t);
        const auto idx = static_cast<size_t>(it - first);
        if (idx == 0)
            continue;   // before the first sample
        if (idx == n)
        {
            if (t == src.t[n - 1])
                out[i] = src.v[n - 1];
            continue;   // after the last sample: no extrapolation
        }
        const double t0 = src.t[idx - 1];
        const double t1 = src.t[idx];
        const double v0 = static_cast<double>(src.v[idx - 1]);
        const double v1 = static_cast<double>(src.v[idx]);
        const double a  = t1 > t0 ? (t - t0) / (t1 - t0) : 0.0;
        out[i]          = static_cast<float>(v0 + (v1 - v0) * a);
    }
    return out;
}

std::vector<std::vector<float>> align_to_first(std::span<const SignalView> operands)
{
    std::vector<std::vector<float>> cols;
    if (operands.empty())
        return cols;
    const size_t                  n0 = signal_size(operands[0]);
    const std::span<const double> base(operands[0].t.data(), n0);
    cols.reserve(operands.size());
    cols.emplace_back(operands[0].v.begin(),
                      operands[0].v.begin() + static_cast<std::ptrdiff_t>(n0));
    for (size_t k = 1; k < operands.size(); ++k)
        cols.push_back(resample_linear(operands[k], base));
    return cols;
}

void drop_non_finite(std::vector<double>& t, std::vector<float>& v)
{
    const size_t n    = std::min(t.size(), v.size());
    size_t       kept = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(t[i]) || !std::isfinite(v[i]))
            continue;
        t[kept] = t[i];
        v[kept] = v[i];
        ++kept;
    }
    t.resize(kept);
    v.resize(kept);
}

void vector_norm(std::span<const SignalView> operands,
                 std::vector<double>&        out_t,
                 std::vector<float>&         out_v)
{
    out_t.clear();
    out_v.clear();
    if (operands.empty())
        return;
    const auto   cols = align_to_first(operands);
    const size_t n    = cols[0].size();
    out_t.assign(operands[0].t.begin(), operands[0].t.begin() + static_cast<std::ptrdiff_t>(n));
    out_v.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        double sum = 0.0;
        for (const auto& c : cols)
            sum += static_cast<double>(c[i]) * static_cast<double>(c[i]);
        out_v[i] = static_cast<float>(std::sqrt(sum));   // NaN when an operand is missing
    }
    drop_non_finite(out_t, out_v);
}

void tracking_error(SignalView           estimate,
                    SignalView           setpoint,
                    bool                 wrap_angle,
                    std::vector<double>& out_t,
                    std::vector<float>&  out_v)
{
    out_t.clear();
    out_v.clear();
    const size_t n = signal_size(estimate);
    if (n == 0)
        return;
    const std::span<const double> est_t(estimate.t.data(), n);
    const std::vector<float>      held = resample_hold(setpoint, est_t);
    out_t.assign(est_t.begin(), est_t.end());
    out_v.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        double e = static_cast<double>(held[i]) - static_cast<double>(estimate.v[i]);
        if (wrap_angle)
            e = wrap_deg(e);
        out_v[i] = static_cast<float>(e);
    }
    drop_non_finite(out_t, out_v);
}

void euler_from_quaternion_series(std::span<const SignalView> wxyz,
                                  std::vector<double>&        out_t,
                                  std::vector<float>&         roll,
                                  std::vector<float>&         pitch,
                                  std::vector<float>&         yaw)
{
    out_t.clear();
    roll.clear();
    pitch.clear();
    yaw.clear();
    if (wxyz.size() != 4)
        return;
    const auto   cols = align_to_first(wxyz);
    const size_t n    = cols[0].size();
    out_t.assign(wxyz[0].t.begin(), wxyz[0].t.begin() + static_cast<std::ptrdiff_t>(n));
    roll.resize(n);
    pitch.resize(n);
    yaw.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        const EulerDeg e = quaternion_to_euler_deg(static_cast<double>(cols[0][i]),
                                                   static_cast<double>(cols[1][i]),
                                                   static_cast<double>(cols[2][i]),
                                                   static_cast<double>(cols[3][i]));
        roll[i]          = static_cast<float>(e.roll);
        pitch[i]         = static_cast<float>(e.pitch);
        yaw[i]           = static_cast<float>(e.yaw);
    }
}

// ---------------------------------------------------------------------------
// Built-in derived signals
// ---------------------------------------------------------------------------

std::span<const DerivedSignalDef> derived_signal_defs()
{
    return std::span<const DerivedSignalDef>(kDefs);
}

const DerivedSignalDef* find_derived_signal(std::string_view topic, std::string_view name)
{
    for (const auto& d : kDefs)
        if (topic == d.topic && name == d.name)
            return &d;
    return nullptr;
}

std::vector<DerivedInput> derived_inputs(const DerivedSignalDef& def, uint8_t multi_id)
{
    std::vector<DerivedInput> in;
    switch (def.kind)
    {
        case DerivedKind::Euler:
            for (int k = 0; k < 4; ++k)
                in.push_back({def.topic, multi_id, indexed(def.path_a, k)});
            break;
        case DerivedKind::EulerError:
            for (int k = 0; k < 4; ++k)
                in.push_back({def.topic, multi_id, indexed(def.path_a, k)});
            for (int k = 0; k < 4; ++k)
                in.push_back({def.topic_b, 0, indexed(def.path_b, k)});
            break;
        case DerivedKind::Norm:
            for (int k = 0; k < def.norm_count; ++k)
                in.push_back({def.topic, multi_id, def.norm_paths[k]});
            break;
        case DerivedKind::ValueError:
            in.push_back({def.topic, multi_id, def.path_a});
            in.push_back({def.topic_b, 0, def.path_b});
            break;
    }
    return in;
}

std::vector<std::string> available_derived_signals(std::string_view     topic,
                                                   uint8_t              multi_id,
                                                   const FieldPresence& has)
{
    std::vector<std::string> names;
    for (const auto& d : kDefs)
    {
        if (topic != d.topic)
            continue;
        const auto inputs = derived_inputs(d, multi_id);
        const bool all =
            std::all_of(inputs.begin(),
                        inputs.end(),
                        [&](const DerivedInput& i) { return has(i.topic, i.multi_id, i.path); });
        if (all)
            names.emplace_back(d.name);
    }
    return names;
}

bool compute_derived_signal(const DerivedSignalDef& def,
                            uint8_t                 multi_id,
                            const FieldReader&      read,
                            std::vector<double>&    t,
                            std::vector<float>&     v)
{
    t.clear();
    v.clear();
    const auto                       inputs = derived_inputs(def, multi_id);
    std::vector<std::vector<double>> times(inputs.size());
    std::vector<std::vector<float>>  values(inputs.size());
    for (size_t k = 0; k < inputs.size(); ++k)
    {
        if (!read(inputs[k].topic, inputs[k].multi_id, inputs[k].path, times[k], values[k])
            || times[k].empty())
            return false;
    }

    switch (def.kind)
    {
        case DerivedKind::Euler:
            euler_axis_from_components(times, values, def.axis, t, v);
            drop_non_finite(t, v);
            break;
        case DerivedKind::EulerError:
        {
            const std::vector<std::vector<double>> est_t(times.begin(), times.begin() + 4);
            const std::vector<std::vector<float>>  est_v(values.begin(), values.begin() + 4);
            const std::vector<std::vector<double>> sp_t(times.begin() + 4, times.end());
            const std::vector<std::vector<float>>  sp_v(values.begin() + 4, values.end());
            std::vector<double>                    et;
            std::vector<float>                     ev;
            std::vector<double>                    st;
            std::vector<float>                     sv;
            euler_axis_from_components(est_t, est_v, def.axis, et, ev);
            euler_axis_from_components(sp_t, sp_v, def.axis, st, sv);
            drop_non_finite(et, ev);
            drop_non_finite(st, sv);
            tracking_error({et, ev}, {st, sv}, /*wrap_angle=*/true, t, v);
            break;
        }
        case DerivedKind::Norm:
        {
            std::vector<SignalView> views;
            for (size_t k = 0; k < inputs.size(); ++k)
                views.push_back({times[k], values[k]});
            vector_norm(views, t, v);
            break;
        }
        case DerivedKind::ValueError:
            tracking_error({times[0], values[0]},
                           {times[1], values[1]},
                           /*wrap_angle=*/false,
                           t,
                           v);
            break;
    }
    return !t.empty();
}

// ---------------------------------------------------------------------------
// User formulas
// ---------------------------------------------------------------------------

bool parse_formula(const std::string& text, ParsedFormula& out, std::string& error)
{
    out = ParsedFormula{};
    error.clear();
    out.text = text;

    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
    {
        error = "Enter a formula";
        return false;
    }

    std::string rewritten;
    size_t      i = 0;
    while (i < text.size())
    {
        const char c = text[i];

        // A number literal (including 1e-3): copied as is.
        if (is_digit(c) || (c == '.' && i + 1 < text.size() && is_digit(text[i + 1])))
        {
            size_t j = i;
            while (j < text.size() && (is_ident_char(text[j]) || text[j] == '.'))
            {
                if ((text[j] == 'e' || text[j] == 'E') && j + 1 < text.size()
                    && (text[j + 1] == '+' || text[j + 1] == '-'))
                    ++j;
                ++j;
            }
            rewritten.append(text, i, j - i);
            i = j;
            continue;
        }

        if (!is_ident_start(c))
        {
            rewritten.push_back(c);
            ++i;
            continue;
        }

        size_t j = i;
        while (j < text.size() && is_ident_char(text[j]))
            ++j;
        const std::string name = text.substr(i, j - i);

        // Optional instance: name[N].
        size_t after    = j;
        int    instance = -1;
        if (after < text.size() && text[after] == '[')
        {
            size_t close = after + 1;
            while (close < text.size() && is_digit(text[close]))
                ++close;
            if (close > after + 1 && close < text.size() && text[close] == ']')
            {
                int         id   = 0;
                const char* b    = text.data() + after + 1;
                const char* e    = text.data() + close;
                const auto  conv = std::from_chars(b, e, id);
                if (conv.ec != std::errc() || id < 0 || id > 255)
                {
                    error = "Instance out of range in '" + text.substr(i, close + 1 - i) + "'";
                    return false;
                }
                instance = id;
                after    = close + 1;
            }
        }

        const bool is_operand =
            after + 1 < text.size() && text[after] == '.' && is_ident_start(text[after + 1]);
        if (!is_operand)
        {
            rewritten.append(text, i, j - i);   // function, constant, t / i / n
            i = j;
            continue;
        }

        // The path: ident([N])?(.ident([N])?)*
        size_t      p = after + 1;
        std::string path;
        while (true)
        {
            size_t q = p;
            while (q < text.size() && is_ident_char(text[q]))
                ++q;
            path.append(text, p, q - p);
            if (q < text.size() && text[q] == '[')
            {
                size_t close = q + 1;
                while (close < text.size() && is_digit(text[close]))
                    ++close;
                if (close > q + 1 && close < text.size() && text[close] == ']')
                {
                    path.append(text, q, close + 1 - q);
                    q = close + 1;
                }
            }
            p = q;
            if (p + 1 < text.size() && text[p] == '.' && is_ident_start(text[p + 1]))
            {
                path.push_back('.');
                ++p;
                continue;
            }
            break;
        }

        if (name == kFormulaTopic)
        {
            error = "A formula cannot read another formula";
            return false;
        }
        size_t slot = out.operands.size();
        for (size_t k = 0; k < out.operands.size(); ++k)
            if (out.operands[k].topic == name && out.operands[k].multi_id == instance
                && out.operands[k].path == path)
                slot = k;
        if (slot == out.operands.size())
            out.operands.push_back({name, instance, path, "_op" + std::to_string(slot)});
        rewritten += out.operands[slot].variable;
        i = p;
    }

    if (out.operands.empty())
    {
        error = "Name at least one logged field as topic.field";
        return false;
    }

    ExpressionEngine engine;
    CompileOptions   options;
    options.plain_names        = true;
    const CompileResult result = engine.compile(rewritten, options);
    if (!result.ok)
    {
        error = result.error.empty() ? std::string("Cannot parse the formula") : result.error;
        return false;
    }
    for (const std::string& var : engine.variables())
    {
        const bool is_operand_var =
            std::any_of(out.operands.begin(),
                        out.operands.end(),
                        [&](const FormulaOperand& o) { return o.variable == var; });
        if (is_operand_var || var == "t" || var == "i" || var == "n")
            continue;
        error = "Unknown name '" + var + "' (write a logged field as topic.field)";
        return false;
    }
    out.rewritten = std::move(rewritten);
    return true;
}

std::string formula_short_label(const std::string& text)
{
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return {};
    const std::string trimmed = text.substr(first, text.find_last_not_of(" \t") - first + 1);
    ParsedFormula     f;
    std::string       error;
    if (!parse_formula(trimmed, f, error))
        return trimmed;
    // Two operands with one path ("a.x - b.x") need their topics to be told apart.
    for (size_t a = 0; a < f.operands.size(); ++a)
        for (size_t b = a + 1; b < f.operands.size(); ++b)
            if (f.operands[a].path == f.operands[b].path)
                return trimmed;
    std::string out;
    size_t      i = 0;
    while (i < f.rewritten.size())
    {
        if (!is_ident_start(f.rewritten[i]))
        {
            out.push_back(f.rewritten[i++]);
            continue;
        }
        size_t j = i;
        while (j < f.rewritten.size() && is_ident_char(f.rewritten[j]))
            ++j;
        const std::string name = f.rewritten.substr(i, j - i);
        const auto        op   = std::find_if(f.operands.begin(),
                                     f.operands.end(),
                                     [&](const FormulaOperand& o) { return o.variable == name; });
        out += op != f.operands.end() ? op->path : name;
        i = j;
    }
    return out;
}

bool evaluate_formula(const ParsedFormula&                              formula,
                      const FieldReader&                                read,
                      const std::function<uint8_t(const std::string&)>& best_instance,
                      std::vector<double>&                              t,
                      std::vector<float>&                               v,
                      std::string&                                      error)
{
    t.clear();
    v.clear();
    error.clear();
    if (formula.operands.empty())
    {
        error = "Name at least one logged field as topic.field";
        return false;
    }

    const size_t                     count = formula.operands.size();
    std::vector<std::vector<double>> times(count);
    std::vector<std::vector<float>>  values(count);
    for (size_t k = 0; k < count; ++k)
    {
        const FormulaOperand& op    = formula.operands[k];
        const uint8_t         multi = op.multi_id >= 0
                                          ? static_cast<uint8_t>(op.multi_id)
                                          : (best_instance ? best_instance(op.topic) : uint8_t{0});
        if (!read(op.topic, multi, op.path, times[k], values[k]) || times[k].empty())
        {
            error = "The log has no field " + op.topic + "." + op.path;
            return false;
        }
    }

    std::vector<SignalView> views;
    views.reserve(count);
    for (size_t k = 0; k < count; ++k)
        views.push_back({times[k], values[k]});
    const auto cols = align_to_first(views);

    ExpressionEngine engine;
    CompileOptions   options;
    options.plain_names        = true;
    const CompileResult result = engine.compile(formula.rewritten, options);
    if (!result.ok)
    {
        error = result.error.empty() ? std::string("Cannot parse the formula") : result.error;
        return false;
    }

    // Where each variable of the formula comes from: an operand column, or t / i / n.
    enum class Source
    {
        Operand,
        Time,
        Index,
        Count,
        Unknown,
    };
    struct Slot
    {
        Source source{Source::Unknown};
        size_t operand{0};
    };
    const std::vector<std::string>& names = engine.variables();
    std::vector<Slot>               slots(names.size());
    for (size_t s = 0; s < names.size(); ++s)
    {
        if (names[s] == "t")
            slots[s].source = Source::Time;
        else if (names[s] == "i")
            slots[s].source = Source::Index;
        else if (names[s] == "n")
            slots[s].source = Source::Count;
        for (size_t k = 0; k < count; ++k)
            if (formula.operands[k].variable == names[s])
                slots[s] = {Source::Operand, k};
    }

    const size_t        n  = cols[0].size();
    const double        t0 = times[0].front();
    std::vector<double> row(names.size());
    t.reserve(n);
    v.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        const double since_start = times[0][i] - t0;   // seconds since the first sample
        for (size_t s = 0; s < slots.size(); ++s)
        {
            switch (slots[s].source)
            {
                case Source::Operand:
                    row[s] = cols[slots[s].operand][i];
                    break;
                case Source::Time:
                    row[s] = since_start;
                    break;
                case Source::Index:
                    row[s] = static_cast<double>(i);
                    break;
                case Source::Count:
                    row[s] = static_cast<double>(n);
                    break;
                case Source::Unknown:
                    row[s] = std::numeric_limits<double>::quiet_NaN();
                    break;
            }
        }
        // The time of the sample is what deriv / integ / lowpass use.
        const float r = static_cast<float>(engine.evaluate_values(row, since_start));
        if (!std::isfinite(r) || !std::isfinite(times[0][i]))
            continue;
        t.push_back(times[0][i]);
        v.push_back(r);
    }
    if (t.empty())
    {
        error = "The formula has no valid samples (do its fields overlap in time?)";
        return false;
    }
    return true;
}

}   // namespace spectra::px4
