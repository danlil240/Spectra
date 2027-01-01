// Audit S04: legends must stay inside their axes.  Overwide single columns
// are narrowed (labels ellipsized, UTF-8 safe), oversized boxes are clamped,
// and legends that cannot fit even one row in a tiny cell are skipped.

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>

#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "render/text_fit.hpp"
#include "core/figure_layout.hpp"
#include "core/legend_layout.hpp"
#include "draw/legend.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_IMGUI_LEGEND 1
    #include <format>
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "../../third_party/inter_font.hpp"
    #include "ui/overlay/legend_interaction.hpp"
    #include "ui/overlay/legend_swatch.hpp"
    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;

namespace
{

// True if s is well-formed UTF-8 (no codepoint cut in half).
bool valid_utf8(const std::string& s)
{
    for (size_t i = 0; i < s.size();)
    {
        const auto c   = static_cast<unsigned char>(s[i]);
        size_t     len = c < 0x80           ? 1
                         : (c >> 5) == 0x6  ? 2
                         : (c >> 4) == 0xE  ? 3
                         : (c >> 3) == 0x1E ? 4
                                            : 0;
        if (len == 0 || i + len > s.size())
            return false;
        for (size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
                return false;
        i += len;
    }
    return true;
}

// 7 px per codepoint.
float fake_width(const std::string& s, FontSize)
{
    float w = 0.0f;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80)
            w += 7.0f;
    return w;
}

}   // namespace

TEST(LegendBounds, OverwideColumnIsNarrowedToTheRegion)
{
    // col_w > max_w: a single 900 px column in a 230 px region.
    auto g = legend_layout::compute_grid(3, 900.0f, 22.0f, 10.0f, 8.0f, 14.0f, 230.0f, 200.0f);
    EXPECT_EQ(g.cols, 1);
    EXPECT_LE(g.width, 230.0f);
    EXPECT_FLOAT_EQ(legend_layout::column_width(g, 10.0f, 14.0f), 210.0f);
}

TEST(LegendBounds, ColumnWidthUnchangedWhenItFits)
{
    auto g = legend_layout::compute_grid(30, 80.0f, 22.0f, 10.0f, 8.0f, 14.0f, 800.0f, 200.0f);
    EXPECT_GT(g.cols, 1);
    EXPECT_FLOAT_EQ(legend_layout::column_width(g, 10.0f, 14.0f), 80.0f);
}

TEST(LegendBounds, PlaceKeepsOversizedBoxInside)
{
    const Rect vp{100.0f, 50.0f, 200.0f, 120.0f};
    for (auto pos : {LegendPosition::TopLeft,
                     LegendPosition::TopRight,
                     LegendPosition::BottomLeft,
                     LegendPosition::BottomRight})
    {
        const Rect r = legend_layout::place(vp, pos, 500.0f, 400.0f);
        EXPECT_GE(r.x, vp.x);
        EXPECT_GE(r.y, vp.y);
        EXPECT_LE(r.x + r.w, vp.x + vp.w);
        EXPECT_LE(r.y + r.h, vp.y + vp.h);
    }
    EXPECT_FALSE(legend_layout::fits(vp, 500.0f, 40.0f));
    EXPECT_TRUE(legend_layout::fits(vp, 150.0f, 40.0f));
}

TEST(LegendBounds, BestCornerIsHeldWhileFrozenAndMovesAtMostEveryFewSeconds)
{
    using LP          = LegendPosition;
    double last_moved = 0.0;
    // First choice is taken as is.
    EXPECT_EQ(legend_layout::hold_best_corner(LP::None, LP::TopRight, true, 10.0, last_moved),
              LP::TopRight);
    EXPECT_DOUBLE_EQ(last_moved, 10.0);
    // Frozen (live follow / mouse held): never moves, however long ago.
    EXPECT_EQ(legend_layout::hold_best_corner(LP::TopRight, LP::TopLeft, true, 100.0, last_moved),
              LP::TopRight);
    // Not frozen but moved recently: stays.
    EXPECT_EQ(legend_layout::hold_best_corner(LP::TopRight, LP::TopLeft, false, 12.0, last_moved),
              LP::TopRight);
    // After the interval it may move once, then waits again.
    EXPECT_EQ(legend_layout::hold_best_corner(LP::TopRight, LP::TopLeft, false, 16.0, last_moved),
              LP::TopLeft);
    EXPECT_DOUBLE_EQ(last_moved, 16.0);
    EXPECT_EQ(legend_layout::hold_best_corner(LP::TopLeft, LP::BottomLeft, false, 18.0, last_moved),
              LP::TopLeft);
}

// Scoring the corners reads the visible data, so it runs only when its answer
// can move the legend: not on every frame.
TEST(LegendBounds, CornersAreScoredOnlyWhenTheLegendMayMove)
{
    using LP                  = LegendPosition;
    double        last_moved  = 0.0;
    std::uint64_t last_inputs = 0;
    int           scored      = 0;
    LP            corner      = LP::None;
    const auto    frame       = [&](LP best, bool frozen, double now, std::uint64_t inputs)
    {
        const auto score = [&]
        {
            ++scored;
            return best;
        };
        corner = legend_layout::hold_best_corner(corner,
                                                 score,
                                                 frozen,
                                                 now,
                                                 last_moved,
                                                 inputs,
                                                 last_inputs);
        return corner;
    };

    // Placed at once, even while the view follows live data.
    EXPECT_EQ(frame(LP::TopRight, true, 10.0, 1), LP::TopRight);
    EXPECT_EQ(scored, 1);
    // Following: new data every frame, never scored.
    for (int i = 0; i < 50; ++i)
        EXPECT_EQ(frame(LP::TopLeft, true, 20.0 + i, 2 + i), LP::TopRight);
    EXPECT_EQ(scored, 1);
    // The drag or live follow ended: looked at once, then only on a change.
    EXPECT_EQ(frame(LP::TopLeft, false, 80.0, 60), LP::TopLeft);
    EXPECT_EQ(frame(LP::BottomLeft, false, 90.0, 60), LP::TopLeft);
    EXPECT_EQ(scored, 2);
    // Changed, but it moved less than BEST_CORNER_MIN_INTERVAL_S ago.
    EXPECT_EQ(frame(LP::BottomLeft, false, 82.0, 61), LP::TopLeft);
    EXPECT_EQ(scored, 2);
    // Looked at when that time is over, though nothing changed since.
    EXPECT_EQ(frame(LP::BottomLeft, false, 90.0, 61), LP::BottomLeft);
    EXPECT_EQ(scored, 3);
}

TEST(LegendBounds, TinyCellDoesNotFitOneRow)
{
    // A 60 x 30 subplot: compute_grid keeps one row, but it does not fit.
    const Rect vp{0.0f, 0.0f, 60.0f, 30.0f};
    auto       g = legend_layout::compute_grid(2,
                                         120.0f,
                                         22.0f,
                                         10.0f,
                                         8.0f,
                                         14.0f,
                                         vp.w - 2.0f * legend_layout::MARGIN,
                                         vp.h - 2.0f * legend_layout::MARGIN);
    EXPECT_FALSE(legend_layout::fits(vp, g.width, g.height));
}

TEST(LegendBounds, LongUtf8LabelIsEllipsizedOnCodepointBoundaries)
{
    std::string label;
    for (int i = 0; i < 40; ++i)
        label += "\xce\xbc\xe6\xb8\xa9 ";   // "μ温 "
    auto        g      = legend_layout::compute_grid(1,
                                         22.0f + 6.0f + fake_width(label, FontSize::Label),
                                         22.0f,
                                         10.0f,
                                         8.0f,
                                         14.0f,
                                         230.0f,
                                         200.0f);
    const float budget = legend_layout::column_width(g, 10.0f, 14.0f) - 22.0f - 6.0f;
    const auto  fit    = fit_text_to_width(label,
                                       budget,
                                       FontSize::Label,
                                       FontSize::Label,
                                       fake_width,
                                       "\xE2\x80\xA6");
    EXPECT_TRUE(fit.truncated);
    EXPECT_LE(fake_width(fit.text, FontSize::Label), budget);
    EXPECT_FALSE(fit.text.empty());
    EXPECT_TRUE(valid_utf8(fit.text));
}

// ─── S4-U01: inside legends protect the plot area ───────────────────────────

namespace
{
// The QA gallery "layout" scene: 50 long labels at 12 px in a ~530 x 390 plot.
legend_layout::GridLayout dense_grid(LegendPosition pos, const Rect& area, bool capped)
{
    constexpr float col_w = 36.0f + 170.0f, row_h = 18.0f, min_row_h = 14.0f, ovf_w = 60.0f;
    constexpr float pad_x = 10.0f, pad_y = 8.0f;
    if (capped)
        return legend_layout::compute_legend_grid(50,
                                                  col_w,
                                                  row_h,
                                                  min_row_h,
                                                  ovf_w,
                                                  pad_x,
                                                  pad_y,
                                                  legend_layout::COL_GAP,
                                                  area,
                                                  pos);
    return legend_layout::compute_static_grid(50,
                                              col_w,
                                              row_h,
                                              min_row_h,
                                              ovf_w,
                                              pad_x,
                                              pad_y,
                                              legend_layout::COL_GAP,
                                              legend_layout::max_box_w(area, pos),
                                              legend_layout::max_box_h(area, pos));
}
}   // namespace

TEST(LegendCoverageCap, DenseExplicitLegendIsCappedToAShareOfThePlot)
{
    const Rect plot{60.0f, 40.0f, 530.0f, 390.0f};
    for (auto pos : {LegendPosition::TopRight,
                     LegendPosition::TopLeft,
                     LegendPosition::BottomLeft,
                     LegendPosition::BottomRight,
                     LegendPosition::Best})
    {
        const auto before = dense_grid(pos, plot, false);
        const auto after  = dense_grid(pos, plot, true);
        // Uncapped, the legend covers most of the plot (the reported defect).
        EXPECT_GT(legend_layout::grid_coverage(before, plot), 0.6f);
        // Capped: at most INSIDE_MAX_COVERAGE, within half the plot width
        // (one 226 px column here), no scrolling, and every entry is either
        // shown or counted by "+N more".
        EXPECT_LE(legend_layout::grid_coverage(after, plot),
                  legend_layout::INSIDE_MAX_COVERAGE + 1e-4f);
        EXPECT_LE(after.height, legend_layout::INSIDE_MAX_HEIGHT * plot.h + 1e-3f);
        EXPECT_LE(after.width, 0.5f * plot.w + 1e-3f);
        EXPECT_EQ(after.cols, 1);
        EXPECT_FALSE(after.scroll);
        EXPECT_GT(after.overflow, before.overflow);
        EXPECT_EQ(after.shown + after.overflow, 50);
        EXPECT_GE(after.visible_rows, legend_layout::INSIDE_MIN_ROWS);
        // Rows keep at least the tight (font + 2) height: labels are not shrunk.
        EXPECT_GE(after.cell_h, 14.0f);
        EXPECT_TRUE(legend_layout::fits(plot, after.width, after.height, pos));
    }
}

TEST(LegendCoverageCap, SummarisedTallColumnIsCappedToHalfThePlotHeight)
{
    // Wide labels in a tall, narrow plot: one column, summarised, under the
    // area cap but running down nearly the whole plot height.
    const Rect plot{0.0f, 0.0f, 700.0f, 600.0f};
    auto       grid = [&](int n, bool capped)
    {
        return capped ? legend_layout::compute_legend_grid(n,
                                                           300.0f,
                                                           18.0f,
                                                           14.0f,
                                                           60.0f,
                                                           10.0f,
                                                           8.0f,
                                                           legend_layout::COL_GAP,
                                                           plot,
                                                           LegendPosition::TopRight)
                      : legend_layout::compute_static_grid(n,
                                                           300.0f,
                                                           18.0f,
                                                           14.0f,
                                                           60.0f,
                                                           10.0f,
                                                           8.0f,
                                                           legend_layout::COL_GAP,
                                                           300.0f,
                                                           576.0f);
    };
    const auto before = grid(60, false);
    ASSERT_EQ(before.cols, 1);
    ASSERT_GT(before.overflow, 0);
    ASSERT_GT(before.height, 0.8f * plot.h);
    // Narrow max width forces one column for the uncapped reference; the
    // capped grid in the 700 px plot may use two.
    const auto after = grid(60, true);
    EXPECT_LE(after.height, legend_layout::INSIDE_MAX_HEIGHT * plot.h + 0.02f);
    EXPECT_LE(legend_layout::grid_coverage(after, plot),
              legend_layout::INSIDE_MAX_COVERAGE + 1e-4f);
    EXPECT_EQ(after.shown + after.overflow, 60);

    // A complete (not summarised) 12-entry legend is left alone even though
    // it is taller than half of a short plot: it covers little of the area.
    const Rect short_plot{0.0f, 0.0f, 900.0f, 300.0f};
    const auto full = legend_layout::compute_legend_grid(12,
                                                         120.0f,
                                                         18.0f,
                                                         14.0f,
                                                         60.0f,
                                                         10.0f,
                                                         8.0f,
                                                         legend_layout::COL_GAP,
                                                         short_plot,
                                                         LegendPosition::TopRight);
    EXPECT_GT(full.height, legend_layout::INSIDE_MAX_HEIGHT * short_plot.h);
    EXPECT_EQ(full.overflow, 0);
    EXPECT_EQ(full.cols, 1);
}

TEST(LegendCoverageCap, SummarisedLegendInNarrowPaneKeepsToOneQuadrant)
{
    // QA S2-40: 61 short labels ("ch00") in the plot of a narrow split pane
    // at 1024x768.  The legend used two columns, a band across ~85% of the
    // plot width; now it is one column in a corner quadrant.
    const Rect plot{420.0f, 112.0f, 235.0f, 560.0f};
    const auto g = legend_layout::compute_legend_grid(61,
                                                      82.0f,
                                                      22.0f,
                                                      18.0f,
                                                      70.0f,
                                                      10.0f,
                                                      8.0f,
                                                      legend_layout::COL_GAP,
                                                      plot,
                                                      LegendPosition::Best);
    EXPECT_EQ(g.cols, 1);
    EXPECT_LE(g.width, 0.5f * plot.w);
    EXPECT_LE(g.height, legend_layout::INSIDE_MAX_HEIGHT * plot.h + 0.02f);
    EXPECT_LE(legend_layout::grid_coverage(g, plot), 0.25f);
    EXPECT_FALSE(g.scroll);
    EXPECT_GT(g.shown, legend_layout::INSIDE_MIN_ROWS);
    EXPECT_EQ(g.shown + g.overflow, 61);

    // A column wider than half the plot is still given in full (labels are
    // not cut further than the plot itself requires).
    const auto wide = legend_layout::compute_legend_grid(61,
                                                         160.0f,
                                                         22.0f,
                                                         18.0f,
                                                         70.0f,
                                                         10.0f,
                                                         8.0f,
                                                         legend_layout::COL_GAP,
                                                         plot,
                                                         LegendPosition::TopRight);
    EXPECT_EQ(wide.cols, 1);
    EXPECT_FLOAT_EQ(wide.width, 180.0f);
}

TEST(LegendCoverageCap, SmallLegendsAndOutsideStripsAreUnchanged)
{
    const Rect plot{0.0f, 0.0f, 530.0f, 390.0f};
    auto       same = [](const legend_layout::GridLayout& a, const legend_layout::GridLayout& b)
    {
        return a.rows == b.rows && a.cols == b.cols && a.shown == b.shown
               && a.overflow == b.overflow && a.width == b.width && a.height == b.height;
    };
    // A handful of entries covers little of the plot: no cap.
    for (int n : {1, 3, 8})
    {
        const auto un  = legend_layout::compute_static_grid(n,
                                                           150.0f,
                                                           18.0f,
                                                           14.0f,
                                                           60.0f,
                                                           10.0f,
                                                           8.0f,
                                                           legend_layout::COL_GAP,
                                                           506.0f,
                                                           366.0f);
        const auto cap = legend_layout::compute_legend_grid(n,
                                                            150.0f,
                                                            18.0f,
                                                            14.0f,
                                                            60.0f,
                                                            10.0f,
                                                            8.0f,
                                                            legend_layout::COL_GAP,
                                                            plot,
                                                            LegendPosition::TopRight);
        EXPECT_TRUE(same(un, cap)) << n;
        EXPECT_EQ(cap.overflow, 0) << n;
    }
    // The OutsideRight strip is not plot area: never capped.
    const Rect strip{540.0f, 0.0f, 260.0f, 390.0f};
    EXPECT_TRUE(same(dense_grid(LegendPosition::OutsideRight, strip, false),
                     dense_grid(LegendPosition::OutsideRight, strip, true)));
}

TEST(LegendCoverageCap, ShortLegendInTinySubplotKeepsMinimumRows)
{
    // Four entries would cover > 35% of this small cell, but the cap never
    // cuts below INSIDE_MIN_ROWS rows, so they all stay listed.
    const Rect cell{0.0f, 0.0f, 200.0f, 140.0f};
    const auto g = legend_layout::compute_legend_grid(4,
                                                      150.0f,
                                                      18.0f,
                                                      14.0f,
                                                      60.0f,
                                                      10.0f,
                                                      8.0f,
                                                      legend_layout::COL_GAP,
                                                      cell,
                                                      LegendPosition::TopLeft);
    EXPECT_GT(legend_layout::grid_coverage(g, cell), legend_layout::INSIDE_MAX_COVERAGE);
    EXPECT_EQ(g.shown, 4);
    EXPECT_EQ(g.overflow, 0);

    // Twelve entries: capped to four rows (three entries + "+9 more").
    const auto g12 = legend_layout::compute_legend_grid(12,
                                                        150.0f,
                                                        18.0f,
                                                        14.0f,
                                                        60.0f,
                                                        10.0f,
                                                        8.0f,
                                                        legend_layout::COL_GAP,
                                                        cell,
                                                        LegendPosition::TopLeft);
    EXPECT_EQ(g12.visible_rows, legend_layout::INSIDE_MIN_ROWS);
    EXPECT_EQ(g12.shown + g12.overflow, 12);
    EXPECT_EQ(g12.overflow, 9);
}

TEST(LegendScroll, WheelOffsetIsClampedToTheEntryRange)
{
    // 50 entries, 13 visible: offsets 0..37.
    EXPECT_EQ(legend_layout::max_scroll(50, 13), 37);
    EXPECT_EQ(legend_layout::max_scroll(5, 13), 0);
    float off = 0.0f;
    off       = legend_layout::scroll_offset(off, 1.0f, 50, 13);   // wheel up at the top
    EXPECT_FLOAT_EQ(off, 0.0f);
    off = legend_layout::scroll_offset(off, -1.0f, 50, 13);   // one notch down
    EXPECT_FLOAT_EQ(off, legend_layout::SCROLL_ENTRIES_PER_NOTCH);
    EXPECT_EQ(legend_layout::scroll_first(off, 50, 13), 3);
    off = legend_layout::scroll_offset(off, -0.5f, 50, 13);   // trackpad half notch
    EXPECT_EQ(legend_layout::scroll_first(off, 50, 13), 5);   // 4.5 rounds away
    off = legend_layout::scroll_offset(off, -100.0f, 50, 13);
    EXPECT_FLOAT_EQ(off, 37.0f);
    EXPECT_EQ(legend_layout::scroll_first(off, 50, 13), 37);
    off = legend_layout::scroll_offset(off, 2.0f, 50, 13);   // back up
    EXPECT_EQ(legend_layout::scroll_first(off, 50, 13), 31);
    // Entries removed: a stale offset is clamped, a non-finite one resets.
    EXPECT_EQ(legend_layout::scroll_first(37.0f, 20, 13), 7);
    EXPECT_FLOAT_EQ(legend_layout::scroll_offset(37.0f, 0.0f, 20, 13), 7.0f);
    EXPECT_FLOAT_EQ(legend_layout::scroll_offset(NAN, 0.0f, 50, 13), 0.0f);
    EXPECT_EQ(legend_layout::scroll_first(NAN, 50, 13), 0);
}

TEST(LegendScroll, HiddenEntriesAreThoseBeforeAndAfterTheVisibleRun)
{
    auto h = legend_layout::hidden_entry_indices(10, 0, 4);
    EXPECT_EQ(h, (std::vector<int>{4, 5, 6, 7, 8, 9}));
    h = legend_layout::hidden_entry_indices(10, 3, 4);
    EXPECT_EQ(h, (std::vector<int>{0, 1, 2, 7, 8, 9}));
    h = legend_layout::hidden_entry_indices(10, 6, 4);   // scrolled to the end
    EXPECT_EQ(h, (std::vector<int>{0, 1, 2, 3, 4, 5}));
    h = legend_layout::hidden_entry_indices(10, 99, 4);   // clamped
    EXPECT_EQ(h, (std::vector<int>{0, 1, 2, 3, 4, 5}));
    EXPECT_TRUE(legend_layout::hidden_entry_indices(3, 0, 4).empty());
}

#ifdef SPECTRA_TEST_IMGUI_LEGEND

// A display of 200 % shows the same line sample, twice as large.
TEST(LegendBoundsImGui, DashesOfASampleHaveTheScaleOfTheDisplay)
{
    ImGui::CreateContext();
    ImGui::GetIO().Fonts->AddFontDefault();
    ImGui::GetStyle().AntiAliasedLines = false;
    const auto sample                  = [](LineStyle style, float scale)
    {
        ImDrawList dl(ImGui::GetDrawListSharedData());
        dl._ResetForNewFrame();
        dl.Flags = ImDrawListFlags_None;
        draw_line_sample(&dl, 0.0f, 20.0f * scale, 0.0f, style, 2.0f * scale, 0xFFFFFFFFu);
        std::vector<float> x;
        for (const ImDrawVert& v : dl.VtxBuffer)
            x.push_back(v.pos.x - 0.5f);   // AddLine() draws at the centre of a pixel
        return x;
    };
    for (const LineStyle style :
         {LineStyle::Dashed, LineStyle::Dotted, LineStyle::DashDot, LineStyle::DashDotDot})
    {
        SCOPED_TRACE(static_cast<int>(style));
        const std::vector<float> one = sample(style, 1.0f);
        const std::vector<float> two = sample(style, 2.0f);
        ASSERT_GT(one.size(), 4u);
        ASSERT_EQ(two.size(), one.size());
        for (size_t i = 0; i < one.size(); ++i)
            EXPECT_NEAR(two[i], 2.0f * one[i], 0.01f);
    }
    ImGui::DestroyContext();
}

// The interactive legend's ImGui window stays inside a narrow viewport even
// with a very long label, and the label text does not run past its column.
TEST(LegendBoundsImGui, InteractiveLegendStaysInsideNarrowAxes)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    // Untextured AA lines, so only glyph vertices sample the font texture.
    ImGui::GetStyle().AntiAliasedLinesUseTex = false;
    unsigned char* px                        = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    ax.line(x, x).label(
        "A deliberately long legend label \xce\xbc\xe6\xb8\xa9 that would never fit in this narrow "
        "subplot cell at all");
    ax.line(x, x).label("short");
    const Rect vp{20.0f, 30.0f, 220.0f, 160.0f};

    LegendConfig cfg;
    cfg.position = LegendPosition::TopLeft;
    cfg.bg_color = Color{0.2f, 0.2f, 0.2f, 1.0f};   // plain window, no glass card

    ImGui::NewFrame();
    legend.draw(ax, vp, 0, cfg, 1);
    ImGui::Render();

    ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
    ASSERT_NE(win, nullptr);
    EXPECT_GE(win->Pos.x, vp.x);
    EXPECT_GE(win->Pos.y, vp.y);
    EXPECT_LE(win->Pos.x + win->Size.x, vp.x + vp.w);
    EXPECT_LE(win->Pos.y + win->Size.y, vp.y + vp.h);

    // Every vertex the legend emits lies inside the axes, and label glyphs
    // (textured vertices) end before the visibility-icon slot at the right
    // end of the column (window padding pad_x + 4 = 14, eye slot 16).
    const ImVec2 white   = io.Fonts->TexUvWhitePixel;
    const float  label_r = win->Pos.x + win->Size.x - 14.0f - 16.0f;
    int          glyphs  = 0;
    for (const ImDrawVert& v : win->DrawList->VtxBuffer)
    {
        EXPECT_GE(v.pos.x, vp.x - 0.5f);
        EXPECT_LE(v.pos.x, vp.x + vp.w + 0.5f);
        if (v.uv.x != white.x || v.uv.y != white.y)
        {
            ++glyphs;
            EXPECT_LE(v.pos.x, label_r + 0.5f);
        }
    }
    EXPECT_GT(glyphs, 0);
    ImGui::DestroyContext();
}

// In a small plot the automatic legend waits for the pointer; one the user
// placed, and one in a plot with room, are always there.
TEST(LegendBoundsImGui, SmallPlotShowsItsAutomaticLegendOnHover)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    ui::ThemeManager theme;
    Axes             ax;
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f}).label("velocity x");
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 0.0f}).label("velocity y");

    const auto shown = [&](Rect vp, LegendPosition position, ImVec2 pointer)
    {
        LegendInteraction legend;
        legend.set_theme_manager(&theme);
        LegendConfig cfg;
        cfg.position = position;
        io.AddMousePosEvent(pointer.x, pointer.y);
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        const ImGuiWindow* win  = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        const bool         here = win && win->Active;
        ImGui::Render();
        return here;
    };
    const Rect   small{20.0f, 20.0f, 160.0f, 90.0f};
    const Rect   large{20.0f, 20.0f, 600.0f, 400.0f};
    const ImVec2 away(700.0f, 500.0f);
    EXPECT_FALSE(shown(small, LegendPosition::Best, away));
    EXPECT_TRUE(shown(small, LegendPosition::Best, ImVec2(100.0f, 60.0f)));
    EXPECT_TRUE(shown(small, LegendPosition::TopLeft, away));
    EXPECT_TRUE(shown(large, LegendPosition::Best, away));
    ImGui::DestroyContext();
}

// An entry dragged onto another plot moves the series, not the legend; the
// same drag inside its own plot moves the legend.
TEST(LegendBoundsImGui, EntryDraggedToAnotherPlotLeavesTheLegend)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager theme;
    theme.ensure_initialized();
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    ax.line(x, x).label("alpha");
    const Rect   vp{20.0f, 30.0f, 300.0f, 400.0f};
    LegendConfig cfg;
    cfg.position = LegendPosition::TopLeft;

    const auto frame = [&](ImVec2 mouse, bool down)
    {
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
    };
    const auto drag_to = [&](ImVec2 to)
    {
        ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        const ImVec2 row(win->Pos.x + win->Size.x * 0.5f, win->Pos.y + win->Size.y * 0.5f);
        frame(row, false);
        frame(row, true);
        frame(ImVec2(row.x + 20.0f, row.y + 10.0f), true);
        frame(to, true);
        EXPECT_NE(ImGui::GetDragDropPayload(), nullptr);
        frame(to, false);
        frame(to, false);
    };
    for (int i = 0; i < 3; ++i)
        frame(ImVec2(700.0f, 500.0f), false);

    float dx = 0.0f, dy = 0.0f;
    drag_to(ImVec2(600.0f, 200.0f));
    EXPECT_FALSE(legend.drag_offset(1, 0, dx, dy)) << dx << ", " << dy;
    drag_to(ImVec2(200.0f, 200.0f));
    EXPECT_TRUE(legend.drag_offset(1, 0, dx, dy));
    ImGui::DestroyContext();
}

// Ctrl+click on an entry selects its series, and with Shift adds it.  It hides nothing, and
// two quick ones are no double-click, which shows one series alone.
TEST(LegendBoundsImGui, CtrlClickOnAnEntrySelectsItsSeries)
{
    ImGui::CreateContext();
    ImGuiIO& io              = ImGui::GetIO();
    io.DisplaySize           = ImVec2(800.0f, 600.0f);
    io.DeltaTime             = 1.0f / 60.0f;
    io.IniFilename           = nullptr;
    io.ConfigMacOSXBehaviors = false;   // Ctrl is Ctrl
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager theme;
    theme.ensure_initialized();
    LegendInteraction legend;
    legend.set_theme_manager(&theme);
    Axes               ax;
    std::vector<float> x    = {0.0f, 1.0f};
    Series&            line = ax.line(x, x).label("alpha");

    std::vector<bool> selected;   // each time: added?
    int               edits = 0;
    legend.set_select_series(
        [&](AxesBase& axes, Series& series, bool add)
        {
            EXPECT_EQ(&axes, &ax);
            EXPECT_EQ(&series, &line);
            selected.push_back(add);
        });
    legend.set_visibility_edit(
        [&](AxesBase*, const std::string&, const std::function<void()>& change)
        {
            ++edits;
            change();
        });

    const Rect   vp{20.0f, 30.0f, 300.0f, 400.0f};
    LegendConfig cfg;
    cfg.position     = LegendPosition::TopLeft;
    const auto frame = [&]()
    {
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
    };
    for (int i = 0; i < 3; ++i)
        frame();
    const ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
    ASSERT_NE(win, nullptr);
    io.AddMousePosEvent(win->Pos.x + win->Size.x * 0.5f, win->Pos.y + win->Size.y * 0.5f);
    frame();
    const auto click = [&](bool ctrl, bool shift)
    {
        io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
        io.AddKeyEvent(ImGuiMod_Shift, shift);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
    };
    click(true, false);
    click(true, false);   // soon after: a double-click for ImGui
    EXPECT_EQ(selected, (std::vector<bool>{false, false}));
    click(true, true);
    EXPECT_EQ(selected, (std::vector<bool>{false, false, true}));
    EXPECT_EQ(edits, 0);
    EXPECT_TRUE(line.visible());

    for (int i = 0; i < 60; ++i)
        frame();
    click(false, false);
    EXPECT_EQ(selected.size(), 3u);
    EXPECT_EQ(edits, 1);
    EXPECT_FALSE(line.visible());
    ImGui::DestroyContext();
}

// QA S2-13: the row of the series selected on the canvas is highlighted (a
// tinted row with an accent bar); other rows are not.
TEST(LegendBoundsImGui, SelectedSeriesRowIsHighlighted)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager theme;
    theme.ensure_initialized();
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    auto&              a = ax.line(x, x).label("alpha");
    auto&              b = ax.line(x, x).label("beta");
    const Rect         vp{20.0f, 30.0f, 500.0f, 400.0f};
    LegendConfig       cfg;
    cfg.position = LegendPosition::TopLeft;

    const ui::ThemeColors& tc   = theme.colors();
    const Color            fill = LegendInteraction::selected_row_fill(tc);
    const Color            bar  = LegendInteraction::selected_row_bar(tc);
    const ImU32 fill_u32 = ImGui::ColorConvertFloat4ToU32(ImVec4(fill.r, fill.g, fill.b, fill.a));
    const ImU32 bar_u32  = ImGui::ColorConvertFloat4ToU32(ImVec4(bar.r, bar.g, bar.b, bar.a));

    // Lowest / highest y of the vertices in the selection colours.
    auto highlight = [&](float& lo, float& hi)
    {
        ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        lo               = 1e9f;
        hi               = -1e9f;
        int n            = 0;
        if (!win)
            return 0;
        for (const ImDrawVert& v : win->DrawList->VtxBuffer)
        {
            if (v.col != fill_u32 && v.col != bar_u32)
                continue;
            ++n;
            lo = std::min(lo, v.pos.y);
            hi = std::max(hi, v.pos.y);
        }
        return n;
    };
    auto frame = [&]()
    {
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
    };

    float lo = 0.0f, hi = 0.0f;
    frame();
    EXPECT_EQ(highlight(lo, hi), 0);   // nothing selected

    legend.set_selected_series({&b});
    EXPECT_TRUE(legend.is_selected(&b));
    EXPECT_FALSE(legend.is_selected(&a));
    frame();
    ASSERT_GT(highlight(lo, hi), 0);
    // Only beta's (second) row: the highlight starts below the first row.
    const float row_h = hi - lo;
    EXPECT_GT(row_h, 0.0f);
    ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
    ASSERT_NE(win, nullptr);
    EXPECT_GT(lo, win->Pos.y + row_h * 0.5f);
    ImGui::DestroyContext();
}

// The row of a series that was hidden before the legend saw it (a workspace just
// opened) shows its pale name and line, like one hidden in the legend.
TEST(LegendBoundsImGui, ASeriesHiddenFromTheStartShowsItsName)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager   theme;
    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    ax.line(x, x).label("alpha");
    LegendConfig cfg;
    cfg.position        = LegendPosition::TopLeft;
    const auto vertices = [&](LegendInteraction& legend)
    {
        legend.set_theme_manager(&theme);
        ImGui::NewFrame();
        legend.draw(ax, Rect{20.0f, 30.0f, 500.0f, 400.0f}, 0, cfg, 1);
        ImGui::Render();
        return ImGui::FindWindowByName(legend.window_name(1, 0).c_str())->DrawList->VtxBuffer.Size;
    };
    LegendInteraction saw_it_shown;
    vertices(saw_it_shown);
    ax.series_mut()[0]->visible(false);
    LegendInteraction never_saw_it;
    EXPECT_EQ(vertices(never_saw_it), vertices(saw_it_shown));
    ImGui::DestroyContext();
}

// A summarised interactive legend: the "+N more" cell lists the hidden
// entries on hover, and clicking it opens the full (scrollable) legend whose
// rows toggle series visibility like the legend's own rows.
TEST(LegendBoundsImGui, OverflowCellIsDiscoverable)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    for (int i = 0; i < 50; ++i)
        ax.line(x, x).label("Series " + std::to_string(i + 1));
    const Rect vp{20.0f, 30.0f, 380.0f, 200.0f};
    ax.set_viewport(vp);

    LegendConfig cfg;
    cfg.position = LegendPosition::TopLeft;

    auto frame = [&](float mx, float my, bool down)
    {
        io.AddMousePosEvent(mx, my);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
    };

    frame(-100.0f, -100.0f, false);
    const auto* oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_GT(oc->hidden, 0);
    EXPECT_EQ(oc->shown + oc->hidden, 50);
    EXPECT_FALSE(oc->hovered);
    EXPECT_FALSE(oc->popup_open);
    // The cell is inside the plot area.
    EXPECT_GE(oc->cell.x, vp.x);
    EXPECT_LE(oc->cell.y + oc->cell.h, vp.y + vp.h);

    // Hover: tooltip with the hidden entries.
    const float cx = oc->cell.x + 4.0f;
    const float cy = oc->cell.y + oc->cell.h * 0.5f;
    frame(cx, cy, false);
    frame(cx, cy, false);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_TRUE(oc->hovered);

    // Click: the full legend popup opens and lists entries.
    frame(cx, cy, true);
    frame(cx, cy, false);
    frame(cx, cy, false);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    ASSERT_TRUE(oc->popup_open);
    EXPECT_GT(oc->popup_rows, 0);
    EXPECT_GT(oc->popup_list.h, 0.0f);

    // Clicking the first popup row toggles the first series, and the popup stays open.
    ASSERT_TRUE(ax.series()[0]->visible());
    const float rx = oc->popup_list.x + 12.0f;
    const float ry = oc->popup_list.y + 4.0f;
    frame(rx, ry, false);
    frame(rx, ry, true);
    frame(rx, ry, false);
    frame(rx, ry, false);
    EXPECT_FALSE(ax.series()[0]->visible());
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_TRUE(oc->popup_open);

    ImGui::DestroyContext();
}

// S4-R5: a Best legend held by the rate limit after a pan moves when that time is
// over, and not later, on a frame where nothing it depends on changed (a click in
// the Inspector, a selection).
TEST(LegendBoundsImGui, BestCornerStaysPutWhileNothingChanges)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    // A flat line at y = 1 across the plot.
    Axes               ax;
    std::vector<float> x, y;
    for (int i = 0; i <= 200; ++i)
    {
        x.push_back(static_cast<float>(i) / 200.0f);
        y.push_back(1.0f);
    }
    ax.line(x, y).label("alpha");
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.1);   // line along the top: legend at the bottom
    const Rect vp{20.0f, 30.0f, 600.0f, 400.0f};
    ax.set_viewport(vp);

    LegendConfig cfg;
    cfg.position = LegendPosition::Best;

    auto legend_y = [&](float dt)
    {
        io.DeltaTime = dt;
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
        ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        return win ? win->Pos.y : -1.0f;
    };

    legend_y(1.0f / 60.0f);
    const float bottom = legend_y(1.0f / 60.0f);
    ASSERT_GT(bottom, vp.y + vp.h * 0.5f);

    // Pan: the line is now along the bottom.  The corner just moved, so the
    // rate limit holds it at the bottom.
    ax.ylim(0.95, 2.0);
    EXPECT_FLOAT_EQ(legend_y(0.5f), bottom);

    // Over: it moves to the top, and stays while nothing changes.
    for (int i = 0; i < 4; ++i)
        EXPECT_FLOAT_EQ(legend_y(1.0f), bottom) << "frame " << i;
    const float top = legend_y(1.0f);
    EXPECT_LT(top, vp.y + vp.h * 0.5f);
    for (int i = 0; i < 8; ++i)
        EXPECT_FLOAT_EQ(legend_y(1.0f), top) << "frame " << i;

    // It stayed there long enough: the next change moves it at once.
    ax.ylim(0.0, 1.1);
    EXPECT_FLOAT_EQ(legend_y(1.0f), bottom);

    ImGui::DestroyContext();
}

// S4-U01: the summarised interactive legend scrolls its entries with the
// mouse wheel while hovered; the "+N more" cell then summarises the entries
// before and after the visible run (same total), and wheel-up returns.
TEST(LegendBoundsImGui, WheelOverSummarisedLegendScrollsEntries)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    // One frame per event: a wheel event lands in the frame it is sent in.
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    for (int i = 0; i < 50; ++i)
        ax.line(x, x).label("Series " + std::to_string(i + 1));
    const Rect vp{20.0f, 30.0f, 600.0f, 400.0f};
    ax.set_viewport(vp);

    LegendConfig cfg;
    cfg.position = LegendPosition::TopRight;   // explicit inside position

    auto frame = [&](float mx, float my, float wheel)
    {
        io.AddMousePosEvent(mx, my);
        if (wheel != 0.0f)
            io.AddMouseWheelEvent(0.0f, wheel);
        ImGui::NewFrame();
        const bool consumed = legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
        return consumed;
    };

    frame(-100.0f, -100.0f, 0.0f);
    frame(-100.0f, -100.0f, 0.0f);
    ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
    ASSERT_NE(win, nullptr);
    // The capped box covers at most INSIDE_MAX_COVERAGE of the plot.
    EXPECT_LE(win->Size.x * win->Size.y, legend_layout::INSIDE_MAX_COVERAGE * vp.w * vp.h + 1.0f);
    const auto* oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    const int shown  = oc->shown;
    const int hidden = oc->hidden;
    EXPECT_EQ(shown + hidden, 50);
    EXPECT_EQ(oc->first, 0);
    EXPECT_EQ(oc->text, "+" + std::to_string(hidden) + " more");

    // Wheel over the plot but outside the legend: no scroll.
    frame(vp.x + 10.0f, vp.y + vp.h - 10.0f, -1.0f);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_EQ(oc->first, 0);

    // Wheel down over the legend box: the run moves, the click/wheel is consumed.
    const float lx = win->Pos.x + 30.0f;
    const float ly = win->Pos.y + win->Size.y * 0.3f;
    frame(lx, ly, 0.0f);
    EXPECT_TRUE(frame(lx, ly, -1.0f));
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_EQ(oc->first, static_cast<int>(legend_layout::SCROLL_ENTRIES_PER_NOTCH));
    EXPECT_EQ(oc->shown, shown);
    EXPECT_EQ(oc->hidden, hidden);
    // The cell counts the entries above and below the run, not all hidden
    // ones as "more" (S2-40).
    const int above = static_cast<int>(legend_layout::SCROLL_ENTRIES_PER_NOTCH);
    EXPECT_EQ(
        oc->text,
        "\xE2\x86\x91" + std::to_string(above) + " \xE2\x86\x93" + std::to_string(hidden - above));

    // Far down: clamped to the last full page.
    for (int i = 0; i < 30; ++i)
        frame(lx, ly, -1.0f);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_EQ(oc->first, 50 - shown);
    EXPECT_EQ(oc->text, "\xE2\x86\x91" + std::to_string(50 - shown));

    // Hovering "+N more" now lists the entries before the run first.
    const float cx = oc->cell.x + 4.0f;
    const float cy = oc->cell.y + oc->cell.h * 0.5f;
    frame(cx, cy, 0.0f);
    frame(cx, cy, 0.0f);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_TRUE(oc->hovered);
    EXPECT_EQ(oc->tooltip_first, "Series 1");

    // Wheel up returns to the top.
    for (int i = 0; i < 30; ++i)
        frame(lx, ly, 1.0f);
    oc = legend.overflow_cell(1, 0);
    ASSERT_NE(oc, nullptr);
    EXPECT_EQ(oc->first, 0);

    ImGui::DestroyContext();
}

// QA S1-R1 / S2-R2 / S5-R5: the strip the figure layout reserves for an
// outside legend must hold short labels in full when the window draws them
// with the body font (Inter 16 px).  It used to assume a 36 px swatch column
// while the window's row needs 46 px (20 px line sample, gap, eye slot), so
// "ch00" came out as "ch...", "volume" as "volu..." and "sig" as "...".
TEST(LegendBoundsImGui, OutsideStripShowsShortLabelsInFull)
{
    for (const std::vector<std::string>& labels :
         {std::vector<std::string>{"ch00",
                                   "ch01",
                                   "ch02",
                                   "ch03",
                                   "ch04",
                                   "ch05",
                                   "ch06",
                                   "ch07",
                                   "ch08",
                                   "ch09",
                                   "ch10",
                                   "ch11"},
          std::vector<std::string>{"volume"},
          std::vector<std::string>{"sig"},
          std::vector<std::string>{"temperature_c", "motor_rpm"}})
    {
        ImGui::CreateContext();
        ImGuiIO& io                              = ImGui::GetIO();
        io.DisplaySize                           = ImVec2(1500.0f, 900.0f);
        io.DeltaTime                             = 1.0f / 60.0f;
        ImGui::GetStyle().AntiAliasedLinesUseTex = false;
        ImFontConfig fcfg;
        fcfg.FontDataOwnedByAtlas = false;
        fcfg.PixelSnapH           = true;   // as the app bakes it
        ImFont* inter = io.Fonts->AddFontFromMemoryCompressedTTF(InterFont_compressed_data,
                                                                 InterFont_compressed_size,
                                                                 16.0f,   // tokens::FONT_BODY
                                                                 &fcfg);
        ASSERT_NE(inter, nullptr);
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

        ui::ThemeManager  theme;
        LegendInteraction legend;
        legend.set_theme_manager(&theme);
        legend.set_fonts(inter, nullptr);

        Figure             fig({.width = 1500, .height = 900});
        auto&              ax              = fig.subplot(1, 1, 1);
        std::vector<float> x               = {0.0f, 1.0f};
        size_t             glyphs_expected = 0;
        std::set<char>     chars;
        for (const std::string& l : labels)
        {
            ax.line(x, x).label(l);
            glyphs_expected += l.size();
            chars.insert(l.begin(), l.end());
        }
        fig.legend().position = LegendPosition::OutsideRight;
        fig.legend().bg_color = Color{0.2f, 0.2f, 0.2f, 1.0f};   // plain window
        fig.compute_layout();
        ASSERT_GT(ax.outside_legend_area().w, 0.0f);

        ImGui::NewFrame();
        ImGui::PushFont(inter);
        legend.draw(ax, ax.viewport(), 0, fig.legend(), 1);
        ImGui::PopFont();
        ImGui::Render();

        ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        ASSERT_NE(win, nullptr);
        // Every label drawn in full: one glyph quad per character, and only
        // the glyphs of the labels (no '.' of an ellipsis: "sig" -> "...").
        const ImVec2                      white  = io.Fonts->TexUvWhitePixel;
        size_t                            glyphs = 0;
        std::set<std::pair<float, float>> faces;   // first UV of each glyph quad
        for (const ImDrawVert& v : win->DrawList->VtxBuffer)
            if (v.uv.x != white.x || v.uv.y != white.y)
                if (glyphs++ % 4 == 0)
                    faces.insert({v.uv.x, v.uv.y});
        EXPECT_EQ(glyphs, 4 * glyphs_expected) << labels.front();
        EXPECT_EQ(faces.size(), chars.size()) << labels.front();
        // ...inside the reserved strip.
        const Rect strip = ax.outside_legend_area();
        EXPECT_GE(win->Pos.x, strip.x);
        EXPECT_LE(win->Pos.x + win->Size.x, strip.x + strip.w + 0.5f);
        ImGui::DestroyContext();
    }
}

// QA S7-04: spectra-px4 shows two columns of subplots in an ~840 px canvas.
// The outside strip was capped at 40 % of the cell, so "altitude sp (-z)" and
// "eph (horizontal)" were cut to "alti...p (-z)" / "eph...ntal" although the
// plot kept room.  Labels that need it may now take up to 55 % of the cell
// while the plot keeps OUTSIDE_MIN_PLOT_W.
TEST(LegendBoundsImGui, OutsideStripShowsLabelsOfAboutTwentyCharactersInATwoColumnGrid)
{
    for (const std::vector<std::string>& labels :
         {std::vector<std::string>{"altitude (-z)", "altitude sp (-z)"},
          std::vector<std::string>{"eph (horizontal)", "epv (vertical)"}})
    {
        ImGui::CreateContext();
        ImGuiIO& io                              = ImGui::GetIO();
        io.DisplaySize                           = ImVec2(1500.0f, 900.0f);
        io.DeltaTime                             = 1.0f / 60.0f;
        ImGui::GetStyle().AntiAliasedLinesUseTex = false;
        ImFontConfig fcfg;
        fcfg.FontDataOwnedByAtlas = false;
        fcfg.PixelSnapH           = true;   // as the app bakes it
        ImFont* inter = io.Fonts->AddFontFromMemoryCompressedTTF(InterFont_compressed_data,
                                                                 InterFont_compressed_size,
                                                                 16.0f,   // tokens::FONT_BODY
                                                                 &fcfg);
        ASSERT_NE(inter, nullptr);
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

        ui::ThemeManager  theme;
        LegendInteraction legend;
        legend.set_theme_manager(&theme);
        legend.set_fonts(inter, nullptr);

        Figure             fig({.width = 840, .height = 700});
        auto&              ax              = fig.subplot(3, 2, 3);
        std::vector<float> x               = {0.0f, 1.0f};
        size_t             glyphs_expected = 0;
        std::set<char>     chars;
        for (const std::string& l : labels)
        {
            ax.line(x, x).label(l);
            for (char ch : l)
                if (ch != ' ')   // a space draws no quad
                {
                    ++glyphs_expected;
                    chars.insert(ch);
                }
        }
        fig.legend().position = LegendPosition::OutsideRight;
        fig.legend().bg_color = Color{0.2f, 0.2f, 0.2f, 1.0f};   // plain window
        fig.compute_layout();
        ASSERT_GT(ax.outside_legend_area().w, 0.0f);
        EXPECT_GE(ax.viewport().w, 120.0f) << "the plot keeps a usable width";

        ImGui::NewFrame();
        ImGui::PushFont(inter);
        legend.draw(ax, ax.viewport(), 0, fig.legend(), 1);
        ImGui::PopFont();
        ImGui::Render();

        ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
        ASSERT_NE(win, nullptr);
        const ImVec2                      white  = io.Fonts->TexUvWhitePixel;
        size_t                            glyphs = 0;
        std::set<std::pair<float, float>> faces;   // first UV of each glyph quad
        for (const ImDrawVert& v : win->DrawList->VtxBuffer)
            if (v.uv.x != white.x || v.uv.y != white.y)
                if (glyphs++ % 4 == 0)
                    faces.insert({v.uv.x, v.uv.y});
        EXPECT_EQ(glyphs, 4 * glyphs_expected) << labels.front();
        EXPECT_EQ(faces.size(), chars.size()) << labels.front();
        ImGui::DestroyContext();
    }
}

// Legend ImGui windows are pooled: ImGui never frees a window, so a name per
// figure address leaked one window per figure ever shown (soak: +5 windows per
// open/close cycle).  Forgotten figures return their name for reuse.
TEST(LegendBoundsImGui, LegendWindowsAreReusedAfterFigureIsForgotten)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    ax.line(x, x).label("a");
    const Rect   vp{20.0f, 30.0f, 400.0f, 300.0f};
    LegendConfig cfg;
    cfg.position = LegendPosition::TopLeft;

    auto frame = [&](std::initializer_list<uintptr_t> figures)
    {
        ImGui::NewFrame();
        for (uintptr_t f : figures)
            legend.draw(ax, vp, 0, cfg, f);
        ImGui::Render();
    };

    // Two figures side by side: two distinct windows.
    frame({1, 2});
    const std::string w1 = legend.window_name(1, 0);
    const std::string w2 = legend.window_name(2, 0);
    ASSERT_FALSE(w1.empty());
    ASSERT_FALSE(w2.empty());
    EXPECT_NE(w1, w2);
    EXPECT_NE(ImGui::FindWindowByName(w1.c_str()), nullptr);
    const int windows = ImGui::GetCurrentContext()->Windows.Size;

    // Churn: close figure 1, open a new one, many times.  The pool and the
    // ImGui window list stay bounded; the live figure keeps its own window.
    uintptr_t prev = 1;
    for (uintptr_t f = 3; f < 40; ++f)
    {
        legend.forget_figure(prev);
        EXPECT_TRUE(legend.window_name(prev, 0).empty());
        frame({f, 2});
        EXPECT_EQ(legend.window_name(2, 0), w2);
        EXPECT_NE(legend.window_name(f, 0), w2);
        prev = f;
    }
    EXPECT_EQ(legend.legend_window_pool_size(), 2u);
    EXPECT_EQ(ImGui::GetCurrentContext()->Windows.Size, windows);
    ImGui::DestroyContext();
}

// X1: a press anywhere on the plot (or the rail, the status bar) dragged
// the first legend from a stale start point, so the first click after a plot
// moved its legend and marked the figure modified.  Only a press on the
// legend itself may drag it, and only for as long as that press lasts.
TEST(LegendBoundsImGui, OnlyAPressOnTheLegendDragsIt)
{
    ImGui::CreateContext();
    ImGuiIO& io                     = ImGui::GetIO();
    io.DisplaySize                  = ImVec2(1000.0f, 700.0f);
    io.DeltaTime                    = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    ui::ThemeManager  theme;
    LegendInteraction legend;
    legend.set_theme_manager(&theme);

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    ax.line(x, x).label("a");
    ax.line(x, x).label("b");
    const Rect vp{20.0f, 30.0f, 600.0f, 400.0f};
    ax.set_viewport(vp);
    LegendConfig cfg;
    cfg.position = LegendPosition::TopLeft;

    auto frame = [&](float mx, float my, bool down)
    {
        io.AddMousePosEvent(mx, my);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        ImGui::NewFrame();
        legend.draw(ax, vp, 0, cfg, 1);
        ImGui::Render();
    };
    auto moved = [&]()
    {
        float dx = 0.0f, dy = 0.0f;
        return legend.drag_offset(1, 0, dx, dy);
    };

    frame(-100.0f, -100.0f, false);
    frame(-100.0f, -100.0f, false);
    ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
    ASSERT_NE(win, nullptr);
    const float lx = win->Pos.x + win->Size.x - 6.0f;   // on the card, off the rows' text
    const float ly = win->Pos.y + 4.0f;

    // A click elsewhere on the plot does not move the legend.
    frame(400.0f, 300.0f, true);
    frame(410.0f, 310.0f, true);
    frame(410.0f, 310.0f, false);
    EXPECT_FALSE(moved()) << "a press off the legend dragged it";

    // Press on the legend without moving, release, then press elsewhere.
    frame(lx, ly, false);
    frame(lx, ly, true);
    frame(lx, ly, false);
    frame(400.0f, 300.0f, false);
    frame(400.0f, 300.0f, true);
    frame(450.0f, 320.0f, true);
    frame(450.0f, 320.0f, false);
    EXPECT_FALSE(moved()) << "a later press elsewhere dragged the legend pressed before";

    // A real drag of the legend still moves it.
    frame(lx, ly, false);
    frame(lx, ly, true);
    frame(lx + 40.0f, ly + 20.0f, true);
    frame(lx + 40.0f, ly + 20.0f, false);
    float dx = 0.0f, dy = 0.0f;
    ASSERT_TRUE(legend.drag_offset(1, 0, dx, dy));
    EXPECT_NEAR(dx, 40.0f, 1.0f);
    EXPECT_NEAR(dy, 20.0f, 1.0f);

    // Dragged past the edge it stops there, and comes back with the pointer.
    float gx = lx + 40.0f, gy = ly + 20.0f;
    frame(gx, gy, false);
    frame(gx, gy, true);
    frame(gx + 900.0f, gy, true);
    frame(gx + 900.0f, gy, false);
    frame(gx + 900.0f, gy, false);
    const float edge = win->Pos.x;
    gx               = edge + win->Size.x - 6.0f;
    frame(gx, gy, false);
    frame(gx, gy, true);
    frame(gx - 50.0f, gy, true);
    frame(gx - 50.0f, gy, false);
    EXPECT_NEAR(win->Pos.x, edge - 50.0f, 1.0f);

    ImGui::DestroyContext();
}

// X4: at 125% UI scale the window legend draws its labels at 20 px but the
// outside strip is reserved for the 14 px layout font; the automatic font did
// not shrink far enough and "accel_x" was cut to "accel...".
TEST(LegendBoundsImGui, OutsideStripShowsShortLabelsInFullAtLargerUiScale)
{
    // Prefixes of a few names, so the check does not depend on one label
    // happening to hit the rounding.
    std::vector<std::string> labels;
    for (const std::string name : {"accel_x_body", "pressure_kpa", "humidity_pct"})
        for (size_t n = 3; n <= name.size(); ++n)
            labels.push_back(name.substr(0, n));
    for (const float scale : {1.1f, 1.25f, 1.5f})
        for (const std::string& label : labels)
        {
            ImGui::CreateContext();
            ImGuiIO& io    = ImGui::GetIO();
            io.DisplaySize = ImVec2(1500.0f, 900.0f);
            io.DeltaTime   = 1.0f / 60.0f;
            // Dynamic fonts like the app's renderer: every size is baked with
            // its own pixel-snapped advances, so widths are not proportional.
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            ImGui::GetStyle().AntiAliasedLinesUseTex = false;
            ImFontConfig fcfg;
            fcfg.FontDataOwnedByAtlas = false;
            fcfg.OversampleH          = 4;   // as the app bakes it
            fcfg.OversampleV          = 2;
            fcfg.PixelSnapH           = true;
            ImFont* inter = io.Fonts->AddFontFromMemoryCompressedTTF(InterFont_compressed_data,
                                                                     InterFont_compressed_size,
                                                                     16.0f,
                                                                     &fcfg);
            ASSERT_NE(inter, nullptr);

            ui::ThemeManager theme;
            theme.set_ui_scale(scale);
            LegendInteraction legend;
            legend.set_theme_manager(&theme);
            legend.set_fonts(inter, nullptr);

            Figure             fig({.width = 1000, .height = 900});
            auto&              ax = fig.subplot(1, 1, 1);
            std::vector<float> x  = {0.0f, 1.0f};
            ax.line(x, x).label(label);
            fig.legend().position = LegendPosition::OutsideRight;
            fig.legend().bg_color = Color{0.2f, 0.2f, 0.2f, 1.0f};
            layout_figure(fig, Rect{0.0f, 0.0f, 1000.0f, 900.0f}, Margins{}, 0.0f, scale);
            ASSERT_GT(ax.outside_legend_area().w, 0.0f);

            ImGui::NewFrame();
            ImGui::PushFont(inter);
            legend.draw(ax, ax.viewport(), 0, fig.legend(), 1);
            ImGui::PopFont();
            ImGui::Render();

            ImGuiWindow* win = ImGui::FindWindowByName(legend.window_name(1, 0).c_str());
            ASSERT_NE(win, nullptr);
            const ImVec2 white  = io.Fonts->TexUvWhitePixel;
            size_t       glyphs = 0;
            for (const ImDrawVert& v : win->DrawList->VtxBuffer)
                if (v.uv.x != white.x || v.uv.y != white.y)
                    ++glyphs;
            EXPECT_EQ(glyphs, 4 * label.size()) << label << " at " << scale;
            const Rect strip = ax.outside_legend_area();
            EXPECT_LE(win->Pos.x + win->Size.x, strip.x + strip.w + 0.5f) << label;
            ImGui::DestroyContext();
        }
}

#endif

// The legend of a plot that a program streams into jumped between corners.
TEST(LegendBounds, StreamedDataHoldsTheCorner)
{
    legend_layout::StreamingData data;
    // A program that builds its plot is not a stream, nor is a change now and then.
    std::uint64_t n = 0;
    for (int i = 0; i < 3; ++i)
        EXPECT_FALSE(data.update(++n, 0.1 * i));
    for (int i = 1; i < 20; ++i)
        EXPECT_FALSE(data.update(++n, 5.0 * i));
    // Many in a row are, also between them.
    for (int i = 0; i < 10; ++i)
        data.update(++n, 200.0 + 0.1 * i);
    EXPECT_TRUE(data.update(n, 202.0));
    // It ended.
    EXPECT_FALSE(data.update(n, 204.0));
    EXPECT_FALSE(data.update(++n, 204.1));
}

// An exported file has the legend where the window shows it, unless it would
// cover data there at the size of the export.
TEST(StaticLegendPlace, StartsFromTheCornerTheWindowShows)
{
    Figure                   fig({.width = 600, .height = 400});
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    const std::vector<float> flat(5, 0.0f);
    auto&                    line = ax.line(x, flat).label("a");
    ax.xlim(0.0, 4.0);
    ax.ylim(-10.0, 10.0);
    fig.compute_layout();

    const std::vector<std::string> labels{"a"};
    const TextMeasure font{[](const std::string& t) { return 7.0f * static_cast<float>(t.size()); },
                           12.0f};
    auto              place = [&]
    {
        return layout_static_legend(ax,
                                    fig.legend(),
                                    labels,
                                    std::span(&font, 1),
                                    LegendPosition::None);
    };
    const auto alone = place();
    ASSERT_TRUE(alone.has_value());
    EXPECT_NE(alone->corner, LegendPosition::BottomLeft);

    ax.set_shown_legend({.corner = LegendPosition::BottomLeft});
    auto shown = place();
    ASSERT_TRUE(shown.has_value());
    EXPECT_EQ(shown->corner, LegendPosition::BottomLeft);

    // Dragged: the same corner and as far from it.
    ax.set_shown_legend({.corner = LegendPosition::BottomLeft, .dx = 40.0f, .dy = -30.0f});
    const auto dragged = place();
    ASSERT_TRUE(dragged.has_value());
    EXPECT_FLOAT_EQ(dragged->box.x, shown->box.x + 40.0f);
    EXPECT_FLOAT_EQ(dragged->box.y, shown->box.y - 30.0f);

    // Data under it: another corner.
    std::vector<float> many_x, many_y;
    for (int i = 0; i < 2000; ++i)
    {
        many_x.push_back(static_cast<float>(i % 40) * 0.02f);
        many_y.push_back(-10.0f + static_cast<float>(i % 50) * 0.1f);
    }
    line.set_x(many_x).set_y(many_y);
    ax.set_shown_legend({.corner = LegendPosition::BottomLeft});
    shown = place();
    ASSERT_TRUE(shown.has_value());
    EXPECT_NE(shown->corner, LegendPosition::BottomLeft);
}
