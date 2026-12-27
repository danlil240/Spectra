// render_states.cpp — the strips of StateSeries: bands and the names in them.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_states.hpp>
#include <utility>
#include <vector>

#include "core/axis_text_style.hpp"
#include "core/figure_layout.hpp"
#include "core/state_strips.hpp"
#include "draw/axes_frame.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"
#include "draw/series_look.hpp"
#include "draw/state_bands.hpp"
#include "render/pixel_scale.hpp"
#include "renderer.hpp"

namespace spectra
{

namespace
{

// As the shaders write it: linear for a theme with linear colours.
ui::Color for_target(const Color& c, const ui::PlotTheme& theme)
{
    const ui::Color out(c.r, c.g, c.b, c.a);
    return theme.linear_colors() ? out.to_linear() : out;
}

std::uint32_t packed(const ui::Color& c)
{
    const auto byte = [](float v)
    { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return byte(c.r) | (byte(c.g) << 8) | (byte(c.b) << 16) | (byte(c.a) << 24);
}

bool has_states(const Axes& axes)
{
    return std::ranges::any_of(axes.series(),
                               [](const auto& s)
                               { return dynamic_cast<const StateSeries*>(s.get()) != nullptr; });
}

}   // namespace

void Renderer::render_state_strips(Figure& figure)
{
    const auto     fw    = static_cast<float>(figure.width());
    const auto     fh    = static_cast<float>(figure.height());
    const uint32_t slot  = backend_.current_flight_frame() % FRAME_BUFFER_SLOTS;
    bool           ready = false;

    for (Axes* axes : axes_with_twins(figure))
    {
        const Rect& vp = axes->viewport();
        if (!has_states(*axes) || !stat_fill_pipeline_ || vp.x + vp.w <= 0.0f || vp.y + vp.h <= 0.0f
            || vp.x >= fw || vp.y >= fh)
            continue;

        const auto& colors     = plot_colors();
        const Color background = {colors.bg_canvas.r, colors.bg_canvas.g, colors.bg_canvas.b};
        const Color text  = {colors.text_primary.r, colors.text_primary.g, colors.text_primary.b};
        const auto  font  = TextRenderer::scaled_font(axis_text_metrics(*axes).tick_px);
        const bool  texts = text_renderer_.is_initialized();
        const float line =
            texts ? text_renderer_.measure_text("0", font.preset, font.scale).height : 0.0f;
        const DataMap2D map = axes_data_map(*axes);

        struct Draw
        {
            std::uint32_t first;
            std::uint32_t count;
            ui::Color     color;
        };
        std::vector<Draw> draws;
        annotation_tri_scratch_.clear();
        if (texts)
            text_renderer_.set_clip_rect(vp.x, vp.y, vp.x + vp.w, vp.y + vp.h);
        for (const StateStrip& strip : state_strips(*axes))
        {
            const StateSeries& series = *strip.series;
            if (!look_of(series).visible)
                continue;
            float opacity = 1.0f;
            drawn_color(series, opacity);

            std::vector<StateBand> bands = state_bands(strip, map, true);
            const auto&            names = series.state_names();
            std::vector<float>     widths(names.size(), -1.0f);
            // One draw for each state.
            std::ranges::stable_sort(bands, {}, &StateBand::state);
            for (std::size_t i = 0; i < bands.size(); ++i)
            {
                const StateBand& band  = bands[i];
                const auto       state = static_cast<std::size_t>(band.state);
                const Color      fill =
                    state_fill(series_view_color(series.state_color(state)), background);
                if (i == 0 || bands[i - 1].state != band.state)
                {
                    ui::Color c = for_target(fill, theme_);
                    c.a         = opacity;
                    draws.push_back(
                        {static_cast<std::uint32_t>(annotation_tri_scratch_.size() / 3), 0, c});
                }
                const float x0 = band.box.x;
                const float x1 = band.box.x + band.box.w;
                const float y0 = std::round(band.box.y);
                const float y1 = std::round(band.box.y + band.box.h);
                for (const auto& [x, y] :
                     {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}})
                    annotation_tri_scratch_.insert(annotation_tri_scratch_.end(), {x, y, 1.0f});
                draws.back().count += 6;

                if (!texts)
                    continue;
                if (widths[state] < 0.0f)
                    widths[state] =
                        text_renderer_.measure_text(names[state], font.preset, font.scale).width;
                if (!state_name_fits(band, widths[state], line))
                    continue;
                ui::Color ink = for_target(state_ink(fill, text), theme_);
                ink.a         = opacity;
                text_renderer_.draw_text(names[state],
                                         (x0 + x1) * 0.5f,
                                         (y0 + y1) * 0.5f,
                                         font.preset,
                                         packed(ink),
                                         TextAlign::Center,
                                         TextVAlign::Middle,
                                         font.scale);
            }
        }
        if (texts)
            text_renderer_.clear_clip_rect();
        if (draws.empty())
            continue;

        if (!ready)
            bind_screen_space_ubo(fw, fh);
        ready = true;
        watch_axes(*axes);
        auto&        gpu   = axes_gpu_data_[axes];
        const size_t bytes = annotation_tri_scratch_.size() * sizeof(float);
        if (!gpu.state_buffer[slot] || gpu.state_capacity[slot] < bytes)
        {
            if (gpu.state_buffer[slot])
                backend_.destroy_buffer(gpu.state_buffer[slot]);
            gpu.state_buffer[slot]   = backend_.create_buffer(BufferUsage::Vertex, bytes * 2);
            gpu.state_capacity[slot] = bytes * 2;
        }
        backend_.upload_buffer(gpu.state_buffer[slot], annotation_tri_scratch_.data(), bytes);

        const PixelRect clip = covering_pixels(std::max(0.0f, vp.x),
                                               std::max(0.0f, vp.y),
                                               std::min(fw, vp.x + vp.w),
                                               std::min(fh, vp.y + vp.h));
        backend_.set_scissor(clip.x, clip.y, clip.w, clip.h);
        backend_.bind_pipeline(stat_fill_pipeline_);
        backend_.bind_buffer(gpu.state_buffer[slot], 0);
        for (const Draw& d : draws)
        {
            SeriesPushConstants pc{};
            pc.color[0]   = d.color.r;
            pc.color[1]   = d.color.g;
            pc.color[2]   = d.color.b;
            pc.color[3]   = d.color.a;
            pc.line_width = 1.0f;
            backend_.push_constants(pc);
            backend_.draw(d.count, d.first);
        }
    }
}

}   // namespace spectra
