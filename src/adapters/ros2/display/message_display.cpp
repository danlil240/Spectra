#include "display/message_display.hpp"

#include <algorithm>

#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void MessageDisplayBase::Inbox::push(MessageFramePtr frame)
{
    if (!frame)
        return;
    std::lock_guard<std::mutex> lock(mutex);
    if (frames.size() >= capacity)
        frames.pop_front();
    frames.push_back(std::move(frame));
}

MessageDisplayBase::MessageDisplayBase(size_t history)
    : history_(std::max<size_t>(history, 1)), inbox_(std::make_shared<Inbox>(history_))
{
}

void MessageDisplayBase::on_enable(const DisplayContext& context)
{
    update_context(context);
    node_ = context.node;
    subscribe_retry_.request();
    subscription_status_.clear();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for topic";
}

void MessageDisplayBase::on_disable()
{
    subscription_.reset();
    node_.reset();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void MessageDisplayBase::on_destroy()
{
    on_disable();
    clear();
}

void MessageDisplayBase::clear()
{
    {
        std::lock_guard<std::mutex> lock(inbox_->mutex);
        inbox_->frames.clear();
    }
    latest_.reset();
    pose_.reset();
    on_clear();
}

void MessageDisplayBase::clear_playback()
{
    clear();
}

void MessageDisplayBase::on_update(float)
{
    ensure_subscription();

    std::deque<MessageFramePtr> frames;
    {
        std::lock_guard<std::mutex> lock(inbox_->mutex);
        frames.swap(inbox_->frames);
    }
    for (auto& frame : frames)
    {
        on_frame(*frame);
        latest_ = std::move(frame);
    }
    if (latest_)
        pose_.resolve(tf_buffer_,
                      fixed_frame_,
                      latest_->frame_id,
                      use_message_stamp_ ? latest_->stamp_ns : 0);

    if (status_ == DisplayStatus::Disabled)
        return;
    status_ = DisplayStatus::Warn;
    if (!latest_)
    {
        status_text_ = subscription_status_;
    }
    else if (!latest_->problem.empty())
    {
        status_text_ = latest_->problem;
    }
    else
    {
        status_      = DisplayStatus::Ok;
        status_text_ = describe(*latest_);
        apply_pose_problem(pose_.problem());
    }
}

void MessageDisplayBase::submit_renderables(SceneManager& scene)
{
    if (enabled_ && latest_ && latest_->problem.empty() && pose_.valid())
        submit(scene, *latest_, pose_.transform());
}

SceneEntity MessageDisplayBase::make_entity(const MessageFrame& frame,
                                            const std::string&  type,
                                            const std::string&  label_suffix) const
{
    SceneEntity entity;
    entity.type         = type;
    entity.label        = (topic_.empty() ? display_name() : topic_) + label_suffix;
    entity.display_name = display_name();
    entity.topic        = frame.topic;
    entity.frame_id     = frame.frame_id;
    entity.stamp_ns     = frame.stamp_ns;
    return entity;
}

void MessageDisplayBase::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    draw_settings();
    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);
    if (latest_)
        ImGui::Text("Frame: %s", latest_->frame_id.empty() ? "(none)" : latest_->frame_id.c_str());
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void MessageDisplayBase::set_topic(const std::string& topic)
{
    if (topic == topic_)
        return;
    topic_ = topic;
    clear();
    // The old subscription keeps the old inbox.
    inbox_ = std::make_shared<Inbox>(history_);
    subscribe_retry_.request();
}

void MessageDisplayBase::ingest_playback_message(const std::string&       topic,
                                                 const std::string&       type,
                                                 std::span<const uint8_t> cdr)
{
    if (topic == topic_ && type == message_type())
        ingest_frame(decode(cdr));
}

std::string MessageDisplayBase::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("use_message_stamp", use_message_stamp_);
    write_config(out);
    return out.text();
}

void MessageDisplayBase::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic;
    if (in.get("topic", topic))
        set_topic(topic);
    in.get("use_message_stamp", use_message_stamp_);
    read_config(in);
}

void MessageDisplayBase::ensure_subscription()
{
    if (node_ && subscription_ && subscription_qos_.outdated(*node_, topic_))
        subscribe_retry_.request();
    if (!subscribe_retry_.due())
        return;

    subscription_.reset();
    subscription_status_ = "Waiting for topic " + topic_;
    if (topic_.empty())
        subscription_status_ = "No topic chosen";
    if (!node_ || !topic_discovery_ || topic_.empty())
        return;

    const TopicInfo info = topic_discovery_->topic(topic_);
    if (info.name.empty() || info.types.empty())
        return;
    if (info.types.front() != message_type())
    {
        subscription_status_ = "Incompatible topic type: " + info.types.front();
        return;
    }
    try
    {
        subscription_ =
            create_subscription(*node_, subscription_qos_.choose(*node_, topic_, history_), inbox_);
        subscription_status_ = "Subscribed, no message received";
        subscribe_retry_.done();
    }
    catch (const std::exception& ex)
    {
        subscription_status_ = ex.what();
    }
}

}   // namespace spectra::adapters::ros2
