// C FFI: any property by name (spectra_set_*) and by state buffer.
// Surface-backed checks skip when no Vulkan device is available.

#include <gtest/gtest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <spectra/spectra_embed_c.h>

#include "doc/doc_state.hpp"

namespace
{
struct EmbedDeleter
{
    void operator()(SpectraEmbed* s) const { spectra_embed_destroy(s); }
};
using EmbedPtr = std::unique_ptr<SpectraEmbed, EmbedDeleter>;

spectra::doc::fb::FigureDocT document(SpectraFigure* fig)
{
    size_t                       size = 0;
    uint8_t*                     buf  = spectra_figure_document(fig, &size);
    spectra::doc::fb::FigureDocT doc;
    if (buf)
        spectra::doc::fb::GetFigureDoc(buf)->UnPackTo(&doc);
    spectra_client_free_reply(buf);
    return doc;
}

struct Plot
{
    EmbedPtr       surface{spectra_embed_create(160, 120)};
    SpectraFigure* fig  = nullptr;
    SpectraAxes*   ax   = nullptr;
    SpectraSeries* line = nullptr;
    int            note = -1;

    Plot()
    {
        if (!surface)
            return;
        const float x[3] = {0.0f, 1.0f, 2.0f};
        fig              = spectra_embed_figure(surface.get());
        ax               = spectra_figure_subplot(fig, 1, 1, 1);
        line             = spectra_axes_line(ax, x, x, 3, "a");
        note             = spectra_axes_text(ax, 0.5f, 0.5f, "note");
    }
};
}   // namespace

TEST(EmbedPropertiesC, NullHandlesAreRefused)
{
    for (const SpectraNode n : {spectra_figure_node(nullptr),
                                spectra_axes_node(nullptr),
                                spectra_annotation_node(nullptr, 0),
                                spectra_series_node(nullptr),
                                SpectraNode{}})
    {
        EXPECT_EQ(spectra_set_bool(n, "visible", 1), 0);
        EXPECT_NE(std::string(spectra_last_error()), "");
        EXPECT_EQ(spectra_node_table(n, 0), nullptr);
        EXPECT_EQ(spectra_set_state(n, 0, nullptr, 0, nullptr, 0), 0);
    }
    size_t size = 1;
    EXPECT_EQ(spectra_figure_document(nullptr, &size), nullptr);
    EXPECT_EQ(size, 0u);
}

TEST(EmbedPropertiesC, TypedSettersReachEveryNode)
{
    Plot p;
    if (!p.surface)
        GTEST_SKIP() << "No Vulkan device";
    const SpectraNode fig = spectra_figure_node(p.fig), ax = spectra_axes_node(p.ax),
                      line = spectra_series_node(p.line),
                      note = spectra_annotation_node(p.ax, p.note);

    EXPECT_EQ(spectra_set_string(fig, "legend_position", "TopLeft"), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_float(ax, "tick_length", 8), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_bool(ax, "minor_grid", 0), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_string(ax, "ylabel", "V"), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_color(ax, "tick_color", 1, 0, 0, 1), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_color(line, "color", 0, 1, 0, 1), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_float(line, "width", 3), 1) << spectra_last_error();   // LineState's
    EXPECT_EQ(spectra_set_int(note, "rotation", 30), 1) << spectra_last_error();

    const auto doc = document(p.fig);
    EXPECT_EQ(doc.figure->legend_position, spectra::doc::fb::LegendPosition::TopLeft);
    ASSERT_EQ(doc.axes.size(), 1u);
    const auto* a = doc.axes[0]->axes.AsAxesState();
    ASSERT_NE(a, nullptr);
    EXPECT_FLOAT_EQ(a->tick_length, 8.0f);
    EXPECT_FALSE(a->minor_grid);
    EXPECT_EQ(a->ylabel, "V");
    EXPECT_FLOAT_EQ(a->tick_color.r(), 1.0f);
    ASSERT_EQ(doc.series.size(), 1u);
    EXPECT_FLOAT_EQ(doc.series[0]->series->color.AsExplicitColor()->rgba.g(), 1.0f);
    EXPECT_EQ(doc.series[0]->series->label, "a");   // the others keep their values
    EXPECT_FLOAT_EQ(doc.series[0]->kind.AsLineState()->width, 3.0f);
    ASSERT_EQ(doc.axes[0]->annotations.size(), 1u);
    EXPECT_FLOAT_EQ(doc.axes[0]->annotations[0]->rotation, 30.0f);
}

TEST(EmbedPropertiesC, DefaultMakesLimitsAutomaticAgain)
{
    Plot p;
    if (!p.surface)
        GTEST_SKIP() << "No Vulkan device";
    const SpectraNode ax = spectra_axes_node(p.ax);
    spectra_axes_set_xlim(p.ax, 0.0, 5.0);
    ASSERT_EQ(spectra_set_float(ax, "tick_length", 8), 1);
    ASSERT_NE(document(p.fig).axes[0]->axes.AsAxesState()->x_limits, nullptr);
    EXPECT_EQ(spectra_set_default(ax, "x_limits"), 1) << spectra_last_error();
    EXPECT_EQ(spectra_set_default(ax, "tick_length"), 1) << spectra_last_error();
    const auto doc = document(p.fig);
    EXPECT_EQ(doc.axes[0]->axes.AsAxesState()->x_limits, nullptr);
    EXPECT_FLOAT_EQ(doc.axes[0]->axes.AsAxesState()->tick_length, 5.0f);
}

TEST(EmbedPropertiesC, WrongNamesAndValuesChangeNothing)
{
    Plot p;
    if (!p.surface)
        GTEST_SKIP() << "No Vulkan device";
    const SpectraNode fig = spectra_figure_node(p.fig), ax = spectra_axes_node(p.ax),
                      line = spectra_series_node(p.line);
    const auto before      = document(p.fig);
    const auto why         = [](const char* part)
    { return std::string(spectra_last_error()).find(part) != std::string::npos; };

    EXPECT_EQ(spectra_set_float(ax, "tick_lenght", 8), 0);
    EXPECT_TRUE(why("tick_lenght")) << spectra_last_error();
    EXPECT_EQ(spectra_set_float(ax, nullptr, 8), 0);
    EXPECT_EQ(spectra_set_float(line, "bar_width", 1), 0);   // another type's
    EXPECT_TRUE(why("LineState")) << spectra_last_error();
    EXPECT_EQ(spectra_set_string(fig, "legend_position", "Middle"), 0);
    EXPECT_TRUE(why("TopLeft")) << spectra_last_error();
    EXPECT_EQ(spectra_set_int(fig, "legend_position", 99), 0);
    EXPECT_EQ(spectra_set_float(ax, "tick_length", std::nan("")), 0);
    EXPECT_EQ(spectra_set_float(ax, "live_window", -1), 0);
    EXPECT_TRUE(why("range")) << spectra_last_error();
    EXPECT_EQ(spectra_set_string(ax, "tick_length", "8"), 0);
    EXPECT_EQ(spectra_set_float(ax, "minor_grid", 1), 0);
    EXPECT_EQ(spectra_set_color(ax, "tick_color", 255, 0, 0, 1), 0);
    EXPECT_EQ(spectra_set_float(ax, "x_limits", 1), 0);   // a struct
    EXPECT_EQ(spectra_set_int(line, "color_type", 1), 0);
    EXPECT_EQ(spectra_set_bool(spectra_annotation_node(p.ax, 7), "visible", 0), 0);

    const uint16_t bad_id    = 999;
    const uint8_t  garbage[] = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_EQ(spectra_set_state(ax, 0, &bad_id, 1, garbage, sizeof garbage), 0);

    EXPECT_TRUE(document(p.fig) == before);
}
