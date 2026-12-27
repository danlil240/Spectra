// test_px4_ulog_sorting.cpp — PX4 viewer topic / parameter ordering, driven
// through the real ULogFilePanel and Dear ImGui on the committed ULog fixture
// tests/data/ulog/px4_fixture.ulg (regenerate with make_px4_fixture.py).
//
// The Parameters table is click-to-sort: the test clicks its column headers
// with synthesized mouse events (no display or GPU needed) and asserts the
// row order the panel draws after each click.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "ui/theme/theme.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "px4_event_log.hpp"
#include "ulog_builder.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef SPECTRA_SOURCE_DIR
    #define SPECTRA_SOURCE_DIR "."
#endif

namespace fs = std::filesystem;
using namespace spectra::px4;

namespace
{

std::string fixture_path()
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
}

// Parameter names in the fixture's file order (see make_px4_fixture.py).
const std::vector<std::string> kFileOrder = {"MC_ROLL_P",
                                             "SYS_AUTOSTART",
                                             "BAT_LOW_THR",
                                             "COM_ARM_WO_GPS",
                                             "MPC_XY_VEL_MAX",
                                             "SYS_HAS_MAG",
                                             "MC_PITCH_P",
                                             "EKF2_GPS_DELAY"};

std::vector<std::string> names_in(const ULogReader& reader, const std::vector<size_t>& order)
{
    std::vector<std::string> out;
    for (size_t i : order)
        out.push_back(i < reader.parameters().size() ? reader.parameters()[i].key : "<bad>");
    return out;
}

// Headless Dear ImGui driver for one ULogFilePanel.
class PanelDriver
{
   public:
    explicit PanelDriver(ULogFilePanel& panel, float width = 880.0f) : panel_(panel), width_(width)
    {
        ctx_           = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(900.0f, 700.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        frame();
        frame();
    }
    ~PanelDriver() { ImGui::DestroyContext(ctx_); }

    PanelDriver(const PanelDriver&)            = delete;
    PanelDriver& operator=(const PanelDriver&) = delete;

    // @p text, if given, gets the text the frame draws.
    void frame(ImVec2 mouse = ImVec2(-1.0f, -1.0f), bool down = false, std::string* text = nullptr)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        ImGui::NewFrame();
        if (text)
            ImGui::LogToBuffer();
        // Dock the panel into a host dockspace, as spectra-px4's layout does:
        // a floating panel is treated as torn off and moved to an OS window.
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(width_, 680.0f), ImGuiCond_Always);
        ImGui::Begin(
            "Px4TestHost",
            nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        const ImGuiID dockspace = ImGui::GetID("Px4TestDockspace");
        ImGui::DockSpace(dockspace);
        ImGui::End();
        ImGui::SetNextWindowDockID(dockspace, ImGuiCond_Always);
        panel_.draw();
        if (text)
        {
            *text = GImGui->LogBuffer.c_str();
            ImGui::LogFinish();
        }
        ImGui::Render();
    }

    // Press and release the left button at `p`, then settle one frame.
    void click(ImVec2 p)
    {
        frame(p, false);
        frame(p, true);
        frame(p, false);
        frame();
    }

    // Centre of the tab named `label` in the panel's tab bar (NaN if absent).
    ImVec2 tab_center(const char* label) const
    {
        ImGuiContext& g = *GImGui;
        for (int i = 0; i < g.TabBars.GetMapSize(); ++i)
        {
            ImGuiTabBar* bar = g.TabBars.TryGetMapData(i);
            if (!bar)
                continue;
            for (ImGuiTabItem& tab : bar->Tabs)
            {
                if (std::strcmp(ImGui::TabBarGetTabName(bar, &tab), label) != 0)
                    continue;
                const float x = bar->BarRect.Min.x + tab.Offset - bar->ScrollingAnim;
                return ImVec2(x + tab.Width * 0.5f,
                              (bar->BarRect.Min.y + bar->BarRect.Max.y) * 0.5f);
            }
        }
        return ImVec2(NAN, NAN);
    }

    // The sortable table drawn in the last frame (the Parameters table).
    ImGuiTable* sortable_table() const
    {
        ImGuiContext& g = *GImGui;
        for (int i = 0; i < g.Tables.GetMapSize(); ++i)
        {
            ImGuiTable* t = g.Tables.TryGetMapData(i);
            if (t && (t->Flags & ImGuiTableFlags_Sortable) && t->LastFrameActive == g.FrameCount)
                return t;
        }
        return nullptr;
    }

    // Centre of column `col`'s header cell in the sortable table.
    ImVec2 header_center(int col) const
    {
        ImGuiTable* t = sortable_table();
        if (!t || col >= t->ColumnsCount)
            return ImVec2(NAN, NAN);
        const ImGuiTableColumn& c = t->Columns[col];
        return ImVec2((c.MinX + c.MaxX) * 0.5f, t->OuterRect.Min.y + ImGui::GetFontSize() * 0.6f);
    }

    // Current (column, ascending) sort state of the sortable table.
    bool sort_state(int& column, bool& ascending) const
    {
        ImGuiTable* t = sortable_table();
        if (!t)
            return false;
        for (int n = 0; n < t->ColumnsCount; ++n)
        {
            const ImGuiTableColumn& c = t->Columns[n];
            if (c.SortOrder == 0)
            {
                column    = n;
                ascending = c.SortDirection == ImGuiSortDirection_Ascending;
                return true;
            }
        }
        return false;
    }

    void open_parameters_tab()
    {
        ASSERT_TRUE(panel_.detach_controller().is_docked()) << "panel left the dockspace";
        const ImVec2 p = tab_center("Parameters");
        ASSERT_FALSE(std::isnan(p.x)) << "Parameters tab not found";
        click(p);
        ASSERT_NE(sortable_table(), nullptr)
            << "Parameters table not drawn after selecting its tab";
    }

   private:
    ULogFilePanel& panel_;
    float          width_;
    ImGuiContext*  ctx_ = nullptr;
};

class Px4UlogSortingTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ASSERT_TRUE(fs::exists(fixture_path())) << fixture_path();
        ASSERT_TRUE(log_.open(fixture_path())) << log_.last_error();
        // The panel reads its colours from the theme, as it does in the app.
        spectra::ui::ThemeManager::set_current(&theme_);
    }

    void TearDown() override { spectra::ui::ThemeManager::set_current(nullptr); }

    spectra::ui::ThemeManager    theme_;
    spectra::logs::ULogLogReader log_;
    const ULogReader&            reader_ = log_.ulog();
    const Px4LogFields           fields_{log_};
};

}   // namespace

// The fixture is a real ULog the reader parses completely.
TEST_F(Px4UlogSortingTest, FixtureParsesWithExpectedContent)
{
    ASSERT_EQ(reader_.parameters().size(), kFileOrder.size());
    std::vector<std::string> keys;
    for (const auto& p : reader_.parameters())
        keys.push_back(p.key);
    EXPECT_EQ(keys, kFileOrder) << "parameters() keeps the file order";

    EXPECT_EQ(reader_.topic_count(), 3u);
    EXPECT_EQ(reader_.info_string("sys_name"), "PX4");
    EXPECT_EQ(reader_.log_messages().size(), 3u);

    const auto* bat = reader_.data_for("battery_status");
    ASSERT_NE(bat, nullptr);
    ASSERT_EQ(bat->rows.size(), 10u);
    ASSERT_NE(bat->format, nullptr);
    const auto& fields  = bat->format->fields;
    const auto  voltage = std::find_if(fields.begin(),
                                      fields.end(),
                                      [](const auto& f) { return f.name == "voltage_v"; });
    ASSERT_NE(voltage, fields.end());
    EXPECT_FLOAT_EQ(bat->rows[0].field_at<float>(voltage->offset), 16.0f);
    EXPECT_NEAR(bat->rows[9].field_at<float>(voltage->offset), 15.1f, 1e-5f);
    EXPECT_EQ(bat->rows[9].timestamp_us - bat->rows[0].timestamp_us, 900000u);   // 10 Hz
}

// Topic tree: topics alphabetical, fields in format order, arrays expanded.
TEST_F(Px4UlogSortingTest, TopicTreeOrder)
{
    EXPECT_EQ(fields_.available_topics(),
              (std::vector<std::string>{"battery_status", "sensor_combined", "vehicle_attitude"}));
    EXPECT_EQ(fields_.topic_fields("vehicle_attitude"),
              (std::vector<std::string>{"q[0]",
                                        "q[1]",
                                        "q[2]",
                                        "q[3]",
                                        // Computed from q; listed after the logged fields.
                                        "roll_deg",
                                        "pitch_deg",
                                        "yaw_deg"}));
    EXPECT_EQ(fields_.topic_fields("sensor_combined"),
              (std::vector<std::string>{"gyro_rad[0]", "gyro_rad[1]", "gyro_rad[2]"}));
}

// Clicking the Parameters headers re-sorts the rows the panel draws.
TEST_F(Px4UlogSortingTest, ClickToSortParametersTable)
{
    ULogFilePanel panel(reader_, fields_);
    PanelDriver   ui(panel);
    ui.open_parameters_tab();
    if (HasFatalFailure())
        return;

    int  col = -1;
    bool asc = false;

    // Default: Name ascending.
    ASSERT_TRUE(ui.sort_state(col, asc));
    EXPECT_EQ(col, 0);
    EXPECT_TRUE(asc);
    EXPECT_EQ(names_in(reader_, panel.parameter_row_order()),
              (std::vector<std::string>{"BAT_LOW_THR",
                                        "COM_ARM_WO_GPS",
                                        "EKF2_GPS_DELAY",
                                        "MC_PITCH_P",
                                        "MC_ROLL_P",
                                        "MPC_XY_VEL_MAX",
                                        "SYS_AUTOSTART",
                                        "SYS_HAS_MAG"}));

    // Name again: descending.
    ui.click(ui.header_center(0));
    ASSERT_TRUE(ui.sort_state(col, asc));
    EXPECT_EQ(col, 0);
    EXPECT_FALSE(asc);
    EXPECT_EQ(names_in(reader_, panel.parameter_row_order()),
              (std::vector<std::string>{"SYS_HAS_MAG",
                                        "SYS_AUTOSTART",
                                        "MPC_XY_VEL_MAX",
                                        "MC_ROLL_P",
                                        "MC_PITCH_P",
                                        "EKF2_GPS_DELAY",
                                        "COM_ARM_WO_GPS",
                                        "BAT_LOW_THR"}));

    // Value: ascending, numeric across float and int32; ties keep file order.
    ui.click(ui.header_center(2));
    ASSERT_TRUE(ui.sort_state(col, asc));
    EXPECT_EQ(col, 2);
    EXPECT_TRUE(asc);
    EXPECT_EQ(names_in(reader_, panel.parameter_row_order()),
              (std::vector<std::string>{"BAT_LOW_THR",        // 0.15
                                        "COM_ARM_WO_GPS",     // 1 (file index 3)
                                        "SYS_HAS_MAG",        // 1 (file index 5)
                                        "MC_ROLL_P",          // 6.5 (file index 0)
                                        "MC_PITCH_P",         // 6.5 (file index 6)
                                        "MPC_XY_VEL_MAX",     // 12
                                        "EKF2_GPS_DELAY",     // 110
                                        "SYS_AUTOSTART"}));   // 4001

    // Value again: descending; ties still in file order (stable).
    ui.click(ui.header_center(2));
    ASSERT_TRUE(ui.sort_state(col, asc));
    EXPECT_EQ(col, 2);
    EXPECT_FALSE(asc);
    EXPECT_EQ(names_in(reader_, panel.parameter_row_order()),
              (std::vector<std::string>{"SYS_AUTOSTART",
                                        "EKF2_GPS_DELAY",
                                        "MPC_XY_VEL_MAX",
                                        "MC_ROLL_P",
                                        "MC_PITCH_P",
                                        "COM_ARM_WO_GPS",
                                        "SYS_HAS_MAG",
                                        "BAT_LOW_THR"}));

    // Type, once its column is shown: "float" before "int32", file order
    // within a type.
    EXPECT_FALSE(ui.sortable_table()->Columns[1].IsEnabled);
    ui.sortable_table()->Columns[1].IsUserEnabledNextFrame = true;
    ui.frame();
    ui.frame();
    ui.click(ui.header_center(1));
    ASSERT_TRUE(ui.sort_state(col, asc));
    EXPECT_EQ(col, 1);
    EXPECT_TRUE(asc);
    EXPECT_EQ(names_in(reader_, panel.parameter_row_order()),
              (std::vector<std::string>{"MC_ROLL_P",
                                        "BAT_LOW_THR",
                                        "MPC_XY_VEL_MAX",
                                        "MC_PITCH_P",
                                        "EKF2_GPS_DELAY",
                                        "SYS_AUTOSTART",
                                        "COM_ARM_WO_GPS",
                                        "SYS_HAS_MAG"}));
}

// Re-opening the same path after the log changed on disk re-sorts with the
// new values (the cached order must not outlive the parameter set it indexes).
TEST_F(Px4UlogSortingTest, ReopeningChangedLogResorts)
{
    const fs::path tmp = fs::temp_directory_path() / "spectra_px4_sort_reopen.ulg";
    fs::copy_file(fixture_path(), tmp, fs::copy_options::overwrite_existing);
    ASSERT_TRUE(log_.open(tmp.string()));

    ULogFilePanel panel(reader_, fields_);
    PanelDriver   ui(panel);
    ui.open_parameters_tab();
    if (HasFatalFailure())
        return;
    ui.click(ui.header_center(2));   // Value ascending
    ASSERT_EQ(names_in(reader_, panel.parameter_row_order()).front(), "BAT_LOW_THR");

    // Rewrite BAT_LOW_THR's value in place (0.15 -> 9000) and reopen the same path.
    {
        std::vector<char> bytes;
        {
            std::ifstream in(tmp, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        const std::string key = "float BAT_LOW_THR";
        auto              it  = std::search(bytes.begin(), bytes.end(), key.begin(), key.end());
        ASSERT_NE(it, bytes.end());
        const float v = 9000.0f;
        std::memcpy(&*(it + static_cast<std::ptrdiff_t>(key.size())), &v, sizeof(v));
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    ASSERT_TRUE(log_.open(tmp.string()));
    ui.frame();
    ui.frame();

    const auto order = names_in(reader_, panel.parameter_row_order());
    ASSERT_EQ(order.size(), kFileOrder.size());
    EXPECT_EQ(order.front(), "COM_ARM_WO_GPS");
    EXPECT_EQ(order.back(), "BAT_LOW_THR") << "9000 now sorts last by value";

    std::error_code ec;
    fs::remove(tmp, ec);
}

// A comparison adds rows that only the other log has: they count, and are not
// taken for parameters of this one.
TEST_F(Px4UlogSortingTest, ParametersOfBothLogsAreCounted)
{
    const std::string path = (fs::temp_directory_path() / "spectra_px4_other_params.ulg").string();
    ULogBuilder       builder;
    builder.add_param_float("MC_ROLL_P", 7.0f);
    builder.add_param_float("ONLY_THERE_A", 1.0f);
    builder.add_param_float("ONLY_THERE_B", 2.0f);
    builder.write_to_file(path);
    spectra::logs::ULogLogReader other;
    ASSERT_TRUE(other.open(path)) << other.last_error();
    const Px4LogFields other_fields(other);

    ULogFilePanel panel(reader_, fields_);
    panel.set_comparison(&other.ulog(), &other_fields, "other");
    PanelDriver ui(panel);
    ui.open_parameters_tab();
    if (HasFatalFailure())
        return;
    std::string text;
    ui.frame(ImVec2(-1.0f, -1.0f), false, &text);
    EXPECT_NE(text.find("10 parameters: 8 here, 2 only in the other log"), std::string::npos)
        << text;

    ParamFilter filter;
    filter.text = "ONLY_THERE";
    panel.set_parameter_filter(filter);
    ui.frame(ImVec2(-1.0f, -1.0f), false, &text);
    EXPECT_NE(text.find("Showing 2 of 10 parameters"), std::string::npos) << text;
    fs::remove(path);
}

// In a docked panel of 340 pixels a table leaves 100 to the text of a message.
TEST_F(Px4UlogSortingTest, MessagesWrapInANarrowPanel)
{
    const std::string path = (fs::temp_directory_path() / "spectra_px4_messages.ulg").string();
    std::string       lengthy;
    for (int i = 0; i < 40; ++i)
        lengthy += "Preflight ";   // 400 characters of 7 pixels
    ULogBuilder builder;
    builder.add_log_message('3', 1'000'000, "[commander] " + lengthy);
    builder.add_log_message('6', 2'000'000, "Armed");
    builder.write_to_file(path);
    spectra::logs::ULogLogReader log;
    ASSERT_TRUE(log.open(path)) << log.last_error();
    const Px4LogFields fields(log);

    ULogFilePanel       panel(log.ulog(), fields);
    std::vector<double> seeks;
    bool                zoomed = false;
    panel.set_seek_callback(
        [&](double t, bool zoom)
        {
            seeks.push_back(t);
            zoomed = zoomed || zoom;
        });
    PanelDriver  ui(panel, 340.0f);
    const ImVec2 tab = ui.tab_center("Messages");
    ASSERT_LT(tab.x, 340.0f) << "every tab is in view";
    ui.click(tab);

    ImGuiWindow* list = nullptr;
    for (ImGuiWindow* w : GImGui->Windows)
        if (w->Active && std::strstr(w->Name, "LogList"))
            list = w;
    ASSERT_NE(list, nullptr);
    // 280 pixels hold 4 of the words: ten lines and the one of the time, where
    // the module stands too.
    const float line = ImGui::GetTextLineHeight();
    const float x    = list->Pos.x + 100.0f;
    const float y    = list->DC.CursorStartPos.y;
    ui.click(ImVec2(x, y + line * 9.5f));
    EXPECT_EQ(seeks, (std::vector<double>{1.0}));
    EXPECT_FALSE(zoomed);
    ui.click(ImVec2(x, y + line * 9.5f));   // soon after the first: a double-click
    EXPECT_TRUE(zoomed);
    std::string text;
    ui.frame(ImVec2(-1.0f, -1.0f), false, &text);
    EXPECT_NE(text.find("[commander]"), std::string::npos) << text;
    EXPECT_GT(list->ContentSize.y, line * 12.0f);
    EXPECT_LE(list->ContentSize.x, list->Size.x);
    fs::remove(path);
}

// PX4 events are in the list like the texts.  When they cannot be read the tab says why.
TEST_F(Px4UlogSortingTest, MessagesTabListsTheEventsOfTheLog)
{
    using namespace px4_test;
    const std::string path  = (fs::temp_directory_path() / "spectra_px4_event_tab.ulg").string();
    const std::string whole = xz_stored(kEvents);
    for (const std::string& dictionary : {whole, whole.substr(0, whole.size() / 2)})
    {
        ULogBuilder builder;
        define_events(builder, dictionary);
        builder.add_log_message('4', 2'000'100, "[failsafe] Failsafe activated\t");
        add_event(builder, 2'000'000, kLowBatteryLevel, event_levels(6, 4));
        builder.add_log_message('6', 3'000'000, "[logger] closed");
        builder.write_to_file(path);
        spectra::logs::ULogLogReader log;
        ASSERT_TRUE(log.open(path)) << log.last_error();
        const Px4LogFields fields(log);
        for (const float width : {880.0f, 340.0f})
        {
            ULogFilePanel panel(log.ulog(), fields);
            PanelDriver   ui(panel, width);
            ui.click(ui.tab_center("Messages"));
            std::string text;
            ui.frame(ImVec2(-1.0f, -1.0f), false, &text);
            const auto shows     = [&](const char* what) { return text.find(what) != text.npos; };
            const bool whole_one = dictionary == whole;
            EXPECT_EQ(shows("Low battery level, return advised"), whole_one) << text;
            EXPECT_EQ(shows("Failsafe activated"), !whole_one) << text;
            // Why the events are missing.
            EXPECT_EQ(shows("events in this log are damaged"), !whole_one) << text;
            EXPECT_TRUE(shows("[failsafe]") && shows("closed")) << text;
        }
    }
    fs::remove(path);
}

// The Logs panel filters the tree with its own search box: the message for "no
// match" names that text, not the panel's own (hidden, empty) filter box.
TEST_F(Px4UlogSortingTest, NoMatchMessageNamesTheOuterSearchText)
{
    ULogFilePanel panel(reader_, fields_);
    panel.set_external_filter("NoSuchTopic");
    PanelDriver ui(panel);

    std::string text;
    ui.frame(ImVec2(-1.0f, -1.0f), false, &text);

    EXPECT_NE(text.find("No topics or fields match \"NoSuchTopic\"."), std::string::npos) << text;
    EXPECT_EQ(text.find("Every topic in this log is empty."), std::string::npos) << text;
}
