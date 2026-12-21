#include "plot_kind.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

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

size_t finite_pairs(std::span<const float> x, std::span<const float> y)
{
    const size_t n     = std::min(x.size(), y.size());
    size_t       count = 0;
    for (size_t i = 0; i < n; ++i)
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

std::vector<float> finite_values(const Series& s)
{
    std::vector<float> out;
    if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        for (float v : hist->raw_values())
            if (std::isfinite(v))
                out.push_back(v);
        return out;
    }
    std::span<const float> x;
    std::span<const float> y;
    if (!samples_of(s, x, y))
        return out;
    const double y_off = s.y_offset();
    out.reserve(y.size());
    for (float v : y)
    {
        const double logical = static_cast<double>(v) + y_off;
        if (std::isfinite(v) && std::isfinite(logical))
            out.push_back(static_cast<float>(logical));
    }
    return out;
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
    std::span<const float> x;
    std::span<const float> y;
    samples_of(s, x, y);
    if (kind == PlotKind::Histogram)
    {
        if (finite_values(s).empty())
            return "No finite values to count";
        return {};
    }
    if (std::min(x.size(), y.size()) == 0)
        return "The series has no data";
    if (kind == PlotKind::Bar)
    {
        const size_t n = finite_pairs(x, y);
        if (n == 0)
            return "No finite values to draw";
        if (n > BAR_MAX_POINTS)
            return std::to_string(n) + " samples are too many for one bar each (at most "
                   + std::to_string(BAR_MAX_POINTS) + "): use Histogram or Line";
    }
    return {};
}

std::optional<SeriesSnapshot> snapshot_as(const Series& s, PlotKind kind)
{
    if (!plot_as_blocked_reason(s, kind).empty())
        return std::nullopt;
    SeriesSnapshot snap = SeriesClipboard::snapshot(s);
    // Fields of the old type that mean nothing for the new one go back to
    // their defaults; label, colour, visibility, opacity and offsets stay.
    const SeriesSnapshot defaults;
    snap.fill           = defaults.fill;
    snap.gradient       = false;
    snap.bar_categories = {};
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
            snap.x_data.assign(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(n));
            snap.y_data.assign(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(n));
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
            snap.type   = SeriesSnapshot::Type::Histogram;
            snap.y_data = finite_values(s);
            snap.x_data.clear();
            snap.x_offset        = 0.0;
            snap.y_offset        = 0.0;
            snap.hist_bins       = histogram_auto_bins(snap.y_data);
            snap.hist_cumulative = false;
            snap.hist_density    = false;
            break;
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
}

Series* convert_series_now(Axes& ax, Series& s, PlotKind kind)
{
    std::optional<size_t> at;
    for (size_t i = 0; i < ax.series().size(); ++i)
        if (ax.series()[i].get() == &s)
            at = i;
    if (!at)
        return nullptr;
    const auto snap = snapshot_as(s, kind);
    if (!snap)
        return nullptr;
    Series* made = SeriesClipboard::paste_to(ax, *snap);
    if (!made)
        return nullptr;
    if (kind == PlotKind::Line || kind == PlotKind::Scatter)
        made->set_data_binding(s.data_binding());
    made->set_node_id(s.node_id());   // the same node, drawn another way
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
    auto made = series_ops::add_series(host, {figure, &ax}, snaps, description);
    if (!made.empty() && fresh)
    {
        prepare_histogram_axes(ax, values_label);
        ax.auto_fit();
    }
    return made;
}

// The figure a histogram was given because its own had no room.
struct HistogramFigure
{
    series_ops::Host            host;
    OpenFigureFn                open;
    CloseFigureFn               close;
    std::vector<SeriesSnapshot> snaps;
    std::string                 values_label;
    std::string                 description;
    FigureId                    figure = INVALID_FIGURE_ID;
    Axes*                       axes   = nullptr;
    std::vector<Series*>        live;
    bool                        closed = false;
    bool                        pushed = false;
};

void paste_histograms(HistogramFigure& st, FigureId id, Axes& ax)
{
    st.live.clear();
    for (const auto& snap : st.snaps)
        if (Series* made = SeriesClipboard::paste_to(ax, snap))
            st.live.push_back(made);
    st.figure = id;
    st.axes   = &ax;
    st.closed = false;
}

void fill_histogram_figure(const std::shared_ptr<HistogramFigure>& st, FigureId id)
{
    Figure* fig = st->host.figure ? st->host.figure(id) : nullptr;
    if (!fig)
        return;
    Axes* ax =
        fig->axes().empty() || !fig->axes()[0] ? &fig->subplot(1, 1, 1) : fig->axes_mut()[0].get();
    paste_histograms(*st, id, *ax);
    if (st->live.empty())
        return;
    prepare_histogram_axes(*ax, st->values_label);
    ax->auto_fit();
    if (st->pushed || !st->host.undo)
        return;
    st->pushed = true;
    st->host.undo->push(UndoAction{
        st->description,
        [st]()
        {
            Figure* f = st->host.figure ? st->host.figure(st->figure) : nullptr;
            if (!f)
            {
                st->live.clear();
                st->closed = true;
                return;
            }
            // Ours go; the figure closes when nothing else was put in it.
            std::vector<std::pair<AxesBase*, Series*>> ours;
            bool                                       others = false;
            f->for_each_axes(
                [&](AxesBase* ab)
                {
                    for (const auto& sp : ab->series())
                    {
                        if (std::find(st->live.begin(), st->live.end(), sp.get()) != st->live.end())
                            ours.emplace_back(ab, sp.get());
                        else if (sp)
                            others = true;
                    }
                });
            if (!ours.empty())
            {
                st->snaps.clear();   // the latest look, for redo
                for (const auto& [ab, s] : ours)
                    st->snaps.push_back(SeriesClipboard::snapshot(*s));
            }
            for (const auto& [ab, s] : ours)
            {
                s->visible(false);
                if (st->host.remove)
                    st->host.remove(ab, s);
            }
            st->live.clear();
            st->closed = !others && static_cast<bool>(st->close);
            if (st->closed)
                st->close(st->figure);
        },
        [st]()
        {
            if (!st->closed)
            {
                Figure* f = st->host.figure ? st->host.figure(st->figure) : nullptr;
                if (f && series_ops::figure_owns_axes(*f, st->axes))
                {
                    paste_histograms(*st, st->figure, *st->axes);
                    st->axes->auto_fit();
                    return;
                }
            }
            if (st->open)
                st->open([st](FigureId id) { fill_histogram_figure(st, id); });
        }});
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
    auto st          = std::make_shared<HistogramFigure>();
    st->host         = host;
    st->open         = open;
    st->close        = close;
    st->snaps        = std::move(snaps);
    st->values_label = values_label;
    st->description  = description;
    if (st->snaps.size() > 1)
        for (auto& snap : st->snaps)
            snap.fill.fill_alpha = 0.5f;
    out.place = HistogramPlace::NewFigure;
    open([st](FigureId id) { fill_histogram_figure(st, id); });
    out.made = st->live;   // empty until the figure exists
    return out;
}

// ─── A plot and the layout it made, as one undo step ────────────────────────

namespace
{

// The 2D axes of every open figure, before a plot.
struct LayoutBefore
{
    std::vector<FigureId>                         figures;
    std::vector<std::pair<FigureId, const Axes*>> axes;
    std::vector<std::pair<FigureId, int>>         rows;
};

LayoutBefore capture_layout(const series_ops::Host& host)
{
    LayoutBefore out;
    if (!host.figure_ids || !host.figure)
        return out;
    for (FigureId id : host.figure_ids())
    {
        Figure* fig = host.figure(id);
        if (!fig)
            continue;
        out.figures.push_back(id);
        out.rows.emplace_back(id, fig->grid_rows());
        for (const auto& ax : fig->axes())
            if (ax)
                out.axes.emplace_back(id, ax.get());
    }
    return out;
}

// A subplot the plot added to a figure that was open before.
struct MadeSubplot
{
    FigureId              figure = INVALID_FIGURE_ID;
    Axes*                 axes   = nullptr;
    std::unique_ptr<Axes> held;   // while undone
    size_t                slot        = 0;
    int                   rows_before = 1;
    int                   rows        = 1;
    int                   cols        = 1;
};

// One subplot of a figure the plot opened, as it was when undo closed it.
struct MadeFigureCell
{
    int                         index = 0;
    std::string                 xlabel;
    std::string                 ylabel;
    std::vector<SeriesSnapshot> snaps;
};

struct MadeFigure
{
    FigureId                    figure = INVALID_FIGURE_ID;
    bool                        closed = false;
    int                         rows   = 1;
    int                         cols   = 1;
    std::vector<MadeFigureCell> cells;
    std::vector<Series*>        pasted;   // made by redo
};

struct MadeLayout
{
    series_ops::Host                         host;
    OpenFigureFn                             open;
    CloseFigureFn                            close;
    std::vector<MadeSubplot>                 subplots;
    std::vector<std::shared_ptr<MadeFigure>> figures;
};

void undo_made_layout(MadeLayout& m)
{
    // Runs before the series step's undo (it was pushed after it): a
    // detached subplot keeps its series, so redo needs only to put it back.
    for (auto it = m.subplots.rbegin(); it != m.subplots.rend(); ++it)
    {
        Figure* f = m.host.figure ? m.host.figure(it->figure) : nullptr;
        if (!f || it->held)
            continue;
        it->held = detach_subplot(*f, it->axes, it->slot, it->rows_before);
        if (it->held && m.host.axes_detached)
            m.host.axes_detached(it->held.get());
    }
    for (const auto& nf : m.figures)
    {
        Figure* f = m.host.figure ? m.host.figure(nf->figure) : nullptr;
        if (!f || nf->closed || !m.close)
            continue;
        nf->rows = f->grid_rows();
        nf->cols = f->grid_cols();
        nf->cells.clear();
        for (size_t i = 0; i < f->axes().size(); ++i)
        {
            Axes* ax = f->axes_mut()[i].get();
            if (!ax)
                continue;
            MadeFigureCell cell;
            cell.index  = static_cast<int>(i);
            cell.xlabel = ax->xlabel();
            cell.ylabel = ax->ylabel();
            for (const auto& sp : ax->series())
                if (sp && series_ops::can_snapshot(*sp))
                    cell.snaps.push_back(SeriesClipboard::snapshot(*sp));
            // Series a redo pasted are not the series step's to remove.
            for (Series* s : nf->pasted)
                if (series_ops::axes_owns_series(*ax, s) && m.host.remove)
                    m.host.remove(ax, s);
            nf->cells.push_back(std::move(cell));
        }
        nf->pasted.clear();
        m.close(nf->figure);
        nf->closed = true;
    }
}

void refill_made_figure(const std::shared_ptr<MadeFigure>& nf,
                        const series_ops::Host&            host,
                        FigureId                           id)
{
    Figure* f = host.figure ? host.figure(id) : nullptr;
    if (!f)
        return;
    nf->figure = id;
    nf->closed = false;
    nf->pasted.clear();
    for (const auto& cell : nf->cells)
    {
        if (cell.index >= nf->rows * nf->cols)
            continue;
        Axes& ax = f->subplot(nf->rows, nf->cols, cell.index + 1);
        ax.xlabel(cell.xlabel);
        ax.ylabel(cell.ylabel);
        for (const auto& snap : cell.snaps)
            if (Series* made = SeriesClipboard::paste_to(ax, snap))
                nf->pasted.push_back(made);
        ax.auto_fit();
    }
}

void redo_made_layout(MadeLayout& m)
{
    for (auto& sp : m.subplots)
    {
        Figure* f = m.host.figure ? m.host.figure(sp.figure) : nullptr;
        if (f && sp.held)
            reattach_subplot(*f, sp.held, sp.slot, sp.rows, sp.cols);
    }
    for (const auto& nf : m.figures)
        if (nf->closed && m.open)
            m.open([nf, host = m.host](FigureId id) { refill_made_figure(nf, host, id); });
}

}   // namespace

void plot_as_one_step(const series_ops::Host&      host,
                      const OpenFigureFn&          open,
                      const CloseFigureFn&         close,
                      const std::string&           description,
                      const std::function<void()>& plot)
{
    if (!plot)
        return;
    if (host.undo)
        host.undo->begin_group(description);
    const LayoutBefore before = capture_layout(host);
    {
        const series_ops::AddedSeriesRecorder series_step(host, description);
        plot();
    }

    auto m   = std::make_shared<MadeLayout>();
    m->host  = host;
    m->open  = open;
    m->close = close;
    if (host.figure_ids && host.figure)
        for (FigureId id : host.figure_ids())
        {
            Figure* fig = host.figure(id);
            if (!fig)
                continue;
            const bool was_open =
                std::find(before.figures.begin(), before.figures.end(), id) != before.figures.end();
            if (!was_open)
            {
                bool has_series = false;
                for (const auto& ax : fig->axes())
                    has_series = has_series || (ax && !ax->series().empty());
                if (has_series)
                {
                    auto nf    = std::make_shared<MadeFigure>();
                    nf->figure = id;
                    m->figures.push_back(std::move(nf));
                }
                continue;
            }
            int rows_before = fig->grid_rows();
            for (const auto& [fid, r] : before.rows)
                if (fid == id)
                    rows_before = r;
            for (size_t i = 0; i < fig->axes().size(); ++i)
            {
                Axes* ax = fig->axes_mut()[i].get();
                if (!ax
                    || std::find(before.axes.begin(),
                                 before.axes.end(),
                                 std::pair<FigureId, const Axes*>(id, ax))
                           != before.axes.end())
                    continue;
                MadeSubplot sp;
                sp.figure      = id;
                sp.axes        = ax;
                sp.slot        = i;
                sp.rows_before = rows_before;
                sp.rows        = fig->grid_rows();
                sp.cols        = fig->grid_cols();
                m->subplots.push_back(std::move(sp));
            }
        }
    if (host.undo && (!m->subplots.empty() || !m->figures.empty()))
        host.undo->push(UndoAction{description,
                                   [m]() { undo_made_layout(*m); },
                                   [m]() { redo_made_layout(*m); }});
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
        return kind && *kind != PlotKind::Histogram && !finite_values(*s).empty();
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
