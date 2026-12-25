// mavlink_panel.cpp — the MAVLink panel of MavlinkLive.

#include "adapters/px4/ui/mavlink_live.hpp"

#ifndef SPECTRA_USE_IMGUI

void spectra::ui::live::MavlinkLive::draw() {}

#else

    #include <imgui.h>

    #include <algorithm>
    #include <cctype>
    #include <cmath>
    #include <format>
    #include <string_view>

    #include "adapters/px4/logs/px4_log_helpers.hpp"
    #include "adapters/px4/mavlink/mavlink_codec.hpp"
    #include "adapters/px4/mavlink/mavlink_dialect.hpp"
    #include "adapters/px4/ui/control_flow.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui::live
{

namespace
{

struct LinkExample
{
    const char* label;
    const char* link;
};
constexpr LinkExample kLinkExamples[] = {
    {"UDP port 14540 (SITL offboard link)", "udp://:14540"},
    {"UDP port 14550 (ground station link)", "udp://:14550"},
    {"UDP to a host", "udpout://192.168.1.10:14550"},
    {"TCP to a host", "tcp://127.0.0.1:5760"},
    #if defined(_WIN32)
    {"Serial port (USB)", "serial://COM3:115200"},
    {"Serial port (telemetry radio)", "serial://COM3:57600"},
    #elif defined(__APPLE__)
    {"Serial port (USB)", "serial:///dev/tty.usbmodem01:115200"},
    {"Serial port (telemetry radio)", "serial:///dev/tty.usbserial-0001:57600"},
    #else
    {"Serial port (USB)", "serial:///dev/ttyACM0:115200"},
    {"Serial port (telemetry radio)", "serial:///dev/ttyUSB0:57600"},
    #endif
};

constexpr struct
{
    const char* label;
    double      seconds;
} kWindows[] = {{"10 s", 10.0}, {"30 s", 30.0}, {"60 s", 60.0}, {"5 min", 300.0}};

void colored_text(const ui::Color& color, const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(color));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

std::string source_label(uint8_t sysid, uint8_t compid)
{
    return std::format("System {}, component {}{}",
                       sysid,
                       compid,
                       compid == 1 ? " (autopilot)" : "");
}

bool contains_ignoring_case(std::string_view text, std::string_view part)
{
    return std::search(text.begin(),
                       text.end(),
                       part.begin(),
                       part.end(),
                       [](unsigned char a, unsigned char b)
                       { return std::tolower(a) == std::tolower(b); })
           != text.end();
}

void drag_source(uint32_t connection, const std::string& channel, const std::string& field)
{
    if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        return;
    px4::Px4FieldDragPayload payload = px4::make_field_drag_payload(channel, field, -1, true);
    payload.source_id                = connection;
    ImGui::SetDragDropPayload(px4::PX4_FIELD_DRAG_TYPE, &payload, sizeof(payload));
    ImGui::Text("%s%s%s",
                channel.c_str(),
                field.empty() ? "" : ".",
                field.empty() ? " (all fields)" : field.c_str());
    ImGui::EndDragDropSource();
}

}   // namespace

void MavlinkLive::draw()
{
    if (!visible_)
        return;
    ImGui::SetNextWindowSize(ImVec2(420.0f, 480.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("MAVLink", &visible_))
    {
        ImGui::End();
        return;
    }

    const auto&       th    = ui::theme();
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Connect").x - style.FramePadding.x * 2.0f
                            - style.ItemSpacing.x - style.ItemInnerSpacing.x
                            - ImGui::GetFrameHeight());
    const bool enter = ImGui::InputText("##mavlink_link",
                                        link_buf_,
                                        sizeof(link_buf_),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("udp://:14540            listen (PX4 SITL)\n"
                          "udpout://HOST:14550     send to and hear from HOST\n"
                          "tcp://HOST:5760         TCP client\n"
                          "serial:///dev/ttyACM0:57600, serial://COM3:57600");
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    if (ImGui::BeginCombo("##examples", nullptr, ImGuiComboFlags_NoPreview))
    {
        for (const LinkExample& e : kLinkExamples)
        {
            if (ImGui::Selectable(std::format("{}##{}", e.label, e.link).c_str()))
                set_link_text(e.link);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", e.link);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Connect") || enter)
    {
        std::string error;
        connect(link_buf_, error);
    }

    if (!status_.empty())
        colored_text(status_error_ ? th.error : th.text_secondary, status_);
    ImGui::Separator();

    if (connections_.empty())
        colored_text(th.text_secondary,
                     "Connect to a vehicle or a simulator. Its messages appear here and under "
                     "MAVLink in the Data sidebar: drag a field onto a plot, or double-click it "
                     "(with Shift: into a new subplot).");
    else
    {
        if (ImGui::Button(paused_ ? "Resume###pause" : "Pause###pause"))
            paused_ = !paused_;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip(
                "%s",
                std::format("Hold the live plots where they are.\n"
                            "Samples keep being recorded: the plots keep the last {:.0f} "
                            "minutes, and up to {:.0f} while paused.",
                            history_s_ / 60.0,
                            std::max(history_s_, paused_history_s_) / 60.0)
                    .c_str());
        for (const auto& w : kWindows)
        {
            px4::next_control(w.label);
            const bool chosen = std::abs(view_s_ - w.seconds) < 0.5;
            if (chosen)
                ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(th.accent_muted));
            if (ImGui::Button(w.label))
            {
                view_s_    = w.seconds;
                history_s_ = std::max(history_s_, view_s_);
            }
            if (chosen)
                ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("How much time the live plots show");
        }
        ImGui::Separator();
    }

    uint32_t to_remove = 0;
    for (auto& c : connections_)
        draw_connection(*c, to_remove);
    if (to_remove != 0)
        remove(to_remove);

    ImGui::End();
}

void MavlinkLive::draw_connection(Connection& c, uint32_t& to_remove)
{
    const auto& th = ui::theme();
    ImGui::PushID(static_cast<int>(c.id));
    px4::Px4Bridge& bridge = *c.bridge;
    const LinkState st     = link_state(c);
    const ui::Color col    = st == LinkState::Receiving  ? th.success
                             : st == LinkState::LinkLost ? th.error
                             : st == LinkState::Stopped  ? th.text_secondary
                                                         : th.warning;
    ImGui::TextColored(ui::to_imvec4(col), "%s", c.link.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", status_text(c).c_str());
    if (const std::string hint = silence_hint(c); !hint.empty())
        colored_text(th.warning, hint);

    if (st == LinkState::Stopped)
    {
        if (ImGui::Button("Start"))
        {
            std::string error;
            if (!start(c.id, error))
                set_status(link_error(c.link, error), true);
        }
    }
    else if (ImGui::Button("Stop"))
        stop(c.id);
    px4::next_control("Remove");
    if (ImGui::Button("Remove"))
        to_remove = c.id;
    px4::next_control("Send GCS heartbeat", true);
    bool hb = bridge.send_heartbeat();
    if (ImGui::Checkbox("Send GCS heartbeat", &hb))
        bridge.set_send_heartbeat(hb);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Some links send telemetry only to a ground station they hear.\n"
                          "A vehicle takes the heartbeat as a working data link, so its\n"
                          "data-link-loss failsafe will not trigger while this is on.");

    auto       number  = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    const auto bad     = bridge.crc_failures();
    const auto unknown = bridge.unknown_messages();
    ImGui::TextDisabled("%llu messages, %llu lost",
                        number(bridge.total_messages()),
                        number(bridge.packets_lost()));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Sent by Spectra: %llu frames", number(bridge.frames_sent()));
    if (bad + unknown > 0)
    {
        colored_text(th.warning, std::format("Bad checksum: {}, unknown: {}", bad, unknown));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Frames with a bad checksum are dropped.\n"
                              "Unknown: frames with a message id that is not in the PX4 dialect.");
    }

    const auto infos = bridge.channel_infos();
    draw_rate_form(c, infos);
    draw_channels(c, infos);
    ImGui::Separator();
    ImGui::PopID();
}

void MavlinkLive::draw_rate_form(Connection&                                   c,
                                 const std::vector<px4::TelemetryChannelInfo>& channels)
{
    px4::Px4Bridge& bridge = *c.bridge;
    if (!ImGui::TreeNode("Message rate"))
        return;

    bool allowed = bridge.rate_requests_allowed();
    if (ImGui::Checkbox("Allow message rate requests", &allowed))
        bridge.set_rate_requests_allowed(allowed);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Lets Spectra ask the vehicle for other message rates.\n"
                          "It sends nothing else: no commands, modes or parameters.");

    // Anything that sends a heartbeat can be asked.
    std::vector<uint16_t> targets;
    for (const auto& ch : channels)
        if (ch.message == "HEARTBEAT" && ch.compid != px4::SPECTRA_MAV_COMPID)
            targets.push_back(static_cast<uint16_t>((ch.sysid << 8) | ch.compid));
    if (!allowed || targets.empty())
    {
        if (allowed)
            ImGui::TextDisabled("Waiting for a vehicle's heartbeat");
        ImGui::TreePop();
        return;
    }

    auto& form = c.rate_form;
    if (std::find(targets.begin(), targets.end(), form.target) == targets.end())
    {
        const auto autopilot = std::find_if(targets.begin(),
                                            targets.end(),
                                            [](uint16_t t) { return (t & 0xFF) == 1; });
        form.target          = autopilot != targets.end() ? *autopilot : targets.front();
    }
    auto label_of = [](uint16_t t)
    { return source_label(static_cast<uint8_t>(t >> 8), static_cast<uint8_t>(t & 0xFF)); };
    const float field_width = -ImGui::CalcTextSize("Message").x - ImGui::GetStyle().ItemSpacing.x;
    ImGui::PushItemWidth(field_width);
    if (targets.size() > 1 && ImGui::BeginCombo("To", label_of(form.target).c_str()))
    {
        for (const uint16_t t : targets)
            if (ImGui::Selectable(label_of(t).c_str(), t == form.target))
                form.target = t;
        ImGui::EndCombo();
    }
    const px4::MavMessageDef* chosen = px4::find_mav_message(form.message);
    if (ImGui::BeginCombo("Message", chosen ? chosen->name : "", ImGuiComboFlags_HeightLarge))
    {
        if (ImGui::IsWindowAppearing())
        {
            message_filter_[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::InputTextWithHint("##filter", "Filter", message_filter_, sizeof(message_filter_));
        for (const px4::MavMessageDef& m : px4::mav_messages())
            if (contains_ignoring_case(m.name, message_filter_)
                && ImGui::Selectable(m.name, m.id == form.message))
                form.message = m.id;
        ImGui::EndCombo();
    }
    ImGui::InputFloat("Hz", &form.hz, 1.0f, 10.0f, "%.1f");
    form.hz = std::clamp(form.hz, 0.1f, 1000.0f);
    ImGui::PopItemWidth();

    const auto sysid  = static_cast<uint8_t>(form.target >> 8);
    const auto compid = static_cast<uint8_t>(form.target & 0xFF);
    double     now    = -1.0;   // of all batteries, sensors etc. together
    for (const auto& ch : channels)
        if (ch.sysid == sysid && ch.compid == compid && ch.msg_id == form.message)
            now = std::max(now, 0.0) + ch.rate_hz;
    if (now >= 0.0)
        ImGui::TextDisabled("Now: %.1f Hz", now);

    if (ImGui::Button("Request"))
        bridge.request_message_rate(sysid, compid, form.message, form.hz);
    px4::next_control("Default rate");
    if (ImGui::Button("Default rate"))
        bridge.request_message_rate(sysid, compid, form.message, 0.0);
    const bool  confirming = ImGui::GetTime() < form.stop_confirm_until;
    const char* stop_label = confirming ? "Confirm stop?###stop" : "Stop###stop";
    px4::next_control("Confirm stop?");
    if (confirming)
        ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(ui::theme().error));
    if (ImGui::Button(stop_label))
    {
        if (confirming)
            bridge.request_message_rate(sysid, compid, form.message, -1.0);
        form.stop_confirm_until = confirming ? 0.0 : ImGui::GetTime() + 3.0;
    }
    if (confirming)
        ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Asks the vehicle to stop sending this message (click twice)");

    const px4::RateRequest    r    = bridge.last_rate_request();
    const px4::MavMessageDef* def  = px4::find_mav_message(r.msg_id);
    const std::string         what = def ? def->name : "";
    switch (r.state)
    {
        case px4::RateRequest::State::None:
            break;
        case px4::RateRequest::State::Queued:
        case px4::RateRequest::State::Sent:
            ImGui::TextDisabled("%s: no answer yet", what.c_str());
            break;
        case px4::RateRequest::State::Accepted:
            ImGui::TextDisabled("%s: accepted", what.c_str());
            break;
        case px4::RateRequest::State::Rejected:
            colored_text(ui::theme().error,
                         std::format("{}: the vehicle refused (result {})", what, r.result));
            break;
        case px4::RateRequest::State::NotSent:
            colored_text(ui::theme().error, what + ": could not be sent");
            break;
    }
    ImGui::TreePop();
}

void MavlinkLive::draw_channels(Connection&                                   c,
                                const std::vector<px4::TelemetryChannelInfo>& channels)
{
    const std::string header = std::to_string(channels.size()) + " channels###channels";
    ImGui::SetNextItemOpen(true, ImGuiCond_FirstUseEver);
    if (!ImGui::TreeNode(header.c_str()))
        return;
    if (channels.size() > 8)
    {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##channel_filter",
                                 "Filter channels...",
                                 channel_filter_,
                                 sizeof(channel_filter_));
    }
    const std::string_view filter = channels.size() > 8 ? channel_filter_ : "";

    // Sorted by source; with more than one vehicle or component each gets a node.
    const bool several = !channels.empty()
                         && (channels.front().sysid != channels.back().sysid
                             || channels.front().compid != channels.back().compid);
    for (size_t i = 0; i < channels.size();)
    {
        const uint8_t sysid  = channels[i].sysid;
        const uint8_t compid = channels[i].compid;
        const bool    open   = !several
                          || ImGui::TreeNodeEx(source_label(sysid, compid).c_str(),
                                               ImGuiTreeNodeFlags_DefaultOpen);
        for (; i < channels.size() && channels[i].sysid == sysid && channels[i].compid == compid;
             ++i)
            if (open && contains_ignoring_case(channels[i].name, filter))
                draw_channel(c, channels[i]);
        if (several && open)
            ImGui::TreePop();
    }
    ImGui::TreePop();
}

void MavlinkLive::draw_channel(Connection& c, const px4::TelemetryChannelInfo& channel)
{
    const px4::MavMessageDef* def = px4::find_mav_message(channel.msg_id);
    if (!def)
        return;
    // The label shows the rate; the ID after "###" stays, so the node keeps its
    // state when that changes.
    const std::string label =
        px4::live_channel_label(channel.name, px4::mav_value_names(*def).size(), channel.rate_hz);
    ImGui::PushID((channel.sysid << 8) | channel.compid);
    const std::string id   = std::string(channel.message) + "/" + channel.instance;
    const bool        open = ImGui::TreeNode(
        px4::stable_label(std::string_view(label).substr(0, label.find("###")), id).c_str());
    drag_source(c.id, channel.name, {});
    if (open)
    {
        if (const auto latest = c.bridge->channel_latest(channel.name))
        {
            for (const auto& text : latest->texts)
                ImGui::TextDisabled("%s = \"%s\"", text.name.data(), text.value.c_str());
            for (const auto& field : latest->fields)
            {
                const std::string name(field.name);
                const bool        clicked =
                    ImGui::Selectable(px4::live_field_label(name,
                                                            field.value,
                                                            px4::mav_value_unit(*def, name),
                                                            px4::mav_value_is_whole(*def, name))
                                          .c_str(),
                                      false,
                                      ImGuiSelectableFlags_AllowDoubleClick);
                drag_source(c.id, channel.name, name);
                if (clicked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && plot_request_)
                    plot_request_(c.id, channel.name, name, ImGui::GetIO().KeyShift);
            }
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

}   // namespace spectra::ui::live

#endif   // SPECTRA_USE_IMGUI
