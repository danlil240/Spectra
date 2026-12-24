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
// slow GPU.  Without either (0): the default, but 1 for windows that are drawn
// without a GPU (`slow_windows`), whose frames would take up to 2.6 times as long.
inline uint32_t msaa_setting(uint32_t configured = 0, bool slow_windows = false)
{
    const char* const      env = std::getenv("SPECTRA_MSAA");
    const std::string_view v   = env ? env : "";
    if (v == "1" || v == "2" || v == "4" || v == "8")
        return static_cast<uint32_t>(v[0] - '0');
    if (configured > 0)
        return configured;
    return slow_windows ? 1 : DEFAULT_MSAA_SAMPLES;
}

}   // namespace spectra
