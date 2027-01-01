// param_editor_panel.cpp — ROS2 Parameter Editor Panel (F3)

#include "ui/param_editor_panel.hpp"
#include "ui/floating_window_placement.hpp"
#include "ui/input_text_string.hpp"
#include "ui/toolbar_wrap.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <format>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>
    #include "ui/imgui/dialog.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// param_type_name
// ---------------------------------------------------------------------------

const char* param_type_name(ParamType t)
{
    switch (t)
    {
        case ParamType::NotSet:
            return "not_set";
        case ParamType::Bool:
            return "bool";
        case ParamType::Integer:
            return "int64";
        case ParamType::Double:
            return "double";
        case ParamType::String:
            return "string";
        case ParamType::ByteArray:
            return "byte[]";
        case ParamType::BoolArray:
            return "bool[]";
        case ParamType::IntegerArray:
            return "int64[]";
        case ParamType::DoubleArray:
            return "double[]";
        case ParamType::StringArray:
            return "string[]";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// ParamEditorPanel::from_rcl_type
// ---------------------------------------------------------------------------

ParamType ParamEditorPanel::from_rcl_type(uint8_t rcl_type)
{
    using PT = rcl_interfaces::msg::ParameterType;
    switch (rcl_type)
    {
        case PT::PARAMETER_BOOL:
            return ParamType::Bool;
        case PT::PARAMETER_INTEGER:
            return ParamType::Integer;
        case PT::PARAMETER_DOUBLE:
            return ParamType::Double;
        case PT::PARAMETER_STRING:
            return ParamType::String;
        case PT::PARAMETER_BYTE_ARRAY:
            return ParamType::ByteArray;
        case PT::PARAMETER_BOOL_ARRAY:
            return ParamType::BoolArray;
        case PT::PARAMETER_INTEGER_ARRAY:
            return ParamType::IntegerArray;
        case PT::PARAMETER_DOUBLE_ARRAY:
            return ParamType::DoubleArray;
        case PT::PARAMETER_STRING_ARRAY:
            return ParamType::StringArray;
        default:
            return ParamType::NotSet;
    }
}

// ---------------------------------------------------------------------------
// ParamValue
// ---------------------------------------------------------------------------

ParamValue ParamValue::from_msg(const rcl_interfaces::msg::ParameterValue& msg)
{
    ParamValue v;
    v.type = ParamEditorPanel::from_rcl_type(msg.type);
    switch (v.type)
    {
        case ParamType::Bool:
            v.bool_val = msg.bool_value;
            break;
        case ParamType::Integer:
            v.int_val = msg.integer_value;
            break;
        case ParamType::Double:
            v.double_val = msg.double_value;
            break;
        case ParamType::String:
            v.string_val = msg.string_value;
            break;
        case ParamType::ByteArray:
            v.byte_array = msg.byte_array_value;
            break;
        case ParamType::BoolArray:
            v.bool_array =
                std::vector<bool>(msg.bool_array_value.begin(), msg.bool_array_value.end());
            break;
        case ParamType::IntegerArray:
            v.int_array = std::vector<int64_t>(msg.integer_array_value.begin(),
                                               msg.integer_array_value.end());
            break;
        case ParamType::DoubleArray:
            v.double_array = msg.double_array_value;
            break;
        case ParamType::StringArray:
            v.string_array = msg.string_array_value;
            break;
        default:
            break;
    }
    return v;
}

rcl_interfaces::msg::ParameterValue ParamValue::to_msg() const
{
    rcl_interfaces::msg::ParameterValue msg;
    using PT = rcl_interfaces::msg::ParameterType;
    switch (type)
    {
        case ParamType::Bool:
            msg.type       = PT::PARAMETER_BOOL;
            msg.bool_value = bool_val;
            break;
        case ParamType::Integer:
            msg.type          = PT::PARAMETER_INTEGER;
            msg.integer_value = int_val;
            break;
        case ParamType::Double:
            msg.type         = PT::PARAMETER_DOUBLE;
            msg.double_value = double_val;
            break;
        case ParamType::String:
            msg.type         = PT::PARAMETER_STRING;
            msg.string_value = string_val;
            break;
        case ParamType::ByteArray:
            msg.type             = PT::PARAMETER_BYTE_ARRAY;
            msg.byte_array_value = byte_array;
            break;
        case ParamType::BoolArray:
            msg.type             = PT::PARAMETER_BOOL_ARRAY;
            msg.bool_array_value = std::vector<bool>(bool_array.begin(), bool_array.end());
            break;
        case ParamType::IntegerArray:
            msg.type                = PT::PARAMETER_INTEGER_ARRAY;
            msg.integer_array_value = std::vector<int64_t>(int_array.begin(), int_array.end());
            break;
        case ParamType::DoubleArray:
            msg.type               = PT::PARAMETER_DOUBLE_ARRAY;
            msg.double_array_value = double_array;
            break;
        case ParamType::StringArray:
            msg.type               = PT::PARAMETER_STRING_ARRAY;
            msg.string_array_value = string_array;
            break;
        default:
            msg.type = rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET;
            break;
    }
    return msg;
}

namespace
{

// A whole number keeps its point, so that it reads as a double.
std::string double_text(double v, int digits)
{
    std::string s = std::format("{:.{}g}", v, digits);
    if (s.find_first_not_of("+-0123456789") == std::string::npos)
        s += ".0";
    return s;
}

}   // namespace

std::string ParamValue::to_display_string(size_t max_len) const
{
    std::string s;
    switch (type)
    {
        case ParamType::NotSet:
            s = "<not_set>";
            break;
        case ParamType::Bool:
            s = bool_val ? "true" : "false";
            break;
        case ParamType::Integer:
            s = std::to_string(int_val);
            break;
        case ParamType::Double:
            s = double_text(double_val, 8);
            break;
        case ParamType::String:
            s = "\"" + string_val + "\"";
            break;
        case ParamType::ByteArray:
        {
            s = "[";
            for (size_t i = 0; i < byte_array.size() && s.size() < max_len; ++i)
            {
                if (i > 0)
                    s += ",";
                s += std::format("0x{:02x}", byte_array[i]);
            }
            if (byte_array.size() > max_len / 5)
                s += "...";
            s += "]";
            break;
        }
        case ParamType::BoolArray:
        {
            s = "[";
            for (size_t i = 0; i < bool_array.size() && s.size() < max_len; ++i)
            {
                if (i > 0)
                    s += ",";
                s += bool_array[i] ? "T" : "F";
            }
            if (bool_array.size() > max_len)
                s += "...";
            s += "]";
            break;
        }
        case ParamType::IntegerArray:
        {
            s = "[";
            for (size_t i = 0; i < int_array.size() && s.size() < max_len; ++i)
            {
                if (i > 0)
                    s += ",";
                s += std::to_string(int_array[i]);
            }
            if (s.size() >= max_len)
                s += "...";
            s += "]";
            break;
        }
        case ParamType::DoubleArray:
        {
            s = "[";
            for (size_t i = 0; i < double_array.size() && s.size() < max_len; ++i)
            {
                if (i > 0)
                    s += ",";
                s += double_text(double_array[i], 4);
            }
            if (s.size() >= max_len)
                s += "...";
            s += "]";
            break;
        }
        case ParamType::StringArray:
        {
            s = "[";
            for (size_t i = 0; i < string_array.size() && s.size() < max_len; ++i)
            {
                if (i > 0)
                    s += ",";
                s += "\"" + string_array[i] + "\"";
            }
            if (s.size() >= max_len)
                s += "...";
            s += "]";
            break;
        }
    }
    if (s.size() > max_len)
    {
        s = s.substr(0, max_len - 3) + "...";
    }
    return s;
}

bool ParamValue::operator==(const ParamValue& o) const
{
    if (type != o.type)
        return false;
    switch (type)
    {
        case ParamType::Bool:
            return bool_val == o.bool_val;
        case ParamType::Integer:
            return int_val == o.int_val;
        case ParamType::Double:
            return double_val == o.double_val;
        case ParamType::String:
            return string_val == o.string_val;
        case ParamType::ByteArray:
            return byte_array == o.byte_array;
        case ParamType::BoolArray:
            return bool_array == o.bool_array;
        case ParamType::IntegerArray:
            return int_array == o.int_array;
        case ParamType::DoubleArray:
            return double_array == o.double_array;
        case ParamType::StringArray:
            return string_array == o.string_array;
        default:
            return true;
    }
}

// ---------------------------------------------------------------------------
// ParamDescriptor
// ---------------------------------------------------------------------------

ParamDescriptor ParamDescriptor::from_msg(const rcl_interfaces::msg::ParameterDescriptor& msg)
{
    ParamDescriptor d;
    d.description    = msg.description;
    d.read_only      = msg.read_only;
    d.dynamic_typing = msg.dynamic_typing;
    if (!msg.floating_point_range.empty())
    {
        const auto& r      = msg.floating_point_range[0];
        d.float_range_min  = r.from_value;
        d.float_range_max  = r.to_value;
        d.float_range_step = r.step;
    }
    if (!msg.integer_range.empty())
    {
        const auto& r        = msg.integer_range[0];
        d.integer_range_min  = r.from_value;
        d.integer_range_max  = r.to_value;
        d.integer_range_step = r.step;
    }
    return d;
}

double slid_value(const ParamDescriptor& desc, double from, double to)
{
    const double lo = desc.float_range_min;
    const double hi = desc.float_range_max;
    // Pressed, not moved: what differs comes from the slider's arithmetic.
    if (std::abs(to - from) < (hi - lo) * 1e-5)
        return from;
    // Without a step: 200 to 2000 round numbers over the range.
    const bool   stepped = desc.float_range_step > 0.0;
    const double step =
        stepped ? desc.float_range_step : std::pow(10.0, std::floor(std::log10((hi - lo) / 200.0)));
    const double first = stepped ? lo : 0.0;
    const double n     = std::floor((to - first) / step);
    const double down  = std::max(first + n * step, lo);
    const double up    = std::min(first + (n + 1.0) * step, hi);
    // 0.1 + 2 * 0.1 is 0.30000000000000004.
    const std::string text = std::format("{:.15g}", to - down < up - to ? down : up);
    return std::clamp(std::strtod(text.c_str(), nullptr), lo, hi);
}

int64_t slid_value(const ParamDescriptor& desc, int64_t to)
{
    // Unsigned: a range can be longer than an int64_t.
    const auto     lo   = static_cast<uint64_t>(desc.integer_range_min);
    const uint64_t last = static_cast<uint64_t>(desc.integer_range_max) - lo;
    const auto     step = static_cast<uint64_t>(std::max<int64_t>(desc.integer_range_step, 1));
    const uint64_t at   = static_cast<uint64_t>(to) - lo;
    const uint64_t down = at - at % step;
    const uint64_t up   = last - down < step ? last : down + step;
    return static_cast<int64_t>(lo + (at - down < up - at ? down : up));
}

// ---------------------------------------------------------------------------
// ParamEditorPanel — constructor / destructor
// ---------------------------------------------------------------------------

ParamEditorPanel::ParamEditorPanel(rclcpp::Node::SharedPtr node) : node_(std::move(node))
{
    std::memset(search_buf_, 0, sizeof(search_buf_));
    std::memset(preset_name_buf_, 0, sizeof(preset_name_buf_));
    std::memset(preset_path_buf_, 0, sizeof(preset_path_buf_));

    // Null-node instances are used by pure logic tests and should not spin up
    // background ROS-related worker threads.
    if (node_)
    {
        set_worker_     = std::thread(&ParamEditorPanel::set_worker_func, this);
        refresh_thread_ = std::thread(&ParamEditorPanel::refresh_worker_func, this);
    }
}

ParamEditorPanel::~ParamEditorPanel()
{
    // Both workers give up at their next wait.  The flag is set under the mutex each
    // of them waits with: otherwise the notify can fall between a worker's check and
    // its wait, be lost, and leave join() waiting forever.
    {
        std::scoped_lock lk(mutex_, set_queue_mutex_);
        stop_workers_.store(true, std::memory_order_release);
    }
    refresh_cv_.notify_one();
    set_cv_.notify_one();
    if (refresh_thread_.joinable())
        refresh_thread_.join();
    if (set_worker_.joinable())
        set_worker_.join();
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void ParamEditorPanel::set_target_node(const std::string& node_name)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (node_name == target_node_)
        return;
    target_node_ = node_name;
    param_names_.clear();
    param_map_.clear();
    last_error_.clear();
    editing_.clear();
    loaded_.store(false);
    // Whatever is being read belongs to the node left behind.
    target_generation_.fetch_add(1, std::memory_order_acq_rel);
    refresh_requested_ = false;
    refreshing_.store(false);
}

std::string ParamEditorPanel::target_node() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return target_node_;
}

void ParamEditorPanel::set_title(const std::string& t)
{
    std::lock_guard<std::mutex> lk(mutex_);
    title_ = t;
}

std::string ParamEditorPanel::title() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return title_;
}

void ParamEditorPanel::set_live_edit(bool live)
{
    std::lock_guard<std::mutex> lk(mutex_);
    live_edit_ = live;
}

bool ParamEditorPanel::live_edit() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return live_edit_;
}

// ---------------------------------------------------------------------------
// Service calls (worker threads only)
// ---------------------------------------------------------------------------

struct ParamEditorPanel::NodeClients
{
    std::string                                                        node;
    rclcpp::Client<rcl_interfaces::srv::ListParameters>::SharedPtr     list;
    rclcpp::Client<rcl_interfaces::srv::DescribeParameters>::SharedPtr describe;
    rclcpp::Client<rcl_interfaces::srv::GetParameters>::SharedPtr      get;
    rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedPtr      set;
};

std::shared_ptr<ParamEditorPanel::NodeClients> ParamEditorPanel::clients_for(
    const std::string& node_name)
{
    using namespace rcl_interfaces::srv;
    std::lock_guard<std::mutex> lk(clients_mutex_);
    if (clients_ && clients_->node == node_name)
        return clients_;
    auto c      = std::make_shared<NodeClients>();
    c->node     = node_name;
    c->list     = node_->create_client<ListParameters>(node_name + "/list_parameters");
    c->describe = node_->create_client<DescribeParameters>(node_name + "/describe_parameters");
    c->get      = node_->create_client<GetParameters>(node_name + "/get_parameters");
    c->set      = node_->create_client<SetParameters>(node_name + "/set_parameters");
    clients_    = c;
    return c;
}

namespace
{

// Up to 2 s for the service.  Polls service_is_ready() with sleeps instead of
// calling wait_for_service(), which polls the DDS graph from this thread, fights
// FastDDS's discovery thread for the participant mutex and deadlocks when
// namespaced nodes are present.
bool wait_ready(rclcpp::ClientBase& client, const std::function<bool()>& cancelled)
{
    for (int i = 0; i < 20; ++i)
    {
        if (cancelled())
            return false;
        if (client.service_is_ready())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

// Send a request and wait up to 5 s for the reply; null when there is none.
template <typename ServiceT>
typename ServiceT::Response::SharedPtr call(rclcpp::Client<ServiceT>&             client,
                                            typename ServiceT::Request::SharedPtr request,
                                            const std::function<bool()>&          cancelled)
{
    auto future = client.async_send_request(std::move(request));
    for (int i = 0; i < 100 && !cancelled(); ++i)
    {
        if (future.wait_for(std::chrono::milliseconds(50)) == std::future_status::ready)
            return future.get();
    }
    return nullptr;
}

}   // namespace

// ---------------------------------------------------------------------------
// Refresh (async — answered by the refresh worker)
// ---------------------------------------------------------------------------

void ParamEditorPanel::refresh()
{
    RefreshDoneCallback cb;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (node_ && !target_node_.empty())
        {
            if (refreshing_.exchange(true))
                return;
            refresh_requested_ = true;
            refresh_cv_.notify_one();
            return;
        }
        loaded_.store(false);
        last_error_ = "no target node";
        cb          = refresh_done_cb_;
    }
    if (cb)
        cb(false);
}

void ParamEditorPanel::refresh_worker_func()
{
    for (;;)
    {
        std::string node_name;
        uint64_t    generation = 0;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            refresh_cv_.wait(lk, [this] { return refresh_requested_ || stop_workers_.load(); });
            if (stop_workers_.load())
                return;
            refresh_requested_ = false;
            node_name          = target_node_;
            generation         = target_generation_.load();
        }

        // The panel is going, or another node was selected.
        auto cancelled = [&]
        { return stop_workers_.load() || target_generation_.load() != generation; };

        std::vector<ParamEntry> entries;
        std::string             error;
        bool                    ok = false;
        try
        {
            ok = fetch_params(node_name, cancelled, entries, error);
        }
        catch (const std::exception& e)   // e.g. not a valid node name
        {
            error = e.what();
        }

        RefreshDoneCallback cb;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (cancelled())
                continue;
            if (ok)
            {
                std::unordered_map<std::string, ParamEntry> map;
                param_names_.clear();
                for (ParamEntry& entry : entries)
                {
                    // A drag, and a write that is on its way, go on over a refresh.
                    if (auto old = param_map_.find(entry.name);
                        old != param_map_.end() && old->second.type == entry.type
                        && (entry.name == editing_ || old->second.requested != old->second.current))
                    {
                        entry.staged       = old->second.staged;
                        entry.requested    = old->second.requested;
                        entry.staged_dirty = entry.staged != entry.current;
                    }
                    param_names_.push_back(entry.name);
                    map[entry.name] = std::move(entry);
                }
                std::sort(param_names_.begin(), param_names_.end());
                param_map_ = std::move(map);
                last_error_.clear();
                loaded_.store(true);
            }
            else
            {
                last_error_ = error;
            }
            refreshing_.store(false);
            cb = refresh_done_cb_;
        }
        if (cb)
            cb(ok);
    }
}

bool ParamEditorPanel::fetch_params(const std::string&           node_name,
                                    const std::function<bool()>& cancelled,
                                    std::vector<ParamEntry>&     out,
                                    std::string&                 error)
{
    using namespace rcl_interfaces::srv;
    const std::shared_ptr<NodeClients> clients = clients_for(node_name);

    // 1) ListParameters
    if (!wait_ready(*clients->list, cancelled))
    {
        error = "ListParameters service unavailable for " + node_name;
        return false;
    }
    auto list_req        = std::make_shared<ListParameters::Request>();
    list_req->depth      = ListParameters::Request::DEPTH_RECURSIVE;
    const auto list_resp = call<ListParameters>(*clients->list, list_req, cancelled);
    if (!list_resp)
    {
        error = "ListParameters timed out";
        return false;
    }
    const std::vector<std::string>& names = list_resp->result.names;
    if (names.empty())
        return true;

    // 2) DescribeParameters (a node without it still shows its values)
    DescribeParameters::Response::SharedPtr desc_resp;
    if (wait_ready(*clients->describe, cancelled))
    {
        auto desc_req   = std::make_shared<DescribeParameters::Request>();
        desc_req->names = names;
        desc_resp       = call<DescribeParameters>(*clients->describe, desc_req, cancelled);
    }

    // 3) GetParameters
    if (!wait_ready(*clients->get, cancelled))
    {
        error = "GetParameters service unavailable";
        return false;
    }
    auto get_req        = std::make_shared<GetParameters::Request>();
    get_req->names      = names;
    const auto get_resp = call<GetParameters>(*clients->get, get_req, cancelled);
    if (!get_resp)
    {
        error = "GetParameters timed out";
        return false;
    }

    for (size_t i = 0; i < names.size() && i < get_resp->values.size(); ++i)
    {
        ParamEntry entry;
        entry.name      = names[i];
        entry.current   = ParamValue::from_msg(get_resp->values[i]);
        entry.type      = entry.current.type;
        entry.staged    = entry.current;
        entry.requested = entry.current;
        if (desc_resp && i < desc_resp->descriptors.size())
            entry.descriptor = ParamDescriptor::from_msg(desc_resp->descriptors[i]);
        out.push_back(std::move(entry));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Staged / apply / undo
// ---------------------------------------------------------------------------

void ParamEditorPanel::edit_param(const std::string& name, const ParamValue& value, bool finished)
{
    std::string node_name;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto                        it = param_map_.find(name);
        if (it == param_map_.end())
            return;
        ParamEntry& entry = it->second;
        if (entry.staged != value)
        {
            entry.staged    = value;
            entry.set_error = false;
            entry.set_error_reason.clear();
        }
        entry.staged_dirty = entry.staged != entry.current;
        editing_           = finished ? std::string() : name;
        // Compared with the last write, not with the known value: that write may
        // still be on its way, and this edit may take it back.
        if (!finished || !live_edit_ || value == entry.requested)
            return;
        node_name = target_node_;
    }
    request_set(node_name, name, value, next_batch_++);
}

void ParamEditorPanel::request_set(const std::string& node_name,
                                   const std::string& param_name,
                                   const ParamValue&  value,
                                   uint64_t           batch)
{
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto                        it = param_map_.find(param_name);
        if (node_name == target_node_ && it != param_map_.end())
        {
            it->second.staged       = value;
            it->second.requested    = value;
            it->second.staged_dirty = value != it->second.current;
        }
    }
    queue_set_param(node_name, param_name, value, batch);
}

void ParamEditorPanel::discard_staged()
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& kv : param_map_)
    {
        kv.second.staged       = kv.second.current;
        kv.second.staged_dirty = false;
        kv.second.set_error    = false;
    }
}

bool ParamEditorPanel::apply_staged()
{
    std::vector<std::pair<std::string, ParamValue>> to_set;
    std::string                                     node_name;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        node_name = target_node_;
        for (const auto& name : param_names_)
        {
            auto it = param_map_.find(name);
            if (it == param_map_.end())
                continue;
            if (it->second.staged_dirty)
            {
                to_set.emplace_back(name, it->second.staged);
            }
        }
    }

    // Queue all dirty params for async set (non-blocking).
    const uint64_t batch = next_batch_++;
    for (const auto& [name, value] : to_set)
        request_set(node_name, name, value, batch);

    return true;   // result will be reflected asynchronously via set_error flags
}

const UndoBatch* ParamEditorPanel::newest_batch() const
{
    const auto it = std::find_if(undo_batches_.rbegin(),
                                 undo_batches_.rend(),
                                 [&](const UndoBatch& b) { return b.node_name == target_node_; });
    return it == undo_batches_.rend() ? nullptr : &*it;
}

bool ParamEditorPanel::undo_last()
{
    UndoBatch batch;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        const UndoBatch*            newest = newest_batch();
        if (!newest)
            return false;
        batch = *newest;
        undo_batches_.erase(undo_batches_.begin() + (newest - undo_batches_.data()));
    }

    // Queue for async set (non-blocking); the result is reflected asynchronously.
    for (auto it = batch.writes.rbegin(); it != batch.writes.rend(); ++it)
        request_set(batch.node_name, it->param_name, it->before, NOT_UNDOABLE);
    return true;
}

bool ParamEditorPanel::can_undo() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return newest_batch() != nullptr;
}

std::string ParamEditorPanel::undo_description() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    const UndoBatch*            batch = newest_batch();
    if (!batch)
        return {};
    constexpr size_t MAX_LINES = 10;
    std::string      out;
    for (size_t i = 0; i < std::min(batch->writes.size(), MAX_LINES); ++i)
    {
        const UndoBatch::Write& w = batch->writes[i];
        out += std::format("{}{}: {} -> {}",
                           i > 0 ? "\n" : "",
                           w.param_name,
                           w.after.to_display_string(32),
                           w.before.to_display_string(32));
    }
    if (batch->writes.size() > MAX_LINES)
        out += std::format("\nand {} more", batch->writes.size() - MAX_LINES);
    return out;
}

bool ParamEditorPanel::has_focus() const
{
#ifdef SPECTRA_USE_IMGUI
    return ImGui::GetCurrentContext() && focus_frame_ >= ImGui::GetFrameCount() - 1;
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------
// Async set queue — never block the render thread on ROS2 service calls
// ---------------------------------------------------------------------------

void ParamEditorPanel::queue_set_param(const std::string& node_name,
                                       const std::string& param_name,
                                       const ParamValue&  value,
                                       uint64_t           batch)
{
    std::lock_guard<std::mutex> lk(set_queue_mutex_);
    // A write of the same parameter that has not been sent yet is replaced.
    for (auto& op : set_queue_)
    {
        if (op.node == node_name && op.name == param_name)
        {
            op.value = value;
            op.batch = batch;
            return;   // already queued, cv already notified from prior push
        }
    }
    set_queue_.push_back({node_name, param_name, value, batch});
    set_cv_.notify_one();
}

void ParamEditorPanel::set_worker_func()
{
    for (;;)
    {
        PendingSetOp op;
        {
            std::unique_lock<std::mutex> lk(set_queue_mutex_);
            set_cv_.wait(lk, [this] { return !set_queue_.empty() || stop_workers_.load(); });
            if (stop_workers_.load())
                return;
            op = std::move(set_queue_.front());
            set_queue_.pop_front();
        }

        ParamSetResult result;
        bool           reached = false;
        try
        {
            result = set_param_internal(op.node, op.name, op.value, op.batch, reached);
        }
        catch (const std::exception& e)
        {
            result = {false, e.what()};
        }
        if (result.ok)
            continue;
        report_set_failure(op.node, op.name, op.value, result.reason);
        if (reached)
            continue;

        // The node does not answer: what else waits for it fails now, instead of
        // holding up the writes to other nodes for seconds each.
        std::vector<PendingSetOp> given_up;
        {
            std::lock_guard<std::mutex> lk(set_queue_mutex_);
            for (auto it = set_queue_.begin(); it != set_queue_.end();)
            {
                if (it->node == op.node)
                {
                    given_up.push_back(std::move(*it));
                    it = set_queue_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
        for (const PendingSetOp& other : given_up)
            report_set_failure(other.node, other.name, other.value, result.reason);
    }
}

void ParamEditorPanel::report_set_failure(const std::string& node_name,
                                          const std::string& param_name,
                                          const ParamValue&  value,
                                          const std::string& reason)
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = param_map_.find(param_name);
    if (node_name == target_node_ && it != param_map_.end())
    {
        if (it->second.requested == value)
            it->second.requested = it->second.current;
        it->second.set_error        = true;
        it->second.set_error_reason = reason;
        return;
    }
    last_error_ = std::format("{} of {} was not set: {}", param_name, node_name, reason);
}

// ---------------------------------------------------------------------------
// Internal set (called ONLY from the set worker, never render thread)
// ---------------------------------------------------------------------------

ParamSetResult ParamEditorPanel::set_param_internal(const std::string& node_name,
                                                    const std::string& param_name,
                                                    const ParamValue&  value,
                                                    uint64_t           batch,
                                                    bool&              reached)
{
    using rcl_interfaces::srv::SetParameters;
    const std::shared_ptr<NodeClients> clients   = clients_for(node_name);
    const auto                         cancelled = [this] { return stop_workers_.load(); };

    if (!wait_ready(*clients->set, cancelled))
        return {false, "SetParameters service unavailable"};

    rcl_interfaces::msg::Parameter param_msg;
    param_msg.name  = param_name;
    param_msg.value = value.to_msg();

    auto req = std::make_shared<SetParameters::Request>();
    req->parameters.push_back(param_msg);

    const auto resp = call<SetParameters>(*clients->set, req, cancelled);
    if (!resp)
        return {false, "SetParameters timed out"};
    reached = true;
    if (resp->results.empty())
        return {false, "null/empty response"};

    const auto& r = resp->results[0];
    if (!r.successful)
        return {false, r.reason};

    // Success — update model + undo list
    ParamSetCallback cb;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto                        it = param_map_.find(param_name);
        if (node_name == target_node_ && it != param_map_.end())
        {
            ParamEntry& entry = it->second;

            // Record undo before updating current
            if (batch != NOT_UNDOABLE && entry.current != value)
            {
                if (undo_batches_.empty() || undo_batches_.back().id != batch)
                    undo_batches_.push_back({batch, node_name, {}});
                if (undo_batches_.size() > MAX_UNDO)
                    undo_batches_.erase(undo_batches_.begin());
                undo_batches_.back().writes.push_back({param_name, entry.current, value});
            }

            // An edit made since the value was sent stays staged.
            entry.current      = value;
            entry.type         = value.type;
            entry.staged_dirty = entry.staged != value;
            entry.set_error    = false;
        }
        cb = param_set_cb_;
    }
    if (cb)
        cb(param_name, value, true);

    return {true, {}};
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

std::vector<std::string> ParamEditorPanel::param_names() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return param_names_;
}

ParamEntry ParamEditorPanel::param_entry(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = param_map_.find(name);
    if (it == param_map_.end())
        return {};
    return it->second;
}

bool ParamEditorPanel::is_loaded() const
{
    return loaded_.load();
}
bool ParamEditorPanel::is_refreshing() const
{
    return refreshing_.load();
}

std::string ParamEditorPanel::last_error() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return last_error_;
}

void ParamEditorPanel::clear_error()
{
    std::lock_guard<std::mutex> lk(mutex_);
    last_error_.clear();
}

size_t ParamEditorPanel::staged_count() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    size_t                      n = 0;
    for (const auto& kv : param_map_)
        if (kv.second.staged_dirty)
            ++n;
    return n;
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

void ParamEditorPanel::set_on_refresh_done(RefreshDoneCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    refresh_done_cb_ = std::move(cb);
}

void ParamEditorPanel::set_on_param_set(ParamSetCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    param_set_cb_ = std::move(cb);
}

// ---------------------------------------------------------------------------
// YAML helpers
// ---------------------------------------------------------------------------

namespace
{

// The number in `text`, all of it, as the node's own YAML reader would take it.
bool parse_int(const std::string& text, int64_t& out)
{
    try
    {
        size_t pos = 0;
        out        = std::stoll(text, &pos);
        return pos == text.size();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool parse_double(const std::string& text, double& out)
{
    const bool        sign = !text.empty() && (text[0] == '-' || text[0] == '+');
    const std::string body = text.substr(sign ? 1 : 0);
    if (body == ".inf" || body == ".Inf" || body == ".INF")
    {
        out = text[0] == '-' ? -HUGE_VAL : HUGE_VAL;
        return true;
    }
    if (text == ".nan" || text == ".NaN" || text == ".NAN")
    {
        out = std::nan("");
        return true;
    }
    // Words such as "nan" or "infinity" are text in YAML.
    if (body.empty() || !(std::isdigit(static_cast<unsigned char>(body[0])) || body[0] == '.'))
        return false;
    try
    {
        size_t pos = 0;
        out        = std::stod(text, &pos);
        return pos == text.size();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool parse_bool(const std::string& text, bool& out)
{
    out = text == "true" || text == "True" || text == "TRUE";
    return out || text == "false" || text == "False" || text == "FALSE";
}

bool is_null(const std::string& text)
{
    return text.empty() || text == "~" || text == "null" || text == "Null" || text == "NULL";
}

// A double always has a point: a node rejects an integer for a double parameter.
std::string yaml_double(double v)
{
    if (std::isnan(v))
        return ".nan";
    if (std::isinf(v))
        return v < 0.0 ? "-.inf" : ".inf";
    std::string s = std::format("{}", v);
    if (s.find('.') == std::string::npos)
    {
        const size_t exponent = s.find('e');
        s.insert(exponent == std::string::npos ? s.size() : exponent, ".0");
    }
    return s;
}

// Plain when it is a simple word that nothing reads as another type, else quoted.
std::string yaml_string(const std::string& v)
{
    static const char* const NOT_WORDS[] =
        {"true", "false", "null", "yes", "no", "on", "off", "y", "n"};
    std::string lower;
    bool plain = !v.empty() && (std::isalpha(static_cast<unsigned char>(v[0])) || v[0] == '/');
    for (const char c : v)
    {
        const auto u = static_cast<unsigned char>(c);
        plain        = plain && (std::isalnum(u) || c == '_' || c == '/' || c == '.' || c == '-');
        lower += static_cast<char>(std::tolower(u));
    }
    for (const char* word : NOT_WORDS)
        plain = plain && lower != word;
    if (plain)
        return v;

    std::string out = "\"";
    for (const char c : v)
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
                if (static_cast<unsigned char>(c) < 0x20)
                    out += std::format("\\x{:02x}", static_cast<unsigned>(c));
                else
                    out += c;
        }
    }
    return out + "\"";
}

// One scalar of a file: its text without quotes and escapes.
struct YamlScalar
{
    std::string text;
    bool        quoted{false};
};

// Read a scalar at `pos`: quoted, or plain up to a character of `end` or the end of
// the line.  Returns false when a quote is not closed or an escape is unknown.
bool read_scalar(const std::string& s, size_t& pos, const char* end, YamlScalar& out)
{
    out = YamlScalar{};
    if (pos < s.size() && (s[pos] == '"' || s[pos] == '\''))
    {
        const char quote = s[pos++];
        out.quoted       = true;
        for (; pos < s.size(); ++pos)
        {
            char c = s[pos];
            if (c == quote)
            {
                if (quote == '\'' && pos + 1 < s.size() && s[pos + 1] == '\'')
                {
                    out.text += s[pos++];
                    continue;
                }
                ++pos;
                return true;
            }
            if (c != '\\' || quote == '\'')
            {
                out.text += c;
                continue;
            }
            if (++pos >= s.size())
                return false;
            switch (s[pos])
            {
                case 'n':
                    out.text += '\n';
                    break;
                case 'r':
                    out.text += '\r';
                    break;
                case 't':
                    out.text += '\t';
                    break;
                case '0':
                    out.text += '\0';
                    break;
                case 'x':
                {
                    if (pos + 2 >= s.size())
                        return false;
                    const std::string hex = s.substr(pos + 1, 2);
                    if (hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
                        return false;
                    const auto code = static_cast<unsigned char>(std::stoi(hex, nullptr, 16));
                    if (code >= 0x80)   // a code point, not a byte
                        return false;
                    out.text += static_cast<char>(code);
                    pos += 2;
                    break;
                }
                case '"':
                case '\\':
                case '/':
                case ' ':
                    out.text += s[pos];
                    break;
                default:
                    return false;
            }
        }
        return false;
    }
    const size_t start = pos;
    while (pos < s.size() && std::strchr(end, s[pos]) == nullptr)
        ++pos;
    out.text = s.substr(start, pos - start);
    while (!out.text.empty() && out.text.back() == ' ')
        out.text.pop_back();
    return true;
}

void skip_spaces(const std::string& s, size_t& pos)
{
    while (pos < s.size() && s[pos] == ' ')
        ++pos;
}

ParamValue scalar_value(const YamlScalar& s)
{
    ParamValue v;
    v.string_val = s.text;
    if (s.quoted)
        v.type = ParamType::String;
    else if (is_null(s.text))
        v.type = ParamType::NotSet;
    else if (parse_bool(s.text, v.bool_val))
        v.type = ParamType::Bool;
    else if (parse_int(s.text, v.int_val))
        v.type = ParamType::Integer;
    else if (parse_double(s.text, v.double_val))
        v.type = ParamType::Double;
    else
        v.type = ParamType::String;
    return v;
}

ParamValue list_value(const std::vector<YamlScalar>& elems)
{
    ParamValue v;
    v.type        = ParamType::StringArray;
    bool all_bool = !elems.empty(), all_int = all_bool, all_double = all_bool;
    for (const YamlScalar& e : elems)
    {
        bool    b  = false;
        int64_t i  = 0;
        double  d  = 0.0;
        all_bool   = all_bool && !e.quoted && parse_bool(e.text, b);
        all_int    = all_int && !e.quoted && parse_int(e.text, i);
        all_double = all_double && !e.quoted && parse_double(e.text, d);
        v.string_array.push_back(e.text);
        v.bool_array.push_back(b);
        v.int_array.push_back(i);
        v.double_array.push_back(d);
    }
    if (all_bool)
        v.type = ParamType::BoolArray;
    else if (all_int)
        v.type = ParamType::IntegerArray;
    else if (all_double)
        v.type = ParamType::DoubleArray;
    return v;
}

// The value behind "key:" or "- ", up to a comment.
bool read_value(const std::string& s, size_t pos, ParamValue& out)
{
    if (pos < s.size() && s[pos] == '[')
    {
        std::vector<YamlScalar> elems;
        ++pos;
        for (;;)
        {
            skip_spaces(s, pos);
            if (pos < s.size() && s[pos] == ']')
                break;   // also after a trailing comma
            YamlScalar e;
            if (!read_scalar(s, pos, ",]", e) || (!e.quoted && e.text.find('[') == 0))
                return false;
            elems.push_back(e);
            skip_spaces(s, pos);
            if (pos >= s.size())
                return false;   // goes on in the next line
            if (s[pos] == ',')
                ++pos;
            else if (s[pos] != ']')
                return false;
        }
        ++pos;
        out = list_value(elems);
    }
    else
    {
        if (pos < s.size() && std::strchr("|>{&*!", s[pos]) != nullptr)
            return false;
        YamlScalar e;
        if (!read_scalar(s, pos, "", e))
            return false;
        out = scalar_value(e);
    }
    skip_spaces(s, pos);
    return pos >= s.size();
}

// Cut a comment: a '#' outside quotes, at the start or behind a space.
std::string without_comment(const std::string& line)
{
    char quote = 0;
    for (size_t i = 0; i < line.size(); ++i)
    {
        const char c      = line[i];
        const char before = i == 0 ? ' ' : line[i - 1];
        if (quote != 0)
        {
            if (c == '\\' && quote == '"')
                ++i;
            else if (c == quote)
                quote = 0;
        }
        else if ((c == '"' || c == '\'') && std::strchr(" [,", before) != nullptr)
        {
            quote = c;
        }
        else if (c == '#' && before == ' ')
        {
            return line.substr(0, i);
        }
    }
    return line;
}

}   // namespace

std::string ParamEditorPanel::array_text(const ParamValue& value)
{
    std::string out  = "[";
    const auto  list = [&out](const auto& values, const auto& text)
    {
        for (size_t i = 0; i < values.size(); ++i)
            out += (i ? ", " : "") + text(values[i]);
    };
    switch (value.type)
    {
        case ParamType::BoolArray:
            list(value.bool_array, [](bool b) { return std::string(b ? "true" : "false"); });
            break;
        case ParamType::IntegerArray:
            list(value.int_array, [](int64_t i) { return std::to_string(i); });
            break;
        case ParamType::DoubleArray:
            list(value.double_array, yaml_double);
            break;
        case ParamType::StringArray:
            list(value.string_array, yaml_string);
            break;
        default:
            break;
    }
    return out + "]";
}

bool ParamEditorPanel::parse_array(const std::string& text, ParamType type, ParamValue& out)
{
    size_t pos = 0;
    skip_spaces(text, pos);
    std::string list = text.substr(pos);
    if (!list.starts_with('['))   // the brackets may be left out
        list = "[" + list + "]";
    return type != ParamType::ByteArray && read_value(list, 0, out) && convert_value(out, type);
}

std::string ParamEditorPanel::serialize_yaml(
    const std::string&                                 node_name,
    const std::unordered_map<std::string, ParamValue>& params)
{
    std::ostringstream ss;
    // Normalise node name: strip leading slash for YAML key
    std::string key = node_name;
    if (!key.empty() && key[0] == '/')
        key = key.substr(1);
    // Replace remaining slashes with '/'  — keep as-is (ROS2 allows it)

    ss << key << ":\n";
    ss << "  ros__parameters:\n";

    // Collect keys sorted
    std::vector<std::string> sorted_keys;
    sorted_keys.reserve(params.size());
    for (const auto& kv : params)
        sorted_keys.push_back(kv.first);
    std::sort(sorted_keys.begin(), sorted_keys.end());

    const auto list = [&ss](const auto& values, const auto& text)
    {
        ss << "[";
        for (size_t i = 0; i < values.size(); ++i)
            ss << (i ? ", " : "") << text(values[i]);
        ss << "]\n";
    };
    for (const auto& name : sorted_keys)
    {
        const auto& v = params.at(name);
        if (v.type == ParamType::NotSet || v.type == ParamType::ByteArray)
        {
            ss << "    # " << name << ": " << param_type_name(v.type) << " cannot be stored\n";
            continue;
        }
        ss << "    " << name << ": ";
        switch (v.type)
        {
            case ParamType::Bool:
                ss << (v.bool_val ? "true" : "false") << "\n";
                break;
            case ParamType::Integer:
                ss << v.int_val << "\n";
                break;
            case ParamType::Double:
                ss << yaml_double(v.double_val) << "\n";
                break;
            case ParamType::String:
                ss << yaml_string(v.string_val) << "\n";
                break;
            case ParamType::BoolArray:
                list(v.bool_array, [](bool b) { return b ? "true" : "false"; });
                break;
            case ParamType::IntegerArray:
                list(v.int_array, [](int64_t i) { return i; });
                break;
            case ParamType::DoubleArray:
                list(v.double_array, yaml_double);
                break;
            case ParamType::StringArray:
                list(v.string_array, yaml_string);
                break;
            default:
                break;
        }
    }
    return ss.str();
}

bool ParamEditorPanel::parse_yaml(const std::string&                           yaml_text,
                                  const std::string&                           node_name,
                                  std::unordered_map<std::string, ParamValue>& out,
                                  std::string&                                 error_out,
                                  std::vector<std::string>*                    skipped,
                                  std::string*                                 source_node)
{
    // Minimal hand-rolled YAML parser for ROS2 param files.
    // Expected format (node names may be nested namespaces):
    //   <node_name_key>:
    //     ros__parameters:
    //       <param_name>: <scalar_value>
    //       <group>:
    //         <param_name>: [v1, v2, v3]
    //       <param_name>:
    //       - v1
    // Text that spans lines, flow maps and anchors are reported as skipped.

    struct Level
    {
        size_t      indent;
        std::string key;
    };
    struct Section
    {
        std::string                                    node;
        std::unordered_map<std::string, ParamValue>    values;
        std::map<std::string, std::vector<YamlScalar>> lists;   // "- x" lines, by name
        std::vector<std::string>                       skipped;
    };
    std::vector<Section> sections;
    std::vector<Level>   path;
    std::string          last;   // the parameter of the line before
    size_t               last_indent    = 0;
    bool                 last_has_value = false;

    // The parameter `path` + key names; empty outside ros__parameters.
    const auto locate = [&](const std::string& key) -> std::string
    {
        std::string node, param;
        bool        inside = false;
        for (const Level& level : path)
        {
            if (inside)
                param += level.key + ".";
            else if (level.key == "ros__parameters")
                inside = true;
            else
                node += (level.key.starts_with('/') ? "" : "/") + level.key;
        }
        if (!inside)
            return {};
        if (sections.empty() || sections.back().node != node)
            sections.push_back({node, {}, {}, {}});
        return param + key;
    };
    const auto skip = [&](const std::string& param, const char* why)
    {
        Section& sec = sections.back();
        sec.values.erase(param);
        sec.lists.erase(param);
        const std::string what = param + ": " + why;
        if (sec.skipped.empty() || sec.skipped.back() != what)
            sec.skipped.push_back(what);
    };

    std::istringstream ss(yaml_text);
    std::string        line;
    while (std::getline(ss, line))
    {
        line = without_comment(line);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r'))
            line.pop_back();
        size_t indent = 0;
        skip_spaces(line, indent);
        if (indent == line.size() || line == "---")
            continue;

        // Deeper than a "key: value" line: that value goes on here.
        if (!last.empty() && last_has_value && indent > last_indent)
        {
            skip(last, "text over several lines is not supported");
            continue;
        }

        if (line[indent] == '-' && (indent + 1 == line.size() || line[indent + 1] == ' '))
        {
            // The items may be as far to the left as their key.
            if (last.empty() || last_has_value || indent < last_indent)
                continue;
            size_t pos = indent + 1;
            skip_spaces(line, pos);
            YamlScalar item;
            if (!read_scalar(line, pos, "", item) || pos != line.size()
                || (!item.quoted && item.text.find(": ") != std::string::npos))
            {
                skip(last, "only lists of plain values are supported");
                last_has_value = true;
                continue;
            }
            sections.back().lists[last].push_back(item);
            sections.back().values.erase(last);
            continue;
        }

        while (!path.empty() && path.back().indent >= indent)
            path.pop_back();
        size_t     pos = indent;
        YamlScalar key;
        if (line[pos] == '"' || line[pos] == '\'')
        {
            if (!read_scalar(line, pos, "", key))
                continue;
        }
        else
        {
            while (pos < line.size()
                   && !(line[pos] == ':' && (pos + 1 == line.size() || line[pos + 1] == ' ')))
                ++pos;
            key.text = line.substr(indent, pos - indent);
        }
        if (pos >= line.size() || line[pos] != ':' || key.text.empty())
            continue;
        ++pos;
        skip_spaces(line, pos);

        last                    = locate(key.text);
        last_indent             = indent;
        last_has_value          = pos < line.size();
        const std::string group = locate("");
        if (!last.empty())
        {
            // The key above is a group, not a parameter without a value.
            if (!group.empty())
                sections.back().values.erase(group.substr(0, group.size() - 1));
            ParamValue value;
            if (read_value(line, pos, value))
                sections.back().values[last] = value;
            else
                skip(last, "this notation is not supported");
        }
        if (!last_has_value)
            path.push_back({indent, key.text});
    }

    const std::string wanted = node_name.starts_with('/') ? node_name : "/" + node_name;
    Section*          chosen = nullptr;
    for (Section& sec : sections)
    {
        for (const auto& [name, items] : sec.lists)
            sec.values[name] = list_value(items);
        if (!chosen || (sec.node == wanted && chosen->node != wanted))
            chosen = &sec;
    }
    out.clear();
    if (chosen)
    {
        out = chosen->values;
        if (skipped)
            *skipped = chosen->skipped;
        if (source_node)
            *source_node = chosen->node;
    }
    if (out.empty())
    {
        error_out = "no parameters found in YAML (check node name key and ros__parameters nesting)";
        return false;
    }
    return true;
}

bool ParamEditorPanel::convert_value(ParamValue& value, ParamType type)
{
    if (value.type == type)
        return type != ParamType::NotSet;
    const bool scalar = value.type <= ParamType::String;
    switch (type)
    {
        case ParamType::Double:
            if (value.type != ParamType::Integer)
                return false;
            value.double_val = static_cast<double>(value.int_val);
            break;
        case ParamType::String:
            if (!scalar)
                return false;
            break;   // string_val has the text as it was written
        case ParamType::ByteArray:
        case ParamType::BoolArray:
        case ParamType::IntegerArray:
        case ParamType::DoubleArray:
        case ParamType::StringArray:
        {
            if (scalar)
                return false;
            const bool empty = value.string_array.empty();
            const bool numbers =
                type == ParamType::DoubleArray && value.type == ParamType::IntegerArray;
            if (!empty && !numbers && type != ParamType::StringArray)
                return false;
            break;   // list_value() filled every array
        }
        default:
            return false;
    }
    value.type = type;
    return true;
}

// ---------------------------------------------------------------------------
// YAML preset save / load
// ---------------------------------------------------------------------------

bool ParamEditorPanel::save_preset(const std::string& display_name, const std::string& file_path)
{
    std::unordered_map<std::string, ParamValue> snap;
    std::string                                 node_name;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        node_name = target_node_;
        for (const auto& name : param_names_)
        {
            auto it = param_map_.find(name);
            if (it != param_map_.end())
                snap[name] = it->second.current;
        }
        if (snap.empty())
        {
            last_error_ = "There are no parameters to save";
            return false;
        }
    }

    errno = 0;
    std::ofstream ofs(file_path);
    ofs << serialize_yaml(node_name, snap);
    ofs.close();
    if (!ofs)
    {
        const std::string           why = errno != 0 ? std::strerror(errno) : "write error";
        std::lock_guard<std::mutex> lk(mutex_);
        last_error_ = std::format("The preset was not saved to {}: {}", file_path, why);
        return false;
    }

    PresetEntry e;
    e.name      = display_name;
    e.node_name = node_name;
    e.yaml_path = file_path;
    add_preset(std::move(e));
    return true;
}

bool ParamEditorPanel::plan_preset(const std::string& file_path,
                                   PresetPlan&        out,
                                   std::string&       error) const
{
    out           = PresetPlan{};
    out.file_path = file_path;
    std::ifstream ifs(file_path);
    if (!ifs.is_open())
    {
        error = "cannot read " + file_path;
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    std::unordered_map<std::string, ParamEntry> known;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        out.node_name = target_node_;
        known         = param_map_;
    }
    if (known.empty())
    {
        error = "no parameters of a node are loaded";
        return false;
    }

    std::unordered_map<std::string, ParamValue> parsed;
    if (!parse_yaml(text, out.node_name, parsed, error, &out.skipped, &out.source_node))
        return false;

    for (auto& [name, value] : parsed)
    {
        const auto it = known.find(name);
        if (it == known.end())
        {
            out.skipped.push_back(name + ": the node has no such parameter");
            continue;
        }
        const ParamEntry& entry = it->second;
        const bool converted = (entry.descriptor.dynamic_typing && value.type != ParamType::NotSet)
                               || convert_value(value, entry.type);
        if (converted && value == entry.current)
            ++out.unchanged;
        else if (entry.descriptor.read_only)
            out.skipped.push_back(name + ": read-only");
        else if (!converted)
            out.skipped.push_back(
                std::format("{}: the value is not a {}", name, param_type_name(entry.type)));
        else
            out.values.emplace_back(name, value);
    }
    std::sort(out.values.begin(),
              out.values.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::sort(out.skipped.begin(), out.skipped.end());
    return true;
}

void ParamEditorPanel::apply_preset(const PresetPlan& plan)
{
    const uint64_t batch = next_batch_++;
    for (const auto& [name, value] : plan.values)
        request_set(plan.node_name, name, value, batch);
}

void ParamEditorPanel::add_preset(PresetEntry e)
{
    std::lock_guard<std::mutex> lk(mutex_);
    presets_.push_back(std::move(e));
}

void ParamEditorPanel::remove_preset(size_t idx)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (idx < presets_.size())
        presets_.erase(presets_.begin() + static_cast<ptrdiff_t>(idx));
}

const std::vector<PresetEntry>& ParamEditorPanel::presets() const
{
    // NOTE: returns a reference — caller must hold no lock when using this
    // in non-ImGui test code.  ImGui draw path calls this from render thread only.
    return presets_;
}

// ---------------------------------------------------------------------------
// ImGui rendering
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI

void ParamEditorPanel::draw(bool* p_open)
{
    std::string title_str;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        title_str = title_;
    }

    ImGui::SetNextWindowSize(ImVec2(600, 500), ImGuiCond_FirstUseEver);
    const bool window_open = ImGui::Begin(title_str.c_str(), p_open);
    place_new_floating_window(ImVec2(620.0f, 640.0f));
    if (!window_open)
    {
        ImGui::End();
        return;
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        focus_frame_ = ImGui::GetFrameCount();

    draw_error_banner();
    draw_toolbar();
    ImGui::Separator();
    draw_param_table();
    drop_abandoned_edit();
    draw_preset_popup();
    draw_preset_confirmation();

    ImGui::End();
}

void ParamEditorPanel::draw_toolbar()
{
    draw_node_choice();
    same_line_if_fits(button_width("Refresh"));

    // Auto-refresh: only attempt once when the node name changes.
    // Do NOT auto-fire every frame — that spams detached threads with
    // DDS graph queries that deadlock with rmw_fastrtps discovery.
    bool has_target   = false;
    bool auto_refresh = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        has_target   = !target_node_.empty();
        auto_refresh = has_target && last_error_.empty() && !is_loaded() && !is_refreshing();
    }
    ImGui::BeginDisabled(!has_target || is_refreshing());
    if (ImGui::Button("Refresh") || auto_refresh)
        refresh();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(is_refreshing() ? "Reading the parameters…"
                                          : "Read the parameters again");

    // Live-edit toggle
    same_line_if_fits(checkbox_width("Live-edit"));
    bool live = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        live = live_edit_;
    }
    // Staged values would stay behind without their Apply button.
    const bool waiting = !live && staged_count() > 0;
    ImGui::BeginDisabled(waiting);
    if (ImGui::Checkbox("Live-edit", &live))
    {
        set_live_edit(live);
        if (live_edit_cb_)
            live_edit_cb_(live);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(waiting ? "Apply or discard the changed values first"
                                  : "If checked, a value is sent when you finish editing it.\n"
                                    "If unchecked (Apply mode), click Apply to commit.");

    // Apply / Discard (apply mode only)
    if (!live)
    {
        size_t            dirty     = staged_count();
        const std::string apply_lbl = std::format("Apply ({})", dirty);
        same_line_if_fits(button_width(apply_lbl.c_str()));
        ImGui::PushID("apply");
        if (ImGui::Button(apply_lbl.c_str()))
            apply_staged();
        ImGui::PopID();
        same_line_if_fits(button_width("Discard"));
        if (ImGui::Button("Discard"))
        {
            discard_staged();
            array_name_.clear();
        }
    }

    // Undo
    same_line_if_fits(button_width("Undo"));
    bool can = can_undo();
    if (!can)
        ImGui::BeginDisabled();
    if (ImGui::Button("Undo"))
        undo_last();
    if (!can)
        ImGui::EndDisabled();
    else if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Take back the last change (Ctrl+Z)\n%s", undo_description().c_str());

    // Presets
    same_line_if_fits(button_width("Presets…"));
    if (ImGui::Button("Presets…"))
        show_preset_popup_ = true;

    // Search / filter
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputTextWithHint("##search", "Filter params…", search_buf_, sizeof(search_buf_));
    same_line_if_fits(checkbox_width("Show read-only"));
    ImGui::Checkbox("Show read-only", &show_read_only_);

    // Sort mode
    same_line_if_fits(100.0f + ImGui::CalcTextSize("Sort").x
                      + ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(100.0f);
    const char* sort_items[] = {"Name", "Type"};
    ImGui::Combo("Sort", &sort_mode_, sort_items, 2);
}

void ParamEditorPanel::draw_node_choice()
{
    const std::string target = target_node();
    ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x));
    if (!ImGui::BeginCombo("##node",
                           target.empty() ? "Choose a node…" : target.c_str(),
                           ImGuiComboFlags_HeightLarge))
        return;
    if (ImGui::IsWindowAppearing())
    {
        node_names_ = node_list_ ? node_list_() : std::vector<std::string>{};
        std::sort(node_names_.begin(), node_names_.end());
        node_filter_buf_[0] = '\0';
        ImGui::SetKeyboardFocusHere();
    }
    const auto choose = [this](const std::string& name)
    {
        set_target_node(name);
        refresh();
        ImGui::CloseCurrentPopup();
    };
    ImGui::SetNextItemWidth(-1);
    const bool enter = ImGui::InputTextWithHint("##filter",
                                                "Filter, or type a name…",
                                                node_filter_buf_,
                                                sizeof(node_filter_buf_),
                                                ImGuiInputTextFlags_EnterReturnsTrue);

    const std::string  typed = node_filter_buf_;
    const std::string* first = nullptr;
    for (const std::string& name : node_names_)
    {
        if (name.find(typed) == std::string::npos)
            continue;
        if (!first)
            first = &name;
        if (ImGui::Selectable(name.c_str(), name == target))
            choose(name);
    }
    if (!first)
        ImGui::TextDisabled("%s", typed.empty() ? "No nodes found" : "Enter opens this name");
    if (enter && !typed.empty())
        choose(first ? *first : typed);
    ImGui::EndCombo();
}

void ParamEditorPanel::draw_error_banner()
{
    std::string err;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        err = last_error_;
    }
    if (err.empty())
        return;
    ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
    ImGui::TextWrapped("Error: %s", err.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("X"))
        clear_error();
}

void ParamEditorPanel::draw_param_table()
{
    if (!is_loaded() && !is_refreshing())
    {
        ImGui::TextDisabled("Choose a node to see its parameters.");
        return;
    }
    if (is_refreshing() && !is_loaded())
    {
        ImGui::TextDisabled("Loading…");
        return;
    }

    std::vector<std::string> names;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        names = param_names_;
    }

    // Apply case-insensitive search filter
    std::string filter(search_buf_);
    if (!filter.empty())
    {
        auto to_lower = [](std::string s)
        {
            std::transform(s.begin(),
                           s.end(),
                           s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        };
        const std::string filter_lower = to_lower(filter);
        names.erase(std::remove_if(names.begin(),
                                   names.end(),
                                   [&](const std::string& n)
                                   { return to_lower(n).find(filter_lower) == std::string::npos; }),
                    names.end());
    }

    // Sort
    if (sort_mode_ == 1)
    {
        std::lock_guard<std::mutex> lk(mutex_);
        std::sort(names.begin(),
                  names.end(),
                  [this](const std::string& a, const std::string& b)
                  {
                      auto ia = param_map_.find(a);
                      auto ib = param_map_.find(b);
                      if (ia == param_map_.end() || ib == param_map_.end())
                          return a < b;
                      return static_cast<int>(ia->second.type) < static_cast<int>(ib->second.type);
                  });
    }

    if (names.empty())
    {
        ImGui::TextDisabled("No parameters.");
        return;
    }

    ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                            | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable
                            | ImGuiTableFlags_SizingStretchProp;
    float table_height = ImGui::GetContentRegionAvail().y - 4.0f;
    if (!ImGui::BeginTable("##params", 3, flags, ImVec2(0, table_height)))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.45f);
    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.55f);
    ImGui::TableHeadersRow();

    for (const auto& name : names)
    {
        // A copy: the workers replace and change the entries at any time.
        ParamEntry entry = param_entry(name);
        if (entry.name.empty() || (!show_read_only_ && entry.descriptor.read_only))
            continue;
        draw_param_row(entry);
    }

    ImGui::EndTable();
}

void ParamEditorPanel::draw_param_row(ParamEntry& entry)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    // Name (+ read-only indicator)
    if (entry.descriptor.read_only)
    {
        ImGui::PushStyleColor(ImGuiCol_Text,
                              spectra::ui::to_imvec4(spectra::ui::theme().text_tertiary));
        ImGui::TextUnformatted(entry.name.c_str());
        ImGui::PopStyleColor();
    }
    else if (entry.staged_dirty)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().warning));
        ImGui::TextUnformatted(entry.name.c_str());
        ImGui::PopStyleColor();
    }
    else
    {
        ImGui::TextUnformatted(entry.name.c_str());
    }
    if (!entry.descriptor.description.empty() && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", entry.descriptor.description.c_str());

    ImGui::TableSetColumnIndex(1);
    ImGui::TextDisabled("%s", param_type_name(entry.type));

    ImGui::TableSetColumnIndex(2);
    ImGui::PushID(entry.name.c_str());

    if (entry.set_error)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
        ImGui::TextUnformatted("[!]");
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Set failed: %s\nEdit the value below to retry.",
                              entry.set_error_reason.c_str());
        ImGui::SameLine();
    }

    if (entry.descriptor.read_only)
    {
        // Read-only: display value, no widget
        ImGui::TextDisabled("%s", entry.current.to_display_string(48).c_str());
    }
    else
    {
        Edit edit = Edit::None;
        switch (entry.type)
        {
            case ParamType::Bool:
                edit = draw_bool_widget(entry);
                break;
            case ParamType::Integer:
                edit = draw_int_widget(entry);
                break;
            case ParamType::Double:
                edit = draw_double_widget(entry);
                break;
            case ParamType::String:
                edit = draw_string_widget(entry);
                break;
            default:
                edit = draw_array_widget(entry);
                break;
        }
        if (edit != Edit::None)
            edit_param(entry.name, entry.staged, edit == Edit::Finished);
    }

    ImGui::PopID();
}

namespace
{

// Shows all of the value: the text of a field is read back when its edit is taken back.
std::string double_format(double v)
{
    // A whole number shows its point, so that it reads as a double.
    if (std::abs(v) < 1e9 && v == std::floor(v))
        return "%.1f";
    int digits = 9;
    while (digits < 17 && std::strtod(std::format("{:.{}g}", v, digits).c_str(), nullptr) != v)
        ++digits;
    return std::format("%.{}g", digits);
}

// A slider for a number with a range, a field for others: a press that slips must not
// change the parameter of a robot.  Returns whether the value changed.
template <typename T, typename Format, typename Slid>
bool draw_number(ImGuiDataType type,
                 T&            v,
                 const T       lo,
                 const T       hi,
                 bool          has_range,
                 Format        format,
                 Slid          slid)
{
    ImGui::SetNextItemWidth(-1);
    bool changed = false;
    if (!has_range)
    {
        changed = ImGui::InputScalar("##v", type, &v, nullptr, nullptr, format(v).c_str());
    }
    else
    {
        const T    before = v;
        const bool typed  = ImGui::TempInputIsActive(ImGui::GetID("##v"));
        // NoRoundToFormat: the display format must not round the stored value.
        changed = ImGui::SliderScalar("##v",
                                      type,
                                      &v,
                                      &lo,
                                      &hi,
                                      format(v).c_str(),
                                      ImGuiSliderFlags_NoRoundToFormat);
        if (changed && !typed)
        {
            v       = slid(before, v);
            changed = v != before;
        }
        const auto text = [&](T value)
        {
            char buf[64];
            ImGui::DataTypeFormatString(buf, sizeof(buf), type, &value, format(value).c_str());
            return std::string(buf);
        };
        const std::string low  = text(lo);
        const std::string high = text(hi);
        if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
            ImGui::SetTooltip("%s to %s. Ctrl+click to type a value.", low.c_str(), high.c_str());
        // The ends of the range, where they do not touch the value.
        const ImVec2 min    = ImGui::GetItemRectMin();
        const ImVec2 max    = ImGui::GetItemRectMax();
        const ImVec2 pad    = ImGui::GetStyle().FramePadding;
        const float  low_w  = ImGui::CalcTextSize(low.c_str()).x;
        const float  high_w = ImGui::CalcTextSize(high.c_str()).x;
        const float  used   = ImGui::CalcTextSize(text(v).c_str()).x
                           + 2.0f * (std::max(low_w, high_w) + 2.0f * pad.x);
        if (used < max.x - min.x && !ImGui::TempInputIsActive(ImGui::GetItemID()))
        {
            const ImU32 color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            ImDrawList* draw  = ImGui::GetWindowDrawList();
            draw->AddText(ImVec2(min.x + pad.x, min.y + pad.y), color, low.c_str());
            draw->AddText(ImVec2(max.x - pad.x - high_w, min.y + pad.y), color, high.c_str());
        }
    }
    return changed;
}

}   // namespace

ParamEditorPanel::Edit ParamEditorPanel::draw_bool_widget(ParamEntry& entry)
{
    ImGui::SetNextItemWidth(-1);
    return ImGui::Checkbox("##v", &entry.staged.bool_val) ? Edit::Finished : Edit::None;
}

ParamEditorPanel::Edit ParamEditorPanel::draw_int_widget(ParamEntry& entry)
{
    int64_t&               v       = entry.staged.int_val;
    const ParamDescriptor& desc    = entry.descriptor;
    const int64_t          lo      = desc.integer_range_min;
    const int64_t          hi      = desc.integer_range_max;
    constexpr int64_t      MOST    = std::numeric_limits<int64_t>::max() / 2;
    const bool             changed = draw_number(
        ImGuiDataType_S64,
        v,
        lo,
        hi,
        lo < hi && lo >= -MOST && hi <= MOST,
        [](int64_t) { return std::string("%lld"); },
        [&](int64_t, int64_t to) { return slid_value(desc, to); });
    if (ImGui::IsItemDeactivatedAfterEdit())
        return Edit::Finished;
    return changed ? Edit::Changing : Edit::None;
}

ParamEditorPanel::Edit ParamEditorPanel::draw_double_widget(ParamEntry& entry)
{
    double&                v    = entry.staged.double_val;
    const ParamDescriptor& desc = entry.descriptor;
    const double           lo   = desc.float_range_min;
    const double           hi   = desc.float_range_max;
    constexpr double       MOST = std::numeric_limits<double>::max() / 2;
    const bool             changed =
        draw_number(ImGuiDataType_Double,
                    v,
                    lo,
                    hi,
                    lo < hi && lo >= -MOST && hi <= MOST,
                    double_format,
                    [&](double from, double to) { return slid_value(desc, from, to); });
    if (ImGui::IsItemDeactivatedAfterEdit())
        return Edit::Finished;
    return changed ? Edit::Changing : Edit::None;
}

ParamEditorPanel::Edit ParamEditorPanel::draw_string_widget(ParamEntry& entry)
{
    // A whole file (robot_description, say) is not something to edit in one line.
    constexpr size_t MAX_EDITABLE = 4096;
    if (entry.staged.string_val.size() > MAX_EDITABLE)
    {
        ImGui::TextDisabled("%s", entry.staged.to_display_string(56).c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%zu characters: too long to edit here",
                              entry.staged.string_val.size());
        return Edit::None;
    }
    std::string text = entry.staged.string_val;
    ImGui::SetNextItemWidth(-1);
    const bool changed      = input_text("##v", text);
    entry.staged.string_val = std::move(text);
    // Enter ends the edit, and so does a click elsewhere.
    if (ImGui::IsItemDeactivatedAfterEdit())
        return Edit::Finished;
    return changed ? Edit::Changing : Edit::None;
}

ParamEditorPanel::Edit ParamEditorPanel::draw_array_widget(ParamEntry& entry)
{
    // Long lists (a table of a controller, say) are not something to edit in one line.
    constexpr size_t MAX_EDITABLE = 4096;
    std::string      text         = array_text(entry.staged);
    if (entry.type == ParamType::ByteArray || entry.type == ParamType::NotSet
        || text.size() > MAX_EDITABLE)
    {
        ImGui::TextDisabled("%s", entry.current.to_display_string(56).c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", entry.current.to_display_string(512).c_str());
        return Edit::None;
    }

    const std::string key  = target_node() + " " + entry.name;
    const bool        mine = array_name_ == key;
    if (mine)
        text = array_text_;
    // The mark stands behind the field, which stays where it is.
    const bool  marked = mine && array_invalid_;
    const float mark_w = ImGui::CalcTextSize("[!]").x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(marked ? -mark_w : -1.0f);
    if (input_text("##v", text))
    {
        array_name_    = key;
        array_text_    = text;
        array_invalid_ = false;
    }
    const bool ended = ImGui::IsItemDeactivatedAfterEdit();
    if (marked)
    {
        ImGui::SameLine();
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error), "[!]");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Not written: this is not a list of type %s",
                              param_type_name(entry.type));
    }
    if (!ended)
        return Edit::None;
    ParamValue value;
    if (!parse_array(text, entry.type, value))
    {
        array_name_    = key;   // the text stays, to be corrected
        array_text_    = text;
        array_invalid_ = true;
        return Edit::None;
    }
    array_name_.clear();
    array_invalid_ = false;
    entry.staged   = value;
    return Edit::Finished;
}

void ParamEditorPanel::drop_abandoned_edit()
{
    // A drag whose row disappeared (filter, closed panel) never reports its end.  In
    // live-edit mode the value was not written, so do not go on showing it.
    if (ImGui::IsAnyItemActive())
        return;
    std::lock_guard<std::mutex> lk(mutex_);
    if (auto it = param_map_.find(editing_); live_edit_ && it != param_map_.end())
    {
        it->second.staged       = it->second.requested;
        it->second.staged_dirty = it->second.staged != it->second.current;
    }
    editing_.clear();
}

void ParamEditorPanel::draw_preset_popup()
{
    if (show_preset_popup_)
    {
        ImGui::OpenPopup("##presets_popup");
        show_preset_popup_ = false;
    }

    if (!ImGui::BeginPopup("##presets_popup"))
        return;

    ImGui::Text("Presets");
    ImGui::Separator();

    // Saved presets list
    std::vector<PresetEntry> plist;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        plist = presets_;
    }

    if (plist.empty())
    {
        ImGui::TextDisabled("(no presets saved)");
    }
    else
    {
        for (size_t i = 0; i < plist.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            const float remove_x = row_end_x(plist[i].name.c_str(), button_width("X"));
            if (ImGui::Selectable(plist[i].name.c_str(), false, ImGuiSelectableFlags_AllowOverlap))
            {
                std::string error;
                if (plan_preset(plist[i].yaml_path, preset_plan_, error))
                {
                    show_preset_confirmation_ = true;
                }
                else
                {
                    std::lock_guard<std::mutex> lk(mutex_);
                    last_error_ = std::format("Preset {}: {}", plist[i].name, error);
                }
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nNode: %s",
                                  plist[i].yaml_path.c_str(),
                                  plist[i].node_name.c_str());
            ImGui::SameLine(remove_x);
            if (ImGui::SmallButton("X"))
            {
                remove_preset(i);
            }
            ImGui::PopID();
        }
    }

    ImGui::Separator();
    ImGui::Text("Save current parameters:");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##pname", "Preset name", preset_name_buf_, sizeof(preset_name_buf_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputTextWithHint("##ppath",
                             "/tmp/params.yaml",
                             preset_path_buf_,
                             sizeof(preset_path_buf_));
    ImGui::SameLine();
    if (ImGui::Button("Save"))
    {
        if (preset_name_buf_[0] != '\0' && preset_path_buf_[0] != '\0')
        {
            // On failure the banner says why, and what was typed stays.
            if (save_preset(std::string(preset_name_buf_), std::string(preset_path_buf_)))
            {
                std::memset(preset_name_buf_, 0, sizeof(preset_name_buf_));
                std::memset(preset_path_buf_, 0, sizeof(preset_path_buf_));
            }
        }
    }

    ImGui::EndPopup();
}

void ParamEditorPanel::draw_preset_confirmation()
{
    if (show_preset_confirmation_)
    {
        ImGui::OpenPopup("Apply preset");
        show_preset_confirmation_ = false;
    }
    bool closed = false;
    if (!spectra::ui::begin_modal_dialog("Apply preset", closed))
        return;

    const PresetPlan& plan = preset_plan_;
    if (plan.values.empty())
        ImGui::Text("Nothing to change on %s.", plan.node_name.c_str());
    else
        ImGui::Text("Apply %zu value(s) to %s?", plan.values.size(), plan.node_name.c_str());
    if (!plan.source_node.empty() && plan.source_node != plan.node_name)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().warning));
        ImGui::Text("This preset was made for %s.", plan.source_node.c_str());
        ImGui::PopStyleColor();
    }
    if (plan.unchanged > 0)
        ImGui::TextDisabled("%zu value(s) are the same already.", plan.unchanged);

    if (!plan.values.empty() || !plan.skipped.empty())
    {
        const float  em   = ImGui::GetFontSize();
        const size_t rows = std::min<size_t>(plan.values.size() + plan.skipped.size(), 12);
        const float  height =
            ImGui::GetTextLineHeightWithSpacing() * (static_cast<float>(rows) + 1.0f);
        if (ImGui::BeginChild("##values", ImVec2(em * 36.0f, height), ImGuiChildFlags_Borders))
        {
            for (const auto& [name, value] : plan.values)
                ImGui::Text("%s: %s", name.c_str(), value.to_display_string(64).c_str());
            for (const std::string& what : plan.skipped)
                ImGui::TextDisabled("Not applied: %s", what.c_str());
        }
        ImGui::EndChild();
    }

    const auto hit = spectra::ui::widgets::dialog_buttons("Apply", !plan.values.empty());
    if (hit == spectra::ui::widgets::DialogButton::Main)
        apply_preset(plan);
    if (hit != spectra::ui::widgets::DialogButton::None)
        ImGui::CloseCurrentPopup();
    spectra::ui::end_modal_dialog();
}

#else   // !SPECTRA_USE_IMGUI

void ParamEditorPanel::draw(bool*) {}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
