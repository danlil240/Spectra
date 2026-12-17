#include "figure_model.hpp"

#include "../ipc/annotation_state.hpp"
#include "../ipc/axes_format_state.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/style_state.hpp"
#include "../ipc/series_style_state.hpp"
#include "../ipc/style3d_state.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <cstdint>
#include <spectra/color.hpp>

namespace spectra::daemon
{

namespace
{

size_t stride_for_series_type(const std::string& type)
{
    return (type == "line3d" || type == "scatter3d" || type == "surface" || type == "mesh") ? 3u
                                                                                            : 2u;
}

}   // namespace

// --- Figure lifecycle ---

uint64_t FigureModel::create_figure(const std::string& title, uint32_t width, uint32_t height)
{
    std::lock_guard lock(mu_);
    uint64_t        id = next_figure_id_++;
    FigureData      fd;
    fd.id        = id;
    fd.title     = title;
    fd.width     = width;
    fd.height    = height;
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
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return;
    // Only grow — never shrink the grid
    if (rows > it->second.grid_rows)
        it->second.grid_rows = rows;
    if (cols > it->second.grid_cols)
        it->second.grid_cols = cols;
}

bool FigureModel::get_grid(uint64_t figure_id, int32_t& rows, int32_t& cols) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    rows = it->second.grid_rows;
    cols = it->second.grid_cols;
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
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return 0;
    ipc::SnapshotAxisState ax;
    ax.x_min = x_min;
    ax.x_max = x_max;
    ax.y_min = y_min;
    ax.y_max = y_max;
    ax.is_3d = is_3d;
    ipc::style_new_axes(it->second.style, ax);
    it->second.axes.push_back(std::move(ax));
    bump_revision();
    return static_cast<uint32_t>(it->second.axes.size() - 1);
}

int32_t FigureModel::add_twin_axes(uint64_t figure_id, uint32_t host_index, bool* created)
{
    if (created)
        *created = false;
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return -1;
    auto& axes = it->second.axes;
    if (host_index >= axes.size())
        return -1;
    // The twin of a twin is that twin (Axes::twinx()).
    if (axes[host_index].twin_of >= 0)
        return static_cast<int32_t>(host_index);
    if (axes[host_index].is_3d)
        return -1;
    if (const int32_t existing = ipc::twin_axes_index(axes, host_index); existing >= 0)
        return existing;
    const auto&            host = axes[host_index];
    ipc::SnapshotAxisState ax;
    ipc::style_new_axes(it->second.style, ax);
    ax.x_min        = host.x_min;
    ax.x_max        = host.x_max;
    ax.x_scale      = host.x_scale;
    ax.x_datetime   = host.x_datetime;
    ax.grid_visible = false;
    ax.twin_of      = static_cast<int32_t>(host_index);
    axes.push_back(std::move(ax));
    bump_revision();
    if (created)
        *created = true;
    return static_cast<int32_t>(axes.size() - 1);
}

ipc::DiffOp FigureModel::set_axis_limits(uint64_t figure_id,
                                         uint32_t axes_index,
                                         double   x_min,
                                         double   x_max,
                                         double   y_min,
                                         double   y_max)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
    {
        auto& ax = it->second.axes[axes_index];
        ax.x_min = x_min;
        ax.x_max = x_max;
        ax.y_min = y_min;
        ax.y_max = y_max;
        share_limits_from(it->second, axes_index);
        // A twin keeps its host's x limits (share_limits_from).
        x_min = ax.x_min;
        x_max = ax.x_max;
    }
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_LIMITS;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.f1         = x_min;
    op.f2         = x_max;
    op.f3         = y_min;
    op.f4         = y_max;
    return op;
}

ipc::DiffOp FigureModel::set_axis_zlimits(uint64_t figure_id,
                                          uint32_t axes_index,
                                          double   z_min,
                                          double   z_max)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
    {
        auto& ax = it->second.axes[axes_index];
        ax.z_min = z_min;
        ax.z_max = z_max;
    }
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_ZLIMITS;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.f1         = z_min;
    op.f2         = z_max;
    return op;
}

// --- Topic-fed axes ---

void FigureModel::set_follow_data(uint64_t figure_id, uint32_t axes_index, bool follow)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return;
    auto&      list  = it->second.follow_axes;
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

        void add(double v)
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

    Range                  rx, ry, rz;
    bool                   is_3d = false;
    ipc::SnapshotAxisState cur;
    {
        std::lock_guard lock(mu_);
        auto            it = figures_.find(figure_id);
        if (it == figures_.end() || axes_index >= it->second.axes.size())
            return {};
        const auto& list = it->second.follow_axes;
        if (std::find(list.begin(), list.end(), axes_index) == list.end())
            return {};
        cur   = it->second.axes[axes_index];
        is_3d = cur.is_3d;
        for (const auto& s : it->second.series)
        {
            // Only point series: bars, surfaces and the like are not fed by topics.
            const bool pts2 = s.type == "line" || s.type == "scatter";
            const bool pts3 = s.type == "line3d" || s.type == "scatter3d";
            if (s.axes_index != axes_index || (!pts2 && !pts3))
                continue;
            const size_t stride = pts3 ? 3u : 2u;
            for (size_t i = 0; i + stride <= s.data.size(); i += stride)
            {
                rx.add(s.x_origin + s.data[i]);
                ry.add(s.y_origin + s.data[i + 1]);
                if (pts3)
                    rz.add(s.data[i + 2]);
            }
        }
    }
    if (!rx.any || !ry.any)
        return {};

    std::vector<ipc::DiffOp> ops;
    const auto [x0, x1] = rx.padded();
    const auto [y0, y1] = ry.padded();
    if (x0 != cur.x_min || x1 != cur.x_max || y0 != cur.y_min || y1 != cur.y_max)
        ops.push_back(set_axis_limits(figure_id, axes_index, x0, x1, y0, y1));
    if (is_3d && rz.any)
    {
        const auto [z0, z1] = rz.padded();
        if (z0 != cur.z_min || z1 != cur.z_max)
            ops.push_back(set_axis_zlimits(figure_id, axes_index, z0, z1));
    }
    return ops;
}

bool FigureModel::set_figure_style(uint64_t figure_id, const std::string& name, ipc::DiffOp* op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end()
        || !ipc::restyle_snapshot(it->second.style, it->second.axes, it->second.series, name))
        return false;
    bump_revision();
    if (op_out)
        *op_out = ipc::make_figure_style_op(figure_id, name);
    return true;
}

ipc::DiffOp FigureModel::set_grid_visible(uint64_t figure_id, uint32_t axes_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].grid_visible = visible;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_GRID_VISIBLE;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.bool_val   = visible;
    return op;
}

ipc::DiffOp FigureModel::set_colorbar_visible(uint64_t figure_id, uint32_t axes_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].colorbar_visible = visible;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_COLORBAR_VISIBLE;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.bool_val   = visible;
    return op;
}

ipc::DiffOp FigureModel::set_colorbar_label(uint64_t           figure_id,
                                            uint32_t           axes_index,
                                            const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].colorbar_label = label;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_COLORBAR_LABEL;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.str_val    = label;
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
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size() || (axis != 0 && axis != 1))
        return false;
    auto& sa = it->second.axes[axes_index];
    ipc::set_axis_ticks_state(sa, axis, set, std::move(positions), std::move(labels));
    bump_revision();
    if (op_out)
        *op_out = ipc::make_axis_ticks_op(figure_id, axes_index, axis, sa);
    return true;
}

ipc::DiffOp FigureModel::set_axis_xlabel(uint64_t           figure_id,
                                         uint32_t           axes_index,
                                         const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].x_label = label;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_XLABEL;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.str_val    = label;
    return op;
}

ipc::DiffOp FigureModel::set_axis_ylabel(uint64_t           figure_id,
                                         uint32_t           axes_index,
                                         const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].y_label = label;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_YLABEL;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.str_val    = label;
    return op;
}

ipc::DiffOp FigureModel::set_axis_title(uint64_t           figure_id,
                                        uint32_t           axes_index,
                                        const std::string& title)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
        it->second.axes[axes_index].title = title;
    bump_revision();

    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_TITLE;
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    op.str_val    = title;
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
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size()
        || it->second.axes[axes_index].is_3d)
        return false;
    auto& ax = it->second.axes[axes_index];
    if (x_scale != KEEP_AXIS_FORMAT)
        ax.x_scale = static_cast<uint8_t>(x_scale);
    if (y_scale != KEEP_AXIS_FORMAT)
        ax.y_scale = static_cast<uint8_t>(y_scale);
    if (x_datetime != KEEP_AXIS_FORMAT)
        ax.x_datetime = x_datetime != 0;
    if (y_datetime != KEEP_AXIS_FORMAT)
        ax.y_datetime = y_datetime != 0;
    bump_revision();
    if (op_out)
        *op_out = ipc::make_axis_scale_op(figure_id, axes_index, ax);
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
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size()
        || it->second.axes[axes_index].is_3d)
        return false;
    auto& ax    = it->second.axes[axes_index];
    ax.bar_mode = static_cast<uint8_t>(bar_mode);
    bump_revision();
    if (op_out)
        *op_out = ipc::make_axis_scale_op(figure_id, axes_index, ax);
    return true;
}

// --- Text annotations ---

bool FigureModel::add_annotation(uint64_t                            figure_id,
                                 uint32_t                            axes_index,
                                 const ipc::SnapshotAnnotationState& annotation,
                                 ipc::DiffOp*                        op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return false;
    auto& list = it->second.axes[axes_index].annotations;
    list.push_back(annotation);
    bump_revision();
    if (op_out)
        *op_out = ipc::make_annotation_op(ipc::DiffOp::Type::ADD_ANNOTATION,
                                          figure_id,
                                          axes_index,
                                          static_cast<uint32_t>(list.size() - 1),
                                          &annotation);
    return true;
}

bool FigureModel::set_annotation(uint64_t                            figure_id,
                                 uint32_t                            axes_index,
                                 uint32_t                            index,
                                 const ipc::SnapshotAnnotationState& annotation,
                                 ipc::DiffOp*                        op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return false;
    auto& list = it->second.axes[axes_index].annotations;
    if (index >= list.size())
        return false;
    list[index] = annotation;
    bump_revision();
    if (op_out)
        *op_out = ipc::make_annotation_op(ipc::DiffOp::Type::SET_ANNOTATION,
                                          figure_id,
                                          axes_index,
                                          index,
                                          &annotation);
    return true;
}

bool FigureModel::clear_annotations(uint64_t figure_id, uint32_t axes_index, ipc::DiffOp* op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return false;
    it->second.axes[axes_index].annotations.clear();
    bump_revision();
    if (op_out)
        *op_out = ipc::make_annotation_op(ipc::DiffOp::Type::CLEAR_ANNOTATIONS,
                                          figure_id,
                                          axes_index,
                                          0,
                                          nullptr);
    return true;
}

size_t FigureModel::annotation_count(uint64_t figure_id, uint32_t axes_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return 0;
    return it->second.axes[axes_index].annotations.size();
}

// --- Series management ---

ipc::DiffOp FigureModel::set_series_label(uint64_t           figure_id,
                                          uint32_t           series_index,
                                          const std::string& label)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].name = label;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_LABEL;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.str_val      = label;
    return op;
}

namespace
{
// Palette slot for a new series: its position among the series of its axes,
// like Axes::add_series (a twinx() twin and its host count together, so the
// twin continues the host's colour cycle).  The window resolves it from its
// own data palette.
int32_t next_auto_color_index(const std::vector<ipc::SnapshotSeriesState>& series,
                              const std::vector<ipc::SnapshotAxisState>&   axes,
                              uint32_t                                     axes_index)
{
    int64_t partner = -1;
    if (axes_index < axes.size() && axes[axes_index].twin_of >= 0)
        partner = axes[axes_index].twin_of;
    else
        partner = ipc::twin_axes_index(axes, axes_index);
    return static_cast<int32_t>(std::count_if(series.begin(),
                                              series.end(),
                                              [&](const ipc::SnapshotSeriesState& o) {
                                                  return o.axes_index == axes_index
                                                         || o.axes_index == partner;
                                              }));
}
}   // namespace

uint32_t FigureModel::add_series(uint64_t           figure_id,
                                 const std::string& name,
                                 const std::string& type)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return 0;
    ipc::SnapshotSeriesState s;
    s.name        = name;
    s.type        = type;
    s.color_index = next_auto_color_index(it->second.series, it->second.axes, s.axes_index);
    ipc::style_new_series(it->second.style, s);
    it->second.series.push_back(std::move(s));
    bump_revision();
    return static_cast<uint32_t>(it->second.series.size() - 1);
}

ipc::DiffOp FigureModel::add_series_with_diff(uint64_t           figure_id,
                                              const std::string& name,
                                              const std::string& type,
                                              uint32_t           axes_index,
                                              uint32_t&          out_index)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
    {
        out_index = 0;
        return {};
    }
    ipc::SnapshotSeriesState s;
    s.name        = name;
    s.type        = type;
    s.axes_index  = axes_index;
    s.color_index = next_auto_color_index(it->second.series, it->second.axes, axes_index);
    ipc::style_new_series(it->second.style, s);
    it->second.series.push_back(std::move(s));
    out_index = static_cast<uint32_t>(it->second.series.size() - 1);
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::ADD_SERIES;
    op.figure_id    = figure_id;
    op.axes_index   = axes_index;
    op.series_index = out_index;
    op.str_val      = type;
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
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        auto& s        = it->second.series[series_index];
        s.color_r      = r;
        s.color_g      = g;
        s.color_b      = b;
        s.color_a      = a;
        s.color_index  = -1;   // explicit colour
        s.color_letter = 0;
    }
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_COLOR;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = r;
    op.f2           = g;
    op.f3           = b;
    op.f4           = a;
    return op;
}

ipc::DiffOp FigureModel::set_series_color_letter(uint64_t figure_id,
                                                 uint32_t series_index,
                                                 char     letter)
{
    std::lock_guard lock(mu_);
    const bool      valid = format_colors::is_letter(letter);
    const Color     shade = format_colors::shade(letter);
    ipc::DiffOp     op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_COLOR;
    op.figure_id    = figure_id;
    op.series_index = series_index;

    auto it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        auto& s = it->second.series[series_index];
        if (valid)
        {
            s.color_r      = shade.r;
            s.color_g      = shade.g;
            s.color_b      = shade.b;
            s.color_a      = 1.0f;
            s.color_index  = -1;
            s.color_letter = static_cast<uint8_t>(letter);
        }
        op.f1 = s.color_r;
        op.f2 = s.color_g;
        op.f3 = s.color_b;
        op.f4 = s.color_a;
        if (s.color_letter != 0)
            op.str_val = std::string(1, static_cast<char>(s.color_letter));
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_palette_index(uint64_t figure_id,
                                                  uint32_t series_index,
                                                  int32_t  slot)
{
    std::lock_guard lock(mu_);
    ipc::DiffOp     op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_COLOR;
    op.figure_id    = figure_id;
    op.series_index = series_index;

    auto it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        auto& s = it->second.series[series_index];
        if (slot >= 0)
        {
            const Color c =
                palette::default_cycle[static_cast<size_t>(slot) % palette::default_cycle_size];
            s.color_r      = c.r;
            s.color_g      = c.g;
            s.color_b      = c.b;
            s.color_a      = 1.0f;
            s.color_index  = slot;
            s.color_letter = 0;
        }
        op.f1 = s.color_r;
        op.f2 = s.color_g;
        op.f3 = s.color_b;
        op.f4 = s.color_a;
        if (s.color_index >= 0)
            op.str_val = ipc::palette_slot_tag(s.color_index);
    }
    bump_revision();
    return op;
}

ipc::DiffOp FigureModel::set_series_visible(uint64_t figure_id, uint32_t series_index, bool visible)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].visible = visible;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_VISIBLE;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.bool_val     = visible;
    return op;
}

ipc::DiffOp FigureModel::set_line_width(uint64_t figure_id, uint32_t series_index, float width)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].line_width = width;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_LINE_WIDTH;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = width;
    return op;
}

ipc::DiffOp FigureModel::set_marker_size(uint64_t figure_id, uint32_t series_index, float size)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].marker_size = size;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_MARKER_SIZE;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = size;
    return op;
}

ipc::DiffOp FigureModel::set_series_line_style(uint64_t figure_id,
                                               uint32_t series_index,
                                               uint8_t  style)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].line_style = style;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_LINE_STYLE;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = style;
    return op;
}

ipc::DiffOp FigureModel::set_series_marker_style(uint64_t figure_id,
                                                 uint32_t series_index,
                                                 uint8_t  style)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].marker_style = style;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_MARKER_STYLE;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = style;
    return op;
}

ipc::DiffOp FigureModel::update_series_style_3d(
    uint64_t                                              figure_id,
    uint32_t                                              series_index,
    const std::function<void(ipc::SnapshotSeriesState&)>& edit)
{
    std::lock_guard          lock(mu_);
    ipc::SnapshotSeriesState current;
    auto                     it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        edit(it->second.series[series_index]);
        current = it->second.series[series_index];
    }
    bump_revision();

    ipc::DiffOp op;
    ipc::series_style_3d_to_op(current, op);
    op.figure_id    = figure_id;
    op.series_index = series_index;
    return op;
}

bool FigureModel::update_series_colormap(uint64_t figure_id,
                                         uint32_t series_index,
                                         const std::function<void(ipc::SnapshotSeriesState&)>& edit,
                                         ipc::DiffOp* op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || series_index >= it->second.series.size())
        return false;
    auto& ss = it->second.series[series_index];
    edit(ss);
    bump_revision();

    if (op_out)
    {
        *op_out = ipc::DiffOp{};
        ipc::series_colormap_to_op(ss, *op_out);
        op_out->figure_id    = figure_id;
        op_out->series_index = series_index;
    }
    return true;
}

bool FigureModel::set_series_color_values(uint64_t           figure_id,
                                          uint32_t           series_index,
                                          std::vector<float> values,
                                          ipc::DiffOp*       op_out)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || series_index >= it->second.series.size())
        return false;
    auto& ss        = it->second.series[series_index];
    ss.color_values = std::move(values);
    bump_revision();

    if (op_out)
    {
        *op_out              = ipc::series_color_values_to_op(ss);
        op_out->figure_id    = figure_id;
        op_out->series_index = series_index;
    }
    return true;
}

ipc::DiffOp FigureModel::update_axes_light_3d(
    uint64_t                                            figure_id,
    uint32_t                                            axes_index,
    const std::function<void(ipc::SnapshotAxisState&)>& edit)
{
    std::lock_guard        lock(mu_);
    ipc::SnapshotAxisState current;
    auto                   it = figures_.find(figure_id);
    if (it != figures_.end() && axes_index < it->second.axes.size())
    {
        edit(it->second.axes[axes_index]);
        current = it->second.axes[axes_index];
    }
    bump_revision();

    ipc::DiffOp op;
    ipc::axes_light_3d_to_op(current, op);
    op.figure_id  = figure_id;
    op.axes_index = axes_index;
    return op;
}

ipc::DiffOp FigureModel::set_opacity(uint64_t figure_id, uint32_t series_index, float opacity)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end() && series_index < it->second.series.size())
        it->second.series[series_index].opacity = opacity;
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_OPACITY;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    op.f1           = opacity;
    return op;
}

ipc::DiffOp FigureModel::remove_series(uint64_t figure_id, uint32_t series_index, bool* removed_out)
{
    std::lock_guard lock(mu_);
    auto            it      = figures_.find(figure_id);
    const bool      removed = it != figures_.end() && series_index < it->second.series.size();
    if (removed_out)
        *removed_out = removed;
    if (removed)
    {
        it->second.series.erase(it->second.series.begin() + series_index);
        bump_revision();
    }

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::REMOVE_SERIES;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    return op;
}

ipc::DiffOp FigureModel::set_series_data(uint64_t                  figure_id,
                                         uint32_t                  series_index,
                                         const std::vector<float>& data)
{
    std::lock_guard lock(mu_);
    auto            it         = figures_.find(figure_id);
    uint32_t        axes_index = 0;
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        auto&        series = it->second.series[series_index];
        const size_t stride = stride_for_series_type(series.type);
        axes_index          = series.axes_index;
        series.data         = data;
        series.point_count  = static_cast<uint32_t>(data.size() / stride);
        series.x_origin     = 0.0;   // publisher data holds absolute values
        series.y_origin     = 0.0;
    }
    bump_revision();

    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_DATA;
    op.figure_id    = figure_id;
    op.axes_index   = axes_index;
    op.series_index = series_index;
    op.data         = data;
    return op;
}

ipc::DiffOp FigureModel::set_series_origin(uint64_t figure_id,
                                           uint32_t series_index,
                                           double   x_origin,
                                           double   y_origin,
                                           bool*    ok_out)
{
    std::lock_guard lock(mu_);
    ipc::DiffOp     op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_DATA;
    op.figure_id    = figure_id;
    op.series_index = series_index;
    auto       it   = figures_.find(figure_id);
    const bool ok   = it != figures_.end() && series_index < it->second.series.size()
                    && stride_for_series_type(it->second.series[series_index].type) == 2;
    if (ok_out)
        *ok_out = ok;
    if (!ok)
        return op;
    auto& series    = it->second.series[series_index];
    series.x_origin = x_origin;
    series.y_origin = y_origin;
    bump_revision();
    op.axes_index = series.axes_index;
    op.data       = series.data;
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
    auto            it         = figures_.find(figure_id);
    uint32_t        axes_index = 0;
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        auto&        series = it->second.series[series_index];
        const size_t stride = stride_for_series_type(series.type);
        axes_index          = series.axes_index;
        auto& sd            = series.data;
        sd.insert(sd.end(), data.begin(), data.end());
        if (max_points > 0)
        {
            // Rolling window: keep only the newest max_points whole points.
            // Trimming in whole-point units keeps the interleaved layout aligned.
            const size_t max_floats = max_points * stride;
            if (sd.size() > max_floats)
            {
                size_t excess = sd.size() - max_floats;
                excess        = ((excess + stride - 1) / stride) * stride;
                excess        = std::min(excess, sd.size());
                sd.erase(sd.begin(), sd.begin() + static_cast<std::ptrdiff_t>(excess));
            }
        }
        series.point_count = static_cast<uint32_t>(sd.size() / stride);
    }
    bump_revision();

    // For the diff, we send the full updated data so agents get the complete state.
    // This is simpler than a partial append diff op and avoids ordering issues.
    ipc::DiffOp op;
    op.type         = ipc::DiffOp::Type::SET_SERIES_DATA;
    op.figure_id    = figure_id;
    op.axes_index   = axes_index;
    op.series_index = series_index;
    if (it != figures_.end() && series_index < it->second.series.size())
    {
        op.data = it->second.series[series_index].data;
        op.f1   = it->second.series[series_index].x_origin;
        op.f2   = it->second.series[series_index].y_origin;
    }
    return op;
}

ipc::DiffOp FigureModel::set_figure_title(uint64_t figure_id, const std::string& title)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end())
        it->second.title = title;
    bump_revision();

    ipc::DiffOp op;
    op.type      = ipc::DiffOp::Type::SET_FIGURE_TITLE;
    op.figure_id = figure_id;
    op.str_val   = title;
    return op;
}

ipc::DiffOp FigureModel::set_figure_suptitle(uint64_t figure_id, const std::string& text)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end())
        it->second.suptitle = text;
    bump_revision();
    return ipc::make_figure_suptitle_op(figure_id, text);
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
    auto it               = figures_.find(figure_id);
    if (it != figures_.end())
    {
        it->second.constrained_layout = fs.constrained_layout;
        it->second.share_x            = fs.share_x;
        it->second.share_y            = fs.share_y;
        merge_shared_limits(it->second);
    }
    bump_revision();
    return ipc::make_figure_layout_op(figure_id, fs);
}

namespace
{

// Share group of 2D axes slot `i` for a ShareAxes mode (Figure::share_x()
// grouping); SIZE_MAX when the mode shares nothing.
size_t share_group_key(uint8_t mode, size_t i, size_t cols)
{
    switch (static_cast<ShareAxes>(mode))
    {
        case ShareAxes::All:
            return 0;
        case ShareAxes::Row:
            return i / cols;
        case ShareAxes::Col:
            return i % cols;
        default:
            return SIZE_MAX;
    }
}

}   // namespace

void FigureModel::share_limits_from(FigureData& fd, uint32_t axes_index)
{
    if (axes_index >= fd.axes.size() || fd.axes[axes_index].is_3d)
        return;
    // twinx(): a twin's x axis is its host's.  It takes no grid slot and no
    // part in y sharing.
    auto x_owner = [&fd](size_t i) -> size_t
    {
        const int32_t h = fd.axes[i].twin_of;
        return (h >= 0 && static_cast<size_t>(h) < fd.axes.size()) ? static_cast<size_t>(h) : i;
    };
    auto& src = fd.axes[axes_index];
    if (x_owner(axes_index) != axes_index)
    {
        src.x_min = fd.axes[x_owner(axes_index)].x_min;
        src.x_max = fd.axes[x_owner(axes_index)].x_max;
    }
    const size_t cols  = static_cast<size_t>(std::max<int32_t>(1, fd.grid_cols));
    const size_t owner = x_owner(axes_index);
    const bool   twin  = owner != axes_index;
    auto         slot  = [&fd](size_t i) { return ipc::axes_grid_slot(fd.axes, i); };
    const size_t kx    = share_group_key(fd.share_x, slot(owner), cols);
    const size_t ky    = twin ? SIZE_MAX : share_group_key(fd.share_y, slot(axes_index), cols);
    for (size_t j = 0; j < fd.axes.size(); ++j)
    {
        auto& dst = fd.axes[j];
        if (j == axes_index || dst.is_3d)
            continue;
        const size_t oj = x_owner(j);
        if (oj == owner || (kx != SIZE_MAX && share_group_key(fd.share_x, slot(oj), cols) == kx))
        {
            dst.x_min = src.x_min;
            dst.x_max = src.x_max;
        }
        if (ky != SIZE_MAX && oj == j && share_group_key(fd.share_y, slot(j), cols) == ky)
        {
            dst.y_min = src.y_min;
            dst.y_max = src.y_max;
        }
    }
}

void FigureModel::merge_shared_limits(FigureData& fd)
{
    const size_t cols  = static_cast<size_t>(std::max<int32_t>(1, fd.grid_cols));
    auto         merge = [&](uint8_t mode, bool x)
    {
        for (size_t i = 0; i < fd.axes.size(); ++i)
        {
            const size_t k = share_group_key(mode, i, cols);
            if (k == SIZE_MAX || fd.axes[i].is_3d)
                continue;
            double lo = x ? fd.axes[i].x_min : fd.axes[i].y_min;
            double hi = x ? fd.axes[i].x_max : fd.axes[i].y_max;
            for (size_t j = 0; j < fd.axes.size(); ++j)
            {
                if (fd.axes[j].is_3d || share_group_key(mode, j, cols) != k)
                    continue;
                lo = std::min(lo, x ? fd.axes[j].x_min : fd.axes[j].y_min);
                hi = std::max(hi, x ? fd.axes[j].x_max : fd.axes[j].y_max);
            }
            for (size_t j = 0; j < fd.axes.size(); ++j)
            {
                if (fd.axes[j].is_3d || share_group_key(mode, j, cols) != k)
                    continue;
                (x ? fd.axes[j].x_min : fd.axes[j].y_min) = lo;
                (x ? fd.axes[j].x_max : fd.axes[j].y_max) = hi;
            }
        }
    };
    merge(fd.share_x, true);
    merge(fd.share_y, false);
}

void FigureModel::set_live_fps(uint64_t figure_id, float fps)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it != figures_.end())
        it->second.live_fps = fps;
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
        fd.id                 = id;
        fd.title              = fig.title;
        fd.width              = fig.width;
        fd.height             = fig.height;
        fd.grid_rows          = fig.grid_rows;
        fd.grid_cols          = fig.grid_cols;
        fd.live_fps           = fig.live_fps;
        fd.legend_position    = fig.legend_position;
        fd.suptitle           = fig.suptitle;
        fd.constrained_layout = fig.constrained_layout;
        fd.share_x            = fig.share_x;
        fd.share_y            = fig.share_y;
        fd.style              = fig.style;
        fd.axes               = fig.axes;
        fd.series             = fig.series;
        figures_[id]          = std::move(fd);
        figure_order_.push_back(id);
        ids.push_back(id);
    }
    bump_revision();
    return ids;
}

// --- Snapshot ---

ipc::StateSnapshotPayload FigureModel::snapshot() const
{
    std::lock_guard           lock(mu_);
    ipc::StateSnapshotPayload snap;
    snap.revision   = revision_;
    snap.session_id = 1;   // single session
    for (auto id : figure_order_)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
            continue;
        const auto&              fd = it->second;
        ipc::SnapshotFigureState fig;
        fig.figure_id          = fd.id;
        fig.title              = fd.title;
        fig.width              = fd.width;
        fig.height             = fd.height;
        fig.grid_rows          = fd.grid_rows;
        fig.grid_cols          = fd.grid_cols;
        fig.live_fps           = fd.live_fps;
        fig.legend_position    = fd.legend_position;
        fig.suptitle           = fd.suptitle;
        fig.constrained_layout = fd.constrained_layout;
        fig.share_x            = fd.share_x;
        fig.share_y            = fd.share_y;
        fig.style              = fd.style;
        fig.axes               = fd.axes;
        fig.series             = fd.series;
        snap.figures.push_back(std::move(fig));
    }
    snap.knobs = knobs_;
    return snap;
}

ipc::StateSnapshotPayload FigureModel::snapshot(const std::vector<uint64_t>& figure_ids) const
{
    std::lock_guard           lock(mu_);
    ipc::StateSnapshotPayload snap;
    snap.revision   = revision_;
    snap.session_id = 1;
    for (auto id : figure_ids)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
            continue;
        const auto&              fd = it->second;
        ipc::SnapshotFigureState fig;
        fig.figure_id          = fd.id;
        fig.title              = fd.title;
        fig.width              = fd.width;
        fig.height             = fd.height;
        fig.grid_rows          = fd.grid_rows;
        fig.grid_cols          = fd.grid_cols;
        fig.live_fps           = fd.live_fps;
        fig.legend_position    = fd.legend_position;
        fig.suptitle           = fd.suptitle;
        fig.constrained_layout = fd.constrained_layout;
        fig.share_x            = fd.share_x;
        fig.share_y            = fd.share_y;
        fig.style              = fd.style;
        fig.axes               = fd.axes;
        fig.series             = fd.series;
        snap.figures.push_back(std::move(fig));
    }
    snap.knobs = knobs_;
    return snap;
}

// --- Apply diff ---

bool FigureModel::apply_diff_op(const ipc::DiffOp& op)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(op.figure_id);

    switch (op.type)
    {
        case ipc::DiffOp::Type::SET_AXIS_LIMITS:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].x_min = op.f1;
            it->second.axes[op.axes_index].x_max = op.f2;
            it->second.axes[op.axes_index].y_min = op.f3;
            it->second.axes[op.axes_index].y_max = op.f4;
            share_limits_from(it->second, op.axes_index);
            break;

        case ipc::DiffOp::Type::SET_SERIES_COLOR:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].color_r = op.f1;
            it->second.series[op.series_index].color_g = op.f2;
            it->second.series[op.series_index].color_b = op.f3;
            it->second.series[op.series_index].color_a = op.f4;
            // A palette slot tag ("C3") keeps the colour theme-aware.
            it->second.series[op.series_index].color_index =
                ipc::parse_palette_slot_tag(op.str_val);
            // So does a format letter in str_val.
            it->second.series[op.series_index].color_letter =
                (op.str_val.size() == 1 && format_colors::is_letter(op.str_val[0]))
                    ? static_cast<uint8_t>(op.str_val[0])
                    : 0;
            break;

        case ipc::DiffOp::Type::SET_SERIES_VISIBLE:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].visible = op.bool_val;
            break;

        case ipc::DiffOp::Type::SET_FIGURE_TITLE:
            if (it == figures_.end())
                return false;
            it->second.title = op.str_val;
            break;

        case ipc::DiffOp::Type::SET_GRID_VISIBLE:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].grid_visible = op.bool_val;
            break;

        case ipc::DiffOp::Type::SET_AXIS_TICKS:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            if (!ipc::axis_ticks_from_op(op, it->second.axes[op.axes_index]))
                return false;
            break;

        case ipc::DiffOp::Type::SET_COLORBAR_VISIBLE:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].colorbar_visible = op.bool_val;
            break;

        case ipc::DiffOp::Type::SET_COLORBAR_LABEL:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].colorbar_label = op.str_val;
            break;

        case ipc::DiffOp::Type::SET_LINE_WIDTH:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].line_width = op.f1;
            break;

        case ipc::DiffOp::Type::SET_MARKER_SIZE:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].marker_size = op.f1;
            break;

        case ipc::DiffOp::Type::SET_OPACITY:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].opacity = op.f1;
            break;

        case ipc::DiffOp::Type::SET_SERIES_DATA:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].data = op.data;
            it->second.series[op.series_index].point_count =
                static_cast<uint32_t>(op.data.size() / 2);
            it->second.series[op.series_index].x_origin = op.f1;   // 2D data origins
            it->second.series[op.series_index].y_origin = op.f2;
            break;

        case ipc::DiffOp::Type::SET_AXIS_XLABEL:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].x_label = op.str_val;
            break;

        case ipc::DiffOp::Type::SET_AXIS_YLABEL:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].y_label = op.str_val;
            break;

        case ipc::DiffOp::Type::SET_AXIS_TITLE:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            it->second.axes[op.axes_index].title = op.str_val;
            break;

        case ipc::DiffOp::Type::SET_SERIES_LABEL:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            it->second.series[op.series_index].name = op.str_val;
            break;

        case ipc::DiffOp::Type::ADD_ANNOTATION:
        case ipc::DiffOp::Type::SET_ANNOTATION:
        case ipc::DiffOp::Type::CLEAR_ANNOTATIONS:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            if (!ipc::apply_annotation_op(it->second.axes[op.axes_index].annotations, op))
                return false;
            break;

        case ipc::DiffOp::Type::SET_AXIS_SCALE:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            ipc::apply_axis_scale_op(it->second.axes[op.axes_index], op);
            break;

        case ipc::DiffOp::Type::SET_LEGEND_POSITION:
            if (it == figures_.end())
                return false;
            it->second.legend_position =
                ipc::legend_position_to_wire(ipc::legend_position_from_wire(op.f1));
            break;

        case ipc::DiffOp::Type::SET_SERIES_STYLE_3D:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            ipc::series_style_3d_from_op(op, it->second.series[op.series_index]);
            break;

        case ipc::DiffOp::Type::SET_SERIES_COLORMAP:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            ipc::series_colormap_from_op(op, it->second.series[op.series_index]);
            break;

        case ipc::DiffOp::Type::SET_SERIES_COLOR_VALUES:
            if (it == figures_.end() || op.series_index >= it->second.series.size()
                || op.data.size() > ipc::MAX_COLOR_VALUES)
                return false;
            it->second.series[op.series_index].color_values = op.data;
            break;

        case ipc::DiffOp::Type::SET_AXES_LIGHT_3D:
            if (it == figures_.end() || op.axes_index >= it->second.axes.size())
                return false;
            ipc::axes_light_3d_from_op(op, it->second.axes[op.axes_index]);
            break;

        case ipc::DiffOp::Type::SET_FIGURE_SUPTITLE:
        case ipc::DiffOp::Type::SET_FIGURE_LAYOUT:
        {
            if (it == figures_.end())
                return false;
            ipc::SnapshotFigureState fs;
            fs.suptitle           = it->second.suptitle;
            fs.constrained_layout = it->second.constrained_layout;
            fs.share_x            = it->second.share_x;
            fs.share_y            = it->second.share_y;
            ipc::apply_figure_layout_op(fs, op);
            it->second.suptitle           = fs.suptitle;
            it->second.constrained_layout = fs.constrained_layout;
            it->second.share_x            = fs.share_x;
            it->second.share_y            = fs.share_y;
            if (op.type == ipc::DiffOp::Type::SET_FIGURE_LAYOUT)
                merge_shared_limits(it->second);
            break;
        }

        case ipc::DiffOp::Type::SET_SERIES_LINE_STYLE:
        {
            const uint8_t v = ipc::style_wire_from_double(op.f1, ipc::LINE_STYLE_WIRE_MAX);
            if (it == figures_.end() || op.series_index >= it->second.series.size()
                || v == ipc::SERIES_STYLE_UNSET)
                return false;
            it->second.series[op.series_index].line_style = v;
            break;
        }

        case ipc::DiffOp::Type::SET_SERIES_MARKER_STYLE:
        {
            const uint8_t v = ipc::style_wire_from_double(op.f1, ipc::MARKER_STYLE_WIRE_MAX);
            if (it == figures_.end() || op.series_index >= it->second.series.size()
                || v == ipc::SERIES_STYLE_UNSET)
                return false;
            it->second.series[op.series_index].marker_style = v;
            break;
        }

        case ipc::DiffOp::Type::SET_FIGURE_STYLE:
            if (it == figures_.end()
                || !ipc::restyle_snapshot(it->second.style,
                                          it->second.axes,
                                          it->second.series,
                                          op.str_val))
                return false;
            break;

        case ipc::DiffOp::Type::SET_SERIES_CATEGORIES:
        {
            std::vector<std::string> names;
            if (it == figures_.end() || op.series_index >= it->second.series.size()
                || !ipc::categories_from_op(op, names))
                return false;
            it->second.series[op.series_index].categories = std::move(names);
            break;
        }

        case ipc::DiffOp::Type::SET_SERIES_DRAW_STYLE:
            if (it == figures_.end() || op.series_index >= it->second.series.size())
                return false;
            ipc::apply_series_draw_style_op(it->second.series[op.series_index], op);
            break;

        case ipc::DiffOp::Type::SET_KNOB_VALUE:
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

        case ipc::DiffOp::Type::ADD_FIGURE:
        case ipc::DiffOp::Type::REMOVE_FIGURE:
        default:
            return false;
    }

    bump_revision();
    return true;
}

// --- Queries ---

ipc::Revision FigureModel::revision() const
{
    std::lock_guard lock(mu_);
    return revision_;
}

// --- Document figures ---

bool FigureModel::attach_document(uint64_t figure_id, ipc::FigureDocument document)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    document.figure_id  = figure_id;
    it->second.document = std::move(document);
    it->second.axes.clear();
    it->second.series.clear();
    bump_revision();
    return true;
}

bool FigureModel::set_document_properties(uint64_t figure_id, std::vector<uint8_t> doc)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.document)
        return false;
    it->second.document->doc = std::move(doc);
    bump_revision();
    return true;
}

bool FigureModel::store_document_samples(uint64_t figure_id, ipc::FigureSamples samples)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.document)
        return false;
    it->second.document->store(std::move(samples));
    bump_revision();
    return true;
}

bool FigureModel::is_document_figure(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && it->second.document.has_value();
}

std::vector<ipc::FigureDocument> FigureModel::documents(
    const std::vector<uint64_t>& figure_ids) const
{
    std::lock_guard                  lock(mu_);
    std::vector<ipc::FigureDocument> out;
    for (uint64_t id : figure_ids)
    {
        auto it = figures_.find(id);
        if (it != figures_.end() && it->second.document)
            out.push_back(*it->second.document);
    }
    return out;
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

std::string FigureModel::series_type(uint64_t figure_id, uint32_t series_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || series_index >= it->second.series.size())
        return {};
    return it->second.series[series_index].type;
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
    if (it == figures_.end() || axes_index >= it->second.axes.size())
        return false;
    const auto& ax = it->second.axes[axes_index];
    x_min          = ax.x_min;
    x_max          = ax.x_max;
    y_min          = ax.y_min;
    y_max          = ax.y_max;
    return true;
}

}   // namespace spectra::daemon
