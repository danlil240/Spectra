// test_window_file_drop_glfw.cpp — OS file drop end to end through GLFW.
//
// A windowed App installs WindowManager::glfw_drop_callback on its GLFW
// window.  The test fetches the callback GLFW actually holds for the window
// and calls it the way GLFW does for an OS drop, then steps the App and
// checks the dropped CSV opened as data: parsed into the column picker and,
// once plotted, a line series with the file's values.
//
// Needs an X display and a Vulkan device (registered under xvfb-run, label
// gpu); skips without them.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/export.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <GLFW/glfw3.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "render/backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"
#include "ui/workspace/workspace_document.hpp"

namespace fs = std::filesystem;
using namespace spectra;

namespace
{

void step(App& app, int frames)
{
    for (int i = 0; i < frames; ++i)
    {
        if (auto* s = app.session())
            s->redraw_tracker().mark_dirty("test");
        app.step();
    }
}

// Visual evidence: with SPECTRA_TEST_CAPTURE_DIR set, saves the window
// framebuffer as <dir>/<name>.png.  A no-op otherwise.
void capture(App& app, const std::string& name)
{
    const char* dir = std::getenv("SPECTRA_TEST_CAPTURE_DIR");
    if (!dir || !*dir || !app.backend())
        return;
    const uint32_t w = app.backend()->swapchain_width();
    const uint32_t h = app.backend()->swapchain_height();
    if (w == 0 || h == 0)
        return;
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    if (app.backend()->readback_framebuffer(px.data(), w, h))
        ImageExporter::write_png((fs::path(dir) / (name + ".png")).string(), px.data(), w, h);
}

// Calls the drop callback installed on `win`, as GLFW does for an OS drop.
bool glfw_drop(GLFWwindow* win, const std::vector<std::string>& paths)
{
    GLFWdropfun cb = glfwSetDropCallback(win, nullptr);
    glfwSetDropCallback(win, cb);
    if (!cb)
        return false;
    std::vector<const char*> c_paths;
    for (const auto& p : paths)
        c_paths.push_back(p.c_str());
    cb(win, static_cast<int>(c_paths.size()), c_paths.data());
    return true;
}

// Lines of all figures, as (label, y values).
std::vector<const LineSeries*> all_lines(App& app)
{
    std::vector<const LineSeries*> out;
    for (FigureId id : app.figure_registry().all_ids())
    {
        Figure* fig = app.figure_registry().get(id);
        if (!fig)
            continue;
        for (const auto& ax : fig->axes())
        {
            if (!ax)
                continue;
            for (const auto& s : ax->series())
                if (auto* l = dynamic_cast<const LineSeries*>(s.get()))
                    out.push_back(l);
        }
    }
    return out;
}

class GlfwFileDropTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!std::getenv("DISPLAY"))
            GTEST_SKIP() << "No X display";
        dir_ = fs::temp_directory_path() / "spectra_glfw_file_drop";
        fs::create_directories(dir_);
    }
    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    fs::path write(const std::string& name, const std::string& text)
    {
        const fs::path p = dir_ / name;
        std::ofstream(p) << text;
        return p;
    }

    fs::path dir_;
};

}   // namespace

TEST_F(GlfwFileDropTest, DroppedCsvOpensAndPlotsItsValues)
{
    const fs::path a = write("speed.csv", "t,speed,alt\n0,1.5,100\n1,2.5,110\n2,4.0,125\n");
    const fs::path b = write("second.csv", "x,y\n0,-1\n1,-2\n");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    ASSERT_NE(win, nullptr);
    step(app, 2);
    const size_t lines_before = all_lines(app).size();

    // One OS drop carrying two files.
    ASSERT_TRUE(glfw_drop(win, {a.string(), b.string()})) << "no GLFW drop callback installed";
    step(app, 2);
    capture(app, "glfw_drop_csv_column_picker");

    ImGuiIntegration& imgui = *ui->imgui_ui;
    ASSERT_TRUE(imgui.csv_dialog_open()) << "column picker not opened by the drop";
    EXPECT_EQ(imgui.csv_file_path(), a.string());
    EXPECT_TRUE(imgui.csv_error().empty()) << imgui.csv_error();
    const CsvData& data = imgui.csv_data();
    ASSERT_EQ(data.num_cols, 3u);
    ASSERT_EQ(data.num_rows, 3u);
    EXPECT_EQ(data.headers, (std::vector<std::string>{"t", "speed", "alt"}));
    EXPECT_EQ(data.columns[1], (std::vector<double>{1.5, 2.5, 4.0}));
    EXPECT_EQ(imgui.pending_csv_load_count(), 1u) << "second dropped file waits its turn";

    // Plot (the picker's "Plot" button): one line per selected y column.
    ASSERT_TRUE(imgui.plot_csv_selection());
    step(app, 2);
    capture(app, "glfw_drop_csv_plotted_then_second_file");
    auto lines = all_lines(app);
    ASSERT_EQ(lines.size(), lines_before + 2);
    const LineSeries* speed = nullptr;
    for (auto* l : lines)
        if (l->label() == "speed")
            speed = l;
    ASSERT_NE(speed, nullptr);
    ASSERT_EQ(speed->y_data().size(), 3u);
    EXPECT_FLOAT_EQ(speed->y_data()[2], 4.0f);
    EXPECT_DOUBLE_EQ(speed->x_offset() + speed->x_data()[2], 2.0);

    // The second file of the drop opens next.
    ASSERT_TRUE(imgui.csv_dialog_open());
    EXPECT_EQ(imgui.csv_file_path(), b.string());
    EXPECT_EQ(imgui.csv_data().columns[1], (std::vector<double>{-1.0, -2.0}));
    EXPECT_EQ(imgui.pending_csv_load_count(), 0u);
    app.shutdown_runtime();
}

// Seconds in one column and nanoseconds in another, as ROS writes its stamps.
TEST_F(GlfwFileDropTest, ACsvPlotsAgainstSecondsAndNanoseconds)
{
    const fs::path a = write("imu.csv",
                             "stamp.sec,stamp.nanosec,ax\n"
                             "1767000000,250000000,1\n1767000000,750000000,2\n1767000001,0,3\n");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);
    ImGuiIntegration& imgui  = *ui->imgui_ui;
    const auto        dialog = [&]() -> float
    {
        const ImGuiWindow* w = ImGui::FindWindowByName("###csv_dialog");
        return w ? w->Size.y : 0.0f;
    };
    const auto plotted = [&]() -> const LineSeries&
    {
        const LineSeries* last = nullptr;
        for (const auto* l : all_lines(app))
            if (l->label() == "ax")
                last = l;
        EXPECT_NE(last, nullptr);
        return *last;
    };

    ASSERT_TRUE(glfw_drop(win, {a.string()}));
    step(app, 3);
    ASSERT_TRUE(imgui.csv_dialog_open());
    const float plain = dialog();
    imgui.csv_picker().use_seconds_fraction();
    step(app, 3);
    capture(app, "csv_x_seconds_fraction");
    EXPECT_GE(dialog(), plain);
    ASSERT_TRUE(imgui.plot_csv_selection());
    step(app, 2);
    EXPECT_DOUBLE_EQ(plotted().x_offset() + plotted().x_at(1), 1767000000.75);
    EXPECT_NE(plotted().data_binding().find("xformula=stamp_sec + stamp_nanosec / 1e9"),
              std::string::npos)
        << plotted().data_binding();

    // A formula, plotted while it is still in the field.
    ASSERT_TRUE(glfw_drop(win, {a.string()}));
    step(app, 3);
    ASSERT_TRUE(imgui.csv_dialog_open());
    imgui.csv_picker().use_x_formula();
    imgui.csv_picker().edit_x_formula("stamp.sec");
    step(app, 3);
    capture(app, "csv_x_formula_error");
    EXPECT_FALSE(imgui.plot_csv_selection());
    ASSERT_TRUE(imgui.csv_dialog_open());
    imgui.csv_picker().edit_x_formula("stamp_sec - 1767000000 + stamp_nanosec / 1e9");
    step(app, 3);
    capture(app, "csv_x_formula");
    ASSERT_TRUE(imgui.plot_csv_selection());
    step(app, 2);
    EXPECT_DOUBLE_EQ(plotted().x_offset() + plotted().x_at(1), 0.75);
    app.shutdown_runtime();
}

// Undo of a CSV import left its empty subplots behind.
TEST_F(GlfwFileDropTest, UndoOfACsvImportTakesItsSubplotsAway)
{
    const fs::path a = write("speeds.csv", "t,speed,alt\n0,1.5,10\n1,2.5,20\n2,4,30\n");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    Figure& fig = app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);
    auto live_axes = [&fig]()
    { return std::count_if(fig.axes().begin(), fig.axes().end(), [](auto& ax) { return !!ax; }); };
    const auto before = live_axes();

    ASSERT_TRUE(glfw_drop(win, {a.string()}));
    step(app, 2);
    ASSERT_TRUE(ui->imgui_ui->csv_dialog_open());
    ui->imgui_ui->csv_picker().choose_layout(CsvPlotLayout::Subplots);
    ASSERT_TRUE(ui->imgui_ui->plot_csv_selection());
    step(app, 2);
    ASSERT_GE(live_axes(), 2);
    // The tab is named after the file.
    EXPECT_EQ(ui->fig_mgr->get_title(ui->fig_mgr->active_index()), "speeds");

    ASSERT_TRUE(ui->undo_mgr.undo());
    step(app, 2);
    EXPECT_EQ(live_axes(), before);
    app.shutdown_runtime();
}

TEST_F(GlfwFileDropTest, UnreadableCsvDropShowsTheError)
{
    const fs::path bad = write("empty.csv", "");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);

    ASSERT_TRUE(glfw_drop(win, {bad.string()}));
    step(app, 2);
    capture(app, "glfw_drop_unreadable_csv_error");
    ImGuiIntegration& imgui = *ui->imgui_ui;
    // Used to fail silently.  There is nothing to pick from, so the reason is
    // shown as an error toast (naming the file) instead of an empty picker;
    // without a toast queue the picker opens to show it.
    EXPECT_FALSE(imgui.csv_error().empty());
    if (const ui::ToastQueue* toasts = imgui.toast_queue())
    {
        EXPECT_FALSE(imgui.csv_dialog_open()) << "empty picker opened for an unreadable file";
        bool shown = false;
        for (const ui::Toast& t : toasts->toasts())
            if (t.kind == ui::ToastKind::Error && t.title.find("empty.csv") != std::string::npos
                && t.detail == imgui.csv_error())
                shown = true;
        EXPECT_TRUE(shown) << "parse error not shown";
    }
    else
    {
        EXPECT_TRUE(imgui.csv_dialog_open()) << "parse error not shown";
    }
    EXPECT_FALSE(imgui.plot_csv_selection());
    app.shutdown_runtime();
}

TEST_F(GlfwFileDropTest, NonCsvDropIsIgnored)
{
    const fs::path other = write("flight.ulg", "ULog");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);
    ASSERT_TRUE(glfw_drop(win, {other.string()}));
    step(app, 2);
    EXPECT_FALSE(ui->imgui_ui->csv_dialog_open());
    EXPECT_EQ(ui->imgui_ui->pending_csv_load_count(), 0u);
    app.shutdown_runtime();
}

// QA S1-39: the column picker was placed once; after the window was resized
// it stayed at its old centre (or ran past the right edge).  It is centred
// again for the new window size.
TEST_F(GlfwFileDropTest, ColumnPickerCentresAgainAfterAWindowResize)
{
    const fs::path csv = write("resize.csv", "t,a,b\n0,1,2\n1,3,4\n");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);
    ASSERT_TRUE(glfw_drop(win, {csv.string()}));
    step(app, 3);
    ASSERT_TRUE(ui->imgui_ui->csv_dialog_open());

    auto picker_centre_offset = [&]() -> ImVec2
    {
        ImGuiWindow* w = ImGui::FindWindowByName("###csv_dialog");
        if (!w)
            return ImVec2(1e9f, 1e9f);
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        return ImVec2(w->Pos.x + w->Size.x * 0.5f - display.x * 0.5f,
                      w->Pos.y + w->Size.y * 0.5f - display.y * 0.5f);
    };
    ASSERT_NE(ImGui::GetCurrentContext(), nullptr);
    ImVec2 off = picker_centre_offset();
    EXPECT_LT(std::abs(off.x), 2.0f);
    EXPECT_LT(std::abs(off.y), 2.0f);

    glfwSetWindowSize(win, 1400, 900);
    for (int i = 0; i < 40 && ImGui::GetIO().DisplaySize.x < 1300.0f; ++i)
    {
        glfwPollEvents();
        step(app, 1);
    }
    if (ImGui::GetIO().DisplaySize.x < 1300.0f)
        GTEST_SKIP() << "The window could not be resized here";
    step(app, 3);
    capture(app, "glfw_csv_picker_after_resize");
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    off                  = picker_centre_offset();
    EXPECT_LT(std::abs(off.x), 2.0f) << "picker not centred in a " << display.x << " px window";
    EXPECT_LT(std::abs(off.y), 2.0f);
    app.shutdown_runtime();
}

// Replace File... from end to end: curves, tab, Data panel and the Data Bindings
// window go to the new file, and Ctrl+Z takes all of it back.
TEST_F(GlfwFileDropTest, AReplacedFileTakesOverPlotTabAndDataPanel)
{
    const fs::path one   = write("run1.csv", "t,speed,alt\n0,1,10\n1,2,20\n");
    const fs::path two   = write("run2.csv", "t,speed,alt\n0,3,30\n1,4,40\n2,5,50\n");
    const fs::path wrong = write("wrong.csv", "a,b\n0,1\n");

    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.figure({.width = 640, .height = 480});
    app.init_runtime();
    auto* wm = app.window_manager();
    auto* ui = app.ui_context();
    if (!wm || wm->windows().empty() || !ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    auto* win = static_cast<GLFWwindow*>(wm->windows()[0]->glfw_window);
    step(app, 2);
    ImGuiIntegration& imgui = *ui->imgui_ui;
    ASSERT_TRUE(glfw_drop(win, {one.string()}));
    step(app, 2);
    ASSERT_TRUE(imgui.plot_csv_selection());
    step(app, 2);
    const auto title = [&] { return ui->fig_mgr->get_title(ui->fig_mgr->active_index()); };
    const auto files = [&] { return ui->data_sidebar.files(); };
    const auto last  = [&](const char* label) -> double
    {
        for (const auto* l : all_lines(app))
            if (l->label() == label)
                return l->y_offset() + l->y_at(l->point_count() - 1);
        return -1.0;
    };
    ASSERT_EQ(title(), "run1");
    ASSERT_DOUBLE_EQ(last("speed"), 2.0);

    imgui.replace_csv_file(one.string(), two.string());
    step(app, 3);
    capture(app, "replace_file");
    EXPECT_FALSE(imgui.csv_dialog_open());
    EXPECT_DOUBLE_EQ(last("speed"), 5.0);
    EXPECT_DOUBLE_EQ(last("alt"), 50.0);
    EXPECT_EQ(title(), "run2");
    EXPECT_EQ(files(), std::vector<std::string>{two.string()});
    EXPECT_EQ(ui->undo_mgr.undo_description(), "Replace run1.csv with run2.csv");
    ui->layout_session.set_visible(true);
    step(app, 3);
    capture(app, "replace_file_data_bindings");
    ASSERT_EQ(ui->layout_session.slots().size(), 2u);

    ASSERT_TRUE(ui->undo_mgr.undo());
    step(app, 2);
    EXPECT_DOUBLE_EQ(last("speed"), 2.0);
    EXPECT_EQ(title(), "run1");
    EXPECT_EQ(files(), std::vector<std::string>{one.string()});
    ASSERT_TRUE(ui->undo_mgr.redo());
    step(app, 2);
    EXPECT_DOUBLE_EQ(last("alt"), 50.0);
    EXPECT_EQ(title(), "run2");

    // Nothing of this one fits: it changes nothing.
    const std::string step_before = ui->undo_mgr.undo_description();
    imgui.replace_csv_file(two.string(), wrong.string());
    step(app, 3);
    capture(app, "replace_file_does_not_fit");
    EXPECT_DOUBLE_EQ(last("alt"), 50.0);
    EXPECT_EQ(files(), std::vector<std::string>{two.string()});
    EXPECT_EQ(ui->undo_mgr.undo_description(), step_before);
    app.shutdown_runtime();
}

// `spectra --layout dash.spectra today.csv`: no picker, unless the file is of no use
// to the layout.
TEST_F(GlfwFileDropTest, ALayoutOpensWithTheFileGivenWithIt)
{
    const fs::path today  = write("today.csv", "t,speed\n0,3\n1,4\n");
    const fs::path others = write("others.csv", "a,b\n0,1\n");
    write("yesterday.csv", "t,speed\n0,1\n1,2\n");
    const std::string layout = (dir_ / "dash.spectra").string();
    {
        Figure fig;
        fig.subplot(1, 1, 1).line().label("speed").set_data_binding(
            "csv://yesterday.csv?x=t#speed");
        auto data = Workspace::capture({&fig}, 0, "dark", true, 300.0f, false);
        Workspace::make_layout(data);
        data.figures.at(0).custom_tab_title = "yesterday";
        ASSERT_TRUE(Workspace::save(layout, data));
    }
    for (const bool with_others : {false, true})
    {
        AppConfig config{.headless = false, .socket_path = ""};
        config.open_layout = layout;
        config.open_files  = {today.string()};
        if (with_others)
            config.open_files.insert(config.open_files.begin(), others.string());
        App app(config);
        if (!app.ok())
            GTEST_SKIP() << "No Vulkan device / window";
        app.init_runtime();
        auto* ui = app.ui_context();
        if (!ui || !ui->imgui_ui)
            GTEST_SKIP() << "No window";
        step(app, 4);
        capture(app, with_others ? "layout_with_two_files" : "layout_with_a_file");
        const auto lines = all_lines(app);
        ASSERT_EQ(lines.size(), 1u);
        ASSERT_EQ(lines[0]->point_count(), 2u);
        EXPECT_DOUBLE_EQ(lines[0]->y_offset() + lines[0]->y_at(1), 4.0);
        EXPECT_EQ(ui->fig_mgr->get_title(ui->fig_mgr->active_index()), "today");
        EXPECT_EQ(ui->layout_session.unresolved_count(), 0u);
        EXPECT_EQ(ui->imgui_ui->csv_dialog_open(), with_others);
        if (with_others)
        {
            EXPECT_EQ(ui->imgui_ui->csv_file_path(), others.string());
        }
        app.shutdown_runtime();
    }
}

// The same with a saved workspace, whose figures have their data, and a file that is
// large enough to be read in the background.
TEST_F(GlfwFileDropTest, AWorkspaceOpensWithTheLargeFileGivenWithIt)
{
    const fs::path one  = write("run1.csv", "t,speed\n0,1\n1,2\n");
    std::string    rows = "t,speed\n";
    size_t         last = 0;
    while (rows.size() < 5u * 1024u * 1024u)
    {
        rows += std::to_string(last) + "," + std::to_string(2 * last) + "\n";
        ++last;
    }
    --last;
    const fs::path two  = write("run2.csv", rows);
    const fs::path file = dir_ / "dash.spectra";
    {
        Figure      fig;
        const float x[]    = {0.0f, 1.0f};
        const float y[]    = {1.0f, 2.0f};
        auto&       series = fig.subplot(1, 1, 1).line(x, y).label("speed");
        series.set_data_binding("csv://" + one.generic_string() + "?x=t#speed");
        WorkspaceDocumentContents contents;
        contents.workspace_json =
            Workspace::serialize_json(Workspace::capture({&fig}, 0, "dark", true, 300.0f, false));
        std::ostringstream blob(std::ios::binary);
        ASSERT_TRUE(FigureSerializer::save(blob, fig));
        contents.figure_blobs.push_back(blob.str());
        ASSERT_TRUE(
            WorkspaceDocument::write_file(file.string(), WorkspaceDocument::encode(contents)));
    }
    AppConfig config{.headless = false, .socket_path = ""};
    config.open_layout = file.string();
    config.open_files  = {two.string()};
    App app(config);
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.init_runtime();
    auto* ui = app.ui_context();
    if (!ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    step(app, 2);
    ASSERT_EQ(all_lines(app).size(), 1u);
    for (int i = 0; i < 2000 && all_lines(app)[0]->point_count() == 2; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step(app, 1);
    }
    step(app, 2);
    capture(app, "workspace_with_a_large_file");
    const auto* line = all_lines(app)[0];
    ASSERT_EQ(line->point_count(), last + 1);
    EXPECT_NEAR(line->y_offset() + line->y_at(last), 2.0 * static_cast<double>(last), 1.0);
    EXPECT_NE(line->data_binding().find("run2.csv"), std::string::npos);
    EXPECT_FALSE(ui->imgui_ui->csv_dialog_open());
    EXPECT_TRUE(ui->undo_mgr.can_undo());
    app.shutdown_runtime();
}

// The Data panel has not read the file of a layout: the options with which the new
// one is read are those of the curves.
TEST_F(GlfwFileDropTest, AReplacedFileOfALayoutIsReadWithItsImportOptions)
{
    const std::string head   = "Scope export\nmodel;X1\n";
    const fs::path    one    = write("scope1.csv", head + "t;u\n0,5;1,5\n1,5;2,5\n");
    const fs::path    two    = write("scope2.csv", head + "t;u\n0,5;3,5\n1,5;4,5\n");
    const std::string layout = (dir_ / "scope.spectra").string();
    {
        Figure fig;
        fig.subplot(1, 1, 1).line().label("u").set_data_binding(
            "csv://scope1.csv?x=t&read=header:3;separator:semicolon;decimal:comma#u");
        auto data = Workspace::capture({&fig}, 0, "dark", true, 300.0f, false);
        Workspace::make_layout(data);
        ASSERT_TRUE(Workspace::save(layout, data));
    }
    AppConfig config{.headless = false, .socket_path = ""};
    config.open_layout = layout;
    App app(config);
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    app.init_runtime();
    auto* ui = app.ui_context();
    if (!ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window";
    step(app, 3);
    const auto last = [&]() -> double
    {
        const auto lines = all_lines(app);
        return lines.empty() || lines[0]->point_count() != 2
                   ? -1.0
                   : lines[0]->y_offset() + lines[0]->y_at(1);
    };
    ASSERT_DOUBLE_EQ(last(), 2.5);
    EXPECT_EQ(ui->data_sidebar.files(), std::vector<std::string>{one.string()});

    ui->imgui_ui->replace_csv_file(one.string(), two.string());
    step(app, 3);
    EXPECT_DOUBLE_EQ(last(), 4.5);
    const auto* csv = ui->data_sidebar.csv_provider();
    ASSERT_NE(csv, nullptr);
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].data->headers, (std::vector<std::string>{"t", "u"}));
    ASSERT_TRUE(ui->undo_mgr.undo());
    step(app, 2);
    EXPECT_DOUBLE_EQ(last(), 2.5);
    EXPECT_EQ(ui->data_sidebar.files(), std::vector<std::string>{one.string()});
    app.shutdown_runtime();
}
