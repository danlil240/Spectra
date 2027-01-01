// What every 2D series type draws, on the GPU path (Renderer into a logging
// backend, no GPU needed) and in SVG / PDF.
//
// With SPECTRA_SERIES_DRAW_DUMP=<dir> the scenes' draw logs, buffer uploads,
// SVG and PDF are written there, to compare two builds file by file.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <numeric>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>

#include "draw/series_module.hpp"
#include "io/html_export.hpp"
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

// `n` samples over x = 0 .. 10.
std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = 10.0f * static_cast<float>(i) / static_cast<float>(n - 1);
    return v;
}

std::vector<float> wave(size_t n)
{
    std::vector<float> v = ramp(n);
    for (float& x : v)
        x = 3.0f + 2.0f * std::sin(3.0f * x) + 0.3f * std::sin(400.0f * x);
    return v;
}

void line_types(Figure& fig)
{
    auto& steps = fig.subplot(2, 3, 1);
    steps.line(kX, kY).draw_style(DrawStyle::StepsPre);
    steps.plot(kX, kUp, "o-").draw_style(DrawStyle::StepsMid);
    steps.plot(kX, kY, "s--").draw_style(DrawStyle::StepsPost);
    auto& reduced = fig.subplot(2, 3, 2);   // more points than pixels
    reduced.line(ramp(20000), wave(20000)).width(1.5f);
    reduced.line(ramp(20000), wave(20000)).dense_mode(DenseLineMode::Exact);
    reduced.line(ramp(20000), wave(20000)).line_style(LineStyle::Dashed);
    auto& culled = fig.subplot(2, 3, 3);   // most points outside the view
    culled.line(ramp(1000), wave(1000));
    culled.plot(ramp(1000), wave(1000), "r^:");
    culled.line(ramp(1000), wave(1000)).draw_style(DrawStyle::StepsPost);
    culled.xlim(4.0, 4.5);
    auto& marks = fig.subplot(2, 3, 4);
    marks.plot(kX, kY, "o").width(4.0f);
    marks.plot(ramp(1000), wave(1000), "g.");
    marks.line(std::vector<float>{1.0f}, std::vector<float>{2.0f}).marker_style(MarkerStyle::Star);
    auto& unsorted = fig.subplot(2, 3, 5);
    unsorted.line(std::vector<float>{3.0f, 1.0f, NAN, 5.0f, 2.0f}, kY).color(colors::red);
    unsorted.xlim(1.5, 4.0);
    auto& log_axes = fig.subplot(2, 3, 6);
    log_axes.plot(kX, kY, "o-").opacity(0.5f);
    log_axes.step(kX, kUp);
    log_axes.yscale(ScaleType::Log10);
}

void image_types(Figure& fig)
{
    fig.subplot(2, 3, 1).imshow(grid(6, 5), 6, 5).opacity(0.6f);
    fig.subplot(2, 3, 2)
        .imshow(grid(6, 5), 6, 5)
        .interpolation(ImageInterpolation::Bilinear)
        .origin(ImageOrigin::Lower)
        .colormap(ColormapType::Plasma)
        .colormap_range(-0.5f, 0.5f);
    fig.subplot(2, 3, 3)
        .imshow(grid(6, 5), 6, 5)
        .node_aligned(true)
        .levels({-1.0f, -0.3f, 0.3f, 1.0f})
        .extent(2.0, 8.0, 1.0, 3.0);
    std::vector<float> rgb;
    for (int i = 0; i < 12; ++i)
        rgb.insert(rgb.end(), {static_cast<float>(i) / 11.0f, 0.5f, 0.2f});
    fig.subplot(2, 3, 4).imshow(grid(4, 3), 4, 3).set_rgba(rgb, 4, 3, 3);
    fig.subplot(2, 3, 5).imshow(grid(4, 3), 4, 3).show_values(true, 1);
    auto& log_axes = fig.subplot(2, 3, 6);
    log_axes.imshow(grid(4, 3), 4, 3).extent(1.0, 100.0, 1.0, 10.0);
    log_axes.xscale(ScaleType::Log10);
}

// Overlapping translucent segments; and more points than a texture is drawn for.
void density_lines(Figure& fig)
{
    fig.subplot(2, 2, 1).line(ramp(5000), wave(5000)).dense_mode(DenseLineMode::Density);
    fig.subplot(2, 2, 2)
        .line(ramp(5000), wave(5000))
        .dense_mode(DenseLineMode::Density)
        .line_style(LineStyle::Dashed);
    fig.subplot(2, 2, 3)
        .line(ramp(5000), wave(5000))
        .dense_mode(DenseLineMode::Density)
        .draw_style(DrawStyle::StepsPre);
    fig.subplot(2, 2, 4).line(kX, kY).dense_mode(DenseLineMode::Density);
}

void density_markers(Figure& fig)
{
    fig.subplot(1, 2, 1).plot(ramp(5000), wave(5000), "o-").dense_mode(DenseLineMode::Density);
    fig.subplot(1, 2, 2).plot(ramp(5000), wave(5000), "o").dense_mode(DenseLineMode::Density);
}

void chunked_lines(Figure& fig)
{
    fig.subplot(2, 2, 1).chunked_line().set_data(ramp(500), wave(500));
    auto& dashed = fig.subplot(2, 2, 2).chunked_line().set_data(kX, kY);
    dashed.line_style(LineStyle::Dashed);
    dashed.marker_style(MarkerStyle::Circle);
    fig.subplot(2, 2, 3).chunked_line().set_data(ramp(200000), wave(200000)).enable_lod(true);
    auto& log_axes = fig.subplot(2, 2, 4);
    log_axes.chunked_line().set_data(kX, kY).x_offset(100.0);
    log_axes.yscale(ScaleType::Log10);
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
    {"lines", line_types},
    {"images", image_types},
    {"density", density_lines},
    {"density_markers", density_markers},
    {"chunked", chunked_lines},
};

void set_background(Figure& fig, bool dark)
{
    fig.style().background_override = true;
    fig.style().background =
        dark ? Color{0.08f, 0.09f, 0.11f, 1.0f} : Color{1.0f, 1.0f, 1.0f, 1.0f};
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
        EXPECT_EQ(backend.dead_handles, 0u) << "a draw used a destroyed buffer or texture";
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

// The series whose legend entry is hovered is drawn over the faded ones, which are
// fainter when there are many.
TEST(SeriesDraws, DimmedSeriesLieUnderTheOthers)
{
    Figure fig({.width = 1200, .height = 800});
    auto&  ax = fig.subplot(1, 1, 1);
    for (int i = 0; i < 41; ++i)
        ax.line(kX, kY).color(Color{static_cast<float>(i) / 100.0f, 0.5f, 0.5f});
    fig.compute_layout();
    GpuFrame                   frame;
    std::vector<const Series*> dimmed;
    for (auto& s : ax.series())
        if (s != ax.series()[3])
            dimmed.push_back(s.get());
    frame.renderer.set_dimmed_series(dimmed);
    frame.draw(fig);
    const auto d = frame.backend.series_draws();
    ASSERT_EQ(d.size(), 41u);
    EXPECT_FLOAT_EQ(d.back().pc.color[3], 1.0f);
    EXPECT_FLOAT_EQ(d.front().pc.color[3], Renderer::DIMMED_SERIES_ALPHA / 4.0f);

    frame.renderer.set_dimmed_series({dimmed.back()});
    frame.draw(fig);
    EXPECT_FLOAT_EQ(frame.backend.series_draws().front().pc.color[3],
                    Renderer::DIMMED_SERIES_ALPHA);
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
    ASSERT_EQ(pipelines(d), "line scatter");
    EXPECT_EQ(d[1].instances, kX.size());
    // Three points per stem: baseline, tip, break.  Every third, from the second.
    EXPECT_EQ(d[1].first_instance, 0u);
    EXPECT_EQ(d[1].pc.line_style, 1u << 16 | 3u);
}

// The parts beyond a limit: the same line in other colours, cut off where the limit is.
TEST(SeriesDraws, LimitsSplitALineIntoBandsThatMeet)
{
    const auto line  = [](Axes& ax) -> Series& { return ax.line(kX, kY).color(colors::blue); };
    const auto whole = draws_of([&](Axes& ax) { line(ax); });
    ASSERT_EQ(pipelines(whole), "line");
    const auto d = draws_of(
        [&](Axes& ax)
        {
            ax.ylim(0.0, 10.0);
            line(ax).value_limits({.warning_high = 3.5, .alarm_high = 4.5});
        });
    ASSERT_EQ(pipelines(d), "line line line");
    EXPECT_FLOAT_EQ(d[0].pc.color[2], colors::blue.b);
    const ui::ThemeManager themes;
    const auto&            theme = themes.colors();
    EXPECT_FLOAT_EQ(d[1].pc.color[0], theme.warning.r);
    EXPECT_FLOAT_EQ(d[2].pc.color[0], theme.error.r);
    // From the bottom up, each ends where the next begins; together the plot area.
    EXPECT_EQ(d[0].scissor[1], d[1].scissor[1] + d[1].scissor[3]);
    EXPECT_EQ(d[1].scissor[1], d[2].scissor[1] + d[2].scissor[3]);
    EXPECT_EQ(d[2].scissor[1], whole[0].scissor[1]);
    EXPECT_EQ(d[0].scissor[3] + d[1].scissor[3] + d[2].scissor[3], whole[0].scissor[3]);
    EXPECT_NEAR(static_cast<double>(d[1].scissor[3]) / static_cast<double>(whole[0].scissor[3]),
                0.1,
                0.02);
}

// The second curve is orange, nearly the warning colour: another shade of it, in every output.
TEST(SeriesDraws, LimitsOfACurveInNearlyTheirColourHaveAnotherShade)
{
    const Color orange = palette::default_cycle[1];
    Figure      fig({.width = 400, .height = 300});
    fig.subplot(1, 1, 1).line(kX, kY).color(orange).value_limits({.warning_high = 3.5});
    GpuFrame frame;
    frame.theme.ensure_initialized();   // the real colours
    frame.draw(fig);
    const auto d = frame.backend.series_draws();
    ASSERT_EQ(pipelines(d), "line line");
    const ui::Color& warning = frame.theme.colors().warning;
    EXPECT_FLOAT_EQ(d[0].pc.color[0], orange.r);
    EXPECT_GT(std::abs(d[1].pc.color[0] - warning.r) + std::abs(d[1].pc.color[1] - warning.g)
                  + std::abs(d[1].pc.color[2] - warning.b),
              0.05f);

    SvgStyle style;
    style.background = Color{0.0f, 0.0f, 0.0f, 1.0f};
    style.warning    = Color{1.0f, 0.6f, 0.2f, 1.0f};   // #ff9933
    for (const std::string& file :
         {SvgExporter::to_string(fig, style), html_export_to_string(fig, style, {})})
    {
        EXPECT_NE(file.find("#fb923c"), std::string::npos);
        EXPECT_EQ(file.find("#ff9933"), std::string::npos);
    }
}

// A low alarm above the high one: every value is beyond a limit.
TEST(SeriesDraws, ALineWithNothingWithinItsLimitsIsAllAlarm)
{
    const auto d = draws_of(
        [](Axes& ax) { ax.line(kX, kY).value_limits({.alarm_low = 4.0, .alarm_high = 2.0}); });
    ASSERT_EQ(pipelines(d), "line");
    const ui::ThemeManager themes;
    EXPECT_FLOAT_EQ(d[0].pc.color[0], themes.colors().error.r);
}

TEST(SeriesDraws, LimitsOutOfViewCostNoDraw)
{
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.ylim(0.0, 3.0);
            ax.line(kX, kY).value_limits({.alarm_low = -5.0, .alarm_high = 4.5});
        });
    EXPECT_EQ(pipelines(d), "line");
}

TEST(SeriesDraws, LimitsOfAnInvertedAndALogAxis)
{
    for (const bool log : {false, true})
    {
        SCOPED_TRACE(log);
        const auto d = draws_of(
            [&](Axes& ax)
            {
                if (log)
                    ax.yscale(ScaleType::Log10);
                ax.ylim(log ? 1.0 : 10.0, log ? 100.0 : 0.0);
                // The middle of the plot area, with the values above it on top (log) or below.
                ax.line(kX, kY).value_limits({.alarm_high = log ? 10.0 : 5.0});
            });
        ASSERT_EQ(d.size(), 2u);
        EXPECT_NEAR(static_cast<double>(d[0].scissor[3]),
                    static_cast<double>(d[1].scissor[3]),
                    1.0);
        EXPECT_EQ(d[1].scissor[1] < d[0].scissor[1], log);
    }
}

TEST(SeriesDraws, AColormappedScatterShowsItsLimits)
{
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.scatter(kX, kY)
                .color_values(kUp)
                .colormap(ColormapType::Viridis)
                .value_limits({.alarm_high = 4.5});
        });
    ASSERT_EQ(pipelines(d), "scatter_colormap scatter_colormap");
    EXPECT_EQ(d[0].pc.dash_count, 1);
    EXPECT_EQ(d[1].pc.dash_count, 0);   // in one colour
}

TEST(SeriesDraws, ExportsShowTheLimitsAndLeaveOutEmptyBands)
{
    Figure fig({.width = 400, .height = 300});
    auto&  s = fig.subplot(1, 1, 1).line(kX, kY);
    s.value_limits({.warning_low = 0.5, .alarm_high = 4.5});
    fig.compute_layout();
    SvgStyle          style;
    const std::string svg = SvgExporter::to_string(fig, style);
    EXPECT_NE(svg.find("within-limits"), std::string::npos);
    EXPECT_NE(svg.find("beyond-alarm"), std::string::npos);
    EXPECT_EQ(svg.find("beyond-warning"), std::string::npos);   // no sample is that low
    EXPECT_FALSE(PdfExporter::to_string(fig).empty());
    s.value_limits({});
    EXPECT_EQ(SvgExporter::to_string(fig, style).find("within-limits"), std::string::npos);
}

TEST(SeriesDraws, ShapeArrowheadsAreOpaque)
{
    const auto d = draws_of(
        [](Axes& ax) { ax.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f).arrow(0.0f, 0.0f, 3.0f, 3.0f); });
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

    const auto one =
        draws_of([](Axes& ax) { ax.contour(grid(12, 10), 12, 10, 5).color(colors::red); });
    EXPECT_EQ(pipelines(one), "line");
}

TEST(SeriesDraws, ScatterUsesTheColormapPipelineForValues)
{
    EXPECT_EQ(pipelines(draws_of([](Axes& ax) { ax.scatter(kX, kY); })), "scatter");
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.scatter(kX, kY)
                .color_values(kUp)
                .colormap(ColormapType::Viridis)
                .colormap_range(1.0f, 7.0f);
        });
    ASSERT_EQ(pipelines(d), "scatter_colormap");
    EXPECT_FLOAT_EQ(d[0].pc.dash_pattern[0], 1.0f);
    EXPECT_FLOAT_EQ(d[0].pc.dash_pattern[1], 7.0f);
    EXPECT_EQ(d[0].instances, kX.size());
}

// The halo is recorded before the scatter it belongs to, so the scatter must not
// replace the lookup texture the halo has bound.
TEST(SeriesDraws, ASelectedScatterCanChangeItsColormap)
{
    Figure   fig({.width = 400, .height = 300});
    auto&    s = fig.subplot(1, 1, 1).scatter(kX, kY);
    GpuFrame frame;
    frame.renderer.set_selected_series({&s});
    frame.draw(fig);
    EXPECT_EQ(pipelines(frame.backend.series_draws()), "scatter scatter");

    s.color_values(kUp).colormap(ColormapType::Viridis);   // its first lookup texture
    frame.draw(fig);
    EXPECT_EQ(pipelines(frame.backend.series_draws()), "scatter_colormap scatter_colormap");

    s.colormap(ColormapType::Plasma);
    frame.draw(fig);
    const auto d = frame.backend.series_draws();
    ASSERT_EQ(pipelines(d), "scatter_colormap scatter_colormap");
    // The halo is one colour; only the points go through the colormap.
    EXPECT_LT(d[0].pc._pad2[0], 0.5f);
    EXPECT_GT(d[1].pc._pad2[0], 0.5f);
    EXPECT_GT(d[0].pc.point_size, d[1].pc.point_size);
}

namespace
{

// Two series classes that live at one address, one after the other.
alignas(std::max_align_t) unsigned char g_slot[4096];

template <typename T>
struct InSlot : T
{
    static void* operator new(size_t) { return g_slot; }
    static void  operator delete(void*) {}
};

}   // namespace

// The renderer's cache is keyed by address: a series destroyed without telling
// the renderer leaves its entry to the next one there.
TEST(SeriesDraws, ASeriesAtAnotherOnesAddressIsNotTakenForIt)
{
    static_assert(sizeof(InSlot<ShapeSeries>) <= sizeof(g_slot));
    static_assert(sizeof(InSlot<ScatterSeries>) <= sizeof(g_slot));
    std::fill(std::begin(g_slot), std::end(g_slot), static_cast<unsigned char>(0));

    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 5.0);
    ax.ylim(0.0, 5.0);
    auto* shape = new InSlot<ShapeSeries>;
    shape->arrow(0.0f, 0.0f, 3.0f, 3.0f);
    ax.series_mut().push_back(std::unique_ptr<Series>(shape));
    GpuFrame frame;
    frame.draw(fig);
    EXPECT_EQ(pipelines(frame.backend.series_draws()), "fill line");

    ax.series_mut().clear();   // destroyed silently: no notify_series_removed
    std::fill(std::begin(g_slot), std::end(g_slot), static_cast<unsigned char>(0));
    ax.series_mut().push_back(std::unique_ptr<Series>(new InSlot<ScatterSeries>));
    ax.xlim(0.0, 9.0);   // another scale: arrowheads would be rebuilt
    frame.draw(fig);
    EXPECT_EQ(pipelines(frame.backend.series_draws()), "");
    const size_t written =
        static_cast<size_t>(std::count_if(std::begin(g_slot) + sizeof(InSlot<ScatterSeries>),
                                          std::end(g_slot),
                                          [](unsigned char b) { return b != 0; }));
    EXPECT_EQ(written, 0u) << "written past the end of the scatter";
    ax.series_mut().clear();
}

TEST(SeriesDraws, AnEmptiedSeriesStopsDrawing)
{
    struct Case
    {
        const char*                   name;
        std::function<Series&(Axes&)> add;
        std::function<void(Series&)>  empty;
        std::function<void(Series&)>  refill;
    };
    const Case cases[] = {
        {"bar",
         [](Axes& ax) -> Series& { return ax.bar(kX, kY); },
         [](Series& s) { static_cast<BarSeries&>(s).set_data({}, {}); },
         [](Series& s) { static_cast<BarSeries&>(s).set_data(kX, kY); }},
        {"histogram",
         [](Axes& ax) -> Series& { return ax.histogram(kY, 4); },
         [](Series& s) { static_cast<HistogramSeries&>(s).set_data({}, 4); },
         [](Series& s) { static_cast<HistogramSeries&>(s).set_data(kY, 4); }},
        {"band",
         [](Axes& ax) -> Series& { return ax.band(kX, kY, kUp); },
         [](Series& s) { static_cast<BandSeries&>(s).set_data({}, {}, {}); },
         [](Series& s) { static_cast<BandSeries&>(s).set_data(kX, kY, kUp); }},
        {"stem",
         [](Axes& ax) -> Series& { return ax.stem(kX, kY); },
         [](Series& s) { static_cast<StemSeries&>(s).set_data({}, {}); },
         [](Series& s) { static_cast<StemSeries&>(s).set_data(kX, kY); }},
        {"shape",
         [](Axes& ax) -> Series& { return ax.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f); },
         [](Series& s) { static_cast<ShapeSeries&>(s).clear_shapes(); },
         [](Series& s) { static_cast<ShapeSeries&>(s).rect(0.0f, 0.0f, 2.0f, 1.0f); }},
        {"line",
         [](Axes& ax) -> Series& { return ax.plot(kX, kY, "o-"); },
         [](Series& s) { static_cast<LineSeries&>(s).set_x({}).set_y({}); },
         [](Series& s) { static_cast<LineSeries&>(s).set_x(kX).set_y(kY); }},
        {"chunked line",
         [](Axes& ax) -> Series& { return ax.chunked_line().set_data(kX, kY); },
         [](Series& s) { static_cast<ChunkedLineSeries&>(s).set_data({}, {}); },
         [](Series& s) { static_cast<ChunkedLineSeries&>(s).set_data(kX, kY); }},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        Figure   fig({.width = 400, .height = 300});
        Series&  s = c.add(fig.subplot(1, 1, 1));
        GpuFrame frame;
        frame.draw(fig);
        const std::string full = pipelines(frame.backend.series_draws());
        ASSERT_NE(full, "");

        c.empty(s);
        frame.draw(fig);
        EXPECT_EQ(pipelines(frame.backend.series_draws()), "");
        EXPECT_FALSE(s.is_dirty()) << "it would be uploaded again every frame";

        c.refill(s);
        frame.draw(fig);
        EXPECT_EQ(pipelines(frame.backend.series_draws()), full);
    }
}

TEST(SeriesDraws, HalosAreWiderThanTheirLine)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax      = fig.subplot(1, 1, 1);
    auto&  line    = ax.line(kX, kY).width(5.0f);
    auto&  chunked = ax.chunked_line().set_data(kX, kUp).width(8.0f);
    auto&  dense   = ax.line(ramp(1000), wave(1000));

    GpuFrame frame;
    frame.renderer.set_selected_series({&line, &chunked, &dense});
    frame.draw(fig);
    const auto d = frame.backend.series_draws();
    // Line and dots under each; no dots where they would run into each other.
    ASSERT_EQ(pipelines(d), "line scatter line line scatter line line line");
    EXPECT_FLOAT_EQ(d[0].pc.line_width, 11.0f);
    EXPECT_FLOAT_EQ(d[2].pc.line_width, 5.0f);
    EXPECT_FLOAT_EQ(d[3].pc.line_width, 14.0f);
    EXPECT_FLOAT_EQ(d[5].pc.line_width, 8.0f);
}

TEST(SeriesDraws, HaloDotsCoverTheSamplesInView)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax   = fig.subplot(1, 1, 1);
    auto&  line = ax.line(ramp(1001), wave(1001));   // 100 samples per unit
    ax.xlim(4.0, 5.0);

    GpuFrame frame;
    frame.renderer.set_selected_series({&line});
    frame.draw(fig);
    auto d = frame.backend.series_draws();
    ASSERT_EQ(pipelines(d), "line scatter line");
    EXPECT_NEAR(d[1].first_instance, 399.0, 1.0);
    EXPECT_NEAR(d[1].instances, 103.0, 2.0);

    // The corners of steps are no samples: no dots.
    line.draw_style(DrawStyle::StepsPost);
    frame.draw(fig);
    EXPECT_EQ(pipelines(frame.backend.series_draws()), "line line");
}

// Only a part of a long line is uploaded when zoomed in: the dots start there.
TEST(SeriesDraws, HaloDotsCoverTheSamplesInViewOfALongLine)
{
    const auto draws = [](DenseLineMode mode)
    {
        Figure fig({.width = 400, .height = 300});
        auto&  ax   = fig.subplot(1, 1, 1);
        auto&  line = ax.line(ramp(200'000), wave(200'000)).dense_mode(mode);
        ax.xlim(5.0, 5.005);   // 100 samples

        GpuFrame frame;
        frame.renderer.set_selected_series({&line});
        frame.draw(fig);
        return frame.backend.series_draws();
    };
    const auto part = draws(DenseLineMode::Auto);
    const auto all  = draws(DenseLineMode::Exact);
    ASSERT_EQ(pipelines(all), "line scatter line");
    ASSERT_EQ(pipelines(part), "line scatter line");
    EXPECT_EQ(part[1].instances, all[1].instances);
    EXPECT_EQ(part[1].first_instance, part[0].first / 6) << "the dots sit on the line";
    EXPECT_EQ(all[1].first_instance, all[0].first / 6);
}

TEST(SeriesDraws, StepMarkersSitOnTheSamples)
{
    const auto d =
        draws_of([](Axes& ax) { ax.plot(kX, kY, "o-").draw_style(DrawStyle::StepsPost); });
    ASSERT_EQ(pipelines(d), "line scatter");
    EXPECT_EQ(d[0].vertices, 8u * 6);   // two segments per step
    // The samples follow the 9 vertices of the steps in the same buffer.
    EXPECT_GE(d[1].first_instance, 9u);
    EXPECT_EQ(d[1].instances, 5u);
}

TEST(SeriesDraws, AChunkedLineKeepsItsPrecisionWhenZoomedIn)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.chunked_line().set_data(ramp(1001), wave(1001));
    ax.xlim(0.0, 10.0);
    ax.ylim(-1.0, 1.0);
    GpuFrame frame;
    frame.draw(fig);

    // Points are uploaded relative to the view centre; one that is many view
    // widths away leaves too few digits.
    ax.xlim(5.3, 5.3002);
    frame.draw(fig);
    const auto d = frame.backend.series_draws();
    ASSERT_EQ(pipelines(d), "line");
    EXPECT_NEAR(d[0].pc.data_offset_x, 0.0, 1e-3);
}

TEST(SeriesDraws, AChunkedLineOfOnePointShowsItsMarker)
{
    const auto d = draws_of(
        [](Axes& ax)
        {
            const std::vector<float> x = {1.0f};
            const std::vector<float> y = {2.0f};
            ax.chunked_line().set_data(x, y).marker_style(MarkerStyle::Circle);
        });
    ASSERT_EQ(pipelines(d), "scatter");
    EXPECT_EQ(d[0].instances, 1u);
}

TEST(SeriesDraws, LinesDrawTheSamplesInView)
{
    const auto d = draws_of(
        [](Axes& ax)
        {
            ax.plot(ramp(1001), wave(1001), "o-");   // 100 samples per unit
            ax.xlim(4.0, 5.0);
        });
    ASSERT_EQ(pipelines(d), "line scatter");
    // One more on each side, for the segments that cross the edges.
    EXPECT_NEAR(d[0].first / 6.0, 399.0, 1.0);
    EXPECT_NEAR(d[0].vertices / 6.0, 102.0, 2.0);
    EXPECT_EQ(d[1].first_instance, d[0].first / 6);
    EXPECT_EQ(d[1].instances, d[0].vertices / 6 + 1);
}

// The export and the renderer draw the same primitives, so these hold for both.

namespace
{

std::string svg_of(const std::function<void(Axes&)>& fill)
{
    Figure fig({.width = 400, .height = 300});
    fill(fig.subplot(1, 1, 1));
    fig.legend().visible = false;
    fig.compute_layout();
    return SvgExporter::to_string(fig);
}

// Values of `attribute` in the elements of class `cls`, in document order.
std::vector<double> svg_values(const std::string& svg,
                               const std::string& cls,
                               const char*        attribute)
{
    std::vector<double> out;
    const std::string   key = std::string(" ") + attribute + "=\"";
    for (size_t at = svg.find('<'); at != std::string::npos; at = svg.find('<', at + 1))
    {
        const std::string tag = svg.substr(at, svg.find('>', at) - at);
        if (tag.find("class=\"" + cls + "\"") == std::string::npos)
            continue;
        if (const size_t v = tag.find(key); v != std::string::npos)
            out.push_back(std::strtod(tag.c_str() + v + key.size(), nullptr));
    }
    return out;
}

}   // namespace

// The default edge of a bar one pixel wide would be all there is to see of it.
TEST(SeriesDraws, NarrowBarsLoseTheirDefaultEdge)
{
    const auto edge = [](double bars, bool horizontal, std::optional<Color> color)
    {
        const auto fill = [=](Axes& ax)
        {
            ax.bar(kX, kY).edge_color(color).orientation(horizontal ? BarOrientation::Horizontal
                                                                    : BarOrientation::Vertical);
            ax.xlim(0.0, horizontal ? 10.0 : bars);
            ax.ylim(0.0, horizontal ? bars : 10.0);
        };
        const auto        d       = draws_of(fill);
        const float       alpha   = d.size() > 1 ? d[1].pc.color[3] : 0.0f;
        const std::string svg     = svg_of(fill);
        const auto        opacity = svg_values(svg, "bar", "stroke-opacity");   // unless 1
        EXPECT_EQ(svg_values(svg, "bar", "stroke-width").size(), d.size() - 1);
        if (alpha > 0.0f)
        {
            EXPECT_NEAR(opacity.empty() ? 1.0 : opacity[0], alpha, 0.01);
        }
        return alpha;
    };
    for (const bool horizontal : {false, true})
    {
        SCOPED_TRACE(horizontal);
        EXPECT_FLOAT_EQ(edge(10.0, horizontal, {}), 1.0f);
        const float some = edge(horizontal ? 70.0 : 90.0, horizontal, {});
        EXPECT_GT(some, 0.0f);
        EXPECT_LT(some, 1.0f);
        EXPECT_FLOAT_EQ(edge(1000.0, horizontal, {}), 0.0f);
        // An edge that was asked for stays.
        EXPECT_FLOAT_EQ(edge(1000.0, horizontal, colors::red), 1.0f);
    }
    std::vector<float> many(5000);
    for (size_t i = 0; i < many.size(); ++i)
        many[i] = static_cast<float>(i % 997);
    EXPECT_EQ(pipelines(draws_of([&](Axes& ax) { ax.histogram(many, 900); })), "fill");
}

// A line does not run through its outlined markers: they are filled with the canvas.
TEST(SeriesDraws, OutlinedMarkersOnALineAreClear)
{
    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const auto               fill_of = [&](const char* format)
    {
        const auto draws = draws_of([&](Axes& ax) { ax.plot(x, x, format); }, /*dark=*/false);
        for (const LoggedDraw& d : draws)
            if (d.pipeline == PipelineType::Scatter)
                return std::vector<float>(d.pc.dash_pattern + 4, d.pc.dash_pattern + 8);
        return std::vector<float>{};
    };
    const std::vector<float> none(4, 0.0f);
    for (const char* format : {"-o", "--s", ":^"})
    {
        SCOPED_TRACE(format);
        const auto fill = fill_of(format);
        ASSERT_EQ(fill.size(), 4u);
        EXPECT_GT(fill[0], 0.9f);   // a light canvas
        EXPECT_EQ(fill[3], 1.0f);
    }
    EXPECT_EQ(fill_of("o"), none);

    const auto parts = [&](const char* format)
    {
        const std::string svg = svg_of([&](Axes& ax) { ax.plot(x, x, format); });
        const size_t      at  = svg.find("<symbol");
        return at == std::string::npos ? svg : svg.substr(at, svg.find("</symbol>", at) - at);
    };
    EXPECT_NE(parts("-o").find("fill=\"#"), std::string::npos) << parts("-o");
    EXPECT_EQ(parts("o").find("fill=\"#"), std::string::npos) << parts("o");
    EXPECT_EQ(parts("-O").find("fill=\"#"), std::string::npos) << parts("-O");
}

TEST(SeriesDraws, SvgOutlineAlphaMatchesTheRenderer)
{
    auto       fill = [](Axes& ax) { ax.bar(kX, kY).color(Color{0.2f, 0.4f, 0.6f, 0.5f}); };
    const auto gpu  = draws_of(fill, /*dark=*/false);
    ASSERT_EQ(gpu.size(), 2u);
    EXPECT_FLOAT_EQ(gpu[1].pc.color[3], 0.5f);
    // Was the series alpha twice: 0.25.
    const auto svg = svg_values(svg_of(fill), "bar", "stroke-opacity");
    ASSERT_EQ(svg.size(), 1u);
    EXPECT_NEAR(svg[0], 0.5, 1e-3);
}

TEST(SeriesDraws, SvgArrowheadsAreOpaque)
{
    const std::string svg = svg_of(
        [](Axes& ax) { ax.shapes().rect(0.0f, 0.0f, 2.0f, 1.0f).arrow(0.0f, 0.0f, 3.0f, 3.0f); });
    // Only the translucent rectangle has an opacity; the head was at 0.5.
    const auto faded = svg_values(svg, "shape", "fill-opacity");
    EXPECT_EQ(faded.size(), 1u) << svg;
}

TEST(SeriesDraws, SvgContourMovesWithItsOffsetAndKeepsItsAlpha)
{
    auto contour = [](double offset)
    {
        return svg_of(
            [offset](Axes& ax)
            {
                auto& c = ax.contour(grid(12, 10), 12, 10, 5);
                c.color(Color{1.0f, 0.0f, 0.0f, 0.5f});
                c.x_offset(offset);
                ax.xlim(0.0, 20.0);
                ax.ylim(0.0, 10.0);
            });
    };
    const auto alpha = svg_values(contour(0.0), "contour", "stroke-opacity");
    ASSERT_EQ(alpha.size(), 1u);
    EXPECT_NEAR(alpha[0], 0.5, 1e-3);
    EXPECT_NE(contour(0.0), contour(5.0)) << "the renderer draws it at its offset";
}

TEST(SeriesDraws, SvgContourLevelsKeepTheAlphaOfTheirColormap)
{
    const std::vector<Color> half = {Color{1.0f, 0.0f, 0.0f, 0.5f}, Color{0.0f, 0.0f, 1.0f, 0.5f}};
    auto                     fill = [&](Axes& ax)
    { ax.contour(grid(12, 10), 12, 10, 5).colormap(Colormap::from_colors(half)); };
    const auto gpu = draws_of(fill);
    const auto svg = svg_values(svg_of(fill), "contour", "stroke-opacity");
    ASSERT_GT(gpu.size(), 1u);
    ASSERT_EQ(svg.size(), gpu.size()) << "a level drawn opaque has no opacity attribute";
    for (size_t i = 0; i < svg.size(); ++i)
    {
        EXPECT_NEAR(gpu[i].pc.color[3], 0.5, 1e-2);
        EXPECT_NEAR(svg[i], gpu[i].pc.color[3], 2e-3);
    }
}

TEST(SeriesDraws, ChunkedLinesAreExported)
{
    const std::string svg = svg_of(
        [](Axes& ax)
        {
            auto& c = ax.chunked_line().set_data(kX, kY).width(3.0f);
            c.marker_style(MarkerStyle::Circle);
        });
    const auto width = svg_values(svg, "line", "stroke-width");
    ASSERT_EQ(width.size(), 1u) << svg;
    EXPECT_NEAR(width[0], 4.0, 1e-3) << "3 px and the 1 px every exported line gets";
    EXPECT_NE(svg.find("class=\"markers\""), std::string::npos);
}

TEST(SeriesDraws, AChunkedLineIsExportedLikeALine)
{
    auto svg = [](bool chunked)
    {
        Figure  fig({.width = 400, .height = 300});
        auto&   ax = fig.subplot(1, 1, 1);
        Series& s  = chunked ? static_cast<Series&>(ax.chunked_line().set_data(kX, kY).width(3.0f))
                             : static_cast<Series&>(ax.line(kX, kY).width(3.0f));
        s.label("signal").line_style(LineStyle::Dashed).marker_style(MarkerStyle::Square);
        ax.xlim(0.0, 6.0);
        ax.ylim(0.0, 6.0);
        fig.legend().visible  = true;
        fig.legend().position = LegendPosition::TopLeft;
        fig.compute_layout();
        return SvgExporter::to_string(fig);
    };
    const std::string line = svg(false);
    ASSERT_NE(line.find("class=\"legend\""), std::string::npos);
    EXPECT_EQ(svg(true), line);   // line, markers and legend entry
}

TEST(SeriesDraws, AStreamedChunkedLineOfUnixTimesIsExportedLikeALine)
{
    auto svg = [](bool chunked)
    {
        Figure  fig({.width = 400, .height = 300});
        auto&   ax = fig.subplot(1, 1, 1);
        Series& s =
            chunked ? static_cast<Series&>(ax.chunked_line()) : static_cast<Series&>(ax.line());
        for (int i = 0; i < 20; ++i)
            s.append(1'700'000'000.0 + i * 0.05, 101'325.0 + (i % 5));
        ax.autoscale_mode(AutoscaleMode::Tight);
        EXPECT_NEAR(ax.x_limits().min, 1'700'000'000.0, 1e-3);
        EXPECT_NEAR(ax.x_limits().max, 1'700'000'000.95, 1e-3);
        fig.compute_layout();
        return SvgExporter::to_string(fig);
    };
    EXPECT_EQ(svg(true), svg(false));
}

namespace
{

// Keeps the points of the last series buffer, relative to the upload origin.
struct PointsBackend : DrawLogBackend
{
    std::vector<float> points;
    size_t             point_uploads = 0;

    BufferHandle create_buffer(BufferUsage usage, size_t bytes) override
    {
        const BufferHandle h = DrawLogBackend::create_buffer(usage, bytes);
        if (usage == BufferUsage::Storage)
            storage_.insert(h.id);
        return h;
    }
    void upload_buffer(BufferHandle h, const void* data, size_t bytes, size_t offset) override
    {
        DrawLogBackend::upload_buffer(h, data, bytes, offset);
        if (!storage_.contains(h.id))
            return;
        ++point_uploads;
        points.resize(bytes / sizeof(float));
        std::memcpy(points.data(), data, points.size() * sizeof(float));
    }

   private:
    std::set<uint64_t> storage_;
};

constexpr double DAY_LATER = 1'700'000'000.0 + 86'400.0;

// 1 kHz over the ten seconds a day after the stream's first sample.
void fill_day_long_stream(Series& s)
{
    s.append(1'700'000'000.0, 0.0);
    for (int i = 0; i < 10'000; ++i)
        s.append(DAY_LATER + i * 1e-3, i % 2 ? 1.0 : -1.0);
}

size_t points_of(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return line->point_count();
    return dynamic_cast<const ScatterSeries&>(s).point_count();
}

}   // namespace

// A float relative to the series' one offset steps by 8 ms after a day.
TEST(SeriesDraws, ADayLongStreamDrawsEveryMillisecond)
{
    Figure fig({.width = 1200, .height = 800});
    auto&  ax = fig.subplot(1, 1, 1);
    fill_day_long_stream(ax.chunked_line());
    ax.xlim(DAY_LATER + 5.0, DAY_LATER + 5.1);
    ax.ylim(-2.0, 2.0);
    fig.legend().visible = false;
    fig.compute_layout();

    PointsBackend    backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};
    ASSERT_TRUE(renderer.init());
    renderer.render_figure_content(fig);
    ASSERT_GE(backend.points.size(), 200u);
    ASSERT_LE(backend.points.size(), 210u) << "only the points in view";
    for (size_t i = 2; i < backend.points.size(); i += 2)
        ASSERT_NEAR(backend.points[i] - backend.points[i - 2], 1e-3, 2e-5) << i;

    // The same view needs no upload, another one does.
    const size_t uploads = backend.point_uploads;
    renderer.render_figure_content(fig);
    EXPECT_EQ(backend.point_uploads, uploads);
    ax.xlim(DAY_LATER + 7.0, DAY_LATER + 7.2);
    renderer.render_figure_content(fig);
    EXPECT_EQ(backend.point_uploads, uploads + 1);
    EXPECT_GE(backend.points.size(), 400u);

    // Out of view and back.
    ax.xlim(DAY_LATER + 100.0, DAY_LATER + 101.0);
    renderer.render_figure_content(fig);
    ax.xlim(DAY_LATER + 7.0, DAY_LATER + 7.2);
    renderer.render_figure_content(fig);
    EXPECT_GE(backend.points.size(), 400u);

    // SVG: 1 ms is 1 % of the plot's width, and no two points share an x.
    ax.xlim(DAY_LATER + 5.0, DAY_LATER + 5.1);
    const std::string svg = SvgExporter::to_string(fig);
    const auto        tag = svg.find("class=\"line\"");
    ASSERT_NE(tag, std::string::npos);
    const auto  d    = svg.find(" d=\"", tag);
    std::string path = svg.substr(d + 4, svg.find('"', d + 4) - d - 4);
    std::replace(path.begin(), path.end(), 'M', ' ');   // "Mx y x y ...": pairs
    std::istringstream numbers(path);
    std::set<double>   xs;
    size_t             count = 0;
    for (double x = 0, y = 0; numbers >> x >> y; ++count)
        xs.insert(x);
    EXPECT_GE(count, 100u);
    EXPECT_EQ(xs.size(), count);
}

TEST(SeriesDraws, ADayLongLineAndScatterDrawEveryMillisecond)
{
    for (const bool scatter : {false, true})
    {
        SCOPED_TRACE(scatter);
        Figure  fig({.width = 1200, .height = 800});
        auto&   ax = fig.subplot(1, 1, 1);
        Series& s  = scatter ? static_cast<Series&>(ax.scatter()) : static_cast<Series&>(ax.line());
        fill_day_long_stream(s);
        ax.xlim(DAY_LATER + 5.0, DAY_LATER + 5.1);
        ax.ylim(-2.0, 2.0);
        fig.legend().visible = false;
        fig.compute_layout();

        PointsBackend    backend;
        ui::ThemeManager theme;
        Renderer         renderer{backend, theme};
        ASSERT_TRUE(renderer.init());
        renderer.render_figure_content(fig);
        ASSERT_EQ(backend.points.size(), 2 * points_of(s));
        // The samples in view, 5.0 to 5.1 s after the jump.
        for (size_t i = 5001; i < 5101; ++i)
            ASSERT_NEAR(backend.points[2 * i + 2] - backend.points[2 * i], 1e-3, 2e-5) << i;

        // SVG: the points of the line's path, or one <use> per marker.
        const std::string   svg = SvgExporter::to_string(fig);
        std::vector<double> drawn;
        if (scatter)
        {
            const std::string use = "<use xlink:href=\"#mk";
            for (auto at = svg.find(use); at != std::string::npos; at = svg.find(use, at + 1))
                drawn.push_back(std::stod(svg.substr(svg.find(" x=\"", at) + 4, 32)));
        }
        else
        {
            const auto tag = svg.find("class=\"line\"");
            ASSERT_NE(tag, std::string::npos);
            const auto  d    = svg.find(" d=\"", tag);
            std::string path = svg.substr(d + 4, svg.find('"', d + 4) - d - 4);
            std::replace(path.begin(), path.end(), 'M', ' ');
            std::istringstream numbers(path);
            for (double x = 0, y = 0; numbers >> x >> y;)
                drawn.push_back(x);
        }
        const Rect vp = ax.viewport();
        std::erase_if(drawn, [&vp](double x) { return x < vp.x || x > vp.x + vp.w; });
        EXPECT_GE(drawn.size(), 100u);
        EXPECT_EQ(std::set<double>(drawn.begin(), drawn.end()).size(), drawn.size());
    }
}

// More points than are drawn at once: zooming in shows the samples themselves.
TEST(SeriesDraws, ZoomingIntoALongChunkedLineShowsItsSamples)
{
    Figure             fig({.width = 1200, .height = 800});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(300'000);
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 100);
    }
    ax.chunked_line().enable_lod(true).set_data(x, y);
    fig.legend().visible = false;
    ax.xlim(0.0, 300'000.0);
    fig.compute_layout();

    PointsBackend    backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};
    ASSERT_TRUE(renderer.init());
    renderer.render_figure_content(fig);
    EXPECT_LE(backend.points.size() / 2, 65'536u);
    EXPECT_GE(backend.points.size() / 2, 16'000u);
    ax.xlim(1000.0, 1100.0);
    renderer.render_figure_content(fig);
    EXPECT_EQ(backend.points.size() / 2, 103u) << "101 in view and one on each side";
}

// A plain line too: its other samples stay out of the frame that zooms in, and
// panning shows the samples in view, with and without an upload.
TEST(SeriesDraws, ZoomingIntoALongLineUploadsOnlyWhatIsNear)
{
    Figure             fig({.width = 1200, .height = 800});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(400'000);
    std::iota(x.begin(), x.end(), 0.0f);
    auto& line           = ax.line(x, x);
    fig.legend().visible = false;
    ax.xlim(0.0, 400'000.0);
    ax.ylim(0.0, 400'000.0);
    fig.compute_layout();

    PointsBackend    backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};
    ASSERT_TRUE(renderer.init());
    renderer.render_figure_content(fig);

    // Samples first and last of the line drawn for a view of [from, from + 500].
    const auto expect_drawn = [&](double from)
    {
        SCOPED_TRACE(from);
        ax.xlim(from, from + 500.0);
        backend.draws.clear();
        renderer.render_figure_content(fig);
        const auto draws = backend.series_draws();
        ASSERT_EQ(draws.size(), 1u);
        const size_t first = draws[0].first / 6;
        const size_t last  = first + draws[0].vertices / 6;
        ASSERT_LT(2 * last, backend.points.size());
        const double centre = from + 250.0 + draws[0].pc.data_offset_x;
        const double end    = static_cast<double>(line.point_count()) - 1.0;
        EXPECT_NEAR(backend.points[2 * first] + centre, std::max(from - 1.0, 0.0), 0.05);
        EXPECT_NEAR(backend.points[2 * last] + centre, std::min(from + 501.0, end), 0.05);
    };
    expect_drawn(200'000.0);
    EXPECT_LT(backend.points.size() / 2, 20'000u);
    const size_t uploads = backend.point_uploads;
    expect_drawn(200'300.0);
    expect_drawn(199'500.0);
    EXPECT_EQ(backend.point_uploads, uploads) << "still near";
    expect_drawn(300'000.0);
    EXPECT_EQ(backend.point_uploads, uploads + 1);
    expect_drawn(0.0);
    expect_drawn(399'700.0);

    // New samples, and a style that needs every one of them.
    line.append(400'000.0f, 0.0f);
    expect_drawn(399'700.0);
    line.marker_style(MarkerStyle::Circle);
    renderer.render_figure_content(fig);
    EXPECT_EQ(backend.points.size() / 2, line.point_count());
}

// The limits of a log axis are data values, not positions on the axis.
TEST(SeriesDraws, ALongChunkedLineOnALogAxisDrawsTheSamplesInView)
{
    Figure             fig({.width = 1200, .height = 800});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(200'000);
    std::iota(x.begin(), x.end(), 1.0f);
    ax.chunked_line().set_data(x, std::vector<float>(x.size(), 1.0f));
    ax.xscale(ScaleType::Log10);
    ax.xlim(1000.0, 2000.0);
    ax.ylim(0.0, 2.0);
    fig.legend().visible = false;
    fig.compute_layout();

    PointsBackend    backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};
    ASSERT_TRUE(renderer.init());
    renderer.render_figure_content(fig);
    ASSERT_EQ(backend.points.size() / 2, 1003u) << "1000 ... 2000 and one on each side";
    // Relative to the centre of the view, in decades.
    const double centre = 0.5 * (std::log10(1000.0) + std::log10(2000.0));
    EXPECT_NEAR(backend.points[2], std::log10(1000.0) - centre, 1e-5);
    EXPECT_NEAR(backend.points[2 * 1001], std::log10(2000.0) - centre, 1e-5);

    // The export draws the same stretch.
    const std::string svg = SvgExporter::to_string(fig);
    const auto        tag = svg.find("class=\"line\"");
    ASSERT_NE(tag, std::string::npos);
    const auto  d    = svg.find(" d=\"", tag);
    std::string path = svg.substr(d + 4, svg.find('"', d + 4) - d - 4);
    std::replace(path.begin(), path.end(), 'M', ' ');
    std::istringstream numbers(path);
    double             first = NAN;
    double             last  = NAN;
    for (double px = 0, py = 0; numbers >> px >> py; last = px)
        if (std::isnan(first))
            first = px;
    const Rect vp = ax.viewport();
    EXPECT_NEAR(first, vp.x, 3.0);
    EXPECT_NEAR(last, vp.x + vp.w, 3.0);
}

TEST(SeriesDraws, SvgDensityMarkersFadeAsOnScreen)
{
    auto fill = [](Axes& ax)
    { ax.plot(ramp(5000), wave(5000), "o").dense_mode(DenseLineMode::Density); };
    const auto gpu = draws_of(fill);
    ASSERT_EQ(pipelines(gpu), "scatter");
    ASSERT_LT(gpu[0].pc.color[3], 0.5f);
    const std::string svg   = svg_of(fill);
    const auto        group = svg.find("class=\"markers\"");
    ASSERT_NE(group, std::string::npos);
    const auto at = svg.find("opacity=\"", group);
    ASSERT_NE(at, std::string::npos);
    EXPECT_NEAR(std::strtod(svg.c_str() + at + 9, nullptr), gpu[0].pc.color[3], 0.01);
}

TEST(SeriesModules, EveryTypeIsFoundAndListsWhatItDraws)
{
    std::set<std::string> found;
    for (const Scene& scene : kScenes)
    {
        Figure fig({.width = 1200, .height = 800});
        scene.fill(fig);
        for (auto& ax : fig.axes())
            for (auto& s : ax->series())
            {
                const SeriesModule* module = find_series_module(*s);
                ASSERT_NE(module, nullptr);
                if (module->rebuild)
                    module->rebuild(*s);
                SeriesDraws draws;
                module->build(
                    SeriesView{.series = *s, .color = s->color(), .background = colors::white},
                    draws);
                const SeriesGeometry g = module->geometry(*s);
                EXPECT_FALSE(draws.items().empty()) << module->name;
                for (const auto& p : draws.items())
                {
                    const bool   outliers = p.points == SeriesPrimitive::Points::Outliers;
                    const size_t size = p.kind == SeriesPrimitive::Kind::Fill    ? g.fill.size() / 3
                                        : p.kind == SeriesPrimitive::Kind::Image ? 1
                                        : outliers ? g.outlier_x.size()
                                                   : g.x.size();
                    ASSERT_GT(p.count, 0u) << module->name;
                    if (std::string(module->name) != "chunked line")   // may lend fewer points
                    {
                        EXPECT_LT(p.first + size_t{p.count - 1} * p.stride, size) << module->name;
                    }
                }
                found.insert(module->name);
            }
    }
    EXPECT_EQ(found.size(), 12u) << "every module has a series in the scenes";

    LineSeries3D line;
    EXPECT_EQ(find_series_module(line), nullptr);
}

namespace
{

// Remembers where the points of a series were written.
struct StreamBackend : DrawLogBackend
{
    StreamBackend() { log_geometry = true; }

    BufferHandle create_buffer(BufferUsage usage, size_t bytes) override
    {
        const BufferHandle h = DrawLogBackend::create_buffer(usage, bytes);
        sizes[h.id]          = bytes;
        if (usage == BufferUsage::Storage)
            storage_.insert(h.id);
        return h;
    }
    void upload_buffer(BufferHandle h, const void* data, size_t bytes, size_t offset) override
    {
        DrawLogBackend::upload_buffer(h, data, bytes, offset);
        if (storage_.contains(h.id))
            written.emplace_back(offset / 8, bytes / 8);
    }
    TextureHandle create_texture(uint32_t w, uint32_t h, const uint8_t* rgba) override
    {
        image.assign(rgba, rgba + (rgba ? size_t{w} * h * 4 : 0));
        return DrawLogBackend::create_texture(w, h, rgba);
    }

    std::vector<std::pair<size_t, size_t>> written;   // first point, points
    std::map<uint64_t, size_t>             sizes;     // of the buffers, in bytes
    std::vector<uint8_t>                   image;     // the last texture

   private:
    std::set<uint64_t> storage_;
};

// The points a line or marker draw shows, relative to the centre of the view.
std::vector<std::array<double, 2>> drawn_points(const StreamBackend& b, const LoggedDraw& d)
{
    const std::vector<float> data   = b.floats(d.buffer);
    size_t                   first  = d.first_instance;
    size_t                   count  = d.instances;
    size_t                   stride = d.pipeline == PipelineType::ScatterColormap ? 4 : 2;
    if (d.pipeline == PipelineType::Line)
    {
        uint32_t poly[2];
        std::memcpy(poly, d.pc._pad2, sizeof(poly));
        stride = (poly[1] & 0x80000000u) ? 3 : 2;
        first  = d.first / 6;
        count  = d.vertices / 6 + 1;
        EXPECT_EQ(poly[0], first) << "joins reach points that are not drawn";
        EXPECT_EQ(poly[1] & 0x7fffffffu, first + count - 1);
    }
    std::vector<std::array<double, 2>> out;
    for (size_t i = first; i < first + count; ++i)
    {
        if ((i + 1) * stride > data.size())
        {
            ADD_FAILURE() << "point " << i << " was never written";
            break;
        }
        out.push_back({double{data[i * stride]} + d.pc.data_offset_x,
                       double{data[i * stride + 1]} + d.pc.data_offset_y});
    }
    return out;
}

template <typename S>
class StreamedSeries : public ::testing::Test
{
   protected:
    StreamedSeries()
    {
        view(0.0, 1000.0);
        fig.legend().visible = false;
        fig.compute_layout();
        EXPECT_TRUE(renderer.init());
        for (int i = 0; i < 100; ++i)
            grow();
    }

    void view(double lo, double hi)
    {
        x_centre = 0.5 * (lo + hi);
        ax.xlim(lo, hi);
        ax.ylim(-10.0, 10.0);
    }
    void grow(int n = 1)
    {
        for (int i = 0; i < n; ++i, ++next)
            s.append(static_cast<float>(next), static_cast<float>(next % 7));
    }

    // Draws a frame and compares every draw of the series with its samples.
    void draw(const char* step)
    {
        SCOPED_TRACE(step);
        backend.draws.clear();
        backend.written.clear();
        renderer.render_figure_content(fig);
        const auto draws = backend.series_draws();
        ASSERT_FALSE(draws.empty());
        for (const auto& d : draws)
        {
            const auto points = drawn_points(backend, d);
            ASSERT_EQ(points.size(), s.point_count());
            for (size_t i = 0; i < points.size(); ++i)
            {
                ASSERT_NEAR(points[i][0], s.x_at(i) + s.x_offset() - x_centre, 1e-3) << i;
                ASSERT_NEAR(points[i][1], s.y_at(i) + s.y_offset(), 1e-3) << i;
            }
        }
    }
    // The frame wrote only the `n` newest points.
    void expect_added(size_t n)
    {
        ASSERT_EQ(backend.written.size(), 1u);
        EXPECT_EQ(backend.written[0].second, n);
        EXPECT_GT(backend.written[0].first, 0u);
    }
    void expect_all_written()
    {
        ASSERT_GE(backend.written.size(), 1u);
        EXPECT_EQ(backend.written[0], (std::pair<size_t, size_t>{0, s.point_count()}));
    }

    static S& make(Axes& ax)
    {
        if constexpr (std::is_same_v<S, LineSeries>)
            return ax.line();
        else
            return ax.scatter();
    }

    Figure           fig{{.width = 1200, .height = 800}};
    Axes&            ax       = fig.subplot(1, 1, 1);
    S&               s        = make(ax);
    int              next     = 0;
    double           x_centre = 0.0;
    StreamBackend    backend;
    ui::ThemeManager theme;
    Renderer         renderer{backend, theme};
};

using StreamedTypes = ::testing::Types<LineSeries, ScatterSeries>;
TYPED_TEST_SUITE(StreamedSeries, StreamedTypes);

}   // namespace

// Room for more is made when the data grows, not for every plot.
TYPED_TEST(StreamedSeries, ABufferHasRoomOnlyForDataThatGrows)
{
    const auto points = [&]
    { return this->backend.sizes.at(this->backend.series_draws().at(0).buffer) / 8; };
    this->draw("first");
    EXPECT_EQ(points(), 100u);
    this->draw("again");
    EXPECT_EQ(points(), 100u);
    this->grow(1);
    this->draw("one more");
    EXPECT_EQ(points(), 202u);
    this->grow(101);
    this->draw("up to the end");
    EXPECT_EQ(points(), 202u);
}

TYPED_TEST(StreamedSeries, AppendsUploadOnlyTheNewPoints)
{
    this->draw("first");
    this->expect_all_written();
    this->grow(1);
    this->draw("the first growth makes room");
    this->expect_all_written();
    for (int i = 0; i < 5; ++i)
    {
        this->grow(3);
        this->draw("append");
        this->expect_added(3);
    }
    this->draw("no change");
    EXPECT_TRUE(this->backend.written.empty());

    // A view that follows the data keeps the points where they are.
    this->view(-30.0, 1010.0);
    this->grow(2);
    this->draw("append and pan");
    this->expect_added(2);

    if constexpr (std::is_same_v<TypeParam, LineSeries>)   // the others keep all points
    {
        this->s.erase_before(20.0f);
        this->draw("drop the oldest");
        ASSERT_EQ(this->s.x_at(0), 20.0);
        EXPECT_TRUE(this->backend.written.empty());
        this->grow(4);
        this->s.erase_before(24.0f);
        this->draw("drop and append");
        this->expect_added(4);
    }

    this->grow(1);
    this->s.append(950.123456789, 1.0);   // the first double
    this->draw("append a double");
    this->expect_added(2);

    // No room behind the points: they move to the start of the buffer.
    this->grow(300);
    this->draw("larger than the buffer");
    this->expect_all_written();
}

TYPED_TEST(StreamedSeries, AWindowOverTheStreamWritesItAllOnlyWhenTheBufferIsFull)
{
    if constexpr (!std::is_same_v<TypeParam, LineSeries>)
        GTEST_SKIP() << "only lines drop samples";
    this->draw("first");
    int all = 0;
    for (int i = 0; i < 80; ++i)
    {
        this->grow(10);
        this->s.trim_to_max_points(100);
        this->draw("window");
        ASSERT_EQ(this->backend.written.size(), 1u);
        all += this->backend.written[0].second == 100 ? 1 : 0;
    }
    EXPECT_LE(all, 8) << "once per 100 new points";
    EXPECT_GE(all, 1);
}

TYPED_TEST(StreamedSeries, OtherChangesUploadEveryPoint)
{
    auto& s     = this->s;
    auto  check = [&](const char* step, auto&& change)
    {
        this->grow(2);
        this->draw("before");
        change();
        this->draw(step);
        this->expect_all_written();
    };
    this->draw("first");
    check("y of a point", [&] { s.set_point_y(5, 9.0f); });
    check("x of a point", [&] { s.set_point_x(5, 5.25f); });
    if constexpr (std::is_same_v<TypeParam, LineSeries>)
    {
        check("fewer at the end", [&] { s.erase_after(static_cast<float>(this->next - 10)); });
        check("fewer, then more at the end",
              [&]
              {
                  s.erase_after(static_cast<float>(this->next - 10));
                  this->grow(30);
              });
    }
    check("x offset", [&] { s.x_offset(3.0); });
    check("y offset", [&] { s.y_offset(-2.0); });
    check("same number of new samples",
          [&]
          {
              const size_t       n = s.point_count();
              std::vector<float> x(n);
              std::iota(x.begin(), x.end(), 100.0f);
              s.set_x(x);
              s.set_y(std::vector<float>(n, 4.0f));
          });
    check("only y replaced",
          [&]
          {
              s.trim_to_max_points(50);
              s.set_y(std::vector<float>(s.point_count(), 3.0f));
          });
    // Too far from where the points were uploaded for floats.
    check("zoomed in elsewhere",
          [&]
          {
              s.x_offset(0.0);
              s.set_x(std::vector<float>(s.point_count(), 900.0f));
              this->draw("moved");
              this->view(899.0, 901.0);
          });
}

TEST(SeriesDraws, StreamedLinesAndMarkersFollowTheirStyle)
{
    struct Line : StreamedSeries<LineSeries>
    {
        void TestBody() override {}
        void run()
        {
            s.marker_style(MarkerStyle::Circle);
            draw("line and markers");
            ASSERT_EQ(backend.series_draws().size(), 2u);
            grow(1);
            draw("the first growth makes room");
            grow(3);
            s.erase_before(5.0f);
            draw("line and markers, append");
            expect_added(3);
            s.marker_style(MarkerStyle::None).line_style(LineStyle::Dashed);
            draw("dashed");
            grow(3);
            s.erase_before(8.0f);
            draw("dashed, append");
            s.line_style(LineStyle::Solid);
            draw("solid");
            grow(3);
            draw("solid, append");
            expect_added(3);
            s.clear_dirty();
        }
    };
    Line line;
    line.run();

    struct Scatter : StreamedSeries<ScatterSeries>
    {
        void TestBody() override {}
        void run()
        {
            draw("one colour");
            const std::vector<float> values(s.point_count(), 1.0f);
            s.color_values(values).colormap(ColormapType::Viridis);
            draw("colormap");
            grow(3);
            draw("more points than values");
            grow(3);
            draw("one colour, append");
            expect_added(3);
        }
    };
    Scatter scatter;
    scatter.run();
}

// Two renderers show one figure (two windows, or a window and an export): each
// uploads the series and every later change, although the first one to do so
// clears the series' dirty flag.
TEST(SeriesDraws, EveryRendererUploadsWhatChanged)
{
    for (const bool three_d : {false, true})
    {
        SCOPED_TRACE(three_d);
        Figure      fig({.width = 400, .height = 300});
        LineSeries* line = nullptr;
        if (three_d)
            fig.subplot3d(1, 1, 1).scatter3d(kX, kY, kUp);
        else
            line = &fig.subplot(1, 1, 1).line(kX, kY);
        fig.legend().visible = false;
        fig.compute_layout();

        ui::ThemeManager theme;
        DrawLogBackend   backends[2];
        Renderer         first{backends[0], theme};
        Renderer         second{backends[1], theme};
        ASSERT_TRUE(first.init());
        ASSERT_TRUE(second.init());
        first.render_figure_content(fig);
        second.render_figure_content(fig);
        EXPECT_EQ(backends[0].draws.size(), backends[1].draws.size());
        if (!line)
            continue;
        ASSERT_EQ(backends[1].series_draws().size(), backends[0].series_draws().size());
        ASSERT_FALSE(backends[1].series_draws().empty());

        line->append(6.0f, 3.0f);
        for (DrawLogBackend& backend : backends)
            backend.draws.clear();
        first.render_figure_content(fig);
        second.render_figure_content(fig);
        ASSERT_FALSE(backends[0].series_draws().empty());
        ASSERT_FALSE(backends[1].series_draws().empty());
        EXPECT_EQ(backends[1].series_draws()[0].vertices, backends[0].series_draws()[0].vertices);

        // Nothing changed: nothing is uploaded again.
        const std::string before[] = {backends[0].uploads, backends[1].uploads};
        first.render_figure_content(fig);
        second.render_figure_content(fig);
        const auto uploads = [](const std::string& log)
        { return std::count(log.begin(), log.end(), '\n'); };
        EXPECT_EQ(uploads(backends[0].uploads) - uploads(before[0]),
                  uploads(backends[1].uploads) - uploads(before[1]));
    }
}

// The coverage image of a dense line is made from the samples, not from what the
// buffer holds.
TEST(SeriesDraws, ADenseStreamedLineKeepsItsImage)
{
    auto image = [](bool streamed)
    {
        Figure             fig({.width = 400, .height = 300});
        auto&              ax = fig.subplot(1, 1, 1);
        std::vector<float> x(60'000);
        std::vector<float> y(x.size());
        for (size_t i = 0; i < x.size(); ++i)
        {
            x[i] = static_cast<float>(i);
            y[i] = std::sin(static_cast<float>(i) * 0.37f);
        }
        auto& line = ax.line().dense_mode(DenseLineMode::Density);
        ax.xlim(0.0, 60'000.0);
        ax.ylim(-2.0, 2.0);
        fig.legend().visible = false;
        fig.compute_layout();
        StreamBackend    backend;
        ui::ThemeManager theme;
        Renderer         renderer{backend, theme};
        EXPECT_TRUE(renderer.init());
        const size_t start = streamed ? 50'000 : x.size();
        line.set_x(std::span(x).first(start));
        line.set_y(std::span(y).first(start));
        renderer.render_figure_content(fig);
        for (size_t i = start; i < x.size(); ++i)
            line.append(x[i], y[i]);
        line.erase_before(20'000.0f);
        renderer.render_figure_content(fig);
        return backend.image;
    };
    const auto expected = image(false);
    ASSERT_FALSE(expected.empty());
    EXPECT_TRUE(image(true) == expected);
}
