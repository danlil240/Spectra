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
// * An automation key goes where a real one goes: to the dialog in front, and to the
//   plot only without one.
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
#include <spectra/series_shapes.hpp>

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
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/docking/dock_arrange.hpp"
#include "ui/automation/automation_handler.hpp"
#include "ui/automation/automation_server.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/input/input.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/theme/theme.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/window/window_manager.hpp"
#include "render/vulkan/vk_backend.hpp"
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
    req.id     = 1;
    req.method = method;
    req.params = read_json(params);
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

namespace
{

std::string key(int code, int modifiers = 0)
{
    return "{\"key\":" + std::to_string(code) + ",\"modifiers\":" + std::to_string(modifiers) + "}";
}

// The window's ImGui context is the current one while this lives.
struct InWindow
{
    explicit InWindow(const WindowUIContext& ui) : prev(ImGui::GetCurrentContext())
    {
        ImGui::SetCurrentContext(ui.imgui_ui->imgui_context());
    }
    ~InWindow() { ImGui::SetCurrentContext(prev); }
    ImGuiContext* prev;
};

}   // namespace

// The keys of a script went past the dialogs to the plot behind them, and a key with
// Ctrl reached a text field without it.
TEST(WindowedAutomation, KeysGoWhereThoseOfAKeyboardGo)
{
    constexpr int DOWN = 264, ESCAPE = 256, CTRL = 2;
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    Figure& fig = app.figure({.width = 900, .height = 700});
    add_line(fig);
    app.init_runtime();
    auto* ui = app.ui_context();
    if (!ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window UI";
    step(app, 5);
    Axes&      ax    = *fig.axes_mut()[0];
    const auto press = [&](int code, int modifiers = 0)
    {
        run_input(app, "key_press", key(code, modifiers));
        step(app, 12);
    };

    // The plot has the keys.
    double     bottom = ax.y_limits().min;
    const bool grid   = ax.grid_enabled();
    press(DOWN);
    EXPECT_LT(ax.y_limits().min, bottom) << "Down does not pan the plot";
    press('G');
    EXPECT_NE(ax.grid_enabled(), grid) << "G does not switch the grid";

    // The Fit window has them.
    ASSERT_TRUE(ui->cmd_registry.execute("data.fit"));
    step(app, 12);
    {
        InWindow in(*ui);
        ASSERT_TRUE(ui->imgui_ui->popup_open()) << "the Fit window has no keys";
    }
    bottom = ax.y_limits().min;
    press(DOWN);
    EXPECT_EQ(ax.y_limits().min, bottom) << "Down went to the plot behind the Fit window";
    press('G');
    EXPECT_NE(ax.grid_enabled(), grid) << "G went to the plot behind the Fit window";
    press(ESCAPE);
    {
        InWindow in(*ui);
        ASSERT_FALSE(ui->imgui_ui->popup_open()) << "Escape does not close the Fit window";
    }
    press(DOWN);
    EXPECT_LT(ax.y_limits().min, bottom) << "the plot did not get the keys back";

    // A text field: Ctrl+A selects what is in it, and the next text replaces that.
    press('K', CTRL);
    ASSERT_TRUE(ui->cmd_palette.is_open());
    {
        InWindow in(*ui);
        ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    }
    run_input(app, "text_input", R"({"text":"grid"})");
    step(app, 4);
    ASSERT_STREQ(ui->cmd_palette.query(), "grid");
    press('A', CTRL);
    {
        InWindow in(*ui);
        EXPECT_EQ(ImGui::GetIO().KeyMods, 0) << "Ctrl is still down";
    }
    run_input(app, "text_input", R"({"text":"x"})");
    step(app, 4);
    EXPECT_STREQ(ui->cmd_palette.query(), "x");
    press(ESCAPE);
    EXPECT_FALSE(ui->cmd_palette.is_open());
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

// Split view: the rows that do not fit a pane were painted over the figure in
// the other pane, and neither the wheel nor a scrollbar reached them.
TEST(WindowedSplit, AFigureIsDrawnAndScrolledInItsOwnPane)
{
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    auto& rows = app.figure({.width = 900, .height = 700});
    for (int i = 1; i <= 5; ++i)
    {
        auto& ax = rows.subplot(5, 1, i);
        ax.shapes().color(rgb(1.0f, 0.0f, 0.0f)).rect(0.0, 0.0, 1.0, 1.0);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
    }
    app.init_runtime();
    auto* ui = app.ui_context();
    auto* vk = dynamic_cast<VulkanBackend*>(app.backend());
    if (!ui || !ui->imgui_ui || !vk)
        GTEST_SKIP() << "No window UI";
    step(app, 3);

    const FigureId first  = app.figure_registry().all_ids().front();
    const FigureId second = ui->fig_mgr->create_figure({.width = 900, .height = 700});
    ASSERT_NE(ui->dock_system.split_figure_down(first, second), nullptr);
    ui->fig_mgr->queue_switch(second);
    step(app, 5);
    const auto pane = [&](FigureId id)
    {
        for (const auto& info : ui->dock_system.get_pane_infos())
            if (info.figure_index == id)
                return info.bounds;
        return Rect{};
    };
    const Rect upper = pane(first);
    ASSERT_GT(rows.content_height(), upper.h + 50.0f) << "the rows should not fit the pane";

    // Red pixels in the window, and those of them outside the pane.
    const auto count = [&]()
    {
        const uint32_t       w = vk->swapchain_width();
        const uint32_t       h = vk->swapchain_height();
        std::vector<uint8_t> px(size_t{w} * h * 4);
        vk->request_framebuffer_capture(px.data(), w, h, vk->active_window());
        step(app, 2);
        size_t inside  = 0;
        size_t outside = 0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
            {
                const uint8_t* p = &px[(size_t{y} * w + x) * 4];
                if (p[0] < 200 || p[1] > 60 || p[2] > 60)
                    continue;
                const float fy = static_cast<float>(y);
                (fy >= upper.y && fy < upper.y + upper.h ? inside : outside)++;
            }
        return std::pair{inside, outside};
    };
    auto [inside, outside] = count();
    EXPECT_GT(inside, 1000u);
    EXPECT_EQ(outside, 0u);

    // The wheel over the pane's left margin scrolls its page to the end.
    ui->fig_mgr->queue_switch(first);
    step(app, 2);
    for (int i = 0; i < 60; ++i)
    {
        step(app, 1);
        run_input(app,
                  "scroll",
                  "{\"x\":" + std::to_string(upper.x + 4.0f)
                      + ",\"y\":" + std::to_string(upper.y + 4.0f) + ",\"dy\":-1}");
    }
    step(app, 2);
    EXPECT_NEAR(rows.scroll_offset_y(), rows.content_height() - upper.h, 0.5f);
    std::tie(inside, outside) = count();
    EXPECT_GT(inside, 1000u);
    EXPECT_EQ(outside, 0u);

    // Its scrollbar is in its pane.
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ui->imgui_ui->imgui_context());
    int bars = 0;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (std::string(w->Name).starts_with("##page_scrollbar") && w->Active)
        {
            ++bars;
            EXPECT_GE(w->Pos.y, upper.y);
            EXPECT_LE(w->Pos.y + w->Size.y, upper.y + upper.h);
        }
    ImGui::SetCurrentContext(prev);
    EXPECT_EQ(bars, 1);
    app.shutdown_runtime();
}

// The Timeline slid half way open and stopped until the next input: nothing
// asked for frames.  At a larger UI scale it opened at its height for 100 %,
// without the ruler.
TEST(WindowedTimeline, SlidesFullyOpenAndClosedInProportionToTheScale)
{
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP() << "No X display";
    App app({.headless = false, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device / window";
    add_line(app.figure({.width = 1200, .height = 900}));
    app.init_runtime();
    auto* ui = app.ui_context();
    if (!ui || !ui->imgui_ui)
        GTEST_SKIP() << "No window UI";
    step(app, 60);
    const auto& layout = ui->imgui_ui->get_layout_manager();
    // Frames as the idle loop draws them: a few after the input, then only
    // while something moves.
    const auto show = [&](bool visible)
    {
        ui->imgui_ui->set_timeline_visible(visible);
        step(app, 3);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (ui->imgui_ui->has_active_chrome_animations()
               && std::chrono::steady_clock::now() < end)
            step(app, 1);
        EXPECT_FALSE(ui->imgui_ui->has_active_chrome_animations());
        return layout.bottom_panel_height();
    };
    const float at_100 = show(true);
    EXPECT_GE(at_100, 150.0f);
    EXPECT_EQ(show(false), 0.0f);

    auto&       theme = ui::ThemeManager::instance();
    const float scale = theme.ui_scale();
    theme.set_ui_scale(scale * 1.5f);
    EXPECT_NEAR(show(true), at_100 * 1.5f, 1.0f);
    theme.set_ui_scale(scale);
    app.shutdown_runtime();
}

// ─── Tab strip ───────────────────────────────────────────────────────────────

namespace
{

// A window with `n` figures; the mouse goes through ImGui as in the window.
struct TabStrip
{
    App              app{{.headless = false, .socket_path = ""}};
    WindowUIContext* ui = nullptr;
    Rect             strip{};

    bool open(int n)
    {
        if (!std::getenv("DISPLAY") || !app.ok())
            return false;
        add_line(app.figure({.width = 900, .height = 600}));
        app.init_runtime();
        // Those created at runtime open as tabs of the window.
        for (int i = 1; i < n; ++i)
            add_line(app.figure({.width = 900, .height = 600}));
        ui = app.ui_context();
        if (!ui || !ui->imgui_ui)
            return false;
        step(app, 5);
        strip   = ui->dock_system.split_view().root()->bounds();
        strip.h = SplitPane::PANE_TAB_HEIGHT;
        return true;
    }
    ~TabStrip() { app.shutdown_runtime(); }

    template <typename Fn>
    void io(Fn&& fn)
    {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(ui->imgui_ui->imgui_context());
        fn(ImGui::GetIO());
        ImGui::SetCurrentContext(prev);
    }
    // Left button over the strip.  The position goes along with the button: the
    // window reports where the real pointer is on each frame.
    void left(float x, bool down)
    {
        io(
            [&](ImGuiIO& io)
            {
                io.AddMousePosEvent(strip.x + x, strip.y + strip.h * 0.5f);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
            });
        step(app, 6);   // ImGui spreads fast input over several frames
    }
    void wheel(float x, float steps)
    {
        io(
            [&](ImGuiIO& io)
            {
                io.AddMousePosEvent(strip.x + x, strip.y + strip.h * 0.5f);
                io.AddMouseWheelEvent(0.0f, steps);
            });
        step(app, 6);
    }
    // The x at the right end of tab `i`, when all have the same width.
    float close_x(size_t i, float tab_w) const
    {
        return 2.0f + static_cast<float>(i + 1) * (tab_w + 1.0f) - 1.0f - 10.0f;
    }
};

}   // namespace

// The figure that is active after a tab left for another window is one that can
// be seen: it was a neighbour in the window's list, behind another tab.
TEST(WindowedSplit, TheFocusStaysInThePaneATabLeaves)
{
    TabStrip t;
    if (!t.open(4))
        GTEST_SKIP() << "No window UI";
    auto&      dock  = t.ui->dock_system;
    auto&      figs  = *t.ui->fig_mgr;
    auto*      wm    = t.app.window_manager();
    const auto ids   = figs.figure_ids();
    const auto panes = [&](std::vector<FigureId> left, std::vector<FigureId> right, FigureId active)
    {
        const auto leaf = [](std::vector<FigureId> figures)
        {
            auto n     = std::make_shared<dock_arrange::Node>();
            n->figures = figures;
            n->active  = figures.back();
            return n;
        };
        auto root    = std::make_shared<dock_arrange::Node>();
        root->leaf   = false;
        root->first  = leaf(std::move(left));
        root->second = leaf(std::move(right));
        dock_arrange::restore(dock, {root, active}, figs.figure_ids());
        figs.switch_to(active);
        step(t.app, 3);
        ASSERT_EQ(figs.active_index(), active);
        ASSERT_EQ(dock.get_pane_infos().size(), 2u);
    };
    // The tab that takes the place of the torn-out one.
    panes({ids[0], ids[1]}, {ids[2], ids[3]}, ids[1]);
    t.app.session()->queue_detach({ids[1], 400, 300, "B", 60, 60});
    step(t.app, 3);
    ASSERT_EQ(wm->windows().size(), 2u);
    EXPECT_EQ(figs.active_index(), ids[0]);
    EXPECT_EQ(dock.active_figure_index(), ids[0]);

    // The last tab of a pane: the pane that takes its room.
    panes({ids[0]}, {ids[2], ids[3]}, ids[0]);
    ASSERT_NE(wm->detach_figure(ids[0], 400, 300, "A", 60, 60), nullptr);
    step(t.app, 3);
    EXPECT_EQ(figs.active_index(), ids[3]);
    EXPECT_EQ(dock.active_figure_index(), ids[3]);
    EXPECT_FALSE(dock.is_split());
}

// Figures added to a split window, as the ones of an opened file, were in the
// window without a tab, except the active one.
TEST(WindowedSplit, EveryNewFigureGetsATabInTheActivePane)
{
    TabStrip t;
    if (!t.open(2))
        GTEST_SKIP() << "No window UI";
    auto&      dock = t.ui->dock_system;
    auto&      figs = *t.ui->fig_mgr;
    const auto ids  = figs.figure_ids();
    dock_arrange::arrange(dock, ids, dock_arrange::Mode::SideBySide, ids[1]);
    figs.switch_to(ids[1]);
    step(t.app, 3);

    std::vector<FigureId> added;
    for (int i = 0; i < 3; ++i)
    {
        added.push_back(t.app.figure_registry().register_figure(std::make_unique<Figure>()));
        figs.add_figure(added.back(), FigureState{});
    }
    figs.queue_switch(added[1]);
    step(t.app, 3);
    const SplitPane* pane = dock.split_view().pane_for_figure(ids[1]);
    ASSERT_NE(pane, nullptr);
    EXPECT_EQ(pane->figure_indices(),
              (std::vector<FigureId>{ids[1], added[0], added[1], added[2]}));
    EXPECT_EQ(pane->figure_index(), added[1]);
    EXPECT_EQ(dock.active_figure_index(), added[1]);
}

namespace
{

void retitle(WindowUIContext& ui, FigureId id, const char* title)
{
    Figure& fig = *ui.fig_mgr->get_figure(id);
    edit(&ui.undo_mgr, fig, "Edit title", [&] { fig.axes_mut()[0]->title(title); });
}

std::string title_of(const WindowUIContext& ui, FigureId id)
{
    return ui.fig_mgr->get_figure(id)->axes()[0]->title();
}

}   // namespace

// One undo stack for all tabs: Ctrl+Z changed a figure behind another tab.
TEST(WindowedUndo, TheFigureThatChangesIsShownAndNamed)
{
    TabStrip t;
    if (!t.open(2))
        GTEST_SKIP() << "No window UI";
    auto&      ui  = *t.ui;
    const auto ids = ui.fig_mgr->figure_ids();
    const auto run = [&](const char* command)
    {
        ASSERT_TRUE(ui.cmd_registry.execute(command));
        step(t.app, 2);
    };
    const auto show = [&](FigureId id)
    {
        ui.fig_mgr->queue_switch(id);
        step(t.app, 2);
    };
    show(ids[1]);
    retitle(ui, ids[1], "mine");
    run("edit.undo");
    EXPECT_EQ(ui.toasts.toasts().back().title, "Undid: Edit title");
    run("edit.redo");
    show(ids[0]);
    run("edit.undo");
    EXPECT_EQ(title_of(ui, ids[1]), "");
    EXPECT_EQ(ui.fig_mgr->active_index(), ids[1]);
    EXPECT_EQ(ui.toasts.toasts().back().title,
              "Undid: Edit title in " + ui.fig_mgr->get_title(ids[1]));
    show(ids[0]);
    run("edit.redo");
    EXPECT_EQ(title_of(ui, ids[1]), "mine");
    EXPECT_EQ(ui.fig_mgr->active_index(), ids[1]);

    // Next to it in a split view it can be seen already.
    dock_arrange::arrange(ui.dock_system, ids, dock_arrange::Mode::SideBySide, ids[0]);
    show(ids[0]);
    run("edit.undo");
    EXPECT_EQ(title_of(ui, ids[1]), "");
    EXPECT_EQ(ui.fig_mgr->active_index(), ids[0]);
}

// The steps of a closed figure did nothing but say "Undid", and after Reopen
// they still named the closed one.
TEST(WindowedUndo, StepsOfAClosedFigureComeBackWithIt)
{
    TabStrip t;
    if (!t.open(2))
        GTEST_SKIP() << "No window UI";
    auto&      ui  = *t.ui;
    const auto ids = ui.fig_mgr->figure_ids();
    retitle(ui, ids[0], "a");
    retitle(ui, ids[1], "b1");
    retitle(ui, ids[1], "b2");
    int renamed = 0;   // the tab, by the window's own callbacks
    ui.undo_mgr.push(about_figure(ids[1], {"Rename", [&] { --renamed; }, [&] { ++renamed; }}));
    ASSERT_TRUE(ui.undo_mgr.undo());
    ASSERT_TRUE(ui.undo_mgr.undo());   // b2
    ASSERT_TRUE(ui.fig_mgr->close_figure(ids[1]));
    step(t.app, 2);
    EXPECT_FALSE(ui.undo_mgr.can_redo());
    EXPECT_EQ(ui.undo_mgr.undo_count(), 1u);
    ASSERT_TRUE(ui.undo_mgr.undo());
    EXPECT_EQ(title_of(ui, ids[0]), "");

    const FigureId back = ui.fig_mgr->reopen_closed();
    step(t.app, 2);
    ASSERT_NE(back, INVALID_FIGURE_ID);
    EXPECT_EQ(title_of(ui, back), "b1");
    ASSERT_TRUE(ui.undo_mgr.redo());
    EXPECT_EQ(title_of(ui, back), "b2");
    ASSERT_TRUE(ui.undo_mgr.undo());
    ASSERT_TRUE(ui.undo_mgr.undo());
    EXPECT_EQ(title_of(ui, back), "");
    EXPECT_FALSE(ui.undo_mgr.can_undo());
    EXPECT_EQ(renamed, -1) << "nothing of the closed tab is renamed later";
}

// Undo of a plot closes the tab it opened, which is not the user closing it.
TEST(WindowedUndo, APlotThatOpenedATabCanBeRedone)
{
    TabStrip t;
    if (!t.open(1))
        GTEST_SKIP() << "No window UI";
    auto&          ui   = *t.ui;
    const FigureId id   = ui.fig_mgr->figure_ids()[0];
    const Series&  line = *ui.fig_mgr->get_figure(id)->axes()[0]->series()[0];
    const auto     plot = [&]
    {
        plot_as_one_step(
            ui.imgui_ui->series_ops_host(),
            [&](FigureId made) { return ui.fig_mgr->queue_close_for_undo(made); },
            "Plot",
            [&]
            {
                SeriesClipboard::paste_to(
                    ui.fig_mgr->get_figure(ui.fig_mgr->create_figure())->subplot(1, 1, 1),
                    SeriesClipboard::snapshot(line));
            });
        step(t.app, 2);
    };
    plot();
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    // A later step on the new tab, whose way back stays while the tab is closed.
    const FigureId opened = ui.fig_mgr->figure_ids()[1];
    int            notes  = 1;
    ui.undo_mgr.push(about_figure(opened, {"Add note", [&] { --notes; }, [&] { ++notes; }}));
    ASSERT_TRUE(ui.undo_mgr.undo());
    ASSERT_TRUE(ui.undo_mgr.undo());
    step(t.app, 2);
    ASSERT_EQ(ui.fig_mgr->count(), 1u);
    ASSERT_TRUE(ui.undo_mgr.redo());
    step(t.app, 2);
    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    ASSERT_EQ(ui.fig_mgr->figure_ids()[1], opened);
    const Figure* again = ui.fig_mgr->get_figure(opened);
    ASSERT_EQ(again->axes().size(), 1u);
    EXPECT_EQ(again->axes()[0]->series().size(), 1u);
    ASSERT_TRUE(ui.undo_mgr.redo());
    EXPECT_EQ(notes, 1);

    // One that the user closes takes the step along.
    ui.undo_mgr.clear();
    plot();
    ASSERT_EQ(ui.fig_mgr->count(), 3u);
    ASSERT_TRUE(ui.undo_mgr.can_undo());
    ASSERT_TRUE(ui.fig_mgr->close_figure(ui.fig_mgr->figure_ids()[2]));
    step(t.app, 2);
    EXPECT_FALSE(ui.undo_mgr.can_undo());
}

// Notes and data tips are the window's, not in the figure.
TEST(WindowedTabs, DuplicateAndReopenKeepNotesAndDataTips)
{
    TabStrip t;
    if (!t.open(2))
        GTEST_SKIP() << "No window UI";
    auto&           ui = *t.ui;
    const FigureId  id = ui.fig_mgr->figure_ids()[1];
    OverlaySnapshot made;
    auto&           note = made.annotations.emplace_back();
    note.data_x          = 3.0;
    note.data_y          = 4.0;
    note.text            = "my note";
    auto& tip            = made.markers.emplace_back();
    tip.data_x = tip.data_y = 5.0;
    tip.point_index         = 5;
    tip.series_index        = 0;
    ui.data_interaction->append_overlay_snapshot(made, *ui.fig_mgr->get_figure(id));
    step(t.app, 2);
    const auto check = [&](FigureId figure, const char* what)
    {
        step(t.app, 2);
        const auto has =
            ui.data_interaction->capture_overlay_snapshot(*ui.fig_mgr->get_figure(figure));
        ASSERT_EQ(has.annotations.size(), 1u) << what;
        EXPECT_EQ(has.annotations[0].text, "my note") << what;
        ASSERT_EQ(has.markers.size(), 1u) << what;
        EXPECT_EQ(has.markers[0].point_index, 5u) << what;
    };
    check(id, "original");
    check(ui.fig_mgr->duplicate_figure(id), "copy");
    check(id, "original after the copy");
    ASSERT_TRUE(ui.fig_mgr->close_figure(id));
    step(t.app, 2);
    check(ui.fig_mgr->reopen_closed(), "reopened");
}

// A click is a press and a release on the x: a press can be taken back.
TEST(WindowedTabs, TheCloseButtonClosesOnRelease)
{
    TabStrip t;
    if (!t.open(3))
        GTEST_SKIP() << "No window UI";
    const auto ids   = t.ui->fig_mgr->figure_ids();
    const auto tab_w = [&]
    {
        float w = 0.0f;
        t.io([&](ImGuiIO&) { w = ImGui::CalcTextSize("Figure 1").x + 28.0f; });
        return w;
    }();
    ASSERT_EQ(ids.size(), 3u);

    const float x = t.close_x(1, tab_w);
    t.left(x, true);
    EXPECT_EQ(t.ui->fig_mgr->count(), 3u) << "closed on the press";
    t.left(x - 40.0f, false);
    EXPECT_EQ(t.ui->fig_mgr->count(), 3u);
    EXPECT_NE(t.ui->fig_mgr->active_index(), ids[1]) << "the press on the x chose the tab";

    t.left(x, true);
    t.left(x, false);
    ASSERT_EQ(t.ui->fig_mgr->count(), 2u);
    EXPECT_EQ(t.ui->fig_mgr->figure_ids(), (std::vector<FigureId>{ids[0], ids[2]}));
}

// Tabs that do not fit are reached with the wheel, not only from the list.
TEST(WindowedTabs, TheWheelMovesTheShownTabs)
{
    TabStrip t;
    if (!t.open(20))
        GTEST_SKIP() << "No window UI";
    const auto ids         = t.ui->fig_mgr->figure_ids();
    float      x           = 15.0f;
    const auto first_shown = [&]
    {
        x = 60.0f - x;   // not twice in one place: a double-click renames
        t.left(x, true);
        t.left(x, false);
        const auto it = std::find(ids.begin(), ids.end(), t.ui->fig_mgr->active_index());
        return it - ids.begin();
    };
    t.ui->fig_mgr->queue_switch(ids.back());
    step(t.app, 3);
    const auto first = first_shown();
    ASSERT_GT(first, 5);
    t.wheel(200.0f, 3.0f);
    EXPECT_EQ(first_shown(), first - 3);
    t.wheel(200.0f, 100.0f);
    EXPECT_EQ(first_shown(), 0);
    t.wheel(200.0f, -2.0f);
    EXPECT_EQ(first_shown(), 2);
}

// The strip is drawn until the tab that was active before has its normal look.
TEST(WindowedTabs, FramesAreDrawnUntilTheTabsAreAtRest)
{
    TabStrip t;
    if (!t.open(3))
        GTEST_SKIP() << "No window UI";
    // The animations take time, not a number of frames.
    const auto comes_to_rest = [&]
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (t.ui->imgui_ui->has_active_chrome_animations()
               && std::chrono::steady_clock::now() < end)
            step(t.app, 10);
        return !t.ui->imgui_ui->has_active_chrome_animations();
    };
    const auto ids = t.ui->fig_mgr->figure_ids();
    step(t.app, 60);
    ASSERT_TRUE(comes_to_rest());
    t.ui->fig_mgr->queue_switch(ids[t.ui->fig_mgr->active_index() == ids[0] ? 1 : 0]);
    step(t.app, 2);
    EXPECT_TRUE(t.ui->imgui_ui->has_active_chrome_animations());
    EXPECT_TRUE(comes_to_rest());
}
