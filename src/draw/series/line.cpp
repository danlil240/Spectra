#include "core/series_columns.hpp"
#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// Farther out than any view.
constexpr float ENDLESS[] = {-1e30f, 1e30f};

SeriesGeometry geometry(const Series& s)
{
    const auto&    line = static_cast<const LineSeries&>(s);
    SeriesGeometry g;
    g.x      = x_samples(line).first(line.point_count());
    g.y      = y_samples(line).first(line.point_count());
    g.stream = stream_position(line);
    if (const Endless along = endless_axis(line); along != Endless::No)
    {
        (along == Endless::AlongX ? g.x : g.y) = std::span<const float>(ENDLESS);
        g.stream                               = {};
    }
    return g;
}

void sampled(SeriesPrimitive& p, const LineSeries& s)
{
    p.samples = true;
    p.steps   = s.draw_style();
    if (s.x_is_sorted() && endless_axis(s) != Endless::AlongX)
        p.sorted_x = x_samples(s);
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s       = series_module::as<LineSeries>(view);
    const auto& style   = s.plot_style();
    const bool  density = s.dense_mode() == DenseLineMode::Density;
    if (style.has_line() && s.point_count() >= 2)
    {
        auto& p = out.polyline("line", 0, s.point_count(), view.color, s.width(), style.line_style);
        sampled(p, s);
        p.density = density;
    }
    if (style.has_marker() && s.point_count() > 0)
    {
        auto& p = out.markers("line",
                              0,
                              s.point_count(),
                              view.color,
                              style.marker_size,
                              style.marker_style);
        if (style.has_line())
            p.marker_fill = view.background;
        sampled(p, s);
        p.density = density;
    }
}

void halo(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<LineSeries>(view);
    series_module::line_halo(
        out,
        view.color,
        s.point_count(),
        s.width(),
        s.plot_style().has_line(),
        s.draw_style(),
        s.x_is_sorted() && endless_axis(s) != Endless::AlongX ? x_samples(s) : data::SampleView{});
}

}   // namespace

const SeriesModule LINE_MODULE = {
    .name     = "line",
    .matches  = series_module::matches<LineSeries>,
    .geometry = geometry,
    .build    = build,
    .halo     = halo,
};

}   // namespace spectra
