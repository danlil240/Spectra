#include "ui/overlay/marked_events.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <spectra/figure.hpp>
#include <utility>

#include "core/axis_scale.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/overlay/axis_mapping.hpp"
#include "ui/overlay/time_cursors.hpp"

namespace spectra::events
{

namespace
{

// Runs @p change on the event's range in each of its plots.
void write(const Event& event, const std::function<void(MarkedRange&)>& change)
{
    for (const Event::Place& place : event.places)
    {
        std::vector<MarkedRange> ranges = place.axes->marked_ranges();
        if (place.index >= ranges.size())
            continue;
        change(ranges[place.index]);
        place.axes->marked_ranges(std::move(ranges));
    }
}

}   // namespace

std::vector<Event> marked_events(Figure& figure)
{
    std::vector<Event> events;
    for (const auto& axes : figure.axes_mut())
        for (std::size_t i = 0; axes && i < axes->marked_ranges().size(); ++i)
        {
            const std::uint32_t id    = axes->marked_ranges()[i].id;
            const EventKey      key   = id != 0
                                            ? EventKey{.id = id}
                                            : EventKey{.id = 0, .axes = axes->instance_id(), .index = i};
            const auto          known = std::ranges::find(events, key, &Event::key);
            // Twice in one plot: the second is an event of its own.
            if (known == events.end())
                events.push_back({key, {{axes.get(), i}}});
            else if (known->places.back().axes != axes.get())
                known->places.push_back({axes.get(), i});
            else
                events.push_back(
                    {{.id = 0, .axes = axes->instance_id(), .index = i}, {{axes.get(), i}}});
        }
    std::ranges::stable_sort(events, {}, [](const Event& e) { return e.range().start; });
    return events;
}

std::optional<Event> find_event(Figure& figure, const EventKey& key)
{
    for (Event& event : marked_events(figure))
        if (event.key == key)
            return std::move(event);
    return std::nullopt;
}

std::vector<Event> events_at(Figure& figure, const Axes& axes, double screen_x, double reach)
{
    const AxisMapping map(axes);
    const Rect&       vp    = axes.viewport();
    const auto        place = [&](double x)
    { return map.x_drawable(x) ? map.to_screen_x(x) : static_cast<double>(vp.x); };
    std::vector<Event> events = marked_events(figure);
    std::erase_if(
        events,
        [&](const Event& event)
        {
            if (std::ranges::none_of(event.places,
                                     [&](const Event::Place& p) { return p.axes == &axes; }))
                return true;
            const auto [lo, hi] =
                std::minmax({place(event.range().start), place(event.range().end)});
            return !(screen_x >= lo - reach && screen_x <= hi + reach);
        });
    return events;
}

std::vector<Axes*> plots_with_x_of(Figure& figure, const Axes& axes, const AxisLinkManager* links)
{
    // Those that time cursors set in it would cross.
    CursorPair at;
    at.home            = axes.is_twin() ? axes.twin_host() : &axes;
    const auto crossed = cursors::crossed_axes(figure, at, links);

    std::vector<Axes*> plots;
    for (const auto& ax : figure.axes_mut())
        if (std::ranges::find(crossed, ax.get()) != crossed.end())
            plots.push_back(ax.get());
    return plots;
}

std::optional<AxisLimits> view_with(const Axes& axes, double start, double end)
{
    const ScaleType  scale = axes.xscale();
    const AxisLimits view  = axis_space_limits(scale, axes.x_limits());
    const double     width = std::abs(view.max - view.min);
    const double     lo    = std::min(view.min, view.max);
    // On a log axis, what begins at 0 begins left of everything.
    const auto place = [&](double x)
    { return is_log_scale(scale) && x <= 0.0 ? lo : to_axis_space(scale, x); };
    const double a = place(start);
    const double b = place(end);
    if (!std::isfinite(a) || !std::isfinite(b) || !(width > 0.0))
        return std::nullopt;
    const bool fits = b - a <= width * 0.9;
    if (a >= lo && a <= lo + width && (b <= lo + width || !fits))
        return std::nullopt;
    const double from = fits ? (a + b - width) * 0.5 : a - width * 0.1;
    AxisLimits   to{from_axis_space(scale, from), from_axis_space(scale, from + width)};
    if (view.min > view.max)
        std::swap(to.min, to.max);
    return to;
}

std::string unused_name(Figure& figure)
{
    const std::vector<Event> events = marked_events(figure);
    for (std::size_t n = events.size() + 1;; ++n)
    {
        std::string name = std::format("Event {}", n);
        if (std::ranges::none_of(events, [&](const Event& e) { return e.range().name == name; }))
            return name;
    }
}

EventKey keep_event(UndoManager*           undo,
                    Figure&                figure,
                    const Axes&            axes,
                    MarkedRange            range,
                    const AxisLinkManager* links)
{
    range.id = 1;
    for (const auto& ax : figure.axes())
        if (ax)
            for (const MarkedRange& r : ax->marked_ranges())
                range.id = std::max(range.id, r.id + 1);
    const std::vector<Axes*> plots = plots_with_x_of(figure, axes, links);
    edit(undo,
         figure,
         "Keep event " + range.name,
         [&]()
         {
             for (Axes* ax : plots)
             {
                 std::vector<MarkedRange> ranges = ax->marked_ranges();
                 ranges.push_back(range);
                 ax->marked_ranges(std::move(ranges));
             }
         });
    return {.id = range.id};
}

void change_event(UndoManager*                             undo,
                  Figure&                                  figure,
                  const Event&                             event,
                  const std::string&                       label,
                  const std::function<void(MarkedRange&)>& change)
{
    edit(undo, figure, label, [&]() { write(event, change); });
}

void remove_event(UndoManager* undo, Figure& figure, const Event& event)
{
    edit(undo,
         figure,
         "Remove event " + event.range().name,
         [&]()
         {
             for (const Event::Place& place : event.places)
             {
                 std::vector<MarkedRange> ranges = place.axes->marked_ranges();
                 if (place.index < ranges.size())
                     ranges.erase(ranges.begin() + static_cast<std::ptrdiff_t>(place.index));
                 place.axes->marked_ranges(std::move(ranges));
             }
         });
}

std::optional<EdgeDrag::Edge> EdgeDrag::edge_at(Figure&     figure,
                                                const Axes& axes,
                                                double      screen_x,
                                                double      reach)
{
    if (axes.marked_ranges().empty())
        return std::nullopt;
    const AxisMapping   map(axes);
    std::optional<Edge> nearest;
    for (Event& event : marked_events(figure))
        for (const Event::Place& place : event.places)
        {
            if (place.axes != &axes)
                continue;
            const MarkedRange& r = axes.marked_ranges()[place.index];
            for (const bool end : {false, true})
            {
                const double x = end ? r.end : r.start;
                if (!map.x_drawable(x))
                    continue;
                const double off = screen_x - map.to_screen_x(x);
                // Of two at one place, the end is right of the start.
                const double away = std::abs(off) - (end == (off > 0.0) ? 0.25 : 0.0);
                if (std::abs(off) <= reach && away < reach)
                {
                    reach   = away;
                    nearest = Edge{event, end};
                }
            }
            break;
        }
    return nearest;
}

bool EdgeDrag::press(Figure& figure, const Axes& axes, double screen_x, double reach)
{
    axes_id_        = 0;
    const auto edge = edge_at(figure, axes, screen_x, reach);
    if (!edge)
        return false;
    const auto place =
        std::ranges::find(edge->event.places,
                          &axes,
                          [](const Event::Place& p) -> const Axes* { return p.axes; });
    const MarkedRange& r = axes.marked_ranges()[place->index];
    key_                 = edge->event.key;
    axes_id_             = axes.instance_id();
    figure_id_           = figure.instance_id();
    end_                 = edge->end;
    from_                = end_ ? r.end : r.start;
    other_               = end_ ? r.start : r.end;
    now_                 = from_;
    offset_              = screen_x - AxisMapping(axes).to_screen_x(from_);
    return true;
}

// The range from the end in hand at @p x to the other one, whichever is first.
void EdgeDrag::set(Figure& figure, double x)
{
    if (!active() || figure.instance_id() != figure_id_ || !std::isfinite(x))
        return;
    const std::optional<Event> event = find_event(figure, key_);
    if (!event)
        return;
    now_ = x;
    write(*event,
          [&](MarkedRange& r)
          {
              r.start = std::min(x, other_);
              r.end   = std::max(x, other_);
          });
}

void EdgeDrag::move(Figure& figure, double screen_x)
{
    for (const auto& axes : figure.axes())
        if (axes && axes->instance_id() == axes_id_)
        {
            const Rect&  vp = axes->viewport();
            const double at =
                std::clamp<double>(screen_x - offset_, vp.x, static_cast<double>(vp.x) + vp.w);
            set(figure, AxisMapping(*axes).to_data_x(at));
            return;
        }
}

void EdgeDrag::release(UndoManager* undo, Figure& figure)
{
    const double to = now_;
    cancel(figure);
    if (to == from_ || figure.instance_id() != figure_id_)
        return;
    const std::optional<Event> event = find_event(figure, key_);
    if (!event)
        return;
    change_event(undo,
                 figure,
                 *event,
                 "Move event " + event->range().name,
                 [&](MarkedRange& r)
                 {
                     r.start = std::min(to, other_);
                     r.end   = std::max(to, other_);
                 });
}

void EdgeDrag::cancel(Figure& figure)
{
    set(figure, from_);
    axes_id_ = 0;
}

}   // namespace spectra::events
