#include "figure_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <utility>

#include "../agent/live_figure_ops.hpp"
#include "../doc/doc_state.hpp"
#include "../agent/snapshot_figure_builder.hpp"
#include "../ipc/annotation_state.hpp"
#include "../ipc/axes_format_state.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/series_style_state.hpp"
#include "../ipc/style3d_state.hpp"
#include "../ipc/style_state.hpp"
#include "../ui/app/figure_snapshot.hpp"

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

size_t stride_for_series_type(const std::string& type)
{
    return agent::is_3d_series_type(type) ? 3u : 2u;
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

ipc::SnapshotAxisState FigureModel::axes_state(const FigureData& fd, uint32_t index)
{
    if (index >= fd.axes.size())
        return {};
    const AxesBase* ax = fd.axes[index];
    if (!ax)
        return {};   // a window's Layout removed it: its number stays taken
    if (auto* a2 = dynamic_cast<const Axes*>(ax); a2 && a2->is_twin())
        return twin_snapshot_state(*a2, axes_index_of(fd, a2->twin_host()));
    return axes_snapshot_state(ax);
}

ipc::SnapshotSeriesState FigureModel::series_state(FigureData& fd, uint32_t index)
{
    ipc::SnapshotSeriesState ss;
    if (index >= fd.series.size())
        return ss;
    const SeriesSlot& slot = fd.series[index];
    if (const Series* s = series_by_id(fd, slot))
    {
        ss = series_snapshot_state(*s);
        if (slot.placeholder)
        {
            ss.visible    = slot.visible;
            ss.categories = slot.categories;
            ss.data.clear();
            ss.point_count = 0;
        }
    }
    else
        ss.name = slot.name;
    if (is_stats_series_type(slot.type))
    {
        // As its client sent it: the figure's series holds what it draws.
        ss.data = slot.source;
        ss.point_count =
            static_cast<uint32_t>(slot.source.size() / stride_for_series_type(slot.type));
    }
    if (!slot.line_style_set)
        ss.line_style = ipc::SERIES_STYLE_UNSET;   // the type's own
    if (!slot.marker_style_set)
        ss.marker_style = ipc::SERIES_STYLE_UNSET;
    ss.type       = slot.type;
    ss.axes_index = slot.axes_index;
    return ss;
}

ipc::SnapshotFigureState FigureModel::figure_state(FigureData& fd) const
{
    ipc::SnapshotFigureState fig = figure_snapshot_header(*fd.live, fd.id);
    fig.live_fps                 = fd.live_fps;
    for (uint32_t i = 0; i < fd.axes.size(); ++i)
        fig.axes.push_back(axes_state(fd, i));
    for (uint32_t i = 0; i < fd.series.size(); ++i)
        fig.series.push_back(series_state(fd, i));
    return fig;
}

Series* FigureModel::add_series_to(AxesBase&                       ax,
                                   SeriesSlot&                     slot,
                                   const ipc::SnapshotSeriesState& ss)
{
    if (auto* a3 = dynamic_cast<Axes3D*>(&ax))
        agent::add_3d_series(*a3, ss);
    else if (auto* a2 = dynamic_cast<Axes*>(&ax))
        agent::add_2d_series(*a2, ss);
    else
        return nullptr;
    if (ax.series().empty())
        return nullptr;
    Series* s        = ax.series_mut().back().get();
    slot.id          = s->instance_id();
    slot.placeholder = is_stats_series_type(slot.type) && dynamic_cast<LineSeries*>(s);
    slot.visible     = ss.visible;
    slot.categories  = slot.placeholder ? ss.categories : std::vector<std::string>{};
    if (slot.placeholder)
    {
        // The hidden line keeps the series' properties for when its data
        // builds (add_2d_series() gives it none).
        agent::apply_snapshot_common(*s, ss);
        s->visible(false);
    }
    return s;
}

Series* FigureModel::replace_series(FigureData& fd, uint32_t index, ipc::SnapshotSeriesState ss)
{
    if (index >= fd.series.size())
        return nullptr;
    SeriesSlot& slot = fd.series[index];
    AxesBase*   ax   = axes_at(fd, slot.axes_index);
    Series*     old  = series_by_id(fd, slot);
    if (!ax || !old)
        return nullptr;
    auto&      v          = ax->series_mut();
    const auto pos        = static_cast<size_t>(std::find_if(v.begin(),
                                                      v.end(),
                                                      [old](const std::unique_ptr<Series>& p)
                                                      { return p.get() == old; })
                                         - v.begin());
    ss.type               = slot.type;
    ss.axes_index         = slot.axes_index;
    const uint64_t old_id = old->instance_id();
    // What every series has, the properties the snapshot state lacks too
    // (show_in_legend, ...), which REQ_SET_PROPERTIES sets.  A type's own
    // properties come with its new data.
    doc::fb::SeriesStateT common         = doc::capture(*old);
    const bool            was_standin    = slot.placeholder;
    const bool            client_visible = slot.visible;
    Series*               s              = add_series_to(*ax, slot, ss);
    if (!s)
        return nullptr;
    // Styles no client set stay the (new) type's own.
    const doc::fb::SeriesStateT fresh = doc::capture(*s);
    if (!slot.line_style_set)
        common.line_style = fresh.line_style;
    if (!slot.marker_style_set)
        common.marker_style = fresh.marker_style;
    doc::apply(common, *s);
    if (slot.placeholder)
        s->visible(false);   // still a hidden stand-in
    else if (was_standin)
        s->visible(client_visible);
    // The new series takes the old one's place in its axes, and its node ID.
    s->set_node_id(old->node_id());
    std::swap(v[pos], v.back());
    ax->remove_series(v.size() - 1);
    // ... and in what the windows have: they get its samples, and a document
    // only when its type changed.
    std::replace(fd.sent_series.begin(), fd.sent_series.end(), old_id, s->instance_id());
    std::erase(fd.new_samples, old_id);
    std::erase_if(fd.appended, [old_id](const auto& a) { return a.id == old_id; });
    return s;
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

bool FigureModel::set_data(FigureData&               fd,
                           uint32_t                  index,
                           const std::vector<float>& data,
                           double                    x_origin,
                           double                    y_origin)
{
    if (index >= fd.series.size())
        return false;
    SeriesSlot& slot = fd.series[index];
    Series*     s    = series_by_id(fd, slot);
    if (!s)
        return true;   // a series no window builds
    if (!slot.placeholder)
    {
        if (auto* line = dynamic_cast<LineSeries*>(s))
        {
            auto [xs, ys] = deinterleave<2>(data);
            line->set_x(xs);
            line->set_y(ys);
            line->x_offset(x_origin).y_offset(y_origin);
            note_samples(fd, s);
            return true;
        }
        if (auto* scatter = dynamic_cast<ScatterSeries*>(s))
        {
            auto [xs, ys] = deinterleave<2>(data);
            scatter->set_x(xs);
            scatter->set_y(ys);
            scatter->x_offset(x_origin).y_offset(y_origin);
            note_samples(fd, s);
            return true;
        }
        if (auto* l3 = dynamic_cast<LineSeries3D*>(s))
        {
            auto [xs, ys, zs] = deinterleave<3>(data);
            l3->set_x(xs);
            l3->set_y(ys);
            l3->set_z(zs);
            note_samples(fd, s);
            return true;
        }
        if (auto* s3 = dynamic_cast<ScatterSeries3D*>(s))
        {
            auto [xs, ys, zs] = deinterleave<3>(data);
            s3->set_x(xs);
            s3->set_y(ys);
            s3->set_z(zs);
            note_samples(fd, s);
            return true;
        }
    }
    // A statistics series or a surface is built from its data: built again
    // at its place.
    ipc::SnapshotSeriesState ss = series_state(fd, index);
    ss.data                     = data;
    ss.point_count = static_cast<uint32_t>(data.size() / stride_for_series_type(slot.type));
    ss.x_origin    = x_origin;
    ss.y_origin    = y_origin;
    if (is_stats_series_type(slot.type))
        slot.source = data;
    note_samples(fd, replace_series(fd, index, std::move(ss)));
    return true;
}

bool FigureModel::apply(FigureData& fd, const ipc::DiffOp& op)
{
    using T          = ipc::DiffOp::Type;
    Figure& fig      = *fd.live;
    auto    has_axes = [&]
    { return op.axes_index < fd.axes.size() && fd.axes[op.axes_index] != nullptr; };
    auto has_series = [&] { return op.series_index < fd.series.size(); };

    switch (op.type)
    {
        // Figure
        case T::SET_FIGURE_TITLE:
            fig.set_tab_title(op.str_val);
            return true;
        case T::SET_LEGEND_POSITION:
        case T::SET_FIGURE_SUPTITLE:
        case T::SET_FIGURE_LAYOUT:
            agent::apply_diff_op_to(fig, op, nullptr, nullptr);
            return true;
        case T::SET_FIGURE_STYLE:
            if (!style::find(op.str_val))
                return false;
            fig.apply_style(op.str_val);
            return true;

        // Axes
        case T::SET_AXIS_LIMITS:
        case T::SET_AXIS_ZLIMITS:
        case T::SET_GRID_VISIBLE:
        case T::SET_COLORBAR_VISIBLE:
        case T::SET_COLORBAR_LABEL:
        case T::SET_AXIS_XLABEL:
        case T::SET_AXIS_YLABEL:
        case T::SET_AXIS_TITLE:
        case T::SET_AXIS_SCALE:
        case T::SET_AXES_LIGHT_3D:
            if (!has_axes())
                return false;
            agent::apply_diff_op_to(fig, op, fd.axes[op.axes_index], nullptr);
            return true;
        case T::SET_AXIS_TICKS:
        {
            ipc::SnapshotAxisState sa;
            if (!has_axes() || !ipc::axis_ticks_from_op(op, sa))
                return false;
            agent::apply_diff_op_to(fig, op, fd.axes[op.axes_index], nullptr);
            return true;
        }
        case T::ADD_ANNOTATION:
        case T::SET_ANNOTATION:
        case T::CLEAR_ANNOTATIONS:
        {
            auto* ax = has_axes() ? dynamic_cast<Axes*>(fd.axes[op.axes_index]) : nullptr;
            if (!ax)
                return false;
            auto list = axes_state(fd, op.axes_index).annotations;
            if (!ipc::apply_annotation_op(list, op))
                return false;
            agent::sync_live_annotations(*ax, list);
            return true;
        }

        // Series
        case T::SET_SERIES_DATA:
            if (!has_series())
                return false;
            return set_data(fd, op.series_index, op.data, op.f1, op.f2);
        case T::SET_SERIES_CATEGORIES:
        {
            std::vector<std::string> names;
            if (!has_series() || !ipc::categories_from_op(op, names))
                return false;
            if (fd.series[op.series_index].placeholder)
                fd.series[op.series_index].categories = std::move(names);   // for its data
            else if (series_at(fd, op.series_index))
            {
                ipc::SnapshotSeriesState ss = series_state(fd, op.series_index);
                ss.categories               = std::move(names);
                note_samples(fd, replace_series(fd, op.series_index, std::move(ss)));
            }
            return true;
        }
        case T::SET_SERIES_COLOR_VALUES:
            if (!has_series() || op.data.size() > ipc::MAX_COLOR_VALUES)
                return false;
            if (Series* s = series_at(fd, op.series_index))
            {
                ipc::apply_series_color_values(*s, op.data);
                note_samples(fd, s);   // colour values travel with the samples
            }
            return true;
        case T::SET_SERIES_LINE_STYLE:
        case T::SET_SERIES_MARKER_STYLE:
        {
            const uint8_t max = op.type == T::SET_SERIES_LINE_STYLE ? ipc::LINE_STYLE_WIRE_MAX
                                                                    : ipc::MARKER_STYLE_WIRE_MAX;
            if (!has_series() || ipc::style_wire_from_double(op.f1, max) == ipc::SERIES_STYLE_UNSET)
                return false;
            (op.type == T::SET_SERIES_LINE_STYLE ? fd.series[op.series_index].line_style_set
                                                 : fd.series[op.series_index].marker_style_set) =
                true;
            agent::apply_diff_op_to(fig, op, nullptr, series_at(fd, op.series_index));
            return true;
        }
        case T::SET_SERIES_LABEL:
            if (!has_series())
                return false;
            fd.series[op.series_index].name = op.str_val;
            agent::apply_diff_op_to(fig, op, nullptr, series_at(fd, op.series_index));
            return true;
        case T::SET_SERIES_VISIBLE:
            if (!has_series())
                return false;
            if (fd.series[op.series_index].placeholder)
            {
                fd.series[op.series_index].visible = op.bool_val;
                return true;
            }
            agent::apply_diff_op_to(fig, op, nullptr, series_at(fd, op.series_index));
            return true;
        case T::SET_SERIES_COLOR:
        case T::SET_OPACITY:
        case T::SET_SERIES_DRAW_STYLE:
        case T::SET_LINE_WIDTH:
        case T::SET_MARKER_SIZE:
        case T::SET_SERIES_STYLE_3D:
        case T::SET_SERIES_COLORMAP:
            if (!has_series())
                return false;
            agent::apply_diff_op_to(fig, op, nullptr, series_at(fd, op.series_index));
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
    fig.set_grid(std::clamp(std::max<int32_t>(rows, fig.grid_rows()), 1, agent::MAX_GRID_DIM),
                 std::clamp(std::max<int32_t>(cols, fig.grid_cols()), 1, agent::MAX_GRID_DIM));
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

uint32_t FigureModel::add_axes(uint64_t figure_id,
                               double   x_min,
                               double   x_max,
                               double   y_min,
                               double   y_max,
                               bool     is_3d)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || fd->axes.size() >= agent::MAX_SNAPSHOT_AXES)
        return 0;
    Figure&                fig = *fd->live;
    ipc::SnapshotAxisState sa;
    sa.x_min = x_min;
    sa.x_max = x_max;
    sa.y_min = y_min;
    sa.y_max = y_max;
    sa.is_3d = is_3d;
    ipc::style_new_axes(fig.style_name(), sa);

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
    AxesBase* ax = nullptr;
    if (is_3d)
    {
        auto& a3 = fig.subplot3d(rows, cols, slot + 1);
        agent::apply_axes_state(a3, sa);
        ax = &a3;
    }
    else
    {
        auto& a2 = fig.subplot(rows, cols, slot + 1);
        agent::apply_axes_state(a2, sa);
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
    ipc::SnapshotAxisState sa;
    ipc::style_new_axes(fd->live->style_name(), sa);
    sa.twin_of = static_cast<int32_t>(host_index);
    agent::apply_twin_state(host->twinx(), sa);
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
    {
        std::lock_guard lock(mu_);
        FigureData*     fd = owned(figure_id);
        AxesBase*       ax = fd ? axes_at(*fd, axes_index) : nullptr;
        if (!ax)
            return {};
        const auto& list = fd->follow_axes;
        if (std::find(list.begin(), list.end(), axes_index) == list.end())
            return {};
        is_3d = dynamic_cast<Axes3D*>(ax) != nullptr;
        limits_of(ax, cx, cy, &cz);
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
    if (x0 != cx.min || x1 != cx.max || y0 != cy.min || y1 != cy.max)
        ops.push_back(set_axis_limits(figure_id, axes_index, x0, x1, y0, y1));
    if (is_3d && rz.any)
    {
        const auto [z0, z1] = rz.padded();
        if (z0 != cz.min || z1 != cz.max)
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

ipc::DiffOp FigureModel::set_colorbar_visible(uint64_t figure_id, uint32_t axes_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_COLORBAR_VISIBLE, figure_id, axes_index);
    op.bool_val        = visible;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_colorbar_label(uint64_t           figure_id,
                                            uint32_t           axes_index,
                                            const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_COLORBAR_LABEL, figure_id, axes_index);
    op.str_val         = label;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

bool FigureModel::set_axis_ticks(uint64_t                 figure_id,
                                 uint32_t                 axes_index,
                                 int                      axis,
                                 bool                     set,
                                 std::vector<double>      positions,
                                 std::vector<std::string> labels,
                                 ipc::DiffOp*             op_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || !axes_at(*fd, axes_index) || (axis != 0 && axis != 1))
        return false;
    ipc::SnapshotAxisState sa = axes_state(*fd, axes_index);
    ipc::set_axis_ticks_state(sa, axis, set, std::move(positions), std::move(labels));
    const ipc::DiffOp op = ipc::make_axis_ticks_op(figure_id, axes_index, axis, sa);
    apply(*fd, op);   // a 3D axes has no fixed ticks
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

ipc::DiffOp FigureModel::set_axis_xlabel(uint64_t           figure_id,
                                         uint32_t           axes_index,
                                         const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_AXIS_XLABEL, figure_id, axes_index);
    op.str_val         = label;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_axis_ylabel(uint64_t           figure_id,
                                         uint32_t           axes_index,
                                         const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_AXIS_YLABEL, figure_id, axes_index);
    op.str_val         = label;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_axis_title(uint64_t           figure_id,
                                        uint32_t           axes_index,
                                        const std::string& title)
{
    std::lock_guard lock(mu_);
    auto            op = axes_op(ipc::DiffOp::Type::SET_AXIS_TITLE, figure_id, axes_index);
    op.str_val         = title;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

bool FigureModel::set_axis_format(uint64_t     figure_id,
                                  uint32_t     axes_index,
                                  int          x_scale,
                                  int          y_scale,
                                  int          x_datetime,
                                  int          y_datetime,
                                  ipc::DiffOp* op_out)
{
    auto valid = [](int v, int max) { return v == KEEP_AXIS_FORMAT || (v >= 0 && v <= max); };
    if (!valid(x_scale, 3) || !valid(y_scale, 3) || !valid(x_datetime, 1) || !valid(y_datetime, 1))
        return false;
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || !dynamic_cast<Axes*>(axes_at(*fd, axes_index)))
        return false;   // unknown or 3D
    ipc::SnapshotAxisState sa = axes_state(*fd, axes_index);
    if (x_scale != KEEP_AXIS_FORMAT)
        sa.x_scale = static_cast<uint8_t>(x_scale);
    if (y_scale != KEEP_AXIS_FORMAT)
        sa.y_scale = static_cast<uint8_t>(y_scale);
    if (x_datetime != KEEP_AXIS_FORMAT)
        sa.x_datetime = x_datetime != 0;
    if (y_datetime != KEEP_AXIS_FORMAT)
        sa.y_datetime = y_datetime != 0;
    const ipc::DiffOp op = ipc::make_axis_scale_op(figure_id, axes_index, sa);
    apply(*fd, op);
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

bool FigureModel::set_bar_mode(uint64_t     figure_id,
                               uint32_t     axes_index,
                               int          bar_mode,
                               ipc::DiffOp* op_out)
{
    if (bar_mode < 0 || bar_mode > static_cast<int>(BarMode::Overlay))
        return false;
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || !dynamic_cast<Axes*>(axes_at(*fd, axes_index)))
        return false;   // unknown or 3D
    ipc::SnapshotAxisState sa = axes_state(*fd, axes_index);
    sa.bar_mode               = static_cast<uint8_t>(bar_mode);
    const ipc::DiffOp op      = ipc::make_axis_scale_op(figure_id, axes_index, sa);
    apply(*fd, op);
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

// --- Text annotations (2D axes) ---

bool FigureModel::add_annotation(uint64_t                            figure_id,
                                 uint32_t                            axes_index,
                                 const ipc::SnapshotAnnotationState& annotation,
                                 ipc::DiffOp*                        op_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax)
        return false;
    const auto        index = static_cast<uint32_t>(ax->annotations().size());
    const ipc::DiffOp op    = ipc::make_annotation_op(ipc::DiffOp::Type::ADD_ANNOTATION,
                                                   figure_id,
                                                   axes_index,
                                                   index,
                                                   &annotation);
    if (!apply(*fd, op))
        return false;
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
}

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

bool FigureModel::set_annotation(uint64_t                            figure_id,
                                 uint32_t                            axes_index,
                                 uint32_t                            index,
                                 const ipc::SnapshotAnnotationState& annotation,
                                 ipc::DiffOp*                        op_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    auto*           ax = fd ? dynamic_cast<Axes*>(axes_at(*fd, axes_index)) : nullptr;
    if (!ax || index >= ax->annotations().size())
        return false;
    const ipc::DiffOp op = ipc::make_annotation_op(ipc::DiffOp::Type::SET_ANNOTATION,
                                                   figure_id,
                                                   axes_index,
                                                   index,
                                                   &annotation);
    if (!apply(*fd, op))
        return false;
    bump_revision();
    if (op_out)
        *op_out = op;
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
                if (slot.placeholder)
                    return fail("Series " + std::to_string(index) + " has no data yet: its "
                                + slot.type + " properties need it");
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
            // What the model keeps beside the Figure follows.
            if (has(doc::SeriesProp::LineStyle))
                slot.line_style_set = true;
            if (has(doc::SeriesProp::MarkerStyle))
                slot.marker_style_set = true;
            if (has(doc::SeriesProp::Label))
                slot.name = s->label();
            if (slot.placeholder)
            {
                // The stand-in line stays hidden; the client's visibility waits
                // for the data.
                if (has(doc::SeriesProp::Visible))
                    slot.visible = s->visible();
                s->visible(false);
            }
            break;
        }
    }
    bump_revision();
    return true;
}

// --- Series management ---

ipc::DiffOp FigureModel::set_series_label(uint64_t           figure_id,
                                          uint32_t           series_index,
                                          const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_LABEL, figure_id, series_index);
    op.str_val         = label;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

std::string FigureModel::series_kind(const Series& s)
{
    return snapshot_series_type(s);
}

FigureModel::SeriesSlot FigureModel::slot_for_window_series(const Series& s)
{
    SeriesSlot slot;
    slot.type             = snapshot_series_type(s);
    slot.name             = s.label();
    slot.line_style_set   = true;   // the window's style, not the type's
    slot.marker_style_set = true;
    if (is_stats_series_type(slot.type))
    {
        // As a client would send it, so the snapshot gives it back.
        ipc::SnapshotSeriesState data;
        if (encode_snapshot_series_data(s, data))
            slot.source = std::move(data.data);
    }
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

    ipc::SnapshotSeriesState ss;
    ss.name       = name;
    ss.type       = type;
    ss.axes_index = axes_index;
    // Palette slot: its position among the series of its axes, like
    // Axes::add_series (a twinx() twin and its host count together, so the
    // twin continues the host's colour cycle).  The window resolves it from
    // its own data palette.
    AxesBase* ax      = axes_at(*fd, axes_index);
    int32_t   partner = -1;
    if (auto* a2 = dynamic_cast<Axes*>(ax))
    {
        if (a2->is_twin())
            partner = axes_index_of(*fd, a2->twin_host());
        else if (a2->twin())
            partner = axes_index_of(*fd, a2->twin());
    }
    ss.color_index = static_cast<int32_t>(std::count_if(
        fd->series.begin(),
        fd->series.end(),
        [&](const SeriesSlot& o)
        { return o.axes_index == axes_index || static_cast<int32_t>(o.axes_index) == partner; }));
    ipc::style_new_series(fd->live->style_name(), ss);

    // A series whose dimensionality does not match its axes (or with no such
    // axes) is not built, as in the windows.
    if (ax && agent::is_3d_series_type(type) == (dynamic_cast<Axes3D*>(ax) != nullptr))
        add_series_to(*ax, slot, ss);
    fd->series.push_back(std::move(slot));
    out_index = static_cast<uint32_t>(fd->series.size() - 1);
    bump_revision();

    auto op       = series_op(ipc::DiffOp::Type::ADD_SERIES, figure_id, out_index);
    op.axes_index = axes_index;
    op.str_val    = type;
    return op;
}

ipc::DiffOp FigureModel::set_series_color(uint64_t figure_id,
                                          uint32_t series_index,
                                          float    r,
                                          float    g,
                                          float    b,
                                          float    a)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_COLOR, figure_id, series_index);
    op.f1              = r;
    op.f2              = g;
    op.f3              = b;
    op.f4              = a;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_color_letter(uint64_t figure_id,
                                                 uint32_t series_index,
                                                 char     letter)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_COLOR, figure_id, series_index);
    FigureData*     fd = owned(figure_id);
    if (Series* s = fd ? series_at(*fd, series_index) : nullptr)
    {
        if (format_colors::is_letter(letter))
            s->set_color_letter(letter);
        op.f1 = s->color().r;
        op.f2 = s->color().g;
        op.f3 = s->color().b;
        op.f4 = s->color().a;
        if (s->color_letter() != 0)
            op.str_val = std::string(1, s->color_letter());
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_palette_index(uint64_t figure_id,
                                                  uint32_t series_index,
                                                  int32_t  slot)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_COLOR, figure_id, series_index);
    FigureData*     fd = owned(figure_id);
    if (Series* s = fd ? series_at(*fd, series_index) : nullptr)
    {
        if (slot >= 0)
            s->set_auto_color_index(slot);
        op.f1 = s->color().r;
        op.f2 = s->color().g;
        op.f3 = s->color().b;
        op.f4 = s->color().a;
        if (s->auto_color_index() >= 0)
            op.str_val = ipc::palette_slot_tag(s->auto_color_index());
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_visible(uint64_t figure_id, uint32_t series_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_VISIBLE, figure_id, series_index);
    op.bool_val        = visible;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_line_width(uint64_t figure_id, uint32_t series_index, float width)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_LINE_WIDTH, figure_id, series_index);
    op.f1              = width;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_marker_size(uint64_t figure_id, uint32_t series_index, float size)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_MARKER_SIZE, figure_id, series_index);
    op.f1              = size;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_line_style(uint64_t figure_id,
                                               uint32_t series_index,
                                               uint8_t  style)
{
    std::lock_guard lock(mu_);
    auto op = series_op(ipc::DiffOp::Type::SET_SERIES_LINE_STYLE, figure_id, series_index);
    op.f1   = style;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_marker_style(uint64_t figure_id,
                                                 uint32_t series_index,
                                                 uint8_t  style)
{
    std::lock_guard lock(mu_);
    auto op = series_op(ipc::DiffOp::Type::SET_SERIES_MARKER_STYLE, figure_id, series_index);
    op.f1   = style;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::update_series_style_3d(
    uint64_t                                              figure_id,
    uint32_t                                              series_index,
    const std::function<void(ipc::SnapshotSeriesState&)>& edit)
{
    std::lock_guard          lock(mu_);
    FigureData*              fd = owned(figure_id);
    ipc::SnapshotSeriesState current;
    if (fd && series_index < fd->series.size())
    {
        current = series_state(*fd, series_index);
        edit(current);
    }
    ipc::DiffOp op;
    ipc::series_style_3d_to_op(current, op);
    op.figure_id    = figure_id;
    op.series_index = series_index;
    if (fd)
        apply(*fd, op);
    bump_revision();
    return op;
}

bool FigureModel::update_series_colormap(uint64_t figure_id,
                                         uint32_t series_index,
                                         const std::function<void(ipc::SnapshotSeriesState&)>& edit,
                                         ipc::DiffOp* op_out)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd || series_index >= fd->series.size())
        return false;
    ipc::SnapshotSeriesState ss = series_state(*fd, series_index);
    edit(ss);
    ipc::DiffOp op;
    ipc::series_colormap_to_op(ss, op);
    op.figure_id    = figure_id;
    op.series_index = series_index;
    apply(*fd, op);
    bump_revision();
    if (op_out)
        *op_out = op;
    return true;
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
    ipc::SnapshotSeriesState ss;
    ss.color_values = std::move(values);
    ipc::DiffOp op  = ipc::series_color_values_to_op(ss);
    op.figure_id    = figure_id;
    op.series_index = series_index;
    apply(*fd, op);
    bump_revision();
    if (op_out)
        *op_out = std::move(op);
    return true;
}

ipc::DiffOp FigureModel::update_axes_light_3d(
    uint64_t                                            figure_id,
    uint32_t                                            axes_index,
    const std::function<void(ipc::SnapshotAxisState&)>& edit)
{
    std::lock_guard        lock(mu_);
    FigureData*            fd = owned(figure_id);
    ipc::SnapshotAxisState current;
    if (fd && axes_index < fd->axes.size())
    {
        current = axes_state(*fd, axes_index);
        edit(current);
    }
    ipc::DiffOp op;
    ipc::axes_light_3d_to_op(current, op);
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    if (fd)
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_opacity(uint64_t figure_id, uint32_t series_index, float opacity)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_OPACITY, figure_id, series_index);
    op.f1              = opacity;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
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

ipc::DiffOp FigureModel::set_series_data(uint64_t                  figure_id,
                                         uint32_t                  series_index,
                                         const std::vector<float>& data)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_DATA, figure_id, series_index);
    op.data            = data;
    if (FigureData* fd = owned(figure_id); fd && series_index < fd->series.size())
    {
        op.axes_index = fd->series[series_index].axes_index;
        set_data(*fd, series_index, data, 0.0, 0.0);   // publisher data holds absolute values
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_origin(uint64_t figure_id,
                                           uint32_t series_index,
                                           double   x_origin,
                                           double   y_origin,
                                           bool*    ok_out)
{
    std::lock_guard lock(mu_);
    auto            op = series_op(ipc::DiffOp::Type::SET_SERIES_DATA, figure_id, series_index);
    FigureData*     fd = owned(figure_id);
    const bool      ok = fd && series_index < fd->series.size()
                    && stride_for_series_type(fd->series[series_index].type) == 2;
    if (ok_out)
        *ok_out = ok;
    if (!ok)
        return op;
    std::vector<float> data = series_state(*fd, series_index).data;
    set_data(*fd, series_index, data, x_origin, y_origin);
    bump_revision();
    op.axes_index = fd->series[series_index].axes_index;
    op.data       = std::move(data);
    op.f1         = x_origin;
    op.f2         = y_origin;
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
    if (!fd || series_index >= fd->series.size())
    {
        bump_revision();
        return op;
    }
    const SeriesSlot& slot = fd->series[series_index];
    op.axes_index          = slot.axes_index;
    Series*    s           = series_by_id(*fd, slot);
    const auto keep        = static_cast<uint32_t>(max_points);
    auto*      line        = slot.placeholder ? nullptr : dynamic_cast<LineSeries*>(s);
    auto*      scatter     = slot.placeholder ? nullptr : dynamic_cast<ScatterSeries*>(s);
    if ((line || (scatter && keep == 0)) && data.size() % 2 == 0)
    {
        // A line, or a scatter without a rolling window: the points are
        // appended here and in the windows.
        for (size_t i = 0; i + 1 < data.size(); i += 2)
            s->append(data[i], data[i + 1]);
        if (keep > 0 && line)
            line->trim_to_max_points(keep);
        note_appended(*fd, *s, data.size() / 2, keep);
    }
    else if (s)
    {
        // Otherwise the series takes its data whole, the points appended
        // and the oldest dropped past max_points.
        const size_t stride = stride_for_series_type(slot.type);
        auto         sd     = series_state(*fd, series_index).data;
        sd.insert(sd.end(), data.begin(), data.end());
        if (max_points > 0 && sd.size() > max_points * stride)
        {
            size_t excess = sd.size() - max_points * stride;
            excess        = std::min(((excess + stride - 1) / stride) * stride, sd.size());
            sd.erase(sd.begin(), sd.begin() + static_cast<std::ptrdiff_t>(excess));
        }
        set_data(*fd, series_index, sd, s->x_offset(), s->y_offset());
    }
    if (Series* now = series_by_id(*fd, slot))
    {
        op.f1 = now->x_offset();
        op.f2 = now->y_offset();
        // The count alone: series_state() copies every point.
        const auto* line_now = slot.placeholder ? nullptr : dynamic_cast<const LineSeries*>(now);
        const auto* scatter_now =
            slot.placeholder ? nullptr : dynamic_cast<const ScatterSeries*>(now);
        op.f4 = static_cast<double>(line_now      ? line_now->point_count()
                                    : scatter_now ? scatter_now->point_count()
                                                  : series_state(*fd, series_index).point_count);
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_figure_title(uint64_t figure_id, const std::string& title)
{
    std::lock_guard lock(mu_);
    ipc::DiffOp     op;
    op.type      = ipc::DiffOp::Type::SET_FIGURE_TITLE;
    op.figure_id = figure_id;
    op.str_val   = title;
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_figure_suptitle(uint64_t figure_id, const std::string& text)
{
    std::lock_guard   lock(mu_);
    const ipc::DiffOp op = ipc::make_figure_suptitle_op(figure_id, text);
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_figure_layout(uint64_t  figure_id,
                                           bool      constrained,
                                           ShareAxes share_x,
                                           ShareAxes share_y)
{
    std::lock_guard          lock(mu_);
    ipc::SnapshotFigureState fs;
    fs.constrained_layout = constrained ? 1 : 0;
    fs.share_x            = static_cast<uint8_t>(share_x);
    fs.share_y            = static_cast<uint8_t>(share_y);
    const ipc::DiffOp op  = ipc::make_figure_layout_op(figure_id, fs);
    if (FigureData* fd = owned(figure_id))
        apply(*fd, op);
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

        FigureData fd;
        fd.id       = id;
        fd.live_fps = fig.live_fps;
        fd.live     = agent::build_figure_from_snapshot(fig);
        fd.live->set_tab_title(fig.title);
        // The axes and series in the snapshot's numbering (its series of a
        // dimensionality their axes do not take are not built).
        const size_t built = std::min(fig.axes.size(), agent::MAX_SNAPSHOT_AXES);
        for (uint32_t i = 0; i < built; ++i)
            fd.axes.push_back(agent::live_axes_at(*fd.live, i, &fig));
        for (uint32_t i = 0; i < fig.series.size(); ++i)
        {
            const auto& ss = fig.series[i];
            SeriesSlot  slot;
            slot.axes_index       = ss.axes_index;
            slot.type             = ss.type;
            slot.name             = ss.name;
            slot.visible          = ss.visible;
            slot.line_style_set   = ss.line_style != ipc::SERIES_STYLE_UNSET;
            slot.marker_style_set = ss.marker_style != ipc::SERIES_STYLE_UNSET;
            if (is_stats_series_type(ss.type))
                slot.source = ss.data;
            agent::LiveSeriesIndex where;
            AxesBase*              ax = nullptr;
            if (ss.axes_index < built && agent::locate_live_series(fig, i, where)
                && (ax = agent::live_axes_at(*fd.live, where.axes_index, &fig))
                && where.series_index < ax->series().size())
            {
                Series* s        = ax->series_mut()[where.series_index].get();
                slot.id          = s->instance_id();
                slot.placeholder = is_stats_series_type(ss.type) && dynamic_cast<LineSeries*>(s);
                if (slot.placeholder)
                {
                    agent::apply_snapshot_common(*s, ss);
                    s->visible(false);
                }
            }
            fd.series.push_back(std::move(slot));
        }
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
        // Reading a figure's state through its lookups changes nothing.
        auto& fd = const_cast<FigureData&>(it->second);
        snap.figures.push_back(figure_state(fd));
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
    return is_stats_series_type(series_type(figure_id, series_index));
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
