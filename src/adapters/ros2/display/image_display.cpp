#include "display/image_display.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "display/config_blob.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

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
    subscription_.enable(context.node);
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for image topic";
}

void ImageDisplay::on_disable()
{
    subscription_.disable();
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
    raw_image_.reset();
    raw_compressed_.reset();
    if (depth_scale_.automatic)
        depth_scale_ = {};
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

    DisplayFacts facts;
    subscription_.describe(facts);
    facts.expected = "image";
    facts.has_data = latest_frame_ != nullptr;
    if (latest_frame_)
    {
        facts.data_unusable = !latest_frame_->image;
        facts.data_problem  = latest_frame_->warning;
        if (facts.data_unusable && facts.data_problem.empty())
            facts.data_problem = "Unsupported image encoding";
        facts.summary = std::format("{}x{} {}",
                                    latest_frame_->width,
                                    latest_frame_->height,
                                    latest_frame_->encoding);
        if (mode_ != Mode::Panel2D)
            facts.pose_problem = pose_.problem();
    }
    show_state(std::move(facts));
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
        {
            ImGui::Text("Value range: %.3f .. %.3f", *frame->range_min, *frame->range_max);
            DepthScale scale;
            {
                std::lock_guard<std::mutex> lock(frame_mutex_);
                scale = depth_scale_;
            }
            // Ticking the box off starts at the range that is on screen.
            bool   changed = ImGui::Checkbox("Automatic depth range", &scale.automatic);
            double range[] = {scale.min.value_or(*frame->range_min),
                              scale.max.value_or(*frame->range_max)};
            ImGui::BeginDisabled(scale.automatic);
            if (ImGui::InputScalarN("Dark to white",
                                    ImGuiDataType_Double,
                                    range,
                                    2,
                                    nullptr,
                                    nullptr,
                                    "%.3f"))
            {
                changed   = true;
                scale.min = range[0];
                scale.max = range[1];
            }
            ImGui::EndDisabled();
            if (changed)
            {
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    depth_scale_ = scale;
                }
                decode_latest_message();
            }
        }
        if (!frame->warning.empty())
            ImGui::TextWrapped("Warning: %s", frame->warning.c_str());
    }
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void ImageDisplay::draw_auxiliary_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext() || !shows_window())
        return;

    // The identity of the window is the display's: neither another topic nor a second
    // display of the same topic changes its place.
    std::string window_name = display_name();
    if (!topic_.empty())
        window_name += " [" + topic_ + "]";
    window_name += "###image_display_" + std::to_string(image_id_.key);

    const float          unit = ImGui::GetFontSize();
    const ImGuiViewport& main = *ImGui::GetMainViewport();
    if (window_place_ && !window_placed_)
    {
        const auto& [x, y, width, height] = *window_place_;
        const ImVec2 size{std::max(static_cast<float>(width), unit * 8.0f),
                          std::max(static_cast<float>(height), unit * 8.0f)};
        const auto   inside = [](int position, float extent, float room)
        { return std::clamp(static_cast<float>(position), 0.0f, std::max(0.0f, room - extent)); };
        ImGui::SetNextWindowSize(size);
        ImGui::SetNextWindowPos(ImVec2(main.Pos.x + inside(x, size.x, main.Size.x),
                                       main.Pos.y + inside(y, size.y, main.Size.y)));
    }
    else
    {
        // In the middle, clear of the side panels.
        const float step = static_cast<float>(image_id_.key % 6) * unit * 1.5f;
        ImGui::SetNextWindowSize(ImVec2(unit * 32.0f, unit * 28.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(
            ImVec2(main.GetWorkCenter().x + step, main.GetWorkCenter().y + step),
            ImGuiCond_FirstUseEver,
            ImVec2(0.5f, 0.5f));
    }
    window_placed_  = true;
    const bool open = ImGui::Begin(window_name.c_str(), &panel_visible_);
    if (!ImGui::IsWindowDocked() && !ImGui::IsWindowCollapsed())
    {
        const ImVec2 pos  = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        window_place_     = {static_cast<int>(pos.x - main.Pos.x),
                             static_cast<int>(pos.y - main.Pos.y),
                             static_cast<int>(size.x),
                             static_cast<int>(size.y)};
    }
    if (dock_attempts_ && dock_current_window(*dock_place_, (*dock_attempts_)++))
        dock_attempts_.reset();
    if (!dock_attempts_)
        dock_place_ = current_window_dock_place(dock_place_);
    if (!open)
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
        if (const auto silent = subscription_.silent_for())
        {
            ImGui::SameLine();
            ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                               "No data for %.0f s",
                               *silent);
        }
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
        ImGui::Separator();
        draw_picture(*frame, id, images_);
    }

    ImGui::End();
#endif
}

void ImageDisplay::set_topic(const std::string& topic)
{
    if (topic == topic_)
        return;
    subscription_.restart();
    topic_ = topic;
    clear_playback();
}

std::string ImageDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("mode", static_cast<int>(mode_));
    out.set("encoding_override", static_cast<int>(encoding_override_));
    out.set("panel_visible", panel_visible_);
    out.set("preview_max_dim", preview_max_dim_);
    out.set("use_message_stamp", use_message_stamp_);
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!depth_scale_.automatic && depth_scale_.min && depth_scale_.max)
        {
            out.set("depth_min", static_cast<float>(*depth_scale_.min));
            out.set("depth_max", static_cast<float>(*depth_scale_.max));
        }
    }
    if (window_place_)
    {
        out.set("window_x", (*window_place_)[0]);
        out.set("window_y", (*window_place_)[1]);
        out.set("window_width", (*window_place_)[2]);
        out.set("window_height", (*window_place_)[3]);
    }
#ifdef SPECTRA_USE_IMGUI
    if (dock_place_)
        dock_place_->write(out);
#endif
    return out.text();
}

void ImageDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic             = topic_;
    int                mode              = static_cast<int>(mode_);
    int                encoding_override = static_cast<int>(encoding_override_);
    in.get("topic", topic);
    in.get("mode", mode, 0, 2);
    in.get("encoding_override", encoding_override, 0, 5);
    in.get("panel_visible", panel_visible_);
    in.get("preview_max_dim", preview_max_dim_, 16, 96);

    constexpr int      kFar      = 100'000;
    constexpr float    kFarDepth = 1e9f;
    std::array<int, 4> place{};
    if (in.get("window_x", place[0], 0, kFar) && in.get("window_y", place[1], 0, kFar)
        && in.get("window_width", place[2], 1, kFar) && in.get("window_height", place[3], 1, kFar))
    {
        window_place_  = place;
        window_placed_ = false;
    }
#ifdef SPECTRA_USE_IMGUI
    dock_place_ = WindowDockPlace::read(in);
    dock_attempts_.reset();
    if (dock_place_)
        dock_attempts_ = 0;
#endif

    set_topic(topic);
    mode_ = static_cast<Mode>(mode);
    std::lock_guard<std::mutex> lock(frame_mutex_);
    encoding_override_ = static_cast<EncodingOverride>(encoding_override);
    in.get("use_message_stamp", use_message_stamp_);
    float depth_min = 0.0f;
    float depth_max = 0.0f;
    if (in.get("depth_min", depth_min, -kFarDepth, kFarDepth)
        && in.get("depth_max", depth_max, -kFarDepth, kFarDepth))
        depth_scale_ = {false, depth_min, depth_max};
}

void ImageDisplay::ingest_message(const std::string&                             topic,
                                  const sensor_msgs::msg::Image::ConstSharedPtr& message)
{
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        raw_image_ = message;
        raw_compressed_.reset();
        raw_topic_ = topic;
    }
    decode_latest_message();
}

void ImageDisplay::ingest_message(const std::string&                                       topic,
                                  const sensor_msgs::msg::CompressedImage::ConstSharedPtr& message)
{
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        raw_compressed_ = message;
        raw_image_.reset();
        raw_topic_ = topic;
    }
    decode_latest_message();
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
    const auto type = subscription_.due(topic_discovery_, topic_, compatible_message_types());
    if (!type)
        return;

    if (*type == "sensor_msgs/msg/Image")
    {
        subscription_.subscribe<sensor_msgs::msg::Image>(
            topic_,
            2,
            [this, topic = topic_](const sensor_msgs::msg::Image::ConstSharedPtr& msg)
            { ingest_message(topic, msg); });
    }
    else
    {
        subscription_.subscribe<sensor_msgs::msg::CompressedImage>(
            topic_,
            2,
            [this, topic = topic_](const sensor_msgs::msg::CompressedImage::ConstSharedPtr& msg)
            { ingest_message(topic, msg); });
    }
}

void ImageDisplay::decode_latest_message()
{
    sensor_msgs::msg::Image::ConstSharedPtr           image;
    sensor_msgs::msg::CompressedImage::ConstSharedPtr compressed;
    std::string                                       topic;
    std::string                                       encoding;
    DepthScale                                        scale;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        image      = raw_image_;
        compressed = raw_compressed_;
        topic      = raw_topic_;
        scale      = depth_scale_;
        if (encoding_override_ != EncodingOverride::Auto)
            encoding = encoding_override_name(encoding_override_);
    }

    // A compressed file names its own encoding, so the override does not apply.
    std::optional<ImageFrame> frame;
    if (image)
        frame = adapt_image_message(*image, topic, encoding, &scale);
    else if (compressed)
        frame = adapt_compressed_image_message(*compressed, topic, &scale);
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (depth_scale_.automatic && scale.automatic)
            depth_scale_ = scale;
    }
    if (frame)
        ingest_image_frame(std::move(*frame));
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
