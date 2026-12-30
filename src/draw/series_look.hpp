#pragma once

#include <spectra/color.hpp>
#include <spectra/fwd.hpp>

namespace spectra
{

// How a series is shown in one view of its figure.
struct SeriesLook
{
    bool  visible = true;
    Color color;
    float opacity = 1.0f;
};

// The looks of a figure's series in one view (a window, a split pane), which
// may differ from the series' own.  FigureViewModel is one; the renderer
// knows no more of a view than this.
class SeriesLooks
{
   public:
    virtual ~SeriesLooks() = default;

    virtual SeriesLook look_of(const Series& series) const = 0;
    // Of what an axes draws around its series: grid, frame, ticks and texts.
    virtual float frame_opacity(const AxesBase& /*axes*/) const { return 1.0f; }
};

}   // namespace spectra
