#include "draw/legend.hpp"

#include <algorithm>
#include <initializer_list>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "core/data_binding.hpp"
#include "core/mathtext.hpp"

namespace spectra
{

namespace
{

constexpr float WIREFRAME_WIDTH = 1.5f;

}   // namespace

LegendSwatch legend_swatch(const Series& s)
{
    const auto&  style = s.plot_style();
    LegendSwatch out{.line_style  = style.line_style,
                     .marker      = style.marker_style,
                     .marker_size = style.marker_size};
    auto         line = [&](float width)
    {
        out.kind = style.has_line() || !style.has_marker() ? SwatchKind::Line : SwatchKind::Marker;
        out.line_width = width;
    };
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        line(l->width());
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        line(chunked->width());
    else if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        line(l3->width());
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
    {
        out.kind        = SwatchKind::Marker;
        out.marker_size = scatter->size();
    }
    else if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        out.kind        = SwatchKind::Marker;
        out.marker      = s3->marker_style();
        out.marker_size = s3->size();
    }
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        out.kind   = SwatchKind::Stem;
        out.marker = stem->show_heads() ? MarkerStyle::FilledCircle : MarkerStyle::None;
    }
    else if (dynamic_cast<const StateSeries*>(&s))
    {
        out.kind = SwatchKind::States;
    }
    else
    {
        const auto* surface = dynamic_cast<const SurfaceSeries*>(&s);
        const auto* mesh    = dynamic_cast<const MeshSeries*>(&s);
        if ((surface && surface->wireframe()) || (mesh && mesh->wireframe()))
        {
            out.kind       = SwatchKind::Line;
            out.line_width = WIREFRAME_WIDTH;
        }
    }
    // A scatter without a marker style is drawn as discs.
    if (out.kind == SwatchKind::Marker && out.marker == MarkerStyle::None)
        out.marker = MarkerStyle::FilledCircle;
    return out;
}

DashPattern legend_dash_pattern(LineStyle style, float length)
{
    // Of a sample legend_swatch_size::WIDTH long; the last gap does not show.
    DashPattern p;
    const auto  set = [&](std::initializer_list<float> segments)
    {
        for (const float s : segments)
        {
            p.segments[p.count] = s * length / legend_swatch_size::WIDTH;
            p.total += p.segments[p.count++];
        }
    };
    switch (style)
    {
        case LineStyle::Dashed:
            set({5.4f, 2.9f});
            break;
        case LineStyle::Dotted:
            set({2.0f, 3.0f});
            break;
        case LineStyle::DashDot:
            set({7.0f, 3.0f, 2.0f, 3.0f});
            break;
        case LineStyle::DashDotDot:
            set({5.25f, 2.5f, 2.0f, 2.5f, 2.0f, 2.5f});
            break;
        case LineStyle::None:
        case LineStyle::Solid:
            break;
    }
    return p;
}

std::string legend_text(const AxesBase& axes, const Series& s)
{
    std::string text    = legend_layout::entry_label(axes, s);
    const auto  binding = parse_data_binding(s.data_binding());
    // Also "column (file)", for a column that two files have.
    if (binding && !binding->field.empty() && s.label().starts_with(binding->field))
        return mathtext::literal(text);
    return text;
}

float legend_line_width(const LegendSwatch& swatch)
{
    const bool dashed = legend_dash_pattern(swatch.line_style, 1.0f).count > 0;
    return std::clamp(swatch.line_width, 1.0f, dashed ? 2.0f : 4.0f);
}

StaticLegend::Cell StaticLegend::cell(int index) const
{
    return {box.x + pad_x + static_cast<float>(index / grid.rows) * column_step,
            box.y + pad_y + (static_cast<float>(index % grid.rows) + 0.5f) * grid.cell_h};
}

std::optional<StaticLegend> layout_static_legend(const AxesBase&              axes,
                                                 const LegendConfig&          config,
                                                 std::span<const std::string> labels,
                                                 std::span<const TextMeasure> fonts,
                                                 LegendPosition               previous)
{
    using namespace legend_layout;
    if (labels.empty() || fonts.empty())
        return std::nullopt;
    constexpr float SWATCH = legend_swatch_size::WIDTH + legend_swatch_size::GAP;

    // A Best legend the figure layout moved outside (auto_outside()).
    const LegendPosition position = effective_position(axes, config);
    const Rect           area     = legend_area(axes, position);
    const int            count    = static_cast<int>(labels.size());

    StaticLegend out;
    out.pad_x = config.padding + 2.0f;   // as LegendInteraction
    out.pad_y = config.padding;

    // A static image cannot scroll, so every entry must be represented: see
    // compute_legend_grid() for the policy (tighter rows, then an explicit
    // "+N more" cell; inside legends are capped to a share of the plot area).
    for (size_t f = 0; f < fonts.size(); ++f)
    {
        const TextMeasure& font    = fonts[f];
        float              label_w = 0.0f;
        for (const auto& label : labels)
            label_w = std::max(label_w, font.width(label));
        const GridLayout grid = compute_legend_grid(count,
                                                    SWATCH + label_w,
                                                    font.line_height + 6.0f,
                                                    font.line_height + 2.0f,
                                                    font.width(overflow_text(count)),
                                                    out.pad_x,
                                                    out.pad_y,
                                                    COL_GAP,
                                                    area,
                                                    position);
        if (f == 0 || grid.shown > out.grid.shown)
        {
            out.font = f;
            out.grid = grid;
        }
        if (out.grid.overflow <= 0)
            break;
    }
    if (out.grid.rows <= 0)
        return std::nullopt;

    const AxesBase::ShownLegend& shown   = axes.shown_legend();
    const bool                   dragged = shown.dx != 0.0f || shown.dy != 0.0f;
    if (shown.corner && previous == LegendPosition::None)
        previous = *shown.corner;
    out.corner = resolve_position(axes,
                                  axes.viewport(),
                                  out.grid.width,
                                  out.grid.height,
                                  position,
                                  previous);
    // The user put it there, whatever it covers.
    if (shown.corner && dragged && position == LegendPosition::Best)
        out.corner = *shown.corner;
    if (!fits(area, out.grid.width, out.grid.height, out.corner))
        return std::nullopt;
    out.box = place(area, out.corner, out.grid.width, out.grid.height, shown.dx, shown.dy);

    // 0.5: float slack, so the widest label, which sized the column, is not cut.
    const float column = column_width(out.grid, out.pad_x, COL_GAP);
    out.column_step    = column + COL_GAP;
    out.label_width    = column - SWATCH + 0.5f;
    return out;
}

}   // namespace spectra
