#include "figure_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/color.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <spectra/style.hpp>
#include <string_view>
#include <utility>

#include "../doc/doc_state.hpp"
#include "../ipc/annotation_state.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/style_state.hpp"

namespace spectra::daemon
{

// The backend's state of a figure is a core Figure: every request below
// changes it in place, as the C++ API would.  Next to it the model keeps
// only what the Figure does not hold: the client numbering of its axes and
// series (creation order; the Figure orders series axes by axes), the type
// each series was created as, the series that are not built, and what the
// windows were last sent.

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
    size_t other = 0;
    if (a2 && a2->is_twin())
        other = a2->twin_host()->series().size();
    else if (a2 && a2->twin())
        other = a2->twin()->series().size();
    s->set_auto_color_index(static_cast<int>(ax.series().size() + other));
    if (auto* line = dynamic_cast<LineSeries*>(s.get()))
    {
        line->width(ax.default_line_width());
        line->marker_size(ax.default_marker_size());
    }
    else if (auto* sc = dynamic_cast<ScatterSeries*>(s.get()))
    {
        sc->marker_size(ax.default_marker_size());
        sc->size(ax.default_marker_size());   // scatter points are drawn at size()
    }
    return &ax.adopt_series(std::move(s));
}

// Keeps the newest @p keep of @p v's points (all when keep is 0).
void keep_newest(std::vector<float>& v, size_t keep)
{
    if (keep > 0 && v.size() > keep)
        v.erase(v.begin(), v.end() - static_cast<std::ptrdiff_t>(keep));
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

template <size_t N>
std::array<std::vector<float>, N> deinterleave(const std::vector<float>& data)
{
    std::array<std::vector<float>, N> out;
    const size_t                      n = data.size() / N;
    for (auto& v : out)
        v.resize(n);
    for (size_t i = 0; i < n; ++i)
        for (size_t k = 0; k < N; ++k)
            out[k][i] = data[i * N + k];
    return out;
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

FigureModel::FigureData* FigureModel::owned(uint64_t figure_id)
{
    auto it = figures_.find(figure_id);
    if (it == figures_.end() || it->second.from_app || !it->second.live)
        return nullptr;
    return &it->second;
}

AxesBase* FigureModel::axes_at(FigureData& fd, uint32_t index)
{
    return index < fd.axes.size() ? fd.axes[index] : nullptr;
}

Series* FigureModel::series_by_id(FigureData& fd, const SeriesSlot& slot)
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

Series* FigureModel::series_at(FigureData& fd, uint32_t index)
{
    return index < fd.series.size() ? series_by_id(fd, fd.series[index]) : nullptr;
}

int32_t FigureModel::axes_index_of(const FigureData& fd, const AxesBase* ax)
{
    for (size_t i = 0; i < fd.axes.size(); ++i)
        if (fd.axes[i] == ax)
            return static_cast<int32_t>(i);
    return -1;
}

Series* FigureModel::rebuild_with_samples(FigureData&              fd,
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
    std::replace(fd.sent_series.begin(), fd.sent_series.end(), old_id, s.instance_id());
    std::erase(fd.new_samples, old_id);
    std::erase_if(fd.appended, [old_id](const auto& a) { return a.id == old_id; });
    return &s;
}

void FigureModel::note_samples(FigureData& fd, const Series* s)
{
    if (s
        && std::find(fd.new_samples.begin(), fd.new_samples.end(), s->instance_id())
               == fd.new_samples.end())
        fd.new_samples.push_back(s->instance_id());
}

void FigureModel::note_appended(FigureData& fd, const Series& s, size_t points, uint32_t keep)
{
    for (auto& a : fd.appended)
    {
        if (a.id == s.instance_id())
        {
            a.points += points;
            a.keep = keep;
            return;
        }
    }
    fd.appended.push_back({s.instance_id(), points, keep});
}

// The ops the requests above make (the backend's own: no client sends them
// as STATE_DIFF any more; windows change figures with REQ_APPLY_OPS).
bool FigureModel::apply(FigureData& fd, const ipc::DiffOp& op)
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

uint64_t FigureModel::create_figure(const std::string& title, uint32_t width, uint32_t height)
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
    bump_revision();
    return id;
}

bool FigureModel::remove_figure(uint64_t figure_id)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    figures_.erase(it);
    figure_order_.erase(std::remove(figure_order_.begin(), figure_order_.end(), figure_id),
                        figure_order_.end());
    bump_revision();
    return true;
}

// --- Axes management ---

void FigureModel::set_grid(uint64_t figure_id, int32_t rows, int32_t cols)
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

bool FigureModel::get_grid(uint64_t figure_id, int32_t& rows, int32_t& cols) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.live)
        return false;
    rows = it->second.live->grid_rows();
    cols = it->second.live->grid_cols();
    return true;
}

uint32_t FigureModel::add_axes(uint64_t figure_id, bool is_3d)
{
    return new_axes(figure_id, is_3d, nullptr);
}

uint32_t FigureModel::add_axes(uint64_t figure_id,
                               double   x_min,
                               double   x_max,
                               double   y_min,
                               double   y_max,
                               bool     is_3d)
{
    const double limits[4] = {x_min, x_max, y_min, y_max};
    return new_axes(figure_id, is_3d, limits);
}

uint32_t FigureModel::new_axes(uint64_t figure_id, bool is_3d, const double* limits)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || fd->axes.size() >= MAX_AXES)
        return 0;
    Figure& fig = *fd->live;

    // The next grid slot: the first cell neither axes() nor all_axes() holds
    // (a window's Layout may have moved or removed axes, so the count of
    // fd->axes is not it; subplot() would return one that is there).  The
    // grid grows to fit; twinx() twins take no cell.
    auto taken = [&fig](size_t i)
    {
        return (i < fig.axes().size() && fig.axes()[i] != nullptr)
               || (i < fig.all_axes().size() && fig.all_axes()[i] != nullptr);
    };
    int slot = 0;
    while (taken(static_cast<size_t>(slot)))
        ++slot;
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
    fd->axes.push_back(ax);
    bump_revision();
    return static_cast<uint32_t>(fd->axes.size() - 1);
}

int32_t FigureModel::add_twin_axes(uint64_t figure_id, uint32_t host_index, bool* created)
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
    // twinx() takes the host's style and x axis; the twin's own y axis
    // starts at 0..1, as a new axes.
    host->twinx().ylim(0.0, 1.0);
    fd->axes.push_back(host->twin());
    bump_revision();
    if (created)
        *created = true;
    return static_cast<int32_t>(fd->axes.size() - 1);
}

ipc::DiffOp FigureModel::set_axis_limits(uint64_t figure_id,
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

ipc::DiffOp FigureModel::set_axis_zlimits(uint64_t figure_id,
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

void FigureModel::set_follow_data(uint64_t figure_id, uint32_t axes_index, bool follow)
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

bool FigureModel::follows_data(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    const auto& list = it->second.follow_axes;
    return std::find(list.begin(), list.end(), axes_index) != list.end();
}

std::vector<ipc::DiffOp> FigureModel::fit_followed_axes(uint64_t figure_id, uint32_t axes_index)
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
            pinned_xy = a2->explicit_xlim() && a2->explicit_ylim();
        // Only point series: bars, surfaces and the like are not fed by topics.
        auto add2 = [&](const Series& s, std::span<const float> xs, std::span<const float> ys)
        {
            const size_t n = std::min(xs.size(), ys.size());
            for (size_t i = 0; i < n; ++i)
            {
                rx.add(s.x_offset() + xs[i]);
                ry.add(s.y_offset() + ys[i]);
            }
        };
        auto add3 =
            [&](std::span<const float> xs, std::span<const float> ys, std::span<const float> zs)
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
                add2(*line, line->x_data(), line->y_data());
            else if (auto* sc = dynamic_cast<const ScatterSeries*>(p.get()))
                add2(*sc, sc->x_data(), sc->y_data());
            else if (auto* l3 = dynamic_cast<const LineSeries3D*>(p.get()))
                add3(l3->x_data(), l3->y_data(), l3->z_data());
            else if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(p.get()))
                add3(s3->x_data(), s3->y_data(), s3->z_data());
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

bool FigureModel::set_figure_style(uint64_t figure_id, const std::string& name, ipc::DiffOp* op_out)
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

ipc::DiffOp FigureModel::set_grid_visible(uint64_t figure_id, uint32_t axes_index, bool visible)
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

bool FigureModel::add_annotation(uint64_t                  figure_id,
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

bool FigureModel::clear_annotations(uint64_t figure_id, uint32_t axes_index, ipc::DiffOp* op_out)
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

size_t FigureModel::annotation_count(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return 0;
    auto* ax = dynamic_cast<const Axes*>(it->second.axes[axes_index]);
    return ax ? ax->annotations().size() : 0;
}

bool FigureModel::has_axes(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && axes_index < it->second.axes.size()
           && it->second.axes[axes_index] != nullptr;
}

bool FigureModel::set_properties(uint64_t                  figure_id,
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
        "The state does not verify, or a property ID is not one of the node's";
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
            // Limits a client sets stop a topic-fed axes from following its
            // data.
            const bool limits =
                node == ipc::PropertyNode::Axes
                && (a3 ? has(doc::Axes3DProp::XLimits) || has(doc::Axes3DProp::YLimits)
                             || has(doc::Axes3DProp::ZLimits)
                       : has(doc::AxesProp::XLimits) || has(doc::AxesProp::YLimits));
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
                // The model keeps the name.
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

std::string FigureModel::series_kind(const Series& s)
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

FigureModel::SeriesSlot FigureModel::slot_for_window_series(const Series& s)
{
    SeriesSlot slot;
    slot.type = series_kind(s);
    slot.name = s.label();
    return slot;
}

uint32_t FigureModel::add_series(uint64_t           figure_id,
                                 const std::string& name,
                                 const std::string& type)
{
    uint32_t index = 0;
    add_series_with_diff(figure_id, name, type, 0, index);
    return index;
}

ipc::DiffOp FigureModel::add_series_with_diff(uint64_t           figure_id,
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

bool FigureModel::set_series_color_values(uint64_t           figure_id,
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

ipc::DiffOp FigureModel::remove_series(uint64_t figure_id, uint32_t series_index, bool* removed_out)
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

bool FigureModel::set_series_samples(uint64_t                 figure_id,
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

ipc::DiffOp FigureModel::set_series_points(uint64_t                  figure_id,
                                           uint32_t                  series_index,
                                           const std::vector<float>& data)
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
        auto [xs, ys] = deinterleave<2>(data);
        line->set_x(xs).set_y(ys);
    }
    else if (auto* sc = dynamic_cast<ScatterSeries*>(s))
    {
        auto [xs, ys] = deinterleave<2>(data);
        sc->set_x(xs).set_y(ys);
    }
    else if (auto* l3 = dynamic_cast<LineSeries3D*>(s))
    {
        auto [xs, ys, zs] = deinterleave<3>(data);
        l3->set_x(xs).set_y(ys).set_z(zs);
    }
    else if (auto* s3 = dynamic_cast<ScatterSeries3D*>(s))
    {
        auto [xs, ys, zs] = deinterleave<3>(data);
        s3->set_x(xs).set_y(ys).set_z(zs);
    }
    else
        return op;
    s->x_offset(0.0);
    s->y_offset(0.0);
    note_samples(*fd, s);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::append_series_data(uint64_t                  figure_id,
                                            uint32_t                  series_index,
                                            const std::vector<float>& data,
                                            size_t                    max_points)
{
    std::lock_guard lock(mu_);
    // The windows get the appended points only (FigureModel::window_updates()).
    auto op        = series_op(ipc::DiffOp::Type::APPEND_SERIES_DATA, figure_id, series_index);
    op.data        = data;
    op.f3          = static_cast<double>(max_points);
    FigureData* fd = owned(figure_id);
    Series*     s  = fd ? series_at(*fd, series_index) : nullptr;
    if (!s)
    {
        bump_revision();
        return op;
    }
    op.axes_index   = fd->series[series_index].axes_index;
    const auto keep = static_cast<uint32_t>(max_points);
    auto*      line = dynamic_cast<LineSeries*>(s);
    auto*      sc   = dynamic_cast<ScatterSeries*>(s);
    auto*      l3   = dynamic_cast<LineSeries3D*>(s);
    auto*      s3   = dynamic_cast<ScatterSeries3D*>(s);
    if ((line || (sc && keep == 0)) && data.size() % 2 == 0)
    {
        // A line, or a scatter without a rolling window: the points are
        // appended here and in the windows.
        for (size_t i = 0; i + 1 < data.size(); i += 2)
            s->append(data[i], data[i + 1]);
        if (keep > 0 && line)
            line->trim_to_max_points(keep);
        note_appended(*fd, *s, data.size() / 2, keep);
    }
    else if (sc && data.size() % 2 == 0)
    {
        // A scatter's rolling window: the windows take its samples whole.
        std::vector<float> xs(sc->x_data().begin(), sc->x_data().end());
        std::vector<float> ys(sc->y_data().begin(), sc->y_data().end());
        for (size_t i = 0; i + 1 < data.size(); i += 2)
        {
            xs.push_back(data[i]);
            ys.push_back(data[i + 1]);
        }
        keep_newest(xs, keep);
        keep_newest(ys, keep);
        sc->set_x(xs).set_y(ys);
        note_samples(*fd, s);
    }
    else if ((l3 || s3) && data.size() % 3 == 0)
    {
        // 3D points: the windows take the samples whole.
        auto grow = [&](auto& p)
        {
            std::vector<float> xs(p.x_data().begin(), p.x_data().end());
            std::vector<float> ys(p.y_data().begin(), p.y_data().end());
            std::vector<float> zs(p.z_data().begin(), p.z_data().end());
            for (size_t i = 0; i + 2 < data.size(); i += 3)
            {
                xs.push_back(data[i]);
                ys.push_back(data[i + 1]);
                zs.push_back(data[i + 2]);
            }
            keep_newest(xs, keep);
            keep_newest(ys, keep);
            keep_newest(zs, keep);
            p.set_x(xs).set_y(ys).set_z(zs);
        };
        if (l3)
            grow(*l3);
        else
            grow(*s3);
        note_samples(*fd, s);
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

void FigureModel::set_live_fps(uint64_t figure_id, float fps)
{
    std::lock_guard lock(mu_);
    if (FigureData* fd = owned(figure_id))
        fd->live_fps = fps;
}

bool FigureModel::add_knob(const ipc::SnapshotKnobState& knob)
{
    std::lock_guard lock(mu_);
    for (const auto& k : knobs_)
    {
        if (k.name == knob.name)
            return false;
    }
    knobs_.push_back(knob);
    bump_revision();
    return true;
}

bool FigureModel::set_knob_value(const std::string& name, float value)
{
    std::lock_guard lock(mu_);
    for (auto& k : knobs_)
    {
        if (k.name == name)
        {
            k.value = value;
            bump_revision();
            return true;
        }
    }
    return false;
}

// --- Load snapshot (app → backend push) ---

std::vector<uint64_t> FigureModel::load_snapshot(const ipc::StateSnapshotPayload& snap)
{
    std::lock_guard lock(mu_);
    figures_.clear();
    figure_order_.clear();
    knobs_ = snap.knobs;   // store knob definitions

    std::vector<uint64_t> ids;
    for (const auto& fig : snap.figures)
    {
        uint64_t id = fig.figure_id;
        if (id == 0)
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
        ids.push_back(id);
    }
    bump_revision();
    return ids;
}

// --- Snapshot ---

ipc::StateSnapshotPayload FigureModel::snapshot() const
{
    std::lock_guard lock(mu_);
    return snapshot_locked(figure_order_);
}

ipc::StateSnapshotPayload FigureModel::snapshot(const std::vector<uint64_t>& figure_ids) const
{
    std::lock_guard lock(mu_);
    return snapshot_locked(figure_ids);
}

ipc::StateSnapshotPayload FigureModel::snapshot_locked(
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
    snap.knobs = knobs_;
    return snap;
}

// --- Apply diff ---

bool FigureModel::apply_diff_op(const ipc::DiffOp& op)
{
    std::lock_guard lock(mu_);
    if (op.type == ipc::DiffOp::Type::SET_KNOB_VALUE)
    {
        for (auto& k : knobs_)
        {
            if (k.name == op.str_val)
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

ipc::Revision FigureModel::revision() const
{
    std::lock_guard lock(mu_);
    return revision_;
}

size_t FigureModel::figure_count() const
{
    std::lock_guard lock(mu_);
    return figures_.size();
}

std::vector<uint64_t> FigureModel::all_figure_ids() const
{
    std::lock_guard lock(mu_);
    return figure_order_;
}

bool FigureModel::has_figure(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    return figures_.contains(figure_id);
}

bool FigureModel::accepts_requests(uint64_t figure_id, std::string* why) const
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

std::string FigureModel::series_type(uint64_t figure_id, uint32_t series_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || series_index >= it->second.series.size())
        return {};
    return it->second.series[series_index].type;
}

bool FigureModel::has_structured_data(uint64_t figure_id, uint32_t series_index) const
{
    const std::string t = series_type(figure_id, series_index);
    return !t.empty() && t != "line" && t != "scatter" && t != "line3d" && t != "scatter3d";
}

bool FigureModel::get_axis_limits(uint64_t figure_id,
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

bool FigureModel::get_grid_visible(uint64_t figure_id, uint32_t axes_index, bool& visible) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size()
        || !it->second.axes[axes_index])
        return false;
    visible = it->second.axes[axes_index]->grid_enabled();
    return true;
}

}   // namespace spectra::daemon
