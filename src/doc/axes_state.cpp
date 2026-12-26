// Mapping between spectra::Axes and fb::AxesStateT (see doc_state.hpp): the
// fields the schema marks manual; generated/doc_state_mapping.cpp does the rest.

#include <spectra/axes.hpp>

#include "doc/generated/doc_state_mapping.hpp"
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

std::vector<std::unique_ptr<fb::MarkedRangeT>> ranges_state(const std::vector<MarkedRange>& ranges)
{
    std::vector<std::unique_ptr<fb::MarkedRangeT>> out;
    out.reserve(ranges.size());
    for (const MarkedRange& r : ranges)
    {
        auto o   = std::make_unique<fb::MarkedRangeT>();
        o->start = r.start;
        o->end   = r.end;
        o->name  = r.name;
        o->note  = r.note;
        o->color = color_state(r.color);
        o->id    = r.id;
        out.push_back(std::move(o));
    }
    return out;
}

std::vector<MarkedRange> ranges_of(const std::vector<std::unique_ptr<fb::MarkedRangeT>>& state)
{
    std::vector<MarkedRange> out;
    out.reserve(state.size());
    for (const auto& o : state)
        if (o)
            out.push_back({o->start, o->end, o->name, o->note, color_of(o->color), o->id});
    return out;
}

}   // namespace

fb::AxesStateT capture(const Axes& axes)
{
    fb::AxesStateT s;
    capture_generated(axes, s);
    s.x_limits              = limits_state(axes.explicit_xlim());
    s.y_limits              = limits_state(axes.explicit_ylim());
    s.autoscale_mode        = static_cast<fb::AutoscaleMode>(axes.autoscale_mode());
    s.x_tick_labels_visible = axes.x_tick_labels_enabled();
    s.y_tick_labels_visible = axes.y_tick_labels_enabled();
    s.xticks                = ticks_state(axes.manual_xticks());
    s.yticks                = ticks_state(axes.manual_yticks());
    s.default_line_width    = axes.default_line_width();
    s.default_marker_size   = axes.default_marker_size();
    s.readout_x_name        = axes.readout().x_name;
    s.readout_y_name        = axes.readout().y_name;
    s.readout_slope         = axes.readout().slope;
    s.live_window           = axes.presented_buffer_seconds();
    s.marked_ranges         = ranges_state(axes.marked_ranges());
    if (const auto edge = axes.presented_buffer_right_edge())
        s.live_window_edge = std::make_unique<fb::Coordinate>(*edge);
    return s;
}

void apply(const fb::AxesStateT& s, Axes& axes)
{
    // The live window first: turning it on clears the x limits and leaves
    // Manual autoscale, which the saved mode and limits then set back.
    // A twin's window is its host's, which is set already.  A state saved before
    // the two were one has none for the twin: it must not end the host's.
    if (s.live_window > 0.0f || !axes.is_twin())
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

    // The rest after the limits (the scales as before); none of it depends on
    // the order among them.
    apply_generated(s, axes);
    axes.set_tick_labels_visible(s.x_tick_labels_visible, s.y_tick_labels_visible);
    if (s.xticks)
        axes.xticks(s.xticks->positions, s.xticks->labels);
    else
        axes.clear_xticks();
    if (s.yticks)
        axes.yticks(s.yticks->positions, s.yticks->labels);
    else
        axes.clear_yticks();
    axes.set_series_defaults(s.default_line_width, s.default_marker_size);
    axes.readout({s.readout_x_name, s.readout_y_name, s.readout_slope});
    axes.marked_ranges(ranges_of(s.marked_ranges));
}

}   // namespace spectra::doc
