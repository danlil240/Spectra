#include "diagnostics_panel.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <format>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
    #include <cmath>
    #include "ui/shell/shell_style.hpp"
#endif

#ifdef SPECTRA_USE_ROS2
    #include <diagnostic_msgs/msg/diagnostic_array.hpp>
    #include <rclcpp/serialized_message.hpp>
#endif
#ifdef SPECTRA_ROS2_BAG
    #include "bag_reader.hpp"
    #include "display/serialized_message.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static int64_t wall_ns()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

#ifdef SPECTRA_USE_ROS2
static std::vector<DiagStatus> parse_statuses(const diagnostic_msgs::msg::DiagnosticArray& msg,
                                              int64_t arrival_ns)
{
    std::vector<DiagStatus> statuses;
    statuses.reserve(msg.status.size());
    for (const auto& status : msg.status)
    {
        DiagStatus parsed;
        parsed.level       = static_cast<DiagLevel>(status.level);
        parsed.name        = status.name;
        parsed.message     = status.message;
        parsed.hardware_id = status.hardware_id;
        parsed.arrival_ns  = arrival_ns;
        parsed.values.reserve(status.values.size());
        for (const auto& value : status.values)
            parsed.values.push_back({value.key, value.value});
        statuses.push_back(std::move(parsed));
    }
    return statuses;
}
#endif

// ---------------------------------------------------------------------------
// diag_level_name
// ---------------------------------------------------------------------------

const char* diag_level_name(DiagLevel l)
{
    switch (l)
    {
        case DiagLevel::OK:
            return "OK";
        case DiagLevel::Warn:
            return "WARN";
        case DiagLevel::Error:
            return "ERROR";
        case DiagLevel::Stale:
            return "STALE";
    }
    return "STALE";
}

// ---------------------------------------------------------------------------
// DiagComponent::update
// ---------------------------------------------------------------------------

bool DiagComponent::update(const DiagStatus& s)
{
    const DiagLevel prev = level;

    level          = s.level;
    message        = s.message;
    hardware_id    = s.hardware_id;
    values         = s.values;
    last_update_ns = s.arrival_ns;
    name           = s.name;

    // Append to sparkline history.
    if (history.size() >= MAX_SPARK)
        history.pop_front();
    history.push_back({s.level, s.arrival_ns});

    const bool changed = (prev != level);
    if (changed)
    {
        ++transition_count;
        if (level == DiagLevel::Warn || level == DiagLevel::Error)
            ever_alerted = true;
    }
    return changed;
}

// ---------------------------------------------------------------------------
// DiagnosticsModel
// ---------------------------------------------------------------------------

std::string DiagnosticsModel::apply(const DiagStatus& s)
{
    auto it = components.find(s.name);
    if (it == components.end())
    {
        DiagComponent comp;
        comp.name          = s.name;
        components[s.name] = std::move(comp);
        order.push_back(s.name);
        it = components.find(s.name);
    }

    ++total_messages;
    const bool transitioned = it->second.update(s);
    return transitioned ? s.name : std::string{};
}

void DiagnosticsModel::recount()
{
    count_ok    = 0;
    count_warn  = 0;
    count_error = 0;
    count_stale = 0;
    for (const auto& [name, comp] : components)
    {
        switch (comp.level)
        {
            case DiagLevel::OK:
                ++count_ok;
                break;
            case DiagLevel::Warn:
                ++count_warn;
                break;
            case DiagLevel::Error:
                ++count_error;
                break;
            case DiagLevel::Stale:
                ++count_stale;
                break;
        }
    }
}

void DiagnosticsModel::prune_stale(int64_t now_ns, int64_t stale_ns)
{
    bool changed = false;
    for (auto it = components.begin(); it != components.end();)
    {
        if (it->second.level != DiagLevel::Stale && it->second.last_update_ns > 0
            && now_ns - it->second.last_update_ns > stale_ns)
        {
            it->second.level = DiagLevel::Stale;   // the last message stays
            changed          = true;
        }
        ++it;
    }
    if (changed)
        recount();
}

// ---------------------------------------------------------------------------
// DiagnosticsPanel — constructor / destructor
// ---------------------------------------------------------------------------

DiagnosticsPanel::DiagnosticsPanel() = default;

DiagnosticsPanel::~DiagnosticsPanel()
{
    stop();
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool DiagnosticsPanel::start()
{
    if (running_.load(std::memory_order_acquire))
        return true;

#ifdef SPECTRA_USE_ROS2
    if (!node_)
        return false;

    gate_ = std::make_shared<CallbackGate>();
    try
    {
        subscription_ = node_->create_subscription<diagnostic_msgs::msg::DiagnosticArray>(
            topic_,
            rclcpp::QoS(10),
            [this, gate = gate_](diagnostic_msgs::msg::DiagnosticArray::ConstSharedPtr msg)
            {
                if (!msg)
                    return;
                if (!gate->enter())
                    return;   // stop() has run: `this` may be gone
                struct Leave
                {
                    CallbackGate& gate;
                    ~Leave() { gate.leave(); }
                } leave{*gate};

                std::vector<DiagStatus> statuses = parse_statuses(*msg, wall_ns());

                std::lock_guard<std::mutex> lock(pending_mutex_);
                pending_status_batches_.push_back(std::move(statuses));
            });
    }
    catch (const std::exception&)
    {
        return false;
    }

    running_.store(true, std::memory_order_release);
    return true;
#else
    // Without ROS2, start() can still be used in inject_* test mode.
    running_.store(true, std::memory_order_release);
    return true;
#endif
}

void DiagnosticsPanel::stop()
{
    if (!running_.load(std::memory_order_acquire))
        return;

#ifdef SPECTRA_USE_ROS2
    if (gate_)
    {
        gate_->close();
        gate_->wait_for_current();
    }
    subscription_.reset();
#endif

    running_.store(false, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// The open bag
// ---------------------------------------------------------------------------

int64_t DiagnosticsPanel::now_ns() const
{
    return bag_mode_ ? bag_time_ns_ : wall_ns();
}

void DiagnosticsPanel::set_bag_mode(bool on, bool recorded)
{
    bag_recorded_ = on && recorded;
    if (on == bag_mode_)
        return;
    if (on)
        was_running_ = is_running();
    stop();
    bag_mode_      = on;
    bag_time_ns_   = 0;
    bag_newest_ns_ = 0;
    model_         = {};
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_status_batches_.clear();
    }
    if (!on && was_running_)
        start();
}

void DiagnosticsPanel::set_bag_time_ns(int64_t time_ns)
{
    if (!bag_mode_)
        return;
    bag_time_ns_                           = time_ns;
    constexpr int64_t PLAYHEAD_ROUNDING_NS = 1000;
    if (bag_newest_ns_ > time_ns + PLAYHEAD_ROUNDING_NS)
    {
        // The playhead went back to before the first message.
        model_         = {};
        bag_newest_ns_ = 0;
    }
}

#ifdef SPECTRA_ROS2_BAG
void DiagnosticsPanel::ingest_bag_message(const BagMessage& msg)
{
    if (!bag_mode_ || msg.topic != BAG_TOPIC)
        return;
    diagnostic_msgs::msg::DiagnosticArray array;
    if (!deserialize_cdr(msg.serialized_data, array))
        return;
    if (msg.timestamp_ns < bag_newest_ns_)
        model_ = {};
    bag_newest_ns_ = msg.timestamp_ns;
    bag_time_ns_   = msg.timestamp_ns;
    inject_array(parse_statuses(array, msg.timestamp_ns));
}
#endif

// ---------------------------------------------------------------------------
// poll — apply what arrived, update model
// ---------------------------------------------------------------------------

void DiagnosticsPanel::poll()
{
    const int64_t now = now_ns();

    std::vector<std::vector<DiagStatus>> pending_batches;
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_batches.swap(pending_status_batches_);
    }

    for (auto& batch : pending_batches)
    {
        for (auto& s : batch)
        {
            const std::string transitioned = model_.apply(s);
            if (!transitioned.empty() && alert_cb_)
            {
                const auto& comp = model_.components.at(transitioned);
                if (comp.level == DiagLevel::Warn || comp.level == DiagLevel::Error)
                {
                    alert_cb_(transitioned, comp.level);
                }
            }
        }
    }

    // Mark stale components.
    const auto stale_ns = static_cast<int64_t>(stale_threshold_s_ * 1'000'000'000LL);
    model_.prune_stale(now, stale_ns);

    // Recount badges.
    model_.recount();
}

// ---------------------------------------------------------------------------
// inject helpers (testing)
// ---------------------------------------------------------------------------

void DiagnosticsPanel::inject_status(const DiagStatus& s)
{
    const std::string transitioned = model_.apply(s);
    if (!transitioned.empty() && alert_cb_)
    {
        const auto& comp = model_.components.at(transitioned);
        if (comp.level == DiagLevel::Warn || comp.level == DiagLevel::Error)
            alert_cb_(transitioned, comp.level);
    }
    model_.recount();
}

void DiagnosticsPanel::inject_array(const std::vector<DiagStatus>& statuses, int64_t arrival_ns)
{
    const int64_t ts = (arrival_ns != 0) ? arrival_ns : wall_ns();
    for (const auto& s : statuses)
    {
        DiagStatus s2 = s;
        if (s2.arrival_ns == 0)
            s2.arrival_ns = ts;
        inject_status(s2);
    }
}

// ---------------------------------------------------------------------------
// level_color / level_short
// ---------------------------------------------------------------------------

void DiagnosticsPanel::level_color(DiagLevel l, float& r, float& g, float& b, float& a)
{
    a = 1.0f;
    switch (l)
    {
        case DiagLevel::OK:
            r = 0.20f;
            g = 0.80f;
            b = 0.30f;
            break;
        case DiagLevel::Warn:
            r = 0.95f;
            g = 0.75f;
            b = 0.10f;
            break;
        case DiagLevel::Error:
            r = 0.90f;
            g = 0.20f;
            b = 0.20f;
            break;
        case DiagLevel::Stale:
        default:
            r = 0.50f;
            g = 0.50f;
            b = 0.55f;
            break;
    }
}

const char* DiagnosticsPanel::level_short(DiagLevel l)
{
    switch (l)
    {
        case DiagLevel::OK:
            return "OK";
        case DiagLevel::Warn:
            return "WARN";
        case DiagLevel::Error:
            return "ERR";
        case DiagLevel::Stale:
            return "STALE";
    }
    return "STALE";
}

// ---------------------------------------------------------------------------
// ImGui rendering
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI

void DiagnosticsPanel::draw(bool* p_open)
{
    ImGui::SetNextWindowSize(ImVec2(680.0f, 480.0f), ImGuiCond_FirstUseEver);

    if (!spectra::ui::shell::begin_panel(title_.c_str(), p_open))
    {
        spectra::ui::shell::end_panel();
        return;
    }

    note_shown();
    draw_summary_bar();
    ImGui::Separator();
    draw_filter_bar();
    ImGui::Separator();
    draw_component_table();

    spectra::ui::shell::end_panel();
}

// Theme-aware level colour used for drawing (level_color() is the
// theme-independent fallback used by headless code and tests).
static spectra::ui::Color level_theme_color(DiagLevel l)
{
    const auto& th = spectra::ui::theme();
    switch (l)
    {
        case DiagLevel::OK:
            return th.success;
        case DiagLevel::Warn:
            return th.warning;
        case DiagLevel::Error:
            return th.error;
        case DiagLevel::Stale:
        default:
            return th.text_tertiary;
    }
}

void DiagnosticsPanel::draw_summary_bar()
{
    // Coloured badge: [OK: N] [WARN: N] [ERR: N] [STALE: N]
    const struct
    {
        DiagLevel lvl;
        int       count;
        bool*     show;
    } badges[] = {
        {DiagLevel::OK, model_.count_ok, &show_ok_},
        {DiagLevel::Warn, model_.count_warn, &show_warn_},
        {DiagLevel::Error, model_.count_error, &show_error_},
        {DiagLevel::Stale, model_.count_stale, &show_stale_},
    };

    for (const auto& b : badges)
    {
        const spectra::ui::Color lc = level_theme_color(b.lvl);

        // Filter on: solid badge with inverse text. Off: faint tint, coloured text.
        const ImVec4 col     = spectra::ui::to_imvec4(lc, *b.show ? 1.0f : 0.18f);
        const ImVec4 col_hov = spectra::ui::to_imvec4(lc, *b.show ? 0.85f : 0.30f);
        const ImVec4 txt_col = *b.show ? spectra::ui::to_imvec4(spectra::ui::theme().text_inverse)
                                       : spectra::ui::to_imvec4(lc);

        const std::string buf =
            std::format("{}: {}##badge{}", level_short(b.lvl), b.count, static_cast<int>(b.lvl));

        ImGui::PushStyleColor(ImGuiCol_Button, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col_hov);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
        ImGui::PushStyleColor(ImGuiCol_Text, txt_col);

        if (ImGui::SmallButton(buf.c_str()))
            *b.show = !(*b.show);

        ImGui::PopStyleColor(4);
        ImGui::SameLine(0.0f, 6.0f);
    }

    // Total messages right-aligned.
    const std::string totbuf = std::format("  statuses: {}", model_.total_messages);
    ImGui::TextDisabled("%s", totbuf.c_str());
}

bool DiagnosticsPanel::draw_filter_bar()
{
    const ImGuiStyle& style     = ImGui::GetStyle();
    const float       expand_w  = ImGui::CalcTextSize("Expand All").x + style.FramePadding.x * 2.0f;
    const float       coll_w    = ImGui::CalcTextSize("Collapse").x + style.FramePadding.x * 2.0f;
    const float       buttons_w = expand_w + coll_w + style.ItemSpacing.x * 2.0f;
    const float       input_w   = std::max(80.0f, ImGui::GetContentRegionAvail().x - buttons_w);

    ImGui::SetNextItemWidth(input_w);
    bool changed = ImGui::InputTextWithHint("##diagfilter",
                                            "Filter components...",
                                            filter_buf_,
                                            sizeof(filter_buf_));
    if (changed)
        filter_str_ = filter_buf_;

    ImGui::SameLine();
    if (ImGui::SmallButton("Expand All"))
        show_kv_all_ = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("Collapse"))
        show_kv_all_ = false;

    return changed;
}

void DiagnosticsPanel::draw_component_table()
{
    if (model_.order.empty() && bag_mode_)
    {
        ImGui::TextWrapped("%s",
                           bag_recorded_ ? "No message on /diagnostics up to the playhead."
                                         : "The open bag has no component states: /diagnostics was "
                                           "not recorded.");
        return;
    }
    if (model_.order.empty())
    {
        ImGui::TextWrapped("No message on %s yet. Nodes report their health there, for example "
                           "with diagnostic_updater.",
                           topic_.c_str());
        return;
    }

    // 4 columns: [status badge] [name] [message] [sparkline]
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg
                                      | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;

    const float avail_h = ImGui::GetContentRegionAvail().y;
    if (!ImGui::BeginTable("##diagtable", 4, flags, ImVec2(0.0f, avail_h)))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 60.0f);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("History", ImGuiTableColumnFlags_WidthFixed, 80.0f);
    ImGui::TableHeadersRow();

    auto to_lower = [](std::string s)
    {
        std::transform(s.begin(),
                       s.end(),
                       s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string filter_lower = to_lower(filter_str_);

    auto severity_rank = [](DiagLevel lv) -> int
    {
        switch (lv)
        {
            case DiagLevel::Error:
                return 0;
            case DiagLevel::Stale:
                return 1;
            case DiagLevel::Warn:
                return 2;
            case DiagLevel::OK:
                return 3;
        }
        return 4;
    };

    // Sort active faults (Error, Stale, Warn) above OK while preserving insertion order within
    // ties.
    std::vector<DiagComponent*> visible;
    visible.reserve(model_.order.size());
    for (const auto& name : model_.order)
    {
        auto it = model_.components.find(name);
        if (it == model_.components.end())
            continue;
        DiagComponent& comp = it->second;

        // Level filter.
        switch (comp.level)
        {
            case DiagLevel::OK:
                if (!show_ok_)
                    continue;
                break;
            case DiagLevel::Warn:
                if (!show_warn_)
                    continue;
                break;
            case DiagLevel::Error:
                if (!show_error_)
                    continue;
                break;
            case DiagLevel::Stale:
                if (!show_stale_)
                    continue;
                break;
        }

        // Case-insensitive text filter.
        if (!filter_lower.empty())
        {
            const bool matches = to_lower(name).find(filter_lower) != std::string::npos
                                 || to_lower(comp.message).find(filter_lower) != std::string::npos;
            if (!matches)
                continue;
        }

        visible.push_back(&comp);
    }

    std::stable_sort(visible.begin(),
                     visible.end(),
                     [&](const DiagComponent* a, const DiagComponent* b)
                     { return severity_rank(a->level) < severity_rank(b->level); });

    for (DiagComponent* comp : visible)
        draw_component_row(*comp);
    if (visible.empty())
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("No component matches the filters.");
    }

    ImGui::EndTable();
}

void DiagnosticsPanel::draw_component_row(DiagComponent& comp)
{
    const ImVec4 badge_col = spectra::ui::to_imvec4(level_theme_color(comp.level));

    ImGui::PushID(comp.name.c_str());

    const bool is_expanded = show_kv_all_ || (expanded_component_ == comp.name);

    // ---- Row: level badge ----
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextColored(badge_col, "%-5s", level_short(comp.level));

    // ---- Name column (selectable to expand) ----
    ImGui::TableSetColumnIndex(1);
    const bool clicked =
        ImGui::Selectable(comp.name.c_str(),
                          is_expanded && !show_kv_all_,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
    if (clicked)
    {
        if (expanded_component_ == comp.name)
            expanded_component_.clear();
        else
            expanded_component_ = comp.name;
    }

    // ---- Message column ----
    ImGui::TableSetColumnIndex(2);
    {
        const int64_t now     = now_ns();
        const double  since_s = comp.seconds_since_update(now);
        if (comp.level == DiagLevel::Stale && since_s > 0.5)
        {
            // Show "STALE (Xs)" badge in muted orange before the message.
            const std::string stale_buf = since_s < 60.0
                                              ? std::format("STALE ({:.0f}s)", since_s)
                                              : std::format("STALE ({:.0f}min)", since_s / 60.0);
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  spectra::ui::to_imvec4(spectra::ui::theme().warning));
            ImGui::TextUnformatted(stale_buf.c_str());
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("No update for %.1f seconds", since_s);
            ImGui::SameLine(0.0f, 6.0f);
        }
        ImGui::TextUnformatted(comp.message.c_str());
    }

    // ---- Sparkline column ----
    ImGui::TableSetColumnIndex(3);
    draw_sparkline(comp, 76.0f, 14.0f);

    // ---- Expanded key/value sub-rows ----
    if (is_expanded && !comp.values.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_TableRowBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));

        for (const auto& kv : comp.values)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            // indent indicator
            ImGui::TextDisabled("  ·");

            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("  %s", kv.key.c_str());

            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(kv.value.c_str());
        }

        ImGui::PopStyleColor();
    }

    ImGui::PopID();
}

void DiagnosticsPanel::draw_sparkline(const DiagComponent& comp, float width, float height)
{
    if (comp.history.empty())
    {
        ImGui::Dummy(ImVec2(width, height));
        return;
    }

    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));

    const size_t n    = comp.history.size();
    const float  step = (n > 1) ? (width / static_cast<float>(n - 1)) : width;

    for (size_t i = 0; i < n; ++i)
    {
        const DiagSparkEntry& e = comp.history[i];

        // Map level to Y: OK=bottom, ERROR=top.
        float y_norm = 0.9f;
        switch (e.level)
        {
            case DiagLevel::OK:
                y_norm = 0.9f;
                break;
            case DiagLevel::Warn:
                y_norm = 0.55f;
                break;
            case DiagLevel::Error:
                y_norm = 0.1f;
                break;
            case DiagLevel::Stale:
                y_norm = 0.75f;
                break;
        }

        const float x   = p0.x + static_cast<float>(i) * step;
        const float y   = p0.y + height * y_norm;
        const ImU32 col = spectra::ui::to_imu32(level_theme_color(e.level), 0.78f);

        // Draw line segment to next point.
        if (i + 1 < n)
        {
            const DiagSparkEntry& ne  = comp.history[i + 1];
            float                 nr  = NAN;
            float                 ng  = NAN;
            float                 nb  = NAN;
            float                 na2 = NAN;
            level_color(ne.level, nr, ng, nb, na2);
            float ny_norm = 0.9f;
            switch (ne.level)
            {
                case DiagLevel::OK:
                    ny_norm = 0.9f;
                    break;
                case DiagLevel::Warn:
                    ny_norm = 0.55f;
                    break;
                case DiagLevel::Error:
                    ny_norm = 0.1f;
                    break;
                case DiagLevel::Stale:
                    ny_norm = 0.75f;
                    break;
            }
            const float nx = p0.x + static_cast<float>(i + 1) * step;
            const float ny = p0.y + height * ny_norm;
            dl->AddLine(ImVec2(x, y), ImVec2(nx, ny), col, 1.5f);
        }

        // Draw circle dot.
        dl->AddCircleFilled(ImVec2(x, y), 2.0f, col);
    }
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
