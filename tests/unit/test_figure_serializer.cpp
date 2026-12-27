#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <gtest/gtest.h>
#include <cstring>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <set>
#include <sstream>
#include <typeindex>
#include <typeinfo>
#include <vector>

#include "doc_fixture.hpp"
#include "ui/workspace/figure_copy.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;

class FigureSerializerTest : public ::testing::Test
{
   protected:
    std::string tmp_path_;

    void SetUp() override
    {
        tmp_path_ =
            (std::filesystem::temp_directory_path() / "spectra_test_figure_serializer.spectra")
                .string();
    }

    void TearDown() override { std::remove(tmp_path_.c_str()); }
};

TEST_F(FigureSerializerTest, SaveLoadRestores2DAxesAndSeries)
{
    Figure src({800, 600});
    auto&  ax = src.subplot(1, 1, 1);

    std::vector<float> x(80), y1(80), y2(80);
    for (int i = 0; i < 80; ++i)
    {
        x[i]  = static_cast<float>(i) * 0.1f;
        y1[i] = std::sin(x[i]);
        y2[i] = std::cos(x[i]);
    }

    ax.line(x, y1).label("sin");
    ax.scatter(x, y2).label("cos");
    ax.title("Serialization Test");
    ax.xlabel("X");
    ax.ylabel("Y");

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));

    Figure dst({640, 480});
    dst.subplot(1, 1, 1);   // Ensure load clears existing content before restoring.

    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_FALSE(dst.axes().empty());
    ASSERT_NE(dst.axes()[0], nullptr);
    EXPECT_EQ(dst.axes().size(), 1u);

    const auto& loaded_ax = *dst.axes()[0];
    EXPECT_EQ(loaded_ax.title(), "Serialization Test");
    EXPECT_EQ(loaded_ax.xlabel(), "X");
    EXPECT_EQ(loaded_ax.ylabel(), "Y");
    EXPECT_EQ(loaded_ax.series().size(), 2u);
    EXPECT_EQ(loaded_ax.series()[0]->label(), "sin");
    EXPECT_EQ(loaded_ax.series()[1]->label(), "cos");
}

TEST_F(FigureSerializerTest, RoundTripsScatterColormapAndUncertaintyBand)
{
    Figure             src({800, 600});
    auto&              axes   = src.subplot(1, 1, 1);
    std::vector<float> x      = {0.0f, 1.0f, 2.0f};
    std::vector<float> y      = {2.0f, 3.0f, 4.0f};
    std::vector<float> values = {10.0f, 20.0f, 30.0f};
    axes.scatter(x, y)
        .label("temperature")
        .color_values(values)
        .colormap(ColormapType::Plasma)
        .colormap_range(0.0f, 40.0f);

    std::vector<float> lower = {1.0f, 1.5f, 2.0f};
    std::vector<float> upper = {3.0f, 4.5f, 6.0f};
    axes.band(x, lower, upper)
        .label("95% CI")
        .fill_opacity(0.35f)
        .edge_width(2.0f)
        .show_edges(false);

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));
    Figure dst({640, 480});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.axes().size(), 1u);
    ASSERT_EQ(dst.axes()[0]->series().size(), 2u);

    auto* scatter = dynamic_cast<ScatterSeries*>(dst.axes()[0]->series()[0].get());
    ASSERT_NE(scatter, nullptr);
    EXPECT_TRUE(scatter->has_colormap());
    EXPECT_EQ(scatter->colormap(), ColormapType::Plasma);
    EXPECT_FLOAT_EQ(scatter->colormap_min(), 0.0f);
    EXPECT_FLOAT_EQ(scatter->colormap_max(), 40.0f);
    EXPECT_EQ(scatter->color_values_data().size(), 3u);

    auto* band = dynamic_cast<BandSeries*>(dst.axes()[0]->series()[1].get());
    ASSERT_NE(band, nullptr);
    EXPECT_EQ(band->sample_count(), 3u);
    EXPECT_FLOAT_EQ(band->fill_opacity(), 0.35f);
    EXPECT_FLOAT_EQ(band->edge_width(), 2.0f);
    EXPECT_FALSE(band->show_edges());
}

TEST_F(FigureSerializerTest, RoundTripsFigureBackgroundOverride)
{
    Figure src({800, 600});
    src.subplot(1, 1, 1);
    src.style().background          = Color(0.2f, 0.3f, 0.4f, 1.0f);
    src.style().background_override = true;
    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));

    Figure dst({640, 480});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    EXPECT_TRUE(dst.style().background_override);
    EXPECT_FLOAT_EQ(dst.style().background.g, 0.3f);

    // A figure that follows the theme stays on "auto" after a round trip.
    Figure auto_src({800, 600});
    auto_src.subplot(1, 1, 1);
    ASSERT_TRUE(FigureSerializer::save(tmp_path_, auto_src));
    Figure auto_dst({640, 480});
    auto_dst.style().background_override = true;
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, auto_dst));
    EXPECT_FALSE(auto_dst.style().background_override);
}

TEST_F(FigureSerializerTest, RoundTrips3DBoxStyleAndSurfaceColormapRange)
{
    Figure             src({800, 600});
    auto&              ax = src.subplot3d(1, 2, 1);
    std::vector<float> xg = {0.0f, 1.0f};
    std::vector<float> yg = {0.0f, 1.0f};
    std::vector<float> z  = {2.0f, 3.0f, 4.0f, 5.0f};
    ax.box_style(BoxStyle::Full);
    ax.surface(xg, yg, z).colormap(ColormapType::Viridis).colormap_range(0.0f, 10.0f);
    ax.surface(xg, yg, z).colormap(ColormapType::Plasma);   // automatic range
    auto& ax2 = src.subplot3d(1, 2, 2);
    ax2.box_style(BoxStyle::None);

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));
    Figure dst({640, 480});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.all_axes().size(), 2u);

    auto* a1 = dynamic_cast<Axes3D*>(dst.all_axes()[0].get());
    auto* a2 = dynamic_cast<Axes3D*>(dst.all_axes()[1].get());
    ASSERT_NE(a1, nullptr);
    ASSERT_NE(a2, nullptr);
    EXPECT_EQ(a1->box_style(), BoxStyle::Full);
    EXPECT_EQ(a2->box_style(), BoxStyle::None);

    ASSERT_EQ(a1->series().size(), 2u);
    auto* explicit_range = dynamic_cast<SurfaceSeries*>(a1->series()[0].get());
    auto* auto_range     = dynamic_cast<SurfaceSeries*>(a1->series()[1].get());
    ASSERT_NE(explicit_range, nullptr);
    ASSERT_NE(auto_range, nullptr);
    EXPECT_TRUE(explicit_range->colormap_range_set());
    EXPECT_FLOAT_EQ(explicit_range->colormap_min(), 0.0f);
    EXPECT_FLOAT_EQ(explicit_range->colormap_max(), 10.0f);
    EXPECT_FALSE(auto_range->colormap_range_set());
    EXPECT_FLOAT_EQ(auto_range->colormap_min(), 2.0f);
    EXPECT_FLOAT_EQ(auto_range->colormap_max(), 5.0f);
}

TEST_F(FigureSerializerTest, RoundTrips3DDepthCueLightAndSurfaceStyle)
{
    Figure             src({800, 600});
    auto&              ax = src.subplot3d(1, 1, 1);
    std::vector<float> g  = {0.0f, 1.0f, 2.0f};
    std::vector<float> z  = {0.0f, 1.0f, 2.0f, 1.0f, 2.0f, 3.0f, 2.0f, 3.0f, 4.0f};
    ax.light_mode(LightMode::Headlight);
    ax.fog(0.3f);
    ax.scatter3d(g, g, g).depth_shade(false);
    ax.line3d(g, g, g).depth_shade(true);
    ax.surface(g, g, z)
        .show_edges(true)
        .edge_color(Color(1.0f, 0.0f, 0.0f, 0.5f))
        .contour_projection(true)
        .contour_levels(7);
    ax.surface(g, g, z);   // defaults

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));
    Figure dst({640, 480});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    auto* a = dynamic_cast<Axes3D*>(dst.all_axes()[0].get());
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->light_mode(), LightMode::Headlight);
    EXPECT_FLOAT_EQ(a->fog(), 0.3f);
    ASSERT_EQ(a->series().size(), 4u);
    auto* sc = dynamic_cast<ScatterSeries3D*>(a->series()[0].get());
    auto* ln = dynamic_cast<LineSeries3D*>(a->series()[1].get());
    auto* sf = dynamic_cast<SurfaceSeries*>(a->series()[2].get());
    auto* sd = dynamic_cast<SurfaceSeries*>(a->series()[3].get());
    ASSERT_TRUE(sc && ln && sf && sd);
    EXPECT_FALSE(sc->depth_shade());
    EXPECT_TRUE(ln->depth_shade());
    EXPECT_TRUE(sf->show_edges());
    EXPECT_FLOAT_EQ(sf->edge_color().r, 1.0f);
    EXPECT_FLOAT_EQ(sf->edge_color().a, 0.5f);
    EXPECT_TRUE(sf->contour_projection());
    EXPECT_EQ(sf->contour_levels(), 7);
    EXPECT_FALSE(sd->show_edges());
    EXPECT_FALSE(sd->contour_projection());
}

// 3D spike lines toggle travels with the overlay state (defaults to on).
TEST_F(FigureSerializerTest, OverlaySpikes3DRoundTrip)
{
    Figure             src({.width = 400, .height = 300});
    auto&              ax = src.subplot3d(1, 1, 1);
    std::vector<float> xs = {0.0f, 1.0f}, ys = {0.0f, 1.0f}, zs = {0.0f, 1.0f};
    ax.scatter3d(xs, ys, zs);

    OverlaySnapshot snap;
    EXPECT_TRUE(snap.spikes3d_enabled);
    snap.spikes3d_enabled = false;
    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src, &snap));

    Figure          dst({.width = 400, .height = 300});
    OverlaySnapshot loaded;
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst, &loaded));
    EXPECT_FALSE(loaded.spikes3d_enabled);

    snap.spikes3d_enabled = true;
    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src, &snap));
    OverlaySnapshot loaded_on;
    loaded_on.spikes3d_enabled = false;
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst, &loaded_on));
    EXPECT_TRUE(loaded_on.spikes3d_enabled);
}

// A dragged / automatically outside legend travels with the overlay state.
TEST_F(FigureSerializerTest, OverlayLegendRoundTrip)
{
    Figure             src({.width = 400, .height = 300});
    auto&              ax = src.subplot(1, 2, 1);
    std::vector<float> xs = {0.0f, 1.0f}, ys = {0.0f, 1.0f};
    ax.line(xs, ys);
    src.subplot(1, 2, 2).line(xs, ys);

    OverlaySnapshot snap;
    snap.legends.push_back({.axes_index = 1, .outside = true, .dx = -42.5f, .dy = 17.0f});
    snap.legends.push_back({.axes_index = 0, .outside = false, .dx = 3.0f, .dy = 0.0f});
    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src, &snap));

    Figure          dst({.width = 400, .height = 300});
    OverlaySnapshot loaded;
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst, &loaded));
    ASSERT_EQ(loaded.legends.size(), 2u);
    EXPECT_EQ(loaded.legends[0].axes_index, 1u);
    EXPECT_TRUE(loaded.legends[0].outside);
    EXPECT_FLOAT_EQ(loaded.legends[0].dx, -42.5f);
    EXPECT_FLOAT_EQ(loaded.legends[0].dy, 17.0f);
    EXPECT_EQ(loaded.legends[1].axes_index, 0u);
    EXPECT_FALSE(loaded.legends[1].outside);
    EXPECT_FLOAT_EQ(loaded.legends[1].dx, 3.0f);

    // Loading without an overlay sink skips the chunks.
    Figure plain({.width = 400, .height = 300});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, plain));
    EXPECT_EQ(plain.axes().size(), 2u);
}

TEST_F(FigureSerializerTest, SaveLoadRestoresTwinxAxes)
{
    Figure             src({800, 600});
    auto&              ax  = src.subplot(1, 2, 1);
    auto&              ax2 = src.subplot(1, 2, 2);
    std::vector<float> x{0.0f, 1.0f, 2.0f};
    std::vector<float> y{0.0f, 1.0f, 0.0f};
    std::vector<float> y2{10.0f, 30.0f, 20.0f};
    ax.line(x, y).label("left");
    auto& tw = ax.twinx();
    tw.line(x, y2).label("right");
    tw.ylabel("right axis");
    tw.ylim(0.0, 40.0);
    ax2.line(x, y).label("other");

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));
    Figure dst({640, 480});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.axes().size(), 2u);   // the twin takes no subplot slot
    const Axes* t = dst.axes()[0]->twin();
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(t->ylabel(), "right axis");
    ASSERT_EQ(t->series().size(), 1u);
    EXPECT_EQ(t->series()[0]->label(), "right");
    EXPECT_DOUBLE_EQ(t->y_limits().max, 40.0);
    ASSERT_EQ(dst.axes()[1]->series().size(), 1u);
    EXPECT_EQ(dst.axes()[1]->series()[0]->label(), "other");
    EXPECT_EQ(dst.axes()[1]->twin(), nullptr);
}

// QA 2026-12: a saved figure lost its colorbars (show_colorbar was not written).
TEST_F(FigureSerializerTest, SaveLoadKeepsColorbars)
{
    Figure             src({800, 600});
    std::vector<float> values(16);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = static_cast<float>(i);
    auto& with = src.subplot(1, 2, 1);
    with.imshow(values, 4, 4);
    with.show_colorbar(true);
    auto& without = src.subplot(1, 2, 2);
    without.imshow(values, 4, 4);

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));
    Figure dst({800, 600});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.axes().size(), 2u);
    EXPECT_TRUE(dst.axes()[0]->colorbar_visible());
    EXPECT_FALSE(dst.axes()[1]->colorbar_visible());
}

// ─── Every series type survives a copy ─────────────────────────────────────
//
// savefig(), the Export dialog and windowed PNG export draw a copy of the
// figure made by saving it to a stream and loading it back
// (render_figure_copy() in render_to_file.cpp).  A series type the serializer
// does not handle is missing from the file and from every exported image.

namespace
{

// The copy render_figure_copy() makes.
bool copy_figure(const Figure& src, Figure& dst)
{
    std::ostringstream out(std::ios::binary);
    if (!FigureSerializer::save(out, src))
        return false;
    std::istringstream in(out.str(), std::ios::binary);
    return FigureSerializer::load(in, dst);
}

// A figure keeps its 2D axes in axes() and its 3D axes in all_axes(), each
// with empty slots where the other kind is.
size_t axes_slots(const Figure& fig)
{
    return std::max(fig.axes().size(), fig.all_axes().size());
}

const AxesBase* axes_at(const Figure& fig, size_t slot)
{
    if (slot < fig.all_axes().size() && fig.all_axes()[slot])
        return fig.all_axes()[slot].get();
    if (slot < fig.axes().size() && fig.axes()[slot])
        return fig.axes()[slot].get();
    return nullptr;
}

template <typename T>
const T* series_at(const Figure& fig, size_t axes, size_t index)
{
    const AxesBase* ax = axes_at(fig, axes);
    if (!ax)
        return nullptr;
    const auto& list = ax->series();
    return index < list.size() ? dynamic_cast<const T*>(list[index].get()) : nullptr;
}

void expect_color_eq(const Color& a, const Color& b, const char* what)
{
    EXPECT_FLOAT_EQ(a.r, b.r) << what;
    EXPECT_FLOAT_EQ(a.g, b.g) << what;
    EXPECT_FLOAT_EQ(a.b, b.b) << what;
    EXPECT_FLOAT_EQ(a.a, b.a) << what;
}

// Properties every series type shares.
void expect_common_eq(const Series& a, const Series& b)
{
    EXPECT_EQ(a.label(), b.label());
    expect_color_eq(a.color(), b.color(), "color");
    EXPECT_EQ(a.auto_color_index(), b.auto_color_index());
    EXPECT_EQ(a.visible(), b.visible());
    EXPECT_FLOAT_EQ(a.opacity(), b.opacity());
    EXPECT_EQ(a.line_style(), b.line_style());
    EXPECT_EQ(a.marker_style(), b.marker_style());
    EXPECT_FLOAT_EQ(a.marker_size(), b.marker_size());
    EXPECT_EQ(a.excluded_from_autoscale(), b.excluded_from_autoscale());
    EXPECT_EQ(a.show_in_legend(), b.show_in_legend());
}

std::vector<float> ramp(size_t n, float scale)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i) * scale;
    return v;
}

}   // namespace

// The Export dialog and windowed PNG export load a FigureCopy without a file.
TEST_F(FigureSerializerTest, AFigureCopyLoadsLikeItsFile)
{
    Figure src;
    test::build_fixture_figure(src);
    test::add_sample_variety(src);
    Figure from_file;
    ASSERT_TRUE(copy_figure(src, from_file));
    Figure from_copy;
    ASSERT_TRUE(FigureSerializer::load(FigureCopy(src), from_copy));

    std::ostringstream a(std::ios::binary);
    std::ostringstream b(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(a, from_file));
    ASSERT_TRUE(FigureSerializer::save(b, from_copy));
    EXPECT_TRUE(a.str() == b.str());

    FigureCopy broken(src);
    broken.samples.pop_back();
    Figure partly;
    EXPECT_FALSE(FigureSerializer::load(broken, partly));
}

TEST_F(FigureSerializerTest, CopyKeepsStemSeries)
{
    Figure             src({640, 480});
    auto&              ax = src.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {1.5f, -2.0f, 0.5f, 3.0f};
    auto&              st = ax.stem(x, y);
    st.baseline(-1.0f).stem_width(2.5f).show_heads(false);
    st.label("impulses").color(Color{0.2f, 0.4f, 0.6f, 1.0f}).opacity(0.7f);
    st.line_style(LineStyle::Dashed);
    st.set_show_in_legend(false);

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<StemSeries>(dst, 0, 0);
    ASSERT_NE(out, nullptr) << "stem series lost";
    expect_common_eq(st, *out);
    EXPECT_EQ(out->stem_x(), st.stem_x());
    EXPECT_EQ(out->stem_y(), st.stem_y());
    EXPECT_FLOAT_EQ(out->baseline(), -1.0f);
    EXPECT_FLOAT_EQ(out->stem_width(), 2.5f);
    EXPECT_FALSE(out->show_heads());
}

TEST_F(FigureSerializerTest, CopyKeepsShapeSeries)
{
    Figure src({640, 480});
    auto&  ax = src.subplot(1, 1, 1);
    auto&  sh = ax.shapes();
    sh.rect(1.0f, 2.0f, 3.0f, 4.0f).corner_radius(0.25f).fill_color(Color{1.0f, 0.0f, 0.0f, 1.0f});
    sh.circle(5.0f, 5.0f, 1.5f).segments(24).fill_opacity(0.6f);
    sh.ellipse(0.0f, 0.0f, 2.0f, 1.0f).rotation(0.5f).line_color(Color{0.0f, 0.5f, 0.0f, 1.0f});
    sh.line(0.0f, 0.0f, 1.0f, 1.0f).line_width(3.0f);
    sh.arrow(0.0f, 0.0f, 3.0f, 3.0f).arrow_head(0.3f, 0.2f);
    sh.ring(2.0f, 2.0f, 1.0f, 0.5f);
    std::vector<float> px = {0.0f, 1.0f, 0.5f};
    std::vector<float> py = {0.0f, 0.0f, 1.0f};
    sh.polygon(px, py);
    sh.text(4.0f, 4.0f, "label here").text_align(1).text_valign(2);
    sh.label("shapes").color(Color{0.1f, 0.2f, 0.3f, 1.0f});

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<ShapeSeries>(dst, 0, 0);
    ASSERT_NE(out, nullptr) << "shape series lost";
    expect_common_eq(sh, *out);
    ASSERT_EQ(out->shapes().size(), sh.shapes().size());
    for (size_t i = 0; i < sh.shapes().size(); ++i)
    {
        const ShapeDef& a = sh.shapes()[i];
        const ShapeDef& b = out->shapes()[i];
        SCOPED_TRACE("shape " + std::to_string(i));
        EXPECT_EQ(a.type, b.type);
        expect_color_eq(a.fill_color, b.fill_color, "fill_color");
        expect_color_eq(a.line_color, b.line_color, "line_color");
        EXPECT_FLOAT_EQ(a.fill_opacity, b.fill_opacity);
        EXPECT_FLOAT_EQ(a.line_width, b.line_width);
        EXPECT_FLOAT_EQ(a.corner_radius, b.corner_radius);
        for (int k = 0; k < 4; ++k)
            EXPECT_FLOAT_EQ(a.params[k], b.params[k]) << "params[" << k << "]";
        EXPECT_EQ(a.poly_x, b.poly_x);
        EXPECT_EQ(a.poly_y, b.poly_y);
        EXPECT_FLOAT_EQ(a.rotation, b.rotation);
        EXPECT_EQ(a.segments, b.segments);
        EXPECT_FLOAT_EQ(a.arrow_head_frac, b.arrow_head_frac);
        EXPECT_FLOAT_EQ(a.arrow_head_width, b.arrow_head_width);
        EXPECT_EQ(a.arrow_head_custom, b.arrow_head_custom);
        EXPECT_EQ(a.text_content, b.text_content);
        EXPECT_FLOAT_EQ(a.text_font_size, b.text_font_size);
        EXPECT_EQ(a.text_align, b.text_align);
        EXPECT_EQ(a.text_valign, b.text_valign);
    }
}

TEST_F(FigureSerializerTest, CopyKeepsShapeSeries3D)
{
    Figure src({640, 480});
    auto&  ax = src.subplot3d(1, 1, 1);
    auto&  sh = ax.shapes3d();
    sh.box(0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 3.0f).shape_color(Color{1.0f, 0.0f, 0.0f, 0.5f});
    sh.sphere(1.0f, 1.0f, 1.0f, 0.5f).segments(12);
    sh.cylinder(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.25f);
    sh.cone(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.4f);
    sh.arrow3d(0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.05f).arrow_head(0.3f, 3.0f);
    sh.plane(0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 1.0f, 2.0f);
    sh.ambient(0.3f).specular(0.6f).shininess(16.0f);
    sh.label("solids").opacity(0.8f);

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<ShapeSeries3D>(dst, 0, 0);
    ASSERT_NE(out, nullptr) << "3D shape series lost";
    expect_common_eq(sh, *out);
    EXPECT_FLOAT_EQ(out->ambient(), 0.3f);
    EXPECT_FLOAT_EQ(out->specular(), 0.6f);
    EXPECT_FLOAT_EQ(out->shininess(), 16.0f);
    ASSERT_EQ(out->shapes().size(), sh.shapes().size());
    for (size_t i = 0; i < sh.shapes().size(); ++i)
    {
        const ShapeDef3D& a = sh.shapes()[i];
        const ShapeDef3D& b = out->shapes()[i];
        SCOPED_TRACE("shape " + std::to_string(i));
        EXPECT_EQ(a.type, b.type);
        expect_color_eq(a.shape_color, b.shape_color, "shape_color");
        for (int k = 0; k < 7; ++k)
            EXPECT_FLOAT_EQ(a.params[k], b.params[k]) << "params[" << k << "]";
        EXPECT_EQ(a.segments, b.segments);
        EXPECT_FLOAT_EQ(a.arrow_head_length_frac, b.arrow_head_length_frac);
        EXPECT_FLOAT_EQ(a.arrow_head_radius_mult, b.arrow_head_radius_mult);
    }
}

TEST_F(FigureSerializerTest, CopyKeepsChunkedLineSeries)
{
    Figure src({640, 480});
    auto&  ax = src.subplot(1, 1, 1);
    auto&  cl = ax.chunked_line();
    cl.set_chunk_size(64);   // several storage chunks
    const auto x = ramp(300, 0.5f);
    const auto y = ramp(300, -2.0f);
    cl.set_data(x, y);
    cl.width(3.5f).enable_lod(false).set_max_visible_points(1000).set_prefetch_margin(0.25f);
    cl.label("stream").color(Color{0.9f, 0.1f, 0.1f, 1.0f});

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<ChunkedLineSeries>(dst, 0, 0);
    ASSERT_NE(out, nullptr) << "chunked line series lost";
    expect_common_eq(cl, *out);
    ASSERT_EQ(out->point_count(), 300u);
    EXPECT_EQ(out->x_range(0, 300), x);
    EXPECT_EQ(out->y_range(0, 300), y);
    EXPECT_FLOAT_EQ(out->width(), 3.5f);
    EXPECT_FALSE(out->lod_enabled());
    EXPECT_EQ(out->max_visible_points(), 1000u);
    EXPECT_FLOAT_EQ(out->prefetch_margin(), 0.25f);
    EXPECT_EQ(out->chunk_size(), 64u);
}

// A memory budget is restored after the samples, with the same chunk size, so
// the copy keeps the samples the original kept.
TEST_F(FigureSerializerTest, CopyKeepsChunkedLineMemoryBudget)
{
    Figure src({640, 480});
    auto&  cl = src.subplot(1, 1, 1).chunked_line();
    cl.set_chunk_size(32);
    const auto x = ramp(200, 1.0f);
    cl.set_data(x, x);
    cl.set_memory_budget(4 * 32 * sizeof(float));   // two chunks per array
    const size_t kept = cl.point_count();
    ASSERT_LT(kept, 200u);

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<ChunkedLineSeries>(dst, 0, 0);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->memory_budget(), cl.memory_budget());
    EXPECT_EQ(out->chunk_size(), 32u);
    EXPECT_EQ(out->point_count(), kept);
    EXPECT_EQ(out->x_range(0, kept), cl.x_range(0, kept));
}

TEST_F(FigureSerializerTest, CopyKeepsCustomSeries)
{
    Figure src({640, 480});
    auto&  ax    = src.subplot(1, 1, 1);
    auto   owned = std::make_unique<CustomSeries>("heatmap");
    auto*  cs    = owned.get();
    ax.series_mut().push_back(std::move(owned));
    const std::vector<uint8_t> blob = {1, 2, 3, 0, 255, 128, 7, 9};
    cs->set_data(blob.data(), blob.size(), 2);
    cs->label("plugin").color(Color{0.3f, 0.3f, 0.9f, 1.0f});

    Figure dst({640, 480});
    ASSERT_TRUE(copy_figure(src, dst));
    const auto* out = series_at<CustomSeries>(dst, 0, 0);
    ASSERT_NE(out, nullptr) << "plugin series lost";
    expect_common_eq(*cs, *out);
    EXPECT_EQ(out->type_name(), "heatmap");
    EXPECT_EQ(out->element_count(), 2u);
    ASSERT_EQ(out->data_byte_size(), blob.size());
    EXPECT_EQ(std::memcmp(out->data(), blob.data(), blob.size()), 0);
}

TEST_F(FigureSerializerTest, CopyKeepsColorbarLabel)
{
    Figure             src({800, 600});
    std::vector<float> values = ramp(16, 1.0f);
    auto&              shown  = src.subplot(1, 2, 1);
    shown.imshow(values, 4, 4);
    shown.show_colorbar(true);
    shown.set_colorbar_label("Temperature (K)");
    // A label set while the colorbar is hidden is kept for when it is shown.
    auto& hidden = src.subplot(1, 2, 2);
    hidden.imshow(values, 4, 4);
    hidden.set_colorbar_label("Pressure");

    Figure dst({800, 600});
    ASSERT_TRUE(copy_figure(src, dst));
    ASSERT_EQ(dst.axes().size(), 2u);
    EXPECT_TRUE(dst.axes()[0]->colorbar_visible());
    EXPECT_EQ(dst.axes()[0]->colorbar_label(), "Temperature (K)");
    EXPECT_FALSE(dst.axes()[1]->colorbar_visible());
    EXPECT_EQ(dst.axes()[1]->colorbar_label(), "Pressure");
}

// 2D and 3D axes share the grid: each loads back into its own cell, and an
// empty cell stays empty.
TEST_F(FigureSerializerTest, CopyKeepsSubplotCellsOfMixed2DAnd3DAxes)
{
    Figure src({800, 600});
    src.subplot(2, 2, 1).title("first 2D");
    src.subplot3d(2, 2, 2).title("3D");
    src.subplot(2, 2, 4).title("last 2D");   // cell 3 stays empty

    Figure dst({800, 600});
    ASSERT_TRUE(copy_figure(src, dst));
    EXPECT_EQ(dst.grid_rows(), 2);
    EXPECT_EQ(dst.grid_cols(), 2);
    ASSERT_EQ(axes_slots(dst), 4u);
    const auto* a = dynamic_cast<const Axes*>(axes_at(dst, 0));
    const auto* b = dynamic_cast<const Axes3D*>(axes_at(dst, 1));
    const auto* d = dynamic_cast<const Axes*>(axes_at(dst, 3));
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(axes_at(dst, 2), nullptr);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(a->title(), "first 2D");
    EXPECT_EQ(b->title(), "3D");
    EXPECT_EQ(d->title(), "last 2D");
}

// One of each type, with palette colours: the copy has the same types in the
// same order.  tools/check_series_coverage.py fails when a Series subclass is
// missing from this test or from the serializer.
TEST_F(FigureSerializerTest, CopyKeepsEverySeriesType)
{
    Figure     src({800, 600});
    auto&      a2  = src.subplot(1, 2, 1);
    const auto x   = ramp(8, 1.0f);
    const auto y   = ramp(8, 0.5f);
    const auto img = ramp(16, 1.0f);
    a2.line(x, y);
    a2.scatter(x, y);
    a2.imshow(img, 4, 4);
    a2.contour(img, 4, 4, 3);
    a2.band(x, y, x);
    a2.box_plot().add_box(1.0f, y);
    a2.violin().add_violin(1.0f, y);
    a2.histogram(y, 4);
    a2.bar(x, y);
    a2.stem(x, y);
    a2.states(std::vector<double>{0.0, 1.0}, std::vector<std::string>{"A", "B"});
    a2.shapes().rect(0.0f, 0.0f, 1.0f, 1.0f);
    a2.chunked_line().set_data(x, y);
    a2.series_mut().push_back(std::make_unique<CustomSeries>("plugin_type"));

    auto&                 a3  = src.subplot3d(1, 2, 2);
    std::vector<float>    g   = {0.0f, 1.0f};
    std::vector<float>    z   = {0.0f, 1.0f, 1.0f, 0.0f};
    std::vector<float>    tri = {0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    a3.line3d(x, y, x);
    a3.scatter3d(x, y, x);
    a3.surface(g, g, z);
    a3.mesh(tri, idx);
    a3.shapes3d().sphere(0.0f, 0.0f, 0.0f, 1.0f);

    // The figure holds exactly one of each Series subclass.
    const std::set<std::type_index> every_type = {
        typeid(LineSeries),        typeid(ScatterSeries),   typeid(ImageSeries),
        typeid(ContourSeries),     typeid(BandSeries),      typeid(BoxPlotSeries),
        typeid(ViolinSeries),      typeid(HistogramSeries), typeid(BarSeries),
        typeid(StemSeries),        typeid(StateSeries),     typeid(ShapeSeries),
        typeid(ChunkedLineSeries), typeid(CustomSeries),    typeid(LineSeries3D),
        typeid(ScatterSeries3D),   typeid(SurfaceSeries),   typeid(MeshSeries),
        typeid(ShapeSeries3D),
    };
    std::set<std::type_index> built;
    size_t                    built_count = 0;
    for (size_t a = 0; a < axes_slots(src); ++a)
        for (const auto& s : axes_at(src, a)->series())
        {
            const Series& ref = *s;
            built.insert(typeid(ref));
            ++built_count;
        }
    ASSERT_EQ(built, every_type);
    ASSERT_EQ(built_count, every_type.size());

    Figure dst({800, 600});
    ASSERT_TRUE(copy_figure(src, dst));
    ASSERT_EQ(axes_slots(dst), axes_slots(src));
    for (size_t a = 0; a < axes_slots(src); ++a)
    {
        ASSERT_NE(axes_at(dst, a), nullptr) << "axes " << a;
        const auto& in         = axes_at(src, a)->series();
        const auto& out        = axes_at(dst, a)->series();
        auto        type_names = [](const std::vector<std::unique_ptr<Series>>& list)
        {
            std::vector<std::string> names;
            for (const auto& s : list)
            {
                const Series& ref = *s;
                names.push_back(typeid(ref).name());
            }
            return names;
        };
        const auto in_types = type_names(in);
        EXPECT_EQ(type_names(out), in_types) << "axes " << a;
        for (size_t i = 0; i < std::min(in.size(), out.size()); ++i)
        {
            SCOPED_TRACE(std::string("axes ") + std::to_string(a) + " " + in_types[i]);
            EXPECT_EQ(out[i]->auto_color_index(), in[i]->auto_color_index());
            expect_color_eq(out[i]->color(), in[i]->color(), "palette color");
        }
    }
}
