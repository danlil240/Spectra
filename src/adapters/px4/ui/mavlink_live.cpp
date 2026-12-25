#include "adapters/px4/ui/mavlink_live.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>

#include "core/live_objects.hpp"

namespace spectra::ui::live
{

namespace
{

constexpr const char* kDefaultLink = "udp://:14540";

std::string format_rate(double hz)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), hz >= 10.0 ? "%.0f" : "%.1f", hz);
    return buf;
}

}   // namespace

// "udp//14561: \"udp//14561\" is not ..." said the link twice: prefix the
// link only when the error does not name it already.
std::string MavlinkLive::link_error(const std::string& link, const std::string& error)
{
    if (!link.empty() && error.find(link) != std::string::npos)
        return error;
    return link + ": " + error;
}

MavlinkLive::MavlinkLive()
{
    set_link_text(kDefaultLink);
}

MavlinkLive::~MavlinkLive()
{
    for (auto& c : connections_)
        if (c->bridge)
            c->bridge->shutdown();
}

void MavlinkLive::set_link_text(const std::string& text)
{
    const size_t n = std::min(text.size(), sizeof(link_buf_) - 1);
    std::copy_n(text.begin(), n, link_buf_);
    link_buf_[n] = '\0';
}

void MavlinkLive::set_status(std::string text, bool error)
{
    status_       = std::move(text);
    status_error_ = error;
}

// ─── Connections ─────────────────────────────────────────────────────────────

uint32_t MavlinkLive::add(const std::string& link, std::string& error)
{
    const auto endpoint = px4::parse_mavlink_endpoint(link, error);
    if (!endpoint)
        return 0;
    auto c    = std::make_unique<Connection>();
    c->id     = next_id_++;
    c->link   = endpoint->to_string();
    c->bridge = std::make_unique<px4::Px4Bridge>();
    if (!c->bridge->init(*endpoint))
    {
        error = "cannot use " + link;
        return 0;
    }
    c->bridge->set_send_heartbeat(send_heartbeat_);
    c->bridge->set_rate_requests_allowed(rate_requests_);
    c->bridge->set_on_new_data(wake_);
    connections_.push_back(std::move(c));
    return connections_.back()->id;
}

uint32_t MavlinkLive::connect(const std::string& link, std::string& error)
{
    const uint32_t id = add(link, error);
    if (id == 0)
    {
        set_status(link_error(link, error), true);
        return 0;
    }
    if (!start(id, error))
    {
        remove(id);
        set_status(link_error(link, error), true);
        return 0;
    }
    // A UDP port only listens: nothing is connected until a vehicle sends.
    const Connection&           c  = *find(id);
    const px4::MavlinkEndpoint& ep = c.bridge->endpoint();
    if (ep.type == px4::MavlinkLinkType::UdpListen)
    {
        std::string text = "Listening on " + c.link;
        if (ep.port != 14540 && ep.port != 14550)
            text += " (PX4 SITL sends to 14540 and 14550)";
        set_status(text, false);
    }
    else
        set_status("Opened " + c.link, false);
    return id;
}

bool MavlinkLive::start(uint32_t id, std::string& error)
{
    Connection* c = find(id);
    if (!c)
    {
        error = "no such connection";
        return false;
    }
    if (c->bridge->is_active())
        return true;
    if (!c->bridge->start())
    {
        error = c->bridge->last_error();
        if (error.empty())
            error = "cannot open the link";
        return false;
    }
    return true;
}

void MavlinkLive::stop(uint32_t id)
{
    if (Connection* c = find(id))
        c->bridge->shutdown();
}

bool MavlinkLive::remove(uint32_t id)
{
    const auto it = std::find_if(connections_.begin(),
                                 connections_.end(),
                                 [id](const auto& c) { return c->id == id; });
    if (it == connections_.end())
        return false;
    (*it)->bridge->shutdown();
    connections_.erase(it);
    for (auto f = feeds_.begin(); f != feeds_.end();)
        f = f->second.connection == id ? feeds_.erase(f) : std::next(f);
    std::erase_if(undone_, [id](const Feed& f) { return f.connection == id; });
    return true;
}

MavlinkLive::Connection* MavlinkLive::find(uint32_t id)
{
    for (auto& c : connections_)
        if (c->id == id)
            return c.get();
    return nullptr;
}

const MavlinkLive::Connection* MavlinkLive::find(uint32_t id) const
{
    return const_cast<MavlinkLive*>(this)->find(id);
}

MavlinkLive::LinkState MavlinkLive::link_state(const Connection& c)
{
    switch (c.bridge->state())
    {
        case px4::BridgeState::Connecting:
            return LinkState::Connecting;
        case px4::BridgeState::Connected:
        case px4::BridgeState::Listening:
            return LinkState::Waiting;
        case px4::BridgeState::Receiving:
            return LinkState::Receiving;
        case px4::BridgeState::LinkLost:
            return LinkState::LinkLost;
        default:
            return LinkState::Stopped;
    }
}

std::string MavlinkLive::status_text(const Connection& c)
{
    const px4::Px4Bridge& b = *c.bridge;
    switch (link_state(c))
    {
        case LinkState::Stopped:
            return "stopped";
        case LinkState::Connecting:
        {
            const std::string err = b.last_error();
            return err.empty() ? std::string("connecting...") : "connecting: " + err;
        }
        case LinkState::Waiting:
            return "no messages yet (" + std::to_string(static_cast<long>(b.silent_s())) + " s)";
        case LinkState::LinkLost:
            return "link lost " + px4::format_silence(b.silent_s()) + " ago";
        case LinkState::Receiving:
            break;
    }
    std::string text = format_rate(b.message_rate()) + " msg/s";
    if (b.packets_lost() > 0)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), ", %.1f%% lost", b.loss_percent());
        text += buf;
    }
    // A pause shorter than the link-lost timeout: say how long it has been.
    if (const double silent = b.silent_s(); silent >= 1.0)
        text += ", last message " + std::to_string(static_cast<long>(silent)) + " s ago";
    return text;
}

std::string MavlinkLive::silence_hint(const Connection& c)
{
    const px4::Px4Bridge& b = *c.bridge;
    if (link_state(c) != LinkState::Waiting || b.silent_s() < 5.0)
        return {};
    // A listening port answers only those it has heard, so a heartbeat of ours
    // reaches nobody yet.
    if (b.endpoint().type == px4::MavlinkLinkType::UdpListen)
        return "Nothing received. Check that the vehicle sends to this computer and to port "
               + std::to_string(b.port()) + ".";
    if (b.send_heartbeat())
        return "Nothing received. Check the port and the baud rate or address.";
    return "Nothing received. Check the port, or turn on Send GCS heartbeat: some links wait for "
           "a ground station. While it is on, the vehicle's data-link-loss failsafe does not "
           "trigger.";
}

// ─── Channels ────────────────────────────────────────────────────────────────

std::vector<std::string> MavlinkLive::channels(const Connection& c)
{
    return c.bridge->channel_names();
}

std::vector<std::string> MavlinkLive::channel_fields(const Connection&  c,
                                                     const std::string& channel)
{
    std::vector<std::string> out;
    if (auto latest = c.bridge->channel_latest(channel))
        for (const auto& f : latest->fields)
            out.emplace_back(f.name);
    return out;
}

// ─── Plotting ────────────────────────────────────────────────────────────────

LineSeries* MavlinkLive::plot(uint32_t           id,
                              const std::string& channel,
                              const std::string& field,
                              Axes&              ax,
                              std::string&       error)
{
    const Connection* c = find(id);
    if (!c)
    {
        error = "That MAVLink connection is gone";
        return nullptr;
    }
    const auto fields = channel_fields(*c, channel);
    if (std::find(fields.begin(), fields.end(), field) == fields.end())
    {
        error = "No field " + field + " in " + channel;
        return nullptr;
    }

    const bool first = ax.series().empty();
    auto&      line  = ax.line();
    line.label(channel + "." + field);
    Feed feed;
    feed.connection = id;
    feed.channel    = channel;
    feed.field      = field;
    auto& stored = feeds_[line.instance_id()] = std::move(feed);
    pump(line, stored);   // the history the bridge still holds

    if (first)
    {
        if (ax.xlabel().empty())
            ax.xlabel("Time (s)");
        ax.presented_buffer(static_cast<float>(view_s_));
        place_window(ax);
    }
    ax.auto_fit();
    if (first && paused_)
    {
        const auto held = ax.x_limits();
        ax.xlim(held.min, held.max);
    }
    return &line;
}

LineSeries& MavlinkLive::plot_when_received(const std::string& channel,
                                            const std::string& field,
                                            Axes&              ax,
                                            const std::string& label,
                                            double             scale)
{
    const bool first = ax.series().empty();
    auto&      line  = ax.line();
    line.label(label.empty() ? channel + "." + field : label);
    Feed feed;
    feed.channel               = channel;
    feed.field                 = field;
    feed.scale                 = scale;
    feeds_[line.instance_id()] = std::move(feed);
    if (first)
    {
        if (ax.xlabel().empty())
            ax.xlabel("Time (s)");
        ax.presented_buffer(static_cast<float>(view_s_));
        place_window(ax);
    }
    return line;
}

std::optional<MavlinkLive::LiveField> MavlinkLive::live_field(const Series& s) const
{
    const auto it = feeds_.find(s.instance_id());
    if (it == feeds_.end())
        return std::nullopt;
    return LiveField{it->second.channel, it->second.field, it->second.scale};
}

size_t MavlinkLive::pump(Series& s, Feed& feed)
{
    if (feed.connection == 0)
        for (const auto& candidate : connections_)
        {
            const auto fields = channel_fields(*candidate, feed.channel);
            if (std::find(fields.begin(), fields.end(), feed.field) != fields.end())
            {
                feed.connection = candidate->id;
                break;
            }
        }
    const Connection* c = find(feed.connection);
    if (!c)
        return 0;
    scratch_.clear();
    if (c->bridge->channel_read_since(feed.channel, feed.cursor, scratch_) == 0)
        return 0;

    constexpr double nan   = std::numeric_limits<double>::quiet_NaN();
    size_t           added = 0;
    for (const px4::TelemetryMessage& msg : scratch_)
    {
        const auto it =
            std::find_if(msg.fields.begin(),
                         msg.fields.end(),
                         [&](const px4::TelemetryField& f) { return f.name == feed.field; });
        if (it == msg.fields.end())
            continue;
        const double t = msg.time_s;
        if (feed.has_last && t < feed.last_t)
            continue;   // out of order: the series keeps its X sorted
        if (feed.gap.gap_before(t) && feed.has_last)
            s.append(0.5 * (feed.last_t + t), nan);   // a break in the line
        s.append(t, it->value * feed.scale);
        feed.last_t   = t;
        feed.has_last = true;
        ++added;
    }
    if (added > 0 && history_s_ > 0.0)
    {
        const double keep   = paused_ ? std::max(history_s_, paused_history_s_) : history_s_;
        const size_t erased = s.erase_before(feed.last_t - keep);
        if (paused_ && erased > 0 && !pause_full_)
        {
            pause_full_ = true;
            set_status("Paused for long: the live plots now lose their oldest samples", false);
        }
    }
    return added;
}

MavlinkLive::Feed* MavlinkLive::feed_of(const Figure& figure, const Series& s)
{
    auto it = feeds_.find(s.instance_id());
    if (it == feeds_.end())
    {
        if (s.node_id() == 0)
            return nullptr;
        const auto had =
            std::find_if(undone_.begin(),
                         undone_.end(),
                         [&](const Feed& f)
                         { return f.figure == figure.instance_id() && f.node == s.node_id(); });
        if (had == undone_.end())
            return nullptr;
        it = feeds_.emplace(s.instance_id(), std::move(*had)).first;
        undone_.erase(had);
    }
    it->second.figure = figure.instance_id();
    it->second.node   = s.node_id();
    return &it->second;
}

void MavlinkLive::put_dead_feeds_aside()
{
    constexpr size_t kMaxUndone = 100;
    for (auto it = feeds_.begin(); it != feeds_.end();)
    {
        if (live_series(it->first))
        {
            ++it;
            continue;
        }
        if (it->second.node != 0)
            undone_.push_back(std::move(it->second));
        it = feeds_.erase(it);
    }
    if (undone_.size() > kMaxUndone)
        undone_.erase(undone_.begin(), undone_.end() - kMaxUndone);
}

void MavlinkLive::place_window(Axes& ax) const
{
    if (!ax.has_presented_buffer())
        return;
    // The newest sample of any plot that shares the window.
    std::optional<double> newest;
    const auto            visit = [&](const Axes& a)
    {
        for (const auto& s : a.series())
            if (const auto it = feeds_.find(s->instance_id());
                it != feeds_.end() && it->second.has_last)
                newest = std::max(newest.value_or(it->second.last_t), it->second.last_t);
    };
    visit(ax);
    for (const Axes* a : ax.shared_x_axes())
        visit(*a);

    const double window = ax.presented_buffer_seconds();
    const auto   edge   = ax.presented_buffer_right_edge();
    // An edge set once stays set, so it must move with the samples.
    if (newest.value_or(0.0) < window)
    {
        if (edge != window)
            ax.set_presented_buffer_right_edge(window);
    }
    else if (edge && *edge != *newest)
        ax.set_presented_buffer_right_edge(*newest);
}

size_t MavlinkLive::update(Figure& figure)
{
    put_dead_feeds_aside();
    if (feeds_.empty() && undone_.empty())
        return 0;
    size_t added = 0;
    auto   visit = [&](Axes& ax)
    {
        bool live = false;
        for (const auto& sp : ax.series())
        {
            Feed* feed = feed_of(figure, *sp);
            if (!feed)
                continue;
            added += pump(*sp, *feed);
            live = true;
        }
        if (live)
            place_window(ax);
    };
    for (auto& axp : figure.axes_mut())
    {
        if (!axp)
            continue;
        visit(*axp);
        if (Axes* twin = axp->twin())
            visit(*twin);
    }
    return added;
}

bool MavlinkLive::apply_view(std::span<Figure* const> figures)
{
    const bool pause_changed = paused_ != applied_paused_;
    const bool width_changed = view_s_ != applied_view_s_;
    if (!pause_changed && !width_changed)
        return false;
    applied_paused_ = paused_;
    applied_view_s_ = view_s_;
    if (pause_changed && pause_full_)
    {
        pause_full_ = false;
        set_status({}, false);
    }

    auto is_live = [&](const Axes& ax)
    {
        return std::any_of(ax.series().begin(),
                           ax.series().end(),
                           [&](const auto& s) { return feeds_.contains(s->instance_id()); });
    };
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        for (auto& ax : fig->axes_mut())
        {
            if (!ax || !ax->has_presented_buffer()
                || !(is_live(*ax) || (ax->twin() && is_live(*ax->twin()))))
                continue;
            const bool following = ax->is_presented_buffer_following();
            const auto held      = ax->x_limits();
            if (width_changed)
                ax->presented_buffer(static_cast<float>(view_s_));
            if (pause_changed && !paused_)
                ax->resume_follow();
            else if (paused_ || !following)
                ax->xlim(held.min, held.max);
            place_window(*ax);
        }
    }
    return true;
}

bool MavlinkLive::tick(std::span<Figure* const> figures, std::span<Figure* const> shown)
{
    const bool view_changed = apply_view(figures);
    if (connections_.empty() && last_states_.empty())
        return view_changed;
    size_t added = 0;   // to shown figures
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        const size_t n = update(*fig);
        if (std::find(shown.begin(), shown.end(), fig) != shown.end())
            added += n;
    }
    put_dead_feeds_aside();

    bool changed = connections_.size() != last_states_.size();
    last_states_.resize(connections_.size());
    for (size_t i = 0; i < connections_.size(); ++i)
    {
        const LinkState st = link_state(*connections_[i]);
        changed            = changed || st != last_states_[i];
        last_states_[i]    = st;
    }

    bool refresh = false;
    if (visible_ && !connections_.empty())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_refresh_ >= std::chrono::milliseconds(500))
        {
            last_refresh_ = now;
            refresh       = true;
        }
    }
    return added > 0 || changed || refresh || view_changed;
}

}   // namespace spectra::ui::live
