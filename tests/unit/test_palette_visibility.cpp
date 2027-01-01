// Auto-assigned series colours stay visible on the plot canvas (audit S07):
// every theme x palette combination, after visible_data_palette(), has each
// auto slot at >= 3:1 contrast against the canvas, with hue preserved, no
// slots collapsing together (also under simulated CVD), and explicit colours
// left untouched.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "draw/limit_draws.hpp"
#include "ui/theme/theme.hpp"

using spectra::ui::CVDType;
using spectra::ui::DataPalette;
using spectra::ui::ThemeManager;
using UiColor = spectra::ui::Color;

namespace
{

constexpr const char* kThemes[] = {"dark", "night", "light", "high_contrast"};
constexpr const char* kPalettes[] =
    {"default", "colorblind", "tol_bright", "tol_muted", "ibm", "wong", "viridis", "monochrome"};

double lin(double c)
{
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

template <typename C>
double luminance(const C& c)
{
    return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}

template <typename A, typename B>
double contrast(const A& a, const B& b)
{
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

// 8-bit quantised, as the colour reaches the framebuffer / SVG.
UiColor quantise(const UiColor& c)
{
    auto q = [](float v) { return std::round(v * 255.0f) / 255.0f; };
    return UiColor(q(c.r), q(c.g), q(c.b), c.a);
}

struct Lab
{
    double L, a, b;
};

Lab oklab(const UiColor& c)
{
    const double r = lin(c.r), g = lin(c.g), b = lin(c.b);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
            1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

double cvd_distance(const UiColor& x, const UiColor& y)
{
    double best = 1e9;
    for (CVDType t :
         {CVDType::None, CVDType::Protanopia, CVDType::Deuteranopia, CVDType::Tritanopia})
    {
        const Lab a = oklab(spectra::ui::simulate_cvd(x, t));
        const Lab b = oklab(spectra::ui::simulate_cvd(y, t));
        best        = std::min(best, std::hypot(a.L - b.L, a.a - b.a, a.b - b.b));
    }
    return best;
}

double min_pairwise(const std::vector<UiColor>& cs)
{
    double best = 1e9;
    for (size_t i = 0; i < cs.size(); ++i)
        for (size_t j = i + 1; j < cs.size(); ++j)
            best = std::min(best, cvd_distance(cs[i], cs[j]));
    return best;
}

bool same_rgb(const UiColor& a, const UiColor& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool ink_slot(const UiColor& c, const UiColor& canvas)
{
    const float luma  = 0.2126f * canvas.r + 0.7152f * canvas.g + 0.0722f * canvas.b;
    const bool  black = c.r == 0.0f && c.g == 0.0f && c.b == 0.0f;
    const bool  white = c.r == 1.0f && c.g == 1.0f && c.b == 1.0f;
    return (black && luma < 0.35f) || (white && luma > 0.65f);
}

class PaletteVisibilityTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ThemeManager::set_current(&tm_);
        tm_.ensure_initialized();
    }
    void TearDown() override { ThemeManager::set_current(nullptr); }

    ThemeManager tm_;
};

}   // namespace

TEST_F(PaletteVisibilityTest, EveryAutoSlotReachesThreeToOneOnAllCombos)
{
    int combos   = 0;
    int adjusted = 0;
    for (const char* theme : kThemes)
    {
        tm_.set_theme(theme);
        const UiColor canvas = tm_.colors().bg_canvas;
        for (const char* name : kPalettes)
        {
            tm_.set_data_palette(name);
            const DataPalette& src = tm_.current_data_palette();
            ASSERT_FALSE(src.colors.empty()) << theme << "/" << name;
            const DataPalette vis = spectra::ui::visible_data_palette(
                src,
                spectra::Color(canvas.r, canvas.g, canvas.b, canvas.a));
            ASSERT_EQ(vis.colors.size(), src.colors.size());
            ++combos;
            for (size_t i = 0; i < src.colors.size(); ++i)
            {
                const UiColor& s = src.colors[i];
                const UiColor& v = vis.colors[i];
                const auto     where =
                    std::string(theme) + "/" + name + " slot " + std::to_string(i + 1);
                if (ink_slot(s, canvas))
                {
                    // Left for adapt_series_color_to_theme() (drawn in text_primary).
                    EXPECT_TRUE(same_rgb(s, v)) << where;
                    EXPECT_GE(
                        contrast(spectra::ui::adapt_series_color_to_theme(v, tm_.colors()), canvas),
                        3.0)
                        << where;
                    continue;
                }
                EXPECT_GE(contrast(v, canvas), 3.0) << where;
                EXPECT_GE(contrast(quantise(v), canvas), 3.0) << where << " (8-bit)";
                EXPECT_EQ(v.a, s.a) << where;
                // Sequential ramps (viridis, monochrome) are rescaled as a whole
                // to keep their lightness order; see SequentialRampsStayMonotonic.
                if (src.sequential)
                    continue;
                if (contrast(s, canvas) >= 3.0)
                {
                    EXPECT_TRUE(same_rgb(s, v)) << where << " passing slot must be unchanged";
                    continue;
                }
                ++adjusted;
                // Lightness moves only away from the canvas.
                const bool light_canvas = luminance(canvas) > 0.18;
                const Lab  ls           = oklab(s);
                const Lab  lv           = oklab(v);
                if (light_canvas)
                    EXPECT_LT(lv.L, ls.L) << where;
                else
                    EXPECT_GT(lv.L, ls.L) << where;
                // Hue preserved (only meaningful for chromatic colours).
                const double cs = std::hypot(ls.a, ls.b);
                const double cv = std::hypot(lv.a, lv.b);
                if (cs > 0.03 && cv > 0.03)
                {
                    const double hs = std::atan2(ls.b, ls.a);
                    const double hv = std::atan2(lv.b, lv.a);
                    double       dh = std::abs(hs - hv) * 180.0 / M_PI;
                    dh              = std::min(dh, 360.0 - dh);
                    EXPECT_LT(dh, 2.0) << where;
                }
            }
        }
    }
    EXPECT_EQ(combos, 32);
    // The audit counted 50 slots below 3:1 across the four themes (the
    // sequential palettes' slots are checked by SequentialRampsStayMonotonic).
    EXPECT_GE(adjusted, 30);
}

TEST_F(PaletteVisibilityTest, AdjustedSlotsStayDistinctIncludingUnderCVD)
{
    for (const char* theme : kThemes)
    {
        tm_.set_theme(theme);
        const UiColor canvas = tm_.colors().bg_canvas;
        for (const char* name : kPalettes)
        {
            tm_.set_data_palette(name);
            const DataPalette& src = tm_.current_data_palette();
            const DataPalette  vis =
                spectra::ui::visible_data_palette(src,
                                                  spectra::Color(canvas.r, canvas.g, canvas.b));
            const double before = min_pairwise(src.colors);
            const double after  = min_pairwise(vis.colors);
            // No pair closer than 0.04 (OKLab, worst of normal / P / D / T) unless the
            // source palette already had them closer.
            EXPECT_GE(after, std::min(before, 0.04) - 1e-3)
                << theme << "/" << name << " before " << before << " after " << after;

            // The colorblind-safety check of test_theme_colorblind.cpp also holds for
            // the colours actually drawn.
            if (!src.colorblind_safe)
                continue;
            for (CVDType t : src.safe_for)
                for (size_t i = 0; i < vis.colors.size(); ++i)
                    for (size_t j = i + 1; j < vis.colors.size(); ++j)
                    {
                        const UiColor a  = spectra::ui::simulate_cvd(vis.colors[i], t);
                        const UiColor b  = spectra::ui::simulate_cvd(vis.colors[j], t);
                        const float   dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
                        EXPECT_GT(std::sqrt(dr * dr + dg * dg + db * db), 0.02f)
                            << theme << "/" << name << " " << i << "," << j;
                    }
        }
    }
}

TEST_F(PaletteVisibilityTest, DefaultDarkPalettesAreUnchanged)
{
    for (const char* theme : {"dark", "night", "high_contrast"})
    {
        tm_.set_theme(theme);
        tm_.set_data_palette("default");
        const UiColor      canvas = tm_.colors().bg_canvas;
        const DataPalette& src    = tm_.current_data_palette();
        const DataPalette  vis =
            spectra::ui::visible_data_palette(src, spectra::Color(canvas.r, canvas.g, canvas.b));
        for (size_t i = 0; i < src.colors.size(); ++i)
            EXPECT_TRUE(same_rgb(src.colors[i], vis.colors[i])) << theme << " " << i;
    }
}

TEST_F(PaletteVisibilityTest, EmptyPaletteUsesDefaultCycle)
{
    const DataPalette vis =
        spectra::ui::visible_data_palette(DataPalette{}, spectra::Color(0.1f, 0.1f, 0.1f));
    ASSERT_EQ(vis.colors.size(), spectra::palette::default_cycle_size);
}

TEST_F(PaletteVisibilityTest, ResolveAdjustsAutoSeriesButNotExplicitColours)
{
    tm_.set_theme("light");
    tm_.set_data_palette("viridis");
    const UiColor  c = tm_.colors().bg_canvas;
    spectra::Color canvas(c.r, c.g, c.b);

    const std::vector<float>      x = {0.0f, 1.0f, 2.0f};
    const std::vector<float>      y = {1.0f, 2.0f, 3.0f};
    spectra::Figure               fig;
    auto&                         ax = fig.subplot(1, 1, 1);
    std::vector<spectra::Series*> autos;
    for (int i = 0; i < 10; ++i)
        autos.push_back(&ax.line(x, y));
    // Viridis slot 10 yellow, chosen explicitly on purpose.
    const spectra::Color yellow = spectra::rgb(0xFD / 255.0f, 0xE7 / 255.0f, 0x25 / 255.0f);
    auto&                explicit_yellow = ax.line(x, y);
    explicit_yellow.color(yellow);
    auto& letter = ax.plot(x, y, "y--");

    spectra::ui::resolve_auto_series_colors(fig, tm_.current_data_palette(), true, canvas);

    const DataPalette vis = spectra::ui::visible_data_palette(tm_.current_data_palette(), canvas);
    for (size_t i = 0; i < autos.size(); ++i)
    {
        ASSERT_TRUE(autos[i]->has_auto_color());
        const auto slot = static_cast<size_t>(autos[i]->auto_color_index());
        const auto got  = autos[i]->color();
        const auto want = vis.colors[slot % vis.colors.size()];
        EXPECT_FLOAT_EQ(got.r, want.r) << i;
        EXPECT_FLOAT_EQ(got.g, want.g) << i;
        EXPECT_FLOAT_EQ(got.b, want.b) << i;
        EXPECT_GE(contrast(got, c), 3.0) << i;
    }
    // Explicit RGB colours are the user's choice and are never adjusted.
    const auto ey = explicit_yellow.color();
    EXPECT_EQ(ey.r, yellow.r);
    EXPECT_EQ(ey.g, yellow.g);
    EXPECT_EQ(ey.b, yellow.b);
    // Format letters keep their tuned light-background shade.
    const auto shade = spectra::format_colors::shade('y', true);
    EXPECT_EQ(letter.color().r, shade.r);
    EXPECT_EQ(letter.color().g, shade.g);
    EXPECT_EQ(letter.color().b, shade.b);
}

TEST_F(PaletteVisibilityTest, SeriesPastThePaletteGetTheirOwnShade)
{
    // 60 CSV channels on one axes: ch00, ch10, ch20 ... shared one colour
    // (S2-40).  The first four passes through the palette (series 1-40 of a
    // 10-colour palette) each have their own shade, and each stays visible.
    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y = {1.0f, 2.0f, 3.0f};
    for (const char* theme : kThemes)
    {
        for (const char* palette : {"default", "colorblind", "tol_bright"})
        {
            SCOPED_TRACE(std::string(theme) + " / " + palette);
            tm_.set_theme(theme);
            tm_.set_data_palette(palette);
            const UiColor        c = tm_.colors().bg_canvas;
            const spectra::Color canvas(c.r, c.g, c.b);
            const bool           light = luminance(c) > 0.4;

            spectra::Figure               fig;
            auto&                         ax = fig.subplot(1, 1, 1);
            std::vector<spectra::Series*> series;
            for (int i = 0; i < 40; ++i)
                series.push_back(&ax.line(x, y));
            spectra::ui::resolve_auto_series_colors(fig, tm_.current_data_palette(), light, canvas);

            const size_t n = tm_.current_data_palette().colors.size();
            ASSERT_GT(n, 0u);
            std::vector<UiColor> got;
            for (const auto* s : series)
            {
                const auto col = s->color();
                got.emplace_back(col.r, col.g, col.b, col.a);
                if (!ink_slot(got.back(), c))
                {
                    EXPECT_GE(contrast(got.back(), c), 3.0 - 1e-3);
                }
            }
            for (size_t i = 0; i < got.size(); ++i)
            {
                if (ink_slot(got[i], c))
                    continue;
                for (size_t j = i + n; j < std::min(got.size(), 4 * n); j += n)
                {
                    const Lab a = oklab(got[i]);
                    const Lab b = oklab(got[j]);
                    EXPECT_GE(std::hypot(a.L - b.L, a.a - b.a, a.b - b.b), 0.04)
                        << "series " << i << " and " << j;
                }
            }
        }
    }
}

// More curves than shades of the palette: series 41 is not drawn like series 11.
TEST_F(PaletteVisibilityTest, ColoursDoNotRepeatAfterTheLastShade)
{
    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    for (const char* theme : kThemes)
    {
        for (const char* palette : {"default", "colorblind", "tol_bright"})
        {
            SCOPED_TRACE(std::string(theme) + " / " + palette);
            tm_.set_theme(theme);
            tm_.set_data_palette(palette);
            const UiColor                 c = tm_.colors().bg_canvas;
            spectra::Figure               fig;
            auto&                         ax = fig.subplot(1, 1, 1);
            std::vector<spectra::Series*> series;
            for (int i = 0; i < 100; ++i)
                series.push_back(&ax.line(x, x));
            spectra::ui::resolve_auto_series_colors(fig,
                                                    tm_.current_data_palette(),
                                                    luminance(c) > 0.4,
                                                    spectra::Color(c.r, c.g, c.b));
            const size_t         n = tm_.current_data_palette().colors.size();
            std::vector<UiColor> got;
            for (const auto* s : series)
                got.emplace_back(s->color().r, s->color().g, s->color().b, s->color().a);
            for (size_t i = 0; i < got.size(); ++i)
            {
                if (ink_slot(got[i], c))
                    continue;
                EXPECT_GE(contrast(got[i], c), 3.0 - 1e-3) << "series " << i;
                for (size_t j = i + n; j < std::min(got.size(), 8 * n); j += n)
                {
                    const Lab a = oklab(got[i]);
                    const Lab b = oklab(got[j]);
                    EXPECT_GE(std::hypot(a.L - b.L, a.a - b.a, a.b - b.b), 0.02)
                        << "series " << i << " and " << j;
                }
            }
        }
    }
}

// The parts of a curve beyond its limits are not taken for the rest of it.
TEST_F(PaletteVisibilityTest, LimitColoursCanBeToldFromEveryCurve)
{
    const auto apart = [](const auto& x, const auto& y)
    {
        const Lab a = oklab(UiColor(x.r, x.g, x.b));
        const Lab b = oklab(UiColor(y.r, y.g, y.b));
        return std::hypot(a.L - b.L, a.a - b.a, a.b - b.b);
    };
    const auto core = [](const UiColor& c) { return spectra::Color(c.r, c.g, c.b); };
    for (const char* theme : kThemes)
        for (const char* palette : kPalettes)
        {
            tm_.set_theme(theme);
            tm_.set_data_palette(palette);
            const auto&          tc     = tm_.colors();
            const spectra::Color canvas = core(tc.bg_canvas);
            const auto&          slots  = tm_.displayed_data_palette("").colors;
            ASSERT_FALSE(slots.empty());
            for (size_t i = 0; i < slots.size(); ++i)
            {
                SCOPED_TRACE(std::string(theme) + "/" + palette + " slot " + std::to_string(i + 1));
                const spectra::Color       curve = core(slots[i]);
                const spectra::LimitColors limits =
                    spectra::limit_colors(core(tc.warning), core(tc.error), curve, canvas);
                EXPECT_GE(apart(limits.warning, curve), 0.12);
                EXPECT_GE(apart(limits.alarm, curve), 0.12);
                EXPECT_GE(apart(limits.warning, limits.alarm), 0.12);
                // As easy to see as the colours of the theme.
                EXPECT_GE(contrast(limits.warning, canvas), 4.5);
                EXPECT_GE(contrast(limits.alarm, canvas), 4.5);
                // The colour of the theme wherever that will do.
                if (apart(tc.warning, curve) >= 0.121)
                {
                    EXPECT_TRUE(
                        same_rgb(UiColor(limits.warning.r, limits.warning.g, limits.warning.b),
                                 UiColor(tc.warning.r, tc.warning.g, tc.warning.b)));
                }
            }
        }
}

// A shade that one of them takes because of the curve is not that of the other one.
TEST_F(PaletteVisibilityTest, AShiftedLimitColourIsNotTakenForTheOtherOne)
{
    const auto apart = [](const spectra::Color& x, const spectra::Color& y)
    {
        const Lab a = oklab(UiColor(x.r, x.g, x.b));
        const Lab b = oklab(UiColor(y.r, y.g, y.b));
        return std::hypot(a.L - b.L, a.a - b.a, a.b - b.b);
    };
    const auto           gray  = [](float v) { return spectra::rgb(v, v, v); };
    const spectra::Color black = gray(0.0f);
    const auto check = [&](const spectra::LimitColors& limits, const spectra::Color& curve)
    {
        EXPECT_GE(apart(limits.warning, curve), 0.12);
        EXPECT_GE(apart(limits.alarm, curve), 0.12);
        EXPECT_GE(apart(limits.warning, limits.alarm), 0.12);
    };
    {
        SCOPED_TRACE("the warning moves");
        check(spectra::limit_colors(gray(0.5f), gray(0.65f), gray(0.5f), black), gray(0.5f));
    }
    {
        SCOPED_TRACE("the alarm moves");
        check(spectra::limit_colors(gray(0.65f), gray(0.5f), gray(0.5f), black), gray(0.5f));
    }
    {
        SCOPED_TRACE("both move");
        check(spectra::limit_colors(gray(0.5f), gray(0.62f), gray(0.56f), black), gray(0.56f));
    }
}

TEST_F(PaletteVisibilityTest, UsesEffectiveSurfaceNotThemeCanvas)
{
    // Dark theme, but the figure paints a light background: yellow must darken.
    tm_.set_theme("dark");
    tm_.set_data_palette("colorblind");
    spectra::FigureStyle style;
    style.background_override    = true;
    style.background             = spectra::rgb(1.0f, 1.0f, 1.0f);
    const spectra::Color surface = spectra::ui::effective_figure_background(style, tm_.colors());
    const DataPalette vis = spectra::ui::visible_data_palette(tm_.current_data_palette(), surface);
    const UiColor     yellow = vis.colors[3];   // Okabe-Ito yellow #F0E442
    EXPECT_GE(contrast(yellow, surface), 3.0);
    EXPECT_LT(oklab(yellow).L, oklab(UiColor::from_hex(0xF0E442)).L);

    // The same palette on the dark canvas leaves yellow alone.
    const UiColor     dark = tm_.colors().bg_canvas;
    const DataPalette on_dark =
        spectra::ui::visible_data_palette(tm_.current_data_palette(),
                                          spectra::Color(dark.r, dark.g, dark.b));
    EXPECT_TRUE(same_rgb(on_dark.colors[3], tm_.current_data_palette().colors[3]));
}

// Issue #104: Tableau 10's olive (#BCBD22) and cyan (#17BECF) sit near 2:1 on a
// white canvas.  The draw-time adjustment must lift them (and every other weak
// slot) to >= 3:1 on the light theme canvas and on pure white, keeping their hue.
TEST_F(PaletteVisibilityTest, TableauOliveAndCyanReadableOnWhite)
{
    tm_.set_theme("light");
    tm_.set_data_palette("default");
    const DataPalette& src = tm_.current_data_palette();
    ASSERT_EQ(src.colors.size(), spectra::palette::light_cycle_size);

    constexpr size_t OLIVE = 6;
    constexpr size_t CYAN  = 4;
    const UiColor    white(1.0f, 1.0f, 1.0f);
    EXPECT_LT(contrast(src.colors[OLIVE], white), 3.0);   // weak as authored
    EXPECT_LT(contrast(src.colors[CYAN], white), 3.0);

    const UiColor theme_canvas = tm_.colors().bg_canvas;
    for (const UiColor& canvas : {white, theme_canvas})
    {
        const DataPalette vis =
            spectra::ui::visible_data_palette(src, spectra::Color(canvas.r, canvas.g, canvas.b));
        for (size_t i = 0; i < vis.colors.size(); ++i)
            EXPECT_GE(contrast(quantise(vis.colors[i]), canvas), 3.0) << "slot " << i;
        for (size_t i : {OLIVE, CYAN})
        {
            const Lab    a   = oklab(src.colors[i]);
            const Lab    b   = oklab(vis.colors[i]);
            const double hue = std::abs(std::atan2(a.b, a.a) - std::atan2(b.b, b.a));
            EXPECT_LT(hue, 0.15) << "slot " << i << " changed hue";
        }
    }
}

// Sequential palettes keep their lightness ramp after the visibility
// adjustment (round-2 follow-up): on Light, viridis' lime/yellow tail used to
// be pulled to the same 3:1 lightness, flattening the ramp.
TEST_F(PaletteVisibilityTest, SequentialRampsStayMonotonic)
{
    for (const char* theme : kThemes)
    {
        tm_.set_theme(theme);
        const UiColor canvas = tm_.colors().bg_canvas;
        for (const char* name : {"viridis", "monochrome"})
        {
            tm_.set_data_palette(name);
            const DataPalette& src = tm_.current_data_palette();
            ASSERT_TRUE(src.sequential) << name;
            const DataPalette vis = spectra::ui::visible_data_palette(
                src,
                spectra::Color(canvas.r, canvas.g, canvas.b, 1.0f));
            std::vector<double> ls, lv;
            for (size_t i = 0; i < src.colors.size(); ++i)
            {
                if (ink_slot(src.colors[i], canvas))
                    continue;
                const auto where = std::string(theme) + "/" + name + " slot " + std::to_string(i);
                EXPECT_GE(contrast(quantise(vis.colors[i]), canvas), 3.0) << where;
                ls.push_back(oklab(src.colors[i]).L);
                lv.push_back(oklab(vis.colors[i]).L);
            }
            ASSERT_GE(lv.size(), 3u);
            const double dir = ls.back() > ls.front() ? 1.0 : -1.0;
            for (size_t k = 1; k < lv.size(); ++k)
            {
                // Same order as the source, and no two neighbours collapsed.
                EXPECT_GT((lv[k] - lv[k - 1]) * dir, 0.015)
                    << theme << "/" << name << " step " << k << " " << lv[k - 1] << " -> " << lv[k];
            }
        }
    }
}

// Settings / colour-picker swatches show the colours auto series are drawn
// with on the current canvas, not the raw palette definition.
TEST_F(PaletteVisibilityTest, DisplayedPaletteIsCanvasAdjusted)
{
    tm_.set_theme("light");
    tm_.set_data_palette("viridis");
    const UiColor      canvas = tm_.colors().bg_canvas;
    const DataPalette& raw    = tm_.current_data_palette();
    const DataPalette  want =
        spectra::ui::visible_data_palette(raw, spectra::Color(canvas.r, canvas.g, canvas.b, 1.0f));
    const DataPalette shown = tm_.displayed_data_palette();
    ASSERT_EQ(shown.colors.size(), want.colors.size());
    bool differs_from_raw = false;
    for (size_t i = 0; i < shown.colors.size(); ++i)
    {
        EXPECT_TRUE(same_rgb(shown.colors[i], want.colors[i])) << i;
        differs_from_raw = differs_from_raw || !same_rgb(shown.colors[i], raw.colors[i]);
    }
    EXPECT_TRUE(differs_from_raw);

    // Named lookup ("default" = the theme's own palette) and cache refresh on
    // theme change.
    const DataPalette by_name = tm_.displayed_data_palette("viridis");
    EXPECT_TRUE(same_rgb(by_name.colors.back(), want.colors.back()));
    tm_.set_theme("dark");
    const UiColor     dark_canvas = tm_.colors().bg_canvas;
    const DataPalette dark_want   = spectra::ui::visible_data_palette(
        tm_.current_data_palette(),
        spectra::Color(dark_canvas.r, dark_canvas.g, dark_canvas.b, 1.0f));
    const DataPalette dark_shown = tm_.displayed_data_palette();
    for (size_t i = 0; i < dark_shown.colors.size(); ++i)
        EXPECT_TRUE(same_rgb(dark_shown.colors[i], dark_want.colors[i])) << i;
}

// The swatch Settings and the colour picker draw for each slot is the colour
// the plotted series reaches the screen with: auto colour resolution (as the
// renderer does it) followed by the final adapt_series_color_to_theme() ink
// step.  Pure-black slots (colorblind 8, wong 1, monochrome 1) are drawn in the
// theme foreground on dark themes, so their swatches must be too.
TEST_F(PaletteVisibilityTest, DisplayedSwatchesMatchResolvedSeriesOnEveryTheme)
{
    int ink_swatches = 0;
    for (const char* theme : kThemes)
    {
        tm_.set_theme(theme);
        for (const char* name : kPalettes)
        {
            tm_.set_data_palette(name);
            const DataPalette shown = tm_.displayed_data_palette();
            const size_t      n     = shown.colors.size();
            ASSERT_GT(n, 0u) << theme << "/" << name;

            spectra::Figure                   fig;
            auto&                             ax  = fig.subplot(1, 1, 1);
            const float                       x[] = {0.0f, 1.0f};
            std::vector<spectra::LineSeries*> lines;
            for (size_t i = 0; i < n; ++i)
                lines.push_back(&ax.line(x, x));
            // Same calls as Renderer::begin_render_pass().
            const auto surface = tm_.plot_surface_colors(fig.style());
            spectra::ui::resolve_auto_series_colors(
                fig,
                tm_.plot_surface_data_palette(fig.style()),
                spectra::ui::is_light_plot_background(surface),
                spectra::ui::effective_figure_background(fig.style(), surface));

            const UiColor& canvas = tm_.colors().bg_canvas;
            for (size_t i = 0; i < n; ++i)
            {
                const spectra::Color drawn =
                    spectra::ui::adapt_series_color_to_theme(lines[i]->color(), surface);
                const UiColor& sw = shown.colors[i];
                EXPECT_TRUE(sw.r == drawn.r && sw.g == drawn.g && sw.b == drawn.b
                            && sw.a == drawn.a)
                    << theme << "/" << name << " slot " << i + 1 << ": swatch " << sw.r << ","
                    << sw.g << "," << sw.b << " vs drawn " << drawn.r << "," << drawn.g << ","
                    << drawn.b;
                if (ink_slot(tm_.current_data_palette().colors[i], canvas))
                {
                    ++ink_swatches;
                    EXPECT_TRUE(same_rgb(sw, tm_.colors().text_primary.with_alpha(sw.a)))
                        << theme << "/" << name << " slot " << i + 1;
                }
            }
            // Named lookup gives the same final colours.
            const DataPalette by_name = tm_.displayed_data_palette(name);
            ASSERT_EQ(by_name.colors.size(), n);
            for (size_t i = 0; i < n; ++i)
                EXPECT_TRUE(same_rgb(by_name.colors[i], shown.colors[i]))
                    << theme << "/" << name << " slot " << i + 1;
        }
    }
    // colorblind 8, wong 1, monochrome 1 on night, dark and high_contrast.
    EXPECT_EQ(ink_swatches, 9);
}
