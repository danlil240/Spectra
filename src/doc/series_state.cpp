// Hand mapping between the series classes and their states (see doc_state.hpp).

#include <algorithm>
#include <cstdint>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>

#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

// Counts from files and messages are bounded to the schema's range (each
// would size an allocation), as the version 7 reader bounded them.
constexpr uint64_t MAX_CHUNK_SIZE = uint64_t{1} << 24;

namespace
{

bool same_color(const Color& a, const Color& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

// ─── Colormaps ───────────────────────────────────────────────────────────────
// Absent means the type's default map (@p type_default).

fb::ColormapSourceUnion colormap_state(const Colormap& cm, ColormapType type_default)
{
    fb::ColormapSourceUnion out;
    if (cm.is_custom())
    {
        fb::CustomColormapT custom;
        for (const Color& c : cm.custom_colors())
            custom.colors.push_back(color_state(c));
        out.Set(std::move(custom));
    }
    else if (cm.type() != type_default)
    {
        fb::BuiltinColormapT builtin;
        builtin.type = static_cast<fb::ColormapType>(cm.type());
        out.Set(std::move(builtin));
    }
    return out;
}

Colormap colormap_of(const fb::ColormapSourceUnion& u, ColormapType type_default)
{
    if (const auto* builtin = u.AsBuiltinColormap())
        return Colormap(static_cast<ColormapType>(builtin->type));
    if (const auto* custom = u.AsCustomColormap())
    {
        std::vector<Color> colors;
        for (const fb::Color& c : custom->colors)
            colors.push_back(color_of(c));
        return Colormap::from_colors(colors);
    }
    return Colormap(type_default);
}

std::unique_ptr<fb::Range> range_state(bool set, float lo, float hi)
{
    return set ? std::make_unique<fb::Range>(lo, hi) : nullptr;
}

// The map, its direction and its value range, for the types that have all
// three (getters differ only in the range's names).
template <class S, class T>
void capture_colormap(S& s, const T& series, ColormapType type_default)
{
    s.colormap          = colormap_state(series.cmap(), type_default);
    s.colormap_reversed = series.colormap_reversed();
}

template <class S, class T>
void apply_colormap(const S& s, T& series, ColormapType type_default)
{
    series.colormap(colormap_of(s.colormap, type_default));
    series.colormap_reversed(s.colormap_reversed);
    if (s.colormap_range)
        series.colormap_range(s.colormap_range->lower(), s.colormap_range->upper());
    else
        series.clear_colormap_range();
}

// ─── Fill style of the statistics types ──────────────────────────────────────

template <class S, class T>
void capture_fill(S& s, const T& series)
{
    s.fill_alpha = series.fill_alpha();
    s.edge_width = series.edge_width();
    s.edge_color = color_state(series.edge_color());
}

template <class S, class T>
void apply_fill(const S& s, T& series)
{
    series.fill_alpha(s.fill_alpha);
    series.edge_width(s.edge_width);
    series.edge_color(color_of(s.edge_color));
}

const Color SURFACE_EDGE_COLOR = {0.0f, 0.0f, 0.0f, 0.35f};

}   // namespace

// ─── Shared series properties ────────────────────────────────────────────────

fb::SeriesStateT capture(const Series& series)
{
    fb::SeriesStateT s;
    s.label = series.label();
    if (series.auto_color_index() >= 0)
    {
        fb::PaletteColorT palette;
        palette.slot = series.auto_color_index();
        s.color.Set(std::move(palette));
    }
    else if (series.color_letter() != '\0')
    {
        fb::LetterColorT letter;
        letter.letter = static_cast<uint8_t>(series.color_letter());
        s.color.Set(std::move(letter));
    }
    else if (!same_color(series.color(), colors::blue))
    {
        fb::ExplicitColorT rgb;
        rgb.rgba = color_state(series.color());
        s.color.Set(std::move(rgb));
    }
    s.visible                 = series.visible();
    s.line_style              = static_cast<fb::LineStyle>(series.line_style());
    s.marker_style            = static_cast<fb::MarkerStyle>(series.marker_style());
    s.marker_size             = series.marker_size();
    s.opacity                 = series.opacity();
    s.excluded_from_autoscale = series.excluded_from_autoscale();
    s.show_in_legend          = series.show_in_legend();
    s.reference_line          = series.is_reference_line();
    s.data_binding            = series.data_binding();
    return s;
}

void apply(const fb::SeriesStateT& s, Series& series)
{
    series.label(s.label);
    if (const auto* palette = s.color.AsPaletteColor())
        series.set_auto_color_index(palette->slot);
    else if (const auto* letter = s.color.AsLetterColor())
        series.set_color_letter(static_cast<char>(letter->letter));
    else if (const auto* rgb = s.color.AsExplicitColor())
        series.set_color(color_of(rgb->rgba));
    else
        series.set_color(colors::blue);
    series.visible(s.visible);
    series.line_style(static_cast<LineStyle>(s.line_style));
    series.marker_style(static_cast<MarkerStyle>(s.marker_style));
    series.marker_size(s.marker_size);
    series.opacity(s.opacity);
    series.set_excluded_from_autoscale(s.excluded_from_autoscale);
    series.set_show_in_legend(s.show_in_legend);
    series.set_reference_line(s.reference_line);
    series.set_data_binding(s.data_binding);
}

// ─── 2D types ────────────────────────────────────────────────────────────────

fb::LineStateT capture(const LineSeries& series)
{
    fb::LineStateT s;
    s.width      = series.width();
    s.draw_style = static_cast<fb::DrawStyle>(series.draw_style());
    s.dense_mode = static_cast<fb::DenseLineMode>(series.dense_mode());
    return s;
}

void apply(const fb::LineStateT& s, LineSeries& series)
{
    series.width(s.width);
    series.draw_style(static_cast<DrawStyle>(s.draw_style));
    series.dense_mode(static_cast<DenseLineMode>(s.dense_mode));
}

fb::ScatterStateT capture(const ScatterSeries& series)
{
    fb::ScatterStateT s;
    s.size = series.size();
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    return s;
}

void apply(const fb::ScatterStateT& s, ScatterSeries& series)
{
    series.size(s.size);
    apply_colormap(s, series, ColormapType::None);
}

fb::ChunkedLineStateT capture(const ChunkedLineSeries& series)
{
    fb::ChunkedLineStateT s;
    s.width              = series.width();
    s.lod                = series.lod_enabled();
    s.memory_budget      = series.memory_budget();
    s.chunk_size         = series.chunk_size();
    s.max_visible_points = series.max_visible_points();
    s.prefetch_margin    = series.prefetch_margin();
    return s;
}

void apply(const fb::ChunkedLineStateT& s, ChunkedLineSeries& series)
{
    series.width(s.width);
    series.enable_lod(s.lod);
    series.set_memory_budget(static_cast<std::size_t>(s.memory_budget));
    series.set_chunk_size(
        static_cast<std::size_t>(std::min<uint64_t>(s.chunk_size, MAX_CHUNK_SIZE)));
    series.set_max_visible_points(static_cast<std::size_t>(s.max_visible_points));
    series.set_prefetch_margin(s.prefetch_margin);
}

fb::ImageStateT capture(const ImageSeries& series)
{
    fb::ImageStateT s;
    if (series.extent_set())
        s.extent = std::make_unique<fb::Extent>(series.x0(), series.x1(), series.y0(), series.y1());
    capture_colormap(s, series, ColormapType::Viridis);
    s.colormap_range = range_state(series.colormap_range_set(), series.vmin(), series.vmax());
    s.interpolation  = static_cast<fb::Interpolation>(series.interpolation());
    s.origin         = static_cast<fb::ImageOrigin>(series.origin());
    s.node_aligned   = series.node_aligned();
    s.levels         = series.levels();
    s.show_values    = series.show_values();
    s.value_decimals = series.value_decimals();
    s.x_categories   = series.x_categories();
    s.y_categories   = series.y_categories();
    return s;
}

void apply(const fb::ImageStateT& s, ImageSeries& series)
{
    // Before the extent: an automatic extent depends on it.
    series.node_aligned(s.node_aligned);
    if (s.extent)
        series.extent(s.extent->x0(), s.extent->x1(), s.extent->y0(), s.extent->y1());
    else
        series.clear_extent();
    apply_colormap(s, series, ColormapType::Viridis);
    series.interpolation(static_cast<ImageInterpolation>(s.interpolation));
    series.origin(static_cast<ImageOrigin>(s.origin));
    series.levels(s.levels);
    series.show_values(s.show_values, s.value_decimals);
    series.x_categories(s.x_categories);
    series.y_categories(s.y_categories);
}

fb::ContourStateT capture(const ContourSeries& series)
{
    fb::ContourStateT s;
    // Explicit node coordinates (samples) replace the extent, and setting the
    // extent would drop them.
    if (const auto e = series.explicit_extent(); e && !series.explicit_coordinates())
        s.extent = std::make_unique<fb::Extent>((*e)[0], (*e)[1], (*e)[2], (*e)[3]);
    s.level_count = series.level_count();
    s.levels      = series.explicit_levels();
    capture_colormap(s, series, ColormapType::Viridis);
    s.colormap_range = range_state(series.colormap_range_set(), series.vmin(), series.vmax());
    s.width          = series.width();
    return s;
}

void apply(const fb::ContourStateT& s, ContourSeries& series)
{
    if (s.extent)
        series.extent(s.extent->x0(), s.extent->x1(), s.extent->y0(), s.extent->y1());
    else
        series.clear_extent();
    series.levels(std::clamp(s.level_count, 1, 1000));   // clears explicit levels
    if (!s.levels.empty())
        series.levels(s.levels);
    apply_colormap(s, series, ColormapType::Viridis);
    series.width(s.width);
}

fb::BandStateT capture(const BandSeries& series)
{
    fb::BandStateT s;
    s.fill_opacity = series.fill_opacity();
    s.edge_width   = series.edge_width();
    s.show_edges   = series.show_edges();
    return s;
}

void apply(const fb::BandStateT& s, BandSeries& series)
{
    series.fill_opacity(s.fill_opacity);
    series.edge_width(s.edge_width);
    series.show_edges(s.show_edges);
}

fb::BoxPlotStateT capture(const BoxPlotSeries& series)
{
    fb::BoxPlotStateT s;
    s.box_width     = series.box_width();
    s.show_outliers = series.show_outliers();
    s.notched       = series.notched();
    s.gradient      = series.gradient();
    capture_fill(s, series);
    return s;
}

void apply(const fb::BoxPlotStateT& s, BoxPlotSeries& series)
{
    series.box_width(s.box_width);
    series.show_outliers(s.show_outliers);
    series.notched(s.notched);
    series.gradient(s.gradient);
    apply_fill(s, series);
}

fb::ViolinStateT capture(const ViolinSeries& series)
{
    fb::ViolinStateT s;
    s.violin_width = series.violin_width();
    s.resolution   = series.resolution();
    s.show_box     = series.show_box();
    s.gradient     = series.gradient();
    capture_fill(s, series);
    return s;
}

void apply(const fb::ViolinStateT& s, ViolinSeries& series)
{
    series.violin_width(s.violin_width);
    series.resolution(std::clamp(s.resolution, 2, 100000));
    series.show_box(s.show_box);
    series.gradient(s.gradient);
    apply_fill(s, series);
}

fb::HistogramStateT capture(const HistogramSeries& series)
{
    fb::HistogramStateT s;
    s.bins       = series.bins();
    s.cumulative = series.cumulative();
    s.density    = series.density();
    s.gradient   = series.gradient();
    capture_fill(s, series);
    return s;
}

void apply(const fb::HistogramStateT& s, HistogramSeries& series)
{
    series.bins(std::clamp(s.bins, 1, 1000000));
    series.cumulative(s.cumulative);
    series.density(s.density);
    series.gradient(s.gradient);
    apply_fill(s, series);
}

fb::BarStateT capture(const BarSeries& series)
{
    fb::BarStateT s;
    s.bar_width   = series.bar_width();
    s.baseline    = series.baseline();
    s.orientation = static_cast<fb::BarOrientation>(series.orientation());
    s.gradient    = series.gradient();
    capture_fill(s, series);
    s.categories = series.categories();
    return s;
}

void apply(const fb::BarStateT& s, BarSeries& series)
{
    series.bar_width(s.bar_width);
    series.baseline(s.baseline);
    series.orientation(static_cast<BarOrientation>(s.orientation));
    series.gradient(s.gradient);
    apply_fill(s, series);
    series.categories(s.categories);
}

fb::StemStateT capture(const StemSeries& series)
{
    fb::StemStateT s;
    s.baseline   = series.baseline();
    s.stem_width = series.stem_width();
    s.show_heads = series.show_heads();
    return s;
}

void apply(const fb::StemStateT& s, StemSeries& series)
{
    series.baseline(s.baseline);
    series.stem_width(s.stem_width);
    series.show_heads(s.show_heads);
}

fb::ShapesStateT capture(const ShapeSeries& series)
{
    fb::ShapesStateT s;
    for (const ShapeDef& d : series.shapes())
    {
        auto o               = std::make_unique<fb::ShapeDefT>();
        o->type              = static_cast<fb::ShapeType>(d.type);
        o->fill_color        = color_state(d.fill_color);
        o->line_color        = color_state(d.line_color);
        o->fill_opacity      = d.fill_opacity;
        o->line_width        = d.line_width;
        o->corner_radius     = d.corner_radius;
        o->params            = fb::Params4(d.params[0], d.params[1], d.params[2], d.params[3]);
        o->poly_x            = d.poly_x;
        o->poly_y            = d.poly_y;
        o->rotation          = d.rotation;
        o->segments          = d.segments;
        o->arrow_head_frac   = d.arrow_head_frac;
        o->arrow_head_width  = d.arrow_head_width;
        o->arrow_head_custom = d.arrow_head_custom;
        o->text              = d.text_content;
        o->text_font_size    = d.text_font_size;
        o->text_align        = d.text_align;
        o->text_valign       = d.text_valign;
        s.shapes.push_back(std::move(o));
    }
    return s;
}

void apply(const fb::ShapesStateT& s, ShapeSeries& series)
{
    series.clear_shapes();
    for (const auto& o : s.shapes)
    {
        if (!o)
            continue;
        ShapeDef d;
        d.type              = static_cast<ShapeDef::Type>(o->type);
        d.fill_color        = color_of(o->fill_color);
        d.line_color        = color_of(o->line_color);
        d.fill_opacity      = o->fill_opacity;
        d.line_width        = o->line_width;
        d.corner_radius     = o->corner_radius;
        d.params[0]         = o->params.p0();
        d.params[1]         = o->params.p1();
        d.params[2]         = o->params.p2();
        d.params[3]         = o->params.p3();
        d.poly_x            = o->poly_x;
        d.poly_y            = o->poly_y;
        d.rotation          = o->rotation;
        d.segments          = std::clamp(o->segments, 3, 65536);
        d.arrow_head_frac   = o->arrow_head_frac;
        d.arrow_head_width  = o->arrow_head_width;
        d.arrow_head_custom = o->arrow_head_custom;
        d.text_content      = o->text;
        d.text_font_size    = o->text_font_size;
        d.text_align        = o->text_align;
        d.text_valign       = o->text_valign;
        series.add_shape(std::move(d));
    }
}

fb::CustomStateT capture(const CustomSeries&)
{
    return {};
}

void apply(const fb::CustomStateT&, CustomSeries&) {}

// ─── 3D types ────────────────────────────────────────────────────────────────

fb::Line3DStateT capture(const LineSeries3D& series)
{
    fb::Line3DStateT s;
    s.width       = series.width();
    s.blend_mode  = static_cast<fb::BlendMode>(series.blend_mode());
    s.depth_shade = series.depth_shade();
    return s;
}

void apply(const fb::Line3DStateT& s, LineSeries3D& series)
{
    series.width(s.width);
    series.blend_mode(static_cast<BlendMode>(s.blend_mode));
    series.depth_shade(s.depth_shade);
}

fb::Scatter3DStateT capture(const ScatterSeries3D& series)
{
    fb::Scatter3DStateT s;
    s.size       = series.size();
    s.blend_mode = static_cast<fb::BlendMode>(series.blend_mode());
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    s.depth_shade = series.depth_shade();
    return s;
}

void apply(const fb::Scatter3DStateT& s, ScatterSeries3D& series)
{
    series.size(s.size);
    series.blend_mode(static_cast<BlendMode>(s.blend_mode));
    apply_colormap(s, series, ColormapType::None);
    series.depth_shade(s.depth_shade);
}

fb::SurfaceStateT capture(const SurfaceSeries& series)
{
    fb::SurfaceStateT s;
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    s.ambient            = series.ambient();
    s.specular           = series.specular();
    s.shininess          = series.shininess();
    s.blend_mode         = static_cast<fb::BlendMode>(series.blend_mode());
    s.double_sided       = series.double_sided();
    s.wireframe          = series.wireframe();
    s.colormap_alpha     = series.colormap_alpha();
    s.colormap_alpha_min = series.colormap_alpha_min();
    s.colormap_alpha_max = series.colormap_alpha_max();
    s.show_edges         = series.show_edges();
    if (!same_color(series.edge_color(), SURFACE_EDGE_COLOR))
        s.edge_color = std::make_unique<fb::Color>(color_state(series.edge_color()));
    s.contour_projection = series.contour_projection();
    s.contour_levels     = series.contour_levels();
    return s;
}

void apply(const fb::SurfaceStateT& s, SurfaceSeries& series)
{
    apply_colormap(s, series, ColormapType::None);
    series.ambient(s.ambient);
    series.specular(s.specular);
    series.shininess(s.shininess);
    series.blend_mode(static_cast<BlendMode>(s.blend_mode));
    series.double_sided(s.double_sided);
    series.wireframe(s.wireframe);
    series.colormap_alpha(s.colormap_alpha);
    series.colormap_alpha_range(s.colormap_alpha_min, s.colormap_alpha_max);
    series.show_edges(s.show_edges);
    series.edge_color(s.edge_color ? color_of(*s.edge_color) : SURFACE_EDGE_COLOR);
    series.contour_projection(s.contour_projection);
    series.contour_levels(std::clamp(s.contour_levels, 1, 1000));
}

fb::MeshStateT capture(const MeshSeries& series)
{
    fb::MeshStateT s;
    s.ambient      = series.ambient();
    s.specular     = series.specular();
    s.shininess    = series.shininess();
    s.blend_mode   = static_cast<fb::BlendMode>(series.blend_mode());
    s.double_sided = series.double_sided();
    s.wireframe    = series.wireframe();
    return s;
}

void apply(const fb::MeshStateT& s, MeshSeries& series)
{
    series.ambient(s.ambient);
    series.specular(s.specular);
    series.shininess(s.shininess);
    series.blend_mode(static_cast<BlendMode>(s.blend_mode));
    series.double_sided(s.double_sided);
    series.wireframe(s.wireframe);
}

fb::Shapes3DStateT capture(const ShapeSeries3D& series)
{
    fb::Shapes3DStateT s;
    for (const ShapeDef3D& d : series.shapes())
    {
        auto o                    = std::make_unique<fb::ShapeDef3DT>();
        o->type                   = static_cast<fb::Shape3DType>(d.type);
        o->color                  = color_state(d.shape_color);
        o->params                 = fb::Params7(d.params[0],
                                d.params[1],
                                d.params[2],
                                d.params[3],
                                d.params[4],
                                d.params[5],
                                d.params[6]);
        o->segments               = d.segments;
        o->arrow_head_length_frac = d.arrow_head_length_frac;
        o->arrow_head_radius_mult = d.arrow_head_radius_mult;
        s.shapes.push_back(std::move(o));
    }
    s.ambient   = series.ambient();
    s.specular  = series.specular();
    s.shininess = series.shininess();
    return s;
}

void apply(const fb::Shapes3DStateT& s, ShapeSeries3D& series)
{
    series.clear_shapes();
    for (const auto& o : s.shapes)
    {
        if (!o)
            continue;
        ShapeDef3D d;
        d.type                   = static_cast<ShapeDef3D::Type>(o->type);
        d.shape_color            = color_of(o->color);
        d.params[0]              = o->params.p0();
        d.params[1]              = o->params.p1();
        d.params[2]              = o->params.p2();
        d.params[3]              = o->params.p3();
        d.params[4]              = o->params.p4();
        d.params[5]              = o->params.p5();
        d.params[6]              = o->params.p6();
        d.segments               = std::clamp(o->segments, 3, 65536);
        d.arrow_head_length_frac = o->arrow_head_length_frac;
        d.arrow_head_radius_mult = o->arrow_head_radius_mult;
        series.add_shape(d);
    }
    series.ambient(s.ambient);
    series.specular(s.specular);
    series.shininess(s.shininess);
}

// ─── Any series ──────────────────────────────────────────────────────────────

fb::SeriesKindUnion capture_kind(const Series& series)
{
    fb::SeriesKindUnion out;
#define SPECTRA_CAPTURE_KIND(State, Class)                        \
    else if (const auto* p = dynamic_cast<const Class*>(&series)) \
    {                                                             \
        out.Set(capture(*p));                                     \
    }
    if (false)
    {
    }
    SPECTRA_DOC_SERIES_KIND(SPECTRA_CAPTURE_KIND)
#undef SPECTRA_CAPTURE_KIND
    return out;
}

bool apply_kind(const fb::SeriesKindUnion& kind, Series& series)
{
#define SPECTRA_APPLY_KIND(State, Class)         \
    if (const auto* st = kind.As##State())       \
    {                                            \
        auto* p = dynamic_cast<Class*>(&series); \
        if (!p)                                  \
            return false;                        \
        apply(*st, *p);                          \
        return true;                             \
    }
    SPECTRA_DOC_SERIES_KIND(SPECTRA_APPLY_KIND)
#undef SPECTRA_APPLY_KIND
    return false;
}

}   // namespace spectra::doc
