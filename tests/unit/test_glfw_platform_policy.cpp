#include <gtest/gtest.h>

#include "ui/window/app_identity.hpp"
#include "ui/window/glfw_platform_policy.hpp"

namespace spectra
{
namespace
{

TEST(GlfwPlatformPolicy, RequiresXWaylandForWaylandSession)
{
    EXPECT_EQ(choose_glfw_platform("wayland-0"), GlfwPlatformPreference::X11);
}

TEST(GlfwPlatformPolicy, KeepsAutomaticSelectionOutsideWayland)
{
    EXPECT_EQ(choose_glfw_platform(""), GlfwPlatformPreference::Automatic);
}

TEST(GlfwPlatformPolicy, PureWaylandWithoutXDisplayFallsBackToAutomatic)
{
    EXPECT_EQ(choose_glfw_platform("wayland-0", "", ""), GlfwPlatformPreference::Automatic);
    EXPECT_EQ(choose_glfw_platform("wayland-0", ":0", ""), GlfwPlatformPreference::X11);
    EXPECT_EQ(choose_glfw_platform("wayland-0", ":0", "1"), GlfwPlatformPreference::Automatic);
}

// Each app names its own .desktop file (icons/), also when Spectra runs in
// another program such as Python.
TEST(AppIdentity, FollowsTheProgram)
{
    EXPECT_EQ(desktop_app_id("spectra"), "spectra");
    EXPECT_EQ(desktop_app_id("spectra-ros"), "spectra-ros");
    EXPECT_EQ(desktop_app_id("spectra-px4"), "spectra-px4");
    EXPECT_EQ(desktop_app_id("python3.13"), "spectra");
    // On Linux spectra-px4 and spectra-ros start spectra for their add-on.
    EXPECT_EQ(desktop_app_id("spectra", "PX4"), "spectra-px4");
    EXPECT_EQ(desktop_app_id("spectra", "px4"), "spectra-px4");
    EXPECT_EQ(desktop_app_id("spectra", "ROS 2"), "spectra-ros");
    EXPECT_EQ(desktop_app_id("spectra", "Other"), "spectra");
    EXPECT_EQ(window_class("spectra"), "Spectra");
    EXPECT_EQ(window_class("spectra-ros"), "spectra-ros");
}

}   // namespace
}   // namespace spectra
