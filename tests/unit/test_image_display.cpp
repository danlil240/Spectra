// Phase 4 image adapter + display tests.

#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sensor_msgs/msg/compressed_image.hpp>
#include <sensor_msgs/msg/image.hpp>

#include "display/image_display.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

#include "stb_image_write.h"

using namespace spectra::adapters::ros2;

namespace
{
sensor_msgs::msg::Image make_rgb_image()
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id      = "camera";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 500;
    msg.width                = 2;
    msg.height               = 1;
    msg.encoding             = "rgb8";
    msg.step                 = 6;
    msg.data                 = {
        255,
        0,
        0,
        0,
        255,
        0,
    };
    return msg;
}

TransformStamp make_tf(const std::string& parent,
                       const std::string& child,
                       double             tx,
                       uint64_t           recv_ns)
{
    TransformStamp stamp;
    stamp.parent_frame = parent;
    stamp.child_frame  = child;
    stamp.tx           = tx;
    stamp.qw           = 1.0;
    stamp.recv_ns      = recv_ns;
    stamp.stamp_ns     = recv_ns;
    return stamp;
}
}   // namespace

TEST(ImageAdapter, DecodesPixelsAndIntensityStats)
{
    const auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->supported_encoding);
    EXPECT_EQ(frame->width, 2u);
    EXPECT_EQ(frame->height, 1u);
    ASSERT_TRUE(frame->image);
    EXPECT_EQ(frame->image->width, 2u);
    EXPECT_EQ(frame->image->height, 1u);
    ASSERT_EQ(frame->image->rgba.size(), 8u);
    EXPECT_EQ(frame->image->rgba[0], 255u);
    EXPECT_EQ(frame->image->rgba[1], 0u);
    EXPECT_EQ(frame->image->rgba[4], 0u);
    EXPECT_GT(frame->mean_intensity, 0.0);
}

TEST(ImageDisplay, BillboardEntityResolvesIntoFixedFrame)
{
    TfBuffer buffer;
    buffer.inject_transform(make_tf("world", "camera", 2.0, 500));

    ImageDisplay   display;
    DisplayContext context;
    context.fixed_frame = "world";
    context.tf_buffer   = &buffer;
    display.on_enable(context);
    display.deserialize_config_blob(
        "topic=/image;mode=1;panel_visible=1;preview_max_dim=32;use_message_stamp=1");

    auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    display.ingest_image_frame(*frame);
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 1u);
    const auto& entity = scene.entities().front();
    EXPECT_EQ(entity.type, "image");
    EXPECT_DOUBLE_EQ(entity.transform.translation.x, 2.0);
    EXPECT_EQ(entity.frame_id, "camera");
    ASSERT_TRUE(entity.billboard.has_value());
    EXPECT_DOUBLE_EQ(entity.billboard->width, 2.0);
    EXPECT_DOUBLE_EQ(entity.billboard->height, 1.0);
}

// --- Phase 6 expanded coverage ---

TEST(ImageAdapter, Bgr8EncodingSwizzle)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id      = "camera";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;
    msg.width                = 1;
    msg.height               = 1;
    msg.encoding             = "bgr8";
    msg.step                 = 3;
    msg.data                 = {100, 150, 200};   // B=100, G=150, R=200

    const auto frame = adapt_image_message(msg, "/image");
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->supported_encoding);
    ASSERT_EQ(frame->image->rgba.size(), 4u);
    // RGBA should be (R=200, G=150, B=100, A=255)
    EXPECT_EQ(frame->image->rgba[0], 200u);
    EXPECT_EQ(frame->image->rgba[1], 150u);
    EXPECT_EQ(frame->image->rgba[2], 100u);
    EXPECT_EQ(frame->image->rgba[3], 255u);
}

TEST(ImageAdapter, Mono8EncodingGrayscale)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id      = "camera";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;
    msg.width                = 2;
    msg.height               = 1;
    msg.encoding             = "mono8";
    msg.step                 = 2;
    msg.data                 = {0, 128};

    const auto frame = adapt_image_message(msg, "/image");
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->supported_encoding);
    ASSERT_EQ(frame->image->rgba.size(), 8u);
    // First pixel: gray 0 -> (0, 0, 0, 255)
    EXPECT_EQ(frame->image->rgba[0], 0u);
    EXPECT_EQ(frame->image->rgba[1], 0u);
    EXPECT_EQ(frame->image->rgba[2], 0u);
    EXPECT_EQ(frame->image->rgba[3], 255u);
    // Second pixel: gray 128 -> (128, 128, 128, 255)
    EXPECT_EQ(frame->image->rgba[4], 128u);
    EXPECT_EQ(frame->image->rgba[5], 128u);
    EXPECT_EQ(frame->image->rgba[6], 128u);
}

TEST(ImageAdapter, Rgba8EncodingPassThrough)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id      = "camera";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;
    msg.width                = 1;
    msg.height               = 1;
    msg.encoding             = "rgba8";
    msg.step                 = 4;
    msg.data                 = {10, 20, 30, 128};

    const auto frame = adapt_image_message(msg, "/image");
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->supported_encoding);
    ASSERT_EQ(frame->image->rgba.size(), 4u);
    EXPECT_EQ(frame->image->rgba[0], 10u);
    EXPECT_EQ(frame->image->rgba[1], 20u);
    EXPECT_EQ(frame->image->rgba[2], 30u);
    EXPECT_EQ(frame->image->rgba[3], 128u);
}

TEST(ImageDisplay, ConfigBlobRoundTrip)
{
    ImageDisplay display;
    display.deserialize_config_blob(
        "topic=/cam/image;mode=2;panel_visible=0;preview_max_dim=64;use_message_stamp=0");

    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("topic=/cam/image"), std::string::npos);
    EXPECT_NE(blob.find("mode=2"), std::string::npos);
    EXPECT_NE(blob.find("panel_visible=0"), std::string::npos);
    EXPECT_NE(blob.find("preview_max_dim=64"), std::string::npos);
    EXPECT_NE(blob.find("use_message_stamp=0"), std::string::npos);
}

TEST(ImageDisplay, ConfigBlobEmptyNoOp)
{
    ImageDisplay display;
    display.deserialize_config_blob("");
    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("mode=0"), std::string::npos);
}

TEST(ImageDisplay, LatestFrameReturnsIngested)
{
    ImageDisplay   display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.on_enable(context);

    EXPECT_FALSE(display.latest_frame());

    auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    display.ingest_image_frame(*frame);

    ASSERT_TRUE(display.latest_frame());
    EXPECT_EQ(display.latest_frame()->width, 2u);
}

// --- Phase 6 further expanded coverage ---

TEST(ImageAdapter, Depth16EncodingDecoded)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id      = "camera";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;
    msg.width                = 2;
    msg.height               = 1;
    msg.encoding             = "16UC1";
    msg.step                 = 4;
    msg.is_bigendian         = false;
    // 16-bit values: 0 and 65535 (max)
    msg.data = {0, 0, 0xFF, 0xFF};

    const auto frame = adapt_image_message(msg, "/depth");
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->supported_encoding);
    ASSERT_EQ(frame->image->rgba.size(), 8u);
    // Zero means no measurement.
    EXPECT_EQ(frame->image->rgba[0], 0u);
    EXPECT_EQ(frame->image->rgba[4], 255u);
}

TEST(ImageAdapter, UnsupportedEncodingReturnsWarning)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id = "camera";
    msg.width           = 2;
    msg.height          = 1;
    msg.encoding        = "rgb16f";
    msg.step            = 2;
    msg.data            = {10, 20};

    const auto frame = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame.has_value());
    EXPECT_FALSE(frame->supported_encoding);
    EXPECT_NE(frame->warning.find("Unsupported"), std::string::npos);
}

TEST(ImageAdapter, EmptyImageReturnsNullopt)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id = "camera";
    msg.width           = 0;
    msg.height          = 0;
    msg.encoding        = "rgb8";
    msg.step            = 0;

    const auto frame = adapt_image_message(msg, "/cam");
    EXPECT_FALSE(frame.has_value());
}

TEST(ImageAdapter, ZeroWidthReturnsNullopt)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id = "camera";
    msg.width           = 0;
    msg.height          = 1;
    msg.encoding        = "rgb8";
    msg.step            = 0;
    msg.data            = {};

    const auto frame = adapt_image_message(msg, "/cam");
    EXPECT_FALSE(frame.has_value());
}

TEST(ImageAdapter, KeepsFullResolution)
{
    sensor_msgs::msg::Image msg;
    msg.header.frame_id = "camera";
    msg.width           = 640;
    msg.height          = 480;
    msg.encoding        = "rgb8";
    msg.step            = 640 * 3;
    msg.data.resize(msg.step * msg.height, 128u);

    const auto frame = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame.has_value());
    ASSERT_TRUE(frame->image);
    EXPECT_EQ(frame->image->width, 640u);
    EXPECT_EQ(frame->image->height, 480u);
    EXPECT_EQ(frame->image->rgba.size(), 640u * 480u * 4u);
}

TEST(ImageAdapter, TruncatedDataIsReported)
{
    auto msg = make_rgb_image();
    msg.data.resize(4);
    const auto frame = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame.has_value());
    EXPECT_FALSE(frame->image);
    EXPECT_FALSE(frame->warning.empty());
}

TEST(ImageAdapter, IntensityStatsComputed)
{
    const auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    // Red pixel: (255+0+0)/3 = 85, Green pixel: (0+255+0)/3 = 85
    EXPECT_NEAR(frame->min_intensity, 85.0, 0.5);
    EXPECT_NEAR(frame->max_intensity, 85.0, 0.5);
    EXPECT_NEAR(frame->mean_intensity, 85.0, 0.5);
}

TEST(ImageAdapter, StampConversion)
{
    auto msg                 = make_rgb_image();
    msg.header.stamp.sec     = 7;
    msg.header.stamp.nanosec = 999;

    const auto frame = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->stamp_ns, 7'000'000'999ULL);
}

TEST(ImageAdapter, FrameIdPreserved)
{
    auto msg            = make_rgb_image();
    msg.header.frame_id = "front_camera";
    const auto frame    = adapt_image_message(msg, "/front");
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->frame_id, "front_camera");
    EXPECT_EQ(frame->topic, "/front");
}

TEST(ImageAdapter, IsColorFlagCorrect)
{
    auto       msg       = make_rgb_image();
    const auto frame_rgb = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame_rgb.has_value());
    EXPECT_TRUE(frame_rgb->is_color);

    msg.encoding          = "mono8";
    msg.step              = 2;
    msg.data              = {128, 64};
    const auto frame_mono = adapt_image_message(msg, "/cam");
    ASSERT_TRUE(frame_mono.has_value());
    EXPECT_FALSE(frame_mono->is_color);
}

TEST(ImageDisplay, DisabledDisplayDoesNotSubmit)
{
    ImageDisplay   display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.on_enable(context);
    display.set_enabled(false);

    auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    display.ingest_image_frame(*frame);
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entity_count(), 0u);
}

TEST(ImageDisplay, TopicSetViaConfig)
{
    ImageDisplay display;
    display.deserialize_config_blob(
        "topic=/webcam/image;mode=0;panel_visible=1;preview_max_dim=48;use_message_stamp=0");
    EXPECT_EQ(display.topic(), "/webcam/image");
}

TEST(ImageDisplay, EncodingOverrideRoundTripInConfigBlob)
{
    ImageDisplay display;
    display.deserialize_config_blob(
        "topic=/cam;mode=0;encoding_override=4;panel_visible=1;preview_max_dim=48;"
        "use_message_stamp=1");
    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("encoding_override=4"), std::string::npos);
}

TEST(ImageDisplay, EncodingOverrideReDecodesCachedRgbWithoutResubscribe)
{
    ImageDisplay   display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.on_enable(context);
    display.deserialize_config_blob(
        "topic=/image;mode=0;encoding_override=0;panel_visible=1;preview_max_dim=16;"
        "use_message_stamp=1");

    auto frame = adapt_image_message(make_rgb_image(), "/image");
    ASSERT_TRUE(frame.has_value());
    display.ingest_image_frame(*frame);
    ASSERT_TRUE(display.latest_frame());
    EXPECT_EQ(display.latest_frame()->encoding, "rgb8");
}

// --- Encodings ---

namespace
{
ImageFrame decode(const std::string&          encoding,
                  uint32_t                    width,
                  uint32_t                    height,
                  const std::vector<uint8_t>& data,
                  bool                        big_endian = false,
                  size_t                      step       = 0)
{
    ImageView view;
    view.data       = data.data();
    view.size       = data.size();
    view.width      = width;
    view.height     = height;
    view.step       = step != 0 ? step : data.size() / height;
    view.encoding   = encoding;
    view.big_endian = big_endian;
    ImageFrame frame;
    decode_raw_image(view, frame);
    return frame;
}

std::vector<int> pixel(const ImageFrame& frame, size_t index)
{
    if (!frame.image)
        return {};
    const uint8_t* p = &frame.image->rgba[index * 4];
    return {p[0], p[1], p[2], p[3]};
}

void expect_near(const std::vector<int>& actual, const std::vector<int>& expected, int tolerance)
{
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "channel " << i;
}

std::vector<uint8_t> float_bytes(const std::vector<float>& values, bool big_endian)
{
    std::vector<uint8_t> bytes;
    for (const float value : values)
    {
        const auto bits = std::bit_cast<uint32_t>(value);
        for (int i = 0; i < 4; ++i)
            bytes.push_back(static_cast<uint8_t>(bits >> (big_endian ? 24 - 8 * i : 8 * i)));
    }
    return bytes;
}

std::vector<uint8_t> png(int width, int height, int channels, const std::vector<uint8_t>& pixels)
{
    std::vector<uint8_t> file;
    stbi_write_png_to_func(
        [](void* context, void* data, int size)
        {
            const auto* bytes = static_cast<const uint8_t*>(data);
            auto*       out   = static_cast<std::vector<uint8_t>*>(context);
            out->insert(out->end(), bytes, bytes + size);
        },
        &file,
        width,
        height,
        channels,
        pixels.data(),
        width * channels);
    return file;
}
}   // namespace

TEST(ImageDecoder, Bgra8)
{
    EXPECT_EQ(pixel(decode("bgra8", 1, 1, {1, 2, 3, 4}), 0), (std::vector<int>{3, 2, 1, 4}));
}

TEST(ImageDecoder, RowPaddingIsSkipped)
{
    const auto frame = decode("mono8", 1, 2, {10, 0, 0, 0, 20}, false, 4);
    EXPECT_EQ(pixel(frame, 0)[0], 10);
    EXPECT_EQ(pixel(frame, 1)[0], 20);
}

TEST(ImageDecoder, Mono16UsesTheFullScaleInBothByteOrders)
{
    EXPECT_EQ(pixel(decode("mono16", 1, 1, {0x00, 0x80}), 0)[0], 0x8000 / 257);
    EXPECT_EQ(pixel(decode("mono16", 1, 1, {0x80, 0x00}, true), 0)[0], 0x8000 / 257);
}

TEST(ImageDecoder, DepthIsScaledToItsValidRange)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const bool big_endian : {false, true})
    {
        const auto frame =
            decode("32FC1", 4, 1, float_bytes({nan, 1.0f, 3.0f, 0.0f}, big_endian), big_endian);
        ASSERT_TRUE(frame.image);
        ASSERT_TRUE(frame.range_min && frame.range_max);
        EXPECT_DOUBLE_EQ(*frame.range_min, 1.0);
        EXPECT_DOUBLE_EQ(*frame.range_max, 3.0);
        EXPECT_EQ(pixel(frame, 0)[0], 0);   // no measurement
        EXPECT_GT(pixel(frame, 1)[0], 0);   // nearest
        EXPECT_EQ(pixel(frame, 2)[0], 255);
        EXPECT_EQ(pixel(frame, 3)[0], 0);
        EXPECT_FALSE(frame.is_color);
    }
    const auto empty = decode("16UC1", 2, 1, {0, 0, 0, 0});
    ASSERT_TRUE(empty.image);
    EXPECT_FALSE(empty.range_min);
    EXPECT_EQ(pixel(empty, 0)[0], 0);
}

// Something far away comes into view: what stands still keeps its grey.
TEST(ImageDecoder, AMovingObjectDoesNotMakeTheDepthImageFlicker)
{
    const auto show = [](std::vector<float> values, DepthScale& scale)
    {
        const std::vector<uint8_t> data = float_bytes(values, false);
        ImageView                  view;
        view.data     = data.data();
        view.size     = data.size();
        view.width    = static_cast<uint32_t>(values.size());
        view.height   = 1;
        view.step     = data.size();
        view.encoding = "32FC1";
        ImageFrame frame;
        decode_raw_image(view, frame, &scale);
        return pixel(frame, 1)[0];
    };
    DepthScale scale;
    const int  before = show({1.0f, 2.0f, 3.0f}, scale);
    const int  after  = show({1.0f, 2.0f, 9.0f}, scale);
    EXPECT_NEAR(after, before, 20) << "with its own range it would be 75 darker";
    int grey = after;
    for (int i = 0; i < 200; ++i)
        grey = show({1.0f, 2.0f, 9.0f}, scale);
    EXPECT_LT(grey, before - 50) << "the range follows in the end";

    // Another scene does not start in black or white.
    show({100.0f, 150.0f, 200.0f}, scale);
    EXPECT_DOUBLE_EQ(scale.min.value(), 100.0);
    EXPECT_DOUBLE_EQ(scale.max.value(), 200.0);

    DepthScale fixed{false, 0.0, 4.0};
    EXPECT_EQ(show({1.0f, 2.0f, 3.0f}, fixed), show({1.0f, 2.0f, 9.0f}, fixed));
}

TEST(ImageDisplay, AFixedDepthRangeIsSaved)
{
    ImageDisplay display;
    display.deserialize_config_blob("topic=/depth;depth_min=0.5;depth_max=4");
    const std::string blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("depth_min=0.5"), std::string::npos);
    EXPECT_NE(blob.find("depth_max=4"), std::string::npos);
    EXPECT_EQ(ImageDisplay{}.serialize_config_blob().find("depth_"), std::string::npos);
}

TEST(ImageDecoder, Yuv422InBothOrders)
{
    // Pure red is Y 82, U 90, V 240 in BT.601 limited range.
    for (const char* name : {"yuv422", "uyvy"})
        expect_near(pixel(decode(name, 2, 1, {90, 82, 240, 82}), 1), {255, 0, 0, 255}, 3);
    for (const char* name : {"yuv422_yuy2", "yuyv"})
        expect_near(pixel(decode(name, 2, 1, {82, 90, 82, 240}), 0), {255, 0, 0, 255}, 3);
    expect_near(pixel(decode("uyvy", 2, 1, {128, 235, 128, 16}), 0), {255, 255, 255, 255}, 1);
    expect_near(pixel(decode("uyvy", 2, 1, {128, 235, 128, 16}), 1), {0, 0, 0, 255}, 1);
    EXPECT_TRUE(decode("yuyv", 3, 1, {82, 90, 82, 240, 82, 90}).image);
    EXPECT_FALSE(decode("yuyv", 1, 1, {82, 90}).image);
}

TEST(ImageDecoder, BayerPatternsGiveTheSameFlatColour)
{
    const uint8_t r      = 200;
    const uint8_t g      = 100;
    const uint8_t b      = 50;
    const auto    mosaic = [&](const std::string& pattern)
    {
        std::vector<uint8_t> data;
        for (size_t y = 0; y < 5; ++y)
        {
            for (size_t x = 0; x < 6; ++x)
            {
                const char c = pattern[(y % 2) * 2 + x % 2];
                data.push_back(c == 'r' ? r : (c == 'g' ? g : b));
            }
        }
        return data;
    };
    for (const std::string pattern : {"rggb", "bggr", "gbrg", "grbg"})
    {
        const auto frame = decode("bayer_" + pattern + "8", 6, 5, mosaic(pattern));
        ASSERT_TRUE(frame.image) << pattern;
        EXPECT_TRUE(frame.is_color);
        for (size_t i = 0; i < 30; ++i)
            EXPECT_EQ(pixel(frame, i), (std::vector<int>{r, g, b, 255})) << pattern << " " << i;
    }
}

TEST(ImageDecoder, CompressedPng)
{
    sensor_msgs::msg::CompressedImage msg;
    msg.header.frame_id  = "camera";
    msg.header.stamp.sec = 2;
    msg.format           = "rgb8; png compressed bgr8";
    msg.data             = png(2, 1, 3, {255, 0, 0, 0, 0, 255});

    const auto frame = adapt_compressed_image_message(msg, "/image/compressed");
    ASSERT_TRUE(frame.has_value());
    ASSERT_TRUE(frame->image) << frame->warning;
    EXPECT_EQ(frame->stamp_ns, 2'000'000'000ull);
    EXPECT_EQ(frame->width, 2u);
    EXPECT_TRUE(frame->is_color);
    EXPECT_EQ(pixel(*frame, 0), (std::vector<int>{255, 0, 0, 255}));
    EXPECT_EQ(pixel(*frame, 1), (std::vector<int>{0, 0, 255, 255}));
}

TEST(ImageDecoder, BadCompressedDataIsReported)
{
    sensor_msgs::msg::CompressedImage msg;
    msg.format = "jpeg";
    EXPECT_FALSE(adapt_compressed_image_message(msg, "/c").has_value());
    msg.data         = {1, 2, 3, 4};
    const auto frame = adapt_compressed_image_message(msg, "/c");
    ASSERT_TRUE(frame.has_value());
    EXPECT_FALSE(frame->image);
    EXPECT_NE(frame->warning.find("jpeg"), std::string::npos);

    msg.format       = "16UC1; compressedDepth png";
    const auto depth = adapt_compressed_image_message(msg, "/c");
    EXPECT_FALSE(depth->image);
    EXPECT_NE(depth->warning.find("Unsupported"), std::string::npos);
}

TEST(ImageDisplay, AcceptsBothMessageTypes)
{
    const auto types = ImageDisplay().compatible_message_types();
    EXPECT_EQ(types.size(), 2u);
    EXPECT_EQ(types[1], "sensor_msgs/msg/CompressedImage");
}

TEST(ImageDisplay, PictureIsANewGenerationPerMessageOnly)
{
    ImageDisplay   display;
    DisplayContext context;
    context.fixed_frame = "camera";
    display.on_enable(context);
    display.deserialize_config_blob(
        "topic=/image;mode=1;panel_visible=1;preview_max_dim=32;use_message_stamp=1");
    display.ingest_image_frame(*adapt_image_message(make_rgb_image(), "/image"));
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    const SceneImage first = *scene.entities()[0].image;

    scene.clear();
    display.on_update(0.016f);
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entities()[0].image->id, first.id);
    EXPECT_EQ(scene.entities()[0].image->data, first.data);

    display.ingest_image_frame(*adapt_image_message(make_rgb_image(), "/image"));
    scene.clear();
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entities()[0].image->id.key, first.id.key);
    EXPECT_GT(scene.entities()[0].image->id.generation, first.id.generation);
}

TEST(ImageDisplay, SettingsSurviveAnEmptyTopic)
{
    ImageDisplay display;
    display.deserialize_config_blob("topic=/camera;mode=1;encoding_override=2;panel_visible=0;"
                                    "preview_max_dim=64;use_message_stamp=0");
    display.set_topic("");

    ImageDisplay restored;
    restored.deserialize_config_blob(display.serialize_config_blob());
    EXPECT_EQ(restored.topic(), "");
    EXPECT_EQ(restored.serialize_config_blob(), display.serialize_config_blob());
}
