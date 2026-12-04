#include <gtest/gtest.h>

#include "resources/ros_package_resolver.hpp"

namespace spectra::adapters::ros2
{
namespace
{

TEST(RosPackageResolverTest, FileUriAbsolutePath)
{
    const auto result = resolve_ros_resource_uri("file:///etc/hosts");
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.path, "/etc/hosts");
}

TEST(RosPackageResolverTest, PlainPathRelativeFailsWhenMissing)
{
    const auto result = resolve_ros_resource_uri("/tmp/spectra_ros_missing_mesh.stl");
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

TEST(RosPackageResolverTest, FileUriIsPercentDecoded)
{
    EXPECT_EQ(resolve_ros_resource_uri("file:///tmp/my%20robot%2Fa.stl").path,
              "/tmp/my robot/a.stl");
    EXPECT_EQ(resolve_ros_resource_uri("file:///tmp/50%25%zz%").path, "/tmp/50%%zz%");
    // A plain path is taken as it is.
    EXPECT_EQ(resolve_ros_resource_uri("/tmp/my%20robot.stl").path, "/tmp/my%20robot.stl");
}

TEST(RosPackageResolverTest, OtherSchemesAreRefused)
{
    for (const char* uri : {"http://example.com/a.stl", "https://example.com/a.stl", "ftp://a/b"})
    {
        const auto result = resolve_ros_resource_uri(uri);
        EXPECT_FALSE(result.ok) << uri;
        EXPECT_TRUE(result.path.empty()) << uri;
        EXPECT_NE(result.error.find("Unsupported URI scheme"), std::string::npos) << uri;
    }
}

TEST(RosPackageResolverTest, OddUrisAreErrors)
{
    for (const std::string& uri : {std::string(),
                                   std::string("package://"),
                                   std::string("package:///a.stl"),
                                   std::string("package://no_such_package/a.stl"),
                                   std::string("package://../../etc/passwd"),
                                   "file://" + std::string(100'000, 'a')})
    {
        const auto result = resolve_ros_resource_uri(uri);
        EXPECT_FALSE(result.ok) << uri.substr(0, 60);
        EXPECT_FALSE(result.error.empty()) << uri.substr(0, 60);
    }
}

}   // namespace
}   // namespace spectra::adapters::ros2
