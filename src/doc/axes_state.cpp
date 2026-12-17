// Hand mapping between spectra::Axes and fb::AxesStateT (see doc_state.hpp).

#include <spectra/axes.hpp>

#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

namespace
{

std::unique_ptr<fb::TicksT> ticks_state(const TickResult* t)
{
    if (!t)
        return nullptr;
    auto out       = std::make_unique<fb::TicksT>();
    out->positions = t->positions;
    out->labels    = t->labels;
    return out;
}

}   // namespace

fb::AxesStateT capture(const Axes& axes)
{
    fb::AxesStateT s;
    s.title                 = axes.title();
    s.xlabel                = axes.xlabel();
    s.ylabel                = axes.ylabel();
    s.x_limits              = limits_state(axes.explicit_xlim());
    s.y_limits              = limits_state(axes.explicit_ylim());
    s.autoscale_mode        = static_cast<fb::AutoscaleMode>(axes.autoscale_mode());
    s.xscale                = static_cast<fb::ScaleType>(axes.xscale());
    s.yscale                = static_cast<fb::ScaleType>(axes.yscale());
    s.x_datetime            = axes.xaxis_datetime();
    s.y_datetime            = axes.yaxis_datetime();
    s.x_time_origin         = axes.xaxis_time_origin();
    s.grid                  = axes.grid_enabled();
    s.minor_grid            = axes.minor_grid_enabled();
    s.minor_ticks           = axes.minor_ticks_enabled();
    s.border                = axes.border_enabled();
    s.despine               = axes.despined();
    s.tick_direction        = static_cast<fb::TickDirection>(axes.tick_direction());
    s.x_tick_labels_visible = axes.x_tick_labels_visible();
    s.y_tick_labels_visible = axes.y_tick_labels_visible();
    s.xticks                = ticks_state(axes.manual_xticks());
    s.yticks                = ticks_state(axes.manual_yticks());
    s.bar_mode              = static_cast<fb::BarMode>(axes.bar_mode());
    s.colorbar_visible      = axes.colorbar_visible();
    s.colorbar_label        = axes.colorbar_label();

    const AxisStyle& style = axes.axis_style();
    s.tick_color           = color_state(style.tick_color);
    s.label_color          = color_state(style.label_color);
    s.grid_color           = color_state(style.grid_color);
    s.tick_length          = style.tick_length;
    s.label_size           = style.label_size;
    s.title_size           = style.title_size;
    s.grid_width           = style.grid_width;
    s.tick_size            = style.tick_size;

    s.default_line_width  = axes.default_line_width();
    s.default_marker_size = axes.default_marker_size();
    s.readout_x_name      = axes.readout().x_name;
    s.readout_y_name      = axes.readout().y_name;
    s.readout_slope       = axes.readout().slope;
    s.live_window         = axes.presented_buffer_seconds();
    if (const auto edge = axes.presented_buffer_right_edge())
        s.live_window_edge = std::make_unique<fb::Coordinate>(*edge);
    return s;
}

void apply(const fb::AxesStateT& s, Axes& axes)
{
    axes.title(s.title);
    axes.xlabel(s.xlabel);
    axes.ylabel(s.ylabel);

    // The live window first: turning it on clears the x limits and leaves
    // Manual autoscale, which the saved mode and limits then set back.
    axes.presented_buffer(0.0f);   // clears the window and its edge
    if (s.live_window > 0.0f)
        axes.presented_buffer(s.live_window);
    if (s.live_window_edge)
        axes.set_presented_buffer_right_edge(s.live_window_edge->value());

    // The mode before the limits: switching to an automatic mode clears the
    // fixed limits, switching to Manual freezes the current ones.
    axes.autoscale_mode(static_cast<AutoscaleMode>(s.autoscale_mode));
    if (s.x_limits)
        axes.xlim(s.x_limits->lower(), s.x_limits->upper());
    else if (axes.explicit_xlim())
        axes.clear_xlim();
    if (s.y_limits)
        axes.ylim(s.y_limits->lower(), s.y_limits->upper());
    else if (axes.explicit_ylim())
        axes.clear_ylim();

    axes.xscale(static_cast<ScaleType>(s.xscale));
    axes.yscale(static_cast<ScaleType>(s.yscale));
    axes.xaxis_datetime(s.x_datetime);
    axes.yaxis_datetime(s.y_datetime);
    axes.xaxis_time_origin(s.x_time_origin);
    axes.grid(s.grid);
    axes.minor_grid(s.minor_grid);
    axes.minor_ticks(s.minor_ticks);
    axes.show_border(s.border);
    axes.despine(s.despine);
    axes.tick_direction(static_cast<TickDirection>(s.tick_direction));
    axes.set_tick_labels_visible(s.x_tick_labels_visible, s.y_tick_labels_visible);
    if (s.xticks)
        axes.xticks(s.xticks->positions, s.xticks->labels);
    else
        axes.clear_xticks();
    if (s.yticks)
        axes.yticks(s.yticks->positions, s.yticks->labels);
    else
        axes.clear_yticks();
    axes.bar_mode(static_cast<BarMode>(s.bar_mode));
    axes.show_colorbar(s.colorbar_visible);
    axes.set_colorbar_label(s.colorbar_label);

    AxisStyle& style  = axes.axis_style();
    style.tick_color  = color_of(s.tick_color);
    style.label_color = color_of(s.label_color);
    style.grid_color  = color_of(s.grid_color);
    style.tick_length = s.tick_length;
    style.label_size  = s.label_size;
    style.title_size  = s.title_size;
    style.grid_width  = s.grid_width;
    style.tick_size   = s.tick_size;

    axes.set_series_defaults(s.default_line_width, s.default_marker_size);
    axes.readout({s.readout_x_name, s.readout_y_name, s.readout_slope});
}

}   // namespace spectra::doc
