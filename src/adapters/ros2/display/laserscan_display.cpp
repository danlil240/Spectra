#include "display/laserscan_display.hpp"

#include <algorithm>
#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#include "display/display_colors.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

namespace
{
constexpr uint32_t kFlatRgba = 0xFFFFE280u;   // light blue

std::string color_text(const spectra::Color& color)
{
    return std::format("{:.3f}, {:.3f}, {:.3f}, {:.3f}", color.r, color.g, color.b, color.a);
}
}   // namespace

LaserScanDisplay::LaserScanDisplay()
{
    set_topic("/scan");
}

void LaserScanDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for laser scan topic";
}

void LaserScanDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void LaserScanDisplay::on_destroy()
{
    on_disable();
    std::lock_guard<std::mutex> lock(scans_mutex_);
    scans_.clear();
}

void LaserScanDisplay::trim_unlocked(size_t room_for)
{
    const auto limit = static_cast<size_t>(std::max(1, trail_size_));
    while (!scans_.empty() && scans_.size() + room_for > limit)
    {
        spare_keys_.push_back(scans_.front().id);
        scans_.pop_front();
    }
}

void LaserScanDisplay::on_update(float)
{
    ensure_subscription();

    std::lock_guard<std::mutex> lock(scans_mutex_);
    trim_unlocked(0);
    std::string problem;
    for (Scan& scan : scans_)
    {
        scan.pose.resolve(tf_buffer_,
                          fixed_frame_,
                          scan.frame->frame_id,
                          use_message_stamp_ ? scan.frame->stamp_ns : 0);
        problem = scan.pose.problem();   // of the newest
    }

    if (status_ == DisplayStatus::Disabled)
        return;
    if (scans_.empty())
    {
        status_      = DisplayStatus::Warn;
        status_text_ = subscribed_topic_.empty() ? "Waiting for laser scan topic"
                                                 : "Subscribed, no scans received";
        return;
    }

    status_      = DisplayStatus::Ok;
    status_text_ = std::to_string(scans_.back().frame->point_count) + " points";
    if (scans_.size() > 1)
        status_text_ += " x" + std::to_string(scans_.size());
    apply_pose_problem(problem);
}

void LaserScanDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    const bool restyled = built_style_ != render_style_ || built_color_mode_ != color_mode_;
    built_style_        = render_style_;
    built_color_mode_   = color_mode_;

    std::lock_guard<std::mutex> lock(scans_mutex_);
    for (size_t index = 0; index < scans_.size(); ++index)
    {
        Scan& scan = scans_[index];
        if (!scan.pose.valid())
            continue;
        if (!scan.entity || restyled)
            rebuild_entity(scan);

        // Older scans fade; only the entity colour changes, not the points.
        const float fade =
            scans_.size() <= 1
                ? 1.0f
                : 0.25f
                      + 0.75f * (static_cast<float>(index) / static_cast<float>(scans_.size() - 1));
        SceneEntity& entity          = *scan.entity;
        entity.color.a               = fade;
        entity.transform             = scan.pose.transform();
        entity.transform.translation = entity.transform.transform_point(scan.frame->centroid);
        entity.label                 = topic_.empty() ? display_name()
                                                      : topic_ + " [" + std::to_string(index + 1) + "/"
                                            + std::to_string(scans_.size()) + "]";
        scene.add_entity(scan.entity);
    }
}

void LaserScanDisplay::rebuild_entity(Scan& scan)
{
    const LaserScanFrame& frame     = *scan.frame;
    const bool            use_range = color_mode_ == ColorMode::Range;
    const bool use_intensity        = color_mode_ == ColorMode::Intensity && frame.has_intensity;
    const bool colored              = use_range || use_intensity;
    const bool points_style         = render_style_ == RenderStyle::Points;

    std::vector<spectra::ScenePointGpu> points;
    points.reserve(frame.points.size());
    for (const auto& point : frame.points)
    {
        uint32_t rgba = 0xFFFFFFFFu;
        if (use_intensity)
            rgba = gradient_color(
                point.has_intensity
                    ? normalize_range(point.intensity, frame.min_intensity, frame.max_intensity)
                    : 0.0f);
        else if (use_range)
            rgba = gradient_color(normalize_range(point.range, frame.min_range, frame.max_range));
        const spectra::vec3 local = point.position - frame.centroid;
        points.push_back({static_cast<float>(local.x),
                          static_cast<float>(local.y),
                          static_cast<float>(local.z),
                          rgba});
    }
    ++scan.id.generation;

    auto entity          = std::make_shared<SceneEntity>();
    entity->type         = "laserscan";
    entity->display_name = display_name();
    entity->topic        = frame.topic;
    entity->frame_id     = frame.frame_id;
    entity->scale        = frame.max_bounds - frame.min_bounds;
    entity->stamp_ns     = frame.stamp_ns;
    if (!colored)
        entity->color = unpack_scene_rgba(kFlatRgba);

    if (points_style)
    {
        ScenePointSet point_set;
        point_set.id              = scan.id;
        point_set.data            = make_scene_points(std::move(points));
        point_set.point_size      = 4.0f;
        point_set.per_point_color = colored;
        entity->point_set         = std::move(point_set);
    }
    else
    {
        ScenePolyline polyline;
        polyline.id              = scan.id;
        polyline.data            = make_scene_points(std::move(points));
        polyline.width           = 2.0f;
        polyline.per_point_color = colored;
        entity->polyline         = std::move(polyline);
    }

    entity->properties = {
        {"points", std::to_string(frame.point_count)},
        {"render_style", render_style_name(render_style_)},
        {"color_mode", color_mode_name(color_mode_)},
        {"gpu_color_mode", colored ? "per-point" : "flat"},
        {"min_range", std::to_string(frame.min_range)},
        {"max_range", std::to_string(frame.max_range)},
        {"average_range", std::to_string(frame.average_range)},
        {"has_intensity", frame.has_intensity ? "true" : "false"},
        {"color", color_text(unpack_scene_rgba(kFlatRgba))},
    };
    scan.entity = std::move(entity);
}

void LaserScanDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    const char* render_styles[] = {"Points", "Lines"};
    int         render_style    = static_cast<int>(render_style_);
    if (ImGui::Combo("Render Style", &render_style, render_styles, 2))
        render_style_ = static_cast<RenderStyle>(render_style);

    const char* color_modes[] = {"Flat", "Range", "Intensity"};
    int         color_mode    = static_cast<int>(color_mode_);
    if (ImGui::Combo("Color Mode", &color_mode, color_modes, 3))
        color_mode_ = static_cast<ColorMode>(color_mode);

    ImGui::SliderInt("Trail Size", &trail_size_, 1, 32);
    ImGui::SliderFloat("Min Range", &min_range_filter_, 0.0f, 50.0f, "%.2f");
    ImGui::SliderFloat("Max Range", &max_range_filter_, 0.1f, 200.0f, "%.2f");
    if (max_range_filter_ < min_range_filter_)
        max_range_filter_ = min_range_filter_;
    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);
    ImGui::Text("Stored scans: %zu", scan_count());
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void LaserScanDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    topic_.copy(topic_input_.data(), topic_input_.size() - 1);
    topic_input_[std::min(topic_.size(), topic_input_.size() - 1)] = '\0';
    subscribe_retry_.request();
}

std::string LaserScanDisplay::serialize_config_blob() const
{
    return std::format(
        "topic={};render_style={};color_mode={};trail_size={};min_range={:.3f};max_range={:.3f};"
        "use_message_stamp={}",
        topic_,
        static_cast<int>(render_style_),
        static_cast<int>(color_mode_),
        trail_size_,
        min_range_filter_,
        max_range_filter_,
        use_message_stamp_ ? 1 : 0);
}

void LaserScanDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    char  topic[256]        = {};
    int   render_style      = static_cast<int>(render_style_);
    int   color_mode        = static_cast<int>(color_mode_);
    int   trail_size        = trail_size_;
    float min_range         = min_range_filter_;
    float max_range         = max_range_filter_;
    int   use_message_stamp = use_message_stamp_ ? 1 : 0;
    if (std::sscanf(blob.c_str(),
                    "topic=%255[^;];render_style=%d;color_mode=%d;trail_size=%d;min_range=%f;max_"
                    "range=%f;use_message_stamp=%d",
                    topic,
                    &render_style,
                    &color_mode,
                    &trail_size,
                    &min_range,
                    &max_range,
                    &use_message_stamp)
        >= 1)
    {
        set_topic(topic);
        render_style_ = static_cast<RenderStyle>(std::clamp(render_style, 0, 1));
        color_mode_   = static_cast<ColorMode>(std::clamp(color_mode, 0, 2));
        if (trail_size > 0)
            trail_size_ = trail_size;
        if (min_range >= 0.0f)
            min_range_filter_ = min_range;
        if (max_range > 0.0f)
            max_range_filter_ = max_range;
        use_message_stamp_ = use_message_stamp != 0;
    }
}

void LaserScanDisplay::ingest_scan_frame(LaserScanFrame frame)
{
    Scan scan;
    scan.frame                 = std::make_shared<const LaserScanFrame>(std::move(frame));
    const FrameContext context = message_frame_context();
    scan.pose.resolve(context.tf_buffer,
                      context.fixed_frame,
                      scan.frame->frame_id,
                      use_message_stamp_ ? scan.frame->stamp_ns : 0);

    std::lock_guard<std::mutex> lock(scans_mutex_);
    trim_unlocked(1);   // first, so that the new scan takes over the oldest one's key
    if (spare_keys_.empty())
    {
        scan.id.key = next_scene_key();
    }
    else
    {
        scan.id = spare_keys_.back();
        spare_keys_.pop_back();
    }
    scans_.push_back(std::move(scan));
}

void LaserScanDisplay::clear_scan_history()
{
    std::lock_guard<std::mutex> lock(scans_mutex_);
    for (const Scan& scan : scans_)
        spare_keys_.push_back(scan.id);
    scans_.clear();
}

size_t LaserScanDisplay::scan_count() const
{
    std::lock_guard<std::mutex> lock(scans_mutex_);
    return scans_.size();
}

void LaserScanDisplay::ensure_subscription()
{
#ifdef SPECTRA_USE_ROS2
    if (!subscribe_retry_.due())
        return;

    subscription_.reset();
    subscribed_topic_.clear();

    if (!node_ || !topic_discovery_ || topic_.empty())
        return;

    const TopicInfo info = topic_discovery_->topic(topic_);
    if (info.name.empty() || info.types.empty())
    {
        status_      = DisplayStatus::Warn;
        status_text_ = "Topic not discovered yet";
        return;
    }
    if (info.types.front() != "sensor_msgs/msg/LaserScan")
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscription_ = node_->create_subscription<sensor_msgs::msg::LaserScan>(
        topic_,
        rclcpp::QoS(rclcpp::KeepLast(32)).best_effort(),
        [this](const sensor_msgs::msg::LaserScan::ConstSharedPtr msg)
        {
            auto frame =
                adapt_laserscan_message(*msg, topic_, min_range_filter_, max_range_filter_);
            if (frame.has_value())
                ingest_scan_frame(std::move(*frame));
        });

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

const char* LaserScanDisplay::render_style_name(RenderStyle style)
{
    return style == RenderStyle::Lines ? "lines" : "points";
}

const char* LaserScanDisplay::color_mode_name(ColorMode mode)
{
    switch (mode)
    {
        case ColorMode::Flat:
            return "flat";
        case ColorMode::Range:
            return "range";
        case ColorMode::Intensity:
            return "intensity";
    }
    return "flat";
}

}   // namespace spectra::adapters::ros2
