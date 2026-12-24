// topic_window.hpp — the time window of a figure's topic plots, as the Topics
// panel shows and sets it.  Toolkit-free.

#pragma once

#include <optional>
#include <string>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

namespace spectra::ui::topics
{

// Window a topic plot opens with, in the units of the topic's x (seconds).
inline constexpr float DEFAULT_WINDOW_SECONDS = 10.0f;

// Window lengths the panel offers; 0 shows all data.
inline constexpr float WINDOW_CHOICES[] = {5.0f, 10.0f, 30.0f, 60.0f, 300.0f, 0.0f};

// "10 s", "1 min", "7.3 s", "All data" (0).
std::string window_label(float seconds);

// Whether a series of @p axes is fed by a topic.
bool shows_topic(const Axes& axes);

// Window of the figure's first topic axes: 0 for all data, nothing when no
// axes shows a topic.
std::optional<float> topic_window(const Figure& figure);

// Set the window of every topic axes of @p figure; 0 shows all data and keeps
// it in view.  A paused axes stays paused, with the same right edge.
void set_topic_window(Figure& figure, float seconds);

}   // namespace spectra::ui::topics
