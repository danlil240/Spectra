// Command-line parsing, file routing (drop / command line / Open File) and the
// empty-axes hint predicate.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "env_guard.hpp"
#include "table_file_makers.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/app/run_mode.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"
#include "ui/figures/empty_axes_hint.hpp"

using namespace spectra;

namespace
{

LaunchArgs parse(std::vector<const char*> args)
{
    args.insert(args.begin(), "spectra");
    return parse_launch_args(static_cast<int>(args.size()), args.data());
}

}   // namespace

// ─── parse_launch_args ───────────────────────────────────────────────────────

TEST(LaunchArgs, NoArguments)
{
    const LaunchArgs a = parse({});
    EXPECT_TRUE(a.files.empty());
    EXPECT_TRUE(a.layout.empty());
    EXPECT_TRUE(a.warnings.empty());
    EXPECT_TRUE(a.error.empty());
    EXPECT_FALSE(a.show_help);
    EXPECT_FALSE(a.show_version);
}

TEST(LaunchArgs, PositionalFilesKeepOrder)
{
    const LaunchArgs a = parse({"data.csv", "flight.ulg", "dash.spectra"});
    ASSERT_EQ(a.files.size(), 3u);
    EXPECT_EQ(a.files[0], "data.csv");
    EXPECT_EQ(a.files[1], "flight.ulg");
    EXPECT_EQ(a.files[2], "dash.spectra");
    EXPECT_TRUE(a.warnings.empty());
}

// `tail -f log.csv | spectra -`
TEST(LaunchArgs, ADashIsStandardInput)
{
    const LaunchArgs a = parse({"-", "data.csv", "--layout", "dash.spectra", "-"});
    EXPECT_EQ(a.error, "");
    EXPECT_EQ(a.files, (std::vector<std::string>{"-", "data.csv", "-"}));
    EXPECT_EQ(a.layout, "dash.spectra");

    // No file has to be there, and it is read once.
    const auto routed = route_launch_files({"-", "-"}, native_file_types({}));
    EXPECT_EQ(routed.open, std::vector<std::string>{"-"});
    EXPECT_TRUE(routed.warnings.empty());
    // A file of that name.
    EXPECT_EQ(route_launch_files({"./-"}, native_file_types({})).warnings.size(), 1u);
    EXPECT_NE(launch_usage().find("| spectra -"), std::string::npos);
}

TEST(LaunchArgs, LayoutOptionBothForms)
{
    EXPECT_EQ(parse({"--layout", "a.spectra"}).layout, "a.spectra");
    EXPECT_EQ(parse({"--layout=b.spectra"}).layout, "b.spectra");
    const LaunchArgs mixed = parse({"x.csv", "--layout", "a.spectra", "y.mcap"});
    EXPECT_EQ(mixed.layout, "a.spectra");
    ASSERT_EQ(mixed.files.size(), 2u);
    EXPECT_EQ(mixed.files[1], "y.mcap");
}

TEST(LaunchArgs, LayoutWithoutFileIsAnError)
{
    EXPECT_FALSE(parse({"--layout"}).error.empty());
    EXPECT_FALSE(parse({"--layout="}).error.empty());
}

TEST(LaunchArgs, HelpAndVersion)
{
    EXPECT_TRUE(parse({"--help"}).show_help);
    EXPECT_TRUE(parse({"-h"}).show_help);
    EXPECT_TRUE(parse({"--version"}).show_version);
    EXPECT_TRUE(parse({"-v"}).show_version);
    EXPECT_NE(launch_usage().find("[FILE...]"), std::string::npos);
}

TEST(LaunchArgs, UnknownOptionsAreRejectedAsErrors)
{
    const LaunchArgs a = parse({"--bogus", "data.csv", "-x"});
    EXPECT_FALSE(a.error.empty());
    EXPECT_NE(a.error.find("--bogus"), std::string::npos);
}

TEST(LaunchArgs, HelpDocumentsMcpEnvironmentVariables)
{
    const std::string help = launch_usage();
    EXPECT_NE(help.find("SPECTRA_AUTOMATION=1"), std::string::npos);
    EXPECT_NE(help.find("SPECTRA_MCP_PORT"), std::string::npos);
    EXPECT_NE(help.find("SPECTRA_MCP_TOKEN"), std::string::npos);
    EXPECT_NE(help.find("SPECTRA_AUTO_SOCKET"), std::string::npos);
}

// QA S6-13: --help named "File > Save Layout", which is not a menu item.
TEST(LaunchArgs, HelpNamesTheMenuItemsThatExist)
{
    const std::string help = launch_usage();
    EXPECT_EQ(help.find("File > Save Layout"), std::string::npos);
    EXPECT_NE(help.find("File > Export >\n                   Shareable Layout"), std::string::npos);
    EXPECT_NE(help.find("File > Open Layout"), std::string::npos);
}

TEST(LaunchArgs, NoPlugins)
{
    EXPECT_FALSE(parse({"a.csv"}).no_plugins);
    const LaunchArgs a = parse({"--no-plugins", "a.csv"});
    EXPECT_TRUE(a.error.empty()) << a.error;
    EXPECT_TRUE(a.no_plugins);
    EXPECT_EQ(a.files, (std::vector<std::string>{"a.csv"}));
    EXPECT_NE(launch_usage().find("--no-plugins"), std::string::npos);
}

TEST(LaunchArgs, KnownDialogFlagIsAccepted)
{
    EXPECT_TRUE(parse({"--no-native-dialogs"}).warnings.empty());
}

TEST(LaunchArgs, AddonTakesTheRestOfTheLine)
{
    const LaunchArgs a = parse({"--addon", "PX4", "--connect", "udp:14550", "--help", "a.ulg"});
    EXPECT_TRUE(a.error.empty()) << a.error;
    EXPECT_EQ(a.addon, "PX4");
    EXPECT_EQ(a.addon_args,
              (std::vector<std::string>{"--connect", "udp:14550", "--help", "a.ulg"}));
    EXPECT_FALSE(a.show_help);
    EXPECT_TRUE(a.files.empty());

    EXPECT_FALSE(parse({"--addon"}).error.empty());
    EXPECT_FALSE(parse({"--addon", "--connect"}).error.empty());
    EXPECT_TRUE(same_addon_name("PX4", "px4"));
    EXPECT_FALSE(same_addon_name("PX4", "PX"));
}

TEST(LaunchArgs, ExportOfALayout)
{
    const LaunchArgs a =
        parse({"--layout", "d.spectra", "--export", "a.PDF", "today.csv", "--export=b.html"});
    EXPECT_EQ(a.error, "");
    EXPECT_EQ(a.exports, (std::vector<std::string>{"a.PDF", "b.html"}));
    EXPECT_EQ(a.files, (std::vector<std::string>{"today.csv"}));
    EXPECT_EQ(a.export_theme, "light");
    // The size of the layout, at 96 pixels per inch.
    EXPECT_EQ(a.export_size.width_px, 0u);
    EXPECT_EQ(a.export_size.scale, 1.0f);
    EXPECT_NE(launch_usage().find("--export FILE"), std::string::npos);
}

TEST(LaunchArgs, ExportSizes)
{
    using ui::settings::ExportSizeUnit;
    const auto size = [](const char* text, const char* dpi = nullptr)
    {
        std::vector<const char*> args{"--layout", "d.spectra", "--export", "a.png", "--size", text};
        if (dpi)
            args.insert(args.end(), {"--dpi", dpi});
        const LaunchArgs a = parse(args);
        EXPECT_EQ(a.error, "") << text;
        return a.export_size;
    };
    EXPECT_EQ(size("3.5x2.5in").unit, ExportSizeUnit::Inches);
    EXPECT_FLOAT_EQ(size("3.5x2.5in").width_in, 3.5f);
    EXPECT_FLOAT_EQ(size("3.5x2.5in").height_in, 2.5f);
    EXPECT_FLOAT_EQ(size("3.5x2.5in").dpi, 300.0f);
    EXPECT_FLOAT_EQ(size("3.5x2.5in", "600").dpi, 600.0f);
    EXPECT_FLOAT_EQ(size("25.4x12.7cm").width_in, 10.0f);
    EXPECT_FLOAT_EQ(size("254x127mm").height_in, 5.0f);
    EXPECT_EQ(size("1200x800px").unit, ExportSizeUnit::Pixels);
    EXPECT_EQ(size("1200x800").width_px, 1200u);
    EXPECT_EQ(size("1200x800").height_px, 800u);
    EXPECT_FLOAT_EQ(size("1200x800", "192").scale, 2.0f);

    // Never a size that was not asked for.
    for (const char* bad : {"",
                            "big",
                            "3.5",
                            "3.5in",
                            "x2in",
                            "3x",
                            "3x2ft",
                            "-3x2in",
                            "3x2x1in",
                            "0x0px",
                            "1e3x2in",
                            "0.1x2in",
                            "3x900in",
                            "20000x100px",
                            "3,5x2,5in"})
        EXPECT_NE(parse({"--layout", "d.spectra", "--export", "a.png", "--size", bad})
                      .error.find("--size"),
                  std::string::npos)
            << bad;
    for (const char* bad : {"", "0", "fine", "20", "1201", "-96"})
        EXPECT_NE(
            parse({"--layout", "d.spectra", "--export", "a.png", "--dpi", bad}).error.find("--dpi"),
            std::string::npos)
            << bad;
}

TEST(LaunchArgs, ExportsThatMakeNoSenseAreErrors)
{
    EXPECT_NE(parse({"--layout", "d.spectra", "--export", "a.docx"}).error.find("a.docx"),
              std::string::npos);
    EXPECT_FALSE(parse({"--layout", "d.spectra", "--export", "report"}).error.empty());
    EXPECT_FALSE(parse({"--layout", "d.spectra", "--export"}).error.empty());
    EXPECT_NE(parse({"--export", "a.png", "today.csv"}).error.find("--layout"), std::string::npos);
    EXPECT_NE(parse({"--layout", "d.spectra", "--dpi", "300"}).error.find("--export"),
              std::string::npos);
    EXPECT_FALSE(parse({"--layout", "d.spectra", "--export", "a.png", "--theme"}).error.empty());
    EXPECT_FALSE(
        parse({"--layout", "d.spectra", "--export", "a.png", "--addon", "PX4"}).error.empty());
}

TEST(LaunchArgs, DoubleDashMakesEverythingAFile)
{
    const LaunchArgs a = parse({"--", "--weird-name.csv", "-v"});
    EXPECT_FALSE(a.show_version);
    EXPECT_TRUE(a.warnings.empty());
    ASSERT_EQ(a.files.size(), 2u);
    EXPECT_EQ(a.files[0], "--weird-name.csv");
}

// ─── classify_open_file ──────────────────────────────────────────────────────

TEST(OpenFileRouting, ByExtension)
{
    EXPECT_EQ(classify_open_file("a.csv"), OpenFileKind::Csv);
    EXPECT_EQ(classify_open_file("/x/A.TSV"), OpenFileKind::Csv);
    EXPECT_EQ(classify_open_file("notes.txt"), OpenFileKind::Csv);
    EXPECT_EQ(classify_open_file("flight.ulg"), OpenFileKind::Log);
    EXPECT_EQ(classify_open_file("bag.MCAP"), OpenFileKind::Log);
    EXPECT_EQ(classify_open_file("dash.spectra"), OpenFileKind::Layout);
    EXPECT_EQ(classify_open_file("layout.json"), OpenFileKind::Layout);
    EXPECT_EQ(classify_open_file("image.png"), OpenFileKind::Unsupported);
    EXPECT_EQ(classify_open_file("README"), OpenFileKind::Unsupported);
}

TEST(OpenFileRouting, LogReaderRegistryDecidesLogs)
{
    auto only_bin = [](const std::string& p) { return open_file_extension(p) == "bin"; };
    EXPECT_EQ(classify_open_file("log.bin", only_bin), OpenFileKind::Log);
    EXPECT_EQ(classify_open_file("flight.ulg", only_bin), OpenFileKind::Unsupported);
    // CSV and layouts never go to the log browser.
    EXPECT_EQ(classify_open_file("a.csv", [](const std::string&) { return true; }),
              OpenFileKind::Csv);
}

// The first bytes tell what a file is, whatever its name says, and any text with
// columns of numbers is a table.
TEST(OpenFileRouting, ByContent)
{
    const auto kind = [](const char* name, const std::string& content)
    { return classify_open_file(test::TableFile(name, content).path()); };
    const std::string ulog("ULog\x01\x12\x35\x01", 8);
    EXPECT_EQ(kind("flight", ulog), OpenFileKind::Log);
    EXPECT_EQ(kind("flight.csv", ulog), OpenFileKind::Log);
    EXPECT_EQ(kind("bag.0", "\x89MCAP0\r\n"), OpenFileKind::Log);
    EXPECT_EQ(kind("work.bak", std::string("SPWS\0\1", 6)), OpenFileKind::Layout);
    EXPECT_EQ(kind("old.txt", "{\"version\": 3, \"layout_only\": true}"), OpenFileKind::Layout);
    EXPECT_EQ(kind("a", test::npy("'<f8'", "(1,)", std::string(8, '\0'))), OpenFileKind::Csv);
    EXPECT_EQ(kind("m", test::MatMaker().file("")), OpenFileKind::Csv);
    EXPECT_EQ(kind("s.bin", test::xlsx({{"S", ""}})), OpenFileKind::Csv);
    EXPECT_EQ(kind("run.log", "0 1\n1 2\n"), OpenFileKind::Csv);
    EXPECT_EQ(kind("run.7", "t;v\n0;1\n1;2\n"), OpenFileKind::Csv);
    EXPECT_EQ(kind("run", "t;v\n0;1\n1;2\n"), OpenFileKind::Csv);

    // The name of a table stands for itself: the message about a bad one is the
    // loader's.
    EXPECT_EQ(kind("a.csv", "\x89PNG\r\n\x1a\n"), OpenFileKind::Csv);
    EXPECT_EQ(classify_open_file("gone.xlsx"), OpenFileKind::Csv);

    EXPECT_EQ(kind("a.png", "\x89PNG\r\n\x1a\n"), OpenFileKind::Unsupported);
    EXPECT_EQ(kind("a.zip", test::zip({{"a.csv", "1,2\n"}})), OpenFileKind::Unsupported);
    EXPECT_EQ(kind("notes.md", "# Notes\n\nCall him at 5.\nBuy 3 of them.\n"),
              OpenFileKind::Unsupported);
    EXPECT_EQ(kind("empty", ""), OpenFileKind::Unsupported);

    // What the log browser opens stays with it.
    EXPECT_EQ(classify_open_file(test::TableFile("run.x", "0 1\n1 2\n").path(),
                                 [](const std::string&) { return true; }),
              OpenFileKind::Log);

    const test::TableFile png("a.png", "\x89PNG\r\n\x1a\n");
    EXPECT_TRUE(why_not_opened(png.path()).starts_with("It is a PNG image. Spectra opens"))
        << why_not_opened(png.path());
    EXPECT_NE(route_launch_files({png.path()}, {}).warnings.at(0).find("It is a PNG image."),
              std::string::npos);
}

TEST(OpenFileRouting, KindLabels)
{
    EXPECT_EQ(open_file_kind_label("a.npz"), "NumPy");
    EXPECT_EQ(open_file_kind_label("a.xlsx"), "Excel");
    EXPECT_EQ(open_file_kind_label("a.mat"), "MATLAB");
    EXPECT_EQ(open_file_kind_label("a.dat"), "DAT");
    EXPECT_EQ(open_file_kind_label("run7"), "File");
    EXPECT_EQ(open_file_kind_label("a.csv"), "CSV");
    EXPECT_EQ(open_file_kind_label("a.tsv"), "TSV");
    EXPECT_EQ(open_file_kind_label("f.ulg"), "ULog");
    EXPECT_EQ(open_file_kind_label("b.mcap"), "MCAP");
    EXPECT_EQ(open_file_kind_label("d.spectra"), "Layout");
}

// ─── Empty-axes hint ─────────────────────────────────────────────────────────

// ─── Plugin file types ───────────────────────────────────────────────────────

namespace
{

struct LaunchTempDir
{
    std::filesystem::path root;
    LaunchTempDir()
    {
        root =
            std::filesystem::temp_directory_path()
            / ("spectra_launch_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed())
               + "_" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    ~LaunchTempDir() { std::filesystem::remove_all(root); }
    std::string file(const std::string& name) const
    {
        const auto p = root / name;
        std::ofstream(p) << "x";
        return p.string();
    }
};

NativePluginManifest ros_manifest(bool opens_directories)
{
    NativePluginManifest m;
    m.name              = "ROS 2";
    m.file_extensions   = {"db3", "MCAP"};
    m.opens_directories = opens_directories;
    return m;
}

}   // namespace

TEST(LaunchFiles, PluginTypesCollectLowerCaseExtensions)
{
    const NativeFileTypes none = native_file_types({});
    EXPECT_TRUE(none.extensions.empty());
    EXPECT_FALSE(none.directories);
    EXPECT_FALSE(none.any_loadable);

    const NativeFileTypes ros = native_file_types({ros_manifest(false)});
    EXPECT_TRUE(ros.any_loadable);
    EXPECT_FALSE(ros.directories);
    ASSERT_EQ(ros.extensions.size(), 2u);
    EXPECT_EQ(ros.extensions[0], "db3");
    EXPECT_EQ(ros.extensions[1], "mcap");
}

TEST(LaunchFiles, PluginExtensionAccepted)
{
    LaunchTempDir     dir;
    const std::string bag = dir.file("bag.db3");
    EXPECT_FALSE(accept_launch_path(bag, native_file_types({})));
    EXPECT_TRUE(accept_launch_path(bag, native_file_types({ros_manifest(false)})));
    // Built-in kinds stay accepted without plugins.
    EXPECT_TRUE(accept_launch_path(dir.file("data.csv"), native_file_types({})));
    EXPECT_TRUE(accept_launch_path(dir.file("flight.ulg"), native_file_types({})));
}

TEST(LaunchFiles, DirectoryOnlyWithPluginThatOpensDirectories)
{
    LaunchTempDir dir;
    const auto    folder = (dir.root / "bag_folder").string();
    std::filesystem::create_directories(folder);
    EXPECT_FALSE(accept_launch_path(folder, native_file_types({})));
    EXPECT_FALSE(accept_launch_path(folder, native_file_types({ros_manifest(false)})));
    EXPECT_TRUE(accept_launch_path(folder, native_file_types({ros_manifest(true)})));
}

// ULog files are Spectra's own: they open with and without the PX4 add-on.
TEST(LaunchFiles, ULogNeedsNoPlugin)
{
    const std::string    log = std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
    NativePluginManifest px4;
    px4.name         = "PX4";
    px4.window_agent = true;
    for (const NativeFileTypes& types : {NativeFileTypes{}, native_file_types({px4})})
    {
        const LaunchFileRouting r = route_launch_files({log}, types);
        EXPECT_EQ(r.open, std::vector<std::string>{log});
        EXPECT_TRUE(r.warnings.empty());
    }
    EXPECT_FALSE(addon_hint(log).empty());
    EXPECT_TRUE(addon_hint("bag.mcap").empty());
}

TEST(LaunchFiles, UnknownStillRejected)
{
    LaunchTempDir dir;
    const auto    types = native_file_types({ros_manifest(true)});
    EXPECT_FALSE(accept_launch_path(dir.file("notes.docx"), types));
    EXPECT_FALSE(accept_launch_path((dir.root / "missing.db3").string(), types));
}

// QA S1-R2: one missing or unsupported path on the command line must not stop
// the launch.  Every path goes to the window (which opens the good ones and
// toasts the bad ones); the bad ones also get a stderr warning.
TEST(LaunchFiles, BadPathsAreReportedButDoNotStopTheOthers)
{
    LaunchTempDir     dir;
    const std::string good    = dir.file("data.csv");
    const std::string missing = (dir.root / "missing.csv").string();
    const std::string folder  = (dir.root / "imu_snippet").string();
    std::filesystem::create_directories(folder);
    const std::string docx = dir.file("notes.docx");

    const auto r = route_launch_files({missing, good, folder, docx}, native_file_types({}));
    ASSERT_EQ(r.open.size(), 4u);
    EXPECT_EQ(r.open[0], missing);
    EXPECT_EQ(r.open[1], good);
    EXPECT_EQ(r.open[2], folder);
    EXPECT_EQ(r.open[3], docx);
    ASSERT_EQ(r.warnings.size(), 3u);
    EXPECT_EQ(r.warnings[0], "file not found: " + missing);
    EXPECT_EQ(r.warnings[1].rfind("unsupported file type: " + folder, 0), 0u);
    EXPECT_EQ(r.warnings[2].rfind("unsupported file type: " + docx, 0), 0u);

    // A folder a plugin opens is fine.
    EXPECT_TRUE(
        route_launch_files({folder}, native_file_types({ros_manifest(true)})).warnings.empty());

    // QA S1-36: "spectra a.csv a.csv" opened two Column Pickers and plotted
    // every column twice under the same names.  A path named twice opens once.
    const std::string again =
        (std::filesystem::path(good).parent_path() / "." / std::filesystem::path(good).filename())
            .string();
    const auto twice = route_launch_files({good, docx, again, good}, native_file_types({}));
    ASSERT_EQ(twice.open.size(), 2u);
    EXPECT_EQ(twice.open[0], good);
    EXPECT_EQ(twice.open[1], docx);
}

// QA S1-20: a ROS 2 .db3 bag folder on the command line failed with a
// generic "unsupported" line; nothing said which tool opens it.
TEST(LaunchFiles, Ros2SqliteBagsGetAHint)
{
    LaunchTempDir     dir;
    const std::string bag = (dir.root / "imu_snippet").string();
    std::filesystem::create_directories(bag);
    std::ofstream(std::filesystem::path(bag) / "imu_snippet_0.db3") << "x";
    const std::string with_metadata = (dir.root / "meta_only").string();
    std::filesystem::create_directories(with_metadata);
    std::ofstream(std::filesystem::path(with_metadata) / "metadata.yaml") << "x";
    const std::string plain = (dir.root / "plain").string();
    std::filesystem::create_directories(plain);

    EXPECT_NE(addon_hint(bag).find("spectra-ros"), std::string_view::npos);
    EXPECT_NE(addon_hint(with_metadata).find("spectra-ros"), std::string_view::npos);
    EXPECT_NE(
        addon_hint((std::filesystem::path(bag) / "imu_snippet_0.db3").string()).find("spectra-ros"),
        std::string_view::npos);
    EXPECT_TRUE(addon_hint(plain).empty());
    EXPECT_TRUE(addon_hint(dir.file("data.csv")).empty());
    EXPECT_TRUE(addon_hint((dir.root / "missing").string()).empty());

    const auto r = route_launch_files({bag, plain}, native_file_types({}));
    ASSERT_EQ(r.warnings.size(), 2u);
    EXPECT_NE(r.warnings[0].find("spectra-ros"), std::string::npos) << r.warnings[0];
    EXPECT_EQ(r.warnings[1].find("spectra-ros"), std::string::npos) << r.warnings[1];
}

TEST(LaunchAddon, SaysWhyItCannotStart)
{
    NativePluginManifest ros;
    ros.name             = "ROS 2";
    const auto rejection = [](const NativePluginManifest&) { return std::string("needs jazzy"); };
    EXPECT_EQ(addon_unavailable_text("ros 2", {ros}, rejection),
              "the add-on ROS 2 cannot start: needs jazzy");
    EXPECT_EQ(addon_unavailable_text("PX4", {ros}, rejection), "the add-on PX4 is not installed");
}

TEST(EmptyAxesHint, ShownOnlyForLargeAxesWithoutSeries)
{
    Figure fig(FigureConfig{800, 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.set_viewport({0.0f, 0.0f, 600.0f, 400.0f});
    EXPECT_TRUE(axes_shows_empty_hint(ax));

    ax.set_viewport({0.0f, 0.0f, 120.0f, 90.0f});
    EXPECT_FALSE(axes_shows_empty_hint(ax)) << "tiny subplots stay clean";

    ax.set_viewport({0.0f, 0.0f, 600.0f, 400.0f});
    const std::vector<float> x = {0.0f, 1.0f};
    const std::vector<float> y = {1.0f, 2.0f};
    ax.line(x, y);
    EXPECT_FALSE(axes_shows_empty_hint(ax));
}

TEST(RunMode, AnAddOnsCommandLineIgnoresTheSocketVariable)
{
    spectra::test::set_env("SPECTRA_SOCKET", "/tmp/spectra-somewhere.sock");
    EXPECT_TRUE(runs_through_backend({}));
    AppConfig addon;
    addon.addon_args = {"px4", "flight.ulg"};
    EXPECT_FALSE(runs_through_backend(addon));
    addon.socket_path = "/tmp/spectra-asked-for.sock";
    EXPECT_TRUE(runs_through_backend(addon));

    spectra::test::unset_env("SPECTRA_SOCKET");
    EXPECT_FALSE(runs_through_backend({}));
}
