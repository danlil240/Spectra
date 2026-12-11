#include "display/image_display.hpp"

#include <algorithm>
#include <cstdio>
#include <format>
#include <optional>
#include <utility>

#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{
#ifdef SPECTRA_USE_IMGUI
// The whole picture, as large as fits and centred.
void draw_picture(const ImageFrame& frame, SceneResourceId id, SceneImageStore* images)
{
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 1.0f || avail.y < 1.0f)
        return;

    const float  width  = static_cast<float>(frame.width);
    const float  height = static_cast<float>(frame.height);
    const float  scale  = std::min(avail.x / width, avail.y / height);
    const ImVec2 size{std::max(1.0f, width * scale), std::max(1.0f, height * scale)};
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail.x - size.x) * 0.5f));

    uint64_t texture = 0;
    if (images)
    {
        images->request(id, frame.image);
        texture = images->imgui_texture_id(id.key);
    }
    // The texture exists one frame after its first request.
    if (texture != 0)
        ImGui::Image(static_cast<ImTextureID>(texture), size);
    else
        ImGui::Dummy(size);
}
#endif
}   // namespace

ImageDisplay::ImageDisplay()
{
    set_topic("/image");
}

void ImageDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for image topic";
}

void ImageDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    image_subscription_.reset();
    compressed_subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void ImageDisplay::on_destroy()
{
    on_disable();
    clear_playback();
}

void ImageDisplay::clear_playback()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.reset();
    pose_.reset();
#ifdef SPECTRA_USE_ROS2
    raw_image_.reset();
    raw_compressed_.reset();
#endif
    built_frame_.reset();
    entity_.reset();
}

void ImageDisplay::on_update(float)
{
    ensure_subscription();

    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (latest_frame_)
    {
        pose_.resolve(tf_buffer_,
                      fixed_frame_,
                      latest_frame_->frame_id,
                      use_message_stamp_ ? latest_frame_->stamp_ns : 0);
    }
    if (status_ == DisplayStatus::Disabled)
        return;

    if (!latest_frame_)
    {
        status_ = DisplayStatus::Warn;
        status_text_ =
            subscribed_topic_.empty() ? "Waiting for image topic" : "Subscribed, no image received";
        return;
    }

    if (!latest_frame_->image)
    {
        status_ = DisplayStatus::Error;
        status_text_ =
            latest_frame_->warning.empty() ? "Unsupported image encoding" : latest_frame_->warning;
        return;
    }

    status_      = DisplayStatus::Ok;
    status_text_ = std::format("{}x{} {}",
                               latest_frame_->width,
                               latest_frame_->height,
                               latest_frame_->encoding);
    if (mode_ != Mode::Panel2D)
        apply_pose_problem(pose_.problem());
}

void ImageDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_ || mode_ == Mode::Panel2D)
        return;

    std::shared_ptr<const ImageFrame> frame;
    SceneResourceId                   id;
    spectra::Transform                transform;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!latest_frame_ || !latest_frame_->image || !pose_.valid())
            return;
        frame     = latest_frame_;
        id        = image_id_;
        transform = pose_.transform();
    }

    if (frame != built_frame_ || mode_ != built_mode_ || topic_ != built_topic_)
    {
        built_frame_ = frame;
        built_mode_  = mode_;
        built_topic_ = topic_;
        rebuild_entity(*frame, id);
    }
    entity_->transform = transform;
    scene.add_entity(entity_);
}

void ImageDisplay::rebuild_entity(const ImageFrame& frame, SceneResourceId id)
{
    const double aspect = static_cast<double>(frame.width) / static_cast<double>(frame.height);

    entity_               = std::make_shared<SceneEntity>();
    entity_->type         = "image";
    entity_->label        = topic_.empty() ? display_name() : topic_;
    entity_->display_name = display_name();
    entity_->topic        = frame.topic;
    entity_->frame_id     = frame.frame_id;
    entity_->scale        = {aspect, 1.0, 1.0};
    entity_->stamp_ns     = frame.stamp_ns;
    entity_->billboard    = SceneBillboard{aspect, 1.0};
    entity_->image        = SceneImage{id, frame.image, false};
    entity_->properties   = {
        {"mode", mode_name(mode_)},
        {"encoding", frame.encoding},
        {"resolution", std::format("{}x{}", frame.width, frame.height)},
        {"mean_intensity", std::to_string(frame.mean_intensity)},
    };
}

void ImageDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    const char* modes[]      = {"2D Panel", "3D Billboard", "Panel + Billboard"};
    int         current_mode = static_cast<int>(mode_);
    if (ImGui::Combo("Mode", &current_mode, modes, 3))
        mode_ = static_cast<Mode>(current_mode);

    const char* encodings[]   = {"Auto", "rgb8", "bgr8", "mono8", "jpeg", "png"};
    int         encoding_mode = static_cast<int>(encoding_override_);
    if (ImGui::Combo("Encoding", &encoding_mode, encodings, 6))
    {
        {
            std::lock_guard<std::mutex> lock(frame_mutex_);
            encoding_override_ = static_cast<EncodingOverride>(encoding_mode);
        }
        decode_latest_message();
    }

    ImGui::Checkbox("Image Window", &panel_visible_);
    bool use_message_stamp = use_message_stamp_;
    if (ImGui::Checkbox("Use Message Stamp", &use_message_stamp))
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        use_message_stamp_ = use_message_stamp;
    }

    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Encoding: %s", frame->encoding.c_str());
        ImGui::Text("Resolution: %ux%u", frame->width, frame->height);
        ImGui::Text("Mean intensity: %.1f", frame->mean_intensity);
        if (frame->range_min && frame->range_max)
            ImGui::Text("Value range: %.3f .. %.3f", *frame->range_min, *frame->range_max);
        if (!frame->warning.empty())
            ImGui::TextWrapped("Warning: %s", frame->warning.c_str());
    }
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void ImageDisplay::draw_auxiliary_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext() || !enabled_ || !panel_visible_)
        return;
    if (mode_ != Mode::Panel2D && mode_ != Mode::PanelAndBillboard)
        return;

    std::string window_name = display_name();
    if (!topic_.empty())
        window_name += " [" + topic_ + "]";

    const float unit = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(unit * 32.0f, unit * 28.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(window_name.c_str(), &panel_visible_))
    {
        ImGui::End();
        return;
    }

    std::shared_ptr<const ImageFrame> frame;
    SceneResourceId                   id;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        frame = latest_frame_;
        id    = image_id_;
    }
    if (!frame)
    {
        ImGui::TextDisabled("No image received.");
    }
    else if (!frame->image)
    {
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                           "%s",
                           frame->warning.c_str());
    }
    else
    {
        ImGui::Text("%ux%u  %s", frame->width, frame->height, frame->encoding.c_str());
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
        ImGui::Separator();
        draw_picture(*frame, id, images_);
    }

    ImGui::End();
#endif
}

void ImageDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    subscribe_retry_.request();
}

std::string ImageDisplay::serialize_config_blob() const
{
    return std::format("topic={};mode={};encoding_override={};panel_visible={};preview_max_dim={};"
                       "use_message_stamp={}",
                       topic_,
                       static_cast<int>(mode_),
                       static_cast<int>(encoding_override_),
                       panel_visible_ ? 1 : 0,
                       preview_max_dim_,
                       use_message_stamp_ ? 1 : 0);
}

void ImageDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    char       topic[256]            = {};
    int        mode                  = static_cast<int>(mode_);
    int        encoding_override     = static_cast<int>(encoding_override_);
    int        panel_visible         = panel_visible_ ? 1 : 0;
    unsigned   preview_max_dim       = preview_max_dim_;
    int        use_message_stamp     = use_message_stamp_ ? 1 : 0;
    const bool has_encoding_override = blob.find("encoding_override=") != std::string::npos;
    if (has_encoding_override
        && std::sscanf(
               blob.c_str(),
               "topic=%255[^;];mode=%d;encoding_override=%d;panel_visible=%d;preview_max_dim=%u;"
               "use_message_stamp=%d",
               topic,
               &mode,
               &encoding_override,
               &panel_visible,
               &preview_max_dim,
               &use_message_stamp)
               >= 1)
    {
        set_topic(topic);
        mode_              = static_cast<Mode>(std::clamp(mode, 0, 2));
        encoding_override_ = static_cast<EncodingOverride>(std::clamp(encoding_override, 0, 5));
        panel_visible_     = panel_visible != 0;
        preview_max_dim_   = std::clamp(preview_max_dim, 16u, 96u);
        use_message_stamp_ = use_message_stamp != 0;
    }
    else if (std::sscanf(blob.c_str(),
                         "topic=%255[^;];mode=%d;panel_visible=%d;preview_max_dim=%u;"
                         "use_message_stamp=%d",
                         topic,
                         &mode,
                         &panel_visible,
                         &preview_max_dim,
                         &use_message_stamp)
             >= 1)
    {
        set_topic(topic);
        mode_              = static_cast<Mode>(std::clamp(mode, 0, 2));
        panel_visible_     = panel_visible != 0;
        preview_max_dim_   = std::clamp(preview_max_dim, 16u, 96u);
        use_message_stamp_ = use_message_stamp != 0;
    }
}

void ImageDisplay::ingest_image_frame(ImageFrame frame)
{
    auto               shared  = std::make_shared<const ImageFrame>(std::move(frame));
    const FrameContext context = message_frame_context();

    std::lock_guard<std::mutex> lock(frame_mutex_);
    pose_.resolve(context.tf_buffer,
                  context.fixed_frame,
                  shared->frame_id,
                  use_message_stamp_ ? shared->stamp_ns : 0);
    latest_frame_ = std::move(shared);
    ++image_id_.generation;
}

std::shared_ptr<const ImageFrame> ImageDisplay::latest_frame() const
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    return latest_frame_;
}

void ImageDisplay::ensure_subscription()
{
#ifdef SPECTRA_USE_ROS2
    if (!subscribe_retry_.due())
        return;

    image_subscription_.reset();
    compressed_subscription_.reset();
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

    const auto qos = rclcpp::QoS(rclcpp::KeepLast(2)).best_effort();
    if (info.types.front() == "sensor_msgs/msg/Image")
    {
        image_subscription_ = node_->create_subscription<sensor_msgs::msg::Image>(
            topic_,
            qos,
            [this, topic = topic_](sensor_msgs::msg::Image::ConstSharedPtr msg)
            {
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    raw_image_ = std::move(msg);
                    raw_compressed_.reset();
                    raw_topic_ = topic;
                }
                decode_latest_message();
            });
    }
    else if (info.types.front() == "sensor_msgs/msg/CompressedImage")
    {
        compressed_subscription_ = node_->create_subscription<sensor_msgs::msg::CompressedImage>(
            topic_,
            qos,
            [this, topic = topic_](sensor_msgs::msg::CompressedImage::ConstSharedPtr msg)
            {
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    raw_compressed_ = std::move(msg);
                    raw_image_.reset();
                    raw_topic_ = topic;
                }
                decode_latest_message();
            });
    }
    else
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

void ImageDisplay::decode_latest_message()
{
#ifdef SPECTRA_USE_ROS2
    sensor_msgs::msg::Image::ConstSharedPtr           image;
    sensor_msgs::msg::CompressedImage::ConstSharedPtr compressed;
    std::string                                       topic;
    std::string                                       encoding;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        image      = raw_image_;
        compressed = raw_compressed_;
        topic      = raw_topic_;
        if (encoding_override_ != EncodingOverride::Auto)
            encoding = encoding_override_name(encoding_override_);
    }

    // A compressed file names its own encoding, so the override does not apply.
    std::optional<ImageFrame> frame;
    if (image)
        frame = adapt_image_message(*image, topic, encoding);
    else if (compressed)
        frame = adapt_compressed_image_message(*compressed, topic);
    if (frame)
        ingest_image_frame(std::move(*frame));
#endif
}

const char* ImageDisplay::mode_name(Mode mode)
{
    switch (mode)
    {
        case Mode::Panel2D:
            return "panel";
        case Mode::Billboard3D:
            return "billboard";
        case Mode::PanelAndBillboard:
            return "panel+billboard";
    }
    return "panel";
}

const char* ImageDisplay::encoding_override_name(EncodingOverride mode)
{
    switch (mode)
    {
        case EncodingOverride::Auto:
            return "auto";
        case EncodingOverride::Rgb8:
            return "rgb8";
        case EncodingOverride::Bgr8:
            return "bgr8";
        case EncodingOverride::Mono8:
            return "mono8";
        case EncodingOverride::Jpeg:
            return "jpeg";
        case EncodingOverride::Png:
            return "png";
    }
    return "auto";
}

}   // namespace spectra::adapters::ros2
