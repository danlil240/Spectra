// inproc_topic_server.cpp — InprocTopicServer implementation.

#include "inproc_topic_server.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <spectra/logger.hpp>
#ifdef _WIN32
    #include <process.h>
    #define getpid _getpid
#else
    #include <unistd.h>
#endif

#include "../daemon/topic_live_view.hpp"
#include "../ipc/codec.hpp"
#include "../ipc/transport.hpp"
#include "../core/data_binding.hpp"
#include "../core/live_objects.hpp"
#include "spectra/axes.hpp"
#include "spectra/figure.hpp"
#include "spectra/figure_registry.hpp"
#include "spectra/series.hpp"

namespace spectra
{

namespace
{

// Upper bound on queued-but-undrained points.  Protects memory if the owner
// stops calling drain_pending() (e.g. a stalled main loop): newer batches are
// dropped until the queue is drained.
constexpr size_t MAX_PENDING_POINTS = size_t{1} << 22;

// A client with this much unread that took nothing for so long is closed.
constexpr ipc::Connection::UnsentLimit UNSENT_LIMIT{size_t{16} << 20,
                                                    std::chrono::milliseconds{10000}};

// Deleted live lines that an undo can still bring back to life.
constexpr size_t MAX_GONE = 256;

bool same(double a, double b)
{
    return a == b || (std::isnan(a) && std::isnan(b));
}

}   // namespace

InprocTopicServer::InprocTopicServer() = default;
InprocTopicServer::~InprocTopicServer()
{
    stop();
}

std::string InprocTopicServer::start(FigureRegistry* fig_registry)
{
    if (running_.load())
        return socket_path_;

    fig_registry_ = fig_registry;

    // Sockets left by Spectra processes that were killed would otherwise pile
    // up and be probed by every client's discovery.
    if (const size_t n = ipc::remove_stale_sockets(ipc::runtime_dir()); n > 0)
        SPECTRA_LOG_DEBUG("topics", "Removed {} stale socket(s)", n);

    socket_path_ = ipc::default_socket_path();
    if (!server_.listen(socket_path_))
    {
        SPECTRA_LOG_ERROR("topics", "Failed to listen on {}", socket_path_);
        socket_path_.clear();
        return {};
    }

    running_.store(true);
    thread_ = std::thread(&InprocTopicServer::run_loop, this);
    SPECTRA_LOG_INFO("topics", "Listening on {}", socket_path_);
    return socket_path_;
}

void InprocTopicServer::stop()
{
    // Always drop UI wiring, even if the server never started: the panel's
    // callbacks capture `this`.
    unwire_panel();

    if (!running_.exchange(false))
        return;

    // The worker polls with a 100 ms timeout and re-checks running_, so it
    // exits promptly.  Join before closing the listener: the worker reads the
    // listen fd (poll set, try_accept), so closing it first would race.
    if (thread_.joinable())
        thread_.join();
    server_.close();   // removes the socket file
    socket_path_.clear();

    // Main thread: safe to drop figure-side state now that the worker is gone.
    fig_registry_ = nullptr;
    bindings_.clear();
    gone_.clear();
    {
        std::lock_guard lock(pending_mu_);
        pending_.clear();
        pending_points_ = 0;
    }
}

void InprocTopicServer::set_topic_changed_fn(TopicChangedFn fn)
{
    std::lock_guard lock(cb_mu_);
    topic_changed_fn_ = std::move(fn);
}

void InprocTopicServer::unwire_panel()
{
    ui::topics::TopicsPanel* panel = nullptr;
    {
        // Taking cb_mu_ waits for any in-flight notify_topic_changed() on the
        // server thread, so the callback never runs against a freed panel.
        std::lock_guard lock(cb_mu_);
        topic_changed_fn_ = nullptr;
        panel             = panel_;
        panel_            = nullptr;
    }
    if (panel)
    {
        // Main thread; the panel is still alive here (otherwise its destroy
        // callback would already have cleared panel_).
        panel->set_list_request_callback(nullptr);
        panel->set_subscribe_request_callback(nullptr);
        panel->set_destroy_callback(nullptr);
    }
}

// ─── Background thread ───────────────────────────────────────────────────────

void InprocTopicServer::run_loop()
{
    struct ClientState
    {
        std::unique_ptr<ipc::Connection> conn;
        uint64_t                         client_id = 0;
    };

    std::vector<ClientState>     clients;
    std::vector<ipc::PollSocket> fds;

    auto rebuild_fds = [&]()
    {
        fds.clear();
        // [0] = listening socket
        fds.push_back({.fd = server_.listen_fd()});
        for (auto& c : clients)
            fds.push_back({.fd = c.conn->fd()});
    };

    rebuild_fds();

    while (running_.load())
    {
        for (size_t i = 0; i < clients.size(); ++i)
            fds[i + 1].want_write = clients[i].conn->unsent() > 0;
        const int rc = ipc::poll_sockets(fds, 100 /*ms*/);
        if (rc < 0)
            break;
        if (rc == 0)
            continue;

        bool dirty = false;

        // New connection?
        if (fds[0].readable)
        {
            auto conn = server_.try_accept();
            if (conn)
            {
                ClientState cs;
                cs.client_id = next_client_id_++;
                cs.conn      = std::move(conn);
                // A client that does not read its answers holds nobody up.
                cs.conn->set_buffered_send(UNSENT_LIMIT);
                clients.push_back(std::move(cs));
                dirty = true;
            }
        }

        // Data on existing connections.
        for (size_t i = 0; i < clients.size();)
        {
            int cfd_idx = static_cast<int>(i) + 1;
            if (cfd_idx >= static_cast<int>(fds.size()))
                break;

            if (fds[cfd_idx].writable)
                clients[i].conn->flush();
            if (fds[cfd_idx].readable)
            {
                // Nothing while the rest of a message is still to come.
                if (auto msg = clients[i].conn->recv_arrived())
                    handle_message(clients[i].conn->fd(),
                                   *clients[i].conn,
                                   clients[i].client_id,
                                   *msg);
            }
            const bool dead = !clients[i].conn->is_open();

            if (dead)
            {
                on_client_disconnected(clients[i].client_id);
                clients.erase(clients.begin() + static_cast<ptrdiff_t>(i));
                dirty = true;
            }
            else
            {
                ++i;
            }
        }

        if (dirty)
            rebuild_fds();
    }
}

// ─── Message handling ────────────────────────────────────────────────────────

void InprocTopicServer::handle_message(int /*fd*/,
                                       ipc::Connection&    conn,
                                       uint64_t            client_id,
                                       const ipc::Message& msg)
{
    using MT = ipc::MessageType;
    switch (msg.header.type)
    {
        case MT::HELLO:
        {
            send_welcome(conn);
            break;
        }
        case MT::REQ_DECLARE_TOPIC:
        {
            auto req = ipc::decode_req_declare_topic(msg.payload);
            if (!req || req->name.empty())
            {
                send_err(conn, msg.header.request_id, "Bad payload");
                return;
            }
            auto declared = daemon::TopicRegistry::DeclareResult::Conflict;
            {
                std::lock_guard lock(reg_mu_);
                declared = registry_.declare(req->name,
                                             req->kind,
                                             req->unit,
                                             req->ring_capacity,
                                             client_id);
            }
            if (declared == daemon::TopicRegistry::DeclareResult::Conflict)
            {
                const std::string why =
                    "Topic '" + req->name + "' is already published by another program";
                SPECTRA_LOG_WARN("topics", "Refused a publisher: {}", why);
                send_err(conn, msg.header.request_id, why, 409);
                return;
            }
            SPECTRA_LOG_DEBUG("topics", "Topic declared: {}", req->name);
            send_ok(conn, msg.header.request_id);
            notify_topic_changed();
            break;
        }
        case MT::REQ_PUBLISH_TOPIC_SAMPLES:
        {
            auto req = ipc::decode_req_publish_topic_samples(msg.payload);
            if (!req || req->name.empty())
            {
                send_err(conn, msg.header.request_id, "Bad payload");
                return;
            }

            ipc::TopicKind                         kind = ipc::TopicKind::Scalar2D;
            std::vector<daemon::TopicSubscription> subs_out;
            std::vector<double>                    gap;
            {
                std::lock_guard lock(reg_mu_);
                // publish() also fails on a stride mismatch: check the declared
                // kind first so the client gets an accurate error.
                const auto declared_kind = registry_.kind_of(req->name);
                if (!declared_kind)
                {
                    send_err(conn, msg.header.request_id, "Topic not declared");
                    return;
                }
                if (!registry_.is_owner(req->name, client_id))
                {
                    send_err(conn,
                             msg.header.request_id,
                             "Topic '" + req->name + "' was declared by another client",
                             409);
                    return;
                }
                if (req->samples.size() % daemon::TopicRegistry::stride_for(*declared_kind) != 0)
                {
                    send_err(conn,
                             msg.header.request_id,
                             "Sample count is not a multiple of the topic stride");
                    return;
                }
                if (!registry_.publish(req->name, req->samples, &kind, &subs_out, 0, &gap))
                {
                    send_err(conn, msg.header.request_id, "Topic not declared");
                    return;
                }
            }

            // Queue for the main thread.  The worker must not touch Figure /
            // Axes / Series: they are owned and mutated by the main thread.
            req->samples.insert(req->samples.begin(), gap.begin(), gap.end());
            queue_pending(req->name, kind, req->samples, subs_out);

            send_ok(conn, msg.header.request_id);
            break;
        }
        case MT::REQ_LIST_TOPICS:
        {
            send_topic_list(conn, msg.header.request_id);
            break;
        }
        case MT::EVT_HEARTBEAT:
            break;
        default:
            // A client that waits for the answer would call the app dead.
            if (msg.header.request_id != ipc::INVALID_REQUEST)
                send_err(conn,
                         msg.header.request_id,
                         "The Spectra app takes topics only, not this request",
                         501);
            break;
    }
}

void InprocTopicServer::queue_pending(const std::string&                            name,
                                      ipc::TopicKind                                kind,
                                      const std::vector<double>&                    samples,
                                      const std::vector<daemon::TopicSubscription>& subs)
{
    if (subs.empty() || samples.empty())
        return;
    const size_t        stride = daemon::TopicRegistry::stride_for(kind);
    const size_t        n      = samples.size() / stride;
    std::vector<double> xy;
    xy.reserve(n * 2);
    for (size_t k = 0; k < n; ++k)
    {
        xy.push_back(samples[k * stride]);
        xy.push_back(samples[k * stride + 1]);
    }

    bool first = false;
    {
        std::lock_guard lock(pending_mu_);
        const bool      was_empty = pending_.empty();
        for (const auto& sub : subs)
        {
            if (pending_points_ + n > MAX_PENDING_POINTS)
            {
                SPECTRA_LOG_WARN("topics",
                                 "Dropping {} samples for '{}': drain queue full",
                                 n,
                                 name);
                break;
            }
            pending_points_ += n;
            pending_.push_back({sub, xy});
        }
        first = was_empty && !pending_.empty();
    }
    if (first && wake_fn_)
        wake_fn_();
}

bool InprocTopicServer::push(daemon::TopicIngestBatch&& batch)
{
    daemon::IngestResult result;
    {
        std::lock_guard lock(reg_mu_);
        daemon::apply_ingest_batch(registry_, batch, result);
    }
    for (const auto& t : result.fanout)
        queue_pending(t.name, t.kind, t.samples, t.subs);
    if (result.topic_list_changed)
        notify_topic_changed();
    return true;
}

void InprocTopicServer::mark_owner_offline(uint64_t owner_id)
{
    on_client_disconnected(owner_id);
}

void InprocTopicServer::on_client_disconnected(uint64_t client_id)
{
    {
        std::lock_guard lock(reg_mu_);
        registry_.on_client_disconnect(client_id);
    }
    notify_topic_changed();
}

void InprocTopicServer::notify_topic_changed()
{
    // Hold cb_mu_ for the whole call: stop() and panel destruction take the
    // same lock before clearing the callback, so the closure can neither be
    // destroyed mid-call nor run after its panel is gone.  Lock order is
    // cb_mu_ -> reg_mu_ (topic_snapshot); never call this with reg_mu_ held.
    std::lock_guard lock(cb_mu_);
    if (topic_changed_fn_)
        topic_changed_fn_();
}

// ─── Send helpers ────────────────────────────────────────────────────────────

void InprocTopicServer::send_ok(ipc::Connection& conn, ipc::RequestId req_id)
{
    ipc::RespOkPayload p;
    p.request_id = req_id;
    ipc::Message m;
    m.header.type        = ipc::MessageType::RESP_OK;
    m.header.session_id  = 1;
    m.header.request_id  = req_id;
    m.payload            = ipc::encode_resp_ok(p);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    conn.send(m);
}

void InprocTopicServer::send_err(ipc::Connection&   conn,
                                 ipc::RequestId     req_id,
                                 const std::string& reason,
                                 uint32_t           code)
{
    ipc::RespErrPayload p;
    p.request_id = req_id;
    p.code       = code;
    p.message    = reason;
    ipc::Message m;
    m.header.type        = ipc::MessageType::RESP_ERR;
    m.header.session_id  = 1;
    m.header.request_id  = req_id;
    m.payload            = ipc::encode_resp_err(p);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    conn.send(m);
}

void InprocTopicServer::send_welcome(ipc::Connection& conn)
{
    ipc::WelcomePayload wp;
    wp.session_id   = 1;
    wp.window_id    = ipc::INVALID_WINDOW;
    wp.process_id   = static_cast<ipc::ProcessId>(::getpid());
    wp.heartbeat_ms = 0;   // publishers don't need heartbeats
    wp.mode         = "inproc";
    ipc::Message m;
    m.header.type        = ipc::MessageType::WELCOME;
    m.header.session_id  = 1;
    m.payload            = ipc::encode_welcome(wp);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    conn.send(m);
}

void InprocTopicServer::send_topic_list(ipc::Connection& conn, ipc::RequestId req_id)
{
    std::vector<daemon::TopicRegistry::Info> infos;
    {
        std::lock_guard lock(reg_mu_);
        infos = registry_.snapshot();
    }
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
    ipc::Message m;
    m.header.type        = ipc::MessageType::RESP_TOPIC_LIST;
    m.header.session_id  = 1;
    m.payload            = ipc::encode_resp_topic_list(p);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    conn.send(m);
}

// ─── Snapshot / Panel wiring ─────────────────────────────────────────────────

std::vector<ipc::TopicInfoEntry> InprocTopicServer::topic_snapshot() const
{
    std::vector<daemon::TopicRegistry::Info> infos;
    {
        std::lock_guard lock(reg_mu_);
        infos = registry_.snapshot();
    }
    std::vector<ipc::TopicInfoEntry> out;
    out.reserve(infos.size());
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
        out.push_back(std::move(e));
    }
    return out;
}

void InprocTopicServer::wire_topics_panel(ui::topics::TopicsPanel& panel,
                                          FigureRegistry*          fig_registry)
{
    unwire_panel();   // at most one panel is wired at a time
    fig_registry_ = fig_registry;

    // List request: refresh panel from current registry snapshot.
    panel.set_list_request_callback([this, &panel]() { panel.set_topics(topic_snapshot()); });

    // Subscribe request: create a series and register the subscription.
    panel.set_subscribe_request_callback([this](const ui::topics::SubscribeRequest& req)
                                         { subscribe_from_panel(req); },
                                         true);

    // The panel lives in a window's UI context and is destroyed when that
    // window closes, which can be long before stop().  Unwire at that point.
    panel.set_destroy_callback(
        [this]()
        {
            std::lock_guard lock(cb_mu_);
            topic_changed_fn_ = nullptr;
            panel_            = nullptr;
        });

    // Fire notify when topics change to keep the panel fresh.
    std::lock_guard lock(cb_mu_);
    panel_            = &panel;
    topic_changed_fn_ = [this, &panel]() { panel.set_topics(topic_snapshot()); };
}

void InprocTopicServer::subscribe_from_panel(const ui::topics::SubscribeRequest& req)
{
    SPECTRA_LOG_DEBUG("topics",
                      "subscribe_cb: fig_id={} axes={} topic={}",
                      req.figure_id,
                      req.axes_index,
                      req.topic_name);
    FigureRegistry* fig_registry = fig_registry_;
    if (!fig_registry)
    {
        SPECTRA_LOG_ERROR("topics", "subscribe_cb: fig_registry is null");
        return;
    }
    Figure* fig = fig_registry->get(req.figure_id);
    if (!fig)
    {
        SPECTRA_LOG_WARN("topics", "subscribe_cb: figure not found (id={})", req.figure_id);
        for (auto id : fig_registry->all_ids())
            SPECTRA_LOG_DEBUG("topics", "  known fig id={}", id);
        return;
    }
    // Try 2D axes first, then 3D / generic.
    const auto& axes2d = fig->axes();
    const auto& all    = fig->all_axes();
    Axes*       ax     = nullptr;
    if (req.axes_index < axes2d.size() && axes2d[req.axes_index])
    {
        ax = axes2d[req.axes_index].get();
    }
    else if (req.axes_index < all.size() && all[req.axes_index])
    {
        ax = dynamic_cast<Axes*>(all[req.axes_index].get());
    }
    if (!ax)
    {
        SPECTRA_LOG_WARN("topics",
                         "subscribe_cb: no 2D axes at index {} (axes2d.size={}, all_axes.size={})",
                         req.axes_index,
                         axes2d.size(),
                         all.size());
        return;
    }

    // Create a new line series named after the topic.  Samples are appended
    // on this (main) thread by drain_pending(); thread-safe mode keeps them in
    // the pending buffer until the frame-boundary commit, as before.
    LineSeries& ls = ax->line();
    ls.label(req.topic_name);
    ls.set_data_binding(topic_binding_uri(req.topic_name));   // saved by File > Save Layout
    ls.set_thread_safe(true);

    // Register the subscription under a unique id (carried in series_index)
    // rather than the series' current position, which shifts whenever a
    // series is added or removed on these axes.
    const uint32_t            sub_id = next_sub_id_++;
    daemon::TopicSubscription sub;
    sub.figure_id            = req.figure_id;
    sub.axes_index           = req.axes_index;
    sub.series_index         = sub_id;
    ipc::TopicKind      kind = ipc::TopicKind::Scalar2D;
    std::vector<double> retained_samples;
    bool                subscribed = false;
    daemon::LiveView    view       = daemon::LiveView::AllData;
    {
        std::lock_guard lock(reg_mu_);
        view = daemon::start_live_view(*ax, req.live_window, registry_.shape_of(req.topic_name));
        if (view == daemon::LiveView::Started)
            sub.live_window = req.live_window;
        subscribed = registry_.subscribe(req.topic_name, sub, &kind, &retained_samples);
    }
    if (subscribed)
        bindings_[sub_id] =
            Binding{sub, req.figure_id, ax->instance_id(), ls.instance_id(), req.topic_name};

    if (!retained_samples.empty())
    {
        const size_t stride = daemon::TopicRegistry::stride_for(kind);
        const size_t n      = retained_samples.size() / stride;
        daemon::start_date_axis(*fig, *ax, retained_samples.front());
        for (size_t k = 0; k < n; ++k)
            ls.append(retained_samples[k * stride], retained_samples[k * stride + 1]);
        if (subscribed)
            bindings_[sub_id].last = {retained_samples[(n - 1) * stride],
                                      retained_samples[(n - 1) * stride + 1]};
    }
    else if (subscribed)
        bindings_[sub_id].starts_axis = true;

    // Without a live window, enable continuous auto-zoom on the subscribed
    // axes so the user can see all incoming samples without manually pressing
    // "fit".  The flag self-disables the first time the user pans or zooms.
    if (view == daemon::LiveView::AllData)
        ax->set_topic_auto_zoom(true);
    else
        keep_newest_in_view(*ax);

    SPECTRA_LOG_DEBUG("topics",
                      "Subscribed {} -> fig={} axes={} sub_id={}",
                      req.topic_name,
                      req.figure_id,
                      req.axes_index,
                      sub_id);
    notify_topic_changed();
}

TopicBindingProvider::Result InprocTopicServer::bind_topic(const std::string& topic,
                                                           FigureId           figure_id,
                                                           uint32_t           axes_index,
                                                           Series&            series)
{
    if (!fig_registry_ || topic.empty())
        return Result::Unavailable;
    Figure* fig = fig_registry_->get(figure_id);
    if (!fig)
        return Result::Unavailable;
    // The axes that owns the series (identity check, as in drain_pending()).
    AxesBase* owner = nullptr;
    fig->for_each_axes(
        [&](AxesBase* a)
        {
            if (owner || !a)
                return;
            for (const auto& s : a->series())
            {
                if (s.get() == &series)
                {
                    owner = a;
                    return;
                }
            }
        });
    if (!owner)
        return Result::Unavailable;

    series.set_thread_safe(true);

    const uint32_t            sub_id = next_sub_id_++;
    daemon::TopicSubscription sub;
    sub.figure_id            = figure_id;
    sub.axes_index           = axes_index;
    sub.series_index         = sub_id;
    ipc::TopicKind      kind = ipc::TopicKind::Scalar2D;
    std::vector<double> retained_samples;
    bool                subscribed_now = false;
    {
        std::lock_guard lock(reg_mu_);
        subscribed_now = registry_.subscribe_or_defer(topic, sub, &kind, &retained_samples);
    }
    Binding& binding =
        (bindings_[sub_id] =
             Binding{sub, figure_id, owner->instance_id(), series.instance_id(), topic});

    const size_t stride = daemon::TopicRegistry::stride_for(kind);
    for (size_t k = 0; k + 1 < retained_samples.size(); k += stride)
    {
        series.append(retained_samples[k], retained_samples[k + 1]);
        binding.last = {retained_samples[k], retained_samples[k + 1]};
    }

    // Follow live data until the user pans: in the layout's live window, or by
    // fitting all of it.
    if (auto* ax = dynamic_cast<Axes*>(owner))
    {
        if (ax->has_presented_buffer())
            ax->resume_follow();
        else
            ax->set_topic_auto_zoom(true);
    }

    SPECTRA_LOG_DEBUG("topics",
                      "Layout binding {} -> fig={} axes={} sub_id={} ({})",
                      topic,
                      figure_id,
                      axes_index,
                      sub_id,
                      subscribed_now ? "subscribed" : "pending");
    notify_topic_changed();
    return subscribed_now ? Result::Subscribed : Result::Pending;
}

size_t InprocTopicServer::pending_point_count() const
{
    std::lock_guard lock(pending_mu_);
    return pending_points_;
}

void InprocTopicServer::keep_newest_in_view(Axes& ax)
{
    // Axes that share x share the right edge, also those of another figure.
    std::vector<uint64_t> group{ax.instance_id()};
    for (const Axes* m : ax.shared_x_axes())
        group.push_back(m->instance_id());
    std::optional<double> newest_x;
    {
        std::lock_guard lock(reg_mu_);
        newest_x = registry_.newest_x(
            [&](const daemon::TopicSubscription& s)
            {
                const auto it = bindings_.find(s.series_index);
                return it != bindings_.end()
                       && std::find(group.begin(), group.end(), it->second.axes) != group.end();
            });
    }
    if (newest_x)
        daemon::keep_newest_in_view(ax, *newest_x);
}

void InprocTopicServer::drop_dead_bindings()
{
    const size_t dropped = std::erase_if(bindings_,
                                         [this](const auto& kv)
                                         {
                                             if (live_series(kv.second.series))
                                                 return false;
                                             {
                                                 std::lock_guard lock(reg_mu_);
                                                 registry_.unsubscribe(kv.second.sub);
                                             }
                                             gone_.push_back(kv.second);
                                             return true;
                                         });
    if (gone_.size() > MAX_GONE)
        gone_.erase(gone_.begin(), gone_.end() - MAX_GONE);
    if (dropped > 0)
        notify_topic_changed();   // subscriber counts changed
}

void InprocTopicServer::bind_restored_series()
{
    std::erase_if(gone_,
                  [this](const Binding& b)
                  { return !fig_registry_ || !fig_registry_->get(b.figure_id); });
    bool bound = false;
    std::erase_if(
        gone_,
        [&](Binding b)
        {
            // Only a series made for this topic has its URI: pasted copies do not.
            const std::string uri  = topic_binding_uri(b.topic);
            Series*           made = nullptr;
            fig_registry_->get(b.figure_id)
                ->for_each_axes(
                    [&](AxesBase* a)
                    {
                        for (const auto& s : a->series())
                            if (!made && s && s->data_binding() == uri
                                && std::none_of(bindings_.begin(),
                                                bindings_.end(),
                                                [&](const auto& kv)
                                                { return kv.second.series == s->instance_id(); }))
                            {
                                made   = s.get();
                                b.axes = a->instance_id();
                            }
                    });
            if (!made)
                return false;
            made->set_thread_safe(true);
            b.series           = made->instance_id();
            b.sub.series_index = next_sub_id_++;

            // It has the samples up to the delete: the later ones follow.
            ipc::TopicKind      kind = ipc::TopicKind::Scalar2D;
            std::vector<double> retained;
            {
                std::lock_guard lock(reg_mu_);
                registry_.subscribe_or_defer(b.topic, b.sub, &kind, &retained);
            }
            const size_t stride = daemon::TopicRegistry::stride_for(kind);
            size_t       next   = 0;
            for (size_t k = retained.size() / stride; b.last && next == 0 && k-- > 0;)
                if (same(retained[k * stride], b.last->first)
                    && same(retained[k * stride + 1], b.last->second))
                    next = (k + 1) * stride;
            for (size_t k = next; k + 1 < retained.size(); k += stride)
            {
                made->append(retained[k], retained[k + 1]);
                b.last = {retained[k], retained[k + 1]};
            }
            const uint32_t sub_id = b.sub.series_index;
            bindings_[sub_id]     = std::move(b);
            bound                 = true;
            return true;
        });
    if (bound)
        notify_topic_changed();   // subscriber counts changed
}

void InprocTopicServer::drain_pending()
{
    drop_dead_bindings();
    if (!gone_.empty())
        bind_restored_series();

    std::vector<PendingBatch> batches;
    {
        std::lock_guard lock(pending_mu_);
        batches.swap(pending_);
        pending_points_ = 0;
    }
    if (batches.empty())
        return;

    // Resolve a binding against the live figure tree, by instance_id().
    auto resolve = [this](const Binding& b) -> Series*
    {
        if (!fig_registry_)
            return nullptr;
        Figure* fig = fig_registry_->get(b.figure_id);
        if (!fig)
            return nullptr;
        AxesBase* found_axes = nullptr;
        fig->for_each_axes(
            [&](AxesBase* a)
            {
                if (a->instance_id() == b.axes)
                    found_axes = a;
            });
        if (!found_axes)
            return nullptr;
        for (const auto& s : found_axes->series())
        {
            if (s && s->instance_id() == b.series)
                return s.get();
        }
        return nullptr;
    };

    bool dropped_any = false;
    for (const auto& batch : batches)
    {
        auto it = bindings_.find(batch.sub.series_index);
        if (it == bindings_.end())
            continue;   // already dropped
        Series* s = resolve(it->second);
        if (!s)
        {
            // Figure, axes or series is gone: stop fanning out to it.
            {
                std::lock_guard lock(reg_mu_);
                registry_.unsubscribe(it->second.sub);
            }
            bindings_.erase(it);
            dropped_any = true;
            continue;
        }
        if (batch.xy.size() >= 2 && std::exchange(it->second.starts_axis, false))
            if (auto* plot = dynamic_cast<Axes*>(live_axes(it->second.axes)))
                daemon::start_date_axis(*fig_registry_->get(it->second.figure_id),
                                        *plot,
                                        batch.xy.front());
        for (size_t k = 0; k + 1 < batch.xy.size(); k += 2)
            s->append(batch.xy[k], batch.xy[k + 1]);
        if (batch.xy.size() >= 2)
            it->second.last = {batch.xy[batch.xy.size() - 2], batch.xy.back()};

        // resolve() found the binding's axes in its figure.
        auto* ax = dynamic_cast<Axes*>(live_axes(it->second.axes));
        if (!ax || !ax->has_presented_buffer())
            continue;
        bool window_ends = false;
        {
            std::lock_guard lock(reg_mu_);
            window_ends = registry_.take_window_end(it->second.sub);
        }
        if (window_ends)
        {
            ax->presented_buffer(0.0f);
            ax->set_topic_auto_zoom(true);
        }
        else
            keep_newest_in_view(*ax);
    }

    if (dropped_any)
        notify_topic_changed();   // subscriber counts changed
}

}   // namespace spectra
