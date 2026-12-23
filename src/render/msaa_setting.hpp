#pragma once

#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace spectra
{

// Samples per pixel of windows and exports unless something else is set.  Lines,
// markers and text smooth their own edges; this is for the outlines of surfaces,
// meshes and filled shapes.  Every Vulkan device can do 4.
inline constexpr uint32_t DEFAULT_MSAA_SAMPLES = 4;

// `configured`, or what SPECTRA_MSAA (1, 2, 4 or 8) says instead, e.g. 1 for a
// slow GPU.
inline uint32_t msaa_setting(uint32_t configured = DEFAULT_MSAA_SAMPLES)
{
    const char* const      env = std::getenv("SPECTRA_MSAA");
    const std::string_view v   = env ? env : "";
    if (v == "1" || v == "2" || v == "4" || v == "8")
        return static_cast<uint32_t>(v[0] - '0');
    return configured > 0 ? configured : 1;
}

}   // namespace spectra
