// Multiproc document fidelity: what a window rebuilds from a figure's
// document and samples must match the in-process figure — subplot placement,
// statistical series with their fills, and the figure-wide series index
// used by STATE_DIFF ops.

#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <memory>
#include <random>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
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
#include <typeinfo>
#include <vector>

#include "daemon/figure_store.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "ipc/figure_document.hpp"
#include "support/series_samples.hpp"

using namespace spectra;

namespace
{

std::vector<float> normal_samples(float mean, float sd, int n, unsigned seed)
{
    std::mt19937                    rng(seed);
    std::normal_distribution<float> dist(mean, sd);
    std::vector<float>              v(static_cast<size_t>(n));
    for (auto& x : v)
        x = dist(rng);
    return v;
}

// A window rebuilds the figure from its document and samples.
Figure rebuild(const Figure& fig)
{
    const auto                                     doc = doc::capture_document(fig);
    std::vector<std::vector<std::vector<uint8_t>>> samples;
    for (const Series* s : doc::document_series(fig))
        samples.push_back(doc::encode_samples(*s));
    Figure dst;
    EXPECT_TRUE(doc::apply_document(doc, dst, test::fill_from(samples)));
    return dst;
}

void expect_spans_eq(std::span<const float> a, std::span<const float> b, const char* what)
{
    ASSERT_EQ(a.size(), b.size()) << what;
    for (size_t i = 0; i < a.size(); ++i)
    {
        if (std::isnan(a[i]))
            EXPECT_TRUE(std::isnan(b[i])) << what << "[" << i << "]";
        else
            EXPECT_FLOAT_EQ(a[i], b[i]) << what << "[" << i << "]";
    }
}

}   // namespace

// ─── Subplots: axes placement ───────────────────────────────────────────────

TEST(MultiprocSnapshot, SubplotSeriesCarryTheirAxesIndex)
{
    Figure             fig({.width = 800, .height = 600});
    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    for (int i = 1; i <= 4; ++i)
    {
        auto& ax = fig.subplot(2, 2, i);
        ax.line(x, x).label("line" + std::to_string(i));
        if (i == 3)
            ax.scatter(x, x).label("dots3");
    }

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 4u);
    ASSERT_EQ(doc.series.size(), 5u);
    const uint32_t expected_axes[] = {0, 1, 2, 2, 3};
    for (size_t k = 0; k < doc.series.size(); ++k)
        EXPECT_EQ(doc.series[k]->axes, expected_axes[k]) << doc.series[k]->series->label;

    // The window puts each series (and so its legend entry) in its own subplot.
    const Figure live = rebuild(fig);
    ASSERT_EQ(live.axes().size(), 4u);
    EXPECT_EQ(live.axes()[0]->series().size(), 1u);
    EXPECT_EQ(live.axes()[1]->series().size(), 1u);
    ASSERT_EQ(live.axes()[2]->series().size(), 2u);
    EXPECT_EQ(live.axes()[3]->series().size(), 1u);
    EXPECT_EQ(live.axes()[1]->series()[0]->label(), "line2");
    EXPECT_EQ(live.axes()[2]->series()[1]->label(), "dots3");
    EXPECT_EQ(live.axes()[3]->series()[0]->label(), "line4");
}

TEST(MultiprocSnapshot, DocumentSeriesUseFigureWideIndex)
{
    Figure             fig;
    std::vector<float> x = {0.0f, 1.0f};
    fig.subplot(1, 2, 1).line(x, x);
    fig.subplot(1, 2, 1).line(x, x);
    fig.subplot(1, 2, 2).scatter(x, x);

    // The document walks the figure in one order: every series with the grid
    // cell it sits in and its figure-wide position.
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series.size(), 3u);
    std::vector<std::pair<uint32_t, uint32_t>> seen;
    for (size_t k = 0; k < doc.series.size(); ++k)
        seen.emplace_back(doc.series[k]->axes, static_cast<uint32_t>(k));
    ASSERT_EQ(seen.size(), 3u);
    EXPECT_EQ(seen[0], std::make_pair(0u, 0u));
    EXPECT_EQ(seen[1], std::make_pair(0u, 1u));
    EXPECT_EQ(seen[2], std::make_pair(1u, 2u));
}

TEST(MultiprocSnapshot, Mixed2DAnd3DSubplotsKeepTheirSlots)
{
    Figure             fig;
    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    fig.subplot3d(1, 3, 1).scatter3d(x, x, x).label("cloud");
    fig.subplot(1, 3, 2).line(x, x).label("trace");
    std::vector<float> gx = {0.0f, 1.0f, 2.0f};
    std::vector<float> gy = {0.0f, 1.0f};
    std::vector<float> gz = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    fig.subplot3d(1, 3, 3).surface(gx, gy, gz).label("surf");

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 3u);
    ASSERT_TRUE(doc.axes[0]->axes.AsAxes3DState() != nullptr);
    ASSERT_TRUE(doc.axes[1]->axes.AsAxesState() != nullptr);
    ASSERT_TRUE(doc.axes[2]->axes.AsAxes3DState() != nullptr);
    ASSERT_EQ(doc.series.size(), 3u);
    for (size_t k = 0; k < doc.series.size(); ++k)
        EXPECT_EQ(doc.series[k]->axes, static_cast<uint32_t>(k));

    const Figure         live  = rebuild(fig);
    bool                 cloud = false;
    bool                 trace = false;
    const SurfaceSeries* surf  = nullptr;
    live.for_each_axes(
        [&](AxesBase* ax)
        {
            for (const auto& s : ax->series())
            {
                if (dynamic_cast<const ScatterSeries3D*>(s.get()))
                    cloud = true;
                if (dynamic_cast<const LineSeries*>(s.get()))
                    trace = true;
                if (const auto* c = dynamic_cast<const SurfaceSeries*>(s.get()))
                    surf = c;
            }
        });
    EXPECT_TRUE(cloud);
    EXPECT_TRUE(trace);
    ASSERT_NE(surf, nullptr);
    expect_spans_eq(surf->z_values(), gz, "surface z");
}

// ─── Statistical series ─────────────────────────────────────────────────────

TEST(MultiprocSnapshot, StatsSeriesRebuildWithFills)
{
    const auto a = normal_samples(50.0f, 12.0f, 300, 1);
    const auto b = normal_samples(65.0f, 8.0f, 300, 2);
    const auto c = normal_samples(40.0f, 18.0f, 300, 3);

    Figure fig({.width = 1000, .height = 800});
    auto&  box = fig.subplot(2, 2, 1).box_plot();
    box.add_box(1.0f, a).add_box(2.0f, b).add_box(3.0f, c);
    box.label("Scores").color({0.15f, 0.78f, 0.75f, 1.0f}).box_width(0.5f).gradient(true);
    box.notched(true);

    auto& vn = fig.subplot(2, 2, 2).violin();
    vn.add_violin(1.0f, a).add_violin(2.0f, b);
    vn.label("Density").violin_width(0.7f).resolution(60).show_box(false);

    auto& hist = fig.subplot(2, 2, 3).histogram(a, 35);
    hist.label("Hist").gradient(false).cumulative(true);

    std::vector<float> months  = {1, 2, 3, 4};
    std::vector<float> revenue = {42, 58, 35, 72};
    auto&              bars    = fig.subplot(2, 2, 4).bar(months, revenue);
    bars.label("Revenue").bar_width(0.6f).baseline(5.0f).orientation(BarOrientation::Horizontal);

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series.size(), 4u);

    const Figure live = rebuild(fig);
    ASSERT_EQ(live.axes().size(), 4u);
    for (size_t k = 0; k < 4; ++k)
        ASSERT_EQ(live.axes()[k]->series().size(), 1u);

    const auto* rbox = dynamic_cast<const BoxPlotSeries*>(live.axes()[0]->series()[0].get());
    ASSERT_NE(rbox, nullptr);
    EXPECT_EQ(rbox->label(), "Scores");
    EXPECT_FLOAT_EQ(rbox->box_width(), 0.5f);
    EXPECT_TRUE(rbox->notched());
    EXPECT_TRUE(rbox->gradient());
    ASSERT_EQ(rbox->stats().size(), 3u);
    EXPECT_EQ(rbox->stats()[2].count, box.stats()[2].count);
    expect_spans_eq(rbox->fill_verts(), box.fill_verts(), "box fill");
    expect_spans_eq(rbox->x_data(), box.x_data(), "box outline x");
    expect_spans_eq(rbox->outlier_y(), box.outlier_y(), "box outliers");
    EXPECT_GT(rbox->fill_vertex_count(), 0u);

    const auto* rvn = dynamic_cast<const ViolinSeries*>(live.axes()[1]->series()[0].get());
    ASSERT_NE(rvn, nullptr);
    EXPECT_EQ(rvn->resolution(), 60);
    EXPECT_FALSE(rvn->show_box());
    expect_spans_eq(rvn->fill_verts(), vn.fill_verts(), "violin fill");
    expect_spans_eq(rvn->y_data(), vn.y_data(), "violin outline y");
    EXPECT_GT(rvn->fill_vertex_count(), 0u);

    const auto* rh = dynamic_cast<const HistogramSeries*>(live.axes()[2]->series()[0].get());
    ASSERT_NE(rh, nullptr);
    EXPECT_EQ(rh->bins(), 35);
    EXPECT_TRUE(rh->cumulative());
    EXPECT_FALSE(rh->gradient());
    expect_spans_eq(rh->bin_counts(), hist.bin_counts(), "hist counts");
    expect_spans_eq(rh->fill_verts(), hist.fill_verts(), "hist fill");
    EXPECT_GT(rh->fill_vertex_count(), 0u);

    const auto* rb = dynamic_cast<const BarSeries*>(live.axes()[3]->series()[0].get());
    ASSERT_NE(rb, nullptr);
    EXPECT_EQ(rb->label(), "Revenue");
    EXPECT_FLOAT_EQ(rb->bar_width(), 0.6f);
    EXPECT_FLOAT_EQ(rb->baseline(), 5.0f);
    EXPECT_EQ(rb->orientation(), BarOrientation::Horizontal);
    expect_spans_eq(rb->fill_verts(), bars.fill_verts(), "bar fill");
    EXPECT_GT(rb->fill_vertex_count(), 0u);
}

TEST(MultiprocSnapshot, StatFillStyleTravelsWithTheDocument)
{
    const auto a = normal_samples(50.0f, 12.0f, 200, 4);

    Figure fig({.width = 800, .height = 600});
    auto&  box = fig.subplot(2, 2, 1).box_plot();
    box.add_box(1.0f, a);
    box.fill_alpha(0.5f).edge_width(2.0f).edge_color(Color{0.1f, 0.2f, 0.3f, 1.0f});
    auto& vn = fig.subplot(2, 2, 2).violin();
    vn.add_violin(1.0f, a);
    vn.edge_width(0.0f);
    auto& hist = fig.subplot(2, 2, 3).histogram(a, 12);
    hist.fill_alpha(0.25f);
    std::vector<float> pos = {1, 2}, h = {3, 4};
    fig.subplot(2, 2, 4).bar(pos, h);   // default style

    const Figure live = rebuild(fig);
    ASSERT_EQ(live.axes().size(), 4u);
    for (size_t k = 0; k < 4; ++k)
        ASSERT_EQ(live.axes()[k]->series().size(), 1u);

    const auto* rbox = dynamic_cast<const BoxPlotSeries*>(live.axes()[0]->series()[0].get());
    ASSERT_NE(rbox, nullptr);
    EXPECT_FLOAT_EQ(rbox->fill_alpha(), 0.5f);
    EXPECT_FLOAT_EQ(rbox->edge_width(), 2.0f);
    ASSERT_TRUE(rbox->edge_color().has_value());
    EXPECT_FLOAT_EQ(rbox->edge_color()->b, 0.3f);
    EXPECT_EQ(rbox->stats().size(), 1u);

    const auto* rvn = dynamic_cast<const ViolinSeries*>(live.axes()[1]->series()[0].get());
    ASSERT_NE(rvn, nullptr);
    EXPECT_FLOAT_EQ(rvn->edge_width(), 0.0f);
    EXPECT_FALSE(rvn->edge_color().has_value());

    const auto* rh = dynamic_cast<const HistogramSeries*>(live.axes()[2]->series()[0].get());
    ASSERT_NE(rh, nullptr);
    EXPECT_FLOAT_EQ(rh->fill_alpha(), 0.25f);
    EXPECT_EQ(rh->raw_values().size(), a.size());

    const auto* rb = dynamic_cast<const BarSeries*>(live.axes()[3]->series()[0].get());
    ASSERT_NE(rb, nullptr);
    EXPECT_FLOAT_EQ(rb->fill_alpha(), STAT_DEFAULT_FILL_ALPHA);
    EXPECT_FALSE(rb->gradient());
}

TEST(MultiprocSnapshot, MalformedStatsPayloadKeepsSlot)
{
    daemon::FigureStore model;
    const auto          fid  = model.create_figure("stats");
    const auto          axes = model.add_axes(fid);
    uint32_t            sidx = 99;
    model.add_series_with_diff(fid, "bad", "bar", axes, sidx);
    EXPECT_EQ(sidx, 0u);
    model.add_series_with_diff(fid, "hostile_box", "box", axes, sidx);
    EXPECT_EQ(sidx, 1u);
    model.add_series_with_diff(fid, "after", "line", axes, sidx);
    EXPECT_EQ(sidx, 2u);

    // Buffers cut short: a bar whose counts run past it, and a box buffer
    // that stops early.  Both are refused.
    const std::vector<float> pos = {1.0f, 2.0f};
    const std::vector<float> h   = {3.0f, 4.0f};
    const auto good_bar = test::samples_of<BarSeries>([&](BarSeries& s) { s.set_data(pos, h); });
    const auto good_box = test::samples_of<BoxPlotSeries>(
        [](BoxPlotSeries& s) { s.add_box(1.0f, std::vector<float>{1.0f, 2.0f, 3.0f}); });
    ASSERT_FALSE(good_bar.empty());
    ASSERT_FALSE(good_box.empty());
    const std::vector<uint8_t> bad_bar(
        good_bar.begin(),
        good_bar.begin() + static_cast<ptrdiff_t>(good_bar.size()) / 2);
    const std::vector<uint8_t> bad_box(
        good_box.begin(),
        good_box.begin() + static_cast<ptrdiff_t>(good_box.size()) / 2);

    std::string why;
    int         code = 0;
    EXPECT_FALSE(model.set_series_samples(fid, 0, bad_bar, &why, &code));
    EXPECT_EQ(code, 400);
    EXPECT_FALSE(why.empty());
    EXPECT_FALSE(model.set_series_samples(fid, 1, bad_box, &why, &code));
    EXPECT_EQ(code, 400);

    // The slots are as they were (no data written), and the line after them
    // takes its own.
    EXPECT_EQ(model.series_type(fid, 0), "bar");
    EXPECT_EQ(model.series_type(fid, 1), "box");
    EXPECT_EQ(model.series_type(fid, 2), "line");
    const auto kept_bar = test::samples_in(model, fid, 0);
    ASSERT_TRUE(kept_bar.has_value());
    const auto* bar = kept_bar->samples.AsBarData();
    ASSERT_NE(bar, nullptr);
    EXPECT_TRUE(bar->positions.empty());
    EXPECT_TRUE(bar->heights.empty());
    const auto kept_box = test::samples_in(model, fid, 1);
    ASSERT_TRUE(kept_box.has_value());
    const auto* box = kept_box->samples.AsBoxPlotData();
    ASSERT_NE(box, nullptr);
    EXPECT_TRUE(box->boxes.empty());
    const std::vector<float> lx = {0.0f, 1.0f, 2.0f};
    const std::vector<float> ly = {0.5f, 1.5f, 0.5f};
    EXPECT_TRUE(model.set_series_samples(
        fid,
        2,
        test::samples_of<LineSeries>([&](LineSeries& s) { s.set_x(lx).set_y(ly); }),
        &why,
        &code));
    EXPECT_TRUE(test::samples_in(model, fid, 2).has_value());
}

// ─── 3D-type series in 2D axes and the reverse ──────────────────────────────

TEST(MultiprocSnapshot, MismatchedDimensionSeriesDoNotShiftLiveIndices)
{
    daemon::FigureStore model;
    const auto          fid = model.create_figure("mixed");
    model.set_grid(fid, 1, 2);
    const auto ax2d = model.add_axes(fid);
    const auto ax3d = model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, true);
    uint32_t   sidx = 99;

    auto add = [&](const char* type, uint32_t axes, const char* name)
    { model.add_series_with_diff(fid, name, type, axes, sidx); };
    add("line3d", ax2d, "stray3d");    // 0: 3D type in a 2D axes
    add("line", ax2d, "a");            // 1
    add("scatter3d", ax3d, "cloud");   // 2
    add("scatter", ax3d, "stray2d");   // 3: 2D type in a 3D axes
    add("scatter", ax2d, "b");         // 4
    add("line", 5, "no_axes");         // 5: axes does not exist
    add("surface", ax3d, "surf");      // 6

    // A series whose dimension does not match its axes keeps its slot: the
    // type stays, and no series is built for it.
    EXPECT_EQ(model.series_type(fid, 0), "line3d");
    EXPECT_EQ(model.series_type(fid, 3), "scatter");
    EXPECT_EQ(model.series_type(fid, 5), "line");

    const Figure* live = model.live_figure(fid);
    ASSERT_NE(live, nullptr);
    size_t          n_axes = 0;
    const AxesBase* ax_2d  = nullptr;
    const AxesBase* ax_3d  = nullptr;
    live->for_each_axes(
        [&](AxesBase* ax)
        {
            ++n_axes;
            if (dynamic_cast<const Axes*>(ax))
                ax_2d = ax;
            else
                ax_3d = ax;
        });
    ASSERT_EQ(n_axes, 2u);
    ASSERT_NE(ax_2d, nullptr);
    ASSERT_NE(ax_3d, nullptr);

    // The built series sit on their axes in order; the strays shift nothing.
    const auto& s2d = ax_2d->series();
    const auto& s3d = ax_3d->series();
    ASSERT_EQ(s2d.size(), 2u);
    ASSERT_EQ(s3d.size(), 2u);
    EXPECT_EQ(s2d[0]->label(), "a");
    EXPECT_EQ(s2d[1]->label(), "b");
    EXPECT_EQ(s3d[0]->label(), "cloud");
    EXPECT_EQ(s3d[1]->label(), "surf");

    // Samples for a slot no window builds are accepted and go nowhere.
    std::string why;
    int         code     = 0;
    const auto  line_buf = test::samples_of<LineSeries>(
        [](LineSeries& s)
        {
            const std::vector<float> x{0.0f, 1.0f}, y{0.0f, 1.0f};
            s.set_x(x).set_y(y);
        });
    EXPECT_TRUE(model.set_series_samples(fid, 0, line_buf, &why, &code));
    EXPECT_EQ(model.series_type(fid, 0), "line3d");
    ASSERT_EQ(ax_2d->series().size(), 2u);
    ASSERT_EQ(ax_3d->series().size(), 2u);
}

// Every series type reaches a window: the figure goes as its document
// (the backend's and an attached app's path) and the window builds it.
TEST(MultiprocSnapshot, EverySeriesTypeReachesAWindow)
{
    Figure                                       fig;
    auto&                                        a2 = fig.subplot(1, 2, 1);
    std::vector<float>                           x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float>                           y  = {1.0f, 0.0f, 2.0f, 1.0f};
    std::vector<float>                           img(16, 1.0f);
    std::map<std::string, const std::type_info*> sent;   // label -> type
    auto                                         add = [&](Series& s, const char* name)
    {
        s.label(name);
        sent[name] = &typeid(s);
    };
    add(a2.line(x, y), "LineSeries");
    add(a2.scatter(x, y), "ScatterSeries");
    add(a2.imshow(img, 4, 4), "ImageSeries");
    add(a2.contour(img, 4, 4, 3), "ContourSeries");
    add(a2.band(x, y, x), "BandSeries");
    add(a2.box_plot().add_box(1.0f, y), "BoxPlotSeries");
    add(a2.violin().add_violin(1.0f, y), "ViolinSeries");
    add(a2.histogram(y, 4), "HistogramSeries");
    add(a2.bar(x, y), "BarSeries");
    add(a2.stem(x, y), "StemSeries");
    add(a2.states(std::vector<double>{0.0, 1.0}, std::vector<std::string>{"A", "B"}),
        "StateSeries");
    add(a2.shapes().rect(0.0f, 0.0f, 1.0f, 1.0f), "ShapeSeries");
    add(a2.chunked_line().set_data(x, y), "ChunkedLineSeries");
    a2.series_mut().push_back(std::make_unique<CustomSeries>("plugin_type"));
    add(*a2.series_mut().back(), "CustomSeries");
    auto&                 a3  = fig.subplot3d(1, 2, 2);
    std::vector<float>    g   = {0.0f, 1.0f};
    std::vector<float>    z   = {0.0f, 1.0f, 1.0f, 0.0f};
    std::vector<float>    tri = {0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    add(a3.line3d(x, y, x), "LineSeries3D");
    add(a3.scatter3d(x, y, x), "ScatterSeries3D");
    add(a3.surface(g, g, z), "SurfaceSeries");
    add(a3.mesh(tri, idx), "MeshSeries");
    add(a3.shapes3d().sphere(0.0f, 0.0f, 0.0f, 1.0f), "ShapeSeries3D");

    // The window path: the figure goes as its document and samples, and the
    // window builds a new figure from them.
    const auto doc = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(doc.has_value());
    const std::unique_ptr<Figure> built = ipc::build_figure(*doc);
    ASSERT_NE(built, nullptr);

    std::map<std::string, const std::type_info*> got;   // label -> type
    for (const Series* s : ipc::figure_series(*built))
        got[s->label()] = &typeid(*s);

    EXPECT_EQ(got.size(), sent.size());
    for (const auto& [label, type] : sent)
    {
        const auto it = got.find(label);
        ASSERT_NE(it, got.end()) << "series " << label << " did not reach the window";
        EXPECT_EQ(*it->second, *type) << "series " << label << " arrived with a different type";
    }
}
