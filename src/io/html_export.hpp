#pragma once

// A figure as one HTML file: its data and a small viewer (html_viewer.js) that
// draws it on a canvas, so that whoever gets the file can zoom and read values in
// a browser, without Spectra and without a network connection.  Hidden series are not
// in it.
//
// What a series looks like comes from the same series modules as the renderer and
// the SVG / PDF export (draw/series_module.hpp), for all of its data instead of
// for a view.  3D axes are pictures.

#include <cstddef>
#include <optional>
#include <spectra/export.hpp>
#include <string>
#include <vector>

#include "io/svg_export_internal.hpp"

namespace spectra
{

class Figure;

// What a window shows on a figure that the figure does not hold.
struct HtmlExtras
{
    // A note or a data tip: a box beside a point of a plot.
    struct Note
    {
        std::size_t              axes  = 0;       // index in Figure::axes()
        bool                     right = false;   // y is on the right axis
        double                   x     = 0.0;
        double                   y     = 0.0;
        std::vector<std::string> lines{};   // plain text
        std::optional<float>     dx{};      // of the box's centre from the point, in
        std::optional<float>     dy{};      // pixels; none: above the point
        std::optional<Color>     ink{};     // text
        std::optional<Color>     edge{};    // border and arrow
        // The series of a data tip: gives the border colour.  The tip of a hidden series
        // is not in the page.
        int series = -1;
    };
    std::vector<Note> notes;
    // Plots (indices in Figure::axes()) whose x axes move together.
    std::vector<std::vector<std::size_t>> linked_x;
};

// More points than this in a series are reduced: of every stretch the first, the
// lowest, the highest and the last stay, and the gaps.  The page says so.
inline constexpr std::size_t HTML_MAX_POINTS = 200000;
// More cells than this in an image are averaged.
inline constexpr std::size_t HTML_MAX_CELLS = 4000000;

// The caller computes the layout, as for SVG: 3D axes are drawn at its size.
std::string html_export_to_string(const Figure&        figure,
                                  const SvgStyle&      style,
                                  const SvgExportHost& host,
                                  const HtmlExtras&    extras = {});

bool html_export_write(const std::string&   path,
                       const Figure&        figure,
                       const SvgStyle&      style,
                       const SvgExportHost& host,
                       const HtmlExtras&    extras = {});

// Indices of the points kept of a series with more than `limit` of them, in order.
// `x` or `y` that are not finite are gaps: one stays wherever there were some.
std::vector<std::size_t> html_kept_points(const std::vector<double>& x,
                                          const std::vector<double>& y,
                                          std::size_t                limit);

}   // namespace spectra
