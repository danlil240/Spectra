#pragma once

// Builds a live spectra::Figure from a SnapshotFigureState.  The window
// (spectra-window) no longer does: it builds figures from documents.  The
// backend's FigureModel still does, for the series and axes clients create
// with the old requests (REQ_ADD_SERIES and its data in the snapshot layout of
// figure_snapshot.hpp), until clients send documents.
//
// Which cached series land in which live axes slot must agree with
// locate_live_series() (live_series_index.hpp): both go through
// series_is_built().

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "../ipc/annotation_state.hpp"
#include "../ipc/axes_format_state.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/message.hpp"
#include "../ipc/series_style_state.hpp"
#include "../ipc/style3d_state.hpp"
#include "live_series_index.hpp"
#include "ui/app/figure_snapshot.hpp"

namespace spectra::agent
{

// Upper bound on the grid dimensions accepted from a snapshot.
constexpr int32_t MAX_GRID_DIM = 1024;

// Apply a snapshot series colour.  An auto-coloured series (color_index >= 0)
// keeps following this window's data palette and a format-letter series
// (color_letter, e.g. "r--") this window's theme; otherwise the colour is explicit.
inline void apply_snapshot_color(Series& s, const ipc::SnapshotSeriesState& ss)
{
    if (ss.color_index >= 0)
        s.set_auto_color_index(ss.color_index);
    else if (format_colors::is_letter(static_cast<char>(ss.color_letter)))
        s.set_color_letter(static_cast<char>(ss.color_letter));
    else
        s.color({ss.color_r, ss.color_g, ss.color_b, ss.color_a});
}

// Resolve an axes index of the snapshot on a live Figure. 2D axes live in
// axes(); 3D axes are created by subplot3d() and only exist in all_axes().
// With the snapshot, a twinx() twin resolves to its live host's twin() and
// other axes to their grid slot (twins take none); without it the index is
// the slot.
inline AxesBase* live_axes_at(Figure&                         fig,
                              uint32_t                        index,
                              const ipc::SnapshotFigureState* snap = nullptr)
{
    if (snap && index < snap->axes.size())
    {
        const int32_t host = snap->axes[index].twin_of;
        if (host >= 0)
        {
            if (static_cast<uint32_t>(host) >= index)
                return nullptr;
            auto* h = dynamic_cast<Axes*>(live_axes_at(fig, static_cast<uint32_t>(host), snap));
            return h ? h->twin() : nullptr;
        }
        index = static_cast<uint32_t>(ipc::axes_grid_slot(snap->axes, index));
    }
    if (index < fig.axes().size() && fig.axes()[index])
        return fig.axes_mut()[index].get();
    if (index < fig.all_axes().size() && fig.all_axes()[index])
        return fig.all_axes_mut()[index].get();
    return nullptr;
}

// Apply the snapshot's line / marker style (e.g. from a format string "r--o");
// unset fields keep the series type's default.
inline void apply_snapshot_line_marker_style(Series& s, const ipc::SnapshotSeriesState& ss)
{
    LineStyle ls{};
    if (ipc::line_style_from_wire(ss.line_style, ls))
        s.line_style(ls);
    MarkerStyle ms{};
    if (ipc::marker_style_from_wire(ss.marker_style, ms))
        s.marker_style(ms);
}

// Style shared by every series type.
inline void apply_snapshot_common(Series& s, const ipc::SnapshotSeriesState& ss)
{
    apply_snapshot_color(s, ss);
    apply_snapshot_line_marker_style(s, ss);
    s.visible(ss.visible);
    s.opacity(ss.opacity);
    if (!ss.name.empty())
        s.label(ss.name);
}

inline void add_3d_series(Axes3D& ax3d, const ipc::SnapshotSeriesState& ss)
{
    // Unpack XYZ stride-3 data
    std::vector<float> xs;
    std::vector<float> ys;
    std::vector<float> zs;
    for (size_t j = 0; j + 2 < ss.data.size(); j += 3)
    {
        xs.push_back(ss.data[j]);
        ys.push_back(ss.data[j + 1]);
        zs.push_back(ss.data[j + 2]);
    }

    if (ss.type == "scatter3d")
    {
        auto& s = ax3d.scatter3d(xs, ys, zs);
        apply_snapshot_common(s, ss);
        s.size(ss.marker_size);
        ipc::apply_series_style_3d(s, ss);
        ipc::apply_series_colormap(s, ss);
    }
    else if (ss.type == "surface")
    {
        // SurfaceSeries expects 1D grid vectors (unique sorted X, Y)
        // plus a rows*cols Z array.  The IPC data is raveled meshgrid
        // (all X, all Y, all Z each of length rows*cols).
        // Reconstruct 1D grids by extracting unique sorted values.
        auto               near = [](float a, float b) { return std::abs(a - b) < 1e-6f; };
        std::vector<float> ux(xs.begin(), xs.end());
        std::vector<float> uy(ys.begin(), ys.end());
        std::sort(ux.begin(), ux.end());
        ux.erase(std::unique(ux.begin(), ux.end(), near), ux.end());
        std::sort(uy.begin(), uy.end());
        uy.erase(std::unique(uy.begin(), uy.end(), near), uy.end());

        // Reorder Z into row-major (y-row, x-col) order expected by SurfaceSeries
        size_t             ncols = ux.size();
        size_t             nrows = uy.size();
        std::vector<float> z_grid(nrows * ncols, 0.0f);
        for (size_t k = 0; k < xs.size(); ++k)
        {
            auto cit = std::lower_bound(ux.begin(), ux.end(), xs[k] - 1e-6f);
            auto ci  = static_cast<size_t>(std::distance(ux.begin(), cit));
            if (ci >= ncols)
                ci = ncols - 1;
            auto rit = std::lower_bound(uy.begin(), uy.end(), ys[k] - 1e-6f);
            auto ri  = static_cast<size_t>(std::distance(uy.begin(), rit));
            if (ri >= nrows)
                ri = nrows - 1;
            z_grid[ri * ncols + ci] = zs[k];
        }

        auto& s = ax3d.surface(ux, uy, z_grid);
        apply_snapshot_common(s, ss);
        ipc::apply_series_style_3d(s, ss);
        ipc::apply_series_colormap(s, ss);
    }
    else   // "line3d", and "mesh" (vertices + indices are not sent; drawn as a line)
    {
        auto& s = ax3d.line3d(xs, ys, zs);
        apply_snapshot_common(s, ss);
        s.width(ss.line_width);
        ipc::apply_series_style_3d(s, ss);
    }
}

inline void add_2d_series(Axes& ax, const ipc::SnapshotSeriesState& ss)
{
    if (is_stats_series_type(ss.type))
    {
        Series* s = add_stats_series_from_snapshot(ax, ss);
        if (!s)
        {
            // Malformed payload: keep the slot so later series still line up
            // with the figure-wide indices the daemon uses, but draw nothing.
            ax.line().visible(false);
            return;
        }
        s->x_offset(ss.x_origin).y_offset(ss.y_origin);
        apply_snapshot_common(*s, ss);
        ipc::apply_series_colormap(*s, ss);   // image / contour
        return;
    }

    std::vector<float> xs;
    std::vector<float> ys;
    for (size_t j = 0; j + 1 < ss.data.size(); j += 2)
    {
        xs.push_back(ss.data[j]);
        ys.push_back(ss.data[j + 1]);
    }
    if (ss.type == "scatter")
    {
        auto& s = ax.scatter(xs, ys);
        s.x_offset(ss.x_origin).y_offset(ss.y_origin);
        apply_snapshot_common(s, ss);
        s.size(ss.marker_size);
        ipc::apply_series_colormap(s, ss);
    }
    else
    {
        auto& s = ax.line(xs, ys);
        s.x_offset(ss.x_origin).y_offset(ss.y_origin);
        apply_snapshot_common(s, ss);
        s.width(ss.line_width);
        ipc::apply_series_draw_style(s, ss.draw_style, ss.dense_mode);
    }
}

// ─── Replace a live 2D axes' text annotations with a snapshot list ──────────
inline void sync_live_annotations(Axes& ax, const std::vector<ipc::SnapshotAnnotationState>& list)
{
    ax.clear_annotations();
    for (const auto& a : list)
        ipc::apply_annotation_state(ax.text(a.x, a.y, a.text), a);
}

// ─── Build a real Figure from a SnapshotFigureState ──────────────────────────
// ─── Give a new axes its snapshot state ──────────────────────────────────────
inline void apply_axes_state(Axes& ax, const ipc::SnapshotAxisState& sa)
{
    ax.xlim(sa.x_min, sa.x_max);
    ax.ylim(sa.y_min, sa.y_max);
    ax.grid(sa.grid_visible);
    ax.show_colorbar(sa.colorbar_visible);
    ax.set_colorbar_label(sa.colorbar_label);
    if (!sa.x_label.empty())
        ax.xlabel(sa.x_label);
    if (!sa.y_label.empty())
        ax.ylabel(sa.y_label);
    if (!sa.title.empty())
        ax.title(sa.title);
    ipc::apply_axis_format_state(ax, sa);
    ipc::apply_axis_ticks_state(ax, sa);
    sync_live_annotations(ax, sa.annotations);
}

inline void apply_axes_state(Axes3D& ax3d, const ipc::SnapshotAxisState& sa)
{
    ax3d.xlim(sa.x_min, sa.x_max);
    ax3d.ylim(sa.y_min, sa.y_max);
    ax3d.zlim(sa.z_min, sa.z_max);
    ax3d.grid(sa.grid_visible);
    ax3d.show_colorbar(sa.colorbar_visible);
    ax3d.set_colorbar_label(sa.colorbar_label);
    if (!sa.x_label.empty())
        ax3d.xlabel(sa.x_label);
    if (!sa.y_label.empty())
        ax3d.ylabel(sa.y_label);
    if (!sa.title.empty())
        ax3d.title(sa.title);
    ipc::apply_axes_light_3d(ax3d, sa);
}

// A twinx() twin: its own y state only (its x axis is its host's).
inline void apply_twin_state(Axes& tw, const ipc::SnapshotAxisState& sa)
{
    tw.ylim(sa.y_min, sa.y_max);
    if (!sa.y_label.empty())
        tw.ylabel(sa.y_label);
    tw.yscale(static_cast<ScaleType>(sa.y_scale));
    tw.yaxis_datetime(sa.y_datetime);
    ipc::apply_axis_ticks_state(tw, sa);
    tw.clear_xticks();
    sync_live_annotations(tw, sa.annotations);
}

inline std::unique_ptr<Figure> build_figure_from_snapshot(const ipc::SnapshotFigureState& snap,
                                                          uint32_t override_width  = 0,
                                                          uint32_t override_height = 0)
{
    FigureConfig cfg;
    // Prefer an explicit override (current swapchain size on rebuild), then
    // the size the figure was created with, then the shared default.
    if (override_width > 0)
        cfg.width = override_width;
    else if (snap.width > 0)
        cfg.width = snap.width;
    if (override_height > 0)
        cfg.height = override_height;
    else if (snap.height > 0)
        cfg.height = snap.height;
    auto fig = std::make_unique<Figure>(cfg);
    // Plot style first: the axes created below take it (Figure::subplot), and
    // the snapshot's own axes / series state then applies on top.
    if (!snap.style.empty())
        fig->apply_style(snap.style);

    int rows = std::clamp(snap.grid_rows, int32_t(1), MAX_GRID_DIM);
    int cols = std::clamp(snap.grid_cols, int32_t(1), MAX_GRID_DIM);

    const size_t num_axes = built_axes_count(snap);
    // twinx() twins take no grid slot.
    const size_t num_slots = num_axes > 0 ? ipc::axes_grid_slot(snap.axes, num_axes - 1) + 1 : 0;
    // Figure::subplot()/subplot3d() throw std::out_of_range when the index
    // exceeds rows*cols. The cached grid can lag behind the axes list (e.g. an
    // ADD_AXES from an older daemon without grid info), so grow it to fit.
    while (static_cast<size_t>(rows) * static_cast<size_t>(cols) < num_slots)
        ++rows;
    for (size_t i = 0; i < num_axes; ++i)
    {
        const auto axes_index = static_cast<uint32_t>(i);
        const int  slot       = static_cast<int>(ipc::axes_grid_slot(snap.axes, i)) + 1;
        // A twin: its host's twinx(), with the twin's own y state only (its x
        // axis is the host's).
        if (i < snap.axes.size() && snap.axes[i].twin_of >= 0)
        {
            auto* host =
                snap.axes[i].twin_of < static_cast<int32_t>(i)
                    ? dynamic_cast<Axes*>(
                          live_axes_at(*fig, static_cast<uint32_t>(snap.axes[i].twin_of), &snap))
                    : nullptr;
            if (host && !host->is_twin())
                apply_twin_state(host->twinx(), snap.axes[i]);
        }
        else if (built_axes_is_3d(snap, axes_index))
            apply_axes_state(fig->subplot3d(rows, cols, slot), snap.axes[i]);
        else
        {
            auto& ax = fig->subplot(rows, cols, slot);
            if (i < snap.axes.size())
                apply_axes_state(ax, snap.axes[i]);
        }

        // Add the series that belong to this axes, in snapshot order.  A series
        // whose dimensionality does not match the axes is skipped here and by
        // locate_live_series() alike.
        for (const auto& ss : snap.series)
        {
            if (ss.axes_index != axes_index || !series_is_built(snap, ss))
                continue;
            auto* live = live_axes_at(*fig, axes_index, &snap);
            if (auto* ax3d = dynamic_cast<Axes3D*>(live))
                add_3d_series(*ax3d, ss);
            else if (auto* ax2d = dynamic_cast<Axes*>(live))
                add_2d_series(*ax2d, ss);
        }
    }

    fig->legend().position = ipc::legend_position_from_wire(snap.legend_position);
    // Suptitle, constrained layout and shared axes (after the axes exist).
    ipc::apply_figure_layout_state(*fig, snap);

    // Apply live streaming FPS from snapshot
    if (snap.live_fps > 0.0f)
    {
        fig->anim_.live_streaming = true;
        fig->anim_.fps            = snap.live_fps;
    }

    return fig;
}

}   // namespace spectra::agent
