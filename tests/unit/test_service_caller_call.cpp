// test_service_caller_call.cpp — real service calls through ServiceCaller.
//
// Covers the type-erased call path (rclcpp::GenericClient, ROS 2 Jazzy or later):
//   - request building from JSON through the rosidl introspection type support,
//   - response decoding back to JSON,
//   - timeouts, unavailable services, late responses, bad request JSON,
//   - the call history fields.
//
// The server is an in-process node on its own executor thread.  rcl_interfaces
// (GetParameters) and std_srvs (SetBool) are used; std_srvs is only touched by name
// (dlopen), so the test needs no compile-time dependency on it.
//
// On Humble (no GenericClient) only the "not supported" behaviour and the codec tests
// run.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <rcl_interfaces/srv/get_parameters.hpp>
#include <rclcpp/rclcpp.hpp>

#include "service_caller.hpp"
#include "service_message_codec.hpp"
#include "ui/service_caller_panel.hpp"

using namespace spectra::adapters::ros2;
namespace codec = spectra::adapters::ros2::msg_codec;
using namespace std::chrono_literals;

namespace
{

class RclcppEnvironment : public ::testing::Environment
{
   public:
    void SetUp() override
    {
        if (!rclcpp::ok())
            rclcpp::init(0, nullptr);
    }
    void TearDown() override
    {
        if (rclcpp::ok())
            rclcpp::shutdown();
    }
};

// Wait until the record leaves Pending (or `limit` passes).
CallState wait_final(const ServiceCaller& caller, CallHandle h, std::chrono::milliseconds limit)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const CallRecord* rec = caller.record(h);
        if (rec && rec->state.load(std::memory_order_acquire) != CallState::Pending)
            return rec->state.load(std::memory_order_acquire);
        std::this_thread::sleep_for(10ms);
    }
    return CallState::Pending;
}

bool contains(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

// Server node + client node, each on its own executor thread.
class ServiceCallTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        server_ = std::make_shared<rclcpp::Node>("svc_call_test_server");
        server_->declare_parameter("answer", 42);
        slow_service_ = server_->create_service<rcl_interfaces::srv::GetParameters>(
            "/svc_call_test_slow",
            [this](const std::shared_ptr<rcl_interfaces::srv::GetParameters::Request>,
                   std::shared_ptr<rcl_interfaces::srv::GetParameters::Response> resp)
            {
                std::this_thread::sleep_for(700ms);
                slow_replied_.store(true);
                resp->values.emplace_back();
            });

        client_ = std::make_shared<rclcpp::Node>("svc_call_test_client");

        server_exec_.add_node(server_);
        client_exec_.add_node(client_);
        // Not spin(): a cancel() that comes before the thread has entered it is lost, and a
        // test that ends at once (Humble) would then hang in join().
        server_thread_ = std::thread([this] { spin_until_stopped(server_exec_); });
        client_thread_ = std::thread([this] { spin_until_stopped(client_exec_); });
    }

    void TearDown() override
    {
        caller_.reset();   // joins workers before the executors go away
        stop_spin_.store(true);
        server_exec_.cancel();
        client_exec_.cancel();
        if (server_thread_.joinable())
            server_thread_.join();
        if (client_thread_.joinable())
            client_thread_.join();
    }

    void spin_until_stopped(rclcpp::executors::SingleThreadedExecutor& exec)
    {
        while (rclcpp::ok() && !stop_spin_.load())
            exec.spin_once(10ms);
    }

    void make_caller()
    {
        caller_ = std::make_unique<ServiceCaller>(client_);
        caller_->add_service("/svc_call_test_server/get_parameters",
                             "rcl_interfaces/srv/GetParameters");
        caller_->add_service("/svc_call_test_slow", "rcl_interfaces/srv/GetParameters");
        caller_->add_service("/svc_call_test_nobody", "std_srvs/srv/SetBool");
    }

    rclcpp::Node::SharedPtr                                        server_;
    rclcpp::Node::SharedPtr                                        client_;
    rclcpp::Service<rcl_interfaces::srv::GetParameters>::SharedPtr slow_service_;
    rclcpp::executors::SingleThreadedExecutor                      server_exec_;
    rclcpp::executors::SingleThreadedExecutor                      client_exec_;
    std::thread                                                    server_thread_;
    std::thread                                                    client_thread_;
    std::atomic<bool>                                              stop_spin_{false};
    std::atomic<bool>                                              slow_replied_{false};
    std::unique_ptr<ServiceCaller>                                 caller_;
};

}   // namespace

// ===========================================================================
// Codec (no server, no GenericClient: works on Humble too)
// ===========================================================================

// A value outside the field's type used to wrap (256 in a uint8 became 0) and was sent.
TEST(ServiceCodec, NumbersOutsideTheFieldTypeAreRejected)
{
    const auto fill = [](const std::string& json, std::string& error)
    {
        const auto* ts =
            codec::load_introspection_type_support("rcl_interfaces/msg/ParameterValue");
        if (!ts)
        {
            error = "no type support";
            return false;
        }
        codec::MessageBuffer msg(ts);
        return codec::fill_message(ts, msg.data(), json, error);
    };
    const char* good[] = {R"({"type": 0})",
                          R"({"type": 255})",
                          R"({"type": "255"})",
                          R"({"byte_array_value": [0, 255]})",
                          R"({"integer_value": -9223372036854775808})",
                          R"({"integer_value": "9223372036854775807"})"};
    for (const char* json : good)
    {
        std::string error;
        EXPECT_TRUE(fill(json, error)) << json << ": " << error;
    }
    const char* bad[] = {R"({"type": 256})",
                         R"({"type": -1})",
                         R"({"type": "256"})",
                         R"({"type": 255.6})",
                         R"({"byte_array_value": [1, 256]})",
                         R"({"integer_value": 9223372036854775808})",
                         R"({"integer_value": 1e30})"};
    for (const char* json : bad)
    {
        std::string error;
        EXPECT_FALSE(fill(json, error)) << json;
        EXPECT_NE(error.find("fit"), std::string::npos) << json << ": " << error;
    }
}

// As "ros2 service call" does: a misspelt field is no reason to call with a default.
TEST(ServiceCodec, WhatDoesNotMatchTheMessageIsReported)
{
    const auto error_of = [](const std::string& type, const std::string& json)
    {
        const auto* ts = codec::load_introspection_type_support(type);
        if (!ts)
            return "no type support for " + type;
        codec::MessageBuffer msg(ts);
        std::string          error;
        return codec::fill_message(ts, msg.data(), json, error) ? std::string("ok") : error;
    };
    const std::string set = "rcl_interfaces/srv/SetParameters_Request";
    EXPECT_EQ(error_of(set, R"({"parameters": [{"name": "a", "value": {"type": 2}}]})"), "ok");
    EXPECT_EQ(error_of(set, R"({"parameters": [{"name": "a", "value.integer_value": 2.0}]})"),
              "ok");
    EXPECT_EQ(error_of(set, R"({"parameters": [{}, {"name": "a", "value": {"int_value": 5}}]})"),
              "parameters[1]: No field 'int_value' in ParameterValue");
    EXPECT_EQ(error_of(set, R"({"parameters": [{"value": {"integer_value": 1.7}}]})"),
              "parameters[0]: Field 'value.integer_value': value 1.7 does not fit its type");
    EXPECT_EQ(error_of(set, R"({"parameters": [{"value.kind": 1}]})"),
              "parameters[0]: No field 'kind' in ParameterValue");
    EXPECT_EQ(error_of(set, R"({"parameters": [{"value": 5}]})"),
              "parameters[0]: Field 'value': 5 is not an object with fields");
    EXPECT_EQ(error_of(set, R"({"parameters": [7]})"),
              "parameters[0]: 7 is not an object with fields");
    EXPECT_EQ(error_of(set, R"({"parameters": "a"})"), "Field 'parameters': \"a\" is not a list");
    EXPECT_EQ(error_of(set, R"({"name.first": 1})"), "No field 'name' in SetParameters_Request");

    // A list of fixed length: 36 numbers.  Fewer leave the rest as it is.
    std::string numbers = "1";
    for (int i = 1; i < 36; ++i)
        numbers += ", 1";
    const std::string pose = "geometry_msgs/msg/PoseWithCovariance";
    EXPECT_EQ(error_of(pose, "{\"covariance\": [" + numbers + "]}"), "ok");
    EXPECT_EQ(error_of(pose, R"({"covariance": []})"), "ok");
    EXPECT_EQ(error_of(pose, "{\"covariance\": [" + numbers + ", 1]}"),
              "Field 'covariance': 37 values, but it holds 36");
}

TEST(ServiceCodec, AnEmptyMessageHasNoFields)
{
    const auto* ts = codec::load_introspection_type_support("std_srvs/srv/Trigger_Request");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer msg(ts);
    EXPECT_EQ(codec::message_to_json(ts, msg.data()), "{}");
}

TEST(ServiceCodec, LoadsServiceHalves)
{
    EXPECT_NE(codec::load_introspection_type_support("std_srvs/srv/SetBool_Request"), nullptr);
    EXPECT_NE(codec::load_introspection_type_support("std_srvs/srv/SetBool_Response"), nullptr);
    EXPECT_NE(codec::load_introspection_type_support("rcl_interfaces/srv/GetParameters_Request"),
              nullptr);
    EXPECT_EQ(codec::load_introspection_type_support("no_such_pkg/srv/Nope_Request"), nullptr);
}

TEST(ServiceCodec, SetBoolRequestRoundTrip)
{
    const auto* ts = codec::load_introspection_type_support("std_srvs/srv/SetBool_Request");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer buf(ts);
    ASSERT_TRUE(buf.valid());

    EXPECT_TRUE(contains(codec::message_to_json(ts, buf.data()), "\"data\":false"));

    std::string err;
    ASSERT_TRUE(codec::fill_message(ts, buf.data(), R"({"data": true})", err)) << err;
    EXPECT_TRUE(contains(codec::message_to_json(ts, buf.data()), "\"data\":true"));
}

TEST(ServiceCodec, AcceptsStringBoolAndNumericStringValues)
{
    const auto* ts = codec::load_introspection_type_support("std_srvs/srv/SetBool_Request");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer buf(ts);
    std::string          err;
    ASSERT_TRUE(codec::fill_message(ts, buf.data(), R"({"data": "true"})", err)) << err;
    EXPECT_TRUE(contains(codec::message_to_json(ts, buf.data()), "\"data\":true"));
}

TEST(ServiceCodec, ResponseFieldsAreDecoded)
{
    const auto* ts = codec::load_introspection_type_support("std_srvs/srv/SetBool_Response");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer buf(ts);
    std::string          err;
    ASSERT_TRUE(codec::fill_message(ts, buf.data(), R"({"success": true, "message": "done"})", err))
        << err;
    const std::string json = codec::message_to_json(ts, buf.data());
    EXPECT_TRUE(contains(json, "\"success\":true")) << json;
    EXPECT_TRUE(contains(json, "\"message\":\"done\"")) << json;
}

TEST(ServiceCodec, StringArrayRequest)
{
    const auto* ts =
        codec::load_introspection_type_support("rcl_interfaces/srv/GetParameters_Request");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer buf(ts);
    std::string          err;
    ASSERT_TRUE(codec::fill_message(ts, buf.data(), R"({"names": ["a", "b"]})", err)) << err;
    const std::string json = codec::message_to_json(ts, buf.data());
    EXPECT_TRUE(contains(json, "\"names\":[\"a\",\"b\"]")) << json;
}

TEST(ServiceCodec, BadJsonAndBadValuesReportAnError)
{
    const auto* ts = codec::load_introspection_type_support("std_srvs/srv/SetBool_Request");
    ASSERT_NE(ts, nullptr);
    codec::MessageBuffer buf(ts);
    std::string          err;
    EXPECT_FALSE(codec::fill_message(ts, buf.data(), "{not json", err));
    EXPECT_FALSE(err.empty());

    err.clear();
    EXPECT_FALSE(codec::fill_message(ts, buf.data(), R"({"data": "maybe"})", err));
    EXPECT_FALSE(err.empty());
}

TEST(ServiceCodec, JsonTreeHasOneFieldPerLine)
{
    EXPECT_EQ(codec::json_tree(R"({"message": "no", "success": false})"),
              "message: \"no\"\nsuccess: false");
    EXPECT_EQ(codec::json_tree(R"({"a": {"b": [1, 2]}, "list": [{"x": 1}, 2], "none": {}})"),
              "a:\n  b: [1,2]\nlist:\n  -\n    x: 1\n  - 2\nnone: {}");
    EXPECT_EQ(codec::json_tree("not json"), "not json");
}

TEST(ServiceCodec, PrettyJsonIndentsAndPassesThroughGarbage)
{
    EXPECT_NE(codec::pretty_json(R"({"a":1})").find('\n'), std::string::npos);
    EXPECT_EQ(codec::pretty_json("not json"), "not json");
}

// ===========================================================================
// Distro support flag
// ===========================================================================

TEST(ServiceCallSupport, FlagMatchesRclcppVersion)
{
#if RCLCPP_VERSION_MAJOR >= 28
    EXPECT_TRUE(ServiceCaller::generic_calls_supported());
#else
    EXPECT_FALSE(ServiceCaller::generic_calls_supported());
#endif
}

#if RCLCPP_VERSION_MAJOR < 28

TEST_F(ServiceCallTest, UnsupportedDistroEndsInExplanatoryError)
{
    make_caller();
    const auto h =
        caller_->call("/svc_call_test_server/get_parameters", R"({"names":["answer"]})", 2.0);
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    ASSERT_EQ(wait_final(*caller_, h, 2000ms), CallState::Error);
    EXPECT_TRUE(contains(caller_->record(h)->error_message, "not supported"));
}

#else   // RCLCPP_VERSION_MAJOR >= 28

// ===========================================================================
// Real calls (Jazzy or later)
// ===========================================================================

TEST_F(ServiceCallTest, GetParametersRequestIsBuiltAndResponseDecoded)
{
    make_caller();
    const auto h =
        caller_->call("/svc_call_test_server/get_parameters", R"({"names": ["answer"]})", 5.0);
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    ASSERT_EQ(wait_final(*caller_, h, 6000ms), CallState::Done)
        << (caller_->record(h) ? caller_->record(h)->error_message : "no record");

    const CallRecord* rec = caller_->record(h);
    ASSERT_NE(rec, nullptr);
    // PARAMETER_INTEGER = 2, value 42: only possible if "answer" reached the server.
    EXPECT_TRUE(contains(rec->response_json, "\"integer_value\":42")) << rec->response_json;
    EXPECT_TRUE(contains(rec->response_json, "\"type\":2")) << rec->response_json;
    EXPECT_TRUE(rec->error_message.empty());
    EXPECT_GT(rec->latency_ms, 0.0);
    EXPECT_GT(rec->response_time_s, 0.0);
    EXPECT_GE(rec->response_time_s, rec->call_time_s);
    EXPECT_EQ(rec->service_type, "rcl_interfaces/srv/GetParameters");
}

TEST_F(ServiceCallTest, UnknownParameterGivesAnEmptyList)
{
    make_caller();
    const auto h = caller_->call("/svc_call_test_server/get_parameters",
                                 R"({"names": ["no_such_parameter"]})",
                                 5.0);
    ASSERT_EQ(wait_final(*caller_, h, 6000ms), CallState::Done);
    // rclcpp answers an undeclared parameter with no values at all.
    EXPECT_EQ(caller_->record(h)->response_json, "{\"values\":[]}");
}

TEST_F(ServiceCallTest, HistoryKeepsRequestResponseAndDuration)
{
    make_caller();
    const auto h =
        caller_->call("/svc_call_test_server/get_parameters", R"({"names": ["answer"]})", 5.0);
    ASSERT_EQ(wait_final(*caller_, h, 6000ms), CallState::Done);
    ASSERT_EQ(caller_->history_count(), 1u);

    const std::string json = ServiceCaller::record_to_json(*caller_->record(h));
    EXPECT_TRUE(contains(json, "answer")) << json;          // request
    EXPECT_TRUE(contains(json, "integer_value")) << json;   // response
    EXPECT_TRUE(contains(json, "latency_ms")) << json;      // duration
}

// The response stands under the button that asked for it.
TEST_F(ServiceCallTest, ThePanelShowsTheResponseOfTheChosenService)
{
    make_caller();
    ServiceCallerPanel panel(caller_.get());
    panel.select_service("/svc_call_test_server/get_parameters");
    ServiceFieldValue names;
    names.path      = "names";
    names.type      = FieldType::String;
    names.is_array  = true;
    names.value_str = "answer";
    panel.set_request_fields({names});
    const auto h = panel.call_selected();
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    EXPECT_EQ(panel.selected_history(), h);
    ASSERT_EQ(wait_final(*caller_, h, 5000ms), CallState::Done)
        << caller_->record(h)->error_message;
    EXPECT_TRUE(contains(panel.last_response(), "integer_value: 42")) << panel.last_response();

    // Another service was not called.
    panel.select_service("/svc_call_test_slow");
    EXPECT_EQ(panel.last_call_handle(), INVALID_CALL_HANDLE);
    EXPECT_EQ(panel.last_response(), "");
}

TEST_F(ServiceCallTest, UnavailableServiceTimesOutWithClearMessage)
{
    make_caller();
    const auto t0 = std::chrono::steady_clock::now();
    const auto h  = caller_->call("/svc_call_test_nobody", R"({"data": true})", 0.4);
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    ASSERT_EQ(wait_final(*caller_, h, 4000ms), CallState::TimedOut);
    const auto waited = std::chrono::steady_clock::now() - t0;

    EXPECT_GE(waited, 300ms);   // honoured the timeout, did not fail instantly
    EXPECT_LT(waited, 3000ms);
    EXPECT_TRUE(contains(caller_->record(h)->error_message, "not available"))
        << caller_->record(h)->error_message;
    EXPECT_TRUE(caller_->record(h)->response_json.empty());
}

TEST_F(ServiceCallTest, CallReturnsImmediatelyWhileServiceIsMissing)
{
    make_caller();
    const auto t0 = std::chrono::steady_clock::now();
    const auto h  = caller_->call("/svc_call_test_nobody", R"({"data": true})", 1.0);
    const auto dt = std::chrono::steady_clock::now() - t0;
    EXPECT_LT(dt, 200ms);   // the wait runs on a worker, not on the caller's thread
    EXPECT_EQ(caller_->record(h)->state.load(), CallState::Pending);
    EXPECT_EQ(wait_final(*caller_, h, 4000ms), CallState::TimedOut);
}

TEST_F(ServiceCallTest, SlowServerTimesOutAndLateResponseIsDropped)
{
    make_caller();
    const auto h = caller_->call("/svc_call_test_slow", R"({"names": []})", 0.25);
    ASSERT_EQ(wait_final(*caller_, h, 4000ms), CallState::TimedOut);
    EXPECT_TRUE(contains(caller_->record(h)->error_message, "No response"))
        << caller_->record(h)->error_message;

    // Let the server finish its (late) reply; the record must stay as it was.
    const auto deadline = std::chrono::steady_clock::now() + 3000ms;
    while (!slow_replied_.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(20ms);
    std::this_thread::sleep_for(200ms);
    EXPECT_TRUE(slow_replied_.load());
    EXPECT_EQ(caller_->record(h)->state.load(), CallState::TimedOut);
    EXPECT_TRUE(caller_->record(h)->response_json.empty());
}

TEST_F(ServiceCallTest, BadRequestJsonEndsInErrorWithoutSending)
{
    make_caller();
    const auto h = caller_->call("/svc_call_test_server/get_parameters", "{not json", 2.0);
    ASSERT_EQ(wait_final(*caller_, h, 3000ms), CallState::Error);
    EXPECT_FALSE(caller_->record(h)->error_message.empty());
}

TEST_F(ServiceCallTest, UnknownServiceNameEndsInError)
{
    make_caller();
    const auto h = caller_->call("/never_registered", "{}", 1.0);
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    ASSERT_EQ(wait_final(*caller_, h, 3000ms), CallState::Error);
    EXPECT_TRUE(contains(caller_->record(h)->error_message, "Unknown service type"))
        << caller_->record(h)->error_message;
}

TEST_F(ServiceCallTest, DoneCallbackFiresOncePerCall)
{
    make_caller();
    std::atomic<int>       fired{0};
    std::atomic<CallState> seen{CallState::Pending};
    caller_->set_call_done_callback(
        [&](CallHandle, const CallRecord& rec)
        {
            seen.store(rec.state.load());
            ++fired;
        });
    const auto h =
        caller_->call("/svc_call_test_server/get_parameters", R"({"names": ["answer"]})", 5.0);
    ASSERT_EQ(wait_final(*caller_, h, 6000ms), CallState::Done);
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(fired.load(), 1);
    EXPECT_EQ(seen.load(), CallState::Done);
}

TEST_F(ServiceCallTest, DestroyingTheCallerCancelsPendingCalls)
{
    make_caller();
    const auto h = caller_->call("/svc_call_test_nobody", R"({"data": true})", 30.0);
    ASSERT_NE(h, INVALID_CALL_HANDLE);
    const auto t0 = std::chrono::steady_clock::now();
    caller_.reset();   // must join the worker promptly, not wait out the 30 s timeout
    EXPECT_LT(std::chrono::steady_clock::now() - t0, 3000ms);
}

#endif   // RCLCPP_VERSION_MAJOR >= 28

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment);
    return RUN_ALL_TESTS();
}
