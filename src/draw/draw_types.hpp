#pragma once

// The primitives of a draw list (drawn by draw/draw_list.hpp, delivered to a
// DrawSink in draw/draw_sink.hpp): the styles, groups, text and marker parts
// the io/ scene walk passes to the exporters.  Coordinates are figure pixels,
// origin top-left, Y down.
//
// Conventions:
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
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

enum class PaintKind : uint8_t
{
    Unset,          // inherit
    None,           // fill="none"
    Rgb,            // explicit colour (alpha ignored: opacity is separate)
    CurrentColor,   // the inherited `color`
    Gradient,       // a define_linear_gradient() handle
};

struct VectorPaint
{
    PaintKind kind     = PaintKind::Unset;
    Color     color    = {};
    int       gradient = -1;

    static VectorPaint none() { return {PaintKind::None, {}, -1}; }
    static VectorPaint rgb(const Color& c) { return {PaintKind::Rgb, c, -1}; }
    static VectorPaint current() { return {PaintKind::CurrentColor, {}, -1}; }
    static VectorPaint gradient_ref(int id) { return {PaintKind::Gradient, {}, id}; }
};

enum class VectorLineCap : uint8_t
{
    Unset,
    Butt,
    Round,
};

enum class VectorLineJoin : uint8_t
{
    Unset,
    Round,
};

struct VectorStyle
{
    std::string_view     cls;     // SVG class attribute (semantic role)
    std::optional<Color> color;   // currentColor (rgb only)
    VectorPaint          fill;
    float                fill_opacity = 1.0f;
    VectorPaint          stroke;
    float                stroke_width   = -1.0f;   // < 0: unset
    float                stroke_opacity = 1.0f;
    VectorLineJoin       join           = VectorLineJoin::Unset;
    VectorLineCap        cap            = VectorLineCap::Unset;
    std::vector<float>   dash;                  // empty: solid
    float                opacity     = 1.0f;    // element opacity (multiplies)
    bool                 crisp_edges = false;   // rendering hint
    // SVG attribute order: stroke-opacity before stroke-width.
    bool opacity_before_width = false;
};

struct VectorGroup
{
    int                             indent = 0;   // SVG source indentation (spaces)
    VectorStyle                     style;
    std::string_view                data_type;   // SVG data-type attribute
    int                             clip = -1;   // define_clip_rect() handle
    std::optional<std::string_view> tooltip;     // hover text (SVG <title>)
};

enum class VectorAnchor : uint8_t
{
    Start,
    Middle,
    End,
};

struct VectorText
{
    int              indent = 4;
    std::string_view text;
    double           x       = 0.0;
    double           y       = 0.0;    // baseline
    float            font_px = 0.0f;   // as the renderer counts it: see inter_em_px()
    Color            color;            // fill colour; alpha = fill opacity
    VectorAnchor     anchor = VectorAnchor::Start;
    std::string_view cls;   // non-empty: annotation text (SVG attribute order differs)
    bool             medium_weight = false;   // font-weight 500 (titles)
    bool             bold          = false;   // Inter Bold; medium_weight does not count then
    // Rotation (degrees, SVG sense: positive = clockwise on screen) about (rot_x, rot_y).
    bool   rotated = false;
    double rot_deg = 0.0;
    double rot_x   = 0.0;
    double rot_y   = 0.0;
    // Halo: an outline of halo_width pixels in halo_color painted under the
    // glyphs (SVG paint-order stroke; PDF a stroked copy first).
    bool  halo       = false;
    Color halo_color = {};
    float halo_width = 0.0f;
};

struct VectorPoint
{
    double x, y;
};

// One part of a marker symbol, centred on the marker position (pixels, Y down).
// Parts paint in currentColor unless `rim` is set.
struct MarkerPart
{
    enum class Kind : uint8_t
    {
        Circle,
        Polygon,
        Path,   // stroked SVG path data (plus / cross)
    };
    Kind                     kind         = Kind::Circle;
    bool                     filled       = true;   // fill, else stroke with stroke_width
    float                    radius       = 0.0f;
    float                    stroke_width = 0.0f;
    std::vector<VectorPoint> points;
    std::string              d;
    // Rim of the default scatter dot: stroked in white (or black) at rim_opacity.
    bool  rim         = false;
    bool  rim_white   = true;
    float rim_opacity = 1.0f;
    // A filled part in a colour of its own, not in that of the marker.
    std::optional<Color> color;
};

}   // namespace spectra