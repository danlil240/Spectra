// Automation add_series handler: JSON-escaped labels arrive decoded on the series.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>

#include <chrono>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef _WIN32
    #include <unistd.h>
#endif

#include "env_guard.hpp"
#include "ui/automation/automation_dispatch.hpp"
#include "ui/automation/automation_handler.hpp"
#include "ui/automation/automation_json.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/automation/automation_server.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "imgui_internal.h"
#endif

using namespace spectra;

namespace
{

const AutomationHandlerEntry* find_handler(const std::vector<AutomationHandlerEntry>& v,
                                           const std::string&                         method)
{
    for (const auto& e : v)
        if (e.method == method)
            return &e;
    return nullptr;
}

// Calls @p method as a client does, with the check of its parameters.
std::string call(const std::vector<AutomationHandlerEntry>& handlers,
                 const std::string&                         method,
                 const std::string&                         params,
                 App&                                       app,
                 WindowUIContext*                           ui = nullptr)
{
    const auto* entry = find_handler(handlers, method);
    if (!entry)
        return "no such method";
    AutomationRequest req;
    req.id     = 1;
    req.method = method;
    req.params = read_json(params);
    wrap_automation_handler (*entry)(req, &app, ui);
    return req.response_json;
}

}   // namespace

TEST(AutomationAddSeries, WrongInputIsRefused)
{
    App               app({.headless = true, .socket_path = ""});
    Figure&           fig      = app.figure({.width = 320, .height = 240});
    const std::string id       = std::to_string(app.figure_registry().find_id(&fig));
    const auto        handlers = make_figure_handlers();
    const auto        add      = [&](const std::string& rest)
    { return call(handlers, "add_series", "{\"figure_id\":" + id + rest + "}", app); };
    const auto refused = [&](const std::string& rest, const std::string& why)
    {
        const std::string answer = add(rest);
        EXPECT_NE(answer.find("\"ok\":false"), std::string::npos) << rest << " -> " << answer;
        EXPECT_NE(answer.find(why), std::string::npos) << rest << " -> " << answer;
    };

    refused(R"(,"n_points":-5)", "n_points must be between 1 and 10000000");
    refused(R"(,"n_points":10000001)", "n_points must be between 1 and 10000000");
    refused(R"(,"type":"histogram","y":[1,2],"bins":0)", "bins must be between 1 and 100000");
    refused(R"(,"type":"histogram","y":[1,2],"bins":100001)", "bins must be between");
    refused(R"(,"type":"heatmap")", "type must be one of: line, scatter, bar, histogram");
    refused(R"(,"x":[1,2,3],"y":[1,2])", "x and y must have the same length: 3 and 2");
    refused(R"(,"x":["a"],"y":[1])", "x[0] is not a number");
    refused(R"(,"x":[],"y":[])", "y is empty");
    refused(R"(,"y":[])", "y is empty");
    refused(R"(,"x":[1,2])", "Missing parameter: y");
    for (const auto& ax : fig.axes())
        EXPECT_TRUE(!ax || ax->series().empty());
}

TEST(AutomationAddSeries, WhatIsStillTaken)
{
    App               app({.headless = true, .socket_path = ""});
    Figure&           fig      = app.figure({.width = 320, .height = 240});
    const std::string id       = std::to_string(app.figure_registry().find_id(&fig));
    const auto        handlers = make_figure_handlers();
    const auto        line     = [&](const std::string& rest) -> const LineSeries*
    {
        const std::string answer =
            call(handlers, "add_series", "{\"figure_id\":" + id + rest + "}", app);
        EXPECT_NE(answer.find("\"ok\":true"), std::string::npos) << rest << " -> " << answer;
        if (fig.axes().empty() || fig.axes()[0]->series().empty())
            return nullptr;
        return dynamic_cast<const LineSeries*>(fig.axes()[0]->series().back().get());
    };
    // As the MCP server sends a call with nothing but the figure.
    const LineSeries* s = line(R"(,"type":"line","n_points":100,"label":"")");
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->point_count(), 100u);
    s = line(R"(,"n_points":7,"x":null,"y":null,"label":null)");
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->point_count(), 7u);
    EXPECT_EQ(s->label(), "");
    // More values than the 100 of the sample: x is their index.
    std::string y = "1";
    for (int i = 1; i < 250; ++i)
        y += ",2";
    s = line(",\"y\":[" + y + "]");
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->point_count(), 250u);
    EXPECT_DOUBLE_EQ(s->x_at(249), 249.0);
}

TEST(AutomationFigureInfo, EverySeriesHasItsKindAndSize)
{
    App                      app({.headless = true, .socket_path = ""});
    Figure&                  fig = app.figure({.width = 320, .height = 240});
    const std::vector<float> v{1.0f, 2.0f, 4.0f};
    const std::vector<float> grid{1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    Axes&                    ax = fig.subplot(1, 2, 1);
    ax.box_plot().add_box(1.0f, v).label("boxes");
    ax.violin().add_violin(1.0f, v);
    ax.stem(v, v);
    ax.band(v, v, v);
    ax.heatmap(grid, 3, 2).label("heat");
    ax.contour(grid, 3, 2);
    ax.shapes().rect(0.0f, 0.0f, 1.0f, 1.0f);
    ax.histogram(v, 5);
    Axes3D& ax3 = fig.subplot3d(1, 2, 2);
    ax3.surface(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f}, grid)
        .label("surf");
    ax3.line3d(v, v, v);
    ax3.scatter3d(v, v, v);

    const auto        handlers = make_figure_handlers();
    const std::string id       = std::to_string(app.figure_registry().find_id(&fig));
    const std::string info  = call(handlers, "get_figure_info", "{\"figure_id\":" + id + "}", app);
    const auto        entry = [](const char* label, const char* type, int count)
    {
        return std::string(R"({"label":")") + label + R"(","type":")" + type
               + R"(","visible":true,"point_count":)" + std::to_string(count) + "}";
    };
    for (const std::string& part : {entry("boxes", "box", 1),
                                    entry("", "violin", 1),
                                    entry("", "stem", 3),
                                    entry("", "band", 3),
                                    entry("heat", "image", 6),
                                    entry("", "contour", 6),
                                    entry("", "shapes", 1),
                                    entry("", "histogram", 5),
                                    entry("surf", "surface", 6),
                                    entry("", "line3d", 3),
                                    entry("", "scatter3d", 3)})
        EXPECT_NE(info.find(part), std::string::npos) << part << " not in " << info;
    EXPECT_EQ(info.find("unknown"), std::string::npos) << info;
    const std::string state = call(handlers, "get_state", "{}", app);
    EXPECT_NE(state.find("\"total_series\":11"), std::string::npos) << state;
}

// Mode bands and events of a log are drawn as series: a client can tell them from the data.
TEST(AutomationFigureInfo, ReferenceLinesAreMarked)
{
    App                      app({.headless = true, .socket_path = ""});
    Figure&                  fig = app.figure({.width = 320, .height = 240});
    Axes&                    ax  = fig.subplot(1, 1, 1);
    const std::vector<float> v{1.0f, 2.0f};
    ax.line(v, v).label("vx");
    ax.line(v, v).label("Armed").set_reference_line(true);
    const std::string info =
        call(make_figure_handlers(),
             "get_figure_info",
             "{\"figure_id\":" + std::to_string(app.figure_registry().find_id(&fig)) + "}",
             app);
    EXPECT_NE(info.find(R"({"label":"vx","type":"line","visible":true,"point_count":2})"),
              std::string::npos)
        << info;
    EXPECT_NE(
        info.find(
            R"({"label":"Armed","type":"line","visible":true,"point_count":2,"reference_line":true})"),
        std::string::npos)
        << info;
}

// A headless app has no window that writes the image after its next frame.
TEST(AutomationCapture, AHeadlessAppWritesTheScreenshotAtOnce)
{
    const auto     dir = std::filesystem::temp_directory_path() / "spectra_capture_headless";
    test::EnvGuard env("SPECTRA_CAPTURE_DIR");
    env.set(dir.string());
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();
    const std::string answer = call(make_capture_handlers(),
                                    "capture_screenshot",
                                    R"({"path":"plot"})",
                                    app,
                                    app.ui_context());
    EXPECT_NE(answer.find("plot.png\",\"width\":320,\"height\":240"), std::string::npos) << answer;
    EXPECT_TRUE(std::filesystem::exists(dir / "plot.png"));
    app.shutdown_runtime();
    std::filesystem::remove_all(dir);
}

TEST(AutomationInput, WrongNumbersAreRefused)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();
    auto* ui = app.ui_context();
    ASSERT_NE(ui, nullptr);

    auto handlers = make_input_handlers();
    for (auto& e : make_window_handlers())
        handlers.push_back(std::move(e));
    for (auto& e : make_figure_handlers())
        handlers.push_back(std::move(e));
    struct Call
    {
        const char* method;
        const char* params;
        const char* answer;
    };
    for (const Call& c :
         {Call{"mouse_click", R"({"x":40,"y":50,"button":99})", "button must be between 0 and 4"},
          Call{"mouse_click", R"({"x":40,"y":50,"button":-1})", "button must be between 0 and 4"},
          Call{"mouse_click",
               R"({"x":40,"y":50,"button":1e300})",
               "button must be between 0 and 4"},
          Call{"mouse_click", R"({"x":1e300,"y":50})", "x must be between"},
          Call{"double_click", R"({"x":40,"y":50,"button":5})", "button must be between 0 and 4"},
          Call{"mouse_drag",
               R"({"x1":30,"y1":30,"x2":90,"y2":60,"steps":2000000000})",
               "steps must be between 1 and 1000"},
          Call{"resize_window", R"({"width":0,"height":0})", "width must be between 1 and 16384"},
          Call{"resize_window",
               R"({"width":-100,"height":-100})",
               "width must be between 1 and 16384"},
          Call{"create_figure",
               R"({"width":800,"height":70000})",
               "height must be between 1 and 16384"},
          Call{"switch_figure", R"({"figure_id":4711})", "Figure not found"}})
    {
        const std::string answer = call(handlers, c.method, c.params, app, ui);
        EXPECT_NE(answer.find("\"ok\":false"), std::string::npos) << c.params << " -> " << answer;
        EXPECT_NE(answer.find(c.answer), std::string::npos) << c.params << " -> " << answer;
    }
    app.shutdown_runtime();
}

#ifdef SPECTRA_USE_IMGUI
TEST(AutomationInput, TextIsTypedAsCharactersNotBytes)
{
    App             app({.headless = true, .socket_path = ""});
    WindowUIContext ui;   // without an ImGui of its own: the current one is used
    ImGuiContext*   before = ImGui::GetCurrentContext();
    ImGuiContext*   imgui  = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui);

    const std::string answer = call(make_input_handlers(),
                                    "text_input",
                                    "{\"text\":\"\xC3\xA9p \xE2\x80\x93 \xD7\xA9\"}",
                                    app,
                                    &ui);
    EXPECT_NE(answer.find("{\"chars\":6}"), std::string::npos) << answer;

    std::vector<unsigned int> typed;
    for (const ImGuiInputEvent& e : imgui->InputEventsQueue)
        if (e.Type == ImGuiInputEventType_Text)
            typed.push_back(e.Text.Char);
    EXPECT_EQ(typed, (std::vector<unsigned int>{0xE9, 'p', ' ', 0x2013, ' ', 0x5E9}));

    ImGui::DestroyContext(imgui);
    ImGui::SetCurrentContext(before);
}
#endif

#ifndef _WIN32
// Whatever goes wrong in a call: the caller hears of it and the app goes on.
TEST(AutomationServer, AFailingCallIsAnswered)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();
    auto* ui = app.ui_context();
    ASSERT_NE(ui, nullptr);
    ui->cmd_registry.register_command("test.fails",
                                      "Fails",
                                      [] { throw std::runtime_error("no such table"); });

    AutomationServer  server;
    const std::string path = "/tmp/spectra_auto_fail_" + std::to_string(::getpid()) + ".sock";
    ASSERT_TRUE(server.start(path));
    auto answer = std::async(
        std::launch::async,
        [&] {
            return server.invoke("execute_command", read_request(R"({"command_id":"test.fails"})"));
        });
    while (answer.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready)
        server.poll(app, ui);
    const std::string text = answer.get();
    EXPECT_NE(text.find("\"ok\":false"), std::string::npos) << text;
    EXPECT_NE(text.find("no such table"), std::string::npos) << text;
    server.stop();
    app.shutdown_runtime();
}
#endif

TEST(AutomationAddSeries, EscapedLabelIsDecodedOnSeries)
{
    App     app({.headless = true, .socket_path = ""});
    Figure& fig    = app.figure({.width = 320, .height = 240});
    auto    fig_id = app.figure_registry().find_id(&fig);
    ASSERT_NE(fig_id, 0u);

    const auto  handlers = make_figure_handlers();
    const auto* add      = find_handler(handlers, "add_series");
    ASSERT_NE(add, nullptr);

    AutomationRequest req;
    req.id     = 7;
    req.method = "add_series";
    req.params = read_json("{\"figure_id\":" + std::to_string(fig_id)
                           + R"(,"type":"line","x":[0,1,2],"y":[0,1,4],)"
                           + R"("label":"Signal A \u2014 \"\u0394t\" \ud83d\ude00\nline2"})");
    add->handler(req, &app, nullptr);

    EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos) << req.response_json;
    ASSERT_FALSE(fig.axes().empty());
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0]->label(),
              "Signal A \xE2\x80\x94 \"\xCE\x94t\" \xF0\x9F\x98\x80\nline2");
}

// Figure::axes() has no axes where the plot is 3D: this and the next one ended
// the program on a figure whose first plot is 3D.
TEST(AutomationAddSeries, AMixedFigureGetsItInItsFirst2DPlot)
{
    const auto  handlers = make_figure_handlers();
    const auto* add      = find_handler(handlers, "add_series");
    ASSERT_NE(add, nullptr);
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        App     app({.headless = true, .socket_path = ""});
        Figure& fig  = app.figure({.width = 320, .height = 240});
        Axes3D& in3d = fig.subplot3d(1, 2, cell_3d);
        Axes&   in2d = fig.subplot(1, 2, 3 - cell_3d);

        AutomationRequest req;
        req.id     = 1;
        req.method = "add_series";
        req.params =
            read_json("{\"figure_id\":" + std::to_string(app.figure_registry().find_id(&fig))
                      + R"(,"type":"line","x":[0,1,2],"y":[0,1,4]})");
        add->handler(req, &app, nullptr);
        EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos) << req.response_json;
        EXPECT_EQ(in2d.series().size(), 1u);
        EXPECT_TRUE(in3d.series().empty());
    }
}

TEST(AutomationFuzz, UpdateDataOfAMixedFigure)
{
    const auto  handlers = make_fuzz_handlers();
    const auto* fuzz     = find_handler(handlers, "fuzz_step");
    ASSERT_NE(fuzz, nullptr);
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        App     app({.headless = true, .socket_path = ""});
        Figure& fig = app.figure({.width = 320, .height = 240});
        fig.subplot3d(1, 2, cell_3d);
        fig.subplot(1, 2, 3 - cell_3d)
            .line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});

        AutomationRequest req;
        req.id     = 1;
        req.method = "fuzz_step";
        req.params = read_json(R"({"seed":1,"action":"UpdateData"})");
        fuzz->handler(req, &app, nullptr);
        EXPECT_NE(req.response_json.find("\"points\":3"), std::string::npos) << req.response_json;
    }
}

// Injected input (MCP mouse_move, key_press, text_input, scroll, drag,
// double click) must wake an idle window like real input; only mouse_click
// did, so the rest was seen on the next unrelated frame (QA fix round, X6).
TEST(AutomationInput, InjectedInputWakesTheIdleRenderer)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();
    auto* ui   = app.ui_context();
    auto* sess = app.session();
    ASSERT_NE(ui, nullptr);
    ASSERT_NE(sess, nullptr);

    const auto handlers = make_input_handlers();
    struct Call
    {
        const char* method;
        const char* params;
    };
    for (const Call& c : {Call{"mouse_move", R"({"x":40,"y":50})"},
                          Call{"mouse_click", R"({"x":40,"y":50})"},
                          Call{"double_click", R"({"x":40,"y":50})"},
                          Call{"mouse_drag", R"({"x1":40,"y1":50,"x2":60,"y2":70})"},
                          Call{"scroll", R"({"x":40,"y":50,"dy":1})"},
                          Call{"key_press", R"({"key":65})"},
                          Call{"text_input", R"({"text":"ab"})"}})
    {
        // Let the window go idle first.
        for (int i = 0; i < 20 && !sess->redraw_tracker().is_idle(); ++i)
            app.step();
        ASSERT_TRUE(sess->redraw_tracker().is_idle()) << c.method;

        const auto* h = find_handler(handlers, c.method);
        ASSERT_NE(h, nullptr) << c.method;
        AutomationRequest req;
        req.id     = 1;
        req.method = c.method;
        req.params = read_json(c.params);
        h->handler(req, &app, ui);
        EXPECT_NE(req.response_json.find("\"ok\":true"), std::string::npos)
            << c.method << ": " << req.response_json;
        EXPECT_TRUE(sess->redraw_tracker().needs_redraw()) << c.method << " left the window idle";
    }
    app.shutdown_runtime();
}
