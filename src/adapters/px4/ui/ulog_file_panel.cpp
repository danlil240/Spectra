#include "adapters/px4/ui/ulog_file_panel.hpp"

#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "adapters/px4/ui/control_flow.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #ifdef IMGUI_HAS_DOCK
        #include <imgui_internal.h>
        #include <cmath>
    #endif
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <cfloat>
#include <cstdio>
#include <format>
#include <cstring>
#include <tuple>
#include <utility>

namespace spectra::px4
{

#ifdef SPECTRA_USE_IMGUI
namespace
{
// A list takes the rest of its tab; with little of it left the tab scrolls.
float list_height()
{
    return std::max(ImGui::GetContentRegionAvail().y,
                    ImGui::GetTextLineHeightWithSpacing() * 10.0f);
}
}   // namespace
#endif

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

ULogFilePanel::ULogFilePanel(const ULogReader& reader, const Px4TopicLister& topics)
    : reader_(reader), topics_(&topics)
{
    detach_ctrl_.set_title("ULog File");
    detach_ctrl_.set_detached_size(500.0f, 400.0f);
    detach_ctrl_.set_draw_callback([this]() { draw_content(); });
}

ULogFilePanel::~ULogFilePanel() = default;

// ---------------------------------------------------------------------------
// draw — the panel owns all ImGui rendering; controller is pure state machine
// ---------------------------------------------------------------------------

void ULogFilePanel::draw(bool* p_open)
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

void ULogFilePanel::draw_context_menu()
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::BeginPopupContextWindow("##ULogPanelDetach"))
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

void ULogFilePanel::draw_content()
{
#ifdef SPECTRA_USE_IMGUI
    draw_file_header();
    draw_tabs();
#endif
}

void ULogFilePanel::draw_tabs()
{
#ifdef SPECTRA_USE_IMGUI
    if (reader_.is_open())
    {
        // All tabs side by side also in a narrow panel: with less space around the names.
        const ImGuiStyle& style = ImGui::GetStyle();
        float             room  = ImGui::GetContentRegionAvail().x - 4.0f;
        for (const char* name : {"Topics", "Messages", "Parameters", "Info"})
            room -= ImGui::CalcTextSize(name).x;
        const float gap    = std::min(style.ItemInnerSpacing.x, std::max(1.0f, room / 11.0f));
        const float pad    = std::min(style.FramePadding.x * 0.6f,
                                   std::max(1.0f, std::floor((room - 3.0f * gap) / 8.0f)));
        const auto  spaced = [&](auto begin, const char* name)
        {
            ImGui::PushStyleVarX(ImGuiStyleVar_ItemInnerSpacing, gap);
            ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, pad);
            const bool open = begin(name);
            ImGui::PopStyleVar(2);
            return open;
        };
        if (spaced([](const char* n) { return ImGui::BeginTabBar(n); }, "ULogTabs"))
        {
            const auto begin_tab = [&](const char* name)
            { return spaced([](const char* n) { return ImGui::BeginTabItem(n); }, name); };
            if (begin_tab("Topics"))
            {
                draw_topic_tree();
                ImGui::EndTabItem();
            }
            if (begin_tab("Messages"))
            {
                draw_log_messages();
                ImGui::EndTabItem();
            }
            if (begin_tab("Parameters"))
            {
                draw_params_table();
                ImGui::EndTabItem();
            }
            if (begin_tab("Info"))
            {
                draw_metadata();
                draw_info_table();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    else
    {
        if (!load_error_.empty())
        {
            const ImVec4 error = spectra::ui::to_imvec4(spectra::ui::theme().error);
            ImGui::PushStyleColor(ImGuiCol_Text, error);
            ImGui::TextWrapped("%s", load_error_.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::TextWrapped(
            "No ULog file loaded. Click 'Open...' or drop a .ulg file onto the window.");
    }
#endif
}

// ---------------------------------------------------------------------------
// draw_file_header
// ---------------------------------------------------------------------------

void ULogFilePanel::draw_file_header()
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::Button("Open..."))
    {
        // The shell owns the actual file dialog and load flow.
        if (file_cb_)
            file_cb_("");
    }

    if (reader_.is_open())
    {
        ImGui::SameLine();
        const std::string& full_path = reader_.metadata().path;
        const std::string  base_name = std::filesystem::path(full_path).filename().string();
        ImGui::TextUnformatted(base_name.empty() ? full_path.c_str() : base_name.c_str());
        if (ImGui::IsItemHovered() && !full_path.empty())
            ImGui::SetTooltip("%s", full_path.c_str());
    }

    ImGui::Separator();
#endif
}

// ---------------------------------------------------------------------------
// draw_metadata
// ---------------------------------------------------------------------------

void ULogFilePanel::draw_metadata()
{
#ifdef SPECTRA_USE_IMGUI
    if (!reader_.is_open())
        return;

    auto& meta = reader_.metadata();

    if (meta.damaged())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().warning));
        ImGui::TextWrapped("%s.", meta.damage_summary().c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();
    }

    ImGui::Text("ULog Version: %d", meta.version);
    // The span of the logged data (last minus first timestamp), not the last timestamp.
    const auto span = px4_log_time_span(reader_);
    ImGui::Text("Duration: %.1f sec", span ? span->duration_s() : meta.duration_sec());
    ImGui::Text("Messages: %zu", meta.message_count);
    ImGui::Text("Topics: %zu", reader_.topic_count());
    ImGui::Text("Dropouts: %zu (total %u ms)", meta.dropout_count, meta.total_dropout_ms);
    if (meta.corrupt_bytes > 0)
        ImGui::Text("Corrupt bytes: %llu", static_cast<unsigned long long>(meta.corrupt_bytes));
    if (meta.truncated_bytes > 0)
        ImGui::Text("Unfinished last record: %llu bytes",
                    static_cast<unsigned long long>(meta.truncated_bytes));
    if (!meta.appended_offsets.empty())
        ImGui::Text("Appended sections: %zu", meta.appended_offsets.size());
    ImGui::Text("Start: %.3f s", span ? span->first_s : meta.start_time_sec());
    ImGui::Text("End: %.3f s", span ? span->last_s : meta.end_time_sec());

    // Vehicle info from info messages.
    auto sys_name = reader_.info_string("sys_name");
    auto ver_hw   = reader_.info_string("ver_hw");
    auto ver_sw   = reader_.info_string("ver_sw");

    if (!sys_name.empty())
        ImGui::Text("System: %s", sys_name.c_str());
    if (!ver_hw.empty())
        ImGui::Text("Hardware: %s", ver_hw.c_str());
    if (metadata_of_ != reader_.generation())
    {
        metadata_of_ = reader_.generation();
        release_text_.clear();
        if (const auto release = reader_.info("ver_sw_release"))
            if (const auto* v = std::get_if<uint32_t>(&release->value))
                release_text_ = px4_release_text(*v);
        airframe_text_.clear();
        for (const ULogParameter& p : reader_.parameters())
            if (p.key == "SYS_AUTOSTART" && !p.is_float)
                airframe_text_ = std::to_string(p.value_int);
        utc_start_text_.clear();
        if (const auto utc = utc_at_us(reader_, span ? span->first_s : meta.start_time_sec()))
            utc_start_text_ = utc_text(*utc);
    }
    if (!release_text_.empty())
        ImGui::Text("PX4 release: %s", release_text_.c_str());
    if (!ver_sw.empty())
        ImGui::Text("Software: %s", ver_sw.c_str());
    if (!airframe_text_.empty())
        ImGui::Text("Airframe (SYS_AUTOSTART): %s", airframe_text_.c_str());
    if (!utc_start_text_.empty())
        ImGui::Text("Log start: %s", utc_start_text_.c_str());
#endif
}

// ---------------------------------------------------------------------------
// draw_topic_tree
// ---------------------------------------------------------------------------

const std::vector<ULogFilePanel::TopicRow>& ULogFilePanel::topic_rows(const ULogReader&     reader,
                                                                      const Px4TopicLister& mgr,
                                                                      uint8_t               log_id)
{
    TopicRows& cache = topic_rows_[log_id == 0 ? 0 : 1];
    // Without an open log the manager lists live channels, which come and go.
    const bool reusable = reader.is_open() && cache.mgr == &mgr
                          && cache.generation == reader.generation() && !cache.rows.empty();
    if (reusable)
        return cache.rows;

    cache.mgr        = &mgr;
    cache.generation = reader.generation();
    cache.rows.clear();
    cache.matches.clear();
    for (const auto& key : mgr.available_topics())
    {
        TopicRow row;
        row.key                           = key;
        std::tie(row.topic, row.multi_id) = Px4LogFields::split_topic_key(key);
        size_t count                      = 0;
        double rate                       = 0.0;
        if (const auto* ts = reader.data_for(row.topic, row.multi_id); ts && !ts->rows.empty())
        {
            count = ts->rows.size();
            rate = topic_rate_hz(count, ts->rows[0].timestamp_us, ts->rows[count - 1].timestamp_us);
        }
        row.label   = log_topic_label(key, count, rate);
        row.samples = count;
        row.fields  = mgr.topic_fields(row.topic, row.multi_id);
        cache.rows.push_back(std::move(row));
    }
    return cache.rows;
}

const std::string& ULogFilePanel::field_hover_text(const ULogReader&     reader,
                                                   const Px4TopicLister& mgr,
                                                   uint8_t               log_id,
                                                   const std::string&    topic,
                                                   uint8_t               multi_id,
                                                   const std::string&    path)
{
    std::string key = Px4LogFields::topic_key(topic, multi_id) + "." + path;
    if (field_hover_.generation == reader.generation() && field_hover_.log_id == log_id
        && field_hover_.key == key)
        return field_hover_.text;
    std::vector<double> times;
    std::vector<double> values;
    const std::string   type    = log_field_type(reader, topic, path);
    const auto*         derived = type.empty() ? find_derived_signal(topic, path) : nullptr;
    const std::string   unit    = derived ? derived->unit : "";
    field_hover_.generation     = reader.generation();
    field_hover_.log_id         = log_id;
    field_hover_.key            = std::move(key);
    field_hover_.text           = mgr.field_samples(topic, multi_id, path, times, values)
                                      ? log_field_summary(type, times, values, unit)
                                      : (type.empty() ? std::string("derived") : type);
    if (topic == "vehicle_attitude" && type.empty() && find_derived_signal(topic, path)
        && mgr.field_samples("vehicle_status", 0, "is_vtol_tailsitter", times, values)
        && std::find(values.begin(), values.end(), 1.0) != values.end())
        field_hover_.text += "\nWhile this tailsitter flies as a plane: turned by 90 degrees of"
                             " pitch, as its setpoint is";
    return field_hover_.text;
}

bool ULogFilePanel::draw_log_topics(const ULogReader&     reader,
                                    const Px4TopicLister& mgr,
                                    uint8_t               log_id,
                                    const std::string&    filter)
{
    bool any_shown = false;
#ifdef SPECTRA_USE_IMGUI
    const std::vector<TopicRow>& rows  = topic_rows(reader, mgr, log_id);
    TopicRows&                   cache = topic_rows_[log_id == 0 ? 0 : 1];
    if (cache.matches.size() != rows.size() || cache.filter != filter)
    {
        cache.filter = filter;
        cache.matches.clear();
        for (const TopicRow& row : rows)
            cache.matches.push_back(match_topic(row.key, row.fields, filter));
    }
    for (size_t row_index = 0; row_index < rows.size(); ++row_index)
    {
        const TopicRow& row = rows[row_index];
        // Instances of multi-instance topics are listed as "name[N]".
        const std::string& topic_key = row.key;
        const std::string& topic     = row.topic;
        const uint8_t      multi_id  = row.multi_id;

        const TopicMatch& match = cache.matches[row_index];
        if (!match.shown)
            continue;
        // A topic of an open log with no samples has nothing to plot.
        if (reader.is_open() && row.samples == 0 && !show_empty_topics_)
        {
            ++hidden_empty_topics_;
            continue;
        }
        any_shown = true;

        // The filter found fields inside the topic: open it, so they can be seen.  The nodes
        // opened this way have an id of their own, so they are closed again without the filter.
        ImGui::PushID(match.by_field ? 1 : 0);
        const bool open = ImGui::TreeNodeEx(
            row.label.c_str(),
            match.by_field ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
        // Drag a whole topic onto a plot to add all its fields.
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            Px4FieldDragPayload payload =
                make_field_drag_payload(topic, {}, -1, false, multi_id, log_id);
            payload.source_id = drag_source_id_;
            ImGui::SetDragDropPayload(PX4_FIELD_DRAG_TYPE, &payload, sizeof(payload));
            ImGui::Text("%s (all fields)", topic_key.c_str());
            ImGui::EndDragDropSource();
        }
        if (open)
        {
            // Fields sit one more step in than topics, so the two levels read apart.
            ImGui::Indent(ImGui::GetStyle().IndentSpacing * 0.5f);
            for (const size_t field_index : match.fields)
            {
                const std::string& field = row.fields[field_index];
                // `field` is the full path ("q[2]", "pos.x"): fields are read
                // by path, so no array index is split off.
                const bool clicked =
                    ImGui::Selectable(field.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
                // Enter on the focused row (arrow keys or Tab reach it) adds it like a
                // double-click.
                const bool enter = ImGui::IsItemFocused()
                                   && (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
                                       || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
                auto add = [&](bool new_subplot)
                {
                    if (field_cb_)
                        field_cb_(topic, field, -1, multi_id, log_id, new_subplot);
                };
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal
                                         | ImGuiHoveredFlags_NoSharedDelay))
                {
                    const std::string& info =
                        field_hover_text(reader, mgr, log_id, topic, multi_id, field);
                    ImGui::SetTooltip("%s.%s\n%s\n\n"
                                      "Double-click or Enter: add to the plot you last clicked\n"
                                      "Shift+double-click: new subplot\n"
                                      "Right-click: more ways to add\n"
                                      "Drag: drop on any plot",
                                      topic_key.c_str(),
                                      field.c_str(),
                                      info.c_str());
                }
                if (ImGui::BeginPopupContextItem())   // the row's own id: one menu per field
                {
                    if (ImGui::MenuItem("Add to Selected Plot"))
                        add(false);
                    if (new_subplot_supported_ && ImGui::MenuItem("Add to New Subplot"))
                        add(true);
                    ImGui::Separator();
                    if (ImGui::MenuItem("Copy Name"))
                        ImGui::SetClipboardText((topic_key + "." + field).c_str());
                    ImGui::EndPopup();
                }
                if (enter)
                    add(ImGui::GetIO().KeyShift);
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
                {
                    Px4FieldDragPayload payload =
                        make_field_drag_payload(topic, field, -1, false, multi_id, log_id);
                    payload.source_id = drag_source_id_;
                    ImGui::SetDragDropPayload(PX4_FIELD_DRAG_TYPE, &payload, sizeof(payload));
                    ImGui::Text("%s.%s", topic_key.c_str(), field.c_str());
                    ImGui::EndDragDropSource();
                }
                if (clicked && ImGui::IsMouseDoubleClicked(0))
                    add(ImGui::GetIO().KeyShift);
            }
            ImGui::Unindent(ImGui::GetStyle().IndentSpacing * 0.5f);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
#else
    (void)reader;
    (void)mgr;
    (void)log_id;
    (void)filter;
#endif
    return any_shown;
}

void ULogFilePanel::draw_topic_tree()
{
#ifdef SPECTRA_USE_IMGUI
    if (!external_filter_)
        ImGui::InputTextWithHint("##TopicFilter",
                                 "Filter topics and fields...",
                                 topic_filter_buf_,
                                 sizeof(topic_filter_buf_));

    const char* filter_text = external_filter_ ? external_filter_ : topic_filter_buf_;
    std::string filter(filter_text);
    std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);

    // Shown only when the log has such topics (known after the first frame).
    if (hidden_empty_topics_ > 0 || show_empty_topics_)
    {
        char label[64];
        if (show_empty_topics_)
            std::snprintf(label, sizeof(label), "Show empty topics");
        else
            std::snprintf(label,
                          sizeof(label),
                          "Show empty topics (%zu hidden)",
                          hidden_empty_topics_);
        ImGui::Checkbox(label, &show_empty_topics_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Topics the log declares but never wrote a sample for");
    }
    hidden_empty_topics_ = 0;

    ImGui::BeginChild("TopicTree", ImVec2(0, 0), 1);

    bool any_shown = false;
    if (comparison_reader_ && comparison_mgr_)
    {
        // Two logs: one root per file, named by file name and the tag the comparison
        // log's series carry in legends ("B: roll").
        const std::string primary_label =
            primary_name_.empty() ? std::string("Log A") : "A: " + primary_name_;
        ImGui::PushID(0);
        if (ImGui::TreeNodeEx(primary_label.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            any_shown = draw_log_topics(reader_, *topics_, 0, filter) || any_shown;
            ImGui::TreePop();
        }
        ImGui::PopID();
        const std::string comparison_label =
            comparison_name_.empty() ? std::string("Log B") : "B: " + comparison_name_;
        ImGui::PushID(1);
        if (ImGui::TreeNodeEx(comparison_label.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            any_shown =
                draw_log_topics(*comparison_reader_, *comparison_mgr_, 1, filter) || any_shown;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    else
    {
        any_shown = draw_log_topics(reader_, *topics_, 0, filter);
    }

    if (!any_shown)
    {
        const ImVec4 muted = spectra::ui::to_imvec4(spectra::ui::theme().text_secondary);
        if (topics_->available_topics().empty())
            ImGui::TextColored(muted, "This log contains no topics.");
        else if (filter_text[0] == '\0')
            ImGui::TextColored(muted, "Every topic in this log is empty.");
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Text, muted);
            ImGui::TextWrapped("No topics or fields match \"%s\".", filter_text);
            ImGui::PopStyleColor();
        }
    }

    ImGui::EndChild();
#endif
}

// ---------------------------------------------------------------------------
// draw_info_table
// ---------------------------------------------------------------------------

void ULogFilePanel::draw_info_table()
{
#ifdef SPECTRA_USE_IMGUI
    auto& infos = reader_.info_messages();

    if (ImGui::BeginTable("InfoTable",
                          3,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                              | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, list_height())))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Key");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Value");
        ImGui::TableHeadersRow();

        for (auto& info : infos)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.key.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info.type_str.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(info_value_text(info).c_str());
        }

        ImGui::EndTable();
    }
#endif
}

// ---------------------------------------------------------------------------
// draw_params_table
// ---------------------------------------------------------------------------

bool ULogFilePanel::refresh_param_rows()
{
    const bool        log_changed   = param_rows_generation_ != reader_.generation();
    const ULogReader* other         = comparison_reader_;
    const bool        other_changed = param_rows_other_ != other
                               || (other && param_rows_other_generation_ != other->generation());
    const bool filter_changed = !(param_filter_ == param_filter_applied_);

    if (log_changed || other_changed)
    {
        param_rows_ = build_parameter_rows(
            reader_.parameters(),
            reader_.changed_parameters(),
            [this](const std::string& key) { return reader_.parameter_default(key); },
            other != nullptr,
            other ? std::span<const ULogParameter>(other->parameters())
                  : std::span<const ULogParameter>());
        param_rows_generation_       = reader_.generation();
        param_rows_other_            = other;
        param_rows_other_generation_ = other ? other->generation() : static_cast<uint64_t>(-1);
    }
    param_filter_applied_ = param_filter_;
    return log_changed || other_changed || filter_changed;
}

bool ULogFilePanel::export_shown_parameters(const std::string& path, std::string& error)
{
    if (path.empty())
    {
        error = "no file path given";
        return false;
    }
    const auto& params = reader_.parameters();
    if (param_order_generation_ != reader_.generation()
        || !(param_filter_ == param_filter_applied_))
    {
        // The table was not drawn for this log or these filters: file order, filters applied.
        refresh_param_rows();
        std::vector<size_t> identity(params.size());
        std::iota(identity.begin(), identity.end(), size_t{0});
        param_order_            = filter_parameter_order(param_rows_, identity, param_filter_);
        param_order_generation_ = reader_.generation();
    }
    std::vector<ULogParameter> shown;
    shown.reserve(param_order_.size());
    for (const size_t idx : param_order_)
        if (idx < params.size())
            shown.push_back(params[idx]);

    const std::string text =
        format_qgc_params(shown,
                          std::filesystem::path(reader_.metadata().path).filename().string());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        error = "cannot write '" + path + "'";
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    if (!file)
    {
        error = "write to '" + path + "' failed";
        return false;
    }
    return true;
}

void ULogFilePanel::draw_params_table()
{
#ifdef SPECTRA_USE_IMGUI
    auto&      params     = reader_.parameters();
    const bool has_other  = comparison_reader_ != nullptr;
    bool       rows_dirty = refresh_param_rows();

    const ImVec4 muted = spectra::ui::to_imvec4(spectra::ui::theme().text_secondary);

    // Filters, and the export of the rows they leave.
    const float       em           = ImGui::GetFontSize();
    const char* const export_label = "Export .params...";
    const float       export_width =
        ImGui::CalcTextSize(export_label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(std::clamp(
        ImGui::GetContentRegionAvail().x - export_width - ImGui::GetStyle().ItemSpacing.x,
        6.0f * em,
        20.0f * em));
    if (ImGui::InputTextWithHint("##ParamNameFilter",
                                 "Filter names...",
                                 param_text_buf_,
                                 sizeof(param_text_buf_)))
        param_filter_.text = param_text_buf_;
    next_control(export_label);
    ImGui::BeginDisabled(params.empty());
    const std::string export_to = std::exchange(*param_export_chosen_, {});
    if (!export_to.empty())
        param_export_dir_ = std::filesystem::path(export_to).parent_path().string();
    if (ImGui::Button(export_label))
    {
        const std::string stem = std::filesystem::path(reader_.metadata().path).stem().string();
        spectra::ask_save_path_async("Export parameters",
                                     (stem.empty() ? std::string("parameters") : stem) + ".params",
                                     {"*.params"},
                                     "QGroundControl parameters (*.params)",
                                     param_export_dir_,
                                     [chosen = param_export_chosen_](const std::string& path)
                                     { *chosen = path; });
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Write the parameters listed below to a file QGroundControl can load");
    ImGui::EndDisabled();

    const bool any_default = std::any_of(param_rows_.begin(),
                                         param_rows_.end(),
                                         [](const ParamRow& r) { return r.has_default; });
    ImGui::BeginDisabled(!any_default);
    ImGui::Checkbox("Non-default", &param_filter_.non_default_only);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",
                          any_default ? "Only parameters that differ from their default"
                                      : "This log records no default values.");
    next_control("Changed", true);
    ImGui::Checkbox("Changed", &param_filter_.changed_only);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Only parameters that changed during the log");
    if (has_other)
    {
        next_control("Differences", true);
        ImGui::Checkbox("Differences", &param_filter_.differences_only);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Only parameters with another value in the compared log");
    }
    else
    {
        param_filter_.differences_only = false;
    }
    if (!export_to.empty())
    {
        // Make sure the order matches the filters before writing.
        std::string error;
        param_export_status_ = export_shown_parameters(export_to, error)
                                   ? "Wrote " + std::to_string(param_order_.size())
                                         + " parameters, as they were at the log start, to "
                                         + export_to
                                   : "Export failed: " + error;
    }
    if (!param_export_status_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, muted);
        ImGui::TextWrapped("%s", param_export_status_.c_str());
        ImGui::PopStyleColor();
    }

    // The widgets above may have changed the filters this frame.
    rows_dirty = refresh_param_rows() || rows_dirty;

    // Sorted again only when the filters, the parameters (another file) or the
    // table's headers changed.
    const auto sort_rows = [&]
    {
        std::vector<ULogParameter> all_params;
        all_params.reserve(param_rows_.size());
        for (const auto& r : param_rows_)
            all_params.push_back(r.param);
        param_order_            = filter_parameter_order(param_rows_,
                                              sorted_parameter_indices(all_params, param_sort_),
                                              param_filter_);
        param_order_generation_ = reader_.generation();
    };
    if (rows_dirty || param_order_generation_ != reader_.generation())
        sort_rows();

    // Above the table, which takes the rest of the height.
    std::string count = std::to_string(param_rows_.size()) + " parameters";
    if (param_order_.empty() && !param_rows_.empty())
        count = "No parameter matches the filter.";
    else if (param_order_.size() != param_rows_.size())
        count = "Showing " + std::to_string(param_order_.size()) + " of " + count;
    else if (param_rows_.size() > params.size())
        count += ": " + std::to_string(params.size()) + " here, "
                 + std::to_string(param_rows_.size() - params.size()) + " only in the other log";
    ImGui::PushStyleColor(ImGuiCol_Text, muted);
    ImGui::TextWrapped("%s", count.c_str());
    ImGui::PopStyleColor();

    // No room for a third value next to those compared.
    const bool only_compared =
        has_other && ImGui::GetContentRegionAvail().x < 34.0f * ImGui::GetFontSize();
    const int column_count = has_other ? 6 : 5;
    if (ImGui::BeginTable("ParamsTable",
                          column_count,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                              | ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable
                              | ImGuiTableFlags_Hideable | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, list_height())))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        // Wide enough for any name (16 characters at most).
        ImGui::TableSetupColumn(
            "Name",
            ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_WidthFixed,
            ImGui::CalcTextSize("MPC_MANTHR_MIN_X").x,
            static_cast<ImGuiID>(ParamSortColumn::Name));
        // The values get the width: the type is in the tooltip of the name (a
        // right click on the header shows its column), and a column without a
        // single value is left out.
        const auto when = [](bool any)
        { return ImGuiTableColumnFlags_NoSort | (any ? 0 : ImGuiTableColumnFlags_Disabled); };
        const bool any_change = std::any_of(param_rows_.begin(),
                                            param_rows_.end(),
                                            [](const ParamRow& r) { return r.changed; });
        ImGui::TableSetupColumn("Type",
                                ImGuiTableColumnFlags_DefaultHide,
                                0.0f,
                                static_cast<ImGuiID>(ParamSortColumn::Type));
        ImGui::TableSetupColumn("Value", 0, 0.0f, static_cast<ImGuiID>(ParamSortColumn::Value));
        ImGui::TableSetupColumn("Default", when(any_default && !only_compared));
        ImGui::TableSetupColumn("Changed in flight", when(any_change));
        if (has_other)
        {
            const std::string other_label =
                comparison_name_.empty() ? std::string("Other log") : comparison_name_;
            ImGui::TableSetupColumn(other_label.c_str(), ImGuiTableColumnFlags_NoSort);
        }
        ImGui::TableHeadersRow();

        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (specs && specs->SpecsDirty)
        {
            param_sort_.clear();
            for (int i = 0; i < specs->SpecsCount; ++i)
            {
                const ImGuiTableColumnSortSpecs& s = specs->Specs[i];
                param_sort_.push_back({static_cast<ParamSortColumn>(s.ColumnUserID),
                                       s.SortDirection != ImGuiSortDirection_Descending});
            }
            sort_rows();
            specs->SpecsDirty = false;
        }

        const ImVec4 accent   = spectra::ui::to_imvec4(spectra::ui::theme().accent);
        const ImVec4 warn     = spectra::ui::to_imvec4(spectra::ui::theme().warning);
        const auto   draw_row = [&](size_t idx)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (idx >= param_rows_.size())
                return;
            const auto& row   = param_rows_[idx];
            const auto& param = row.param;
            ImGui::TextUnformatted(param.key.c_str());
            ImGui::SetItemTooltip("%s", parameter_type_name(param));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(parameter_type_name(param));
            ImGui::TableNextColumn();
            if (row.missing_in_primary)
            {
                ImGui::TextColored(warn, "missing");
            }
            else
            {
                const std::string value_text =
                    parameter_value_text(parameter_numeric_value(param), param.is_float);
                if (row.non_default)
                    ImGui::TextColored(accent, "%s", value_text.c_str());
                else
                    ImGui::TextUnformatted(value_text.c_str());
            }
            ImGui::TableNextColumn();
            if (row.has_default)
                ImGui::TextUnformatted(
                    parameter_value_text(row.default_value, param.is_float).c_str());
            else
                ImGui::TextColored(muted, "-");
            ImGui::TableNextColumn();
            if (row.changed)
                ImGui::TextColored(
                    warn,
                    "%s",
                    parameter_change_text(row, time_offset_s_, time_of_day_).c_str());
            if (has_other)
            {
                ImGui::TableNextColumn();
                if (!row.has_other)
                    ImGui::TextColored(warn, "missing");
                else if (row.differs_from_other)
                    ImGui::TextColored(
                        warn,
                        "%s",
                        parameter_value_text(row.other_value, param.is_float).c_str());
                else
                    ImGui::TextColored(
                        muted,
                        "%s",
                        parameter_value_text(row.other_value, param.is_float).c_str());
            }
        };
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(param_order_.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                draw_row(param_order_[static_cast<size_t>(i)]);

        ImGui::EndTable();
    }
#endif
}

// ---------------------------------------------------------------------------
// draw_log_messages
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI
namespace
{
ImVec4 tone_color(const ULogLogMessage& log)
{
    const auto& theme = spectra::ui::theme();
    switch (log_severity_tone(log.log_level))
    {
        case LogSeverityTone::Error:
            return spectra::ui::to_imvec4(theme.error);
        case LogSeverityTone::Warning:
            return spectra::ui::to_imvec4(theme.warning);
        case LogSeverityTone::Muted:
            return spectra::ui::to_imvec4(theme.text_secondary);
        case LogSeverityTone::Normal:
            break;
    }
    return spectra::ui::to_imvec4(theme.text_primary);
}
}   // namespace
#endif

std::string ULogFilePanel::message_time_text(const ULogLogMessage& log) const
{
    const double t = static_cast<double>(log.timestamp_us) * 1e-6 - time_offset_s_;
    return time_of_day_ ? plot_time_text(t, true) : std::format("{:.3f}", t);
}

// Tooltip and context menu of the message row drawn last.
void ULogFilePanel::draw_message_actions(const ULogLogMessage& log, const char* tooltip)
{
#ifdef SPECTRA_USE_IMGUI
    const bool seeks = log.timestamp_us > 0 && seek_cb_;
    if ((tooltip || seeks) && ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(30.0f * ImGui::GetFontSize());
        if (tooltip)
            ImGui::TextUnformatted(tooltip);
        if (seeks)
            ImGui::TextDisabled(
                "Click: mark on the plots · Double-click: zoom to it · Right-click: copy");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (ImGui::BeginPopupContextItem())
    {
        if (ImGui::MenuItem("Copy Message"))
            ImGui::SetClipboardText(log.message.c_str());
        if (seeks && ImGui::MenuItem("Seek Plots Here"))
            seek_cb_(static_cast<double>(log.timestamp_us) * 1e-6, false);
        if (seeks && ImGui::MenuItem("Zoom Plots Here"))
            seek_cb_(static_cast<double>(log.timestamp_us) * 1e-6, true);
        ImGui::EndPopup();
    }
#else
    (void)log;
    (void)tooltip;
#endif
}

// Time, level and module on one line, the whole text wrapped below it.
void ULogFilePanel::draw_wrapped_messages()
{
#ifdef SPECTRA_USE_IMGUI
    const auto&       logs  = messages().lines;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       font  = ImGui::GetFontSize();
    const float       line  = ImGui::GetTextLineHeight();
    if (ImGui::BeginChild("##LogList", ImVec2(0.0f, list_height()), ImGuiChildFlags_Borders))
    {
        const float width = ImGui::GetContentRegionAvail().x - font;   // right of the dots
        if (log_row_ends_.size() != log_rows_.size() || log_row_ends_for_ != std::pair(width, font))
        {
            log_row_ends_for_ = {width, font};
            log_row_ends_.clear();
            float end = 0.0f;
            for (const size_t row : log_rows_)
            {
                const std::string_view text = split_log_module(logs[row].message).second;
                const char* const      last = text.data() + text.size();
                end += line + ImGui::CalcTextSize(text.data(), last, false, std::max(width, 1.0f)).y
                       + 2.0f * style.ItemSpacing.y;
                log_row_ends_.push_back(end);
            }
        }

        // Only the rows in view, and the ones next to them for the arrow keys.
        const ImVec2 start = ImGui::GetCursorPos();
        const float  top   = ImGui::GetScrollY() - start.y;
        const auto   first = std::upper_bound(log_row_ends_.begin(), log_row_ends_.end(), top);
        size_t       i     = static_cast<size_t>(first - log_row_ends_.begin());
        i -= i > 0 ? 1 : 0;
        for (bool below = false; i < log_rows_.size() && !below; ++i)
        {
            const ULogLogMessage& log = logs[log_rows_[i]];
            const float           y   = i > 0 ? log_row_ends_[i - 1] : 0.0f;
            below                     = y > top + ImGui::GetWindowHeight();
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetCursorPos(ImVec2(start.x, start.y + y));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##message",
                                  false,
                                  ImGuiSelectableFlags_AllowDoubleClick,
                                  ImVec2(0.0f, log_row_ends_[i] - y - style.ItemSpacing.y))
                && log.timestamp_us > 0 && seek_cb_)
                seek_cb_(static_cast<double>(log.timestamp_us) * 1e-6,
                         ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
            draw_message_actions(log, nullptr);

            const ImVec4 tone = tone_color(log);
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(at.x + font * 0.35f, at.y + line * 0.5f),
                font * 0.25f,
                ImGui::GetColorU32(tone));
            ImGui::SetCursorPos(ImVec2(start.x + font, start.y + y));
            ImGui::TextDisabled("%s", message_time_text(log).c_str());
            ImGui::SameLine();
            ImGui::TextColored(tone, "%s", log.level_name());
            const auto [module, text] = split_log_module(log.message);
            if (!module.empty())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("%.*s", static_cast<int>(module.size()), module.data());
            }
            ImGui::SetCursorPos(ImVec2(start.x + font, start.y + y + line));
            ImGui::PushTextWrapPos(start.x + font + width);
            ImGui::TextUnformatted(text.data(), text.data() + text.size());
            ImGui::PopTextWrapPos();
            ImGui::PopID();
        }
        ImGui::SetCursorPos(
            ImVec2(start.x, start.y + (log_row_ends_.empty() ? 0.0f : log_row_ends_.back())));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
    ImGui::EndChild();
#endif
}

const Px4Messages& ULogFilePanel::messages()
{
    if (messages_of_ != reader_.generation())
    {
        messages_of_ = reader_.generation();
        messages_    = px4_messages(reader_);
    }
    return messages_;
}

void ULogFilePanel::draw_log_messages()
{
#ifdef SPECTRA_USE_IMGUI
    const auto&  logs  = messages().lines;
    const auto&  theme = spectra::ui::theme();
    const ImVec4 muted = spectra::ui::to_imvec4(theme.text_secondary);

    ImGui::SetNextItemWidth(12.0f * ImGui::GetFontSize());
    int severity = static_cast<int>(log_severity_);
    if (ImGui::Combo("##LogSeverity",
                     &severity,
                     "All messages\0Info and worse\0Warnings and worse\0Errors only\0"))
        log_severity_ = static_cast<LogSeverityFilter>(severity);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##LogText",
                             "Filter messages...",
                             log_text_buf_,
                             sizeof(log_text_buf_));

    if (log_rows_generation_ != reader_.generation() || log_rows_total_ != logs.size()
        || log_rows_severity_ != log_severity_ || log_rows_text_ != log_text_buf_)
    {
        log_rows_generation_ = reader_.generation();
        log_rows_total_      = logs.size();
        log_rows_severity_   = log_severity_;
        log_rows_text_       = log_text_buf_;
        log_rows_            = visible_log_messages(logs, log_severity_, log_rows_text_);
        log_row_ends_.clear();
    }
    if (!messages_.problem.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(theme.warning));
        ImGui::TextWrapped("%s", messages_.problem.c_str());
        ImGui::PopStyleColor();
    }
    if (log_rows_.size() != logs.size())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, muted);
        ImGui::Text("Showing %zu of %zu messages", log_rows_.size(), logs.size());
        ImGui::PopStyleColor();
    }

    // About 500 px: next to the time and the level, little is left of the text.
    if (ImGui::GetContentRegionAvail().x < 34.0f * ImGui::GetFontSize())
    {
        draw_wrapped_messages();
        return;
    }
    if (ImGui::BeginTable(
            "LogTable",
            3,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(time_of_day_ ? "Time (UTC)" : "Time (s)",
                                ImGuiTableColumnFlags_WidthFixed,
                                ImGui::CalcTextSize("00:00:00.000").x + 4.0f);
        ImGui::TableSetupColumn("Level",
                                ImGuiTableColumnFlags_WidthFixed,
                                4.5f * ImGui::GetFontSize());
        ImGui::TableSetupColumn("Message");
        ImGui::TableHeadersRow();

        const auto draw_row = [&](size_t row)
        {
            const auto& log = logs[row];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const std::string label = message_time_text(log) + "##log" + std::to_string(row);
            // A row with a timestamp seeks the plots when clicked.
            if (ImGui::Selectable(
                    label.c_str(),
                    false,
                    ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)
                && log.timestamp_us > 0 && seek_cb_)
                seek_cb_(static_cast<double>(log.timestamp_us) * 1e-6,
                         ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
            draw_message_actions(log, log.message.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, tone_color(log));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(log.level_name());
            ImGui::TableNextColumn();
            // One line, so that all rows are as high as each other; the tooltip has all of it.
            // The module that wrote it follows, as its name would take all of a narrow column.
            const auto [module, text] = split_log_module(log.message);
            const std::string_view line =
                text.substr(0, text.find_last_not_of(" \t\r\n", text.find_first_of("\r\n")) + 1);
            ImGui::TextUnformatted(line.data(), line.data() + line.size());
            ImGui::PopStyleColor();
            if (!module.empty())
            {
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Text, muted);
                ImGui::TextUnformatted(module.data(), module.data() + module.size());
                ImGui::PopStyleColor();
            }
        };
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(log_rows_.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                draw_row(log_rows_[static_cast<size_t>(i)]);

        ImGui::EndTable();
    }
#endif
}

}   // namespace spectra::px4
