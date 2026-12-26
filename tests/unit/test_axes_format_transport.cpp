// Axis scale, date-time mode, legend position and bar category names travel
// over multiproc IPC (document + diff ops) and through the workspace / figure
// files (optional keys and chunks: older files still load).

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "daemon/figure_store.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "ipc/axes_format_state.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{

// A figure with every field set away from its default.
std::unique_ptr<Figure> make_figure()
{
    auto  fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    auto& ax  = fig->subplot(1, 2, 1);
    ax.plot(std::vector<float>{1, 10, 100}, std::vector<float>{1, 2, 3});
    ax.xscale(ScaleType::Log10);
    ax.yscale(ScaleType::Sqrt);
    ax.xaxis_datetime(false);
    ax.yaxis_datetime(true);
    auto& bx = fig->subplot(1, 2, 2);
    bx.bar(std::vector<std::string>{"alpha", "beta", "gamma"}, std::vector<float>{1, 2, 3});
    bx.xaxis_datetime(true);
    bx.bar_mode(BarMode::Stacked);
    fig->legend().position = LegendPosition::OutsideRight;
    return fig;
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

void expect_restored(const Figure& fig)
{
    ASSERT_EQ(fig.axes().size(), 2u);
    const Axes& a = *fig.axes()[0];
    EXPECT_EQ(a.xscale(), ScaleType::Log10);
    EXPECT_EQ(a.yscale(), ScaleType::Sqrt);
    EXPECT_FALSE(a.xaxis_datetime());
    EXPECT_TRUE(a.yaxis_datetime());
    EXPECT_EQ(a.bar_mode(), BarMode::Grouped);
    const Axes& b = *fig.axes()[1];
    EXPECT_TRUE(b.xaxis_datetime());
    EXPECT_EQ(b.bar_mode(), BarMode::Stacked);
    ASSERT_EQ(b.series().size(), 1u);
    auto* bar = dynamic_cast<const BarSeries*>(b.series()[0].get());
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->categories(), std::vector<std::string>({"alpha", "beta", "gamma"}));
    EXPECT_EQ(fig.legend().position, LegendPosition::OutsideRight);
}

std::string temp_path(const char* name)
{
    return (std::filesystem::temp_directory_path() / name).string();
}

}   // namespace

TEST(AxesFormatTransport, DocumentRoundTripRebuildsTheWindowFigure)
{
    auto       fig = make_figure();
    const auto doc = doc::capture_document(*fig);
    ASSERT_EQ(doc.axes.size(), 2u);
    const auto* st = doc.axes[0]->axes.AsAxesState();
    ASSERT_NE(st, nullptr);
    EXPECT_EQ(st->xscale, doc::fb::ScaleType::Log10);
    EXPECT_EQ(st->yscale, doc::fb::ScaleType::Sqrt);
    EXPECT_FALSE(st->x_datetime);
    EXPECT_TRUE(st->y_datetime);
    EXPECT_EQ(doc.figure->legend_position, doc::fb::LegendPosition::OutsideRight);
    ASSERT_EQ(doc.series.size(), 2u);
    const auto* bst = doc.series[1]->kind.AsBarState();
    ASSERT_NE(bst, nullptr);
    ASSERT_EQ(bst->categories.size(), 3u);

    const Figure live = rebuild(*fig);
    expect_restored(live);
}

TEST(AxesFormatTransport, PropertyChangesUpdateTheDaemonModel)
{
    daemon::FigureStore model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t idx = 0;
    model.add_series_with_diff(fid, "bars", "bar", 0, idx);
    // The series needs its data before its kind properties (categories).
    std::string why;
    int         code = 0;
    ASSERT_TRUE(model.set_series_samples(fid,
                                         0,
                                         test::samples_of<BarSeries>(
                                             [](BarSeries& s)
                                             {
                                                 const std::vector<float> p{0.f, 1.f, 2.f},
                                                     h{1.f, 1.f, 1.f};
                                                 s.set_data(p, h);
                                             }),
                                         &why,
                                         &code));

    ASSERT_TRUE(test::set_axis_format(model, fid, 0, static_cast<int>(ScaleType::Log2), -1, -1, 1));
    ASSERT_TRUE(test::set_bar_mode(model, fid, 0, static_cast<int>(BarMode::Overlay)));
    doc::fb::FigureStateT fst;
    fst.legend_position = static_cast<doc::fb::LegendPosition>(LegendPosition::TopLeft);
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::Figure,
                                0,
                                {static_cast<uint16_t>(doc::FigureProp::LegendPosition)},
                                doc::encode(fst)));
    doc::fb::BarStateT bst;
    bst.categories = {"a", "", "c d"};
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::SeriesKind,
                                idx,
                                {static_cast<uint16_t>(doc::BarProp::Categories)},
                                doc::encode(bst)));

    const auto d = test::doc_of(model, fid);
    ASSERT_TRUE(d.has_value());
    ASSERT_EQ(d->axes.size(), 1u);
    const auto* st = d->axes[0]->axes.AsAxesState();
    ASSERT_NE(st, nullptr);
    EXPECT_EQ(st->xscale, doc::fb::ScaleType::Log2);
    EXPECT_TRUE(st->y_datetime);
    EXPECT_FALSE(st->x_datetime);
    EXPECT_EQ(st->bar_mode, doc::fb::BarMode::Overlay);
    EXPECT_EQ(d->figure->legend_position, doc::fb::LegendPosition::TopLeft);
    ASSERT_EQ(d->series.size(), 1u);
    const auto* rbar = d->series[idx]->kind.AsBarState();
    ASSERT_NE(rbar, nullptr);
    EXPECT_EQ(rbar->categories, (std::vector<std::string>{"a", "", "c d"}));
}

TEST(AxesFormatTransport, MalformedOpsAreRejected)
{
    std::vector<std::string> names;
    ipc::DiffOp              op = ipc::make_series_categories_op(1, 0, 0, {"x", "y"});
    op.f1                       = 3;   // count does not match the names
    EXPECT_FALSE(ipc::categories_from_op(op, names));
    op.f1 = -1;
    EXPECT_FALSE(ipc::categories_from_op(op, names));
    EXPECT_EQ(ipc::scale_from_wire(42), ScaleType::Linear);
    EXPECT_EQ(ipc::legend_position_from_wire(99), LegendPosition::Best);
    EXPECT_EQ(ipc::bar_mode_from_wire(7), BarMode::Grouped);
    EXPECT_EQ(ipc::bar_mode_from_wire(-1), BarMode::Grouped);
}

TEST(AxesFormatTransport, WorkspaceJsonRoundTrip)
{
    auto                 fig = make_figure();
    std::vector<Figure*> figs{fig.get()};
    const auto           data = Workspace::capture(figs, 0, "night", true, 320.0f, false);
    const std::string    path = temp_path("spectra_axes_format_ws.spectra");
    ASSERT_TRUE(Workspace::save(path, data));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(path, loaded));
    ASSERT_EQ(loaded.figures.size(), 1u);
    EXPECT_EQ(loaded.figures[0].legend_position, static_cast<int>(LegendPosition::OutsideRight));

    // Apply onto a fresh figure with the same layout and a plain bar series.
    Figure fresh({.width = 640, .height = 480});
    fresh.subplot(1, 2, 1).plot(std::vector<float>{1, 2}, std::vector<float>{1, 2});
    fresh.subplot(1, 2, 2).bar(std::vector<float>{0, 1, 2}, std::vector<float>{1, 2, 3});
    std::vector<Figure*> targets{&fresh};
    ASSERT_TRUE(Workspace::apply(loaded, targets));
    expect_restored(fresh);
    std::filesystem::remove(path);
}

TEST(AxesFormatTransport, WorkspaceWithoutNewKeysLeavesFigureAlone)
{
    auto                 fig = make_figure();
    std::vector<Figure*> figs{fig.get()};
    auto                 data = Workspace::capture(figs, 0, "night", true, 320.0f, false);
    const std::string    path = temp_path("spectra_axes_format_old.spectra");
    ASSERT_TRUE(Workspace::save(path, data));

    // Strip the new keys, as an older build would have written the file.
    std::string json;
    {
        std::ifstream in(path);
        json.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::string        out;
    std::istringstream lines(json);
    for (std::string line; std::getline(lines, line);)
    {
        if (line.find("\"legend_position\"") != std::string::npos
            || line.find("\"categories\"") != std::string::npos)
            continue;
        out += line + "\n";
    }
    {
        std::ofstream o(path, std::ios::trunc);
        o << out;
    }
    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(path, loaded));
    EXPECT_EQ(loaded.figures[0].legend_position, -1);

    Figure fresh({.width = 640, .height = 480});
    fresh.legend().position = LegendPosition::BottomLeft;
    fresh.subplot(1, 2, 1);
    fresh.subplot(1, 2, 2)
        .bar(std::vector<float>{0, 1}, std::vector<float>{1, 2})
        .categories({"kept", "names"});
    std::vector<Figure*> targets{&fresh};
    ASSERT_TRUE(Workspace::apply(loaded, targets));
    EXPECT_EQ(fresh.legend().position, LegendPosition::BottomLeft);
    auto* bar = dynamic_cast<const BarSeries*>(fresh.axes()[1]->series()[0].get());
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->categories(), std::vector<std::string>({"kept", "names"}));
    std::filesystem::remove(path);
}

TEST(AxesFormatTransport, BinaryFigureFileRoundTrip)
{
    auto              fig  = make_figure();
    const std::string path = temp_path("spectra_axes_format_fig.spectra");
    ASSERT_TRUE(FigureSerializer::save(path, *fig));
    Figure loaded({.width = 640, .height = 480});
    ASSERT_TRUE(FigureSerializer::load(path, loaded));
    expect_restored(loaded);
    std::filesystem::remove(path);
}

// "Keep Y Fitted" stays on in every kind of saved figure, with the way the
// axis runs.
TEST(AxesFormatTransport, KeptYIsSaved)
{
    Figure fig({.width = 640, .height = 480});
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.plot(std::vector<float>{0, 1, 2, 3}, std::vector<float>{0, 10, 20, 1000});
    ax.xlim(0.0, 2.0);
    ax.ylim(5.0, 1.0);
    ax.keep_y_fitted(true);
    const AxisLimits y = ax.y_limits();
    ASSERT_GT(y.min, y.max);
    ASSERT_LT(y.min, 30.0);
    const auto expect_kept = [&y](const Figure& f)
    {
        ASSERT_FALSE(f.axes().empty());
        const Axes& a = *f.axes()[0];
        EXPECT_TRUE(a.keep_y_fitted());
        EXPECT_NEAR(a.y_limits().min, y.min, 1e-9);
        EXPECT_NEAR(a.y_limits().max, y.max, 1e-9);
    };
    expect_kept(rebuild(fig));

    std::stringstream file;
    ASSERT_TRUE(FigureSerializer::save(file, fig));
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(file, loaded));
    expect_kept(loaded);

    std::vector<Figure*> figs{&fig};
    const std::string    json =
        Workspace::serialize_json(Workspace::capture(figs, 0, "night", true, 320.0f, false));
    WorkspaceData data;
    ASSERT_TRUE(Workspace::deserialize_json(json, data));
    Figure fresh({.width = 640, .height = 480});
    fresh.subplot(1, 1, 1).plot(std::vector<float>{0, 1, 2, 3},
                                std::vector<float>{0, 10, 20, 1000});
    std::vector<Figure*> targets{&fresh};
    ASSERT_TRUE(Workspace::apply(data, targets));
    expect_kept(fresh);
}
