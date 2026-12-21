// model_edits.hpp — The old per-property setters of daemon::FigureStore are
// gone: every property change is a REQ_SET_PROPERTIES change,
// FigureStore::set_properties().  These helpers build the node's doc state
// table, send the properties it lists, and report a refusal with
// ADD_FAILURE().  Each takes the old setter's arguments minus its DiffOp and
// returns whether the model took the change.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "daemon/figure_store.hpp"
#include "doc/doc_state.hpp"
#include "ipc/message.hpp"

namespace spectra::test
{

// Sets the properties @p props (property IDs of the node's doc state table) of
// node @p node — axes / series @p index, annotation @p annotation — to their
// values in @p state.  False when the model refused, with ADD_FAILURE().
inline bool set_props(daemon::FigureStore&  m,
                      uint64_t              figure,
                      ipc::PropertyNode     node,
                      uint32_t              index,
                      std::vector<uint16_t> props,
                      std::vector<uint8_t>  state,
                      uint32_t              annotation = 0)
{
    std::string why;
    const bool  ok = m.set_properties(figure, node, index, annotation, props, state, &why);
    if (!ok)
        ADD_FAILURE() << "set_properties refused: " << why;
    return ok;
}

// --- Axes of a 2D axes ---

inline bool set_colorbar_visible(daemon::FigureStore& m,
                                 uint64_t             figure,
                                 uint32_t             axes,
                                 bool                 visible)
{
    doc::fb::AxesStateT st;
    st.colorbar_visible = visible;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::ColorbarVisible)},
                     doc::encode(st));
}

inline bool set_colorbar_label(daemon::FigureStore& m,
                               uint64_t             figure,
                               uint32_t             axes,
                               const std::string&   label)
{
    doc::fb::AxesStateT st;
    st.colorbar_label = label;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::ColorbarLabel)},
                     doc::encode(st));
}

inline bool set_axis_xlabel(daemon::FigureStore& m,
                            uint64_t             figure,
                            uint32_t             axes,
                            const std::string&   label)
{
    doc::fb::AxesStateT st;
    st.xlabel = label;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::Xlabel)},
                     doc::encode(st));
}

inline bool set_axis_ylabel(daemon::FigureStore& m,
                            uint64_t             figure,
                            uint32_t             axes,
                            const std::string&   label)
{
    doc::fb::AxesStateT st;
    st.ylabel = label;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::Ylabel)},
                     doc::encode(st));
}

inline bool set_axis_title(daemon::FigureStore& m,
                           uint64_t             figure,
                           uint32_t             axes,
                           const std::string&   title)
{
    doc::fb::AxesStateT st;
    st.title = title;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::Title)},
                     doc::encode(st));
}

// The scale / date-time mode of a 2D axes: each argument the new value or
// KEEP (-1) to leave it as is; scales use the spectra::ScaleType values.
inline bool set_axis_format(daemon::FigureStore& m,
                            uint64_t             figure,
                            uint32_t             axes,
                            int                  x_scale,
                            int                  y_scale,
                            int                  x_datetime,
                            int                  y_datetime)
{
    constexpr int         keep = -1;
    doc::fb::AxesStateT   st;
    std::vector<uint16_t> props;
    if (x_scale != keep)
    {
        st.xscale = static_cast<doc::fb::ScaleType>(x_scale);
        props.push_back(static_cast<uint16_t>(doc::AxesProp::Xscale));
    }
    if (y_scale != keep)
    {
        st.yscale = static_cast<doc::fb::ScaleType>(y_scale);
        props.push_back(static_cast<uint16_t>(doc::AxesProp::Yscale));
    }
    if (x_datetime != keep)
    {
        st.x_datetime = static_cast<bool>(x_datetime);
        props.push_back(static_cast<uint16_t>(doc::AxesProp::XDatetime));
    }
    if (y_datetime != keep)
    {
        st.y_datetime = static_cast<bool>(y_datetime);
        props.push_back(static_cast<uint16_t>(doc::AxesProp::YDatetime));
    }
    return set_props(m, figure, ipc::PropertyNode::Axes, axes, props, doc::encode(st));
}

// Fixed ticks of one axis (0 = x, 1 = y); @p set false = automatic.
inline bool set_axis_ticks(daemon::FigureStore&     m,
                           uint64_t                 figure,
                           uint32_t                 axes,
                           int                      axis,
                           bool                     set,
                           std::vector<double>      positions,
                           std::vector<std::string> labels)
{
    doc::fb::AxesStateT st;
    const bool          x = axis == 0;
    auto&               t = x ? st.xticks : st.yticks;
    if (set)
    {
        t            = std::make_unique<doc::fb::TicksT>();
        t->positions = std::move(positions);
        t->labels    = std::move(labels);
    }
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(x ? doc::AxesProp::Xticks : doc::AxesProp::Yticks)},
                     doc::encode(st));
}

// How the bar series of a 2D axes share a position (spectra::BarMode value).
inline bool set_bar_mode(daemon::FigureStore& m, uint64_t figure, uint32_t axes, int bar_mode)
{
    doc::fb::AxesStateT st;
    st.bar_mode = static_cast<doc::fb::BarMode>(bar_mode);
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::AxesProp::BarMode)},
                     doc::encode(st));
}

// --- Axes of a 3D axes ---

inline bool update_axes_light_3d(daemon::FigureStore& m,
                                 uint64_t             figure,
                                 uint32_t             axes,
                                 uint8_t              light_mode,
                                 float                fog)
{
    doc::fb::Axes3DStateT st;
    st.light_mode = static_cast<doc::fb::LightMode>(light_mode);
    st.fog        = fog;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Axes,
                     axes,
                     {static_cast<uint16_t>(doc::Axes3DProp::LightMode),
                      static_cast<uint16_t>(doc::Axes3DProp::Fog)},
                     doc::encode(st));
}

// --- The figure ---

inline bool set_figure_title(daemon::FigureStore& m, uint64_t figure, const std::string& title)
{
    doc::fb::FigureStateT st;
    st.tab_title = title;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Figure,
                     0,
                     {static_cast<uint16_t>(doc::FigureProp::TabTitle)},
                     doc::encode(st));
}

inline bool set_figure_suptitle(daemon::FigureStore& m,
                                uint64_t             figure,
                                const std::string&   suptitle)
{
    doc::fb::FigureStateT st;
    st.suptitle = suptitle;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Figure,
                     0,
                     {static_cast<uint16_t>(doc::FigureProp::Suptitle)},
                     doc::encode(st));
}

inline bool set_figure_layout(daemon::FigureStore& m,
                              uint64_t             figure,
                              bool                 constrained,
                              ShareAxes            share_x,
                              ShareAxes            share_y)
{
    doc::fb::FigureStateT st;
    st.constrained_layout = constrained;
    st.share_x            = static_cast<doc::fb::ShareAxes>(share_x);
    st.share_y            = static_cast<doc::fb::ShareAxes>(share_y);
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Figure,
                     0,
                     {static_cast<uint16_t>(doc::FigureProp::ConstrainedLayout),
                      static_cast<uint16_t>(doc::FigureProp::ShareX),
                      static_cast<uint16_t>(doc::FigureProp::ShareY)},
                     doc::encode(st));
}

// --- Annotations of a 2D axes ---

inline bool add_annotation(daemon::FigureStore& m,
                           uint64_t             figure,
                           uint32_t             axes,
                           float                x,
                           float                y,
                           const std::string&   text)
{
    doc::fb::AnnotationStateT st;
    st.x    = x;
    st.y    = y;
    st.text = text;
    const std::vector<uint16_t> props{static_cast<uint16_t>(doc::AnnotationProp::X),
                                      static_cast<uint16_t>(doc::AnnotationProp::Y),
                                      static_cast<uint16_t>(doc::AnnotationProp::Text)};
    const std::vector<uint8_t>  state = doc::encode(st);
    std::string                 why;
    const bool                  ok = m.add_annotation(figure, axes, props, state, &why);
    if (!ok)
        ADD_FAILURE() << "add_annotation refused: " << why;
    return ok;
}

inline bool set_annotation(daemon::FigureStore& m,
                           uint64_t             figure,
                           uint32_t             axes,
                           uint32_t             annotation,
                           float                x,
                           float                y,
                           const std::string&   text)
{
    doc::fb::AnnotationStateT st;
    st.x    = x;
    st.y    = y;
    st.text = text;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Annotation,
                     axes,
                     {static_cast<uint16_t>(doc::AnnotationProp::X),
                      static_cast<uint16_t>(doc::AnnotationProp::Y),
                      static_cast<uint16_t>(doc::AnnotationProp::Text)},
                     doc::encode(st),
                     annotation);
}

// --- Series ---

inline bool set_series_color(daemon::FigureStore& m,
                             uint64_t             figure,
                             uint32_t             series,
                             float                r,
                             float                g,
                             float                b,
                             float                a)
{
    doc::fb::SeriesStateT   st;
    doc::fb::ExplicitColorT rgb;
    rgb.rgba = doc::fb::Color{r, g, b, a};
    st.color.Set(std::move(rgb));
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Color)},
                     doc::encode(st));
}

// Colour a series with a MATLAB format letter (r g b c m y k w).
inline bool set_series_color_letter(daemon::FigureStore& m,
                                    uint64_t             figure,
                                    uint32_t             series,
                                    char                 letter)
{
    doc::fb::SeriesStateT st;
    doc::fb::LetterColorT lt;
    lt.letter = static_cast<uint8_t>(letter);
    st.color.Set(std::move(lt));
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Color)},
                     doc::encode(st));
}

// Give a series a data-palette slot ("C<n>" colours, theme-aware).
inline bool set_series_palette_index(daemon::FigureStore& m,
                                     uint64_t             figure,
                                     uint32_t             series,
                                     int32_t              slot)
{
    doc::fb::SeriesStateT  st;
    doc::fb::PaletteColorT p;
    p.slot = slot;
    st.color.Set(std::move(p));
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Color)},
                     doc::encode(st));
}

inline bool set_series_visible(daemon::FigureStore& m,
                               uint64_t             figure,
                               uint32_t             series,
                               bool                 visible)
{
    doc::fb::SeriesStateT st;
    st.visible = visible;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Visible)},
                     doc::encode(st));
}

inline bool set_series_label(daemon::FigureStore& m,
                             uint64_t             figure,
                             uint32_t             series,
                             const std::string&   label)
{
    doc::fb::SeriesStateT st;
    st.label = label;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Label)},
                     doc::encode(st));
}

inline bool set_opacity(daemon::FigureStore& m, uint64_t figure, uint32_t series, float opacity)
{
    doc::fb::SeriesStateT st;
    st.opacity = opacity;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::Opacity)},
                     doc::encode(st));
}

// Series line / marker style (spectra::LineStyle / MarkerStyle values).
inline bool set_series_line_style(daemon::FigureStore& m,
                                  uint64_t             figure,
                                  uint32_t             series,
                                  uint8_t              style)
{
    doc::fb::SeriesStateT st;
    st.line_style = static_cast<doc::fb::LineStyle>(style);
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::LineStyle)},
                     doc::encode(st));
}

inline bool set_series_marker_style(daemon::FigureStore& m,
                                    uint64_t             figure,
                                    uint32_t             series,
                                    uint8_t              style)
{
    doc::fb::SeriesStateT st;
    st.marker_style = static_cast<doc::fb::MarkerStyle>(style);
    return set_props(m,
                     figure,
                     ipc::PropertyNode::Series,
                     series,
                     {static_cast<uint16_t>(doc::SeriesProp::MarkerStyle)},
                     doc::encode(st));
}

// --- A series' own (kind) table ---

inline bool set_line_width(daemon::FigureStore& m, uint64_t figure, uint32_t series, float width)
{
    doc::fb::LineStateT st;
    st.width = width;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::SeriesKind,
                     series,
                     {static_cast<uint16_t>(doc::LineProp::Width)},
                     doc::encode(st));
}

inline bool set_marker_size(daemon::FigureStore& m, uint64_t figure, uint32_t series, float size)
{
    doc::fb::ScatterStateT st;
    st.size = size;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::SeriesKind,
                     series,
                     {static_cast<uint16_t>(doc::ScatterProp::Size)},
                     doc::encode(st));
}

// 3D style of a line series (depth shade).
inline bool update_series_style_3d(daemon::FigureStore& m,
                                   uint64_t             figure,
                                   uint32_t             series,
                                   bool                 depth_shade)
{
    doc::fb::Line3DStateT st;
    st.depth_shade = depth_shade;
    return set_props(m,
                     figure,
                     ipc::PropertyNode::SeriesKind,
                     series,
                     {static_cast<uint16_t>(doc::Line3DProp::DepthShade)},
                     doc::encode(st));
}

// Colormap of a scatter (a spectra::ColormapType value).
inline bool update_series_colormap(daemon::FigureStore& m,
                                   uint64_t             figure,
                                   uint32_t             series,
                                   uint8_t              colormap)
{
    doc::fb::ScatterStateT    st;
    doc::fb::BuiltinColormapT cm;
    cm.type = static_cast<doc::fb::ColormapType>(colormap);
    st.colormap.Set(std::move(cm));
    return set_props(m,
                     figure,
                     ipc::PropertyNode::SeriesKind,
                     series,
                     {static_cast<uint16_t>(doc::ScatterProp::Colormap)},
                     doc::encode(st));
}

}   // namespace spectra::test
