// Mapping between spectra::Figure, spectra::TextAnnotation and their states
// (see doc_state.hpp): the fields the schema marks manual;
// generated/doc_state_mapping.cpp does the rest.

#include <cmath>
#include <spectra/annotation.hpp>
#include <spectra/figure.hpp>
#include <spectra/style.hpp>

#include "doc/generated/doc_state_mapping.hpp"
#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

// ─── Figure ──────────────────────────────────────────────────────────────────

fb::FigureStateT capture(const Figure& figure)
{
    fb::FigureStateT s;
    capture_generated(figure, s);
    s.width      = figure.width();
    s.height     = figure.height();
    s.share_x    = static_cast<fb::ShareAxes>(figure.share_x());
    s.share_y    = static_cast<fb::ShareAxes>(figure.share_y());
    s.style_name = figure.style_name();

    const FigureStyle& st = figure.style();
    if (st.background_override)
        s.background = std::make_unique<fb::Color>(color_state(st.background));

    const LegendConfig& lc = figure.legend();
    if (lc.uses_bg_color())
        s.legend_fill = std::make_unique<fb::Color>(color_state(lc.bg_color));
    if (lc.uses_border_color())
        s.legend_border = std::make_unique<fb::Color>(color_state(lc.border_color));

    if (const auto& sp = figure.spectrum())
    {
        s.spectrum            = std::make_unique<fb::SpectrumStateT>();
        s.spectrum->view      = sp->view;
        s.spectrum->window    = sp->window;
        s.spectrum->nperseg   = sp->nperseg;
        s.spectrum->overlap   = sp->overlap;
        s.spectrum->linear    = sp->linear;
        s.spectrum->unit      = sp->unit;
        s.spectrum->source    = sp->source;
        s.spectrum->live      = sp->live;
        s.spectrum->taken     = sp->taken;
        s.spectrum->amplitude = sp->amplitude;
        s.spectrum->detrend   = sp->detrend;
    }
    return s;
}

void apply(const fb::FigureStateT& s, Figure& figure)
{
    figure.set_size(s.width, s.height);
    // Only a changed mode: setting one regroups every axes, which drops the
    // links made with Axes::sharex() / sharey() (an undo of another figure
    // property would unlink them).
    if (figure.share_x() != static_cast<ShareAxes>(s.share_x))
        figure.share_x(static_cast<ShareAxes>(s.share_x));
    if (figure.share_y() != static_cast<ShareAxes>(s.share_y))
        figure.share_y(static_cast<ShareAxes>(s.share_y));
    // Only the sheet's name: the axes keep their own (saved) style.
    // Only a changed name: the figure's sheet may be a customised copy (the
    // settings' plot defaults) that the built-in one of that name would replace.
    if (figure.style_name() != s.style_name)
    {
        const StyleSheet* sheet = s.style_name.empty() ? nullptr : style::find(s.style_name);
        figure.set_style_sheet(sheet ? std::optional<StyleSheet>(*sheet) : std::nullopt);
    }

    // The figure style and legend after the style sheet, as they always were.
    apply_generated(s, figure);

    FigureStyle& st        = figure.style();
    st.background_override = s.background != nullptr;
    if (s.background)
        st.background = color_of(*s.background);

    LegendConfig& lc    = figure.legend();
    lc.has_bg_color     = s.legend_fill != nullptr;
    lc.bg_color         = s.legend_fill ? color_of(*s.legend_fill) : Color{};
    lc.has_border_color = s.legend_border != nullptr;
    lc.border_color     = s.legend_border ? color_of(*s.legend_border) : Color{};

    if (s.spectrum)
    {
        FigureSpectrum sp;
        sp.view      = s.spectrum->view;
        sp.window    = s.spectrum->window;
        sp.nperseg   = s.spectrum->nperseg;
        sp.overlap   = s.spectrum->overlap;
        sp.linear    = s.spectrum->linear;
        sp.unit      = s.spectrum->unit;
        sp.source    = s.spectrum->source;
        sp.live      = s.spectrum->live;
        sp.taken     = s.spectrum->taken;
        sp.amplitude = s.spectrum->amplitude;
        sp.detrend   = s.spectrum->detrend;
        figure.set_spectrum(std::move(sp));
    }
    else
        figure.set_spectrum(std::nullopt);
}

// ─── Text annotation ─────────────────────────────────────────────────────────

fb::AnnotationStateT capture(const TextAnnotation& ann)
{
    fb::AnnotationStateT s;
    capture_generated(ann, s);
    // The double goes along only where the float rounds it.
    const auto split = [](double v, double& v64)
    {
        const auto f = static_cast<float>(v);
        v64          = std::isfinite(v) && f != v ? v : 0.0;
        return f;
    };
    s.x     = split(ann.x(), s.x64);
    s.y     = split(ann.y(), s.y64);
    s.text  = ann.text();
    s.color = color_state(ann.color());
    if (ann.has_arrow())
    {
        const float x = split(ann.arrow_x(), s.arrow_x64);
        const float y = split(ann.arrow_y(), s.arrow_y64);
        s.arrow_to    = std::make_unique<fb::Vec2>(x, y);
    }
    if (const auto& box = ann.bbox())
    {
        s.box             = std::make_unique<fb::TextBoxT>();
        s.box->pad        = box->pad;
        s.box->fill       = color_state(box->fill);
        s.box->edge       = color_state(box->edge);
        s.box->edge_width = box->edge_width;
    }
    s.halo       = ann.halo();
    s.halo_color = color_state(ann.halo_color());
    return s;
}

void apply(const fb::AnnotationStateT& s, TextAnnotation& ann)
{
    // Rebuilt in place: an unset colour, arrow or box has no setter of its own.
    const auto exact = [](float v, double v64) { return static_cast<float>(v64) == v ? v64 : v; };
    ann              = TextAnnotation(exact(s.x, s.x64), exact(s.y, s.y64), s.text);
    apply_generated(s, ann);
    if (s.color)
        ann.color(color_of(*s.color));
    if (s.arrow_to)
        ann.arrow_to(exact(s.arrow_to->x(), s.arrow_x64), exact(s.arrow_to->y(), s.arrow_y64));
    if (s.box)
        ann.bbox(TextAnnotation::Box{s.box->pad,
                                     color_of(s.box->fill),
                                     color_of(s.box->edge),
                                     s.box->edge_width});
    if (s.halo_color)
        ann.halo_color(color_of(*s.halo_color));   // also turns the halo on
    ann.halo(s.halo);
}

}   // namespace spectra::doc
