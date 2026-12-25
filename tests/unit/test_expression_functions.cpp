// Unit tests for the stateful and vector functions of ExpressionEngine (norm,
// roll / pitch / yaw, deriv, integ, lowpass) and for array-index variables.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <unordered_map>

#include "math/expression_engine.hpp"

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
