#include "series_transform.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "math/data_transform.hpp"
#include "series_clipboard.hpp"
#include "series_ops.hpp"
#include "transform_steps.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/input/selection_context.hpp"
#include "ui/overlay/overlay_text_fit.hpp"
#include "ui/overlay/visibility_refit.hpp"
#include "undo_manager.hpp"

namespace spectra
{

namespace
{

bool is_xy_series(const Series* s)
{
    return dynamic_cast<const LineSeries*>(s) != nullptr
           || dynamic_cast<const ScatterSeries*>(s) != nullptr;
}

using detail::SampleCopy;

// The samples of a source.  Those of a strip of states only say when: a formula reads it
// by its name.
data::SampleView x_of(const Series& s)
{
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        return states->columns().x();
    return detail::stored_x(s);
}
data::SampleView y_of(const Series& s)
{
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        return states->columns().y();
    return detail::stored_y(s);
}

// What the result starts from: the source, or for a strip of states a line that holds
// each value until the next one, as a state does.
SeriesSnapshot result_of(const Series& source)
{
    if (!dynamic_cast<const StateSeries*>(&source))
        return SeriesClipboard::snapshot(source);
    LineSeries line;
    line.draw_style(DrawStyle::StepsPost);
    return SeriesClipboard::snapshot(line);
}

// `depth`: the third coordinate of the points, for a plane of a 3D plot.
void set_series_data(Series&             s,
                     const SampleCopy&   x,
                     const SampleCopy&   y,
                     const data::Column& depth,
                     double              x_off,
                     double              y_off,
                     double              time_shift)
{
    if (auto* ls = dynamic_cast<LineSeries*>(&s))
        detail::StoredSamples::set(*ls, x.values(), y.values());
    else if (auto* sc = dynamic_cast<ScatterSeries*>(&s))
        detail::StoredSamples::set(*sc, x.values(), y.values());
    detail::StoredSamples::set_depth(s, depth);
    if (s.time_shift() != time_shift || s.x_offset() != x_off)
        s.time_shift(time_shift).x_offset(x_off);
    s.y_offset(y_off);
}

std::optional<size_t> index_of(const AxesBase& ax, const Series* s)
{
    const auto& sv = ax.series();
    for (size_t i = 0; i < sv.size(); ++i)
    {
        if (sv[i].get() == s)
            return i;
    }
    return std::nullopt;
}

bool figure_owns(const Figure& fig, const Axes* ax)
{
    if (!ax)
        return false;
    return std::any_of(fig.axes().begin(),
                       fig.axes().end(),
                       [ax](const std::unique_ptr<Axes>& a)
                       { return a && (a.get() == ax || a->twin() == ax); });
}

// The axes of the plot `ax` is in: for a right Y axis the one it belongs to.
const Axes& plot_of(const Axes& ax)
{
    return ax.is_twin() ? *ax.twin_host() : ax;
}

// Series a transform can apply to: data lines and scatters, not reference
// lines (hline / vline, PX4 flight-mode and event markers) or empty series.
bool is_transform_target(const Series* s)
{
    return is_xy_series(s) && !s->is_reference_line() && !detail::stored_x(*s).empty();
}

// The first palette slot no series of the plot uses: a copy gets its own colour.
int unused_color_slot(const Axes& ax)
{
    return series_ops::unused_color_slot(series_ops::series_of_plot(ax));
}

// Copies get the next free palette colour and a dashed line (or another
// marker), so source and copy differ in the plot and in the legend.
void make_distinguishable(SeriesSnapshot& snap, const Axes& ax)
{
    snap.auto_color_index = unused_color_slot(ax);

    if (snap.type == SeriesSnapshot::Type::Line && snap.style.line_style != LineStyle::None)
    {
        snap.style.line_style =
            snap.style.line_style == LineStyle::Dashed ? LineStyle::Dotted : LineStyle::Dashed;
        return;
    }
    snap.style.marker_style = snap.style.marker_style == MarkerStyle::TriangleUp
                                  ? MarkerStyle::Square
                                  : MarkerStyle::TriangleUp;
}

// A result of its own (SeriesTransformSpec::series_name): the next free colour
// of the plot it comes from, and a solid line.
void style_as_new_series(SeriesSnapshot& snap, const Axes& from)
{
    snap.auto_color_index = unused_color_slot(from);
    if (snap.style.line_style != LineStyle::None)
        snap.style.line_style = LineStyle::Solid;
}

void set_samples(SeriesSnapshot& snap, SampleCopy x, SampleCopy y)
{
    snap.x_data    = std::move(x.floats);
    snap.x_doubles = std::move(x.doubles);
    snap.y_data    = std::move(y.floats);
    snap.y_doubles = std::move(y.doubles);
}

Series* create_copy(Axes&                 ax,
                    const Series*         source,
                    const SeriesSnapshot& snap,
                    double                x_off,
                    double                y_off,
                    const std::string&    binding)
{
    Series* s = SeriesClipboard::paste_to(ax, snap);
    if (!s)
        return nullptr;
    if (s->x_offset() != x_off)
        s->time_shift(0.0).x_offset(x_off);   // an x of its own
    s->y_offset(y_off);
    s->set_data_binding(binding);
    const auto src_idx = source ? index_of(ax, source) : std::nullopt;
    const auto new_idx = index_of(ax, s);
    if (src_idx && new_idx && *new_idx != *src_idx + 1)
        ax.move_series(*new_idx, *src_idx + 1);
    return s;
}

void remove_now(AxesBase* ax, Series* s)
{
    if (!ax || !s)
        return;
    if (auto idx = index_of(*ax, s))
        ax->remove_series(*idx);
}

struct Extent
{
    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();

    void add(double v)
    {
        if (!std::isfinite(v))
            return;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    bool valid() const { return lo <= hi; }
};

// Adds the y of the samples of `s` inside the x range `vx` to `y`; when none is
// inside, those of the two around it (a line between them crosses the view).
// False when `s` is not in that range at all.
bool add_y_in_range(const Series& s, const AxisLimits& vx, Extent& y)
{
    constexpr double INF    = std::numeric_limits<double>::infinity();
    const auto       xs     = detail::stored_x(s);
    const auto       ys     = detail::stored_y(s);
    const size_t     n      = std::min(xs.size(), ys.size());
    bool             inside = false;
    double           left = -INF, right = INF;   // the nearest x on each side
    double           y_left = 0.0, y_right = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        const double x = s.x_offset() + xs[i];
        const double v = s.y_offset() + ys[i];
        if (x >= vx.min && x <= vx.max)
        {
            inside = true;
            y.add(v);
        }
        else if (x < vx.min && x > left)
        {
            left   = x;
            y_left = v;
        }
        else if (x > vx.max && x < right)
        {
            right   = x;
            y_right = v;
        }
    }
    if (inside)
        return true;
    if (left == -INF || right == INF)
        return false;
    y.add(y_left);
    y.add(y_right);
    return true;
}

// The part of the height of `v` that `e` fills.
double filled(const Extent& e, const AxisLimits& v)
{
    const double span = v.max - v.min;
    if (!e.valid() || !(span > 0.0))
        return 0.0;
    return std::max(0.0, std::min(e.hi, v.max) - std::max(e.lo, v.min)) / span;
}

// Fits y to what the x range shows; x stays.
void fit_y_in_range(Axes& ax)
{
    const AxisLimits vx = ax.x_limits();
    Extent           y;
    for (const auto& sp : ax.series())
        if (sp && sp->visible() && !sp->excluded_from_autoscale() && is_xy_series(sp.get()))
            add_y_in_range(*sp, vx, y);
    const double pad = y.valid() ? 0.05 * (y.hi - y.lo) : 0.0;
    if (pad > 0.0 && ax.yscale() == ScaleType::Linear)
        ax.ylim(y.lo - pad, y.hi + pad);
    else
        ax.clear_ylim();
}

struct OverwriteRecord
{
    Axes*        axes   = nullptr;
    Series*      series = nullptr;
    SampleCopy   old_x, old_y, new_x, new_y;
    data::Column old_depth, new_depth;
    double       old_x_off = 0.0, old_y_off = 0.0, new_x_off = 0.0, new_y_off = 0.0;
    double       old_shift = 0.0, new_shift = 0.0;   // Series::time_shift()
    std::string  old_label, new_label;
    std::string  old_binding, new_binding;
    std::string  old_computed;   // Series::computed_from()
};

struct CopyRecord
{
    Axes*          axes    = nullptr;
    Series*        source  = nullptr;
    Series*        current = nullptr;   // the live copy, null while undone
    SeriesSnapshot snap;
    data::Column   depth;
    double         x_off = 0.0;
    double         y_off = 0.0;
    std::string    binding;
};

struct AxesRecord
{
    Axes*       axes      = nullptr;
    bool        rescaled  = false;
    bool        relabeled = false;
    AxisLimits  old_x, old_y;
    AxisLimits  new_x, new_y;   // after a rescale
    std::string old_ylabel, new_ylabel;

    ui::AutoFitState fitted;                 // the view showed all data before
    bool             follows_data = false;   // ... and does again
    bool             had_source   = false;   // a source is inside the view's x range
    bool             was_empty    = false;
    Extent           sources;   // y of the sources there
};

struct TransformState
{
    std::vector<OverwriteRecord>            overwrites;
    std::vector<CopyRecord>                 copies;
    std::vector<AxesRecord>                 axes;
    std::function<void(AxesBase*, Series*)> remove_series;
};

void undo_state(TransformState& st)
{
    for (auto& c : st.copies)
    {
        if (!c.current || !c.axes)
            continue;
        if (index_of(*c.axes, c.current))
        {
            if (st.remove_series)
                st.remove_series(c.axes, c.current);
            else
                remove_now(c.axes, c.current);
        }
        c.current = nullptr;
    }
    for (auto& o : st.overwrites)
    {
        if (!o.axes || !index_of(*o.axes, o.series))
            continue;
        set_series_data(*o.series,
                        o.old_x,
                        o.old_y,
                        o.old_depth,
                        o.old_x_off,
                        o.old_y_off,
                        o.old_shift);
        o.series->label(o.old_label);
        o.series->set_data_binding(o.old_binding);
        o.series->set_computed_from(o.old_computed);
    }
    for (auto& a : st.axes)
    {
        if (a.relabeled)
            a.axes->ylabel(a.old_ylabel);
        if (a.rescaled)
        {
            a.axes->xlim(a.old_x.min, a.old_x.max);
            a.axes->ylim(a.old_y.min, a.old_y.max);
        }
    }
}

void redo_state(TransformState& st)
{
    for (auto& o : st.overwrites)
    {
        if (!o.axes || !index_of(*o.axes, o.series))
            continue;
        set_series_data(*o.series,
                        o.new_x,
                        o.new_y,
                        o.new_depth,
                        o.new_x_off,
                        o.new_y_off,
                        o.new_shift);
        o.series->label(o.new_label);
        o.series->set_data_binding(o.new_binding);
        o.series->set_computed_from({});
    }
    for (auto& c : st.copies)
    {
        if (c.current || !c.axes)
            continue;
        c.current = create_copy(*c.axes, c.source, c.snap, c.x_off, c.y_off, c.binding);
        if (c.current)
            detail::StoredSamples::set_depth(*c.current, c.depth);
    }
    for (auto& a : st.axes)
    {
        if (a.relabeled)
            a.axes->ylabel(a.new_ylabel);
        if (a.follows_data)
            a.axes->auto_fit();
        else if (a.rescaled)
        {
            a.axes->xlim(a.new_x.min, a.new_x.max);
            a.axes->ylim(a.new_y.min, a.new_y.max);
        }
    }
}

// The view after a transform (rule in the header).  `results` are the series it
// made or changed on these axes.  True when a visible part of them is above or
// below the view.
bool update_view(AxesRecord& a, const std::vector<const Series*>& results, bool x_absolute)
{
    Axes&  ax      = *a.axes;
    bool   in_x    = false;
    bool   outside = false;
    Extent y;
    for (const Series* s : results)
        if (s->visible() && add_y_in_range(*s, a.old_x, y))
            in_x = true;

    a.follows_data = (a.fitted.x && a.fitted.y) || x_absolute || (a.had_source && !in_x);
    if (a.follows_data)
    {
        ax.auto_fit();
    }
    else if (a.was_empty)
    {
        // Linked with plots that are zoomed: only what they do not decide is fitted.
        if (a.fitted.x)
            ax.clear_xlim();
        if (a.fitted.y)
            ax.clear_ylim();
    }
    else if (y.valid())
    {
        const AxisLimits& vy   = a.old_y;
        const double      part = filled(y, vy);
        if (y.hi < vy.min || y.lo > vy.max || (part < 0.25 && part < filled(a.sources, vy)))
            fit_y_in_range(ax);
        else
            outside = y.lo < vy.min || y.hi > vy.max;
    }
    a.new_x = ax.x_limits();
    a.new_y = ax.y_limits();
    a.rescaled =
        !ui::limits_nearly_equal(a.new_x, a.old_x) || !ui::limits_nearly_equal(a.new_y, a.old_y);
    return outside;
}

}   // namespace

// ─── Targets ────────────────────────────────────────────────────────────────

SeriesTransformTargets resolve_transform_targets(const ui::SelectionContext& sel,
                                                 Figure*                     figure,
                                                 Axes*                       active)
{
    SeriesTransformTargets out;
    if (!figure)
        return out;

    if (sel.type == ui::SelectionType::Series && sel.figure == figure)
    {
        for (const auto& e : sel.selected_series)
        {
            Axes*   ax = e.axes;
            Series* s  = e.series;
            if (!ax)
                ax = dynamic_cast<Axes*>(e.axes_base.get());
            if (!ax || !s || !figure_owns(*figure, ax) || !index_of(*ax, s))
                continue;
            if (is_transform_target(s))
                out.targets.push_back({ax, s});
        }
        if (!out.targets.empty())
        {
            out.from_selection = true;
            return out;
        }
    }

    Axes* plot = nullptr;
    if (sel.type == ui::SelectionType::Axes && sel.figure == figure
        && figure_owns(*figure, sel.axes))
        plot = sel.axes;
    else if (figure_owns(*figure, active))
        plot = active;
    else
    {
        for (const auto& ax : figure->axes())
        {
            if (ax)
            {
                plot = ax.get();
                break;
            }
        }
    }
    if (!plot)
        return out;

    if (plot->is_twin())
        plot = plot->twin_host();
    out.plot = plot;
    for (Axes* side : {plot, plot->twin()})
    {
        if (!side)
            continue;
        for (const auto& sp : side->series())
            if (sp && sp->visible() && is_transform_target(sp.get()))
                out.targets.push_back({side, sp.get()});
    }
    return out;
}

bool SeriesTransformTargets::needs_selection() const
{
    return !from_selection && targets.size() > 1;
}

std::string describe_transform_targets(const SeriesTransformTargets& targets)
{
    if (targets.from_selection)
    {
        return "Applies to: " + std::to_string(targets.targets.size()) + " selected series";
    }
    const std::string title =
        targets.plot && !targets.plot->title().empty() ? " (" + targets.plot->title() + ")" : "";
    if (targets.targets.empty())
        return "Applies to: no line or scatter series in current plot" + title;
    if (targets.needs_selection())
        return "Applies to: nothing selected - click a series first" + title;
    return "Applies to: the only series in current plot" + title;
}

// ─── Specs and names ────────────────────────────────────────────────────────

std::string transform_suffix(const std::string& name)
{
    static const std::pair<const char*, const char*> k_suffixes[] = {
        {"Identity", "identity"},
        {"Log10", "log10"},
        {"Ln", "ln"},
        {"Abs", "abs"},
        {"Negate", "neg"},
        {"Normalize", "norm"},
        {"Standardize", "z-score"},
        {"Derivative", "d/dt"},
        {"CumulativeSum", "cumsum"},
        {"Diff", "diff"},
        {"Scale", "scale"},
        {"Offset", "offset"},
        {"Clamp", "clamp"},
        {"FFT", "FFT"},
    };
    for (const auto& [n, s] : k_suffixes)
    {
        if (name == n)
            return s;
    }
    return name;
}

bool transform_asks_parameters(const std::string& name)
{
    return name == "Scale" || name == "Offset" || name == "Clamp" || name == "FFT";
}

std::vector<TransformMenuGroup> transform_menu_groups(const std::vector<std::string>& names)
{
    struct Known
    {
        const char* name;
        const char* group;
        const char* label;
        const char* tooltip;
    };
    static constexpr Known KNOWN[] = {
        {"Abs", "Math", "Abs", "|y| of each sample"},
        {"Negate", "Math", "Negate", "-y of each sample"},
        {"Log10", "Math", "Log10", "log10(y); samples <= 0 become gaps"},
        {"Ln", "Math", "Ln", "Natural log ln(y); samples <= 0 become gaps"},
        {"exp", "Math", "Exp", "e^y of each sample"},
        {"sqrt", "Math", "Square Root", "sqrt(y); negative samples become gaps"},
        {"square", "Math", "Square", "y\xC2\xB2 of each sample"},
        {"reciprocal", "Math", "Reciprocal", "1/y; samples = 0 become gaps"},
        {"sin", "Math", "Sin", "sin(y) of each sample (y in radians)"},
        {"cos", "Math", "Cos", "cos(y) of each sample (y in radians)"},
        {"Normalize", "Scale", "Normalize 0-1", "Maps the series' min..max to 0..1"},
        {"Standardize", "Scale", "Standardize (z-score)", "(y - mean) / standard deviation"},
        {"Scale", "Scale", "Scale", "y * factor"},
        {"Offset", "Scale", "Offset", "y + offset"},
        {"Clamp", "Scale", "Clamp", "Limits y to a min..max range"},
        {"Derivative", "Calculus", "Derivative", "dy/dx between neighboring samples"},
        {"Diff", "Calculus", "Step Difference", "y[i+1] - y[i] between neighboring samples"},
        {"CumulativeSum", "Calculus", "Cumulative Sum", "Running sum of y"},
        {"FFT", "Signal", "FFT", "Magnitude spectrum of y against frequency"},
    };
    static constexpr const char* GROUPS[] = {"Math", "Scale", "Calculus", "Signal"};

    std::vector<TransformMenuGroup> groups;
    for (const char* g : GROUPS)
        groups.push_back({g, {}});
    TransformMenuGroup plugins{"Plugins", {}};
    for (const auto& name : names)
    {
        if (name == "Identity")
            continue;   // no-op
        const bool asks = transform_asks_parameters(name);
        const auto it   = std::find_if(std::begin(KNOWN),
                                     std::end(KNOWN),
                                     [&](const Known& k) { return name == k.name; });
        if (it == std::end(KNOWN))
        {
            const std::string desc = TransformRegistry::instance().custom_description(name);
            plugins.entries.push_back({name, name, desc.empty() ? "From a plugin" : desc, asks});
            continue;
        }
        TransformMenuEntry e{name, it->label, it->tooltip, asks};
        if (asks)
            e.label += "...";
        for (auto& g : groups)
            if (g.heading == it->group)
                g.entries.push_back(std::move(e));
    }
    // Entries in the order of KNOWN, whatever order the registry lists them in.
    auto rank = [](const std::string& name)
    {
        for (size_t i = 0; i < std::size(KNOWN); ++i)
            if (name == KNOWN[i].name)
                return i;
        return std::size(KNOWN);
    };
    for (auto& g : groups)
        std::stable_sort(g.entries.begin(),
                         g.entries.end(),
                         [&](const TransformMenuEntry& a, const TransformMenuEntry& b)
                         { return rank(a.name) < rank(b.name); });
    std::sort(plugins.entries.begin(),
              plugins.entries.end(),
              [](const TransformMenuEntry& a, const TransformMenuEntry& b)
              { return a.label < b.label; });
    groups.push_back(std::move(plugins));
    std::erase_if(groups, [](const TransformMenuGroup& g) { return g.entries.empty(); });
    return groups;
}

namespace
{
constexpr std::string_view DOT = " \xC2\xB7 ";   // U+00B7 middle dot

// Longer than this, a name that transforms made is shortened.
constexpr size_t MAX_MADE_NAME = 40;

size_t characters(std::string_view s)
{
    return static_cast<size_t>(
        std::count_if(s.begin(), s.end(), [](char c) { return (c & 0xC0) != 0x80; }));
}

// `formula` with `name` in the place of its one y, or "" when it has none or
// several.  In brackets where the formula would read a sum or a product in the
// name otherwise.
std::string name_in_formula(const std::string& name, const std::string& formula)
{
    const auto word = [](char c)
    { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '.'; };
    size_t at = std::string::npos;
    for (size_t i = 0; i < formula.size(); ++i)
    {
        if (formula[i] != 'y' || (i > 0 && word(formula[i - 1]))
            || (i + 1 < formula.size() && word(formula[i + 1])))
            continue;
        if (at != std::string::npos)
            return {};
        at = i;
    }
    if (at == std::string::npos)
        return {};

    const auto next_to = [&](size_t i, int step)
    {
        while (i < formula.size() && formula[i] == ' ')
            i += static_cast<size_t>(step);   // wraps below 0, past the end
        return i < formula.size() ? formula[i] : '\0';
    };
    const char before = next_to(at - 1, -1);
    const char after  = next_to(at + 1, 1);
    const bool sum = name.find(" + ") != std::string::npos || name.find(" - ") != std::string::npos;
    const bool made = name.find(DOT) != std::string::npos;
    const bool product =
        name.find(" * ") != std::string::npos || name.find(" / ") != std::string::npos;
    const bool alone = (before == '\0' || before == '(' || before == ',')
                       && (after == '\0' || after == ')' || after == ',');
    const bool adds =
        (before == '\0' || before == '(' || before == ',' || before == '+')
        && (after == '\0' || after == ')' || after == ',' || after == '+' || after == '-');
    const bool keep = alone || (!sum && !made && !product) || (adds && !made);
    return formula.substr(0, at) + (keep ? name : "(" + name + ")") + formula.substr(at + 1);
}
}   // namespace

std::string transformed_series_name(const std::string& name,
                                    const std::string& suffix,
                                    size_t             series_index,
                                    const std::string& formula)
{
    const std::string base = name.empty() ? "series " + std::to_string(series_index + 1) : name;
    if (const std::string whole = name_in_formula(base, formula);
        !whole.empty() && characters(whole) <= std::max(MAX_MADE_NAME, characters(base) + 10))
        return whole;
    const std::string out = base + std::string(DOT) + suffix;
    const size_t      end = base.find(DOT);
    if (end == std::string::npos || characters(out) <= MAX_MADE_NAME)
        return out;
    return base.substr(0, end) + std::string(DOT) + "\xE2\x80\xA6" + std::string(DOT) + suffix;
}

std::string short_formula_name(const std::string& formula, size_t most)
{
    return ui::overlay_fit::ellipsize(
        formula,
        static_cast<float>(most),
        [](std::string_view s) { return static_cast<float>(characters(s)); },
        "\xE2\x80\xA6");
}

namespace
{
std::mutex& origin_transforms_mutex()
{
    static std::mutex m;
    return m;
}
struct OriginTransform
{
    SeriesTransformSpec::FnAt fn;
    bool                      one_result = false;
    bool                      changes_x  = false;
};
std::map<std::string, OriginTransform>& origin_transforms()
{
    static std::map<std::string, OriginTransform> map;
    return map;
}
}   // namespace

void set_origin_transform(const std::string&        name,
                          SeriesTransformSpec::FnAt fn,
                          bool                      one_result,
                          bool                      changes_x)
{
    std::lock_guard lock(origin_transforms_mutex());
    origin_transforms()[name] = {std::move(fn), one_result, changes_x};
}

void clear_origin_transform(const std::string& name)
{
    std::lock_guard lock(origin_transforms_mutex());
    origin_transforms().erase(name);
}

bool make_registry_transform_spec(const std::string& name, SeriesTransformSpec& out)
{
    DataTransform xform;
    if (!TransformRegistry::instance().get_transform(name, xform))
        return false;

    out.fn            = [xform](std::span<const double> x,
                     std::span<const double> y,
                     std::vector<double>&    rx,
                     std::vector<double>&    ry) { xform.apply_y(x, y, rx, ry); };
    out.available     = [xform]() { return xform.is_available(); };
    out.suffix        = transform_suffix(name);
    out.description   = "Transform: " + name;
    out.step          = transform_step(name);
    const auto t      = xform.type();
    out.changes_units = t == TransformType::Derivative || t == TransformType::FFT
                        || t == TransformType::Log10 || t == TransformType::Ln;
    out.x_absolute   = t == TransformType::FFT;
    out.x_in_seconds = t == TransformType::FFT;
    {
        std::lock_guard lock(origin_transforms_mutex());
        const auto      it    = origin_transforms().find(name);
        const bool      found = it != origin_transforms().end();
        out.fn_at             = found ? it->second.fn : nullptr;
        out.series_name       = found && it->second.one_result ? name : "";
        // What a plugin does to x is only known from its result.
        out.changes_x =
            found ? it->second.changes_x : t == TransformType::Custom && xform.changes_length();
        if (found)
            out.step.clear();   // reads other series too
    }
    return true;
}

std::string transform_gaps_message(const SeriesTransformResult& result, const std::string& name)
{
    if (result.gaps == 0)
        return {};
    std::string why;
    if (name == "Log10" || name == "Ln")
        why = " (values <= 0)";
    else if (name == "sqrt")
        why = " (negative values)";
    else if (name == "reciprocal")
        why = " (values = 0)";
    else if (name == "Combine")
        why = " (not every series has a value there)";
    return std::to_string(result.gaps) + " of " + std::to_string(result.samples) + " samples" + why
           + " have no value and are left as gaps";
}

// ─── Apply ──────────────────────────────────────────────────────────────────

SeriesTransformResult apply_series_transform(const std::vector<SeriesTransformTarget>& targets,
                                             const SeriesTransformSpec&                spec,
                                             SeriesTransformMode                       mode,
                                             UndoManager*                              undo,
                                             const SeriesTransformHooks&               hooks)
{
    SeriesTransformResult result;
    if (!spec.fn && !spec.fn_at)
        return result;
    const bool named = !spec.series_name.empty();
    if (named && mode == SeriesTransformMode::Overwrite)
        mode = SeriesTransformMode::Copy;

    auto state           = std::make_shared<TransformState>();
    state->remove_series = hooks.remove_series;

    // Affected axes in first-seen order, with the view before any change.
    auto axes_record = [&](Axes* ax) -> AxesRecord&
    {
        for (auto& a : state->axes)
        {
            if (a.axes == ax)
                return a;
        }
        AxesRecord rec;
        rec.axes   = ax;
        rec.old_x  = ax->x_limits();
        rec.old_y  = ax->y_limits();
        rec.fitted = ui::capture_auto_fit_state(*ax);
        if (ax->series().empty())
        {
            // It shows all data, unless plots it is linked with are zoomed.
            const auto fitted = [](const std::vector<Axes*>& linked, bool ui::AutoFitState::*side)
            {
                return std::all_of(
                    linked.begin(),
                    linked.end(),
                    [side](const Axes* m)
                    { return m->series().empty() || ui::capture_auto_fit_state(*m).*side; });
            };
            rec.was_empty = true;
            rec.fitted    = {fitted(ax->shared_x_axes(), &ui::AutoFitState::x),
                             fitted(ax->shared_y_axes(), &ui::AutoFitState::y)};
        }
        state->axes.push_back(rec);
        return state->axes.back();
    };
    const auto result_axes = [&](const SeriesTransformTarget& t)
    {
        const bool elsewhere =
            mode == SeriesTransformMode::Copy && spec.put_in && &plot_of(*t.axes) != spec.put_in;
        return elsewhere ? spec.put_in : t.axes;
    };

    // Compute every output before changing anything, so that targets which
    // read each other's data (custom formulas) all see the original values.
    struct Pending
    {
        SeriesTransformTarget target;
        size_t                index = 0;
        SampleCopy            x;
        SampleCopy            y;
        data::Column          depth;         // when the points are still the same
        double                y_off = 0.0;   // value = y_off + y
        std::string           step;
        double                seconds_per_x = 1.0;
        bool                  same_x        = false;   // the samples are where the source's are
    };
    const auto reads_doubles = [](const SeriesTransformTarget& t)
    { return t.series && (x_of(*t.series).has_doubles() || y_of(*t.series).has_doubles()); };
    std::vector<Pending> pending;
    pending.reserve(targets.size());
    for (const auto& t : targets)
    {
        if (!t.axes || !t.series)
            continue;
        if (!is_xy_series(t.series) && !(named && dynamic_cast<const StateSeries*>(t.series)))
            continue;
        const auto idx = index_of(*t.axes, t.series);
        if (!idx)
            continue;
        AxesRecord& on = axes_record(result_axes(t));
        if (on.axes == t.axes && add_y_in_range(*t.series, on.old_x, on.sources))
            on.had_source = true;

        const auto   xs    = x_of(*t.series);
        const auto   ys    = y_of(*t.series);
        const double y_off = t.series->y_offset();

        Pending p;
        p.target = t;
        p.index  = *idx;
        std::vector<double> x;
        std::vector<double> y;
        const data::Column  shifted = y_off != 0.0 ? detail::column_of(ys, y_off) : data::Column();
        const data::SampleView logical_y = y_off != 0.0 ? data::SampleView(shifted) : ys;
        const double seconds_per_x = spectrum_seconds_per_unit(x_time_unit(t.axes, spec.x_unit));
        p.seconds_per_x            = seconds_per_x;
        if (spec.fn_at)
        {
            spec.fn_at(t.series->x_offset(), seconds_per_x, xs, logical_y, x, y);
        }
        else
        {
            const auto values = [](const data::SampleView& v)
            {
                std::vector<double> out;
                out.reserve(v.size());
                v.for_each_run(0,
                               v.size(),
                               [&out](auto run, std::size_t)
                               { out.insert(out.end(), run.begin(), run.end()); });
                return out;
            };
            std::vector<double> x_in = values(xs);
            if (spec.x_in_seconds && seconds_per_x != 1.0)
                for (double& v : x_in)
                    v *= seconds_per_x;
            spec.fn(x_in, values(logical_y), x, y);
        }
        if (spec.available && !spec.available())
            return {};
        p.step         = spec.step_at ? spec.step_at(seconds_per_x) : spec.step;
        const size_t n = std::min(x.size(), y.size());
        x.resize(n);
        y.resize(n);
        p.same_x = same_samples(xs, data::SampleView(std::span<const double>(x)));
        if (!named && p.same_x)
            p.depth = detail::column_of(depth_samples(*t.series));
        // Sample by sample: values that had a value and lost it.  One named
        // result has samples of its own: all that have no value.
        if (named)
        {
            result.samples = n;
            result.gaps    = static_cast<size_t>(
                std::count_if(y.begin(), y.end(), [](double v) { return !std::isfinite(v); }));
        }
        else if (n == ys.size())
        {
            result.samples += n;
            for (size_t i = 0; i < n; ++i)
                if (std::isfinite(ys[i]) && !std::isfinite(y[i]))
                    ++result.gaps;
        }
        // y relative to an origin near it, as every series keeps it.  Exact
        // samples stay exact; the result of floats needs no more than floats,
        // unless it is too large for one (exp).
        p.x = SampleCopy(std::move(x));
        p.y = result_samples(std::move(y),
                             std::any_of(targets.begin(), targets.end(), reads_doubles),
                             p.y_off);
        pending.push_back(std::move(p));
        if (named)
            break;   // one result, made from all of them
    }
    if (mode == SeriesTransformMode::NewSubplot)
        std::erase_if(pending, [](const Pending& p) { return p.x.size() == 0; });
    if (pending.empty())
        return result;
    const std::string label       = spec.description.empty() ? "Apply transform" : spec.description;
    const auto        result_name = [&](const Pending& p)
    {
        return named ? spec.series_name
                     : transformed_series_name(p.target.series->label(),
                                               spec.suffix,
                                               p.index,
                                               spec.formula);
    };

    const auto copy_binding = [](const Pending& p)
    { return file_binding_with_step(p.target.series->data_binding(), p.step).value_or(""); };
    // What a copy of the source says of itself is not true of the result.
    const auto computed_from = [&](const Pending& p)
    {
        return spec.computed_from ? spec.computed_from(*p.target.series, p.seconds_per_x)
                                  : std::string();
    };

    if (mode == SeriesTransformMode::NewSubplot)
    {
        const Axes& side  = *pending.front().target.axes;
        const Axes& from  = plot_of(side);
        const bool  own_x = spec.x_absolute
                           || (spec.changes_x
                               && !std::all_of(pending.begin(),
                                               pending.end(),
                                               [](const Pending& p) { return p.same_x; }));
        Figure* fig = hooks.figure_of ? hooks.figure_of(pending.front().target.axes) : nullptr;
        if (!fig)
            return result;
        // The subplot and all its series are one structure edit: its undo
        // takes them away again, the source plots are not touched.
        edit_structure(undo,
                       *fig,
                       label,
                       [&](StructureChange&)
                       {
                           Axes* made = add_subplot(*fig, &from, false);
                           if (!made)
                               return;   // 3D figure
                           result.subplot = made;
                           // Over the time of its sources: linked with them before the series
                           // come, which fit an axes and all that share its x.
                           std::optional<AxisLimits> view;
                           const auto                over_same_x = [&from](const Pending& p)
                           {
                               const Axes& plot   = plot_of(*p.target.axes);
                               const auto  shared = from.shared_x_axes();
                               return &plot == &from
                                      || std::find(shared.begin(), shared.end(), &plot)
                                             != shared.end();
                           };
                           if (!own_x && !made->x_shared()
                               && std::all_of(pending.begin(), pending.end(), over_same_x))
                           {
                               Axes* plot = pending.front().target.axes;
                               if (plot->is_twin())
                                   plot = plot->twin_host();
                               if (!ui::capture_auto_fit_state(*plot).x
                                   && !plot->is_presented_buffer_following())
                                   view = plot->explicit_xlim();
                               made->xscale(plot->xscale());
                               made->sharex(*plot);
                           }
                           for (auto& p : pending)
                           {
                               const Series&  src  = *p.target.series;
                               SeriesSnapshot snap = result_of(src);
                               set_samples(snap, std::move(p.x), std::move(p.y));
                               snap.label         = result_name(p);
                               snap.visible       = true;
                               snap.computed_from = computed_from(p);
                               // The source's colour says where a result comes from;
                               // sources of two plots can have the same one.
                               if (named)
                                   style_as_new_series(snap, from);
                               else if (std::any_of(made->series().begin(),
                                                    made->series().end(),
                                                    [&](const std::unique_ptr<Series>& s) {
                                                        return s && snap.auto_color_index >= 0
                                                               && s->auto_color_index()
                                                                      == snap.auto_color_index;
                                                    }))
                                   snap.auto_color_index = unused_color_slot(*made);
                               Series* s = create_copy(*made,
                                                       nullptr,
                                                       snap,
                                                       spec.x_absolute ? 0.0 : src.x_offset(),
                                                       p.y_off,
                                                       copy_binding(p));
                               if (!s)
                                   continue;
                               result.created.push_back(s);
                               ++result.applied;
                           }
                           if (spec.x_absolute)
                               made->xaxis_datetime(false);
                           if (!spec.x_label.empty() || !spec.x_absolute)
                               made->xlabel(spec.x_label.empty() ? from.xlabel() : spec.x_label);
                           if (!spec.y_label.empty())
                               made->ylabel(spec.y_label);
                           else if (!spec.changes_units)
                               made->ylabel(side.ylabel());
                           else if (!named && !side.ylabel().empty())
                               made->ylabel(side.ylabel() + " \xC2\xB7 " + spec.suffix);
                           made->grid(from.grid_enabled());
                           // It joined the shared axes of the figure, if any: other units
                           // and an x of its own have no place there.  An axis that stays
                           // shared shows the view the others have.
                           if (own_x)
                               made->unshare_x();
                           if (spec.changes_units)
                               made->unshare_y();
                           if (!made->x_shared())
                               made->clear_xlim();
                           if (!made->y_shared())
                               made->clear_ylim();
                           if (view && made->x_shared())
                               made->xlim(view->min, view->max);
                       });
        return result;
    }

    std::vector<Figure*> figs;
    bool                 by_ops = undo && hooks.figure_of;
    if (by_ops)
    {
        for (auto& p : pending)
        {
            Figure* f = hooks.figure_of(p.target.axes);
            if (!f)
            {
                by_ops = false;
                break;
            }
            if (std::find(figs.begin(), figs.end(), f) == figs.end())
                figs.push_back(f);
        }
    }

    const auto apply_all = [&](StructureChange& told)
    {
        for (auto& p : pending)
        {
            Series&      src   = *p.target.series;
            const double x_off = spec.x_absolute ? 0.0 : src.x_offset();
            const auto   name  = result_name(p);

            if (mode == SeriesTransformMode::Overwrite)
            {
                OverwriteRecord o;
                o.axes      = p.target.axes;
                o.series    = &src;
                o.old_x     = SampleCopy(detail::stored_x(src));
                o.old_y     = SampleCopy(detail::stored_y(src));
                o.old_depth = detail::column_of(depth_samples(src));
                o.old_x_off = src.x_offset();
                o.old_y_off = src.y_offset();
                o.old_shift = src.time_shift();
                o.new_shift = spec.x_absolute ? 0.0 : o.old_shift;
                o.old_label = src.label();
                o.new_x     = std::move(p.x);
                o.new_y     = std::move(p.y);
                o.new_depth = std::move(p.depth);
                o.new_x_off = x_off;
                o.new_y_off = p.y_off;
                o.new_label = name;
                // A live series stays connected to its topic.
                o.old_binding  = src.data_binding();
                o.old_computed = src.computed_from();
                o.new_binding =
                    file_binding_with_step(o.old_binding, p.step).value_or(o.old_binding);
                keep_samples(src);   // the undo's Samples op holds them
                set_series_data(src,
                                o.new_x,
                                o.new_y,
                                o.new_depth,
                                o.new_x_off,
                                o.new_y_off,
                                o.new_shift);
                src.label(o.new_label);
                src.set_data_binding(o.new_binding);
                src.set_computed_from({});
                told.resampled.push_back(&src);
                state->overwrites.push_back(std::move(o));
            }
            else
            {
                CopyRecord c;
                c.axes   = result_axes(p.target);
                c.source = named ? nullptr : &src;   // null: added last
                c.snap   = result_of(src);
                set_samples(c.snap, std::move(p.x), std::move(p.y));
                c.snap.label         = name;
                c.snap.visible       = true;
                c.snap.computed_from = computed_from(p);
                c.x_off              = x_off;
                c.y_off              = p.y_off;
                c.binding            = copy_binding(p);
                c.depth              = std::move(p.depth);
                if (named)
                    style_as_new_series(c.snap, *c.axes);
                else
                    make_distinguishable(c.snap, *c.axes);
                c.current = create_copy(*c.axes, c.source, c.snap, c.x_off, c.y_off, c.binding);
                if (c.current)
                {
                    detail::StoredSamples::set_depth(*c.current, c.depth);
                    result.created.push_back(c.current);
                }
                state->copies.push_back(std::move(c));
            }
            ++result.applied;
        }

        for (auto& a : state->axes)
        {
            // Y label: overwrite mode only, when every series of the axes changed.
            if (mode == SeriesTransformMode::Overwrite && spec.changes_units
                && !a.axes->ylabel().empty())
            {
                const auto& sv  = a.axes->series();
                const bool  all = std::all_of(sv.begin(),
                                             sv.end(),
                                             [&](const std::unique_ptr<Series>& s)
                                             {
                                                 return std::any_of(state->overwrites.begin(),
                                                                    state->overwrites.end(),
                                                                    [&](const OverwriteRecord& o) {
                                                                        return o.series == s.get();
                                                                    });
                                             });
                if (all)
                {
                    a.relabeled  = true;
                    a.old_ylabel = a.axes->ylabel();
                    a.new_ylabel = a.old_ylabel + " \xC2\xB7 " + spec.suffix;
                    a.axes->ylabel(a.new_ylabel);
                    result.relabeled.push_back(a.axes);
                }
            }
            std::vector<const Series*> made;
            for (const auto& o : state->overwrites)
                if (o.axes == a.axes)
                    made.push_back(o.series);
            for (const auto& c : state->copies)
                if (c.axes == a.axes && c.current)
                    made.push_back(c.current);
            if (update_view(a, made, spec.x_absolute))
                result.outside_view.push_back(a.axes);
            if (a.rescaled)
                result.rescaled.push_back(a.axes);
        }
    };

    if (by_ops)
    {
        // One step by node ID: overwritten series get their samples back in
        // place (a Samples op each), copies are taken out and made again.
        edit_structure(undo, figs, label, apply_all);
        return result;
    }
    StructureChange none;
    apply_all(none);

    if (undo)
    {
        UndoAction action;
        action.description = label;
        action.undo_fn     = [state]() { undo_state(*state); };
        action.redo_fn     = [state]() { redo_state(*state); };
        undo->push(std::move(action));
    }
    return result;
}

}   // namespace spectra
