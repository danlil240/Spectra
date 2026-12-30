// Native plugin manifests: parsing, discovery order and the reasons a plugin
// is not loaded (checked before any library is opened).

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>

#include "ui/workspace/native_plugin_manifest.hpp"

namespace fs = std::filesystem;
using namespace spectra;

namespace
{
// Lists of folders are separated as in PATH.
#ifdef _WIN32
constexpr const char* kSeparator   = ";";
constexpr const char* kLibraryPath = "PATH";
#elif defined(__APPLE__)
constexpr const char* kSeparator   = ":";
constexpr const char* kLibraryPath = "DYLD_LIBRARY_PATH";
#else
constexpr const char* kSeparator   = ":";
constexpr const char* kLibraryPath = "LD_LIBRARY_PATH";
#endif

class NativeManifestTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        root_ = fs::temp_directory_path()
                / ("spectra_native_manifest_"
                   + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_"
                   + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root_);
        fs::create_directories(root_);
    }
    void TearDown() override { fs::remove_all(root_); }

    fs::path write(const fs::path& rel, const std::string& text)
    {
        const fs::path p = root_ / rel;
        fs::create_directories(p.parent_path());
        std::ofstream(p) << text;
        return p;
    }

    static std::string manifest(const std::string& name,
                                const std::string& build_id = "B1",
                                const std::string& extra    = "")
    {
        return R"({"name": ")" + name + R"(", "kind": "native", "library": "lib)" + name
               + R"(.so", "version": "0.5.0", "build_id": ")" + build_id + R"(")" + extra + "}";
    }

    fs::path root_;
};

EnvLookup env_of(std::map<std::string, std::string> vars)
{
    auto shared = std::make_shared<std::map<std::string, std::string>>(std::move(vars));
    return [shared](const char* name) -> const char*
    {
        const auto it = shared->find(name);
        return it == shared->end() ? nullptr : it->second.c_str();
    };
}
}   // namespace

TEST_F(NativeManifestTest, ParsesFullManifest)
{
    const auto path = write("p/spectra_ros.plugin.json", R"({
        "name": "ROS 2",
        "kind": "native",
        "library": "libspectra_ros.so",
        "version": "0.5.0",
        "build_id": "0.5.0|abc|GNU-13.3.0|imgui-19261|101|Release",
        "requires_env": { "ROS_DISTRO": "jazzy" },
        "requires_hint": "ROS 2 jazzy: source it",
        "env_libraries": { "RMW_IMPLEMENTATION": "lib*.so", "OTHER": 3 },
        "file_extensions": ["db3", ".MCAP"],
        "opens_directories": true,
        "window_agent": true,
        "log_fields": true,
        "opt_in": true,
        "description": "ROS 2 topics, TF, 3D scene, bags, parameters and services"
    })");
    const auto m    = load_native_plugin_manifest(path.string());
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->name, "ROS 2");
    EXPECT_EQ(m->library, "libspectra_ros.so");
    EXPECT_EQ(m->version, "0.5.0");
    EXPECT_EQ(m->build_id, "0.5.0|abc|GNU-13.3.0|imgui-19261|101|Release");
    ASSERT_EQ(m->requires_env.size(), 1u);
    EXPECT_EQ(m->requires_env[0].first, "ROS_DISTRO");
    EXPECT_EQ(m->requires_hint, "ROS 2 jazzy: source it");
    const std::vector<std::pair<std::string, std::string>> libraries{
        {"RMW_IMPLEMENTATION", "lib*.so"}};
    EXPECT_EQ(m->env_libraries, libraries);
    EXPECT_EQ(m->requires_env[0].second, "jazzy");
    EXPECT_EQ(m->file_extensions, (std::vector<std::string>{"db3", "mcap"}));
    EXPECT_TRUE(m->opens_directories);
    EXPECT_TRUE(m->window_agent);
    EXPECT_TRUE(m->log_fields);
    EXPECT_TRUE(m->opt_in);
    EXPECT_EQ(m->description, "ROS 2 topics, TF, 3D scene, bags, parameters and services");
    EXPECT_EQ(fs::path(m->manifest_path), path);
    EXPECT_EQ(fs::path(m->library_path()), path.parent_path() / "libspectra_ros.so");
}

TEST_F(NativeManifestTest, WindowAgentIsOptIn)
{
    const auto m = load_native_plugin_manifest(write("a.plugin.json", manifest("x")).string());
    ASSERT_TRUE(m.has_value());
    EXPECT_FALSE(m->window_agent);
    EXPECT_FALSE(m->log_fields);
    EXPECT_FALSE(m->opt_in);
}

TEST_F(NativeManifestTest, RejectsNonNativeAndIncomplete)
{
    EXPECT_FALSE(
        load_native_plugin_manifest(
            write("a.plugin.json", R"({"name":"x","version":"1","api_version":"2.2"})").string())
            .has_value());
    EXPECT_FALSE(
        load_native_plugin_manifest(
            write("b.plugin.json", R"({"name":"x","kind":"native","library":"l.so"})").string())
            .has_value());   // no build_id
    EXPECT_FALSE(
        load_native_plugin_manifest(write("c.plugin.json", "not json").string()).has_value());
    EXPECT_FALSE(load_native_plugin_manifest((root_ / "missing.plugin.json").string()).has_value());
}

TEST(NativePluginSearch, SearchOrderEnvThenInstallThenBuild)
{
    const std::string list = std::string("/a") + kSeparator + kSeparator + "/b";
    const auto dirs = native_plugin_search_dirs("/x/bin", list.c_str(), "/home/me/.config/spectra");
    ASSERT_EQ(dirs.size(), 5u);
    EXPECT_EQ(fs::path(dirs[0]), fs::path("/a"));
    EXPECT_EQ(fs::path(dirs[1]), fs::path("/b"));
    EXPECT_EQ(fs::path(dirs[2]), fs::path("/x/lib/spectra/plugins"));
    EXPECT_EQ(fs::path(dirs[3]), fs::path("/x/bin/plugins"));
    // The user's folder is last: an old copy there never hides the installed one.
    EXPECT_EQ(fs::path(dirs[4]), fs::path("/home/me/.config/spectra/addons"));

    EXPECT_EQ(native_plugin_search_dirs("/x/bin", nullptr, "").size(), 2u);
}

TEST_F(NativeManifestTest, FirstNameWins)
{
    write("one/ros.plugin.json", manifest("ROS 2", "FIRST"));
    write("two/ros.plugin.json", manifest("ROS 2", "SECOND"));
    write("two/other.plugin.json", manifest("Other"));
    write("two/plugin.json", R"({"name":"C plugin","version":"1","api_version":"2.2"})");

    const auto found =
        discover_native_plugins({(root_ / "one").string(), (root_ / "two").string()});
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].name, "ROS 2");
    EXPECT_EQ(found[0].build_id, "FIRST");
    EXPECT_EQ(found[1].name, "Other");
}

TEST_F(NativeManifestTest, MissingSearchDirsAreSilent)
{
    EXPECT_TRUE(
        discover_native_plugins({(root_ / "nope").string(), "/definitely/not/here"}).empty());
}

namespace
{
NativePluginManifest loadable(const fs::path& dir)
{
    NativePluginManifest m;
    m.name          = "ROS 2";
    m.library       = "libspectra_ros.so";
    m.build_id      = "B1";
    m.manifest_path = (dir / "spectra_ros.plugin.json").string();
    m.requires_env  = {{"ROS_DISTRO", "jazzy"}};
    m.requires_hint = "ROS 2 jazzy: source /opt/ros/jazzy/setup.bash";
    std::ofstream(dir / "libspectra_ros.so") << "x";
    return m;
}
}   // namespace

TEST(NativePluginSwitch, OptInPluginsAreOffUntilSwitchedOn)
{
    EXPECT_EQ(native_plugin_switched_off("ROS 2", false, {}, {}), "");
    EXPECT_EQ(native_plugin_switched_off("ROS 2", true, {}, {"PX4"}),
              "off: check to add it to Spectra");
    EXPECT_EQ(native_plugin_switched_off("ROS 2", true, {}, {"ROS 2"}), "");
    EXPECT_EQ(native_plugin_switched_off("ROS 2", true, {"ROS 2"}, {"ROS 2"}),
              "disabled in the Plugins panel");
    EXPECT_EQ(native_plugin_switched_off("ROS 2", false, {"ROS 2"}, {}),
              "disabled in the Plugins panel");
}

TEST_F(NativeManifestTest, OkWhenAllMatch)
{
    EXPECT_EQ(native_plugin_rejection(loadable(root_), "B1", env_of({{"ROS_DISTRO", "jazzy"}})),
              "");
}

TEST_F(NativeManifestTest, WrongBuildIdReason)
{
    EXPECT_EQ(native_plugin_rejection(loadable(root_), "B2", env_of({{"ROS_DISTRO", "jazzy"}})),
              "built for another Spectra build");
}

TEST_F(NativeManifestTest, RosDistroUnsetReason)
{
    EXPECT_EQ(native_plugin_rejection(loadable(root_), "B1", env_of({})),
              "needs ROS 2 jazzy: source /opt/ros/jazzy/setup.bash");
}

TEST_F(NativeManifestTest, RosDistroOtherValueReason)
{
    EXPECT_EQ(native_plugin_rejection(loadable(root_), "B1", env_of({{"ROS_DISTRO", "humble"}})),
              "needs ROS 2 jazzy: source /opt/ros/jazzy/setup.bash");
}

TEST_F(NativeManifestTest, OtherVariableReason)
{
    auto m         = loadable(root_);
    m.requires_env = {{"MY_SDK", "2"}};
    m.requires_hint.clear();
    EXPECT_EQ(native_plugin_rejection(m, "B1", env_of({})), "needs MY_SDK=2");
}

// rcl ends the process while it is loaded when RMW_IMPLEMENTATION names a
// library that is not there, so this has to be known before.
TEST_F(NativeManifestTest, LibraryNamedByAVariableMustBeThere)
{
    auto m          = loadable(root_);
    m.requires_env  = {};
    m.env_libraries = {{"RMW_IMPLEMENTATION", "lib*.so"}};
    const auto why  = [&](std::map<std::string, std::string> env)
    { return native_plugin_rejection(m, "B1", env_of(std::move(env))); };
    const std::string path = std::string("/not/here") + kSeparator + kSeparator + root_.string();
    EXPECT_EQ(why({}), "");
    EXPECT_EQ(why({{"RMW_IMPLEMENTATION", ""}}), "");
    EXPECT_EQ(why({{"RMW_IMPLEMENTATION", "rmw_a"}, {kLibraryPath, path}}),
              "RMW_IMPLEMENTATION=rmw_a, but librmw_a.so is not installed");
    EXPECT_EQ(why({{"RMW_IMPLEMENTATION", "rmw_a"}}),
              "RMW_IMPLEMENTATION=rmw_a, but librmw_a.so is not installed");
    std::ofstream(root_ / "librmw_a.so") << "x";
    EXPECT_EQ(why({{"RMW_IMPLEMENTATION", "rmw_a"}, {kLibraryPath, path}}), "");
}

TEST_F(NativeManifestTest, MissingLibraryIsAReasonNotACrash)
{
    auto m    = loadable(root_);
    m.library = "libgone.so";
    EXPECT_EQ(native_plugin_rejection(m, "B1", env_of({{"ROS_DISTRO", "jazzy"}})),
              "could not load: " + (root_ / "libgone.so").string() + " not found");
}
