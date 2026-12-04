#include "bag_display_sync.hpp"

#include "display/laserscan_display.hpp"
#include "display/path_display.hpp"
#include "display/pointcloud_display.hpp"
#include "display/pose_display.hpp"
#include "display/serialized_message.hpp"
#include "messages/laserscan_adapter.hpp"
#include "messages/path_adapter.hpp"
#include "messages/pointcloud_adapter.hpp"
#include "messages/tf_adapter.hpp"

#ifdef SPECTRA_ROS2_BAG

    #include <algorithm>
    #include <cmath>
    #include <utility>

    #include <geometry_msgs/msg/pose_stamped.hpp>
    #include <nav_msgs/msg/odometry.hpp>
    #include <nav_msgs/msg/path.hpp>
    #include <sensor_msgs/msg/laser_scan.hpp>
    #include <sensor_msgs/msg/point_cloud2.hpp>
    #include <tf2_msgs/msg/tf_message.hpp>

namespace spectra::adapters::ros2
{

namespace
{

void inject_tf_message(const tf2_msgs::msg::TFMessage& tf_msg, bool is_static, TfBuffer& tf_buffer)
{
    for (const auto& transform : tf_msg.transforms)
        tf_buffer.inject_transform(adapt_tf_transform(transform, is_static));
}

LaserScanDisplay* find_laserscan(std::vector<DisplayPlugin*>& displays, const std::string& topic)
{
    for (auto* display : displays)
    {
        if (!display || display->type_id() != "laserscan" || display->topic() != topic)
            continue;
        return dynamic_cast<LaserScanDisplay*>(display);
    }
    return nullptr;
}

PathDisplay* find_path(std::vector<DisplayPlugin*>& displays, const std::string& topic)
{
    for (auto* display : displays)
    {
        if (!display || display->type_id() != "path" || display->topic() != topic)
            continue;
        return dynamic_cast<PathDisplay*>(display);
    }
    return nullptr;
}

PoseDisplay* find_pose(std::vector<DisplayPlugin*>& displays, const std::string& topic)
{
    for (auto* display : displays)
    {
        if (!display || display->type_id() != "pose" || display->topic() != topic)
            continue;
        return dynamic_cast<PoseDisplay*>(display);
    }
    return nullptr;
}

PointCloudDisplay* find_pointcloud(std::vector<DisplayPlugin*>& displays, const std::string& topic)
{
    for (auto* display : displays)
    {
        if (!display || display->type_id() != "pointcloud" || display->topic() != topic)
            continue;
        return dynamic_cast<PointCloudDisplay*>(display);
    }
    return nullptr;
}

std::optional<PoseFrame> adapt_odometry_pose(const nav_msgs::msg::Odometry& message,
                                             const std::string&             topic)
{
    PoseFrame frame;
    frame.topic            = topic;
    frame.frame_id         = message.header.frame_id;
    frame.stamp_ns         = path_detail::stamp_to_ns(message.header.stamp);
    frame.pose.translation = path_detail::position_to_vec3(message.pose.pose.position);
    frame.pose.rotation    = path_detail::orientation_to_quat(message.pose.pose.orientation);
    return frame;
}

void clear_display_buffers(std::vector<DisplayPlugin*>& displays)
{
    for (auto* display : displays)
    {
        if (!display)
            continue;
        display->clear_playback();
        if (auto* ls = dynamic_cast<LaserScanDisplay*>(display))
            ls->clear_scan_history();
        if (auto* path = dynamic_cast<PathDisplay*>(display))
            path->clear_playback_frame();
        if (auto* pose = dynamic_cast<PoseDisplay*>(display))
            pose->clear_playback_frame();
        if (auto* cloud = dynamic_cast<PointCloudDisplay*>(display))
            cloud->clear_playback_frame();
    }
}

}   // namespace

bool BagDisplaySync::open(const std::string& bag_path)
{
    close();
    if (!reader_.open(bag_path))
        return false;

    // Metadata only: nothing is read until the first sync that needs a message.
    bag_path_ = bag_path;
    open_     = true;
    return true;
}

void BagDisplaySync::close()
{
    reader_.close();
    open_ = false;
    bag_path_.clear();
    static_tf_cache_.clear();
    static_loaded_ = false;
    synced_        = false;
    key_           = SyncKey{};
    lookahead_.reset();
    last_playhead_sec_ = 0.0;
}

void BagDisplaySync::load_static_transforms()
{
    if (static_loaded_)
        return;
    static_loaded_ = true;

    if (!reader_.has_topic("/tf_static"))
        return;

    reader_.set_topic_filter({"/tf_static"});
    if (!reader_.seek_begin())
        return;

    BagMessage msg;
    while (reader_.has_next() && reader_.read_next(msg))
    {
        ++static_messages_read_;
        tf2_msgs::msg::TFMessage tf_msg;
        if (!deserialize_cdr(msg.serialized_data, tf_msg))
            continue;
        for (const auto& transform : tf_msg.transforms)
            static_tf_cache_.push_back(adapt_tf_transform(transform, true));
    }
}

void BagDisplaySync::reset_playback_state(TfBuffer&                    tf_buffer,
                                          std::vector<DisplayPlugin*>& displays)
{
    clear_display_buffers(displays);
    tf_buffer.clear();
    for (const auto& stamp : static_tf_cache_)
        tf_buffer.inject_transform(stamp);
    synced_ = false;
    lookahead_.reset();
}

void BagDisplaySync::restart_from_beginning(TfBuffer&                    tf_buffer,
                                            std::vector<DisplayPlugin*>& displays)
{
    reset_playback_state(tf_buffer, displays);
    reader_.set_topic_filter(key_.topics);
    reader_.seek_begin();
    ++resync_count_;
    synced_ = true;
}

void BagDisplaySync::sync_to_playhead(double                      playhead_sec,
                                      int64_t                     bag_start_time_ns,
                                      TfBuffer&                   tf_buffer,
                                      std::vector<DisplayPlugin*> displays,
                                      bool                        tf_consumer)
{
    if (!open_)
        return;

    // Only enabled displays are fed.
    std::vector<DisplayPlugin*> active;
    active.reserve(displays.size());
    for (auto* display : displays)
    {
        if (display && display->enabled())
            active.push_back(display);
    }

    // Nobody looks at the result: leave the state as it is.
    if (active.empty() && !tf_consumer)
        return;

    // The reader filter: /tf plus the topics of the enabled displays that the
    // bag has. /tf_static comes from the cache. An empty filter would mean
    // "read everything" to the reader, so an empty set is handled below by not
    // reading at all.
    SyncKey key;
    for (auto* display : active)
        key.displays.push_back(display);
    std::sort(key.displays.begin(), key.displays.end());

    if (reader_.has_topic("/tf"))
        key.topics.push_back("/tf");
    for (auto* display : active)
    {
        for (const std::string& topic : display->playback_topics())
        {
            if (!topic.empty() && topic != "/tf" && topic != "/tf_static"
                && reader_.has_topic(topic))
                key.topics.push_back(topic);
        }
    }
    std::sort(key.topics.begin(), key.topics.end());
    key.topics.erase(std::unique(key.topics.begin(), key.topics.end()), key.topics.end());

    const double playhead_clamped = std::max(0.0, playhead_sec);

    if (!synced_ || !(key == key_))
    {
        load_static_transforms();
        key_ = std::move(key);
        restart_from_beginning(tf_buffer, displays);
    }
    else if (playhead_clamped < last_playhead_sec_ - 1e-6)
    {
        restart_from_beginning(tf_buffer, displays);
    }
    else if (playhead_clamped - last_playhead_sec_ < 1e-6)
    {
        return;
    }

    last_playhead_sec_ = playhead_clamped;

    if (key_.topics.empty())
        return;

    const int64_t end_ns = bag_start_time_ns + static_cast<int64_t>(playhead_clamped * 1e9);

    if (lookahead_.has_value())
    {
        if (lookahead_->timestamp_ns > end_ns)
            return;
        process_message(*lookahead_, tf_buffer, active);
        lookahead_.reset();
    }

    BagMessage msg;
    while (reader_.has_next())
    {
        if (!reader_.read_next(msg))
            break;
        ++sync_messages_read_;
        if (msg.timestamp_ns > end_ns)
        {
            lookahead_ = std::move(msg);
            break;
        }
        process_message(msg, tf_buffer, active);
    }
}

void BagDisplaySync::process_message(const BagMessage&            msg,
                                     TfBuffer&                    tf_buffer,
                                     std::vector<DisplayPlugin*>& displays)
{
    if (msg.topic == "/tf")
    {
        tf2_msgs::msg::TFMessage tf_msg;
        if (deserialize_cdr(msg.serialized_data, tf_msg))
            inject_tf_message(tf_msg, false, tf_buffer);
        return;
    }

    if (msg.topic == "/tf_static")
        return;

    for (auto* display : displays)
    {
        const auto topics = display->playback_topics();
        if (std::find(topics.begin(), topics.end(), msg.topic) != topics.end())
            display->ingest_playback_message(msg.topic, msg.type, msg.serialized_data);
    }

    if (msg.type == "sensor_msgs/msg/LaserScan")
    {
        if (auto* display = find_laserscan(displays, msg.topic))
        {
            sensor_msgs::msg::LaserScan scan;
            if (deserialize_cdr(msg.serialized_data, scan))
            {
                if (auto frame = adapt_laserscan_message(scan, msg.topic, 0.0f, 100.0f))
                    display->ingest_scan_frame(*frame);
            }
        }
        return;
    }

    if (msg.type == "nav_msgs/msg/Path")
    {
        if (auto* display = find_path(displays, msg.topic))
        {
            nav_msgs::msg::Path path;
            if (deserialize_cdr(msg.serialized_data, path))
            {
                if (auto frame = adapt_path_message(path, msg.topic))
                    display->ingest_path_frame(*frame);
            }
        }
        return;
    }

    if (msg.type == "geometry_msgs/msg/PoseStamped")
    {
        if (auto* display = find_pose(displays, msg.topic))
        {
            geometry_msgs::msg::PoseStamped pose;
            if (deserialize_cdr(msg.serialized_data, pose))
            {
                if (auto frame = adapt_pose_stamped_message(pose, msg.topic))
                    display->ingest_pose_frame(*frame);
            }
        }
        return;
    }

    if (msg.type == "nav_msgs/msg/Odometry")
    {
        if (auto* display = find_pose(displays, msg.topic))
        {
            nav_msgs::msg::Odometry odom;
            if (deserialize_cdr(msg.serialized_data, odom))
            {
                if (auto frame = adapt_odometry_pose(odom, msg.topic))
                    display->ingest_pose_frame(*frame);
            }
        }
        return;
    }

    if (msg.type == "sensor_msgs/msg/PointCloud2")
    {
        if (auto* display = find_pointcloud(displays, msg.topic))
        {
            sensor_msgs::msg::PointCloud2 cloud;
            if (deserialize_cdr(msg.serialized_data, cloud))
            {
                if (auto frame = adapt_pointcloud_message(cloud, msg.topic, 500000))
                    display->ingest_pointcloud_frame(*frame);
            }
        }
    }
}

}   // namespace spectra::adapters::ros2

#else   // !SPECTRA_ROS2_BAG

namespace spectra::adapters::ros2
{

bool BagDisplaySync::open(const std::string&)
{
    return false;
}
void BagDisplaySync::close() {}
void BagDisplaySync::reset_playback_state(TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::load_static_transforms() {}
void BagDisplaySync::restart_from_beginning(TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::process_message(const BagMessage&, TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::sync_to_playhead(double, int64_t, TfBuffer&, std::vector<DisplayPlugin*>, bool)
{
}

}   // namespace spectra::adapters::ros2

#endif
