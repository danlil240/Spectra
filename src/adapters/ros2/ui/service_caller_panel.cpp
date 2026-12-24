#include "service_caller_panel.hpp"

#include "ui/floating_window_placement.hpp"
#include "ui/toolbar_wrap.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <iomanip>
#include <ranges>
#include <sstream>

#include "service_message_codec.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

ServiceCallerPanel::ServiceCallerPanel(ServiceCaller* caller) : caller_(caller) {}

// ---------------------------------------------------------------------------
// select_service
// ---------------------------------------------------------------------------

void ServiceCallerPanel::select_service(const std::string& name)
{
    if (name == selected_service_)
        return;
    selected_service_ = name;
    form_error_.clear();
    reload_request_form();
}

// ---------------------------------------------------------------------------
// reload_request_form
// ---------------------------------------------------------------------------

void ServiceCallerPanel::reload_request_form()
{
    request_fields_.clear();
    if (!caller_ || selected_service_.empty())
        return;

    // Ensure schema is loaded.
    caller_->load_schema(selected_service_);

    auto entry = caller_->find_service(selected_service_);
    if (!entry || !entry->schema_ok || !entry->request_schema)
        return;

    request_fields_ = ServiceCaller::fields_from_schema(*entry->request_schema);
}

// ---------------------------------------------------------------------------
// populate_from_record
// ---------------------------------------------------------------------------

void ServiceCallerPanel::populate_from_record(const CallRecord& rec)
{
    // Re-populate request fields with the values from a history entry.
    if (!request_fields_.empty())
        ServiceCaller::json_to_fields(rec.request_json, request_fields_);
}

// ---------------------------------------------------------------------------
// call_selected / format_record_detail
// ---------------------------------------------------------------------------

CallHandle ServiceCallerPanel::call_selected()
{
    form_error_.clear();
    if (!caller_ || selected_service_.empty())
    {
        form_error_ = "No service selected";
        return INVALID_CALL_HANDLE;
    }
    const CallHandle h = caller_->call(selected_service_, build_request_json(), timeout_s_);
    if (h == INVALID_CALL_HANDLE)
        form_error_ = "Could not start the call (no ROS node)";
    else
        last_call_handle_ = h;
    return h;
}

std::string ServiceCallerPanel::format_record_detail(const CallRecord& rec)
{
    const CallState s = rec.state.load(std::memory_order_acquire);
    std::string     out;
    out += rec.service_name;
    if (!rec.service_type.empty())
        out += "  [" + rec.service_type + "]";
    out += "\n";
    out += std::string("State: ") + call_state_name(s);
    if (s != CallState::Pending)
        out += "   Duration: " + format_latency(rec.latency_ms);
    out += "\n\nRequest:\n"
           + msg_codec::pretty_json(rec.request_json.empty() ? "{}" : rec.request_json);
    if (s == CallState::Pending)
        return out + "\n\nWaiting for a response...";
    if (s == CallState::Done)
        out += "\n\nResponse:\n"
               + msg_codec::pretty_json(rec.response_json.empty() ? "{}" : rec.response_json);
    else
        out += "\n\nError:\n"
               + (rec.error_message.empty() ? std::string("(no message)") : rec.error_message);
    return out;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

const char* ServiceCallerPanel::state_badge(CallState s)
{
    switch (s)
    {
        case CallState::Pending:
            return "[...]";
        case CallState::Done:
            return "[OK]";
        case CallState::TimedOut:
            return "[TIMEOUT]";
        case CallState::Error:
            return "[ERROR]";
    }
    return "[?]";
}

void ServiceCallerPanel::push_state_color(CallState s)
{
#ifdef SPECTRA_USE_IMGUI
    switch (s)
    {
        case CallState::Pending:
            ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().info));
            break;
        case CallState::Done:
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  spectra::ui::to_imvec4(spectra::ui::theme().success));
            break;
        case CallState::TimedOut:
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  spectra::ui::to_imvec4(spectra::ui::theme().warning));
            break;
        case CallState::Error:
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  spectra::ui::to_imvec4(spectra::ui::theme().error));
            break;
    }
#else
    (void)s;
#endif
}

void ServiceCallerPanel::pop_state_color()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::PopStyleColor();
#endif
}

std::string ServiceCallerPanel::format_latency(double ms)
{
    if (ms <= 0.0)
        return "—";
    std::ostringstream oss;
    if (ms >= 1000.0)
        oss << static_cast<int>(ms / 1000.0) << "." << static_cast<int>(ms / 100.0) % 10 << " s";
    else
        oss << static_cast<int>(ms) << " ms";
    return oss.str();
}

// ---------------------------------------------------------------------------
// draw
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw(bool* p_open)
{
#ifndef SPECTRA_USE_IMGUI
    (void)p_open;
    return;
#else
    // The list follows discovery, also for services that start later.
    const TopicDiscovery* discovery  = caller_ ? caller_->discovery() : nullptr;
    const uint64_t        generation = discovery ? discovery->generation() : 0;
    if (caller_ && (refresh_requested_ || generation != seen_generation_))
    {
        seen_generation_ = generation;
        caller_->refresh_services();
        services_snap_ = caller_->services();
        std::ranges::sort(services_snap_, {}, &ServiceEntry::name);
        refresh_requested_ = false;
    }

    // Refresh history snapshot every frame.
    if (caller_)
        history_snap_ = caller_->history();

    ImGuiWindowFlags flags       = ImGuiWindowFlags_None;
    const bool       window_open = ImGui::Begin(title_.c_str(), p_open, flags);
    place_new_floating_window(ImVec2(960.0f, 640.0f));
    if (!window_open)
    {
        ImGui::End();
        return;
    }

    // Toolbar row: refresh button + filter.
    if (ImGui::Button("Refresh"))
        refresh_requested_ = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::InputTextWithHint("##svc_filter",
                                 "Filter by name or type",
                                 filter_buf_,
                                 sizeof(filter_buf_)))
        filter_str_ = filter_buf_;
    const size_t own_hidden =
        show_own_services_
            ? 0
            : static_cast<size_t>(std::ranges::count_if(
                  services_snap_,
                  [this](const ServiceEntry& e) { return is_node_service(e.name, own_node_); }));
    const std::string count = own_hidden > 0 ? std::format("({} services, {} own hidden)",
                                                           services_snap_.size() - own_hidden,
                                                           own_hidden)
                                             : std::format("({} services)", services_snap_.size());
    same_line_if_fits(ImGui::CalcTextSize(count.c_str()).x);
    ImGui::TextDisabled("%s", count.c_str());
    if (!own_node_.empty())
    {
        same_line_if_fits(checkbox_width("Own"));
        ImGui::Checkbox("Own##svc_own", &show_own_services_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Also list the services of Spectra's own node (%s)",
                              own_node_.c_str());
    }
    ImGui::Separator();

    // Three-pane layout using columns.
    const float total_w = ImGui::GetContentRegionAvail().x;
    const float list_w  = total_w * list_ratio_;
    const float form_w  = total_w * form_ratio_;
    // history gets the rest minus two thin splitter gaps (4px each).
    const float hist_w  = total_w - list_w - form_w - 8.0f;
    const float avail_h = ImGui::GetContentRegionAvail().y;

    // --- Left pane: service list ---
    ImGui::BeginChild("##svc_list_pane", ImVec2(list_w, avail_h), 1);
    draw_service_list(list_w);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 4.0f);

    // --- Middle pane: request form ---
    ImGui::BeginChild("##svc_form_pane", ImVec2(form_w, avail_h), 1);
    draw_request_form(form_w);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 4.0f);

    // --- Right pane: history ---
    ImGui::BeginChild("##svc_hist_pane", ImVec2(hist_w, avail_h), 1);
    draw_history_pane();
    ImGui::EndChild();

    ImGui::End();
#endif
}

// ---------------------------------------------------------------------------
// draw_service_list
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw_service_list(float /*pane_width*/)
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::TextDisabled("Services");
    ImGui::Separator();

    // Filter (case-insensitive).
    auto to_lower = [](std::string s)
    {
        std::transform(s.begin(),
                       s.end(),
                       s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string filter_lower = to_lower(filter_str_);

    size_t shown = 0;
    for (auto& entry : services_snap_)
    {
        if (!show_own_services_ && is_node_service(entry.name, own_node_))
            continue;
        if (!filter_lower.empty())
        {
            if (to_lower(entry.name).find(filter_lower) == std::string::npos
                && to_lower(entry.type).find(filter_lower) == std::string::npos)
                continue;
        }

        const bool is_selected = (entry.name == selected_service_);

        // Selectable spanning full width.
        std::string label = entry.name + "##svc_" + entry.name;
        if (ImGui::Selectable(label.c_str(), is_selected, ImGuiSelectableFlags_SpanAllColumns))
        {
            select_service(entry.name);
        }

        // The pane is often narrower than the name.
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n%s", entry.name.c_str(), entry.type.c_str());
        ++shown;
    }
    if (shown == 0)
        ImGui::TextWrapped(filter_lower.empty() ? "No other node offers a service."
                                                : "No service matches the filter.");
#endif
}

bool ServiceCallerPanel::is_node_service(const std::string& service, const std::string& node_fqn)
{
    return !node_fqn.empty() && service.size() > node_fqn.size() + 1
           && service.compare(0, node_fqn.size(), node_fqn) == 0 && service[node_fqn.size()] == '/';
}

// ---------------------------------------------------------------------------
// draw_request_form
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw_request_form(float /*pane_width*/)
{
#ifdef SPECTRA_USE_IMGUI
    if (selected_service_.empty())
    {
        ImGui::TextDisabled("Select a service to call");
        return;
    }

    // Header: service name + type.
    ImGui::TextUnformatted(selected_service_.c_str());
    auto entry = caller_ ? caller_->find_service(selected_service_) : std::nullopt;
    if (entry && !entry->type.empty())
    {
        ImGui::SameLine();
        ImGui::TextDisabled("  %s", entry->type.c_str());
    }
    ImGui::Separator();

    // Schema status.
    if (!entry)
    {
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                           "Service not in discovery list");
        ImGui::Separator();
    }
    else if (!entry->schema_loaded)
    {
        ImGui::TextDisabled("Loading schema…");
        // Trigger async load.
        if (caller_)
            caller_->load_schema(selected_service_);
        ImGui::Separator();
    }
    else if (!entry->schema_ok)
    {
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "Schema unavailable");
        ImGui::Separator();
    }
    else
    {
        // Request fields.
        if (request_fields_.empty())
            reload_request_form();

        ImGui::TextDisabled("Request fields:");
        ImGui::Spacing();

        for (int i = 0; i < static_cast<int>(request_fields_.size()); ++i)
            draw_field_row(request_fields_[i], i);

        ImGui::Spacing();
        ImGui::Separator();
    }

    // Timeout slider.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Timeout");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderFloat("##timeout", &timeout_s_, 0.1f, 60.0f, "%.1f s");
    ImGui::SameLine();

    // Call button: needs a node, a generic client in this ROS 2 distro and a loaded
    // request schema.
    const bool can_call =
        caller_ && ServiceCaller::generic_calls_supported() && entry && entry->schema_ok;
    if (!can_call)
        ImGui::BeginDisabled();
    const bool call_clicked = ImGui::Button("Call Service", ImVec2(-1.0f, 0.0f));
    if (!can_call)
        ImGui::EndDisabled();
    if (!can_call && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip(
            "%s",
            ServiceCaller::generic_calls_supported()
                ? "Select a service whose request schema loaded"
                : "Service calls need ROS 2 Jazzy or later (not available on Humble)");
    }
    if (call_clicked)
        call_selected();

    if (!form_error_.empty())
    {
        ImGui::Spacing();
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "%s",
                           form_error_.c_str());
    }

    // Show latest call status inline.
    if (last_call_handle_ != INVALID_CALL_HANDLE && caller_)
    {
        const CallRecord* rec = caller_->record(last_call_handle_);
        if (rec)
        {
            ImGui::Spacing();
            ImGui::TextUnformatted("Last call: ");
            ImGui::SameLine();
            auto s = rec->state.load(std::memory_order_acquire);
            push_state_color(s);
            ImGui::TextUnformatted(state_badge(s));
            pop_state_color();
            if (s == CallState::Done)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("  %s", format_latency(rec->latency_ms).c_str());
            }
            else if (s == CallState::Error || s == CallState::TimedOut)
            {
                ImGui::SameLine();
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                                   "  %s",
                                   rec->error_message.c_str());
            }
        }
    }
#endif
}

// ---------------------------------------------------------------------------
// draw_field_row
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw_field_row(ServiceFieldValue& fv, int idx)
{
#ifdef SPECTRA_USE_IMGUI
    // Indent for nested fields.
    if (fv.depth > 0)
        ImGui::Indent(static_cast<float>(fv.depth) * 16.0f);

    // Struct head: just a label.
    if (fv.is_struct_head())
    {
        ImGui::TextDisabled("%s:", fv.display_name.c_str());
        if (fv.depth > 0)
            ImGui::Unindent(static_cast<float>(fv.depth) * 16.0f);
        return;
    }

    // Label column (fixed width).
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(fv.display_name.c_str());
    ImGui::SameLine(140.0f);

    std::string widget_id = "##field_" + std::to_string(idx);
    ImGui::SetNextItemWidth(-1.0f);

    if (fv.is_bool())
    {
        bool bval = (fv.value_str == "true");
        if (ImGui::Checkbox(widget_id.c_str(), &bval))
            fv.value_str = bval ? "true" : "false";
    }
    else if (fv.is_array)
    {
        char buf[1024]{};
        std::strncpy(buf, fv.value_str.c_str(), sizeof(buf) - 1);
        const char* hint =
            fv.type == FieldType::Message ? "list: {\"field\": value}, ..." : "list: a, b, ...";
        if (ImGui::InputTextWithHint(widget_id.c_str(), hint, buf, sizeof(buf)))
            fv.value_str = buf;
    }
    else if (fv.type == FieldType::String || fv.type == FieldType::WString)
    {
        char buf[256]{};
        std::strncpy(buf, fv.value_str.c_str(), sizeof(buf) - 1);
        if (ImGui::InputText(widget_id.c_str(), buf, sizeof(buf)))
            fv.value_str = buf;
    }
    else if (fv.type == FieldType::Int8 || fv.type == FieldType::Int16
             || fv.type == FieldType::Int32 || fv.type == FieldType::Int64)
    {
        int64_t ival = 0;
        try
        {
            ival = std::stoll(fv.value_str);
        }
        catch (...)
        {
        }
        const int64_t step = 1;
        if (ImGui::InputScalar(widget_id.c_str(), ImGuiDataType_S64, &ival, &step))
        {
            if (fv.type == FieldType::Int8)
                ival = std::clamp<int64_t>(ival, INT8_MIN, INT8_MAX);
            else if (fv.type == FieldType::Int16)
                ival = std::clamp<int64_t>(ival, INT16_MIN, INT16_MAX);
            else if (fv.type == FieldType::Int32)
                ival = std::clamp<int64_t>(ival, INT32_MIN, INT32_MAX);
            fv.value_str = std::to_string(ival);
        }
    }
    else if (fv.type == FieldType::Uint8 || fv.type == FieldType::Uint16
             || fv.type == FieldType::Uint32 || fv.type == FieldType::Uint64
             || fv.type == FieldType::Byte || fv.type == FieldType::Char)
    {
        uint64_t uval = 0;
        try
        {
            uval = std::stoull(fv.value_str);
        }
        catch (...)
        {
        }
        const uint64_t step = 1;
        if (ImGui::InputScalar(widget_id.c_str(), ImGuiDataType_U64, &uval, &step))
        {
            if (fv.type == FieldType::Uint8 || fv.type == FieldType::Byte
                || fv.type == FieldType::Char)
                uval = std::min<uint64_t>(uval, UINT8_MAX);
            else if (fv.type == FieldType::Uint16)
                uval = std::min<uint64_t>(uval, UINT16_MAX);
            else if (fv.type == FieldType::Uint32)
                uval = std::min<uint64_t>(uval, UINT32_MAX);
            fv.value_str = std::to_string(uval);
        }
    }
    else if (fv.type == FieldType::Float64)
    {
        double dval = 0.0;
        try
        {
            dval = std::stod(fv.value_str);
        }
        catch (...)
        {
        }
        if (ImGui::DragScalar(widget_id.c_str(),
                              ImGuiDataType_Double,
                              &dval,
                              0.01f,
                              nullptr,
                              nullptr,
                              "%.12g",
                              ImGuiSliderFlags_NoRoundToFormat))
        {
            std::ostringstream oss;
            oss << std::setprecision(15) << dval;
            fv.value_str = oss.str();
        }
    }
    else
    {
        // Float32 fallback.
        float fval = 0.0f;
        try
        {
            fval = std::stof(fv.value_str);
        }
        catch (...)
        {
        }
        if (ImGui::DragFloat(widget_id.c_str(), &fval, 0.01f, 0.0f, 0.0f, "%.7g"))
        {
            std::ostringstream oss;
            oss << std::setprecision(9) << fval;
            fv.value_str = oss.str();
        }
    }

    if (fv.depth > 0)
        ImGui::Unindent(static_cast<float>(fv.depth) * 16.0f);
#else
    (void)fv;
    (void)idx;
#endif
}

// ---------------------------------------------------------------------------
// draw_history_pane
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw_history_pane()
{
#ifdef SPECTRA_USE_IMGUI
    // Header + controls.
    ImGui::TextDisabled("History (%zu)", history_snap_.size());
    ImGui::SameLine();

    if (ImGui::SmallButton("Clear") && caller_)
    {
        caller_->clear_history();
        history_snap_.clear();
        selected_history_ = INVALID_CALL_HANDLE;
        response_json_preview_.clear();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy JSON") && caller_)
    {
        std::string json = caller_->history_to_json();
        ImGui::SetClipboardText(json.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Import") && caller_)
    {
        const char* clip = ImGui::GetClipboardText();
        if (clip)
            caller_->history_from_json(clip);
    }
    ImGui::Separator();

    // Upper half: call log table.
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float table_h = selected_history_ != INVALID_CALL_HANDLE ? avail_h * 0.55f : avail_h;

    if (ImGui::BeginTable("##hist_table",
                          4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY
                              | ImGuiTableFlags_SizingFixedFit,
                          ImVec2(-1.0f, table_h)))
    {
        // Fixed columns as wide as their header (or widest value), so "Service" keeps the
        // rest of the narrow history pane.
        const auto fit = [](const char* widest)
        { return ImGui::CalcTextSize(widest).x + 2.0f * ImGui::GetStyle().CellPadding.x; };
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, fit("[TIMEOUT]"));
        ImGui::TableSetupColumn("Service", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Latency", ImGuiTableColumnFlags_WidthFixed, fit("Latency"));
        ImGui::TableSetupColumn("Replay", ImGuiTableColumnFlags_WidthFixed, fit("Replay"));
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        // Iterate newest-first.
        for (auto& it : std::ranges::reverse_view(history_snap_))
        {
            const CallRecord& rec      = *it;
            bool              selected = (rec.id == selected_history_);
            draw_history_entry(rec, selected);
        }

        ImGui::EndTable();
    }

    // Lower half: request, response or error, and duration of the selected entry.
    // Rebuilt every frame so a pending call shows its result as soon as it lands.
    response_json_preview_.clear();
    if (selected_history_ != INVALID_CALL_HANDLE)
    {
        for (const auto& rp : history_snap_)
            if (rp->id == selected_history_)
            {
                response_json_preview_ = format_record_detail(*rp);
                break;
            }
    }
    if (!response_json_preview_.empty())
    {
        ImGui::Separator();
        ImGui::BeginChild("##json_view",
                          ImVec2(-1.0f, 0.0f),
                          0,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(response_json_preview_.c_str());
        ImGui::EndChild();
    }
#endif
}

// ---------------------------------------------------------------------------
// draw_history_entry
// ---------------------------------------------------------------------------

void ServiceCallerPanel::draw_history_entry(const CallRecord& rec, bool selected)
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::PushID(static_cast<int>(rec.id));
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    auto s = rec.state.load(std::memory_order_acquire);
    push_state_color(s);

    bool clicked =
        ImGui::Selectable(state_badge(s),
                          selected,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(0.0f, 0.0f));

    pop_state_color();

    if (clicked)
    {
        // Toggle; the detail text is built in draw_history_pane().
        selected_history_ = (selected_history_ == rec.id) ? INVALID_CALL_HANDLE : rec.id;
    }

    // Tooltip: full request JSON.
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Request: %s", rec.request_json.c_str());

    ImGui::TableSetColumnIndex(1);
    ImGui::TextUnformatted(rec.service_name.c_str());

    ImGui::TableSetColumnIndex(2);
    ImGui::TextUnformatted(s == CallState::Pending ? "..."
                                                   : format_latency(rec.latency_ms).c_str());

    ImGui::TableSetColumnIndex(3);
    std::string replay_id = "Re##" + std::to_string(rec.id);
    if (ImGui::SmallButton(replay_id.c_str()))
    {
        // Re-select service + populate form.
        select_service(rec.service_name);
        populate_from_record(rec);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Re-populate form from this call");
    ImGui::PopID();
#else
    (void)rec;
    (void)selected;
#endif
}

}   // namespace spectra::adapters::ros2
