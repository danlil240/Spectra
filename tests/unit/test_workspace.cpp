#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>

#include "ui/workspace/workspace.hpp"

using namespace spectra;

// ─── WorkspaceData defaults ──────────────────────────────────────────────────

TEST(WorkspaceData, DefaultValues)
{
    WorkspaceData data;
    EXPECT_EQ(data.version, WorkspaceData::FORMAT_VERSION);
    EXPECT_EQ(data.theme_name, "night");
    EXPECT_EQ(data.active_figure_index, 0u);
    EXPECT_EQ(data.panels.inspector_visible, std::nullopt);
    EXPECT_FLOAT_EQ(data.panels.inspector_width, 320.0f);
    EXPECT_EQ(data.panels.nav_rail_expanded, std::nullopt);
    EXPECT_TRUE(data.figures.empty());
}

// ─── Serialization round-trip ────────────────────────────────────────────────

class WorkspaceTest : public ::testing::Test
{
   protected:
    std::string tmp_path;

    void SetUp() override
    {
        tmp_path =
            (std::filesystem::temp_directory_path() / "spectra_test_workspace.spectra").string();
    }

    void TearDown() override { std::remove(tmp_path.c_str()); }

    WorkspaceData make_sample_data()
    {
        WorkspaceData data;
        data.theme_name               = "light";
        data.active_figure_index      = 1;
        data.panels.inspector_visible = false;
        data.panels.inspector_width   = 400.0f;
        data.panels.nav_rail_expanded = true;

        WorkspaceData::FigureState fig;
        fig.title     = "Test Figure";
        fig.width     = 1920;
        fig.height    = 1080;
        fig.grid_rows = 2;
        fig.grid_cols = 3;

        WorkspaceData::AxisState ax;
        ax.x_min        = -5.0f;
        ax.x_max        = 5.0f;
        ax.y_min        = -1.0f;
        ax.y_max        = 1.0f;
        ax.auto_fit     = false;
        ax.grid_visible = true;
        ax.x_label      = "Time (s)";
        ax.y_label      = "Amplitude";
        ax.title        = "Signal";
        fig.axes.push_back(ax);

        WorkspaceData::SeriesState ser;
        ser.name        = "sin(x)";
        ser.type        = "line";
        ser.color_r     = 0.3f;
        ser.color_g     = 0.5f;
        ser.color_b     = 0.8f;
        ser.color_a     = 1.0f;
        ser.line_width  = 3.0f;
        ser.visible     = true;
        ser.point_count = 1000;
        fig.series.push_back(ser);

        data.figures.push_back(fig);
        return data;
    }
};

TEST(WorkspaceData, PanelsAreOnlySetWhenTheFileSaysSo)
{
    WorkspaceData data;
    data.panels.inspector_visible = true;   // of the file loaded before
    data.panels.nav_rail_expanded = true;
    ASSERT_TRUE(Workspace::deserialize_json(R"({"version": 4, "figures": []})", data));
    EXPECT_EQ(data.panels.inspector_visible, std::nullopt);
    EXPECT_EQ(data.panels.nav_rail_expanded, std::nullopt);
    // Saved again, it still does not say.
    const std::string again = Workspace::serialize_json(data);
    EXPECT_EQ(again.find("inspector_visible"), std::string::npos);
    EXPECT_EQ(again.find("nav_rail_expanded"), std::string::npos);

    const auto read = [](const std::string& panels)
    {
        WorkspaceData out;
        EXPECT_TRUE(Workspace::deserialize_json(
            R"({"version": 4, "panels": {)" + panels + R"(}, "figures": []})",
            out));
        return out.panels;
    };
    EXPECT_EQ(read(R"("inspector_visible": true)").inspector_visible, true);
    EXPECT_EQ(read(R"("inspector_visible": true)").nav_rail_expanded, std::nullopt);
    EXPECT_EQ(read(R"("inspector_visible": false)").inspector_visible, false);
    EXPECT_EQ(read(R"("inspector_visible": null)").inspector_visible, std::nullopt);
    EXPECT_EQ(read(R"("nav_rail_expanded": true)").nav_rail_expanded, true);
    EXPECT_EQ(read(R"("nav_rail_expanded": false)").nav_rail_expanded, false);
}

TEST_F(WorkspaceTest, SaveAndLoadRoundTrip)
{
    auto original = make_sample_data();
    ASSERT_TRUE(Workspace::save(tmp_path, original));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));

    EXPECT_EQ(loaded.version, original.version);
    EXPECT_EQ(loaded.theme_name, "light");
    EXPECT_EQ(loaded.active_figure_index, 1u);
    EXPECT_EQ(loaded.panels.inspector_visible, false);
    EXPECT_FLOAT_EQ(loaded.panels.inspector_width, 400.0f);
    EXPECT_EQ(loaded.panels.nav_rail_expanded, true);

    ASSERT_EQ(loaded.figures.size(), 1u);
    const auto& fig = loaded.figures[0];
    EXPECT_EQ(fig.title, "Test Figure");
    EXPECT_EQ(fig.width, 1920u);
    EXPECT_EQ(fig.height, 1080u);
    EXPECT_EQ(fig.grid_rows, 2);
    EXPECT_EQ(fig.grid_cols, 3);

    ASSERT_EQ(fig.axes.size(), 1u);
    const auto& ax = fig.axes[0];
    EXPECT_FLOAT_EQ(ax.x_min, -5.0f);
    EXPECT_FLOAT_EQ(ax.x_max, 5.0f);
    EXPECT_FLOAT_EQ(ax.y_min, -1.0f);
    EXPECT_FLOAT_EQ(ax.y_max, 1.0f);
    EXPECT_FALSE(ax.auto_fit);
    EXPECT_TRUE(ax.grid_visible);
    EXPECT_EQ(ax.x_label, "Time (s)");
    EXPECT_EQ(ax.y_label, "Amplitude");
    EXPECT_EQ(ax.title, "Signal");

    ASSERT_EQ(fig.series.size(), 1u);
    const auto& ser = fig.series[0];
    EXPECT_EQ(ser.name, "sin(x)");
    EXPECT_EQ(ser.type, "line");
    EXPECT_NEAR(ser.color_r, 0.3f, 0.01f);
    EXPECT_NEAR(ser.color_g, 0.5f, 0.01f);
    EXPECT_NEAR(ser.color_b, 0.8f, 0.01f);
    EXPECT_TRUE(ser.visible);
}

TEST_F(WorkspaceTest, SaveCreatesFile)
{
    auto data = make_sample_data();
    ASSERT_TRUE(Workspace::save(tmp_path, data));
    EXPECT_TRUE(std::filesystem::exists(tmp_path));
    EXPECT_GT(std::filesystem::file_size(tmp_path), 0u);
}

TEST_F(WorkspaceTest, LoadNonExistentReturnsFalse)
{
    WorkspaceData data;
    EXPECT_FALSE(Workspace::load("/nonexistent/path/workspace.spectra", data));
}

TEST_F(WorkspaceTest, LoadEmptyFileReturnsFalse)
{
    std::ofstream(tmp_path).close();   // Create empty file
    WorkspaceData data;
    EXPECT_FALSE(Workspace::load(tmp_path, data));
}

TEST_F(WorkspaceTest, SaveToInvalidPathReturnsFalse)
{
    auto data = make_sample_data();
    EXPECT_FALSE(Workspace::save("/nonexistent/dir/workspace.spectra", data));
}

TEST_F(WorkspaceTest, MultipleFigures)
{
    WorkspaceData data;
    data.figures.resize(3);
    data.figures[0].title = "Fig A";
    data.figures[1].title = "Fig B";
    data.figures[2].title = "Fig C";

    ASSERT_TRUE(Workspace::save(tmp_path, data));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));
    ASSERT_EQ(loaded.figures.size(), 3u);
    EXPECT_EQ(loaded.figures[0].title, "Fig A");
    EXPECT_EQ(loaded.figures[1].title, "Fig B");
    EXPECT_EQ(loaded.figures[2].title, "Fig C");
}

TEST_F(WorkspaceTest, EmptyFiguresArray)
{
    WorkspaceData data;
    // No figures
    ASSERT_TRUE(Workspace::save(tmp_path, data));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));
    EXPECT_TRUE(loaded.figures.empty());
}

TEST_F(WorkspaceTest, SpecialCharactersInStrings)
{
    WorkspaceData              data;
    WorkspaceData::FigureState fig;
    fig.title = "Test \"quoted\" figure";

    WorkspaceData::AxisState ax;
    ax.x_label = "Time\\n(seconds)";
    fig.axes.push_back(ax);
    data.figures.push_back(fig);

    ASSERT_TRUE(Workspace::save(tmp_path, data));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));
    ASSERT_EQ(loaded.figures.size(), 1u);
    // JSON escaping should preserve the content
    EXPECT_FALSE(loaded.figures[0].title.empty());
}

// The reader finds the objects of an array by their braces: those in a text do
// not count.
TEST_F(WorkspaceTest, BracesInTextsKeepEveryObject)
{
    for (const std::string text : {"set {x", "set x}", "}{", "a \"{\" b", "[1", "2]"})
    {
        SCOPED_TRACE(text);
        WorkspaceData data;
        for (int f = 0; f < 2; ++f)
        {
            WorkspaceData::FigureState fig;
            fig.title            = text;
            fig.custom_tab_title = "tab " + std::to_string(f);
            for (int i = 0; i < 2; ++i)
            {
                WorkspaceData::AxisState ax;
                ax.x_label = text;
                ax.title   = "axes " + std::to_string(i);
                fig.axes.push_back(ax);
                WorkspaceData::SeriesState ser;
                ser.name       = text;
                ser.type       = "line";
                ser.line_width = static_cast<float>(i + 1);
                fig.series.push_back(ser);
            }
            data.figures.push_back(fig);
        }
        OverlaySnapshot::AnnotationEntry note;
        note.text = text;
        data.interaction.annotations.assign(2, note);

        WorkspaceData loaded;
        ASSERT_TRUE(Workspace::deserialize_json(Workspace::serialize_json(data), loaded));
        ASSERT_EQ(loaded.figures.size(), 2u);
        for (int f = 0; f < 2; ++f)
        {
            const auto& fig = loaded.figures[f];
            EXPECT_EQ(fig.title, text);
            EXPECT_EQ(fig.custom_tab_title, "tab " + std::to_string(f));
            ASSERT_EQ(fig.axes.size(), 2u);
            ASSERT_EQ(fig.series.size(), 2u);
            for (int i = 0; i < 2; ++i)
            {
                EXPECT_EQ(fig.axes[i].x_label, text);
                EXPECT_EQ(fig.axes[i].title, "axes " + std::to_string(i));
                EXPECT_EQ(fig.series[i].name, text);
                EXPECT_FLOAT_EQ(fig.series[i].line_width, static_cast<float>(i + 1));
            }
        }
        ASSERT_EQ(loaded.interaction.annotations.size(), 2u);
        EXPECT_EQ(loaded.interaction.annotations[1].text, text);
    }
}

// The quote after an escaped backslash ends the text.
TEST_F(WorkspaceTest, TextsMayEndWithABackslash)
{
    for (const std::string text : {"\\", "D:\\", "two\\\\", "quote\\\""})
    {
        SCOPED_TRACE(text);
        WorkspaceData              data;
        WorkspaceData::FigureState fig;
        fig.title = text;
        WorkspaceData::AxisState ax;
        ax.y_label = text;
        fig.axes.push_back(ax);
        data.figures.push_back(fig);
        data.last_export_dir = text;

        WorkspaceData loaded;
        ASSERT_TRUE(Workspace::deserialize_json(Workspace::serialize_json(data), loaded));
        ASSERT_EQ(loaded.figures.size(), 1u);
        EXPECT_EQ(loaded.figures[0].title, text);
        ASSERT_EQ(loaded.figures[0].axes.size(), 1u);
        EXPECT_EQ(loaded.figures[0].axes[0].y_label, text);
        EXPECT_EQ(loaded.last_export_dir, text);
    }
}

// ─── Paths ───────────────────────────────────────────────────────────────────

TEST(WorkspacePaths, DefaultPathNotEmpty)
{
    std::string path = Workspace::default_path();
    EXPECT_FALSE(path.empty());
    EXPECT_NE(path.find("spectra"), std::string::npos);
}

TEST(WorkspacePaths, AutosavePathNotEmpty)
{
    std::string path = Workspace::autosave_path();
    EXPECT_FALSE(path.empty());
    EXPECT_NE(path.find("spectra"), std::string::npos);
}

// ─── JSON format ─────────────────────────────────────────────────────────────

TEST_F(WorkspaceTest, OutputIsValidJson)
{
    auto data = make_sample_data();
    ASSERT_TRUE(Workspace::save(tmp_path, data));

    std::ifstream file(tmp_path);
    std::string   content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    // Basic JSON structure checks
    EXPECT_EQ(content.front(), '{');
    EXPECT_NE(content.find("\"version\""), std::string::npos);
    EXPECT_NE(content.find("\"figures\""), std::string::npos);
    EXPECT_NE(content.find("\"theme_name\""), std::string::npos);
}

// ─── last_export_dir ─────────────────────────────────────────────────────────

TEST_F(WorkspaceTest, LastExportDirRoundTrip)
{
    WorkspaceData original   = make_sample_data();
    original.last_export_dir = "/tmp/exports";
    ASSERT_TRUE(Workspace::save(tmp_path, original));

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));
    EXPECT_EQ(loaded.last_export_dir, "/tmp/exports");
}

TEST_F(WorkspaceTest, LastExportDirBackwardCompat)
{
    // Minimal workspace JSON that does NOT contain "last_export_dir".
    // Simulates a workspace saved by an older version of Spectra.
    const std::string minimal_json =
        R"({"version": 4, "theme_name": "night", "active_figure_index": 0,)"
        R"( "panels": {"inspector_visible": true, "inspector_width": 320.0, "nav_rail_expanded": false},)"
        R"( "figures": [], "interaction": {"crosshair_enabled": false, "tooltip_enabled": true,)"
        R"( "markers": [], "annotations": []}, "undo_count": 0, "redo_count": 0,)"
        R"( "axis_link_state": "", "transforms": [], "shortcut_overrides": [],)"
        R"( "timeline": {"playhead": 0, "duration": 10, "fps": 30, "loop_mode": 0,)"
        R"( "loop_start": 0, "loop_end": 0, "playing": false},)"
        R"( "plugin_state": "", "data_palette_name": "", "mode_transition_state": ""})";

    {
        std::ofstream f(tmp_path);
        f << minimal_json;
    }

    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(tmp_path, loaded));
    EXPECT_TRUE(loaded.last_export_dir.empty());
}
