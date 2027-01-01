#include <gtest/gtest.h>

#include "ui/automation/automation_dispatch.hpp"
#include "ui/automation/automation_json.hpp"
#include "ui/automation/automation_server.hpp"

#ifndef _WIN32
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <sys/un.h>
    #include <unistd.h>

    #include <chrono>
    #include <csignal>
    #include <cstring>
    #include <future>
    #include <string>
    #include <thread>
    #include <vector>
#endif

using namespace spectra;

TEST(AutomationDispatch, ValidateRequiredStringParam)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "command_id", .kind = ParamKind::String, .required = true},
    };
    EXPECT_TRUE(
        validate_automation_params(read_json(R"({"command_id":"view.reset"})"), specs, error));
    EXPECT_FALSE(validate_automation_params(read_json(R"({"command_id":""})"), specs, error));
    EXPECT_FALSE(validate_automation_params(read_json("{}"), specs, error));
    EXPECT_EQ(error, "Missing parameter: command_id");
}

TEST(AutomationDispatch, ValidateOptionalParamSkipped)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "path", .kind = ParamKind::String, .required = false},
    };
    EXPECT_TRUE(validate_automation_params(read_json("{}"), specs, error));
}

TEST(AutomationDispatch, ValidateRequiredNumericParam)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "figure_id", .kind = ParamKind::Int, .required = true},
    };
    EXPECT_TRUE(validate_automation_params(read_json(R"({"figure_id":3})"), specs, error));
    EXPECT_FALSE(validate_automation_params(read_json("{}"), specs, error));
}

TEST(AutomationDispatch, OptionalParamsAreCheckedWhenGiven)
{
    const std::vector<ParamSpec> specs{
        {.name = "count", .kind = ParamKind::Int, .required = false, .min = 1, .max = 10'000'000},
        {.name = "x", .kind = ParamKind::Number, .required = false},
        {.name     = "type",
         .kind     = ParamKind::String,
         .required = false,
         .choices  = "line|scatter|bar"},
        {.name = "values", .kind = ParamKind::NumberList, .required = false},
    };
    const auto check = [&](const char* json)
    {
        std::string error;
        return validate_automation_params(read_json(json), specs, error) ? "taken" : error;
    };
    EXPECT_EQ(check(R"({"count":1})"), "taken");
    EXPECT_EQ(check(R"({"count":10000000,"x":-1.5e2})"), "taken");
    EXPECT_EQ(check(R"({"count":3.0,"x":3})"), "taken");
    EXPECT_EQ(check(R"({"count":"3"})"), "taken");   // older scripts send text
    EXPECT_EQ(check(R"({"count":null,"type":null,"values":null})"), "taken");
    EXPECT_EQ(check(R"({"type":"scatter","values":[1,2]})"), "taken");
    EXPECT_EQ(check(R"({"type":""})"), "taken");   // the MCP default of a label or type

    EXPECT_EQ(check(R"({"count":0})"), "count must be between 1 and 10000000");
    EXPECT_EQ(check(R"({"count":-5})"), "count must be between 1 and 10000000");
    EXPECT_EQ(check(R"({"count":1e300})"), "count must be between 1 and 10000000");
    EXPECT_EQ(check(R"({"count":2.5})"), "count must be a whole number");
    EXPECT_EQ(check(R"({"count":"many"})"), "count must be a number");
    EXPECT_EQ(check(R"({"count":"3 of 4"})"), "count must be a number");
    EXPECT_EQ(check(R"({"count":[3]})"), "count must be a number");
    EXPECT_EQ(check(R"({"x":true})"), "x must be a number");
    EXPECT_EQ(check(R"({"x":1e999})"), "x must be a number");
    EXPECT_EQ(check(R"({"x":NaN})"), "x must be a number");
    EXPECT_EQ(check(R"({"type":"heatmap"})"), "type must be one of: line, scatter, bar");
    EXPECT_EQ(check(R"({"type":["line"]})"), "type must be text");
    EXPECT_EQ(check(R"({"values":5})"), "values must be a list of numbers");
}

TEST(AutomationDispatch, CheckContextUiContextMissing)
{
    std::string      error;
    WindowUIContext* ui = nullptr;
    EXPECT_FALSE(check_automation_context(AutomationContextFlag::UiContext, nullptr, ui, error));
    EXPECT_EQ(error, "No UI context");
}

TEST(AutomationDispatch, CheckContextNoneAlwaysPasses)
{
    std::string      error;
    WindowUIContext* ui = nullptr;
    EXPECT_TRUE(check_automation_context(AutomationContextFlag::None, nullptr, ui, error));
}

TEST(AutomationDispatch, SerializeHandlerCatalog)
{
    std::vector<AutomationHandlerEntry> catalog;
    catalog.push_back(automation_handler("ping",
                                         "Ping the application.",
                                         AutomationContextFlag::None,
                                         {},
                                         [](AutomationRequest&, App*, WindowUIContext*) {}));

    const std::string json = serialize_handler_catalog(catalog);
    EXPECT_NE(json.find("\"method\":\"ping\""), std::string::npos);
    EXPECT_NE(json.find("\"description\":\"Ping the application.\""), std::string::npos);
}

TEST(AutomationDispatch, TheCatalogNamesTheLimits)
{
    const std::string json = serialize_handler_catalog(make_figure_handlers());
    EXPECT_NE(
        json.find(
            R"({"name":"n_points","type":"integer","required":false,"minimum":1,"maximum":10000000})"),
        std::string::npos)
        << json;
    EXPECT_NE(
        json.find(
            R"({"name":"type","type":"string","required":false,"enum":["line","scatter","bar","histogram"]})"),
        std::string::npos)
        << json;
    EXPECT_NE(json.find(R"({"name":"figure_id","type":"integer","required":true})"),
              std::string::npos)
        << json;
}

TEST(AutomationDispatch, WrapHandlerRejectsMissingParams)
{
    AutomationHandlerEntry entry =
        automation_handler("test_method",
                           "Test handler.",
                           AutomationContextFlag::None,
                           {{.name = "command_id", .kind = ParamKind::String, .required = true}},
                           [](AutomationRequest& req, App*, WindowUIContext*)
                           { req.response_json = json_ok(req.id); });

    auto              fn = wrap_automation_handler(std::move(entry));
    AutomationRequest req;
    req.id     = 42;
    req.params = read_json("{}");
    fn(req, nullptr, nullptr);
    EXPECT_NE(req.response_json.find("\"ok\":false"), std::string::npos);
    EXPECT_NE(req.response_json.find("Missing parameter: command_id"), std::string::npos);
}

#ifndef _WIN32
// stop() closed the sockets its client threads still used and closed again,
// and did not wait for them.
TEST(AutomationServer, StopWaitsForItsClients)
{
    const std::string path = "/tmp/spectra_auto_stop_" + std::to_string(::getpid()) + ".sock";
    for (int round = 0; round < 10; ++round)
    {
        AutomationServer server;
        ASSERT_TRUE(server.start(path));
        std::vector<int> clients;
        for (int i = 0; i < 4; ++i)
        {
            const int   fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
            ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
            // Nobody answers this one: the client thread is waiting when we stop.
            const std::string req = "{\"method\":\"ping\",\"params\":{}}\n";
            ASSERT_EQ(::write(fd, req.data(), req.size()), static_cast<ssize_t>(req.size()));
            clients.push_back(fd);
        }
        server.stop();
        for (int fd : clients)
        {
            char buf[256];
            while (::read(fd, buf, sizeof(buf)) > 0)
            {
            }
            EXPECT_EQ(::close(fd), 0);   // still ours, not closed by the server
        }
    }
}

// Nobody will answer it any more: the client hears why, and at once.
TEST(AutomationServer, AnOpenRequestIsAnsweredWhenTheServerStops)
{
    const std::string path = "/tmp/spectra_auto_open_" + std::to_string(::getpid()) + ".sock";
    AutomationServer  server;
    ASSERT_TRUE(server.start(path));
    auto answer =
        std::async(std::launch::async,
                   [&] { return server.invoke("wait_frames", {}, std::chrono::seconds(5)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));   // it waits
    server.stop();
    ASSERT_EQ(answer.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    const std::string text = answer.get();
    EXPECT_NE(text.find("\"ok\":false"), std::string::npos) << text;
    EXPECT_NE(text.find("The app is closing"), std::string::npos) << text;
}

// A request without an end filled the memory.
TEST(AutomationServer, ARequestWithoutAnEndIsRefused)
{
    const std::string path = "/tmp/spectra_auto_long_" + std::to_string(::getpid()) + ".sock";
    AutomationServer  server;
    ASSERT_TRUE(server.start(path));
    const int   fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);

    ::signal(SIGPIPE, SIG_IGN);
    // A server that stops reading fails the test, not hangs it.
    const timeval limit{10, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    const std::string part(1u << 20, 'x');
    size_t            sent = 0;
    while (sent < (100u << 20))
    {
        const ssize_t n = ::write(fd, part.data(), part.size());
        if (n <= 0)
            break;
        sent += static_cast<size_t>(n);
    }
    EXPECT_GE(sent, 64u << 20);
    EXPECT_LT(sent, 100u << 20);
    std::string answer(4096, '\0');
    const auto  n = ::read(fd, answer.data(), answer.size());
    answer.resize(n > 0 ? static_cast<size_t>(n) : 0);
    if (n > 0)   // else the connection was reset before the answer was read
    {
        EXPECT_NE(answer.find("Request too large"), std::string::npos) << answer;
    }
    ::close(fd);
}
#endif
