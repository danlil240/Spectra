// A data tip on a series must go when the series is deleted, also on axes the
// renderer drew (and gave its GPU-only removal callback) before the window
// wired them: a new figure's first subplot.  Before the fix the tip kept a
// dangling Series* and clicking it crashed.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <vector>

#include "render/renderer.hpp"
#include "ui/app/series_removal_wiring.hpp"
#include "ui/overlay/data_interaction.hpp"

using namespace spectra;

namespace
{

class SeriesRemovalWiring : public ::testing::Test
{
   protected:
    // The callback the window installs: the renderer's GPU buffers; the UI's
    // own references to the series drop themselves (drop_dead_targets).
    // Counts its calls so the tests can check the wiring actually fires it.
    AxesBase::SeriesRemovedCallback window_cb(int& removed_calls)
    {
        return [&removed_calls](const Series*) { ++removed_calls; };
    }

    // What render_figure_content() leaves on axes it drew first.  Its
    // renderer is never called: the window's callback must replace it.
    static Renderer::SeriesRemovedFallback renderer_fallback() { return {nullptr}; }

    Figure             fig_;
    DataInteraction    di_;
    std::vector<float> x_{0.0f, 1.0f, 2.0f};
    std::vector<float> y_{0.0f, 1.0f, 4.0f};
};

TEST_F(SeriesRemovalWiring, ReplacesRendererFallbackSoDeletingSeriesDropsItsTip)
{
    Axes& ax = fig_.subplot(1, 1, 1);
    ax.set_series_removed_callback(renderer_fallback());
    Series* s = &ax.line(x_, y_);
    di_.add_marker(1.0, 1.0, s, 1, &ax);

    int removed_calls = 0;
    wire_series_removed_callbacks(fig_, window_cb(removed_calls));
    ax.remove_series(0);
    di_.drop_dead_targets();

    EXPECT_EQ(removed_calls, 1);
    EXPECT_TRUE(di_.markers().empty());
}

TEST_F(SeriesRemovalWiring, WiresTwinAxes)
{
    Axes& ax   = fig_.subplot(1, 1, 1);
    Axes& twin = ax.twinx();
    twin.set_series_removed_callback(renderer_fallback());
    Series* s = &twin.line(x_, y_);
    di_.add_marker(1.0, 1.0, s, 1, &twin);

    int removed_calls = 0;
    wire_series_removed_callbacks(fig_, window_cb(removed_calls));
    twin.remove_series(0);
    di_.drop_dead_targets();

    EXPECT_EQ(removed_calls, 1);
    EXPECT_TRUE(di_.markers().empty());
}

TEST_F(SeriesRemovalWiring, KeepsACallbackThatIsNotTheRenderers)
{
    Axes& ax    = fig_.subplot(1, 1, 1);
    int   calls = 0;
    ax.set_series_removed_callback([&calls](const Series*) { ++calls; });
    ax.line(x_, y_);

    int window_calls = 0;
    wire_series_removed_callbacks(fig_, window_cb(window_calls));
    ax.remove_series(0);

    EXPECT_EQ(calls, 1);
}

TEST(SeriesRemovedFallback, IsRecognised)
{
    EXPECT_TRUE(Renderer::is_series_removed_fallback(Renderer::SeriesRemovedFallback{nullptr}));
    EXPECT_FALSE(Renderer::is_series_removed_fallback([](const Series*) {}));
    EXPECT_FALSE(Renderer::is_series_removed_fallback({}));
}

}   // namespace
