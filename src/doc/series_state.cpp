// Mapping between the series classes and their states (see doc_state.hpp): the
// fields the schema marks manual; generated/doc_state_mapping.cpp does the
// rest, and the whole of the types without manual fields.

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "data/column.hpp"
#include "doc/generated/doc_state_mapping.hpp"
#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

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

std::unique_ptr<fb::Coordinate> level_state(const std::optional<double>& level)
{
    return level ? std::make_unique<fb::Coordinate>(*level) : nullptr;
}

std::optional<double> level_of(const std::unique_ptr<fb::Coordinate>& level)
{
    return level ? std::optional(level->value()) : std::nullopt;
}

const Color SURFACE_EDGE_COLOR = {0.0f, 0.0f, 0.0f, 0.35f};

}   // namespace

// ─── Shared series properties ────────────────────────────────────────────────

fb::SeriesStateT capture(const Series& series)
{
    fb::SeriesStateT s;
    capture_generated(series, s);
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
    const ValueLimits& limits = series.value_limits();
    s.warning_low             = level_state(limits.warning_low);
    s.warning_high            = level_state(limits.warning_high);
    s.alarm_low               = level_state(limits.alarm_low);
    s.alarm_high              = level_state(limits.alarm_high);
    return s;
}

void apply(const fb::SeriesStateT& s, Series& series)
{
    if (const auto* palette = s.color.AsPaletteColor())
        series.set_auto_color_index(palette->slot);
    else if (const auto* letter = s.color.AsLetterColor())
        series.set_color_letter(static_cast<char>(letter->letter));
    else if (const auto* rgb = s.color.AsExplicitColor())
        series.set_color(color_of(rgb->rgba));
    else
        series.set_color(colors::blue);
    series.value_limits({.warning_low  = level_of(s.warning_low),
                         .warning_high = level_of(s.warning_high),
                         .alarm_low    = level_of(s.alarm_low),
                         .alarm_high   = level_of(s.alarm_high)});
    apply_generated(s, series);
}

// ─── 2D types ────────────────────────────────────────────────────────────────

fb::ScatterStateT capture(const ScatterSeries& series)
{
    fb::ScatterStateT s;
    capture_generated(series, s);
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    return s;
}

void apply(const fb::ScatterStateT& s, ScatterSeries& series)
{
    apply_generated(s, series);
    apply_colormap(s, series, ColormapType::None);
}

fb::ImageStateT capture(const ImageSeries& series)
{
    fb::ImageStateT s;
    capture_generated(series, s);
    if (series.extent_set())
        s.extent = std::make_unique<fb::Extent>(series.x0(), series.x1(), series.y0(), series.y1());
    capture_colormap(s, series, ColormapType::Viridis);
    s.colormap_range = range_state(series.colormap_range_set(), series.vmin(), series.vmax());
    s.show_values    = series.show_values();
    s.value_decimals = series.value_decimals();
    return s;
}

void apply(const fb::ImageStateT& s, ImageSeries& series)
{
    // First: the extent depends on node_aligned when automatic.
    apply_generated(s, series);
    if (s.extent)
        series.extent(s.extent->x0(), s.extent->x1(), s.extent->y0(), s.extent->y1());
    else
        series.clear_extent();
    apply_colormap(s, series, ColormapType::Viridis);
    series.show_values(s.show_values, s.value_decimals);
}

fb::ContourStateT capture(const ContourSeries& series)
{
    fb::ContourStateT s;
    capture_generated(series, s);
    // Explicit node coordinates (samples) replace the extent, and setting the
    // extent would drop them.
    if (const auto e = series.explicit_extent(); e && !series.explicit_coordinates())
        s.extent = std::make_unique<fb::Extent>((*e)[0], (*e)[1], (*e)[2], (*e)[3]);
    s.level_count = series.level_count();
    s.levels      = series.explicit_levels();
    capture_colormap(s, series, ColormapType::Viridis);
    s.colormap_range = range_state(series.colormap_range_set(), series.vmin(), series.vmax());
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
    apply_generated(s, series);
}

fb::ShapesStateT capture(const ShapeSeries& series)
{
    fb::ShapesStateT s;
    for (const ShapeDef& d : series.shapes())
    {
        auto o            = std::make_unique<fb::ShapeDefT>();
        o->type           = static_cast<fb::ShapeType>(d.type);
        o->fill_color     = color_state(d.fill_color);
        o->line_color     = color_state(d.line_color);
        o->fill_opacity   = d.fill_opacity;
        o->line_width     = d.line_width;
        o->corner_radius  = d.corner_radius;
        o->params         = fb::Params4(static_cast<float>(d.params[0]),
                                static_cast<float>(d.params[1]),
                                static_cast<float>(d.params[2]),
                                static_cast<float>(d.params[3]));
        const auto floats = [](const std::vector<double>& v)
        {
            std::vector<float> out;
            for (const double x : v)
                out.push_back(static_cast<float>(x));
            return out;
        };
        const auto exact = [](double v) { return data::fits_float(v); };
        o->poly_x        = floats(d.poly_x);
        o->poly_y        = floats(d.poly_y);
        if (!std::all_of(std::begin(d.params), std::end(d.params), exact))
            o->params64.assign(std::begin(d.params), std::end(d.params));
        if (!std::all_of(d.poly_x.begin(), d.poly_x.end(), exact))
            o->poly_x64 = d.poly_x;
        if (!std::all_of(d.poly_y.begin(), d.poly_y.end(), exact))
            o->poly_y64 = d.poly_y;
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
        d.type          = static_cast<ShapeDef::Type>(o->type);
        d.fill_color    = color_of(o->fill_color);
        d.line_color    = color_of(o->line_color);
        d.fill_opacity  = o->fill_opacity;
        d.line_width    = o->line_width;
        d.corner_radius = o->corner_radius;
        d.params[0]     = o->params.p0();
        d.params[1]     = o->params.p1();
        d.params[2]     = o->params.p2();
        d.params[3]     = o->params.p3();
        d.poly_x.assign(o->poly_x.begin(), o->poly_x.end());
        d.poly_y.assign(o->poly_y.begin(), o->poly_y.end());
        if (o->params64.size() == std::size(d.params))
            std::copy(o->params64.begin(), o->params64.end(), std::begin(d.params));
        if (o->poly_x64.size() == d.poly_x.size())
            d.poly_x = o->poly_x64;
        if (o->poly_y64.size() == d.poly_y.size())
            d.poly_y = o->poly_y64;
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

// ─── 3D types ────────────────────────────────────────────────────────────────

fb::Scatter3DStateT capture(const ScatterSeries3D& series)
{
    fb::Scatter3DStateT s;
    capture_generated(series, s);
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    return s;
}

void apply(const fb::Scatter3DStateT& s, ScatterSeries3D& series)
{
    apply_generated(s, series);
    apply_colormap(s, series, ColormapType::None);
}

fb::SurfaceStateT capture(const SurfaceSeries& series)
{
    fb::SurfaceStateT s;
    capture_generated(series, s);
    capture_colormap(s, series, ColormapType::None);
    s.colormap_range =
        range_state(series.colormap_range_set(), series.colormap_min(), series.colormap_max());
    s.colormap_alpha_min = series.colormap_alpha_min();
    s.colormap_alpha_max = series.colormap_alpha_max();
    if (!same_color(series.edge_color(), SURFACE_EDGE_COLOR))
        s.edge_color = std::make_unique<fb::Color>(color_state(series.edge_color()));
    return s;
}

void apply(const fb::SurfaceStateT& s, SurfaceSeries& series)
{
    apply_colormap(s, series, ColormapType::None);
    apply_generated(s, series);
    series.colormap_alpha_range(s.colormap_alpha_min, s.colormap_alpha_max);
    series.edge_color(s.edge_color ? color_of(*s.edge_color) : SURFACE_EDGE_COLOR);
}

fb::Shapes3DStateT capture(const ShapeSeries3D& series)
{
    fb::Shapes3DStateT s;
    capture_generated(series, s);
    for (const ShapeDef3D& d : series.shapes())
    {
        auto o    = std::make_unique<fb::ShapeDef3DT>();
        o->type   = static_cast<fb::Shape3DType>(d.type);
        o->color  = color_state(d.shape_color);
        o->params = fb::Params7(static_cast<float>(d.params[0]),
                                static_cast<float>(d.params[1]),
                                static_cast<float>(d.params[2]),
                                static_cast<float>(d.params[3]),
                                static_cast<float>(d.params[4]),
                                static_cast<float>(d.params[5]),
                                static_cast<float>(d.params[6]));
        if (std::any_of(std::begin(d.params),
                        std::end(d.params),
                        [](double v) { return !data::fits_float(v); }))
            o->params64.assign(std::begin(d.params), std::end(d.params));
        o->segments               = d.segments;
        o->arrow_head_length_frac = d.arrow_head_length_frac;
        o->arrow_head_radius_mult = d.arrow_head_radius_mult;
        s.shapes.push_back(std::move(o));
    }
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
        d.type        = static_cast<ShapeDef3D::Type>(o->type);
        d.shape_color = color_of(o->color);
        d.params[0]   = o->params.p0();
        d.params[1]   = o->params.p1();
        d.params[2]   = o->params.p2();
        d.params[3]   = o->params.p3();
        d.params[4]   = o->params.p4();
        d.params[5]   = o->params.p5();
        d.params[6]   = o->params.p6();
        if (o->params64.size() == std::size(d.params))
            std::copy(o->params64.begin(), o->params64.end(), std::begin(d.params));
        d.segments               = std::clamp(o->segments, 3, 65536);
        d.arrow_head_length_frac = o->arrow_head_length_frac;
        d.arrow_head_radius_mult = o->arrow_head_radius_mult;
        series.add_shape(d);
    }
    apply_generated(s, series);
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
