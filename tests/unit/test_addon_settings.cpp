// What add-ons store in a window's file (ui/workspace/addon_settings.hpp).

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ui/workspace/addon_settings.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{
// An add-on with one text setting.
struct FakeAddon
{
    std::string              value;
    std::string              shared;   // what a layout may contain
    std::vector<std::string> restored;

    void attach(AddonSettings& s, const std::string& name)
    {
        s.add(
            name,
            [this](AddonSettings::Target t)
            { return t == AddonSettings::Target::File ? value : shared; },
            [this](const std::string& text)
            {
                value = text;
                restored.push_back(text);
            });
    }
};
}   // namespace

TEST(AddonSettings, AttachedAddonSavesAndRestores)
{
    AddonSettings s;
    FakeAddon     px4;
    px4.attach(s, "PX4");
    EXPECT_TRUE(s.capture(AddonSettings::Target::File).empty()) << "no text, nothing stored";

    px4.value = "udp:14550";
    EXPECT_EQ(s.capture(AddonSettings::Target::File), (AddonSettings::Map{{"PX4", "udp:14550"}}));

    s.restore({{"PX4", "tcp:5760"}});
    EXPECT_EQ(px4.value, "tcp:5760");
    EXPECT_TRUE(s.missing().empty());
}

TEST(AddonSettings, SettingsOfAMissingAddonAreKeptAndSavedAgain)
{
    AddonSettings s;
    s.restore({{"ROS 2", "topics"}});
    EXPECT_EQ(s.missing(), std::vector<std::string>{"ROS 2"});
    EXPECT_EQ(s.capture(AddonSettings::Target::File), (AddonSettings::Map{{"ROS 2", "topics"}}));
}

TEST(AddonSettings, AnAddonAttachedLaterGetsItsSettingsOnce)
{
    AddonSettings s;
    s.restore({{"ROS 2", "topics"}});
    FakeAddon ros;
    ros.attach(s, "ROS 2");
    EXPECT_EQ(ros.restored, std::vector<std::string>{"topics"});
    EXPECT_TRUE(s.missing().empty());
}

TEST(AddonSettings, SwitchedOffAndOnKeepsTheCurrentSettings)
{
    AddonSettings s;
    FakeAddon     px4;
    px4.attach(s, "PX4");
    px4.value = "changed";
    s.remove("PX4");
    EXPECT_EQ(s.capture(AddonSettings::Target::File), (AddonSettings::Map{{"PX4", "changed"}}));

    px4.value.clear();
    px4.attach(s, "PX4");
    EXPECT_EQ(px4.value, "changed");
    s.remove("not attached");
}

TEST(AddonSettings, OpeningAnotherFileForgetsTheKeptOnes)
{
    AddonSettings s;
    FakeAddon     px4;
    px4.attach(s, "PX4");
    px4.value = "mine";
    s.restore({{"ROS 2", "topics"}});
    s.restore({});
    EXPECT_EQ(s.capture(AddonSettings::Target::File), (AddonSettings::Map{{"PX4", "mine"}}));
}

TEST(AddonSettings, LayoutsGetOnlyWhatMayBeShared)
{
    AddonSettings s;
    FakeAddon     px4;
    px4.attach(s, "PX4");
    px4.value = "/home/me/flight.ulg";
    s.restore({{"PX4", "/home/me/flight.ulg"}, {"ROS 2", "robot@10.0.0.7"}});
    EXPECT_TRUE(s.capture(AddonSettings::Target::Layout).empty())
        << "nothing personal, nothing of an add-on that cannot say what it is";
    px4.shared = "bands on";
    EXPECT_EQ(s.capture(AddonSettings::Target::Layout), (AddonSettings::Map{{"PX4", "bands on"}}));
}

TEST(AddonSettings, WorkspaceFileRoundTrip)
{
    WorkspaceData data;
    // JSON inside, and text that looks like the file's own keys.
    data.addon_settings = {{"PX4", R"({"a":[1,{"b":"}]"}],"version":9})"},
                           {"ROS 2 \"x\"", "line\nbreak \\ \"dock_state\": \"no\""}};
    data.dock_state     = R"({"active":0})";

    WorkspaceData out;
    ASSERT_TRUE(Workspace::deserialize_json(Workspace::serialize_json(data), out));
    EXPECT_EQ(out.addon_settings, data.addon_settings);
    EXPECT_EQ(out.dock_state, data.dock_state);
    EXPECT_EQ(out.version, data.version);
}

TEST(AddonSettings, LayoutsKeepThemAndOldFilesHaveNone)
{
    WorkspaceData     data;
    const std::string before = Workspace::serialize_json(data);
    EXPECT_EQ(before.find("addon_settings"), std::string::npos) << "older versions see no new key";

    data.addon_settings = {{"PX4", "x"}};
    Workspace::make_layout(data);
    EXPECT_EQ(data.addon_settings.size(), 1u);
}
