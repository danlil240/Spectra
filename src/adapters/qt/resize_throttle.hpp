#pragma once

// How often a canvas follows its window while the window is resized.  Header only,
// no Qt, so it is tested directly.

#include <algorithm>
#include <chrono>

namespace spectra::adapters::qt
{

// Resize events come faster than a swapchain can be rebuilt, so it is rebuilt at most
// this often, also in the middle of a drag.
inline constexpr std::chrono::milliseconds k_resize_interval{33};

// How long the frame has to wait before the swapchain may be rebuilt for a new size
// (zero: now).  `last` is the time of the last rebuild.
inline std::chrono::milliseconds resize_wait(std::chrono::steady_clock::time_point now,
                                             std::chrono::steady_clock::time_point last)
{
    const auto passed = std::chrono::floor<std::chrono::milliseconds>(now - last);
    return std::max(std::chrono::milliseconds{0}, k_resize_interval - passed);
}

}   // namespace spectra::adapters::qt
