// Where the arrow of a view without data points, against a look at every sample.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <vector>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "ui/overlay/axis_mapping.hpp"
#include "ui/overlay/offview_hint.hpp"

using namespace spectra;

namespace
{

constexpr double INF     = std::numeric_limits<double>::infinity();
constexpr double MISSING = std::numeric_limits<double>::quiet_NaN();

struct Expected
{
    bool   has_data = false;
    bool   in_view  = false;
    double fx       = 0.0;   // of the nearest sample
    double fy       = 0.0;
    double distance = INF;
};

// Does the segment from a to b touch the unit square?  Cut at each side.
bool crosses(double ax, double ay, double bx, double by)
{
    double t0 = 0.0;
    double t1 = 1.0;
    for (const auto& [p, q] : {std::pair{ax - bx, ax},
                               std::pair{bx - ax, 1.0 - ax},
                               std::pair{ay - by, ay},
                               std::pair{by - ay, 1.0 - ay}})
    {
        if (p == 0.0 && q < 0.0)
            return false;
        if (p < 0.0)
            t0 = std::max(t0, q / p);
        if (p > 0.0)
            t1 = std::min(t1, q / p);
    }
    return t0 <= t1;
}

// The rules of the arrow, one sample after the other.
Expected look_at_every_sample(const data::SampleView& xs,
                              const data::SampleView& ys,
                              double                  x_offset,
                              double                  y_offset,
                              bool                    sorted,
                              bool                    line,
                              const Axes&             axes)
{
    struct Point
    {
        bool   drawn = false;
        double x     = 0.0;
        double fx    = 0.0;
        double fy    = 0.0;
    };
    const AxisMapping  map(axes);
    const size_t       n = std::min(xs.size(), ys.size());
    std::vector<Point> points(n);
    for (size_t i = 0; i < n; ++i)
    {
        const double x = xs[i] + x_offset;
        const double y = ys[i] + y_offset;
        points[i].x    = x;
        if (!std::isfinite(x) || !std::isfinite(y) || !map.x_drawable(x) || !map.y_drawable(y))
            continue;
        points[i] = {true, x, map.x_fraction(x), map.y_fraction(y)};
    }
    Expected   out;
    const auto propose = [&](const Point& p)
    {
        if (!p.drawn)
            return;
        out.has_data = true;
        const double d =
            std::hypot(std::max({0.0, -p.fx, p.fx - 1.0}), std::max({0.0, -p.fy, p.fy - 1.0}));
        out.in_view |= d == 0.0;
        if (d < out.distance)
        {
            out.distance = d;
            out.fx       = p.fx;
            out.fy       = p.fy;
        }
    };
    if (!sorted)
    {
        std::ranges::for_each(points, propose);
        // A line that goes back and forth is in view when its extent is.
        const auto some = [&](auto&& test)
        { return std::ranges::any_of(points, [&](const Point& p) { return p.drawn && test(p); }); };
        out.in_view |= line && some([](const Point& p) { return p.fx <= 1.0; })
                       && some([](const Point& p) { return p.fx >= 0.0; })
                       && some([](const Point& p) { return p.fy <= 1.0; })
                       && some([](const Point& p) { return p.fy >= 0.0; });
        return out;
    }
    // Of the samples in the visible x range the nearest above and the nearest
    // below, and the samples next to the range.
    const AxisLimits xlim  = axes.x_limits();
    size_t           begin = 0;
    while (begin < n && points[begin].x < xlim.min)
        ++begin;
    size_t end = begin;
    while (end < n && points[end].x <= xlim.max)
        ++end;
    Point above{.fy = INF};
    Point below{.fy = -INF};
    for (size_t i = begin; i < end; ++i)
    {
        const Point& p = points[i];
        if (!p.drawn)
            continue;
        out.has_data = true;
        if (p.fy > 1.0 && p.fy < above.fy)
            above = p;
        if (p.fy < 0.0 && p.fy > below.fy)
            below = p;
        out.in_view |= p.fy >= 0.0 && p.fy <= 1.0;
    }
    propose(above);
    propose(below);
    if (begin > 0)
        propose(points[begin - 1]);
    if (end < n)
        propose(points[end]);
    for (size_t i = std::max<size_t>(begin, 1); line && i < std::min(end + 1, n); ++i)
    {
        const Point& a = points[i - 1];
        const Point& b = points[i];
        // Not the piece that jumps over the whole visible range.
        if (a.drawn && b.drawn && begin < end)
            out.in_view |= crosses(a.fx, a.fy, b.fx, b.fy);
    }
    if (line && begin == end && begin > 0 && begin < n && points[begin - 1].drawn
        && points[begin].drawn)
        out.in_view |=
            crosses(points[begin - 1].fx, points[begin - 1].fy, points[begin].fx, points[begin].fy);
    return out;
}

Expected look_at_every_sample(const Series& s, const Axes& axes)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return look_at_every_sample(x_samples(*line),
                                    y_samples(*line),
                                    s.x_offset(),
                                    s.y_offset(),
                                    line->x_is_sorted(),
                                    true,
                                    axes);
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return look_at_every_sample(x_samples(*scatter),
                                    y_samples(*scatter),
                                    s.x_offset(),
                                    s.y_offset(),
                                    scatter->x_is_sorted(),
                                    false,
                                    axes);
    const auto& chunked = dynamic_cast<const ChunkedLineSeries&>(s);
    return look_at_every_sample(detail::StoredSamples::x(chunked),
                                detail::StoredSamples::y(chunked),
                                s.x_offset(),
                                s.y_offset(),
                                chunked.x_is_sorted(),
                                true,
                                axes);
}

struct Rng
{
    std::mt19937 engine{7};
    size_t       below(size_t n) { return std::uniform_int_distribution<size_t>(0, n - 1)(engine); }
    double       in(double lo, double hi)
    {
        return std::uniform_real_distribution<double>(lo, hi)(engine);
    }
    bool chance(double p) { return in(0.0, 1.0) < p; }
};

struct Samples
{
    std::vector<double> x;
    std::vector<double> y;
};

// x in [0, 1], y in one band or in two with nothing in between; many samples at
// the same distance, and gaps.
Samples random_samples(Rng& rng, size_t n)
{
    Samples      s;
    const size_t x_kind = rng.below(5);
    const size_t y_kind = rng.below(3);
    const double gaps   = rng.chance(0.5) ? 0.0 : rng.chance(0.5) ? 0.001 : 0.2;
    const double grid   = rng.chance(0.5) ? 8.0 : 1e5;
    bool         high   = false;
    for (size_t i = 0; i < n; ++i)
    {
        const double at = static_cast<double>(i) / static_cast<double>(n);
        double       x  = x_kind == 0 ? 1.0 - at : x_kind == 1 ? rng.in(0.0, 1.0) : at;
        if (rng.chance(0.3))
            x = std::floor(x * 50.0) / 50.0;
        if (x_kind >= 2 && !s.x.empty())
            x = std::max(x, std::ranges::max(std::span(s.x).last(1)));
        double y = std::floor(rng.in(0.0, 1.0) * grid) / grid;
        if (y_kind == 1 && rng.chance(0.001))
        {
            high = !high;
            y    = MISSING;   // the line does not go through the space between
        }
        if (y_kind == 2)
            high = rng.chance(0.5);
        y += high ? 1.0 : -2.0;
        s.x.push_back(x);
        s.y.push_back(rng.chance(gaps) ? MISSING : y);
    }
    if (x_kind < 2 && rng.chance(0.2))
        s.x[rng.below(n)] = MISSING;
    return s;
}

Series& add_series(Rng& rng, Axes& axes, const Samples& s)
{
    const std::vector<float> x(s.x.begin(), s.x.end());
    const std::vector<float> y(s.y.begin(), s.y.end());
    const bool               trim = rng.chance(0.3);
    const size_t             keep = s.x.size() - rng.below(s.x.size());
    const auto               fill = [&](auto& series)
    {
        if (rng.chance(0.3))
            series.set_x(std::span<const double>(s.x)).set_y(std::span<const double>(s.y));
        if (trim)
            series.trim_to_max_points(keep);
    };
    switch (rng.below(3))
    {
        case 0:
            fill(axes.line(x, y));
            break;
        case 1:
            fill(axes.scatter(x, y));
            break;
        default:
        {
            auto& chunked = axes.chunked_line();
            chunked.set_data(x, y);
            if (trim)
                chunked.erase_before(x[s.x.size() - keep]);
        }
    }
    Series& out = *axes.series().back();
    if (rng.chance(0.3))
        out.x_offset(rng.in(-0.3, 0.3)).y_offset(rng.in(-0.3, 0.3));
    return out;
}

void set_random_view(Rng& rng, Axes& axes)
{
    constexpr double WIDTH[]  = {0.001, 0.05, 0.3, 2.0};
    constexpr double HEIGHT[] = {0.01, 0.4, 1.5};
    const double     w        = WIDTH[rng.below(4)];
    const double     h        = HEIGHT[rng.below(3)];
    double           x        = rng.in(-0.5, 1.5);
    double           y        = rng.chance(0.5) ? rng.in(-0.7, 0.7) : rng.in(-3.0, 3.0);
    if (is_log_scale(axes.xscale()))
        x = std::max(x, 0.001 + w);
    if (is_log_scale(axes.yscale()))
        y = std::max(y, 0.001 + h);
    axes.xlim(x - 0.5 * w, x + 0.5 * w);
    axes.ylim(y - 0.5 * h, y + 0.5 * h);
}

ScaleType random_scale(Rng& rng)
{
    constexpr ScaleType ALL[] = {ScaleType::Linear,
                                 ScaleType::Linear,
                                 ScaleType::Log10,
                                 ScaleType::Log2,
                                 ScaleType::Sqrt};
    return ALL[rng.below(5)];
}

}   // namespace

TEST(OffViewSearch, PointsWhereALookAtEverySamplePoints)
{
    Rng              rng;
    constexpr size_t SIZES[] = {1, 2, 50, 4095, 4096, 4097, 8193, 20'000};
    int              shown = 0, in_view = 0, views = 0;
    for (int round = 0; round < 400; ++round)
    {
        Axes axes;
        axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
        axes.xscale(random_scale(rng));
        axes.yscale(random_scale(rng));
        std::vector<const Series*> series;
        const auto                 add = [&](Axes& to)
        {
            const Samples samples = random_samples(rng, SIZES[rng.below(8)]);
            series.push_back(&add_series(rng, to, samples));
        };
        add(axes);
        if (rng.chance(0.2))
            add(axes);
        const size_t on_left = series.size();
        if (rng.chance(0.2))
        {
            axes.twinx().yscale(random_scale(rng));
            add(axes.twinx());
        }
        for (int view = 0; view < 8; ++view)
        {
            set_random_view(rng, axes);
            if (axes.twin())
                axes.twin()->ylim(rng.in(0.1, 1.0), rng.in(1.1, 4.0));
            bool                  has_data = false;
            bool                  seen     = false;
            std::vector<Expected> want;
            for (size_t i = 0; i < series.size(); ++i)
            {
                const Expected e =
                    look_at_every_sample(*series[i], i < on_left ? axes : *axes.twin());
                has_data |= e.has_data;
                seen |= e.in_view;
                if (e.has_data)
                    want.push_back(e);
            }
            const offview::Result got = offview::find(axes);
            ASSERT_EQ(got.any_series, has_data) << round << " " << view;
            ASSERT_EQ(got.any_in_view, seen) << round << " " << view;
            ++views;
            in_view += seen;
            if (!has_data || seen)
                continue;
            ++shown;
            ASSERT_EQ(got.targets.size(), want.size());
            for (size_t i = 0; i < want.size(); ++i)
            {
                ASSERT_EQ(got.targets[i].fx, want[i].fx) << round << " " << view;
                ASSERT_EQ(got.targets[i].fy, want[i].fy) << round << " " << view;
            }
        }
    }
    EXPECT_GT(shown, views / 4);
    EXPECT_GT(in_view, views / 10);
}

namespace
{
// Two million samples: what a search for the arrow reads of them.
constexpr size_t MANY = 2'000'000;

struct Plot
{
    Axes               axes;
    std::vector<float> x = std::vector<float>(MANY);
    std::vector<float> y = std::vector<float>(MANY);

    Plot() { axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f}); }
    std::uint64_t samples_read(double x0, double x1, double y0, double y1)
    {
        axes.xlim(x0, x1);
        axes.ylim(y0, y1);
        std::uint64_t n = 0;
        EXPECT_TRUE(offview::find(axes, &n).show());
        return n;
    }
};
}   // namespace

TEST(OffViewSearch, ReadsOnlyTheBlocksThatCanMatter)
{
    for (const bool sorted : {true, false})
    {
        Plot         p;
        std::mt19937 rng(1);
        for (size_t i = 0; i < MANY; ++i)
        {
            const double t = static_cast<double>(i) / MANY;
            p.x[i]         = static_cast<float>(sorted ? t : t * std::cos(300.0 * t));
            p.y[i] = static_cast<float>(sorted ? std::sin(20.0 * t) : t * std::sin(300.0 * t));
        }
        p.axes.line(p.x, p.y);
        EXPECT_LT(p.samples_read(0.0, 1.0, 2.0, 3.0), 20'000u) << sorted;     // above the data
        EXPECT_LT(p.samples_read(0.0, 1.0, -9.0, -3.0), 20'000u) << sorted;   // below it
        EXPECT_LT(p.samples_read(3.0, 4.0, 2.0, 3.0), 60'000u) << sorted;     // beside it
    }
}

// Where the extents say nothing: points around the view, or above and below it.
TEST(OffViewSearch, GoesOnInTheNextFramesAndKeepsTheArrowMeanwhile)
{
    for (const bool sorted : {true, false})
    {
        Plot         p;
        std::mt19937 rng(1);
        for (size_t i = 0; i < MANY; ++i)
        {
            const double angle = 1e-3 * static_cast<double>(rng() % 6284);
            const double r     = 0.6 + 1e-3 * static_cast<double>(rng() % 400);
            p.x[i] =
                static_cast<float>(sorted ? 1e-6 * static_cast<double>(i) : r * std::cos(angle));
            p.y[i] = static_cast<float>(sorted ? (i % 2 == 0 ? r : -r) : r * std::sin(angle));
        }
        p.axes.scatter(p.x, p.y);
        const auto look_at = [&](int step)
        {
            p.axes.xlim(-0.1 + 0.001 * step, 0.1 + 0.001 * step);
            p.axes.ylim(-0.1 + 0.002 * step, 0.1 + 0.002 * step);
            if (sorted)
                p.axes.xlim(0.0, 2.0 + 0.001 * step);
        };
        offview::OffViewTracker tracker;
        const auto              frame = [&]() -> const offview::Result&
        {
            tracker.begin_frame();
            const offview::Result& r = tracker.get(p.axes);
            EXPECT_LE(tracker.last_samples_examined(), offview::OffViewTracker::FRAME_SAMPLES);
            return r;
        };
        const auto rest = [&]
        {
            int frames = 0;
            while (tracker.wants_frame() && frames < 100)
            {
                frame();
                ++frames;
            }
            EXPECT_GT(frames, 1);
            EXPECT_LT(frames, 20);
            const offview::Result& got  = frame();
            const offview::Result  want = offview::find(p.axes);
            ASSERT_TRUE(got.show());
            ASSERT_EQ(got.targets.size(), 1u);
            EXPECT_EQ(got.targets[0].fx, want.targets[0].fx);
            EXPECT_EQ(got.targets[0].fy, want.targets[0].fy);
        };
        look_at(0);
        EXPECT_FALSE(frame().show());   // not known yet
        rest();
        for (int step = 1; step < 20; ++step)
        {
            const offview::Target before = tracker.get(p.axes).targets[0];
            look_at(step);
            const offview::Result& r = frame();
            ASSERT_TRUE(r.show()) << step;
            // The same place, in the new view.
            EXPECT_EQ(r.targets[0].x, before.x);
            EXPECT_EQ(r.targets[0].y, before.y);
            EXPECT_NE(r.targets[0].fy, before.fy);
        }
        rest();
    }
}

// The view is beside all points, but the nearest one takes long to find.
TEST(OffViewSearch, PointsAtTheNearestOneSoFarWhenNothingCanBeInView)
{
    Plot         p;
    std::mt19937 rng(1);
    for (size_t i = 0; i < MANY; ++i)
    {
        p.x[i] = static_cast<float>(1e-6 * static_cast<double>(rng() % 1'000'000));
        p.y[i] = static_cast<float>(1e-6 * static_cast<double>(rng() % 1'000'000));
    }
    Series& points = p.axes.scatter(p.x, p.y);
    p.axes.xlim(2.0, 3.0);
    p.axes.ylim(2.0, 3.0);
    const offview::Result   want = offview::find(p.axes);
    offview::OffViewTracker tracker;
    for (int k = 0; k < 5; ++k)
    {
        static_cast<ScatterSeries&>(points).set_x(p.x);   // replaced in every frame
        tracker.begin_frame();
        const offview::Result& r = tracker.get(p.axes);
        ASSERT_TRUE(r.show());
        EXPECT_NEAR(r.targets[0].fx, want.targets[0].fx, 0.05);
        EXPECT_NEAR(r.targets[0].fy, want.targets[0].fy, 0.05);
    }
}

// Strips have no y: only their time can be out of the view.
TEST(OffViewSearch, StripsOfStatesPointAlongX)
{
    Axes ax;
    ax.set_viewport({0.0f, 0.0f, 400.0f, 300.0f});
    ax.states(std::vector<double>{0, 1, 2}, std::vector<std::string>{"OK", "WARN", "OK"});
    ax.xlim(0.5, 0.6);
    ax.ylim(100.0, 200.0);
    EXPECT_FALSE(offview::find(ax).show()) << "inside a band";
    ax.xlim(10.0, 11.0);
    const auto left = offview::find(ax);
    ASSERT_TRUE(left.show());
    ASSERT_EQ(left.targets.size(), 1u);
    EXPECT_LT(left.targets[0].fx, 0.0);
    EXPECT_EQ(left.targets[0].x, 2.0);
    ax.xlim(-5.0, -4.0);
    const auto right = offview::find(ax);
    ASSERT_TRUE(right.show());
    EXPECT_GT(right.targets[0].fx, 1.0);
}
