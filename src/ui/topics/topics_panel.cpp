// topics_panel.cpp — Spectra Topics discovery panel implementation.

#include "topics_panel.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/overlay/live_status.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::ui::topics
{

namespace
{

uint64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

#ifdef SPECTRA_USE_IMGUI
// The end of @p name that fits in @p width, after "...": topics of one device
// start alike, so the end tells them apart.
std::string fit_name(const std::string& name, float width)
{
    float excess = ImGui::CalcTextSize(name.c_str()).x - width;
    if (excess <= 0.0f)
        return name;
    excess += ImGui::CalcTextSize("...").x;
    size_t cut = 0;
    while (excess > 0.0f && cut < name.size())
    {
        size_t next = cut + 1;
        while (next < name.size() && (static_cast<unsigned char>(name[next]) & 0xC0) == 0x80)
            ++next;   // the whole UTF-8 character
        excess -= ImGui::CalcTextSize(name.c_str() + cut, name.c_str() + next).x;
        cut = next;
    }
    return "..." + name.substr(cut);
}

// Everything the list knows about a topic; the row may show a shortened name.
void topic_tooltip(const ipc::TopicInfoEntry& t, LimitLevel level)
{
    ImGui::SetTooltip("%s\n%s%s%s, %.1f Hz, %llu samples%s%s",
                      t.name.c_str(),
                      t.kind == ipc::TopicKind::Scalar3D ? "3D" : "2D",
                      t.unit.empty() ? "" : ", ",
                      t.unit.c_str(),
                      t.estimated_hz,
                      static_cast<unsigned long long>(t.total_samples),
                      t.publisher_online ? "" : "\nPublisher is offline",
                      level == LimitLevel::Alarm     ? "\nBeyond an alarm limit"
                      : level == LimitLevel::Warning ? "\nBeyond a warning limit"
                                                     : "");
}
#endif

}   // namespace

TopicsPanel::~TopicsPanel()
{
    if (destroy_cb_)
    {
        DestroyFn cb = std::move(destroy_cb_);
        destroy_cb_  = nullptr;
        cb();
    }
}

void TopicsPanel::set_topics(std::vector<ipc::TopicInfoEntry> topics)
{
    std::sort(topics.begin(),
              topics.end(),
              [](const auto& a, const auto& b) { return a.name < b.name; });
    std::lock_guard<std::mutex> g(mutex_);
    topics_ = std::move(topics);
}

TopicDragPayload TopicsPanel::make_payload(const ipc::TopicInfoEntry& t)
{
    TopicDragPayload p{};
    const auto       n = std::min(t.name.size(), sizeof(p.name) - 1);
    std::memcpy(p.name, t.name.data(), n);
    p.name[n] = '\0';
    p.kind    = static_cast<uint32_t>(t.kind);
    return p;
}

bool TopicsPanel::submit_subscribe(const std::string& topic_name,
                                   uint64_t           figure_id,
                                   uint32_t           axes_index)
{
    if (!subscribe_cb_ || topic_name.empty())
        return false;
    SubscribeRequest req;
    req.topic_name   = topic_name;
    req.figure_id    = figure_id;
    req.axes_index   = axes_index;
    req.series_index = 0xFFFFFFFFu;
    req.live_window  = window_;
    subscribe_cb_(req);
    return true;
}

void TopicsPanel::choose_window(float seconds, Figure* figure)
{
    window_ = std::max(seconds, 0.0f);
    if (figure)
        set_topic_window(*figure, window_);
}

std::vector<std::string> TopicsPanel::topic_names() const
{
    std::lock_guard<std::mutex> g(mutex_);
    std::vector<std::string>    out;
    out.reserve(topics_.size());
    for (const auto& t : topics_)
        out.push_back(t.name);
    return out;
}

std::vector<ipc::TopicInfoEntry> TopicsPanel::topics() const
{
    std::lock_guard<std::mutex> g(mutex_);
    return topics_;
}

void TopicsPanel::request_list(bool force)
{
    if (!list_cb_)
        return;
    const uint64_t now = now_ms();
    if (!force && now - last_list_req_ms_ <= 1000)
        return;
    list_cb_();
    last_list_req_ms_ = now;
}

bool TopicsPanel::take_redraw()
{
    const uint64_t now = now_ms();
    if (!visible_ || !list_cb_ || now - last_redraw_ms_ <= 1000)
        return false;
    last_redraw_ms_ = now;
    return true;
}

bool TopicsPanel::submit_data_source_toggle(const std::string& name, bool start)
{
    if (!data_source_toggle_cb_ || name.empty())
        return false;
    data_source_toggle_cb_(name, start);
    return true;
}

void TopicsPanel::draw_data_sources()
{
#ifdef SPECTRA_USE_IMGUI
    const std::vector<DataSourceRow> sources = data_sources();
    const std::optional<BridgeRow>   bridge  = bridge_cb_ ? bridge_cb_() : std::nullopt;
    if (sources.empty() && !bridge)
        return;

    if (!ImGui::CollapsingHeader("Data sources", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    if (bridge)
    {
        ImGui::BeginGroup();
        ImGui::TextUnformatted(bridge->address.c_str());
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            to_imvec4(bridge->problem ? theme().warning : theme().text_secondary));
        ImGui::TextWrapped("%s", bridge->status.c_str());
        ImGui::PopStyleColor();
        ImGui::EndGroup();
        if (!bridge->last_error.empty() && ImGui::IsItemHovered())
            ImGui::SetTooltip("Last datagram not readable: %s", bridge->last_error.c_str());
    }
    for (const auto& src : sources)
    {
        ImGui::PushID(src.name.c_str());
        if (src.faulted)
        {
            ImGui::BeginDisabled();
            ImGui::SmallButton("Faulted");
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("This plugin data source threw an error and was quarantined.");
        }
        else if (ImGui::SmallButton(src.running ? "Stop" : "Start"))
        {
            submit_data_source_toggle(src.name, !src.running);
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(src.name.c_str());
        if (src.running && ImGui::IsItemHovered())
            ImGui::SetTooltip("Publishing topics %s/<series>", src.name.c_str());
        ImGui::PopID();
    }
    ImGui::Separator();
#endif
}

void TopicsPanel::draw_time_window(Figure* figure)
{
#ifdef SPECTRA_USE_IMGUI
    // The length the figure shows (the wheel changes it too), else the one the
    // next topic opens with.
    const float shown = (figure ? topic_window(*figure) : std::nullopt).value_or(window_);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Window");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
    if (ImGui::BeginCombo("##topic_window", window_label(shown).c_str()))
    {
        for (const float seconds : WINDOW_CHOICES)
            if (ImGui::Selectable(window_label(seconds).c_str(), seconds == shown))
                choose_window(seconds, figure);
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How much of the newest data topic plots show");

    const LiveAxesStatus live = figure ? live_status(*figure, timeline_) : LiveAxesStatus{};
    ImGui::SameLine();
    ImGui::BeginDisabled(!live.live);
    // One width for both labels, so the button does not move under the pointer.
    const float width = ImGui::CalcTextSize("Resume").x + 2.0f * ImGui::GetStyle().FramePadding.x;
    if (ImGui::Button(live.live && !live.following ? "Resume###topic_pause" : "Pause###topic_pause",
                      ImVec2(width, 0.0f)))
        toggle_live_follow(*figure, timeline_);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",
                          !live.live       ? "Plot a topic with a window length to pause it"
                          : live.following ? "Hold the view still; samples keep arriving (Space)"
                                           : "Follow the newest samples again (Space)");
#else
    (void)figure;
#endif
}

bool TopicsPanel::draw(Figure* figure)
{
#ifndef SPECTRA_USE_IMGUI
    (void)figure;
    return false;
#else
    if (!visible_)
        return false;

    // Periodic refresh — 1 Hz.  EVT_TOPIC_LIST_CHANGED will also drive an
    // immediate refresh on the transport side; this is just a fallback.
    const uint64_t now = now_ms();
    request_list();

    bool committed_subscribe = false;

    ImGui::SetNextWindowPos(shell::floating_panel_pos(1), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360.0f * overlay_scale(), 320.0f * overlay_scale()),
                             ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Topics", &visible_))
    {
        ImGui::End();
        return false;
    }

    if (ImGui::Button("Refresh"))
    {
        if (list_cb_)
            list_cb_();
        last_list_req_ms_ = now;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##topic_filter", "Filter…", filter_buf_, sizeof(filter_buf_));

    draw_time_window(figure);
    draw_data_sources();

    std::vector<ipc::TopicInfoEntry> snapshot;
    {
        std::lock_guard<std::mutex> g(mutex_);
        snapshot = topics_;
    }

    std::string filter_lower = filter_buf_;
    std::transform(filter_lower.begin(),
                   filter_lower.end(),
                   filter_lower.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    size_t matched_count = 0;
    if (snapshot.empty())
    {
        // As in the Data sidebar.
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("No topics published yet. Start a UDP bridge, a plugin source or a "
                           "Python publisher.");
        ImGui::PopStyleColor();
    }
    else if (ImGui::BeginTable(
                 "##topics_tbl",
                 4,
                 ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY))
    {
        const float s = overlay_scale();
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 14.0f * s);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Hz",
                                ImGuiTableColumnFlags_WidthFixed,
                                ImGui::CalcTextSize("1000.0").x);
        ImGui::TableSetupColumn(
            "##plot",
            ImGuiTableColumnFlags_WidthFixed,
            ImGui::CalcTextSize("Plot").x + 2.0f * ImGui::GetStyle().FramePadding.x);
        ImGui::TableHeadersRow();

        for (const auto& t : snapshot)
        {
            if (!filter_lower.empty())
            {
                std::string name_lower = t.name;
                std::transform(name_lower.begin(),
                               name_lower.end(),
                               name_lower.begin(),
                               [](unsigned char ch)
                               { return static_cast<char>(std::tolower(ch)); });
                if (name_lower.find(filter_lower) == std::string::npos)
                    continue;
            }
            ++matched_count;

            ImGui::PushID(t.name.c_str());
            ImGui::TableNextRow();

            // Status dot
            ImGui::TableSetColumnIndex(0);
            const LimitLevel level  = level_cb_ ? level_cb_(t.name) : LimitLevel::Normal;
            const ui::Color& beyond = level == LimitLevel::Alarm ? theme().error : theme().warning;
            const ImU32      dot    = level != LimitLevel::Normal ? to_imu32(beyond)
                                      : t.publisher_online        ? to_imu32(theme().success)
                                                                  : to_imu32(theme().text_tertiary);
            ImVec2           p      = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(p.x + 7.0f, p.y + ImGui::GetTextLineHeight() * 0.5f + 2.0f),
                4.0f,
                dot);

            // Name (drag source + double-click to plot)
            const bool can_sub = t.publisher_online && target_figure_id_ != 0 && subscribe_cb_;
            ImGui::TableSetColumnIndex(1);
            const bool  is_3d = t.kind == ipc::TopicKind::Scalar3D;
            const float tag_w =
                is_3d ? ImGui::CalcTextSize("3D").x + ImGui::GetStyle().ItemSpacing.x : 0.0f;
            const float       name_w = std::max(ImGui::GetContentRegionAvail().x - tag_w, 1.0f);
            const std::string shown  = fit_name(t.name, name_w);
            if (level != LimitLevel::Normal)
                ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(beyond));
            const bool pressed = ImGui::Selectable((shown + "###name").c_str(),
                                                   false,
                                                   ImGuiSelectableFlags_AllowDoubleClick,
                                                   ImVec2(name_w, 0.0f));
            if (level != LimitLevel::Normal)
                ImGui::PopStyleColor();
            if (pressed && ImGui::IsMouseDoubleClicked(0) && can_sub)
            {
                if (submit_subscribe(t.name, target_figure_id_, 0))
                    committed_subscribe = true;
            }
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover))
            {
                TopicDragPayload pl = make_payload(t);
                ImGui::SetDragDropPayload(TOPIC_DRAG_TYPE, &pl, sizeof(pl));
                ImGui::TextUnformatted(t.name.c_str());
                ImGui::EndDragDropSource();
            }
            else if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            {
                topic_tooltip(t, level);
            }
            if (is_3d)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("3D");
            }

            // Hz
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.1f", t.estimated_hz);

            // Subscribe button (targets active figure, axes 0)
            ImGui::TableSetColumnIndex(3);
            if (!can_sub)
                ImGui::BeginDisabled();
            if (ImGui::SmallButton("Plot"))
            {
                if (submit_subscribe(t.name, target_figure_id_, 0))
                    committed_subscribe = true;
            }
            if (!can_sub)
            {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    ImGui::SetTooltip(!t.publisher_online ? "Publisher is offline"
                                                          : "Open a figure to plot");
                }
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
        if (matched_count == 0 && !filter_lower.empty())
            ImGui::TextDisabled("No topics match \"%s\"", filter_buf_);
    }

    ImGui::End();
    return committed_subscribe;
#endif
}

}   // namespace spectra::ui::topics
