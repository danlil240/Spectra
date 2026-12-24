#pragma once

// RosBagTransport — the open bag's playhead on the plots of one window, and
// its keys.
//
// Plots with lines read from the open bag show a line at the playhead with the
// values there: drag it to scrub, or click the time axis to jump there.  While a bag is open the
// keys that play, follow and pan plots drive it instead (see action_for()).

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <spectra/color.hpp>

#include "bag_playhead.hpp"

namespace spectra
{
class Axes;
class Figure;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class BagPlayer;

class RosBagTransport
{
   public:
    enum class Action
    {
        None,
        PlayPause,
        Start,
        End,
        StepBack,
        StepForward,
    };

    // `shows_bag` says whether an axes has lines of the open bag.
    explicit RosBagTransport(std::function<bool(const Axes&)> shows_bag);

    // What the key bound to an app command does while a bag is open:
    // Space, Home, End, Left and Right by default.
    static Action action_for(std::string_view command_id);

    // Whether the keys act on the bag while `active` has the focus: it shows the bag, or
    // nothing at all.  A figure with other data keeps them.
    bool takes_keys(const Figure* active) const;

    // `figures` are those on screen: a step is 1 % of the first bag plot.
    void run(Action action, BagPlayer& player, std::span<Figure* const> figures) const;

    // Draws the playhead on the bag plots of `figures` and takes the mouse on it and
    // on the time axis below the plot.  Inside an ImGui frame; a no-op without ImGui.
    void draw(BagPlayer& player, std::span<Figure* const> figures);

    static PlotXAxis x_axis(const Axes& ax);

    // What the visible lines of a plot show at bag time `sec`: their last sample up to then.
    // A line that has none, or a gap there, has no value.
    struct Value
    {
        std::string label;
        Color       color;
        bool        known = false;
        double      value = 0.0;
    };
    static std::vector<Value> values_at(const Axes& ax, double sec);

   private:
    std::function<bool(const Axes&)> shows_bag_;
};

}   // namespace spectra::adapters::ros2
