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
