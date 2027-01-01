#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <span>
#include <vector>

#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"

using namespace spectra;

namespace
{

// Compile with plain names (x, y, s0_y): the main app's formula syntax.
CompileResult compile_plain(ExpressionEngine& engine, const std::string& expr)
{
    CompileOptions options;
    options.plain_names = true;
    return engine.compile(expr, options);
}

data::Column column(const std::vector<double>& values)
{
    data::Column c;
    c.append(std::span<const double>(values));
    return c;
}

}   // namespace

// ─── Helper ─────────────────────────────────────────────────────────────────

static float eval(const std::string& expr,
                  float              x = 0.0f,
                  float              y = 0.0f,
                  size_t             i = 0,
                  size_t             n = 1)
{
    ExpressionEngine engine;
    if (!compile_plain(engine, expr).ok)
        return std::numeric_limits<float>::quiet_NaN();
    ExpressionPoints points(engine);
    return static_cast<float>(points.evaluate(x, y, i, n));
}

// ═══════════════════════════════════════════════════════════════════════════
// Basic arithmetic
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, Addition)
{
    EXPECT_FLOAT_EQ(eval("1 + 2"), 3.0f);
}

TEST(ExprEval, Subtraction)
{
    EXPECT_FLOAT_EQ(eval("5 - 3"), 2.0f);
}

TEST(ExprEval, Multiplication)
{
    EXPECT_FLOAT_EQ(eval("3 * 4"), 12.0f);
}

TEST(ExprEval, Division)
{
    EXPECT_FLOAT_EQ(eval("10 / 4"), 2.5f);
}

TEST(ExprEval, DivByZeroIsNaN)
{
    EXPECT_TRUE(std::isnan(eval("1 / 0")));
}

TEST(ExprEval, Power)
{
    EXPECT_FLOAT_EQ(eval("2 ^ 3"), 8.0f);
}

TEST(ExprEval, Modulo)
{
    EXPECT_FLOAT_EQ(eval("7 % 3"), 1.0f);
}

TEST(ExprEval, UnaryMinus)
{
    EXPECT_FLOAT_EQ(eval("-5"), -5.0f);
}

TEST(ExprEval, Precedence)
{
    EXPECT_FLOAT_EQ(eval("2 + 3 * 4"), 14.0f);
}

TEST(ExprEval, Parentheses)
{
    EXPECT_FLOAT_EQ(eval("(2 + 3) * 4"), 20.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Variables
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, VariableX)
{
    EXPECT_FLOAT_EQ(eval("x", 3.0f), 3.0f);
}

TEST(ExprEval, VariableY)
{
    EXPECT_FLOAT_EQ(eval("y", 0.0f, 7.0f), 7.0f);
}

TEST(ExprEval, VariableYTimesTwo)
{
    EXPECT_FLOAT_EQ(eval("y * 2", 0.0f, 5.0f), 10.0f);
}

TEST(ExprEval, VariableI)
{
    EXPECT_FLOAT_EQ(eval("i", 0.0f, 0.0f, 42), 42.0f);
}

TEST(ExprEval, VariableN)
{
    EXPECT_FLOAT_EQ(eval("n", 0.0f, 0.0f, 0, 100), 100.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Comparison operators
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, GreaterThanTrue)
{
    EXPECT_FLOAT_EQ(eval("y > 0", 0.0f, 5.0f), 1.0f);
}

TEST(ExprEval, GreaterThanFalse)
{
    EXPECT_FLOAT_EQ(eval("y > 0", 0.0f, -3.0f), 0.0f);
}

TEST(ExprEval, GreaterThanEqual)
{
    EXPECT_FLOAT_EQ(eval("y > 0", 0.0f, 0.0f), 0.0f);
}

TEST(ExprEval, LessThanTrue)
{
    EXPECT_FLOAT_EQ(eval("y < 10", 0.0f, 5.0f), 1.0f);
}

TEST(ExprEval, LessThanFalse)
{
    EXPECT_FLOAT_EQ(eval("y < 10", 0.0f, 15.0f), 0.0f);
}

TEST(ExprEval, GreaterEqualTrue)
{
    EXPECT_FLOAT_EQ(eval("y >= 5", 0.0f, 5.0f), 1.0f);
}

TEST(ExprEval, GreaterEqualFalse)
{
    EXPECT_FLOAT_EQ(eval("y >= 5", 0.0f, 4.0f), 0.0f);
}

TEST(ExprEval, LessEqualTrue)
{
    EXPECT_FLOAT_EQ(eval("y <= 5", 0.0f, 5.0f), 1.0f);
}

TEST(ExprEval, LessEqualFalse)
{
    EXPECT_FLOAT_EQ(eval("y <= 5", 0.0f, 6.0f), 0.0f);
}

TEST(ExprEval, EqualTrue)
{
    EXPECT_FLOAT_EQ(eval("y == 3", 0.0f, 3.0f), 1.0f);
}

TEST(ExprEval, EqualFalse)
{
    EXPECT_FLOAT_EQ(eval("y == 3", 0.0f, 4.0f), 0.0f);
}

TEST(ExprEval, NotEqualTrue)
{
    EXPECT_FLOAT_EQ(eval("y != 3", 0.0f, 4.0f), 1.0f);
}

TEST(ExprEval, NotEqualFalse)
{
    EXPECT_FLOAT_EQ(eval("y != 3", 0.0f, 3.0f), 0.0f);
}

TEST(ExprEval, ComparisonWithExpressions)
{
    // (2+3) > (1+3) => 5 > 4 => 1
    EXPECT_FLOAT_EQ(eval("(2+3) > (1+3)"), 1.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// And, or
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, AndNeedsBothSides)
{
    EXPECT_FLOAT_EQ(eval("x > 1 && y < 5", 2.0f, 4.0f), 1.0f);
    EXPECT_FLOAT_EQ(eval("x > 1 && y < 5", 2.0f, 6.0f), 0.0f);
    EXPECT_FLOAT_EQ(eval("x > 1 && y < 5", 0.0f, 4.0f), 0.0f);
    EXPECT_FLOAT_EQ(eval("x>1&&y<5", 2.0f, 4.0f), 1.0f);
    EXPECT_FLOAT_EQ(eval("2 && -3"), 1.0f) << "1, not a value of a side";
}

TEST(ExprEval, OrNeedsOneSide)
{
    EXPECT_FLOAT_EQ(eval("x > 1 || y < 5", 0.0f, 4.0f), 1.0f);
    EXPECT_FLOAT_EQ(eval("x > 1 || y < 5", 2.0f, 6.0f), 1.0f);
    EXPECT_FLOAT_EQ(eval("x > 1 || y < 5", 0.0f, 6.0f), 0.0f);
}

TEST(ExprEval, AndBindsTighterThanOr)
{
    EXPECT_FLOAT_EQ(eval("1 || 0 && 0"), 1.0f);
    EXPECT_FLOAT_EQ(eval("(1 || 0) && 0"), 0.0f);
    EXPECT_FLOAT_EQ(eval("0 && 0 || 1"), 1.0f);
    EXPECT_FLOAT_EQ(eval("1 && 1 ? 7 : 8"), 7.0f);
    EXPECT_FLOAT_EQ(eval("1 + 1 > 1 && 3 - 3 == 0"), 1.0f);
}

TEST(ExprEval, MissingValueIsNotTrue)
{
    EXPECT_FLOAT_EQ(eval("nan && 1"), 0.0f);
    EXPECT_FLOAT_EQ(eval("nan || 0"), 0.0f);
    EXPECT_FLOAT_EQ(eval("nan || 1"), 1.0f);
}

TEST(ExprEval, AndOrReportWhatIsMissing)
{
    for (const char* text : {"1 &&", "1 ||", "&& 1", "1 & 1", "1 | 1", "1 && || 1"})
    {
        ExpressionEngine engine;
        EXPECT_FALSE(compile_plain(engine, text).ok) << text;
    }
}

TEST(ExprEval, BothSidesOfAndSeeEverySample)
{
    // The integral keeps running while the other side is false.
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "y > 0 && integ(1) >= 2").ok);
    ExpressionPoints points(engine);
    EXPECT_EQ(points.evaluate(0.0, -1.0, 0, 3), 0.0);
    EXPECT_EQ(points.evaluate(1.0, -1.0, 1, 3), 0.0);
    EXPECT_EQ(points.evaluate(2.0, 1.0, 2, 3), 1.0);
}

// ═══════════════════════════════════════════════════════════════════════════
// Ternary operator
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, TernarySimple)
{
    EXPECT_FLOAT_EQ(eval("y ? y : 0", 0.0f, 5.0f), 5.0f);
    EXPECT_FLOAT_EQ(eval("y ? y : 0", 0.0f, 0.0f), 0.0f);
}

TEST(ExprEval, TernaryWithComparison)
{
    EXPECT_FLOAT_EQ(eval("y > 0 ? y : 0", 0.0f, 5.0f), 5.0f);
    EXPECT_FLOAT_EQ(eval("y > 0 ? y : 0", 0.0f, -3.0f), 0.0f);
}

TEST(ExprEval, TernaryWithComparisonBoundary)
{
    EXPECT_FLOAT_EQ(eval("y > 0 ? y : 0", 0.0f, 0.0f), 0.0f);
}

TEST(ExprEval, TernaryAbsValue)
{
    // Manual abs: y >= 0 ? y : -y
    EXPECT_FLOAT_EQ(eval("y >= 0 ? y : -y", 0.0f, 7.0f), 7.0f);
    EXPECT_FLOAT_EQ(eval("y >= 0 ? y : -y", 0.0f, -7.0f), 7.0f);
}

TEST(ExprEval, TernaryLessThan)
{
    EXPECT_FLOAT_EQ(eval("x < 5 ? 1 : 0", 3.0f), 1.0f);
    EXPECT_FLOAT_EQ(eval("x < 5 ? 1 : 0", 7.0f), 0.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Functions
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, Sin)
{
    EXPECT_NEAR(eval("sin(0)"), 0.0f, 1e-6f);
}

TEST(ExprEval, Abs)
{
    EXPECT_FLOAT_EQ(eval("abs(-5)"), 5.0f);
}

TEST(ExprEval, Sqrt)
{
    EXPECT_FLOAT_EQ(eval("sqrt(9)"), 3.0f);
}

TEST(ExprEval, Log10)
{
    EXPECT_NEAR(eval("log10(100)"), 2.0f, 1e-6f);
}

TEST(ExprEval, Clamp)
{
    EXPECT_FLOAT_EQ(eval("clamp(y, 0, 10)", 0.0f, 15.0f), 10.0f);
    EXPECT_FLOAT_EQ(eval("clamp(y, 0, 10)", 0.0f, -5.0f), 0.0f);
    EXPECT_FLOAT_EQ(eval("clamp(y, 0, 10)", 0.0f, 5.0f), 5.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Parse errors
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, EmptyExprFails)
{
    ExpressionEngine engine;
    const auto       r = compile_plain(engine, "");
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(ExprEval, UnmatchedParenFails)
{
    ExpressionEngine engine;
    EXPECT_FALSE(compile_plain(engine, "(1 + 2").ok);
}

TEST(ExprEval, TrailingGarbageFails)
{
    ExpressionEngine engine;
    EXPECT_FALSE(compile_plain(engine, "1 + 2 @").ok);
}

// ═══════════════════════════════════════════════════════════════════════════
// Compile result
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExprEval, CompileListsVariables)
{
    ExpressionEngine engine;
    const auto       r = compile_plain(engine, "y > 0 ? y : -y");
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.error.empty());
    ASSERT_EQ(engine.variables().size(), 1u);
    EXPECT_EQ(engine.variables()[0], "y");
}

// ═══════════════════════════════════════════════════════════════════════════
// The shared engine: what the main app gains and what changed
// ═══════════════════════════════════════════════════════════════════════════

// A unary minus binds looser than '^', as in mathematics.
TEST(ExprEval, MinusBeforePowerNegatesThePower)
{
    EXPECT_FLOAT_EQ(eval("-x^2", 3.0f), -9.0f);
    EXPECT_FLOAT_EQ(eval("(-x)^2", 3.0f), 9.0f);
    EXPECT_FLOAT_EQ(eval("2^-1"), 0.5f);
}

// Double precision inside: a small difference of large numbers survives.
TEST(ExprEval, EvaluatesInDoublePrecision)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "(x + 1) - x").ok);
    ExpressionPoints points(engine);
    EXPECT_DOUBLE_EQ(points.evaluate(1e9, 0.0, 0, 1), 1.0);
}

// Plain names are variables only when the caller asks for them.
TEST(ExprEval, PlainNamesNeedTheOption)
{
    ExpressionEngine engine;
    const auto       r = engine.compile("x + 1");
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error_col, 0);
    EXPECT_TRUE(compile_plain(engine, "x + 1").ok);
}

TEST(ExprEval, SeriesReferences)
{
    const std::vector<float> sx = {10.0f, 20.0f, 30.0f};
    const std::vector<float> sy = {1.0f, 2.0f, 3.0f};
    ExpressionEngine         engine;
    ASSERT_TRUE(compile_plain(engine, "s0_x + s0_y + s0_n").ok);
    ExpressionPoints points(engine, {{sx, sy}});
    EXPECT_TRUE(points.unknown_names().empty());
    EXPECT_TRUE(points.unknown_names_error().empty());
    EXPECT_DOUBLE_EQ(points.evaluate(20.0, 0.0, 1, 3), 25.0);
    // Past the end of the series: NaN.
    EXPECT_TRUE(std::isnan(points.evaluate(35.0, 0.0, 5, 6)));
}

// Another series is read at the point's time, interpolated, NaN outside it.
TEST(ExprEval, SeriesReferencesMatchByTime)
{
    const std::vector<float> sx = {0.0f, 1.0f, 2.0f};
    const std::vector<float> sy = {0.0f, 10.0f, 30.0f};
    ExpressionEngine         engine;
    ASSERT_TRUE(compile_plain(engine, "s0_y").ok);

    // Four times the rate: the target's own index means nothing to s0.
    const std::vector<float> tx = {0.0f, 0.25f, 0.5f, 1.5f, 2.0f, 2.5f};
    ExpressionPoints         points(engine, {{sx, sy}});
    points.set_target(tx);
    EXPECT_DOUBLE_EQ(points.evaluate(0.0, 0.0, 0, 6), 0.0);
    EXPECT_DOUBLE_EQ(points.evaluate(0.25, 0.0, 1, 6), 2.5);
    EXPECT_DOUBLE_EQ(points.evaluate(0.5, 0.0, 2, 6), 5.0);
    EXPECT_DOUBLE_EQ(points.evaluate(1.5, 0.0, 3, 6), 20.0);
    EXPECT_DOUBLE_EQ(points.evaluate(2.0, 0.0, 4, 6), 30.0);
    EXPECT_TRUE(std::isnan(points.evaluate(2.5, 0.0, 5, 6)));

    // Offsets are part of the time: target 100 + {0, 1}, series 99 + {0, 1, 2}.
    const std::vector<float> rel = {0.0f, 1.0f};
    ExpressionPoints         shifted(engine, {{sx, sy, 99.0}});
    shifted.set_target(rel, 100.0);
    EXPECT_DOUBLE_EQ(shifted.evaluate(0.0, 0.0, 0, 2), 10.0);
    EXPECT_DOUBLE_EQ(shifted.evaluate(1.0, 0.0, 1, 2), 30.0);
}

// With a target, x (and t) and s<k>_x are whole times: the x offset that the
// samples are stored with is not something a formula can know about.
TEST(ExprEval, XIsTheTimeWithTheTargetOffset)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "s0_x + 0 * x").ok);
    const std::vector<float> sx = {0.0f, 1.0f, 2.0f};
    const std::vector<float> sy = {5.0f, 6.0f, 7.0f};

    // The target itself: s0_x == x.
    ExpressionPoints self(engine, {{sx, sy, 1.7e9}});
    self.set_target(sx, 1.7e9);
    for (size_t i = 0; i < sx.size(); ++i)
        EXPECT_DOUBLE_EQ(self.evaluate(sx[i], sy[i], i, 3), 1.7e9 + sx[i]) << i;

    // Another series at 1.7e9 + 0.5 matched by time.
    const std::vector<float> tx = {0.5f, 1.5f};
    ExpressionPoints         other(engine, {{sx, sy, 1.7e9 + 0.5}});
    other.set_target(tx, 1.7e9);
    EXPECT_DOUBLE_EQ(other.evaluate(0.5, 0.0, 0, 2), 1.7e9 + 0.5);
    EXPECT_DOUBLE_EQ(other.evaluate(1.5, 0.0, 1, 2), 1.7e9 + 1.5);

    ASSERT_TRUE(compile_plain(engine, "t").ok);
    ExpressionPoints time(engine);
    EXPECT_DOUBLE_EQ(time.evaluate(0.5, 0.0, 0, 2), 0.5) << "no target: as given";
    time.set_target(tx, 1.7e9);
    EXPECT_DOUBLE_EQ(time.evaluate(0.5, 0.0, 0, 2), 1.7e9 + 0.5);
}

// The same x as the target, or an x that is not a time (decreasing): by index.
TEST(ExprEval, SeriesReferencesByIndexWhenXIsSharedOrNotTime)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "s0_y").ok);

    const std::vector<float> loop_x = {0.0f, 1.0f, 0.0f};   // an x-y curve
    const std::vector<float> loop_y = {5.0f, 6.0f, 7.0f};
    ExpressionPoints         curve(engine, {{loop_x, loop_y}});
    const std::vector<float> tx = {9.0f, 9.5f, 10.0f};
    curve.set_target(tx);
    EXPECT_DOUBLE_EQ(curve.evaluate(9.0, 0.0, 0, 3), 5.0);
    EXPECT_DOUBLE_EQ(curve.evaluate(10.0, 0.0, 2, 3), 7.0);

    // Shared x: its own data, also where x repeats.
    const std::vector<float> same_x = {0.0f, 1.0f, 1.0f, 2.0f};
    const std::vector<float> same_y = {1.0f, 2.0f, 3.0f, 4.0f};
    const std::vector<float> copy_x = same_x;
    ExpressionPoints         shared(engine, {{same_x, same_y}});
    shared.set_target(copy_x);
    for (size_t i = 0; i < same_x.size(); ++i)
        EXPECT_DOUBLE_EQ(shared.evaluate(copy_x[i], 0.0, i, 4), same_y[i]) << i;
}

// A series that stops for much longer than its usual spacing has no value in
// between: a line across the hole would be made-up data.
TEST(ExprEval, ALongHoleInASeriesHasNoValue)
{
    std::vector<float> sx, sy;
    for (int k = 0; k <= 20; ++k)
        sx.push_back(static_cast<float>(k));
    sx.push_back(25.0f);   // 5 times the usual spacing: interpolated
    for (int k = 60; k <= 70; ++k)
        sx.push_back(static_cast<float>(k));   // 35 times: a hole
    for (float x : sx)
        sy.push_back(2.0f * x);
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "s0_y").ok);
    const std::vector<float> tx = {19.5f, 22.0f, 25.0f, 25.5f, 40.0f, 59.5f, 60.0f, 60.5f};
    ExpressionPoints         points(engine, {{sx, sy}});
    points.set_target(tx);
    const auto at = [&](size_t i) { return points.evaluate(tx[i], 0.0, i, tx.size()); };
    EXPECT_DOUBLE_EQ(at(0), 39.0);
    EXPECT_DOUBLE_EQ(at(1), 44.0);
    EXPECT_DOUBLE_EQ(at(2), 50.0) << "the last sample before the hole";
    EXPECT_TRUE(std::isnan(at(3)));
    EXPECT_TRUE(std::isnan(at(4)));
    EXPECT_TRUE(std::isnan(at(5)));
    EXPECT_DOUBLE_EQ(at(6), 120.0) << "the first sample after the hole";
    EXPECT_DOUBLE_EQ(at(7), 121.0);
}

TEST(ExprEval, MergedTimesHoldEverySampleOnce)
{
    const std::vector<float> ax = {0.0f, 1.0f, 2.0f};
    const std::vector<float> bx = {0.0f, 0.5f, 1.0f, 3.0f};
    const std::vector<float> none;
    const auto merged = merged_times(std::vector<ExpressionSeriesData>{{ax, ax}, {bx, bx}}, 0.0);
    ASSERT_TRUE(merged);
    EXPECT_EQ(*merged, (std::vector<double>{0.0f, 0.5f, 1.0f, 2.0f, 3.0f}));

    // Offsets are part of the time; the result is relative to the one asked
    // for.  A series without samples adds nothing.
    const auto shifted = merged_times(
        std::vector<ExpressionSeriesData>{{none, none}, {ax, ax, 1.7e9}, {bx, bx, 1.7e9 + 10.0}},
        1.7e9);
    ASSERT_TRUE(shifted);
    EXPECT_EQ(*shifted, (std::vector<double>{0.0f, 1.0f, 2.0f, 10.0f, 10.5f, 11.0f, 13.0f}));
}

// The same clock stored with two offsets differs in the last bit: one time,
// not two, and a value for both series at every one of them.
TEST(ExprEval, MergedTimesOfOneClockWithTwoOffsets)
{
    std::vector<float> ax, bx;
    for (int k = 0; k < 500; ++k)
    {
        ax.push_back(static_cast<float>(100.0 + 0.01 * k));
        bx.push_back(static_cast<float>(0.01 * k));
    }
    const std::vector<ExpressionSeriesData> series{{ax, ax, 1000.0}, {bx, bx, 1100.0}};
    const auto                              merged = merged_times(series, 1000.0);
    ASSERT_TRUE(merged);
    ASSERT_EQ(merged->size(), ax.size());
    for (const auto& s : series)
        for (const double v : values_at_times(s, column(*merged), 1000.0))
            ASSERT_FALSE(std::isnan(v));
}

// At a date's offset (1.7e9) a double holds times to 2.4e-7 s, coarser than a
// small x does: every sample of both series still has its own value.
TEST(ExprEval, MergedTimesAtADateOffsetKeepEverySample)
{
    const std::vector<float> ax = {0.01f, 0.02f};
    const std::vector<float> bx = {0.0f, 0.015f, 0.03f};
    const std::vector<float> ay = {1.0f, 2.0f};
    const auto               merged =
        merged_times(std::vector<ExpressionSeriesData>{{ax, ay, 1.7e9}, {bx, bx, 1.7e9}}, 1.7e9);
    ASSERT_TRUE(merged);
    ASSERT_EQ(*merged, (std::vector<double>{0.0f, 0.01f, 0.015f, 0.02f, 0.03f}));
    const auto a = values_at_times({ax, ay, 1.7e9}, column(*merged), 1.7e9);
    EXPECT_TRUE(std::isnan(a[0]));
    EXPECT_DOUBLE_EQ(a[1], 1.0);
    EXPECT_NEAR(a[2], 1.5, 1e-5);
    EXPECT_DOUBLE_EQ(a[3], 2.0);
    EXPECT_TRUE(std::isnan(a[4]));
}

// One clock logged as doubles, stored with two date offsets: the rounding of
// the dates does not make two instants of one, nor a gap at either end.
TEST(ExprEval, MergedTimesOfOneClockWithTwoDateOffsets)
{
    const double       a_off = 1.7e9 + 0.1;
    const double       b_off = 1.7e9 + 0.37;
    std::vector<float> ax, bx;
    for (int k = 0; k < 500; ++k)
    {
        const double t = 1.7e9 + 0.5 + 0.001 * k;
        ax.push_back(static_cast<float>(t - a_off));
        bx.push_back(static_cast<float>(t - b_off));
    }
    const std::vector<ExpressionSeriesData> series{{ax, ax, a_off}, {bx, bx, b_off}};
    const auto                              merged = merged_times(series, a_off);
    ASSERT_TRUE(merged);
    ASSERT_EQ(merged->size(), ax.size());
    for (const auto& s : series)
        for (const double v : values_at_times(s, column(*merged), a_off))
            ASSERT_FALSE(std::isnan(v));
}

// Eight times 1/1000 s apart are one float a day after the offset: doubles
// keep them apart, in the merged times and in what is read there.
TEST(ExprEval, ExactTimesOfALongStreamStayApart)
{
    std::vector<double> at, bt;
    std::vector<float>  ay, by;
    for (int k = 0; k < 200; ++k)
    {
        at.push_back(86'400.0 + 0.001 * k);
        ay.push_back(static_cast<float>(k));
        bt.push_back(86'300.0 + 0.001 * k + 0.0005);   // offset 100 s later, half a step off
        by.push_back(static_cast<float>(k) + 0.5f);
    }
    const auto                              ax = column(at);
    const auto                              bx = column(bt);
    const std::vector<ExpressionSeriesData> series{{ax, ay, 1.7e9}, {bx, by, 1.7e9 + 100.0}};
    const auto                              merged = merged_times(series, 1.7e9);
    ASSERT_TRUE(merged);
    ASSERT_EQ(merged->size(), 400u);
    const auto target = column(*merged);
    const auto a      = values_at_times(series[0], target, 1.7e9);
    const auto b      = values_at_times(series[1], target, 1.7e9);
    for (size_t k = 1; k + 1 < 400; ++k)
    {
        ASSERT_NEAR(a[k], static_cast<double>(k) / 2.0, 1e-3) << k;
        ASSERT_NEAR(b[k], static_cast<double>(k) / 2.0, 1e-3) << k;
    }
}

TEST(ExprEval, MergedTimesNeedATimeAxis)
{
    const std::vector<float> loop = {0.0f, 1.0f, 0.0f};   // an x-y curve
    const std::vector<float> line = {0.0f, 1.0f, 2.0f};
    const std::vector<float> step = {0.0f, 1.0f, 1.0f, 2.0f};
    EXPECT_FALSE(merged_times(std::vector<ExpressionSeriesData>{{line, line}, {loop, loop}}, 0.0));
    EXPECT_FALSE(merged_times(std::vector<ExpressionSeriesData>{}, 0.0));

    // A shared x is kept as it is, whatever it holds.
    const std::vector<float> loop_copy = loop;
    EXPECT_EQ(merged_times(std::vector<ExpressionSeriesData>{{loop, loop}, {loop_copy, line}}, 0.0),
              std::vector<double>(loop.begin(), loop.end()));
    EXPECT_EQ(merged_times(std::vector<ExpressionSeriesData>{{step, step}}, 0.0),
              std::vector<double>(step.begin(), step.end()));
}

TEST(ExprEval, UnknownNamesErrorListsTheValidNames)
{
    const std::vector<float> s = {0.0f, 1.0f};
    ExpressionEngine         engine;
    ASSERT_TRUE(compile_plain(engine, "yy + temp_c").ok);
    EXPECT_EQ(ExpressionPoints(engine).unknown_names_error(),
              "Unknown names 'yy', 'temp_c'. Use x, t, y, i, n");
    EXPECT_EQ(ExpressionPoints(engine, {{s, s}, {s, s}, {s, s}}).unknown_names_error(),
              "Unknown names 'yy', 'temp_c'. Use x, t, y, i, n, s0_y ... s2_y (also _x, _n)");
    ASSERT_TRUE(compile_plain(engine, "s1_y").ok);
    EXPECT_EQ(ExpressionPoints(engine, {{s, s}}).unknown_names_error(),
              "Unknown name 's1_y'. Use x, t, y, i, n, s0_y, s0_x, s0_n");
}

TEST(ExprEval, UnknownNamesAreListedAndNaN)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "y + gain + s3_y").ok);
    ExpressionPoints points(engine);
    ASSERT_EQ(points.unknown_names().size(), 2u);
    EXPECT_EQ(points.unknown_names()[0], "gain");
    EXPECT_EQ(points.unknown_names()[1], "s3_y");
    EXPECT_TRUE(std::isnan(points.evaluate(0.0, 1.0, 0, 1)));
}

// deriv / integ / lowpass use x as the time of each point.
TEST(ExprEval, StatefulFunctionsUseXAsTime)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "deriv(y)").ok);
    ExpressionPoints points(engine);
    EXPECT_TRUE(std::isnan(points.evaluate(0.0, 0.0, 0, 3)));   // no earlier point
    EXPECT_DOUBLE_EQ(points.evaluate(0.5, 1.0, 1, 3), 2.0);
    EXPECT_DOUBLE_EQ(points.evaluate(1.0, 4.0, 2, 3), 6.0);

    // A new binding starts over.
    ExpressionPoints again(engine);
    EXPECT_TRUE(std::isnan(again.evaluate(2.0, 0.0, 0, 1)));
}

TEST(ExprEval, IntegOverPoints)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "integ(y)").ok);
    ExpressionPoints points(engine);
    EXPECT_DOUBLE_EQ(points.evaluate(0.0, 2.0, 0, 3), 0.0);
    EXPECT_DOUBLE_EQ(points.evaluate(1.0, 2.0, 1, 3), 2.0);
    EXPECT_DOUBLE_EQ(points.evaluate(3.0, 2.0, 2, 3), 6.0);
}

TEST(ExprEval, QuaternionAndNormFunctions)
{
    EXPECT_NEAR(eval("norm(3, 4)"), 5.0f, 1e-6f);
    // 90 degrees about z: (0, 0, sin 45, cos 45).
    EXPECT_NEAR(eval("deg(yaw(0, 0, 0.70710678, 0.70710678))"), 90.0f, 1e-4f);
}

TEST(ExprEval, ConstantsInfAndNan)
{
    EXPECT_TRUE(std::isinf(eval("inf")));
    EXPECT_TRUE(std::isnan(eval("nan")));
    EXPECT_TRUE(std::isnan(eval("log(0)")));
}

// S5-03: the formula dialog's function list is the engine's own table.  It
// names every function the engine knows, and each entry compiles.
TEST(ExprEval, FunctionReferenceListsEveryFunction)
{
    const auto refs = ExpressionEngine::function_reference();
    ASSERT_FALSE(refs.empty());
    auto listed = [&](const std::string& fn)
    {
        for (const auto& r : refs)
        {
            if (std::string(r.insert).rfind(fn + "(", 0) == 0)
                return true;
        }
        return false;
    };
    static const char* const ALL[] = {
        "sqrt",    "cbrt",     "abs",      "sign",  "sin",  "cos",    "tan",  "asin",  "acos",
        "atan",    "atan2",    "sinh",     "cosh",  "tanh", "log",    "ln",   "log2",  "log10",
        "exp",     "floor",    "ceil",     "round", "deg",  "rad",    "pow",  "mod",   "fmod",
        "min",     "max",      "clamp",    "norm",  "roll", "pitch",  "yaw",  "deriv", "integ",
        "lowpass", "highpass", "bandstop", "delay", "mean", "median", "rmin", "rmax",  "rstd",
        "cummax",  "cummin",   "hold",     "since"};
    for (const char* fn : ALL)
        EXPECT_TRUE(listed(fn)) << fn << " is missing from the function reference";

    for (const auto& r : refs)
    {
        ExpressionEngine engine;
        EXPECT_TRUE(compile_plain(engine, r.insert).ok) << r.insert;
        EXPECT_NE(std::string(r.group), "");
    }
}

// S5-16: a series is also named by its label, made into a name.
TEST(ExprEval, SeriesFormulaNames)
{
    EXPECT_EQ(series_formula_name("temp_c"), "temp_c");
    EXPECT_EQ(series_formula_name("Temp [degC]"), "Temp_degC");
    EXPECT_EQ(series_formula_name("  a - b  "), "a_b");
    EXPECT_EQ(series_formula_name("vehicle/xyz[0]"), "vehicle_xyz_0");
    EXPECT_EQ(series_formula_name("2nd"), "_2nd");
    EXPECT_EQ(series_formula_name("[%]"), "");
    EXPECT_EQ(series_formula_name(""), "");
}

TEST(ExprEval, SeriesAreReadByName)
{
    const std::vector<float>          x{0.0f, 1.0f, 2.0f};
    const std::vector<float>          temp{20.0f, 21.0f, 22.0f};
    const std::vector<float>          rate{1.0f, 2.0f, 3.0f};
    std::vector<ExpressionSeriesData> series;
    series.push_back({x, temp, 0.0, "Temp [degC]"});
    series.push_back({x, rate, 0.0, "rate"});

    ExpressionEngine engine;
    ASSERT_TRUE(compile_plain(engine, "Temp_degC * 1.8 + 32 + rate - s1_y").ok);
    ExpressionPoints points(engine, series);
    EXPECT_TRUE(points.unknown_names().empty());
    points.set_target(x);
    EXPECT_NEAR(points.evaluate(1.0, 0.0, 1, 3), 21.0 * 1.8 + 32.0, 1e-9);

    // The raw label as a $variable, when it is one.
    std::vector<ExpressionSeriesData> px4;
    px4.push_back({x, rate, 0.0, "vehicle/xyz[0]"});
    ExpressionEngine dollar;
    ASSERT_TRUE(compile_plain(dollar, "$vehicle/xyz[0] * 2").ok);
    ExpressionPoints dp(dollar, px4);
    EXPECT_TRUE(dp.unknown_names().empty());
    EXPECT_NEAR(dp.evaluate(2.0, 0.0, 2, 3), 6.0, 1e-9);

    // Built-in names win over a series called "y"; an unknown name says what to use.
    std::vector<ExpressionSeriesData> named_y;
    named_y.push_back({x, rate, 0.0, "y"});
    named_y.push_back({x, temp, 0.0, "rate"});
    ExpressionEngine e2;
    ASSERT_TRUE(compile_plain(e2, "y + temp").ok);
    ExpressionPoints p2(e2, named_y);
    ASSERT_EQ(p2.unknown_names().size(), 1u);
    EXPECT_EQ(p2.unknown_names()[0], "temp");
    EXPECT_NE(p2.unknown_names_error().find("or a series name such as rate"), std::string::npos)
        << p2.unknown_names_error();
}

// ═══════════════════════════════════════════════════════════════════════════
// States: state == "FAULT"
// ═══════════════════════════════════════════════════════════════════════════

namespace
{

// OK at 0 s, WARN at 10 s, nothing from 20 s, FAULT at 30 s, OK at 40 s; and numbers at
// other times.
struct StatesFixture
{
    std::vector<double> state_x = {0.0, 10.0, 20.0, 30.0, 40.0};
    std::vector<float>  state_y = {0.0f, 1.0f, std::numeric_limits<float>::quiet_NaN(), 2.0f, 0.0f};
    std::vector<float>  speed_x = {5.0f, 15.0f};
    std::vector<float>  speed_y = {1.0f, 2.0f};

    std::vector<ExpressionSeriesData> series() const
    {
        return {{SampleChunk({}, state_x), state_y, 0.0, "status", {"OK", "WARN", "FAULT"}},
                {speed_x, speed_y, 0.0, "speed"}};
    }
};

CompileResult compile_states(ExpressionEngine& engine, const std::string& formula)
{
    return engine.compile(formula, {.plain_names = true, .state_names = true});
}

// The formula at the given times.
std::vector<double> eval_states(const std::string& formula, const std::vector<double>& times)
{
    const StatesFixture f;
    ExpressionEngine    engine;
    const auto          result = compile_states(engine, formula);
    EXPECT_TRUE(result.ok) << formula << ": " << result.error;
    ExpressionPoints points(engine, f.series());
    EXPECT_EQ(points.errors(), "") << formula;
    points.set_target(SampleChunk({}, times));
    std::vector<double> out;
    for (size_t i = 0; i < times.size(); ++i)
        out.push_back(points.evaluate(times[i], 0.0, i, times.size()));
    return out;
}

}   // namespace

TEST(ExprStates, AStateHoldsUntilTheNextSample)
{
    const std::vector<double> times = {0.0, 9.9, 10.0, 15.0, 30.0, 39.0, 40.0};
    const std::vector<double> warn  = {0, 0, 1, 1, 0, 0, 0};
    const std::vector<double> calm  = {1, 1, 0, 0, 1, 1, 1};
    EXPECT_EQ(eval_states("status == \"WARN\"", times), warn);
    EXPECT_EQ(eval_states("'WARN'==status", times), warn) << "either side, either quote";
    EXPECT_EQ(eval_states("status != \"WARN\"", times), calm);
    EXPECT_EQ(eval_states("s0_y == \"WARN\"", times), warn);
    EXPECT_EQ(eval_states("$status == \"WARN\"", times), warn);
    EXPECT_EQ(eval_states("(status == \"WARN\") + (status == \"FAULT\")", times),
              (std::vector<double>{0, 0, 1, 1, 1, 1, 0}));
    EXPECT_EQ(eval_states("status == \"WARN\" ? 5 : 7", times),
              (std::vector<double>{7, 7, 5, 5, 7, 7, 7}));
}

TEST(ExprStates, AGapHasNoAnswer)
{
    for (const char* formula : {"status == \"WARN\"", "status != \"WARN\""})
        for (const double v : eval_states(formula, {-1.0, 20.0, 25.0, 29.0, 41.0}))
            EXPECT_TRUE(std::isnan(v)) << formula;
}

TEST(ExprStates, TheErrorsSayWhatToWrite)
{
    const StatesFixture f;
    const auto          errors = [&](const std::string& formula)
    {
        ExpressionEngine engine;
        const auto       result = compile_states(engine, formula);
        return result.ok ? ExpressionPoints(engine, f.series()).errors() : result.error;
    };
    EXPECT_EQ(errors("status == \"FAULTY\""), "status is never \"FAULTY\". It has OK, WARN, FAULT");
    EXPECT_EQ(errors("speed == \"OK\""), "speed holds numbers, it cannot be compared with \"OK\"");
    EXPECT_EQ(errors("status * 2"),
              "status holds states: compare it with one, as in status == \"OK\"");
    EXPECT_EQ(errors("(status == \"OK\") * status"),
              "status holds states: compare it with one, as in status == \"OK\"");
    EXPECT_NE(errors("sttus == \"OK\"").find("Unknown name 'sttus'"), std::string::npos);
    EXPECT_EQ(errors("status > \"OK\""), "States can only be compared with == and !=");
    EXPECT_NE(errors("2 == \"OK\"").find("Only a series of states"), std::string::npos);
    EXPECT_NE(errors("\"OK\" == \"OK\"").find("Only a series of states"), std::string::npos);
    EXPECT_NE(errors("\"OK\"").find("as in state == \"OK\""), std::string::npos);
    EXPECT_NE(errors("1 + \"OK\"").find("next to == or !="), std::string::npos);
    EXPECT_NE(errors("status == \"OK").find("is missing"), std::string::npos);
    // Its times and its length are numbers.
    EXPECT_EQ(errors("s0_x + s0_n"), "");

    // Where nobody says which numbers the names are.
    ExpressionEngine engine;
    EXPECT_EQ(compile_plain(engine, "status == \"OK\"").error,
              "Names in quotes are not supported here");
}

TEST(ExprStates, TheEngineTakesTheNumbersOfTheNames)
{
    ExpressionEngine engine;
    ASSERT_TRUE(compile_states(engine, "$a.mode == \"$b\" ? $a.x : 0").ok);
    ASSERT_EQ(engine.state_tests().size(), 1u);
    EXPECT_EQ(engine.state_tests()[0].variable, "$a.mode");
    EXPECT_EQ(engine.state_tests()[0].state, "$b");
    ASSERT_EQ(engine.variables(), (std::vector<std::string>{"$a.mode", "$a.x"}));
    EXPECT_FALSE(engine.read_as_number(0));
    EXPECT_TRUE(engine.read_as_number(1));
    EXPECT_EQ(ExpressionEngine::extract_variables(engine.expression()),
              (std::vector<std::string>{"$a.mode", "$a.x"}));
    EXPECT_EQ(engine.evaluate({{"$a.mode", 3.0}, {"$a.x", 5.0}}), 0.0);
    engine.set_state_value(0, 3.0);
    EXPECT_EQ(engine.evaluate({{"$a.mode", 3.0}, {"$a.x", 5.0}}), 5.0);

    // Compiled again without one.
    ASSERT_TRUE(compile_states(engine, "x == 1").ok);
    EXPECT_TRUE(engine.state_tests().empty());
}

TEST(ExprComparisons, AreGivenWithTheirSidesAsWritten)
{
    const auto listed = [](const std::string& formula)
    {
        ExpressionEngine engine;
        EXPECT_TRUE(compile_states(engine, formula).ok) << formula;
        std::string out;
        for (const NumberComparison& c : engine.comparisons())
            out += "[" + c.left + "|" + c.op + "|" + c.right + "]";
        return out;
    };
    EXPECT_EQ(listed("x > 8"), "[x|>|8]");
    EXPECT_EQ(listed(" abs( x - y )  >=  1 "), "[abs( x - y )|>|1]");
    EXPECT_EQ(listed("1<=x+y"), "[1|<|x+y]");
    EXPECT_EQ(listed("((x) != (y * 2))"), "[x|=|(y * 2)]");
    EXPECT_EQ(listed("(x > 1 && y < 2) || t == 3"), "[x|>|1][y|<|2][t|=|3]");
    EXPECT_EQ(listed("state == \"FAULT\" && x > 2"), "[x|>|2]");
    // Not of numbers, or only a part of something else.
    EXPECT_EQ(listed("(x > 1) == 0"), "");
    EXPECT_EQ(listed("x > 1 ? y > 2 : 0"), "");
    EXPECT_EQ(listed("abs(x > 1)"), "");
    EXPECT_EQ(listed("x + y"), "");
}
