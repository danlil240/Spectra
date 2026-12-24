#include "topic_window.hpp"

#include <cmath>
#include <format>

#include <spectra/series.hpp>

#include "ui/workspace/data_binding.hpp"

namespace spectra::ui::topics
{

std::string window_label(float seconds)
{
    if (!(seconds > 0.0f))
        return "All data";
    const auto whole = [](float v) { return v == std::floor(v); };
    if (seconds >= 3600.0f && whole(seconds / 3600.0f))
        return std::format("{:.0f} h", seconds / 3600.0f);
    if (seconds >= 60.0f && whole(seconds / 60.0f))
        return std::format("{:.0f} min", seconds / 60.0f);
    return whole(seconds) || seconds >= 100.0f ? std::format("{:.0f} s", seconds)
                                               : std::format("{:.1f} s", seconds);
}

bool shows_topic(const Axes& axes)
{
    for (const auto& s : axes.series())
    {
        if (!s || s->data_binding().empty())
            continue;
        const auto b = parse_data_binding(s->data_binding());
        if (b && b->scheme == BindingScheme::Topic)
            return true;
    }
    return false;
}

std::optional<float> topic_window(const Figure& figure)
{
    for (const auto& ax : figure.axes())
        if (ax && shows_topic(*ax))
            return ax->presented_buffer_seconds();
    return std::nullopt;
}

void set_topic_window(Figure& figure, float seconds)
{
    for (auto& ax : figure.axes_mut())
    {
        if (!ax || !shows_topic(*ax))
            continue;
        ax->set_topic_auto_zoom(false);
        if (!(seconds > 0.0f))
        {
            ax->presented_buffer(0.0f);
            if (ax->autoscale_mode() == AutoscaleMode::Manual)
                ax->autoscale_mode(AutoscaleMode::Padded);
            ax->auto_fit();
            continue;
        }
        const bool   had_window = ax->has_presented_buffer();
        const bool   paused     = had_window && !ax->is_presented_buffer_following();
        const double right      = ax->x_limits().max;
        ax->presented_buffer(seconds);
        if (!had_window)
            ax->clear_ylim();   // the limits that fitted all data
        if (paused)
            ax->xlim(right - static_cast<double>(seconds), right);
    }
}

}   // namespace spectra::ui::topics
