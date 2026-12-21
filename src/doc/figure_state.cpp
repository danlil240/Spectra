// Hand mapping between spectra::Figure, spectra::TextAnnotation and their
// states (see doc_state.hpp).

#include <spectra/annotation.hpp>
#include <spectra/figure.hpp>
#include <spectra/style.hpp>

#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

// ─── Figure ──────────────────────────────────────────────────────────────────

fb::FigureStateT capture(const Figure& figure)
{
    fb::FigureStateT s;
    s.width      = figure.width();
    s.height     = figure.height();
    s.tab_title  = figure.tab_title();
    s.suptitle   = figure.suptitle();
    s.share_x    = static_cast<fb::ShareAxes>(figure.share_x());
    s.share_y    = static_cast<fb::ShareAxes>(figure.share_y());
    s.style_name = figure.style_name();

    const FigureStyle& st = figure.style();
    s.palette             = st.palette;
    if (st.background_override)
        s.background = std::make_unique<fb::Color>(color_state(st.background));
    s.margin_top         = st.margin_top;
    s.margin_bottom      = st.margin_bottom;
    s.margin_left        = st.margin_left;
    s.margin_right       = st.margin_right;
    s.subplot_hgap       = st.subplot_hgap;
    s.subplot_vgap       = st.subplot_vgap;
    s.min_subplot_height = st.min_subplot_height;
    s.constrained_layout = st.constrained_layout;

    const LegendConfig& lc = figure.legend();
    s.legend_position      = static_cast<fb::LegendPosition>(lc.position);
    s.legend_visible       = lc.visible;
    s.legend_font_size     = lc.font_size;
    s.legend_padding       = lc.padding;
    if (lc.uses_bg_color())
        s.legend_fill = std::make_unique<fb::Color>(color_state(lc.bg_color));
    if (lc.uses_border_color())
        s.legend_border = std::make_unique<fb::Color>(color_state(lc.border_color));
    return s;
}

void apply(const fb::FigureStateT& s, Figure& figure)
{
    figure.set_size(s.width, s.height);
    figure.set_tab_title(s.tab_title);
    figure.suptitle(s.suptitle);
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

    FigureStyle& st        = figure.style();
    st.palette             = s.palette;
    st.background_override = s.background != nullptr;
    if (s.background)
        st.background = color_of(*s.background);
    st.margin_top         = s.margin_top;
    st.margin_bottom      = s.margin_bottom;
    st.margin_left        = s.margin_left;
    st.margin_right       = s.margin_right;
    st.subplot_hgap       = s.subplot_hgap;
    st.subplot_vgap       = s.subplot_vgap;
    st.min_subplot_height = s.min_subplot_height;
    st.constrained_layout = s.constrained_layout;

    LegendConfig& lc    = figure.legend();
    lc.position         = static_cast<LegendPosition>(s.legend_position);
    lc.visible          = s.legend_visible;
    lc.font_size        = s.legend_font_size;
    lc.padding          = s.legend_padding;
    lc.has_bg_color     = s.legend_fill != nullptr;
    lc.bg_color         = s.legend_fill ? color_of(*s.legend_fill) : Color{};
    lc.has_border_color = s.legend_border != nullptr;
    lc.border_color     = s.legend_border ? color_of(*s.legend_border) : Color{};
}

// ─── Text annotation ─────────────────────────────────────────────────────────

fb::AnnotationStateT capture(const TextAnnotation& ann)
{
    fb::AnnotationStateT s;
    s.x         = ann.x();
    s.y         = ann.y();
    s.text      = ann.text();
    s.color     = color_state(ann.color());
    s.font_size = ann.font_size();
    s.halign    = static_cast<fb::HAlign>(ann.halign());
    s.valign    = static_cast<fb::VAlign>(ann.valign());
    if (ann.has_arrow())
        s.arrow_to = std::make_unique<fb::Vec2>(ann.arrow_x(), ann.arrow_y());
    s.visible = ann.visible();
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
    s.halo_width = ann.halo_width();
    s.rotation   = ann.rotation();
    return s;
}

void apply(const fb::AnnotationStateT& s, TextAnnotation& ann)
{
    // Rebuilt in place: an unset colour, arrow or box has no setter of its own.
    ann = TextAnnotation(s.x, s.y, s.text);
    if (s.color)
        ann.color(color_of(*s.color));
    ann.font_size(s.font_size);
    ann.halign(static_cast<TextAnnotation::HAlign>(s.halign));
    ann.valign(static_cast<TextAnnotation::VAlign>(s.valign));
    if (s.arrow_to)
        ann.arrow_to(s.arrow_to->x(), s.arrow_to->y());
    ann.visible(s.visible);
    if (s.box)
        ann.bbox(TextAnnotation::Box{s.box->pad,
                                     color_of(s.box->fill),
                                     color_of(s.box->edge),
                                     s.box->edge_width});
    if (s.halo_color)
        ann.halo_color(color_of(*s.halo_color));   // also turns the halo on
    ann.halo(s.halo);
    ann.halo_width(s.halo_width);
    ann.rotation(s.rotation);
}

}   // namespace spectra::doc
