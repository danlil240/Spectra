#pragma once

// The format-neutral vector export walk shared by the SVG and PDF exporters.

#include <spectra/export.hpp>
#include <spectra/plot_style.hpp>
#include <vector>

#include "io/svg_export_internal.hpp"
#include "io/vector_writer.hpp"

namespace spectra
{

class Figure;
class Series;

// Draws `figure` (layout already computed) through `writer`: every 2D axes, then
// every 3D axes, with the chrome colours of `style`.  The document background is
// the writer's job (style.background).
void draw_vector_scene(const Figure&        figure,
                       const SvgStyle&      style,
                       const SvgExportHost& host,
                       VectorWriter&        writer);

// Chrome colours for an export without an explicit SvgStyle: the light theme, or
// the figure's FigureStyle::background_override with matching ink.
SvgStyle default_svg_style_for(const Figure& figure);

// How the walk draws markers, dashes and series colours, for the HTML export,
// which draws them again in the browser.
std::vector<MarkerPart> vector_marker_parts(MarkerStyle style, float size, float edge_mix);
std::vector<float>      vector_dash_array(LineStyle style, float width);
std::vector<float>      vector_dash_array(const DashPattern& pattern, float width);
Color                   vector_series_color(const Series& series, const SvgStyle& style);
// `edge_mix` of the dots of a scatter without a marker style (0 with one).
float vector_scatter_edge(MarkerStyle marker, bool has_colormap, const SvgStyle& style);

}   // namespace spectra
