#include "bag_display_sync.hpp"

#include "display/image_display.hpp"
#include "display/laserscan_display.hpp"
#include "display/marker_display.hpp"
#include "display/occupancy_grid_display.hpp"
#include "display/path_display.hpp"
#include "display/pointcloud_display.hpp"
#include "display/pose_display.hpp"
#include "display/serialized_message.hpp"
#include "messages/image_adapter.hpp"
#include "messages/laserscan_adapter.hpp"
#include "messages/marker_adapter.hpp"
#include "messages/occupancy_grid_adapter.hpp"
#include "messages/path_adapter.hpp"
#include "messages/pointcloud_adapter.hpp"
#include "messages/tf_adapter.hpp"

#ifdef SPECTRA_ROS2_BAG

    #include <algorithm>
    #include <cmath>
    #include <utility>

    #include <geometry_msgs/msg/pose_stamped.hpp>
    #include <nav_msgs/msg/occupancy_grid.hpp>
    #include <nav_msgs/msg/odometry.hpp>
    #include <nav_msgs/msg/path.hpp>
    #include <sensor_msgs/msg/compressed_image.hpp>
    #include <sensor_msgs/msg/image.hpp>
    #include <sensor_msgs/msg/laser_scan.hpp>
    #include <sensor_msgs/msg/point_cloud2.hpp>
    #include <tf2_msgs/msg/tf_message.hpp>
    #include <visualization_msgs/msg/marker.hpp>
    #include <visualization_msgs/msg/marker_array.hpp>

namespace spectra::adapters::ros2
{

namespace
{

void inject_tf_message(const tf2_msgs::msg::TFMessage& tf_msg,
                       uint64_t                        recorded_ns,
                       TfBuffer&                       tf_buffer)
{
    for (const auto& transform : tf_msg.transforms)
    {
        TransformStamp stamp = adapt_tf_transform(transform, false);
        stamp.recv_ns        = recorded_ns;   // rates and ages are those of the recording
        tf_buffer.inject_transform(stamp);
    }
}

template <typename DisplayT>
std::vector<DisplayT*> find_displays(std::vector<DisplayPlugin*>& displays,
                                     const char*                  type_id,
                                     const std::string&           topic)
{
    std::vector<DisplayT*> matches;
    for (auto* display : displays)
    {
        if (!display || display->type_id() != type_id || display->topic() != topic)
            continue;
        if (auto* typed = dynamic_cast<DisplayT*>(display))
            matches.push_back(typed);
    }
    return matches;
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
    }
}

}   // namespace

bool BagDisplaySync::open(const std::string& bag_path)
{
    BagReader reader;
    if (!reader.open(bag_path))
    {
        close();
        return false;
    }
    open(std::move(reader), bag_path);
    return true;
}

void BagDisplaySync::open(BagReader&& reader, const std::string& bag_path)
{
    close();
    feed_.open(std::move(reader));
    bag_path_ = bag_path;
}

void BagDisplaySync::close()
{
    feed_.close();
    bag_path_.clear();
    fed_.clear();
    static_tf_cache_.clear();
    static_loaded_ = false;
    behind_        = false;
}

void BagDisplaySync::clear(TfBuffer& tf_buffer, std::vector<DisplayPlugin*>& displays)
{
    clear_display_buffers(displays);
    tf_buffer.clear();
    for (const auto& stamp : static_tf_cache_)
        tf_buffer.inject_transform(stamp);
}

void BagDisplaySync::reset_playback_state(TfBuffer&                    tf_buffer,
                                          std::vector<DisplayPlugin*>& displays)
{
    clear(tf_buffer, displays);
    if (!is_open())
        tf_buffer.set_playback_time_ns(0);
    feed_.reset();
    behind_ = false;
}

void BagDisplaySync::sync_to_playhead(double                      playhead_sec,
                                      int64_t                     bag_start_time_ns,
                                      TfBuffer&                   tf_buffer,
                                      std::vector<DisplayPlugin*> displays,
                                      bool                        tf_consumer)
{
    if (!is_open())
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

    std::vector<const DisplayPlugin*> fed(active.begin(), active.end());
    std::sort(fed.begin(), fed.end());
    if (fed != fed_)
    {
        fed_ = std::move(fed);
        feed_.reset();
    }

    std::vector<BagFeedTopic> topics;
    if (!static_loaded_)
        topics.push_back({"/tf_static", BagFeedTopic::WHOLE});
    const double tf_seconds = tf_buffer.cache_duration_s();
    topics.push_back(
        {"/tf", tf_seconds > 0.0 ? static_cast<int64_t>(tf_seconds * 1e9) : BagFeedTopic::ALL});
    for (const auto* display : active)
    {
        for (const std::string& topic : display->playback_topics())
        {
            if (!topic.empty() && topic != "/tf" && topic != "/tf_static")
                topics.push_back({topic, display->playback_history_ns()});
        }
    }
    feed_.set_topics(std::move(topics));

    const auto show_time = [&]
    {
        tf_buffer.set_playback_time_ns(
            static_cast<uint64_t>(std::max<int64_t>(feed_.position_ns(), 0)));
    };
    const int64_t to_ns =
        bag_start_time_ns + static_cast<int64_t>(std::max(0.0, playhead_sec) * 1e9);
    behind_ = !feed_.move_to(
        to_ns,
        frame_budget_,
        [&]
        {
            if (feed_.wants_whole())
                static_tf_cache_.clear();
            clear(tf_buffer, displays);
            show_time();
        },
        [&](BagMessage&& message)
        {
            if (message.topic != "/tf_static")
                ++sync_messages_read_;
            process_message(message, tf_buffer, active);
            return true;
        });
    static_loaded_ = !feed_.wants_whole();
    show_time();
}

void BagDisplaySync::process_message(const BagMessage&            msg,
                                     TfBuffer&                    tf_buffer,
                                     std::vector<DisplayPlugin*>& displays)
{
    const auto stamp_ns = static_cast<uint64_t>(std::max<int64_t>(msg.timestamp_ns, 0));
    if (msg.topic == "/tf")
    {
        tf2_msgs::msg::TFMessage tf_msg;
        if (deserialize_cdr(msg.serialized_data, tf_msg))
            inject_tf_message(tf_msg, stamp_ns, tf_buffer);
        return;
    }

    if (msg.topic == "/tf_static")
    {
        ++static_messages_read_;
        tf2_msgs::msg::TFMessage tf_msg;
        if (!deserialize_cdr(msg.serialized_data, tf_msg))
            return;
        for (const auto& transform : tf_msg.transforms)
        {
            static_tf_cache_.push_back(adapt_tf_transform(transform, true));
            tf_buffer.inject_transform(static_tf_cache_.back());
        }
        return;
    }

    for (auto* display : displays)
    {
        const auto topics = display->playback_topics();
        if (std::find(topics.begin(), topics.end(), msg.topic) != topics.end())
            display->ingest_playback_message(msg.topic, msg.type, msg.serialized_data);
    }

    if (msg.type == "sensor_msgs/msg/LaserScan")
    {
        auto matches = find_displays<LaserScanDisplay>(displays, "laserscan", msg.topic);
        if (!matches.empty())
        {
            sensor_msgs::msg::LaserScan scan;
            if (deserialize_cdr(msg.serialized_data, scan))
            {
                for (auto* display : matches)
                {
                    if (auto frame = adapt_laserscan_message(scan,
                                                             msg.topic,
                                                             display->min_range_filter(),
                                                             display->max_range_filter()))
                        display->ingest_scan_frame(*frame);
                }
            }
        }
        return;
    }

    if (msg.type == "nav_msgs/msg/Path")
    {
        auto matches = find_displays<PathDisplay>(displays, "path", msg.topic);
        if (!matches.empty())
        {
            nav_msgs::msg::Path path;
            if (deserialize_cdr(msg.serialized_data, path))
            {
                if (auto frame = adapt_path_message(path, msg.topic))
                {
                    for (auto* display : matches)
                        display->ingest_path_frame(*frame);
                }
            }
        }
        return;
    }

    if (msg.type == "geometry_msgs/msg/PoseStamped")
    {
        auto matches = find_displays<PoseDisplay>(displays, "pose", msg.topic);
        if (!matches.empty())
        {
            geometry_msgs::msg::PoseStamped pose;
            if (deserialize_cdr(msg.serialized_data, pose))
            {
                if (auto frame = adapt_pose_stamped_message(pose, msg.topic))
                {
                    for (auto* display : matches)
                        display->ingest_pose_frame(*frame);
                }
            }
        }
        return;
    }

    if (msg.type == "nav_msgs/msg/Odometry")
    {
        auto matches = find_displays<PoseDisplay>(displays, "pose", msg.topic);
        if (!matches.empty())
        {
            nav_msgs::msg::Odometry odom;
            if (deserialize_cdr(msg.serialized_data, odom))
            {
                if (auto frame = adapt_odometry_pose(odom, msg.topic))
                {
                    for (auto* display : matches)
                        display->ingest_pose_frame(*frame);
                }
            }
        }
        return;
    }

    if (msg.type == "sensor_msgs/msg/PointCloud2")
    {
        auto matches = find_displays<PointCloudDisplay>(displays, "pointcloud", msg.topic);
        if (!matches.empty())
        {
            sensor_msgs::msg::PointCloud2 cloud;
            if (deserialize_cdr(msg.serialized_data, cloud))
            {
                for (auto* display : matches)
                {
                    const size_t limit = static_cast<size_t>(std::max(1, display->max_points()));
                    if (auto frame = adapt_pointcloud_message(cloud, msg.topic, limit))
                        display->ingest_pointcloud_frame(*frame);
                }
            }
        }
        return;
    }

    if (msg.type == "sensor_msgs/msg/Image")
    {
        auto matches = find_displays<ImageDisplay>(displays, "image", msg.topic);
        if (!matches.empty())
        {
            auto image = std::make_shared<sensor_msgs::msg::Image>();
            if (deserialize_cdr(msg.serialized_data, *image))
            {
                for (auto* display : matches)
                    display->ingest_message(msg.topic, image);
            }
        }
        return;
    }

    if (msg.type == "sensor_msgs/msg/CompressedImage")
    {
        auto matches = find_displays<ImageDisplay>(displays, "image", msg.topic);
        if (!matches.empty())
        {
            auto image = std::make_shared<sensor_msgs::msg::CompressedImage>();
            if (deserialize_cdr(msg.serialized_data, *image))
            {
                for (auto* display : matches)
                    display->ingest_message(msg.topic, image);
            }
        }
        return;
    }

    if (msg.type == "visualization_msgs/msg/Marker")
    {
        auto matches = find_displays<MarkerDisplay>(displays, "marker", msg.topic);
        if (!matches.empty())
        {
            visualization_msgs::msg::Marker marker;
            if (deserialize_cdr(msg.serialized_data, marker))
            {
                if (auto data = adapt_marker_message(marker, msg.topic))
                {
                    for (auto* display : matches)
                        display->ingest_marker_data(*data, stamp_ns);
                }
            }
        }
        return;
    }

    if (msg.type == "visualization_msgs/msg/MarkerArray")
    {
        auto matches = find_displays<MarkerDisplay>(displays, "marker", msg.topic);
        if (!matches.empty())
        {
            visualization_msgs::msg::MarkerArray array;
            if (deserialize_cdr(msg.serialized_data, array))
            {
                const auto markers = adapt_marker_array_message(array, msg.topic);
                for (auto* display : matches)
                {
                    for (const auto& marker : markers)
                        display->ingest_marker_data(marker, stamp_ns);
                }
            }
        }
        return;
    }

    if (msg.type == "nav_msgs/msg/OccupancyGrid")
    {
        auto matches = find_displays<OccupancyGridDisplay>(displays, "occupancy_grid", msg.topic);
        if (!matches.empty())
        {
            nav_msgs::msg::OccupancyGrid grid;
            if (deserialize_cdr(msg.serialized_data, grid))
            {
                auto frame = decode_occupancy_grid(grid, msg.topic);
                for (auto* display : matches)
                    display->ingest_grid_frame(frame);
            }
        }
        return;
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
void BagDisplaySync::open(BagReader&&, const std::string&) {}
void BagDisplaySync::close() {}
void BagDisplaySync::clear(TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::reset_playback_state(TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::process_message(const BagMessage&, TfBuffer&, std::vector<DisplayPlugin*>&) {}
void BagDisplaySync::sync_to_playhead(double, int64_t, TfBuffer&, std::vector<DisplayPlugin*>, bool)
{
}

}   // namespace spectra::adapters::ros2

#endif
