#include "ui/commands/time_shift.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <utility>

#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "core/stored_samples.hpp"
#include "core/x_unit.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/time_align.hpp"
#include "ui/data/time_axis.hpp"

namespace spectra
{

namespace
{

// Where the x of a curve come from; nothing when that is no file, or for a spectrum and a
// field over another one, whose x is no time of the file, or a plane of a 3D plot.
std::optional<DataBinding> time_source(const Series& series)
{
    auto binding = parse_data_binding(series.data_binding());
    if (!binding || binding_file(*binding).empty() || !binding->x_source.empty()
        || !binding->z_field.empty() || binding->steps.find("FFT") != std::string::npos)
        return std::nullopt;
    return binding;
}

bool same_time(const DataBinding& a, const DataBinding& b)
{
    return a.scheme == b.scheme && reads_file(a, binding_file(b)) && a.x_field == b.x_field
           && a.x_formula == b.x_formula;
}

// Seconds per x unit of a curve over Unix time; 1 for any other.
double unit_of(const Axes& axes, const Series& series)
{
    const Axes& plot = axes.is_twin() ? *axes.twin_host() : axes;
    const auto  x    = times_of(series);
    return x.empty() ? 1.0
                     : epoch_unit(x[0] + detail::StoredSamples::source_x_offset(series)
                                  + plot.xaxis_time_origin());
}

template <typename F>
void for_each_curve(std::span<Figure* const> figures, F&& f)
{
    for (Figure* figure : figures)
        for (Axes* axes : axes_with_twins(*figure))
            for (const auto& series : axes->series())
                if (series && can_shift_in_time(*series))
                    f(ShiftGroup::Curve{figure, axes, series.get(), 1.0});
}

// Moves curves of one figure and sees to it that what was in view as a whole stays so.
void move_curves(Figure& figure, const std::vector<ShiftGroup::Curve>& curves, double shift)
{
    struct View
    {
        AxisLimits before;
        AxisLimits after;
    };
    std::set<Axes*>   fitted;
    std::vector<View> views;   // plots with the same range get the same one
    for (const auto& [in, axes, series, unit] : curves)
    {
        if (in != &figure)
            continue;
        if (!view_differs_from_fit(*axes))
        {
            fitted.insert(axes);
            continue;
        }
        const Axes& plot = axes->is_twin() ? *axes->twin_host() : *axes;
        const auto  view = plot.explicit_xlim();
        const auto  x    = align::x_range(*series);
        if (!view || plot.has_presented_buffer() || !x || x->first < view->min
            || x->second > view->max)
            continue;
        auto at = std::ranges::find_if(
            views,
            [&](const View& v) { return v.before.min == view->min && v.before.max == view->max; });
        if (at == views.end())
            at = views.insert(at, View{*view, *view});
        const double by = shift / unit - series->time_shift();
        if (x->first + by < view->min)
            at->after.min = std::min(at->after.min, view->min + by);
        if (x->second + by > view->max)
            at->after.max = std::max(at->after.max, view->max + by);
    }
    for (const auto& curve : curves)
        if (curve.figure == &figure)
        {
            curve.series->time_shift(shift / curve.unit);
            curve.series->set_computed_from({});   // it is not where the formula puts it
        }
    for (Axes* axes : fitted)
        axes->auto_fit();
    for (const auto& axes : figure.axes())
        if (const auto view = axes ? axes->explicit_xlim() : std::nullopt;
            view && !fitted.contains(axes.get()) && !axes->has_presented_buffer())
            for (const View& v : views)
                if (v.before.min == view->min && v.before.max == view->max)
                {
                    axes->xlim(v.after.min, v.after.max);
                    break;
                }
}

}   // namespace

bool can_shift_in_time(const Series& series)
{
    const auto* states = dynamic_cast<const StateSeries*>(&series);
    return states ? states->point_count() > 0 : align::is_curve(series);
}

double ShiftGroup::shift() const
{
    return curves.empty() ? 0.0 : curves.front().series->time_shift();
}

ShiftGroup shift_group(std::span<Figure* const> figures, const Series& series)
{
    ShiftGroup               group;
    const auto               source = time_source(series);
    std::vector<std::string> files;
    for_each_curve(figures,
                   [&](ShiftGroup::Curve curve)
                   {
                       const auto from = time_source(*curve.series);
                       if (from)
                           files.push_back(binding_file(*from));
                       if (curve.series == &series)
                           group.curves.insert(group.curves.begin(), curve);
                       else if (source && from && same_time(*from, *source))
                           group.curves.push_back(curve);
                   });
    if (group.curves.empty() || group.curves.front().series != &series)
        return {};
    group.is_file = source.has_value();
    group.name    = source ? csv_short_name(binding_file(*source), files) : series.label();
    if (group.name.empty())
        group.name = "the curve";
    std::set<const Figure*> in;
    const double            unit = unit_of(*group.curves.front().axes, series);
    for (auto& curve : group.curves)
    {
        in.insert(curve.figure);
        curve.unit = unit_of(*curve.axes, *curve.series) / unit;
    }
    group.figures = in.size();
    return group;
}

ShiftGroup shift_group_of_file(std::span<Figure* const> figures, const std::string& path)
{
    const std::string source = std::filesystem::path(path).generic_string();
    // The curves over each x of the file.
    std::vector<std::pair<Series*, std::size_t>> found;
    std::map<std::string, std::size_t>           by_x;
    for_each_curve(figures,
                   [&](const ShiftGroup::Curve& curve)
                   {
                       const auto from = time_source(*curve.series);
                       if (!from || !reads_file(*from, source))
                           return;
                       const auto [at, added] =
                           by_x.emplace(from->x_field + '\n' + from->x_formula, found.size());
                       if (added)
                           found.emplace_back(curve.series, 0);
                       ++found[at->second].second;
                   });
    const auto most = std::ranges::max_element(found, {}, &std::pair<Series*, std::size_t>::second);
    return most == found.end() ? ShiftGroup{} : shift_group(figures, *most->first);
}

bool set_time_shift(UndoManager* undo, const ShiftGroup& group, double shift)
{
    if (group.curves.empty() || !std::isfinite(shift))
        return false;
    const auto shift_in_units_of = [&](const ShiftGroup::Curve& c) { return shift / c.unit; };
    if (std::ranges::all_of(group.curves,
                            [&](const ShiftGroup::Curve& c)
                            { return c.series->time_shift() == shift_in_units_of(c); }))
        return false;
    const Axes&       axes = *group.curves.front().axes;
    const std::string label =
        shift == 0.0 ? "Reset the time shift of " + group.name
                     : "Shift " + group.name + " by " + time_shift_text(shift, shift_unit(axes));
    std::vector<Figure*> figures;
    for (const auto& curve : group.curves)
        if (std::ranges::find(figures, curve.figure) == figures.end())
            figures.push_back(curve.figure);
    if (undo)
        undo->begin_group(label);
    for (Figure* figure : figures)
        edit(undo, *figure, label, [&] { move_curves(*figure, group.curves, shift); });
    if (undo)
        undo->end_group();
    return true;
}

void take_shift_of_file(std::span<Figure* const> figures, Axes& axes, Series& made)
{
    const auto source = time_source(made);
    if (!source || made.time_shift() != 0.0)
        return;
    std::optional<double> shift;   // in seconds, for Unix times
    for_each_curve(figures,
                   [&](const ShiftGroup::Curve& curve)
                   {
                       // One without a shift may be as new as this one.
                       if (shift || curve.series == &made || curve.series->time_shift() == 0.0)
                           return;
                       if (const auto from = time_source(*curve.series);
                           from && same_time(*from, *source))
                           shift = curve.series->time_shift() * unit_of(*curve.axes, *curve.series);
                   });
    if (!shift)
        return;
    const bool fitted = !view_differs_from_fit(axes);
    made.time_shift(*shift / unit_of(axes, made));
    if (fitted)
        axes.auto_fit();
}

}   // namespace spectra
