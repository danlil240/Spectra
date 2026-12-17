// Older .spectra files keep loading.  tests/data/spectra/ holds files saved by
// earlier writers; each test loads one and compares the figure it gives with
// the figure that wrote it, through the document state.
//
// Both files are test::build_fixture_figure() saved as version 7, the format
// of every release so far and the last before the document state:
// - v7_all_types.spectra by DISABLED_WriteFixture at 8cbc3092, the last
//   version 7 writer, which saves every series type;
// - v7_v0.5.3_all_types.spectra by release 0.5.3.

#include <gtest/gtest.h>
#include <cstdlib>
#include <functional>
#include <set>
#include <spectra/figure.hpp>
#include <string>

#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "doc_fixture.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;
using namespace spectra::doc;

namespace
{

std::string fixture_path(const char* name)
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/spectra/" + name;
}

}   // namespace

// Writes the fixture with the writer of this build, to $SPECTRA_FIXTURE_OUT.
TEST(DocImport, DISABLED_WriteFixture)
{
    const char* out = std::getenv("SPECTRA_FIXTURE_OUT");
    ASSERT_NE(out, nullptr);
    Figure fig;
    test::build_fixture_figure(fig);
    ASSERT_TRUE(FigureSerializer::save(out, fig));
}

namespace
{

// Loads @p name and compares it with the fixture figure, allowing for what
// version 7 stores as fixed that was automatic.
using Adjust = std::function<void(fb::FigureDocT& want, const fb::FigureDocT& got)>;

// @p not_written: series types the writer skipped.  @p adjust: what else the
// writer lost, set in @p want from @p got.
void check_version7_file(const char*                     name,
                         const std::set<fb::SeriesKind>& not_written = {},
                         const Adjust&                   adjust      = {})
{
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(fixture_path(name), loaded));
    Figure built;
    test::build_fixture_figure(built);
    const fb::FigureDocT got  = capture_document(loaded);
    fb::FigureDocT       want = capture_document(built);

    // Samples, in the same order; the chunked line in one buffer.
    constexpr size_t BLOCK        = size_t{1} << 20;
    const auto       got_samples  = test::samples_of(loaded, BLOCK);
    auto             want_samples = test::samples_of(built, BLOCK);
    ASSERT_EQ(want_samples.size(), want.series.size());
    for (size_t i = want.series.size(); i-- > 0;)
        if (not_written.contains(want.series[i]->kind.type))
        {
            want.series.erase(want.series.begin() + static_cast<std::ptrdiff_t>(i));
            want_samples.erase(want_samples.begin() + static_cast<std::ptrdiff_t>(i));
        }

    // Version 7 stored these automatic values as fixed ones, so they load as
    // set: the 3D axes' x and y limits, the image's extent, and the contour's
    // levels and colour range.
    ASSERT_EQ(got.axes.size(), want.axes.size());
    ASSERT_EQ(got.series.size(), want.series.size());
    for (size_t i = 0; i < want.axes.size(); ++i)
        if (auto* w = want.axes[i]->axes.AsAxes3DState())
        {
            const auto* g = got.axes[i]->axes.AsAxes3DState();
            ASSERT_TRUE(g && g->x_limits && g->y_limits);
            w->x_limits = std::make_unique<fb::Limits>(*g->x_limits);
            w->y_limits = std::make_unique<fb::Limits>(*g->y_limits);
        }
    for (size_t i = 0; i < want.series.size(); ++i)
    {
        if (auto* w = want.series[i]->kind.AsImageState())
        {
            const auto* g = got.series[i]->kind.AsImageState();
            ASSERT_TRUE(g && g->extent);
            w->extent = std::make_unique<fb::Extent>(*g->extent);
        }
        if (auto* w = want.series[i]->kind.AsContourState())
        {
            const auto* g = got.series[i]->kind.AsContourState();
            ASSERT_TRUE(g && g->colormap_range && !g->levels.empty());
            w->level_count    = g->level_count;
            w->levels         = g->levels;
            w->colormap_range = std::make_unique<fb::Range>(*g->colormap_range);
        }
    }
    if (adjust)
        adjust(want, got);
    test::expect_same_doc(got, want);

    // Version 7 stored a contour's node coordinates always, so they load as
    // explicit.
    ASSERT_EQ(got_samples.size(), want_samples.size());
    for (size_t i = 0; i < want_samples.size(); ++i)
        for (size_t k = 0; k < want_samples[i].size() && k < got_samples[i].size(); ++k)
            if (auto* w = want_samples[i][k].samples.AsContourData())
                if (const auto* g = got_samples[i][k].samples.AsContourData())
                {
                    EXPECT_TRUE(w->x_coords.empty() && !g->x_coords.empty());
                    w->x_coords = g->x_coords;
                    w->y_coords = g->y_coords;
                }
    test::expect_same_samples(got_samples, want_samples);
}

}   // namespace

TEST(DocImport, Version7FileLoads)
{
    check_version7_file("v7_all_types.spectra");
}

TEST(DocImport, Version7FileFromRelease053Loads)
{
    // Release 0.5.3 did not save these series types, colorbar labels or grid
    // cells (the 3D axes moves up to the next free cell).  It saved the label
    // size of its day, 14 px, the default then.  Its loader keeps saved
    // limits that differ from the autoscale as fixed: without the skipped
    // series the first axes' y range is narrower, so it loads as set.
    check_version7_file("v7_v0.5.3_all_types.spectra",
                        {fb::SeriesKind::StemState,
                         fb::SeriesKind::ChunkedLineState,
                         fb::SeriesKind::ShapesState,
                         fb::SeriesKind::CustomState,
                         fb::SeriesKind::Shapes3DState},
                        [](fb::FigureDocT& want, const fb::FigureDocT& got)
                        {
                            for (size_t i = 0; i < want.axes.size(); ++i)
                            {
                                auto&       w = *want.axes[i];
                                const auto& g = *got.axes[i];
                                if (auto* a = w.axes.AsAxesState())
                                {
                                    a->label_size     = 14.0f;
                                    a->colorbar_label = "";
                                }
                                if (auto* a = w.axes.AsAxes3DState())
                                {
                                    a->label_size = 14.0f;
                                    w.cell        = 2;
                                }
                                if (i == 0)
                                {
                                    const auto* ga = g.axes.AsAxesState();
                                    ASSERT_TRUE(ga && ga->y_limits);
                                    w.axes.AsAxesState()->y_limits =
                                        std::make_unique<fb::Limits>(*ga->y_limits);
                                }
                            }
                        });
}
