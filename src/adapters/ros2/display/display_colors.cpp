#include "display/display_colors.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace spectra::adapters::ros2
{

uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8)
           | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
}

uint32_t gradient_color(float t, uint8_t alpha)
{
    t = std::clamp(t, 0.0f, 1.0f);

    const auto lerp = [](float a, float b, float u) { return a + (b - a) * u; };
    const auto lerp_color =
        [&](const std::array<float, 3>& a, const std::array<float, 3>& b, float u)
    {
        return std::array<uint8_t, 3>{
            static_cast<uint8_t>(std::clamp(lerp(a[0], b[0], u), 0.0f, 1.0f) * 255.0f),
            static_cast<uint8_t>(std::clamp(lerp(a[1], b[1], u), 0.0f, 1.0f) * 255.0f),
            static_cast<uint8_t>(std::clamp(lerp(a[2], b[2], u), 0.0f, 1.0f) * 255.0f),
        };
    };

    constexpr std::array<float, 3> kBlue{0.15f, 0.35f, 0.95f};
    constexpr std::array<float, 3> kCyan{0.10f, 0.85f, 0.95f};
    constexpr std::array<float, 3> kGreen{0.20f, 0.82f, 0.28f};
    constexpr std::array<float, 3> kYellow{0.96f, 0.86f, 0.22f};
    constexpr std::array<float, 3> kRed{0.95f, 0.26f, 0.16f};

    std::array<uint8_t, 3> rgb{};
    if (t < 0.25f)
        rgb = lerp_color(kBlue, kCyan, t / 0.25f);
    else if (t < 0.5f)
        rgb = lerp_color(kCyan, kGreen, (t - 0.25f) / 0.25f);
    else if (t < 0.75f)
        rgb = lerp_color(kGreen, kYellow, (t - 0.5f) / 0.25f);
    else
        rgb = lerp_color(kYellow, kRed, (t - 0.75f) / 0.25f);

    return pack_rgba(rgb[0], rgb[1], rgb[2], alpha);
}

float normalize_range(float value, float min_value, float max_value)
{
    const float denom = max_value - min_value;
    if (!std::isfinite(value) || denom <= 1e-6f)
        return 0.5f;
    return std::clamp((value - min_value) / denom, 0.0f, 1.0f);
}

}   // namespace spectra::adapters::ros2
