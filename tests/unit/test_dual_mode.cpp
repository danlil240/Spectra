// Dual-mode behaviour: each scenario runs in-process and in server mode (the
// backend's FigureStore and window replicas), and every copy of the figure
// must equal the in-process one.  See dual_mode_harness.hpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/color.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>

#include "dual_mode_harness.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/y_axis_ops.hpp"
#include "ui/commands/undoable_property.hpp"

namespace spectra::test::dual
{
namespace
{

// The data every scenario plots with.
const std::vector<float>    X = {0.0f, 1.0f, 2.0f, 3.0f};
const std::vector<float>    Y = {1.0f, 0.0f, 2.0f, 1.0f};
const std::vector<float>    IMG(16, 1.0f);
const std::vector<float>    G   = {0.0f, 1.0f};
const std::vector<float>    Z   = {0.0f, 1.0f, 1.0f, 0.0f};
const std::vector<float>    TRI = {0.0f,
                                   0.0f,
                                   0.0f,
                                   0.0f,
                                   0.0f,
                                   1.0f,
                                   1.0f,
                                   0.0f,
                                   0.0f,
                                   0.0f,
                                   0.0f,
                                   1.0f,
                                   0.0f,
                                   1.0f,
                                   0.0f,
                                   0.0f,
                                   0.0f,
                                   1.0f};
const std::vector<uint32_t> IDX = {0, 1, 2};

SeriesSpec line_spec(std::string label)
{
    return {std::move(label), "line", [](AxesBase& a) -> Series& {
                return dynamic_cast<Axes&>(a).line(X, Y).color(colors::red);
            }};
}

SeriesSpec scatter_spec(std::string label)
{
    return {std::move(label), "scatter", [](AxesBase& a) -> Series& {
                return dynamic_cast<Axes&>(a).scatter(X, Y).color(colors::green);
            }};
}

SeriesSpec line3d_spec(std::string label)
{
    return {std::move(label), "line3d", [](AxesBase& a) -> Series& {
                return dynamic_cast<Axes3D&>(a).line3d(X, Y, X).color(colors::blue);
            }};
}

SeriesSpec scatter3d_spec(std::string label)
{
    return {std::move(label), "scatter3d", [](AxesBase& a) -> Series& {
                return dynamic_cast<Axes3D&>(a).scatter3d(X, Y, X).color(colors::magenta);
            }};
}

// A series of one type with a distinct colour, so the colour cycle stays out
// of both modes' figures.
SeriesSpec coloured(std::string                       label,
                    std::string                       client_type,
                    Color                             c,
                    std::function<Series&(AxesBase&)> make)
{
    return {std::move(label),
            std::move(client_type),
            [make = std::move(make), c](AxesBase& a) -> Series&
            {
                Series& s = make(a);
                s.color(c);
                return s;
            }};
}

// Every series type, with a distinct colour, reaches both modes alike.  The
// calls are MultiprocSnapshot.EverySeriesTypeReachesAWindow's, same data.
TEST(DualMode, EverySeriesType)
{
    Dual           d;
    const uint32_t ax2 = d.subplot(1, 2, 1);
    const uint32_t ax3 = d.subplot(1, 2, 2, true);
    d.expect_same("subplots");

    d.plot(ax2,
           coloured("LineSeries",
                    "line",
                    Color{0.90f, 0.10f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).line(X, Y); }));
    d.expect_same("LineSeries");
    d.plot(ax2,
           coloured("ScatterSeries",
                    "scatter",
                    Color{0.10f, 0.90f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).scatter(X, Y); }));
    d.expect_same("ScatterSeries");
    d.plot(
        ax2,
        coloured("ImageSeries",
                 "image",
                 Color{0.10f, 0.10f, 0.90f, 1.0f},
                 [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).imshow(IMG, 4, 4); }));
    d.expect_same("ImageSeries");
    d.plot(ax2,
           coloured("ContourSeries",
                    "contour",
                    Color{0.90f, 0.90f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series&
                    { return dynamic_cast<Axes&>(a).contour(IMG, 4, 4, 3); }));
    d.expect_same("ContourSeries");
    d.plot(ax2,
           coloured("BandSeries",
                    "band",
                    Color{0.90f, 0.10f, 0.90f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).band(X, Y, X); }));
    d.expect_same("BandSeries");
    d.plot(ax2,
           coloured("BoxPlotSeries",
                    "box",
                    Color{0.10f, 0.90f, 0.90f, 1.0f},
                    [](AxesBase& a) -> Series&
                    { return dynamic_cast<Axes&>(a).box_plot().add_box(1.0f, Y); }));
    d.expect_same("BoxPlotSeries");
    d.plot(ax2,
           coloured("ViolinSeries",
                    "violin",
                    Color{0.55f, 0.10f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series&
                    { return dynamic_cast<Axes&>(a).violin().add_violin(1.0f, Y); }));
    d.expect_same("ViolinSeries");
    d.plot(ax2,
           coloured("HistogramSeries",
                    "histogram",
                    Color{0.10f, 0.55f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).histogram(Y, 4); }));
    d.expect_same("HistogramSeries");
    d.plot(ax2,
           coloured("BarSeries",
                    "bar",
                    Color{0.10f, 0.10f, 0.55f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).bar(X, Y); }));
    d.expect_same("BarSeries");
    d.plot(ax2,
           coloured("StemSeries",
                    "stem",
                    Color{0.55f, 0.55f, 0.10f, 1.0f},
                    [](AxesBase& a) -> Series& { return dynamic_cast<Axes&>(a).stem(X, Y); }));
    d.expect_same("StemSeries");
    d.plot(
        ax3,
        coloured("LineSeries3D",
                 "line3d",
                 Color{0.55f, 0.10f, 0.55f, 1.0f},
                 [](AxesBase& a) -> Series& { return dynamic_cast<Axes3D&>(a).line3d(X, Y, X); }));
    d.expect_same("LineSeries3D");
    d.plot(ax3,
           coloured("ScatterSeries3D",
                    "scatter3d",
                    Color{0.10f, 0.55f, 0.55f, 1.0f},
                    [](AxesBase& a) -> Series&
                    { return dynamic_cast<Axes3D&>(a).scatter3d(X, Y, X); }));
    d.expect_same("ScatterSeries3D");
    d.plot(
        ax3,
        coloured("SurfaceSeries",
                 "surface",
                 Color{0.30f, 0.30f, 0.30f, 1.0f},
                 [](AxesBase& a) -> Series& { return dynamic_cast<Axes3D&>(a).surface(G, G, Z); }));
    d.expect_same("SurfaceSeries");
    for (const auto& s : d.server.defaults)
        std::cout << "[ sent     ] " << s << "\n";
}

// A bare subplot: no explicit limits in a backend axes (FigureStore::add_axes)
// nor in an app's subplot().
TEST(DualMode, BareSubplotLimits)
{
    for (const bool is_3d : {false, true})
    {
        Dual d;
        d.subplot(1, 1, 1, is_3d, false);
        d.expect_same(is_3d ? "bare 3D subplot" : "bare subplot");
    }
}

// One property edit per step, each reaching both modes alike.
TEST(DualMode, PropertyEdits)
{
    Dual           d;
    const uint32_t ax0 = d.subplot(2, 1, 1);
    const uint32_t ax1 = d.subplot(2, 1, 2);
    d.expect_same("subplots");
    d.plot(ax0, line_spec("a"));
    d.plot(ax1, scatter_spec("b"));
    d.expect_same("plots");

    d.edit(figure_edit("Suptitle",
                       {doc::FigureProp::Suptitle},
                       [](Figure& f) { f.suptitle("Dual"); }));
    d.expect_same("Suptitle");

    d.edit(figure_edit("Legend",
                       {doc::FigureProp::LegendPosition, doc::FigureProp::LegendVisible},
                       [](Figure& f)
                       {
                           f.legend().position = LegendPosition::TopLeft;
                           f.legend().visible  = false;
                       }));
    d.expect_same("LegendPosition+LegendVisible");

    d.edit(figure_edit("ShareX",
                       {doc::FigureProp::ShareX},
                       [](Figure& f) { f.share_x(ShareAxes::All); }));
    d.expect_same("ShareX");

    d.edit(figure_edit("ShareY",
                       {doc::FigureProp::ShareY},
                       [](Figure& f) { f.share_y(ShareAxes::Row); }));
    d.expect_same("ShareY");

    d.edit(axes_edit("Labels",
                     0,
                     {doc::AxesProp::Title, doc::AxesProp::Xlabel, doc::AxesProp::Ylabel},
                     [](Axes& a)
                     {
                         a.title("Axes 0");
                         a.xlabel("x");
                         a.ylabel("y");
                     }));
    d.expect_same("Title+Xlabel+Ylabel");

    d.edit(axes_edit("Limits",
                     0,
                     {doc::AxesProp::XLimits, doc::AxesProp::YLimits},
                     [](Axes& a)
                     {
                         a.xlim(-2.0, 5.0);
                         a.ylim(-1.0, 3.0);
                     }));
    d.expect_same("XLimits+YLimits");

    d.edit(axes_edit("Scales",
                     0,
                     {doc::AxesProp::Xscale, doc::AxesProp::Yscale},
                     [](Axes& a)
                     {
                         a.xscale(ScaleType::Log10);
                         a.yscale(ScaleType::Log2);
                     }));
    d.expect_same("Xscale+Yscale");

    d.edit(axes_edit("Grid", 0, {doc::AxesProp::Grid}, [](Axes& a) { a.grid(false); }));
    d.expect_same("Grid");

    d.edit(series_edit("Color",
                       0,
                       {doc::SeriesProp::Color},
                       [](Series& s) { s.color(Color{0.2f, 0.6f, 0.9f, 1.0f}); }));
    d.expect_same("Color");

    d.edit(
        series_edit("Visible", 0, {doc::SeriesProp::Visible}, [](Series& s) { s.visible(false); }));
    d.expect_same("Visible");

    d.edit(
        series_edit("Opacity", 0, {doc::SeriesProp::Opacity}, [](Series& s) { s.opacity(0.5f); }));
    d.expect_same("Opacity");

    d.edit(series_edit("Marker",
                       0,
                       {doc::SeriesProp::MarkerStyle, doc::SeriesProp::MarkerSize},
                       [](Series& s)
                       {
                           s.marker_style(MarkerStyle::Circle);
                           s.marker_size(7.0f);
                       }));
    d.expect_same("MarkerStyle+MarkerSize");

    d.edit(series_edit("LineStyle",
                       0,
                       {doc::SeriesProp::LineStyle},
                       [](Series& s) { s.line_style(LineStyle::Dashed); }));
    d.expect_same("LineStyle");

    d.edit(kind_edit<LineSeries>("Width",
                                 0,
                                 {doc::LineProp::Width},
                                 [](LineSeries& s) { s.width(3.5f); }));
    d.expect_same("LineProp::Width");

    d.edit(kind_edit<ScatterSeries>("Size",
                                    1,
                                    {doc::ScatterProp::Size},
                                    [](ScatterSeries& s) { s.size(9.0f); }));
    d.expect_same("ScatterProp::Size");

    d.edit(
        series_edit("Label", 1, {doc::SeriesProp::Label}, [](Series& s) { s.label("renamed"); }));
    d.expect_same("Label");
}

// Removing, moving and deleting series as a client or a user, and a grid
// change that adds axes.
TEST(DualMode, AddRemoveMove)
{
    Dual           d;
    const uint32_t ax0 = d.subplot(2, 1, 1);
    const uint32_t ax1 = d.subplot(2, 1, 2);
    d.plot(ax0, line_spec("a"));
    d.plot(ax0, line_spec("b"));
    d.plot(ax1, line_spec("c"));
    d.expect_same("plots");

    d.remove(1);   // b
    d.expect_same("remove b");

    d.ui([](Ui& u)
         { series_ops::transfer_series(u.host, {u.ref("a")}, u.axes_ref(1), false, "Move a"); });
    d.expect_same("move a");

    d.ui([](Ui& u) { series_ops::remove_series(u.host, {u.ref("c")}, "Delete c"); });
    d.expect_same("delete c");

    const uint32_t ax2 = d.subplot(2, 2, 3);
    d.plot(ax2, line_spec("d"));
    d.expect_same("grid change");
}

// Large data in chunks: set_samples in 64 KiB pieces, then appends.
TEST(DualMode, LargeDataInChunks)
{
    Dual           d;
    const uint32_t ax2 = d.subplot(1, 2, 1);
    const uint32_t ax3 = d.subplot(1, 2, 2, true);
    d.expect_same("subplots");
    const uint32_t big   = d.plot(ax2, line_spec("big"));
    const uint32_t big3d = d.plot(ax3, line3d_spec("big3d"));
    const uint32_t cloud = d.plot(ax3, scatter3d_spec("cloud"));
    d.expect_same("plots");

    constexpr size_t N = 200000;
    d.set_samples(
        big,
        [](Series& s)
        {
            auto&              l = dynamic_cast<LineSeries&>(s);
            std::vector<float> x(N), y(N);
            for (size_t i = 0; i < N; ++i)
            {
                x[i] = static_cast<float>(i) * 0.001f;
                y[i] = std::sin(x[i]);
            }
            l.set_x(x).set_y(y);
        },
        65536);
    d.expect_same("set_samples big");

    d.set_samples(
        big3d,
        [](Series& s)
        {
            auto&              l = dynamic_cast<LineSeries3D&>(s);
            std::vector<float> x(N), y(N), z(N);
            for (size_t i = 0; i < N; ++i)
            {
                x[i] = static_cast<float>(i) * 0.001f;
                y[i] = std::sin(x[i]);
                z[i] = std::cos(x[i]);
            }
            l.set_x(x).set_y(y).set_z(z);
        },
        65536);
    d.expect_same("set_samples big3d");

    d.set_samples(
        cloud,
        [](Series& s)
        {
            auto&              p = dynamic_cast<ScatterSeries3D&>(s);
            std::vector<float> x(N), y(N), z(N);
            for (size_t i = 0; i < N; ++i)
            {
                x[i] = static_cast<float>(i) * 0.001f;
                y[i] = std::sin(x[i]);
                z[i] = std::cos(x[i]);
            }
            p.set_x(x).set_y(y).set_z(z);
        },
        65536);
    d.expect_same("set_samples cloud");

    // 1000 more points, continuing the data's ramp.
    std::vector<float> xy, xyz;
    for (size_t i = 0; i < 1000; ++i)
    {
        const float x = 200.0f + static_cast<float>(i) * 0.001f;
        xy.push_back(x);
        xy.push_back(std::sin(x));
        xyz.push_back(x);
        xyz.push_back(std::sin(x));
        xyz.push_back(std::cos(x));
    }
    d.append(big, xy);
    d.expect_same("append big");
    d.append(big3d, xyz);
    d.expect_same("append big3d");
    d.append(cloud, xyz);
    d.expect_same("append cloud");
}

// A user's undoable colour edit and delete, each undone and redone.
TEST(DualMode, UndoRedo)
{
    Dual           d;
    const uint32_t ax = d.subplot(1, 1, 1);
    d.plot(ax, line_spec("a"));
    d.plot(ax, line_spec("b"));
    d.expect_same("plots");

    d.ui(
        [](Ui& u) {
            undoable_set_series_color(&u.undo,
                                      u.figure,
                                      *u.series("a"),
                                      Color{0.1f, 0.8f, 0.3f, 1.0f});
        });
    d.expect_same("colour a");

    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo colour");

    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo colour");

    d.ui([](Ui& u) { series_ops::remove_series(u.host, {u.ref("b")}, "Delete b"); });
    d.expect_same("delete b");

    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo delete");

    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo delete");
}

// Two windows: one colours, the other deletes and undoes; the model and both
// windows must agree.
TEST(DualMode, TwoWindows)
{
    Dual           d(2);
    const uint32_t ax = d.subplot(1, 1, 1);
    d.plot(ax, line_spec("a"));
    d.plot(ax, line_spec("b"));
    d.expect_same("plots");

    d.ui(
        [](Ui& u) {
            undoable_set_series_color(&u.undo,
                                      u.figure,
                                      *u.series("a"),
                                      Color{0.1f, 0.8f, 0.3f, 1.0f});
        },
        0);
    d.expect_same("window 0 colours a");

    d.ui([](Ui& u) { series_ops::remove_series(u.host, {u.ref("b")}, "Delete b"); }, 1);
    d.expect_same("window 1 deletes b");

    d.ui([](Ui& u) { u.undo.undo(); }, 1);
    d.expect_same("window 1 undoes");

    EXPECT_NE(d.server.window(0).figure, nullptr);
    EXPECT_NE(d.server.window(1).figure, nullptr);
    d.expect_same("both windows show the figure");
}

// The types no client API makes.  In server mode they are made in a window,
// which sends each as a Create, whether or not it can be an undo step.
TEST(DualMode, TypesNoClientNames)
{
    const std::vector<std::pair<bool, SeriesSpec>> specs = {
        {false,
         coloured("ShapeSeries",
                  "",
                  Color{0.90f, 0.55f, 0.10f, 1.0f},
                  [](AxesBase& a) -> Series&
                  { return dynamic_cast<Axes&>(a).shapes().rect(0.0f, 0.0f, 1.0f, 1.0f); })},
        {false,
         coloured("ChunkedLineSeries",
                  "",
                  Color{0.30f, 0.70f, 0.30f, 1.0f},
                  [](AxesBase& a) -> Series&
                  { return dynamic_cast<Axes&>(a).chunked_line().set_data(X, Y); })},
        {false,
         coloured("CustomSeries",
                  "",
                  Color{0.30f, 0.30f, 0.70f, 1.0f},
                  [](AxesBase& a) -> Series&
                  { return a.adopt_series(std::make_unique<CustomSeries>("plugin_type")); })},
        {true,
         coloured("MeshSeries",
                  "",
                  Color{0.70f, 0.70f, 0.30f, 1.0f},
                  [](AxesBase& a) -> Series& { return dynamic_cast<Axes3D&>(a).mesh(TRI, IDX); })},
        {true,
         coloured("ShapeSeries3D",
                  "",
                  Color{0.30f, 0.70f, 0.70f, 1.0f},
                  [](AxesBase& a) -> Series&
                  { return dynamic_cast<Axes3D&>(a).shapes3d().sphere(0.0f, 0.0f, 0.0f, 1.0f); })},
    };
    for (const auto& [is_3d, spec] : specs)
    {
        Dual           d;
        const uint32_t ax = d.subplot(1, 1, 1, is_3d);
        d.plot(ax, spec);
        EXPECT_TRUE(d.server.stays_local.empty()) << spec.label << ": the window kept it";
        d.expect_same(spec.label);
    }
}

// The same types by the client type names of REQ_ADD_SERIES.
TEST(DualMode, TypesByClientName)
{
    const std::vector<std::pair<bool, SeriesSpec>> specs = {
        {false,
         {"shapes",
          "shapes",
          [](AxesBase& a) -> Series&
          { return dynamic_cast<Axes&>(a).shapes().rect(0.0f, 0.0f, 1.0f, 1.0f); }}},
        {false,
         {"chunked",
          "chunked_line",
          [](AxesBase& a) -> Series&
          { return dynamic_cast<Axes&>(a).chunked_line().set_data(X, Y); }}},
        {false,
         {"plugin",
          "custom:plugin_type",
          [](AxesBase& a) -> Series&
          { return a.adopt_series(std::make_unique<CustomSeries>("plugin_type")); }}},
        {true,
         {"shapes3d",
          "shapes3d",
          [](AxesBase& a) -> Series&
          { return dynamic_cast<Axes3D&>(a).shapes3d().sphere(0.0f, 0.0f, 0.0f, 1.0f); }}},
    };
    for (const auto& [is_3d, spec] : specs)
    {
        Dual           d;
        const uint32_t ax = d.subplot(1, 1, 1, is_3d);
        d.plot(ax, spec);
        d.expect_same(spec.label);
    }
}

// A client's "mesh" (the type name the backend takes) against the app's mesh().
TEST(DualMode, MeshByName)
{
    Dual           d;
    const uint32_t ax = d.subplot(1, 1, 1, true);
    d.plot(ax, {"mesh", "mesh", [](AxesBase& a) -> Series& {
                    return dynamic_cast<Axes3D&>(a).mesh(TRI, IDX);
                }});
    EXPECT_TRUE(d.server.refusals.empty()) << d.server.refusals[0];
    d.expect_same("mesh");
}

// Switching an axes to an autoscale mode: the C++ setter drops explicit
// limits, and so does REQ_SET_PROPERTIES with AutoscaleMode alone.
TEST(DualMode, AutoscaleModeEdit)
{
    Dual           d;
    const uint32_t ax = d.subplot(1, 1, 1);
    d.plot(ax, line_spec("a"));
    d.edit(axes_edit("limits",
                     ax,
                     {doc::AxesProp::XLimits, doc::AxesProp::YLimits},
                     [](Axes& a)
                     {
                         a.xlim(-2.0, 5.0);
                         a.ylim(-1.0, 3.0);
                     }));
    d.expect_same("limits");
    d.edit(axes_edit("tight",
                     ax,
                     {doc::AxesProp::AutoscaleMode},
                     [](Axes& a) { a.autoscale_mode(AutoscaleMode::Tight); }));
    d.expect_same("tight");
    // Back to Manual: the setter fixes the limits shown.
    d.edit(axes_edit("manual",
                     ax,
                     {doc::AxesProp::AutoscaleMode},
                     [](Axes& a) { a.autoscale_mode(AutoscaleMode::Manual); }));
    d.expect_same("manual");
}

// A window deletes the newest series, a client plots one, the window undoes
// its delete: the new series and the restored one are two nodes.
TEST(DualMode, NewSeriesAfterAWindowDelete)
{
    Dual           d;
    const uint32_t ax = d.subplot(1, 1, 1);
    d.plot(ax, line_spec("a"));
    d.plot(ax, line_spec("b"));
    d.expect_same("plots");
    d.ui([](Ui& u) { series_ops::remove_series(u.host, {u.ref("b")}, "Delete b"); });
    d.expect_same("delete b");
    d.plot(ax, line_spec("c"));
    d.expect_same("plot c");
    d.ui([](Ui& u) { u.undo.undo(); });
    // Every copy holds a, b and c, each its own node.
    const auto problem = [](const Copy& c) -> std::string
    {
        if (!c.figure)
            return c.who + ": no figure";
        std::vector<std::string> labels;
        std::vector<uint64_t>    ids;
        std::string              all;
        for (const Series* s : ipc::figure_series(*c.figure))
        {
            labels.push_back(s->label());
            ids.push_back(s->node_id());
            all += " " + s->label() + "#" + std::to_string(s->node_id());
        }
        std::sort(labels.begin(), labels.end());
        std::sort(ids.begin(), ids.end());
        if (labels != std::vector<std::string>{"a", "b", "c"}
            || std::adjacent_find(ids.begin(), ids.end()) != ids.end())
            return c.who + " has" + all;
        return {};
    };
    for (const auto& c : d.inproc.copies())
        ASSERT_EQ(problem(c), "");
    for (const auto& c : d.server.copies())
        ASSERT_EQ(problem(c), "") << "model refusals: " << d.server.refusals.size();
    d.expect_same("undo delete b");
}

// Delete, add and move through the real commands, each undone and redone: the
// model and the window agree.
TEST(DualMode, StructureUndoRedo)
{
    Dual           d;
    const uint32_t ax0 = d.subplot(2, 1, 1);
    const uint32_t ax1 = d.subplot(2, 1, 2);
    d.plot(ax0, line_spec("a"));
    d.plot(ax0, line_spec("b"));
    d.expect_same("plots");

    d.ui([ax1](Ui& u)
         { series_ops::transfer_series(u.host, {u.ref("b")}, u.axes_ref(ax1), false, "Move b"); });
    d.expect_same("move b");
    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo move");
    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo move");

    d.ui(
        [](Ui& u)
        {
            Series& c = dynamic_cast<Axes&>(*u.axes(0)).line(X, Y).color(colors::red).label("c");
            series_ops::record_added(u.host, u.axes_ref(0), {&c}, "Add c");
        });
    d.expect_same("add c");
    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo add");
    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo add");

    // A reference line as the inspector adds it: one edit_structure() step.
    d.ui(
        [](Ui& u)
        {
            edit_structure(
                &u.undo,
                u.figure,
                "Add d",
                [&](StructureChange&)
                { dynamic_cast<Axes&>(*u.axes(0)).line(X, Y).color(colors::blue).label("d"); });
        });
    d.expect_same("add d");
    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo add d");
    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo add d");

    // a to the right Y axis: a Layout (the twin) and a Move.
    d.ui([](Ui& u)
         { y_axis_ops::move_to_side(u.host, {u.ref("a")}, y_axis_ops::Side::Right, "Right a"); });
    d.expect_same("a to the right");
    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo right");
    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo right");

    d.ui([](Ui& u) { series_ops::remove_series(u.host, {u.ref("a")}, "Delete a"); });
    d.expect_same("delete a");
    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo delete");
    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo delete");
}

// A 2D plot becomes a 3D one in its cell, beside another plot, and back: a
// new axes takes the old one's cell and the series keeps its node ID.  Undo
// and redo go through both.
TEST(DualMode, CellTurnsInto3DAndBack)
{
    Dual           d;
    const uint32_t ax0 = d.subplot(1, 2, 1);
    const uint32_t ax1 = d.subplot(1, 2, 2);
    d.plot(ax0, line_spec("other"));
    d.plot(ax1, line_spec("curve"));
    d.expect_same("start");

    const auto to_3d = [](Ui& u)
    {
        edit_structure(&u.undo,
                       u.figure,
                       "To 3D",
                       [&](StructureChange&)
                       {
                           Series* s = u.series("curve");
                           ASSERT_NE(s, nullptr);
                           keep_samples(*s);
                           auto line = std::make_unique<LineSeries3D>(X, Y, X);
                           line->label("curve").color(colors::blue);
                           line->set_node_id(s->node_id());
                           u.figure.axes_mut()[1].reset();
                           u.figure.subplot3d(1, 2, 2).adopt_series(std::move(line));
                       });
    };
    const auto to_2d = [](Ui& u)
    {
        edit_structure(&u.undo,
                       u.figure,
                       "To 2D",
                       [&](StructureChange&)
                       {
                           Series* s = u.series("curve");
                           ASSERT_NE(s, nullptr);
                           keep_samples(*s);
                           auto line = std::make_unique<LineSeries>(X, Y);
                           line->label("curve").color(colors::blue);
                           line->set_node_id(s->node_id());
                           u.figure.all_axes_mut()[1].reset();
                           u.figure.subplot(1, 2, 2).adopt_series(std::move(line));
                       });
    };
    d.ui(to_3d);
    d.expect_same("3D");
    d.ui(to_2d);
    d.expect_same("2D again");
    for (int i = 0; i < 2; ++i)
    {
        d.ui([](Ui& u) { EXPECT_TRUE(u.undo.undo()); });
        d.expect_same("undo to 3D");
        d.ui([](Ui& u) { EXPECT_TRUE(u.undo.undo()); });
        d.expect_same("undo to 2D");
        d.ui([](Ui& u) { EXPECT_TRUE(u.undo.redo()); });
        d.expect_same("redo to 3D");
        d.ui([](Ui& u) { EXPECT_TRUE(u.undo.redo()); });
        d.expect_same("redo to 2D");
    }
}

// A data editor cell edit (a Points op) and a transform's overwrite (a
// Samples op) reach the backend and every window, and undo/redo agree
// everywhere.
TEST(DualMode, CellEditAndResampleUndoInPlace)
{
    Dual           d;
    const uint32_t ax = d.subplot(1, 1, 1);
    d.plot(ax, line_spec("a"));
    d.plot(ax, line_spec("b"));
    d.expect_same("plots");

    // Cell edit: a Points op — "a"'s y[1] becomes 42, in place.
    d.ui(
        [](Ui& u)
        {
            LineSeries& s = dynamic_cast<LineSeries&>(*u.series("a"));
            edit_structure(&u.undo,
                           u.figure,
                           "Edit Y[1]",
                           [&](StructureChange& told)
                           {
                               keep_samples(s);
                               EXPECT_TRUE(s.set_point_y(1, 42.f));
                               told.points.push_back({&s, 1, 1});
                           });
        });
    d.expect_same("cell edit");

    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo cell edit");

    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo cell edit");

    // Transform overwrite: a Samples op — "b" gets 5 new points.
    d.ui(
        [](Ui& u)
        {
            LineSeries& s = dynamic_cast<LineSeries&>(*u.series("b"));
            edit_structure(&u.undo,
                           u.figure,
                           "Resample b",
                           [&](StructureChange& told)
                           {
                               keep_samples(s);
                               const std::vector<float> x = {0.0f, 0.5f, 1.0f, 1.5f, 2.0f};
                               const std::vector<float> y = {1.0f, 0.0f, 2.0f, 0.0f, 1.0f};
                               s.set_x(x);
                               s.set_y(y);
                               told.resampled.push_back(&s);
                           });
        });
    d.expect_same("resample");

    d.ui([](Ui& u) { u.undo.undo(); });
    d.expect_same("undo resample");

    d.ui([](Ui& u) { u.undo.redo(); });
    d.expect_same("redo resample");
}

// A line fed by a topic that keeps four points, x = 10..13, y = 1..4 unless
// told others, in the model and one window.
struct Streamed
{
    static constexpr double NO_VALUE = -999.0;   // what expect() calls NaN

    ServerMode server;
    uint32_t   line = 0;

    explicit Streamed(const std::vector<double>& points = {10, 1, 11, 2, 12, 3, 13, 4},
                      double                     origin = 0.0)
    {
        SeriesSpec spec = line_spec("a");
        spec.make       = [make = spec.make, origin](AxesBase& a) -> Series&
        { return dynamic_cast<LineSeries&>(make(a)).x_offset(origin); };
        line = server.plot(server.subplot(1, 1, 1, false), spec);
        server.stream(line, points, 4);
    }

    // The window's user gives the point at @p x the value @p y.
    static std::function<void(Ui&)> edit(double x, float y)
    {
        return [x, y](Ui& u)
        {
            LineSeries& s = dynamic_cast<LineSeries&>(*u.series("a"));
            size_t      i = 0;
            while (i < s.point_count() && s.x_offset() + s.x_at(i) != x)
                ++i;
            ASSERT_LT(i, s.point_count());
            ASSERT_TRUE(edit_structure(&u.undo,
                                       u.figure,
                                       "Edit Y",
                                       [&](StructureChange& told)
                                       {
                                           keep_points(s, i, 1);
                                           EXPECT_TRUE(s.set_point_y(i, y));
                                           told.points.push_back({&s, i, 1});
                                       }));
        };
    }

    // The model and the window (its figure and its cache) hold @p points.
    void expect(const std::vector<std::pair<double, double>>& points)
    {
        for (const auto& c : server.copies())
        {
            SCOPED_TRACE(c.who);
            const LineSeries* s = nullptr;
            ASSERT_NE(c.figure, nullptr);
            for (const Series* each : ipc::figure_series(*c.figure))
                if (each->label() == "a")
                    s = dynamic_cast<const LineSeries*>(each);
            ASSERT_NE(s, nullptr);
            std::vector<std::pair<double, double>> got;
            for (size_t i = 0; i < s->point_count(); ++i)
            {
                const double y = s->y_offset() + s->y_at(i);
                got.emplace_back(s->x_offset() + s->x_at(i), std::isnan(y) ? NO_VALUE : y);
            }
            EXPECT_EQ(got, points);
        }
    }
};

// A topic drops the line's first point before the backend has a window's cell
// edit, then before it has its undo and redo: each changes the sample the
// user meant, not the one that took its index.
TEST(DualMode, PointEditsFollowTheirSampleInAStream)
{
    Streamed t;
    t.expect({{10, 1}, {11, 2}, {12, 3}, {13, 4}});
    t.server.ui_late(Streamed::edit(13, 42), [&] { t.server.stream(t.line, {14, 5}, 4); });
    t.expect({{11, 2}, {12, 3}, {13, 42}, {14, 5}});

    t.server.ui_late([](Ui& u) { u.undo.undo(); }, [&] { t.server.stream(t.line, {15, 6}, 4); });
    t.expect({{12, 3}, {13, 4}, {14, 5}, {15, 6}});

    t.server.ui_late([](Ui& u) { u.undo.redo(); }, [&] { t.server.stream(t.line, {16, 7}, 4); });
    t.expect({{13, 42}, {14, 5}, {15, 6}, {16, 7}});
    EXPECT_TRUE(t.server.refusals.empty());
}

// The same with what topics really send: times since 1970, values that floats
// round, and a gap.  Edits of points that did not move are taken too.
TEST(DualMode, PointEditsInAStreamOfTimesAndGaps)
{
    constexpr double T   = 1'700'000'000.0;
    constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double NO  = Streamed::NO_VALUE;
    const double     to  = 0.7f;
    Streamed         t({10.1, 0.1, 11.2, 0.2, 12.3, NaN, 13.4, 0.4}, T);
    t.expect({{T + 10.1, 0.1}, {T + 11.2, 0.2}, {T + 12.3, NO}, {T + 13.4, 0.4}});
    t.server.ui(Streamed::edit(T + 13.4, 0.7f), 0);
    t.expect({{T + 10.1, 0.1}, {T + 11.2, 0.2}, {T + 12.3, NO}, {T + 13.4, to}});
    t.server.ui([](Ui& u) { u.undo.undo(); }, 0);
    t.expect({{T + 10.1, 0.1}, {T + 11.2, 0.2}, {T + 12.3, NO}, {T + 13.4, 0.4}});

    t.server.ui_late(Streamed::edit(T + 12.3, 0.7f),
                     [&] { t.server.stream(t.line, {14.5, 0.5}, 4); });
    t.expect({{T + 11.2, 0.2}, {T + 12.3, to}, {T + 13.4, 0.4}, {T + 14.5, 0.5}});
    t.server.ui_late([](Ui& u) { u.undo.undo(); },
                     [&] { t.server.stream(t.line, {15.6, 0.6}, 4); });
    t.expect({{T + 12.3, NO}, {T + 13.4, 0.4}, {T + 14.5, 0.5}, {T + 15.6, 0.6}});
    EXPECT_TRUE(t.server.refusals.empty());
}

// The window has the new points already when the user undoes: the undo still
// finds the sample.
TEST(DualMode, PointUndoFindsASampleThatMoved)
{
    Streamed t;
    t.server.ui(Streamed::edit(12, 42), 0);
    t.server.stream(t.line, {14, 5, 15, 6}, 4);
    t.expect({{12, 42}, {13, 4}, {14, 5}, {15, 6}});
    t.server.ui([](Ui& u) { u.undo.undo(); }, 0);
    t.expect({{12, 3}, {13, 4}, {14, 5}, {15, 6}});
}

// The sample is gone when the edit arrives: the backend refuses it, no other
// sample changes, the window shows the backend's, and the user's other change
// of that frame stays.
TEST(DualMode, PointEditOfADroppedSampleIsRefusedAlone)
{
    Streamed t;
    t.server.ui_late(
        [](Ui& u)
        {
            u.series("a")->set_color(colors::blue);
            Streamed::edit(11, 42)(u);
        },
        [&] { t.server.stream(t.line, {14, 5, 15, 6}, 4); });
    t.expect({{12, 3}, {13, 4}, {14, 5}, {15, 6}});
    EXPECT_EQ(t.server.refusals.size(), 1u);
    for (const auto& c : t.server.copies())
        EXPECT_EQ(ipc::figure_series(*c.figure).front()->color().b, colors::blue.b) << c.who;

    t.server.ui([](Ui& u) { u.undo.undo(); }, 0);
    t.expect({{12, 3}, {13, 4}, {14, 5}, {15, 6}});
}

}   // namespace

}   // namespace spectra::test::dual
