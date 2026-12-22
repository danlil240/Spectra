// What every 2D series type draws, on the GPU path (Renderer into a logging
// backend, no GPU needed) and in SVG / PDF.
//
// With SPECTRA_SERIES_DRAW_DUMP=<dir> the scenes' draw logs, buffer uploads,
// SVG and PDF are written there, to compare two builds file by file.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>

#include "render/renderer.hpp"
#include "ui/theme/theme.hpp"
#include "ui/viewmodel/figure_view_model.hpp"

#include "support/draw_log_backend.hpp"

using namespace spectra;
using spectra::test::DrawLogBackend;
using spectra::test::LoggedDraw;

namespace
{

const std::vector<float> kX  = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
const std::vector<float> kY  = {2.0f, 4.0f, 3.0f, 5.0f, 1.0f};
const std::vector<float> kUp = {3.0f, 5.0f, 4.0f, 6.0f, 2.0f};

std::vector<float> samples()
{
    std::vector<float> v(60);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = 5.0f + 2.0f * std::sin(static_cast<float>(i) * 0.7f);
    v.push_back(25.0f);   // an outlier
    return v;
}

std::vector<float> grid(size_t cols, size_t rows)
{
    std::vector<float> z(cols * rows);
    for (size_t r = 0; r < rows; ++r)
        for (size_t c = 0; c < cols; ++c)
            z[r * cols + c] =
                std::sin(static_cast<float>(c) * 0.6f) * std::cos(static_cast<float>(r) * 0.5f);
    return z;
}

void stat_types(Figure& fig)
{
    auto& bars = fig.subplot(2, 3, 1);
    bars.bar(kX, kY);
    bars.bar(kX, kUp).edge_color(colors::red).edge_width(3.0f).gradient(true);
    auto& plain = fig.subplot(2, 3, 2);
    plain.bar(kX, kY).fill_alpha(0.0f);
    plain.bar(kX, kUp).edge_width(0.0f).orientation(BarOrientation::Horizontal);
    fig.subplot(2, 3, 3).histogram(samples(), 12);
    fig.subplot(2, 3, 4).violin().add_violin(1.0f, samples()).add_violin(2.0f, kY);
    fig.subplot(2, 3, 5).box_plot().add_box(1.0f, samples()).add_box(2.0f, kY);
    fig.subplot(2, 3, 6)
        .box_plot()
        .add_box(1.0f, samples())
        .notched(true)
        .gradient(true)
        .edge_width(2.5f)
        .fill_alpha(0.3f)
        .color(colors::blue);
}

void fill_and_line_types(Figure& fig)
{
    auto& bands = fig.subplot(2, 3, 1);
    bands.band(kX, kY, kUp);
    bands.band(kX, kY, kUp).fill_opacity(0.6f).edge_width(2.0f).color(colors::green);
    bands.band(kX, kY, kUp).show_edges(false);
    auto& stems = fig.subplot(2, 3, 2);
    stems.stem(kX, kY);
    stems.stem(kX, kUp).stem_width(3.0f).marker_size(11.0f);
    stems.stem(kX, kUp).show_heads(false);
    fig.subplot(2, 3, 3)
        .shapes()
        .rect(0.0f, 0.0f, 2.0f, 1.0f)
        .circle(3.0f, 3.0f, 1.0f)
        .line(0.0f, 0.0f, 4.0f, 4.0f)
        .text(1.0f, 1.0f, "note");
    fig.subplot(2, 3, 4).contour(grid(12, 10), 12, 10, 5);
    fig.subplot(2, 3, 5)
        .contour(grid(12, 10), 12, 10, 4)
        .color(colors::red)
        .width(2.0f)
        .line_style(LineStyle::Dashed);
    auto& log_axes = fig.subplot(2, 3, 6);
    log_axes.bar(kX, kY);
    log_axes.stem(kX, kUp);
    log_axes.yscale(ScaleType::Log10);
}

void point_types(Figure& fig)
{
    auto& plain = fig.subplot(2, 2, 1);
    plain.scatter(kX, kY);
    plain.scatter(kX, kUp).size(9.0f).marker_style(MarkerStyle::Square).color(colors::red);
    auto& mapped = fig.subplot(2, 2, 2);
    mapped.scatter(kX, kY).color_values(kUp).colormap(ColormapType::Viridis);
    mapped.scatter(kX, kUp)
        .color_values(kY)
        .colormap(ColormapType::Plasma)
        .colormap_range(0.0f, 10.0f)
        .marker_style(MarkerStyle::Diamond);
    auto& lines = fig.subplot(2, 2, 3);
    lines.line(kX, kY);
    lines.plot(kX, kUp, "r--o").width(3.0f);
    lines.step(kX, kY);
    fig.subplot(2, 2, 4).imshow(grid(6, 5), 6, 5);
}

void offset_types(Figure& fig)
{
    std::vector<double> t;
    std::vector<double> v;
    for (int i = 0; i < 20; ++i)
    {
        t.push_back(1.7e9 + 0.25 * i);
        v.push_back(1.0e6 + std::sin(0.4 * i));
    }
    fig.subplot(1, 1, 1).scatter(std::span<const double>(t), std::span<const double>(v));
}

struct Scene
{
    const char* name;
    void (*fill)(Figure&);
};

const Scene kScenes[] = {
    {"stat", stat_types},
    {"fill_line", fill_and_line_types},
    {"points", point_types},
    {"offset", offset_types},
};

void set_background(Figure& fig, bool dark)
{
    fig.style().background_override = true;
    fig.style().background = dark ? Color{0.08f, 0.09f, 0.11f, 1.0f} : Color{1.0f, 1.0f, 1.0f, 1.0f};
}

// One GPU frame of `fig`; `setup` runs on the renderer first.
struct GpuFrame
{
    DrawLogBackend   backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};

    void draw(Figure& fig, FigureViewModel* vm = nullptr)
    {
        if (!ready_)
            ready_ = renderer.init();
        backend.draws.clear();
        fig.legend().visible = false;
        fig.compute_layout();
        renderer.render_figure_content(fig, vm);
    }

   private:
    bool ready_ = false;
};

void write_file(const std::string& name, const std::string& data)
{
    const char* dir = std::getenv("SPECTRA_SERIES_DRAW_DUMP");
    if (!dir || !*dir)
        return;
    std::filesystem::create_directories(dir);
    std::ofstream(std::filesystem::path(dir) / name, std::ios::binary) << data;
}

// The pipelines of the draws, e.g. "fill line scatter".
std::string pipelines(const std::vector<LoggedDraw>& draws)
{
    std::string out;
    for (const auto& d : draws)
        out += (out.empty() ? "" : " ") + DrawLogBackend::name(d.pipeline);
    return out;
}

// The draws of a figure with one axes that `fill` puts series in.
std::vector<LoggedDraw> draws_of(const std::function<void(Axes&)>& fill, bool dark = true)
{
    Figure fig({.width = 400, .height = 300});
    set_background(fig, dark);
    fill(fig.subplot(1, 1, 1));
    GpuFrame frame;
    frame.draw(fig);
    return frame.backend.series_draws();
}

}   // namespace

TEST(SeriesDraws, EverySceneDrawsAndExports)
{
    for (const bool dark : {true, false})
        for (const Scene& scene : kScenes)
        {
            const std::string name = std::string(scene.name) + (dark ? "_dark" : "_light");
            SCOPED_TRACE(name);
            Figure fig({.width = 1200, .height = 800});
            set_background(fig, dark);
            scene.fill(fig);
            fig.legend().visible = false;
            fig.compute_layout();

            // Exported before any render, and again after one.
            const std::string svg = SvgExporter::to_string(fig);
            EXPECT_FALSE(svg.empty());
            write_file(name + "_unrendered.svg", svg);

            GpuFrame frame;
            frame.draw(fig);
            EXPECT_FALSE(frame.backend.series_draws().empty());
            write_file(name + ".draws", frame.backend.series_log());
            write_file(name + ".uploads", frame.backend.uploads);
            write_file(name + ".svg", SvgExporter::to_string(fig));
            write_file(name + ".pdf", PdfExporter::to_string(fig));

            // A pan: the same data from another view centre.
            for (auto& ax : fig.axes())
            {
                const auto lim = ax->x_limits();
                ax->xlim(lim.min + 0.1, lim.max + 0.1);
            }
            frame.draw(fig);
            write_file(name + "_pan.draws", frame.backend.series_log());

            // Selection halos and dimmed series.
            std::vector<const Series*> all;
            for (auto& ax : fig.axes())
                for (auto& s : ax->series())
                    all.push_back(s.get());
            frame.renderer.set_selected_series(all);
            frame.renderer.set_dimmed_series({all.front()});
            frame.draw(fig);
            write_file(name + "_selected.draws", frame.backend.series_log());
            frame.renderer.clear_selected_series();
            frame.renderer.set_dimmed_series({});

            // View model overrides.
            FigureViewModel vm(FigureId{1}, &fig);
            for (const Series* s : all)
            {
                auto& svm = vm.get_or_create_series_vm(const_cast<Series*>(s));
                svm.set_color_override(Color{0.2f, 0.7f, 0.4f, 0.9f});
                svm.set_opacity_override(0.5f);
            }
            frame.draw(fig, &vm);
            write_file(name + "_overrides.draws", frame.backend.series_log());
        }
}

TEST(SeriesDraws, StatTypesDrawFillThenOutline)
{
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.bar(kX, kY); })), "fill line");
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.histogram(kY, 4); })), "fill line");
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.violin().add_violin(1.0f, kY); })), "fill line");
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.bar(kX, kY).fill_alpha(0.0f); })), "line");
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.bar(kX, kY).edge_width(0.0f); })), "fill");
    // Outline, median and outliers.
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.box_plot().add_box(1.0f, samples()); })),
              "fill line line scatter");
}

TEST(SeriesDraws, FillAndOutlineColours)
{
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.bar(kX, kY)
                .color(Color{0.2f, 0.4f, 0.6f, 0.5f})
                .opacity(0.8f)
                .fill_alpha(0.5f)
                .edge_color(Color{1.0f, 0.0f, 0.0f, 0.5f})
                .edge_width(2.0f);
        });
    ASSERT_EQ(d.size(), 2u);
    EXPECT_FLOAT_EQ(d[0].pc.color[3], 0.5f * 0.8f * 0.5f);
    EXPECT_FLOAT_EQ(d[1].pc.color[0], 1.0f);
    EXPECT_FLOAT_EQ(d[1].pc.color[3], 0.5f * 0.8f * 0.5f);
    EXPECT_FLOAT_EQ(d[1].pc.line_width, 2.0f);
}

TEST(SeriesDraws, StemHeadsSitOnTheTips)
{
    const auto d = draws_of([](Axes& ax) { ax.stem(kX, kY); });
    EXPECT_EQ(pipelines(d), "line scatter scatter scatter scatter scatter");
    ASSERT_EQ(d.size(), 1 + kX.size());
    // Three points per stem: baseline, tip, break.
    for (size_t i = 0; i < kX.size(); ++i)
        EXPECT_EQ(d[i + 1].first_instance, i * 3 + 1);
}

TEST(SeriesDraws, ShapeArrowheadsAreOpaque)
{
    const auto d = draws_of(
        [](Axes& ax)
        { ax.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f).arrow(0.0f, 0.0f, 3.0f, 3.0f); });
    ASSERT_EQ(pipelines(d), "fill fill line");
    EXPECT_FLOAT_EQ(d[0].pc.color[3], 0.5f);
    EXPECT_FLOAT_EQ(d[1].pc.color[3], 1.0f);
    EXPECT_EQ(d[1].first, d[0].vertices);
}

TEST(SeriesDraws, ContourDrawsOneLinePerLevel)
{
    const auto d     = draws_of([](Axes& ax) { ax.contour(grid(12, 10), 12, 10, 5); });
    size_t     drawn = 0;
    for (const auto& c : d)
        drawn += c.pipeline == PipelineType::Line ? 1 : 0;
    EXPECT_GT(drawn, 1u);
    EXPECT_EQ(drawn, d.size());

    const auto one = draws_of(
        [](Axes& ax) { ax.contour(grid(12, 10), 12, 10, 5).color(colors::red); });
    EXPECT_EQ(pipelines(one), "line");
}

TEST(SeriesDraws, ScatterUsesTheColormapPipelineForValues)
{
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.scatter(kX, kY); })), "scatter");
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.scatter(kX, kY).color_values(kUp).colormap(ColormapType::Viridis).colormap_range(1.0f,
                                                                                                7.0f);
        });
    ASSERT_EQ(pipelines(d), "scatter_colormap");
    EXPECT_FLOAT_EQ(d[0].pc.dash_pattern[0], 1.0f);
    EXPECT_FLOAT_EQ(d[0].pc.dash_pattern[1], 7.0f);
    EXPECT_EQ(d[0].instances, kX.size());
}
