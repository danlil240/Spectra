// Unit tests for the stateful and vector functions of ExpressionEngine (norm,
// roll / pitch / yaw, deriv, integ, lowpass, mean, delay and the others over
// time) and for array-index variables.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "data/filters.hpp"
#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"

using spectra::ExpressionEngine;

namespace
{

bool isnan_d(double v)
{
    return std::isnan(v);
}

double eval(const std::string& expr, const std::unordered_map<std::string, double>& vars = {})
{
    ExpressionEngine eng;
    const auto       r = eng.compile(expr);
    if (!r.ok)
        return std::numeric_limits<double>::quiet_NaN();
    return eng.evaluate(vars);
}

double sample(const ExpressionEngine& eng, double t, double x)
{
    const std::array<double, 1> values{x};
    return eng.evaluate_values(values, t);
}

}   // namespace

// ---------------------------------------------------------------------------
// norm, quaternion angles
// ---------------------------------------------------------------------------

TEST(ExpressionFunctions, NormOfThreeAndOfOne)
{
    EXPECT_NEAR(eval("norm(3, 4, 12)"), 13.0, 1e-12);
    EXPECT_NEAR(eval("norm(-2)"), 2.0, 1e-12);
    EXPECT_NEAR(eval("norm($x, $y)", {{"$x", 3.0}, {"$y", 4.0}}), 5.0, 1e-12);
}

TEST(ExpressionFunctions, NormNeedsAnArgument)
{
    ExpressionEngine eng;
    EXPECT_FALSE(eng.compile("norm()").ok);
}

TEST(ExpressionFunctions, IdentityQuaternionHasNoAngles)
{
    EXPECT_NEAR(eval("roll(0, 0, 0, 1)"), 0.0, 1e-12);
    EXPECT_NEAR(eval("pitch(0, 0, 0, 1)"), 0.0, 1e-12);
    EXPECT_NEAR(eval("yaw(0, 0, 0, 1)"), 0.0, 1e-12);
}

TEST(ExpressionFunctions, YawNinetyDegreesIsHalfPiRadians)
{
    const double                                  s = std::sin(std::numbers::pi / 4.0);
    const double                                  c = std::cos(std::numbers::pi / 4.0);
    const std::unordered_map<std::string, double> q = {{"$x", 0.0},
                                                       {"$y", 0.0},
                                                       {"$z", s},
                                                       {"$w", c}};
    EXPECT_NEAR(eval("yaw($x, $y, $z, $w)", q), std::numbers::pi / 2.0, 1e-9);
    EXPECT_NEAR(eval("roll($x, $y, $z, $w)", q), 0.0, 1e-9);
    EXPECT_NEAR(eval("pitch($x, $y, $z, $w)", q), 0.0, 1e-9);
}

TEST(ExpressionFunctions, RollAndPitchOfSingleAxisRotations)
{
    const double s = std::sin(0.25);
    const double c = std::cos(0.25);
    // 0.5 rad about x, and about y.
    EXPECT_NEAR(eval("roll($x, 0, 0, $w)", {{"$x", s}, {"$w", c}}), 0.5, 1e-9);
    EXPECT_NEAR(eval("pitch(0, $y, 0, $w)", {{"$y", s}, {"$w", c}}), 0.5, 1e-9);
}

TEST(ExpressionFunctions, QuaternionIsNormalizedAndZeroGivesNaN)
{
    const double s = std::sin(std::numbers::pi / 4.0);
    const double c = std::cos(std::numbers::pi / 4.0);
    // Not unit length: the angle is the same.
    EXPECT_NEAR(eval("yaw(0, 0, 10 * $s, 10 * $c)", {{"$s", s}, {"$c", c}}),
                std::numbers::pi / 2.0,
                1e-9);
    EXPECT_TRUE(isnan_d(eval("yaw(0, 0, 0, 0)")));
}

TEST(ExpressionFunctions, WrongArityIsACompileError)
{
    ExpressionEngine eng;
    EXPECT_FALSE(eng.compile("roll(1, 2, 3)").ok);
    EXPECT_FALSE(eng.compile("yaw(1, 2, 3, 4, 5)").ok);
    EXPECT_FALSE(eng.compile("deriv(1, 2)").ok);
    EXPECT_FALSE(eng.compile("integ()").ok);
    EXPECT_FALSE(eng.compile("lowpass(1)").ok);
    EXPECT_FALSE(eng.compile("atan2(1)").ok);
}

// ---------------------------------------------------------------------------
// deriv / integ / lowpass: state belongs to the engine instance
// ---------------------------------------------------------------------------

TEST(ExpressionState, DerivIsPerSecond)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("deriv($x)").ok);
    EXPECT_TRUE(eng.is_stateful());
    EXPECT_TRUE(isnan_d(sample(eng, 1.0, 10.0)));   // no history yet
    EXPECT_NEAR(sample(eng, 1.5, 11.0), 2.0, 1e-12);
    EXPECT_NEAR(sample(eng, 2.5, 11.0), 0.0, 1e-12);
    EXPECT_NEAR(sample(eng, 2.75, 10.0), -4.0, 1e-12);
}

TEST(ExpressionState, IntegIsTrapezoid)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("integ($x)").ok);
    EXPECT_NEAR(sample(eng, 0.0, 2.0), 0.0, 1e-12);
    EXPECT_NEAR(sample(eng, 1.0, 4.0), 3.0, 1e-12);    // (2 + 4) / 2 * 1
    EXPECT_NEAR(sample(eng, 3.0, 4.0), 11.0, 1e-12);   // + (4 + 4) / 2 * 2
}

TEST(ExpressionState, LowpassFollowsFirstOrderResponse)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("lowpass($x, 1)").ok);
    EXPECT_NEAR(sample(eng, 0.0, 0.0), 0.0, 1e-12);   // starts at the first sample
    const double dt    = 0.1;
    const double rc    = 1.0 / (2.0 * std::numbers::pi * 1.0);
    const double alpha = dt / (rc + dt);
    EXPECT_NEAR(sample(eng, dt, 1.0), alpha, 1e-9);
    EXPECT_NEAR(sample(eng, 2 * dt, 1.0), alpha + alpha * (1.0 - alpha), 1e-9);

    // A long step input settles on the input.
    double y = 0.0;
    for (int i = 3; i < 200; ++i)
        y = sample(eng, i * dt, 1.0);
    EXPECT_NEAR(y, 1.0, 1e-3);
}

TEST(ExpressionState, SameTimeHoldsTheLastOutput)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("integ($x)").ok);
    sample(eng, 0.0, 2.0);
    const double first = sample(eng, 1.0, 4.0);
    EXPECT_NEAR(sample(eng, 1.0, 100.0), first, 1e-12);
}

TEST(ExpressionState, ResetStateForgetsHistory)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("deriv($x)").ok);
    sample(eng, 0.0, 0.0);
    EXPECT_NEAR(sample(eng, 1.0, 5.0), 5.0, 1e-12);
    eng.reset_state();
    EXPECT_TRUE(isnan_d(sample(eng, 2.0, 9.0)));
    EXPECT_NEAR(sample(eng, 3.0, 11.0), 2.0, 1e-12);
}

TEST(ExpressionState, TimeGoingBackwardsRestartsTheHistory)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("integ($x)").ok);
    sample(eng, 10.0, 1.0);
    EXPECT_NEAR(sample(eng, 11.0, 1.0), 1.0, 1e-12);
    // A seek back: integration starts over instead of adding a negative step.
    EXPECT_NEAR(sample(eng, 2.0, 1.0), 0.0, 1e-12);
    EXPECT_NEAR(sample(eng, 3.0, 1.0), 1.0, 1e-12);
}

TEST(ExpressionState, TwoCallsKeepSeparateHistories)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("integ($x) + deriv($x)").ok);
    sample(eng, 0.0, 0.0);
    // integ: 0.5 * (0 + 2) * 1 = 1; deriv: 2.
    EXPECT_NEAR(sample(eng, 1.0, 2.0), 3.0, 1e-12);
}

TEST(ExpressionState, NonFiniteInputGivesNaN)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("deriv($x)").ok);
    sample(eng, 0.0, 1.0);
    EXPECT_TRUE(isnan_d(sample(eng, 1.0, std::numeric_limits<double>::infinity())));
}

// No slope over missing samples, as the Derivative transform.
TEST(ExpressionState, DerivStartsAnewAfterAMissingSample)
{
    const double     nan = std::numeric_limits<double>::quiet_NaN();
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("deriv($x)").ok);
    sample(eng, 0.0, 0.0);
    EXPECT_NEAR(sample(eng, 1.0, 1.0), 1.0, 1e-12);
    EXPECT_TRUE(isnan_d(sample(eng, 2.0, nan)));
    EXPECT_TRUE(isnan_d(sample(eng, 3.0, 9.0)));
    EXPECT_NEAR(sample(eng, 4.0, 11.0), 2.0, 1e-12);
}

// A missing value stays missing, on either side.
TEST(ExpressionFunctions, MinAndMaxOfAMissingValue)
{
    for (const char* formula :
         {"min(nan, 1)", "min(1, nan)", "max(nan, 1)", "max(1, nan)", "clamp(nan, 0, 1)"})
    {
        ExpressionEngine eng;
        ASSERT_TRUE(eng.compile(formula).ok);
        EXPECT_TRUE(isnan_d(eng.evaluate())) << formula;
    }
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("max(min(3, 2), -inf)").ok);
    EXPECT_DOUBLE_EQ(eng.evaluate(), 2.0);
}

TEST(ExpressionState, StatelessExpressionsAreNotStateful)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("norm($x, $y)").ok);
    EXPECT_FALSE(eng.is_stateful());
}

TEST(ExpressionState, MapEvaluateUsesSetTime)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("deriv($x)").ok);
    eng.set_time(0.0);
    EXPECT_TRUE(isnan_d(eng.evaluate({{"$x", 1.0}})));
    eng.set_time(0.5);
    EXPECT_NEAR(eng.evaluate({{"$x", 2.0}}), 2.0, 1e-12);
}

// ---------------------------------------------------------------------------
// functions over time
// ---------------------------------------------------------------------------

namespace
{

constexpr double GAP = std::numeric_limits<double>::quiet_NaN();

struct Stream
{
    std::vector<double> t;
    std::vector<double> y;
};

// Noise every 2 to 30 ms, some samples missing.
Stream uneven(std::size_t n)
{
    std::mt19937                           rng(4);
    std::uniform_real_distribution<double> step(0.002, 0.03);
    std::uniform_real_distribution<double> value(-5.0, 5.0);
    Stream                                 s;
    double                                 t = 100.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        t += step(rng);
        s.t.push_back(t);
        s.y.push_back(i % 17 == 5 ? GAP : value(rng));
    }
    return s;
}

std::vector<double> run(const std::string& formula, const Stream& s)
{
    ExpressionEngine eng;
    const auto       r = eng.compile(formula);
    EXPECT_TRUE(r.ok) << r.error;
    std::vector<double> out;
    for (std::size_t i = 0; i < s.t.size(); ++i)
        out.push_back(sample(eng, s.t[i], s.y[i]));
    return out;
}

// What a window function gives, worked out from all samples of each window.
void expect_window(const std::string&                                       formula,
                   double                                                   seconds,
                   const std::function<double(const std::vector<double>&)>& of)
{
    const Stream s   = uneven(1500);
    const auto   out = run(formula, s);
    for (std::size_t i = 0; i < s.t.size(); ++i)
    {
        if (std::isnan(s.y[i]))
        {
            ASSERT_TRUE(std::isnan(out[i])) << formula << " " << i;
            continue;
        }
        std::vector<double> in;
        bool                on_edge = false;   // in or out by a rounding
        for (std::size_t k = 0; k <= i; ++k)
        {
            on_edge = on_edge || std::abs(s.t[k] - (s.t[i] - seconds)) < 3.1e-4;
            if (s.t[k] > s.t[i] - seconds && !std::isnan(s.y[k]))
                in.push_back(s.y[k]);
        }
        const double want = of(in);
        if (std::isnan(want))
        {
            ASSERT_TRUE(std::isnan(out[i])) << formula << " " << i;
        }
        else if (!on_edge)
        {
            ASSERT_NEAR(out[i], want, 1e-9) << formula << " " << i;
        }
    }
}

double mean_of(const std::vector<double>& v)
{
    double sum = 0.0;
    for (double x : v)
        sum += x;
    return sum / static_cast<double>(v.size());
}

}   // namespace

TEST(ExpressionOverTime, WindowsHoldTheLastSeconds)
{
    expect_window("mean($y, 0.5)", 0.5, mean_of);
    expect_window("rmin($y, 0.5)",
                  0.5,
                  [](const auto& v) { return *std::min_element(v.begin(), v.end()); });
    expect_window("rmax($y, 1/4)",
                  0.25,
                  [](const auto& v) { return *std::max_element(v.begin(), v.end()); });
    expect_window("rstd($y, 0.04)",   // sometimes one sample: it has no deviation
                  0.04,
                  [](const auto& v)
                  {
                      const double mean = mean_of(v);
                      double       sum  = 0.0;
                      for (double x : v)
                          sum += (x - mean) * (x - mean);
                      return v.size() > 1 ? std::sqrt(sum / static_cast<double>(v.size() - 1))
                                          : GAP;
                  });
    expect_window("median($y, 0.5)",
                  0.5,
                  [](std::vector<double> v)
                  {
                      std::sort(v.begin(), v.end());
                      const std::size_t n = v.size();
                      return n % 2 == 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
                  });
}

// At 100 Hz the last 0.1 s are 10 samples each time, whatever the rounding of
// the times.
TEST(ExpressionOverTime, AWindowOfAWholeNumberOfStepsHasAsManySamples)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("mean($y, 0.1)").ok);
    for (int i = 0; i < 5000; ++i)
    {
        const double got = sample(eng, 1000.0 + i * 0.01, i);
        if (i >= 10)
        {
            ASSERT_NEAR(got, i - 4.5, 1e-9) << i;
        }
    }
}

TEST(ExpressionOverTime, DelayGoesBackInTime)
{
    // y is the time itself: what comes out is t - 0.25, on lines between samples.
    Stream s = uneven(500);
    for (std::size_t i = 0; i < s.t.size(); ++i)
        s.y[i] = s.t[i];
    auto out = run("delay($y, 0.25)", s);
    for (std::size_t i = 0; i < s.t.size(); ++i)
    {
        if (s.t[i] - 0.25 < s.t[0] - 1e-3)
        {
            EXPECT_TRUE(std::isnan(out[i])) << i;
        }
        else
        {
            EXPECT_NEAR(out[i], s.t[i] - 0.25, 3.1e-4) << i;
        }
    }
}

TEST(ExpressionOverTime, DelayDoesNotInventWhatIsMissing)
{
    // 100 Hz, one value missing at 1 s, nothing at all from 2 s to 3 s.
    Stream s;
    for (int i = 0; i < 400; ++i)
    {
        if (i > 200 && i < 300)
            continue;
        s.t.push_back(i * 0.01);
        s.y.push_back(i == 100 ? GAP : i);
    }
    const auto out = run("delay($y, 0.305)", s);
    for (std::size_t k = 0; k < s.t.size(); ++k)
    {
        const double then = s.t[k] - 0.305;
        const bool   unknown =
            then < 0.0 || (then > 0.99 && then < 1.01) || (then > 2.0 && then < 3.0);
        if (unknown)
        {
            EXPECT_TRUE(std::isnan(out[k])) << s.t[k];
        }
        else
        {
            EXPECT_NEAR(out[k], then * 100.0, 1e-6) << s.t[k];
        }
    }
}

TEST(ExpressionOverTime, ExtremesHoldAndSince)
{
    const Stream s{{0, 1, 2, 3, 4, 5, 6}, {GAP, 2, -1, GAP, 5, 1, 6}};
    const auto   same = [&](const char* formula, const std::vector<double>& want)
    {
        const auto got = run(formula, s);
        for (std::size_t i = 0; i < want.size(); ++i)
        {
            if (std::isnan(want[i]))
            {
                EXPECT_TRUE(std::isnan(got[i])) << formula << " " << i << ": " << got[i];
            }
            else
            {
                EXPECT_DOUBLE_EQ(got[i], want[i]) << formula << " " << i;
            }
        }
    };
    same("cummax($y)", {GAP, 2, 2, GAP, 5, 5, 6});
    same("cummin($y)", {GAP, 2, -1, GAP, -1, -1, -1});
    same("hold($y)", {GAP, 2, -1, -1, 5, 1, 6});
    // True at 1, at 4 and again at 6; it counts on in between.
    same("since($y > 1)", {GAP, 0, 1, 2, 0, 1, 0});
    // Counted from where it became true, not from the last time that it was.
    same("since($y > 0)", {GAP, 0, 1, 2, 0, 1, 2});
    same("since($y > 100)", {GAP, GAP, GAP, GAP, GAP, GAP, GAP});
}

TEST(ExpressionOverTime, HighpassIsWhatLowpassTakesOut)
{
    const Stream s    = uneven(300);
    const auto   low  = run("lowpass($y, 4)", s);
    const auto   high = run("highpass($y, 4)", s);
    for (std::size_t i = 0; i < s.t.size(); ++i)
    {
        if (std::isnan(s.y[i]))
        {
            EXPECT_TRUE(std::isnan(high[i])) << i;
        }
        else
        {
            EXPECT_NEAR(low[i] + high[i], s.y[i], 1e-12) << i;
        }
    }
}

// The same numbers as the band-stop of the Transforms menu without "No delay".
TEST(ExpressionOverTime, BandstopIsTheFilterOfTheMenu)
{
    Stream s;
    for (int i = 0; i < 2000; ++i)
    {
        const double t = i * 0.005;
        s.t.push_back(t);
        s.y.push_back(3.0 + std::sin(2.0 * std::numbers::pi * 50.0 * t)
                      + 0.2 * std::sin(2.0 * std::numbers::pi * 3.0 * t));
    }
    // Where a few are missing the time between the others counts.
    for (const std::size_t i : {1500u, 1501u, 1502u})
        s.y[i] = GAP;
    spectra::data::FilterSettings f;
    f.kind       = spectra::data::FilterKind::BandStop;
    f.frequency  = 50.0;
    f.width      = 5.0;
    f.zero_phase = false;
    std::vector<double> menu;
    std::string         error;
    ASSERT_TRUE(spectra::data::apply_filter(f,
                                            1.0,
                                            spectra::data::SampleView(s.t),
                                            spectra::data::SampleView(s.y),
                                            menu,
                                            error))
        << error;
    const auto out = run("bandstop($y, 50, 5)", s);
    for (std::size_t i = 0; i < s.t.size(); ++i)
    {
        if (std::isnan(s.y[i]))
        {
            ASSERT_TRUE(std::isnan(out[i]) && std::isnan(menu[i])) << i;
            continue;
        }
        ASSERT_NEAR(out[i], menu[i], 1e-6) << i;
        if (i > 1000 && i < 1500)
        {
            ASSERT_NEAR(out[i], 3.0, 0.21) << i;   // the hum is gone
        }
    }
    // Too few samples for 95 Hz: no number rather than a wrong one.
    EXPECT_TRUE(std::isnan(run("bandstop($y, 95, 5)", s).back()));
}

TEST(ExpressionOverTime, TimeThatGoesBackStartsThemAnew)
{
    for (const char* formula : {"mean($y, 10)",
                                "median($y, 10)",
                                "rmin($y, 10)",
                                "rmax($y, 10)",
                                "cummax($y)",
                                "cummin($y)",
                                "hold($y)",
                                "bandstop($y, 0.1, 0.1)",
                                "delay($y, 1)",
                                "since($y > 0)"})
    {
        ExpressionEngine eng;
        ASSERT_TRUE(eng.compile(formula).ok);
        ASSERT_TRUE(eng.is_stateful()) << formula;
        const auto twice = [&]()
        {
            std::vector<double> out;
            for (const auto& [t, y] :
                 {std::pair{0.0, 3.0}, std::pair{1.0, 4.0}, std::pair{2.0, 2.0}})
                out.push_back(sample(eng, t, y));
            return out;
        };
        const auto first = twice();
        const auto back  = twice();   // from 2 s to 0 s
        eng.reset_state();
        const auto fresh = twice();
        for (std::size_t i = 0; i < first.size(); ++i)
        {
            EXPECT_TRUE(first[i] == back[i] || (std::isnan(first[i]) && std::isnan(back[i])))
                << formula << " " << i;
            EXPECT_TRUE(first[i] == fresh[i] || (std::isnan(first[i]) && std::isnan(fresh[i])))
                << formula << " " << i;
        }
    }
}

TEST(ExpressionOverTime, SaysWhatAWindowMustBe)
{
    const auto error = [](const char* formula)
    {
        ExpressionEngine eng;
        const auto       r = eng.compile(formula);
        EXPECT_FALSE(r.ok) << formula;
        return r.error;
    };
    EXPECT_EQ(error("mean($y)"), "mean requires two arguments (x, seconds)");
    EXPECT_EQ(error("mean($y, 0)"), "mean needs a number of seconds above 0, such as mean(y, 2)");
    EXPECT_EQ(error("delay($y, -1)"),
              "delay needs a number of seconds above 0, such as delay(y, 2)");
    EXPECT_FALSE(error("median($y, $s)").empty());
    EXPECT_FALSE(error("rmax($y, hold(3))").empty());
    EXPECT_FALSE(error("rmin($y, nan)").empty());
    EXPECT_FALSE(error("hold($y, 2)").empty());
    EXPECT_EQ(error("bandstop($y, 50, 0)"),
              "bandstop needs numbers above 0, such as bandstop(y, 50, 5)");
    ExpressionEngine eng;
    EXPECT_TRUE(eng.compile("rmax($y, 2*60)").ok);
}

TEST(ExpressionOverTime, OnlySomeCountSeconds)
{
    const auto uses_time = [](const char* formula)
    {
        ExpressionEngine eng;
        EXPECT_TRUE(eng.compile(formula).ok) << formula;
        return eng.uses_time();
    };
    EXPECT_FALSE(uses_time("$y * 2"));
    EXPECT_FALSE(uses_time("cummax($y) - cummin(hold($y))"));
    EXPECT_TRUE(uses_time("1 + mean($y, 2)"));
    EXPECT_TRUE(uses_time("hold(deriv($y))"));
    EXPECT_TRUE(uses_time("$y > 0 ? since($y > 1) : 0"));
}

// Formulas of before: these names were free, for a series.
TEST(ExpressionOverTime, ASeriesCalledMeanStaysOne)
{
    const std::vector<float>                   x{0.0f, 1.0f};
    const std::vector<float>                   a{5.0f, 6.0f};
    std::vector<spectra::ExpressionSeriesData> series;
    series.push_back({x, a, 0.0, "mean"});
    series.push_back({x, a, 0.0, "hold"});
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("y - mean + hold * (2)", {.plain_names = true}).ok);
    spectra::ExpressionPoints points(eng, series);
    EXPECT_TRUE(points.unknown_names().empty());
    points.set_target(x);
    EXPECT_DOUBLE_EQ(points.evaluate(1.0, 1.0, 1, 2), 1.0 - 6.0 + 12.0);
}

// ---------------------------------------------------------------------------
// array-index variables
// ---------------------------------------------------------------------------

TEST(ExpressionIndexed, IndexIsPartOfTheVariable)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("$/joint_states.position[3] - $/joint_states.position[4]").ok);
    ASSERT_EQ(eng.variables().size(), 2u);
    EXPECT_EQ(eng.variables()[0], "$/joint_states.position[3]");
    EXPECT_EQ(eng.variables()[1], "$/joint_states.position[4]");

    const std::array<double, 2> values{5.0, 2.0};
    EXPECT_NEAR(eng.evaluate_values(values, 0.0), 3.0, 1e-12);
}

TEST(ExpressionIndexed, IndexInTheMiddleOfAPath)
{
    ExpressionEngine eng;
    ASSERT_TRUE(eng.compile("$/cloud.points[2].x * 2").ok);
    ASSERT_EQ(eng.variables().size(), 1u);
    EXPECT_EQ(eng.variables()[0], "$/cloud.points[2].x");
}

TEST(ExpressionIndexed, ExtractVariablesKeepsTheIndex)
{
    const auto vars = ExpressionEngine::extract_variables("$a.p[1] + $a.p[2]");
    ASSERT_EQ(vars.size(), 2u);
    EXPECT_EQ(vars[0], "$a.p[1]");
    EXPECT_EQ(vars[1], "$a.p[2]");
    EXPECT_TRUE(ExpressionEngine::is_valid_variable("$a.p[10]"));
    EXPECT_FALSE(ExpressionEngine::is_valid_variable("$a.p[]"));
}
