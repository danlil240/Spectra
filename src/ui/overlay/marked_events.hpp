#pragma once

// marked_events.hpp — the events of a figure: marked ranges (Axes::marked_ranges()) that
// every plot over the same x shows.  Changes go to all of them, as one undo step.  No UI here.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/marked_range.hpp>
#include <string>
#include <vector>

namespace spectra
{
class AxisLinkManager;
class Figure;
class UndoManager;
}   // namespace spectra

namespace spectra::events
{

/// Which one: the same in the next frame, when the list may have changed.
struct EventKey
{
    std::uint32_t id    = 0;   // MarkedRange::id; without one, the place:
    std::uint64_t axes  = 0;   // AxesBase::instance_id()
    std::size_t   index = 0;

    bool operator==(const EventKey&) const = default;
};

struct Event
{
    struct Place
    {
        Axes*       axes  = nullptr;
        std::size_t index = 0;   // in its marked_ranges()
    };
    EventKey           key;
    std::vector<Place> places;   // in plot order, at least one

    [[nodiscard]] const MarkedRange& range() const
    {
        return places.front().axes->marked_ranges()[places.front().index];
    }
};

/// The events of @p figure from the first start to the last.
std::vector<Event>   marked_events(Figure& figure);
std::optional<Event> find_event(Figure& figure, const EventKey& key);

/// The events of the plot @p axes that are at @p screen_x, or @p reach pixels from there.
std::vector<Event> events_at(Figure& figure, const Axes& axes, double screen_x, double reach);

/// The plots of @p figure (no right Y axes) in which an x of @p axes is the same place.
std::vector<Axes*> plots_with_x_of(Figure& figure, const Axes& axes, const AxisLinkManager* links);

/// The x limits that show @p start to @p end in @p axes, as wide as its view is now.
/// Nothing when they are in view.  What is longer than the view begins in it.
std::optional<AxisLimits> view_with(const Axes& axes, double start, double end);

/// "Event 3": a name that no event of @p figure has.
std::string unused_name(Figure& figure);

/// Marks @p range in every plot over the x of @p axes.  Its id is given here.
EventKey keep_event(UndoManager*           undo,
                    Figure&                figure,
                    const Axes&            axes,
                    MarkedRange            range,
                    const AxisLinkManager* links);

/// Runs @p change on @p event in each of its plots, as the undo step @p label.
void change_event(UndoManager*                             undo,
                  Figure&                                  figure,
                  const Event&                             event,
                  const std::string&                       label,
                  const std::function<void(MarkedRange&)>& change);
void remove_event(UndoManager* undo, Figure& figure, const Event& event);

/// Dragging an end of an event in a plot.
class EdgeDrag
{
   public:
    struct Edge
    {
        Event event;
        bool  end = false;   // else its start
    };
    /// The end of an event at most @p reach pixels from @p screen_x in @p axes.
    static std::optional<Edge> edge_at(Figure&     figure,
                                       const Axes& axes,
                                       double      screen_x,
                                       double      reach);

    [[nodiscard]] bool active() const { return axes_id_ != 0; }
    /// False: there is none to take.
    bool press(Figure& figure, const Axes& axes, double screen_x, double reach);
    void move(Figure& figure, double screen_x);
    /// One undo step, or nothing when the end is back where it was.
    void release(UndoManager* undo, Figure& figure);
    void cancel(Figure& figure);

   private:
    void set(Figure& figure, double x);

    EventKey      key_;
    std::uint64_t figure_id_ = 0;
    std::uint64_t axes_id_   = 0;   // of the plot the mouse is in
    bool          end_       = false;
    double        offset_    = 0.0;   // from the end to the mouse, in pixels
    double        from_      = 0.0;   // the end before
    double        other_     = 0.0;   // the other end
    double        now_       = 0.0;
};

}   // namespace spectra::events
