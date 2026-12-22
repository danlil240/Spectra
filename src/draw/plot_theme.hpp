#pragma once

#include <spectra/fwd.hpp>

namespace spectra::ui
{

struct ThemeColors;
struct DataPalette;
enum class CVDType;

// What the renderer asks of the active theme.  ThemeManager is one; the
// renderer knows no more of the UI's theme than this.
class PlotTheme
{
   public:
    virtual ~PlotTheme() = default;

    virtual const ThemeColors& colors() const = 0;
    // The colours are sRGB and are made linear before they are drawn.
    virtual bool linear_colors() const = 0;
    // Colour vision deficiency that plots are shown with (None for exports).
    virtual CVDType cvd_preview() const = 0;

    // The colours and the data palette for a figure's plot surface: its
    // background override, or else the theme's canvas.
    virtual ThemeColors        plot_surface_colors(const FigureStyle& style) const       = 0;
    virtual const DataPalette& plot_surface_data_palette(const FigureStyle& style) const = 0;
};

}   // namespace spectra::ui
