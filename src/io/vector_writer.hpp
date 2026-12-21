#pragma once

// Format-neutral drawing interface of the vector exporters.
//
// The scene walk (io/vector_scene.cpp) turns a Figure into calls on a
// VectorWriter; SvgWriter (io/svg_export.cpp) serializes them as SVG elements
// and PdfWriter (io/pdf_export.cpp) as PDF content streams.
//
// The primitives (VectorStyle, VectorGroup, ...) and the sink interface now
// live in the draw layer (draw/draw_types.hpp, draw/draw_sink.hpp, where the
// sink is called DrawSink); VectorWriter stays as an alias so existing users
// compile unchanged.
//
// Conventions:
//  - Coordinates are figure pixels, origin top-left, Y down (the SVG user space).
//  - Path geometry is SVG path data restricted to M/L/H/V/Z (absolute and
//    relative, implicit lineto after M/L, space or comma separated).  The walk
//    builds it once; for_each_path_command() decodes it for non-SVG writers.
//  - Styles follow SVG semantics: a group's style is inherited by everything
//    drawn inside it, an element's style overrides it, and `opacity` multiplies
//    (it is not inherited).  Unset fields inherit.
//  - Fields that only shape the SVG source (class names, indentation, attribute
//    order) are carried along so SVG output stays stable; other writers ignore them.

#include <cstdint>
#include <optional>
#include <spectra/color.hpp>
#include <spectra/plot_style.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "draw/draw_sink.hpp"

namespace spectra
{

using VectorWriter = DrawSink;

// Decodes SVG path data (the subset described above) into absolute moveto /
// lineto / closepath calls.  Returns false on malformed data (calls made so far stand).
struct PathSink
{
    virtual ~PathSink()                      = default;
    virtual void move_to(double x, double y) = 0;
    virtual void line_to(double x, double y) = 0;
    virtual void close()                     = 0;
};
bool for_each_path_command(std::string_view d, PathSink& sink);

// Compact fixed-point number (2 decimals, trailing zeros trimmed, "-0" -> "0",
// non-finite -> "0"): the number format of SVG attributes and path data.
void        vector_put_num(std::string& out, double v);
std::string vector_num(double v);

}   // namespace spectra
