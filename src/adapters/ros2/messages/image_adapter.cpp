#include "messages/image_adapter.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "stb_image.h"

namespace spectra::adapters::ros2
{

namespace
{

constexpr uint64_t kMaxPixels = 1ull << 28;

uint8_t clamp_u8(int value)
{
    return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

void put_gray(uint8_t* out, uint8_t value)
{
    out[0] = out[1] = out[2] = value;
    out[3]                   = 255;
}

// Depth values, scaled to the range of the valid ones or to that of `scale`.
void decode_range(const std::vector<float>& values,
                  std::vector<uint8_t>&     rgba,
                  ImageFrame&               frame,
                  DepthScale*               scale)
{
    const auto valid = [](float value) { return std::isfinite(value) && value != 0.0f; };

    float min_value = std::numeric_limits<float>::infinity();
    float max_value = -std::numeric_limits<float>::infinity();
    for (const float value : values)
    {
        if (!valid(value))
            continue;
        min_value = std::min(min_value, value);
        max_value = std::max(max_value, value);
    }
    double low  = min_value;
    double high = max_value;
    if (min_value <= max_value)
    {
        frame.range_min = min_value;
        frame.range_max = max_value;
        if (scale)
        {
            scale->follow(low, high);
            low  = scale->min.value_or(low);
            high = scale->max.value_or(high);
        }
    }

    // The nearest valid value is dark grey, not black like a missing one.
    constexpr double kDarkest = 24.0;
    const double     span     = high - low;
    for (size_t i = 0; i < values.size(); ++i)
    {
        uint8_t level = 0;
        if (valid(values[i]))
        {
            const double above_min = static_cast<double>(values[i]) - low;
            const double t         = span > 0.0 ? std::clamp(above_min / span, 0.0, 1.0) : 1.0;
            level = clamp_u8(static_cast<int>(std::lround(kDarkest + t * (255.0 - kDarkest))));
        }
        put_gray(&rgba[i * 4], level);
    }
}

// BT.601 with the limited range of camera drivers.
void yuv_to_rgba(int y, int u, int v, uint8_t* out)
{
    const int c = 298 * (y - 16) + 128;
    const int d = u - 128;
    const int e = v - 128;
    out[0]      = clamp_u8((c + 409 * e) >> 8);
    out[1]      = clamp_u8((c - 100 * d - 208 * e) >> 8);
    out[2]      = clamp_u8((c + 516 * d) >> 8);
    out[3]      = 255;
}

// Bilinear demosaicing.  `pattern` names the colours of the top left 2x2 block.
void decode_bayer(const ImageView& view, std::string_view pattern, std::vector<uint8_t>& rgba)
{
    const auto width  = static_cast<int64_t>(view.width);
    const auto height = static_cast<int64_t>(view.height);

    // Mirrored at the border, which keeps the colour of the position.
    const auto mirror = [](int64_t i, int64_t n)
    {
        if (i < 0)
            return -i;
        return i >= n ? 2 * (n - 1) - i : i;
    };
    const auto at = [&](int64_t x, int64_t y) -> int
    {
        return view.data[static_cast<size_t>(mirror(y, height)) * view.step
                         + static_cast<size_t>(mirror(x, width))];
    };
    const auto color_at = [&](int64_t x, int64_t y)
    { return pattern[static_cast<size_t>((y & 1) * 2 + (x & 1))]; };
    const auto channel = [](char color) { return color == 'r' ? 0u : (color == 'g' ? 1u : 2u); };

    for (int64_t y = 0; y < height; ++y)
    {
        for (int64_t x = 0; x < width; ++x)
        {
            uint8_t*   out    = &rgba[static_cast<size_t>(y * width + x) * 4];
            const char own    = color_at(x, y);
            out[channel(own)] = static_cast<uint8_t>(at(x, y));
            out[3]            = 255;

            const int beside = at(x - 1, y) + at(x + 1, y);
            const int above  = at(x, y - 1) + at(x, y + 1);
            if (own == 'g')
            {
                out[channel(color_at(x + 1, y))] = static_cast<uint8_t>((beside + 1) / 2);
                out[channel(color_at(x, y + 1))] = static_cast<uint8_t>((above + 1) / 2);
            }
            else
            {
                const int corners =
                    at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1);
                out[1] = static_cast<uint8_t>((beside + above + 2) / 4);
                out[channel(own == 'r' ? 'b' : 'r')] = static_cast<uint8_t>((corners + 2) / 4);
            }
        }
    }
}

void finish(ImageFrame& frame, std::vector<uint8_t> rgba)
{
    int      lowest  = 3 * 255;
    int      highest = 0;
    uint64_t sum     = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
    {
        const int level = rgba[i] + rgba[i + 1] + rgba[i + 2];
        lowest          = std::min(lowest, level);
        highest         = std::max(highest, level);
        sum += static_cast<uint64_t>(level);
    }
    frame.min_intensity  = lowest / 3.0;
    frame.max_intensity  = highest / 3.0;
    frame.mean_intensity = static_cast<double>(sum) / (3.0 * static_cast<double>(rgba.size() / 4));

    auto image               = std::make_shared<SceneImageData>();
    image->width             = frame.width;
    image->height            = frame.height;
    image->rgba              = std::move(rgba);
    frame.image              = std::move(image);
    frame.supported_encoding = true;
}

enum class RawFormat
{
    Unsupported,
    Rgb,
    Bgr,
    Rgba,
    Bgra,
    Gray8,
    Gray16,
    Depth16,
    DepthF32,
    Uyvy,
    Yuyv,
    Bayer,
};

struct RawEncoding
{
    RawFormat format;
    size_t    bytes_per_pixel;
};

RawEncoding raw_encoding(std::string_view name)
{
    struct Entry
    {
        std::string_view name;
        RawEncoding      encoding;
    };
    static constexpr std::array<Entry, 19> kEncodings{{
        {"rgb8", {RawFormat::Rgb, 3}},          {"bgr8", {RawFormat::Bgr, 3}},
        {"8UC3", {RawFormat::Bgr, 3}},          {"rgba8", {RawFormat::Rgba, 4}},
        {"bgra8", {RawFormat::Bgra, 4}},        {"8UC4", {RawFormat::Bgra, 4}},
        {"mono8", {RawFormat::Gray8, 1}},       {"8UC1", {RawFormat::Gray8, 1}},
        {"mono16", {RawFormat::Gray16, 2}},     {"16UC1", {RawFormat::Depth16, 2}},
        {"32FC1", {RawFormat::DepthF32, 4}},    {"yuv422", {RawFormat::Uyvy, 2}},
        {"uyvy", {RawFormat::Uyvy, 2}},         {"yuv422_yuy2", {RawFormat::Yuyv, 2}},
        {"yuyv", {RawFormat::Yuyv, 2}},         {"bayer_rggb8", {RawFormat::Bayer, 1}},
        {"bayer_bggr8", {RawFormat::Bayer, 1}}, {"bayer_gbrg8", {RawFormat::Bayer, 1}},
        {"bayer_grbg8", {RawFormat::Bayer, 1}},
    }};
    for (const Entry& entry : kEncodings)
    {
        if (entry.name == name)
            return entry.encoding;
    }
    return {RawFormat::Unsupported, 0};
}

uint16_t load_u16(const uint8_t* data, bool swap)
{
    uint16_t value = 0;
    std::memcpy(&value, data, sizeof(value));
    return swap ? static_cast<uint16_t>((value >> 8) | (value << 8)) : value;
}

float load_f32(const uint8_t* data, bool swap)
{
    std::array<uint8_t, 4> bytes{data[0], data[1], data[2], data[3]};
    if (swap)
        std::reverse(bytes.begin(), bytes.end());
    return std::bit_cast<float>(bytes);
}

}   // namespace

void DepthScale::follow(double image_min, double image_max)
{
    if (!automatic)
        return;
    // Another scene, or the first image: nothing to stay close to.
    if (!min || !max || image_min > *max || image_max < *min)
    {
        min = image_min;
        max = image_max;
        return;
    }
    constexpr double kStep = 0.05;   // of the way per image: most of it in 2 s at 30 Hz
    *min += (image_min - *min) * kStep;
    *max += (image_max - *max) * kStep;
}

void decode_raw_image(const ImageView& view, ImageFrame& frame, DepthScale* scale)
{
    frame.encoding = std::string(view.encoding);
    frame.width    = view.width;
    frame.height   = view.height;

    const RawEncoding encoding = raw_encoding(view.encoding);
    const RawFormat   format   = encoding.format;
    if (format == RawFormat::Unsupported)
    {
        frame.warning = "Unsupported encoding: " + frame.encoding;
        return;
    }

    const size_t width     = view.width;
    const size_t height    = view.height;
    const size_t row_bytes = width * encoding.bytes_per_pixel;
    if (width == 0 || height == 0 || !view.data || view.step < row_bytes
        || static_cast<uint64_t>(width) * height > kMaxPixels || view.size < row_bytes
        || (view.size - row_bytes) / view.step < height - 1)
    {
        frame.warning = "The image data does not match its size and encoding";
        return;
    }
    const bool yuv = format == RawFormat::Uyvy || format == RawFormat::Yuyv;
    if ((yuv && width < 2) || (format == RawFormat::Bayer && (width < 2 || height < 2)))
    {
        frame.warning = "The image is too small for " + frame.encoding;
        return;
    }

    const bool swap = view.big_endian != (std::endian::native == std::endian::big);

    std::vector<uint8_t> rgba(width * height * 4);
    std::vector<float>   values;
    if (format == RawFormat::Depth16 || format == RawFormat::DepthF32)
        values.resize(width * height);

    for (size_t y = 0; y < height; ++y)
    {
        const uint8_t* in  = view.data + y * view.step;
        uint8_t*       out = &rgba[y * width * 4];
        switch (format)
        {
            case RawFormat::Rgb:
                for (size_t x = 0; x < width; ++x, in += 3, out += 4)
                {
                    out[0] = in[0];
                    out[1] = in[1];
                    out[2] = in[2];
                    out[3] = 255;
                }
                break;
            case RawFormat::Bgr:
                for (size_t x = 0; x < width; ++x, in += 3, out += 4)
                {
                    out[0] = in[2];
                    out[1] = in[1];
                    out[2] = in[0];
                    out[3] = 255;
                }
                break;
            case RawFormat::Rgba:
                std::memcpy(out, in, row_bytes);
                break;
            case RawFormat::Bgra:
                for (size_t x = 0; x < width; ++x, in += 4, out += 4)
                {
                    out[0] = in[2];
                    out[1] = in[1];
                    out[2] = in[0];
                    out[3] = in[3];
                }
                break;
            case RawFormat::Gray8:
                for (size_t x = 0; x < width; ++x, out += 4)
                    put_gray(out, in[x]);
                break;
            case RawFormat::Gray16:
                for (size_t x = 0; x < width; ++x, out += 4)
                    put_gray(out, static_cast<uint8_t>(load_u16(in + x * 2, swap) / 257));
                break;
            case RawFormat::Depth16:
                for (size_t x = 0; x < width; ++x)
                    values[y * width + x] = load_u16(in + x * 2, swap);
                break;
            case RawFormat::DepthF32:
                for (size_t x = 0; x < width; ++x)
                    values[y * width + x] = load_f32(in + x * 4, swap);
                break;
            case RawFormat::Uyvy:
            case RawFormat::Yuyv:
            {
                const size_t luma   = format == RawFormat::Uyvy ? 1 : 0;
                const size_t chroma = 1 - luma;
                for (size_t x = 0; x < width; ++x, out += 4)
                {
                    // The last column of an odd width has no pair of its own.
                    const size_t pair = std::min(x / 2, width / 2 - 1) * 4;
                    yuv_to_rgba(in[x * 2 + luma], in[pair + chroma], in[pair + chroma + 2], out);
                }
                break;
            }
            case RawFormat::Bayer:   // needs its neighbours, see below
            case RawFormat::Unsupported:
                break;
        }
    }

    if (format == RawFormat::Bayer)
        decode_bayer(view, view.encoding.substr(6, 4), rgba);
    if (!values.empty())
        decode_range(values, rgba, frame, scale);

    frame.is_color = encoding.bytes_per_pixel >= 3 && format != RawFormat::DepthF32;
    frame.is_color = frame.is_color || yuv || format == RawFormat::Bayer;
    finish(frame, std::move(rgba));
}

void decode_compressed_image(const uint8_t*     data,
                             size_t             size,
                             const std::string& format,
                             ImageFrame&        frame,
                             DepthScale*        scale)
{
    frame.encoding = format;
    if (format.find("compressedDepth") != std::string::npos)
    {
        frame.warning = "Unsupported encoding: " + format;
        return;
    }

    int        width    = 0;
    int        height   = 0;
    int        channels = 0;
    const bool readable =
        data && size > 0 && size <= static_cast<size_t>(INT_MAX)
        && stbi_info_from_memory(data, static_cast<int>(size), &width, &height, &channels) != 0
        && width > 0 && height > 0
        && static_cast<uint64_t>(width) * static_cast<uint64_t>(height) <= kMaxPixels;
    if (!readable)
    {
        frame.warning = "Failed to decode the " + (format.empty() ? "compressed" : format)
                        + " image; JPEG and PNG are supported";
        return;
    }
    const int    length = static_cast<int>(size);
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);

    frame.width    = static_cast<uint32_t>(width);
    frame.height   = static_cast<uint32_t>(height);
    frame.is_color = channels >= 3;

    std::vector<uint8_t> rgba(pixels * 4);
    bool                 decoded = false;

    // A 16-bit PNG with one channel is a depth image, unless it says mono16.
    if (channels == 1 && stbi_is_16_bit_from_memory(data, length) != 0
        && format.find("mono16") == std::string::npos)
    {
        stbi_us* levels =
            stbi_load_16_from_memory(data, length, &width, &height, &channels, STBI_grey);
        if (levels)
        {
            const std::vector<float> values(levels, levels + pixels);
            decode_range(values, rgba, frame, scale);
            decoded = true;
        }
        stbi_image_free(levels);
    }
    else
    {
        stbi_uc* levels =
            stbi_load_from_memory(data, length, &width, &height, &channels, STBI_rgb_alpha);
        if (levels)
        {
            std::memcpy(rgba.data(), levels, rgba.size());
            decoded = true;
        }
        stbi_image_free(levels);
    }

    if (!decoded)
    {
        frame.warning = "Failed to decode the " + format + " image";
        return;
    }
    finish(frame, std::move(rgba));
}

#ifdef SPECTRA_USE_ROS2

namespace
{
uint64_t stamp_to_ns(const builtin_interfaces::msg::Time& stamp)
{
    return static_cast<uint64_t>(stamp.sec) * 1'000'000'000ULL
           + static_cast<uint64_t>(stamp.nanosec);
}
}   // namespace

std::optional<ImageFrame> adapt_image_message(const sensor_msgs::msg::Image& message,
                                              const std::string&             topic,
                                              const std::string&             encoding_override,
                                              DepthScale*                    scale)
{
    if (message.width == 0 || message.height == 0 || message.data.empty())
        return std::nullopt;

    ImageFrame frame;
    frame.topic    = topic;
    frame.frame_id = message.header.frame_id;
    frame.stamp_ns = stamp_to_ns(message.header.stamp);

    const std::string& encoding = encoding_override.empty() ? message.encoding : encoding_override;
    if (encoding == "jpeg" || encoding == "png")
    {
        decode_compressed_image(message.data.data(), message.data.size(), encoding, frame, scale);
        return frame;
    }

    ImageView view;
    view.data       = message.data.data();
    view.size       = message.data.size();
    view.width      = message.width;
    view.height     = message.height;
    view.step       = message.step;
    view.encoding   = encoding;
    view.big_endian = message.is_bigendian != 0;
    decode_raw_image(view, frame, scale);
    return frame;
}

std::optional<ImageFrame> adapt_compressed_image_message(
    const sensor_msgs::msg::CompressedImage& message,
    const std::string&                       topic,
    DepthScale*                              scale)
{
    if (message.data.empty())
        return std::nullopt;

    ImageFrame frame;
    frame.topic    = topic;
    frame.frame_id = message.header.frame_id;
    frame.stamp_ns = stamp_to_ns(message.header.stamp);
    decode_compressed_image(message.data.data(), message.data.size(), message.format, frame, scale);
    return frame;
}

#endif

}   // namespace spectra::adapters::ros2
