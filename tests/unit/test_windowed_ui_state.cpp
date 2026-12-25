// test_windowed_ui_state.cpp — UI state the QA design review asserts on.
//
// * Timeline playback must move the playhead even when the active figure has
//   no animation callback.  It used to be
//   advanced only by an animated figure, so Play froze at 0 (the design
//   review's 30_timeline_playing capture showed a stopped playhead).
// * WindowManager::detach_figure() must move the figure out of the window
//   that showed it.  It used to leave it listed by both windows, so closing
//   the new window destroyed a figure the primary window still showed.
//
// * An automation click on a menu drawn over the plot must not reach the plot
//   (real clicks are routed to ImGui first).  It went straight to the input
//   handler, so in Select mode a driver click on a context-menu or Plot-menu
//   item first cleared the series selection and the item seemed to do nothing.
//
// * What an automation client adds to an idle app must be drawn, and an image it
//   asks for must be there when the answer comes.
//
// The windowed cases need an X display (registered under xvfb-run) and skip
// without one.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <sys/un.h>
    #include <unistd.h>

    #include <cstring>
#endif

#include "env_guard.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "ui/app/perf_metrics.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/automation/automation_handler.hpp"
#include "ui/automation/automation_server.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/input/input.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/window/window_manager.hpp"
#include "render/vulkan/window_context.hpp"

using namespace spectra;

namespace
{

void add_line(Figure& fig)
{
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(50), y(50);
    for (int i = 0; i < 50; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    ax.line(x, y);
}

void step(App& app, int frames)
{
    for (int i = 0; i < frames; ++i)
    {
        if (auto* s = app.session())
            s->redraw_tracker().mark_dirty("test");
        app.step();
    }
}

bool contains(const std::vector<FigureId>& v, FigureId id)
{
    return std::find(v.begin(), v.end(), id) != v.end();
}

}   // namespace

TEST(TimelinePlayback, AdvancesWithoutAnimatedFigure)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    add_line(app.figure({.width = 320, .height = 240}));
    app.init_runtime();
    auto* ui = app.ui_context();
    ASSERT_NE(ui, nullptr);

    auto& te = ui->timeline_editor;
    te.set_duration(5.0f);
    te.play();
    ASSERT_TRUE(te.is_playing());
    ASSERT_FLOAT_EQ(te.playhead(), 0.0f);

    step(app, 20);

    EXPECT_TRUE(te.is_playing());
    EXPECT_GT(te.playhead(), 0.0f) << "Play must move the playhead of a static figure";
    app.shutdown_runtime();
}

TEST(WindowedDetach, FigureLeavesSourceWindow)
{
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    add_line(app.figure({.width = 640, .height = 480}));
    app.init_runtime();
    auto* wm = app.window_manager();
    if (!wm || wm->windows().empty() || !app.ui_context())
        GTEST_SKIP() << "No window";
    // A figure created at runtime opens as a tab of the primary window.
    add_line(app.figure({.width = 640, .height = 480}));
    step(app, 3);
    ASSERT_EQ(wm->windows().size(), 1u);

    const auto ids = app.figure_registry().all_ids();
    ASSERT_EQ(ids.size(), 2u);
    WindowContext* primary = wm->windows()[0];
    std::string    listed;
    for (FigureId f : primary->assigned_figures)
        listed += std::to_string(f) + " ";
    ASSERT_TRUE(contains(primary->assigned_figures, ids[1]))
        << "primary lists [" << listed << "], figure " << ids[1] << ", windows "
        << wm->windows().size();

    WindowContext* second = wm->detach_figure(ids[1], 400, 300, "Detached", 60, 60);
    ASSERT_NE(second, nullptr);
    EXPECT_FALSE(contains(primary->assigned_figures, ids[1]));
    EXPECT_FALSE(contains(app.ui_context()->fig_mgr->figure_ids(), ids[1]));
    EXPECT_TRUE(contains(second->assigned_figures, ids[1]));
    step(app, 3);
    EXPECT_FALSE(contains(primary->assigned_figures, ids[1])) << "re-synced from FigureManager";

    // The primary's last figure cannot be detached (the window would be empty).
    EXPECT_EQ(wm->detach_figure(ids[0], 400, 300, "Last", 60, 60), nullptr);
    EXPECT_TRUE(contains(primary->assigned_figures, ids[0]));

    // Closing the detached window destroys only its own figure.
    wm->request_close(second->id);
    wm->process_pending_closes();
    step(app, 3);
    EXPECT_EQ(wm->windows().size(), 1u);
    EXPECT_EQ(app.figure_registry().get(ids[1]), nullptr);
    ASSERT_NE(app.figure_registry().get(ids[0]), nullptr);
    EXPECT_EQ(app.ui_context()->fig_mgr->count(), 1u);
    app.shutdown_runtime();
}

namespace
{

void run_input(App& app, const char* method, const std::string& params)
{
    static const auto             handlers = make_input_handlers();
    const AutomationHandlerEntry* h        = nullptr;
    for (const auto& e : handlers)
        if (e.method == method)
            h = &e;
    ASSERT_NE(h, nullptr) << method;
    AutomationRequest req;
    req.id          = 1;
    req.method      = method;
    req.params_json = params;
    h->handler(req, &app, app.ui_context());
    EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos) << req.response_json;
}

std::string at(float x, float y, int button = 0)
{
    return "{\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y)
           + ",\"button\":" + std::to_string(button) + "}";
}

// The open popup (context menu) of the window's ImGui context, if any.
bool open_popup_rect(WindowUIContext* ui, ImRect& out)
{
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ui->imgui_ui->imgui_context());
    bool found = false;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
    {
        if ((w->Flags & ImGuiWindowFlags_Popup) && (w->Active || w->WasActive) && !w->Hidden)
        {
            out   = w->Rect();
            found = true;
        }
    }
    ImGui::SetCurrentContext(prev);
    return found;
}

}   // namespace

TEST(WindowedAutomation, ClickOnAMenuOverThePlotDoesNotReachThePlot)
{
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    auto&              ax = app.figure({.width = 900, .height = 700}).subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f};
    std::vector<float> y  = {0.0f, 0.0f};
    ax.line(x, y);   // flat line through the middle of the plot
    app.init_runtime();
    auto* ui = app.ui_context();
    if (!ui || !ui->imgui_ui || !ui->data_interaction)
        GTEST_SKIP() << "No window UI";
    step(app, 5);

    int deselected = 0;
    ui->data_interaction->set_on_series_deselected([&deselected]() { ++deselected; });
    ui->imgui_ui->set_interaction_mode(ToolMode::Select);
    step(app, 2);

    // A point in the plot, well above the line.
    const Rect  canvas = ui->imgui_ui->get_layout_manager().canvas_rect();
    const float px     = canvas.x + canvas.w * 0.4f;
    const float py     = canvas.y + canvas.h * 0.3f;

    // On the plot itself a Select-mode click deselects (checks the setup).
    run_input(app, "mouse_move", at(px, py));
    step(app, 3);
    run_input(app, "mouse_click", at(px, py));
    step(app, 3);
    ASSERT_EQ(deselected, 1) << "a click on the plot should deselect";

    // Right-click: the plot's context menu opens over the plot.
    run_input(app, "mouse_click", at(px, py, 1));
    step(app, 6);
    ImRect menu;
    ASSERT_TRUE(open_popup_rect(ui, menu)) << "no context menu opened";
    const float mx = menu.GetCenter().x;
    const float my = menu.GetCenter().y;
    ASSERT_TRUE(mx >= canvas.x && mx < canvas.x + canvas.w && my >= canvas.y
                && my < canvas.y + canvas.h)
        << "the menu is not over the plot";

    // A click on the menu belongs to the menu, not to the plot behind it.
    run_input(app, "mouse_move", at(mx, my));
    run_input(app, "mouse_click", at(mx, my));
    step(app, 4);
    EXPECT_EQ(deselected, 1) << "the click on the menu reached the plot and deselected";
    app.shutdown_runtime();
}

// The number in the log is what the user waits for, so the graphics device counts,
// which the App makes in its constructor.
TEST(WindowedStartup, TheStartIsMeasuredFromTheConstructor)
{
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    using Clock      = std::chrono::steady_clock;
    using Micro      = std::chrono::duration<double, std::micro>;
    const auto begin = Clock::now();
    App        app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    const Micro made = Clock::now() - begin;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the program's own work
    const auto resumed = Clock::now();
    app.init_runtime();
    const Micro  initialized = Clock::now() - resumed;
    const double start       = PerfMetrics::instance().startup_total_us();
    EXPECT_GT(start, made.count() + 0.95 * initialized.count());
    EXPECT_LE(start, made.count() + initialized.count());
    app.shutdown_runtime();
}

#ifndef _WIN32
namespace
{

// An app with its automation server, and a client that calls it as a script
// does: over the socket, one call after the other.
class WindowedAutomationClient : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!std::getenv("DISPLAY"))
            GTEST_SKIP() << "No X display";
        dir_ = std::filesystem::temp_directory_path()
               / ("spectra_auto_client_" + std::to_string(::getpid()));
        std::filesystem::create_directories(dir_);
        runtime_dir_.set(dir_.string());
        socket_env_.set((dir_ / "auto.sock").string());
        capture_dir_.set((dir_ / "captures").string());

        AppConfig config;
        config.socket_path = "";
        app_               = std::make_unique<App>(config);
        if (!app_->ok())
            GTEST_SKIP() << "No Vulkan device / window";
        app_->init_runtime();
        if (!app_->ui_context() || !app_->window_manager())
            GTEST_SKIP() << "No window";
        rest();
    }
    void TearDown() override
    {
        if (app_)
            app_->shutdown_runtime();
        app_.reset();
        if (!dir_.empty())
            std::filesystem::remove_all(dir_);
    }

    // Until nothing is drawn any more.
    void rest()
    {
        for (int i = 0; i < 300 && !app_->session()->redraw_tracker().is_idle(); ++i)
            app_->step();
        ASSERT_TRUE(app_->session()->redraw_tracker().is_idle());
    }

    std::string call(const std::string& method, const std::string& params)
    {
        const std::string path   = (dir_ / "auto.sock").string();
        auto              answer = std::async(
            std::launch::async,
            [path, line = R"({"method":")" + method + R"(","params":)" + params + "}\n"]
            {
                const int     fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
                const timeval limit{20, 0};
                ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
                sockaddr_un addr{};
                addr.sun_family = AF_UNIX;
                std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
                std::string text;
                if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0
                    && ::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size()))
                {
                    char    buf[4096];
                    ssize_t n;
                    while (text.find('\n') == std::string::npos
                           && (n = ::read(fd, buf, sizeof(buf))) > 0)
                        text.append(buf, static_cast<size_t>(n));
                }
                ::close(fd);
                return text;
            });
        while (answer.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready)
            app_->step();
        return answer.get();
    }

    std::string read(const std::string& name) const
    {
        std::ifstream in(dir_ / "captures" / name, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    std::unique_ptr<App>  app_;
    std::filesystem::path dir_;

   private:
    test::EnvGuard runtime_dir_{"XDG_RUNTIME_DIR"};
    test::EnvGuard socket_env_{"SPECTRA_AUTO_SOCKET"};
    test::EnvGuard capture_dir_{"SPECTRA_CAPTURE_DIR"};
};

bool ok(const std::string& answer)
{
    return answer.find("\"ok\":true") != std::string::npos;
}

}   // namespace

// The window stayed as it was, for the capture and for the user, until the next
// mouse move.
TEST_F(WindowedAutomationClient, WhatIsAddedToAnIdleAppIsDrawn)
{
    ASSERT_TRUE(ok(call("capture_window", R"({"path":"before.png"})")));
    std::string answer = call("create_figure", "{}");
    ASSERT_TRUE(ok(answer)) << answer;
    const std::string id = std::to_string(app_->figure_registry().all_ids().back());
    ASSERT_TRUE(ok(call("wait_frames", R"({"count":5})")));
    ASSERT_TRUE(ok(call("capture_window", R"({"path":"figure.png"})")));
    EXPECT_TRUE(read("figure.png") != read("before.png")) << "the new figure is not on screen";

    rest();
    answer = call("add_series", R"({"figure_id":)" + id + R"(,"x":[0,1,2],"y":[0,4,1]})");
    ASSERT_TRUE(ok(answer)) << answer;
    ASSERT_TRUE(ok(call("wait_frames", R"({"count":5})")));
    ASSERT_TRUE(ok(call("capture_window", R"({"path":"series.png"})")));
    EXPECT_TRUE(read("series.png") != read("figure.png")) << "the new line is not on screen";
}

TEST_F(WindowedAutomationClient, AWaitForFramesCountsDrawnOnes)
{
    uint64_t          before = app_->session()->drawn_frames();
    const std::string waited = call("wait_frames", R"({"count":12})");
    EXPECT_NE(waited.find("\"waited\":true"), std::string::npos) << waited;
    EXPECT_GE(app_->session()->drawn_frames() - before, 12u);

    rest();
    before                   = app_->session()->drawn_frames();
    const std::string pumped = call("pump_frames", R"({"count":7})");
    EXPECT_NE(pumped.find("\"pumped\":7"), std::string::npos) << pumped;
    EXPECT_GE(app_->session()->drawn_frames() - before, 7u);

    const std::string wrong = call("wait_frames", R"({"count":"many"})");
    EXPECT_NE(wrong.find("count must be a number"), std::string::npos) << wrong;
}

TEST_F(WindowedAutomationClient, AScreenshotIsThereWhenTheAnswerComes)
{
    ASSERT_TRUE(ok(call("create_figure", R"({"width":400,"height":300})")));
    const std::string id = std::to_string(app_->figure_registry().all_ids().back());
    ASSERT_TRUE(ok(call("add_series", R"({"figure_id":)" + id + R"(,"x":[0,1],"y":[0,1]})")));

    std::string answer = call("capture_screenshot", R"({"path":"plot.png"})");
    ASSERT_TRUE(ok(answer)) << answer;
    const std::string first = read("plot.png");
    ASSERT_GT(first.size(), 100u) << answer;
    EXPECT_NE(answer.find("\"width\":"), std::string::npos) << answer;
    EXPECT_NE(answer.find("\"height\":"), std::string::npos) << answer;

    // The same name again: the new picture, not the one from before.
    ASSERT_TRUE(ok(call("add_series", R"({"figure_id":)" + id + R"(,"x":[0,1],"y":[1,0]})")));
    answer = call("capture_screenshot", R"({"path":"plot.png"})");
    ASSERT_TRUE(ok(answer)) << answer;
    EXPECT_TRUE(read("plot.png") != first) << "the picture from before the change";

    // Another format is refused, and a file that cannot be written is an error.
    for (const char* tool : {"capture_screenshot", "capture_window"})
    {
        answer = call(tool, R"({"path":"plot.jpg"})");
        EXPECT_NE(answer.find("Images are saved as .png, not .jpg"), std::string::npos) << answer;
        answer = call(tool, R"({"path":"name"})");
        EXPECT_NE(answer.find("name.png"), std::string::npos) << answer;
        EXPECT_GT(read("name.png").size(), 100u);
        std::filesystem::remove(dir_ / "captures" / "name.png");
    }
    std::filesystem::create_directories(dir_ / "captures" / "folder.png" / "full");
    answer = call("capture_screenshot", R"({"path":"folder.png"})");
    EXPECT_NE(answer.find("\"ok\":false"), std::string::npos) << answer;
    EXPECT_EQ(answer.find("Timeout"), std::string::npos) << answer;
}
#endif
