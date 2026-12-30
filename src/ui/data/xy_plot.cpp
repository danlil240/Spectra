#include "ui/data/xy_plot.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <span>
#include <string_view>
#include <tuple>

#include "core/data_binding.hpp"
#include "core/equal_scale.hpp"
#include "io/logs/log_reader.hpp"
#include "math/expression_points.hpp"

namespace spectra
{

namespace
{

// The binding of a curve whose x is a field.
std::optional<DataBinding> xy_binding(const Series& series)
{
    // Without parsing the others: this runs for every curve in every frame.
    const std::string& uri = series.data_binding();
    if (uri.starts_with("csv:") || uri.find("?x=") == std::string::npos)
        return std::nullopt;
    auto binding = parse_data_binding(uri);
    if (!binding || binding->x_source.empty())
        return std::nullopt;
    return binding;
}

// "pos.x" is the component 'x' of "pos.", "position[1]" the component '1' of "position[".
// '\0' when a field is none.
struct Component
{
    std::string_view of;
    char             which = '\0';
};
Component component_of(std::string_view path)
{
    if (path.size() >= 3 && path.ends_with(']') && path[path.size() - 3] == '['
        && path[path.size() - 2] >= '0' && path[path.size() - 2] <= '2')
        return {path.substr(0, path.size() - 2), path[path.size() - 2]};
    if (!path.empty() && path.back() >= 'x' && path.back() <= 'z')
        return {path.substr(0, path.size() - 1), path.back()};
    return {};
}

// A value for each of the times @p at: that of the last of @p series before it.
std::vector<double> last_values(const logs::LogSeries& series, const std::vector<double>& at)
{
    std::vector<double> out(at.size(), std::numeric_limits<double>::quiet_NaN());
    size_t              next = 0;   // the times of both never go back
    for (size_t i = 0; i < at.size(); ++i)
    {
        while (next < series.time.size() && series.time[next] <= at[i])
            ++next;
        if (next > 0)
            out[i] = series.values[next - 1];
    }
    return out;
}

bool is_whole_number(const logs::LogField& field)
{
    return !field.value_names.empty() || logs::is_whole_number_type(field.type)
           || field.type.find("int") != std::string::npos || field.type.starts_with("bool");
}

// The samples of a field of numbers.  Returns why there are none.
std::string read_numbers(const logs::LogReader& reader, size_t index, logs::LogSeries& out)
{
    if (index >= reader.fields().size())
        return "Unknown field";
    const logs::LogField& field = reader.fields()[index];
    const std::string     name  = field.full_name();
    if (field.text)
        return name + " holds text, no numbers";
    if (!reader.read(index, out))
        return name + ": " + reader.last_error();
    return out.time.empty() ? name + " has no samples" : std::string();
}

// The values of @p series, those of @p field, at the times @p at.
std::vector<double> matched_values(const logs::LogField&      field,
                                   logs::LogSeries&&          series,
                                   const std::vector<double>& at)
{
    const auto view = [](const std::vector<double>& v)
    { return data::SampleView(std::span<const double>(v)); };
    if (series.time == at)
        return std::move(series.values);
    if (is_whole_number(field))
        return last_values(series, at);
    return values_at_times({view(series.time), view(series.values)}, view(at), 0.0);
}

}   // namespace

bool reads_xy(const Series& series)
{
    return xy_binding(series).has_value();
}

bool shows_xy(const Axes& axes)
{
    return std::ranges::any_of(axes.series(), [](const auto& s) { return s && reads_xy(*s); });
}

bool has_only_xy(const Axes& axes)
{
    return !axes.twin() && !axes.is_twin()
           && std::ranges::all_of(axes.series(),
                                  [](const auto& s)
                                  { return !s || s->is_reference_line() || reads_xy(*s); });
}

bool has_one_unit(const DataBinding& b)
{
    const Component x = component_of(b.x_field);
    const Component y = component_of(b.field);
    return b.x_source == b.source && x.which != '\0' && y.which != '\0' && x.which != y.which
           && x.of == y.of;
}

bool is_to_scale(const Axes& axes)
{
    bool any = false;
    for (const auto& s : axes.series())
    {
        if (!s || s->is_reference_line())
            continue;
        const auto b = xy_binding(*s);
        if (!b || !has_one_unit(*b))
            return false;
        any = true;
    }
    return any && !axes.twin();
}

bool is_scaled_fit(const AxisLimits& fit_x,
                   const AxisLimits& fit_y,
                   const AxisLimits& x,
                   const AxisLimits& y)
{
    const double size = std::max(fit_x.max - fit_x.min, fit_y.max - fit_y.min);
    const double tol =
        1e-6 * size
        + 1e-12 * std::max({std::abs(fit_x.min), std::abs(fit_x.max), std::abs(fit_y.min), 1e-300});
    // How much wider it is on each side; nothing when that differs.
    const auto wider = [tol](const AxisLimits& fit, const AxisLimits& now) -> std::optional<double>
    {
        const double left  = fit.min - now.min;
        const double right = now.max - fit.max;
        if (!(std::abs(left - right) <= 2.0 * tol) || left < -tol)
            return std::nullopt;
        return std::max(0.0, left);
    };
    const auto wx = wider(fit_x, x);
    const auto wy = wider(fit_y, y);
    return wx && wy && std::min(*wx, *wy) <= tol;
}

bool shows_all_to_scale(const Axes& axes)
{
    if (!is_to_scale(axes) || axes.xscale() != ScaleType::Linear
        || axes.yscale() != ScaleType::Linear)
        return false;
    AxisLimits x;
    AxisLimits y;
    axes.fitted_limits(x, y);
    return is_scaled_fit(x, y, axes.x_limits(), axes.y_limits());
}

void fitted_view(const Axes& axes, AxisLimits& x, AxisLimits& y)
{
    axes.fitted_limits(x, y);
    const Rect& area = axes.viewport();
    if (area.w > 0.0f && area.h > 0.0f && is_to_scale(axes) && axes.xscale() == ScaleType::Linear
        && axes.yscale() == ScaleType::Linear)
        std::tie(x, y) = equal_scale_limits(x, y, area.w, area.h);
}

void keep_to_scale(Axes& axes)
{
    if (!shows_all_to_scale(axes))
        return;
    AxisLimits x;
    AxisLimits y;
    fitted_view(axes, x, y);
    const auto same = [](const AxisLimits& a, const AxisLimits& b)
    { return std::abs(a.min - b.min) + std::abs(a.max - b.max) <= 1e-9 * (b.max - b.min); };
    if (same(axes.x_limits(), x) && same(axes.y_limits(), y))
        return;
    axes.xlim(x.min, x.max);
    axes.ylim(y.min, y.max);
}

std::string read_xy_samples(const logs::LogReader& reader,
                            size_t                 x_field,
                            size_t                 y_field,
                            XySamples&             out)
{
    out                = {};
    const auto& fields = reader.fields();
    if (x_field >= fields.size() || y_field >= fields.size())
        return "Unknown field";
    logs::LogSeries x;
    logs::LogSeries y;
    for (const auto& [index, into] : {std::pair{x_field, &x}, std::pair{y_field, &y}})
        if (std::string why = read_numbers(reader, index, *into); !why.empty())
            return why;
    const std::vector<double> at = matched_values(fields[x_field], std::move(x), y.time);

    const auto has_x = [&](double v) { return std::isfinite(v); };
    const auto first = static_cast<size_t>(std::ranges::find_if(at, has_x) - at.begin());
    size_t     end   = at.size();
    while (end > first && !has_x(at[end - 1]))
        --end;
    if (first == end)
        return fields[x_field].full_name() + " and " + fields[y_field].full_name()
               + " have no values at the same time";
    out.x.assign(at.begin() + static_cast<std::ptrdiff_t>(first),
                 at.begin() + static_cast<std::ptrdiff_t>(end));
    out.y.assign(y.values.begin() + static_cast<std::ptrdiff_t>(first),
                 y.values.begin() + static_cast<std::ptrdiff_t>(end));
    out.time.assign(y.time.begin() + static_cast<std::ptrdiff_t>(first),
                    y.time.begin() + static_cast<std::ptrdiff_t>(end));
    for (size_t i = 1; i < out.x.size(); ++i)
        if (!has_x(out.x[i]))
        {
            out.x[i] = out.x[i - 1];
            out.y[i] = std::numeric_limits<double>::quiet_NaN();
        }
    return {};
}

std::string read_z_samples(const logs::LogReader&     reader,
                           size_t                     field,
                           const std::vector<double>& at,
                           std::vector<double>&       out)
{
    logs::LogSeries z;
    if (std::string why = read_numbers(reader, field, z); !why.empty())
        return why;
    out = matched_values(reader.fields()[field], std::move(z), at);
    if (std::ranges::none_of(out, [](double v) { return std::isfinite(v); }))
        return reader.fields()[field].full_name() + " has no values at the times of the curve";
    return {};
}

}   // namespace spectra
