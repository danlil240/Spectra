#include "plot_annotations.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <locale>
#include <span>
#include <sstream>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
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

LineSeries& add_function_plot(Axes&             ax,
                              ExpressionEngine& expr,
                              double            xmin,
                              double            xmax,
                              int               n,
                              std::string_view  label,
                              std::string_view  fmt)
{
    n = std::clamp(n, 2, 100000);
    std::vector<double> xs(static_cast<size_t>(n));
    std::vector<double> ys(static_cast<size_t>(n));

    const double     dx = (xmax - xmin) / static_cast<double>(n - 1);
    ExpressionPoints points(expr);
    for (int i = 0; i < n; ++i)
    {
        const size_t k = static_cast<size_t>(i);
        const double x = xmin + dx * static_cast<double>(i);
        xs[k]          = x;
        ys[k]          = points.evaluate(x, 0.0, k, static_cast<size_t>(n));
    }

    auto& line = ax.plot(std::span<const double>(xs), std::span<const double>(ys), fmt);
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
