// Unit tests for the field path syntax of the ROS2 adapter (field_path.hpp):
// "position[3]", "pose.covariance[35]", "points[2].x".
//
// No ROS2 runtime required.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "field_path.hpp"

using namespace spectra::adapters::ros2;

namespace
{
std::vector<FieldPathSegment> parse(const std::string& path, bool* ok = nullptr)
{
    std::vector<FieldPathSegment> out;
    const bool                    result = parse_field_path(path, out);
    if (ok)
        *ok = result;
    return out;
}
}   // namespace

TEST(FieldPath, PlainPathHasNoIndexes)
{
    bool       ok   = false;
    const auto segs = parse("linear.x", &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(segs.size(), 2u);
    EXPECT_EQ(segs[0].name, "linear");
    EXPECT_FALSE(segs[0].index.has_value());
    EXPECT_EQ(segs[1].name, "x");
    EXPECT_FALSE(segs[1].index.has_value());
}

TEST(FieldPath, IndexOnLastSegment)
{
    bool       ok   = false;
    const auto segs = parse("position[3]", &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(segs.size(), 1u);
    EXPECT_EQ(segs[0].name, "position");
    ASSERT_TRUE(segs[0].index.has_value());
    EXPECT_EQ(*segs[0].index, 3u);
}

TEST(FieldPath, IndexInTheMiddleAndNested)
{
    bool       ok   = false;
    const auto segs = parse("points[2].x", &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(segs.size(), 2u);
    EXPECT_EQ(segs[0].name, "points");
    EXPECT_EQ(segs[0].index.value_or(99), 2u);
    EXPECT_EQ(segs[1].name, "x");
    EXPECT_FALSE(segs[1].index.has_value());

    const auto cov = parse("pose.covariance[35]", &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(cov.size(), 2u);
    EXPECT_EQ(cov[1].name, "covariance");
    EXPECT_EQ(cov[1].index.value_or(99), 35u);
}

TEST(FieldPath, IndexZeroIsAnIndex)
{
    const auto segs = parse("position[0]");
    ASSERT_EQ(segs.size(), 1u);
    ASSERT_TRUE(segs[0].index.has_value());
    EXPECT_EQ(*segs[0].index, 0u);
}

TEST(FieldPath, MalformedIndexesAreRejected)
{
    for (const char* bad : {"a[",
                            "a[]",
                            "a[x]",
                            "a[-1]",
                            "a[1",
                            "a]",
                            "a[1]b",
                            "[1]",
                            "a[1][2]",
                            "a[ 1 ]",
                            "a[99999999999999999999]"})
    {
        bool       ok   = true;
        const auto segs = parse(bad, &ok);
        EXPECT_FALSE(ok) << bad;
        EXPECT_TRUE(segs.empty()) << bad;
    }
}

TEST(FieldPath, EmptySegmentsAreSkipped)
{
    bool       ok   = false;
    const auto segs = parse(".a..b.", &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(segs.size(), 2u);
    EXPECT_EQ(segs[0].name, "a");
    EXPECT_EQ(segs[1].name, "b");
}

TEST(FieldPath, StripRemovesIndexes)
{
    EXPECT_EQ(strip_field_path_indices("points[2].x"), "points.x");
    EXPECT_EQ(strip_field_path_indices("position[3]"), "position");
    EXPECT_EQ(strip_field_path_indices("linear.x"), "linear.x");
    // A path that does not parse comes back unchanged.
    EXPECT_EQ(strip_field_path_indices("a[x]"), "a[x]");
}

TEST(FieldPath, ElementPathAndHasIndex)
{
    EXPECT_EQ(array_element_path("pose.covariance", 35), "pose.covariance[35]");
    EXPECT_TRUE(field_path_has_index("position[3]"));
    EXPECT_FALSE(field_path_has_index("points[2].x"));   // the last segment has none
    EXPECT_FALSE(field_path_has_index("position"));
    EXPECT_FALSE(field_path_has_index("a[x]"));
}

TEST(FieldPathPlan, FixedArrayShowsEveryElementUpToTheCap)
{
    const auto plan = plan_array_elements(/*dynamic=*/false, /*fixed_size=*/9, std::nullopt);
    EXPECT_EQ(plan.count, 9u);
    EXPECT_EQ(plan.total, 9u);
    EXPECT_FALSE(plan.truncated);
    EXPECT_TRUE(plan.length_known);
}

TEST(FieldPathPlan, FixedArrayAboveTheCapIsTruncated)
{
    const auto plan = plan_array_elements(false, 100, std::nullopt);
    EXPECT_EQ(plan.count, kMaxTreeArrayElements);
    EXPECT_EQ(plan.total, 100u);
    EXPECT_TRUE(plan.truncated);
}

TEST(FieldPathPlan, FixedArrayAtExactlyTheCapIsNotTruncated)
{
    const auto plan = plan_array_elements(false, static_cast<uint32_t>(kMaxTreeArrayElements), {});
    EXPECT_EQ(plan.count, kMaxTreeArrayElements);
    EXPECT_FALSE(plan.truncated);
}

TEST(FieldPathPlan, DynamicArrayUsesTheLengthOfTheLatestMessage)
{
    const auto plan = plan_array_elements(true, 0, size_t{7});
    EXPECT_EQ(plan.count, 7u);
    EXPECT_EQ(plan.total, 7u);
    EXPECT_TRUE(plan.length_known);
    EXPECT_FALSE(plan.truncated);

    const auto empty = plan_array_elements(true, 0, size_t{0});
    EXPECT_EQ(empty.count, 0u);
    EXPECT_TRUE(empty.length_known);
}

TEST(FieldPathPlan, DynamicArrayWithoutAMessageShowsTheFirstSixteen)
{
    const auto plan = plan_array_elements(true, 0, std::nullopt);
    EXPECT_EQ(plan.count, kDefaultDynamicTreeElements);
    EXPECT_EQ(kDefaultDynamicTreeElements, 16u);
    EXPECT_FALSE(plan.length_known);
    EXPECT_FALSE(plan.truncated);
}

TEST(FieldPathPlan, DynamicArrayAboveTheCapIsTruncated)
{
    const auto plan = plan_array_elements(true, 0, size_t{1000});
    EXPECT_EQ(plan.count, kMaxTreeArrayElements);
    EXPECT_EQ(plan.total, 1000u);
    EXPECT_TRUE(plan.truncated);
}

TEST(FieldPathPlan, CapParameterIsHonoured)
{
    const auto plan = plan_array_elements(false, 40, std::nullopt, kMaxTreeMessageArrayElements);
    EXPECT_EQ(plan.count, kMaxTreeMessageArrayElements);
    EXPECT_TRUE(plan.truncated);

    // An unknown dynamic length never shows more than the cap.
    const auto small = plan_array_elements(true, 0, std::nullopt, 4);
    EXPECT_EQ(small.count, 4u);
}
