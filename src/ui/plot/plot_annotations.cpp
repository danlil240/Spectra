#include "plot_annotations.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <locale>
#include <numbers>
#include <span>
#include <sstream>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>
#include <vector>

#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"

namespace spectra::ui
{

LineSeries& add_horizontal_reference_line(Axes& ax, double y, std::string_view label)
{
    auto& line = ax.hline(y, "c--");
    line.color(Color(0.75f, 1.0f, 1.0f, 0.85f));
    line.width(0.7f);
    if (label.empty())
        line.label(std::format("y = {:.6g}", y));
    else
        line.label(std::string(label));
    return line;
}

LineSeries& add_vertical_reference_line(Axes& ax, double x, std::string_view label)
{
    auto& line = ax.vline(x, "c--");
    line.color(Color(0.75f, 1.0f, 1.0f, 0.85f));
    line.width(0.7f);
    if (label.empty())
        line.label(std::format("x = {:.6g}", x));
    else
        line.label(std::string(label));
    return line;
}

namespace
{

struct FunctionSamples
{
    std::vector<double> x;
    std::vector<double> y;
};

FunctionSamples sample_function(ExpressionEngine& expr, double xmin, double xmax, int n)
{
    FunctionSamples  out{std::vector<double>(static_cast<size_t>(n)),
                        std::vector<double>(static_cast<size_t>(n))};
    const double     dx = (xmax - xmin) / static_cast<double>(n - 1);
    ExpressionPoints points(expr);
    for (size_t k = 0; k < out.x.size(); ++k)
    {
        out.x[k] = xmin + dx * static_cast<double>(k);
        out.y[k] = points.evaluate(out.x[k], 0.0, k, out.x.size());
    }
    return out;
}

// More samples to compare n with, at other phases of any oscillation: twice as many
// could all fall on the same phase as the first ones.
int more_samples(int n)
{
    return static_cast<int>(std::ceil(static_cast<double>(n) * std::numbers::phi));
}

// How many of the values `more` are away from the line through `few` by more
// than `tolerance` of the height of the curve, as a part of all.
double part_off_line(const FunctionSamples& few, const FunctionSamples& more, double tolerance)
{
    std::vector<double> errors;
    errors.reserve(more.y.size());
    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();
    for (size_t j = 0; j < more.y.size(); ++j)
    {
        const double at = static_cast<double>(j) * static_cast<double>(few.y.size() - 1)
                          / static_cast<double>(more.y.size() - 1);
        const size_t k    = std::min(static_cast<size_t>(at), few.y.size() - 2);
        const double line = std::lerp(few.y[k], few.y[k + 1], at - static_cast<double>(k));
        if (!std::isfinite(more.y[j]) || !std::isfinite(line))
            continue;
        lo = std::min(lo, more.y[j]);
        hi = std::max(hi, more.y[j]);
        errors.push_back(std::abs(more.y[j] - line));
    }
    if (errors.empty())
        return 0.0;
    const double allowed = tolerance * (hi - lo);
    const auto   off     = std::ranges::count_if(errors, [&](double e) { return e > allowed; });
    return static_cast<double>(off) / static_cast<double>(errors.size());
}

bool reads_sample_index(const ExpressionEngine& expr)
{
    return std::ranges::any_of(expr.variables(),
                               [](const std::string& name) { return name == "i" || name == "n"; });
}

}   // namespace

bool function_samples_suffice(ExpressionEngine& expr, double xmin, double xmax, int n)
{
    constexpr double SEEN = 0.01;
    constexpr double FEW  = 0.02;   // a few steep places: the jumps of floor(x)
    n                     = std::clamp(n, 2, FUNCTION_SAMPLES_MAX);
    return reads_sample_index(expr)
           || part_off_line(sample_function(expr, xmin, xmax, n),
                            sample_function(expr, xmin, xmax, more_samples(n)),
                            SEEN)
                  <= FEW;
}

int function_sample_count(ExpressionEngine& expr, double xmin, double xmax)
{
    constexpr int    BY_INDEX = 200;
    constexpr int    FIRST    = 2000;   // more than one for every pixel of a wide plot
    constexpr double CLOSE    = 0.002;
    if (reads_sample_index(expr))
        return BY_INDEX;
    int             n       = FIRST;
    FunctionSamples samples = sample_function(expr, xmin, xmax, n);
    while (n < FUNCTION_SAMPLES_MAX)
    {
        const int       next = std::min(more_samples(n), FUNCTION_SAMPLES_MAX);
        FunctionSamples more = sample_function(expr, xmin, xmax, next);
        if (part_off_line(samples, more, CLOSE) == 0.0)
            break;
        n       = next;
        samples = std::move(more);
    }
    return n;
}

LineSeries& add_function_plot(Axes&             ax,
                              ExpressionEngine& expr,
                              double            xmin,
                              double            xmax,
                              int               n,
                              std::string_view  label,
                              std::string_view  fmt)
{
    const FunctionSamples f =
        sample_function(expr, xmin, xmax, std::clamp(n, 2, FUNCTION_SAMPLES_MAX));
    auto& line = ax.plot(std::span<const double>(f.x), std::span<const double>(f.y), fmt);
    if (label.empty())
        line.label("f(x)");
    else
        line.label(std::string(label));
    return line;
}

bool data_x_range(const Axes& ax, double& lo, double& hi)
{
    double a   = 0.0;
    double b   = 0.0;
    bool   any = false;
    for (const auto& s : ax.series())
    {
        if (!s || !s->visible() || s->is_reference_line())
            continue;
        std::span<const float> x;
        if (const auto* line = dynamic_cast<const LineSeries*>(s.get()))
            x = line->x_data();
        else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(s.get()))
            x = scatter->x_data();
        float lo_f   = 0.0f;
        float hi_f   = 0.0f;
        bool  have_f = false;
        for (float v : x)
        {
            if (!std::isfinite(v))
                continue;
            lo_f   = have_f ? std::min(lo_f, v) : v;
            hi_f   = have_f ? std::max(hi_f, v) : v;
            have_f = true;
        }
        if (!have_f)
            continue;
        // The float's shortest decimal form: 499.99f, not 499.98999023...
        auto as_double = [](float f)
        {
            std::istringstream in(std::format("{}", f));
            in.imbue(std::locale::classic());
            double d = static_cast<double>(f);
            in >> d;
            return d;
        };
        const double lo_d = s->x_offset() + as_double(lo_f);
        const double hi_d = s->x_offset() + as_double(hi_f);
        a                 = any ? std::min(a, lo_d) : lo_d;
        b                 = any ? std::max(b, hi_d) : hi_d;
        any               = true;
    }
    if (!any || !(b > a))
        return false;
    lo = a;
    hi = b;
    return true;
}

}   // namespace spectra::ui
