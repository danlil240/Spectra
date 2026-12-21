#pragma once

// The sink interface of the draw layer: one virtual call per primitive of
// draw/draw_types.hpp.  The io/ exporters implement it (SvgWriter, PdfWriter);
// draw/draw_list.hpp records the calls and replays them into any sink.
//
// Conventions: coordinates are figure pixels, origin top-left, Y down; styles
// follow the SVG semantics described in draw/draw_types.hpp.

#include <span>

#include "draw/data_map.hpp"
#include "draw/draw_types.hpp"

namespace spectra
{

class DrawSink
{
   public:
    virtual ~DrawSink() = default;

    // Definitions; the returned handles are referenced by later calls.
    virtual int define_clip_rect(double x, double y, double w, double h) = 0;
    // Gradient of `color` from alpha a0 at (x1, y1) to a1 at (x2, y2), padded.
    virtual int  define_linear_gradient(double       x1,
                                        double       y1,
                                        double       x2,
                                        double       y2,
                                        const Color& color,
                                        float        a0,
                                        float        a1)                         = 0;
    virtual void define_marker(int id, std::span<const MarkerPart> parts) = 0;

    virtual void begin_group(const VectorGroup& g) = 0;
    virtual void end_group()                       = 0;

    virtual void path(int indent, std::string_view d, const VectorStyle& s)                  = 0;
    virtual void line(int                indent,
                      double             x1,
                      double             y1,
                      double             x2,
                      double             y2,
                      const VectorStyle& s)                                                  = 0;
    virtual void polygon(int indent, std::span<const VectorPoint> pts, const VectorStyle& s) = 0;
    virtual void circle(int indent, double cx, double cy, double r, const VectorStyle& s)    = 0;
    virtual void
    rect(int indent, double x, double y, double w, double h, double rx, const VectorStyle& s) = 0;
    // An instance of a define_marker() symbol at (x, y).
    virtual void use_marker(int indent, int marker, double x, double y, const VectorStyle& s) = 0;
    // Markers at the points of a series: the default maps every finite point
    // to pixels (dropping points outside the viewport plus m.margin) and calls
    // use_marker() for it.  Recorders record the series instead of the points.
    virtual void marker_series(int indent, int marker, const MarkerSeries& m, const VectorStyle& s);
    // An RGBA8 raster (top row first, straight alpha) of px_w x px_h pixels
    // stretched over the rectangle (x, y, w, h).  `pixelated` scales it without
    // smoothing (one block per pixel); `opacity` multiplies its alpha.
    virtual void image(int                      indent,
                       double                   x,
                       double                   y,
                       double                   w,
                       double                   h,
                       std::span<const uint8_t> rgba,
                       uint32_t                 px_w,
                       uint32_t                 px_h,
                       bool                     pixelated,
                       float                    opacity,
                       std::string_view         cls) = 0;
    virtual void text(const VectorText& t)   = 0;
    // A plugin series that could not be exported (SVG: an XML comment in its place).
    virtual void note_skipped_series(std::string_view type_name,
                                     std::string_view label,
                                     std::string_view reason) = 0;

    // Format name for log messages ("SVG", "PDF").
    [[nodiscard]] virtual const char* format_name() const = 0;
};

}   // namespace spectra