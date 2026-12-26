#include "topic_message_handler.hpp"

#include <algorithm>
#include <iostream>

#include "../ipc/codec.hpp"
#include "../core/data_binding.hpp"

namespace spectra::daemon
{

namespace
{

// Send a typed Python-style response to a single client.
bool send_resp_subscribe(ipc::Connection& conn,
                         ipc::SessionId   sid,
                         ipc::RequestId   req_id,
                         uint32_t         series_index)
{
    ipc::RespSubscribeTopicPayload p;
    p.request_id   = req_id;
    p.series_index = series_index;
    return send_python_response(conn,
                                ipc::MessageType::RESP_SUBSCRIBE_TOPIC,
                                sid,
                                req_id,
                                ipc::encode_resp_subscribe_topic(p));
}

bool send_resp_topic_list(ipc::Connection&                        conn,
                          ipc::SessionId                          sid,
                          ipc::RequestId                          req_id,
                          const std::vector<TopicRegistry::Info>& infos)
{
    ipc::RespTopicListPayload p;
    p.request_id = req_id;
    p.topics.reserve(infos.size());
    for (const auto& i : infos)
    {
        ipc::TopicInfoEntry e;
        e.name             = i.name;
        e.kind             = i.kind;
        e.unit             = i.unit;
        e.estimated_hz     = i.estimated_hz;
        e.total_samples    = i.total_samples;
        e.last_publish_ns  = i.last_publish_ns;
        e.subscriber_count = i.subscriber_count;
        e.publisher_online = i.publisher_online;
        p.topics.push_back(std::move(e));
    }
    return send_python_response(conn,
                                ipc::MessageType::RESP_TOPIC_LIST,
                                sid,
                                req_id,
                                ipc::encode_resp_topic_list(p));
}

}   // namespace

void broadcast_topic_list_changed(DaemonContext& ctx)
{
    ipc::EvtTopicListChangedPayload p;
    auto                            payload = ipc::encode_evt_topic_list_changed(p);
    for (auto& c : ctx.clients)
    {
        if (!c.conn || !c.conn->is_open() || !c.handshake_done)
            continue;
        ipc::Message msg;
        msg.header.type       = ipc::MessageType::EVT_TOPIC_LIST_CHANGED;
        msg.header.session_id = ctx.graph.session_id();
        msg.payload           = payload;
        c.conn->send(msg);
    }
}

// The newest x of the topics in this axes and in those that share its x.
static std::optional<double> newest_topic_x(DaemonContext& ctx,
                                            uint64_t       figure_id,
                                            uint32_t       axes_index)
{
    const auto axes = ctx.store.axes_sharing_x(figure_id, axes_index);
    return ctx.topics.newest_x(
        [&](const TopicSubscription& s)
        {
            return s.figure_id == figure_id
                   && std::find(axes.begin(), axes.end(), s.axes_index) != axes.end();
        });
}

void append_topic_samples_to_subscribers(DaemonContext&                        ctx,
                                         const std::string&                    name,
                                         const std::vector<double>&            samples,
                                         const std::vector<TopicSubscription>& subs,
                                         ipc::StateDiffPayload&                diff,
                                         std::vector<uint64_t>&                changed)
{
    if (subs.empty() || samples.empty())
        return;
    // Subscribed series keep a rolling window the size of the topic ring so
    // their memory stays bounded; the windows get the new samples only.
    const size_t max_points = ctx.topics.ring_capacity_of(name).value_or(4096u);
    for (const auto& s : subs)
    {
        if (!ctx.store.has_figure(s.figure_id))
            continue;
        if (ctx.store.start_date_axis(s.figure_id, s.axes_index, samples.front()))
            changed.push_back(s.figure_id);
        diff.ops.push_back(
            ctx.store.append_series_data(s.figure_id, s.series_index, samples, max_points));
        if (ctx.topics.take_window_end(s))
        {
            ctx.store.end_live_window(s.figure_id, s.axes_index);
            changed.push_back(s.figure_id);
        }
        else if (const auto x = newest_topic_x(ctx, s.figure_id, s.axes_index);
                 x && ctx.store.keep_newest_in_view(s.figure_id, s.axes_index, *x))
            changed.push_back(s.figure_id);
        for (auto& op : ctx.store.fit_followed_axes(s.figure_id, s.axes_index))
            diff.ops.push_back(std::move(op));
    }
}

void drain_topic_ingest(DaemonContext& ctx, TopicIngestQueue& queue)
{
    auto batches = queue.drain();
    if (batches.empty())
        return;

    IngestResult result = apply_ingest_batches(ctx.topics, batches);
    for (const auto& name : result.declared)
        std::cerr << "[spectra-backend] Bridge topic declared: " << name << "\n";

    ipc::StateDiffPayload diff;
    std::vector<uint64_t> changed;
    diff.base_revision = ctx.store.revision();
    for (const auto& t : result.fanout)
        append_topic_samples_to_subscribers(ctx, t.name, t.samples, t.subs, diff, changed);
    if (!diff.ops.empty())
    {
        diff.new_revision = ctx.store.revision();
        publish_to_windows(ctx, diff, ipc::INVALID_WINDOW, changed);
    }
    if (result.topic_list_changed)
        broadcast_topic_list_changed(ctx);
}

HandleResult handle_req_declare_topic(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto req = ipc::decode_req_declare_topic(msg.payload);
    if (!req || req->name.empty())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_DECLARE_TOPIC payload");
        return HandleResult::Continue;
    }

    auto r =
        ctx.topics.declare(req->name, req->kind, req->unit, req->ring_capacity, slot.client_id);
    if (r == TopicRegistry::DeclareResult::Conflict)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      409,
                      "Topic '" + req->name + "' is already published by another program");
        return HandleResult::Continue;
    }

    std::cerr << "[spectra-backend] Topic declared: " << req->name
              << " kind=" << static_cast<int>(req->kind) << " unit=" << req->unit << "\n";

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    broadcast_topic_list_changed(ctx);
    return HandleResult::Continue;
}

HandleResult handle_req_publish_topic_samples(DaemonContext&      ctx,
                                              ClientSlot&         slot,
                                              const ipc::Message& msg)
{
    auto req = ipc::decode_req_publish_topic_samples(msg.payload);
    if (!req || req->name.empty())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_PUBLISH_TOPIC_SAMPLES payload");
        return HandleResult::Continue;
    }

    auto declared_kind = ctx.topics.kind_of(req->name);
    if (!declared_kind)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Topic not declared");
        return HandleResult::Continue;
    }
    if (!ctx.topics.is_owner(req->name, slot.client_id))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      409,
                      "Topic '" + req->name + "' was declared by another client");
        return HandleResult::Continue;
    }
    if (req->samples.size() % TopicRegistry::stride_for(*declared_kind) != 0)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Sample count is not a multiple of the topic stride");
        return HandleResult::Continue;
    }

    ipc::TopicKind                 kind = ipc::TopicKind::Scalar2D;
    std::vector<TopicSubscription> subs;
    std::vector<double>            gap;
    if (!ctx.topics.publish(req->name, req->samples, &kind, &subs, 0, &gap))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Topic not declared");
        return HandleResult::Continue;
    }

    // Fan out to subscribed (figure, series).
    if (!subs.empty() && !req->samples.empty())
    {
        ipc::StateDiffPayload diff;
        std::vector<uint64_t> changed;
        diff.base_revision = ctx.store.revision();
        req->samples.insert(req->samples.begin(), gap.begin(), gap.end());
        append_topic_samples_to_subscribers(ctx, req->name, req->samples, subs, diff, changed);
        if (!diff.ops.empty())
        {
            diff.new_revision = ctx.store.revision();
            publish_to_windows(ctx, diff, ipc::INVALID_WINDOW, changed);
        }
    }

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_req_subscribe_topic(DaemonContext&      ctx,
                                        ClientSlot&         slot,
                                        const ipc::Message& msg)
{
    auto req = ipc::decode_req_subscribe_topic(msg.payload);
    if (!req || req->name.empty())
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_SUBSCRIBE_TOPIC payload");
        return HandleResult::Continue;
    }
    // When figure_id == 0 and the request comes from a window agent, auto-create
    // a new figure with one default axes and assign it to the requesting window.
    if (req->figure_id == 0 && slot.window_id != ipc::INVALID_WINDOW)
    {
        auto kind  = ctx.topics.kind_of(req->name).value_or(ipc::TopicKind::Scalar2D);
        bool is_3d = (kind == ipc::TopicKind::Scalar3D);

        auto fid = ctx.store.create_figure(req->name);
        ctx.graph.register_figure(fid, req->name);
        ctx.store.add_axes(fid, is_3d);
        ctx.graph.assign_figure(fid, slot.window_id);

        auto assigned = ctx.graph.figures_for_window(slot.window_id);
        send_assign_figures(*slot.conn, slot.window_id, ctx.graph.session_id(), assigned, fid);
        send_figures(*slot.conn,
                     slot.window_id,
                     ctx.graph.session_id(),
                     ctx.store,
                     ctx.feed,
                     assigned);

        req->figure_id  = fid;
        req->axes_index = 0;

        std::cerr << "[spectra-backend] Auto-created figure " << fid
                  << " for topic drag-drop: " << req->name << "\n";
    }

    if (std::string why; !ctx.store.accepts_requests(req->figure_id, &why))
    {
        // An unknown figure, or one its app draws.
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      ctx.store.has_figure(req->figure_id) ? 403 : 404,
                      why);
        return HandleResult::Continue;
    }
    if (!ctx.topics.exists(req->name))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Topic not declared");
        return HandleResult::Continue;
    }

    ipc::Revision         base_revision = ctx.store.revision();
    ipc::StateDiffPayload subscription_diff;
    uint32_t              series_index = req->series_index;
    // Auto-create a series on the target axes when sentinel is used.
    if (series_index == 0xFFFFFFFFu)
    {
        auto        kind = ctx.topics.kind_of(req->name).value_or(ipc::TopicKind::Scalar2D);
        std::string type = (kind == ipc::TopicKind::Scalar3D) ? "line3d" : "line";

        uint32_t              new_index = 0;
        ipc::StateDiffPayload diff;
        auto                  op = ctx.store.add_series_with_diff(req->figure_id,
                                                 req->name,
                                                 type,
                                                 req->axes_index,
                                                 new_index);
        diff.ops.push_back(std::move(op));
        diff.new_revision  = ctx.store.revision();
        diff.base_revision = diff.new_revision > 0 ? diff.new_revision - 1 : 0;
        broadcast_diff_to_agents(ctx, diff);
        series_index = new_index;
        // The Topics panel finds topic plots by it, and layouts save it.
        ctx.store.set_series_data_binding(req->figure_id,
                                          series_index,
                                          topic_binding_uri(req->name));
    }

    TopicSubscription sub;
    sub.figure_id       = req->figure_id;
    sub.axes_index      = req->axes_index;
    sub.series_index    = series_index;
    const LiveView view = ctx.store.start_live_window(req->figure_id,
                                                      req->axes_index,
                                                      req->live_window,
                                                      ctx.topics.shape_of(req->name));
    if (view == LiveView::Started)
        sub.live_window = req->live_window;
    std::vector<double> retained_samples;
    if (!ctx.topics.subscribe(req->name, sub, nullptr, &retained_samples))
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      404,
                      "Topic not declared");
        return HandleResult::Continue;
    }

    if (!retained_samples.empty())
    {
        ctx.store.start_date_axis(req->figure_id, req->axes_index, retained_samples.front());
        auto op = ctx.store.set_series_points(req->figure_id, series_index, retained_samples);
        subscription_diff.ops.push_back(std::move(op));
    }
    // Without a live window, the axes follows the topic's data until someone
    // sets its limits.
    if (view == LiveView::AllData)
    {
        ctx.store.set_follow_data(req->figure_id, req->axes_index, true);
        for (auto& op : ctx.store.fit_followed_axes(req->figure_id, req->axes_index))
            subscription_diff.ops.push_back(std::move(op));
    }
    else if (const auto x = newest_topic_x(ctx, req->figure_id, req->axes_index))
        ctx.store.keep_newest_in_view(req->figure_id, req->axes_index, *x);

    // The series' data source and the live window have no op.
    subscription_diff.base_revision = base_revision;
    subscription_diff.new_revision  = ctx.store.revision();
    publish_to_windows(ctx, subscription_diff, ipc::INVALID_WINDOW, {&req->figure_id, 1});

    std::cerr << "[spectra-backend] Topic subscribed: " << req->name
              << " -> figure=" << req->figure_id << " axes=" << req->axes_index
              << " series=" << series_index << "\n";

    send_resp_subscribe(*slot.conn, ctx.graph.session_id(), msg.header.request_id, series_index);
    broadcast_topic_list_changed(ctx);
    return HandleResult::Continue;
}

HandleResult handle_req_unsubscribe_topic(DaemonContext&      ctx,
                                          ClientSlot&         slot,
                                          const ipc::Message& msg)
{
    auto req = ipc::decode_req_unsubscribe_topic(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      400,
                      "Bad REQ_UNSUBSCRIBE_TOPIC payload");
        return HandleResult::Continue;
    }
    TopicSubscription sub;
    sub.figure_id    = req->figure_id;
    sub.axes_index   = req->axes_index;
    sub.series_index = req->series_index;
    ctx.topics.unsubscribe(sub);
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    broadcast_topic_list_changed(ctx);
    return HandleResult::Continue;
}

HandleResult handle_req_list_topics(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto infos = ctx.topics.snapshot();
    send_resp_topic_list(*slot.conn, ctx.graph.session_id(), msg.header.request_id, infos);
    return HandleResult::Continue;
}

}   // namespace spectra::daemon
