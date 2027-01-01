#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

#include "core/axis_ticks.hpp"
#include "core/time_zone.hpp"
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>

#include "platform/reduced_motion.hpp"
#include "ui/settings/settings_store.hpp"

using spectra::ui::settings::MAX_FIT_FORMULAS;
using spectra::ui::settings::push_fit_formula;
using spectra::ui::settings::reads_user_settings;
using spectra::ui::settings::resolve_startup_theme;
using spectra::ui::settings::SettingsData;
using spectra::ui::settings::SettingsStore;

namespace
{

SettingsData light_user_settings()
{
    SettingsData d;
    d.default_theme        = "light";
    d.default_data_palette = "colorblind";
    return d;
}

}   // namespace

// ─── reads_user_settings ─────────────────────────────────────────────────────

TEST(StartupTheme, WindowedAppsReadUserSettings)
{
    EXPECT_TRUE(reads_user_settings(/*headless=*/false, /*use_user_settings=*/false));
    EXPECT_TRUE(reads_user_settings(/*headless=*/false, /*use_user_settings=*/true));
}

TEST(StartupTheme, HeadlessAppsIgnoreUserSettingsUnlessAsked)
{
    EXPECT_FALSE(reads_user_settings(/*headless=*/true, /*use_user_settings=*/false));
    EXPECT_TRUE(reads_user_settings(/*headless=*/true, /*use_user_settings=*/true));
}

// ─── resolve_startup_theme ───────────────────────────────────────────────────

TEST(StartupTheme, NoUserSettingsUsesBuiltInDefaults)
{
    const auto t = resolve_startup_theme(nullptr, "", "");
    EXPECT_EQ(t.theme, "night");
    EXPECT_EQ(t.data_palette, "default");
}

TEST(StartupTheme, UserSettingsUsedWhenConfigEmpty)
{
    const SettingsData user = light_user_settings();
    const auto         t    = resolve_startup_theme(&user, "", "");
    EXPECT_EQ(t.theme, "light");
    EXPECT_EQ(t.data_palette, "colorblind");
}

TEST(StartupTheme, ExplicitConfigOverridesUserSettings)
{
    const SettingsData user = light_user_settings();
    const auto         t    = resolve_startup_theme(&user, "dark", "tol_bright");
    EXPECT_EQ(t.theme, "dark");
    EXPECT_EQ(t.data_palette, "tol_bright");
}

TEST(StartupTheme, ExplicitConfigOverridesDefaultsWithoutUserSettings)
{
    const auto t = resolve_startup_theme(nullptr, "light", "");
    EXPECT_EQ(t.theme, "light");
    EXPECT_EQ(t.data_palette, "default");
}

TEST(StartupTheme, EachFieldResolvesIndependently)
{
    const SettingsData user = light_user_settings();
    const auto         t    = resolve_startup_theme(&user, "", "wong");
    EXPECT_EQ(t.theme, "light");
    EXPECT_EQ(t.data_palette, "wong");
}

TEST(StartupTheme, EmptyUserValuesFallBackToDefaults)
{
    SettingsData user;
    user.default_theme        = "";
    user.default_data_palette = "";
    const auto t              = resolve_startup_theme(&user, "", "");
    EXPECT_EQ(t.theme, "night");
    EXPECT_EQ(t.data_palette, "default");
}

// ─── SettingsStore file round trip feeding the resolver ─────────────────────

TEST(StartupTheme, LoadedSettingsFileFeedsResolver)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_settings_store_test_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    {
        std::ofstream f(path);
        f << R"({"version":1,"ui":{"default_theme":"light","default_data_palette":"ibm"}})";
    }

    SettingsStore store;
    ASSERT_TRUE(store.load(path.string()));
    const auto from_user = resolve_startup_theme(&store.data(), "", "");
    EXPECT_EQ(from_user.theme, "light");
    EXPECT_EQ(from_user.data_palette, "ibm");

    const auto overridden = resolve_startup_theme(&store.data(), "high_contrast", "");
    EXPECT_EQ(overridden.theme, "high_contrast");
    EXPECT_EQ(overridden.data_palette, "ibm");

    std::filesystem::remove(path);
}

TEST(MotionSetting, IsSavedAndOverridesTheSystem)
{
    using spectra::ui::settings::Motion;
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_motion_test_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    SettingsStore store;
    store.data_mut().motion = Motion::Reduced;
    EXPECT_TRUE(store.reduces_motion());
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().motion, Motion::Reduced);
    loaded.data_mut().motion = Motion::Full;
    EXPECT_FALSE(loaded.reduces_motion());
    std::filesystem::remove(path);
}

TEST(MotionSetting, ReadsDesktopFiles)
{
    using spectra::platform::ini_value;
    const std::string ini = "[Settings]\r\ngtk-enable-animations = false\r\nother=1\n[KDE]\n"
                            "AnimationDurationFactor=0";
    EXPECT_EQ(ini_value(ini, "gtk-enable-animations"), "false");
    EXPECT_EQ(ini_value(ini, "AnimationDurationFactor"), "0");
    EXPECT_EQ(ini_value(ini, "animations"), "");
    EXPECT_EQ(ini_value("", "x"), "");
}

// ─── Recent data files (start page) ──────────────────────────────────────────

// What push_recent_file stores for @p p: absolute and lexically normal.  On
// Windows "/d/a.csv" gains the current drive, so tests compare against this.
static std::string stored_path(const std::string& p)
{
    return std::filesystem::absolute(std::filesystem::path(p)).lexically_normal().string();
}

TEST(RecentFiles, PushMovesToFrontAndDeduplicates)
{
    std::vector<std::string> list;
    spectra::ui::settings::push_recent_file(list, "/d/a.csv");
    spectra::ui::settings::push_recent_file(list, "/d/b.ulg");
    spectra::ui::settings::push_recent_file(list, "/d/./a.csv");
    ASSERT_EQ(list.size(), 2u);
    EXPECT_EQ(list[0], stored_path("/d/a.csv"));
    EXPECT_EQ(list[1], stored_path("/d/b.ulg"));
}

TEST(RecentFiles, CappedAndIgnoresEmptyPaths)
{
    std::vector<std::string> list;
    for (int i = 0; i < 20; ++i)
        spectra::ui::settings::push_recent_file(list, "/d/f" + std::to_string(i) + ".csv");
    spectra::ui::settings::push_recent_file(list, "");
    ASSERT_EQ(list.size(), spectra::ui::settings::MAX_RECENT_FILES);
    EXPECT_EQ(list.front(), stored_path("/d/f19.csv"));
}

TEST(RecentFiles, RelativePathsAreStoredAbsolute)
{
    std::vector<std::string> list;
    spectra::ui::settings::push_recent_file(list, "rel.csv");
    ASSERT_EQ(list.size(), 1u);
    EXPECT_TRUE(std::filesystem::path(list[0]).is_absolute());
    spectra::ui::settings::remove_recent_file(list, "rel.csv");
    EXPECT_TRUE(list.empty());
}

TEST(RecentFiles, StoreNotifiesAndRoundTrips)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_recent_files_test_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    SettingsStore store;
    int           changes = 0;
    store.set_on_change([&]() { ++changes; });
    store.add_recent_file("/data/with \"quote\".csv");
    store.add_recent_file("/data/b.mcap");
    EXPECT_EQ(changes, 2);
    store.data_mut().default_theme = "light";
    ASSERT_TRUE(store.save(path.string()));

    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    ASSERT_EQ(loaded.data().recent_files.size(), 2u);
    EXPECT_EQ(loaded.data().recent_files[0], stored_path("/data/b.mcap"));
    EXPECT_EQ(loaded.data().recent_files[1], stored_path("/data/with \"quote\".csv"));
    EXPECT_EQ(loaded.data().default_theme, "light");

    loaded.forget_recent_file("/data/b.mcap");
    EXPECT_EQ(loaded.data().recent_files.size(), 1u);
    loaded.clear_recent_files();
    EXPECT_TRUE(loaded.data().recent_files.empty());
    std::filesystem::remove(path);
}

TEST(RecentFiles, OldSettingsFilesHaveNoRecentFiles)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_recent_files_old_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    {
        std::ofstream f(path);
        f << R"({"version":1,"ui":{"default_theme":"dark"}})";
    }
    SettingsStore store;
    ASSERT_TRUE(store.load(path.string()));
    EXPECT_TRUE(store.data().recent_files.empty());
    std::filesystem::remove(path);
}

// "Show Inspector by default" used to be saved as true for everyone and never
// applied.  Only the key written since it works opens the inspector at startup.
TEST(StartupPanels, LegacyInspectorKeyDoesNotOpenInspector)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_startup_panels_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    {
        std::ofstream f(path);
        f << R"({"version":1,"ui":{"inspector_visible": true, "nav_rail_visible": true}})";
    }
    SettingsStore legacy;
    ASSERT_TRUE(legacy.load(path.string()));
    EXPECT_FALSE(legacy.data().inspector_visible);
    EXPECT_FALSE(SettingsStore{}.data().inspector_visible);

    SettingsStore chosen;
    chosen.data_mut().inspector_visible = true;
    ASSERT_TRUE(chosen.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_TRUE(loaded.data().inspector_visible);
    std::filesystem::remove(path);
}

// ─── Plot defaults ───────────────────────────────────────────────────────────

TEST(PlotDefaults, RoundTripAndSanitize)
{
    using spectra::ui::settings::PlotDefaults;
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_plot_defaults_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    SettingsStore store;
    store.data_mut().plot.line_width      = 3.5f;
    store.data_mut().plot.marker_size     = 9.0f;
    store.data_mut().plot.text_size       = 18.0f;
    store.data_mut().plot.grid            = false;
    store.data_mut().plot.legend_position = 1;
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().plot, store.data().plot);
    std::filesystem::remove(path);

    PlotDefaults bad;
    bad.line_width           = 500.0f;
    bad.text_size            = 1.0f;
    bad.legend_position      = 4;   // None is not a default
    const PlotDefaults fixed = spectra::ui::settings::sanitize_plot_defaults(bad);
    EXPECT_EQ(fixed.line_width, 10.0f);
    EXPECT_EQ(fixed.text_size, 8.0f);
    EXPECT_EQ(fixed.legend_position, PlotDefaults{}.legend_position);
}

TEST(PlotDefaults, NewAxesAndSeriesStartWithThem)
{
    using spectra::ui::settings::PlotDefaults;
    PlotDefaults p;
    p.line_width      = 4.0f;
    p.text_size       = 20.0f;
    p.grid            = false;
    p.legend_position = 1;
    spectra::Figure fig;
    spectra::ui::settings::apply_plot_defaults(fig, p);
    auto&                    ax   = fig.subplot(1, 1, 1);
    const std::vector<float> x    = {0.0f, 1.0f, 2.0f};
    auto&                    line = ax.line(x, x);
    EXPECT_EQ(line.width(), 4.0f);
    EXPECT_FALSE(ax.grid_enabled());
    EXPECT_EQ(ax.axis_style().label_size, 20.0f);
    EXPECT_EQ(ax.axis_style().tick_size, 19.0f);
    EXPECT_EQ(fig.legend().position, spectra::LegendPosition::TopLeft);

    // Built-in values leave the figure untouched.
    spectra::Figure plain;
    spectra::ui::settings::apply_plot_defaults(plain, PlotDefaults{});
    EXPECT_FALSE(plain.style_sheet().has_value());
}

TEST(PlotDefaults, TimeZoneIsSavedAndTheDefaultOfNewDateAxes)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_time_zone_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed())
           + ".json");
    SettingsStore store;
    EXPECT_EQ(store.data().plot.time_zone, "UTC");
    store.data_mut().plot.time_zone = "+02:00";
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    std::filesystem::remove(path);
    EXPECT_EQ(loaded.data().plot.time_zone, "+02:00");

    spectra::ui::settings::apply_tick_label_settings(loaded.data().plot);
    spectra::Figure fig;
    spectra::use_default_time_zone(fig);
    EXPECT_EQ(fig.time_zone(), "+02:00");
    spectra::ui::settings::apply_tick_label_settings({});

    // One this computer does not know, and "local".
    spectra::ui::settings::PlotDefaults p;
    p.time_zone = "Nowhere/Town";
    EXPECT_EQ(spectra::ui::settings::sanitize_plot_defaults(p).time_zone, "UTC");
    p.time_zone = "local";
    EXPECT_EQ(spectra::ui::settings::sanitize_plot_defaults(p).time_zone, "local");
}

// Tick number format and decimal separator: saved, sanitized, and applied as
// the process-wide tick label style.
TEST(PlotDefaults, TickNumberFormatAndDecimalSeparator)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_tick_style_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed())
           + ".json");
    SettingsStore store;
    EXPECT_EQ(store.data().plot.tick_number_format, 0);
    EXPECT_FALSE(store.data().plot.decimal_comma);
    store.data_mut().plot.tick_number_format = 1;
    store.data_mut().plot.decimal_comma      = true;
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().plot.tick_number_format, 1);
    EXPECT_TRUE(loaded.data().plot.decimal_comma);
    std::filesystem::remove(path);

    spectra::ui::settings::PlotDefaults bad;
    bad.tick_number_format = 9;
    EXPECT_EQ(spectra::ui::settings::sanitize_plot_defaults(bad).tick_number_format, 0);

    spectra::ui::settings::apply_tick_label_settings(loaded.data().plot);
    EXPECT_EQ(spectra::tick_label_style(),
              (spectra::TickLabelStyle{spectra::TickNumberFormat::Plain, ','}));
    spectra::ui::settings::apply_tick_label_settings({});
    EXPECT_EQ(spectra::tick_label_style(), spectra::TickLabelStyle{});
}

TEST(FitFormulas, TheLastEightAreKeptNewestFirst)
{
    std::vector<std::string> list;
    for (int i = 1; i <= 9; ++i)
        push_fit_formula(list, "a*x^" + std::to_string(i));
    ASSERT_EQ(list.size(), MAX_FIT_FORMULAS);
    EXPECT_EQ(list.front(), "a*x^9");
    EXPECT_EQ(list.back(), "a*x^2");
    push_fit_formula(list, "a*x^4");   // again: no double
    push_fit_formula(list, "");
    EXPECT_EQ(list.size(), MAX_FIT_FORMULAS);
    EXPECT_EQ(list[0], "a*x^4");
    EXPECT_EQ(list[1], "a*x^9");

    const auto    path = std::filesystem::temp_directory_path() / "spectra_fit_formulas.json";
    SettingsStore store;
    store.data_mut().fit_formulas = {"a*exp(-x/tau)", "say \"hi\""};
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().fit_formulas, store.data().fit_formulas);
    {
        std::ofstream f(path);
        f << R"({"version":1,"ui":{"default_theme":"dark"}})";
    }
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_TRUE(loaded.data().fit_formulas.empty());
    std::filesystem::remove(path);
}

TEST(DisabledNativePlugins, RoundTripAndOldFilesHaveNone)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_disabled_plugins_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    SettingsStore store;
    store.data_mut().disabled_native_plugins = {"ROS 2", "with \"quote\""};
    ASSERT_TRUE(store.save(path.string()));

    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    ASSERT_EQ(loaded.data().disabled_native_plugins.size(), 2u);
    EXPECT_EQ(loaded.data().disabled_native_plugins[0], "ROS 2");
    EXPECT_EQ(loaded.data().disabled_native_plugins[1], "with \"quote\"");

    {
        std::ofstream f(path);
        f << R"({"version":1,"ui":{"default_theme":"dark"}})";
    }
    SettingsStore old;
    ASSERT_TRUE(old.load(path.string()));
    EXPECT_TRUE(old.data().disabled_native_plugins.empty());
    std::filesystem::remove(path);
}

TEST(NativePluginSwitch, RemembersTheLastChoice)
{
    spectra::ui::settings::SettingsData d;
    spectra::ui::settings::set_native_plugin_enabled(d, "PX4", true);
    EXPECT_EQ(d.enabled_native_plugins, std::vector<std::string>{"PX4"});
    EXPECT_TRUE(d.disabled_native_plugins.empty());

    const auto    path = std::filesystem::temp_directory_path() / "spectra_enabled_plugins.json";
    SettingsStore store;
    store.data_mut() = d;
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().enabled_native_plugins, std::vector<std::string>{"PX4"});
    std::filesystem::remove(path);

    spectra::ui::settings::set_native_plugin_enabled(d, "PX4", false);
    EXPECT_TRUE(d.enabled_native_plugins.empty());
    EXPECT_EQ(d.disabled_native_plugins, std::vector<std::string>{"PX4"});
}

// Two programs that run at once: the choice saved last holds, and the choices for
// other plugins stay.
TEST(NativePluginSwitch, TheChoiceSavedLastHolds)
{
    using spectra::ui::settings::set_native_plugin_enabled;
    const auto path = std::filesystem::temp_directory_path() / "spectra_plugin_choices.json";
    for (const bool last : {false, true})
    {
        ASSERT_TRUE(SettingsStore{}.save(path.string()));
        SettingsStore a;
        SettingsStore b;
        ASSERT_TRUE(a.load(path.string()));
        ASSERT_TRUE(b.load(path.string()));
        set_native_plugin_enabled(a.data_mut(), "PX4", !last);
        set_native_plugin_enabled(a.data_mut(), "Other", false);
        ASSERT_TRUE(a.save());
        set_native_plugin_enabled(b.data_mut(), "PX4", last);
        ASSERT_TRUE(b.save());

        SettingsStore back;
        ASSERT_TRUE(back.load(path.string()));
        const auto has = [](const std::vector<std::string>& names, const char* name)
        { return std::find(names.begin(), names.end(), name) != names.end(); };
        EXPECT_EQ(has(back.data().enabled_native_plugins, "PX4"), last);
        EXPECT_EQ(has(back.data().disabled_native_plugins, "PX4"), !last);
        EXPECT_TRUE(has(back.data().disabled_native_plugins, "Other"));
    }
    std::filesystem::remove(path);
}

TEST(DisabledPlugins, RoundTrip)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_disabled_c_plugins_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    SettingsStore store;
    store.data_mut().disabled_plugins = {"/a/one.so", "C:\\two.dll"};
    ASSERT_TRUE(store.save(path.string()));
    SettingsStore loaded;
    ASSERT_TRUE(loaded.load(path.string()));
    EXPECT_EQ(loaded.data().disabled_plugins, store.data().disabled_plugins);
    std::filesystem::remove(path);
}

// Themes and styles have the names their files have.
TEST(SettingsFile, NamesWithQuotesAndBackslashesComeBack)
{
    const auto path =
        std::filesystem::temp_directory_path()
        / ("spectra_setting_names_"
           + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".json");
    for (const std::string name : {"mine\\", "my \"best\" one", "a\\b"})
    {
        SCOPED_TRACE(name);
        SettingsStore store;
        store.data_mut().default_theme        = name;
        store.data_mut().default_data_palette = name;
        store.data_mut().last_dark_theme      = name;
        store.data_mut().last_light_theme     = name;
        store.data_mut().export_dialog.style  = name;
        ASSERT_TRUE(store.save(path.string()));

        SettingsStore loaded;
        ASSERT_TRUE(loaded.load(path.string()));
        EXPECT_EQ(loaded.data().default_theme, name);
        EXPECT_EQ(loaded.data().default_data_palette, name);
        EXPECT_EQ(loaded.data().last_dark_theme, name);
        EXPECT_EQ(loaded.data().last_light_theme, name);
        EXPECT_EQ(loaded.data().export_dialog.style, name);
    }
    std::filesystem::remove(path);
}

// Two running Spectras: each read the file at its start.
TEST(SettingsFile, AChangeKeepsWhatAnotherProcessSaved)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_settings_two.json";
    std::filesystem::remove(path);
    SettingsStore first;
    first.data_mut().recent_files = {"/old.csv"};
    ASSERT_TRUE(first.save(path.string()));

    SettingsStore a;
    SettingsStore b;
    ASSERT_TRUE(a.load(path.string()));
    ASSERT_TRUE(b.load(path.string()));

    a.data_mut().default_theme = "light";
    a.data_mut().recent_files  = {"/a.csv", "/old.csv"};
    ASSERT_TRUE(a.save());
    b.data_mut().plot.line_width = 4.0f;
    b.data_mut().recent_files    = {"/b.csv", "/old.csv"};
    ASSERT_TRUE(b.save());
    // A second save must not bring this process' older theme back either.
    b.data_mut().timeline_visible = true;
    ASSERT_TRUE(b.save());

    SettingsStore disk;
    ASSERT_TRUE(disk.load(path.string()));
    EXPECT_EQ(disk.data().default_theme, "light");
    EXPECT_FLOAT_EQ(disk.data().plot.line_width, 4.0f);
    EXPECT_TRUE(disk.data().timeline_visible);
    EXPECT_EQ(disk.data().recent_files, (std::vector<std::string>{"/b.csv", "/old.csv", "/a.csv"}));
    std::filesystem::remove(path);
}

// Every setting another process changed survives a save here.
TEST(SettingsFile, NoSettingOfAnotherProcessIsLost)
{
    const auto dir  = std::filesystem::temp_directory_path();
    const auto path = dir / "spectra_settings_all.json";
    const auto want = dir / "spectra_settings_all_want.json";
    std::filesystem::remove(path);
    SettingsStore first;
    ASSERT_TRUE(first.save(path.string()));
    SettingsStore a;
    SettingsStore b;
    ASSERT_TRUE(a.load(path.string()));
    ASSERT_TRUE(b.load(path.string()));

    SettingsData& d           = a.data_mut();
    d.plot.line_width         = 4.0f;
    d.default_theme           = "light";
    d.default_data_palette    = "colorblind";
    d.last_dark_theme         = "nord";
    d.last_light_theme        = "paper";
    d.inspector_visible       = true;
    d.nav_rail_visible        = false;
    d.remember_window         = false;
    d.check_for_updates       = false;
    d.updates_checked_at      = 1798416000;
    d.window.at.rect          = {10, 20, 800, 600};
    d.window.panels           = {"core.data"};
    d.ui_scale                = 1.5f;
    d.motion                  = spectra::ui::settings::Motion::Reduced;
    d.transform_output        = static_cast<spectra::SeriesTransformMode>(2);
    d.recent_files            = {"/a.csv"};
    d.last_export_dir         = "/exports";
    d.export_dialog.dpi       = 300.0f;
    d.disabled_native_plugins = {"px4"};
    d.enabled_native_plugins  = {"PX4"};
    d.addon_windows["px4"]    = d.window;
    d.plugin_scan_dirs        = {"/plugins"};
    d.formula_presets         = {{"double", "2*y"}};
    d.fit_formulas            = {"a*x + b"};
    ASSERT_TRUE(a.save());

    b.data_mut().timeline_visible = true;
    ASSERT_TRUE(b.save());

    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    EXPECT_FALSE(back.data().check_for_updates);
    EXPECT_EQ(back.data().updates_checked_at, 1798416000);

    d.timeline_visible = true;
    ASSERT_TRUE(std::as_const(a).save(want.string()));
    const auto read = [](const std::filesystem::path& p)
    {
        std::ifstream f(p);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    EXPECT_EQ(read(path), read(want));
    std::filesystem::remove(path);
    std::filesystem::remove(want);
}

TEST(SettingsFile, TheWindowIsSavedAsItWasLeft)
{
    const auto    path = std::filesystem::temp_directory_path() / "spectra_settings_window.json";
    SettingsStore s;
    EXPECT_TRUE(s.data().remember_window);
    EXPECT_FALSE(s.data().window);   // nothing to open like
    auto& w             = s.data_mut().window;
    w.at.rect           = {-1920, 37, 1280, 800};   // on a display at the left
    w.at.scale          = 1.25f;
    w.at.positioned     = true;
    w.at.maximized      = true;
    w.nav_rail          = false;
    w.nav_rail_expanded = true;
    w.panels            = {"core.logs", "core.data", "say \"hi\""};
    w.data_width        = 312.5f;
    w.inspector_width   = 400.0f;
    w.docking           = "[Window][Topics]\nDockId=0x5,0\n\n[Docking][Data]\nDockSpace ID=0x1\n";
    w.docking_scale     = 1.5f;
    ASSERT_TRUE(s.save(path.string()));

    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    EXPECT_EQ(back.data().window, w);
    EXPECT_TRUE(back.data().window);
    std::filesystem::remove(path);
}

// spectra-px4 and spectra-ros open as they were left, and leave Spectra's own
// window alone.
TEST(SettingsFile, AnAddonHasAWindowOfItsOwn)
{
    const auto    path = std::filesystem::temp_directory_path() / "spectra_settings_addons.json";
    SettingsStore s;
    s.data_mut().window.at.rect                      = {1, 2, 800, 600};
    s.data_mut().window.panels                       = {"core.data"};
    auto& px4                                        = remembered_window(s.data_mut(), "PX4");
    px4.at.rect                                      = {3, 4, 1280, 720};
    px4.panels                                       = {"core.logs", "px4.mavlink"};
    px4.docking                                      = "[Docking][Data]\n";
    remembered_window(s.data_mut(), "ROS 2").at.rect = {5, 6, 640, 480};
    ASSERT_TRUE(s.save(path.string()));

    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    EXPECT_EQ(back.data().window, s.data().window);
    EXPECT_EQ(back.data().addon_windows, s.data().addon_windows);
    // `spectra --addon px4` is the same add-on; without one it is Spectra's.
    EXPECT_EQ(remembered_window(back.data_mut(), "px4").at.rect.w, 1280);
    EXPECT_EQ(remembered_window(back.data_mut(), "").at.rect.w, 800);
    std::filesystem::remove(path);
}

TEST(SettingsFile, AddonsWithSimilarNamesHaveWindowsOfTheirOwn)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_settings_names.json";
    const std::vector<std::string> names{"A-B", "A B", "A_B", "A \"B\"", "A\\B"};
    SettingsStore                  s;
    for (size_t i = 0; i < names.size(); ++i)
        remembered_window(s.data_mut(), names[i]).at.rect = {0, 0, 100 + static_cast<int>(i), 50};
    ASSERT_TRUE(s.save(path.string()));
    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    for (size_t i = 0; i < names.size(); ++i)
        EXPECT_EQ(remembered_window(std::as_const(back).data(), names[i]).at.rect.w,
                  100 + static_cast<int>(i))
            << names[i];
    std::filesystem::remove(path);
}

// Two programs that close one after the other keep each other's window.
TEST(SettingsFile, AddonWindowsOfTwoProgramsAreBothKept)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_settings_addons2.json";
    ASSERT_TRUE(SettingsStore{}.save(path.string()));
    SettingsStore a;
    SettingsStore b;
    ASSERT_TRUE(a.load(path.string()));
    ASSERT_TRUE(b.load(path.string()));
    remembered_window(a.data_mut(), "PX4").at.rect = {0, 0, 800, 600};
    ASSERT_TRUE(a.save());
    remembered_window(b.data_mut(), "ROS 2").at.rect = {0, 0, 640, 480};
    ASSERT_TRUE(b.save());
    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    EXPECT_EQ(back.data().addon_windows.size(), 2u);
    std::filesystem::remove(path);
}

// Reset All Settings in one program holds when another one saves later, and a window
// that is moved after it is remembered again.
TEST(SettingsFile, AnAddonWindowForgottenElsewhereStaysForgotten)
{
    const auto    path = std::filesystem::temp_directory_path() / "spectra_settings_addons3.json";
    SettingsStore first;
    remembered_window(first.data_mut(), "PX4").at.rect   = {0, 0, 800, 600};
    remembered_window(first.data_mut(), "ROS 2").at.rect = {0, 0, 640, 480};
    ASSERT_TRUE(first.save(path.string()));
    SettingsStore a;
    SettingsStore b;
    ASSERT_TRUE(a.load(path.string()));
    ASSERT_TRUE(b.load(path.string()));
    a.data_mut().addon_windows.clear();
    ASSERT_TRUE(a.save());
    b.data_mut().last_export_dir                     = "/plots";
    remembered_window(b.data_mut(), "ROS 2").at.rect = {0, 0, 700, 500};
    ASSERT_TRUE(b.save());
    SettingsStore back;
    ASSERT_TRUE(back.load(path.string()));
    EXPECT_FALSE(remembered_window(std::as_const(back).data(), "PX4"));
    EXPECT_EQ(remembered_window(std::as_const(back).data(), "ROS 2").at.rect.w, 700);
    EXPECT_EQ(back.data().last_export_dir, "/plots");
    std::filesystem::remove(path);
}

// A file that was edited by hand, or by a program that went wrong.
TEST(SettingsFile, NonsenseForTheWindowDoesNotReachTheScreen)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_settings_window_bad.json";
    {
        std::ofstream f(path);
        f << R"({"window": {"window_x": 1e300, "window_width": -5, "window_height": 1e12,
                 "window_scale": 0, "window_docking_scale": -3, "window_data_width": -1}})";
    }
    SettingsStore s;
    ASSERT_TRUE(s.load(path.string()));
    const auto& w = s.data().window;
    EXPECT_FALSE(w);
    EXPECT_LE(w.at.rect.x, 1000000);
    EXPECT_LE(w.at.rect.h, 1000000);
    EXPECT_FLOAT_EQ(w.at.scale, 1.0f);
    EXPECT_FLOAT_EQ(w.docking_scale, 1.0f);
    EXPECT_FLOAT_EQ(w.data_width, 0.0f);
    std::filesystem::remove(path);
}

TEST(SettingsFile, AFileRemovedHereDoesNotComeBack)
{
    const auto    path = std::filesystem::temp_directory_path() / "spectra_settings_forget.json";
    SettingsStore first;
    first.data_mut().recent_files = {"/a.csv", "/b.csv"};
    ASSERT_TRUE(first.save(path.string()));
    SettingsStore s;
    ASSERT_TRUE(s.load(path.string()));
    s.data_mut().recent_files = {"/b.csv"};
    ASSERT_TRUE(s.save());
    SettingsStore disk;
    ASSERT_TRUE(disk.load(path.string()));
    EXPECT_EQ(disk.data().recent_files, (std::vector<std::string>{"/b.csv"}));
    std::filesystem::remove(path);
}

#ifdef __linux__
// /dev/full takes the open and refuses the bytes, like a full disk.
TEST(SettingsFile, AFullDiskKeepsTheOldFileAndIsReported)
{
    const auto path = std::filesystem::temp_directory_path() / "spectra_settings_full.json";
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + ".tmp");
    SettingsStore s;
    s.data_mut().default_theme = "light";
    ASSERT_TRUE(s.save(path.string()));
    ASSERT_TRUE(s.load(path.string()));

    std::filesystem::create_symlink("/dev/full", path.string() + ".tmp");
    s.data_mut().default_theme = "night";
    EXPECT_FALSE(s.save());
    EXPECT_FALSE(s.take_save_error().empty());
    EXPECT_TRUE(s.take_save_error().empty());

    SettingsStore disk;
    ASSERT_TRUE(disk.load(path.string()));
    EXPECT_EQ(disk.data().default_theme, "light");
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + ".tmp");
}

TEST(SettingsFile, ALinkedFileStaysALink)
{
    namespace fs    = std::filesystem;
    const auto real = fs::temp_directory_path() / "spectra_settings_real.json";
    const auto link = fs::temp_directory_path() / "spectra_settings_link.json";
    fs::remove(real);
    fs::remove(link);
    SettingsStore s;
    ASSERT_TRUE(s.save(real.string()));
    fs::create_symlink(real, link);
    s.data_mut().default_theme = "light";
    ASSERT_TRUE(s.save(link.string()));
    EXPECT_TRUE(fs::is_symlink(link));
    SettingsStore disk;
    ASSERT_TRUE(disk.load(real.string()));
    EXPECT_EQ(disk.data().default_theme, "light");
    fs::remove(link);
    fs::remove(real);
}
#endif
