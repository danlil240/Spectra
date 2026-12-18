#pragma once
// Applies a STATE_DIFF op to a live Figure: the window's fast path for an op
// that does not change the figure's structure, and the backend's way of
// keeping its own Figure of each figure (whose document the windows get) in
// step with the FigureModel.

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include "../ipc/annotation_state.hpp"
#include "../ipc/axes_format_state.hpp"
#include "../ipc/message.hpp"
#include "../ipc/style_state.hpp"
#include "../ipc/style3d_state.hpp"
#include "live_series_index.hpp"
#include "snapshot_figure_builder.hpp"

namespace spectra::agent
{

// ─── Apply a DiffOp directly to a live Figure object ─────────────────────────
// @p base is the axes the op names (op.axes_index), @p series the series
// (op.series_index); either may be null when the op names none or it does
// not exist.
inline void apply_diff_op_to(spectra::Figure&            fig,
                             const spectra::ipc::DiffOp& op,
                             spectra::AxesBase*          base,
                             spectra::Series*            series)
{
    auto  find_live_series = [series]() { return series; };
    auto* ax2d             = dynamic_cast<spectra::Axes*>(base);
    auto* ax3d             = dynamic_cast<spectra::Axes3D*>(base);

    switch (op.type)
    {
        case spectra::ipc::DiffOp::Type::SET_AXIS_LIMITS:
            if (ax2d)
            {
                if (!ax2d->is_twin())   // a twin's x axis is its host's
                    ax2d->xlim(op.f1, op.f2);
                ax2d->ylim(op.f3, op.f4);
            }
            else if (ax3d)
            {
                ax3d->xlim(op.f1, op.f2);
                ax3d->ylim(op.f3, op.f4);
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_TICKS:
            if (ax2d)
            {
                spectra::ipc::SnapshotAxisState sa;
                if (spectra::ipc::axis_ticks_from_op(op, sa))
                {
                    // Apply only the axis the op addresses.
                    if (op.f1 == 0.0)
                    {
                        if (sa.xticks_set)
                            ax2d->xticks(sa.xtick_positions, sa.xtick_labels);
                        else
                            ax2d->clear_xticks();
                    }
                    else if (sa.yticks_set)
                        ax2d->yticks(sa.ytick_positions, sa.ytick_labels);
                    else
                        ax2d->clear_yticks();
                }
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_COLORBAR_VISIBLE:
            if (base)
                base->show_colorbar(op.bool_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_COLORBAR_LABEL:
            if (base)
                base->set_colorbar_label(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_GRID_VISIBLE:
            if (ax2d)
                ax2d->grid(op.bool_val);
            else if (base)
                base->grid(op.bool_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_ZLIMITS:
            if (ax3d)
                ax3d->zlim(op.f1, op.f2);
            break;
        case spectra::ipc::DiffOp::Type::ADD_SERIES:
            // Normally handled by a full rebuild from the cache. Add a placeholder
            // so the slot exists; SET_SERIES_DATA fills it in.
            if (ax3d)
            {
                if (op.str_val == "scatter3d")
                    ax3d->scatter3d({}, {}, {});
                else if (op.str_val == "surface")
                    ax3d->surface({}, {}, {});
                else
                    ax3d->line3d({}, {}, {});
            }
            else if (ax2d)
            {
                if (op.str_val == "scatter")
                    ax2d->scatter({}, {});
                else
                    ax2d->line({}, {});
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_DATA:
            if (auto* s = find_live_series())
            {
                if (auto* line3d = dynamic_cast<spectra::LineSeries3D*>(s))
                {
                    size_t             n = op.data.size() / 3;
                    std::vector<float> xv(n);
                    std::vector<float> yv(n);
                    std::vector<float> zv(n);
                    for (size_t i = 0; i < n; ++i)
                    {
                        xv[i] = op.data[i * 3];
                        yv[i] = op.data[i * 3 + 1];
                        zv[i] = op.data[i * 3 + 2];
                    }
                    line3d->set_x(xv);
                    line3d->set_y(yv);
                    line3d->set_z(zv);
                }
                else if (auto* scatter3d = dynamic_cast<spectra::ScatterSeries3D*>(s))
                {
                    size_t             n = op.data.size() / 3;
                    std::vector<float> xv(n);
                    std::vector<float> yv(n);
                    std::vector<float> zv(n);
                    for (size_t i = 0; i < n; ++i)
                    {
                        xv[i] = op.data[i * 3];
                        yv[i] = op.data[i * 3 + 1];
                        zv[i] = op.data[i * 3 + 2];
                    }
                    scatter3d->set_x(xv);
                    scatter3d->set_y(yv);
                    scatter3d->set_z(zv);
                }
                else if (auto* line = dynamic_cast<spectra::LineSeries*>(s))
                {
                    size_t             n = op.data.size() / 2;
                    std::vector<float> xv(n);
                    std::vector<float> yv(n);
                    for (size_t i = 0; i < n; ++i)
                    {
                        xv[i] = op.data[i * 2];
                        yv[i] = op.data[i * 2 + 1];
                    }
                    line->set_x(xv);
                    line->set_y(yv);
                    line->x_offset(op.f1).y_offset(op.f2);
                }
                else if (auto* scatter = dynamic_cast<spectra::ScatterSeries*>(s))
                {
                    size_t             n = op.data.size() / 2;
                    std::vector<float> xv(n);
                    std::vector<float> yv(n);
                    for (size_t i = 0; i < n; ++i)
                    {
                        xv[i] = op.data[i * 2];
                        yv[i] = op.data[i * 2 + 1];
                    }
                    scatter->set_x(xv);
                    scatter->set_y(yv);
                    scatter->x_offset(op.f1).y_offset(op.f2);
                }
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_LABEL:
            if (auto* s = find_live_series())
                s->label(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_COLOR:
            if (auto* s = find_live_series())
            {
                // A format letter in str_val is re-resolved for this window's theme.
                const int32_t slot = spectra::ipc::parse_palette_slot_tag(op.str_val);
                if (slot >= 0)
                    s->set_auto_color_index(slot);   // resolved from this window's palette
                else if (op.str_val.size() == 1 && spectra::format_colors::is_letter(op.str_val[0]))
                    s->set_color_letter(op.str_val[0]);
                else
                    s->color(spectra::Color(static_cast<float>(op.f1),
                                            static_cast<float>(op.f2),
                                            static_cast<float>(op.f3),
                                            static_cast<float>(op.f4)));
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_VISIBLE:
            if (auto* s = find_live_series())
                s->visible(op.bool_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_OPACITY:
            if (auto* s = find_live_series())
                s->opacity(static_cast<float>(op.f1));
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_DRAW_STYLE:
            if (auto* line = dynamic_cast<spectra::LineSeries*>(find_live_series()))
                spectra::ipc::apply_series_draw_style(
                    *line,
                    spectra::ipc::draw_style_to_wire(spectra::ipc::draw_style_from_wire(op.f1)),
                    spectra::ipc::dense_mode_to_wire(spectra::ipc::dense_mode_from_wire(op.f2)));
            break;
        case spectra::ipc::DiffOp::Type::SET_LINE_WIDTH:
            if (auto* s = find_live_series())
            {
                if (auto* line = dynamic_cast<spectra::LineSeries*>(s))
                    line->width(static_cast<float>(op.f1));
                else if (auto* line3d = dynamic_cast<spectra::LineSeries3D*>(s))
                    line3d->width(static_cast<float>(op.f1));
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_MARKER_SIZE:
            if (auto* s = find_live_series())
            {
                if (auto* scatter = dynamic_cast<spectra::ScatterSeries*>(s))
                    scatter->size(static_cast<float>(op.f1));
                else if (auto* scatter3d = dynamic_cast<spectra::ScatterSeries3D*>(s))
                    scatter3d->size(static_cast<float>(op.f1));
                else
                    s->marker_size(static_cast<float>(op.f1));
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_LINE_STYLE:
        {
            spectra::LineStyle ls{};
            auto*              s = find_live_series();
            if (s
                && spectra::ipc::line_style_from_wire(
                    spectra::ipc::style_wire_from_double(op.f1, spectra::ipc::LINE_STYLE_WIRE_MAX),
                    ls))
                s->line_style(ls);
            break;
        }
        case spectra::ipc::DiffOp::Type::SET_SERIES_MARKER_STYLE:
        {
            spectra::MarkerStyle ms{};
            auto*                s = find_live_series();
            if (s
                && spectra::ipc::marker_style_from_wire(
                    spectra::ipc::style_wire_from_double(op.f1,
                                                         spectra::ipc::MARKER_STYLE_WIRE_MAX),
                    ms))
                s->marker_style(ms);
            break;
        }
        case spectra::ipc::DiffOp::Type::SET_SERIES_STYLE_3D:
            if (auto* s = find_live_series())
            {
                spectra::ipc::SnapshotSeriesState ss;
                spectra::ipc::series_style_3d_from_op(op, ss);
                spectra::ipc::apply_series_style_3d(*s, ss);
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_COLORMAP:
            if (auto* s = find_live_series())
            {
                spectra::ipc::SnapshotSeriesState ss;
                spectra::ipc::series_colormap_from_op(op, ss);
                spectra::ipc::apply_series_colormap(*s, ss);
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_SERIES_COLOR_VALUES:
            if (auto* s = find_live_series())
                spectra::ipc::apply_series_color_values(*s, op.data);
            break;
        case spectra::ipc::DiffOp::Type::SET_AXES_LIGHT_3D:
            if (ax3d)
            {
                spectra::ipc::SnapshotAxisState sa;
                spectra::ipc::axes_light_3d_from_op(op, sa);
                spectra::ipc::apply_axes_light_3d(*ax3d, sa);
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_XLABEL:
            if (ax2d)
                ax2d->xlabel(op.str_val);
            else if (ax3d)
                ax3d->xlabel(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_YLABEL:
            if (ax2d)
                ax2d->ylabel(op.str_val);
            else if (ax3d)
                ax3d->ylabel(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_TITLE:
            if (base)
                base->title(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_AXIS_SCALE:
            if (ax2d)
            {
                spectra::ipc::SnapshotAxisState sa;
                spectra::ipc::apply_axis_scale_op(sa, op);
                spectra::ipc::apply_axis_format_state(*ax2d, sa);
            }
            break;
        case spectra::ipc::DiffOp::Type::SET_LEGEND_POSITION:
            fig.legend().position = spectra::ipc::legend_position_from_wire(op.f1);
            break;
        case spectra::ipc::DiffOp::Type::SET_FIGURE_SUPTITLE:
            fig.suptitle(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_FIGURE_LAYOUT:
        {
            spectra::ipc::SnapshotFigureState fs;
            spectra::ipc::apply_figure_layout_op(fs, op);
            fs.suptitle = fig.suptitle();
            spectra::ipc::apply_figure_layout_state(fig, fs);
            break;
        }
        case spectra::ipc::DiffOp::Type::SET_FIGURE_STYLE:
            fig.apply_style(op.str_val);
            break;
        case spectra::ipc::DiffOp::Type::SET_LIVE_FPS:
            fig.anim_.live_streaming = op.bool_val;
            if (op.f1 > 0.0)
                fig.anim_.fps = static_cast<float>(op.f1);
            break;
        default:
            break;
    }
}

// The same, with the op's axes and series located in @p fig: @p where locates
// a series op's target (op.series_index is figure-wide); without it
// op.axes_index / op.series_index are used as is.
inline void apply_diff_op_to_figure(spectra::Figure&                         fig,
                                    const spectra::ipc::DiffOp&              op,
                                    const spectra::agent::LiveSeriesIndex*   where  = nullptr,
                                    const spectra::ipc::SnapshotFigureState* cached = nullptr)
{
    const uint32_t   axes_index   = where ? where->axes_index : op.axes_index;
    const uint32_t   series_index = where ? where->series_index : op.series_index;
    spectra::Series* series       = nullptr;
    if (auto* ax = live_axes_at(fig, axes_index, cached))
    {
        auto& series_vec = ax->series_mut();
        if (series_index < series_vec.size())
            series = series_vec[series_index].get();
    }
    apply_diff_op_to(fig, op, live_axes_at(fig, op.axes_index, cached), series);
}

}   // namespace spectra::agent
