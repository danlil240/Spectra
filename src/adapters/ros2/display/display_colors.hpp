#pragma once

#include <cstdint>

namespace spectra::adapters::ros2
{

// Colours of the point displays.  Packed values have R in the lowest byte.
uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a);

// Blue - cyan - green - yellow - red for t in 0..1.
uint32_t gradient_color(float t, uint8_t alpha = 0xFFu);

// value's position in [min_value, max_value], clamped to 0..1; 0.5 for an empty
// range or a value that is not finite.
float normalize_range(float value, float min_value, float max_value);

}   // namespace spectra::adapters::ros2
