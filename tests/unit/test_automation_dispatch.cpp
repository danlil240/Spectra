#include <gtest/gtest.h>

#include "ui/automation/automation_dispatch.hpp"
#include "ui/automation/automation_json.hpp"
#include "ui/automation/automation_server.hpp"

#ifndef _WIN32
    #include <sys/socket.h>
    #include <sys/un.h>
    #include <unistd.h>

    #include <cstring>
    #include <string>
    #include <vector>
#endif

using namespace spectra;

TEST(AutomationDispatch, JsonHasKeyFindsPresentKey)
{
    EXPECT_TRUE(json_has_key(R"({"command_id":"view.reset"})", "command_id"));
    EXPECT_TRUE(json_has_key(R"({"x":1.5,"y":2.0})", "x"));
}

TEST(AutomationDispatch, JsonHasKeyMissingKey)
{
    EXPECT_FALSE(json_has_key(R"({"x":1.5})", "y"));
    EXPECT_FALSE(json_has_key("{}", "command_id"));
}

TEST(AutomationDispatch, ValidateRequiredStringParam)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "command_id", .kind = ParamKind::String, .required = true},
    };
    EXPECT_TRUE(validate_automation_params(R"({"command_id":"view.reset"})", specs, error));
    EXPECT_FALSE(validate_automation_params(R"({"command_id":""})", specs, error));
    EXPECT_FALSE(validate_automation_params("{}", specs, error));
    EXPECT_EQ(error, "Missing parameter: command_id");
}

TEST(AutomationDispatch, ValidateOptionalParamSkipped)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "path", .kind = ParamKind::String, .required = false},
    };
    EXPECT_TRUE(validate_automation_params("{}", specs, error));
}

TEST(AutomationDispatch, ValidateRequiredNumericParam)
{
    std::string                  error;
    const std::vector<ParamSpec> specs{
        {.name = "figure_id", .kind = ParamKind::Int, .required = true},
    };
    EXPECT_TRUE(validate_automation_params(R"({"figure_id":3})", specs, error));
    EXPECT_FALSE(validate_automation_params("{}", specs, error));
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
    req.id          = 42;
    req.params_json = "{}";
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
#endif
