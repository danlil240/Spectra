#pragma once

// A figure that uses every series type, 2D and 3D axes, a twin, annotations
// and many non-default properties.  The document-state tests round-trip it,
// and tests/data/spectra/v7_all_types.spectra was saved from it by the
// version 7 writer.  Changing what it builds changes what that file is
// compared with, so add to the end of a section rather than editing.

#include <cstdint>
#include <spectra/annotation.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/colormap.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

namespace spectra::test
{

inline std::vector<float> fixture_ramp(size_t n, float step, float start = 0.0f)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = start + step * static_cast<float>(i);
    return v;
}

inline void build_fixture_figure(Figure& fig)
{
    const auto x   = fixture_ramp(8, 1.0f);
    const auto y   = fixture_ramp(8, 0.5f, 1.0f);
    const auto img = fixture_ramp(16, 1.0f);

    fig.suptitle("Every series type");
    fig.legend().position   = LegendPosition::TopLeft;
    fig.style().margin_left = 80.0f;

    // ── 2D axes, cell 0, with a twin ──
    Axes& a = fig.subplot(2, 2, 1);
    a.title("Lines");
    a.xlabel("time");
    a.ylabel("value");
    a.xlim(0.0, 10.0);
    a.grid(false);
    a.show_colorbar(true);
    a.set_colorbar_label("level");
    a.text(1.0f, 2.0f, "note").color(Color{0.2f, 0.4f, 0.6f, 1.0f}).font_size(14.0f);
    a.annotate("peak", 3.0f, 4.0f, 5.0f, 6.0f);

    // The marker size of the lines is that of the saved files: the default then.
    a.line(x, y).label("line").width(3.0f).line_style(LineStyle::Dashed).marker_size(6.0f);
    a.scatter(x, y).label("scatter").color(Color{0.9f, 0.1f, 0.1f, 1.0f}).size(9.0f);
    a.band(x, y, fixture_ramp(8, 0.5f, 2.0f)).fill_opacity(0.5f);
    a.stem(x, y).baseline(1.0f).show_heads(false);
    // Off, as in the saved files: it was the default then.
    a.chunked_line().set_data(x, y).enable_lod(false).marker_size(6.0f);
    a.shapes().rect(0.0f, 0.0f, 1.0f, 1.0f).circle(2.0f, 2.0f, 0.5f);
    a.series_mut().push_back(std::make_unique<CustomSeries>("plugin_type"));

    Axes& twin = a.twinx();
    twin.ylabel("right");
    twin.line(x, x).label("on the twin").marker_size(6.0f);

    // ── 2D axes, cell 1: grids and statistics ──
    Axes& b = fig.subplot(2, 2, 2);
    b.title("Grids and statistics");
    b.imshow(img, 4, 4).colormap(ColormapType::Plasma).interpolation(ImageInterpolation::Bilinear);
    b.contour(img, 4, 4, 5).width(2.5f);
    b.box_plot().add_box(1.0f, y).notched(true);
    b.violin().add_violin(2.0f, y).show_box(false);
    b.histogram(y, 4).density(true);
    b.bar(x, y).bar_width(0.5f).gradient(true);

    // ── 3D axes, cell 3 ──
    Axes3D&               c   = fig.subplot3d(2, 2, 4);
    std::vector<float>    g   = {0.0f, 1.0f};
    std::vector<float>    z   = {0.0f, 1.0f, 1.0f, 0.0f};
    std::vector<float>    tri = {0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    c.title("3D");
    c.zlabel("height");
    c.zlim(-1.0, 2.0);
    c.box_style(BoxStyle::Full);
    c.line3d(x, y, x).width(4.0f);
    c.scatter3d(x, y, x).depth_shade(false);
    c.surface(g, g, z).colormap(ColormapType::Viridis).wireframe(true);
    c.mesh(tri, idx).double_sided(false);
    c.shapes3d().sphere(0.0f, 0.0f, 0.0f, 1.0f);
}

// The series types that files of version 7 cannot have, in the free cell.
inline void add_later_types(Figure& fig)
{
    const std::vector<double>      x      = {0.0, 1.5, 2.0, 4.0};
    const std::vector<std::string> states = {"OK", "FAULT", "", "OK"};
    fig.subplot(2, 2, 3).states(x, states).label("state").x_offset(1.0e9);
}

// Sample cases the fixture lacks, in the free cell and on the 3D axes.
inline void add_sample_variety(Figure& fig)
{
    const auto x = fixture_ramp(10, 1.0f);
    const auto y = fixture_ramp(10, 2.0f, -3.0f);
    Axes&      d = fig.subplot(2, 2, 3);
    d.line(x, y).x_offset(1.0e9).y_offset(-5.0).marker_size(6.0f);
    d.scatter(x, y).color_values(fixture_ramp(10, 0.1f));
    d.bar(x, y).x_offset(100.0);
    d.contour(fixture_ramp(12, 1.0f), 4, 3)
        .set_coordinates(std::vector<float>{0.0f, 1.0f, 3.0f, 7.0f},
                         std::vector<float>{0.0f, 0.5f, 2.0f});
    d.imshow({}, 0, 0).set_rgba(fixture_ramp(2 * 2 * 4, 0.05f), 2, 2, 4);
    auto& c = d.chunked_line();
    c.enable_lod(false).append_batch(x, y);
    c.x_offset(-2.0).marker_size(6.0f);

    if (auto* a3 =
            fig.all_axes().size() > 3 ? dynamic_cast<Axes3D*>(fig.all_axes()[3].get()) : nullptr)
        a3->scatter3d(x, y, x).color_values(y).sizes(fixture_ramp(10, 1.0f, 2.0f));
}

}   // namespace spectra::test
