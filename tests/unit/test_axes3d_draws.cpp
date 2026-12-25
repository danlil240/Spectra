// What a 3D axes draws (grid planes, box, tick marks, arrows, labels and every
// series type) on the GPU path, through a logging backend, and in SVG / PDF.
//
// With SPECTRA_AXES3D_DUMP=<dir> every scene's draws (with their vertices), SVG
// and PDF are written there, to compare two builds file by file.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>

#include "core/axes3d.hpp"
#include "draw/axes3d_labels.hpp"
#include "draw/axes3d_view.hpp"
#include "draw/series3d_module.hpp"
#include "render/renderer.hpp"
#include "render/shape3d_sort.hpp"
#include "render/series_type_registry.hpp"
#include "ui/theme/theme.hpp"

#include "support/draw_log_backend.hpp"

using namespace spectra;
using spectra::test::DrawLogBackend;
using spectra::test::LoggedDraw;

namespace
{

constexpr float NAN_F = std::numeric_limits<float>::quiet_NaN();

const std::vector<float> kX = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
const std::vector<float> kY = {0.0f, 2.0f, 1.0f, 3.0f, 4.0f};
const std::vector<float> kZ = {1.0f, 0.0f, 2.0f, 4.0f, 3.0f};

const std::vector<float> kGrid = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};

std::vector<float> heights(float scale = 1.0f)
{
    std::vector<float> z;
    for (const float y : kGrid)
        for (const float x : kGrid)
            z.push_back(scale * std::sin(x) * std::cos(y * 0.7f));
    return z;
}

// Two triangles that share an edge, and one apart from them.
const std::vector<float>    kMeshVertices = {0, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1, 2, 2,
                                             1, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 2, 0,
                                             1, 0, 2, 0, 2, 0, 1, 0, 1, 1, 3, 0, 1, 0};
const std::vector<uint32_t> kMeshIndices  = {0, 1, 2, 0, 2, 3, 4, 5, 6};

Axes3D& cell(Figure& fig, int i)
{
    return fig.subplot3d(2, 3, i);
}

void boxes(Figure& fig)
{
    using Plane            = Axes3D::GridPlane;
    const BoxStyle style[] = {BoxStyle::None, BoxStyle::Back, BoxStyle::Full};
    for (int i = 0; i < 3; ++i)
    {
        auto& ax = cell(fig, i + 1);
        ax.line3d(kX, kY, kZ);
        ax.box_style(style[i]);
    }
    const Plane planes[] = {Plane::XY, Plane::XZ | Plane::YZ, Plane::None};
    for (int i = 0; i < 3; ++i)
    {
        auto& ax = cell(fig, i + 4);
        ax.line3d(kX, kY, kZ);
        ax.grid_planes(planes[i]);
    }
    cell(fig, 6).grid(false);
}

void views(Figure& fig)
{
    for (int i = 1; i <= 6; ++i)
        cell(fig, i).scatter3d(kX, kY, kZ);
    cell(fig, 1).camera().set_elevation(89.9f);
    cell(fig, 2).camera().set_up_axis(Camera::UpAxis::Y).set_azimuth(30.0f);
    cell(fig, 3).camera().set_projection(Camera::ProjectionMode::Orthographic).set_azimuth(200.0f);
    cell(fig, 4).camera().set_elevation(-35.0f).set_azimuth(120.0f);
    cell(fig, 5).camera().set_elevation(0.0f).set_azimuth(0.0f);
    cell(fig, 6).camera().set_distance(4.0f).set_azimuth(290.0f);   // inside the labels
}

void lights(Figure& fig)
{
    for (int i = 1; i <= 6; ++i)
    {
        auto& ax = cell(fig, i);
        ax.surface(kGrid, kGrid, heights());
        ax.line3d(kX, kY, std::vector<float>(5, 0.8f));
    }
    cell(fig, 1).fog(0.6f);
    cell(fig, 2).light_mode(LightMode::Headlight);
    cell(fig, 3).lighting_enabled(false);
    cell(fig, 4).light_dir(0.0f, 0.0f, 0.0f);
    cell(fig, 5).light_dir(-1.0f, 0.2f, 0.4f);
    cell(fig, 6).fog(0.3f);
    cell(fig, 6).light_mode(LightMode::Headlight);
}

void labels(Figure& fig)
{
    auto& named = cell(fig, 1);
    named.line3d(kX, kY, kZ);
    named.title("Named axes");
    named.xlabel("east (m)");
    named.ylabel("north (m)");
    named.zlabel("altitude above the launch site (m)");
    auto& longer = cell(fig, 2);
    longer.line3d(kX, kY, kZ);
    longer.title("A title that is far too long to fit above the small 3D plot it belongs to");
    auto&              offsets = cell(fig, 3);
    std::vector<float> far     = kX;
    for (float& v : far)
        v = 1.0e6f + v * 0.5f;
    std::vector<float> small = kZ;
    for (float& v : small)
        v *= 1.0e-7f;
    offsets.line3d(far, kY, small);
    auto& styled = cell(fig, 4);
    styled.line3d(kX, kY, kZ);
    styled.title("Styled");
    styled.axis_style().tick_color = {0.9f, 0.4f, 0.1f, 1.0f};
    styled.axis_style().tick_size  = 18.0f;
    styled.axis_style().label_size = 20.0f;
    styled.axis_style().title_size = 24.0f;
    auto& tall                     = cell(fig, 5);   // the z arrow runs into the title
    tall.line3d(kX, kY, kZ);
    tall.title("Title over the arrow");
    tall.camera().set_elevation(5.0f).set_distance(4.4f);
    auto& limits = cell(fig, 6);
    limits.line3d(kX, kY, kZ);
    limits.xlim(-2.0, 2.0);
    limits.ylim(4.0, 0.0);
    limits.zlim(0.0, 100.0);
}

void lines(Figure& fig)
{
    cell(fig, 1).line3d(kX, kY, kZ).width(4.0f).label("wide");
    cell(fig, 2).line3d(kX, kY, kZ).opacity(0.4f).label("faint");
    cell(fig, 3).line3d(kX, kY, kZ).depth_shade(true);
    std::vector<float> gap = kY;
    gap[2]                 = NAN_F;
    cell(fig, 4).line3d(kX, gap, kZ).color({1.0f, 0.2f, 0.2f, 1.0f});
    cell(fig, 5).line3d(kX, kY, kZ);
    cell(fig, 5).line3d(kY, kX, kZ).opacity(0.5f);
    cell(fig, 5).line3d(kZ, kX, kY).visible(false);
    cell(fig, 6).line3d(std::vector<float>{1.0f}, std::vector<float>{1.0f}, std::vector<float>{1});
    cell(fig, 6).scatter3d(kX, kY, kZ);
}

void scatters(Figure& fig)
{
    const std::vector<float> values = {0.0f, 1.0f, NAN_F, 3.0f, 4.0f};
    const std::vector<float> sizes  = {4.0f, 8.0f, 12.0f, 0.0f, 20.0f};
    cell(fig, 1).scatter3d(kX, kY, kZ).size(9.0f).label("default");
    cell(fig, 2).scatter3d(kX, kY, kZ).marker_style(MarkerStyle::Square).opacity(0.5f);
    cell(fig, 3).scatter3d(kX, kY, kZ).color_values(values).colormap(ColormapType::Viridis);
    cell(fig, 4).scatter3d(kX, kY, kZ).sizes(sizes).depth_shade(true);
    cell(fig, 5)
        .scatter3d(kX, kY, kZ)
        .color_values(values)
        .colormap(ColormapType::Plasma)
        .colormap_range(1.0f, 3.0f)
        .sizes(sizes)
        .marker_style(MarkerStyle::FilledDiamond);
    cell(fig, 6).scatter3d(kX, kY, kZ).depth_shade(true).size(14.0f);
}

void surfaces(Figure& fig)
{
    cell(fig, 1).surface(kGrid, kGrid, heights()).label("plain");
    cell(fig, 2).surface(kGrid, kGrid, heights()).colormap(ColormapType::Viridis);
    cell(fig, 3)
        .surface(kGrid, kGrid, heights())
        .colormap(ColormapType::Jet)
        .colormap_range(-0.5f, 0.5f)
        .colormap_alpha(true)
        .colormap_alpha_range(0.2f, 0.9f);
    cell(fig, 4).surface(kGrid, kGrid, heights()).opacity(0.5f).ambient(0.6f).specular(0.5f);
    std::vector<float> hole = heights();
    hole[14]                = NAN_F;
    cell(fig, 5).surface(kGrid, kGrid, hole).shininess(80.0f);
    auto& cut = cell(fig, 6);
    cut.surface(kGrid, kGrid, heights()).colormap(ColormapType::Viridis);
    cut.xlim(1.0, 4.0);
}

void surface_lines(Figure& fig)
{
    cell(fig, 1).surface(kGrid, kGrid, heights()).wireframe(true);
    cell(fig, 2).surface(kGrid, kGrid, heights()).wireframe(true).colormap(ColormapType::Viridis);
    cell(fig, 3)
        .surface(kGrid, kGrid, heights())
        .wireframe(true)
        .colormap(ColormapType::Viridis)
        .colormap_alpha(true);
    cell(fig, 4).surface(kGrid, kGrid, heights()).show_edges(true);
    cell(fig, 5)
        .surface(kGrid, kGrid, heights())
        .show_edges(true)
        .edge_color({1.0f, 0.0f, 0.0f, 1.0f})
        .opacity(0.6f);
    cell(fig, 5).fog(0.5f);
    cell(fig, 6)
        .surface(kGrid, kGrid, heights())
        .colormap(ColormapType::Viridis)
        .contour_projection(true)
        .contour_levels(5);
}

void meshes(Figure& fig)
{
    cell(fig, 1).mesh(kMeshVertices, kMeshIndices).label("mesh");
    cell(fig, 2).mesh(kMeshVertices, kMeshIndices).wireframe(true);
    cell(fig, 3).mesh(kMeshVertices, kMeshIndices).opacity(0.5f);
    cell(fig, 4).mesh(kMeshVertices, kMeshIndices).ambient(0.2f).specular(0.9f).shininess(8.0f);
    cell(fig, 5).mesh(kMeshVertices, kMeshIndices).wireframe(true).opacity(0.4f);
    cell(fig, 5).fog(0.5f);
    auto& cut = cell(fig, 6);
    cut.mesh(kMeshVertices, kMeshIndices);
    cut.zlim(-1.0, 2.0);
}

void shapes(Figure& fig)
{
    cell(fig, 1).shapes3d().box(0, 0, 0, 1, 2, 1).sphere(2, 0, 0, 0.7f).label("shapes");
    cell(fig, 2)
        .shapes3d()
        .box(0, 0, 0, 1, 1, 1)
        .shape_color({1.0f, 0.0f, 0.0f, 1.0f})
        .sphere(2, 0, 0, 0.7f)
        .shape_color({0.0f, 0.0f, 1.0f, 0.4f})
        .cone(0, 2, 0, 0, 2, 1, 0.5f);
    cell(fig, 3)
        .shapes3d()
        .cylinder(0, 0, 0, 0, 0, 2, 0.5f)
        .arrow3d(1, 0, 0, 1, 1, 1)
        .opacity(0.5f);
    cell(fig, 4).shapes3d().plane(0, 0, 0, 0, 0, 1).box(0, 0, 1, 1, 1, 1).ambient(0.7f);
    auto& both = cell(fig, 5);
    both.shapes3d().sphere(1, 1, 0, 1).shape_color({0.2f, 0.8f, 0.2f, 0.5f});
    both.surface(kGrid, kGrid, heights(0.5f)).opacity(0.7f);
    both.line3d(kX, kY, kZ);
    cell(fig, 6).shapes3d().specular(0.9f).shininess(4.0f).sphere(0, 0, 0, 1);
}

struct Scene
{
    const char* name;
    void (*fill)(Figure&);
    float text_scale = 1.0f;   // the UI's, on screen only
};

const Scene kScenes[] = {
    {"boxes", boxes},
    {"views", views},
    {"lights", lights},
    {"labels", labels},
    {"labels_scaled", labels, 1.5f},
    {"lines", lines},
    {"scatters", scatters},
    {"surfaces", surfaces},
    {"surface_lines", surface_lines},
    {"meshes", meshes},
    {"shapes", shapes},
};

struct GpuFrame
{
    DrawLogBackend   backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};

    explicit GpuFrame(Figure& fig, float text_scale = 1.0f)
    {
        backend.log_geometry = true;
        theme.ensure_initialized();
        EXPECT_TRUE(renderer.init());
        draw(fig, text_scale);
    }

    void draw(Figure& fig, float text_scale = 1.0f)
    {
        backend.draws.clear();
        fig.compute_layout();
        for (const auto& axes : fig.all_axes())
            if (axes)
                axes->set_text_scale(text_scale);
        renderer.render_figure_content(fig);
        renderer.render_text(static_cast<float>(fig.width()), static_cast<float>(fig.height()));
        EXPECT_EQ(backend.dead_handles, 0u) << "a draw used a destroyed buffer or texture";
    }
};

void write_file(const std::string& name, const std::string& data)
{
    const char* dir = std::getenv("SPECTRA_AXES3D_DUMP");
    if (!dir || !*dir)
        return;
    std::filesystem::create_directories(dir);
    std::ofstream(std::filesystem::path(dir) / name, std::ios::binary) << data;
}

}   // namespace

TEST(Axes3DDraws, EverySceneDrawsAndExports)
{
    for (const bool dark : {true, false})
        for (const Scene& scene : kScenes)
        {
            const std::string name = std::string(scene.name) + (dark ? "_dark" : "_light");
            SCOPED_TRACE(name);
            Figure fig({.width = 1200, .height = 800});
            fig.style().background_override = true;
            fig.style().background =
                dark ? Color{0.08f, 0.09f, 0.11f, 1.0f} : Color{1.0f, 1.0f, 1.0f, 1.0f};
            scene.fill(fig);

            GpuFrame frame(fig, scene.text_scale);
            EXPECT_NE(frame.backend.geometry_of(PipelineType::Grid3D), "");
            EXPECT_NE(frame.backend.geometry_of(PipelineType::TextDepth), "");
            write_file(name + ".draws", frame.backend.full_log());

            // The accent over every series, and the second frame's caches.
            std::vector<const Series*> all;
            for (const auto& axes : fig.all_axes())
                if (axes)
                    for (const auto& s : axes->series())
                        all.push_back(s.get());
            frame.renderer.set_selected_series(all);
            frame.draw(fig, scene.text_scale);
            write_file(name + "_selected.draws", frame.backend.full_log());

            const std::string svg = SvgExporter::to_string(fig);
            EXPECT_NE(svg.find("axes3d"), std::string::npos);
            write_file(name + ".svg", svg);
            write_file(name + ".pdf", PdfExporter::to_string(fig));
        }
}

namespace
{

struct SvgText
{
    std::string text;
    float       x = 0.0f, y = 0.0f;
};

// Every text element of an SVG, in document order.
std::vector<SvgText> texts_of(const std::string& svg)
{
    std::vector<SvgText> out;
    for (size_t at = svg.find("<text"); at != std::string::npos; at = svg.find("<text", at + 1))
    {
        const std::string tag = svg.substr(at, svg.find("</text>", at) - at);
        out.push_back({tag.substr(tag.find('>') + 1),
                       std::stof(tag.substr(tag.find(" x=\"") + 4)),
                       std::stof(tag.substr(tag.find(" y=\"") + 4))});
    }
    return out;
}

size_t count_of(const std::string& text, const std::string& part)
{
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
        ++n;
    return n;
}

}   // namespace

// The marks on the box edges that carry the tick labels.
TEST(Axes3DDraws, TickMarksAreExported)
{
    Figure fig({.width = 600, .height = 500});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.line3d(kX, kY, kZ);
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    EXPECT_GE(count_of(svg, "class=\"tick-marks\""), 1u);
}

// 3D text is not clipped: a label outside the subplot's cell would print over
// the neighbouring plot, so the window drops it.
TEST(Axes3DDraws, ExportedLabelsStayInTheirCell)
{
    Figure fig({.width = 900, .height = 700});
    auto&  ax = fig.subplot3d(2, 2, 4);
    ax.line3d(kX, kY, kZ);
    ax.camera().set_elevation(5.0f).set_distance(4.4f);   // zoomed in: the box is larger
    fig.compute_layout();
    const Rect cell   = axes3d_cell_rect(ax.viewport(), fig.style(), 900.0f, 700.0f);
    const auto labels = texts_of(SvgExporter::to_string(fig));
    for (const SvgText& t : labels)
    {
        SCOPED_TRACE(t.text);
        EXPECT_GE(t.x, cell.x - 1.0f);
        EXPECT_GE(t.y, cell.y - 1.0f);
        EXPECT_LE(t.x, cell.x + cell.w + 1.0f);
        EXPECT_LE(t.y, cell.y + cell.h + 1.0f);
    }
}

// The box and the arrows are larger than the viewport: like the window, the
// export clips them to the cell.
TEST(Axes3DDraws, ExportClipsToTheCell)
{
    Figure fig({.width = 600, .height = 500});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.line3d(kX, kY, kZ);
    fig.compute_layout();
    const Rect cell = axes3d_cell_rect(ax.viewport(), fig.style(), 600.0f, 500.0f);
    ASSERT_GT(cell.w, ax.viewport().w + 10.0f);
    const std::string svg  = SvgExporter::to_string(fig);
    const std::string clip = svg.substr(svg.find("<clipPath"), 200);
    EXPECT_NEAR(std::stof(clip.substr(clip.find(" width=\"") + 8)), cell.w, 0.1f);
}

// An arrow behind a surface is covered by it, as in the window.
TEST(Axes3DDraws, ExportSortsTheArrowsWithTheSeries)
{
    Figure fig({.width = 600, .height = 500});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.surface(kGrid, kGrid, heights());
    ax.camera().set_azimuth(200.0f);   // the x arrow leaves the far side of the box
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    ASSERT_NE(svg.find("axis-arrow"), std::string::npos);
    EXPECT_LT(svg.find("axis-arrow"), svg.rfind("class=\"surface\""));
    // The head has the colour of its axis.
    const size_t head = svg.find("class=\"axis-arrow-head\" fill=\"#e64646\"");
    ASSERT_NE(head, std::string::npos);
    const std::string group = svg.substr(head, svg.find("</g>", head) - head);
    EXPECT_EQ(group.find("fill=\"#000000\""), std::string::npos) << group;
}

// A marker is painted after the segments that meet in it, as in the window.
TEST(Axes3DDraws, ExportPaintsMarkersOverTheirLine)
{
    const std::vector<float> x{-0.6f, -0.2f, 0.3f, 0.7f};
    const std::vector<float> y{0.6f, -0.3f, 0.1f, -0.6f};
    const std::vector<float> flat(4, 0.0f);
    for (const float azimuth : {20.0f, 110.0f, 200.0f, 290.0f})
    {
        SCOPED_TRACE(azimuth);
        Figure fig({.width = 600, .height = 500});
        auto&  ax = fig.subplot3d(1, 1, 1);
        ax.scatter3d(x, y, flat).size(14.0f);
        ax.line3d(x, y, flat).width(3.0f);
        ax.camera().set_azimuth(azimuth).set_elevation(35.0f);
        ax.zlim(-1.0, 1.0);
        fig.compute_layout();
        const std::string svg     = SvgExporter::to_string(fig);
        size_t            markers = 0;
        for (size_t at = svg.find("<use"); at != std::string::npos; at = svg.find("<use", at + 1))
        {
            const std::string tag = svg.substr(at, svg.find("/>", at) - at);
            const auto        end = [&](const char* axis) {
                return tag.substr(tag.find(axis) + 1,
                                  tag.find('"', tag.find(axis) + 4) - tag.find(axis));
            };
            // As the end of a segment: x1="..." y1="..." or x2="..." y2="...".
            const std::string at_x = end(" x=\"").substr(2);
            const std::string at_y = end(" y=\"").substr(2);
            ++markers;
            for (const char* k : {"1", "2"})
                EXPECT_EQ(svg.find(std::string("x") + k + "=" + at_x + " y" + k + "=" + at_y, at),
                          std::string::npos)
                    << tag;
        }
        EXPECT_EQ(markers, x.size());
    }
}

// The colour a shader is given carries the opacity, so the push constant that
// multiplies it must not hold it again: 0.5 used to be drawn as 0.25.
TEST(Axes3DDraws, OpacityIsAppliedOnce)
{
    Figure fig({.width = 1200, .height = 800});
    fig.subplot(2, 3, 1).line(kX, kY).opacity(0.5f);
    fig.subplot(2, 3, 2).scatter(kX, kY).opacity(0.5f);
    cell(fig, 3).line3d(kX, kY, kZ).opacity(0.5f);
    cell(fig, 4).surface(kGrid, kGrid, heights()).opacity(0.5f);
    cell(fig, 5).mesh(kMeshVertices, kMeshIndices).opacity(0.5f);
    cell(fig, 6)
        .shapes3d()
        .box(0, 0, 0, 1, 1, 1)
        .sphere(2, 0, 0, 0.7f)
        .shape_color({1.0f, 0.0f, 0.0f, 0.6f})
        .opacity(0.5f);
    GpuFrame           frame(fig);
    std::vector<float> alphas;
    for (const LoggedDraw& d : frame.backend.draws)
        switch (d.pipeline)
        {
            case PipelineType::Line:
            case PipelineType::Scatter:
            case PipelineType::Line3D_Transparent:
            case PipelineType::Surface3D_Transparent:
            case PipelineType::Mesh3D_Transparent:
                alphas.push_back(d.pc.color[3] * d.pc.opacity);
                break;
            default:
                break;
        }
    ASSERT_EQ(alphas.size(), 7u);
    std::sort(alphas.begin(), alphas.end());
    EXPECT_NEAR(alphas[0], 0.3f, 1e-6f);   // the sphere: its own alpha times the opacity
    for (size_t i = 1; i < alphas.size(); ++i)
        EXPECT_NEAR(alphas[i], 0.5f, 1e-6f);
}

// AxisStyle's colours, as on 2D axes.
TEST(Axes3DDraws, GridAndNamesTakeTheColoursOfTheStyle)
{
    const Color grid{1.0f, 0.0f, 0.0f, 0.8f};
    const Color name{1.0f, 0.0f, 1.0f, 1.0f};
    Figure      fig({.width = 800, .height = 600});
    auto&       ax = fig.subplot3d(1, 1, 1);
    ax.line3d(kX, kY, kZ);
    ax.xlabel("X label");
    const auto grid_colour = [&]
    {
        GpuFrame frame(fig);
        for (const LoggedDraw& d : frame.backend.draws)
            if (d.pipeline == PipelineType::GridOverlay3D)
                return Color{d.pc.color[0], d.pc.color[1], d.pc.color[2], d.pc.color[3]};
        return Color{};
    };
    const auto exported = [&](const char* colour)
    {
        const std::string svg = SvgExporter::to_string(fig);
        size_t            n   = 0;
        for (size_t at = 0; (at = svg.find(colour, at)) != std::string::npos; ++at)
            ++n;
        return n;
    };
    EXPECT_NE(grid_colour().r, 1.0f);
    EXPECT_EQ(exported("#ff0000"), 0u);
    ax.axis_style().grid_color  = grid;
    ax.axis_style().label_color = name;
    EXPECT_FLOAT_EQ(grid_colour().r, grid.r);
    EXPECT_FLOAT_EQ(grid_colour().g, grid.g);
    EXPECT_FLOAT_EQ(grid_colour().a, grid.a);
    EXPECT_EQ(exported("#ff0000"), 1u);   // one path
    EXPECT_GE(exported("#ff00ff"), 3u);   // the names
}

TEST(Axes3DDraws, EveryTypeIsFoundAndListsWhatItDraws)
{
    std::set<std::string> found;
    for (const Scene& scene : kScenes)
    {
        Figure fig({.width = 1200, .height = 800});
        scene.fill(fig);
        for (auto& axes : fig.all_axes())
            for (auto& s : axes->series())
            {
                const Series3DModule* module = find_series3d_module(*s);
                ASSERT_NE(module, nullptr);
                if (module->prepare)
                    module->prepare(*s);
                std::vector<Series3DPrimitive> draws;
                module->build(
                    SeriesView{.series = *s, .color = s->color(), .background = colors::white},
                    draws);
                const Series3DGeometry g = module->geometry(*s, {});
                for (const Series3DPrimitive& p : draws)
                {
                    using Kind = Series3DPrimitive::Kind;
                    if (p.kind == Kind::FloorLines)
                    {
                        EXPECT_FALSE(module->floor_lines(*s, {}).empty()) << module->name;
                        continue;
                    }
                    const size_t size = p.kind == Kind::Triangles ? g.triangles.size()
                                        : p.kind == Kind::Edges   ? g.edges.size()
                                                                  : g.x.size();
                    ASSERT_GT(p.count, 0u) << module->name;
                    EXPECT_LE(size_t{p.first} + p.count, size) << module->name;
                }
                if (!draws.empty())   // a line of one point draws nothing
                    found.insert(module->name);
            }
    }
    EXPECT_EQ(found.size(), 5u) << "every module has a series in the scenes";

    LineSeries line;
    EXPECT_EQ(find_series3d_module(line), nullptr);
}

TEST(Axes3DDraws, EmptiedMeshDisappears)
{
    Figure   fig({.width = 1200, .height = 800});
    auto&    mesh = cell(fig, 1).mesh(kMeshVertices, kMeshIndices);
    GpuFrame frame(fig);
    auto     drawn = [&]
    {
        uint32_t indices = 0;
        for (const LoggedDraw& d : frame.backend.draws)
            indices += d.pipeline == PipelineType::Mesh3D ? d.vertices : 0;
        return indices;
    };
    EXPECT_EQ(drawn(), kMeshIndices.size());
    mesh.set_vertices({});
    frame.draw(fig);
    EXPECT_EQ(drawn(), 0u);
    mesh.set_vertices(kMeshVertices);
    frame.draw(fig);
    EXPECT_EQ(drawn(), kMeshIndices.size());
}

// Creating a texture waits for the GPU: only when its colormap changes.
TEST(Axes3DDraws, ColormapTextureIsKept)
{
    Figure fig({.width = 1200, .height = 800});
    auto&  s = cell(fig, 1).surface(kGrid, kGrid, heights());
    s.colormap(ColormapType::Viridis).show_edges(true).contour_projection(true);
    GpuFrame frame(fig);
    auto     textures = [&]
    {
        frame.backend.uploads.clear();
        frame.draw(fig);
        return frame.backend.uploads.find("texture");
    };
    EXPECT_EQ(textures(), std::string::npos);
    s.colormap(ColormapType::Plasma);
    EXPECT_NE(textures(), std::string::npos);
    EXPECT_EQ(textures(), std::string::npos);
}

TEST(Axes3DDraws, PointWithoutAUsableSizeTakesTheSeriesSize)
{
    auto draw = [](const std::vector<float>& sizes)
    {
        Figure fig({.width = 1200, .height = 800});
        cell(fig, 1).scatter3d(kX, kY, kZ).size(7.0f).sizes(sizes);
        GpuFrame frame(fig);
        return std::pair{frame.backend.geometry_of(PipelineType::Scatter3D),
                         SvgExporter::to_string(fig)};
    };
    EXPECT_EQ(draw({4.0f, NAN, -1.0f, 8.0f, 5.0f}), draw({4.0f, 7.0f, 0.0f, 8.0f, 5.0f}));
}

// The dimmed series are those of the other legend entries while one is hovered.
TEST(Axes3DDraws, ShapesOfTheirOwnColourAreDimmedToo)
{
    Figure fig({.width = 1200, .height = 800});
    auto&  shapes = cell(fig, 1).shapes3d();
    shapes.box(0, 0, 0, 1, 1, 1).shape_color({1.0f, 0.0f, 0.0f, 1.0f}).box(2, 0, 0, 1, 1, 1);
    GpuFrame frame(fig);
    frame.renderer.set_dimmed_series({&shapes});
    frame.draw(fig);
    size_t parts = 0;
    for (const LoggedDraw& d : frame.backend.draws)
        if (d.pipeline == PipelineType::Mesh3D || d.pipeline == PipelineType::Mesh3D_Transparent)
        {
            ++parts;
            EXPECT_NEAR(d.pc.color[3], Renderer::DIMMED_SERIES_ALPHA, 1e-6f);
        }
    EXPECT_EQ(parts, 2u);
}

// The axis arrows are lit in the space of the box, the series in that of the data.
TEST(Axes3DDraws, SeriesAreLitByTheLightOfTheAxes)
{
    for (const bool headlight : {true, false})
    {
        Figure fig({.width = 1200, .height = 800});
        auto&  ax = cell(fig, 1);
        ax.surface(kGrid, kGrid, heights());
        ax.zlim(-100.0, 100.0);
        if (headlight)
            ax.light_mode(LightMode::Headlight);
        else
            ax.light_dir(0.0f, 0.0f, 0.0f);   // the default direction
        GpuFrame   frame(fig);
        const vec3 light    = shader_light_dir(ax);
        size_t     surfaces = 0;
        for (const LoggedDraw& d : frame.backend.draws)
            if (d.pipeline == PipelineType::Surface3D)
            {
                ++surfaces;
                EXPECT_NEAR(d.light[0], light.x, 1e-5) << headlight;
                EXPECT_NEAR(d.light[1], light.y, 1e-5) << headlight;
                EXPECT_NEAR(d.light[2], light.z, 1e-5) << headlight;
            }
        EXPECT_EQ(surfaces, 1u);
    }
}

// mesh3d.frag: a marker_size of 0 is the default, 32.
TEST(Axes3DDraws, MarkerSizeIsNoShininess)
{
    Figure fig({.width = 1200, .height = 800});
    auto&  mesh = cell(fig, 1).mesh(kMeshVertices, kMeshIndices);
    mesh.marker_size(12.0f);
    GpuFrame frame(fig);
    auto     shininess = [&]
    {
        for (const LoggedDraw& d : frame.backend.draws)
            if (d.pipeline == PipelineType::Mesh3D && d.pc.marker_type == 0)
                return d.pc.marker_size;
        return -1.0f;
    };
    EXPECT_EQ(shininess(), 0.0f);
    mesh.shininess(50.0f);
    frame.draw(fig);
    EXPECT_EQ(shininess(), 50.0f);
}

TEST(Axes3DDraws, GapsDoNotLoseThePlaceOfASeries)
{
    const float              gap = NAN;
    const std::vector<float> x{1.0f, gap, 3.0f};
    LineSeries3D             line(x, x, x);
    EXPECT_EQ(line.compute_centroid().x, 2.0);
    EXPECT_EQ(line.compute_centroid().z, 2.0);
    const std::vector<float> grid{0.0f, 2.0f};
    SurfaceSeries            surface(grid, grid, std::vector<float>{1.0f, gap, 1.0f, 4.0f});
    EXPECT_EQ(surface.compute_centroid().z, 2.0);
    std::vector<float> vertices = kMeshVertices;
    vertices[2]                 = gap;
    const MeshSeries mesh(vertices, kMeshIndices);
    EXPECT_TRUE(std::isfinite(mesh.compute_centroid().z));
}

TEST(Axes3DDraws, GapsDoNotUpsetTheOrderOfTriangles)
{
    // One triangle per depth, 0 to 39; every third has a NaN corner.
    std::vector<float>    vertices;
    std::vector<uint32_t> indices;
    for (uint32_t t = 0; t < 40; ++t)
        for (uint32_t k = 0; k < 3; ++k)
        {
            const float z = t % 3 == 0 && k == 0 ? NAN : static_cast<float>(t * 17 % 40);
            vertices.insert(vertices.end(), {k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f, z});
            vertices.insert(vertices.end(), {0.0f, 0.0f, 1.0f});
            indices.push_back(t * 3 + k);
        }
    TriangleSorter sorter;
    sorter.set_geometry(indices, vertices);
    const auto generated = indices;
    sorter.sort(generated,
                0,
                generated.size() / 3,
                {mat4_identity(), {0.0, 0.0, 100.0}, {0.0, 0.0, -1.0}, false},
                indices);
    float last = -1.0f;   // the eye is at z = 100: the lowest is the farthest
    for (size_t i = 0; i < indices.size(); i += 3)
    {
        if (indices[i] / 3 % 3 == 0)
            continue;
        const float z = vertices[indices[i] * 6 + 2];
        EXPECT_GT(z, last);
        last = z;
    }
}

TEST(Axes3DDraws, LargeTranslucentMeshesAreDrawnBackToFront)
{
    constexpr uint32_t    n = 368;   // n * n * 2 = 270848 triangles
    std::vector<float>    vertices;
    std::vector<uint32_t> indices;
    for (uint32_t j = 0; j <= n; ++j)
        for (uint32_t i = 0; i <= n; ++i)
        {
            const float x = static_cast<float>(i) / n;
            const float y = static_cast<float>(j) / n;
            vertices.insert(vertices.end(),
                            {x, y, std::sin(9.0f * x + 5.0f * y), 0.0f, 0.0f, 1.0f});
        }
    for (uint32_t j = 0; j < n; ++j)
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t a = j * (n + 1) + i;
            indices.insert(indices.end(), {a, a + 1, a + n + 1, a + 1, a + n + 2, a + n + 1});
        }
    Figure fig({.width = 600, .height = 500});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.mesh(vertices, indices).opacity(0.5f);

    // The largest step towards the back between two triangles in drawing order.
    const auto disorder = [&](const DrawLogBackend& backend)
    {
        const mat4 model = ax.data_to_normalized_matrix();
        const vec3 eye   = ax.camera().position;
        for (const LoggedDraw& d : backend.draws)
        {
            if (d.pipeline != PipelineType::Mesh3D_Transparent)
                continue;
            const std::vector<float> raw = backend.floats(d.indices);
            std::vector<uint32_t>    order(raw.size());
            std::memcpy(order.data(), raw.data(), raw.size() * sizeof(float));
            EXPECT_EQ(order.size(), indices.size());
            double worst = 0.0;
            double last  = std::numeric_limits<double>::infinity();
            for (size_t t = 0; t + 2 < order.size(); t += 3)
            {
                vec3 c{0.0, 0.0, 0.0};
                for (size_t k = 0; k < 3; ++k)
                {
                    const float* v = &vertices[size_t{order[t + k]} * 6];
                    c              = c + vec3{v[0], v[1], v[2]} * (1.0 / 3.0);
                }
                const vec4   w    = mat4_mul_vec4(model, {c.x, c.y, c.z, 1.0});
                const double dist = vec3_length(vec3{w.x, w.y, w.z} - eye);
                worst             = std::max(worst, dist - last);
                last              = dist;
            }
            return worst;
        }
        ADD_FAILURE() << "the mesh was not drawn";
        return 0.0;
    };
    GpuFrame frame(fig);
    EXPECT_LT(disorder(frame.backend), 1e-3);

    // Moving a little keeps the order; the next frame at rest has the exact one.
    ax.camera().set_azimuth(ax.camera().azimuth + 3.0f);
    frame.draw(fig);
    EXPECT_LT(disorder(frame.backend), 0.5);
    frame.draw(fig);
    EXPECT_LT(disorder(frame.backend), 1e-3);
}

// A plugin's shader reads the colour, the opacity or both.
TEST(Axes3DDraws, PluginSeriesGetTheirOpacity)
{
    Figure fig({.width = 1200, .height = 800});
    auto   series = std::make_unique<CustomSeries>("test_type");
    series->set_data(kX.data(), kX.size() * sizeof(float), kX.size());
    series->opacity(0.5f);
    fig.subplot(1, 1, 1).series_mut().push_back(std::move(series));

    const uint8_t      shader[4] = {};
    CustomPipelineDesc desc;
    desc.vert_spirv = desc.frag_spirv = shader;
    desc.vert_spirv_size = desc.frag_spirv_size = sizeof(shader);
    float              opacity                  = 0.0f;
    SeriesTypeRegistry types;
    types.register_type(
        "test_type",
        desc,
        [](Backend&, const void*, void*&, size_t) { return 0; },
        [&](Backend&, PipelineHandle, const void*, const float*, const SeriesPushConstants& pc)
        {
            opacity = pc.opacity;
            return 0;
        },
        {});
    GpuFrame frame(fig);
    frame.renderer.set_series_type_registry(&types);
    frame.draw(fig);
    EXPECT_FLOAT_EQ(opacity, 0.5f);
    frame.renderer.set_series_type_registry(nullptr);
}

// The numbers of every element of class `cls` drawn in `svg`: the coordinates of
// its paths, lines or markers.
struct SvgPart
{
    std::string        text;
    std::vector<float> xy;
};

std::vector<SvgPart> parts_of(const std::string& svg, const std::string& cls)
{
    std::vector<SvgPart> out;
    for (size_t at = 0; (at = svg.find("<g class=\"" + cls + "\"", at)) != std::string::npos; ++at)
    {
        const size_t end = svg.find("</g>", at);
        for (size_t e = svg.find('>', at); (e = svg.find('<', e + 1)) < end;)
        {
            SvgPart part{svg.substr(e, svg.find('>', e) - e), {}};
            for (const char* key :
                 {" d=\"M", " x1=\"", " y1=\"", " x2=\"", " y2=\"", " x=\"", " y=\""})
            {
                const size_t k = part.text.find(key);
                if (k == std::string::npos)
                    continue;
                std::string v = part.text.substr(k + std::string(key).size());
                v             = v.substr(0, v.find_first_of("Z\""));
                std::replace(v.begin(), v.end(), 'L', ' ');
                std::istringstream in(v);
                for (float f = 0.0f; in >> f;)
                    part.xy.push_back(f);
            }
            out.push_back(std::move(part));
        }
    }
    return out;
}

bool has_corner(const SvgPart& part, const Axes3DView::ScreenPoint& p)
{
    for (size_t i = 0; i + 1 < part.xy.size(); i += 2)
        if (std::abs(part.xy[i] - p.x) < 0.1f && std::abs(part.xy[i + 1] - p.y) < 0.1f)
            return true;
    return false;
}

// A grid cell is two triangles.  Split along the other diagonal, the surface has
// other folds.
TEST(Axes3DDraws, ExportFoldsASurfaceLikeTheWindow)
{
    Figure                   fig({.width = 600, .height = 500});
    auto&                    ax = fig.subplot3d(1, 1, 1);
    const std::vector<float> grid{0.0f, 1.0f};
    ax.surface(grid, grid, std::vector<float>{0.0f, 1.0f, 0.0f, 0.0f});
    fig.compute_layout();
    const Axes3DView view  = axes3d_view(ax);
    const auto       parts = parts_of(SvgExporter::to_string(fig), "surface");
    ASSERT_EQ(parts.size(), 2u);
    for (const SvgPart& triangle : parts)
    {
        EXPECT_TRUE(has_corner(triangle, *view.project({1.0, 0.0, 1.0}))) << triangle.text;
        EXPECT_TRUE(has_corner(triangle, *view.project({0.0, 1.0, 0.0}))) << triangle.text;
    }
}

TEST(Axes3DDraws, ExportLightsAWireframeSurfaceLikeTheWindow)
{
    auto first_line = [](bool lit)
    {
        Figure fig({.width = 600, .height = 500});
        auto&  ax = fig.subplot3d(1, 1, 1);
        ax.surface(kGrid, kGrid, heights()).wireframe(true).color(Color{0.8f, 0.4f, 0.2f});
        ax.light_dir(0.0f, 0.0f, -1.0f);   // from below: the upper side is in the shade
        ax.lighting_enabled(lit);
        fig.compute_layout();
        const auto parts = parts_of(SvgExporter::to_string(fig), "surface-wire");
        return parts.empty() ? std::string{} : parts.front().text;
    };
    EXPECT_FALSE(first_line(true).empty());
    EXPECT_NE(first_line(true), first_line(false));   // the same line in another colour
}

TEST(Axes3DDraws, ExportKeepsTheAlphaOfAColormap)
{
    Figure      fig({.width = 1200, .height = 500});
    const Color stops[] = {{0.0f, 0.0f, 1.0f, 0.2f}, {1.0f, 0.0f, 0.0f, 0.2f}};
    const auto  faint   = Colormap::from_colors(stops);
    fig.subplot3d(1, 2, 1).surface(kGrid, kGrid, heights()).colormap(faint);
    fig.subplot3d(1, 2, 2).scatter3d(kX, kY, kZ).color_values(kZ).colormap(faint);
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    for (const char* cls : {"surface", "scatter3d"})
    {
        const auto parts = parts_of(svg, cls);
        ASSERT_FALSE(parts.empty()) << cls;
        for (const SvgPart& part : parts)
            EXPECT_NE(part.text.find("fill-opacity=\"0.2\""), std::string::npos) << part.text;
    }
}

// What the axes limits leave out is not drawn, and what they cut is cut there.
TEST(Axes3DDraws, ExportClipsSeriesToTheLimits)
{
    Figure fig({.width = 600, .height = 500});
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.line3d(std::vector<float>{0.0f, 0.0f},
              std::vector<float>{0.0f, 0.0f},
              std::vector<float>{-3.0f, 3.0f});
    ax.scatter3d(std::vector<float>{0.5f, 0.5f},
                 std::vector<float>{0.5f, 0.5f},
                 std::vector<float>{0.5f, 3.0f});
    const std::vector<float>    triangle{0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 2, 0, 0, 1};
    const std::vector<uint32_t> indices{0, 1, 2};
    ax.mesh(triangle, indices);
    ax.surface(kGrid, kGrid, heights()).contour_projection(true).opacity(0.5f);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);
    ax.zlim(-1.0, 1.0);
    fig.compute_layout();
    const Axes3DView  view = axes3d_view(ax);
    const std::string svg  = SvgExporter::to_string(fig);

    const auto line = parts_of(svg, "line3d");
    ASSERT_FALSE(line.empty());
    const auto low  = *view.project({0.0, 0.0, -1.0});
    const auto high = *view.project({0.0, 0.0, 1.0});
    const auto ends = [&](const Axes3DView::ScreenPoint& p)
    { return std::ranges::any_of(line, [&](const SvgPart& part) { return has_corner(part, p); }); };
    EXPECT_TRUE(ends(low));
    EXPECT_TRUE(ends(high));
    for (const SvgPart& part : line)
        for (size_t i = 1; i < part.xy.size(); i += 2)
        {
            EXPECT_GE(part.xy[i], std::min(low.y, high.y) - 0.1f) << part.text;
            EXPECT_LE(part.xy[i], std::max(low.y, high.y) + 0.1f) << part.text;
        }

    EXPECT_EQ(parts_of(svg, "scatter3d").size(), 1u);

    const auto mesh = parts_of(svg, "mesh");
    ASSERT_EQ(mesh.size(), 2u);   // the triangle without its tip has four corners
    size_t cut = 0;
    for (const SvgPart& part : mesh)
        cut += has_corner(part, *view.project({0.5, 0.0, 1.0})) ? 1 : 0;
    EXPECT_GE(cut, 1u);

    // Contours lie on the floor: inside its outline.
    std::vector<Axes3DView::ScreenPoint> floor;
    for (const vec3& p : {vec3{0, 0, -1}, vec3{1, 0, -1}, vec3{1, 1, -1}, vec3{0, 1, -1}})
        floor.push_back(*view.project(p));
    const auto contours = parts_of(svg, "surface-contours");
    ASSERT_FALSE(contours.empty());
    const auto [lo, hi] =
        std::minmax_element(floor.begin(),
                            floor.end(),
                            [](const auto& a, const auto& b) { return a.x < b.x; });
    for (const SvgPart& part : contours)
        for (size_t i = 0; i < part.xy.size(); i += 2)
        {
            EXPECT_GE(part.xy[i], lo->x - 0.5f) << part.text;
            EXPECT_LE(part.xy[i], hi->x + 0.5f) << part.text;
        }
}

// An axis arrow that starts at the front corner ends inside the plot, with room
// for its name.
TEST(Axes3DDraws, ArrowsAtTheFrontCornerKeepTheirNames)
{
    for (const auto& [w, h, azimuth, elevation] : {std::tuple{1600u, 1000u, 45.0f, 30.0f},
                                                   {1600u, 1000u, 135.0f, 35.0f},
                                                   {1600u, 1000u, 315.0f, 35.0f},
                                                   {1200u, 500u, 135.0f, 35.0f},
                                                   {640u, 480u, 135.0f, 35.0f},
                                                   {500u, 800u, 135.0f, 35.0f}})
    {
        SCOPED_TRACE(std::to_string(w) + "x" + std::to_string(h) + " " + std::to_string(azimuth));
        Figure fig({.width = w, .height = h});
        auto&  ax = fig.subplot3d(1, 1, 1);
        ax.line3d(kX, kY, kZ);
        ax.camera().set_azimuth(azimuth).set_elevation(elevation);
        fig.compute_layout();
        std::string names;
        for (const SvgText& t : texts_of(SvgExporter::to_string(fig)))
            if (t.text == "X" || t.text == "Y" || t.text == "Z")
                names += t.text;
        std::sort(names.begin(), names.end());
        EXPECT_EQ(names, "XYZ");
    }
}

namespace
{
// Labels with the text sizes of a 13 px font, about.
Axes3DLabels labels_of(const Figure& fig, const Axes3D& ax, const Axes3DView& view)
{
    const auto size = [](const std::string& t)
    { return TextSize{7.0f * static_cast<float>(t.size()), 13.0f}; };
    const Rect cell = axes3d_cell_rect(ax.viewport(),
                                       fig.style(),
                                       static_cast<float>(fig.width()),
                                       static_cast<float>(fig.height()));
    return axes3d_labels(ax,
                         view,
                         axes3d_ticks(ax),
                         cell,
                         {size, size, [&](const std::string& t, LabelFont) { return size(t); }});
}
}   // namespace

// The numbers of x run from 0 to 1, those of y from 100 to 300: a name beside
// the wrong ones is read as the other axis.
TEST(Axes3DDraws, NamesOfTheAxesAreBesideTheirOwnNumbers)
{
    for (const float azimuth : {45.0f, 130.0f, 200.0f, 300.0f})
        for (const float elevation : {15.0f, 30.0f, 60.0f})
        {
            SCOPED_TRACE(std::to_string(azimuth) + "/" + std::to_string(elevation));
            Figure fig({.width = 900, .height = 700});
            auto&  ax = fig.subplot3d(1, 1, 1);
            ax.xlim(0.0, 1.0);
            ax.ylim(100.0, 300.0);
            ax.zlim(1000.0, 2000.0);
            ax.xlabel("lon");
            ax.ylabel("lat");
            ax.camera().set_azimuth(azimuth).set_elevation(elevation);
            fig.compute_layout();
            const Axes3DView   view = axes3d_view(ax);
            const Axes3DLabels text = labels_of(fig, ax, view);
            for (const char* name : {"lon", "lat"})
            {
                const auto label = std::ranges::find(text.arrows, name, &PlacedText::text);
                ASSERT_NE(label, text.arrows.end()) << name;
                std::map<int, float> nearest;   // by axis: 0 (lon), 1 (lat), 2
                for (const PlacedText3D& t : text.ticks)
                {
                    const double value = std::stod(t.text);
                    const int    axis  = value <= 1.0 ? 0 : value <= 300.0 ? 1 : 2;
                    const float  d     = std::hypot(t.x - label->x, t.y - label->y);
                    nearest.try_emplace(axis, d);
                    nearest[axis] = std::min(nearest[axis], d);
                }
                const bool lon = label->text == "lon";
                EXPECT_LT(nearest[lon ? 0 : 1], nearest[lon ? 1 : 0]) << name;
            }
        }
}

// No text under an arrow, and the vertical arrow goes on from an edge that is drawn.
TEST(Axes3DDraws, ArrowsLeaveTheLabelsFree)
{
    for (const float azimuth : {20.0f, 45.0f, 135.0f, 215.0f, 300.0f})
        for (const float elevation : {-25.0f, 10.0f, 30.0f, 70.0f})
        {
            SCOPED_TRACE(std::to_string(azimuth) + "/" + std::to_string(elevation));
            Figure fig({.width = 900, .height = 700});
            auto&  ax = fig.subplot3d(1, 1, 1);
            ax.xlim(0.0, 1.0);
            ax.ylim(100.0, 300.0);
            ax.zlim(1000.0, 2000.0);
            ax.xlabel("longitude");
            ax.ylabel("latitude");
            ax.camera().set_azimuth(azimuth).set_elevation(elevation);
            fig.compute_layout();
            const Axes3DView   view = axes3d_view(ax);
            const Axes3DLabels text = labels_of(fig, ax, view);
            const Rect         cell = axes3d_cell_rect(ax.viewport(), fig.style(), 900.0f, 700.0f);
            const auto         arrows = axis_arrows(ax, view, cell);

            std::vector<PlacedText3D> all(text.ticks.begin(), text.ticks.end());
            all.insert(all.end(), text.arrows.begin(), text.arrows.end());
            for (const AxisArrow& arrow : arrows)
            {
                const auto from = view.project(arrow.line.from);
                const auto to   = view.project(arrow.line.to);
                ASSERT_TRUE(from && to);
                for (const PlacedText3D& t : all)
                {
                    const float w  = 7.0f * static_cast<float>(t.text.size());
                    const float x0 = t.halign == HAlign::Right    ? t.x - w
                                     : t.halign == HAlign::Center ? t.x - w * 0.5f
                                                                  : t.x;
                    const float y0 = t.valign == VAlign::Middle ? t.y - 6.5f : t.y;
                    for (int i = 0; i <= 50; ++i)
                    {
                        const float k = static_cast<float>(i) / 50.0f;
                        const float x = from->x + (to->x - from->x) * k;
                        const float y = from->y + (to->y - from->y) * k;
                        EXPECT_FALSE(x > x0 && x < x0 + w && y > y0 && y < y0 + 13.0f) << t.text;
                    }
                }
            }

            const auto edges = box_lines(ax, view);
            const vec3 base  = arrows[2].line.from;
            EXPECT_TRUE(std::ranges::any_of(edges,
                                            [&](const Line3D& e)
                                            {
                                                return e.from.x == base.x && e.to.x == base.x
                                                       && e.from.y == base.y && e.to.y == base.y
                                                       && e.to.z == base.z;
                                            }));
        }
}

// "-10, -5, 0, 2.5, 5": where the labels do not fit, every second one goes, not
// the ones that happen to be in the way.
TEST(Axes3DDraws, TickLabelsHaveAnEvenStep)
{
    bool thinned = false;
    for (const float azimuth : {20.0f, 45.0f, 70.0f, 135.0f, 200.0f, 290.0f})
        for (const float elevation : {8.0f, 20.0f, 45.0f})
            for (const float text_scale : {1.0f, 2.0f})
            {
                SCOPED_TRACE(std::to_string(azimuth) + "/" + std::to_string(elevation) + " "
                             + std::to_string(text_scale));
                Figure fig({.width = 640, .height = 480});
                auto&  ax = fig.subplot3d(1, 1, 1);
                ax.xlim(-10.0, 5.0);
                ax.ylim(100.0, 112.0);
                ax.zlim(1000.0, 1010.0);
                ax.camera().set_azimuth(azimuth).set_elevation(elevation);
                fig.compute_layout();
                ax.set_text_scale(text_scale);
                std::map<int, std::vector<double>> shown;
                for (const PlacedText3D& t : labels_of(fig, ax, axes3d_view(ax)).ticks)
                {
                    const double value = std::stod(t.text);
                    shown[value < 50.0 ? 0 : value < 500.0 ? 1 : 2].push_back(value);
                }
                const Axes3DTicks all = axes3d_ticks(ax);
                for (const auto& [axis, values] : shown)
                {
                    thinned =
                        thinned || values.size() < all[static_cast<size_t>(axis)].labels.size() - 1;
                    for (size_t i = 2; i < values.size(); ++i)
                        EXPECT_NEAR(values[i] - values[i - 1], values[1] - values[0], 1e-9)
                            << values[i];
                }
            }
    EXPECT_TRUE(thinned);
}

// Zoomed in until no edge of the box is in sight: every axis still has numbers,
// each on its grid line, and its name.
TEST(Axes3DDraws, NumbersAreShownHoweverFarTheViewIsZoomedIn)
{
    for (const float azimuth : {45.0f, 130.0f, 300.0f})
        for (const float zoom : {3.0f, 5.0f, 8.0f})
        {
            SCOPED_TRACE(std::to_string(azimuth) + " x" + std::to_string(zoom));
            Figure fig({.width = 900, .height = 700});
            auto&  ax = fig.subplot3d(1, 1, 1);
            ax.xlim(0.0, 1.0);
            ax.ylim(100.0, 300.0);
            ax.zlim(1000.0, 2000.0);
            ax.xlabel("lon");
            ax.ylabel("lat");
            ax.zlabel("alt");
            ax.camera().set_azimuth(azimuth).set_elevation(30.0f);
            ax.camera().set_distance(ax.camera().distance / zoom);
            fig.compute_layout();
            const Axes3DView   view  = axes3d_view(ax);
            const Axes3DLabels text  = labels_of(fig, ax, view);
            const auto         lines = grid_lines(ax, view, axes3d_ticks(ax));
            std::set<int>      shown;
            for (const auto& t : text.ticks)
            {
                const double value = std::stod(t.text);
                const int    axis  = value <= 1.0 ? 0 : value <= 300.0 ? 1 : 2;
                shown.insert(axis);
                if (!t.color)   // at the edge
                    continue;
                float nearest = 1e9f;
                for (const Line3D& l : lines)
                {
                    const double at[3]  = {l.from.x, l.from.y, l.from.z};
                    const double end[3] = {l.to.x, l.to.y, l.to.z};
                    if (at[axis] != end[axis] || std::abs(at[axis] - value) > 1e-6 * value)
                        continue;
                    for (int i = 0; i <= 4000; ++i)
                        if (const auto p = view.project(l.from + (l.to - l.from) * (i / 4000.0)))
                            nearest = std::min(nearest, std::hypot(p->x - t.x, p->y - t.y));
                }
                EXPECT_LT(nearest, 14.0f) << t.text;   // a line of text at most
            }
            EXPECT_EQ(shown.size(), 3u);
            for (const char* name : {"lon", "lat", "alt"})
                EXPECT_NE(std::ranges::find(text.arrows, name, &PlacedText::text),
                          text.arrows.end())
                    << name;
        }
}

// Tick labels are placed first; an arrow label gives way to them, not they to it.
TEST(Axes3DDraws, ExportKeepsTheTickLabelsOfTheWindow)
{
    for (const float azimuth : {20.0f, 45.0f, 110.0f, 200.0f, 290.0f})
        for (const float elevation : {8.0f, 30.0f, 70.0f})
        {
            SCOPED_TRACE(std::to_string(azimuth) + "/" + std::to_string(elevation));
            Figure fig({.width = 420, .height = 360});
            auto&  ax = fig.subplot3d(1, 1, 1);
            ax.line3d(kX, kY, kZ);
            ax.camera().set_azimuth(azimuth).set_elevation(elevation);
            fig.compute_layout();

            Figure named({.width = 420, .height = 360});
            auto&  other = named.subplot3d(1, 1, 1);
            other.line3d(kX, kY, kZ);
            other.xlabel("the wide label of an axis");
            other.camera().set_azimuth(azimuth).set_elevation(elevation);
            named.compute_layout();

            auto ticks = [](const Figure& f)
            {
                std::string all;
                for (const SvgText& t : texts_of(SvgExporter::to_string(f)))
                    if (t.text.find_first_not_of("0123456789.-") == std::string::npos)
                        all += t.text + " ";
                return all;
            };
            EXPECT_EQ(ticks(named), ticks(fig));
        }
}

// Dashes, markers and lone samples are in the export too.
TEST(Axes3DDraws, ExportKeepsTheStyleOfALine)
{
    const float  gap = std::numeric_limits<float>::quiet_NaN();
    const size_t n   = 2000;
    Figure       fig({.width = 600, .height = 500});
    auto&        ax = fig.subplot3d(1, 1, 1);
    // Straight, of many samples.
    std::vector<float> t(n);
    for (size_t i = 0; i < n; ++i)
        t[i] = static_cast<float>(i) / (n - 1);
    const std::vector<float> zero(n, 0.0f);
    auto& line = ax.line3d(t, zero, zero).width(3.0f).line_style(LineStyle::Dashed);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);
    ax.zlim(0.0, 1.0);
    fig.compute_layout();
    const Axes3DView view = axes3d_view(ax);
    const auto       a    = *view.project({0.0, 0.0, 0.0});
    const auto       b    = *view.project({1.0, 0.0, 0.0});
    const double     len  = std::hypot(b.x - a.x, b.y - a.y);
    // How much of the line is drawn: dashes of 24 px, of which 3 are its round ends,
    // and gaps of 12.
    const auto drawn = [&]
    {
        double sum = 0.0;
        for (const SvgPart& p : parts_of(SvgExporter::to_string(fig), "line3d"))
            sum += std::hypot(p.xy.at(2) - p.xy.at(0), p.xy.at(3) - p.xy.at(1));
        return sum;
    };
    EXPECT_NEAR(drawn(), len * 21.0 / 36.0, 24.0);
    line.line_style(LineStyle::Solid);
    EXPECT_NEAR(drawn(), len, 3.0);
    line.line_style(LineStyle::None);
    EXPECT_EQ(drawn(), 0.0);
    line.marker_style(MarkerStyle::FilledCircle);
    EXPECT_EQ(count_of(SvgExporter::to_string(fig), "<use"), n);

    ax.clear_series();
    const std::vector<float> lone{0.2f, gap, 0.5f, gap, 0.8f};
    ax.line3d(lone, lone, lone);
    EXPECT_EQ(parts_of(SvgExporter::to_string(fig), "line3d").size(), 3u);
}

TEST(Axes3DDraws, HiddenAxesLeaveOnlyTheTitleAndTheData)
{
    constexpr const char* PARTS[] = {"class=\"grid\"",
                                     "class=\"box\"",
                                     "class=\"tick-marks\"",
                                     "class=\"axis-arrow\"",
                                     "depth (m)"};

    Figure fig({.width = 1200, .height = 800});
    auto&  ax = cell(fig, 1);
    ax.surface(kGrid, kGrid, heights());
    ax.title("sea bed");
    ax.zlabel("depth (m)");
    // The draws around the series, and the text.
    auto decoration = [](const GpuFrame& frame)
    {
        std::pair<size_t, size_t> n{};
        for (const LoggedDraw& d : frame.backend.draws)
        {
            n.first += d.pipeline == PipelineType::Grid3D
                       || d.pipeline == PipelineType::GridOverlay3D
                       || d.pipeline == PipelineType::Arrow3D;
            n.second += d.pipeline == PipelineType::Text || d.pipeline == PipelineType::TextDepth
                            ? d.vertices
                            : 0;
        }
        return n;
    };
    GpuFrame   frame(fig);
    const auto shown     = decoration(frame);
    const auto shown_svg = SvgExporter::to_string(fig);
    ASSERT_GT(shown.first, 0u);
    for (const char* part : PARTS)
        ASSERT_NE(shown_svg.find(part), std::string::npos) << part;

    ax.show_axes(false);
    frame.draw(fig);
    const auto hidden     = decoration(frame);
    const auto hidden_svg = SvgExporter::to_string(fig);
    EXPECT_EQ(hidden.first, 0u);
    EXPECT_GT(hidden.second, 0u) << "the title";
    EXPECT_LT(hidden.second, shown.second);
    for (const char* part : PARTS)
        EXPECT_EQ(hidden_svg.find(part), std::string::npos) << part;
    EXPECT_NE(hidden_svg.find("sea bed"), std::string::npos);
    EXPECT_NE(frame.backend.geometry_of(PipelineType::Surface3D), "");

    ax.title("");
    frame.draw(fig);
    EXPECT_EQ(decoration(frame).second, 0u) << "a tick or arrow label is left";

    // Shown again, although the view did not move since.
    ax.title("sea bed");
    ax.show_axes(true);
    frame.draw(fig);
    EXPECT_EQ(decoration(frame), shown);
}
