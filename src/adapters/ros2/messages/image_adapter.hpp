#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "scene/scene_geometry.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <sensor_msgs/msg/compressed_image.hpp>
    #include <sensor_msgs/msg/image.hpp>
#endif

namespace spectra::adapters::ros2
{

// A decoded image message.  `image` holds every pixel as RGBA8; it is null when
// the message cannot be shown, and `warning` then says why.
struct ImageFrame
{
    std::string topic;
    std::string frame_id;
    std::string encoding;
    uint64_t    stamp_ns{0};
    uint32_t    width{0};
    uint32_t    height{0};
    bool        supported_encoding{false};
    bool        is_color{false};

    // Of the shown pixels, 0..255.
    double min_intensity{0.0};
    double max_intensity{0.0};
    double mean_intensity{0.0};

    // Depth images are scaled to this range of valid values (0 and NaN mean "no
    // measurement" and are black).
    std::optional<double> range_min;
    std::optional<double> range_max;

    std::string                           warning;
    std::shared_ptr<const SceneImageData> image;
};

// The depth values that are shown as dark grey and as white.
struct DepthScale
{
    // Follow the values of the images, slowly: with the range of each single image, the
    // still parts of a scene would flicker whenever something moves through it.
    bool automatic{true};
    // Of the last image, or set by the user when not automatic.  Metres for 32FC1, the
    // numbers of the message for 16 bits (mostly millimetres).
    std::optional<double> min;
    std::optional<double> max;

    // The range for an image with valid values from `image_min` to `image_max`.
    void follow(double image_min, double image_max);
};

// Pixels as they are in a sensor_msgs/Image.
struct ImageView
{
    const uint8_t*   data{nullptr};
    size_t           size{0};
    uint32_t         width{0};
    uint32_t         height{0};
    size_t           step{0};   // bytes per row
    std::string_view encoding;
    bool             big_endian{false};
};

// Decodes to RGBA8 and fills everything in the frame except topic, frame_id and
// stamp_ns.  `scale` is for depth images and is kept from one image to the next;
// without it each image uses its own range.
//
// Encodings: rgb8, bgr8, rgba8, bgra8, mono8, 8UC1, 8UC3 (as BGR), 8UC4 (as
// BGRA), mono16, 16UC1, 32FC1, yuv422 / uyvy, yuv422_yuy2 / yuyv,
// bayer_{rggb,bggr,gbrg,grbg}8.
void decode_raw_image(const ImageView& view, ImageFrame& frame, DepthScale* scale = nullptr);

// The same for a JPEG or PNG file.  `format` is the format field of
// sensor_msgs/CompressedImage.
void decode_compressed_image(const uint8_t*     data,
                             size_t             size,
                             const std::string& format,
                             ImageFrame&        frame,
                             DepthScale*        scale = nullptr);

#ifdef SPECTRA_USE_ROS2
// `encoding_override` replaces the encoding of the message; "jpeg" and "png"
// take the data as a compressed file.  Returns nullopt for a message without
// pixels.
std::optional<ImageFrame> adapt_image_message(const sensor_msgs::msg::Image& message,
                                              const std::string&             topic,
                                              const std::string&             encoding_override = {},
                                              DepthScale*                    scale = nullptr);
std::optional<ImageFrame> adapt_compressed_image_message(
    const sensor_msgs::msg::CompressedImage& message,
    const std::string&                       topic,
    DepthScale*                              scale = nullptr);
#endif

}   // namespace spectra::adapters::ros2
