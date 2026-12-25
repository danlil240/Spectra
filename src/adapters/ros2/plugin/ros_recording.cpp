#include "ros_recording.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <utility>

#if __has_include(<rosbag2_storage/default_storage_id.hpp>)
    #include <rosbag2_storage/default_storage_id.hpp>
    #define SPECTRA_ROSBAG2_HAS_DEFAULT_STORAGE
#endif

#include "bag_recorder.hpp"
#include "ros2_bridge.hpp"
#include "ros_core.hpp"
#include "topic_discovery.hpp"
#include "ui/toolbar_wrap.hpp"
#include "ui/dialogs/file_dialog.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

std::string default_recording_path()
{
    const std::time_t now = std::time(nullptr);
    std::tm           tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char name[64];
    std::strftime(name, sizeof(name), "rosbag2_%Y_%m_%d-%H_%M_%S", &tm);
    const char* home = std::getenv("HOME");
    return home && *home ? (std::filesystem::path(home) / name).string() : std::string(name);
}

std::string next_free_path(const std::string& path)
{
    const auto exists = [](const std::string& p)
    {
        std::error_code ec;
        return std::filesystem::exists(expand_user_path(p), ec);
    };
    if (path.empty() || !exists(path))
        return path;
    std::string base = path;
    while (base.size() > 1 && base.back() == '/')
        base.pop_back();
    for (int i = 2;; ++i)
    {
        if (const std::string next = base + "_" + std::to_string(i); !exists(next))
            return next;
    }
}

std::string default_storage()
{
#if defined(SPECTRA_ROS2_BAG) && defined(SPECTRA_ROSBAG2_HAS_DEFAULT_STORAGE)
    return rosbag2_storage::get_default_storage_id();
#else
    return "sqlite3";   // Humble
#endif
}

RosRecording::RosRecording(RosCore& core) : core_(core) {}

RosRecording::~RosRecording() = default;   // the recorder writes the rest first

bool RosRecording::start(const RosRecordingOptions& options, std::string& error)
{
#ifndef SPECTRA_ROS2_BAG
    (void)options;
    error = "ROS 2 bags are not available in this build";
    return false;
#else
    if (active())
    {
        error = "Already recording to " + path_;
        return false;
    }
    if (saving())
    {
        error = "Still saving " + path_;
        return false;
    }
    std::vector<std::string> topics = options.topics;
    if (topics.empty() && core_.discovery())
    {
        for (const TopicInfo& info : core_.discovery()->topics())
        {
            if (options.hidden || !is_hidden_name(info.name))
                topics.push_back(info.name);
        }
    }
    if (topics.empty())
    {
        error = "There is no topic to record";
        return false;
    }
    const std::string path =
        options.path.empty() ? default_recording_path() : expand_user_path(options.path);
    std::error_code ec;
    if (std::filesystem::exists(path, ec))
    {
        error = path + " exists already";
        return false;
    }
    if (!recorder_)
    {
        recorder_ = std::make_unique<BagRecorder>(core_.bridge()->node());
        recorder_->set_error_callback(
            [this](const std::string& what)
            {
                std::lock_guard<std::mutex> lock(error_mutex_);
                if (error_.empty())
                    error_ = what;
            });
    }
    recorder_->set_storage_id(options.storage.empty() ? default_storage() : options.storage);
    recorder_->set_max_size_bytes(
        options.split_mb > 0.0 ? static_cast<uint64_t>(options.split_mb * 1e6) : 0);
    recorder_->set_max_duration_seconds(options.split_s > 0.0 ? options.split_s : 0.0);
    if (!recorder_->start(path, topics))
    {
        error = recorder_->last_error();
        return false;
    }
    path_        = path;
    topic_count_ = count_recorded(recorder_->topic_status());
    finishing_   = false;
    return true;
#endif
}

void RosRecording::stop()
{
    if (!active())
        return;
    recorder_->request_stop();
    finishing_ = true;
}

bool RosRecording::saving() const
{
    return recorder_ && recorder_->state() == RecordingState::Stopping;
}

bool RosRecording::take_finished()
{
    return finishing_ && !saving() && std::exchange(finishing_, false);
}

uint64_t RosRecording::queued() const
{
    return recorder_ ? recorder_->queued_message_count() : 0;
}

std::vector<RecordedTopic> RosRecording::topics() const
{
    return recorder_ ? recorder_->topic_status() : std::vector<RecordedTopic>{};
}

bool RosRecording::active() const
{
    return recorder_ && recorder_->is_recording();
}

double RosRecording::seconds() const
{
    return recorder_ ? recorder_->elapsed_seconds() : 0.0;
}

uint64_t RosRecording::messages() const
{
    return recorder_ ? recorder_->recorded_message_count() : 0;
}

uint64_t RosRecording::bytes() const
{
    return recorder_ ? recorder_->recorded_bytes() : 0;
}

uint64_t RosRecording::dropped() const
{
    return recorder_ ? recorder_->dropped_message_count() : 0;
}

std::string RosRecording::take_error()
{
    std::lock_guard<std::mutex> lock(error_mutex_);
    if (!error_.empty())
        finishing_ = false;   // the bag has been spoken of
    return std::exchange(error_, {});
}

RosRecordPanel::RosRecordPanel(RosCore& core, RosRecording& recording, Actions actions)
    : core_(core), recording_(recording), actions_(std::move(actions))
{
}

void RosRecordPanel::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::Begin("Record Bag", p_open))
    {
        if (recording_.active())
            draw_running();
        else if (recording_.saving())
        {
            ImGui::TextWrapped("%s", recording_.path().c_str());
            ImGui::Text("Saving, %llu messages left",
                        static_cast<unsigned long long>(recording_.queued()));
        }
        else
            draw_setup();
    }
    ImGui::End();
#else
    (void)p_open;
#endif
}

void RosRecordPanel::draw_running()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::TextWrapped("%s", recording_.path().c_str());
    ImGui::Text("%.0f s  |  %zu topics  |  %llu messages  |  %.1f MB",
                recording_.seconds(),
                recording_.topic_count(),
                static_cast<unsigned long long>(recording_.messages()),
                static_cast<double>(recording_.bytes()) / 1e6);
    if (recording_.dropped() > 0)
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                           "%llu messages dropped: the disk is too slow",
                           static_cast<unsigned long long>(recording_.dropped()));
    if (ImGui::Button("Stop"))
        actions_.stop();
    draw_topics();
#endif
}

void RosRecordPanel::draw_topics()
{
#ifdef SPECTRA_USE_IMGUI
    const double now = ImGui::GetTime();
    if (topics_time_ < 0.0 || now - topics_time_ > 0.5)
    {
        shown_topics_ = recording_.topics();
        std::erase_if(shown_topics_, [](const RecordedTopic& t) { return t.messages > 0; });
        std::ranges::sort(shown_topics_, {}, &RecordedTopic::name);
        topics_time_ = now;
    }
    if (shown_topics_.empty())
        return;
    ImGui::TextColored(
        spectra::ui::to_imvec4(spectra::ui::theme().warning),
        shown_topics_.size() == 1 ? "%zu topic without messages" : "%zu topics without messages",
        shown_topics_.size());
    if (ImGui::BeginChild("##silent"))
    {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown_topics_.size()));
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const RecordedTopic& topic = shown_topics_[static_cast<size_t>(i)];
                ImGui::BeginGroup();
                ImGui::TextUnformatted(topic.name.c_str());
                ImGui::SameLine();
                const std::string why = !topic.skipped.empty() ? "not recorded: " + topic.skipped
                                        : topic.publishers == 0
                                            ? std::string("no publisher")
                                            : std::string("nothing published yet");
                ImGui::TextDisabled("%s", why.substr(0, why.find('\n')).c_str());
                ImGui::EndGroup();
                if (ImGui::IsItemHovered())   // a narrow panel cuts the line
                    ImGui::SetTooltip("%s\n%s", topic.name.c_str(), why.c_str());
            }
        }
    }
    ImGui::EndChild();
#endif
}

void RosRecordPanel::draw_setup()
{
#ifdef SPECTRA_USE_IMGUI
    const std::vector<TopicInfo> topics =
        core_.discovery() ? core_.discovery()->topics() : std::vector<TopicInfo>{};

    ImGui::BeginDisabled(topics.empty() || (!all_topics_ && chosen_.empty()));
    if (ImGui::Button("Record"))
    {
        RosRecordingOptions options;
        options.path = path_;
        if (!all_topics_)
            options.topics.assign(chosen_.begin(), chosen_.end());
        options.hidden   = hidden_topics_;
        options.storage  = mcap_ ? "mcap" : "sqlite3";
        options.split_mb = split_mb_;
        options.split_s  = split_s_;
        start_error_     = actions_.start(options);
        if (start_error_.empty() && path_[0] != '\0')   // the next recording gets its own folder
        {
            const std::string next = next_free_path(path_);
            if (next.size() < sizeof(path_))
                std::snprintf(path_, sizeof(path_), "%s", next.c_str());
        }
    }
    ImGui::EndDisabled();
    if (!recording_.path().empty())
    {
        ImGui::SameLine();
        if (ImGui::Button("Open last recording"))
            actions_.open(recording_.path());
    }
    if (!start_error_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
        ImGui::TextWrapped("Not started: %s", start_error_.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4.0f);
    if (ImGui::InputTextWithHint("Folder", "~/rosbag2_<date>-<time>", path_, sizeof(path_)))
        start_error_.clear();
    const float field_w = ImGui::GetFontSize() * 8.0f;
    ImGui::SetNextItemWidth(field_w);
    int format = mcap_ ? 0 : 1;
    if (ImGui::Combo("Format", &format, "MCAP\0SQLite (.db3)\0"))
        mcap_ = format == 0;
    ImGui::TextUnformatted("New file after (0 = never)");
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("MB", &split_mb_, 0.0, 0.0, "%g");
    same_line_if_fits(field_w + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize("s").x);
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("s", &split_s_, 0.0, 0.0, "%g");

    ImGui::Checkbox("All topics", &all_topics_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Every topic there is when the recording starts");
    same_line_if_fits(checkbox_width("Hidden topics"));
    ImGui::Checkbox("Hidden topics", &hidden_topics_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Topics with a name that starts with \"_\", as /image/_buf_cpu");
    if (all_topics_)
        return;
    if (ImGui::BeginChild("##topics"))
    {
        for (const TopicInfo& info : topics)
        {
            bool on = chosen_.count(info.name) != 0;
            if (!on && !hidden_topics_ && is_hidden_name(info.name))
                continue;
            if (ImGui::Checkbox(info.name.c_str(), &on))
            {
                if (on)
                    chosen_.insert(info.name);
                else
                    chosen_.erase(info.name);
            }
        }
    }
    ImGui::EndChild();
#endif
}

}   // namespace spectra::adapters::ros2
