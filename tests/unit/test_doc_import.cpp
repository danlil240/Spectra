// Older .spectra files keep loading.  tests/data/spectra/ holds files saved by
// earlier writers; each test loads one and compares the figure it gives with
// the figure that wrote it, through the document state.
//
// v7_all_types.spectra: version 7, the last before the document state, saved
// from test::build_fixture_figure() by DISABLED_WriteFixture at 8cbc3092.  All
// releases so far wrote version 7; this writer is their superset (newer
// releases only added chunks, which older readers skip).

#include <gtest/gtest.h>
#include <cstdlib>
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

TEST(DocImport, Version7FileLoads)
{
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(fixture_path("v7_all_types.spectra"), loaded));
    Figure built;
    test::build_fixture_figure(built);
    const fb::FigureDocT got  = capture_document(loaded);
    fb::FigureDocT       want = capture_document(built);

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
    test::expect_same_doc(got, want);
}
