// What is drawn around the data (grid, ticks, tick labels, titles, legend,
// colorbar) on the GPU path, through a logging backend, and in SVG / PDF.
//
// With SPECTRA_DECORATION_DUMP=<dir> every scene's draws (with their vertices),
// SVG and PDF are written there, to compare two builds file by file.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>

#include "core/legend_layout.hpp"
#include "draw/legend.hpp"
#include "render/renderer.hpp"
#include "ui/theme/theme.hpp"

#include "support/draw_log_backend.hpp"

using namespace spectra;
using spectra::test::DrawLogBackend;
using spectra::test::LoggedDraw;

namespace
{

const std::vector<float> kX = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
const std::vector<float> kY = {2.0f, 4.0f, 3.0f, 5.0f, 1.0f};

const std::string LONG_TEXT =
    "A label that is far too long to fit the small plot area it belongs to in this figure";

std::vector<float> cells(size_t n)
{
    std::vector<float> z(n);
    for (size_t i = 0; i < n; ++i)
        z[i] = std::sin(static_cast<float>(i));
    return z;
}

void name_axes(Axes& ax, const std::string& title)
{
    ax.title(title);
    ax.xlabel("time (s)");
    ax.ylabel("speed (m/s)");
}

// Major and minor lines, both tick directions, borders, custom styles.
void grids(Figure& fig)
{
    auto& plain = fig.subplot(2, 3, 1);
    plain.line(kX, kY);
    name_axes(plain, "plain");
    auto& minor = fig.subplot(2, 3, 2);
    minor.line(kX, kY);
    minor.minor_grid(true);
    minor.minor_ticks(true);
    minor.tick_direction(TickDirection::In);
    minor.xlim(0.13, 6.21);
    auto& open = fig.subplot(2, 3, 3);
    open.line(kX, kY);
    open.despine();
    open.grid(false);
    open.minor_ticks(true);
    auto& styled = fig.subplot(2, 3, 4);
    styled.line(kX, kY);
    name_axes(styled, "styled");
    auto& st       = styled.axis_style();
    st.tick_color  = Color{0.9f, 0.3f, 0.2f, 1.0f};
    st.label_color = Color{0.2f, 0.6f, 0.9f, 1.0f};
    st.grid_color  = Color{0.4f, 0.8f, 0.4f, 0.5f};
    st.tick_length = 9.0f;
    st.label_size  = 20.0f;
    st.title_size  = 11.0f;
    st.tick_size   = 9.0f;
    st.grid_width  = 3.0f;
    auto& bare     = fig.subplot(2, 3, 5);
    bare.line(kX, kY);
    bare.show_border(false);
    bare.axis_style().tick_length = 0.0f;
    auto& manual                  = fig.subplot(2, 3, 6);
    manual.line(kX, kY);
    manual.xticks({0.0, 2.0, 2.1, 4.0, 40.0}, {"before", "two", "hidden by two", "four", "far"});
    manual.yticks({1.0, 1.05, 5.0});
}

void scales(Figure& fig)
{
    auto& logs = fig.subplot(2, 2, 1);
    logs.line(kX, std::vector<float>{0.01f, 0.4f, 3.0f, 80.0f, 900.0f});
    logs.yscale(ScaleType::Log10);
    logs.minor_grid(true);
    logs.minor_ticks(true);
    auto& log2 = fig.subplot(2, 2, 2);
    log2.line(std::vector<float>{1.0f, 3.0f, 9.0f, 40.0f, 200.0f}, kY);
    log2.xscale(ScaleType::Log2);
    log2.minor_grid(true);
    // The offset labels share their rows with the x label and the title.
    auto& tiny = fig.subplot(2, 2, 3);
    tiny.line(std::vector<float>{1e-6f, 2e-6f, 3e-6f, 4e-6f, 5e-6f},
              std::vector<float>{2e7f, 4e7f, 3e7f, 5e7f, 1e7f});
    name_axes(tiny, LONG_TEXT);
    tiny.xlabel(LONG_TEXT);
    auto& twin = fig.subplot(2, 2, 4);
    twin.line(kX, kY).label("left");
    twin.despine();
    name_axes(twin, "two scales");
    auto& right = twin.twinx();
    right.line(kX, std::vector<float>{200.0f, 100.0f, 400.0f, 300.0f, 500.0f}).label("right");
    right.ylabel("rpm");
    right.minor_ticks(true);
}

void shared_grid(Figure& fig)
{
    for (int i = 1; i <= 6; ++i)
    {
        auto& ax = fig.subplot(2, 3, i);
        ax.line(kX, kY);
        name_axes(ax, LONG_TEXT);
        ax.ylabel(LONG_TEXT);
    }
    fig.share_x(ShareAxes::Col);
    fig.share_y(ShareAxes::Row);
    fig.suptitle("Shared axes");
}

void texts(Figure& fig)
{
    auto& notes = fig.subplot(1, 3, 1);
    notes.line(kX, kY);
    notes.text(2.0f, 3.0f, "note").font_size(20.0f);
    notes.annotate("peak", 4.0f, 5.0f, 2.0f, 2.0f);
    auto& shapes = fig.subplot(1, 3, 2);
    shapes.shapes().rect(1.0f, 1.0f, 2.0f, 1.0f).text(2.0f, 1.5f, "box");
    auto& image = fig.subplot(1, 3, 3);
    image.imshow(cells(6), 3, 2).show_values(true, 2);
}

// Every kind of legend swatch.
void legend_types(Figure& fig)
{
    auto& lines = fig.subplot(2, 2, 1);
    lines.plot(kX, kY, "r--").label("dashed");
    lines.plot(kX, kY, "go-").label("line and marker").width(6.0f);
    lines.plot(kX, kY, "s").label("marker");
    lines.line(kX, kY).label("hidden").visible(false);
    lines.line(kX, kY).label("faint").opacity(0.3f);
    lines.chunked_line().set_data(kX, kY).width(3.0f).label("chunked");
    auto& points = fig.subplot(2, 2, 2);
    points.scatter(kX, kY).label("scatter");
    points.scatter(kX, kY).label("star").marker_style(MarkerStyle::Star);
    points.stem(kX, kY).label("stem");
    auto& fills = fig.subplot(2, 2, 3);
    fills.bar(kX, kY).label("bar");
    fills.band(kX, kY, std::vector<float>(5, 0.0f)).label("band");
    fills.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f).label("shape");
    fills.line(kX, kY).label("black").color(colors::black);
    auto& solid = fig.subplot3d(2, 2, 4);
    solid.line3d(kX, kY, kX).label("line 3D");
    solid.scatter3d(kX, kY, kX).label("scatter 3D");
    solid.title("solid");
}

void crowded_legend(Figure& fig)
{
    fig.legend().position = LegendPosition::TopRight;
    for (int i = 1; i <= 2; ++i)
    {
        auto& ax = fig.subplot(1, 2, i);
        for (int k = 0; k < (i == 1 ? 40 : 3); ++k)
            ax.line(kX, kY).label(k == 1 ? LONG_TEXT : "series " + std::to_string(k));
    }
}

void outside_legend(Figure& fig)
{
    crowded_legend(fig);
    auto& cfg        = fig.legend();
    cfg.position     = LegendPosition::OutsideRight;
    cfg.font_size    = 17.0f;
    cfg.bg_color     = Color{0.95f, 0.9f, 0.6f, 1.0f};
    cfg.border_color = Color{0.8f, 0.1f, 0.1f, 1.0f};
    cfg.padding      = 12.0f;
}

void colorbars(Figure& fig)
{
    auto& image = fig.subplot(1, 3, 1);
    image.imshow(cells(12), 4, 3).colormap_range(-0.8f, 0.9f);
    image.show_colorbar(true);
    image.set_colorbar_label("Temperature (K)");
    auto& banded = fig.subplot(1, 3, 2);
    banded.imshow(cells(12), 4, 3).levels({-1.0f, -0.3f, 0.3f, 1.0f});
    banded.show_colorbar(true);
    auto&                    solid = fig.subplot3d(1, 3, 3);
    const std::vector<float> xy    = {0.0f, 1.0f, 2.0f};
    solid.surface(xy, xy, cells(9)).colormap(ColormapType::Viridis);
    solid.show_colorbar(true);
    solid.set_colorbar_label("Height");
}

struct Scene
{
    const char* name;
    void (*fill)(Figure&);
    float text_scale = 1.0f;   // the UI's, on screen only
};

const Scene kScenes[] = {
    {"grids", grids},
    {"grids_scaled", grids, 1.5f},
    {"scales_scaled", scales, 1.5f},
    {"scales", scales},
    {"shared", shared_grid},
    {"texts", texts},
    {"legend_types", legend_types},
    {"legend_crowded", crowded_legend},
    {"legend_outside", outside_legend},
    {"colorbars", colorbars},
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
        for (const auto& axes : fig.axes())
            if (axes)
                axes->set_text_scale(text_scale);
        renderer.render_figure_content(fig);
        renderer.render_text(static_cast<float>(fig.width()), static_cast<float>(fig.height()));
        EXPECT_EQ(backend.dead_handles, 0u) << "a draw used a destroyed buffer or texture";
    }
};

void write_file(const std::string& name, const std::string& data)
{
    const char* dir = std::getenv("SPECTRA_DECORATION_DUMP");
    if (!dir || !*dir)
        return;
    std::filesystem::create_directories(dir);
    std::ofstream(std::filesystem::path(dir) / name, std::ios::binary) << data;
}

}   // namespace

TEST(FigureDecoration, EverySceneDrawsAndExports)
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
            EXPECT_NE(frame.backend.geometry_of(PipelineType::Grid), "");
            EXPECT_NE(frame.backend.geometry_of(PipelineType::Text), "");
            write_file(name + ".draws", frame.backend.full_log());

            const std::string svg = SvgExporter::to_string(fig);
            EXPECT_NE(svg.find("tick-labels"), std::string::npos);
            write_file(name + ".svg", svg);
            write_file(name + ".pdf", PdfExporter::to_string(fig));
        }
}

namespace
{

size_t count_of(const std::vector<LoggedDraw>& draws, PipelineType type)
{
    return static_cast<size_t>(std::count_if(draws.begin(),
                                             draws.end(),
                                             [&](const auto& d) { return d.pipeline == type; }));
}

}   // namespace

// A twin shares its x axis: minor ticks on it are for its own y axis only.
// Panning by fractions of a pixel moves ticks and their labels by whole pixels
// and together, so that a label looks the same all the time and does not shiver
// against its tick.
TEST(FigureDecoration, TicksAndLabelsMoveByWholePixelsWhenPanned)
{
    Figure                   fig({.width = 640, .height = 480});
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> x{0.0f, 10.0f};
    const std::vector<float> y{0.0f, 10.0f};
    ax.line(x, y);
    fig.legend().visible = false;

    // The numbers of a log, `per` of them to a vertex.
    const auto numbers = [](const std::string& log, int per)
    {
        std::string s = log;
        std::replace(s.begin(), s.end(), ',', ' ');
        std::istringstream                 in(s);
        std::vector<std::array<double, 2>> out;
        std::string                        word;
        for (int i = 0; in >> word; ++i)
        {
            if (i % per == 0)
                out.push_back({std::stod(word), 0.0});
            else if (i % per == 1)
                out.back()[1] = std::stod(word);
        }
        return out;
    };
    const auto whole = [](double v) { return std::abs(v - std::round(v)) < 0.02; };

    ax.xlim(0.5, 9.5);
    ax.ylim(0.5, 9.5);
    GpuFrame                           frame(fig);
    std::vector<std::array<double, 2>> first;
    double                             moved = 0.0;
    for (int step = 0; step <= 12; ++step)
    {
        SCOPED_TRACE(step);
        const double pan = 0.0045 * step;   // about a quarter of a pixel
        ax.xlim(0.5 + pan, 9.5 + pan);
        ax.ylim(0.5 + pan, 9.5 + pan);
        frame.draw(fig);
        const auto labels = numbers(frame.backend.geometry_of(PipelineType::Text), 5);
        const auto lines  = numbers(frame.backend.geometry_of(PipelineType::Grid), 2);
        ASSERT_FALSE(labels.empty());
        ASSERT_FALSE(lines.empty());
        for (size_t i = 0; i + 1 < lines.size(); i += 2)
        {
            const bool upright = lines[i][0] == lines[i + 1][0];
            EXPECT_TRUE(whole(lines[i][upright ? 0 : 1] - 0.5)) << "line " << i / 2;
        }
        if (first.empty())
            first = labels;
        ASSERT_EQ(labels.size(), first.size());
        for (size_t i = 0; i < labels.size(); ++i)
            for (const int axis : {0, 1})
            {
                const double d = labels[i][axis] - first[i][axis];
                EXPECT_TRUE(whole(d)) << "corner " << i << " moved " << d;
                moved = std::max(moved, std::abs(d));
            }
    }
    EXPECT_GE(moved, 2.0);
}

TEST(FigureDecoration, TwinMinorTicksAddNothingToTheSharedXAxis)
{
    auto marks_between_the_edges = [](bool twin_minor_ticks)
    {
        Figure fig({.width = 600, .height = 400});
        auto&  ax = fig.subplot(1, 1, 1);
        ax.grid(false);
        ax.show_border(false);
        ax.line(kX, kY);
        ax.xscale(ScaleType::Log10);
        auto& twin = ax.twinx();
        twin.line(kX, kY);
        twin.minor_ticks(twin_minor_ticks);
        GpuFrame           frame(fig);
        const Rect         vp = ax.viewport();
        std::istringstream vertices(frame.backend.geometry_of(PipelineType::Grid));
        size_t             n = 0;
        for (std::string v; vertices >> v;)
        {
            const float x = std::stof(v);
            n += x > vp.x + 1.0f && x < vp.x + vp.w - 1.0f;
        }
        return n;
    };
    EXPECT_GT(marks_between_the_edges(false), 0u);
    EXPECT_EQ(marks_between_the_edges(true), marks_between_the_edges(false));
}

// The window's legend, the renderer's and the exports' all read this.
TEST(FigureDecoration, LegendSwatchShowsHowTheSeriesIsDrawn)
{
    Figure fig({.width = 600, .height = 400});
    auto&  ax = fig.subplot(1, 2, 1);
    EXPECT_EQ(legend_swatch(ax.plot(kX, kY, "r--")).kind, SwatchKind::Line);
    EXPECT_EQ(legend_swatch(ax.plot(kX, kY, "r--")).line_style, LineStyle::Dashed);
    EXPECT_EQ(legend_swatch(ax.plot(kX, kY, "s")).kind, SwatchKind::Marker);
    EXPECT_EQ(legend_swatch(ax.chunked_line().width(5.0f)).line_width, 5.0f);
    EXPECT_EQ(legend_swatch(ax.scatter(kX, kY).size(9.0f)).marker_size, 9.0f);
    EXPECT_EQ(legend_swatch(ax.scatter(kX, kY)).marker, MarkerStyle::FilledCircle);
    EXPECT_EQ(legend_swatch(ax.stem(kX, kY)).kind, SwatchKind::Stem);
    EXPECT_EQ(legend_swatch(ax.stem(kX, kY)).marker, MarkerStyle::FilledCircle);
    EXPECT_EQ(legend_swatch(ax.stem(kX, kY).show_heads(false)).marker, MarkerStyle::None);
    EXPECT_EQ(legend_swatch(ax.bar(kX, kY)).kind, SwatchKind::Fill);

    auto&                    solid = fig.subplot3d(1, 2, 2);
    const std::vector<float> xy    = {0.0f, 1.0f, 2.0f};
    auto&                    surf  = solid.surface(xy, xy, cells(9));
    EXPECT_EQ(legend_swatch(surf).kind, SwatchKind::Fill);
    surf.wireframe(true);
    EXPECT_EQ(legend_swatch(surf).kind, SwatchKind::Line);
}

TEST(FigureDecoration, StemHasAStemInTheScreenLegend)
{
    auto draws = [](bool legend)
    {
        Figure fig({.width = 600, .height = 400});
        fig.legend().visible = legend;
        fig.subplot(1, 1, 1).stem(kX, kY).label("stem");
        return GpuFrame(fig).backend.draws;
    };
    const auto with = draws(true), without = draws(false);
    EXPECT_EQ(count_of(with, PipelineType::Line), count_of(without, PipelineType::Line) + 1);
    EXPECT_EQ(count_of(with, PipelineType::Scatter), count_of(without, PipelineType::Scatter) + 1);
}

// The screen used another colour of the colormap than the exports.
TEST(FigureDecoration, ColormappedScatterShowsTheMiddleOfItsColormapInTheLegend)
{
    auto swatch = [](bool colormap)
    {
        Figure fig({.width = 600, .height = 400});
        auto&  s = fig.subplot(1, 1, 1).scatter(kX, kY).label("s");
        s.color_values(kY).colormap(ColormapType::Viridis);
        if (!colormap)
        {
            const Color middle = s.cmap().sample(0.5f);
            s.colormap(ColormapType::None);
            s.color(middle);
        }
        const GpuFrame    frame(fig);
        const LoggedDraw* last = nullptr;
        for (const auto& d : frame.backend.draws)
            if (d.pipeline == PipelineType::Scatter)
                last = &d;
        EXPECT_NE(last, nullptr);
        std::vector<float> rgba;
        if (last)
            rgba.assign(std::begin(last->pc.color), std::end(last->pc.color));
        return rgba;
    };
    EXPECT_EQ(swatch(true), swatch(false));
}

TEST(FigureDecoration, ExportedFillSwatchIsASmallSquare)
{
    Figure fig({.width = 600, .height = 400});
    fig.subplot(1, 1, 1).bar(kX, kY).label("bar");
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    const size_t      at  = svg.find("class=\"swatch-fill\"");
    ASSERT_NE(at, std::string::npos);
    const std::string swatch = svg.substr(at, svg.find('>', at) - at);
    EXPECT_NE(swatch.find("width=\"10\" height=\"10\""), std::string::npos) << swatch;
}

TEST(FigureDecoration, ExportedColorbarHasItsLabel)
{
    Figure fig({.width = 600, .height = 400});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.imshow(cells(12), 4, 3);
    ax.show_colorbar(true);
    ax.set_colorbar_label("Temperature");
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    const size_t      at  = svg.find(">Temperature</text>");
    ASSERT_NE(at, std::string::npos);
    EXPECT_NE(svg.substr(0, at).rfind("rotate(-90"), std::string::npos);
}

TEST(FigureDecoration, BestLegendAvoidsAChunkedLine)
{
    // Every point is in the top right corner, the first choice of an empty plot.
    const std::vector<float> x = {8.0f, 8.5f, 9.0f, 9.5f, 9.8f};
    const std::vector<float> y = {9.0f, 9.5f, 9.2f, 9.7f, 9.3f};

    auto corner = [&](bool chunked)
    {
        Figure fig({.width = 600, .height = 400});
        auto&  ax = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        if (chunked)
            ax.chunked_line().set_data(x, y).label("line");
        else
            ax.line(x, y).label("line");
        fig.compute_layout();
        return legend_layout::choose_best_corner(ax, ax.viewport(), 100.0f, 60.0f, 12.0f);
    };
    EXPECT_NE(corner(false), LegendPosition::TopRight);
    EXPECT_EQ(corner(true), corner(false));
}

// Only some points of a long line are scored: the same ones from many chunks.
TEST(FigureDecoration, LegendScoresAChunkedLineLikeALine)
{
    std::vector<float> x(30000), y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = std::sin(static_cast<float>(i) * 0.001f) * static_cast<float>(i);
    }
    Figure fig({.width = 600, .height = 400});
    auto&  line = fig.subplot(1, 2, 1);
    line.line(x, y);
    auto& chunked = fig.subplot(1, 2, 2);
    chunked.chunked_line().set_chunk_size(1000).set_data(x, y);
    for (Axes* ax : {&line, &chunked})
    {
        ax->xlim(0.0, 30000.0);
        ax->ylim(-30000.0, 30000.0);
    }
    fig.compute_layout();
    const Rect vp    = line.viewport();
    size_t     total = 0;
    for (const LegendPosition corner : legend_layout::BEST_CANDIDATES)
    {
        const size_t score = legend_layout::overlap_score(line, vp, corner, 90.0f, 60.0f, 12.0f);
        EXPECT_EQ(legend_layout::overlap_score(chunked, vp, corner, 90.0f, 60.0f, 12.0f), score);
        total += score;
    }
    EXPECT_GT(total, 0u);
}

TEST(FigureDecoration, ScreenShapeTextFollowsItsSeries)
{
    auto text = [](double offset, float x, bool visible)
    {
        Figure fig({.width = 600, .height = 400});
        auto&  ax = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        auto& shapes = ax.shapes();
        shapes.rect(x, 1.0f, 2.0f, 1.0f).text(x, 1.5f, "box");
        shapes.x_offset(offset);
        shapes.visible(visible);
        return GpuFrame(fig).backend.geometry_of(PipelineType::Text);
    };
    const std::string shown = text(0.0, 5.0f, true);
    EXPECT_EQ(text(3.0, 2.0f, true), shown);
    EXPECT_LT(text(0.0, 5.0f, false).size(), shown.size());
}

// ── Displays scaled where a window unit is a pixel (X11, Windows) ───────────

namespace
{

// Margins and gaps of a window at this display scale, whatever the labels are.
void space(Figure& fig, float scale)
{
    auto& style              = fig.style();
    style.constrained_layout = false;
    for (float* px : {&style.margin_top,
                      &style.margin_bottom,
                      &style.margin_left,
                      &style.margin_right,
                      &style.subplot_hgap,
                      &style.subplot_vgap})
        *px *= scale;
}

void strokes(Figure& fig)
{
    auto& flat = fig.subplot(1, 2, 1);
    flat.line(kX, kY);
    flat.scatter(kX, kY);
    flat.shapes().arrow(1.0f, 1.0f, 4.0f, 3.0f);
    flat.axis_style().grid_width = 2.0f;
    fig.subplot3d(1, 2, 2).line3d(kX, kY, kY);
}

}   // namespace

// The figure in a window at 200 % is the one at 100 % with twice the pixels:
// the shaders see the same viewport with two pixels to its unit, as on Wayland.
TEST(FigureDecoration, StrokesHaveTheScaleOfTheDisplay)
{
    Figure small({.width = 800, .height = 400});
    Figure large({.width = 1600, .height = 800});
    strokes(small);
    strokes(large);
    const auto draws = [](Figure& fig, float scale)
    {
        space(fig, scale);
        GpuFrame frame(fig, scale);
        frame.renderer.set_stroke_scale(scale);
        frame.renderer.begin_render_pass();
        frame.draw(fig, scale);
        return frame.backend.draws;
    };
    const auto of = [](const std::vector<LoggedDraw>& all, PipelineType type)
    {
        std::vector<LoggedDraw> out;
        std::copy_if(all.begin(),
                     all.end(),
                     std::back_inserter(out),
                     [&](const auto& d) { return d.pipeline == type; });
        return out;
    };
    const auto at_1 = draws(small, 1.0f);
    const auto at_2 = draws(large, 2.0f);

    for (const PipelineType type :
         {PipelineType::Line, PipelineType::Scatter, PipelineType::Line3D})
    {
        SCOPED_TRACE(static_cast<int>(type));
        const auto one = of(at_1, type);
        const auto two = of(at_2, type);
        ASSERT_FALSE(one.empty());
        ASSERT_EQ(one.size(), two.size());
        for (size_t i = 0; i < one.size(); ++i)
        {
            EXPECT_EQ(one[i].pc.line_width, two[i].pc.line_width);
            EXPECT_EQ(one[i].pc.point_size, two[i].pc.point_size);
            EXPECT_EQ(one[i].pixel_scale, 1.0f);
            EXPECT_EQ(two[i].pixel_scale, 2.0f);
            for (int v = 0; v < 4; ++v)
                EXPECT_NEAR(one[i].viewport[v], two[i].viewport[v], 1.0f) << "viewport " << v;
        }
    }
    // Grid, frame and ticks are lines of the GPU.
    for (const PipelineType type : {PipelineType::Grid, PipelineType::Grid3D})
    {
        SCOPED_TRACE(static_cast<int>(type));
        const auto widest = [&](const std::vector<LoggedDraw>& all)
        {
            float w = 0.0f;
            for (const auto& d : of(all, type))
                w = std::max(w, d.line_width);
            return w;
        };
        const auto thinnest = [&](const std::vector<LoggedDraw>& all)
        {
            float w = 1000.0f;
            for (const auto& d : of(all, type))
                w = std::min(w, d.line_width);
            return w;
        };
        EXPECT_FLOAT_EQ(widest(at_2), 2.0f * widest(at_1));
        EXPECT_FLOAT_EQ(thinnest(at_2), 2.0f * thinnest(at_1));
    }
}

// An arrowhead is as large, compared to the window, as at 100 %.
TEST(FigureDecoration, ArrowheadsHaveTheScaleOfTheDisplay)
{
    // Length of the head along a level arrow, in data units.
    const auto head = [](uint32_t size, float scale)
    {
        Figure fig({.width = size, .height = size});
        auto&  ax     = fig.subplot(1, 1, 1);
        auto&  shapes = ax.shapes();
        shapes.arrow(0.0f, 0.5f, 1.0f, 0.5f);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        space(fig, scale);
        GpuFrame frame(fig, scale);
        frame.renderer.set_stroke_scale(scale);
        frame.draw(fig, scale);
        const auto   fill  = shapes.fill_verts();
        const size_t first = shapes.solid_fill_first_vertex() * 3;
        return fill[first] - fill[first + 3];   // the tip to a corner of the base
    };
    const float at_1 = head(500, 1.0f);
    EXPECT_GT(at_1, 0.01f);
    EXPECT_NEAR(head(1000, 2.0f), at_1, 0.03f * at_1);
}

// Files do not depend on the display that the figure's window is on.
TEST(FigureDecoration, ExportsDoNotHaveTheScaleOfTheDisplay)
{
    Figure fig({.width = 800, .height = 400});
    strokes(fig);
    GpuFrame          frame(fig);
    const std::string svg = SvgExporter::to_string(fig);
    const std::string pdf = PdfExporter::to_string(fig);
    frame.backend.draws.clear();
    frame.renderer.render_figure(fig);
    const std::string image = frame.backend.full_log();
    ASSERT_FALSE(image.empty());

    frame.renderer.set_stroke_scale(2.0f);
    frame.draw(fig);   // the window
    EXPECT_NE(frame.backend.full_log(), image);
    EXPECT_EQ(SvgExporter::to_string(fig), svg);
    EXPECT_EQ(PdfExporter::to_string(fig), pdf);
    frame.backend.draws.clear();
    frame.renderer.render_figure(fig);
    EXPECT_EQ(frame.backend.full_log(), image);
    for (const auto& d : frame.backend.draws)
        EXPECT_EQ(d.pixel_scale, 1.0f);
    EXPECT_EQ(frame.renderer.stroke_scale(), 2.0f) << "the window's next frame";
}
