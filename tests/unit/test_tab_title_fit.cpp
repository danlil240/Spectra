#include <gtest/gtest.h>

#include "ui/figures/tab_title_fit.hpp"

using spectra::ui::fit_tab_title;

namespace
{
// One unit per codepoint (UTF-8 lead bytes), like a monospace font.
float measure(std::string_view s)
{
    float n = 0.0f;
    for (unsigned char c : s)
        n += (c & 0xC0) != 0x80 ? 1.0f : 0.0f;
    return n;
}
}   // namespace

TEST(TabTitleFit, FittingTitleIsUnchanged)
{
    EXPECT_EQ(fit_tab_title("Figure 3", 8.0f, measure), "Figure 3");
}

TEST(TabTitleFit, KeepsTheTrailingFigureNumber)
{
    EXPECT_EQ(fit_tab_title("Figure 12", 6.0f, measure),
              "Fig\xE2\x80\xA6"
              "12");
    EXPECT_EQ(fit_tab_title("Figure 12", 3.0f, measure),
              "\xE2\x80\xA6"
              "12");
    EXPECT_EQ(fit_tab_title("Figure 12", 8.0f, measure),
              "Figur\xE2\x80\xA6"
              "12");
}

TEST(TabTitleFit, BareNumberWhenEllipsisAndNumberDoNotFit)
{
    EXPECT_EQ(fit_tab_title("Figure 12", 2.0f, measure), "12");
}

TEST(TabTitleFit, TitlesWithoutNumberGetEndEllipsis)
{
    EXPECT_EQ(fit_tab_title("Temperature", 5.0f, measure), "Temp\xE2\x80\xA6");
}

TEST(TabTitleFit, NeverSplitsAMultibyteCharacter)
{
    // "Δt series": the head must not end inside the two-byte Δ.
    const std::string out = fit_tab_title("\xCE\x94t series", 3.0f, measure);
    EXPECT_EQ(out, "\xCE\x94t\xE2\x80\xA6");
}

TEST(TabTitleFit, NothingFitsGivesEmpty)
{
    EXPECT_EQ(fit_tab_title("Figure 1", 0.5f, measure), "");
    // Only one character fits: the bare number wins over "…".
    EXPECT_EQ(fit_tab_title("Figure 1", 1.0f, measure), "1");
    EXPECT_EQ(fit_tab_title("Temperature", 1.0f, measure), "\xE2\x80\xA6");
}

// ─── Tab strip layout ────────────────────────────────────────────────────────

namespace
{
float shown_total(const spectra::ui::TabStripLayout& l)
{
    float t = 0.0f;
    for (float w : l.widths)
        if (w > 0.0f)
            t += w + 1.0f;
    return t;
}
}   // namespace

TEST(TabStripLayout, EverythingFitsUnchanged)
{
    const auto l = spectra::ui::layout_tab_strip({90, 90, 90}, 1, 400, 370, 80);
    EXPECT_FALSE(l.overflow);
    EXPECT_EQ(l.widths, (std::vector<float>{90, 90, 90}));
}

TEST(TabStripLayout, CompressesBeforeHiding)
{
    // 5 tabs of 120 in 470 px: all stay, none below the minimum.
    const auto l = spectra::ui::layout_tab_strip({120, 120, 120, 120, 120}, 2, 500, 470, 80);
    EXPECT_TRUE(l.overflow);
    for (float w : l.widths)
        EXPECT_GE(w, 80.0f);
    EXPECT_LE(shown_total(l), 470.0f + 0.01f);
    EXPECT_GE(l.widths[2], l.widths[0]);   // the active tab is the widest
}

TEST(TabStripLayout, HidesTabsButKeepsTheActiveOne)
{
    std::vector<float> natural(20, 90.0f);
    for (size_t active : {size_t{0}, size_t{7}, size_t{19}})
    {
        const auto l = spectra::ui::layout_tab_strip(natural, active, 430, 400, 80);
        EXPECT_TRUE(l.overflow);
        EXPECT_GT(l.widths[active], 0.0f) << "active " << active;
        size_t shown = 0;
        for (float w : l.widths)
        {
            if (w > 0.0f)
            {
                ++shown;
                EXPECT_GE(w, 79.0f);
            }
        }
        EXPECT_EQ(shown, 4u);
        EXPECT_LE(shown_total(l), 400.0f + 0.01f);
    }
}

TEST(TabStripLayout, VeryNarrowHeaderShowsOnlyTheActiveTab)
{
    const auto l = spectra::ui::layout_tab_strip({90, 90, 90}, 1, 80, 50, 80);
    EXPECT_TRUE(l.overflow);
    EXPECT_EQ(l.widths[0], 0.0f);
    EXPECT_EQ(l.widths[2], 0.0f);
    EXPECT_GT(l.widths[1], 0.0f);
    EXPECT_LE(l.widths[1], 50.0f);
}

// The run of tabs a wheel step moved stays, until another tab becomes active.
TEST(TabStripLayout, ScrolledRunStaysUntilAnotherTabIsActive)
{
    const std::vector<float>    natural(20, 90.0f);
    spectra::ui::TabStripScroll scroll;
    const auto                  shown = [&](size_t active, float avail = 400.0f)
    {
        const auto l =
            spectra::ui::layout_tab_strip(natural, active, avail + 30.0f, avail, 80, 1.0f, &scroll);
        EXPECT_LE(shown_total(l), avail + 0.01f);
        std::vector<size_t> out;
        for (size_t i = 0; i < l.widths.size(); ++i)
            if (l.widths[i] > 0.0f)
                out.push_back(i);
        EXPECT_EQ(l.hidden, natural.size() - out.size());
        return out;
    };
    using Tabs = std::vector<size_t>;
    EXPECT_EQ(shown(19), (Tabs{16, 17, 18, 19}));
    scroll.first -= 4;
    EXPECT_EQ(shown(19), (Tabs{12, 13, 14, 15}));   // the active tab is not among them
    EXPECT_EQ(shown(19), (Tabs{12, 13, 14, 15}));
    // A tab that is shown can be chosen without moving the others.
    EXPECT_EQ(shown(13), (Tabs{12, 13, 14, 15}));
    EXPECT_EQ(shown(5), (Tabs{5, 6, 7, 8}));
    EXPECT_EQ(shown(10), (Tabs{7, 8, 9, 10}));
    // A narrower window keeps the active one.
    EXPECT_EQ(shown(10, 200.0f), (Tabs{9, 10}));
    scroll.first = 100;
    EXPECT_EQ(shown(10, 200.0f), (Tabs{18, 19}));
}

// The slot follows the tabs as they are drawn: the room of the dragged tab
// counts, and so do the tabs that are only in the list.
TEST(TabDrop, SlotFollowsTheDrawnTabs)
{
    using spectra::ui::tab_drop_at;
    const std::vector<float> w(4, 99.0f);   // tab i covers 100 i .. 100 i + 99
    // Tab 0 over the right half of tab 1: behind that one, not behind tab 2.
    auto d = tab_drop_at(w, 0.0f, 170.0f, 0);
    EXPECT_TRUE(d.moves);
    EXPECT_EQ(d.slot, 1u);
    EXPECT_EQ(d.before, 2u);
    // Over the left half it is still at its own place.
    d = tab_drop_at(w, 0.0f, 120.0f, 0);
    EXPECT_FALSE(d.moves);
    EXPECT_EQ(d.slot, 0u);
    d = tab_drop_at(w, 0.0f, 380.0f, 0);
    EXPECT_EQ(d.slot, 3u);
    EXPECT_EQ(d.before, 4u);
    // Back to the left.
    d = tab_drop_at(w, 0.0f, 120.0f, 3);
    EXPECT_EQ(d.slot, 1u);
    EXPECT_EQ(d.before, 1u);
    EXPECT_FALSE(tab_drop_at(w, 0.0f, 330.0f, 2).moves);
    // From another strip.
    d = tab_drop_at(w, 0.0f, 120.0f, SIZE_MAX);
    EXPECT_TRUE(d.moves);
    EXPECT_EQ(d.slot, 1u);
    EXPECT_EQ(tab_drop_at({}, 0.0f, 120.0f, SIZE_MAX).slot, 0u);
}

TEST(TabDrop, HiddenTabsCount)
{
    using spectra::ui::tab_drop_at;
    // Tabs 10 to 13 of 16 are shown.
    std::vector<float> w(16, 0.0f);
    std::fill(w.begin() + 10, w.begin() + 14, 99.0f);
    auto d = tab_drop_at(w, 0.0f, 220.0f, 13);   // the last shown one, one to the left
    EXPECT_TRUE(d.moves);
    EXPECT_EQ(d.slot, 12u);
    EXPECT_EQ(d.before, 12u);
    d = tab_drop_at(w, 0.0f, 10.0f, 13);
    EXPECT_EQ(d.slot, 10u);
    d = tab_drop_at(w, 0.0f, 390.0f, 10);
    EXPECT_EQ(d.slot, 13u);
    EXPECT_EQ(d.before, 16u);
}
