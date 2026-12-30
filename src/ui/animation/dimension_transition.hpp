#pragma once

// dimension_transition.hpp — a plot that became a 2D or a 3D one turns into it on the screen.
//
// The document changes at once (ui/commands/dimension_ops.hpp): there is only ever a real 2D
// plot or a real 3D one.  When a grid cell holds another plot of the same curves than in the
// last frame, whatever changed it (a menu, a drop, undo, another window), it is drawn for a
// moment as a 3D plot whose camera moves from the one view to the other.  Straight on, the box
// fills the plot area of the 2D plot and every point is on the pixel the 2D plot has it on, so
// nothing jumps when the real plot takes over.
//
// Nothing here is in the document: what is drawn only for the moment is in the figure while it
// is drawn, and out again before anything else runs.

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/fwd.hpp>
#include <spectra/math3d.hpp>

#include "core/flat_view.hpp"
#include "draw/series_look.hpp"

namespace spectra
{

// How a plot is seen: a 3D one, or a 2D one as the box of a 3D plot seen straight on.
struct PlotView
{
    std::array<AxisLimits, 3> limits{};
    std::array<bool, 3>       known{};   // a 2D plot has no limits on the axis it does not show
    Rect                      viewport;
    quat                      turn = quat_identity();   // from the box to the camera
    vec3                      target;
    double                    half_width  = 0.0;   // of what the viewport shows, at the target
    double                    half_height = 0.0;
    double                    perspective = 0.0;    // half_height / distance; 0: orthographic
    float                     flat        = 0.0f;   // 1: seen as a 2D plot
};

PlotView view_of_3d(const Axes3D& axes);
PlotView view_of_flat(FlatPlane plane, AxisLimits x, AxisLimits y, const Rect& viewport);
// Between @p a (0) and @p b (1).  Two flat views turn through a 3D one.
PlotView view_between(const PlotView& a, const PlotView& b, double t);
// Whether there is a way from the one to the other: no reversed axis on one side only.
bool views_connect(const PlotView& a, const PlotView& b);
// Shows @p axes as @p view.
void apply_view(const PlotView& view, Axes3D& axes);

class DimensionTransition
{
   public:
    static constexpr double DURATION = 0.7;   // seconds

    DimensionTransition();
    ~DimensionTransition();
    DimensionTransition(const DimensionTransition&)            = delete;
    DimensionTransition& operator=(const DimensionTransition&) = delete;

    // A window draws its next frame, @p dt seconds after the last one.  Without @p animate
    // (reduced motion) the plots change at once.
    void next_frame(double dt, bool animate);
    void next_frame(bool animate);   // by the clock

    // Calls @p render to draw @p fig, with the looks to draw it with: @p looks, or those of a
    // plot that turns.
    using Render = std::function<void(const SeriesLooks*)>;
    void draw(Figure& fig, const SeriesLooks* looks, const Render& render);

    // Whether a plot turns: the window has to draw the next frame too.
    bool is_active() const;

   private:
    struct Motion;
    struct Cell;
    struct Shown;
    class Drawing;

    void observe(Figure& fig, Shown& shown);

    // By Figure::instance_id(): what the last frame showed.
    std::unordered_map<std::uint64_t, std::unique_ptr<Shown>> figures_;
    std::chrono::steady_clock::time_point                     last_{};
    std::uint64_t                                             frame_   = 0;
    bool                                                      animate_ = true;
};

}   // namespace spectra
