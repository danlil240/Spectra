#include "figure_store.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/color.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <spectra/style.hpp>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "../core/color_slot.hpp"
#include "../core/series_columns.hpp"
#include "../core/stored_samples.hpp"
#include "../doc/doc_state.hpp"
#include "../ipc/annotation_state.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/figure_ops.hpp"
#include "../ipc/style_state.hpp"

namespace spectra::daemon
{

// The backend's state of a figure is a core Figure: every request below
// changes it in place, as the C++ API would.  Next to it the store keeps
// only what the Figure does not hold: the client numbering of its axes and
// series (creation order; the Figure orders series axes by axes), the type
// each series was created as and the series that are not built.  What the
// windows were sent is the observer's (WindowFeed).

namespace
{

// Bounds on what clients make (as the windows' figure builder had them).
constexpr int    MAX_GRID_DIM = 1024;
constexpr size_t MAX_AXES     = 1024;

// A plugin series' type name: "custom:" and the plugin's type.
constexpr std::string_view CUSTOM_PREFIX = "custom:";

// The plugin type of a "custom:<type>" name; empty for any other name.
std::string_view plugin_type_of(std::string_view type)
{
    return type.starts_with(CUSTOM_PREFIX) ? type.substr(CUSTOM_PREFIX.size()) : std::string_view{};
}

bool is_3d_type(const std::string& type)
{
    return type == "line3d" || type == "scatter3d" || type == "surface" || type == "mesh"
           || type == "shapes3d";
}

// The series a client's type name makes, empty and with its class's
// defaults; null for a name clients do not use.  The names are the
// document's series kinds (doc_state.fbs SeriesKind).
std::unique_ptr<Series> new_series_of_type(const std::string& type)
{
    if (type == "line")
        return std::make_unique<LineSeries>();
    if (type == "scatter")
        return std::make_unique<ScatterSeries>();
    if (type == "chunked_line")
        return std::make_unique<ChunkedLineSeries>();
    if (type == "shapes")
        return std::make_unique<ShapeSeries>();
    if (const std::string_view plugin = plugin_type_of(type); !plugin.empty())
        return std::make_unique<CustomSeries>(std::string(plugin));
    if (type == "line3d")
        return std::make_unique<LineSeries3D>();
    if (type == "scatter3d")
        return std::make_unique<ScatterSeries3D>();
    if (type == "surface")
        return std::make_unique<SurfaceSeries>();
    if (type == "mesh")
        return std::make_unique<MeshSeries>();
    if (type == "shapes3d")
        return std::make_unique<ShapeSeries3D>();
    if (type == "bar")
        return std::make_unique<BarSeries>();
    if (type == "histogram")
        return std::make_unique<HistogramSeries>();
    if (type == "band")
        return std::make_unique<BandSeries>();
    if (type == "stem")
        return std::make_unique<StemSeries>();
    if (type == "states")
        return std::make_unique<StateSeries>();
    if (type == "box")
        return std::make_unique<BoxPlotSeries>();
    if (type == "violin")
        return std::make_unique<ViolinSeries>();
    if (type == "image")
        return std::make_unique<ImageSeries>();
    if (type == "contour")
        return std::make_unique<ContourSeries>();
    return nullptr;
}

// A new series of @p type at the end of @p ax, set up as the axes'
// factories set theirs (Axes::add_series): the next palette slot (a twinx()
// twin and its host count together) and the axes' default line width and
// marker size.  Null when @p ax does not take the type (3D on 2D, ...).
Series* add_typed_series(AxesBase& ax, const std::string& type)
{
    auto* a2 = dynamic_cast<Axes*>(&ax);
    if (is_3d_type(type) != (a2 == nullptr))
        return nullptr;
    std::unique_ptr<Series> s = new_series_of_type(type);
    if (!s)
        return nullptr;
    s->set_auto_color_index(detail::next_color_slot(ax));
    if (auto* line = dynamic_cast<LineSeries*>(s.get()))
    {
        line->width(ax.default_line_width());
        line->marker_size(ax.default_line_marker_size());
    }
    else if (auto* sc = dynamic_cast<ScatterSeries*>(s.get()))
    {
        sc->marker_size(ax.default_marker_size());
        sc->size(ax.default_marker_size());   // scatter points are drawn at size()
    }
    else if (dynamic_cast<ChunkedLineSeries*>(s.get()))
        s->marker_size(ax.default_line_marker_size());
    return &ax.adopt_series(std::move(s));
}

// The current limits of an axes (2D or 3D).
bool limits_of(const AxesBase* ax, AxisLimits& x, AxisLimits& y, AxisLimits* z = nullptr)
{
    if (auto* a2 = dynamic_cast<const Axes*>(ax))
    {
        x = a2->x_limits();
        y = a2->y_limits();
        return true;
    }
    if (auto* a3 = dynamic_cast<const Axes3D*>(ax))
    {
        x = a3->x_limits();
        y = a3->y_limits();
        if (z)
            *z = a3->z_limits();
        return true;
    }
    return false;
}

template <size_t N, typename T>
std::array<std::vector<T>, N> deinterleave(const std::vector<double>& data)
{
    std::array<std::vector<T>, N> out;
    const size_t                  n = data.size() / N;
    for (auto& v : out)
        v.resize(n);
    for (size_t i = 0; i < n; ++i)
        for (size_t k = 0; k < N; ++k)
            out[k][i] = static_cast<T>(data[i * N + k]);
    return out;
}

using Stored = detail::StoredSamples;

Stored::Values doubles(const std::vector<double>& v)
{
    return {.floats = {}, .doubles = v};
}

ipc::DiffOp axes_op(ipc::DiffOp::Type type, uint64_t figure_id, uint32_t axes_index)
{
    ipc::DiffOp op;
    op.type       = type;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    return op;
}

ipc::DiffOp series_op(ipc::DiffOp::Type type, uint64_t figure_id, uint32_t series_index)
{
    ipc::DiffOp op;
    op.type         = type;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    return op;
}

}   // namespace

// --- Internal lookups (lock held) ---

FigureStore::FigureData* FigureStore::owned(uint64_t figure_id)
{
    auto it = figures_.find(figure_id);
    if (it == figures_.end() || it->second.from_app || !it->second.live)
        return nullptr;
    return &it->second;
}

AxesBase* FigureStore::axes_at(FigureData& fd, uint32_t index)
{
    return index < fd.axes.size() ? fd.axes[index] : nullptr;
}

Series* FigureStore::series_by_id(FigureData& fd, const SeriesSlot& slot)
{
    if (slot.id == 0)
        return nullptr;
    AxesBase* ax = axes_at(fd, slot.axes_index);
    if (!ax)
        return nullptr;
    for (auto& s : ax->series_mut())
        if (s && s->instance_id() == slot.id)
            return s.get();
    return nullptr;
}

Series* FigureStore::series_at(FigureData& fd, uint32_t index)
{
    return index < fd.series.size() ? series_by_id(fd, fd.series[index]) : nullptr;
}

int32_t FigureStore::axes_index_of(const FigureData& fd, const AxesBase* ax)
{
    for (size_t i = 0; i < fd.axes.size(); ++i)
        if (fd.axes[i] == ax)
            return static_cast<int32_t>(i);
    return -1;
}

Series* FigureStore::rebuild_with_samples(FigureData&              fd,
                                          SeriesSlot&              slot,
                                          std::span<const uint8_t> bytes)
{
    AxesBase* ax  = axes_at(fd, slot.axes_index);
    Series*   old = series_by_id(fd, slot);
    if (!ax || !old)
        return nullptr;
    // A new series of the same class with the old one's properties (series
    // and kind state, palette slot) and node ID, as a document builds it.
    const doc::fb::SeriesEntryT entry = doc::capture_series_entry(*old);
    std::unique_ptr<Series>     fresh = doc::new_document_series(entry);
    if (!fresh)
        return nullptr;
    // Built at the end of its axes (doc_state.hpp's order) ...
    auto&          v      = ax->series_mut();
    const auto     pos    = static_cast<size_t>(std::find_if(v.begin(),
                                                      v.end(),
                                                      [old](const std::unique_ptr<Series>& p)
                                                      { return p.get() == old; })
                                         - v.begin());
    const uint64_t old_id = old->instance_id();
    Series&        s      = ax->adopt_series(std::move(fresh));
    doc::apply_series_entry(entry, s);
    if (!doc::apply_samples(bytes, s))
    {
        ax->remove_series(v.size() - 1);
        return nullptr;
    }
    doc::apply_series_entry(entry, s);   // what the samples reset (finish_document())
    // ... it takes the old one's place ...
    std::swap(v[pos], v.back());
    ax->remove_series(v.size() - 1);
    slot.id = s.instance_id();
    // ... and in what the windows have: they get its samples, and no
    // structure change (same node ID, same type).
    if (observer_)
        observer_->series_replaced(fd.id, old_id, s.instance_id());
    return &s;
}

void FigureStore::note_samples(const FigureData& fd, const Series* s)
{
    if (observer_ && s)
        observer_->samples_replaced(fd.id, s->instance_id());
}

void FigureStore::note_reset(uint64_t figure_id)
{
    if (observer_)
        observer_->figure_reset(figure_id);
}

// The ops the requests above make (the backend's own: no client sends them
// as STATE_DIFF any more; windows change figures with REQ_APPLY_OPS).
bool FigureStore::apply(FigureData& fd, const ipc::DiffOp& op)
{
    using T      = ipc::DiffOp::Type;
    AxesBase* a  = op.axes_index < fd.axes.size() ? fd.axes[op.axes_index] : nullptr;
    auto*     a2 = dynamic_cast<Axes*>(a);
    auto*     a3 = dynamic_cast<Axes3D*>(a);

    switch (op.type)
    {
        case T::SET_FIGURE_STYLE:
            if (!style::find(op.str_val))
                return false;
            fd.live->apply_style(op.str_val);
            return true;
        case T::SET_AXIS_LIMITS:
            if (a2)
            {
                if (!a2->is_twin())   // a twin's x axis is its host's
                    a2->xlim(op.f1, op.f2);
                a2->ylim(op.f3, op.f4);
            }
            else if (a3)
            {
                a3->xlim(op.f1, op.f2);
                a3->ylim(op.f3, op.f4);
            }
            return a != nullptr;
        case T::SET_AXIS_ZLIMITS:
            if (a3)
                a3->zlim(op.f1, op.f2);
            return a3 != nullptr;
        case T::SET_GRID_VISIBLE:
            if (a2)
                a2->grid(op.bool_val);   // hides AxesBase::grid()
            else if (a)
                a->grid(op.bool_val);
            return a != nullptr;
        case T::CLEAR_ANNOTATIONS:
            if (a2)
                a2->clear_annotations();
            return a2 != nullptr;
        case T::SET_SERIES_COLOR_VALUES:
            if (op.series_index >= fd.series.size() || op.data.size() > ipc::MAX_COLOR_VALUES)
                return false;
            if (Series* s = series_at(fd, op.series_index))
            {
                ipc::apply_series_color_values(*s, op.data);
                note_samples(fd, s);   // colour values travel with the samples
            }
            return true;
        default:
            return false;
    }
}

// --- Figure lifecycle ---

uint64_t FigureStore::create_figure(const std::string& title, uint32_t width, uint32_t height)
{
    std::lock_guard lock(mu_);
    uint64_t        id = next_figure_id_++;
    FigureConfig    cfg;
    cfg.width  = width;
    cfg.height = height;
    FigureData fd;
    fd.id   = id;
    fd.live = std::make_unique<Figure>(cfg);
    fd.live->set_tab_title(title);
    figures_[id] = std::move(fd);
    figure_order_.push_back(id);
    note_reset(id);
    bump_revision();
    return id;
}

bool FigureStore::remove_figure(uint64_t figure_id)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    figures_.erase(it);
    std::erase_if(knobs_, [figure_id](const auto& k) { return k.figure_id == figure_id; });
    note_reset(figure_id);
    figure_order_.erase(std::remove(figure_order_.begin(), figure_order_.end(), figure_id),
                        figure_order_.end());
    bump_revision();
    return true;
}

// --- Axes management ---

void FigureStore::set_grid(uint64_t figure_id, int32_t rows, int32_t cols)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
        return;
    // Only grow — never shrink the grid
    Figure& fig = *fd->live;
    fig.set_grid(std::clamp(std::max<int32_t>(rows, fig.grid_rows()), 1, MAX_GRID_DIM),
                 std::clamp(std::max<int32_t>(cols, fig.grid_cols()), 1, MAX_GRID_DIM));
}

bool FigureStore::get_grid(uint64_t figure_id, int32_t& rows, int32_t& cols) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.live)
        return false;
    rows = it->second.live->grid_rows();
    cols = it->second.live->grid_cols();
    return true;
}

uint32_t FigureStore::add_axes(uint64_t figure_id, bool is_3d)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    return fd ? new_axes(*fd, is_3d, nullptr) : 0;
}

int32_t FigureStore::add_subplot(uint64_t figure_id,
                                 int32_t  rows,
                                 int32_t  cols,
                                 int32_t  index,
                                 bool     is_3d,
                                 bool*    created)
{
    if (created)
        *created = false;
    if (rows < 1 || cols < 1 || rows > MAX_GRID_DIM || cols > MAX_GRID_DIM || index < 1
        || index > rows * cols)
        return -1;
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
        return -1;
    Figure&    fig      = *fd->live;
    const bool own_grid = rows == fig.grid_rows() && cols == fig.grid_cols();
    fig.set_grid(std::max(rows, fig.grid_rows()), std::max(cols, fig.grid_cols()));
    const int slot = (index - 1) / cols * fig.grid_cols() + (index - 1) % cols;
    if (own_grid)
    {
        const auto      at = static_cast<size_t>(slot);
        const AxesBase* there =
            is_3d ? (at < fig.all_axes().size() ? fig.all_axes()[at].get() : nullptr)
                  : (at < fig.axes().size() ? fig.axes()[at].get() : nullptr);
        if (const int32_t i = there ? axes_index_of(*fd, there) : -1; i >= 0)
            return i;
    }
    if (created)
        *created = true;
    return static_cast<int32_t>(new_axes(*fd, is_3d, nullptr, slot));
}

uint32_t FigureStore::add_axes(uint64_t figure_id,
                               double   x_min,
                               double   x_max,
                               double   y_min,
                               double   y_max,
                               bool     is_3d)
{
    const double    limits[4] = {x_min, x_max, y_min, y_max};
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    return fd ? new_axes(*fd, is_3d, limits) : 0;
}

uint32_t FigureStore::new_axes(FigureData& fd, bool is_3d, const double* limits, int slot)
{
    if (fd.axes.size() >= MAX_AXES)
        return 0;
    Figure& fig = *fd.live;

    // The next grid slot: the first cell neither axes() nor all_axes() holds
    // (a window's Layout may have moved or removed axes, so the count of
    // fd->axes is not it; subplot() would return one that is there).  The
    // grid grows to fit; twinx() twins take no cell.
    auto taken = [&fig](size_t i)
    {
        return (i < fig.axes().size() && fig.axes()[i] != nullptr)
               || (i < fig.all_axes().size() && fig.all_axes()[i] != nullptr);
    };
    if (slot < 0 || taken(static_cast<size_t>(slot)))
    {
        slot = 0;
        while (taken(static_cast<size_t>(slot)))
            ++slot;
    }
    int       rows = std::max(1, fig.grid_rows());
    const int cols = std::max(1, fig.grid_cols());
    while (rows * cols < slot + 1)
        ++rows;
    // subplot() gives the axes the figure's plot style (its grid).
    AxesBase* ax = nullptr;
    if (is_3d)
    {
        auto& a3 = fig.subplot3d(rows, cols, slot + 1);
        if (limits)
        {
            a3.xlim(limits[0], limits[1]);
            a3.ylim(limits[2], limits[3]);
            a3.zlim(0.0, 1.0);
        }
        ax = &a3;
    }
    else
    {
        auto& a2 = fig.subplot(rows, cols, slot + 1);
        if (limits)
        {
            a2.xlim(limits[0], limits[1]);
            a2.ylim(limits[2], limits[3]);
        }
        ax = &a2;
    }
    fd.axes.push_back(ax);
    bump_revision();
    return static_cast<uint32_t>(fd.axes.size() - 1);
}

int32_t FigureStore::add_twin_axes(uint64_t figure_id, uint32_t host_index, bool* created)
{
    if (created)
        *created = false;
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
        return -1;
    auto* host = dynamic_cast<Axes*>(axes_at(*fd, host_index));
    if (!host)
        return -1;   // unknown or 3D
    // The twin of a twin is that twin (Axes::twinx()).
    if (host->is_twin())
        return static_cast<int32_t>(host_index);
    if (host->twin())
        return axes_index_of(*fd, host->twin());
    // twinx() takes the host's style and x axis; the twin's own y axis is
    // autoscaled, as a new axes.
    host->twinx();
    fd->axes.push_back(host->twin());
    bump_revision();
    if (created)
        *created = true;
    return static_cast<int32_t>(fd->axes.size() - 1);
}

ipc::DiffOp FigureStore::set_axis_limits(uint64_t figure_id,
                                         uint32_t axes_index,
                                         double   x_min,
                                         double   x_max,
                                         double   y_min,
                                         double   y_max)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_AXIS_LIMITS, figure_id, axes_index);
    op.f1              = x_min;
    op.f2              = x_max;
    op.f3              = y_min;
    op.f4              = y_max;
    if (FigureData* fd = owned(figure_id); fd && apply(*fd, op))
    {
        // A twin keeps its host's x limits.
        AxisLimits x, y;
        if (limits_of(fd->axes[axes_index], x, y))
        {
            op.f1 = x.min;
            op.f2 = x.max;
        }
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureStore::set_axis_zlimits(uint64_t figure_id,
                                          uint32_t axes_index,
                                          double   z_min,
                                          double   z_max)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_AXIS_ZLIMITS, figure_id, axes_index);
    op.f1              = z_min;
    op.f2              = z_max;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

// --- Topic-fed axes ---

void FigureStore::set_follow_data(uint64_t figure_id, uint32_t axes_index, bool follow)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
        return;
    auto&      list  = fd->follow_axes;
    const auto found = std::find(list.begin(), list.end(), axes_index);
    if (follow && found == list.end())
        list.push_back(axes_index);
    else if (!follow && found != list.end())
        list.erase(found);
}

bool FigureStore::follows_data(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    const auto& list = it->second.follow_axes;
    return std::find(list.begin(), list.end(), axes_index) != list.end();
}

std::vector<ipc::DiffOp> FigureStore::fit_followed_axes(uint64_t figure_id, uint32_t axes_index)
{
    struct Range
    {
        double lo  = std::numeric_limits<double>::infinity();
        double hi  = -std::numeric_limits<double>::infinity();
        bool   any = false;
        void   add(double v)
        {
            if (!std::isfinite(v))
                return;
            lo  = std::min(lo, v);
            hi  = std::max(hi, v);
            any = true;
        }
        std::pair<double, double> padded() const
        {
            const double pad = hi > lo ? (hi - lo) * 0.05 : 0.5;
            return {lo - pad, hi + pad};
        }
    };
    Range      rx, ry, rz;
    bool       is_3d = false;
    AxisLimits cx, cy, cz;
    // Whether the axes has its limits set: an autoscaled one may show the
    // fit already, but only explicit limits reach the clients' documents.
    bool pinned_xy = false, pinned_z = false;
    {
        std::lock_guard lock(mu_);
        FigureData*     fd = owned(figure_id);
        AxesBase*       ax = fd ? axes_at(*fd, axes_index) : nullptr;
        if (!ax)
            return {};
        const auto& list = fd->follow_axes;
        if (std::find(list.begin(), list.end(), axes_index) == list.end())
            return {};
        limits_of(ax, cx, cy, &cz);
        if (auto* a3 = dynamic_cast<Axes3D*>(ax))
        {
            is_3d     = true;
            pinned_xy = a3->explicit_xlim() && a3->explicit_ylim();
            pinned_z  = a3->explicit_zlim().has_value();
        }
        else if (auto* a2 = dynamic_cast<Axes*>(ax))
        {
            // Limits would pause the window of an axes linked to it.
            if (a2->has_presented_buffer())
                return {};
            pinned_xy = a2->explicit_xlim() && a2->explicit_ylim();
        }
        // Only point series: bars, surfaces and the like are not fed by topics.
        // A 2D one keeps its extent up to date, so its points are not read again.
        auto add2 = [&](const Series& s, const detail::SeriesColumns& columns)
        {
            if (const auto b = columns.x_bounds(s.x_offset()); b.has)
            {
                rx.add(s.x_offset() + b.min);
                rx.add(s.x_offset() + b.max);
            }
            if (const auto b = columns.y_bounds(s.y_offset()); b.has)
            {
                ry.add(s.y_offset() + b.min);
                ry.add(s.y_offset() + b.max);
            }
        };
        auto add3 = [&](const SampleChunk& xs, const SampleChunk& ys, const SampleChunk& zs)
        {
            const size_t n = std::min({xs.size(), ys.size(), zs.size()});
            for (size_t i = 0; i < n; ++i)
            {
                rx.add(xs[i]);
                ry.add(ys[i]);
                rz.add(zs[i]);
            }
        };
        for (const auto& p : ax->series())
        {
            if (auto* line = dynamic_cast<const LineSeries*>(p.get()))
                add2(*line, line->columns());
            else if (auto* sc = dynamic_cast<const ScatterSeries*>(p.get()))
                add2(*sc, sc->columns());
            else if (auto* l3 = dynamic_cast<const LineSeries3D*>(p.get()))
                add3(l3->x_samples(), l3->y_samples(), l3->z_samples());
            else if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(p.get()))
                add3(s3->x_samples(), s3->y_samples(), s3->z_samples());
        }
    }
    if (!rx.any || !ry.any)
        return {};
    std::vector<ipc::DiffOp> ops;
    const auto [x0, x1] = rx.padded();
    const auto [y0, y1] = ry.padded();
    if (!pinned_xy || x0 != cx.min || x1 != cx.max || y0 != cy.min || y1 != cy.max)
        ops.push_back(set_axis_limits(figure_id, axes_index, x0, x1, y0, y1));
    if (is_3d && rz.any)
    {
        const auto [z0, z1] = rz.padded();
        if (!pinned_z || z0 != cz.min || z1 != cz.max)
            ops.push_back(set_axis_zlimits(figure_id, axes_index, z0, z1));
    }
    return ops;
}

// --- Live time window of topic plots ---

LiveView FigureStore::start_live_window(uint64_t          figure_id,
                                        uint32_t          axes_index,
                                        float             seconds,
                                        const TopicShape& topic)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax)
        return LiveView::AllData;
    // Limits that only fitted the data so far are not the plot's own.
    TopicShape shape = topic;
    if (std::find(fd->follow_axes.begin(), fd->follow_axes.end(), axes_index)
        != fd->follow_axes.end())
        shape.y.reset();
    const LiveView view = start_live_view(*ax, seconds, shape);
    if (view != LiveView::AllData)
        std::erase(fd->follow_axes, axes_index);
    if (view == LiveView::Started)
    {
        // The window is that of every axes sharing x: those that fitted their
        // data follow it too.
        for (Axes* m : ax->shared_x_axes())
        {
            const int32_t index = axes_index_of(*fd, m);
            if (index >= 0 && std::erase(fd->follow_axes, static_cast<uint32_t>(index)) > 0)
                m->clear_ylim();
        }
        bump_revision();
    }
    return view;
}

void FigureStore::end_live_window(uint64_t figure_id, uint32_t axes_index)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax || !ax->has_presented_buffer())
        return;
    ax->presented_buffer(0.0f);
    if (std::find(fd->follow_axes.begin(), fd->follow_axes.end(), axes_index)
        == fd->follow_axes.end())
        fd->follow_axes.push_back(axes_index);
    bump_revision();
}

std::vector<uint32_t> FigureStore::axes_sharing_x(uint64_t figure_id, uint32_t axes_index)
{
    std::lock_guard       lock(mu_);
    std::vector<uint32_t> out{axes_index};
    FigureData*           fd = owned(figure_id);
    if (auto* ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr)
        for (const Axes* m : ax->shared_x_axes())
            if (const int32_t i = axes_index_of(*fd, m); i >= 0)
                out.push_back(static_cast<uint32_t>(i));
    return out;
}

bool FigureStore::start_date_axis(uint64_t figure_id, uint32_t axes_index, double first_x)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax || !daemon::start_date_axis(*fd->live, *ax, first_x))
        return false;
    bump_revision();
    return true;
}

bool FigureStore::keep_newest_in_view(uint64_t figure_id, uint32_t axes_index, double newest_x)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax || !daemon::keep_newest_in_view(*ax, newest_x))
        return false;
    bump_revision();
    return true;
}

void FigureStore::set_series_data_binding(uint64_t           figure_id,
                                          uint32_t           series_index,
                                          const std::string& uri)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (Series* s = fd ? series_at(*fd, series_index) : nullptr)
    {
        s->set_data_binding(uri);
        bump_revision();
    }
}

std::string FigureStore::series_data_binding(uint64_t figure_id, uint32_t series_index)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    const Series*   s  = fd ? series_at(*fd, series_index) : nullptr;
    return s ? s->data_binding() : std::string();
}

bool FigureStore::set_figure_style(uint64_t figure_id, const std::string& name, ipc::DiffOp* op_out)
{
    std::lock_guard   lock(mu_);
    FigureData*       fd = owned(figure_id);
    const ipc::DiffOp op = ipc::make_figure_style_op(figure_id, name);
    if (!fd || !apply(*fd, op))
        return false;
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

// --- Axes properties ---

ipc::DiffOp FigureStore::set_grid_visible(uint64_t figure_id, uint32_t axes_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_GRID_VISIBLE, figure_id, axes_index);
    op.bool_val        = visible;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

// --- Text annotations (2D axes) ---

bool FigureStore::add_annotation(uint64_t                  figure_id,
                                 uint32_t                  axes_index,
                                 std::span<const uint16_t> props,
                                 std::span<const uint8_t>  state,
                                 std::string*              why)
{
    std::lock_guard lock(mu_);
    auto            fail = [why](std::string reason)
    {
        if (why)
            *why = std::move(reason);
        return false;
    };
    FigureData* fd = owned(figure_id);
    if (!fd)
        return fail(figures_.count(figure_id) ? "Figure " + std::to_string(figure_id)
                                                    + " is drawn by the app that owns it; "
                                                      "other clients cannot change it"
                                              : "Figure not found");
    auto* ax = dynamic_cast<Axes*>(axes_at(*fd, axes_index));
    if (!ax)
        return fail("Figure " + std::to_string(figure_id) + " has no 2D axes "
                    + std::to_string(axes_index));
    // Applied to a scratch annotation first, so a change that does not apply
    // adds nothing.
    TextAnnotation scratch(0.0f, 0.0f, "");
    if (!doc::set_properties(scratch, props, state))
        return fail("The state does not verify, or a property ID is not an annotation's");
    doc::set_properties(ax->text(0.0f, 0.0f, ""), props, state);
    bump_revision();
    return true;
}

bool FigureStore::clear_annotations(uint64_t figure_id, uint32_t axes_index, ipc::DiffOp* op_out)
{
    std::lock_guard   lock(mu_);
    FigureData*       fd = owned(figure_id);
    const ipc::DiffOp op = ipc::make_annotation_op(ipc::DiffOp::Type::CLEAR_ANNOTATIONS,
                                                   figure_id,
                                                   axes_index,
                                                   0,
                                                   nullptr);
    if (!fd || !apply(*fd, op))
        return false;
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

size_t FigureStore::annotation_count(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return 0;
    auto* ax = dynamic_cast<const Axes*>(it->second.axes[axes_index]);
    return ax ? ax->annotations().size() : 0;
}

bool FigureStore::has_axes(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && axes_index < it->second.axes.size()
           && it->second.axes[axes_index] != nullptr;
}

bool FigureStore::set_properties(uint64_t                  figure_id,
                                 ipc::PropertyNode         node,
                                 uint32_t                  index,
                                 uint32_t                  annotation,
                                 std::span<const uint16_t> props,
                                 std::span<const uint8_t>  state,
                                 std::string*              why)
{
    std::lock_guard lock(mu_);
    auto            fail = [why](std::string reason)
    {
        if (why)
            *why = std::move(reason);
        return false;
    };
    FigureData* fd = owned(figure_id);
    if (!fd)
        return fail(figures_.count(figure_id) ? "Figure " + std::to_string(figure_id)
                                                    + " is drawn by the app that owns it; "
                                                      "other clients cannot change it"
                                              : "Figure not found");
    const std::string bad_state =
        "The state does not verify, a limit is not finite, or a property ID is not one of the "
        "node's";
    auto has = [&](auto prop)
    { return std::find(props.begin(), props.end(), static_cast<uint16_t>(prop)) != props.end(); };

    switch (node)
    {
        case ipc::PropertyNode::Figure:
            if (!doc::set_properties(*fd->live, props, state))
                return fail(bad_state);
            break;
        case ipc::PropertyNode::Axes:
        case ipc::PropertyNode::Annotation:
        {
            AxesBase* ax = axes_at(*fd, index);
            if (!ax)
                return fail("Figure " + std::to_string(figure_id) + " has no axes "
                            + std::to_string(index));
            auto* a2 = dynamic_cast<Axes*>(ax);
            auto* a3 = dynamic_cast<Axes3D*>(ax);
            bool  ok = false;
            if (node == ipc::PropertyNode::Annotation)
            {
                if (!a2 || annotation >= a2->annotations().size())
                    return fail("Axes " + std::to_string(index) + " has no annotation "
                                + std::to_string(annotation));
                ok = doc::set_properties(*a2->annotations()[annotation], props, state);
            }
            else
                ok = a3 ? doc::set_properties(*a3, props, state)
                        : a2 && doc::set_properties(*a2, props, state);
            if (!ok)
                return fail(bad_state);
            // Limits or a live window a client sets stop a topic-fed axes from
            // being fitted to its data.
            const bool limits =
                node == ipc::PropertyNode::Axes
                && (a3 ? has(doc::Axes3DProp::XLimits) || has(doc::Axes3DProp::YLimits)
                             || has(doc::Axes3DProp::ZLimits)
                       : has(doc::AxesProp::XLimits) || has(doc::AxesProp::YLimits)
                             || has(doc::AxesProp::LiveWindow));
            if (limits)
                fd->follow_axes.erase(
                    std::remove(fd->follow_axes.begin(), fd->follow_axes.end(), index),
                    fd->follow_axes.end());
            break;
        }
        case ipc::PropertyNode::Series:
        case ipc::PropertyNode::SeriesKind:
        {
            if (index >= fd->series.size())
                return fail("Figure " + std::to_string(figure_id) + " has no series "
                            + std::to_string(index));
            SeriesSlot& slot = fd->series[index];
            Series*     s    = series_by_id(*fd, slot);
            if (!s)
            {
                // The store keeps the name.
                const auto st = doc::decode<doc::fb::SeriesStateT>(state);
                const bool label_only =
                    node == ipc::PropertyNode::Series
                    && std::all_of(props.begin(),
                                   props.end(),
                                   [](uint16_t p)
                                   { return p == static_cast<uint16_t>(doc::SeriesProp::Label); });
                if (label_only && !props.empty() && st)
                {
                    slot.name = st->label;
                    bump_revision();
                    return true;
                }
                return fail("Series " + std::to_string(index) + " is not drawn: a " + slot.type
                            + " series on an axes of the other dimension");
            }
            if (node == ipc::PropertyNode::SeriesKind)
            {
                // A contour's extent replaces its node coordinates, which are
                // samples: the windows get them again.
                const auto* contour = dynamic_cast<const ContourSeries*>(s);
                const bool  coords  = contour && contour->explicit_coordinates();
                if (!doc::set_kind_properties(*s, props, state))
                    return fail(bad_state);
                if (coords && !contour->explicit_coordinates())
                    note_samples(*fd, s);
                break;
            }
            if (!doc::set_properties(*s, props, state))
                return fail(bad_state);
            if (has(doc::SeriesProp::Label))
                slot.name = s->label();
            break;
        }
    }
    bump_revision();
    return true;
}

// --- Series management ---

std::string FigureStore::series_kind(const Series& s)
{
    // A chunked line is a line to clients.
    if (dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ChunkedLineSeries*>(&s))
        return "line";
    if (dynamic_cast<const ScatterSeries*>(&s))
        return "scatter";
    if (dynamic_cast<const BoxPlotSeries*>(&s))
        return "box";
    if (dynamic_cast<const ViolinSeries*>(&s))
        return "violin";
    if (dynamic_cast<const HistogramSeries*>(&s))
        return "histogram";
    if (dynamic_cast<const BarSeries*>(&s))
        return "bar";
    if (dynamic_cast<const BandSeries*>(&s))
        return "band";
    if (dynamic_cast<const StemSeries*>(&s))
        return "stem";
    if (dynamic_cast<const StateSeries*>(&s))
        return "states";
    if (dynamic_cast<const LineSeries3D*>(&s))
        return "line3d";
    if (dynamic_cast<const ScatterSeries3D*>(&s))
        return "scatter3d";
    if (dynamic_cast<const SurfaceSeries*>(&s))
        return "surface";
    if (dynamic_cast<const ImageSeries*>(&s))
        return "image";
    if (dynamic_cast<const ContourSeries*>(&s))
        return "contour";
    if (dynamic_cast<const ShapeSeries*>(&s))
        return "shapes";
    if (dynamic_cast<const ShapeSeries3D*>(&s))
        return "shapes3d";
    if (dynamic_cast<const MeshSeries*>(&s))
        return "mesh";
    if (const auto* custom = dynamic_cast<const CustomSeries*>(&s))
        return std::string(CUSTOM_PREFIX) + custom->type_name();
    return "";
}

FigureStore::SeriesSlot FigureStore::slot_for_window_series(const Series& s)
{
    SeriesSlot slot;
    slot.type = series_kind(s);
    slot.name = s.label();
    return slot;
}

uint32_t FigureStore::add_series(uint64_t           figure_id,
                                 const std::string& name,
                                 const std::string& type)
{
    uint32_t index = 0;
    add_series_with_diff(figure_id, name, type, 0, index);
    return index;
}

ipc::DiffOp FigureStore::add_series_with_diff(uint64_t           figure_id,
                                              const std::string& name,
                                              const std::string& type,
                                              uint32_t           axes_index,
                                              uint32_t&          out_index)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
    {
        out_index = 0;
        return {};
    }
    SeriesSlot slot;
    slot.axes_index = axes_index;
    slot.type       = type;
    slot.name       = name;
    // Built at once, of its type, with no samples.  One whose dimensionality
    // does not match its axes (or with no such axes) is not built, as in the
    // windows.
    if (AxesBase* ax = axes_at(*fd, axes_index))
    {
        if (Series* s = add_typed_series(*ax, type))
        {
            if (!name.empty())
                s->label(name);
            slot.id = s->instance_id();
        }
    }
    fd->series.push_back(std::move(slot));
    out_index = static_cast<uint32_t>(fd->series.size() - 1);
    bump_revision();

    auto op       = series_op(ipc::DiffOp::Type::ADD_SERIES, figure_id, out_index);
    op.axes_index = axes_index;
    op.str_val    = type;
    return op;
}

bool FigureStore::set_series_color_values(uint64_t           figure_id,
                                          uint32_t           series_index,
                                          std::vector<float> values,
                                          ipc::DiffOp*       op_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || series_index >= fd->series.size())
        return false;
    auto op = series_op(ipc::DiffOp::Type::SET_SERIES_COLOR_VALUES, figure_id, series_index);
    op.data = std::move(values);
    apply(*fd, op);
    bump_revision();
    if (op_out)
        *op_out = std::move(op);
    return true;
}

ipc::DiffOp FigureStore::remove_series(uint64_t figure_id, uint32_t series_index, bool* removed_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd      = owned(figure_id);
    const bool      removed = fd && series_index < fd->series.size();
    if (removed_out)
        *removed_out = removed;
    if (removed)
    {
        if (Series* s = series_at(*fd, series_index))
        {
            AxesBase*  ax = axes_at(*fd, fd->series[series_index].axes_index);
            auto&      v  = ax->series_mut();
            const auto pos =
                std::find_if(v.begin(),
                             v.end(),
                             [s](const std::unique_ptr<Series>& p) { return p.get() == s; });
            ax->remove_series(static_cast<size_t>(pos - v.begin()));
        }
        fd->series.erase(fd->series.begin() + series_index);
        bump_revision();
    }
    return series_op(ipc::DiffOp::Type::REMOVE_SERIES, figure_id, series_index);
}

bool FigureStore::set_series_samples(uint64_t                 figure_id,
                                     uint32_t                 series_index,
                                     std::span<const uint8_t> bytes,
                                     std::string*             why,
                                     int*                     code)
{
    std::lock_guard lock(mu_);
    auto            fail = [why, code](int status, std::string reason)
    {
        if (why)
            *why = std::move(reason);
        if (code)
            *code = status;
        return false;
    };
    FigureData* fd = owned(figure_id);
    if (!fd)
        return figures_.count(figure_id)
                   ? fail(403,
                          "Figure " + std::to_string(figure_id)
                              + " is drawn by the app that owns it; other clients cannot change it")
                   : fail(404, "Figure not found");
    if (series_index >= fd->series.size() || fd->series[series_index].removed)
        return fail(404,
                    "Figure " + std::to_string(figure_id) + " has no series "
                        + std::to_string(series_index));
    if (!doc::client_samples_ok(bytes))
        return fail(400,
                    "The samples are not a SeriesData buffer of some type, or their x, y "
                    "(and z) differ in length");
    SeriesSlot& slot = fd->series[series_index];
    Series*     s    = series_by_id(*fd, slot);
    if (!s)
        return true;   // a series no window builds: nothing to give them
    // A box plot or violin takes its data once: with data it is built again.
    if (!doc::apply_samples(bytes, *s))
    {
        const bool once = dynamic_cast<BoxPlotSeries*>(s) || dynamic_cast<ViolinSeries*>(s);
        if (!once || !(s = rebuild_with_samples(*fd, slot, bytes)))
            return fail(
                400,
                "The samples are not for a " + slot.type + " series, or their sizes disagree");
    }
    note_samples(*fd, s);
    bump_revision();
    return true;
}

ipc::DiffOp FigureStore::set_series_points(uint64_t                   figure_id,
                                           uint32_t                   series_index,
                                           const std::vector<double>& data)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_DATA, figure_id, series_index);
    FigureData*     fd = owned(figure_id);
    Series*         s  = fd ? series_at(*fd, series_index) : nullptr;
    if (!s)
        return op;
    op.axes_index = fd->series[series_index].axes_index;
    if (auto* line = dynamic_cast<LineSeries*>(s))
    {
        const auto [xs, ys] = deinterleave<2, double>(data);
        Stored::set(*line, doubles(xs), doubles(ys));
    }
    else if (auto* sc = dynamic_cast<ScatterSeries*>(s))
    {
        const auto [xs, ys] = deinterleave<2, double>(data);
        Stored::set(*sc, doubles(xs), doubles(ys));
    }
    else if (auto* l3 = dynamic_cast<LineSeries3D*>(s))
    {
        auto [xs, ys, zs] = deinterleave<3, double>(data);
        l3->set_x(xs).set_y(ys).set_z(zs);
    }
    else if (auto* s3 = dynamic_cast<ScatterSeries3D*>(s))
    {
        auto [xs, ys, zs] = deinterleave<3, double>(data);
        s3->set_x(xs).set_y(ys).set_z(zs);
    }
    else
        return op;
    s->x_offset(s->time_shift());
    s->y_offset(0.0);
    note_samples(*fd, s);
    bump_revision();
    return op;
}

ipc::DiffOp FigureStore::append_series_data(uint64_t                   figure_id,
                                            uint32_t                   series_index,
                                            const std::vector<double>& data,
                                            size_t                     max_points)
{
    std::lock_guard lock(mu_);
    // The windows get the appended points only (WindowFeed::window_updates()).
    auto op = series_op(ipc::DiffOp::Type::APPEND_SERIES_DATA, figure_id, series_index);
    op.data.assign(data.begin(), data.end());
    op.f3          = static_cast<double>(max_points);
    FigureData* fd = owned(figure_id);
    Series*     s  = fd ? series_at(*fd, series_index) : nullptr;
    if (!s)
    {
        bump_revision();
        return op;
    }
    op.axes_index    = fd->series[series_index].axes_index;
    const auto keep  = static_cast<uint32_t>(max_points);
    auto*      line  = dynamic_cast<LineSeries*>(s);
    auto*      sc    = dynamic_cast<ScatterSeries*>(s);
    auto*      l3    = dynamic_cast<LineSeries3D*>(s);
    auto*      s3    = dynamic_cast<ScatterSeries3D*>(s);
    size_t     added = 0;
    if ((line || sc) && data.size() % 2 == 0)
    {
        const auto [xs, ys] = deinterleave<2, double>(data);
        if (line)
            Stored::append(*line, doubles(xs), doubles(ys));
        else
            Stored::append(*sc, doubles(xs), doubles(ys));
        added = data.size() / 2;
    }
    else if ((l3 || s3) && data.size() % 3 == 0)
    {
        for (size_t i = 0; i + 2 < data.size(); i += 3)
        {
            if (l3)
                l3->append(data[i], data[i + 1], data[i + 2]);
            else
                s3->append(data[i], data[i + 1], data[i + 2]);
        }
        added = data.size() / 3;
    }
    if (added > 0)
    {
        if (keep > 0)
            s->trim_to_max_points(keep);
        if (observer_)
            observer_->points_appended(fd->id, s->instance_id(), added, keep);
    }
    op.f1 = s->x_offset();
    op.f2 = s->y_offset();
    op.f4 = static_cast<double>(line ? line->point_count()
                                : sc ? sc->point_count()
                                : l3 ? l3->x_data().size()
                                : s3 ? s3->x_data().size()
                                     : 0);
    bump_revision();
    return op;
}

void FigureStore::set_live_fps(uint64_t figure_id, float fps)
{
    std::lock_guard lock(mu_);
    if (auto it = figures_.find(figure_id); it != figures_.end())
        it->second.live_fps = fps;
}

bool FigureStore::add_knob(const ipc::SnapshotKnobState& knob)
{
    std::lock_guard lock(mu_);
    for (const auto& k : knobs_)
    {
        if (k.figure_id == knob.figure_id && k.name == knob.name)
            return false;
    }
    knobs_.push_back(knob);
    bump_revision();
    return true;
}

// --- Load snapshot (app → backend push) ---

std::vector<uint64_t> FigureStore::load_snapshot(const ipc::StateSnapshotPayload& snap)
{
    std::lock_guard lock(mu_);
    for (const auto& knob : snap.knobs)
    {
        const auto known = std::find_if(
            knobs_.begin(),
            knobs_.end(),
            [&](const auto& k) { return k.figure_id == knob.figure_id && k.name == knob.name; });
        if (known != knobs_.end())
            *known = knob;
        else
            knobs_.push_back(knob);
    }

    std::vector<uint64_t> ids;
    for (const auto& fig : snap.figures)
    {
        uint64_t id = fig.figure_id;
        if (id == 0 || figures_.contains(id))
            id = next_figure_id_++;
        else if (id >= next_figure_id_)
            next_figure_id_ = id + 1;

        // An empty figure: the app's document (attach_document()) fills it.
        FigureData fd;
        fd.id           = id;
        fd.live_fps     = fig.live_fps;
        fd.window_group = fig.window_group;
        fd.live         = std::make_unique<Figure>(FigureConfig{});
        fd.live->set_tab_title(fig.title);
        figures_[id] = std::move(fd);
        figure_order_.push_back(id);
        note_reset(id);
        ids.push_back(id);
    }
    bump_revision();
    return ids;
}

// --- Snapshot ---

ipc::StateSnapshotPayload FigureStore::snapshot() const
{
    std::lock_guard lock(mu_);
    return snapshot_locked(figure_order_);
}

ipc::StateSnapshotPayload FigureStore::snapshot(const std::vector<uint64_t>& figure_ids) const
{
    std::lock_guard lock(mu_);
    return snapshot_locked(figure_ids);
}

ipc::StateSnapshotPayload FigureStore::snapshot_locked(
    const std::vector<uint64_t>& figure_ids) const
{
    ipc::StateSnapshotPayload snap;
    snap.revision   = revision_;
    snap.session_id = 1;   // single session
    for (auto id : figure_ids)
    {
        auto it = figures_.find(id);
        if (it == figures_.end() || !it->second.live)
            continue;
        const FigureData&        fd = it->second;
        ipc::SnapshotFigureState fig;
        fig.figure_id    = fd.id;
        fig.title        = fd.live->tab_title();
        fig.window_group = fd.window_group;
        fig.live_fps     = fd.live_fps;
        snap.figures.push_back(std::move(fig));
    }
    for (const auto& k : knobs_)
        if (k.figure_id == 0
            || std::find(figure_ids.begin(), figure_ids.end(), k.figure_id) != figure_ids.end())
            snap.knobs.push_back(k);
    return snap;
}

// --- Apply diff ---

bool FigureStore::apply_diff_op(const ipc::DiffOp& op)
{
    std::lock_guard lock(mu_);
    if (op.type == ipc::DiffOp::Type::SET_KNOB_VALUE)
    {
        for (auto& k : knobs_)
        {
            if (k.figure_id == op.figure_id && k.name == op.str_val)
            {
                k.value = static_cast<float>(op.f1);
                bump_revision();
                return true;
            }
        }
        return false;
    }
    FigureData* fd = owned(op.figure_id);
    if (!fd || !apply(*fd, op))
        return false;
    bump_revision();
    return true;
}

// --- Queries ---

ipc::Revision FigureStore::revision() const
{
    std::lock_guard lock(mu_);
    return revision_;
}

size_t FigureStore::figure_count() const
{
    std::lock_guard lock(mu_);
    return figures_.size();
}

std::vector<uint64_t> FigureStore::all_figure_ids() const
{
    std::lock_guard lock(mu_);
    return figure_order_;
}

bool FigureStore::has_figure(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    return figures_.contains(figure_id);
}

bool FigureStore::accepts_requests(uint64_t figure_id, std::string* why) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
    {
        if (why)
            *why = "Figure not found";
        return false;
    }
    if (it->second.from_app)
    {
        if (why)
            *why = "Figure " + std::to_string(figure_id)
                   + " is drawn by the app that owns it; other clients cannot change it";
        return false;
    }
    return true;
}

std::string FigureStore::series_type(uint64_t figure_id, uint32_t series_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || series_index >= it->second.series.size())
        return {};
    return it->second.series[series_index].type;
}

bool FigureStore::has_structured_data(uint64_t figure_id, uint32_t series_index) const
{
    const std::string t = series_type(figure_id, series_index);
    return !t.empty() && t != "line" && t != "scatter" && t != "line3d" && t != "scatter3d";
}

bool FigureStore::get_axis_limits(uint64_t figure_id,
                                  uint32_t axes_index,
                                  double&  x_min,
                                  double&  x_max,
                                  double&  y_min,
                                  double&  y_max) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    AxisLimits      x, y;
    if (it == figures_.end() || axes_index >= it->second.axes.size()
        || !limits_of(it->second.axes[axes_index], x, y))
        return false;
    x_min = x.min;
    x_max = x.max;
    y_min = y.min;
    y_max = y.max;
    return true;
}

bool FigureStore::get_grid_visible(uint64_t figure_id, uint32_t axes_index, bool& visible) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size()
        || !it->second.axes[axes_index])
        return false;
    visible = it->second.axes[axes_index]->grid_enabled();
    return true;
}

// --- An app's figures ---

bool FigureStore::attach_document(uint64_t figure_id, ipc::FigureDocument document)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    document.figure_id = figure_id;
    auto live          = ipc::build_figure(document);
    if (!live)
        return false;
    FigureData& fd  = it->second;
    fd.live         = std::move(live);
    fd.app_doc      = std::move(document.doc);
    fd.from_app     = true;
    fd.window_group = document.window_group;
    fd.live_fps     = document.live_fps;
    fd.axes.clear();
    fd.series.clear();
    fd.follow_axes.clear();
    note_reset(figure_id);
    bump_revision();
    return true;
}

bool FigureStore::set_document_properties(uint64_t figure_id, std::vector<uint8_t> doc)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.from_app || !it->second.live)
        return false;
    FigureData& fd = it->second;
    if (!ipc::update_figure(*fd.live, fd.app_doc, doc))
    {
        SPECTRA_LOG_WARN("daemon",
                         "figure {}: the app's properties do not apply to its figure",
                         figure_id);
        return false;
    }
    fd.app_doc = std::move(doc);
    bump_revision();
    return true;
}

bool FigureStore::store_document_samples(uint64_t figure_id, ipc::FigureSamples samples)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.from_app || !it->second.live)
        return false;
    FigureData& fd = it->second;
    if (!ipc::apply_figure_samples(*fd.live, samples))
    {
        // A series that takes no new samples in place (a box plot or violin
        // that has data): the figure is built again from its document with
        // them, as a window builds it from its cache.
        auto d = ipc::capture_figure_document(*fd.live, figure_id);
        if (!d)
            return false;
        d->store(std::move(samples));
        auto rebuilt = ipc::build_figure(*d);
        if (!rebuilt)
            return false;
        fd.live = std::move(rebuilt);
    }
    bump_revision();
    return true;
}

bool FigureStore::is_document_figure(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && it->second.from_app;
}

std::optional<ipc::FigureDocument> FigureStore::document(uint64_t figure_id, bool samples) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.live)
        return std::nullopt;
    const FigureData&                  fd = it->second;
    std::optional<ipc::FigureDocument> d;
    if (samples)
        d = ipc::capture_figure_document(*fd.live, fd.id);
    else
    {
        d.emplace();
        d->figure_id = fd.id;
        d->doc       = ipc::encode_figure_doc(*fd.live);
    }
    if (d)
    {
        d->window_group = fd.window_group;
        d->live_fps     = fd.live_fps;
    }
    return d;
}

const Figure* FigureStore::live_figure(uint64_t figure_id)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it == figures_.end() ? nullptr : it->second.live.get();
}

// --- A window's ops ---

void FigureStore::follow_points(uint64_t figure_id, std::span<ipc::SeriesOp> ops)
{
    std::lock_guard lock(mu_);
    if (const FigureData* fd = owned(figure_id))
        ipc::follow_points(*fd->live, ops);
}

bool FigureStore::apply_ops(uint64_t                       figure_id,
                            std::span<const ipc::SeriesOp> ops,
                            std::string*                   why)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
    {
        if (why)
            *why = "figure " + std::to_string(figure_id) + " is unknown or drawn by its app";
        return false;
    }

    // The slot each op touches, simulating in order (nothing changes yet):
    // a Remove marks the slot of the live series it names; a Create takes
    // the slot a window removed that series from, or a new slot past the
    // end (a new series: pasted, plotted in a window); a Move keeps its
    // series' slot.  -1: no slot (the op changes nothing of the store's).
    std::vector<bool>     sim_removed(fd->series.size());
    std::vector<uint64_t> sim_node(fd->series.size());
    for (size_t i = 0; i < fd->series.size(); ++i)
    {
        sim_removed[i] = fd->series[i].removed;
        sim_node[i]    = fd->series[i].node_id;
    }
    std::unordered_map<uint64_t, size_t> live_slot;   // node ID -> slot, live series
    for (const Series* s : ipc::figure_series(*fd->live))
    {
        if (s->node_id() == 0)
            continue;
        for (size_t i = 0; i < fd->series.size(); ++i)
            if (!fd->series[i].removed && fd->series[i].id == s->instance_id())
                live_slot[s->node_id()] = i;
    }
    std::vector<int> op_slot(ops.size(), -1);
    // The kind of the series each Remove takes out of the Figure as it is
    // now ("" for one a Create of these ops makes): a Create that brings
    // back another kind (a plot-kind change) gives its slot the new one.
    std::vector<std::string> removed_kind(ops.size());
    for (size_t k = 0; k < ops.size(); ++k)
    {
        const ipc::SeriesOp& op = ops[k];
        if (op.kind == ipc::SeriesOp::Kind::Set || op.kind == ipc::SeriesOp::Kind::Samples
            || op.kind == ipc::SeriesOp::Kind::Points)
            continue;   // no slot changes (followed after the ops apply)
        if (op.series == 0)
            continue;   // a Layout takes no series slot; the rest are refused below
        if (op.kind == ipc::SeriesOp::Kind::Remove)
        {
            auto it = live_slot.find(op.series);
            if (it == live_slot.end())
                continue;
            op_slot[k]              = static_cast<int>(it->second);
            sim_removed[it->second] = true;
            sim_node[it->second]    = op.series;
            live_slot.erase(it);
            for (const Series* s : ipc::figure_series(*fd->live))
                if (s->node_id() == op.series)
                    removed_kind[k] = series_kind(*s);
        }
        else if (op.kind == ipc::SeriesOp::Kind::Move)
        {
            if (auto it = live_slot.find(op.series); it != live_slot.end())
                op_slot[k] = static_cast<int>(it->second);
        }
        else
        {
            for (size_t i = 0; i < sim_removed.size(); ++i)
                if (sim_removed[i] && sim_node[i] == op.series)
                    op_slot[k] = static_cast<int>(i);
            if (op_slot[k] >= 0)
                sim_removed[static_cast<size_t>(op_slot[k])] = false;
            else
            {
                // A new slot past the end, which later ops may name.
                op_slot[k] = static_cast<int>(sim_removed.size());
                sim_removed.push_back(false);
                sim_node.push_back(op.series);
            }
            live_slot[op.series] = static_cast<size_t>(op_slot[k]);
        }
    }

    // What the windows were sent, then the Figure: all or none, each with
    // the reason already in @p why.
    if (observer_ && !observer_->ops_check(figure_id, ops, why))
        return false;
    // A contour whose extent a Set replaces its node coordinates with: they
    // are samples, which the windows get again.  By node ID: the ops may
    // build the series again.
    std::vector<uint64_t> had_coords;
    for (const ipc::SeriesOp& op : ops)
        if (op.kind == ipc::SeriesOp::Kind::Set
            && op.node == static_cast<uint8_t>(ipc::PropertyNode::SeriesKind))
            for (const Series* s : ipc::figure_series(*fd->live))
                if (const auto* c = dynamic_cast<const ContourSeries*>(s);
                    c && s->node_id() == op.series && c->explicit_coordinates())
                    had_coords.push_back(op.series);
    std::vector<std::unique_ptr<AxesBase>> dropped;
    if (!ipc::apply_ops(*fd->live, ops, ipc::OpsMode::Strict, why, &dropped))
        return false;
    // A Layout op rearranged the figure's axes: the ones it removed go null
    // here (their client number stays taken; calls on them fail as on an
    // unknown axes), and the axes it added follow at the end, in document
    // order.  Before the commit below: live_series() and axes_index_of() must
    // find series the ops created into a new axes.
    for (AxesBase*& ax : fd->axes)
        for (const auto& gone : dropped)
            if (gone.get() == ax)
            {
                ax = nullptr;
                break;
            }
    auto append = [&](AxesBase* ax)
    {
        if (!ax || fd->axes.size() >= MAX_AXES)
            return;
        const bool known =
            std::any_of(fd->axes.begin(), fd->axes.end(), [ax](AxesBase* e) { return e == ax; });
        if (!known)
            fd->axes.push_back(ax);
    };
    for (size_t i = 0; i < std::max(fd->live->axes().size(), fd->live->all_axes().size()); ++i)
    {
        if (i < fd->live->all_axes().size())
            append(fd->live->all_axes()[i].get());
        Axes* host = i < fd->live->axes().size() ? fd->live->axes()[i].get() : nullptr;
        if (!host)
            continue;
        append(host);
        append(host->twin());
    }

    // The live series with node ID @p node and its axes' client index (-1:
    // none), after the ops.
    auto live_series = [&](uint64_t node, int32_t& axes_index) -> const Series*
    {
        axes_index = -1;
        for (AxesBase* ax : fd->axes)
        {
            if (!ax)
                continue;
            for (const auto& sp : ax->series())
                if (sp && sp->node_id() == node)
                {
                    axes_index = axes_index_of(*fd, ax);
                    return sp.get();
                }
        }
        for (const Series* s : ipc::figure_series(*fd->live))
            if (s->node_id() == node)
                return s;
        return nullptr;
    };
    // Unsent samples of a series that is now another instance (rebuilt by a
    // Create or a Move to other axes) follow it; of a removed one (0) go.
    auto retarget = [&](uint64_t from, uint64_t to)
    {
        if (observer_ && from != 0 && from != to)
            observer_->series_replaced(fd->id, from, to);
    };

    // Commit, in op order.
    for (size_t k = 0; k < ops.size(); ++k)
    {
        const ipc::SeriesOp& op = ops[k];
        if (op_slot[k] < 0)
            continue;   // no slot for it: nothing of the store's to change
        const size_t at = static_cast<size_t>(op_slot[k]);
        if (op.kind == ipc::SeriesOp::Kind::Remove)
        {
            SeriesSlot& slot = fd->series[at];
            if (slot.removed)
                continue;   // an earlier op of these already removed it
            retarget(slot.id, 0);
            slot.removed = true;
            slot.node_id = op.series;
            slot.id      = 0;
            if (!removed_kind[k].empty())
                slot.removed_kind = removed_kind[k];
            continue;
        }

        // Create, Move: the slot takes the series the Figure has now (none
        // when a later op of these removes it again).
        int32_t       axes_index = -1;
        const Series* made       = live_series(op.series, axes_index);
        if (at == fd->series.size())
        {
            // A new series (a window's paste, plot, copy): a new slot,
            // typed and labelled as the series the window built, or as its
            // entry says when a later op removes it again.
            std::unique_ptr<Series> built;
            const Series*           kind = made;
            if (!kind)
                if (const auto entry = doc::decode<doc::fb::SeriesEntryT>(op.entry))
                    kind = (built = doc::new_document_series(*entry)).get();
            SeriesSlot slot   = kind ? slot_for_window_series(*kind) : SeriesSlot{};
            slot.removed      = true;   // taken below
            slot.node_id      = op.series;
            slot.removed_kind = kind ? series_kind(*kind) : std::string{};
            if (axes_index >= 0)
                slot.axes_index = static_cast<uint32_t>(axes_index);
            fd->series.push_back(std::move(slot));
        }
        if (at >= fd->series.size())
            continue;   // cannot happen: new slots come in op order
        SeriesSlot& slot = fd->series[at];
        if (!made)
            continue;
        if (op.kind == ipc::SeriesOp::Kind::Create && slot.removed && !slot.removed_kind.empty()
            && slot.removed_kind != series_kind(*made))
        {
            // Another kind of series in its place (a plot-kind change): the
            // slot keeps its number and axes, the rest is the new series'.
            SeriesSlot fresh = slot_for_window_series(*made);
            fresh.axes_index = slot.axes_index;
            slot             = std::move(fresh);
            slot.removed     = true;   // taken below
        }
        const uint64_t was = slot.id;
        slot.removed       = false;
        slot.id            = made->instance_id();
        if (axes_index >= 0)
            slot.axes_index = static_cast<uint32_t>(axes_index);
        if (op.kind == ipc::SeriesOp::Kind::Move)
            retarget(was, slot.id);
    }

    // Samples replaced in place: the windows have them (the ops), but points
    // appended before and not sent yet are not the series' last ones now.
    // Its samples go to the windows whole with the next update instead.
    if (observer_)
        for (const ipc::SeriesOp& op : ops)
            if (op.kind == ipc::SeriesOp::Kind::Samples)
            {
                int32_t axes_index = -1;
                if (const Series* s = live_series(op.series, axes_index))
                    observer_->samples_replaced(fd->id, s->instance_id());
            }

    // Property sets: what the store keeps beside the Figure follows, as for
    // a client's set_properties().
    for (const ipc::SeriesOp& op : ops)
    {
        if (op.kind != ipc::SeriesOp::Kind::Set)
            continue;
        auto has = [&op](auto prop)
        {
            return std::find(op.props.begin(), op.props.end(), static_cast<uint16_t>(prop))
                   != op.props.end();
        };
        const auto node = static_cast<ipc::PropertyNode>(op.node);
        if (node == ipc::PropertyNode::Axes)
        {
            // Limits or a live window a window sets stop a topic-fed axes from
            // being fitted to its data.
            for (AxesBase* ax : fd->axes)
            {
                if (!ax || ax->node_id() != op.axes)
                    continue;
                const bool is3d = dynamic_cast<Axes3D*>(ax) != nullptr;
                const bool limits =
                    is3d ? has(doc::Axes3DProp::XLimits) || has(doc::Axes3DProp::YLimits)
                               || has(doc::Axes3DProp::ZLimits)
                         : has(doc::AxesProp::XLimits) || has(doc::AxesProp::YLimits)
                               || has(doc::AxesProp::LiveWindow);
                const int32_t index = axes_index_of(*fd, ax);
                if (limits && index >= 0)
                    fd->follow_axes.erase(std::remove(fd->follow_axes.begin(),
                                                      fd->follow_axes.end(),
                                                      static_cast<uint32_t>(index)),
                                          fd->follow_axes.end());
            }
            continue;
        }
        if (node != ipc::PropertyNode::Series && node != ipc::PropertyNode::SeriesKind)
            continue;
        int32_t       axes_index = -1;
        const Series* s          = live_series(op.series, axes_index);
        if (!s)
            continue;
        if (node == ipc::PropertyNode::SeriesKind)
        {
            if (const auto* c = dynamic_cast<const ContourSeries*>(s);
                c && !c->explicit_coordinates()
                && std::find(had_coords.begin(), had_coords.end(), op.series) != had_coords.end())
                note_samples(*fd, s);
            continue;
        }
        for (SeriesSlot& slot : fd->series)
        {
            if (slot.removed || slot.id != s->instance_id())
                continue;
            if (has(doc::SeriesProp::Label))
                slot.name = s->label();
        }
    }

    if (observer_)
        observer_->ops_applied(figure_id, *fd->live);
    bump_revision();
    return true;
}

bool FigureStore::series_removed(uint64_t figure_id, uint32_t series_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    const auto& series = it->second.series;
    return series_index < series.size() && series[series_index].removed;
}

// --- What a WindowFeed sees ---

std::optional<FigureStore::FigureView> FigureStore::Reader::find(uint64_t figure_id) const
{
    auto it = store_.figures_.find(figure_id);
    if (it == store_.figures_.end() || !it->second.live)
        return std::nullopt;
    const FigureData& fd = it->second;
    return FigureView{fd.id, fd.live.get(), fd.window_group, fd.live_fps, fd.from_app};
}

ipc::Revision FigureStore::Reader::revision() const
{
    return store_.revision_;
}

void FigureStore::read(const std::function<void(const Reader&)>& fn) const
{
    std::lock_guard lock(mu_);
    fn(Reader(*this));
}

void FigureStore::set_observer(Observer* observer)
{
    std::lock_guard lock(mu_);
    // One feed per store: a second would replace the first, and destroying
    // either would detach the other.
    assert(!observer || !observer_);
    observer_ = observer;
}

}   // namespace spectra::daemon
