#include "python_message_handler.hpp"

#include <spectra/logger.hpp>
#include <spectra/window_defaults.hpp>

#include "../ipc/codec.hpp"
#include "../ipc/colormap_state.hpp"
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

// ─── Handlers ──────────────────────────────────────────────────────────────

// Whether a request may change figure @p figure_id; if not, the client gets
// an error with the reason (unknown figure: 404; one its app draws: 403).
static bool may_change(DaemonContext&      ctx,
                       ClientSlot&         slot,
                       const ipc::Message& msg,
                       uint64_t            figure_id)
{
    std::string why;
    if (ctx.store.accepts_requests(figure_id, &why))
        return true;
    send_resp_err(*slot.conn,
                  ctx.graph.session_id(),
                  msg.header.request_id,
                  ctx.store.has_figure(figure_id) ? 403 : 404,
                  why);
    return false;
}

// Whether series @p series_index of @p figure_id was deleted in a window
// (FigureStore::apply_ops()); if so, the client gets 410 with the reason.
static bool series_gone(DaemonContext&      ctx,
                        ClientSlot&         slot,
                        const ipc::Message& msg,
                        uint64_t            figure_id,
                        uint32_t            series_index)
{
    if (!ctx.store.series_removed(figure_id, series_index))
        return false;
    send_resp_err(*slot.conn,
                  ctx.graph.session_id(),
                  msg.header.request_id,
                  410,
                  "Series " + std::to_string(series_index) + " of figure "
                      + std::to_string(figure_id) + " was deleted in a window");
    return true;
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
        req->title.empty() ? default_figure_title(ctx.store.figure_count() + 1) : req->title;
    auto fid = ctx.store.create_figure(title, req->width, req->height);
    ctx.graph.register_figure(fid, title);
    slot.client_figures.insert(fid);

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
        const int32_t tw =
            ctx.store.add_twin_axes(req->figure_id, static_cast<uint32_t>(req->twin_of), &created);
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
            diff.base_revision = ctx.store.revision() - 1;
            diff.new_revision  = ctx.store.revision();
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

    bool       created = false;
    const auto at      = ctx.store.add_subplot(req->figure_id,
                                          req->grid_rows,
                                          req->grid_cols,
                                          req->grid_index,
                                          req->is_3d,
                                          &created);
    if (at < 0)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "No subplot " + std::to_string(req->grid_index) + " in a grid of "
                          + std::to_string(req->grid_rows) + " x "
                          + std::to_string(req->grid_cols));
        return HandleResult::Continue;
    }
    const auto axes_idx = static_cast<uint32_t>(at);

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: {} axes {}{} in figure {}",
                      created ? "created" : "found",
                      axes_idx,
                      req->is_3d ? " (3D)" : "",
                      req->figure_id);

    // Broadcast ADD_AXES diff to all agents
    if (created)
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
        if (ctx.store.get_grid(req->figure_id, grid_rows, grid_cols))
        {
            add_op.f1 = grid_rows;
            add_op.f2 = grid_cols;
        }

        ipc::StateDiffPayload diff;
        diff.base_revision = ctx.store.revision() - 1;
        diff.new_revision  = ctx.store.revision();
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
    if (!ctx.store.has_axes(req->figure_id, req->axes_index))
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
    auto     add_op     = ctx.store.add_series_with_diff(req->figure_id,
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
        diff.base_revision = ctx.store.revision() - 1;
        diff.new_revision  = ctx.store.revision();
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

HandleResult handle_req_set_samples(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_set_samples(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_SET_SAMPLES payload");
        return HandleResult::Continue;
    }
    if (!may_change(ctx, slot, msg, req->figure_id)
        || series_gone(ctx, slot, msg, req->figure_id, req->series_index))
        return HandleResult::Continue;

    const uint64_t                figure_id    = req->figure_id;
    const uint32_t                series_index = req->series_index;
    SamplesChunkAssembler::Result assembled;
    if (ctx.samples_chunks)
    {
        assembled = ctx.samples_chunks->add(slot.client_id, std::move(*req));
    }
    else if (req->is_chunked())
    {
        assembled.error = "Chunked samples are not supported here";
    }
    else
    {
        assembled.status = SamplesChunkAssembler::Status::Complete;
        assembled.bytes  = std::move(req->samples);
    }
    if (assembled.status == SamplesChunkAssembler::Status::Error)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      assembled.error);
        return HandleResult::Continue;
    }
    if (assembled.status == SamplesChunkAssembler::Status::Pending)
    {
        if (ctx.pacer)
            ctx.pacer->samples_coming(figure_id, ctx.pacer->now());
        // Chunk buffered; the model changes on the last one.
        send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
        return HandleResult::Continue;
    }

    begin_change(ctx, figure_id, part_id(msg.header.type, {series_index}));
    const uint64_t base_rev = ctx.store.revision();
    std::string    why;
    int            code = 400;
    if (!ctx.store.set_series_samples(figure_id, series_index, assembled.bytes, &why, &code))
    {
        send_resp_err(*slot.conn, ctx.graph.session_id(), msg.header.request_id, code, why);
        return HandleResult::Continue;
    }
    ipc::StateDiffPayload none;
    none.base_revision       = base_rev;
    none.new_revision        = ctx.store.revision();
    const uint64_t changed[] = {figure_id};
    publish_to_windows(ctx, none, ipc::INVALID_WINDOW, changed);
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

static void close_or_go_on(DaemonContext& ctx, ipc::WindowId wid, const std::string& reason);

HandleResult handle_req_show(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_show(msg.payload);
    if (!req || !ctx.store.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    if (!ctx.has_windows)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      501,
                      "This session draws in its own process and has no windows: save the figure "
                      "to a file, or use a session with the Spectra backend");
        return HandleResult::Continue;
    }

    // If window_id is specified and valid, add figure as tab to existing window
    if (req->window_id != ipc::INVALID_WINDOW && ctx.graph.agent(req->window_id) != nullptr)
    {
        SPECTRA_LOG_DEBUG("daemon",
                          "Python: REQ_SHOW figure={} as tab in window={}",
                          req->figure_id,
                          req->window_id);

        std::vector<ipc::WindowId> before;   // windows it moves away from
        for (auto wid : ctx.graph.all_window_ids())
        {
            const auto figs = ctx.graph.figures_for_window(wid);
            if (wid != req->window_id
                && std::find(figs.begin(), figs.end(), req->figure_id) != figs.end())
                before.push_back(wid);
        }
        ctx.graph.assign_figure(req->figure_id, req->window_id);
        for (auto wid : before)
            close_or_go_on(ctx, wid, "figure moved");

        auto assigned = ctx.graph.figures_for_window(req->window_id);
        for (auto& c : ctx.clients)
        {
            if (c.window_id == req->window_id && c.conn)
            {
                send_assign_figures(*c.conn,
                                    req->window_id,
                                    ctx.graph.session_id(),
                                    assigned,
                                    req->figure_id);

                send_figures(*c.conn,
                             req->window_id,
                             ctx.graph.session_id(),
                             ctx.store,
                             ctx.feed,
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

        pid_t pid = ctx.proc_mgr.spawn_agent_for_window(new_wid);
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

    if (series_gone(ctx, slot, msg, req->figure_id, req->series_index))
        return HandleResult::Continue;
    // Points append only to line and scatter series (2D or 3D); the others
    // take whole samples.
    if (ctx.store.has_structured_data(req->figure_id, req->series_index))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "append_data works on line and scatter series only; use set_samples");
        return HandleResult::Continue;
    }

    const bool is_3d = ctx.store.series_type(req->figure_id, req->series_index).ends_with("3d");
    if (req->data.size() % (is_3d ? 3 : 2) != 0)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      is_3d ? "append_data needs x, y, z for each point of a 3D series"
                            : "append_data needs x, y for each point");
        return HandleResult::Continue;
    }

    begin_change(ctx, req->figure_id, part_id(msg.header.type, {req->series_index}));
    auto op =
        ctx.store.append_series_data(req->figure_id, req->series_index, req->data, req->max_points);

    ipc::StateDiffPayload diff;
    diff.base_revision = ctx.store.revision() - 1;
    diff.new_revision  = ctx.store.revision();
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

    begin_change(ctx, req->figure_id, part_id(msg.header.type, {req->series_index}));
    bool removed = false;
    auto op      = ctx.store.remove_series(req->figure_id, req->series_index, &removed);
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
    diff.base_revision = ctx.store.revision() - 1;
    diff.new_revision  = ctx.store.revision();
    diff.ops.push_back(op);
    broadcast_diff_to_agents(ctx, diff);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

// Closes window @p wid.  An agent process that was spawned but has not connected
// yet closes when it says HELLO, or the window would open and stay.
static void close_window(DaemonContext& ctx, ipc::WindowId wid, const std::string& reason)
{
    for (auto& c : ctx.clients)
    {
        if (c.window_id == wid && c.conn)
        {
            c.closing = true;
            send_close_window(*c.conn, wid, ctx.graph.session_id(), reason);
            return;
        }
    }
    ctx.closing_windows.insert(wid);
}

// A figure left window @p wid: it goes on with its other figures, or closes.
static void close_or_go_on(DaemonContext& ctx, ipc::WindowId wid, const std::string& reason)
{
    const auto left = ctx.graph.figures_for_window(wid);
    if (left.empty())
    {
        close_window(ctx, wid, reason);
        return;
    }
    for (auto& c : ctx.clients)
    {
        if (c.window_id != wid || !c.conn)
            continue;
        send_assign_figures(*c.conn, wid, ctx.graph.session_id(), left, left[0]);
        send_figures(*c.conn, wid, ctx.graph.session_id(), ctx.store, ctx.feed, left);
        break;
    }
}

HandleResult handle_req_close_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_close_figure(msg.payload);
    if (!req || !ctx.store.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    // From a window: its user closed this figure there, and others are open.
    if (slot.window_id != ipc::INVALID_WINDOW)
    {
        if (ctx.graph.unassign_figure(req->figure_id, slot.window_id))
            notify_python_window_closed(ctx, req->figure_id, slot.window_id, "user_close");
        return HandleResult::Continue;
    }

    SPECTRA_LOG_DEBUG("daemon",
                      "Python: REQ_CLOSE_FIGURE figure={} (closing window, keeping figure)",
                      req->figure_id);

    // Its window closes, unless it is a tab in one with other figures.  The
    // clients hear it now: the process of the window may still be starting, and
    // an animation of the figure would go on until it is up and closed again.
    for (auto wid : ctx.graph.all_window_ids())
    {
        const auto figs = ctx.graph.figures_for_window(wid);
        if (std::find(figs.begin(), figs.end(), req->figure_id) == figs.end())
            continue;
        ctx.graph.unassign_figure(req->figure_id, wid);
        close_or_go_on(ctx, wid, "figure closed");
        notify_python_window_closed(ctx, req->figure_id, wid, "figure closed");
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
    for (const auto& c : req->changes)
        if ((c.node == ipc::PropertyNode::Series || c.node == ipc::PropertyNode::SeriesKind)
            && series_gone(ctx, slot, msg, c.figure_id, c.index))
            return HandleResult::Continue;

    for (const auto& c : req->changes)
        begin_change(ctx,
                     c.figure_id,
                     part_id(msg.header.type,
                             {static_cast<uint64_t>(c.node), c.index, c.annotation, c.props[0]}));

    // Otherwise the changes apply in order up to the first one refused.
    const uint64_t        base_rev = ctx.store.revision();
    std::vector<uint64_t> changed;
    std::string           why;
    size_t                applied = 0;
    for (; applied < req->changes.size(); ++applied)
    {
        const auto& c = req->changes[applied];
        if (!ctx.store.set_properties(c.figure_id,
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
        none.new_revision  = ctx.store.revision();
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
    diff.new_revision  = ctx.store.revision();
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
    if (!may_change(ctx, slot, msg, req->figure_id)
        || series_gone(ctx, slot, msg, req->figure_id, req->series_index))
        return HandleResult::Continue;
    if (req->values.size() > ipc::MAX_COLOR_VALUES)
        return refuse(ctx,
                      slot,
                      msg,
                      "At most " + std::to_string(ipc::MAX_COLOR_VALUES) + " colour values");
    const uint64_t base_rev = ctx.store.revision();
    ipc::DiffOp    op;
    const bool     ok =
        ctx.store.set_series_color_values(req->figure_id, req->series_index, req->values, &op);
    return answer_op(ctx,
                     slot,
                     msg,
                     base_rev,
                     ok,
                     std::move(op),
                     "Series " + std::to_string(req->series_index)
                         + " is not a scatter with as many points as values");
}

HandleResult handle_req_apply_style(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_apply_style(msg.payload);
    if (!req)
        return refuse(ctx, slot, msg, "Bad REQ_APPLY_STYLE payload");
    if (!may_change(ctx, slot, msg, req->figure_id))
        return HandleResult::Continue;
    const uint64_t base_rev = ctx.store.revision();
    ipc::DiffOp    op;
    const bool     ok = ctx.store.set_figure_style(req->figure_id, req->style, &op);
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
    const uint64_t base_rev = ctx.store.revision();
    std::string    why;
    if (!ctx.store.add_annotation(req->figure_id, req->axes_index, req->props, req->state, &why))
        return refuse(ctx, slot, msg, why);
    ipc::StateDiffPayload none;
    none.base_revision       = base_rev;
    none.new_revision        = ctx.store.revision();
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
    const uint64_t base_rev = ctx.store.revision();
    ipc::DiffOp    op;
    const bool     ok = ctx.store.clear_annotations(req->figure_id, req->axes_index, &op);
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
    ks.name      = req->name;
    ks.type      = 0;
    ks.value     = req->value;
    ks.min_val   = req->lower;
    ks.max_val   = req->upper;
    ks.figure_id = req->figure_id;
    // A knob of the same name in the figure stays as it was, as with the old request.
    // Windows get the knobs in their first snapshot; one that is open already
    // is told about a new knob.
    if (ctx.store.add_knob(ks))
    {
        ipc::DiffOp op;
        op.type      = ipc::DiffOp::Type::SET_KNOB_VALUE;
        op.figure_id = ks.figure_id;
        op.str_val   = ks.name;
        op.f1        = ks.value;
        op.f2        = ks.min_val;
        op.f3        = ks.max_val;
        ipc::StateDiffPayload diff;
        diff.base_revision = ctx.store.revision() - 1;
        diff.new_revision  = ctx.store.revision();
        diff.ops.push_back(std::move(op));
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

    std::vector<ipc::WindowId> windows;
    for (auto wid : ctx.graph.all_window_ids())
    {
        const auto figs = ctx.graph.figures_for_window(wid);
        if (std::find(figs.begin(), figs.end(), req->figure_id) != figs.end())
            windows.push_back(wid);
    }

    ctx.store.remove_figure(req->figure_id);
    ctx.graph.remove_figure(req->figure_id);
    for (auto& c : ctx.clients)
        c.client_figures.erase(req->figure_id);

    for (auto wid : windows)
        close_or_go_on(ctx, wid, "figure destroyed");

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_list_figures(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    ipc::RespFigureListPayload resp;
    resp.request_id = msg.header.request_id;
    resp.figure_ids = ctx.store.all_figure_ids();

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

    // The figures that scripts made are this client's too from now on.
    for (const uint64_t id : ctx.store.all_figure_ids())
        if (ctx.store.accepts_requests(id))
            slot.client_figures.insert(id);
    std::erase_if(ctx.ended_figures,
                  [&](const EndedFigure& f) { return slot.client_figures.contains(f.id); });

    // Send full snapshot so the reconnecting client can rebuild state
    auto snap = ctx.store.snapshot();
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
    slot.finished = true;
    slot.conn->close();
    return HandleResult::EraseAndContinue;
}

HandleResult handle_req_get_snapshot(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto snap = ctx.store.snapshot();
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_SNAPSHOT,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         ipc::encode_state_snapshot(snap));
    return HandleResult::Continue;
}

HandleResult handle_req_get_document(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    const auto err = [&](uint32_t code, const std::string& why)
    {
        send_resp_err(*slot.conn, ctx.graph.session_id(), msg.header.request_id, code, why);
        return HandleResult::Continue;
    };
    auto req = ipc::decode_req_get_document(msg.payload);
    if (!req)
        return err(400, "Bad REQ_GET_DOCUMENT payload");
    auto d = ctx.store.document(req->figure_id, req->samples);
    if (!d)
    {
        if (!req->samples || !ctx.store.document(req->figure_id, false))
            return err(404, "Figure not found");
        return err(413, "The figure's samples do not fit in one message; ask without them");
    }

    ipc::RespDocumentPayload resp;
    resp.figure_id    = req->figure_id;
    resp.window_group = d->window_group;
    resp.live_fps     = d->live_fps;
    resp.doc          = std::move(d->doc);
    resp.samples.reserve(d->samples.size());
    for (auto& s : d->samples)
    {
        ipc::StateSamplesPayload p;
        p.figure_id    = req->figure_id;
        p.series_index = s.series_index;
        p.append       = s.append;
        p.keep_points  = s.keep_points;
        p.data         = s.data.take();
        resp.samples.push_back(std::move(p));
    }
    const auto payload = ipc::encode_resp_document(resp);
    if (payload.size() > ipc::MAX_PAYLOAD_SIZE)
        return err(413, "The figure's samples do not fit in one message; ask without them");
    send_python_response(*slot.conn,
                         ipc::MessageType::RESP_DOCUMENT,
                         ctx.graph.session_id(),
                         msg.header.request_id,
                         payload);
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
    if (!req || !ctx.store.has_figure(req->figure_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Figure not found");
        return HandleResult::Continue;
    }

    if (enable)
        slot.live_figures.insert(req->figure_id);
    else
        slot.live_figures.erase(req->figure_id);
    set_live_fps(ctx, req->figure_id, enable, req->fps);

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

static void answer_export(DaemonContext& ctx, ipc::Connection& conn, const ExportQueue::Done& done)
{
    const auto& [code, message] = done.result;
    if (done.result.ok())
    {
        send_resp_ok(conn, ctx.graph.session_id(), done.request_id);
        return;
    }
    SPECTRA_LOG_WARN("daemon", "Export of figure {} failed: {}", done.figure_id, message);
    send_resp_err(conn, ctx.graph.session_id(), done.request_id, code, message);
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
    // document(), not documents(): an export must not change what the
    // windows count as sent.
    auto doc = ctx.store.document(req->figure_id, true);
    if (!doc)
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
    if (ctx.exports)
        ctx.exports->add({.document   = std::move(*doc),
                          .request    = std::move(*req),
                          .client_id  = slot.client_id,
                          .request_id = msg.header.request_id});
    else
        answer_export(ctx,
                      *slot.conn,
                      {.result     = export_figure(*doc, *req),
                       .figure_id  = req->figure_id,
                       .request_id = msg.header.request_id});
    return HandleResult::Continue;
}

void answer_exports(DaemonContext& ctx)
{
    if (!ctx.exports)
        return;
    for (const auto& done : ctx.exports->take_done())
        for (auto& c : ctx.clients)
            if (c.client_id == done.client_id && c.conn && c.conn->is_open())
                answer_export(ctx, *c.conn, done);
}

std::optional<HandleResult> handle_client_request(DaemonContext&      ctx,
                                                  ClientSlot&         slot,
                                                  const ipc::Message& msg)
{
    using ipc::MessageType;
    switch (msg.header.type)
    {
        case MessageType::REQ_CREATE_FIGURE:
            return handle_req_create_figure(ctx, slot, msg);
        case MessageType::REQ_CREATE_AXES:
            return handle_req_create_axes(ctx, slot, msg);
        case MessageType::REQ_ADD_SERIES:
            return handle_req_add_series(ctx, slot, msg);
        case MessageType::REQ_SET_SAMPLES:
            return handle_req_set_samples(ctx, slot, msg);
        case MessageType::REQ_SHOW:
            return handle_req_show(ctx, slot, msg);
        case MessageType::REQ_APPEND_DATA:
            return handle_req_append_data(ctx, slot, msg);
        case MessageType::REQ_REMOVE_SERIES:
            return handle_req_remove_series(ctx, slot, msg);
        case MessageType::REQ_CLOSE_FIGURE:
            return handle_req_close_figure(ctx, slot, msg);
        case MessageType::REQ_SET_PROPERTIES:
            return handle_req_set_properties(ctx, slot, msg);
        case MessageType::REQ_SET_COLOR_VALUES:
            return handle_req_set_color_values(ctx, slot, msg);
        case MessageType::REQ_APPLY_STYLE:
            return handle_req_apply_style(ctx, slot, msg);
        case MessageType::REQ_ADD_ANNOTATION:
            return handle_req_add_annotation(ctx, slot, msg);
        case MessageType::REQ_CLEAR_ANNOTATIONS:
            return handle_req_clear_annotations(ctx, slot, msg);
        case MessageType::REQ_ADD_KNOB:
            return handle_req_add_knob(ctx, slot, msg);
        case MessageType::REQ_DESTROY_FIGURE:
            return handle_req_destroy_figure(ctx, slot, msg);
        case MessageType::REQ_LIST_FIGURES:
            return handle_req_list_figures(ctx, slot, msg);
        case MessageType::REQ_RECONNECT:
            return handle_req_reconnect(ctx, slot, msg);
        case MessageType::REQ_DISCONNECT:
            return handle_req_disconnect(ctx, slot, msg);
        case MessageType::REQ_GET_SNAPSHOT:
            return handle_req_get_snapshot(ctx, slot, msg);
        case MessageType::REQ_GET_DOCUMENT:
            return handle_req_get_document(ctx, slot, msg);
        case MessageType::REQ_ANIM_START:
            return handle_req_anim_start(ctx, slot, msg);
        case MessageType::REQ_ANIM_STOP:
            return handle_req_anim_stop(ctx, slot, msg);
        case MessageType::REQ_EXPORT_FIGURE:
            return handle_req_export_figure(ctx, slot, msg);
        default:
            return std::nullopt;
    }
}

}   // namespace spectra::daemon
