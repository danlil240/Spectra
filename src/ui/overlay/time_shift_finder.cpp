#include "ui/overlay/time_shift_finder.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string_view>
#include <utility>

#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "core/x_unit.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/time_align.hpp"

namespace spectra::align
{

namespace
{

// The same column or field, of whatever file.
bool same_signal(const Series& a, const Series& b)
{
    auto x = parse_data_binding(a.data_binding());
    auto y = parse_data_binding(b.data_binding());
    if (!x || !y)
        return !a.label().empty() && a.label() == b.label();
    if (x->scheme != y->scheme || x->field != y->field || x->steps != y->steps)
        return false;
    return x->scheme == BindingScheme::Csv || x->source == y->source;
}

bool moves(const ShiftGroup* group, const Series* series)
{
    return group && series
           && std::ranges::any_of(group->curves,
                                  [&](const ShiftGroup::Curve& c) { return c.series == series; });
}

Answer none(std::string why)
{
    return {.why_not = std::move(why)};
}

std::string never(const char* whose, const Question& q)
{
    return std::string(whose) + " never " + (q.by == By::Rise ? "rises" : "falls")
           + " through that value.";
}

}   // namespace

const char* by_name(By by)
{
    switch (by)
    {
        case By::Rise:
            return "First rise through a value";
        case By::Fall:
            return "First fall through a value";
        case By::Start:
            return "First sample";
        case By::BestMatch:
            return "Best match of the shapes";
        case By::Cursors:
            return "Cursors A and B";
        case By::DataTips:
            return "Data tips";
    }
    return "";
}

std::vector<Choice> curves_of(std::span<Figure* const> figures)
{
    std::vector<Choice>      out;
    std::vector<std::string> files;
    for (Figure* figure : figures)
        for (Axes* axes : axes_with_twins(*figure))
            for (const auto& series : axes->series())
                if (series && is_curve(*series))
                {
                    out.push_back({axes, series.get(), series->label()});
                    if (const auto from = parse_data_binding(series->data_binding()))
                        files.push_back(binding_file(*from));
                }
    // The states of a file move with its curves: they are for a file without any.
    const auto file_of = [](const Series& s)
    {
        const auto from = parse_data_binding(s.data_binding());
        return from ? binding_file(*from) : std::string();
    };
    const std::size_t curves = out.size();
    for (Figure* figure : figures)
        for (Axes* axes : axes_with_twins(*figure))
            for (const auto& series : axes->series())
            {
                if (!series || is_curve(*series) || !can_shift_in_time(*series))
                    continue;
                const std::string file = file_of(*series);
                if (!file.empty()
                    && std::any_of(out.begin(),
                                   out.begin() + static_cast<std::ptrdiff_t>(curves),
                                   [&](const Choice& c) { return file_of(*c.series) == file; }))
                    continue;
                out.push_back({axes, series.get(), series->label()});
                files.push_back(file);
            }
    for (Choice& c : out)
    {
        if (c.name.empty())
            c.name = "Unnamed curve";
        const auto from = parse_data_binding(c.series->data_binding());
        if (!from || binding_file(*from).empty())
            continue;
        const std::string file = csv_short_name(binding_file(*from), files);
        const std::string stem(csv_file_stem(file));
        if (c.name.find(stem) == std::string::npos)
            c.name += " (" + file + ")";
    }
    return out;
}

std::vector<Choice> partners(const std::vector<Choice>& all,
                             const ShiftGroup&          group,
                             const AxisLinkManager*     links)
{
    std::vector<Choice> out;
    if (!group)
        return out;
    const auto& moving = group.curves.front();
    for (const Choice& c : all)
        if (is_curve(*c.series)
            && std::ranges::find(group.curves, c.series, &ShiftGroup::Curve::series)
                   == group.curves.end()
            && cursors::same_x(*moving.axes, *c.axes, links))
            out.push_back(c);
    const auto rank = [&](const Choice& c)
    {
        const bool near = c.axes == moving.axes || c.axes->twin() == moving.axes
                          || (c.axes->is_twin() && c.axes->twin_host() == moving.axes);
        return (same_signal(*c.series, *moving.series) ? 0 : 2) + (near ? 0 : 1);
    };
    std::ranges::stable_sort(out, {}, rank);
    return out;
}

Series* curve_to_move(const std::vector<Choice>& all, std::span<Figure* const> figures)
{
    if (all.empty())
        return nullptr;
    // A curve before a strip of states, which has no values to line up by.
    std::vector<Choice> curves;
    std::ranges::copy_if(all,
                         std::back_inserter(curves),
                         [](const Choice& c) { return is_curve(*c.series); });
    if (!curves.empty() && curves.size() < all.size())
        return curve_to_move(curves, figures);
    const ShiftGroup first = shift_group(figures, *all.front().series);
    const auto       other = std::ranges::find_if(
        all,
        [&](const Choice& c)
        {
            return std::ranges::find(first.curves, c.series, &ShiftGroup::Curve::series)
                   == first.curves.end();
        });
    return other == all.end() ? all.front().series : other->series;
}

std::optional<double> shared_level(const Series& moving, const Series* fixed)
{
    const auto a = value_range(moving);
    const auto b = fixed ? value_range(*fixed) : a;
    if (!a)
        return std::nullopt;
    double low  = a->first;
    double high = a->second;
    if (b && std::max(low, b->first) < std::min(high, b->second))
    {
        low  = std::max(low, b->first);
        high = std::min(high, b->second);
    }
    const double middle = 0.5 * low + 0.5 * high;
    if (!(high > low))
        return middle;
    // As few digits as a hundredth of the range needs.
    const double decimals = 2.0 - std::floor(std::log10(high - low));
    const double scale    = std::pow(10.0, std::abs(decimals));
    // + 0.0: not "-0".
    return 0.0
           + (decimals > 0.0 ? std::round(middle * scale) / scale
                             : std::round(middle / scale) * scale);
}

Answer find_shift(const Question& q)
{
    std::optional<double> from;
    std::optional<double> to;
    bool                  b_to_a = false;
    if (q.to_zero)
        to = 0.0;
    const bool curves = q.by == By::Rise || q.by == By::Fall || q.by == By::Start;
    if (q.by != By::Start && curves && !is_curve(*q.moving))
        return none(NO_VALUES);
    if (curves && !q.to_zero && !q.fixed)
        return none("There is no other curve over the same x.");
    switch (q.by)
    {
        case By::Rise:
        case By::Fall:
        {
            const Edge edge = q.by == By::Rise ? Edge::Rise : Edge::Fall;
            from            = first_crossing(*q.moving, q.level, edge);
            if (!from)
                return none(never("The curve", q));
            if (!to)
                to = first_crossing(*q.fixed, q.level, edge);
            if (!to)
                return none(never("The other curve", q));
            break;
        }
        case By::Start:
            from = first_x(*q.moving);
            if (!to)
                to = first_x(*q.fixed);
            if (!from || !to)
                return none("A curve has no values.");
            break;
        case By::Cursors:
        {
            if (!q.cursors || !q.cursors->any() || (!q.to_zero && !q.cursors->both()))
                return none(q.to_zero ? "Place a cursor first, with the Cursors tool."
                                      : "Place both cursors first, with the Cursors tool.");
            const auto& a = q.cursors->a;
            const auto& b = q.cursors->b;
            b_to_a =
                !a || (b && moves(q.group, b->series.get()) && !moves(q.group, a->series.get()));
            from = b_to_a ? b->x : a->x;
            if (!to)
                to = b_to_a ? a->x : b->x;
            break;
        }
        case By::DataTips:
            // The tips placed last count.
            for (const DataMarker& tip : q.tips)
            {
                const Series* on = tip.is_3d ? nullptr : tip.series.get();
                if (!on)
                    continue;
                if (moves(q.group, on))
                    from = tip.data_x;
                else if (!q.to_zero)
                    to = tip.data_x;
            }
            if (!from || !to)
                return none(q.to_zero ? "Put a data tip on a curve that moves."
                                      : "Put a data tip on a curve that moves, and one on "
                                        "another curve where it belongs.");
            break;
        case By::BestMatch:
            break;
    }
    if (!from || !to || !std::isfinite(*to - *from))
        return none("Nothing found.");
    return {.add = *to - *from, .b_to_a = b_to_a};
}

std::string match_warning(const Match& match, double shift, std::string_view unit)
{
    // Below this, chance alone does as well.
    constexpr double POOR = 0.7;
    if (match.quality < POOR)
        return "The curves are not much alike: check the result in the plot.";
    if (match.other)
        return "A shift of " + time_shift_text(shift + *match.other - match.shift, unit)
               + " fits almost as well.";
    if (match.vague)
        return "Shifts close to it fit almost as well: check the result in the plot.";
    return {};
}

}   // namespace spectra::align
