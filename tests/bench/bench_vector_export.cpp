// Benchmarks the SVG and PDF vector exporters through the public API only:
// how long SvgExporter::to_string / PdfExporter::to_string take to serialize
// a Figure, and how many bytes they produce.  Used to compare the vector
// exporters before/after a refactor.  Every figure is built once outside the
// timed loop; only the export call is timed.  With SPECTRA_VECTOR_DUMP set to
// a directory, every benchmark also writes its last iteration's output there.

#include <benchmark/benchmark.h>
#include <spectra/export.hpp>
#include <spectra/spectra.hpp>

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace
{

// y = sin over n points (same shape as the unit tests' data).
std::vector<float> make_sin_data(std::size_t n)
{
    std::vector<float> y(n);
    for (std::size_t i = 0; i < n; ++i)
        y[i] = std::sin(static_cast<float>(i) * 0.001f) * 100.0f;
    return y;
}

spectra::Figure make_line_figure(std::size_t n)
{
    spectra::Figure    fig({.width = 800, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(n);
    std::vector<float> y = make_sin_data(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = static_cast<float>(i);
    ax.line(x, y).label("sine");
    ax.title("Line");
    ax.xlabel("x");
    ax.ylabel("y");
    fig.compute_layout();
    return fig;
}

spectra::Figure make_scatter_figure(std::size_t n)
{
    spectra::Figure    fig({.width = 800, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(n);
    std::vector<float> y = make_sin_data(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = static_cast<float>(i);
    ax.scatter(x, y);
    ax.title("Scatter");
    ax.xlabel("x");
    ax.ylabel("y");
    fig.compute_layout();
    return fig;
}

// 1600x1200, 2x3 grid: line (with legend label), scatter, bar, histogram,
// imshow heatmap.  Contour is skipped: no contour API in the export tests.
spectra::Figure make_mixed_figure(std::size_t)
{
    spectra::Figure fig({.width = 1600, .height = 1200});

    std::vector<float> x(100);
    std::vector<float> y = make_sin_data(100);
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(i);

    auto& ax1 = fig.subplot(2, 3, 1);
    ax1.line(x, y).label("Line");
    ax1.title("Line");
    ax1.xlabel("x");
    ax1.ylabel("y");

    auto& ax2 = fig.subplot(2, 3, 2);
    ax2.scatter(x, y);
    ax2.title("Scatter");
    ax2.xlabel("x");
    ax2.ylabel("y");

    std::vector<float> p   = {1.0f, 2.0f, 3.0f};
    std::vector<float> hh  = {3.0f, 1.0f, 2.0f};
    auto&              ax3 = fig.subplot(2, 3, 3);
    ax3.bar(p, hh);
    ax3.title("Bar");
    ax3.xlabel("x");
    ax3.ylabel("y");

    std::vector<float> vals(100);
    for (std::size_t i = 0; i < vals.size(); ++i)
        vals[i] = std::sin(static_cast<float>(i) * 0.37f) * 10.0f + 50.0f;
    auto& ax4 = fig.subplot(2, 3, 4);
    ax4.histogram(vals, 20);
    ax4.title("Histogram");
    ax4.xlabel("x");
    ax4.ylabel("count");

    std::vector<float> img(32 * 32);
    for (std::size_t i = 0; i < img.size(); ++i)
        img[i] = static_cast<float>(i);
    auto& ax5 = fig.subplot(2, 3, 5);
    ax5.imshow(img, 32, 32);
    ax5.title("Heatmap");
    ax5.xlabel("x");
    ax5.ylabel("y");

    auto& ax6 = fig.subplot(2, 3, 6);
    ax6.title("Empty");
    ax6.xlabel("x");
    ax6.ylabel("y");

    fig.compute_layout();
    return fig;
}

// 3D surface on a 100x100 grid.
spectra::Figure make_surface_figure(std::size_t)
{
    spectra::Figure       fig({.width = 800, .height = 600});
    auto&                 ax = fig.subplot3d(1, 1, 1);
    constexpr std::size_t kN = 100;
    std::vector<float>    g(kN);
    std::vector<float>    zz(kN * kN);
    for (std::size_t i = 0; i < kN; ++i)
        g[i] = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(kN - 1);
    for (std::size_t j = 0; j < kN; ++j)
        for (std::size_t i = 0; i < kN; ++i)
            zz[j * kN + i] = std::sin(3.0f * g[i]) * std::cos(3.0f * g[j]);
    ax.surface(g, g, zz);
    ax.title("Surface 3D");
    fig.compute_layout();
    return fig;
}

// One 1200x900 figure, two subplots, exercising the export features the unit
// tests cover: legend with several entries, dashed/dotted line styles, a band
// (filled area), a colormapped scatter with colorbar, a text annotation with
// bbox/halo/rotation, grid, titles and axis labels.  Log-scale axes are not
// included: no such call appears in the export tests.
spectra::Figure make_features_figure(std::size_t)
{
    spectra::Figure fig({.width = 1200, .height = 900});

    const std::size_t  n = 100;
    std::vector<float> x(n);
    std::vector<float> y = make_sin_data(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = static_cast<float>(i);

    auto& ax1 = fig.subplot(1, 2, 1);
    ax1.grid(true);
    ax1.line(x, y).label("Solid");
    ax1.plot(x, y, "--").label("Dashed").width(2.0f);
    std::vector<float> lo(n), hi(n);
    for (std::size_t i = 0; i < n; ++i)
    {
        lo[i] = y[i] - 10.0f;
        hi[i] = y[i] + 10.0f;
    }
    ax1.band(x, lo, hi);
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i) / static_cast<float>(n - 1);
    ax1.scatter(x, y)
        .color_values(v)
        .colormap(spectra::ColormapType::Viridis)
        .colormap_range(0.0f, 1.0f);
    ax1.show_colorbar(true);
    ax1.text(x.back() * 0.6f, 60.0f, "peak").bbox(true).halo(true).rotation(30.0f);
    ax1.title("Features 1");
    ax1.xlabel("x");
    ax1.ylabel("y");

    auto& ax2 = fig.subplot(1, 2, 2);
    ax2.line(x, y).label("Panel two");
    ax2.plot(x, y, ":").width(2.0f);
    ax2.title("Features 2");
    ax2.xlabel("x");
    ax2.ylabel("y");

    fig.legend().position  = spectra::LegendPosition::TopLeft;
    fig.legend().font_size = 12.0f;
    fig.compute_layout();
    return fig;
}

// Dump mode: with SPECTRA_VECTOR_DUMP=<dir>, write the output to
// <dir>/<benchmark name with '/' replaced by '_'>.<ext>.  Called every
// iteration, so the last iteration's output is what remains on disk.
void maybe_dump(const benchmark::State& state, const std::string& ext, const std::string& out)
{
    const char* dir = std::getenv("SPECTRA_VECTOR_DUMP");
    if (dir == nullptr || dir[0] == '\0')
        return;
    std::string name = state.name();
    for (char& c : name)
        if (c == '/')
            c = '_';
    std::ofstream file(std::string(dir) + "/" + name + "." + ext, std::ios::binary);
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
}

template <class Exporter>
void run_export(benchmark::State& state, const spectra::Figure& fig, const char* ext)
{
    for (auto _ : state)
    {
        const std::string result = Exporter::to_string(fig);
        benchmark::DoNotOptimize(result);
        state.counters["bytes"] = result.size();
        maybe_dump(state, ext, result);
    }
}

}   // namespace

static void BM_Svg_Line(benchmark::State& state)
{
    run_export<spectra::SvgExporter>(state,
                                     make_line_figure(static_cast<std::size_t>(state.range(0))),
                                     "svg");
}
BENCHMARK(BM_Svg_Line)->Arg(1'000)->Arg(100'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);

static void BM_Pdf_Line(benchmark::State& state)
{
    run_export<spectra::PdfExporter>(state,
                                     make_line_figure(static_cast<std::size_t>(state.range(0))),
                                     "pdf");
}
BENCHMARK(BM_Pdf_Line)->Arg(1'000)->Arg(100'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);

static void BM_Svg_Scatter(benchmark::State& state)
{
    run_export<spectra::SvgExporter>(state,
                                     make_scatter_figure(static_cast<std::size_t>(state.range(0))),
                                     "svg");
}
BENCHMARK(BM_Svg_Scatter)->Arg(10'000)->Arg(100'000)->Unit(benchmark::kMillisecond);

static void BM_Pdf_Scatter(benchmark::State& state)
{
    run_export<spectra::PdfExporter>(state,
                                     make_scatter_figure(static_cast<std::size_t>(state.range(0))),
                                     "pdf");
}
BENCHMARK(BM_Pdf_Scatter)->Arg(10'000)->Arg(100'000)->Unit(benchmark::kMillisecond);

static void BM_Svg_Mixed(benchmark::State& state)
{
    run_export<spectra::SvgExporter>(state, make_mixed_figure(0), "svg");
}
BENCHMARK(BM_Svg_Mixed)->Unit(benchmark::kMillisecond);

static void BM_Pdf_Mixed(benchmark::State& state)
{
    run_export<spectra::PdfExporter>(state, make_mixed_figure(0), "pdf");
}
BENCHMARK(BM_Pdf_Mixed)->Unit(benchmark::kMillisecond);

static void BM_Svg_Surface3D(benchmark::State& state)
{
    run_export<spectra::SvgExporter>(state, make_surface_figure(0), "svg");
}
BENCHMARK(BM_Svg_Surface3D)->Unit(benchmark::kMillisecond);

static void BM_Pdf_Surface3D(benchmark::State& state)
{
    run_export<spectra::PdfExporter>(state, make_surface_figure(0), "pdf");
}
BENCHMARK(BM_Pdf_Surface3D)->Unit(benchmark::kMillisecond);

static void BM_Svg_Features(benchmark::State& state)
{
    run_export<spectra::SvgExporter>(state, make_features_figure(0), "svg");
}
BENCHMARK(BM_Svg_Features)->Unit(benchmark::kMillisecond);

static void BM_Pdf_Features(benchmark::State& state)
{
    run_export<spectra::PdfExporter>(state, make_features_figure(0), "pdf");
}
BENCHMARK(BM_Pdf_Features)->Unit(benchmark::kMillisecond);