#include "python_message_handler.hpp"

#include <spectra/logger.hpp>
#include <spectra/window_defaults.hpp>

#include "../ipc/annotation_state.hpp"
#include "../ipc/axes_format_state.hpp"
#include "../ipc/codec.hpp"
#include "../ipc/colormap_state.hpp"
#include "../ipc/series_style_state.hpp"
#include "../ipc/style3d_state.hpp"
#include "figure_export.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

#ifndef _WIN32
    #include <unistd.h>
#endif

namespace spectra::daemon
{

// "annotation" property: series_index value that always appends.
static constexpr uint32_t ANNOTATION_APPEND = 0xFFFFFFFFu;

// ─── Helper: apply a single property update to FigureModel ─────────────────
// Shared by handle_req_update_property and handle_req_update_batch.
// Returns false when the update addressed something that does not exist
// (currently only checked for the annotation properties).
static bool apply_property_update(FigureModel&              fig_model,
                                  uint64_t                  figure_id,
                                  uint32_t                  axes_index,
                                  uint32_t                  series_index,
                                  const std::string&        property,
                                  double                    f1,
                                  double                    f2,
                                  double                    f3,
                                  double                    f4,
                                  bool                      bool_val,
                                  const std::string&        str_val,
                                  const std::vector<float>& data,
                                  ipc::StateDiffPayload&    diff)
{
    if (property == "color")
    {
        diff.ops.push_back(fig_model.set_series_color(figure_id, series_index, f1, f2, f3, f4));
    }
    else if (property == "color_letter")
    {
        // Theme-aware MATLAB colour letter ('r', 'k', ...), e.g. from Python.
        if (str_val.size() == 1)
            diff.ops.push_back(
                fig_model.set_series_color_letter(figure_id, series_index, str_val[0]));
    }
    else if (property == "line_style")
    {
        // Format-string line style token ("-", "--", ":", "-.", "-..", "none").
        LineStyle ls{};
        if (!ipc::parse_line_style_token(str_val, ls))
            return false;
        diff.ops.push_back(
            fig_model.set_series_line_style(figure_id, series_index, static_cast<uint8_t>(ls)));
    }
    else if (property == "marker_style")
    {
        // Format-string marker symbol ("o", "s", "^", ...) or "none".
        MarkerStyle ms{};
        if (!ipc::parse_marker_style_token(str_val, ms))
            return false;
        diff.ops.push_back(
            fig_model.set_series_marker_style(figure_id, series_index, static_cast<uint8_t>(ms)));
    }
    else if (property == "depth_shade")
    {
        // 3D line / scatter depth shade (bool_val).
        diff.ops.push_back(fig_model.update_series_style_3d(
            figure_id,
            series_index,
            [&](ipc::SnapshotSeriesState& ss) { ss.depth_shade = bool_val ? 1 : 0; }));
    }
    else if (property == "show_edges")
    {
        // Surface edge lines over the faces (bool_val); optional data = edge
        // colour RGBA (4 floats in [0, 1]).
        if (!data.empty() && data.size() != 4)
            return false;
        for (float c : data)
            if (!std::isfinite(c))
                return false;
        diff.ops.push_back(fig_model.update_series_style_3d(
            figure_id,
            series_index,
            [&](ipc::SnapshotSeriesState& ss)
            {
                ss.show_edges = bool_val;
                for (size_t i = 0; i < data.size(); ++i)
                    ss.edge_color[i] = std::clamp(data[i], 0.0f, 1.0f);
            }));
    }
    else if (property == "contour_projection")
    {
        // Surface floor contours: bool_val on/off, f1 = level count (>= 1).
        if (bool_val && !(std::isfinite(f1) && f1 >= 1.0))
            return false;
        const auto levels =
            bool_val ? static_cast<int32_t>(std::min(f1, double{ipc::MAX_CONTOUR_LEVELS})) : 0;
        diff.ops.push_back(fig_model.update_series_style_3d(figure_id,
                                                            series_index,
                                                            [&](ipc::SnapshotSeriesState& ss)
                                                            { ss.contour_levels = levels; }));
    }
    else if (property == "colormap")
    {
        // Surface / colormapped scatter colormap: str_val a matplotlib name
        // ("viridis", "RdBu_r", "none"), or "custom" with data = RGBA colours.
        ipc::SnapshotSeriesState parsed;
        if (!ipc::parse_colormap_property(str_val, data, parsed))
            return false;
        ipc::DiffOp op;
        if (!fig_model.update_series_colormap(
                figure_id,
                series_index,
                [&](ipc::SnapshotSeriesState& ss)
                {
                    ss.colormap          = parsed.colormap;
                    ss.colormap_reversed = parsed.colormap_reversed;
                    ss.colormap_colors   = parsed.colormap_colors;
                },
                &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "colormap_range")
    {
        // Values mapped onto the colormap ends: bool_val set (f1 = min,
        // f2 = max) or clear (back to the data range).
        if (bool_val && !(std::isfinite(f1) && std::isfinite(f2) && f1 < f2))
            return false;
        ipc::DiffOp op;
        if (!fig_model.update_series_colormap(
                figure_id,
                series_index,
                [&](ipc::SnapshotSeriesState& ss)
                {
                    ss.colormap_range_set = bool_val;
                    ss.colormap_min       = bool_val ? static_cast<float>(f1) : 0.0f;
                    ss.colormap_max       = bool_val ? static_cast<float>(f2) : 1.0f;
                },
                &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "color_values")
    {
        // Scatter per-point colormap values (scatter(c=...)): data = one
        // value per point, empty clears them.
        if (data.size() > ipc::MAX_COLOR_VALUES)
            return false;
        ipc::DiffOp op;
        if (!fig_model.set_series_color_values(figure_id, series_index, data, &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "light_mode")
    {
        // 3D axes light: str_val "fixed" or "headlight".
        if (str_val != "fixed" && str_val != "headlight")
            return false;
        const uint8_t mode = str_val == "headlight" ? 1 : 0;
        diff.ops.push_back(fig_model.update_axes_light_3d(figure_id,
                                                          axes_index,
                                                          [&](ipc::SnapshotAxisState& sa)
                                                          { sa.light_mode = mode; }));
    }
    else if (property == "light_angles")
    {
        // 3D axes fixed light direction: f1 = azimuth, f2 = elevation (degrees).
        if (!std::isfinite(f1) || !std::isfinite(f2))
            return false;
        diff.ops.push_back(fig_model.update_axes_light_3d(figure_id,
                                                          axes_index,
                                                          [&](ipc::SnapshotAxisState& sa)
                                                          {
                                                              sa.light_angles_set = true;
                                                              sa.light_azimuth =
                                                                  static_cast<float>(f1);
                                                              sa.light_elevation =
                                                                  static_cast<float>(f2);
                                                          }));
    }
    else if (property == "fog")
    {
        // 3D axes fog strength f1 in [0, 1].
        if (!std::isfinite(f1))
            return false;
        const auto fog = static_cast<float>(std::clamp(f1, 0.0, 1.0));
        diff.ops.push_back(fig_model.update_axes_light_3d(figure_id,
                                                          axes_index,
                                                          [&](ipc::SnapshotAxisState& sa)
                                                          { sa.fog = fog; }));
    }
    else if (property == "palette_index")
    {
        // Matplotlib-style "C<n>": data-palette slot n, resolved per theme.
        if (f1 >= 0.0 && f1 < 1.0e6)
            diff.ops.push_back(fig_model.set_series_palette_index(figure_id,
                                                                  series_index,
                                                                  static_cast<int32_t>(f1)));
    }
    else if (property == "data_origin")
    {
        // Double-precision data origins of a 2D series (f1 = x, f2 = y): the
        // Python client sends large values (epoch timestamps) as float offsets.
        bool ok = false;
        auto op = fig_model.set_series_origin(figure_id, series_index, f1, f2, &ok);
        if (!ok)
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "xlim")
    {
        fig_model.set_follow_data(figure_id, axes_index, false);
        double cx0 = NAN;
        double cx1 = NAN;
        double cy0 = NAN;
        double cy1 = NAN;
        fig_model.get_axis_limits(figure_id, axes_index, cx0, cx1, cy0, cy1);
        diff.ops.push_back(fig_model.set_axis_limits(figure_id, axes_index, f1, f2, cy0, cy1));
    }
    else if (property == "ylim")
    {
        fig_model.set_follow_data(figure_id, axes_index, false);
        double cx0 = NAN;
        double cx1 = NAN;
        double cy0 = NAN;
        double cy1 = NAN;
        fig_model.get_axis_limits(figure_id, axes_index, cx0, cx1, cy0, cy1);
        diff.ops.push_back(fig_model.set_axis_limits(figure_id, axes_index, cx0, cx1, f1, f2));
    }
    else if (property == "zlim")
    {
        fig_model.set_follow_data(figure_id, axes_index, false);
        diff.ops.push_back(fig_model.set_axis_zlimits(figure_id, axes_index, f1, f2));
    }
    else if (property == "title")
    {
        diff.ops.push_back(fig_model.set_figure_title(figure_id, str_val));
    }
    else if (property == "suptitle")
    {
        diff.ops.push_back(fig_model.set_figure_suptitle(figure_id, str_val));
    }
    else if (property == "figure_layout")
    {
        // f1 = constrained layout (0/1), f2 / f3 = sharex / sharey (spectra::ShareAxes).
        diff.ops.push_back(fig_model.set_figure_layout(figure_id,
                                                       f1 != 0.0,
                                                       ipc::share_axes_from_wire(f2),
                                                       ipc::share_axes_from_wire(f3)));
    }
    else if (property == "style")
    {
        // Built-in plot style (StyleSheet) of the figure, by name.
        ipc::DiffOp op;
        if (!fig_model.set_figure_style(figure_id, str_val, &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "ticks")
    {
        // Fixed ticks: f1 = axis (0 x, 1 y), bool_val = set (false =
        // automatic), f2 = origin, data = positions - origin, str_val =
        // labels joined by CATEGORY_SEPARATOR (empty = formatted values).
        ipc::DiffOp in;
        in.f1       = f1;
        in.f2       = f2;
        in.bool_val = bool_val;
        in.data     = data;
        in.str_val  = str_val;
        if (!str_val.empty())
            in.f3 = static_cast<double>(
                std::count(str_val.begin(), str_val.end(), ipc::CATEGORY_SEPARATOR) + 1);
        ipc::SnapshotAxisState parsed;
        if (!ipc::axis_ticks_from_op(in, parsed))
            return false;
        const int   axis = f1 == 0.0 ? 0 : 1;
        ipc::DiffOp op;
        if (!fig_model.set_axis_ticks(figure_id,
                                      axes_index,
                                      axis,
                                      bool_val,
                                      axis == 0 ? parsed.xtick_positions : parsed.ytick_positions,
                                      axis == 0 ? parsed.xtick_labels : parsed.ytick_labels,
                                      &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "colorbar")
    {
        diff.ops.push_back(fig_model.set_colorbar_visible(figure_id, axes_index, bool_val));
    }
    else if (property == "colorbar_label")
    {
        diff.ops.push_back(fig_model.set_colorbar_label(figure_id, axes_index, str_val));
    }
    else if (property == "grid")
    {
        diff.ops.push_back(fig_model.set_grid_visible(figure_id, axes_index, bool_val));
    }
    else if (property == "visible")
    {
        diff.ops.push_back(fig_model.set_series_visible(figure_id, series_index, bool_val));
    }
    else if (property == "line_width")
    {
        diff.ops.push_back(fig_model.set_line_width(figure_id, series_index, f1));
    }
    else if (property == "marker_size")
    {
        diff.ops.push_back(fig_model.set_marker_size(figure_id, series_index, f1));
    }
    else if (property == "opacity")
    {
        diff.ops.push_back(fig_model.set_opacity(figure_id, series_index, f1));
    }
    else if (property == "xlabel")
    {
        diff.ops.push_back(fig_model.set_axis_xlabel(figure_id, axes_index, str_val));
    }
    else if (property == "ylabel")
    {
        diff.ops.push_back(fig_model.set_axis_ylabel(figure_id, axes_index, str_val));
    }
    else if (property == "axes_title")
    {
        diff.ops.push_back(fig_model.set_axis_title(figure_id, axes_index, str_val));
    }
    else if (property == "label")
    {
        diff.ops.push_back(fig_model.set_series_label(figure_id, series_index, str_val));
    }
    else if (property == "legend" || property == "legend_visible")
    {
        // Legend visibility is client-side UI state; acknowledge silently.
    }
    else if (property == "add_knob")
    {
        ipc::SnapshotKnobState ks;
        ks.name    = str_val;
        ks.type    = 0;
        ks.value   = f1;
        ks.min_val = f2;
        ks.max_val = f3;
        fig_model.add_knob(ks);
    }
    else if (property == "annotation")
    {
        // 2D text annotation: str_val = text, data = ipc::pack_annotation()
        // floats.  series_index addresses an existing annotation of the axes;
        // ANNOTATION_APPEND (or any index == count) appends a new one.
        ipc::SnapshotAnnotationState a;
        if (!ipc::unpack_annotation(data, str_val, a))
            return false;
        ipc::DiffOp op;
        bool        ok = false;
        if (series_index == ANNOTATION_APPEND
            || series_index == fig_model.annotation_count(figure_id, axes_index))
            ok = fig_model.add_annotation(figure_id, axes_index, a, &op);
        else
            ok = fig_model.set_annotation(figure_id, axes_index, series_index, a, &op);
        if (!ok)
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "clear_annotations")
    {
        ipc::DiffOp op;
        if (!fig_model.clear_annotations(figure_id, axes_index, &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "xscale" || property == "yscale")
    {
        // f1 = spectra::ScaleType wire value (0 linear, 1 log10, 2 log2, 3 sqrt).
        if (!(f1 >= 0.0 && f1 <= 3.0) || f1 != std::floor(f1))
            return false;
        const int   scale = static_cast<int>(f1);
        const int   keep  = FigureModel::KEEP_AXIS_FORMAT;
        ipc::DiffOp op;
        if (!fig_model.set_axis_format(figure_id,
                                       axes_index,
                                       property == "xscale" ? scale : keep,
                                       property == "yscale" ? scale : keep,
                                       keep,
                                       keep,
                                       &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "draw_style")
    {
        // Line draw style: f1 = spectra::DrawStyle, f2 = spectra::DenseLineMode.
        auto op = ipc::make_series_draw_style_op(figure_id,
                                                 axes_index,
                                                 series_index,
                                                 ipc::draw_style_from_wire(f1),
                                                 ipc::dense_mode_from_wire(f2));
        if (fig_model.series_type(figure_id, series_index) != "line"
            || !fig_model.apply_diff_op(op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "bar_mode")
    {
        // f1 = spectra::BarMode wire value (0 grouped, 1 stacked, 2 overlay).
        if (!(f1 >= 0.0 && f1 <= 2.0) || f1 != std::floor(f1))
            return false;
        ipc::DiffOp op;
        if (!fig_model.set_bar_mode(figure_id, axes_index, static_cast<int>(f1), &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "categories")
    {
        // Bar category names, or a heatmap's column names then row names
        // (their split is in the image payload): f1 = count, str_val = names
        // joined by 0x1F.
        ipc::DiffOp op;
        op.type                = ipc::DiffOp::Type::SET_SERIES_CATEGORIES;
        op.figure_id           = figure_id;
        op.axes_index          = axes_index;
        op.series_index        = series_index;
        op.f1                  = f1;
        op.str_val             = str_val;
        const std::string type = fig_model.series_type(figure_id, series_index);
        if ((type != "bar" && type != "image") || !fig_model.apply_diff_op(op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    else if (property == "xaxis_datetime" || property == "yaxis_datetime")
    {
        // bool_val = date-time tick labels on (data are Unix epoch seconds).
        const int   on   = bool_val ? 1 : 0;
        const int   keep = FigureModel::KEEP_AXIS_FORMAT;
        ipc::DiffOp op;
        if (!fig_model.set_axis_format(figure_id,
                                       axes_index,
                                       keep,
                                       keep,
                                       property == "xaxis_datetime" ? on : keep,
                                       property == "yaxis_datetime" ? on : keep,
                                       &op))
            return false;
        diff.ops.push_back(std::move(op));
    }
    return true;
}

// ─── Handlers ──────────────────────────────────────────────────────────────

// Whether a request may change figure @p figure_id; if not, the client gets
// an error with the reason (unknown figure: 404; one its app draws: 403).
static bool may_change(DaemonContext&      ctx,
                       ClientSlot&         slot,
                       const ipc::Message& msg,
                       uint64_t            figure_id)
{
    std::string why;
    if (ctx.fig_model.accepts_requests(figure_id, &why))
        return true;
    send_resp_err(*slot.conn,
                  ctx.graph.session_id(),
                  msg.header.request_id,
                  ctx.fig_model.has_figure(figure_id) ? 403 : 404,
                  why);
    return false;
}

HandleResult handle_req_create_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_create_figure(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_CREATE_FIGURE payload");
        return HandleResult::Continue;
    }

    // Untitled figures get the same numbered default title ("Figure N") as the
    // in-process app so tabs read identically in both runtime modes.
    const std::string title =
        req->title.empty() ? default_figure_title(ctx.fig_model.figure_count() + 1) : req->title;
    auto fid = ctx.fig_model.create_figure(title, req->width, req->height);
    ctx.graph.register_figure(fid, title);

    SPECTRA_LOG_DEBUG("daemon", "Python: created figure {} title={}", fid, req->title);

    ipc::RespFigureCreatedPayload resp;
    resp.request_id = msg.header.request_id;
    resp.figure_id  = fid;
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_FIGURE_CREATED,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_resp_figure_created(resp));
    return HandleResult::Continue;
}

HandleResult handle_req_create_axes(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_create_axes(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    // twinx(): a second y axis on an existing 2D axes, no grid slot.
    if (req->twin_of >= 0)
    {
        bool          created = false;
        const int32_t tw      = ctx.fig_model.add_twin_axes(req->figure_id,
                                                       static_cast<uint32_t>(req->twin_of),
                                                       &created);
        if (tw < 0)
        {
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          400,
                          "twinx needs an existing 2D axes");
            return HandleResult::Continue;
        }
        if (created)
        {
            ipc::DiffOp add_op;
            add_op.type       = ipc::DiffOp::Type::ADD_AXES;
            add_op.figure_id  = req->figure_id;
            add_op.axes_index = static_cast<uint32_t>(tw);
            add_op.f3         = static_cast<double>(req->twin_of) + 1.0;   // host + 1
            ipc::StateDiffPayload diff;
            diff.base_revision = ctx.fig_model.revision() - 1;
            diff.new_revision  = ctx.fig_model.revision();
            diff.ops.push_back(add_op);
            broadcast_diff_to_agents(ctx, diff);
        }
        ipc::RespAxesCreatedPayload resp;
        resp.request_id = msg.header.request_id;
        resp.axes_index = static_cast<uint32_t>(tw);
        send_python_response(*slot.conn,
                             ipc::MessageType::RESP_AXES_CREATED,
                             ctx.graph.session_id(),
                             msg.header.request_id,
                             ipc::encode_resp_axes_created(resp));
        return HandleResult::Continue;
    }

    ctx.fig_model.set_grid(req->figure_id, req->grid_rows, req->grid_cols);

    auto axes_idx = ctx.fig_model.add_axes(req->figure_id, 0.0f, 1.0f, 0.0f, 1.0f, req->is_3d);

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: created axes {}{} in figure {}",
                      axes_idx,
                      req->is_3d ? " (3D)" : "",
                      req->figure_id);

    // Broadcast ADD_AXES diff to all agents
    {
        ipc::DiffOp add_op;
        add_op.type       = ipc::DiffOp::Type::ADD_AXES;
        add_op.figure_id  = req->figure_id;
        add_op.axes_index = axes_idx;
        add_op.bool_val   = req->is_3d;
        // Carry the (grown) subplot grid so agents can lay out the new axes:
        // f1 = grid_rows, f2 = grid_cols.
        int32_t grid_rows = 1;
        int32_t grid_cols = 1;
        if (ctx.fig_model.get_grid(req->figure_id, grid_rows, grid_cols))
        {
            add_op.f1 = grid_rows;
            add_op.f2 = grid_cols;
        }

        ipc::StateDiffPayload diff;
        diff.base_revision = ctx.fig_model.revision() - 1;
        diff.new_revision  = ctx.fig_model.revision();
        diff.ops.push_back(add_op);
        broadcast_diff_to_agents(ctx, diff);
    }

    ipc::RespAxesCreatedPayload resp;
    resp.request_id = msg.header.request_id;
    resp.axes_index = axes_idx;
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_AXES_CREATED,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_resp_axes_created(resp));
    return HandleResult::Continue;
}

HandleResult handle_req_add_series(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_add_series(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    // A series goes on an axes the figure has (it is built there at once).
    if (!ctx.fig_model.has_axes(req->figure_id, req->axes_index))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Figure " + std::to_string(req->figure_id) + " has no axes "
                          + std::to_string(req->axes_index));
        return HandleResult::Continue;
    }

    uint32_t series_idx = 0;
    auto     add_op     = ctx.fig_model.add_series_with_diff(req->figure_id,
                                                     req->label,
                                                     req->series_type,
                                                     req->axes_index,
                                                     series_idx);

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: added series {} type={} in figure {}",
                      series_idx,
                      req->series_type,
                      req->figure_id);

    // Broadcast ADD_SERIES diff to all agents
    {
        ipc::StateDiffPayload diff;
        diff.base_revision = ctx.fig_model.revision() - 1;
        diff.new_revision  = ctx.fig_model.revision();
        diff.ops.push_back(add_op);

        // If the series was created with a label, also send
        // SET_SERIES_LABEL so the agent picks it up immediately.
        if (!req->label.empty())
        {
            ipc::DiffOp label_op;
            label_op.type         = ipc::DiffOp::Type::SET_SERIES_LABEL;
            label_op.figure_id    = req->figure_id;
            label_op.series_index = series_idx;
            label_op.str_val      = req->label;
            diff.ops.push_back(label_op);
        }

        broadcast_diff_to_agents(ctx, diff);
    }

    ipc::RespSeriesAddedPayload resp;
    resp.request_id   = msg.header.request_id;
    resp.series_index = series_idx;
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_SERIES_ADDED,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_resp_series_added(resp));
    return HandleResult::Continue;
}

HandleResult handle_req_set_data(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_set_data(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    if (req->is_chunked() && !ctx.set_data_chunks)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      500,
                      "Chunked set_data not supported");
        return HandleResult::Continue;
    }

    const uint64_t                figure_id    = req->figure_id;
    const uint32_t                series_index = req->series_index;
    SetDataChunkAssembler::Result assembled;
    if (ctx.set_data_chunks)
    {
        assembled = ctx.set_data_chunks->add(slot.client_id, std::move(*req));
    }
    else
    {
        assembled.status = SetDataChunkAssembler::Status::Complete;
        assembled.data   = std::move(req->data);
    }
    if (assembled.status == SetDataChunkAssembler::Status::Error)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      assembled.error);
        return HandleResult::Continue;
    }
    if (assembled.status == SetDataChunkAssembler::Status::Pending)
    {
        // Intermediate chunk buffered; the model is updated on the last chunk.
        send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
        return HandleResult::Continue;
    }

    auto op = ctx.fig_model.set_series_data(figure_id, series_index, assembled.data);

    ipc::StateDiffPayload diff;
    diff.base_revision = ctx.fig_model.revision() - 1;
    diff.new_revision  = ctx.fig_model.revision();
    diff.ops.push_back(op);
    broadcast_diff_to_agents(ctx, diff);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_update_property(DaemonContext&      ctx,
                                        ClientSlot&         slot,
                                        const ipc::Message& msg)
{
    auto req = ipc::decode_req_update_property(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    ipc::StateDiffPayload diff;
    auto                  base_rev = ctx.fig_model.revision();

    // Check for unknown property before applying
    static const char* known_props[] = {"color",
                                        "color_letter",
                                        "xlim",
                                        "ylim",
                                        "zlim",
                                        "title",
                                        "grid",
                                        "visible",
                                        "line_width",
                                        "marker_size",
                                        "opacity",
                                        "xlabel",
                                        "ylabel",
                                        "axes_title",
                                        "label",
                                        "legend",
                                        "legend_visible",
                                        "add_knob",
                                        "annotation",
                                        "clear_annotations",
                                        "data_origin",
                                        "xscale",
                                        "yscale",
                                        "xaxis_datetime",
                                        "yaxis_datetime",
                                        "categories",
                                        "line_style",
                                        "marker_style",
                                        "palette_index",
                                        "suptitle",
                                        "figure_layout",
                                        "style",
                                        "bar_mode",
                                        "draw_style",
                                        "depth_shade",
                                        "show_edges",
                                        "contour_projection",
                                        "light_mode",
                                        "light_angles",
                                        "fog",
                                        "colormap",
                                        "colormap_range",
                                        "color_values",
                                        "colorbar",
                                        "colorbar_label",
                                        "ticks"};
    bool               known         = false;
    for (const auto* p : known_props)
    {
        if (req->property == p)
        {
            known = true;
            break;
        }
    }
    if (!known)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Unknown property: " + req->property);
        return HandleResult::Continue;
    }

    if (!apply_property_update(ctx.fig_model,
                               req->figure_id,
                               req->axes_index,
                               req->series_index,
                               req->property,
                               req->f1,
                               req->f2,
                               req->f3,
                               req->f4,
                               req->bool_val,
                               req->str_val,
                               req->data,
                               diff))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Bad target or value for property: " + req->property);
        return HandleResult::Continue;
    }

    // Broadcast diff to agents
    if (!diff.ops.empty())
    {
        diff.base_revision = base_rev;
        diff.new_revision  = ctx.fig_model.revision();
        broadcast_diff_to_agents(ctx, diff);
    }

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_show(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_show(msg.payload);
    if (!req || !ctx.fig_model.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    // If window_id is specified and valid, add figure as tab to existing window
    if (req->window_id != ipc::INVALID_WINDOW && ctx.graph.agent(req->window_id) != nullptr)
    {
        SPECTRA_LOG_DEBUG("daemon",
                          "Python: REQ_SHOW figure={} as tab in window={}",
                          req->figure_id,
                          req->window_id);

        ctx.graph.assign_figure(req->figure_id, req->window_id);

        auto assigned = ctx.graph.figures_for_window(req->window_id);
        for (auto& c : ctx.clients)
        {
            if (c.window_id == req->window_id && c.conn)
            {
                send_assign_figures(*c.conn,
                                    req->window_id,
                                    ctx.graph.session_id(),
                                    assigned,
                                    assigned.empty() ? req->figure_id : assigned[0]);

                send_figures(*c.conn,
                             req->window_id,
                             ctx.graph.session_id(),
                             ctx.fig_model,
                             assigned);
                break;
            }
        }

        send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id, req->window_id);
    }
    else
    {
        // No target window — spawn a new agent
        SPECTRA_LOG_DEBUG("daemon", "Python: REQ_SHOW figure={}", req->figure_id);

        auto new_wid = ctx.graph.add_agent(0, -1);
        ctx.graph.assign_figure(req->figure_id, new_wid);
        ctx.graph.heartbeat(new_wid);

        pid_t pid = ctx.proc_mgr.spawn_agent();
        if (pid > 0)
        {
            SPECTRA_LOG_INFO("daemon",
                             "Spawned agent pid={} for figure {} (window={})",
                             pid,
                             req->figure_id,
                             new_wid);
            send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id, new_wid);
        }
        else
        {
            ctx.graph.remove_agent(new_wid);
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          500,
                          "Failed to spawn agent");
        }
    }
    return HandleResult::Continue;
}

HandleResult handle_req_append_data(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_append_data(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    // Statistical series carry a structured payload: appending floats to it
    // would corrupt it.  Clients resend it with set_data.
    if (ctx.fig_model.has_structured_data(req->figure_id, req->series_index))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "append_data is not supported for statistical series; use set_data");
        return HandleResult::Continue;
    }

    auto op = ctx.fig_model.append_series_data(req->figure_id, req->series_index, req->data);

    ipc::StateDiffPayload diff;
    diff.base_revision = ctx.fig_model.revision() - 1;
    diff.new_revision  = ctx.fig_model.revision();
    diff.ops.push_back(op);
    broadcast_diff_to_agents(ctx, diff);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_remove_series(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_remove_series(msg.payload);
    if (!req || !may_change(ctx, slot, msg, req->figure_id))
    {
        if (!req)
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          404,
                          "Figure not found");
        return HandleResult::Continue;
    }

    bool removed = false;
    auto op      = ctx.fig_model.remove_series(req->figure_id, req->series_index, &removed);
    if (!removed)
    {
        // Nothing changed: do not broadcast a REMOVE_SERIES that would make
        // agents erase a series the model still has. Reply OK so that
        // idempotent clean-up (e.g. Python ax.clear()) keeps working.
        SPECTRA_LOG_DEBUG("daemon",
                          "Python: remove_series {} ignored (out of range) in figure {}",
                          req->series_index,
                          req->figure_id);
        send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
        return HandleResult::Continue;
    }

    // Later series shifted down by one index: keep topic routing in step.
    ctx.topics.on_series_removed(req->figure_id, req->series_index);

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: removed series {} from figure {}",
                      req->series_index,
                      req->figure_id);

    ipc::StateDiffPayload diff;
    diff.base_revision = ctx.fig_model.revision() - 1;
    diff.new_revision  = ctx.fig_model.revision();
    diff.ops.push_back(op);
    broadcast_diff_to_agents(ctx, diff);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_close_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_close_figure(msg.payload);
    if (!req || !ctx.fig_model.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: REQ_CLOSE_FIGURE figure={} (closing window, keeping figure)",
                      req->figure_id);

    // Find and close agent windows displaying this figure
    for (auto wid : ctx.graph.all_window_ids())
    {
        auto figs    = ctx.graph.figures_for_window(wid);
        bool has_fig = false;
        for (auto fid : figs)
        {
            if (fid == req->figure_id)
            {
                has_fig = true;
                break;
            }
        }
        if (!has_fig)
            continue;

        bool delivered = false;
        for (auto& c : ctx.clients)
        {
            if (c.window_id == wid && c.conn)
            {
                ipc::Message close_msg;
                close_msg.header.type        = ipc::MessageType::CMD_CLOSE_WINDOW;
                close_msg.header.session_id  = ctx.graph.session_id();
                close_msg.header.window_id   = wid;
                close_msg.payload            = {};
                close_msg.header.payload_len = 0;
                c.conn->send(close_msg);
                delivered = true;
                break;
            }
        }
        // The agent process was spawned but has not connected yet: close it
        // when it says HELLO, or the window would open and stay.
        if (!delivered)
            ctx.closing_windows.insert(wid);
    }

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_set_properties(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg)
{
    auto       req = ipc::decode_req_set_properties(msg.payload);
    const bool empty_change =
        req
        && std::any_of(req->changes.begin(),
                       req->changes.end(),
                       [](const ipc::PropertyChange& c) { return c.props.empty(); });
    if (!req || req->changes.empty() || empty_change)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_SET_PROPERTIES payload");
        return HandleResult::Continue;
    }
    // A request with a change to a figure the client may not change is
    // refused whole.
    std::vector<uint64_t> figures;
    for (const auto& c : req->changes)
        if (std::find(figures.begin(), figures.end(), c.figure_id) == figures.end())
            figures.push_back(c.figure_id);
    for (uint64_t id : figures)
        if (!may_change(ctx, slot, msg, id))
            return HandleResult::Continue;

    // Otherwise the changes apply in order up to the first one refused.
    const uint64_t        base_rev = ctx.fig_model.revision();
    std::vector<uint64_t> changed;
    std::string           why;
    size_t                applied = 0;
    for (; applied < req->changes.size(); ++applied)
    {
        const auto& c = req->changes[applied];
        if (!ctx.fig_model.set_properties(c.figure_id,
                                          c.node,
                                          c.index,
                                          c.annotation,
                                          c.props,
                                          c.state,
                                          &why))
            break;
        if (std::find(changed.begin(), changed.end(), c.figure_id) == changed.end())
            changed.push_back(c.figure_id);
    }
    if (!changed.empty())
    {
        ipc::StateDiffPayload none;
        none.base_revision = base_rev;
        none.new_revision  = ctx.fig_model.revision();
        publish_to_windows(ctx, none, ipc::INVALID_WINDOW, changed);
    }
    if (applied < req->changes.size())
    {
        if (req->changes.size() > 1)
            why = "Change " + std::to_string(applied) + " of " + std::to_string(req->changes.size())
                  + " (the ones before it were applied): " + why;
        send_resp_err(*slot.conn, ctx.graph.session_id(), msg.header.request_id, 400, why);
        return HandleResult::Continue;
    }
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

namespace
{

HandleResult refuse(DaemonContext&      ctx,
                    ClientSlot&         slot,
                    const ipc::Message& msg,
                    const std::string&  why)
{
    send_resp_err(*slot.conn, ctx.graph.session_id(), msg.header.request_id, 400, why);
    return HandleResult::Continue;
}

// Answers a request a model call applied (@p ok) as @p op: the windows get
// the change, the client OK; otherwise the client gets 400 with @p why.
HandleResult answer_op(DaemonContext&      ctx,
                       ClientSlot&         slot,
                       const ipc::Message& msg,
                       uint64_t            base_rev,
                       bool                ok,
                       ipc::DiffOp         op,
                       const std::string&  why)
{
    if (!ok)
        return refuse(ctx, slot, msg, why);
    ipc::StateDiffPayload diff;
    diff.ops.push_back(std::move(op));
    diff.base_revision = base_rev;
    diff.new_revision  = ctx.fig_model.revision();
    broadcast_diff_to_agents(ctx, diff);
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

}   // namespace

HandleResult handle_req_set_color_values(DaemonContext&      ctx,
                                         ClientSlot&         slot,
                                         const ipc::Message& msg)
{
    auto req = ipc::decode_req_set_color_values(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_SET_COLOR_VALUES payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    if (req->values.size() > ipc::MAX_COLOR_VALUES)
        return refuse(ctx,
                      slot,
                      msg,
                      "At most " + std::to_string(ipc::MAX_COLOR_VALUES) + " colour values");
    const uint64_t base_rev = ctx.fig_model.revision();
    ipc::DiffOp    op;
    const bool     ok =
        ctx.fig_model.set_series_color_values(req->figure_id, req->series_index, req->values, &op);
    return answer_op(ctx,
                     slot,
                     msg,
                     base_rev,
                     ok,
                     std::move(op),
                     "Series " + std::to_string(req->series_index)
                         + " is not a scatter with as many points as values");
}

HandleResult handle_req_set_data_origin(DaemonContext&      ctx,
                                        ClientSlot&         slot,
                                        const ipc::Message& msg)
{
    auto req = ipc::decode_req_set_data_origin(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_SET_DATA_ORIGIN payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    if (!std::isfinite(req->x) || !std::isfinite(req->y))
        return refuse(ctx, slot, msg, "Data origins must be finite");
    const uint64_t base_rev = ctx.fig_model.revision();
    bool           ok       = false;
    auto           op =
        ctx.fig_model.set_series_origin(req->figure_id, req->series_index, req->x, req->y, &ok);
    return answer_op(
        ctx,
        slot,
        msg,
        base_rev,
        ok,
        std::move(op),
        "Series " + std::to_string(req->series_index) + " is not a 2D line or scatter");
}

HandleResult handle_req_apply_style(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_apply_style(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_APPLY_STYLE payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    const uint64_t base_rev = ctx.fig_model.revision();
    ipc::DiffOp    op;
    const bool     ok = ctx.fig_model.set_figure_style(req->figure_id, req->style, &op);
    return answer_op(ctx,
                     slot,
                     msg,
                     base_rev,
                     ok,
                     std::move(op),
                     "Unknown plot style: " + req->style);
}

HandleResult handle_req_add_annotation(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg)
{
    auto req = ipc::decode_req_add_annotation(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_ADD_ANNOTATION payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    const uint64_t base_rev = ctx.fig_model.revision();
    std::string    why;
    if (!ctx.fig_model
             .add_annotation(req->figure_id, req->axes_index, req->props, req->state, &why))
        return refuse(ctx, slot, msg, why);
    ipc::StateDiffPayload none;
    none.base_revision       = base_rev;
    none.new_revision        = ctx.fig_model.revision();
    const uint64_t changed[] = {req->figure_id};
    publish_to_windows(ctx, none, ipc::INVALID_WINDOW, changed);
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_clear_annotations(DaemonContext&      ctx,
                                          ClientSlot&         slot,
                                          const ipc::Message& msg)
{
    auto req = ipc::decode_req_clear_annotations(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_CLEAR_ANNOTATIONS payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    const uint64_t base_rev = ctx.fig_model.revision();
    ipc::DiffOp    op;
    const bool     ok = ctx.fig_model.clear_annotations(req->figure_id, req->axes_index, &op);
    return answer_op(ctx,
                     slot,
                     msg,
                     base_rev,
                     ok,
                     std::move(op),
                     "Figure " + std::to_string(req->figure_id) + " has no 2D axes "
                         + std::to_string(req->axes_index));
}

HandleResult handle_req_add_knob(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_add_knob(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_ADD_KNOB payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    ipc::SnapshotKnobState ks;
    ks.name    = req->name;
    ks.type    = 0;
    ks.value   = req->value;
    ks.min_val = req->lower;
    ks.max_val = req->upper;
    // A knob of the same name stays as it was, as with the old request.
    ctx.fig_model.add_knob(ks);
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_update_batch(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_update_batch(msg.payload);
    if (!req || req->updates.empty())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_UPDATE_BATCH payload");
        return HandleResult::Continue;
    }

    ipc::StateDiffPayload diff;
    auto                  base_rev = ctx.fig_model.revision();

    // A batch that names a figure its app draws is refused whole.
    for (const auto& upd : req->updates)
        if (ctx.fig_model.is_document_figure(upd.figure_id))
        {
            may_change(ctx, slot, msg, upd.figure_id);
            return HandleResult::Continue;
        }

    for (const auto& upd : req->updates)
    {
        if (!ctx.fig_model.has_figure(upd.figure_id))
            continue;

        apply_property_update(ctx.fig_model,
                              upd.figure_id,
                              upd.axes_index,
                              upd.series_index,
                              upd.property,
                              upd.f1,
                              upd.f2,
                              upd.f3,
                              upd.f4,
                              upd.bool_val,
                              upd.str_val,
                              upd.data,
                              diff);
    }

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: batch update with {} items, {} applied",
                      req->updates.size(),
                      diff.ops.size());

    // Broadcast diff to agents
    if (!diff.ops.empty())
    {
        diff.base_revision = base_rev;
        diff.new_revision  = ctx.fig_model.revision();
        broadcast_diff_to_agents(ctx, diff);
    }

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_destroy_figure(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg)
{
    auto req = ipc::decode_req_destroy_figure(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad payload");
        return HandleResult::Continue;
    }

    SPECTRA_LOG_DEBUG("daemon", "Python: REQ_DESTROY_FIGURE figure={}", req->figure_id);

    ctx.fig_model.remove_figure(req->figure_id);
    ctx.graph.remove_figure(req->figure_id);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_list_figures(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    ipc::RespFigureListPayload resp;
    resp.request_id = msg.header.request_id;
    resp.figure_ids = ctx.fig_model.all_figure_ids();

    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_FIGURE_LIST,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_resp_figure_list(resp));
    return HandleResult::Continue;
}

HandleResult handle_req_reconnect(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_reconnect(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_RECONNECT payload");
        return HandleResult::Continue;
    }

    SPECTRA_LOG_DEBUG("daemon", "Python: REQ_RECONNECT session={}", req->session_id);

    // Verify session ID matches (or accept any if 0)
    if (req->session_id != 0 && req->session_id != ctx.graph.session_id())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      409,
                      "Session ID mismatch");
        return HandleResult::Continue;
    }

    // Send full snapshot so the reconnecting client can rebuild state
    auto snap = ctx.fig_model.snapshot();
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_SNAPSHOT,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_state_snapshot(snap));
    return HandleResult::Continue;
}

HandleResult handle_req_disconnect(DaemonContext& /*ctx*/,
                                   ClientSlot& slot,
                                   const ipc::Message& /*msg*/)
{
    SPECTRA_LOG_DEBUG("daemon", "Python client disconnected gracefully");
    slot.conn->close();
    return HandleResult::EraseAndContinue;
}

HandleResult handle_req_get_snapshot(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto snap = ctx.fig_model.snapshot();
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_SNAPSHOT,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_state_snapshot(snap));
    return HandleResult::Continue;
}

namespace
{
// Switch a figure's continuous redraw on (fps > 0) or off, persist it in the
// model so newly-connecting agents get it, and tell the agents now.
HandleResult set_live_redraw(DaemonContext&                          ctx,
                             ClientSlot&                             slot,
                             const ipc::Message&                     msg,
                             std::optional<ipc::ReqAnimStartPayload> req,
                             bool                                    enable)
{
    if (!req || !ctx.fig_model.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    ctx.fig_model.set_live_fps(req->figure_id, enable ? req->fps : 0.0f);

    ipc::StateDiffPayload diff;
    auto                  base_rev = ctx.fig_model.revision();

    ipc::DiffOp op;
    op.type      = ipc::DiffOp::Type::SET_LIVE_FPS;
    op.figure_id = req->figure_id;
    op.f1        = enable ? req->fps : 0.0;
    op.bool_val  = enable;
    diff.ops.push_back(std::move(op));

    diff.base_revision = base_rev;
    diff.new_revision  = ctx.fig_model.revision();
    broadcast_diff_to_agents(ctx, diff);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}
}   // namespace

HandleResult handle_req_anim_start(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    // The window redraws continuously at the target FPS while clients stream.
    return set_live_redraw(ctx, slot, msg, ipc::decode_req_anim_start(msg.payload), true);
}

HandleResult handle_req_anim_stop(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    // Same TLV layout as REQ_ANIM_START (only the figure id is read).
    return set_live_redraw(ctx, slot, msg, ipc::decode_req_anim_start(msg.payload), false);
}

HandleResult handle_req_export_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_export_figure(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_EXPORT_FIGURE payload");
        return HandleResult::Continue;
    }
    auto snap = ctx.fig_model.snapshot({req->figure_id});
    if (snap.figures.empty())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: REQ_EXPORT_FIGURE figure={} path={}",
                      req->figure_id,
                      req->path);
    // Rendering blocks this loop for the export (typically well under a
    // second); window heartbeats tolerate that.
    const auto               docs = ctx.fig_model.documents({req->figure_id});
    const FigureExportResult res =
        export_figure_snapshot(snap.figures.front(), *req, docs.empty() ? nullptr : &docs.front());
    if (!res.ok())
    {
        SPECTRA_LOG_WARN("daemon", "Export of figure {} failed: {}", req->figure_id, res.message);
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      res.code,
                      res.message);
        return HandleResult::Continue;
    }
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

}   // namespace spectra::daemon
