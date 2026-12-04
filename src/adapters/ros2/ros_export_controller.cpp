// ros_export_controller.cpp — see ros_export_controller.hpp.

#include "ros_export_controller.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

#include <spectra/series.hpp>

#include "axis_mode.hpp"
#include "subplot_manager.hpp"
#include "topic_discovery.hpp"
#include "ui/commands/command_registry.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace fs = std::filesystem;

namespace
{

std::string format_bytes(uint64_t bytes)
{
    char buf[48];
    if (bytes >= (1ull << 30))
        std::snprintf(buf, sizeof(buf), "%.2f GiB", static_cast<double>(bytes) / (1ull << 30));
    else if (bytes >= (1ull << 20))
        std::snprintf(buf, sizeof(buf), "%.1f MiB", static_cast<double>(bytes) / (1ull << 20));
    else if (bytes >= (1ull << 10))
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / (1ull << 10));
    else
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    return buf;
}

std::string format_clock(double seconds)
{
    const auto total = static_cast<long long>(seconds < 0.0 ? 0.0 : seconds);
    char       buf[32];
    if (total >= 3600)
        std::snprintf(buf,
                      sizeof(buf),
                      "%lld:%02lld:%02lld",
                      total / 3600,
                      (total / 60) % 60,
                      total % 60);
    else
        std::snprintf(buf, sizeof(buf), "%lld:%02lld", total / 60, total % 60);
    return buf;
}

bool ensure_parent_dir(const std::string& path)
{
    std::error_code ec;
    const fs::path  parent = fs::path(path).parent_path();
    if (parent.empty() || fs::exists(parent, ec))
        return true;
    fs::create_directories(parent, ec);
    return !ec;
}

}   // namespace

// ---------------------------------------------------------------------------
// ExportOutcome
// ---------------------------------------------------------------------------

std::string ExportOutcome::message() const
{
    if (!ok)
        return error;
    std::ostringstream out;
    out << rows << " rows, " << columns << " columns";
    if (!path.empty())
        out << " written to " << path;
    else
        out << " copied to the clipboard";
    if (skipped > 0)
        out << " (" << skipped << " plot" << (skipped == 1 ? "" : "s")
            << " with a custom X axis left out)";
    return out.str();
}

// ---------------------------------------------------------------------------
// Construction / wiring
// ---------------------------------------------------------------------------

RosExportController::RosExportController() = default;

RosExportController::~RosExportController()
{
    unbind();
}

void RosExportController::bind(SubplotManager*         subplots,
                               rclcpp::Node::SharedPtr node,
                               TopicDiscovery*         discovery)
{
    subplots_  = subplots;
    discovery_ = discovery;
    node_      = std::move(node);
    recorder_.reset();
    if (node_)
    {
#ifdef SPECTRA_ROS2_BAG
        recorder_ = std::make_unique<BagRecorder>(node_);
#else
        recorder_ = std::make_unique<BagRecorder>(nullptr);
#endif
    }
}

void RosExportController::unbind()
{
    // The recorder's destructor stops and flushes an active recording.
    recorder_.reset();
    subplots_  = nullptr;
    discovery_ = nullptr;
    node_.reset();
    csv_dialog_open_    = false;
    record_dialog_open_ = false;
}

void RosExportController::notify(const std::string& msg, bool error) const
{
    if (status_)
        status_(msg, error);
}

double RosExportController::time_origin() const
{
    return (subplots_ && subplots_->has_shared_time_origin()) ? subplots_->shared_time_origin()
                                                              : 0.0;
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

std::string RosExportController::default_export_dir()
{
    if (const char* env = std::getenv("SPECTRA_ROS_EXPORT_DIR"); env && *env)
        return env;
    std::error_code ec;
    const auto      tmp = fs::temp_directory_path(ec);
    return ec ? std::string(".") : tmp.string();
}

std::string RosExportController::make_export_path(const std::string& dir,
                                                  const std::string& prefix,
                                                  const std::string& ext,
                                                  std::time_t        when)
{
    if (when == 0)
        when = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm_buf{};
#if defined(_WIN32)
    localtime_s(&tm_buf, &when);
#else
    localtime_r(&when, &tm_buf);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm_buf);

    std::string out = dir.empty() ? std::string(".") : dir;
    if (out.back() != '/' && out.back() != '\\')
        out += '/';
    return out + prefix + "_" + stamp + ext;
}

std::string RosExportController::unique_column_name(const std::string&              topic,
                                                    const std::string&              field_path,
                                                    int                             slot,
                                                    const std::vector<std::string>& taken)
{
    return unique_column_name(RosCsvExport::make_column_name(topic, field_path), slot, taken);
}

std::string RosExportController::unique_column_name(const std::string&              base,
                                                    int                             slot,
                                                    const std::vector<std::string>& taken)
{
    auto used = [&](const std::string& n)
    { return std::find(taken.begin(), taken.end(), n) != taken.end(); };
    if (!used(base))
        return base;
    std::string candidate = base + " (plot " + std::to_string(slot) + ")";
    for (int n = 2; used(candidate); ++n)
        candidate = base + " (plot " + std::to_string(slot) + "." + std::to_string(n) + ")";
    return candidate;
}

// ---------------------------------------------------------------------------
// CSV / TSV
// ---------------------------------------------------------------------------

std::vector<RosCsvExport::SeriesData> RosExportController::collect_series(
    ExportScope  scope,
    std::size_t* skipped) const
{
    std::vector<RosCsvExport::SeriesData> out;
    if (skipped)
        *skipped = 0;
    if (!subplots_)
        return out;

    std::vector<int> slots;
    if (scope == ExportScope::Target && target_slots_)
        slots = target_slots_();
    else
        for (int s = 1; s <= subplots_->capacity(); ++s)
            slots.push_back(s);

    std::vector<std::string> names;
    for (const int slot : slots)
    {
        if (!subplots_->has_plot(slot))
            continue;
        const auto* se = subplots_->slot_entry_pub(slot);
        if (se && se->axis_mode != AxisMode::TimeSeries)
        {
            if (skipped)
                ++*skipped;
            continue;
        }
        const int n = subplots_->slot_series_count(slot);
        for (int i = 0; i < n; ++i)
        {
            // slot_series() may hand back shared storage: copy what is needed at once.
            const SeriesEntry* e = subplots_->slot_series(slot, i);
            if (!e || !e->series || (e->topic.empty() && !e->is_expression()))
                continue;
            RosCsvExport::SeriesData sd;
            sd.column_name =
                e->is_expression()
                    ? unique_column_name(e->default_label(), slot, names)
                    : unique_column_name(RosCsvExport::make_column_name(e->topic, e->field_path),
                                         slot,
                                         names);
            names.push_back(sd.column_name);
            const auto xs = e->series->x_data();
            const auto ys = e->series->y_data();
            const auto m  = std::min(xs.size(), ys.size());
            sd.x.assign(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(m));
            sd.y.assign(ys.begin(), ys.begin() + static_cast<std::ptrdiff_t>(m));
            out.push_back(std::move(sd));
        }
    }
    return out;
}

ExportOutcome RosExportController::export_csv_series(
    const std::vector<RosCsvExport::SeriesData>& series,
    const std::string&                           path,
    double                                       time_origin_s)
{
    ExportOutcome out;
    out.path = path;
    if (path.empty())
    {
        out.error = "No file path given";
        return out;
    }
    if (series.empty())
    {
        out.error = "No plotted data to export";
        return out;
    }
    csv_.config().time_origin_s  = time_origin_s;
    const CsvExportResult result = csv_.export_series(series);
    if (!result.ok)
    {
        out.error = result.error.empty() ? "Export failed" : result.error;
        return out;
    }
    if (result.row_count == 0)
    {
        out.error = "The plots hold no samples yet";
        return out;
    }
    if (!ensure_parent_dir(path) || !result.save_to_file(path))
    {
        out.error = "Cannot write " + path;
        return out;
    }
    out.ok      = true;
    out.rows    = result.row_count;
    out.columns = result.column_count;
    out.series  = series.size();
    return out;
}

ExportOutcome RosExportController::export_csv(const std::string& path, ExportScope scope)
{
    std::size_t   skipped = 0;
    auto          series  = collect_series(scope, &skipped);
    ExportOutcome out     = export_csv_series(series, path, time_origin());
    out.skipped           = skipped;
    if (out.ok)
        last_export_path_ = path;
    return out;
}

std::string RosExportController::tsv_text(ExportScope scope, std::string* error)
{
    const auto series = collect_series(scope);
    if (series.empty())
    {
        if (error)
            *error = "No plotted data to copy";
        return {};
    }
    clip_.config().time_origin_s = time_origin();
    std::string tsv = clip_.build_tsv(series, RosClipboardExport::SelectionRange::Full, 0.0, 0.0);
    if (tsv.empty() && error)
        *error = "The plots hold no samples yet";
    return tsv;
}

ExportOutcome RosExportController::copy_tsv(ExportScope scope)
{
    ExportOutcome out;
    std::size_t   skipped = 0;
    const auto    series  = collect_series(scope, &skipped);
    if (series.empty())
    {
        out.error = "No plotted data to copy";
        return out;
    }
    clip_.config().time_origin_s = time_origin();
    const ClipboardCopyResult r =
        clip_.copy_series(series, RosClipboardExport::SelectionRange::Full);
    out.ok      = r.ok;
    out.error   = r.error;
    out.rows    = r.row_count;
    out.columns = r.column_count;
    out.series  = series.size();
    out.skipped = skipped;
    return out;
}

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

std::vector<std::string> RosExportController::plotted_topics() const
{
    std::vector<std::string> topics;
    if (!subplots_)
        return topics;
    const auto add = [&topics](const std::string& topic)
    {
        if (!topic.empty() && std::find(topics.begin(), topics.end(), topic) == topics.end())
            topics.push_back(topic);
    };
    for (int slot = 1; slot <= subplots_->capacity(); ++slot)
    {
        if (!subplots_->has_plot(slot))
            continue;
        const int n = subplots_->slot_series_count(slot);
        for (int i = 0; i < n; ++i)
        {
            const SeriesEntry* e = subplots_->slot_series(slot, i);
            if (!e)
                continue;
            add(e->topic);
            // A computed series needs the topics its expression reads.
            if (e->is_expression())
                for (const auto& input : e->expression->inputs)
                    add(input.topic);
        }
    }
    return topics;
}

bool RosExportController::start_recording(const std::string&              bag_path,
                                          const std::vector<std::string>& topics,
                                          std::string&                    error)
{
    error.clear();
    if (!recording_supported())
    {
        error = "This build has no rosbag2 support (SPECTRA_ROS2_BAG is off)";
        return false;
    }
    if (!recorder_)
    {
        error = "No ROS node to record from";
        return false;
    }
    if (bag_open_ && bag_open_())
    {
        error = "Recording is live-only: close the open bag first";
        return false;
    }
    if (recorder_->is_recording())
    {
        error = "Already recording";
        return false;
    }
    if (topics.empty())
    {
        error = "No topics to record: plot a topic or pick topics in the dialog";
        return false;
    }
    if (bag_path.empty())
    {
        error = "No output path given";
        return false;
    }
    std::error_code ec;
    if (fs::exists(bag_path, ec))
    {
        error = bag_path + " already exists";
        return false;
    }
    if (!ensure_parent_dir(bag_path))
    {
        error = "Cannot create the output directory for " + bag_path;
        return false;
    }
    if (!recorder_->start(bag_path, topics))
    {
        error = recorder_->last_error();
        if (error.empty())
            error = "The recorder could not start";
        return false;
    }
    return true;
}

std::string RosExportController::stop_recording()
{
    if (!recorder_ || !recorder_->is_recording())
        return {};
    const std::string path = recorder_->recording_path();
    recorder_->stop();   // drains the write queue, then closes the bag
    std::ostringstream out;
    out << "Recorded " << recorder_->recorded_message_count() << " messages ("
        << format_bytes(recorder_->recorded_bytes()) << ") to " << path;
    if (const auto dropped = recorder_->dropped_message_count(); dropped > 0)
        out << "; " << dropped << " dropped (writer could not keep up)";
    return out.str();
}

bool RosExportController::recording() const
{
    return recorder_ && recorder_->is_recording();
}

RecordStatus RosExportController::record_status() const
{
    RecordStatus st;
    if (!recorder_)
        return st;
    st.recording = recorder_->is_recording();
    if (!st.recording)
        return st;
    st.elapsed_s = recorder_->elapsed_seconds();
    st.messages  = recorder_->recorded_message_count();
    st.bytes     = recorder_->recorded_bytes();
    st.dropped   = recorder_->dropped_message_count();
    st.queued    = recorder_->queued_message_count();
    st.path      = recorder_->recording_path();
    st.topics    = recorder_->recorded_topics();
    return st;
}

std::string RosExportController::record_chip_text() const
{
    const RecordStatus st = record_status();
    if (!st.recording)
        return {};
    std::ostringstream out;
    out << "REC " << format_clock(st.elapsed_s) << "  " << st.messages << " msgs";
    if (st.dropped > 0)
        out << "  " << st.dropped << " dropped";
    return out.str();
}

void RosExportController::toggle_recording_quick()
{
    if (recording())
    {
        notify(stop_recording(), false);
        return;
    }
    std::string       error;
    const std::string path = make_export_path(default_export_dir(), "spectra_ros_bag", ".db3");
    if (start_recording(path, plotted_topics(), error))
        notify("Recording to " + path, false);
    else
        notify("Cannot record: " + error, true);
}

void RosExportController::toggle_recording_dialog()
{
    if (recording())
    {
        notify(stop_recording(), false);
        return;
    }
    if (bag_open_ && bag_open_())
    {
        notify("Recording is live-only: close the open bag first", true);
        return;
    }
    open_record_dialog();
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void RosExportController::register_commands(spectra::CommandRegistry& registry)
{
    auto csv_dialog = [this](ExportScope scope) { open_csv_dialog(scope); };
    auto csv_quick  = [this](ExportScope scope)
    {
        const std::string   path = make_export_path(default_export_dir(), "spectra_ros", ".csv");
        const ExportOutcome r    = export_csv(path, scope);
        notify(r.ok ? "Exported " + r.message() : "CSV export failed: " + r.error, !r.ok);
    };
    auto tsv = [this](ExportScope scope)
    {
        const ExportOutcome r = copy_tsv(scope);
        notify(r.ok ? "Copied " + r.message() : "Copy failed: " + r.error, !r.ok);
    };

    registry.register_command(
        "ros.export.csv",
        "Export CSV...",
        [csv_dialog]() { csv_dialog(ExportScope::Target); },
        "",
        "Export");
    registry.register_command(
        "ros.export.csv_all",
        "Export CSV (All Plots)...",
        [csv_dialog]() { csv_dialog(ExportScope::All); },
        "",
        "Export");
    registry.register_command(
        "ros.export.csv_quick",
        "Export CSV (Automatic Path)",
        [csv_quick]() { csv_quick(ExportScope::Target); },
        "",
        "Export");
    registry.register_command(
        "ros.export.csv_all_quick",
        "Export CSV, All Plots (Automatic Path)",
        [csv_quick]() { csv_quick(ExportScope::All); },
        "",
        "Export");
    registry.register_command(
        "ros.export.copy_tsv",
        "Copy Plot Data as TSV",
        [tsv]() { tsv(ExportScope::Target); },
        "Ctrl+C",
        "Export");
    registry.register_command(
        "ros.export.copy_tsv_all",
        "Copy All Plots as TSV",
        [tsv]() { tsv(ExportScope::All); },
        "",
        "Export");
    registry.register_command(
        "ros.record.toggle",
        "Record Bag...",
        [this]() { toggle_recording_dialog(); },
        "",
        "Record");
    registry.register_command(
        "ros.record.quick",
        "Record Bag (Automatic Path)",
        [this]() { toggle_recording_quick(); },
        "",
        "Record");
}

// ---------------------------------------------------------------------------
// Dialogs
// ---------------------------------------------------------------------------

void RosExportController::open_csv_dialog(ExportScope scope)
{
    csv_dialog_scope_ = scope;
    csv_path_         = make_export_path(default_export_dir(), "spectra_ros", ".csv");
    csv_error_.clear();
    csv_dialog_open_ = true;
}

void RosExportController::open_record_dialog()
{
    record_dir_ = default_export_dir();
    record_topics_.clear();
    for (auto& t : plotted_topics())
        record_topics_.emplace_back(std::move(t), true);
    record_all_topics_ = false;
    record_error_.clear();
    record_dialog_open_ = true;
}

#ifdef SPECTRA_USE_IMGUI

namespace
{

// Edit a std::string through ImGui's char buffer.
bool input_text_string(const char* label, std::string& value, ImGuiInputTextFlags flags = 0)
{
    std::array<char, 1024> buf{};
    std::strncpy(buf.data(), value.c_str(), buf.size() - 1);
    const bool changed = ImGui::InputText(label, buf.data(), buf.size(), flags);
    if (changed || (flags & ImGuiInputTextFlags_EnterReturnsTrue))
        value = buf.data();
    return changed;
}

void center_next_window(float w, float h)
{
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
}

}   // namespace

void RosExportController::draw_dialogs()
{
    if (csv_dialog_open_)
    {
        center_next_window(560.0f, 150.0f);
        bool open = true;
        if (ImGui::Begin("Export CSV##ros_export_csv",
                         &open,
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
        {
            ImGui::TextUnformatted(
                csv_dialog_scope_ == ExportScope::All
                    ? "Plots: all plots"
                    : "Plots: the selected plot (all plots when none is selected)");
            ImGui::Text("Path:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            const bool enter = input_text_string("##ros_csv_path",
                                                 csv_path_,
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
            if (!csv_error_.empty())
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                                   "%s",
                                   csv_error_.c_str());
            ImGui::Spacing();
            if (ImGui::Button("Export", ImVec2(80, 0)) || enter)
            {
                const ExportOutcome r = export_csv(csv_path_, csv_dialog_scope_);
                if (r.ok)
                {
                    notify("Exported " + r.message(), false);
                    csv_dialog_open_ = false;
                }
                else
                {
                    csv_error_ = r.error;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(80, 0)))
                csv_dialog_open_ = false;
        }
        ImGui::End();
        if (!open)
            csv_dialog_open_ = false;
    }

    if (record_dialog_open_)
    {
        center_next_window(560.0f, 320.0f);
        bool open = true;
        if (ImGui::Begin("Record Bag##ros_record",
                         &open,
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
        {
            ImGui::Text("Output directory:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            input_text_string("##ros_record_dir", record_dir_);

            ImGui::Spacing();
            ImGui::Checkbox("Record every topic on the graph", &record_all_topics_);
            ImGui::BeginDisabled(record_all_topics_);
            ImGui::TextDisabled("Plotted topics");
            if (ImGui::BeginChild("##ros_record_topics", ImVec2(-1.0f, 140.0f), true))
            {
                if (record_topics_.empty())
                    ImGui::TextDisabled("Nothing is plotted yet.");
                for (std::size_t i = 0; i < record_topics_.size(); ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::Checkbox(record_topics_[i].first.c_str(), &record_topics_[i].second);
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            ImGui::EndDisabled();

            if (!record_error_.empty())
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                                   "%s",
                                   record_error_.c_str());
            if (!recording_supported())
                ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                                   "This build has no rosbag2 support.");

            ImGui::Spacing();
            if (ImGui::Button("Start", ImVec2(80, 0)))
            {
                std::vector<std::string> topics;
                if (record_all_topics_ && discovery_)
                {
                    for (const auto& t : discovery_->topics())
                        topics.push_back(t.name);
                }
                else
                {
                    for (const auto& [name, selected] : record_topics_)
                        if (selected)
                            topics.push_back(name);
                }
                const std::string path = make_export_path(record_dir_, "spectra_ros_bag", ".db3");
                std::string       error;
                if (start_recording(path, topics, error))
                {
                    notify("Recording to " + path, false);
                    record_dialog_open_ = false;
                }
                else
                {
                    record_error_ = error;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(80, 0)))
                record_dialog_open_ = false;
        }
        ImGui::End();
        if (!open)
            record_dialog_open_ = false;
    }
}

#else   // no ImGui

void RosExportController::draw_dialogs() {}

#endif

}   // namespace spectra::adapters::ros2
