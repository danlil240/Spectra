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
#include <fstream>
#include <future>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
    #include <arpa/inet.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <sys/un.h>
    #include <unistd.h>

    #include <cstring>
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

#ifndef _WIN32
namespace
{

// Sends @p request from a thread of its own and returns all that comes back
// until the server closes the connection.
std::future<std::string> ask(const sockaddr_storage& addr, socklen_t size, std::string request)
{
    return std::async(std::launch::async,
                      [addr, size, request = std::move(request)]
                      {
                          const int     fd = ::socket(addr.ss_family, SOCK_STREAM, 0);
                          const timeval limit{10, 0};
                          ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
                          std::string text;
                          if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), size) == 0
                              && ::write(fd, request.data(), request.size())
                                     == static_cast<ssize_t>(request.size()))
                          {
                              char    buf[4096];
                              ssize_t n;
                              while ((n = ::read(fd, buf, sizeof(buf))) > 0)
                                  text.append(buf, static_cast<size_t>(n));
                          }
                          ::close(fd);
                          return text;
                      });
}

std::future<std::string> ask_socket(const std::string& path, const std::string& request)
{
    sockaddr_storage addr{};
    auto&            un = reinterpret_cast<sockaddr_un&>(addr);
    un.sun_family       = AF_UNIX;
    std::strncpy(un.sun_path, path.c_str(), sizeof(un.sun_path) - 1);
    return ask(addr, sizeof(un), request + "\n");
}

std::future<std::string> ask_mcp(uint16_t port, const std::string& body)
{
    sockaddr_storage addr{};
    auto&            in = reinterpret_cast<sockaddr_in&>(addr);
    in.sin_family       = AF_INET;
    in.sin_port         = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &in.sin_addr);
    return ask(addr,
               sizeof(in),
               "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer quit-token\r\n"
               "Content-Type: application/json\r\nContent-Length: "
                   + std::to_string(body.size()) + "\r\n\r\n" + body);
}

}   // namespace

// The app hung for 30 s when it was closed while a client waited for frames.
TEST(AutomationQuit, OpenRequestsAreAnsweredAndTheAppEndsAtOnce)
{
    const auto dir = std::filesystem::temp_directory_path()
                     / ("spectra_auto_quit_" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    test::EnvGuard runtime_dir{"XDG_RUNTIME_DIR"};
    test::EnvGuard socket_path{"SPECTRA_AUTO_SOCKET"};
    test::EnvGuard token{"SPECTRA_MCP_TOKEN"};
    runtime_dir.set(dir.string());
    socket_path.set((dir / "auto.sock").string());
    token.set("quit-token");

    AppConfig config;
    config.headless          = true;
    config.socket_path       = "";
    config.enable_automation = true;
    App app(config);
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    app.figure({.width = 320, .height = 240}).subplot(1, 1, 1);
    app.init_runtime();

    std::ifstream     in(dir / ("spectra-mcp-" + std::to_string(::getpid()) + ".json"));
    const std::string published{std::istreambuf_iterator<char>(in), {}};
    const std::string host = "http://127.0.0.1:";
    const size_t      at   = published.find(host);
    ASSERT_NE(at, std::string::npos) << published;
    const auto port = static_cast<uint16_t>(std::stoi(published.substr(at + host.size())));

    auto by_mcp = ask_mcp(
        port,
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"wait_frames","arguments":{"count":600}}})");
    auto by_socket = ask_socket((dir / "auto.sock").string(),
                                R"({"method":"wait_frames","params":{"count":600}})");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));   // both wait

    const auto start = std::chrono::steady_clock::now();
    app.shutdown_runtime();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
    const std::string mcp_answer    = by_mcp.get();
    const std::string socket_answer = by_socket.get();
    EXPECT_NE(mcp_answer.find("The app is closing"), std::string::npos) << mcp_answer;
    EXPECT_NE(socket_answer.find("The app is closing"), std::string::npos) << socket_answer;
    std::filesystem::remove_all(dir);
}

// As with app.quit: the answer is there, and the server stops before it was sent.
TEST(AutomationQuit, AnAnswerThatIsReadyIsStillSent)
{
    App               app({.headless = true, .socket_path = ""});
    const std::string path = "/tmp/spectra_auto_ready_" + std::to_string(::getpid()) + ".sock";
    for (int round = 0; round < 5; ++round)
    {
        AutomationServer server;
        ASSERT_TRUE(server.start(path));
        auto answer = ask_socket(path, R"({"method":"ping","params":{}})");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        server.poll(app, nullptr);
        server.stop();
        const std::string text = answer.get();
        EXPECT_NE(text.find("\"ok\":true"), std::string::npos) << text;
    }
}
#endif
