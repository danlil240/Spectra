#include "service_caller.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <sstream>

#include <future>
#include <thread>

#include <nlohmann/json.hpp>

#include <rclcpp/rclcpp.hpp>
#include <rclcpp/version.h>

#include "service_message_codec.hpp"

#if defined(RCLCPP_VERSION_MAJOR) && RCLCPP_VERSION_MAJOR >= 28
    #include <rclcpp/generic_client.hpp>
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

const char* call_state_name(CallState s)
{
    switch (s)
    {
        case CallState::Pending:
            return "Pending";
        case CallState::Done:
            return "Done";
        case CallState::TimedOut:
            return "TimedOut";
        case CallState::Error:
            return "Error";
    }
    return "Unknown";
}

static double wall_time_s_impl()
{
    using namespace std::chrono;
    return duration_cast<duration<double>>(system_clock::now().time_since_epoch()).count();
}

static std::pair<std::string, std::string> service_message_type_names(
    const std::string& service_type)
{
    std::pair<std::string, std::string> names;
    names.first  = service_type + "_Request";
    names.second = service_type + "_Response";
    return names;
}

static std::pair<std::string, std::string> legacy_service_message_type_names(
    const std::string& service_type)
{
    auto names = service_message_type_names(service_type);
    auto pos   = names.first.find("/srv/");
    if (pos != std::string::npos)
        names.first.replace(pos, 5, "/msg/");
    pos = names.second.find("/srv/");
    if (pos != std::string::npos)
        names.second.replace(pos, 5, "/msg/");
    return names;
}

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------

// Escape a string for JSON output.
static std::string json_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s)
    {
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += c;
                break;
        }
    }
    return out;
}

using json = nlohmann::json;

static json parse_json(const std::string& text)
{
    return json::parse(text, nullptr, /*allow_exceptions=*/false);
}

static std::string dump_json(const json& value)
{
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

// A string as it is, other values as JSON text; empty when there is none.
static std::string json_text(const json* value)
{
    if (!value || value->is_null())
        return {};
    return value->is_string() ? value->get<std::string>() : dump_json(*value);
}

static const json* json_member(const json& object, const std::string& key)
{
    if (!object.is_object())
        return nullptr;
    const auto it = object.find(key);
    return it != object.end() ? &*it : nullptr;
}

// The value of a field path: "a.b" is a key, or "b" in the object "a".
static const json* json_at_path(const json& object, const std::string& path)
{
    if (const json* flat = json_member(object, path))
        return flat;
    const auto dot = path.find('.');
    if (dot == std::string::npos)
        return nullptr;
    const json* nested = json_member(object, path.substr(0, dot));
    return nested ? json_at_path(*nested, path.substr(dot + 1)) : nullptr;
}

// ---------------------------------------------------------------------------
// ServiceCaller — constructor / destructor
// ---------------------------------------------------------------------------

ServiceCaller::ServiceCaller(rclcpp::Node::SharedPtr node,
                             MessageIntrospector*    introspector,
                             TopicDiscovery*         discovery)
    : node_(std::move(node)), introspector_(introspector), discovery_(discovery)
{
}

ServiceCaller::~ServiceCaller()
{
    // Workers poll stopping_ every few milliseconds, so this returns promptly.
    stopping_.store(true, std::memory_order_release);
    std::vector<Worker> workers;
    {
        std::lock_guard<std::mutex> lk(workers_mutex_);
        workers.swap(workers_);
    }
    for (auto& w : workers)
        if (w.thread.joinable())
            w.thread.join();
}

// ---------------------------------------------------------------------------
// wall_time_s
// ---------------------------------------------------------------------------

double ServiceCaller::wall_time_s()
{
    return wall_time_s_impl();
}

// ---------------------------------------------------------------------------
// Service discovery
// ---------------------------------------------------------------------------

ServiceEntry ServiceCaller::entry_from_info(const ServiceInfo& info) const
{
    ServiceEntry e;
    e.name      = info.name;
    e.all_types = info.types;
    e.type      = info.types.empty() ? "" : info.types[0];
    return e;
}

void ServiceCaller::refresh_services()
{
    std::vector<ServiceEntry> fresh;

    if (discovery_)
    {
        auto raw = discovery_->services();
        fresh.reserve(raw.size());
        for (auto& si : raw)
            fresh.push_back(entry_from_info(si));
    }
    // Do NOT fall back to node_->get_service_names_and_types() — that direct
    // DDS graph call can deadlock with rmw_fastrtps's discovery thread when
    // namespaced participants are present.  Return empty and let the
    // caller retry after TopicDiscovery has refreshed.

    std::lock_guard<std::mutex> lk(services_mutex_);
    // Merge: preserve schema_loaded / schema_ok from existing entries.
    std::unordered_map<std::string, ServiceEntry> existing;
    for (auto& e : services_)
        existing[e.name] = std::move(e);

    services_.clear();
    services_.reserve(fresh.size());
    for (auto& ne : fresh)
    {
        auto it = existing.find(ne.name);
        if (it != existing.end())
        {
            ne.schema_loaded   = it->second.schema_loaded;
            ne.schema_ok       = it->second.schema_ok;
            ne.request_schema  = it->second.request_schema;
            ne.response_schema = it->second.response_schema;
        }
        services_.push_back(std::move(ne));
    }
}

std::vector<ServiceEntry> ServiceCaller::services() const
{
    std::lock_guard<std::mutex> lk(services_mutex_);
    return services_;
}

std::size_t ServiceCaller::service_count() const
{
    std::lock_guard<std::mutex> lk(services_mutex_);
    return services_.size();
}

std::optional<ServiceEntry> ServiceCaller::find_service(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(services_mutex_);
    for (auto& e : services_)
        if (e.name == name)
            return e;
    return std::nullopt;
}

void ServiceCaller::add_service(const std::string& name, const std::string& type)
{
    std::lock_guard<std::mutex> lk(services_mutex_);
    for (auto& e : services_)
    {
        if (e.name == name)
        {
            if (e.type != type)
            {
                e           = ServiceEntry{};
                e.name      = name;
                e.type      = type;
                e.all_types = {type};
            }
            return;
        }
    }
    ServiceEntry e;
    e.name      = name;
    e.type      = type;
    e.all_types = {type};
    services_.push_back(std::move(e));
}

// ---------------------------------------------------------------------------
// Schema introspection
// ---------------------------------------------------------------------------

bool ServiceCaller::load_schema(const std::string& service_name)
{
    if (!introspector_)
        return false;

    // Find the service entry.
    std::string type_str;
    {
        std::lock_guard<std::mutex> lk(services_mutex_);
        for (auto& e : services_)
        {
            if (e.name == service_name)
            {
                if (e.schema_loaded)
                    return e.schema_ok;
                type_str = e.type;
                break;
            }
        }
    }
    if (type_str.empty())
        return false;

    auto [req_type, resp_type] = service_message_type_names(type_str);
    auto req_schema            = introspector_->introspect(req_type);
    auto resp_schema           = introspector_->introspect(resp_type);

    if (!req_schema || !resp_schema)
    {
        auto [legacy_req_type, legacy_resp_type] = legacy_service_message_type_names(type_str);
        if (!req_schema)
            req_schema = introspector_->introspect(legacy_req_type);
        if (!resp_schema)
            resp_schema = introspector_->introspect(legacy_resp_type);
    }

    std::lock_guard<std::mutex> lk(services_mutex_);
    for (auto& e : services_)
    {
        if (e.name == service_name)
        {
            e.schema_loaded   = true;
            e.schema_ok       = (req_schema != nullptr);
            e.request_schema  = req_schema;
            e.response_schema = resp_schema;
            return e.schema_ok;
        }
    }
    return false;
}

// Build editable field list from a schema (depth-first, recursive helper).
static void collect_fields(const std::vector<FieldDescriptor>& descs,
                           int                                 depth,
                           std::vector<ServiceFieldValue>&     out)
{
    for (auto& fd : descs)
    {
        if (msg_codec::is_placeholder_field(fd.name))
            continue;
        ServiceFieldValue fv;
        fv.path         = fd.full_path;
        fv.display_name = fd.name;
        fv.type         = fd.type;
        fv.depth        = depth;
        fv.is_array     = fd.is_array;

        if (fd.is_array)
            fv.value_str = "";
        else if (fd.type == FieldType::Bool)
            fv.value_str = "false";
        else if (fd.type == FieldType::String || fd.type == FieldType::WString
                 || fd.type == FieldType::Message)
            fv.value_str = "";
        else
            fv.value_str = "0";

        out.push_back(std::move(fv));

        // An array of messages is typed as JSON objects, not field by field.
        if (!fd.children.empty() && !fd.is_array)
            collect_fields(fd.children, depth + 1, out);
    }
}

std::vector<ServiceFieldValue> ServiceCaller::fields_from_schema(const MessageSchema& schema)
{
    std::vector<ServiceFieldValue> result;
    collect_fields(schema.fields, 0, result);
    return result;
}

// ---------------------------------------------------------------------------
// Call dispatch
// ---------------------------------------------------------------------------

CallHandle ServiceCaller::call(const std::string& service_name,
                               const std::string& request_json,
                               double             timeout_s)
{
    if (!node_)
        return INVALID_CALL_HANDLE;

    std::string svc_type;
    {
        std::lock_guard<std::mutex> lk(services_mutex_);
        for (auto& e : services_)
            if (e.name == service_name)
            {
                svc_type = e.type;
                break;
            }
    }

    auto rec          = std::make_shared<CallRecord>();
    rec->id           = next_id();
    rec->service_name = service_name;
    rec->service_type = svc_type;
    rec->request_json = request_json;
    rec->timeout_s    = timeout_s;
    rec->call_time_s  = wall_time_s();
    rec->state.store(CallState::Pending, std::memory_order_release);

    CallHandle h = rec->id;

    // Store in history before dispatching.
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        history_.push_back(rec);
        handle_map_[h] = rec;
        // Prune if over max.
        while (history_.size() > max_history_)
        {
            handle_map_.erase(history_.front()->id);
            history_.erase(history_.begin());
        }
    }

    dispatch_call(rec);
    return h;
}

static bool response_refuses(const nlohmann::json& response);

void ServiceCaller::finish_call(const std::shared_ptr<CallRecord>& rec,
                                CallState                          state,
                                std::string                        error,
                                std::string                        response_json,
                                double                             elapsed_ms)
{
    rec->refused         = state == CallState::Done && response_refuses(parse_json(response_json));
    rec->error_message   = std::move(error);
    rec->response_json   = std::move(response_json);
    rec->latency_ms      = elapsed_ms;
    rec->response_time_s = wall_time_s();
    // Publish last: readers look at the other fields only once state != Pending.
    rec->state.store(state, std::memory_order_release);

    CallDoneCallback cb;
    {
        std::lock_guard<std::mutex> lk(cb_mutex_);
        cb = done_cb_;
    }
    if (cb)
        cb(rec->id, *rec);
}

void ServiceCaller::reap_workers_locked()
{
    for (auto it = workers_.begin(); it != workers_.end();)
    {
        if (it->done->load(std::memory_order_acquire))
        {
            if (it->thread.joinable())
                it->thread.join();
            it = workers_.erase(it);
        }
        else
            ++it;
    }
}

void ServiceCaller::dispatch_call(const std::shared_ptr<CallRecord>& rec)
{
    if (!node_)
    {
        finish_call(rec, CallState::Error, "No ROS2 node", {}, 0.0);
        return;
    }

    if (!generic_calls_supported())
    {
        finish_call(rec,
                    CallState::Error,
                    "Service calls are not supported on this ROS 2 distribution: they need "
                    "rclcpp::GenericClient (ROS 2 Jazzy or later). Service: "
                        + rec->service_name + " [" + rec->service_type + "]",
                    {},
                    0.0);
        return;
    }

    auto done = std::make_shared<std::atomic<bool>>(false);

    std::lock_guard<std::mutex> lk(workers_mutex_);
    reap_workers_locked();
    Worker w;
    w.done = done;
    try
    {
        w.thread = std::thread(
            [this, rec, done]()
            {
                run_call(rec);
                done->store(true, std::memory_order_release);
            });
    }
    catch (const std::exception& e)
    {
        finish_call(rec, CallState::Error, std::string("Cannot start call: ") + e.what(), {}, 0.0);
        return;
    }
    workers_.push_back(std::move(w));
}

void ServiceCaller::run_call(const std::shared_ptr<CallRecord>& rec)
{
#if defined(RCLCPP_VERSION_MAJOR) && RCLCPP_VERSION_MAJOR >= 28
    using Clock        = std::chrono::steady_clock;
    const auto t_start = Clock::now();
    auto       elapsed = [&]()
    { return std::chrono::duration<double, std::milli>(Clock::now() - t_start).count(); };
    auto fail = [&](CallState st, const std::string& msg)
    { finish_call(rec, st, msg, {}, elapsed()); };

    const double timeout_s = rec->timeout_s > 0.0 ? rec->timeout_s : default_timeout_;
    const auto   deadline =
        t_start
        + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(timeout_s));

    try
    {
        if (rec->service_type.empty())
        {
            fail(CallState::Error,
                 "Unknown service type for " + rec->service_name
                     + " (refresh the service list and select it again)");
            return;
        }

        // Request: default-initialised struct, filled from the form values.
        const auto* req_ts =
            msg_codec::load_introspection_type_support(rec->service_type + "_Request");
        const auto* resp_ts =
            msg_codec::load_introspection_type_support(rec->service_type + "_Response");
        if (!req_ts || !resp_ts)
        {
            fail(CallState::Error, "No introspection type support for " + rec->service_type);
            return;
        }
        msg_codec::MessageBuffer request(req_ts);
        if (!request.valid())
        {
            fail(CallState::Error, "Cannot allocate request for " + rec->service_type);
            return;
        }
        std::string err;
        if (!msg_codec::fill_message(req_ts, request.data(), rec->request_json, err))
        {
            fail(CallState::Error, err);
            return;
        }

        // Client: one per service, kept for later calls (discovery cost paid once).
        std::shared_ptr<rclcpp::GenericClient> client;
        {
            const std::string           key = rec->service_name + "|" + rec->service_type;
            std::lock_guard<std::mutex> lk(clients_mutex_);
            auto                        it = clients_.find(key);
            if (it != clients_.end())
                client = std::static_pointer_cast<rclcpp::GenericClient>(it->second);
            else
            {
                client        = node_->create_generic_client(rec->service_name, rec->service_type);
                clients_[key] = client;
            }
        }

        // Wait for the server without spinning anything on this thread.
        while (!client->service_is_ready())
        {
            if (stopping_.load(std::memory_order_acquire))
            {
                fail(CallState::Error, "Cancelled: the service caller is shutting down");
                return;
            }
            if (Clock::now() >= deadline)
            {
                fail(CallState::TimedOut,
                     "Service " + rec->service_name + " not available within "
                         + std::to_string(timeout_s) + " s");
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        // The bridge's executor delivers the response and fulfils the future; this
        // thread only waits on it.
        auto pending = client->async_send_request(request.data());
        while (true)
        {
            if (pending.future.wait_for(std::chrono::milliseconds(20)) == std::future_status::ready)
            {
                std::shared_ptr<void> response = pending.future.get();
                if (!response)
                {
                    fail(CallState::Error, "Empty response from " + rec->service_name);
                    return;
                }
                finish_call(rec,
                            CallState::Done,
                            {},
                            msg_codec::message_to_json(resp_ts, response.get()),
                            elapsed());
                return;
            }
            const bool stop = stopping_.load(std::memory_order_acquire);
            if (stop || Clock::now() >= deadline)
            {
                // Forget the request so a late response is dropped.
                client->remove_pending_request(pending.request_id);
                if (stop)
                    fail(CallState::Error, "Cancelled: the service caller is shutting down");
                else
                    fail(CallState::TimedOut,
                         "No response from " + rec->service_name + " within "
                             + std::to_string(timeout_s) + " s");
                return;
            }
        }
    }
    catch (const std::exception& e)
    {
        fail(CallState::Error, std::string("Service call failed: ") + e.what());
    }
#else
    (void)rec;
#endif
}

// ---------------------------------------------------------------------------
// Result polling
// ---------------------------------------------------------------------------

const CallRecord* ServiceCaller::record(CallHandle h) const
{
    std::lock_guard<std::mutex> lk(history_mutex_);
    auto                        it = handle_map_.find(h);
    if (it == handle_map_.end())
        return nullptr;
    return it->second.get();
}

// ---------------------------------------------------------------------------
// History
// ---------------------------------------------------------------------------

std::vector<std::shared_ptr<CallRecord>> ServiceCaller::history() const
{
    std::lock_guard<std::mutex> lk(history_mutex_);
    return history_;
}

std::size_t ServiceCaller::history_count() const
{
    std::lock_guard<std::mutex> lk(history_mutex_);
    return history_.size();
}

void ServiceCaller::clear_history()
{
    std::lock_guard<std::mutex> lk(history_mutex_);
    history_.clear();
    handle_map_.clear();
}

void ServiceCaller::prune_history(std::size_t max_n)
{
    std::lock_guard<std::mutex> lk(history_mutex_);
    while (history_.size() > max_n)
    {
        handle_map_.erase(history_.front()->id);
        history_.erase(history_.begin());
    }
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

void ServiceCaller::set_call_done_callback(CallDoneCallback cb)
{
    std::lock_guard<std::mutex> lk(cb_mutex_);
    done_cb_ = std::move(cb);
}

// ---------------------------------------------------------------------------
// JSON import / export
// ---------------------------------------------------------------------------

std::string ServiceCaller::record_to_json(const CallRecord& rec)
{
    const CallState state     = rec.state.load(std::memory_order_acquire);
    std::string     state_str = call_state_name(state);
    // A pending call is still being written by its worker: do not read its result fields.
    const bool         settled = state != CallState::Pending;
    const std::string  empty;
    const std::string& response = settled ? rec.response_json : empty;
    const std::string& error    = settled ? rec.error_message : empty;
    const double       latency  = settled ? rec.latency_ms : 0.0;
    std::ostringstream oss;
    // One statement per field: clang-format releases wrap a single long chain differently.
    oss << "{\"id\": " << rec.id;
    oss << ", \"service\": \"" << json_escape(rec.service_name) << "\"";
    oss << ", \"type\": \"" << json_escape(rec.service_type) << "\"";
    oss << ", \"request\": " << (rec.request_json.empty() ? "{}" : rec.request_json);
    oss << ", \"response\": " << (response.empty() ? "{}" : response);
    oss << ", \"state\": \"" << json_escape(state_str) << "\"";
    oss << ", \"latency_ms\": " << latency;
    oss << ", \"call_time\": " << rec.call_time_s;
    oss << ", \"error\": \"" << json_escape(error) << "\"}";
    return oss.str();
}

// The call came through, but the node says that it did not do it.
static bool response_refuses(const json& response)
{
    for (const char* key : {"success", "successful"})
    {
        const json* member = json_member(response, key);
        if (member && member->is_boolean())
            return !member->get<bool>();
    }
    return false;
}

static bool record_from(const json& value, CallRecord& out)
{
    const auto text = [&](const char* key) { return json_text(json_member(value, key)); };
    const auto body = [&](const char* key)
    {
        const json* member = json_member(value, key);
        return member && member->is_structured() ? dump_json(*member) : std::string("{}");
    };
    const auto number = [&](const char* key)
    {
        const json* member = json_member(value, key);
        return member && member->is_number() ? member->get<double>() : 0.0;
    };
    if (text("service").empty())
        return false;
    out.service_name  = text("service");
    out.service_type  = text("type");
    out.request_json  = body("request");
    out.response_json = body("response");
    out.error_message = text("error");
    if (const json* response = json_member(value, "response"))
        out.refused = response_refuses(*response);
    out.latency_ms  = number("latency_ms");
    out.call_time_s = number("call_time");

    const std::string state = text("state");
    if (state == "Done")
        out.state.store(CallState::Done);
    else if (state == "TimedOut")
        out.state.store(CallState::TimedOut);
    else if (state == "Error")
        out.state.store(CallState::Error);
    else
        out.state.store(CallState::Pending);
    return true;
}

bool ServiceCaller::record_from_json(const std::string& json, CallRecord& out)
{
    return record_from(parse_json(json), out);
}

std::string ServiceCaller::history_to_json() const
{
    std::vector<std::shared_ptr<CallRecord>> snap;
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        snap = history_;
    }
    std::string out = "[";
    for (std::size_t i = 0; i < snap.size(); ++i)
    {
        if (i > 0)
            out += ", ";
        out += record_to_json(*snap[i]);
    }
    out += "]";
    return out;
}

std::size_t ServiceCaller::history_from_json(const std::string& json)
{
    std::size_t imported = 0;
    auto        records  = parse_json(json);
    if (records.is_object())   // one record
        records = nlohmann::json::array({records});
    for (const auto& value : records)
    {
        auto rec = std::make_shared<CallRecord>();
        rec->id  = next_id();
        if (!record_from(value, *rec))
            continue;
        std::lock_guard<std::mutex> lk(history_mutex_);
        history_.push_back(rec);
        handle_map_[rec->id] = rec;
        ++imported;
    }
    prune_history(max_history_);
    return imported;
}

std::string ServiceCaller::fields_to_json(const std::vector<ServiceFieldValue>& fields)
{
    std::string out   = "{";
    bool        first = true;
    for (auto& fv : fields)
    {
        if (fv.is_struct_head())
            continue;
        if (!first)
            out += ", ";
        first = false;
        out += "\"" + json_escape(fv.path) + "\": ";
        if (fv.is_array)
            out += msg_codec::list_text_to_json(
                fv.value_str,
                fv.type == FieldType::String || fv.type == FieldType::WString);
        else if (fv.type == FieldType::String || fv.type == FieldType::WString)
            out += "\"" + json_escape(fv.value_str) + "\"";
        else if (fv.is_bool())
            out += (fv.value_str == "true") ? "true" : "false";
        else
            out += fv.value_str.empty() ? "0" : fv.value_str;
    }
    out += "}";
    return out;
}

bool ServiceCaller::json_to_fields(const std::string& json, std::vector<ServiceFieldValue>& fields)
{
    if (json.empty())
        return true;
    const auto request = parse_json(json);
    if (!request.is_object())
        return false;
    for (auto& fv : fields)
    {
        if (fv.is_struct_head())
            continue;
        const auto* value = json_at_path(request, fv.path);
        if (value && !value->is_null())
            fv.value_str = json_text(value);
    }
    return true;
}

}   // namespace spectra::adapters::ros2
