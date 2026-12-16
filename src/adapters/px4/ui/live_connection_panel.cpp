#include "live_connection_panel.hpp"

#include "adapters/px4/logs/px4_log_helpers.hpp"

#include "adapters/px4/mavlink/mavlink_dialect.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
    #ifdef IMGUI_HAS_DOCK
        #include <imgui_internal.h>
        #include <cmath>
    #endif
#endif

#include <algorithm>
#include <cctype>
#include <format>

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

LiveConnectionPanel::LiveConnectionPanel(Px4Bridge& bridge, Px4PlotManager& plot_mgr)
    : bridge_(bridge), plot_mgr_(&plot_mgr)
{
    detach_ctrl_.set_title("PX4 Live");
    detach_ctrl_.set_detached_size(450.0f, 350.0f);
    detach_ctrl_.set_draw_callback([this]() { draw_content(); });
}

LiveConnectionPanel::~LiveConnectionPanel() = default;

// ---------------------------------------------------------------------------
// draw — the panel owns all ImGui rendering; controller is pure state machine
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    // Let controller detect OS window close.
    detach_ctrl_.update();

    auto state = detach_ctrl_.state();

    // Detached — content rendered by session_runtime in the OS window.
    if (state == spectra::PanelDetachController::State::Detached)
        return;

    // DetachPending — skip one frame so the dock slot is released cleanly.
    if (state == spectra::PanelDetachController::State::DetachPending)
        return;

    // After re-attach: force back into the target dockspace.
    #ifdef IMGUI_HAS_DOCK
    if (state == spectra::PanelDetachController::State::AttachPending
        && detach_ctrl_.dock_id() != 0)
    {
        ImGui::SetNextWindowDockID(static_cast<ImGuiID>(detach_ctrl_.dock_id()), ImGuiCond_Always);
    }
    #endif

    if (!ImGui::Begin(detach_ctrl_.title().c_str(), p_open))
    {
        ImGui::End();
        return;
    }

    // ── Drag-to-detach: detect ImGui undocking and replace with OS window ──
    // Let ImGui handle the drag natively. When it undocks the window
    // (transition from docked → floating), intercept it immediately
    // and create a real OS window via PanelDetachController instead.
    #ifdef IMGUI_HAS_DOCK
    bool currently_docked = ImGui::IsWindowDocked();
    if (was_docked_ && !currently_docked && detach_ctrl_.is_docked())
    {
        double sx = NAN;
        double sy = NAN;
        detach_ctrl_.get_screen_cursor(sx, sy);
        detach_ctrl_.set_screen_position(static_cast<int>(sx), static_cast<int>(sy));
        detach_ctrl_.detach();
        was_docked_ = false;
        ImGui::End();
        return;
    }
    was_docked_ = currently_docked;
    #endif

    draw_context_menu();
    draw_content();

    ImGui::End();
#else
    (void)p_open;
#endif
}

// ---------------------------------------------------------------------------
// draw_context_menu
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw_context_menu()
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::BeginPopupContextWindow("##LivePanelDetach"))
    {
        if (detach_ctrl_.is_docked())
        {
            if (ImGui::MenuItem("Detach to Window"))
                detach_ctrl_.detach();
        }
        else if (detach_ctrl_.is_detached())
        {
            if (ImGui::MenuItem("Attach to Dockspace"))
                detach_ctrl_.attach();
        }
        ImGui::EndPopup();
    }
#endif
}

// ---------------------------------------------------------------------------
// draw
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw_content()
{
#ifdef SPECTRA_USE_IMGUI
    const auto channels = bridge_.channel_infos();
    draw_connection_controls();
    ImGui::Separator();
    draw_status();
    ImGui::Separator();
    draw_rate_request(channels);
    draw_channel_list(channels);
#endif
}

// ---------------------------------------------------------------------------
// Connection
// ---------------------------------------------------------------------------

void LiveConnectionPanel::request_connect()
{
    const auto link = parse_mavlink_endpoint(link_text_, link_error_);
    if (!link)
        return;
    link_error_.clear();
    if (connect_cb_)
        connect_cb_(*link);
}

#ifdef SPECTRA_USE_IMGUI
namespace
{

// ImGui text field on a std::string.  Sets *enter_pressed when Enter is hit.
bool input_text(const char*         label,
                const char*         hint,
                std::string&        text,
                ImGuiInputTextFlags flags         = 0,
                bool*               enter_pressed = nullptr)
{
    char         buf[256];
    const size_t n = std::min(text.size(), sizeof(buf) - 1);
    text.copy(buf, n);
    buf[n]               = '\0';
    const bool submitted = ImGui::InputTextWithHint(label, hint, buf, sizeof(buf), flags);
    if (enter_pressed)
        *enter_pressed = submitted && ((flags & ImGuiInputTextFlags_EnterReturnsTrue) != 0);
    if (text != buf)
    {
        text = buf;
        return true;
    }
    return submitted;
}

void error_text(const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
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
                       [](char a, char b)
                       {
                           return std::tolower(static_cast<unsigned char>(a))
                                  == std::tolower(static_cast<unsigned char>(b));
                       })
           != text.end();
}

struct LinkExample
{
    const char* label;
    const char* link;
};
constexpr LinkExample LINK_EXAMPLES[] = {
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

}   // namespace
#endif

void LiveConnectionPanel::draw_connection_controls()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::Text("MAVLink Connection");

    const bool active = bridge_.is_active();
    ImGui::BeginDisabled(active);
    const float arrow = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(
        std::max(ImGui::GetContentRegionAvail().x - arrow - ImGui::GetStyle().ItemInnerSpacing.x,
                 120.0f));
    bool enter_connect = false;
    if (input_text("##link",
                   "udp://:14540",
                   link_text_,
                   ImGuiInputTextFlags_EnterReturnsTrue,
                   &enter_connect))
        link_error_.clear();
    if (enter_connect && !active)
        request_connect();
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ImGui::BeginCombo("##examples", nullptr, ImGuiComboFlags_NoPreview))
    {
        for (const LinkExample& e : LINK_EXAMPLES)
        {
            if (ImGui::Selectable(std::format("{}##{}", e.label, e.link).c_str()))
            {
                link_text_ = e.link;
                link_error_.clear();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", e.link);
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (!link_error_.empty())
        error_text(link_error_);

    if (!active)
    {
        if (ImGui::Button("Connect"))
            request_connect();
    }
    else if (ImGui::Button(bridge_.is_connected() ? "Disconnect" : "Cancel"))
        request_disconnect();

    bool heartbeat = bridge_.send_heartbeat();
    if (ImGui::Checkbox("Send GCS heartbeat", &heartbeat))
        bridge_.set_send_heartbeat(heartbeat);
    ImGui::SetItemTooltip(
        "Once per second, as system %u. Some links send telemetry only after\n"
        "they see a ground station. The vehicle then counts this link as a working\n"
        "data link: its data-link-loss failsafe does not trigger while this is on.",
        static_cast<unsigned>(SPECTRA_MAV_SYSID));
    bool requests = bridge_.rate_requests_allowed();
    if (ImGui::Checkbox("Allow message rate requests", &requests))
        bridge_.set_rate_requests_allowed(requests);
    ImGui::SetItemTooltip("Lets the Message Rate section below ask the vehicle for other rates.\n"
                          "Spectra sends nothing else: no commands, modes or parameters.");
#endif
}

// ---------------------------------------------------------------------------
// draw_status
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw_status()
{
#ifdef SPECTRA_USE_IMGUI
    const auto        state = bridge_.state();
    const std::string link  = bridge_.endpoint().to_string();
    if (state == BridgeState::Connecting)
        ImGui::Text("Connecting to %s...", link.c_str());
    else if (state == BridgeState::Listening)
    {
        ImGui::Text("Listening on %s - no packets", link.c_str());
        if (!bridge_.send_heartbeat())
            ImGui::TextWrapped("Some links stay silent until they see a GCS heartbeat (off).");
    }
    else if (state == BridgeState::LinkLost)
        error_text("Link lost - last packet " + format_silence(bridge_.silent_s()) + " ago");
    else
        ImGui::Text("State: %s", bridge_state_name(state));

    auto number = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    ImGui::Text("Messages: %llu", number(bridge_.total_messages()));
    ImGui::Text("Rate: %.1f msg/s", bridge_.message_rate());
    const uint64_t lost     = bridge_.packets_lost();
    const double   loss_pct = bridge_.loss_percent();
    if (lost > 0)
    {
        const auto& col =
            loss_pct >= 5.0 ? spectra::ui::theme().error : spectra::ui::theme().warning;
        ImGui::TextColored(spectra::ui::to_imvec4(col),
                           "Lost: %llu packets (%.1f%%)",
                           number(lost),
                           loss_pct);
    }
    else
    {
        ImGui::Text("Lost: %llu packets (%.1f%%)", number(lost), loss_pct);
    }
    const uint64_t bad_crc = bridge_.crc_failures();
    if (bad_crc > 0)
    {
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                           "Bad checksum: %llu, unknown: %llu",
                           number(bad_crc),
                           number(bridge_.unknown_messages()));
    }
    else
    {
        ImGui::Text("Bad checksum: %llu, unknown: %llu",
                    number(bad_crc),
                    number(bridge_.unknown_messages()));
    }
    ImGui::SetItemTooltip("Frames with a bad checksum are dropped.\n"
                          "Unknown: frames with a message id that is not in the PX4 dialect.");
    if (bridge_.frames_sent() > 0)
        ImGui::Text("Sent: %llu", number(bridge_.frames_sent()));

    // Sticky live plotting controls: Pause/Freeze, Follow Live, History Window.
    if (live_hooks_.is_paused && live_hooks_.set_paused)
    {
        ImGui::Spacing();
        const bool paused = live_hooks_.is_paused();
        if (ImGui::SmallButton(paused ? "Resume Live" : "Pause / Freeze"))
            live_hooks_.set_paused(!paused);
        ImGui::SetItemTooltip("Freeze live plot updates without disconnecting MAVLink");
        if (live_hooks_.is_following && live_hooks_.set_following)
        {
            ImGui::SameLine();
            const bool following = live_hooks_.is_following();
            if (ImGui::SmallButton(following ? "Following" : "Follow Live"))
                live_hooks_.set_following(!following);
            if (!following)
            {
                ImGui::SameLine();
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                                   "(Unfollowed)");
            }
        }
        if (live_hooks_.history_window_s && live_hooks_.set_history_window_s)
        {
            const double cur_w = live_hooks_.history_window_s();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Window:");
            static constexpr double      kWindows[] = {10.0, 30.0, 60.0, 300.0};
            static constexpr const char* kLabels[]  = {"10s", "30s", "60s", "5m"};
            for (int wi = 0; wi < 4; ++wi)
            {
                ImGui::SameLine(0.0f, 4.0f);
                const bool sel = std::abs(cur_w - kWindows[wi]) < 0.5;
                if (sel)
                    ImGui::PushStyleColor(
                        ImGuiCol_Button,
                        spectra::ui::to_imvec4(spectra::ui::theme().accent_muted));
                if (ImGui::SmallButton(kLabels[wi]))
                    live_hooks_.set_history_window_s(kWindows[wi]);
                if (sel)
                    ImGui::PopStyleColor();
            }
        }
    }

    const std::string error = bridge_.last_error();
    if (!error.empty())
        error_text("Error: " + error);
#endif
}

// ---------------------------------------------------------------------------
// draw_rate_request
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw_rate_request(const std::vector<TelemetryChannelInfo>& channels)
{
#ifdef SPECTRA_USE_IMGUI
    if (!bridge_.is_connected() || !bridge_.rate_requests_allowed())
        return;
    if (!ImGui::CollapsingHeader("Message Rate"))
        return;

    // Anything that sends a heartbeat can be asked.
    std::vector<uint16_t> targets;
    for (const auto& ch : channels)
        if (ch.message == "HEARTBEAT" && ch.compid != SPECTRA_MAV_COMPID)
            targets.push_back(static_cast<uint16_t>((ch.sysid << 8) | ch.compid));
    if (targets.empty())
    {
        ImGui::TextDisabled("Waiting for a vehicle's heartbeat");
        return;
    }
    if (std::find(targets.begin(), targets.end(), rate_target_) == targets.end())
    {
        const auto autopilot = std::find_if(targets.begin(),
                                            targets.end(),
                                            [](uint16_t t) { return (t & 0xFF) == 1; });
        rate_target_         = autopilot != targets.end() ? *autopilot : targets.front();
    }
    auto label_of = [](uint16_t t)
    { return source_label(static_cast<uint8_t>(t >> 8), static_cast<uint8_t>(t & 0xFF)); };

    if (targets.size() > 1 && ImGui::BeginCombo("To", label_of(rate_target_).c_str()))
    {
        for (uint16_t t : targets)
            if (ImGui::Selectable(label_of(t).c_str(), t == rate_target_))
                rate_target_ = t;
        ImGui::EndCombo();
    }

    const MavMessageDef* chosen = find_mav_message(rate_msg_id_);
    if (ImGui::BeginCombo("Message", chosen ? chosen->name : "", ImGuiComboFlags_HeightLarge))
    {
        if (ImGui::IsWindowAppearing())
        {
            rate_filter_.clear();
            ImGui::SetKeyboardFocusHere();
        }
        input_text("##filter", "Filter", rate_filter_);
        for (const MavMessageDef& m : mav_messages())
        {
            if (!contains_ignoring_case(m.name, rate_filter_))
                continue;
            if (ImGui::Selectable(m.name, m.id == rate_msg_id_))
                rate_msg_id_ = m.id;
        }
        ImGui::EndCombo();
    }
    ImGui::InputFloat("Hz", &rate_hz_, 1.0f, 10.0f, "%.1f");
    rate_hz_ = std::clamp(rate_hz_, 0.1f, 1000.0f);

    const auto sysid  = static_cast<uint8_t>(rate_target_ >> 8);
    const auto compid = static_cast<uint8_t>(rate_target_ & 0xFF);
    // Show current measured rate for the selected message if it is active.
    double measured_hz = -1.0;
    for (const auto& ch : channels)
    {
        if (ch.sysid == sysid && ch.compid == compid && ch.msg_id == rate_msg_id_)
        {
            measured_hz = ch.rate_hz;
            break;
        }
    }
    if (measured_hz >= 0.0)
        ImGui::TextDisabled("Current rate: %.1f Hz", measured_hz);

    if (ImGui::Button("Request"))
    {
        stop_confirm_until_ = 0.0;
        bridge_.request_message_rate(sysid, compid, rate_msg_id_, rate_hz_);
    }
    ImGui::SameLine();
    if (ImGui::Button("Default Rate"))
    {
        stop_confirm_until_ = 0.0;
        bridge_.request_message_rate(sysid, compid, rate_msg_id_, 0.0);
    }
    ImGui::SameLine();
    const double now_s      = ImGui::GetTime();
    const bool   confirming = now_s < stop_confirm_until_;
    if (confirming)
        ImGui::PushStyleColor(ImGuiCol_Button, spectra::ui::to_imvec4(spectra::ui::theme().error));
    if (ImGui::Button(confirming ? "Confirm Stop?" : "Stop"))
    {
        if (confirming)
        {
            stop_confirm_until_ = 0.0;
            bridge_.request_message_rate(sysid, compid, rate_msg_id_, -1.0);
        }
        else
        {
            stop_confirm_until_ = now_s + 3.0;
        }
    }
    if (confirming)
        ImGui::PopStyleColor();
    ImGui::SetItemTooltip("Sends SET_MESSAGE_INTERVAL(-1) to disable this message stream "
                          "(click twice to confirm)");

    const RateRequest    r    = bridge_.last_rate_request();
    const MavMessageDef* def  = find_mav_message(r.msg_id);
    const std::string    what = def ? def->name : "";
    switch (r.state)
    {
        case RateRequest::State::None:
            break;
        case RateRequest::State::Queued:
        case RateRequest::State::Sent:
            ImGui::TextDisabled("%s: no answer yet", what.c_str());
            break;
        case RateRequest::State::Accepted:
            ImGui::TextDisabled("%s: accepted", what.c_str());
            break;
        case RateRequest::State::Rejected:
            error_text(std::format("{}: the vehicle refused (result {})", what, r.result));
            break;
        case RateRequest::State::NotSent:
            error_text(what + ": could not be sent");
            break;
    }
    ImGui::Separator();
#else
    (void)channels;
#endif
}

// ---------------------------------------------------------------------------
// draw_channel_list
// ---------------------------------------------------------------------------

void LiveConnectionPanel::draw_channel_list(const std::vector<TelemetryChannelInfo>& channels)
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::Text("Active Channels");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    input_text("##channel_filter", "Filter channels...", channel_filter_);
    // At least a few rows, even in a short panel (which then scrolls).
    ImGui::BeginChild("Channels",
                      ImVec2(0.0f,
                             std::max(ImGui::GetContentRegionAvail().y,
                                      16.0f * ImGui::GetTextLineHeightWithSpacing())),
                      ImGuiChildFlags_Borders);

    // Filter channels case-insensitively by channel name or message name.
    std::vector<TelemetryChannelInfo> filtered;
    filtered.reserve(channels.size());
    for (const auto& ch : channels)
    {
        if (channel_filter_.empty() || contains_ignoring_case(ch.name, channel_filter_)
            || contains_ignoring_case(ch.message, channel_filter_))
            filtered.push_back(ch);
    }

    // The list is sorted by source.  With more than one, each gets a node.
    const bool several = !filtered.empty()
                         && (filtered.front().sysid != filtered.back().sysid
                             || filtered.front().compid != filtered.back().compid);
    for (size_t i = 0; i < filtered.size();)
    {
        size_t end  = i;
        double rate = 0.0;
        while (end < filtered.size() && filtered[end].sysid == filtered[i].sysid
               && filtered[end].compid == filtered[i].compid)
            rate += filtered[end++].rate_hz;

        bool open = true;
        if (several)
        {
            const std::string source = source_label(filtered[i].sysid, filtered[i].compid);
            open                     = ImGui::TreeNodeEx(
                stable_label(std::format("{} - {:.1f} msg/s", source, rate), source).c_str(),
                ImGuiTreeNodeFlags_DefaultOpen);
        }
        if (open)
        {
            for (size_t k = i; k < end; ++k)
                draw_channel(filtered[k]);
            if (several)
                ImGui::TreePop();
        }
        i = end;
    }

    if (filtered.empty())
    {
        const ImVec4 muted = spectra::ui::to_imvec4(spectra::ui::theme().text_secondary);
        ImGui::PushStyleColor(ImGuiCol_Text, muted);
        if (!channels.empty() && !channel_filter_.empty())
            ImGui::TextWrapped("No channels match '%s'.", channel_filter_.c_str());
        else if (bridge_.is_active())
            ImGui::TextWrapped("Waiting for telemetry...");
        else
            ImGui::TextWrapped("Not connected. Connect to a PX4 vehicle to see live channels.");
        ImGui::PopStyleColor();
    }

    ImGui::EndChild();
#else
    (void)channels;
#endif
}

void LiveConnectionPanel::draw_channel(const TelemetryChannelInfo& channel)
{
#ifdef SPECTRA_USE_IMGUI
    const MavMessageDef* def = find_mav_message(channel.msg_id);
    if (!def)
        return;

    // Labels carry live values; the "###id" suffix keeps the ImGui ID stable so
    // open state, hover and double-click survive updates.  The id is the qualified
    // name: the shown one changes when a second vehicle joins.
    const std::string label =
        live_channel_label(channel.name, mav_value_names(*def).size(), channel.rate_hz);
    ImGui::PushID(channel.sysid);
    ImGui::PushID(channel.compid);
    const bool open = ImGui::TreeNode(
        stable_label(std::string_view(label).substr(0, label.find("###")), channel.message)
            .c_str());
    // Drag a whole channel onto a plot to add all its fields.
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
    {
        const Px4FieldDragPayload payload = make_field_drag_payload(channel.name, {}, -1, true);
        ImGui::SetDragDropPayload(PX4_FIELD_DRAG_TYPE, &payload, sizeof(payload));
        ImGui::Text("%s (all fields)", channel.name.c_str());
        ImGui::EndDragDropSource();
    }
    const auto latest = open ? bridge_.channel_latest(channel.name) : std::nullopt;
    if (latest)
    {
        for (const auto& text : latest->texts)
            ImGui::TextDisabled("%s = \"%s\"", text.name.data(), text.value.c_str());
        for (const auto& field : latest->fields)
        {
            const std::string name(field.name);
            const std::string field_label =
                live_field_label(name, field.value, mav_value_unit(*def, name));

            const bool clicked = ImGui::Selectable(field_label.c_str(),
                                                   false,
                                                   ImGuiSelectableFlags_AllowDoubleClick);
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
            {
                const Px4FieldDragPayload payload =
                    make_field_drag_payload(channel.name, name, -1, true);
                ImGui::SetDragDropPayload(PX4_FIELD_DRAG_TYPE, &payload, sizeof(payload));
                ImGui::Text("%s.%s", channel.name.c_str(), name.c_str());
                ImGui::EndDragDropSource();
            }
            if (clicked && ImGui::IsMouseDoubleClicked(0))
                plot_mgr_->add_live_field(channel.name, name);
        }
    }
    if (open)
        ImGui::TreePop();
    ImGui::PopID();
    ImGui::PopID();
#else
    (void)channel;
#endif
}

}   // namespace spectra::adapters::px4
