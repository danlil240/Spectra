#include "daemon_server.hpp"

#include <algorithm>
#include <chrono>

#include "python_message_handler.hpp"

#include "../ipc/codec.hpp"
#include "topic_message_handler.hpp"

namespace spectra::daemon
{

bool send_assign_figures(ipc::Connection&             conn,
                         ipc::WindowId                wid,
                         ipc::SessionId               sid,
                         const std::vector<uint64_t>& figure_ids,
                         uint64_t                     active_figure_id)
{
    ipc::CmdAssignFiguresPayload payload;
    payload.window_id        = wid;
    payload.figure_ids       = figure_ids;
    payload.active_figure_id = active_figure_id;

    ipc::Message msg;
    msg.header.type        = ipc::MessageType::CMD_ASSIGN_FIGURES;
    msg.header.session_id  = sid;
    msg.header.window_id   = wid;
    msg.payload            = ipc::encode_cmd_assign_figures(payload);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_state_snapshot(ipc::Connection&                 conn,
                         ipc::WindowId                    wid,
                         ipc::SessionId                   sid,
                         const ipc::StateSnapshotPayload& snap)
{
    ipc::Message msg;
    msg.header.type        = ipc::MessageType::STATE_SNAPSHOT;
    msg.header.session_id  = sid;
    msg.header.window_id   = wid;
    msg.payload            = ipc::encode_state_snapshot(snap);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_figures(ipc::Connection&             conn,
                  ipc::WindowId                wid,
                  ipc::SessionId               sid,
                  const FigureStore&           store,
                  WindowFeed&                  feed,
                  const std::vector<uint64_t>& figure_ids)
{
    const ipc::Revision rev = store.revision();
    for (const auto& d : feed.documents(figure_ids))
        for (const auto& m : ipc::document_messages(d, sid, wid, rev))
            if (!conn.send(m))
                return false;
    // The documents carry the figures: the snapshot only lists them.
    return send_state_snapshot(conn, wid, sid, store.snapshot(figure_ids));
}

bool send_state_diff(ipc::Connection&             conn,
                     ipc::WindowId                wid,
                     ipc::SessionId               sid,
                     const ipc::StateDiffPayload& diff)
{
    ipc::Message msg;
    msg.header.type        = ipc::MessageType::STATE_DIFF;
    msg.header.session_id  = sid;
    msg.header.window_id   = wid;
    msg.payload            = ipc::encode_state_diff(diff);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_close_window(ipc::Connection&   conn,
                       ipc::WindowId      wid,
                       ipc::SessionId     sid,
                       const std::string& reason)
{
    ipc::CmdCloseWindowPayload payload;
    payload.window_id = wid;
    payload.reason    = reason;

    ipc::Message msg;
    msg.header.type        = ipc::MessageType::CMD_CLOSE_WINDOW;
    msg.header.session_id  = sid;
    msg.header.window_id   = wid;
    msg.payload            = ipc::encode_cmd_close_window(payload);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_python_response(ipc::Connection&            conn,
                          ipc::MessageType            type,
                          ipc::SessionId              sid,
                          ipc::RequestId              req_id,
                          const std::vector<uint8_t>& payload)
{
    ipc::Message msg;
    msg.header.type        = type;
    msg.header.session_id  = sid;
    msg.header.request_id  = req_id;
    msg.payload            = payload;
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_resp_err(ipc::Connection&   conn,
                   ipc::SessionId     sid,
                   ipc::RequestId     req_id,
                   uint32_t           code,
                   const std::string& message)
{
    ipc::Message msg;
    msg.header.type        = ipc::MessageType::RESP_ERR;
    msg.header.session_id  = sid;
    msg.header.request_id  = req_id;
    msg.payload            = ipc::encode_resp_err({req_id, code, message});
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

bool send_resp_ok(ipc::Connection& conn,
                  ipc::SessionId   sid,
                  ipc::RequestId   req_id,
                  ipc::WindowId    wid)
{
    ipc::Message msg;
    msg.header.type        = ipc::MessageType::RESP_OK;
    msg.header.session_id  = sid;
    msg.header.request_id  = req_id;
    msg.header.window_id   = wid;
    msg.payload            = ipc::encode_resp_ok({req_id});
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    return conn.send(msg);
}

namespace
{
bool is_window(const ClientSlot& c)
{
    return c.conn && c.handshake_done && c.client_type == ClientType::AGENT;
}

bool shown_by(const DaemonContext& ctx, const ClientSlot& c, uint64_t id)
{
    const auto shown = ctx.graph.figures_for_window(c.window_id);
    return std::find(shown.begin(), shown.end(), id) != shown.end();
}

// Whether every window that shows figure @p id can take data without blocking.
bool windows_ready(const DaemonContext& ctx, uint64_t id)
{
    for (const auto& c : ctx.clients)
    {
        if (!is_window(c) || !shown_by(ctx, c, id))
            continue;
        ipc::PollSocket window{.fd = c.conn->fd(), .want_write = true};
        if (ipc::poll_sockets({&window, 1}, 0) < 1 || !window.writable)
            return false;
    }
    return true;
}

// Sends @p rest (ops outside documents) and the updates of @p figure_ids.
void send_to_windows(DaemonContext&               ctx,
                     const ipc::StateDiffPayload& rest,
                     std::span<const uint64_t>    figure_ids,
                     ipc::WindowId                skip_window)
{
    const auto sid   = ctx.graph.session_id();
    auto       shown = [&](uint64_t id)
    {
        return std::any_of(ctx.clients.begin(),
                           ctx.clients.end(),
                           [&](const ClientSlot& c)
                           { return is_window(c) && shown_by(ctx, c, id); });
    };
    if (ctx.pacer)
    {
        const auto t = ctx.pacer->now();
        for (uint64_t id : figure_ids)
            ctx.pacer->sent(id, t);
    }
    auto updates = ctx.feed.window_updates(figure_ids, sid, shown);
    for (auto& c : ctx.clients)
    {
        if (!is_window(c))
            continue;
        if (!rest.ops.empty())
            send_state_diff(*c.conn, c.window_id, sid, rest);
        for (auto& u : updates)
        {
            if (!shown_by(ctx, c, u.figure_id))
                continue;
            // The window a change came from has its properties (and may be
            // panning past them); samples and structure it takes like the
            // others, so that every window holds what the model sent.
            const size_t first = c.window_id == skip_window && u.properties_first ? 1 : 0;
            for (size_t i = first; i < u.messages.size(); ++i)
            {
                auto& m            = u.messages[i];
                m.header.window_id = c.window_id;
                c.conn->send(m);
            }
        }
    }
}
}   // namespace

void publish_to_windows(DaemonContext&               ctx,
                        const ipc::StateDiffPayload& diff,
                        ipc::WindowId                skip_window,
                        std::span<const uint64_t>    changed)
{
    ipc::StateDiffPayload rest;
    rest.base_revision = diff.base_revision;
    rest.new_revision  = diff.new_revision;
    auto ids           = ctx.feed.changed_figures(diff, rest, changed);

    PublishPacer* pacer = ctx.pacer;
    if (pacer && pacer->deferring && rest.ops.empty() && skip_window == ipc::INVALID_WINDOW)
    {
        // A client's change: its figures go now, or wait for their interval.
        const auto t = pacer->now();
        std::erase_if(ids, [&](uint64_t id) { return !pacer->admit(id, t); });
        if (!ids.empty())
            send_to_windows(ctx, rest, ids, skip_window);
        return;
    }
    // Anything else goes at once, after what waits (so it keeps its order).
    if (pacer)
        flush_waiting(ctx);
    send_to_windows(ctx, rest, ids, skip_window);
}

void send_state_ops(DaemonContext& ctx, const ipc::StateOpsPayload& p)
{
    ipc::Message msg;
    msg.header.type        = ipc::MessageType::STATE_OPS;
    msg.header.session_id  = ctx.graph.session_id();
    msg.payload            = ipc::encode_state_ops(p);
    msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
    for (auto& c : ctx.clients)
    {
        if (!is_window(c) || !shown_by(ctx, c, p.figure_id))
            continue;
        msg.header.window_id = c.window_id;
        c.conn->send(msg);
    }
    // Samples the ops replaced (a contour's coordinates, after a Set of its
    // extent) follow them to every window, the sender's too: its cache holds
    // the old ones.
    if (ctx.feed.samples_waiting(p.figure_id))
    {
        if (ctx.pacer)
            flush_waiting(ctx);
        const uint64_t ids[] = {p.figure_id};
        send_to_windows(ctx, ipc::StateDiffPayload{}, ids, ipc::INVALID_WINDOW);
    }
}

bool defers_publish(ipc::MessageType t)
{
    using T = ipc::MessageType;
    switch (t)
    {
        case T::REQ_CREATE_AXES:
        case T::REQ_ADD_SERIES:
        case T::REQ_SET_SAMPLES:
        case T::REQ_APPEND_DATA:
        case T::REQ_REMOVE_SERIES:
        case T::REQ_SET_PROPERTIES:
        case T::REQ_SET_COLOR_VALUES:
        case T::REQ_APPLY_STYLE:
        case T::REQ_ADD_ANNOTATION:
        case T::REQ_CLEAR_ANNOTATIONS:
        case T::REQ_ADD_KNOB:
        case T::REQ_PUBLISH_TOPIC_SAMPLES:
            return true;
        default:
            return false;
    }
}

PublishScope::PublishScope(DaemonContext& ctx, ipc::MessageType t) : ctx_(ctx)
{
    if (!ctx_.pacer)
        return;
    ctx_.pacer->deferring = defers_publish(t);
    if (!ctx_.pacer->deferring)
        flush_waiting(ctx_);
}

PublishScope::~PublishScope()
{
    if (ctx_.pacer)
        ctx_.pacer->deferring = false;
}

void flush_waiting(DaemonContext& ctx)
{
    if (!ctx.pacer)
        return;
    const auto ids = ctx.pacer->waiting();
    if (!ids.empty())
        send_to_windows(ctx, {}, ids, ipc::INVALID_WINDOW);
}

void flush_due(DaemonContext& ctx)
{
    if (!ctx.pacer)
        return;
    std::vector<uint64_t> ids;
    for (const auto& d : ctx.pacer->due(ctx.pacer->now()))
        if (d.forced || windows_ready(ctx, d.id))
            ids.push_back(d.id);
    if (!ids.empty())
        send_to_windows(ctx, {}, ids, ipc::INVALID_WINDOW);
}

int publish_timeout_ms(const DaemonContext& ctx)
{
    if (!ctx.pacer)
        return -1;
    const auto next = ctx.pacer->next_due();
    if (!next)
        return -1;
    const auto t = ctx.pacer->now();
    if (*next <= t)
    {
        for (const auto& d : ctx.pacer->due(t))
            if (d.forced || windows_ready(ctx, d.id))
                return 0;
        // Due, but its windows are busy: look again shortly, and at the cap.
        const auto cap = ctx.pacer->next_cap();
        const auto ms  = cap ? std::chrono::ceil<std::chrono::milliseconds>(*cap - t).count() : 2;
        return static_cast<int>(std::clamp<long long>(ms, 0, 2));
    }
    return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(*next - t).count());
}

void broadcast_diff_to_agents(DaemonContext& ctx, const ipc::StateDiffPayload& diff)
{
    publish_to_windows(ctx, diff);
}

void broadcast_diff_to_all(DaemonContext& ctx, const ipc::StateDiffPayload& diff)
{
    publish_to_windows(ctx, diff);
    for (auto& c : ctx.clients)
        if (c.conn && c.handshake_done && !is_window(c))
            send_state_diff(*c.conn, c.window_id, ctx.graph.session_id(), diff);
}

void notify_python_window_closed(DaemonContext&     ctx,
                                 uint64_t           figure_id,
                                 ipc::WindowId      window_id,
                                 const std::string& reason)
{
    ipc::EvtWindowClosedPayload evt;
    evt.figure_id    = figure_id;
    evt.window_id    = window_id;
    evt.reason       = reason;
    auto evt_payload = ipc::encode_evt_window_closed(evt);

    for (auto& c : ctx.clients)
    {
        if (c.conn && c.conn->is_open() && c.handshake_done && c.client_type == ClientType::PYTHON)
        {
            ipc::Message evt_msg;
            evt_msg.header.type        = ipc::MessageType::EVT_WINDOW_CLOSED;
            evt_msg.header.session_id  = ctx.graph.session_id();
            evt_msg.payload            = evt_payload;
            evt_msg.header.payload_len = static_cast<uint32_t>(evt_msg.payload.size());
            c.conn->send(evt_msg);
        }
    }
}

void redistribute_orphaned_figures(DaemonContext& ctx, const std::vector<uint64_t>& orphaned)
{
    if (orphaned.empty())
        return;

    auto remaining = ctx.graph.all_window_ids();
    if (remaining.empty())
        return;

    auto target = remaining[0];
    for (auto fid : orphaned)
        ctx.graph.assign_figure(fid, target);

    auto figs = ctx.graph.figures_for_window(target);
    for (auto& c : ctx.clients)
    {
        if (c.window_id == target && c.conn)
        {
            send_assign_figures(*c.conn,
                                target,
                                ctx.graph.session_id(),
                                figs,
                                figs.empty() ? 0 : figs[0]);
            break;
        }
    }
}

void end_apps_without_windows(DaemonContext& ctx)
{
    for (auto& c : ctx.clients)
    {
        // A window that is still starting has its figures already.
        if (c.app_figures.empty() || ctx.graph.any_in_window(c.app_figures))
            continue;
        c.app_figures.clear();
        if (c.conn && c.conn->is_open())
            send_close_window(*c.conn, c.window_id, ctx.graph.session_id(), "windows_closed");
    }
}

void release_client_slot(DaemonContext& ctx, ClientSlot& slot, const std::string& reason)
{
    if (slot.window_id != ipc::INVALID_WINDOW)
    {
        const auto wid = slot.window_id;
        slot.window_id = ipc::INVALID_WINDOW;
        auto orphaned  = ctx.graph.remove_agent(wid);
        for (auto fid : orphaned)
            notify_python_window_closed(ctx, fid, wid, reason);
    }
    if (slot.client_id != 0)
    {
        const auto cid = slot.client_id;
        slot.client_id = 0;
        ctx.topics.on_client_disconnect(cid);
        if (ctx.samples_chunks)
            ctx.samples_chunks->drop_client(cid);
        broadcast_topic_list_changed(ctx);
    }
}

}   // namespace spectra::daemon
