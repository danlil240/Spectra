#include <spectra/export.hpp>

#include <array>
#include <cmath>
#include <fstream>
#include <vector>

// Suppress warnings in third-party STB headers
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wall"
    #pragma clang diagnostic ignored "-Wextra"
    #pragma clang diagnostic ignored "-Wmissing-field-initializers"
    #pragma clang diagnostic ignored "-Wunused-function"
#elif defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    #pragma GCC diagnostic ignored "-Wunused-function"
#endif

// stb_image_write header-only (implementation in src/io/stb_impl.cpp)
#include "stb_image_write.h"

#if defined(__clang__)
    #pragma clang diagnostic pop
#elif defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

namespace spectra
{

bool ImageExporter::write_png(const std::string& path,
                              const uint8_t*     rgba_data,
                              uint32_t           width,
                              uint32_t           height,
                              float              dpi)
{
    if (!rgba_data || width == 0 || height == 0)
    {
        return false;
    }
    if (dpi > 0.0f)
    {
        // stb writes no pHYs chunk: encode to memory and insert one right
        // after IHDR (8-byte signature + 25-byte IHDR chunk).
        std::vector<uint8_t> png = write_png_to_memory(rgba_data, width, height);
        if (png.size() < 33)
            return false;
        const auto ppm = static_cast<uint32_t>(std::lround(static_cast<double>(dpi) / 0.0254));
        std::array<uint8_t, 21> chunk{0, 0, 0, 9, 'p', 'H', 'Y', 's'};
        auto                    put_be32 = [](uint8_t* at, uint32_t v)
        {
            at[0] = static_cast<uint8_t>(v >> 24);
            at[1] = static_cast<uint8_t>(v >> 16);
            at[2] = static_cast<uint8_t>(v >> 8);
            at[3] = static_cast<uint8_t>(v);
        };
        put_be32(&chunk[8], ppm);
        put_be32(&chunk[12], ppm);
        chunk[16]    = 1;   // unit: metre
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = 4; i < 17; ++i)
        {
            crc ^= chunk[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        put_be32(&chunk[17], ~crc);
        png.insert(png.begin() + 33, chunk.begin(), chunk.end());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(png.data()),
                  static_cast<std::streamsize>(png.size()));
        return out.good();
    }

    // stbi_write_png expects: path, w, h, channels, data, stride_in_bytes
    // RGBA = 4 channels, stride = width * 4
    int result = stbi_write_png(path.c_str(),
                                static_cast<int>(width),
                                static_cast<int>(height),
                                4,
                                rgba_data,
                                static_cast<int>(width * 4));
    return result != 0;
}

std::vector<uint8_t> ImageExporter::write_png_to_memory(const uint8_t* rgba_data,
                                                        uint32_t       width,
                                                        uint32_t       height)
{
    std::vector<uint8_t> result;
    if (!rgba_data || width == 0 || height == 0)
        return result;

    auto write_cb = [](void* context, void* data, int size)
    {
        auto* vec   = static_cast<std::vector<uint8_t>*>(context);
        auto* bytes = static_cast<const uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };

    stbi_write_png_to_func(write_cb,
                           &result,
                           static_cast<int>(width),
                           static_cast<int>(height),
                           4,
                           rgba_data,
                           static_cast<int>(width * 4));
    return result;
}

}   // namespace spectra
