#pragma once

// The style of an element after SVG inheritance, for the writers that have none
// of their own (PDF, pictures).

#include "io/vector_writer.hpp"

namespace spectra
{

// Style after SVG inheritance; defaults are SVG's initial values.
struct ResolvedStyle
{
    Color              color          = {0.0f, 0.0f, 0.0f, 1.0f};
    VectorPaint        fill           = VectorPaint::rgb({0.0f, 0.0f, 0.0f, 1.0f});
    float              fill_opacity   = 1.0f;
    VectorPaint        stroke         = VectorPaint::none();
    float              stroke_width   = 1.0f;
    float              stroke_opacity = 1.0f;
    VectorLineJoin     join           = VectorLineJoin::Unset;   // miter
    VectorLineCap      cap            = VectorLineCap::Unset;    // butt
    std::vector<float> dash;
};

// `s` over `parent`.  Opacities of 1 mean "not specified" (the SVG writer omits
// them), so they inherit like every unset field.
inline ResolvedStyle resolve_style(const ResolvedStyle& parent, const VectorStyle& s)
{
    ResolvedStyle r = parent;
    if (s.color)
        r.color = *s.color;
    if (s.fill.kind != PaintKind::Unset)
        r.fill = s.fill;
    if (s.fill_opacity < 0.999f)
        r.fill_opacity = s.fill_opacity;
    if (s.stroke.kind != PaintKind::Unset)
        r.stroke = s.stroke;
    if (s.stroke_width >= 0.0f)
        r.stroke_width = s.stroke_width;
    if (s.stroke_opacity < 0.999f)
        r.stroke_opacity = s.stroke_opacity;
    if (s.join != VectorLineJoin::Unset)
        r.join = s.join;
    if (s.cap != VectorLineCap::Unset)
        r.cap = s.cap;
    if (!s.dash.empty())
        r.dash = s.dash;
    return r;
}

inline bool paints(const VectorPaint& p)
{
    return p.kind == PaintKind::Rgb || p.kind == PaintKind::CurrentColor
           || p.kind == PaintKind::Gradient;
}

inline Color paint_color(const VectorPaint& p, const ResolvedStyle& r)
{
    return p.kind == PaintKind::Rgb ? p.color : r.color;
}

}   // namespace spectra
