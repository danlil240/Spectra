#include "draw/data_palette.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_states.hpp>

namespace spectra::ui
{

// ─── Auto series colour visibility (see visible_data_palette in data_palette.hpp) ──

namespace
{

struct Rgb
{
    double r = 0.0, g = 0.0, b = 0.0;
};

struct OkLab
{
    double L = 0.0, a = 0.0, b = 0.0;
};

double srgb_to_linear(double c)
{
    return (c <= 0.04045) ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double linear_to_srgb(double c)
{
    return (c <= 0.0031308) ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

double clamp_unit(double v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

// Exact WCAG 2.1 relative luminance of an sRGB colour (piecewise transfer).
double exact_luminance(const Rgb& c)
{
    return 0.2126 * srgb_to_linear(c.r) + 0.7152 * srgb_to_linear(c.g)
           + 0.0722 * srgb_to_linear(c.b);
}

double exact_contrast(const Rgb& a, const Rgb& b)
{
    const double la = exact_luminance(a);
    const double lb = exact_luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

OkLab srgb_to_oklab(const Rgb& c)
{
    const double r = srgb_to_linear(c.r);
    const double g = srgb_to_linear(c.g);
    const double b = srgb_to_linear(c.b);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
            1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

// OKLab -> linear sRGB (may fall outside [0, 1]).
Rgb oklab_to_linear(const OkLab& c)
{
    const double l = std::pow(c.L + 0.3963377774 * c.a + 0.2158037573 * c.b, 3.0);
    const double m = std::pow(c.L - 0.1055613458 * c.a - 0.0638541728 * c.b, 3.0);
    const double s = std::pow(c.L - 0.0894841775 * c.a - 1.2914855480 * c.b, 3.0);
    return {4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
            -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
            -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s};
}

bool in_srgb_gamut(const Rgb& lin)
{
    constexpr double EPS = 1e-6;
    return lin.r >= -EPS && lin.r <= 1.0 + EPS && lin.g >= -EPS && lin.g <= 1.0 + EPS
           && lin.b >= -EPS && lin.b <= 1.0 + EPS;
}

// OKLCh -> sRGB at lightness L and hue h, keeping as much of chroma C as the
// sRGB gamut allows (hue is never changed).
Rgb oklch_to_srgb_in_gamut(double L, double C, double h)
{
    auto lin_at = [&](double chroma)
    { return oklab_to_linear({L, chroma * std::cos(h), chroma * std::sin(h)}); };
    double chroma = C;
    if (!in_srgb_gamut(lin_at(C)))
    {
        double lo = 0.0;
        double hi = C;
        for (int i = 0; i < 24; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            if (in_srgb_gamut(lin_at(mid)))
                lo = mid;
            else
                hi = mid;
        }
        chroma = lo;
    }
    const Rgb lin = lin_at(chroma);
    return {clamp_unit(linear_to_srgb(clamp_unit(lin.r))),
            clamp_unit(linear_to_srgb(clamp_unit(lin.g))),
            clamp_unit(linear_to_srgb(clamp_unit(lin.b)))};
}

// Rounds to the 8-bit value the colour is drawn / exported with, so the
// contrast measured here is the contrast that reaches the framebuffer or SVG.
Rgb quantise_8bit(const Rgb& c)
{
    return {std::round(c.r * 255.0) / 255.0,
            std::round(c.g * 255.0) / 255.0,
            std::round(c.b * 255.0) / 255.0};
}

// Moves @p src's OKLab lightness toward @p toward_l (0 or 1), keeping hue,
// until its 8-bit contrast against @p canvas reaches @p goal (or the end is
// reached).
Rgb lightness_to_contrast(const Rgb& src, const Rgb& canvas, double toward_l, double goal)
{
    const OkLab  lab = srgb_to_oklab(src);
    const double C   = std::hypot(lab.a, lab.b);
    const double h   = std::atan2(lab.b, lab.a);
    auto         at  = [&](double t)
    { return quantise_8bit(oklch_to_srgb_in_gamut(lab.L + (toward_l - lab.L) * t, C, h)); };
    double lo = 0.0;
    double hi = 1.0;
    for (int i = 0; i < 30; ++i)
    {
        const double mid = 0.5 * (lo + hi);
        if (exact_contrast(at(mid), canvas) >= goal)
            hi = mid;
        else
            lo = mid;
    }
    return at(hi);
}

// Smallest OKLab distance between @p a and @p b under normal vision and the
// three simulated dichromacies.
double cvd_aware_distance(const Rgb& a, const Rgb& b)
{
    double best = std::numeric_limits<double>::max();
    for (CVDType t :
         {CVDType::None, CVDType::Protanopia, CVDType::Deuteranopia, CVDType::Tritanopia})
    {
        const Color sa = simulate_cvd(
            Color(static_cast<float>(a.r), static_cast<float>(a.g), static_cast<float>(a.b)),
            t);
        const Color sb = simulate_cvd(
            Color(static_cast<float>(b.r), static_cast<float>(b.g), static_cast<float>(b.b)),
            t);
        const OkLab la = srgb_to_oklab({sa.r, sa.g, sa.b});
        const OkLab lb = srgb_to_oklab({sb.r, sb.g, sb.b});
        best           = std::min(best, std::hypot(la.L - lb.L, la.a - lb.a, la.b - lb.b));
    }
    return best;
}

// Sequential-palette path of visible_data_palette().  The non-ink slots are
// treated as one ramp: every slot's OKLab lightness is scaled toward the
// anchor (the ramp end farthest from the canvas) by the largest common factor
// that brings all slots to @p goal, so the lightness order survives.  When
// that squeezes neighbours closer than @p min_distance (CVD-aware OKLab, or
// the source's own closest pair if smaller) the anchor itself moves outward —
// as little as needed — to give the ramp more room.  Hue and chroma are kept
// (chroma only as far as the gamut allows).  Returns false (and leaves @p out
// alone) when the slots are not a strictly monotonic lightness ramp.
template <typename InkFn>
bool keep_ramp_visible(const std::vector<Rgb>& src,
                       const Rgb&              bg,
                       InkFn                   ink_slot,
                       double                  toward_l,
                       double                  goal,
                       double                  min_distance,
                       DataPalette&            out)
{
    std::vector<size_t> ramp;
    for (size_t i = 0; i < src.size(); ++i)
        if (!ink_slot(src[i]))
            ramp.push_back(i);
    if (ramp.size() < 3)
        return false;

    struct Lch
    {
        double L, C, h;
    };
    std::vector<Lch> lch(src.size());
    for (size_t i : ramp)
    {
        const OkLab lab = srgb_to_oklab(src[i]);
        lch[i]          = {lab.L, std::hypot(lab.a, lab.b), std::atan2(lab.b, lab.a)};
    }
    // Strictly monotonic lightness, either direction.
    int dir = 0;
    for (size_t k = 1; k < ramp.size(); ++k)
    {
        const double d = lch[ramp[k]].L - lch[ramp[k - 1]].L;
        const int    s = d > 1e-6 ? 1 : (d < -1e-6 ? -1 : 0);
        if (s == 0 || (dir != 0 && s != dir))
            return false;
        dir = s;
    }

    // Anchor: the end whose lightness lies farthest in the contrast direction.
    const size_t first    = ramp.front();
    const size_t last     = ramp.back();
    const bool   last_far = (toward_l > 0.5) == (lch[last].L > lch[first].L);
    const size_t anchor   = last_far ? last : first;

    double want = min_distance;
    for (size_t a = 0; a < ramp.size(); ++a)
        for (size_t b = a + 1; b < ramp.size(); ++b)
            want = std::min(want, cvd_aware_distance(src[ramp[a]], src[ramp[b]]));

    // The ramp for anchor lightness L_a and scale factor s: the anchor sits at
    // L_a and every other slot keeps s times its lightness offset from it.
    std::vector<Rgb> cur(src.size());
    auto             colour_at = [&](size_t i, double L_a, double s)
    {
        if (i == anchor && L_a == lch[anchor].L)
            return src[anchor];
        const double L = L_a + (lch[i].L - lch[anchor].L) * s;
        return quantise_8bit(oklch_to_srgb_in_gamut(L, lch[i].C, lch[i].h));
    };
    auto all_pass = [&](double L_a, double s)
    {
        for (size_t i : ramp)
            if (exact_contrast(colour_at(i, L_a, s), bg) < goal)
                return false;
        return true;
    };
    // Largest feasible scale for anchor lightness L_a; fills `cur`.
    auto solve = [&](double L_a)
    {
        double lo = 0.0;
        double hi = 1.0;
        if (all_pass(L_a, 1.0))
            lo = 1.0;
        else
            for (int it = 0; it < 30; ++it)
            {
                const double mid = 0.5 * (lo + hi);
                if (all_pass(L_a, mid))
                    lo = mid;
                else
                    hi = mid;
            }
        for (size_t i : ramp)
        {
            Rgb c = colour_at(i, L_a, lo);
            // Same lightness but another hue can differ slightly in
            // luminance: nudge any remaining shortfall outward on its own.
            if (exact_contrast(c, bg) < goal)
                c = lightness_to_contrast(c, bg, toward_l, goal);
            cur[i] = c;
        }
    };
    auto min_distance_now = [&]()
    {
        double d = std::numeric_limits<double>::max();
        for (size_t a = 0; a < ramp.size(); ++a)
            for (size_t b = a + 1; b < ramp.size(); ++b)
                d = std::min(d, cvd_aware_distance(cur[ramp[a]], cur[ramp[b]]));
        return d;
    };

    // Anchor lightness: its own, moved outward first if the anchor itself
    // fails, then only as far as distinctness requires.
    double L_a0 = lch[anchor].L;
    if (exact_contrast(src[anchor], bg) < goal)
        L_a0 = srgb_to_oklab(lightness_to_contrast(src[anchor], bg, toward_l, goal)).L;
    auto anchor_l = [&](double t) { return L_a0 + (toward_l - L_a0) * t; };

    // Smallest anchor move (in 1/32 steps of the remaining lightness) that
    // keeps the ramp distinct; when none does, the most distinct one.
    // Distinctness is not monotonic in the move (near black/white the gamut
    // removes chroma), hence a scan rather than a bisection.
    double best_t    = 0.0;
    double best_dist = -1.0;
    for (int step = 0; step <= 32; ++step)
    {
        const double t = step / 32.0;
        solve(anchor_l(t));
        const double d = min_distance_now();
        if (d >= want - 1e-4)
        {
            best_t = t;
            break;
        }
        if (d > best_dist + 1e-6)
        {
            best_dist = d;
            best_t    = t;
        }
    }
    solve(anchor_l(best_t));

    for (size_t i : ramp)
    {
        auto& dst = out.colors[i];
        dst.r     = static_cast<float>(cur[i].r);
        dst.g     = static_cast<float>(cur[i].g);
        dst.b     = static_cast<float>(cur[i].b);
    }
    return true;
}

}   // namespace

DataPalette visible_data_palette(const DataPalette&    palette,
                                 const spectra::Color& canvas,
                                 float                 min_contrast)
{
    // Minimum separation between an adjusted slot and every other slot.
    constexpr double MIN_DISTANCE = 0.04;
    // Contrast step used to push an adjusted slot apart from a near neighbour.
    constexpr double CONTRAST_STEP = 0.25;
    // Aim slightly above the target so blending / rounding stays above it.
    constexpr double GOAL_MARGIN = 0.02;

    DataPalette out = palette;
    if (out.colors.empty())
        for (const auto& c : spectra::palette::default_cycle)
            out.colors.emplace_back(c.r, c.g, c.b, c.a);

    const Rgb    bg{clamp_unit(canvas.r), clamp_unit(canvas.g), clamp_unit(canvas.b)};
    const double target = min_contrast;
    const size_t n      = out.colors.size();

    std::vector<Rgb>    src(n);
    std::vector<double> contrast(n);
    for (size_t i = 0; i < n; ++i)
    {
        const auto& c = out.colors[i];
        src[i]        = {clamp_unit(c.r), clamp_unit(c.g), clamp_unit(c.b)};
        contrast[i]   = exact_contrast(src[i], bg);
    }

    // Same thresholds as adapt_series_color_to_theme().
    const double bg_luma  = 0.2126 * bg.r + 0.7152 * bg.g + 0.0722 * bg.b;
    auto         ink_slot = [&](const Rgb& c)
    {
        const bool black = c.r == 0.0 && c.g == 0.0 && c.b == 0.0;
        const bool white = c.r == 1.0 && c.g == 1.0 && c.b == 1.0;
        return (black && bg_luma < 0.35) || (white && bg_luma > 0.65);
    };

    std::vector<size_t> placed;
    std::vector<size_t> todo;
    for (size_t i = 0; i < n; ++i)
    {
        if (contrast[i] >= target || ink_slot(src[i]))
            placed.push_back(i);
        else
            todo.push_back(i);
    }
    if (todo.empty())
        return out;

    const Rgb    white{1.0, 1.0, 1.0};
    const Rgb    black{0.0, 0.0, 0.0};
    const bool   lighten   = exact_contrast(white, bg) >= exact_contrast(black, bg);
    const double toward_l  = lighten ? 1.0 : 0.0;
    const double max_reach = exact_contrast(lighten ? white : black, bg);

    if (palette.sequential
        && keep_ramp_visible(src, bg, ink_slot, toward_l, target + GOAL_MARGIN, MIN_DISTANCE, out))
        return out;

    std::stable_sort(todo.begin(),
                     todo.end(),
                     [&](size_t a, size_t b) { return contrast[a] > contrast[b]; });

    std::vector<Rgb> result = src;
    for (size_t i : todo)
    {
        double want = MIN_DISTANCE;
        for (size_t j : placed)
            want = std::min(want, cvd_aware_distance(src[i], src[j]));

        Rgb    best      = lightness_to_contrast(src[i], bg, toward_l, target + GOAL_MARGIN);
        double best_dist = -1.0;
        for (double goal = target + GOAL_MARGIN; goal <= max_reach; goal += CONTRAST_STEP)
        {
            const Rgb c    = lightness_to_contrast(src[i], bg, toward_l, goal);
            double    dist = std::numeric_limits<double>::max();
            for (size_t j : placed)
                dist = std::min(dist, cvd_aware_distance(c, result[j]));
            if (dist >= want)
            {
                best = c;
                break;
            }
            if (dist > best_dist + 1e-4)
            {
                best_dist = dist;
                best      = c;
            }
        }
        result[i] = best;
        placed.push_back(i);

        auto& dst = out.colors[i];
        dst.r     = static_cast<float>(best.r);
        dst.g     = static_cast<float>(best.g);
        dst.b     = static_cast<float>(best.b);
    }
    return out;
}

spectra::Color shade_apart_from(const spectra::Color& c,
                                const spectra::Color& other,
                                const spectra::Color& beside,
                                const spectra::Color& canvas)
{
    // OKLab.  The nearest two colours of the default palette are 0.125 apart.
    constexpr double APART = 0.12;
    constexpr double STEP  = 0.01;

    const auto rgb = [](const spectra::Color& of)
    { return Rgb{clamp_unit(of.r), clamp_unit(of.g), clamp_unit(of.b)}; };
    const Rgb  bg    = rgb(canvas);
    const auto apart = [&](const Rgb& shade, const spectra::Color& of)
    {
        const OkLab lab  = srgb_to_oklab(shade);
        const OkLab from = srgb_to_oklab(rgb(of));
        return std::hypot(lab.L - from.L, lab.a - from.a, lab.b - from.b) >= APART;
    };
    if (apart(rgb(c), other))
        return c;
    const OkLab  lab      = srgb_to_oklab(rgb(c));
    const double chroma   = std::hypot(lab.a, lab.b);
    const double hue      = std::atan2(lab.b, lab.a);
    const double contrast = std::min(4.5, exact_contrast(rgb(c), bg));
    // The nearest that is only not taken for `other`.
    std::optional<spectra::Color> second;
    for (double by = STEP; by <= 1.0; by += STEP)
        for (const double L : {lab.L + by, lab.L - by})
        {
            if (L < 0.0 || L > 1.0)
                continue;
            const Rgb shade = quantise_8bit(oklch_to_srgb_in_gamut(L, chroma, hue));
            if (exact_contrast(shade, bg) < contrast || !apart(shade, other))
                continue;
            const spectra::Color found{static_cast<float>(shade.r),
                                       static_cast<float>(shade.g),
                                       static_cast<float>(shade.b),
                                       c.a};
            if (apart(shade, beside))
                return found;
            if (!second)
                second = found;
        }
    return second.value_or(c);
}

namespace
{
void resolve_auto_series_colors_impl(Figure&               figure,
                                     const DataPalette&    palette,
                                     bool                  light_background,
                                     const spectra::Color* canvas);
}   // namespace

void resolve_auto_series_colors(Figure&               figure,
                                const DataPalette&    palette,
                                bool                  light_background,
                                const spectra::Color& canvas)
{
    resolve_auto_series_colors_impl(figure,
                                    visible_data_palette(palette, canvas),
                                    light_background,
                                    &canvas);
}

namespace
{
// The shades of a palette: the colour itself, then those of palette_pass_shade().
constexpr size_t PASSES_PER_HUE = 4;

// `c` in the hues of round `round` through the shades: turned by a part of the step between
// two of ten colours (1/2, 1/4, 3/4, 1/8, ...), and never so pale that the turn is not seen.
// Dark and light colours have little room for a hue: their lightness moves too, to the middle.
spectra::Color turned_hue(const spectra::Color& c, size_t round)
{
    constexpr double STEP       = 2.0 * 3.14159265358979323846 / 10.0;
    constexpr double MIN_CHROMA = 0.08;
    constexpr double LIGHTNESS  = 0.08;
    constexpr double MIDDLE     = 0.6;
    double           part       = 0.0;
    double           digit      = 0.5;
    for (size_t r = round; r > 0; r /= 2, digit *= 0.5)
        if (r % 2 != 0)
            part += digit;
    const OkLab  lab    = srgb_to_oklab({c.r, c.g, c.b});
    const double chroma = std::max(std::hypot(lab.a, lab.b), MIN_CHROMA);
    const double light  = lab.L + part * (lab.L < MIDDLE ? LIGHTNESS : -LIGHTNESS);
    const Rgb rgb = oklch_to_srgb_in_gamut(light, chroma, std::atan2(lab.b, lab.a) + part * STEP);
    return {static_cast<float>(rgb.r), static_cast<float>(rgb.g), static_cast<float>(rgb.b), c.a};
}
}   // namespace

spectra::Color palette_pass_shade(const spectra::Color& base, size_t pass, bool light_background)
{
    if (pass >= PASSES_PER_HUE)
        return turned_hue(palette_pass_shade(base, pass % PASSES_PER_HUE, light_background),
                          pass / PASSES_PER_HUE);
    if (pass == 0)
        return base;
    // Each pass mixes away from the canvas (toward white on a dark canvas,
    // black on a light one), which adds contrast.  On a dark canvas the
    // passes alternate: lighter, then deeper (toward the canvas, by an amount
    // that keeps the bright dark-theme palettes above
    // AUTO_SERIES_MIN_CONTRAST), then lighter again: mixing 80% toward white
    // for the third pass made series 31-40 near-white pastels that were hard
    // to tell apart (X5).  Light-theme palettes are already near the contrast
    // floor, so a shade toward a light canvas would be pushed back onto the
    // palette colour; there every pass goes darker.  A colour already near the target end (the
    // light grey of the dark palette) has no room there and goes the other way, by less.
    static constexpr float DARK_SHADES[]  = {0.30f, -0.35f, 0.55f};
    static constexpr float LIGHT_SHADES[] = {0.30f, 0.55f, 0.80f};
    float                  t = light_background ? LIGHT_SHADES[(pass - 1) % std::size(LIGHT_SHADES)]
                                                : DARK_SHADES[(pass - 1) % std::size(DARK_SHADES)];
    float                  to = light_background ? 0.0f : 1.0f;
    if (t < 0.0f)
    {
        to = 1.0f - to;
        t  = -t;
    }
    const float room =
        std::max({std::abs(to - base.r), std::abs(to - base.g), std::abs(to - base.b)});
    if (room < 0.35f)
    {
        to = 1.0f - to;
        t *= 0.5f;
    }
    return spectra::Color{base.r + (to - base.r) * t,
                          base.g + (to - base.g) * t,
                          base.b + (to - base.b) * t,
                          base.a};
}

size_t sequential_palette_slot(size_t rank, size_t count, size_t palette_size)
{
    if (palette_size == 0)
        return 0;
    if (count >= palette_size)
        return rank % palette_size;
    // Evenly spaced over the 10%..90% part of the ramp, so neighbours stay
    // apart and the extremes (often near the canvas) are avoided.
    const double t = count <= 1 ? 0.5 : static_cast<double>(rank) / static_cast<double>(count - 1);
    const double u = SEQUENTIAL_RAMP_LO + (SEQUENTIAL_RAMP_HI - SEQUENTIAL_RAMP_LO) * t;
    const double slot = std::round(u * static_cast<double>(palette_size - 1));
    return std::min(static_cast<size_t>(std::max(slot, 0.0)), palette_size - 1);
}

void resolve_auto_series_colors(Figure& figure, const DataPalette& palette, bool light_background)
{
    resolve_auto_series_colors_impl(figure, palette, light_background, nullptr);
}

namespace
{
void resolve_auto_series_colors_impl(Figure&               figure,
                                     const DataPalette&    palette,
                                     bool                  light_background,
                                     const spectra::Color* canvas)
{
    // Sequential palettes: rank of each auto-coloured series' palette slot
    // among the distinct slots of the auto-coloured series of its axes.
    // Series sharing a slot (e.g. errorbar data + error bars, both "C2")
    // share the rank and so the colour.
    std::vector<std::pair<int, size_t>> order;
    std::vector<size_t>                 rank_of;
    size_t                              n_distinct       = 0;
    auto                                rank_auto_series = [&](AxesBase& axes)
    {
        order.clear();
        const auto& series = axes.series_mut();
        rank_of.assign(series.size(), 0);
        for (size_t i = 0; i < series.size(); ++i)
        {
            const auto& s = series[i];
            if (s && s->color_letter() == '\0' && s->has_auto_color()
                && !dynamic_cast<const StateSeries*>(s.get()))
                order.emplace_back(s->auto_color_index(), i);
        }
        std::sort(order.begin(), order.end());
        n_distinct = 0;
        for (size_t r = 0; r < order.size(); ++r)
        {
            if (r > 0 && order[r].first != order[r - 1].first)
                ++n_distinct;
            rank_of[order[r].second] = n_distinct;
        }
        if (!order.empty())
            ++n_distinct;
    };

    // The colour of palette slot `slot`; `sampled`: of a sequential palette's own.
    const auto slot_color = [&](size_t slot, bool sampled)
    {
        spectra::Color c;
        size_t         n_colors = 0;
        if (!palette.colors.empty())
        {
            n_colors       = palette.colors.size();
            const auto& pc = palette.colors[slot % n_colors];
            c              = spectra::Color{pc.r, pc.g, pc.b, pc.a};
        }
        else
        {
            n_colors = spectra::palette::default_cycle_size;
            c        = spectra::palette::default_cycle[slot % n_colors];
        }
        // Past the end of a categorical palette, later passes use shades
        // of its colours: series 11 is not drawn like series 1.  Black /
        // white ink slots stay ink.
        const size_t pass = sampled ? 0 : slot / std::max<size_t>(1, n_colors);
        const bool   grey = c.r == c.g && c.g == c.b;
        const bool   ink  = grey && (light_background ? c.r == 1.0f : c.r == 0.0f);
        if (pass > 0 && !ink)
        {
            c = palette_pass_shade(c, pass, light_background);
            if (canvas)
            {
                const Color v = ensure_contrast(Color(c.r, c.g, c.b, 1.0f),
                                                Color(canvas->r, canvas->g, canvas->b, 1.0f),
                                                AUTO_SERIES_MIN_CONTRAST);
                c             = spectra::Color{v.r, v.g, v.b, c.a};
            }
        }
        return c;
    };

    // States have a slot of their own, whatever plot they are in.  On a sequential palette
    // the first ones are far apart: 1/2, 1/4, 3/4, 1/8, ... of the ramp.
    const auto resolve_states = [&](StateSeries& states)
    {
        const bool                  sampled = palette.sequential && palette.colors.size() > 1;
        std::vector<spectra::Color> colors;
        for (const std::uint32_t own : states.state_slots())
        {
            size_t slot = own;
            if (sampled)
            {
                double at    = 0.0;
                double digit = 0.5;
                for (size_t r = slot + 1; r > 0; r /= 2, digit *= 0.5)
                    at += r % 2 != 0 ? digit : 0.0;
                const double u =
                    SEQUENTIAL_RAMP_LO + (SEQUENTIAL_RAMP_HI - SEQUENTIAL_RAMP_LO) * at;
                slot = static_cast<size_t>(
                    std::round(u * static_cast<double>(palette.colors.size() - 1)));
            }
            colors.push_back(slot_color(slot, sampled));
        }
        if (!colors.empty())
            states.resolve_auto_color(colors.front());
        states.resolve_state_colors(colors);
    };

    auto resolve_axes = [&](AxesBase& axes)
    {
        const bool sampled = palette.sequential && palette.colors.size() > 1;
        if (sampled)
            rank_auto_series(axes);
        size_t index = 0;
        for (auto& s : axes.series_mut())
        {
            const size_t pos = index++;
            if (s && s->color_letter() != '\0')
            {
                s->resolve_letter_color(
                    spectra::format_colors::shade(s->color_letter(), light_background));
                continue;
            }
            if (auto* states = dynamic_cast<StateSeries*>(s.get()))
            {
                resolve_states(*states);
                continue;
            }
            if (!s || !s->has_auto_color())
                continue;
            auto slot = static_cast<size_t>(s->auto_color_index());
            if (sampled)
                slot = sequential_palette_slot(rank_of[pos], n_distinct, palette.colors.size());
            const spectra::Color c = slot_color(slot, sampled);
            s->resolve_auto_color(c);
        }
    };
    for (auto& ax : figure.axes_mut())
    {
        if (!ax)
            continue;
        resolve_axes(*ax);
        if (ax->twin())
            resolve_axes(*ax->twin());
    }
    for (auto& ax : figure.all_axes_mut())
        if (ax)
            resolve_axes(*ax);
}
}   // namespace

}   // namespace spectra::ui
