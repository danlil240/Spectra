#include "plot_kind.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

#include "core/data_origin.hpp"
#include "core/mathtext.hpp"
#include "core/series_columns.hpp"
#include "core/state_slots.hpp"
#include "core/stored_samples.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/input/selection_context.hpp"

namespace spectra
{

const char* plot_kind_name(PlotKind kind)
{
    switch (kind)
    {
        case PlotKind::Line:
            return "Line";
        case PlotKind::Scatter:
            return "Scatter";
        case PlotKind::Bar:
            return "Bar";
        case PlotKind::Histogram:
            return "Histogram";
        case PlotKind::States:
            return "States";
    }
    return "Line";
}

const char* plot_as_command_id(PlotKind kind)
{
    switch (kind)
    {
        case PlotKind::Line:
            return "plot.as_line";
        case PlotKind::Scatter:
            return "plot.as_scatter";
        case PlotKind::Bar:
            return "plot.as_bar";
        case PlotKind::Histogram:
            return "plot.as_histogram";
        case PlotKind::States:
            return "plot.as_states";
    }
    return "plot.as_line";
}

const char* plot_as_command_label(PlotKind kind)
{
    switch (kind)
    {
        case PlotKind::Line:
            return "Plot as Line";
        case PlotKind::Scatter:
            return "Plot as Scatter";
        case PlotKind::Bar:
            return "Plot as Bar Chart";
        case PlotKind::Histogram:
            return "Plot as Histogram";
        case PlotKind::States:
            return "Plot as States";
    }
    return "Plot as Line";
}

std::optional<PlotKind> plot_kind_of(const Series& s)
{
    if (s.is_reference_line())
        return std::nullopt;
    if (dynamic_cast<const LineSeries*>(&s))
        return PlotKind::Line;
    if (dynamic_cast<const ScatterSeries*>(&s))
        return PlotKind::Scatter;
    if (dynamic_cast<const BarSeries*>(&s))
        return PlotKind::Bar;
    if (dynamic_cast<const HistogramSeries*>(&s))
        return PlotKind::Histogram;
    if (dynamic_cast<const StateSeries*>(&s))
        return PlotKind::States;
    return std::nullopt;
}

namespace
{

// Quantile of sorted values, linear interpolation (numpy's default).
double quantile(const std::vector<float>& sorted, double q)
{
    const double pos = q * static_cast<double>(sorted.size() - 1);
    const auto   lo  = static_cast<size_t>(std::floor(pos));
    const size_t hi  = std::min(lo + 1, sorted.size() - 1);
    const double t   = pos - static_cast<double>(lo);
    return static_cast<double>(sorted[lo]) * (1.0 - t) + static_cast<double>(sorted[hi]) * t;
}

int clamp_bins(double bins)
{
    if (!std::isfinite(bins) || bins < 1.0)
        return 1;
    return static_cast<int>(std::min(bins, static_cast<double>(HISTOGRAM_MAX_BINS)));
}

// Samples (x stored, y stored) of a line / scatter / bar; false for others.
bool samples_of(const Series& s, std::span<const float>& x, std::span<const float>& y)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        x = line->x_data();
        y = line->y_data();
        return true;
    }
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        x = sc->x_data();
        y = sc->y_data();
        return true;
    }
    if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        x = bars->bar_positions();
        y = bars->bar_heights();
        return true;
    }
    return false;
}

// The y of a line or scatter as stored, of a bar chart its heights.
data::SampleView values_of(const Series& s)
{
    if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
        return bars->bar_heights();
    return detail::stored_y(s);
}

// `s` as a line through the numbers its states are called; null when one is a word.
std::unique_ptr<LineSeries> line_of_states(const StateSeries& s)
{
    std::vector<double> number;
    for (const std::string& name : s.state_names())
    {
        const auto value = detail::state_number(name);
        if (!value)
            return nullptr;
        number.push_back(*value);
    }
    std::vector<double> y(s.point_count());
    for (size_t i = 0; i < y.size(); ++i)
    {
        const int state = s.state_at(i);
        y[i]            = state == StateSeries::NO_STATE ? std::numeric_limits<double>::quiet_NaN()
                                                         : number[static_cast<size_t>(state)];
    }
    auto                     line = std::make_unique<LineSeries>();
    const detail::SampleCopy x(data::SampleView(s.columns().x()));
    detail::StoredSamples::set(*line, x.values(), detail::SampleCopy(std::move(y)).values());
    line->label(s.label());
    line->visible(s.visible()).opacity(s.opacity());
    line->time_shift(s.time_shift()).x_offset(s.x_offset());
    // The states were called after the numbers, steps from one to the next.
    line->draw_style(DrawStyle::StepsPost);
    return line;
}

// Number of samples with both values finite; stops counting above @p limit.
size_t finite_pairs(std::span<const float> x, std::span<const float> y, size_t limit)
{
    const size_t n     = std::min(x.size(), y.size());
    size_t       count = 0;
    for (size_t i = 0; i < n && count <= limit; ++i)
        if (std::isfinite(x[i]) && std::isfinite(y[i]))
            ++count;
    return count;
}

}   // namespace

int histogram_auto_bins(std::span<const float> values)
{
    std::vector<float> sorted;
    sorted.reserve(values.size());
    for (float v : values)
        if (std::isfinite(v))
            sorted.push_back(v);
    const size_t n = sorted.size();
    if (n < 2)
        return 1;
    std::sort(sorted.begin(), sorted.end());
    const double range = static_cast<double>(sorted.back()) - static_cast<double>(sorted.front());
    if (!(range > 0.0))
        return 1;
    const double nd = static_cast<double>(n);
    // Sturges' count is the floor, so a dozen samples still get a few bars
    // (NumPy's "auto" rule does the same).
    const double sturges = std::ceil(std::log2(nd) + 1.0 - 1e-9);
    const double iqr     = quantile(sorted, 0.75) - quantile(sorted, 0.25);
    if (iqr > 0.0)
    {
        const double width = 2.0 * iqr / std::cbrt(nd);
        if (width > 0.0 && std::isfinite(width))
            return clamp_bins(std::max(std::ceil(range / width - 1e-9), sturges));
    }
    return clamp_bins(std::max(std::ceil(std::sqrt(nd)), sturges));
}

std::optional<HistogramBins> common_histogram_bins(const Axes& ax)
{
    std::vector<double> all;
    for (const auto& sp : ax.series())
        if (dynamic_cast<const HistogramSeries*>(sp.get()))
        {
            const std::vector<double> values = finite_values(*sp);
            all.insert(all.end(), values.begin(), values.end());
        }
    if (all.empty())
        return std::nullopt;
    const auto [lo, hi] = std::ranges::minmax(all);
    return HistogramBins{
        histogram_auto_bins(detail::to_float_offsets(all, detail::choose_data_origin(all))),
        lo,
        hi};
}

void align_histograms(Axes& ax)
{
    std::vector<HistogramSeries*> histograms;
    for (auto& sp : ax.series_mut())
        if (auto* h = dynamic_cast<HistogramSeries*>(sp.get()))
            histograms.push_back(h);
    if (histograms.size() < 2)
        return;
    if (const auto bins = common_histogram_bins(ax))
        for (HistogramSeries* h : histograms)
            h->bins(bins->count).bin_range(bins->lo - h->x_offset(), bins->hi - h->x_offset());
    // "CH1", or "CH1 (V)" with the unit of its values.
    const std::string shown     = mathtext::to_plain_text(ax.xlabel());
    const auto        names_one = [&](const HistogramSeries* h)
    {
        return h->label() == ax.xlabel() || h->label() == shown
               || shown.starts_with(h->label() + " (");
    };
    if (std::ranges::any_of(histograms, names_one))
        ax.xlabel("");
}

std::vector<double> finite_values(const Series& s)
{
    std::vector<double> out;
    const auto          add = [&out](const auto& stored, double offset)
    {
        out.reserve(stored.size());
        for (size_t i = 0; i < stored.size(); ++i)
            if (const double v = static_cast<double>(stored[i]) + offset; std::isfinite(v))
                out.push_back(v);
    };
    if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
        add(hist->raw_values(), s.x_offset());
    else if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        add(y_samples(*line), s.y_offset());
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        add(y_samples(*scatter), s.y_offset());
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
        add(bars->bar_heights(), s.y_offset());
    return out;
}

bool has_finite_value(const Series& s)
{
    if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
        return std::ranges::any_of(hist->raw_values(), [](float v) { return std::isfinite(v); });
    std::span<const float> x;
    std::span<const float> y;
    if (!samples_of(s, x, y))
        return false;
    const double y_off = s.y_offset();
    return std::ranges::any_of(
        y,
        [y_off](float v)
        { return std::isfinite(v) && std::isfinite(static_cast<double>(v) + y_off); });
}

float bar_width_for(std::span<const float> positions)
{
    std::vector<float> sorted;
    sorted.reserve(positions.size());
    for (float p : positions)
        if (std::isfinite(p))
            sorted.push_back(p);
    std::sort(sorted.begin(), sorted.end());
    float gap = std::numeric_limits<float>::infinity();
    for (size_t i = 1; i < sorted.size(); ++i)
    {
        const float d = sorted[i] - sorted[i - 1];
        if (d > 0.0f)
            gap = std::min(gap, d);
    }
    return std::isfinite(gap) ? BAR_FILL_FRACTION * gap : 1.0f;
}

std::string states_blocked_reason(const data::SampleView& values)
{
    if (detail::has_few_values(values, StateSeries::MAX_PLOTTED_STATES))
        return {};
    const bool any = [&]
    {
        for (size_t i = 0; i < values.size(); ++i)
            if (std::isfinite(values[i]))
                return true;
        return false;
    }();
    return any ? "More than " + std::to_string(StateSeries::MAX_PLOTTED_STATES)
                     + " different values, too many to plot as states"
               : "No finite values to draw";
}

namespace
{

// states_blocked_reason() of the last series asked for, which a menu does in every
// frame: few values have to be read to the end.
std::string cached_states_reason(const Series& s)
{
    struct Last
    {
        const Series* series  = nullptr;
        uint64_t      id      = 0;
        uint64_t      edition = 0;
        uint64_t      end     = 0;
        std::string   reason;
    };
    static thread_local Last last;
    const auto               place  = detail::StoredSamples::position(s);
    const data::SampleView   values = values_of(s);
    const uint64_t           end    = place.first + values.size();
    if (place.edition == 0 || last.series != &s || last.id != s.instance_id()
        || last.edition != place.edition || last.end != end)
        last = {&s, s.instance_id(), place.edition, end, states_blocked_reason(values)};
    return last.reason;
}

}   // namespace

std::string plot_as_blocked_reason(const Series& s, PlotKind kind)
{
    const auto from = plot_kind_of(s);
    if (!from)
        return s.is_reference_line() ? "Reference lines are always drawn as lines"
                                     : "Only line, scatter, bar and histogram series can change";
    if (*from == kind)
        return std::string("Already plotted as ") + plot_kind_name(kind);
    if (*from == PlotKind::Histogram)
        return "A histogram has no x values to plot against";
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        if (!std::ranges::all_of(states->state_names(),
                                 [](const std::string& name)
                                 { return detail::state_number(name).has_value(); }))
            return "The states are words, not numbers";
        if (states->point_count() == 0)
            return "The series has no data";
        return kind == PlotKind::Line ? "" : "Plot it as a line first";
    }
    if (kind == PlotKind::States)
        return cached_states_reason(s);
    std::span<const float> x;
    std::span<const float> y;
    samples_of(s, x, y);
    if (kind == PlotKind::Histogram)
    {
        if (!has_finite_value(s))
            return "No finite values to count";
        return {};
    }
    if (std::min(x.size(), y.size()) == 0)
        return "The series has no data";
    if (kind == PlotKind::Bar)
    {
        // Asked while a menu is drawn: a long series is not read to its end.
        const size_t n = finite_pairs(x, y, BAR_MAX_POINTS);
        if (n == 0)
            return "No finite values to draw";
        if (n > BAR_MAX_POINTS)
            return std::to_string(std::min(x.size(), y.size()))
                   + " samples are too many for one bar each (at most "
                   + std::to_string(BAR_MAX_POINTS) + "): use Histogram or Line";
    }
    return {};
}

std::optional<SeriesSnapshot> snapshot_as(const Series& s, PlotKind kind)
{
    if (!plot_as_blocked_reason(s, kind).empty())
        return std::nullopt;
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        const auto line = line_of_states(*states);
        if (!line)
            return std::nullopt;
        line->set_data_binding(s.data_binding());
        SeriesSnapshot as_line   = SeriesClipboard::snapshot(*line);
        as_line.auto_color_index = s.auto_color_index();
        as_line.color            = s.color();
        return as_line;
    }
    SeriesSnapshot snap = SeriesClipboard::snapshot(s);
    // Fields of the old type that mean nothing for the new one go back to
    // their defaults; label, colour, visibility, opacity and offsets stay.
    const SeriesSnapshot defaults;
    snap.fill           = defaults.fill;
    snap.gradient       = false;
    snap.bar_categories = {};
    if (kind == PlotKind::Bar || kind == PlotKind::Histogram)
        snap.file_binding.clear();   // they are not read from a file again
    if (kind != PlotKind::Line && kind != PlotKind::Scatter)
        snap.computed_from.clear();   // nor computed
    std::span<const float> x;
    std::span<const float> y;
    samples_of(s, x, y);
    const size_t n = std::min(x.size(), y.size());

    switch (kind)
    {
        case PlotKind::Line:
        case PlotKind::Scatter:
            snap.type =
                kind == PlotKind::Line ? SeriesSnapshot::Type::Line : SeriesSnapshot::Type::Scatter;
            for (auto* v : {&snap.x_data, &snap.y_data})
                v->resize(std::min(v->size(), n));
            for (auto* v : {&snap.x_doubles, &snap.y_doubles})
                v->resize(std::min(v->size(), n));
            if (kind == PlotKind::Line && snap.style.line_style == LineStyle::None)
                snap.style.line_style = LineStyle::Solid;
            break;
        case PlotKind::Bar:
        {
            // Bars grow from 0, so the y offset is folded into the heights
            // (the x offset stays: epoch-time positions keep their precision).
            snap.type = SeriesSnapshot::Type::Bar;
            snap.x_data.clear();
            snap.y_data.clear();
            snap.x_doubles.clear();
            snap.y_doubles.clear();
            const double y_off = s.y_offset();
            for (size_t i = 0; i < n; ++i)
            {
                const double h = static_cast<double>(y[i]) + y_off;
                if (!std::isfinite(x[i]) || !std::isfinite(h))
                    continue;
                snap.x_data.push_back(x[i]);
                snap.y_data.push_back(static_cast<float>(h));
            }
            snap.y_offset        = 0.0;
            snap.bar_width       = bar_width_for(snap.x_data);
            snap.bar_baseline    = 0.0f;
            snap.bar_orientation = BarOrientation::Vertical;
            break;
        }
        case PlotKind::Histogram:
        {
            // Values that are close together but far from zero stay relative to
            // an origin: floats would round them into a few steps.
            const std::vector<double> values = finite_values(s);
            const double              origin = detail::choose_data_origin(values);
            snap.type                        = SeriesSnapshot::Type::Histogram;
            snap.y_data                      = detail::to_float_offsets(values, origin);
            snap.x_data.clear();
            snap.x_doubles.clear();
            snap.y_doubles.clear();
            snap.x_offset        = origin;
            snap.time_shift      = 0.0;
            snap.y_offset        = 0.0;
            snap.hist_bins       = histogram_auto_bins(snap.y_data);
            snap.hist_cumulative = false;
            snap.hist_density    = false;
            break;
        }
        case PlotKind::States:
        {
            auto states = detail::number_states(values_of(s).first(n),
                                                s.y_offset(),
                                                StateSeries::MAX_PLOTTED_STATES);
            if (!states)
                return std::nullopt;
            snap.type = SeriesSnapshot::Type::States;
            snap.x_data.resize(std::min(snap.x_data.size(), n));
            snap.x_doubles.resize(std::min(snap.x_doubles.size(), n));
            snap.y_data.assign(states->indices.begin(), states->indices.end());
            snap.y_doubles.clear();
            snap.y_offset    = 0.0;
            snap.state_names = std::move(states->names);
            snap.state_slots.clear();
            break;
        }
    }
    return snap;
}

bool histogram_fits_on(const Axes& ax, const Series* ignore)
{
    for (const auto& sp : ax.series())
    {
        if (!sp || sp.get() == ignore)
            continue;
        if (!dynamic_cast<const HistogramSeries*>(sp.get()))
            return false;
    }
    return true;
}

bool figure_has_room_for_subplot(const Figure& fig)
{
    for (const auto& ab : fig.all_axes())
        if (ab)
            return false;   // add_subplot() refuses figures with 3D axes
    // A new subplot would join a shared x axis (time, for a column of
    // signals): the histogram's values axis must not.
    if (fig.share_x() != ShareAxes::None)
        return false;
    return fig.grid_rows() < HISTOGRAM_MAX_ROWS;
}

Axes* histogram_axes(Figure& fig, Axes* near, const Series* ignore)
{
    if (near && histogram_fits_on(*near, ignore))
        return near;
    if (!figure_has_room_for_subplot(fig))
        return nullptr;
    return add_subplot(fig, near, false);
}

void prepare_histogram_axes(Axes& ax, const std::string& values_label)
{
    ax.xaxis_datetime(false);
    ax.xlabel(values_label);
    ax.ylabel("Count");
    align_histograms(ax);
}

Series* convert_series_now(Axes&                                       ax,
                           Series&                                     s,
                           PlotKind                                    kind,
                           const std::function<void(SeriesSnapshot&)>& change)
{
    std::optional<size_t> at;
    for (size_t i = 0; i < ax.series().size(); ++i)
        if (ax.series()[i].get() == &s)
            at = i;
    if (!at)
        return nullptr;
    auto snap = snapshot_as(s, kind);
    if (!snap)
        return nullptr;
    if (change)
        change(*snap);
    Series* made = SeriesClipboard::paste_to(ax, *snap);
    if (!made)
        return nullptr;
    if (kind == PlotKind::Line || kind == PlotKind::Scatter || kind == PlotKind::States)
        made->set_data_binding(s.data_binding());
    made->set_node_id(s.node_id());   // the same node, drawn another way
    keep_samples(s);                  // an edit_structure()'s undo makes it again
    ax.move_series(ax.series().size() - 1, *at);
    ax.remove_series(*at + 1);
    return made;
}

Series* histogram_now(Figure& fig, Axes& ax, Series& s, const std::function<Axes*()>& open_figure)
{
    std::optional<size_t> at;
    for (size_t i = 0; i < ax.series().size(); ++i)
        if (ax.series()[i].get() == &s)
            at = i;
    const auto snap = at ? snapshot_as(s, PlotKind::Histogram) : std::nullopt;
    if (!snap)
        return nullptr;
    Axes* hax = histogram_axes(fig, &ax, &s);
    if (!hax && open_figure)
        hax = open_figure();
    if (!hax)
        return nullptr;
    const std::string label = s.label();
    const uint64_t    node  = s.node_id();
    keep_samples(s);   // an edit_structure()'s undo makes it again
    ax.remove_series(*at);
    const bool fresh = hax->series().empty();
    Series*    made  = SeriesClipboard::paste_to(*hax, *snap);
    if (made)
        made->set_node_id(node);
    if (fresh)
        prepare_histogram_axes(*hax, label);
    // A date/time x column may have turned the axes to dates since.
    hax->xaxis_datetime(false);
    // Overlaid histograms see through each other.
    size_t count = 0;
    for (const auto& sp : hax->series())
        if (dynamic_cast<const HistogramSeries*>(sp.get()))
            ++count;
    if (count > 1)
        for (auto& sp : hax->series_mut())
            if (auto* h = dynamic_cast<HistogramSeries*>(sp.get()))
                h->fill_alpha(0.5f);
    hax->auto_fit();
    return made;
}

// ─── Histograms as one undo step ────────────────────────────────────────────

namespace
{

// Add histograms to `ax` with undo; a fresh axes reads as a histogram.
std::vector<Series*> add_histograms(const series_ops::Host&     host,
                                    FigureId                    figure,
                                    Axes&                       ax,
                                    std::vector<SeriesSnapshot> snaps,
                                    const std::string&          values_label,
                                    const std::string&          description)
{
    const bool fresh = ax.series().empty();
    // Overlaid histograms see through each other.
    if (snaps.size() > 1 || !fresh)
        for (auto& snap : snaps)
            snap.fill.fill_alpha = 0.5f;
    std::vector<Series*> made;
    const auto           add = [&](StructureChange&)
    {
        made = series_ops::add_series(host, {figure, &ax}, snaps, description);
        if (!made.empty() && !fresh)
            align_histograms(ax);
    };
    Figure* const fig = host.figure ? host.figure(figure) : nullptr;
    if (!fig)
        return made;
    edit_structure(host.undo, *fig, description, add);
    if (!made.empty() && fresh)
    {
        prepare_histogram_axes(ax, values_label);
        ax.auto_fit();
    }
    return made;
}

// The figure a histogram was given because its own had no room.  The step
// holds IDs: the figure's FigureId and the histograms' node IDs.
struct HistogramFigure
{
    series_ops::Host      host;
    CloseFigureFn         close;
    FigureId              figure = INVALID_FIGURE_ID;
    std::vector<uint64_t> ours;    // the histograms' node IDs
    std::function<void()> again;   // undo closed the figure: opens it
};

// The 2D axes the histograms go into: the figure's first, else a new one.
Axes& histogram_axes(Figure& fig)
{
    return fig.axes().empty() || !fig.axes()[0] ? fig.subplot(1, 1, 1) : *fig.axes_mut()[0];
}

// The series step takes the histograms out; anything else keeps the figure
// open.
void undo_histogram_figure(HistogramFigure& st)
{
    Figure* f = st.host.figure ? st.host.figure(st.figure) : nullptr;
    if (!f || !st.close)
        return;
    bool others = false;
    f->for_each_axes(
        [&](AxesBase* ab)
        {
            for (const auto& sp : ab->series())
                others = others
                         || (sp
                             && std::find(st.ours.begin(), st.ours.end(), sp->node_id())
                                    == st.ours.end());
        });
    if (!others)
        st.again = st.close(st.figure);
}

// Fills the figure @p id opened for the histograms @p snaps and pushes the
// undo step (one): the figure's own (close on undo, open again on redo), then
// the series as an edit_structure() step.
std::vector<Series*> fill_histogram_figure(const std::shared_ptr<HistogramFigure>& st,
                                           FigureId                                id,
                                           const std::vector<SeriesSnapshot>&      snaps,
                                           const std::string&                      values_label,
                                           const std::string&                      description)
{
    std::vector<Series*> live;
    Figure*              fig = st->host.figure ? st->host.figure(id) : nullptr;
    if (!fig)
        return live;
    st->figure      = id;
    const auto fill = [&](StructureChange&)
    {
        Axes& ax = histogram_axes(*fig);
        for (const auto& snap : snaps)
            if (Series* made = SeriesClipboard::paste_to(ax, snap))
                live.push_back(made);
        if (live.empty())
            return;
        prepare_histogram_axes(ax, values_label);
        ax.auto_fit();
        // Before the series' step: redo opens the figure, then fills it.
        if (!st->host.undo)
            return;
        UndoAction step   = about_figure(id,
                                         {description,
                                          [st]() { undo_histogram_figure(*st); },
                                          [st]()
                                          {
                                            if (const auto again = std::exchange(st->again, {}))
                                                again();
                                        }});
        step.opens_figure = true;
        st->host.undo->push(std::move(step));
    };
    if (st->host.undo)
        st->host.undo->begin_group(description);
    // Named by the undo manager's hook (in a window, with its IDs).
    edit_structure(st->host.undo, *fig, description, fill);
    for (const Series* s : live)
        st->ours.push_back(s->node_id());
    if (st->host.undo)
        st->host.undo->end_group();
    return live;
}

}   // namespace

HistogramPlotResult plot_histograms(const series_ops::Host&     host,
                                    FigureId                    figure,
                                    Axes*                       near,
                                    std::vector<SeriesSnapshot> snaps,
                                    const std::string&          values_label,
                                    const OpenFigureFn&         open,
                                    const CloseFigureFn&        close,
                                    const std::string&          description)
{
    HistogramPlotResult out;
    Figure*             fig = host.figure ? host.figure(figure) : nullptr;
    if (!fig || snaps.empty())
        return out;
    if (near && series_ops::figure_owns_axes(*fig, near) && histogram_fits_on(*near))
    {
        out.made = add_histograms(host, figure, *near, std::move(snaps), values_label, description);
        if (!out.made.empty())
            out.place = HistogramPlace::SameAxes;
        return out;
    }
    if (figure_has_room_for_subplot(*fig))
    {
        // The subplot is part of the step: undo takes it away again.
        series_ops::fill_new_subplot(
            host,
            figure,
            near,
            description,
            [&](Axes& made)
            {
                out.made = add_histograms(host, figure, made, snaps, values_label, description);
                return !out.made.empty();
            });
        if (!out.made.empty())
            out.place = HistogramPlace::NewSubplot;
        return out;
    }
    if (!open)
        return out;
    if (snaps.size() > 1)
        for (auto& snap : snaps)
            snap.fill.fill_alpha = 0.5f;
    auto st   = std::make_shared<HistogramFigure>();
    st->host  = host;
    st->close = close;
    out.place = HistogramPlace::NewFigure;
    // The series made (empty until the figure exists): the callback's, not
    // the step's.
    auto made = std::make_shared<std::vector<Series*>>();
    open([st, made, snaps = std::move(snaps), values_label, description](FigureId id)
         { *made = fill_histogram_figure(st, id, snaps, values_label, description); });
    out.made = *made;
    return out;
}

// ─── A plot and the layout it made, as one undo step ────────────────────────

namespace
{

// The figures a plot opened.  The step holds their IDs, no pointers.
struct MadeFigures
{
    CloseFigureFn                      close;
    std::vector<FigureId>              figures;
    std::vector<std::function<void()>> again;   // undo closed them: opens them
};

void undo_made_figures(MadeFigures& m)
{
    for (const FigureId id : m.figures)
        if (auto again = m.close ? m.close(id) : nullptr)
            m.again.push_back(std::move(again));
}

void redo_made_figures(MadeFigures& m)
{
    for (const auto& again : std::exchange(m.again, {}))
        again();
}

}   // namespace

void plot_as_one_step(const series_ops::Host&      host,
                      const CloseFigureFn&         close,
                      const std::string&           description,
                      const std::function<void()>& plot)
{
    if (!plot)
        return;
    if (host.undo)
        host.undo->begin_group(description);

    // What the plot does to the figures open before it (series, subplots it
    // adds) is one step by node ID; the series it puts into a figure it
    // opens are that figure's own step (series_ops::AddedSeriesRecorder).
    std::vector<FigureId> before;
    std::vector<Figure*>  open_figs;
    if (host.figure_ids && host.figure)
        for (FigureId id : host.figure_ids())
            if (Figure* fig = host.figure(id))
            {
                before.push_back(id);
                open_figs.push_back(fig);
            }

    // A figure it opened closes on undo and opens again on redo, with its ID:
    // the steps made on it later find it.
    const auto push_made_figures = [&]()
    {
        if (!host.undo || !host.figure_ids || !host.figure)
            return;
        auto m   = std::make_shared<MadeFigures>();
        m->close = close;
        for (FigureId id : host.figure_ids())
        {
            Figure* fig = host.figure(id);
            if (!fig || std::find(before.begin(), before.end(), id) != before.end())
                continue;
            bool has_series = false;
            for (const auto& ax : fig->axes())
                has_series = has_series || (ax && !ax->series().empty());
            if (has_series)
                m->figures.push_back(id);
        }
        if (m->figures.empty())
            return;
        UndoAction step{description,
                        [m]() { undo_made_figures(*m); },
                        [m]() { redo_made_figures(*m); }};
        step.figures      = m->figures;
        step.opens_figure = true;
        host.undo->push(std::move(step));
    };
    edit_structure(host.undo,
                   open_figs,
                   description,
                   [&](StructureChange&)
                   {
                       const series_ops::AddedSeriesRecorder series_step(host, description);
                       plot();
                       // Before the series' step: undo takes the series out
                       // of the figure, then closes it.
                       push_made_figures();
                   });
    if (host.undo)
        host.undo->end_group();
}

PlotAsTargets resolve_plot_as_targets(const ui::SelectionContext& sel, Figure* figure, Axes* active)
{
    PlotAsTargets out;
    if (!figure)
        return out;
    auto owns = [figure](const Axes* ax)
    {
        if (!ax)
            return false;
        for (const auto& a : figure->axes())
            if (a.get() == ax)
                return true;
        return false;
    };
    auto lists = [](const Axes& ax, const Series* s)
    {
        for (const auto& sp : ax.series())
            if (sp.get() == s)
                return true;
        return false;
    };
    auto is_target = [](const Series* s)
    {
        const auto kind = plot_kind_of(*s);
        if (const auto* states = dynamic_cast<const StateSeries*>(s))
            return states->point_count() > 0;
        return kind && *kind != PlotKind::Histogram && has_finite_value(*s);
    };

    if (sel.type == ui::SelectionType::Series && sel.figure == figure)
    {
        for (const auto& e : sel.selected_series)
        {
            Axes*   ax = e.axes;
            Series* s  = e.series;
            if (!ax)
                ax = dynamic_cast<Axes*>(e.axes_base.get());
            // The owner is checked first: only a live axes may be read.
            if (!owns(ax) || !s || !lists(*ax, s) || !is_target(s))
                continue;
            out.targets.push_back({ax, s});
        }
        if (!out.targets.empty())
        {
            out.from_selection = true;
            return out;
        }
    }

    Axes* plot = nullptr;
    if (sel.type == ui::SelectionType::Axes && sel.figure == figure && owns(sel.axes))
        plot = sel.axes;
    else if (owns(active))
        plot = active;
    else
        for (const auto& ax : figure->axes())
            if (ax)
            {
                plot = ax.get();
                break;
            }
    if (!plot)
        return out;
    out.plot = plot;
    for (const auto& sp : plot->series())
        if (sp && sp->visible() && is_target(sp.get()))
            out.targets.push_back({plot, sp.get()});
    return out;
}

std::string describe_plot_as_targets(const PlotAsTargets& t)
{
    if (t.from_selection)
    {
        if (t.targets.size() == 1 && !t.targets[0].series->label().empty())
            return "Applies to: " + t.targets[0].series->label();
        return "Applies to: " + std::to_string(t.targets.size()) + " selected series";
    }
    if (t.targets.empty())
        return "Applies to: no line, scatter or bar series in current plot";
    if (t.needs_selection())
        return "Applies to: nothing selected - click a series first";
    if (!t.targets[0].series->label().empty())
        return "Applies to: " + t.targets[0].series->label() + " (the only series)";
    return "Applies to: the only series in current plot";
}

}   // namespace spectra
