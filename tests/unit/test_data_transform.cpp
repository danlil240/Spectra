#define _USE_MATH_DEFINES
#include <cmath>
#include <gtest/gtest.h>
#include <algorithm>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "math/data_transform.hpp"

using namespace spectra;

// ─── Helper ─────────────────────────────────────────────────────────────────

static std::vector<float> make_x(size_t n)
{
    std::vector<float> x(n);
    std::iota(x.begin(), x.end(), 0.0f);
    return x;
}

static std::vector<float> make_y(std::initializer_list<float> vals)
{
    return std::vector<float>(vals);
}

// ═══════════════════════════════════════════════════════════════════════════
// Identity
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformIdentity, Passthrough)
{
    auto               x = make_x(5);
    auto               y = make_y({1, 2, 3, 4, 5});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Identity);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(xo.size(), 5u);
    ASSERT_EQ(yo.size(), 5u);
    for (size_t i = 0; i < 5; ++i)
    {
        EXPECT_FLOAT_EQ(xo[i], x[i]);
        EXPECT_FLOAT_EQ(yo[i], y[i]);
    }
}

TEST(DataTransformIdentity, Empty)
{
    std::vector<float> x, y, xo, yo;
    DataTransform      t(TransformType::Identity);
    t.apply_y(x, y, xo, yo);
    EXPECT_TRUE(xo.empty());
    EXPECT_TRUE(yo.empty());
}

TEST(DataTransformIdentity, ScalarPassthrough)
{
    DataTransform t(TransformType::Identity);
    EXPECT_FLOAT_EQ(t.apply_scalar(42.0f), 42.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Log10
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformLog10, PositiveValues)
{
    auto               x = make_x(4);
    auto               y = make_y({1, 10, 100, 1000});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Log10);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 4u);
    EXPECT_NEAR(yo[0], 0.0f, 1e-6f);
    EXPECT_NEAR(yo[1], 1.0f, 1e-6f);
    EXPECT_NEAR(yo[2], 2.0f, 1e-6f);
    EXPECT_NEAR(yo[3], 3.0f, 1e-6f);
}

// S5-22: a value <= 0 is a gap (NaN) at its own x, not a dropped sample the
// line joins across.
TEST(DataTransformLog10, NonPositiveBecomesAGap)
{
    auto               x = make_x(5);
    auto               y = make_y({-1, 0, 1, 10, 100});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Log10);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 5u);
    ASSERT_EQ(xo.size(), 5u);
    EXPECT_TRUE(std::isnan(yo[0]));
    EXPECT_TRUE(std::isnan(yo[1]));
    EXPECT_NEAR(yo[2], 0.0f, 1e-6f);
    EXPECT_FLOAT_EQ(xo[2], 2.0f);   // x index of value 1
    EXPECT_NEAR(yo[4], 2.0f, 1e-6f);
}

TEST(DataTransformLog10, ScalarPositive)
{
    DataTransform t(TransformType::Log10);
    EXPECT_NEAR(t.apply_scalar(100.0f), 2.0f, 1e-6f);
}

TEST(DataTransformLog10, ScalarNonPositive)
{
    DataTransform t(TransformType::Log10);
    EXPECT_TRUE(std::isnan(t.apply_scalar(-1.0f)));
    EXPECT_TRUE(std::isnan(t.apply_scalar(0.0f)));
}

// ═══════════════════════════════════════════════════════════════════════════
// Ln
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformLn, PositiveValues)
{
    auto               x = make_x(3);
    auto               y = make_y({1.0f, static_cast<float>(M_E), static_cast<float>(M_E * M_E)});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Ln);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_NEAR(yo[0], 0.0f, 1e-5f);
    EXPECT_NEAR(yo[1], 1.0f, 1e-5f);
    EXPECT_NEAR(yo[2], 2.0f, 1e-4f);
}

TEST(DataTransformLn, NonPositiveBecomesAGap)
{
    auto               x = make_x(3);
    auto               y = make_y({-5.0f, 0.0f, 1.0f});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Ln);
    t.apply_y(x, y, xo, yo);
    ASSERT_EQ(yo.size(), 3u);
    EXPECT_TRUE(std::isnan(yo[0]));
    EXPECT_TRUE(std::isnan(yo[1]));
    EXPECT_NEAR(yo[2], 0.0f, 1e-6f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Abs
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformAbs, MixedValues)
{
    auto               x = make_x(5);
    auto               y = make_y({-3, -1, 0, 1, 3});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Abs);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 5u);
    EXPECT_FLOAT_EQ(yo[0], 3.0f);
    EXPECT_FLOAT_EQ(yo[1], 1.0f);
    EXPECT_FLOAT_EQ(yo[2], 0.0f);
    EXPECT_FLOAT_EQ(yo[3], 1.0f);
    EXPECT_FLOAT_EQ(yo[4], 3.0f);
}

TEST(DataTransformAbs, Scalar)
{
    DataTransform t(TransformType::Abs);
    EXPECT_FLOAT_EQ(t.apply_scalar(-7.0f), 7.0f);
    EXPECT_FLOAT_EQ(t.apply_scalar(7.0f), 7.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Negate
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformNegate, Basic)
{
    auto               x = make_x(3);
    auto               y = make_y({1, -2, 3});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Negate);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], -1.0f);
    EXPECT_FLOAT_EQ(yo[1], 2.0f);
    EXPECT_FLOAT_EQ(yo[2], -3.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Normalize
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformNormalize, BasicRange)
{
    auto               x = make_x(5);
    auto               y = make_y({0, 25, 50, 75, 100});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Normalize);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 5u);
    EXPECT_NEAR(yo[0], 0.0f, 1e-6f);
    EXPECT_NEAR(yo[1], 0.25f, 1e-6f);
    EXPECT_NEAR(yo[2], 0.5f, 1e-6f);
    EXPECT_NEAR(yo[3], 0.75f, 1e-6f);
    EXPECT_NEAR(yo[4], 1.0f, 1e-6f);
}

TEST(DataTransformNormalize, ConstantValue)
{
    auto               x = make_x(3);
    auto               y = make_y({5, 5, 5});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Normalize);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], 0.5f);
    EXPECT_FLOAT_EQ(yo[1], 0.5f);
    EXPECT_FLOAT_EQ(yo[2], 0.5f);
}

TEST(DataTransformNormalize, NegativeRange)
{
    auto               x = make_x(3);
    auto               y = make_y({-10, 0, 10});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Normalize);
    t.apply_y(x, y, xo, yo);

    EXPECT_NEAR(yo[0], 0.0f, 1e-6f);
    EXPECT_NEAR(yo[1], 0.5f, 1e-6f);
    EXPECT_NEAR(yo[2], 1.0f, 1e-6f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Standardize
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformStandardize, ZeroMeanUnitVariance)
{
    auto               x = make_x(4);
    auto               y = make_y({2, 4, 6, 8});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Standardize);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 4u);

    // Mean should be ~0
    double mean = 0;
    for (float v : yo)
        mean += v;
    mean /= yo.size();
    EXPECT_NEAR(mean, 0.0, 1e-5);

    // Stddev should be ~1
    double var = 0;
    for (float v : yo)
        var += (v - mean) * (v - mean);
    double stddev = std::sqrt(var / yo.size());
    EXPECT_NEAR(stddev, 1.0, 1e-5);
}

TEST(DataTransformStandardize, ConstantValue)
{
    auto               x = make_x(3);
    auto               y = make_y({7, 7, 7});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Standardize);
    t.apply_y(x, y, xo, yo);

    for (float v : yo)
        EXPECT_FLOAT_EQ(v, 0.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Derivative
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformDerivative, LinearFunction)
{
    // y = 2x → dy/dx = 2
    auto               x = make_x(5);   // 0, 1, 2, 3, 4
    auto               y = make_y({0, 2, 4, 6, 8});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Derivative);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 4u);   // n-1 points
    for (float v : yo)
    {
        EXPECT_NEAR(v, 2.0f, 1e-6f);
    }
}

TEST(DataTransformDerivative, MidpointX)
{
    auto               x = make_x(3);   // 0, 1, 2
    auto               y = make_y({0, 1, 4});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Derivative);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(xo.size(), 2u);
    EXPECT_FLOAT_EQ(xo[0], 0.5f);   // Midpoint of 0 and 1
    EXPECT_FLOAT_EQ(xo[1], 1.5f);   // Midpoint of 1 and 2
}

TEST(DataTransformDerivative, TooFewPoints)
{
    std::vector<float> x = {1.0f};
    std::vector<float> y = {5.0f};
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Derivative);
    t.apply_y(x, y, xo, yo);
    EXPECT_TRUE(xo.empty());
    EXPECT_TRUE(yo.empty());
}

TEST(DataTransformDerivative, EmptyInput)
{
    std::vector<float> x, y, xo, yo;
    DataTransform      t(TransformType::Derivative);
    t.apply_y(x, y, xo, yo);
    EXPECT_TRUE(xo.empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// CumulativeSum
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformCumulativeSum, Basic)
{
    auto               x = make_x(5);
    auto               y = make_y({1, 2, 3, 4, 5});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::CumulativeSum);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 5u);
    EXPECT_FLOAT_EQ(yo[0], 1.0f);
    EXPECT_FLOAT_EQ(yo[1], 3.0f);
    EXPECT_FLOAT_EQ(yo[2], 6.0f);
    EXPECT_FLOAT_EQ(yo[3], 10.0f);
    EXPECT_FLOAT_EQ(yo[4], 15.0f);
}

TEST(DataTransformCumulativeSum, PreservesX)
{
    auto               x = make_x(3);
    auto               y = make_y({1, 1, 1});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::CumulativeSum);
    t.apply_y(x, y, xo, yo);

    for (size_t i = 0; i < 3; ++i)
    {
        EXPECT_FLOAT_EQ(xo[i], x[i]);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Diff
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformDiff, Basic)
{
    auto               x = make_x(5);
    auto               y = make_y({1, 3, 6, 10, 15});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Diff);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 4u);
    EXPECT_FLOAT_EQ(yo[0], 2.0f);
    EXPECT_FLOAT_EQ(yo[1], 3.0f);
    EXPECT_FLOAT_EQ(yo[2], 4.0f);
    EXPECT_FLOAT_EQ(yo[3], 5.0f);
}

TEST(DataTransformDiff, UsesNextX)
{
    auto               x = make_x(3);
    auto               y = make_y({0, 1, 3});
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Diff);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(xo.size(), 2u);
    EXPECT_FLOAT_EQ(xo[0], 1.0f);
    EXPECT_FLOAT_EQ(xo[1], 2.0f);
}

TEST(DataTransformDiff, TooFewPoints)
{
    std::vector<float> x = {0.0f};
    std::vector<float> y = {5.0f};
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Diff);
    t.apply_y(x, y, xo, yo);
    EXPECT_TRUE(yo.empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// Scale
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformScale, MultiplyByFactor)
{
    auto               x = make_x(3);
    auto               y = make_y({1, 2, 3});
    std::vector<float> xo, yo;

    TransformParams p;
    p.scale_factor = 2.5f;
    DataTransform t(TransformType::Scale, p);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], 2.5f);
    EXPECT_FLOAT_EQ(yo[1], 5.0f);
    EXPECT_FLOAT_EQ(yo[2], 7.5f);
}

TEST(DataTransformScale, Scalar)
{
    TransformParams p;
    p.scale_factor = 3.0f;
    DataTransform t(TransformType::Scale, p);
    EXPECT_FLOAT_EQ(t.apply_scalar(4.0f), 12.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Offset
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformOffset, AddConstant)
{
    auto               x = make_x(3);
    auto               y = make_y({1, 2, 3});
    std::vector<float> xo, yo;

    TransformParams p;
    p.offset_value = 10.0f;
    DataTransform t(TransformType::Offset, p);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], 11.0f);
    EXPECT_FLOAT_EQ(yo[1], 12.0f);
    EXPECT_FLOAT_EQ(yo[2], 13.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Clamp
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformClamp, ClampsToRange)
{
    auto               x = make_x(5);
    auto               y = make_y({-10, -1, 0.5f, 1, 10});
    std::vector<float> xo, yo;

    TransformParams p;
    p.clamp_min = -1.0f;
    p.clamp_max = 1.0f;
    DataTransform t(TransformType::Clamp, p);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 5u);
    EXPECT_FLOAT_EQ(yo[0], -1.0f);
    EXPECT_FLOAT_EQ(yo[1], -1.0f);
    EXPECT_FLOAT_EQ(yo[2], 0.5f);
    EXPECT_FLOAT_EQ(yo[3], 1.0f);
    EXPECT_FLOAT_EQ(yo[4], 1.0f);
}

TEST(DataTransformClamp, Scalar)
{
    TransformParams p;
    p.clamp_min = 0.0f;
    p.clamp_max = 1.0f;
    DataTransform t(TransformType::Clamp, p);
    EXPECT_FLOAT_EQ(t.apply_scalar(-5.0f), 0.0f);
    EXPECT_FLOAT_EQ(t.apply_scalar(0.5f), 0.5f);
    EXPECT_FLOAT_EQ(t.apply_scalar(5.0f), 1.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Custom transforms
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformCustom, PerElement)
{
    DataTransform t("square", [](float v) { return v * v; });

    auto               x = make_x(4);
    auto               y = make_y({1, 2, 3, 4});
    std::vector<float> xo, yo;
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 4u);
    EXPECT_FLOAT_EQ(yo[0], 1.0f);
    EXPECT_FLOAT_EQ(yo[1], 4.0f);
    EXPECT_FLOAT_EQ(yo[2], 9.0f);
    EXPECT_FLOAT_EQ(yo[3], 16.0f);
}

TEST(DataTransformCustom, XYFunction)
{
    // Custom transform that reverses the data
    DataTransform t("reverse",
                    DataTransform::CustomXYFunc(
                        [](std::span<const float> x_in,
                           std::span<const float> y_in,
                           std::vector<float>&    x_out,
                           std::vector<float>&    y_out)
                        {
                            size_t n = std::min(x_in.size(), y_in.size());
                            x_out.resize(n);
                            y_out.resize(n);
                            for (size_t i = 0; i < n; ++i)
                            {
                                x_out[i] = x_in[n - 1 - i];
                                y_out[i] = y_in[n - 1 - i];
                            }
                        }));

    auto               x = make_x(3);
    auto               y = make_y({10, 20, 30});
    std::vector<float> xo, yo;
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], 30.0f);
    EXPECT_FLOAT_EQ(yo[1], 20.0f);
    EXPECT_FLOAT_EQ(yo[2], 10.0f);
}

TEST(DataTransformCustom, ScalarPerElement)
{
    DataTransform t("double", [](float v) { return v * 2.0f; });
    EXPECT_FLOAT_EQ(t.apply_scalar(5.0f), 10.0f);
    EXPECT_TRUE(t.is_elementwise());
}

TEST(DataTransformCustom, ScalarXYReturnsNaN)
{
    DataTransform t("xy_func",
                    DataTransform::CustomXYFunc([](std::span<const float>,
                                                   std::span<const float>,
                                                   std::vector<float>&,
                                                   std::vector<float>&) {}));
    EXPECT_TRUE(std::isnan(t.apply_scalar(5.0f)));
    EXPECT_FALSE(t.is_elementwise());
}

// ═══════════════════════════════════════════════════════════════════════════
// Metadata
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformMetadata, IsElementwise)
{
    EXPECT_TRUE(DataTransform(TransformType::Identity).is_elementwise());
    EXPECT_TRUE(DataTransform(TransformType::Log10).is_elementwise());
    EXPECT_TRUE(DataTransform(TransformType::Abs).is_elementwise());
    EXPECT_TRUE(DataTransform(TransformType::Scale).is_elementwise());
    EXPECT_FALSE(DataTransform(TransformType::Normalize).is_elementwise());
    EXPECT_FALSE(DataTransform(TransformType::Derivative).is_elementwise());
    EXPECT_FALSE(DataTransform(TransformType::CumulativeSum).is_elementwise());
}

TEST(DataTransformMetadata, ChangesLength)
{
    EXPECT_FALSE(DataTransform(TransformType::Identity).changes_length());
    EXPECT_FALSE(DataTransform(TransformType::Abs).changes_length());
    EXPECT_TRUE(DataTransform(TransformType::Derivative).changes_length());
    EXPECT_TRUE(DataTransform(TransformType::Diff).changes_length());
    EXPECT_FALSE(DataTransform(TransformType::Log10).changes_length());   // gaps, not drops
}

TEST(DataTransformMetadata, Description)
{
    EXPECT_EQ(DataTransform(TransformType::Identity).description(), "Identity (no change)");
    EXPECT_EQ(DataTransform(TransformType::Log10).description(), "Log10(y)");
    EXPECT_EQ(DataTransform(TransformType::Derivative).description(), "dy/dx");

    TransformParams p;
    p.scale_factor = 2.5f;
    EXPECT_NE(DataTransform(TransformType::Scale, p).description().find("2.5"), std::string::npos);
}

TEST(DataTransformMetadata, TypeName)
{
    EXPECT_STREQ(transform_type_name(TransformType::Identity), "Identity");
    EXPECT_STREQ(transform_type_name(TransformType::Log10), "Log10");
    EXPECT_STREQ(transform_type_name(TransformType::Derivative), "Derivative");
    EXPECT_STREQ(transform_type_name(TransformType::Custom), "Custom");
}

// ═══════════════════════════════════════════════════════════════════════════
// TransformPipeline
// ═══════════════════════════════════════════════════════════════════════════

TEST(TransformPipeline, EmptyIsIdentity)
{
    TransformPipeline pipe;
    EXPECT_TRUE(pipe.is_identity());
    EXPECT_EQ(pipe.step_count(), 0u);
}

TEST(TransformPipeline, SingleStep)
{
    TransformPipeline pipe("test");
    pipe.push_back(DataTransform(TransformType::Negate));

    auto               x = make_x(3);
    auto               y = make_y({1, 2, 3});
    std::vector<float> xo, yo;
    pipe.apply(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], -1.0f);
    EXPECT_FLOAT_EQ(yo[1], -2.0f);
    EXPECT_FLOAT_EQ(yo[2], -3.0f);
}

TEST(TransformPipeline, ChainedSteps)
{
    TransformPipeline pipe;
    TransformParams   p;
    p.scale_factor = 2.0f;
    pipe.push_back(DataTransform(TransformType::Scale, p));
    pipe.push_back(DataTransform(TransformType::Negate));

    auto               x = make_x(3);
    auto               y = make_y({1, 2, 3});
    std::vector<float> xo, yo;
    pipe.apply(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], -2.0f);   // 1*2 = 2, then -2
    EXPECT_FLOAT_EQ(yo[1], -4.0f);
    EXPECT_FLOAT_EQ(yo[2], -6.0f);
}

TEST(TransformPipeline, DisabledStep)
{
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Negate));
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.set_enabled(0, false);   // Disable negate

    auto               x = make_x(3);
    auto               y = make_y({-1, -2, -3});
    std::vector<float> xo, yo;
    pipe.apply(x, y, xo, yo);

    // Only Abs applied (negate disabled)
    ASSERT_EQ(yo.size(), 3u);
    EXPECT_FLOAT_EQ(yo[0], 1.0f);
    EXPECT_FLOAT_EQ(yo[1], 2.0f);
    EXPECT_FLOAT_EQ(yo[2], 3.0f);
}

TEST(TransformPipeline, AllDisabledIsIdentity)
{
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Negate));
    pipe.set_enabled(0, false);

    EXPECT_TRUE(pipe.is_identity());
}

TEST(TransformPipeline, InsertAndRemove)
{
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.insert(0, DataTransform(TransformType::Negate));

    EXPECT_EQ(pipe.step_count(), 2u);
    EXPECT_EQ(pipe.step(0).type(), TransformType::Negate);
    EXPECT_EQ(pipe.step(1).type(), TransformType::Abs);

    pipe.remove(0);
    EXPECT_EQ(pipe.step_count(), 1u);
    EXPECT_EQ(pipe.step(0).type(), TransformType::Abs);
}

TEST(TransformPipeline, MoveStep)
{
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.push_back(DataTransform(TransformType::Negate));
    pipe.push_back(DataTransform(TransformType::Log10));

    pipe.move_step(2, 0);   // Move Log10 to front
    EXPECT_EQ(pipe.step(0).type(), TransformType::Log10);
    EXPECT_EQ(pipe.step(1).type(), TransformType::Abs);
    EXPECT_EQ(pipe.step(2).type(), TransformType::Negate);
}

TEST(TransformPipeline, Clear)
{
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.push_back(DataTransform(TransformType::Negate));
    pipe.clear();
    EXPECT_EQ(pipe.step_count(), 0u);
    EXPECT_TRUE(pipe.is_identity());
}

TEST(TransformPipeline, Description)
{
    TransformPipeline pipe("my_pipe");
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.push_back(DataTransform(TransformType::Negate));

    auto desc = pipe.description();
    EXPECT_NE(desc.find("|y|"), std::string::npos);
    EXPECT_NE(desc.find("-y"), std::string::npos);
    EXPECT_NE(desc.find("→"), std::string::npos);
}

TEST(TransformPipeline, LengthChangingChain)
{
    // Derivative reduces length by 1, then Diff reduces by 1 more
    TransformPipeline pipe;
    pipe.push_back(DataTransform(TransformType::Derivative));
    pipe.push_back(DataTransform(TransformType::Diff));

    auto               x = make_x(5);
    auto               y = make_y({0, 1, 4, 9, 16});   // y = x^2
    std::vector<float> xo, yo;
    pipe.apply(x, y, xo, yo);

    // Derivative: 4 points, Diff: 3 points
    EXPECT_EQ(yo.size(), 3u);
}

// ═══════════════════════════════════════════════════════════════════════════
// TransformRegistry
// ═══════════════════════════════════════════════════════════════════════════

TEST(TransformRegistryTest, Singleton)
{
    auto& r1 = TransformRegistry::instance();
    auto& r2 = TransformRegistry::instance();
    EXPECT_EQ(&r1, &r2);
}

TEST(TransformRegistryTest, BuiltinTransformsAvailable)
{
    auto names = TransformRegistry::instance().available_transforms();
    EXPECT_GE(names.size(), 13u);   // At least 13 built-in types

    // Check some expected names
    bool has_identity = false, has_log10 = false, has_derivative = false;
    for (const auto& n : names)
    {
        if (n == "Identity")
            has_identity = true;
        if (n == "Log10")
            has_log10 = true;
        if (n == "Derivative")
            has_derivative = true;
    }
    EXPECT_TRUE(has_identity);
    EXPECT_TRUE(has_log10);
    EXPECT_TRUE(has_derivative);
}

TEST(TransformRegistryTest, BuiltinCustomTransforms)
{
    auto&         reg = TransformRegistry::instance();
    DataTransform t;
    EXPECT_TRUE(reg.get_transform("square", t));
    EXPECT_FLOAT_EQ(t.apply_scalar(3.0f), 9.0f);

    EXPECT_TRUE(reg.get_transform("sqrt", t));
    EXPECT_NEAR(t.apply_scalar(9.0f), 3.0f, 1e-6f);

    EXPECT_TRUE(reg.get_transform("reciprocal", t));
    EXPECT_FLOAT_EQ(t.apply_scalar(4.0f), 0.25f);
}

TEST(TransformRegistryTest, RegisterCustom)
{
    TransformRegistry reg;
    reg.register_transform("cube", [](float v) { return v * v * v; }, "y³");

    DataTransform t;
    EXPECT_TRUE(reg.get_transform("cube", t));
    EXPECT_FLOAT_EQ(t.apply_scalar(2.0f), 8.0f);
}

TEST(TransformRegistryTest, GetNonexistent)
{
    TransformRegistry reg;
    DataTransform     t;
    EXPECT_FALSE(reg.get_transform("nonexistent_xyzzy", t));
}

TEST(TransformRegistryTest, SaveLoadPipeline)
{
    TransformRegistry reg;

    TransformPipeline pipe("test_pipe");
    pipe.push_back(DataTransform(TransformType::Abs));
    pipe.push_back(DataTransform(TransformType::Negate));

    reg.save_pipeline("my_preset", pipe);

    TransformPipeline loaded;
    EXPECT_TRUE(reg.load_pipeline("my_preset", loaded));
    EXPECT_EQ(loaded.step_count(), 2u);
    EXPECT_EQ(loaded.step(0).type(), TransformType::Abs);
    EXPECT_EQ(loaded.step(1).type(), TransformType::Negate);
}

TEST(TransformRegistryTest, SavedPipelineNames)
{
    TransformRegistry reg;
    reg.save_pipeline("beta", TransformPipeline("b"));
    reg.save_pipeline("alpha", TransformPipeline("a"));

    auto names = reg.saved_pipelines();
    ASSERT_EQ(names.size(), 2u);
    EXPECT_EQ(names[0], "alpha");
    EXPECT_EQ(names[1], "beta");
}

TEST(TransformRegistryTest, RemovePipeline)
{
    TransformRegistry reg;
    reg.save_pipeline("test", TransformPipeline());
    EXPECT_TRUE(reg.remove_pipeline("test"));
    EXPECT_FALSE(reg.remove_pipeline("test"));
}

TEST(TransformRegistryTest, CreateFactory)
{
    auto t = TransformRegistry::create(TransformType::Abs);
    EXPECT_EQ(t.type(), TransformType::Abs);
    EXPECT_FLOAT_EQ(t.apply_scalar(-5.0f), 5.0f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Free functions
// ═══════════════════════════════════════════════════════════════════════════

TEST(TransformFreeFunc, TransformY)
{
    std::vector<float> y      = {1, 2, 3, 4};
    auto               result = transform_y(y, TransformType::Negate);

    ASSERT_EQ(result.size(), 4u);
    EXPECT_FLOAT_EQ(result[0], -1.0f);
    EXPECT_FLOAT_EQ(result[3], -4.0f);
}

TEST(TransformFreeFunc, TransformXY)
{
    std::vector<float> x = {0, 1, 2, 3};
    std::vector<float> y = {1, 10, 100, 1000};
    std::vector<float> xo, yo;

    transform_xy(x, y, xo, yo, TransformType::Log10);

    ASSERT_EQ(yo.size(), 4u);
    EXPECT_NEAR(yo[0], 0.0f, 1e-6f);
    EXPECT_NEAR(yo[3], 3.0f, 1e-6f);
}

// ═══════════════════════════════════════════════════════════════════════════
// Edge cases
// ═══════════════════════════════════════════════════════════════════════════

TEST(DataTransformEdge, MismatchedLengths)
{
    std::vector<float> x = {0, 1, 2, 3, 4};
    std::vector<float> y = {1, 2, 3};   // Shorter than x
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Identity);
    t.apply_y(x, y, xo, yo);

    EXPECT_EQ(xo.size(), 3u);   // Uses min(x.size, y.size)
    EXPECT_EQ(yo.size(), 3u);
}

TEST(DataTransformEdge, SinglePoint)
{
    std::vector<float> x = {1.0f};
    std::vector<float> y = {5.0f};
    std::vector<float> xo, yo;

    DataTransform t(TransformType::Normalize);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), 1u);
    EXPECT_FLOAT_EQ(yo[0], 0.5f);   // Constant → 0.5
}

// Two samples with one x have no slope between them: the slope goes from the
// first of them to the next x, as deriv() in a formula, and no 0 is made up.
TEST(DataTransformEdge, DerivativeOverARepeatedX)
{
    std::vector<double> x = {0.0, 1.0, 1.0, 2.0, 3.0};
    std::vector<double> y = {0.0, 1.0, 2.0, 3.0, 4.0};
    std::vector<double> xo, yo;
    DataTransform       t(TransformType::Derivative);
    t.apply_y(std::span<const double>(x), std::span<const double>(y), xo, yo);
    EXPECT_EQ(xo, (std::vector<double>{0.5, 1.5, 2.5}));
    EXPECT_EQ(yo, (std::vector<double>{1.0, 2.0, 1.0}));

    // The first of the two may have no value.
    y[1] = std::numeric_limits<double>::quiet_NaN();
    t.apply_y(std::span<const double>(x), std::span<const double>(y), xo, yo);
    ASSERT_EQ(yo.size(), 3u);
    EXPECT_DOUBLE_EQ(yo[1], 1.0);

    x = {1.0, 1.0};   // no other x
    y = {0.0, 5.0};
    t.apply_y(std::span<const double>(x), std::span<const double>(y), xo, yo);
    EXPECT_TRUE(xo.empty());
    EXPECT_TRUE(yo.empty());
}

TEST(DataTransformEdge, LargeDataset)
{
    const size_t       N = 100000;
    std::vector<float> x(N), y(N);
    for (size_t i = 0; i < N; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = std::sin(static_cast<float>(i) * 0.01f);
    }

    std::vector<float> xo, yo;
    DataTransform      t(TransformType::Normalize);
    t.apply_y(x, y, xo, yo);

    ASSERT_EQ(yo.size(), N);
    // Normalized values should be in [0, 1]
    for (float v : yo)
    {
        EXPECT_GE(v, 0.0f);
        EXPECT_LE(v, 1.0f);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Plugin-owned transforms: retained copies follow disable / unload
// ═══════════════════════════════════════════════════════════════════════════

namespace
{

char g_owner_token = 'p';   // stands in for a plugin module token

struct OwnedTransformFixture : ::testing::Test
{
    TransformRegistry  reg;
    int                calls = 0;
    std::vector<float> x{0.0f, 1.0f, 2.0f};
    std::vector<float> y{1.0f, 3.0f, 8.0f};

    void register_owned(const std::string& name = "PluginHalf")
    {
        reg.register_transform(
            name,
            [this](float v)
            {
                ++calls;
                return v * 0.5f;
            },
            "y / 2",
            &g_owner_token);
    }

    std::vector<float> run(const DataTransform& t)
    {
        std::vector<float> xo, yo;
        t.apply_y(x, y, xo, yo);
        EXPECT_EQ(xo, x);
        return yo;
    }

    std::vector<float> run(const TransformPipeline& p)
    {
        std::vector<float> xo, yo;
        p.apply(x, y, xo, yo);
        EXPECT_EQ(xo, x);
        return yo;
    }
};

const std::vector<float> kHalf{0.5f, 1.5f, 4.0f};

}   // namespace

TEST_F(OwnedTransformFixture, DisableReachesRetainedCopiesAndSavedPipelines)
{
    register_owned();
    DataTransform retained;
    ASSERT_TRUE(reg.get_transform("PluginHalf", retained));
    TransformPipeline pipeline;
    pipeline.push_back(retained);
    reg.save_pipeline("preset", pipeline);
    EXPECT_EQ(run(retained), kHalf);
    EXPECT_EQ(run(pipeline), kHalf);

    reg.set_owner_enabled(&g_owner_token, false);
    calls = 0;

    // Direct lookup and saved-pipeline load both report it unavailable.
    DataTransform lookup;
    EXPECT_FALSE(reg.get_transform("PluginHalf", lookup));
    TransformPipeline loaded;
    EXPECT_FALSE(reg.load_pipeline("preset", loaded));
    EXPECT_EQ(loaded.step_count(), 0u);   // untouched on failure

    // Retained copies pass through unchanged without calling the callback.
    EXPECT_FALSE(retained.is_available());
    EXPECT_FALSE(pipeline.is_available());
    EXPECT_TRUE(pipeline.is_identity());
    EXPECT_EQ(run(retained), y);
    EXPECT_EQ(run(pipeline), y);
    EXPECT_FLOAT_EQ(retained.apply_scalar(8.0f), 8.0f);
    EXPECT_NE(retained.description().find("unavailable"), std::string::npos);
    EXPECT_EQ(calls, 0);

    // Re-enabling restores every copy.
    reg.set_owner_enabled(&g_owner_token, true);
    EXPECT_TRUE(retained.is_available());
    EXPECT_TRUE(pipeline.is_available());
    EXPECT_EQ(run(retained), kHalf);
    EXPECT_EQ(run(pipeline), kHalf);
    ASSERT_TRUE(reg.load_pipeline("preset", loaded));
    EXPECT_EQ(run(loaded), kHalf);
    EXPECT_GT(calls, 0);
}

TEST_F(OwnedTransformFixture, UnloadRevokesRetainedCopiesAndReloadRebindsSaved)
{
    register_owned();
    DataTransform retained;
    ASSERT_TRUE(reg.get_transform("PluginHalf", retained));
    TransformPipeline pipeline;
    pipeline.push_back(DataTransform(TransformType::Scale, TransformParams{2.0f}));
    pipeline.push_back(retained);
    reg.save_pipeline("preset", pipeline);
    TransformPipeline loaded_before;
    ASSERT_TRUE(reg.load_pipeline("preset", loaded_before));

    EXPECT_EQ(reg.unregister_owner(&g_owner_token), 1u);
    calls = 0;

    // Every copy (lookup result, pipeline, saved and loaded pipelines) drops
    // the callback: identity, never entered.
    EXPECT_FALSE(retained.is_available());
    EXPECT_EQ(run(retained), y);
    EXPECT_EQ(run(pipeline), (std::vector<float>{2.0f, 6.0f, 16.0f}));
    EXPECT_EQ(run(loaded_before), (std::vector<float>{2.0f, 6.0f, 16.0f}));
    TransformPipeline loaded;
    EXPECT_FALSE(reg.load_pipeline("preset", loaded));
    EXPECT_EQ(calls, 0);

    // The preset survives; a reload of the plugin registers the name again
    // and the saved pipeline binds to the new registration.
    register_owned();
    EXPECT_FALSE(retained.is_available());   // old copies stay revoked
    EXPECT_EQ(run(retained), y);
    EXPECT_EQ(calls, 0);
    ASSERT_TRUE(reg.load_pipeline("preset", loaded));
    EXPECT_TRUE(loaded.is_available());
    EXPECT_EQ(run(loaded), (std::vector<float>{1.0f, 3.0f, 8.0f}));
    EXPECT_GT(calls, 0);

    // A re-disabled reload makes the saved pipeline unavailable again.
    reg.set_owner_enabled(&g_owner_token, false);
    TransformPipeline again;
    EXPECT_FALSE(reg.load_pipeline("preset", again));
}

TEST_F(OwnedTransformFixture, DisabledStepOfSavedPipelineDoesNotBlockLoad)
{
    register_owned();
    DataTransform t;
    ASSERT_TRUE(reg.get_transform("PluginHalf", t));
    TransformPipeline pipeline;
    pipeline.push_back(t);
    pipeline.set_enabled(0, false);
    reg.save_pipeline("preset", pipeline);
    reg.unregister_owner(&g_owner_token);

    TransformPipeline loaded;
    ASSERT_TRUE(reg.load_pipeline("preset", loaded));
    EXPECT_EQ(run(loaded), y);
    EXPECT_EQ(calls, 0);
}

TEST_F(OwnedTransformFixture, UnregisterOrReplaceOwnedRevokesCopies)
{
    register_owned();
    DataTransform first;
    ASSERT_TRUE(reg.get_transform("PluginHalf", first));
    register_owned();   // replaced by a new registration of the same name
    EXPECT_FALSE(first.is_available());

    DataTransform second;
    ASSERT_TRUE(reg.get_transform("PluginHalf", second));
    EXPECT_TRUE(reg.unregister_transform("PluginHalf"));
    EXPECT_FALSE(second.is_available());
    calls = 0;
    EXPECT_EQ(run(first), y);
    EXPECT_EQ(run(second), y);
    EXPECT_EQ(calls, 0);
}

TEST(DataTransformOwnership, HostTransformsKeepWorkingInCopies)
{
    TransformRegistry reg;
    reg.register_transform("HostDouble", [](float v) { return v * 2.0f; });
    DataTransform t;
    ASSERT_TRUE(reg.get_transform("HostDouble", t));
    EXPECT_TRUE(reg.unregister_transform("HostDouble"));
    EXPECT_TRUE(t.is_available());
    EXPECT_FLOAT_EQ(t.apply_scalar(3.0f), 6.0f);

    // Copies made directly from a callable are host transforms too.
    DataTransform direct("Direct", [](float v) { return v + 1.0f; });
    DataTransform copy = direct;
    EXPECT_TRUE(copy.is_available());
    EXPECT_TRUE(copy.is_elementwise());
    EXPECT_FLOAT_EQ(copy.apply_scalar(1.0f), 2.0f);
}

TEST_F(OwnedTransformFixture, RevokedXYTransformKeepsShapeQueries)
{
    reg.register_xy_transform(
        "PluginDrop",
        [this](std::span<const float> xi,
               std::span<const float> yi,
               std::vector<float>&    xo,
               std::vector<float>&    yo)
        {
            ++calls;
            xo.assign(xi.begin() + 1, xi.end());
            yo.assign(yi.begin() + 1, yi.end());
        },
        "drop first",
        &g_owner_token);
    DataTransform t;
    ASSERT_TRUE(reg.get_transform("PluginDrop", t));
    EXPECT_TRUE(t.changes_length());
    std::vector<float> xo, yo;
    t.apply_y(x, y, xo, yo);
    EXPECT_EQ(yo.size(), 2u);

    reg.unregister_owner(&g_owner_token);
    calls = 0;
    EXPECT_TRUE(t.changes_length());
    EXPECT_FALSE(t.is_elementwise());
    EXPECT_EQ(run(t), y);
    EXPECT_EQ(calls, 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// Welch PSD / spectrogram
// ═══════════════════════════════════════════════════════════════════════════

namespace
{

struct Sampled
{
    std::vector<double> t;
    std::vector<float>  y;
};

template <class Fn>
Sampled sample_signal(double fs, size_t n, Fn&& fn, double t0 = 1000.0)
{
    Sampled s;
    s.t.resize(n);
    s.y.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        s.t[i] = t0 + static_cast<double>(i) / fs;
        s.y[i] = static_cast<float>(fn(static_cast<double>(i) / fs));
    }
    return s;
}

double integrated_power(const PsdResult& r)
{
    double sum = 0.0;
    for (size_t k = 0; k < r.psd.size(); ++k)
        sum += r.psd[k];
    return sum * r.sample_rate_hz / static_cast<double>(r.nfft);
}

size_t argmax(const std::vector<double>& v)
{
    return static_cast<size_t>(std::max_element(v.begin(), v.end()) - v.begin());
}

}   // namespace

TEST(WelchPsd, SineHasPeakAtItsFrequencyAndParsevalPower)
{
    constexpr double fs = 200.0;
    constexpr double f0 = 13.3;   // not on a bin
    constexpr double A  = 2.0;
    const auto       s =
        sample_signal(fs, 8192, [&](double x) { return A * std::sin(2.0 * M_PI * f0 * x); });

    const PsdResult r = welch_psd(s.t, s.y, 256, 0.5);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(r.sample_rate_hz, fs, 1e-6);
    EXPECT_EQ(r.nfft, 256u);
    EXPECT_EQ(r.frequency_hz.size(), 129u);
    EXPECT_NEAR(r.frequency_hz.back(), fs / 2.0, 1e-9);

    const double df = fs / static_cast<double>(r.nfft);
    EXPECT_NEAR(r.frequency_hz[argmax(r.psd)], f0, df);
    // Variance of A sin = A^2 / 2.
    EXPECT_NEAR(integrated_power(r), A * A / 2.0, 0.03 * A * A / 2.0);
}

TEST(WelchPsd, WhiteNoiseGivesFlatKnownLevel)
{
    constexpr double                 fs    = 100.0;
    constexpr double                 sigma = 2.0;
    std::mt19937                     rng(12345);
    std::normal_distribution<double> dist(0.0, sigma);
    const auto s = sample_signal(fs, 1 << 16, [&](double) { return dist(rng); });

    const PsdResult r = welch_psd(s.t, s.y, 256, 0.5);
    ASSERT_TRUE(r.ok()) << r.error;
    // One-sided level 2 sigma^2 / fs, away from DC and Nyquist.
    const double expected = 2.0 * sigma * sigma / fs;
    double       mean     = 0.0;
    size_t       n        = 0;
    for (size_t k = 4; k + 4 < r.psd.size(); ++k, ++n)
        mean += r.psd[k];
    mean /= static_cast<double>(n);
    EXPECT_NEAR(mean, expected, 0.05 * expected);
    EXPECT_NEAR(integrated_power(r), sigma * sigma, 0.05 * sigma * sigma);
}

TEST(WelchPsd, ResolvesTwoTones)
{
    constexpr double fs = 200.0;
    const auto       s  = sample_signal(
        fs,
        16384,
        [](double x)
        { return std::sin(2.0 * M_PI * 20.0 * x) + 0.5 * std::sin(2.0 * M_PI * 35.0 * x); });

    const PsdResult r = welch_psd(s.t, s.y, 512, 0.5);
    ASSERT_TRUE(r.ok()) << r.error;
    const double df = fs / static_cast<double>(r.nfft);
    auto         at = [&](double f) { return r.psd[static_cast<size_t>(std::lround(f / df))]; };
    EXPECT_GT(at(20.0), 100.0 * at(27.5));
    EXPECT_GT(at(35.0), 100.0 * at(27.5));
    EXPECT_GT(at(20.0), at(35.0));   // amplitude ratio 2 -> power ratio 4
    EXPECT_NEAR(at(20.0) / at(35.0), 4.0, 1.5);
}

TEST(WelchPsd, NonPowerOfTwoSegmentIsZeroPaddedAndKeepsPower)
{
    constexpr double fs = 100.0;
    const auto       s =
        sample_signal(fs, 6000, [](double x) { return 3.0 * std::sin(2.0 * M_PI * 7.0 * x); });

    const PsdResult r = welch_psd(s.t, s.y, 200, 0.5, SpectralWindow::Hamming);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.nperseg, 200u);
    EXPECT_EQ(r.nfft, 256u);
    EXPECT_EQ(r.psd.size(), 129u);
    EXPECT_NEAR(integrated_power(r), 4.5, 0.15);
}

TEST(WelchPsd, SampleRateIsTheMedianStep)
{
    // 250 Hz with a few dropouts: the mean dt would be off, the median is not.
    Sampled s = sample_signal(250.0, 2048, [](double x) { return std::sin(x); });
    for (size_t i = 1000; i < s.t.size(); i += 100)
        for (size_t j = i; j < s.t.size(); ++j)
            s.t[j] += 0.05;
    const PsdResult r = welch_psd(s.t, s.y, 128);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(r.sample_rate_hz, 250.0, 1e-6);
    EXPECT_FALSE(r.sampling.uneven);
    EXPECT_EQ(r.sampling.pauses, 11u);
}

namespace
{

// The frequency of the highest value, DC left out.
double peak_hz(const std::vector<double>& hz, const std::vector<double>& power)
{
    size_t best = 1;
    for (size_t k = 2; k < power.size(); ++k)
        if (power[k] > power[best])
            best = k;
    return hz[best];
}

double fft_peak_hz(const Sampled& s)
{
    const std::vector<double> y(s.y.begin(), s.y.end());
    std::vector<double>       hz, magnitude;
    DataTransform(TransformType::FFT)
        .apply_y(std::span<const double>(s.t), std::span<const double>(y), hz, magnitude);
    return peak_hz(hz, magnitude);
}

// Keeps the samples `keep(i)` is true for.
template <class Keep>
Sampled some_of(const Sampled& s, Keep keep)
{
    Sampled out;
    for (size_t i = 0; i < s.t.size(); ++i)
    {
        if (!keep(i))
            continue;
        out.t.push_back(s.t[i]);
        out.y.push_back(s.y[i]);
    }
    return out;
}

}   // namespace

// Loggers write times in whole milliseconds: 400 Hz has steps of 2 and 3 ms.
TEST(SpectralSampling, TimesInWholeMillisecondsKeepTheFrequency)
{
    for (const double fs : {60.0, 75.0, 120.0, 240.0, 300.0, 400.0, 800.0, 3000.0})
    {
        SCOPED_TRACE(fs);
        const double f0 = fs / 8.0 + 0.37;
        Sampled      s  = sample_signal(fs,
                                  static_cast<size_t>(fs * 60.0),
                                  [&](double x) { return std::sin(2.0 * M_PI * f0 * x); });
        for (double& t : s.t)
            t = std::round(t * 1000.0) / 1000.0;

        const PsdResult psd = welch_psd(s.t, s.y, 1024);
        ASSERT_TRUE(psd.ok()) << psd.error;
        EXPECT_NEAR(psd.sample_rate_hz, fs, fs * 1e-4);
        EXPECT_NEAR(peak_hz(psd.frequency_hz, psd.psd), f0, fs / 1024.0);

        const SpectrogramResult g = spectrogram(s.t, s.y, 1024);
        ASSERT_TRUE(g.ok()) << g.error;
        EXPECT_NEAR(g.frequency_hz.front(), fs / 2.0, fs * 1e-4);

        EXPECT_NEAR(fft_peak_hz(s), f0, 0.05);
    }
}

// A log that lost every tenth sample or so: the rest are where their times say.
TEST(SpectralSampling, MissingSamplesKeepTheFrequency)
{
    const auto whole =
        sample_signal(200.0, 12000, [](double x) { return std::sin(2.0 * M_PI * 13.8 * x); });
    std::mt19937 rng(7);
    const auto   s = some_of(whole, [&](size_t) { return rng() % 10 != 0; });

    const PsdResult r = welch_psd(s.t, s.y, 1024);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(r.sample_rate_hz, 200.0, 0.01);
    EXPECT_NEAR(peak_hz(r.frequency_hz, r.psd), 13.8, 0.2);
    EXPECT_NEAR(integrated_power(r), 0.5, 0.05);
    EXPECT_NEAR(fft_peak_hz(s), 13.8, 0.05);
}

// Steps of any length between half and one and a half of the usual one.
TEST(SpectralSampling, UnevenStepsKeepTheFrequency)
{
    std::mt19937                           rng(11);
    std::uniform_real_distribution<double> step(0.0025, 0.0075);
    Sampled                                s;
    double                                 t = 5.0;
    for (int i = 0; i < 12000; ++i, t += step(rng))
    {
        s.t.push_back(t);
        s.y.push_back(static_cast<float>(std::sin(2.0 * M_PI * 13.8 * t)));
    }
    const PsdResult r = welch_psd(s.t, s.y, 1024);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(peak_hz(r.frequency_hz, r.psd), 13.8, 0.2);
    EXPECT_NEAR(fft_peak_hz(s), 13.8, 0.05);
}

// Hundreds of short pauses, as in a log on a slow card: 20 samples, then 10
// that are missing.
TEST(SpectralSampling, ManyShortPausesKeepTheFrequency)
{
    const auto whole =
        sample_signal(170.0, 6000, [](double x) { return std::sin(2.0 * M_PI * 33.0 * x); });
    const auto s = some_of(whole, [](size_t i) { return i % 30 < 20; });

    const PsdResult r = welch_psd(s.t, s.y, 512);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(r.sample_rate_hz, 170.0, 0.01);
    EXPECT_NEAR(peak_hz(r.frequency_hz, r.psd), 33.0, 0.34);
    EXPECT_EQ(r.sampling.pauses, 199u);
}

// A flight log: 34 s at 222 Hz with nine pauses of 18 to 202 ms.  Each has one
// sample without a value in the middle, as the line drawn from it.
TEST(SpectralSampling, AShortPauseDoesNotCostAWholeSegment)
{
    std::mt19937                     rng(3);
    std::normal_distribution<double> noise(0.0, 0.3);
    const auto                       whole =
        sample_signal(222.0,
                      7548,
                      [&](double x) { return std::sin(2.0 * M_PI * 38.0 * x) + noise(rng); });
    Sampled s;
    for (size_t i = 0; i < whole.t.size(); ++i)
    {
        const size_t pause = i / 800;   // number of the pause this sample may be in
        const size_t in    = i % 800;
        const size_t steps = 4 + 5 * pause;
        if (pause >= 1 && in < steps)
        {
            if (in == steps / 2)
            {
                s.t.push_back(whole.t[i]);
                s.y.push_back(std::numeric_limits<float>::quiet_NaN());
            }
            continue;
        }
        s.t.push_back(whole.t[i]);
        s.y.push_back(whole.y[i]);
    }

    const PsdResult r = welch_psd(s.t, s.y, 1024);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.segments, 13u) << "as without the pauses";
    EXPECT_EQ(r.sampling.pauses, 9u);
    EXPECT_NEAR(r.sampling.total_s, 34.0, 0.01);
    EXPECT_GT(r.sampling.used_s, 32.0);
    EXPECT_NEAR(peak_hz(r.frequency_hz, r.psd), 38.0, 0.22);
    const PsdResult all = welch_psd(whole.t, whole.y, 1024);
    EXPECT_NEAR(integrated_power(r), integrated_power(all), 0.05 * integrated_power(all));
}

// After a longer pause the segments start anew: nothing joins the data before
// it with the data after it.
TEST(SpectralSampling, SegmentsStartAnewAfterALongPause)
{
    Sampled s =
        sample_signal(100.0, 3000, [](double x) { return std::sin(2.0 * M_PI * 20.0 * x); });
    for (size_t i = 1700; i < s.t.size(); ++i)
        s.t[i] += 30.003;
    const PsdResult r = welch_psd(s.t, s.y, 256);
    ASSERT_TRUE(r.ok()) << r.error;
    // 1700 samples: 12 at 128 apart and one up to the pause; 1300: 9 and one.
    EXPECT_EQ(r.segments, 23u);
    EXPECT_EQ(r.sampling.pauses, 1u);
    EXPECT_NEAR(r.sampling.used_s, 30.0, 0.01);
    EXPECT_NEAR(r.sampling.total_s, 59.993, 0.01);
    // Leakage at 5 Hz would tell of a joint.
    EXPECT_LT(r.psd[13], 1e-6 * *std::max_element(r.psd.begin(), r.psd.end()));
}

// Ten runs of 300 samples: 1024-sample segments fit nowhere.
TEST(SpectralSampling, ShorterSegmentsWhenPausesLeaveNoRoom)
{
    Sampled s =
        sample_signal(100.0, 3000, [](double x) { return std::sin(2.0 * M_PI * 20.0 * x); });
    for (size_t i = 0; i < s.t.size(); ++i)
        s.t[i] += 60.0 * static_cast<double>(i / 300);

    const PsdResult asked = welch_psd(s.t, s.y, 1024);
    EXPECT_FALSE(asked.ok());
    EXPECT_NE(asked.error.find("300 samples"), std::string::npos) << asked.error;

    const PsdResult r = welch_psd(s.t, s.y, 1024, 0.5, SpectralWindow::Hann, true);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.nperseg, 256u);
    EXPECT_NEAR(peak_hz(r.frequency_hz, r.psd), 20.0, 0.4);
    EXPECT_NEAR(r.sampling.used_s, 30.0, 0.01);

    // Times that come ten at once have no rate.
    for (size_t i = 0; i < s.t.size(); ++i)
        s.t[i] = 0.1 * static_cast<double>(i / 10) + 1e-5 * static_cast<double>(i % 10);
    const PsdResult bursts = welch_psd(s.t, s.y, 256, 0.5, SpectralWindow::Hann, true);
    EXPECT_FALSE(bursts.ok());
    EXPECT_NE(bursts.error.find("10 samples"), std::string::npos) << bursts.error;
}

TEST(WelchPsd, RefusesShortOrBadInput)
{
    const auto s = sample_signal(100.0, 100, [](double x) { return x; });

    PsdResult r = welch_psd(s.t, s.y, 256);
    EXPECT_FALSE(r.ok());
    EXPECT_FALSE(r.error.empty());
    EXPECT_TRUE(r.psd.empty());
    EXPECT_TRUE(r.frequency_hz.empty());

    EXPECT_FALSE(welch_psd(s.t, s.y, 4).ok());   // below the minimum segment

    std::vector<float> shorter(s.y.begin(), s.y.begin() + 50);
    EXPECT_FALSE(welch_psd(s.t, shorter, 32).ok());   // length mismatch

    std::vector<double> flat(100, 5.0);   // no time progress
    EXPECT_FALSE(welch_psd(flat, s.y, 32).ok());

    EXPECT_FALSE(welch_psd({}, {}, 32).ok());
    EXPECT_FALSE(spectrogram(s.t, s.y, 256).ok());
}

TEST(WelchPsd, SkipsStretchesWithoutValues)
{
    Sampled s =
        sample_signal(100.0, 2048, [](double x) { return std::sin(2.0 * M_PI * 10.0 * x); });
    // One sample is filled in, a whole segment of them is not.
    s.y[300]    = std::numeric_limits<float>::quiet_NaN();
    PsdResult r = welch_psd(s.t, s.y, 128, 0.0);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.segments, 16u);
    EXPECT_EQ(r.sampling.pauses, 0u);
    std::fill_n(s.y.begin() + 512, 256, std::numeric_limits<float>::quiet_NaN());
    r = welch_psd(s.t, s.y, 128, 0.0);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(r.segments, 14u);
    EXPECT_EQ(r.sampling.pauses, 1u);
    for (double v : r.psd)
        EXPECT_TRUE(std::isfinite(v));

    std::vector<float> all_nan(2048, std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(welch_psd(s.t, all_nan, 128).ok());
}

TEST(Spectrogram, FollowsAFrequencyStep)
{
    constexpr double fs = 200.0;
    // 10 Hz for the first 10 s, 40 Hz for the next 10 s.
    const auto s =
        sample_signal(fs,
                      4000,
                      [](double x) { return std::sin(2.0 * M_PI * (x < 10.0 ? 10.0 : 40.0) * x); });

    const SpectrogramResult g = spectrogram(s.t, s.y, 256, 0.5);
    ASSERT_TRUE(g.ok()) << g.error;
    EXPECT_EQ(g.rows, 129u);
    EXPECT_EQ(g.cols, g.time_s.size());
    EXPECT_EQ(g.db.size(), g.rows * g.cols);
    EXPECT_EQ(g.frequency_hz.size(), g.rows);
    EXPECT_NEAR(g.frequency_hz.front(), fs / 2.0, 1e-9);   // row 0 = highest frequency
    EXPECT_NEAR(g.frequency_hz.back(), 0.0, 1e-12);
    EXPECT_TRUE(std::is_sorted(g.time_s.begin(), g.time_s.end()));
    EXPECT_GT(g.time_s.front(), s.t.front());
    EXPECT_LT(g.time_s.back(), s.t.back());

    auto peak_freq = [&](size_t col)
    {
        size_t best = 0;
        for (size_t r = 1; r < g.rows; ++r)
            if (g.db[r * g.cols + col] > g.db[best * g.cols + col])
                best = r;
        return g.frequency_hz[best];
    };
    EXPECT_NEAR(peak_freq(0), 10.0, 1.6);
    EXPECT_NEAR(peak_freq(g.cols - 1), 40.0, 1.6);
}

TEST(DataTransformNaNSafety, CumulativeSumDoesNotPoisonAfterNaN)
{
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y = {1.0f, std::numeric_limits<float>::quiet_NaN(), 2.0f, 3.0f};
    std::vector<float> xo, yo;
    DataTransform      t(TransformType::CumulativeSum);
    t.apply_y(x, y, xo, yo);
    ASSERT_EQ(yo.size(), 4u);
    EXPECT_FLOAT_EQ(yo[0], 1.0f);
    EXPECT_TRUE(std::isnan(yo[1]));
    EXPECT_FLOAT_EQ(yo[2], 3.0f);
    EXPECT_FLOAT_EQ(yo[3], 6.0f);
}

TEST(DataTransformNaNSafety, BuiltinSqrtAndReciprocalReturnNaNOnInvalidDomain)
{
    auto&         reg = TransformRegistry::instance();
    DataTransform sq, inv;
    ASSERT_TRUE(reg.get_transform("sqrt", sq));
    ASSERT_TRUE(reg.get_transform("reciprocal", inv));
    EXPECT_TRUE(std::isnan(sq.apply_scalar(-4.0f)));
    EXPECT_TRUE(std::isnan(inv.apply_scalar(0.0f)));
}

TEST(DataTransformFFT, SanitizesNaNAndSupportsHannAndRemoveDC)
{
    constexpr size_t   n = 256;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = static_cast<float>(i) / 100.0f;
        y[i] = 5.0f + std::sin(2.0f * static_cast<float>(M_PI) * 10.0f * x[i]);
    }
    y[42] = std::numeric_limits<float>::quiet_NaN();

    TransformParams p;
    p.fft_hann_window = true;
    p.fft_remove_dc   = true;
    DataTransform      t(TransformType::FFT, p);
    std::vector<float> fx, fy;
    t.apply_y(x, y, fx, fy);
    ASSERT_FALSE(fx.empty());
    for (float v : fy)
        EXPECT_TRUE(std::isfinite(v));
    // DC component should be near zero after DC removal
    EXPECT_LT(fy[0], 0.2f);
}

TEST(DataTransformFFT, APauseInTheTimesDoesNotShiftTheFrequencies)
{
    // 100 Hz samples with one dropout of 60 s; the signal is 12.5 Hz.
    constexpr size_t   n = 1024;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = static_cast<float>(static_cast<double>(i) / 100.0 + (i >= 500 ? 60.0 : 0.0));
        y[i] = static_cast<float>(std::sin(2.0 * M_PI * 12.5 * static_cast<double>(i) / 100.0));
    }

    DataTransform      t(TransformType::FFT);
    std::vector<float> fx, fy;
    t.apply_y(x, y, fx, fy);

    ASSERT_EQ(fx.size(), n / 2 + 1);
    EXPECT_NEAR(fx.back(), 50.0f, 0.05f);
    const auto peak = static_cast<size_t>(std::max_element(fy.begin(), fy.end()) - fy.begin());
    EXPECT_NEAR(fx[peak], 12.5f, 0.05f);
}

TEST(DataTransformFFT, LongSignalsKeepALowNoiseFloor)
{
    // A sine on an exact bin: the other bins hold only the rounding of the
    // float samples, spread over all of them.
    constexpr size_t   n   = size_t{1} << 18;
    constexpr size_t   bin = 12345;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(
            std::sin(2.0 * M_PI * static_cast<double>((i * bin) % n) / static_cast<double>(n)));
    }

    TransformParams p;
    p.fft_db = true;
    DataTransform      t(TransformType::FFT, p);
    std::vector<float> fx, fy;
    t.apply_y(x, y, fx, fy);

    ASSERT_EQ(fy.size(), n / 2 + 1);
    EXPECT_NEAR(fy[bin], 0.0f, 1e-3f);
    float noise = -1000.0f;
    for (size_t i = 1; i < fy.size(); ++i)
        if (i != bin)
            noise = std::max(noise, fy[i]);
    EXPECT_LT(noise, -160.0f);
}

// ─── Exact numbers ──────────────────────────────────────────────────────────

namespace
{
double apply_one(const DataTransform& t, double value)
{
    const std::vector<double> x = {0.0};
    const std::vector<double> y = {value};
    std::vector<double>       x_out;
    std::vector<double>       y_out;
    t.apply_y(x, y, x_out, y_out);
    return y_out.empty() ? std::numeric_limits<double>::quiet_NaN() : y_out[0];
}
}   // namespace

TEST(DataTransformExact, ParametersKeepTheirDigits)
{
    TransformParams p;
    p.offset_value = -1700000001.0;
    EXPECT_EQ(apply_one(DataTransform(TransformType::Offset, p), 1700000002.0), 1.0);
    EXPECT_EQ(DataTransform(TransformType::Offset, p).description(), "y - 1700000001");
    p.scale_factor = 1e-9;
    EXPECT_NEAR(apply_one(DataTransform(TransformType::Scale, p), 1.7e18), 1.7e9, 1e-6);
    p.scale_factor = 0.1;
    EXPECT_EQ(apply_one(DataTransform(TransformType::Scale, p), 1e9), 1e8);
    EXPECT_EQ(DataTransform(TransformType::Scale, p).description(), "y * 0.1");
    p.clamp_min = 0.1;
    p.clamp_max = 1700000001.0;
    EXPECT_EQ(apply_one(DataTransform(TransformType::Clamp, p), 2e9), 1700000001.0);
    EXPECT_EQ(apply_one(DataTransform(TransformType::Clamp, p), 0.0), 0.1);
    EXPECT_EQ(DataTransform(TransformType::Clamp, p).description(), "Clamp [0.1, 1700000001]");
}

TEST(DataTransformExact, NamedFunctionsWorkInDouble)
{
    const auto run = [](const char* name, double value)
    {
        DataTransform t;
        EXPECT_TRUE(TransformRegistry::instance().get_transform(name, t)) << name;
        return apply_one(t, value);
    };
    EXPECT_DOUBLE_EQ(run("sin", 123456789.0), std::sin(123456789.0));
    EXPECT_DOUBLE_EQ(run("cos", 123456789.0), std::cos(123456789.0));
    EXPECT_DOUBLE_EQ(run("exp", 100.0), std::exp(100.0));
    EXPECT_DOUBLE_EQ(run("square", 1e20), 1e40);
    EXPECT_DOUBLE_EQ(run("square", 37.7749295), 37.7749295 * 37.7749295);
    EXPECT_DOUBLE_EQ(run("sqrt", 2.0), std::sqrt(2.0));
    EXPECT_DOUBLE_EQ(run("reciprocal", 3.0), 1.0 / 3.0);
    EXPECT_TRUE(std::isnan(run("sqrt", -1.0)));
    EXPECT_TRUE(std::isnan(run("reciprocal", 0.0)));

    // One value at a time, and a pipeline of floats, still work.
    DataTransform t;
    ASSERT_TRUE(TransformRegistry::instance().get_transform("square", t));
    EXPECT_TRUE(t.is_elementwise());
    EXPECT_FLOAT_EQ(t.apply_scalar(3.0f), 9.0f);
}
