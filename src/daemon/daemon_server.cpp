#include "daemon_server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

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

void refuse_unknown_request(ipc::Connection& conn, ipc::SessionId sid, const ipc::Message& msg)
{
    if (msg.header.request_id == ipc::INVALID_REQUEST)
        return;
    char type[8];
    std::snprintf(type, sizeof(type), "0x%04X", static_cast<unsigned>(msg.header.type));
    send_resp_err(
        conn,
        sid,
        msg.header.request_id,
        501,
        "Unknown request " + std::string(type) + ": this Spectra backend speaks IPC protocol "
            + std::to_string(ipc::PROTOCOL_MAJOR) + "." + std::to_string(ipc::PROTOCOL_MINOR));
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

// Whether window @p c took all it was sent.
bool is_ready(const ClientSlot& c)
{
    if (c.conn->unsent() > 0)
        return false;
    ipc::PollSocket window{.fd = c.conn->fd(), .want_write = true};
    return ipc::poll_sockets({&window, 1}, 0) == 1 && window.writable;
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
    // An update that also holds another client's waiting change goes to every
    // window whole.
    std::vector<uint64_t> mixed;
    if (ctx.pacer)
    {
        const auto t = ctx.pacer->now();
        for (uint64_t id : figure_ids)
        {
            if (ctx.pacer->is_waiting(id))
                mixed.push_back(id);
            ctx.pacer->sent(id, t);
        }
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
            const bool skip = c.window_id == skip_window && u.properties_first
                              && std::find(mixed.begin(), mixed.end(), u.figure_id) == mixed.end();
            const size_t first = skip ? 1 : 0;
            for (size_t i = first; i < u.messages.size(); ++i)
            {
                auto& m            = u.messages[i];
                m.header.window_id = c.window_id;
                c.conn->send(m);
            }
        }
    }
}

// Sends the windows that show app figure @p id what @p held names of it.
void send_app_change(DaemonContext& ctx, uint64_t id, const HeldAppChange& held)
{
    const auto document = ctx.store.document(id, held.whole);
    if (!document)
        return;
    const auto sid      = ctx.graph.session_id();
    const auto revision = ctx.store.revision();
    // The messages for any window: send_to() fills in which.
    std::vector<ipc::Message> messages;
    if (held.whole)
        messages = ipc::document_messages(*document, sid, 0, revision);
    else
    {
        if (held.properties)
            messages.push_back(ipc::properties_message(*document, sid, 0, revision));
        ctx.store.read(
            [&](const FigureStore::Reader& figures)
            {
                const auto f = figures.find(id);
                if (!f)
                    return;
                const auto all = ipc::figure_series(*f->figure);
                for (uint32_t index : held.series)
                    if (index < all.size())
                        for (const auto& block : ipc::series_samples(*all[index], index))
                            messages.push_back(ipc::samples_message(id, block, sid, 0));
            });
    }
    for (auto& c : ctx.clients)
    {
        if (!is_window(c) || !shown_by(ctx, c, id))
            continue;
        for (auto& m : messages)
        {
            m.header.window_id = c.window_id;
            c.conn->send(m);
        }
    }
}
}   // namespace

bool windows_ready(const DaemonContext& ctx, uint64_t id)
{
    return std::all_of(ctx.clients.begin(),
                       ctx.clients.end(),
                       [&](const ClientSlot& c)
                       { return !is_window(c) || !shown_by(ctx, c, id) || is_ready(c); });
}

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
    if (pacer && pacer->deferring && skip_window == ipc::INVALID_WINDOW)
    {
        // A client's change: its figures go now, or wait.
        if (!rest.ops.empty())
            send_to_windows(ctx, rest, {}, skip_window);
        for (uint64_t id : ids)
            pacer->changed(id, pacer->now());
        flush_due(ctx);
        return;
    }
    // Anything else goes at once.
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

namespace
{
PublishPacer::Change change_of(ipc::MessageType t)
{
    using T      = ipc::MessageType;
    using Change = PublishPacer::Change;
    switch (t)
    {
        case T::REQ_ADD_SERIES:
        case T::REQ_REMOVE_SERIES:
            return Change::Structure;
        case T::REQ_SET_SAMPLES:
        case T::REQ_APPEND_DATA:
            return Change::Samples;
        case T::REQ_PUBLISH_TOPIC_SAMPLES:
            return Change::Single;
        default:
            return Change::Part;
    }
}
}   // namespace

uint64_t part_id(ipc::MessageType type, std::initializer_list<uint64_t> numbers)
{
    // FNV-1a: two parts with one number only end a frame early.
    uint64_t hash = 14695981039346656037ull;
    auto     add  = [&](uint64_t n) { hash = (hash ^ n) * 1099511628211ull; };
    add(static_cast<uint64_t>(type));
    for (uint64_t n : numbers)
        add(n);
    return hash;
}

void begin_change(DaemonContext& ctx, uint64_t id, uint64_t what)
{
    if (!ctx.pacer || !ctx.pacer->deferring)
        return;
    const auto t = ctx.pacer->now();
    if (!ctx.pacer->same_again(id, what, t) || !ctx.pacer->may_go(id, t) || !windows_ready(ctx, id))
        return;
    const uint64_t ids[] = {id};
    send_to_windows(ctx, {}, ids, ipc::INVALID_WINDOW);
    ctx.pacer->same_again(id, what, t);
}

PublishScope::PublishScope(DaemonContext& ctx, ipc::MessageType t) : ctx_(ctx)
{
    if (!ctx_.pacer)
        return;
    ctx_.pacer->deferring = defers_publish(t);
    ctx_.pacer->change    = change_of(t);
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

void flush_waiting(DaemonContext& ctx, uint64_t id)
{
    const uint64_t ids[] = {id};
    if (ctx.pacer && ctx.pacer->is_waiting(id))
        send_to_windows(ctx, {}, ids, ipc::INVALID_WINDOW);
}

void flush_due(DaemonContext& ctx)
{
    for (auto it = ctx.held_app_changes.begin(); it != ctx.held_app_changes.end();)
    {
        if (!windows_ready(ctx, it->first))
        {
            ++it;
            continue;
        }
        send_app_change(ctx, it->first, it->second);
        it = ctx.held_app_changes.erase(it);
    }
    if (!ctx.pacer)
        return;
    std::vector<uint64_t> ids = ctx.pacer->due(ctx.pacer->now());
    std::erase_if(ids, [&](uint64_t id) { return !windows_ready(ctx, id); });
    if (!ids.empty())
        send_to_windows(ctx, {}, ids, ipc::INVALID_WINDOW);
}

int publish_timeout_ms(const DaemonContext& ctx)
{
    if (!ctx.pacer)
        return -1;
    const auto t = ctx.pacer->now();
    for (uint64_t id : ctx.pacer->due(t))
        if (windows_ready(ctx, id))
            return 0;
    const auto next = ctx.pacer->next_due(t);
    if (!next)
        return -1;
    return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(*next - t).count());
}

bool waits_to_send(const DaemonContext& ctx, const ClientSlot& c)
{
    if (!c.conn || !c.conn->is_open())
        return false;
    if (c.conn->unsent() > 0)
        return true;
    if (!is_window(c))
        return false;
    // A figure that is due waits for this window: not when it is ready (the
    // figure then waits for another one, and polling this one would spin).
    bool wanted = false;
    for (const auto& [id, held] : ctx.held_app_changes)
        wanted = wanted || shown_by(ctx, c, id);
    if (ctx.pacer && !wanted)
        for (uint64_t id : ctx.pacer->due(ctx.pacer->now()))
            wanted = wanted || shown_by(ctx, c, id);
    return wanted && !is_ready(c);
}

void set_live_fps(DaemonContext& ctx, uint64_t figure_id, bool live, float fps)
{
    ctx.store.set_live_fps(figure_id, live ? fps : 0.0f);
    ipc::DiffOp op;
    op.type      = ipc::DiffOp::Type::SET_LIVE_FPS;
    op.figure_id = figure_id;
    op.f1        = live ? fps : 0.0;
    op.bool_val  = live;
    ipc::StateDiffPayload diff;
    diff.base_revision = ctx.store.revision();
    diff.new_revision  = ctx.store.revision();
    diff.ops.push_back(std::move(op));
    broadcast_diff_to_agents(ctx, diff);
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

void drop_ended_figures(DaemonContext& ctx)
{
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(ctx.ended_figures,
                  [&](const EndedFigure& f)
                  {
                      const uint64_t id = f.id;
                      if (now < f.keep_until || ctx.graph.any_in_window({id}))
                          return false;
                      ctx.store.remove_figure(id);
                      ctx.graph.remove_figure(id);
                      return true;
                  });
}

bool others_use_backend(const DaemonContext& ctx, const ClientSlot& slot)
{
    for (const auto& c : ctx.clients)
        if (&c != &slot && c.handshake_done && c.client_type != ClientType::AGENT && c.conn
            && c.conn->is_open())
            return true;
    for (const auto wid : ctx.graph.all_window_ids())
        for (const uint64_t id : ctx.graph.figures_for_window(wid))
            if (std::none_of(slot.app_ids.begin(),
                             slot.app_ids.end(),
                             [&](const auto& ids) { return ids.second == id; }))
                return true;
    return false;
}

std::string failed_to_start(const std::string& how)
{
    return "failed to start: " + how;
}

void release_client_slot(DaemonContext& ctx, ClientSlot& slot, const std::string& reason)
{
    // Nothing streams into its figures any more: a window that stays open is at rest.
    std::unordered_set<uint64_t> live = std::move(slot.live_figures);
    slot.live_figures.clear();
    for (const auto& [app_id, id] : slot.app_ids)
    {
        ctx.ended_figures.push_back({id, {}});
        live.insert(id);
    }
    slot.app_ids.clear();
    const auto made = std::move(slot.client_figures);
    slot.client_figures.clear();
    for (const uint64_t id : made)
        if (std::none_of(ctx.clients.begin(),
                         ctx.clients.end(),
                         [&](const ClientSlot& c) { return c.client_figures.contains(id); }))
            ctx.ended_figures.push_back({id,
                                         slot.finished
                                             ? std::chrono::steady_clock::time_point{}
                                             : std::chrono::steady_clock::now() + RECONNECT_TIME});
    for (const uint64_t id : live)
        if (ctx.store.has_figure(id)
            && std::none_of(ctx.clients.begin(),
                            ctx.clients.end(),
                            [&](const ClientSlot& c) { return c.live_figures.contains(id); }))
            set_live_fps(ctx, id, false, 0.0f);
    if (slot.window_id != ipc::INVALID_WINDOW)
    {
        const auto wid = slot.window_id;
        slot.window_id = ipc::INVALID_WINDOW;
        auto orphaned  = ctx.graph.remove_agent(wid);
        // A window that closes says so first (EVT_WINDOW): this one has no figures then.
        const std::string why =
            slot.opened || slot.closing ? reason : failed_to_start("its process ended");
        for (auto fid : orphaned)
            notify_python_window_closed(ctx, fid, wid, why);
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
