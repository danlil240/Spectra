#include "adapters/px4/ui/mavlink_live.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "adapters/px4/ui/control_flow.hpp"
#include "core/live_objects.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme_imgui.hpp"
#endif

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

// "udp//14561: \"udp//14561\" is not ..." said the link twice: prefix the
// link only when the error does not name it already.
std::string link_error(const std::string& link, const std::string& error)
{
    if (!link.empty() && error.find(link) != std::string::npos)
        return error;
    return link + ": " + error;
}

}   // namespace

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
    }
    ax.auto_fit();
    return &line;
}

LineSeries& MavlinkLive::plot_when_received(const std::string& channel,
                                            const std::string& field,
                                            Axes&              ax,
                                            const std::string& label,
                                            float              scale)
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
        s.erase_before(feed.last_t - history_s_);
    return added;
}

size_t MavlinkLive::update(Figure& figure)
{
    if (feeds_.empty())
        return 0;
    size_t added = 0;
    auto   visit = [&](Axes& ax)
    {
        for (const auto& sp : ax.series())
        {
            const auto it = feeds_.find(sp->instance_id());
            if (it == feeds_.end())
                continue;
            added += pump(*sp, it->second);
        }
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

bool MavlinkLive::tick(std::span<Figure* const> figures, std::span<Figure* const> shown)
{
    if (connections_.empty() && last_states_.empty())
        return false;
    size_t added = 0;   // to shown figures
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        const size_t n = update(*fig);
        if (std::find(shown.begin(), shown.end(), fig) != shown.end())
            added += n;
    }
    // A feed whose series was destroyed is dropped: its ID is never taken
    // again, so the entry can only ever be stale.
    std::erase_if(feeds_, [](const auto& f) { return live_series(f.first) == nullptr; });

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
    return added > 0 || changed || refresh;
}

// ─── UI ──────────────────────────────────────────────────────────────────────

#ifndef SPECTRA_USE_IMGUI

void MavlinkLive::draw() {}

#else

void MavlinkLive::draw()
{
    if (!visible_)
        return;
    ImGui::SetNextWindowSize(ImVec2(420.0f, 360.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("MAVLink", &visible_))
    {
        ImGui::End();
        return;
    }

    const auto& th = ui::theme();
    ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Connect").x
                            - ImGui::GetStyle().FramePadding.x * 2.0f
                            - ImGui::GetStyle().ItemSpacing.x);
    const bool enter = ImGui::InputText("##mavlink_link",
                                        link_buf_,
                                        sizeof(link_buf_),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("udp://:14540            listen (PX4 SITL)\n"
                          "udpout://HOST:14550     send to and hear from HOST\n"
                          "tcp://HOST:5760         TCP client\n"
                          "serial:///dev/ttyACM0:57600, serial://COM3:57600");
    ImGui::SameLine();
    if (ImGui::Button("Connect") || enter)
    {
        std::string error;
        connect(link_buf_, error);
    }

    if (!status_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ui::to_imvec4(status_error_ ? th.error : th.text_secondary));
        ImGui::TextWrapped("%s", status_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    if (connections_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(th.text_secondary));
        ImGui::TextWrapped(
            "Connect to a vehicle or a simulator. Its messages appear under MAVLink in the "
            "Data sidebar: drag a field onto a plot, or double-click it.");
        ImGui::PopStyleColor();
    }

    uint32_t to_remove = 0;
    for (auto& cp : connections_)
    {
        Connection& c = *cp;
        ImGui::PushID(static_cast<int>(c.id));
        const LinkState st  = link_state(c);
        const ui::Color col = st == LinkState::Receiving  ? th.success
                              : st == LinkState::LinkLost ? th.error
                              : st == LinkState::Stopped  ? th.text_secondary
                                                          : th.warning;
        ImGui::TextColored(ui::to_imvec4(col), "%s", c.link.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status_text(c).c_str());

        if (st == LinkState::Stopped)
        {
            if (ImGui::SmallButton("Start"))
            {
                std::string error;
                if (!start(c.id, error))
                    set_status(link_error(c.link, error), true);
            }
        }
        else if (ImGui::SmallButton("Stop"))
            stop(c.id);
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove"))
            to_remove = c.id;
        spectra::px4::next_control("Send GCS heartbeat", true);
        bool hb = c.bridge->send_heartbeat();
        if (ImGui::Checkbox("Send GCS heartbeat", &hb))
            c.bridge->set_send_heartbeat(hb);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Some links send telemetry only to a ground station they hear.\n"
                              "A vehicle takes the heartbeat as a working data link, so its\n"
                              "data-link-loss failsafe will not trigger while this is on.");

        const auto        infos  = c.bridge->channel_infos();
        const std::string header = std::to_string(infos.size()) + " channels###channels";
        if (ImGui::TreeNode(header.c_str()))
        {
            float name_w = 0.0f;
            for (const auto& info : infos)
                name_w = std::max(name_w, ImGui::CalcTextSize(info.name.c_str()).x);
            const float rate_x = ImGui::GetCursorPosX() + name_w + ImGui::GetFontSize();
            for (const auto& info : infos)
            {
                ImGui::TextUnformatted(info.name.c_str());
                ImGui::SameLine(rate_x);
                ImGui::TextDisabled("%s Hz", format_rate(info.rate_hz).c_str());
            }
            ImGui::TreePop();
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (to_remove != 0)
        remove(to_remove);

    ImGui::End();
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::ui::live
