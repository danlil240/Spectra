#include "ui/commands/dimension_ops.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <tuple>

#include "core/data_binding.hpp"
#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "doc/doc_state.hpp"
#include "math/expression_points.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/xy_plot.hpp"

namespace spectra::dimension_ops
{

namespace
{

namespace fb = doc::fb;

using Points = std::array<std::vector<double>, 3>;   // x, y, z

std::vector<double> values_of(const data::SampleView& v, size_t count, double offset = 0.0)
{
    std::vector<double> out(count);
    for (size_t i = 0; i < count; ++i)
        out[i] = v[i] + offset;
    return out;
}

std::string quoted(const Series& s)
{
    return s.label().empty() ? std::string("A curve") : "\"" + s.label() + "\"";
}

// Why nothing may replace the series of @p fig: something else writes into them.
std::string busy_reason(const Figure& fig, const AxesBase& axes)
{
    if (fig.has_animation())
        return "A running program draws this figure";
    for (const auto& s : axes.series())
    {
        if (!s || s->data_binding().empty())
            continue;
        const auto b = parse_data_binding(s->data_binding());
        if (!b || b->scheme == BindingScheme::Topic)
            return quoted(*s) + " shows live data";
    }
    return {};
}

// The grid cell of @p axes in @p list, a figure's 2D or 3D axes.
template <typename List>
std::optional<size_t> cell_of(const List& list, const AxesBase& axes)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].get() == &axes)
            return i;
    return std::nullopt;
}

// What both kinds of axes have.
void copy_common(const AxesBase& from, AxesBase& to)
{
    to.title(from.title());
    to.grid(from.grid_enabled());
    to.show_axes(from.axes_visible());
    to.show_colorbar(from.colorbar_visible());
    to.set_colorbar_label(from.colorbar_label());
    to.set_series_defaults(from.default_line_width(), from.default_marker_size());
    to.set_shown_legend(from.shown_legend());
    const AxisStyle& a = from.axis_style();
    AxisStyle&       b = to.axis_style();   // the rest of it is of 2D plots only
    b.tick_color       = a.tick_color;
    b.label_color      = a.label_color;
    b.grid_color       = a.grid_color;
    b.label_size       = a.label_size;
    b.title_size       = a.title_size;
    b.tick_size        = a.tick_size;
    b.title_bold       = a.title_bold;
}

// ─── One series ─────────────────────────────────────────────────────────────

// Style, label and the rest that every series has, for @p to of the other kind.
void copy_series(const Series& from, Series& to, const std::string& binding, bool keep_limits)
{
    fb::SeriesStateT state = doc::capture(from);
    state.data_binding     = binding;
    state.time_shift       = 0.0;   // in the samples
    state.computed_from.clear();
    if (!keep_limits)
    {
        state.warning_low.reset();
        state.warning_high.reset();
        state.alarm_low.reset();
        state.alarm_high.reset();
    }
    doc::apply(state, to);
    to.set_node_id(from.node_id());   // the same node, drawn another way
}

// The colours of the points: the same fields in both kinds.
template <typename From, typename To>
void move_colormap(From& from, To& to)
{
    to.size              = from.size;
    to.colormap          = std::move(from.colormap);
    to.colormap_reversed = from.colormap_reversed;
    to.colormap_range    = std::move(from.colormap_range);
}

template <typename S>
Points points_of_3d(const S& s)
{
    const size_t n = s.point_count();
    return {values_of(s.x_samples(), n), values_of(s.y_samples(), n), values_of(s.z_samples(), n)};
}

// A curve of a 3D plot on @p plane.
template <typename S>
void fill_flat(S& to, const Points& at, FlatPlane plane)
{
    const auto shown = flat_plane_axes(plane);
    to.set_x(std::span<const double>(at[static_cast<size_t>(shown[0])]));
    to.set_y(std::span<const double>(at[static_cast<size_t>(shown[1])]));
    detail::StoredSamples::set_depth(to,
                                     detail::column_of(data::SampleView(std::span<const double>(
                                         at[static_cast<size_t>(shown[2])]))));
}

std::unique_ptr<Series> flat_series(const Series& from, FlatPlane plane)
{
    std::unique_ptr<Series> made;
    if (const auto* line = dynamic_cast<const LineSeries3D*>(&from))
    {
        auto to = std::make_unique<LineSeries>();
        fill_flat(*to, points_of_3d(*line), plane);
        to->width(line->width());
        made = std::move(to);
    }
    else if (const auto* cloud = dynamic_cast<const ScatterSeries3D*>(&from))
    {
        auto to = std::make_unique<ScatterSeries>();
        fill_flat(*to, points_of_3d(*cloud), plane);
        to->color_values(cloud->color_values_data());
        fb::Scatter3DStateT was = doc::capture(*cloud);
        fb::ScatterStateT   now;
        move_colormap(was, now);
        doc::apply(now, *to);
        made = std::move(to);
    }
    if (made)
        copy_series(from, *made, flat_binding(from.data_binding(), plane), plane == FlatPlane::XY);
    return made;
}

// A 3D curve through @p at that looks like the 2D one @p from.
std::unique_ptr<Series> raised_series(const Series&      from,
                                      const Points&      at,
                                      const std::string& binding,
                                      bool               keep_limits)
{
    const auto              x = std::span<const double>(at[0]);
    const auto              y = std::span<const double>(at[1]);
    const auto              z = std::span<const double>(at[2]);
    std::unique_ptr<Series> made;
    if (const auto* line = dynamic_cast<const LineSeries*>(&from))
    {
        auto to = std::make_unique<LineSeries3D>(x, y, z);
        to->width(line->width());
        made = std::move(to);
    }
    else if (const auto* dots = dynamic_cast<const ScatterSeries*>(&from))
    {
        auto                to  = std::make_unique<ScatterSeries3D>(x, y, z);
        fb::ScatterStateT   was = doc::capture(*dots);
        fb::Scatter3DStateT now;
        move_colormap(was, now);
        doc::apply(now, *to);
        if (dots->color_values_data().size() == at[0].size())
            to->color_values(dots->color_values_data());
        made = std::move(to);
    }
    if (made)
        copy_series(from, *made, binding, keep_limits);
    return made;
}

// ─── Reading 2D curves ──────────────────────────────────────────────────────

struct Curve
{
    const Series*    series = nullptr;
    size_t           count  = 0;
    data::SampleView x;   // without the offsets
    data::SampleView y;
    data::SampleView depth;
};

// Lines and points; nothing for another type.
std::optional<Curve> curve_of(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return Curve{&s, line->point_count(), x_samples(*line), y_samples(*line), depth_samples(s)};
    if (const auto* dots = dynamic_cast<const ScatterSeries*>(&s))
        return Curve{&s, dots->point_count(), x_samples(*dots), y_samples(*dots), depth_samples(s)};
    return std::nullopt;
}

bool same_x(const Curve& a, const Curve& b)
{
    return a.series->x_offset() == b.series->x_offset()
           && same_samples(a.x.first(a.count), b.x.first(b.count));
}

bool x_ascends(const Curve& c)
{
    const auto* line = dynamic_cast<const LineSeries*>(c.series);
    const auto* dots = dynamic_cast<const ScatterSeries*>(c.series);
    return line ? line->x_is_sorted() : dots && dots->x_is_sorted();
}

// The y of the steps of @p c at the x of @p base, as they are drawn (see DrawStyle): none
// before its first point and after its last.
std::vector<double> on_steps(const Curve& base, const Curve& c, DrawStyle style)
{
    std::vector<double> out(base.count, std::numeric_limits<double>::quiet_NaN());
    const double        by   = base.series->x_offset() - c.series->x_offset();
    size_t              next = 0;   // the x of both never go back
    for (size_t i = 0; i < base.count; ++i)
    {
        const double x = base.x[i] + by;
        while (next < c.count && c.x[next] <= x)
            ++next;
        if (next == 0 || (next == c.count && c.x[next - 1] < x))
            continue;
        const size_t was  = next - 1;
        const bool   late = c.x[was] < x
                          && (style == DrawStyle::StepsPre
                              || (style == DrawStyle::StepsMid && x - c.x[was] >= c.x[next] - x));
        out[i] = c.y[late ? next : was];
    }
    return out;
}

// The y of @p c at the x of @p base: those of the same points, else what is drawn between.
std::vector<double> matched(const Curve& base, const Curve& c)
{
    const double offset = c.series->y_offset();
    if (&base == &c || same_x(base, c))
        return values_of(c.y, base.count, offset);
    const auto*         line  = dynamic_cast<const LineSeries*>(c.series);
    const DrawStyle     style = line ? line->draw_style() : DrawStyle::Default;
    std::vector<double> out =
        style != DrawStyle::Default
            ? on_steps(base, c, style)
            : values_at_times({c.x.first(c.count), c.y.first(c.count), c.series->x_offset()},
                              base.x.first(base.count),
                              base.series->x_offset());
    for (double& v : out)
        v += offset;
    return out;
}

bool share_x(const Curve& a, const Curve& b)
{
    if (same_x(a, b))
        return true;
    if (!x_ascends(a) || !x_ascends(b) || a.count == 0 || b.count == 0)
        return false;
    const double a0 = a.x[0] + a.series->x_offset();
    const double a1 = a.x[a.count - 1] + a.series->x_offset();
    const double b0 = b.x[0] + b.series->x_offset();
    const double b1 = b.x[b.count - 1] + b.series->x_offset();
    return a0 <= b1 && b0 <= a1;
}

// The binding of (x, a, b), or of (a, b, c): fields of one log over its time, as they were
// read.  "" for others.
std::string joined_binding(const std::vector<Curve>& curves)
{
    std::vector<DataBinding> of;
    for (const Curve& c : curves)
    {
        auto b = parse_data_binding(c.series->data_binding());
        if (!b || (b->scheme != BindingScheme::Ulog && b->scheme != BindingScheme::Log)
            || !b->x_source.empty() || !b->steps.empty() || !b->z_field.empty()
            || c.series->time_shift() != 0.0
            || (!of.empty() && (of[0].scheme != b->scheme || of[0].file != b->file)))
            return {};
        of.push_back(std::move(*b));
    }
    const size_t y   = of.size() - 2;
    DataBinding  out = of[y];
    out.z_source     = of[y + 1].source;
    out.z_field      = of[y + 1].field;
    if (y > 0)
    {
        out.x_source = of[0].source;
        out.x_field  = of[0].field;
    }
    return format_data_binding(out);
}

// ─── Putting the axes in place ──────────────────────────────────────────────

void set_limits(Axes3D& axes, int which, const std::optional<AxisLimits>& l)
{
    if (which == 0)
        l ? axes.xlim(l->min, l->max) : axes.clear_xlim();
    else if (which == 1)
        l ? axes.ylim(l->min, l->max) : axes.clear_ylim();
    else
        l ? axes.zlim(l->min, l->max) : axes.clear_zlim();
}

void set_label(Axes3D& axes, int which, const std::string& text)
{
    if (which == 0)
        axes.xlabel(text);
    else if (which == 1)
        axes.ylabel(text);
    else
        axes.zlabel(text);
}

// Takes the 2D axes in @p cell away and makes 3D ones there.
Axes3D& replace_by_3d(Figure& fig, size_t cell, const GoneFn& gone)
{
    auto& list = fig.axes_mut();
    if (gone)
        gone(*list[cell]);
    for (const auto& s : list[cell]->series())
        if (s)
            keep_samples(*s);
    list[cell].reset();
    while (!list.empty() && !list.back())
        list.pop_back();
    return fig.subplot3d(std::max(1, fig.grid_rows()),
                         std::max(1, fig.grid_cols()),
                         static_cast<int>(cell) + 1);
}

}   // namespace

// A curve without a depth lies at 0.
std::unique_ptr<Axes3D> raised_copy(const Axes& axes)
{
    const auto      flat  = axes.flat_view();
    const FlatPlane plane = flat ? flat->plane : FlatPlane::XY;
    const auto      shown = flat_plane_axes(plane);

    auto to = std::make_unique<Axes3D>();
    if (flat)
        doc::apply(doc::capture(*flat->axes), *to);
    copy_common(axes, *to);
    // Limits that only fit all of the data to scale are not the user's.
    const bool fitted = shows_all_to_scale(axes);
    set_limits(*to, shown[0], fitted ? std::nullopt : axes.explicit_xlim());
    set_limits(*to, shown[1], fitted ? std::nullopt : axes.explicit_ylim());
    set_label(*to, shown[0], axes.xlabel());
    set_label(*to, shown[1], axes.ylabel());

    for (const auto& s : axes.series())
    {
        const auto c = s && !s->is_reference_line() ? curve_of(*s) : std::nullopt;
        if (!c)
            continue;
        Points at;
        at[static_cast<size_t>(shown[0])] = values_of(c->x, c->count, s->x_offset());
        at[static_cast<size_t>(shown[1])] = values_of(c->y, c->count, s->y_offset());
        at[static_cast<size_t>(shown[2])] =
            c->depth ? values_of(c->depth, c->count) : std::vector<double>(c->count, 0.0);
        auto made =
            raised_series(*s, at, raised_binding(s->data_binding(), plane), plane == FlatPlane::XY);
        if (flat)
            for (const detail::FlatCurve& was : flat->curves)
            {
                if (was.id != s->node_id())
                    continue;
                if (auto* line = dynamic_cast<LineSeries3D*>(made.get()))
                    line->blend_mode(was.blend_mode).depth_shade(was.depth_shade);
                else if (auto* dots = dynamic_cast<ScatterSeries3D*>(made.get()))
                    dots->blend_mode(was.blend_mode).depth_shade(was.depth_shade);
            }
        to->adopt_series(std::move(made));
    }
    return to;
}

namespace
{

// Back to the 3D plot that @p axes shows flat.
Axes3D* raise_flat(Figure& fig, Axes& axes, size_t cell, const GoneFn& gone)
{
    const bool was_3d = axes.flat_view() != nullptr;
    const auto made   = raised_copy(axes);
    Axes3D&    to     = replace_by_3d(fig, cell, gone);
    if (was_3d)
        doc::apply(doc::capture(*made), to);
    copy_common(*made, to);
    set_limits(to, 0, made->explicit_xlim());
    set_limits(to, 1, made->explicit_ylim());
    set_limits(to, 2, made->explicit_zlim());
    set_label(to, 0, made->xlabel());
    set_label(to, 1, made->ylabel());
    set_label(to, 2, made->zlabel());
    for (auto& s : made->series_mut())
        to.adopt_series(std::move(s));
    made->series_mut().clear();
    return &to;
}

// One 3D line of two curves over an x, or of three.
Axes3D* raise_curves(Figure&                           fig,
                     Axes&                             axes,
                     size_t                            cell,
                     const std::vector<const Series*>& of,
                     const GoneFn&                     gone)
{
    std::vector<Curve> curves;
    for (const Series* s : of)
        curves.push_back(*curve_of(*s));
    const Curve& base = curves[0];
    const bool   path = curves.size() == 3;

    Points at;
    if (path)
        at = {matched(base, curves[0]), matched(base, curves[1]), matched(base, curves[2])};
    else
        at = {values_of(base.x, base.count, base.series->x_offset()),
              matched(base, curves[0]),
              matched(base, curves[1])};
    std::string names[3] = {path ? of[0]->label() : axes.xlabel(),
                            of[path ? 1 : 0]->label(),
                            of[path ? 2 : 1]->label()};
    auto        made = raised_series(*of[0], at, joined_binding(curves), false);
    std::string label;
    for (const Series* s : of)
        label += (label.empty() ? "" : ", ") + s->label();
    made->label(label);

    Axes common;   // outlives `axes`
    copy_common(axes, common);
    Axes3D& to = replace_by_3d(fig, cell, gone);
    copy_common(common, to);
    for (int i = 0; i < 3; ++i)
        set_label(to, i, names[i]);
    to.adopt_series(std::move(made));
    return &to;
}

// Why nothing of @p axes could be in a 3D plot.
std::string never_raised_reason(const Figure& fig, const Axes& axes)
{
    if (axes.twin() || axes.is_twin())
        return "The plot has a right Y axis";
    if (std::string why = busy_reason(fig, axes); !why.empty())
        return why;
    for (const auto& s : axes.series())
        if (s && !s->is_reference_line() && !curve_of(*s))
            return quoted(*s) + " is no line and no points: a 3D plot cannot show it";
    return {};
}

}   // namespace

std::string flatten_blocked_reason(const Figure& fig, const Axes3D& axes)
{
    if (std::string why = busy_reason(fig, axes); !why.empty())
        return why;
    bool any = false;
    for (const auto& s : axes.series())
    {
        if (!s)
            continue;
        const auto* dots = dynamic_cast<const ScatterSeries3D*>(s.get());
        if (!dots && !dynamic_cast<const LineSeries3D*>(s.get()))
            return quoted(*s) + " is no line and no points: a 2D plot cannot show it";
        if (dots && dots->has_sizes())
            return quoted(*s) + " has a size for each point: a 2D plot has one for all";
        any = true;
    }
    return any ? std::string() : std::string("The plot has no data");
}

Axes* flatten(UndoManager* undo, Figure& fig, Axes3D& axes, FlatPlane plane, const GoneFn& gone)
{
    const auto cell = cell_of(fig.all_axes(), axes);
    if (!cell || !flatten_blocked_reason(fig, axes).empty())
        return nullptr;
    Axes*      made   = nullptr;
    const auto change = [&](StructureChange&)
    {
        const auto shown = flat_plane_axes(plane);
        auto       flat  = std::make_shared<detail::FlatView>();
        auto       was   = std::make_shared<Axes3D>();
        doc::apply(doc::capture(axes), *was);
        flat->plane = plane;
        std::vector<std::unique_ptr<Series>> series;
        for (const auto& s : axes.series())
        {
            if (!s)
                continue;
            if (const auto* line = dynamic_cast<const LineSeries3D*>(s.get()))
                flat->curves.push_back({s->node_id(), line->blend_mode(), line->depth_shade()});
            else if (const auto* dots = dynamic_cast<const ScatterSeries3D*>(s.get()))
                flat->curves.push_back({s->node_id(), dots->blend_mode(), dots->depth_shade()});
            series.push_back(flat_series(*s, plane));
            keep_samples(*s);
        }
        const std::optional<AxisLimits> limits[3] = {axes.explicit_xlim(),
                                                     axes.explicit_ylim(),
                                                     axes.explicit_zlim()};
        const std::string               labels[3] = {axes.xlabel(), axes.ylabel(), axes.zlabel()};

        if (gone)
            gone(axes);
        auto& list = fig.all_axes_mut();
        list[*cell].reset();
        while (!list.empty() && !list.back())
            list.pop_back();
        Axes& to = fig.subplot(std::max(1, fig.grid_rows()),
                               std::max(1, fig.grid_cols()),
                               static_cast<int>(*cell) + 1);
        copy_common(*was, to);
        to.xlabel(labels[shown[0]]);
        to.ylabel(labels[shown[1]]);
        for (auto& s : series)
            to.adopt_series(std::move(s));
        if (const auto& l = limits[shown[0]])
            to.xlim(l->min, l->max);
        if (const auto& l = limits[shown[1]])
            to.ylim(l->min, l->max);
        flat->axes = std::move(was);
        to.flat_view(std::move(flat));
        made = &to;
    };
    edit_structure(undo, fig, std::string("Show in 2D: ") + flat_plane_name(plane), change);
    return made;
}

bool has_depth(const Axes& axes)
{
    return std::ranges::any_of(axes.series(), [](const auto& s) { return s && depth_samples(*s); });
}

std::vector<const Series*> curves_to_raise(const Axes& axes, std::span<const Series* const> chosen)
{
    const auto on_axes = [&](const Series* s)
    { return std::ranges::any_of(axes.series(), [&](const auto& own) { return own.get() == s; }); };
    std::vector<const Series*> out;
    for (const Series* s : chosen)
        if (s && on_axes(s) && std::ranges::find(out, s) == out.end())
            out.push_back(s);
    if (out.size() > 1)
        return out;
    out.clear();   // one selected curve says nothing about the others
    for (const auto& s : axes.series())
        if (s && s->visible() && !s->is_reference_line())
            out.push_back(s.get());
    return out;
}

std::string raise_blocked_reason(const Figure&                  fig,
                                 const Axes&                    axes,
                                 std::span<const Series* const> chosen)
{
    if (std::string why = never_raised_reason(fig, axes); !why.empty())
        return why;
    if (has_depth(axes))
        return {};
    const std::vector<const Series*> of = curves_to_raise(axes, chosen);
    if (of.size() < 2)
        return "The plot needs a second curve for the third axis";
    if (of.size() > 3)
        return "Select the two or three curves to show in 3D";
    const Curve base = *curve_of(*of[0]);
    for (const Series* s : of)
        if (!share_x(base, *curve_of(*s)))
            return quoted(*of[0]) + " and " + quoted(*s) + " have no x in common";
    return {};
}

Axes3D* raise(UndoManager*                   undo,
              Figure&                        fig,
              Axes&                          axes,
              std::span<const Series* const> chosen,
              const GoneFn&                  gone)
{
    const auto cell = cell_of(fig.axes(), axes);
    if (!cell || !raise_blocked_reason(fig, axes, chosen).empty())
        return nullptr;
    Axes3D* made = nullptr;
    edit_structure(
        undo,
        fig,
        "Show in 3D",
        [&](StructureChange&)
        {
            made = has_depth(axes)
                       ? raise_flat(fig, axes, *cell, gone)
                       : raise_curves(fig, axes, *cell, curves_to_raise(axes, chosen), gone);
        });
    return made;
}

Axes3D* raise_with(UndoManager*       undo,
                   Figure&            fig,
                   Axes&              axes,
                   std::vector<Depth> depths,
                   const std::string& label,
                   const GoneFn&      gone)
{
    const auto cell = cell_of(fig.axes(), axes);
    if (!cell || depths.empty() || !never_raised_reason(fig, axes).empty())
        return nullptr;
    const int hidden =
        flat_plane_axes(axes.flat_view() ? axes.flat_view()->plane : FlatPlane::XY)[2];
    Axes3D* made = nullptr;
    edit_structure(undo,
                   fig,
                   "Show in 3D",
                   [&](StructureChange&)
                   {
                       for (Depth& d : depths)
                       {
                           const auto view = data::SampleView(std::span<const double>(d.values));
                           keep_samples(*d.series);
                           if (auto* line = dynamic_cast<LineSeries*>(d.series))
                               detail::StoredSamples::set_depth(*line, detail::column_of(view));
                           else if (auto* dots = dynamic_cast<ScatterSeries*>(d.series))
                               detail::StoredSamples::set_depth(*dots, detail::column_of(view));
                           d.series->set_data_binding(d.binding);
                       }
                       made = raise_flat(fig, axes, *cell, gone);
                       set_label(*made, hidden, label);
                   });
    return made;
}

bool fill_z(UndoManager*       undo,
            Figure&            fig,
            Axes3D&            axes,
            std::vector<Depth> depths,
            const std::string& label)
{
    if (depths.empty() || !cell_of(fig.all_axes(), axes) || !busy_reason(fig, axes).empty())
        return false;
    edit_structure(undo,
                   fig,
                   "Set z",
                   [&](StructureChange& told)
                   {
                       for (Depth& d : depths)
                       {
                           keep_samples(*d.series);
                           const std::span<const double> z(d.values);
                           if (auto* line = dynamic_cast<LineSeries3D*>(d.series))
                               line->set_z(z);
                           else if (auto* dots = dynamic_cast<ScatterSeries3D*>(d.series))
                               dots->set_z(z);
                           d.series->set_data_binding(d.binding);
                           told.resampled.push_back(d.series);
                       }
                       if (axes.zlabel().empty())
                           axes.zlabel(label);
                   });
    return true;
}

std::string plane_blocked_reason(const Figure& fig, const AxesBase& axes, FlatPlane plane)
{
    if (const auto* a3 = dynamic_cast<const Axes3D*>(&axes))
        return flatten_blocked_reason(fig, *a3);
    const auto* flat = dynamic_cast<const Axes*>(&axes);
    if (!flat || !flat->flat_view())
        return "The plot is no plane of a 3D plot";
    if (flat->flat_view()->plane == plane)
        return std::string("The plot shows ") + flat_plane_name(plane);
    return raise_blocked_reason(fig, *flat);
}

Axes* show_plane(UndoManager*  undo,
                 Figure&       fig,
                 AxesBase&     axes,
                 FlatPlane     plane,
                 const GoneFn& gone)
{
    if (!plane_blocked_reason(fig, axes, plane).empty())
        return nullptr;
    if (auto* a3 = dynamic_cast<Axes3D*>(&axes))
        return flatten(undo, fig, *a3, plane, gone);
    if (undo)
        undo->begin_group(std::string("Show in 2D: ") + flat_plane_name(plane));
    Axes3D* between = raise(undo, fig, static_cast<Axes&>(axes), {}, gone);
    Axes*   made    = between ? flatten(undo, fig, *between, plane, gone) : nullptr;
    if (undo)
        undo->end_group();
    return made;
}

}   // namespace spectra::dimension_ops
