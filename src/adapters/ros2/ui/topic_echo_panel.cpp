#include "ui/topic_echo_panel.hpp"
#include "ui/field_drag_drop.hpp"

#include "field_path.hpp"
#include "large_message_types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/shell/shell_style.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"
#endif

// rclcpp deserialization helpers
#include <rclcpp/serialization.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

#ifdef SPECTRA_ROS2_BAG
    #include "bag_reader.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

/*static*/ double TopicEchoPanel::wall_time_s_now()
{
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

#ifdef SPECTRA_ROS2_BAG
namespace
{

struct RosMessageTypeSupport
{
    std::shared_ptr<rcpputils::SharedLibrary>                   intro_lib;
    const rosidl_message_type_support_t*                        intro_ts{nullptr};
    std::shared_ptr<rcpputils::SharedLibrary>                   cpp_lib;
    const rosidl_message_type_support_t*                        cpp_ts{nullptr};
    const rosidl_typesupport_introspection_cpp::MessageMembers* members{nullptr};
};

std::optional<RosMessageTypeSupport> resolve_message_typesupport(const std::string& type_name)
{
    RosMessageTypeSupport out;
    try
    {
        out.intro_lib =
            rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_introspection_cpp");
        out.intro_ts =
            sub_compat::message_typesupport_handle(type_name,
                                                   "rosidl_typesupport_introspection_cpp",
                                                   *out.intro_lib);
        out.cpp_lib = rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_cpp");
        out.cpp_ts  = sub_compat::message_typesupport_handle(type_name,
                                                            "rosidl_typesupport_cpp",
                                                            *out.cpp_lib);
    }
    catch (const std::exception&)
    {
        return std::nullopt;
    }

    if (!out.intro_ts || !out.cpp_ts)
        return std::nullopt;

    out.members = static_cast<const rosidl_typesupport_introspection_cpp::MessageMembers*>(
        out.intro_ts->data);
    if (!out.members || out.members->size_of_ == 0)
        return std::nullopt;

    return out;
}

}   // namespace
#endif   // SPECTRA_ROS2_BAG

// ---------------------------------------------------------------------------
// Construction / Destruction
// ---------------------------------------------------------------------------

TopicEchoPanel::TopicEchoPanel(rclcpp::Node::SharedPtr node,
                               MessageIntrospector&    intr,
                               TopicSubscriptionHub*   hub)
    : node_(std::move(node)), intr_(intr), hub_(hub)
{
    ring_.reserve(max_messages_);
}

TopicEchoPanel::~TopicEchoPanel()
{
    consumer_.detach();
}

// ---------------------------------------------------------------------------
// Topic selection
// ---------------------------------------------------------------------------

void TopicEchoPanel::set_topic(const std::string& topic_name, const std::string& type_name)
{
    if (topic_name == topic_name_ && type_name == type_name_)
    {
        update_subscription();
        return;
    }

    // Waits for a running callback, so none reads the members changed below.
    consumer_.detach();
    const bool topic_changed = topic_name != topic_name_;
    topic_name_              = topic_name;
    type_name_               = type_name;
    large_allowed_           = false;
    attach_failed_           = false;
    if (topic_changed)
    {
        // The list and the detail pane show only the echoed topic's messages.
        clear();
        total_received_.store(0, std::memory_order_relaxed);
        bag_playhead_follow_ = true;
    }
    update_subscription();
}

void TopicEchoPanel::set_wanted(bool wanted)
{
    wanted_ = wanted;
    update_subscription();
}

void TopicEchoPanel::allow_large()
{
    large_allowed_ = true;
    update_subscription();
}

bool TopicEchoPanel::waits_for_permission() const
{
    return ask_before_large_ && !large_allowed_ && !consumer_.valid()
           && is_large_message_type(type_name_) && !(hub_ && hub_->has_subscription(topic_name_));
}

void TopicEchoPanel::update_subscription()
{
    if (!wanted_ || topic_name_.empty() || type_name_.empty())
    {
        consumer_.detach();
        return;
    }
    if (consumer_.valid() || attach_failed_ || waits_for_permission())
        return;

    attach_failed_ = true;   // until the end of this function
    EchoSource source;
    source.topic  = topic_name_;
    source.schema = intr_.introspect(type_name_);
    if (!source.schema)
        return;
    source.stamp_sec  = intr_.make_accessor(*source.schema, "header.stamp.sec");
    source.stamp_nsec = intr_.make_accessor(*source.schema, "header.stamp.nanosec");

    auto callback  = [this, source](const HubMessage& msg) { on_message(source, msg); };
    consumer_      = hub_ ? hub_->attach(topic_name_, type_name_, {}, std::move(callback))
                          : TopicSubscription::attach_private(node_,
                                                         topic_name_,
                                                         type_name_,
                                                         /*queue_depth=*/10,
                                                              {},
                                                         std::move(callback));
    attach_failed_ = !consumer_.valid();
}

// ---------------------------------------------------------------------------
// Playback controls
// ---------------------------------------------------------------------------

void TopicEchoPanel::pause()
{
    paused_.store(true, std::memory_order_release);
}

void TopicEchoPanel::resume()
{
    paused_.store(false, std::memory_order_release);
}

void TopicEchoPanel::clear()
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    ring_.clear();
    next_seq_ = 0;
    selected_msg_.reset();
}

std::shared_ptr<const EchoMessage> TopicEchoPanel::message_to_show(const Messages& snap) const
{
    if (bag_echo_mode_ && bag_playhead_follow_)
    {
        const int nearest = find_nearest_bag_message_index(snap);
        if (nearest >= 0)
            return snap[static_cast<size_t>(nearest)];
    }
    if (selected_msg_ && (bag_echo_mode_ || !echo_live_))
        return selected_msg_;
    return snap.empty() ? nullptr : snap.back();
}

std::shared_ptr<const EchoMessage> TopicEchoPanel::shown_message() const
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    return message_to_show(ring_);
}

void TopicEchoPanel::select_message(uint64_t seq)
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    const auto it = std::ranges::find_if(ring_, [&](const auto& m) { return m && m->seq == seq; });
    if (it == ring_.end())
        return;
    selected_msg_        = *it;
    echo_live_           = false;
    bag_playhead_follow_ = false;
}

void TopicEchoPanel::set_bag_echo_mode(bool enabled)
{
    bag_echo_mode_       = enabled;
    bag_playhead_follow_ = true;
    selected_msg_.reset();
    if (enabled)
        paused_.store(true, std::memory_order_release);
    else
        paused_.store(false, std::memory_order_release);
}

void TopicEchoPanel::set_bag_playhead(double bag_time_sec)
{
    bag_playhead_sec_ = bag_time_sec;
}

int TopicEchoPanel::find_nearest_bag_message_index(const Messages& snap) const
{
    int    best_idx  = -1;
    double best_dist = 1e300;
    for (int i = 0; i < static_cast<int>(snap.size()); ++i)
    {
        const double bag_t = snap[static_cast<size_t>(i)]->bag_time_sec;
        if (bag_t < 0.0)
            continue;
        const double dist = std::abs(bag_t - bag_playhead_sec_);
        if (dist < best_dist)
        {
            best_dist = dist;
            best_idx  = i;
        }
    }
    return best_idx;
}

#ifdef SPECTRA_ROS2_BAG
void TopicEchoPanel::ingest_bag_message(const BagMessage&    msg,
                                        MessageIntrospector& intr,
                                        int64_t              bag_start_time_ns)
{
    // Only the echoed topic: a message of another topic never shows here.
    if (!bag_echo_mode_ || msg.serialized_data.size() < 4 || topic_name_.empty()
        || msg.topic != topic_name_)
        return;

    if ((type_name_.empty() || type_name_ != msg.type) && !msg.type.empty())
        set_topic(msg.topic, msg.type);

    auto schema = intr.introspect(type_name_);
    if (!schema)
        return;

    const auto ts = resolve_message_typesupport(type_name_);
    if (!ts)
        return;

    // The CDR bytes can be fewer than the C++ struct (a short string takes 32
    // bytes as std::string, a few in CDR), so they are not compared with it:
    // the deserializer rejects a truncated message itself.
    const auto*          members = ts->members;
    std::vector<uint8_t> buf(members->size_of_);
    members->init_function(buf.data(), rosidl_runtime_cpp::MessageInitialization::ALL);

    rclcpp::SerializedMessage serialized;
    serialized.reserve(msg.serialized_data.size());
    std::memcpy(serialized.get_rcl_serialized_message().buffer,
                msg.serialized_data.data(),
                msg.serialized_data.size());
    serialized.get_rcl_serialized_message().buffer_length = msg.serialized_data.size();

    rclcpp::SerializationBase serializer(ts->cpp_ts);
    try
    {
        serializer.deserialize_message(&serialized, buf.data());
    }
    catch (...)
    {
        members->fini_function(buf.data());
        return;
    }

    int64_t ts_ns = msg.timestamp_ns;
    {
        const auto* hdr_fd = schema->find_field("header.stamp.sec");
        if (hdr_fd)
        {
            FieldAccessor acc_sec  = intr.make_accessor(*schema, "header.stamp.sec");
            FieldAccessor acc_nsec = intr.make_accessor(*schema, "header.stamp.nanosec");
            if (acc_sec.valid() && acc_nsec.valid())
            {
                const int64_t sec  = acc_sec.extract_int64(buf.data());
                const int64_t nsec = acc_nsec.extract_int64(buf.data());
                ts_ns              = sec * 1'000'000'000LL + nsec;
            }
        }
    }

    const double bag_time_sec = static_cast<double>(msg.timestamp_ns - bag_start_time_ns) * 1e-9;

    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(ring_mutex_);
        // A message older than the newest one means the bag was rewound or
        // replayed: start the list again instead of adding a second copy.
        if (!ring_.empty() && bag_time_sec < ring_.back()->bag_time_sec)
        {
            ring_.clear();
            next_seq_ = 0;
            selected_msg_.reset();
            total_received_.store(0, std::memory_order_relaxed);
        }
        seq = next_seq_++;
    }

    EchoMessage echo  = build_echo_message(buf.data(), *schema, seq, ts_ns, wall_time_s_now());
    echo.bag_time_sec = bag_time_sec;
    members->fini_function(buf.data());

    {
        std::lock_guard<std::mutex> lk(ring_mutex_);
        if (ring_.size() >= max_messages_)
            ring_.erase(ring_.begin());
        ring_.push_back(std::make_shared<const EchoMessage>(std::move(echo)));
    }

    total_received_.fetch_add(1, std::memory_order_relaxed);
}
#endif   // SPECTRA_ROS2_BAG

void TopicEchoPanel::set_max_messages(size_t n)
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    max_messages_ = (n > 0) ? n : 1;
    while (ring_.size() > max_messages_)
    {
        ring_.erase(ring_.begin());
    }
}

// ---------------------------------------------------------------------------
// Testing helpers
// ---------------------------------------------------------------------------

size_t TopicEchoPanel::message_count() const
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    return ring_.size();
}

std::vector<EchoMessage> TopicEchoPanel::messages_snapshot() const
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    std::vector<EchoMessage>    out;
    out.reserve(ring_.size());
    for (const auto& msg : ring_)
        out.push_back(*msg);
    return out;
}

std::unique_ptr<EchoMessage> TopicEchoPanel::latest_message() const
{
    std::lock_guard<std::mutex> lk(ring_mutex_);
    if (ring_.empty())
        return nullptr;
    return std::make_unique<EchoMessage>(*ring_.back());
}

void TopicEchoPanel::inject_message(EchoMessage msg)
{
    if (paused_.load(std::memory_order_acquire))
        return;

    std::lock_guard<std::mutex> lk(ring_mutex_);
    if (ring_.size() >= max_messages_)
    {
        ring_.erase(ring_.begin());
    }
    ring_.push_back(std::make_shared<const EchoMessage>(std::move(msg)));
    total_received_.fetch_add(1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Message reception (executor thread)
// ---------------------------------------------------------------------------

void TopicEchoPanel::on_message(const EchoSource& source, const HubMessage& msg)
{
    if (paused_.load(std::memory_order_acquire) || !msg.data)
        return;

    // The header stamp if the message has one, the time of arrival otherwise.
    int64_t ts_ns = 0;
    if (source.stamp_sec.valid() && source.stamp_nsec.valid())
    {
        ts_ns = source.stamp_sec.extract_int64(msg.data) * 1'000'000'000LL
                + source.stamp_nsec.extract_int64(msg.data);
    }
    if (ts_ns == 0)
        ts_ns = msg.receive_ns;

    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(ring_mutex_);
        seq = next_seq_++;
    }

    EchoMessage echo = build_echo_message(msg.data, *source.schema, seq, ts_ns, wall_time_s_now());

    {
        std::lock_guard<std::mutex> lk(ring_mutex_);
        if (ring_.size() >= max_messages_)
        {
            ring_.erase(ring_.begin());
        }
        ring_.push_back(std::make_shared<const EchoMessage>(std::move(echo)));
    }

    total_received_.fetch_add(1, std::memory_order_relaxed);

    // Notify external listeners (e.g. topic stats) about the received message.
    if (message_cb_)
        message_cb_(source.topic, msg.bytes());
}

// ---------------------------------------------------------------------------
// EchoMessage builder
// ---------------------------------------------------------------------------

/*static*/ EchoMessage TopicEchoPanel::build_echo_message(const void*          msg_ptr,
                                                          const MessageSchema& schema,
                                                          uint64_t             seq,
                                                          int64_t              timestamp_ns,
                                                          double               wall_time_s)
{
    EchoMessage msg;
    msg.seq          = seq;
    msg.timestamp_ns = timestamp_ns;
    msg.wall_time_s  = wall_time_s;
    extract_fields(msg_ptr, schema.fields, msg.fields, 0, "", 0);
    return msg;
}

namespace
{

// The most entries the elements of message arrays may bring a message to: a
// tree of nested arrays stops growing here.
constexpr size_t kMaxEchoFields = 2048;

template <typename T>
double read_as(const uint8_t* ptr)
{
    T v{};
    std::memcpy(&v, ptr, sizeof(v));
    return static_cast<double>(v);
}

double read_numeric(FieldType type, const uint8_t* ptr)
{
    switch (type)
    {
        case FieldType::Bool:
            return *ptr ? 1.0 : 0.0;
        case FieldType::Byte:
        case FieldType::Uint8:
            return read_as<uint8_t>(ptr);
        case FieldType::Char:
        case FieldType::Int8:
            return read_as<int8_t>(ptr);
        case FieldType::Int16:
            return read_as<int16_t>(ptr);
        case FieldType::Uint16:
            return read_as<uint16_t>(ptr);
        case FieldType::Int32:
            return read_as<int32_t>(ptr);
        case FieldType::Uint32:
            return read_as<uint32_t>(ptr);
        case FieldType::Int64:
            return read_as<int64_t>(ptr);
        case FieldType::Uint64:
            return read_as<uint64_t>(ptr);
        case FieldType::Float32:
            return read_as<float>(ptr);
        case FieldType::Float64:
            return read_as<double>(ptr);
        default:
            return 0.0;
    }
}

void set_number(EchoFieldValue& out, FieldType type, const uint8_t* ptr)
{
    out.numeric = read_numeric(type, ptr);
    if (type != FieldType::Int64 && type != FieldType::Uint64)
        return;
    out.exact =
        type == FieldType::Int64 ? EchoFieldValue::Exact::Signed : EchoFieldValue::Exact::Unsigned;
    std::memcpy(&out.bits, ptr, sizeof(out.bits));
}

std::string to_utf8(const std::u16string& text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i)
    {
        uint32_t   c    = text[i];
        const bool high = c >= 0xD800 && c < 0xDC00;
        if (high && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00u);
        else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;   // half of a pair
        const auto tail = [&](int shift)
        { out += static_cast<char>(0x80 | ((c >> shift) & 0x3F)); };
        if (c < 0x80)
            out += static_cast<char>(c);
        else if (c < 0x800)
        {
            out += static_cast<char>(0xC0 | (c >> 6));
            tail(0);
        }
        else if (c < 0x10000)
        {
            out += static_cast<char>(0xE0 | (c >> 12));
            tail(6);
            tail(0);
        }
        else
        {
            out += static_cast<char>(0xF0 | (c >> 18));
            tail(12);
            tail(6);
            tail(0);
        }
    }
    return out;
}

bool is_text(FieldType type)
{
    return type == FieldType::String || type == FieldType::WString;
}

std::string read_string(FieldType type, const uint8_t* ptr)
{
    return type == FieldType::WString ? to_utf8(*reinterpret_cast<const std::u16string*>(ptr))
                                      : *reinterpret_cast<const std::string*>(ptr);
}

// The start of `text`, not longer than `max` bytes, with "..." when it is cut; whole
// UTF-8 characters.
std::string cut_text(const std::string& text, size_t max)
{
    if (text.size() <= max)
        return text;
    while (max > 0 && (static_cast<unsigned char>(text[max]) & 0xC0) == 0x80)
        --max;
    return text.substr(0, max) + "...";
}

// "N more of M" after the elements of an array that has more than are kept; empty else.
std::string array_rest_text(const EchoFieldValue& head)
{
    if (head.array_shown >= head.array_len)
        return {};
    return std::format("{} more of {}", head.array_len - head.array_shown, head.array_len);
}

// sizeof one element of an array field; 0 when unknown.
size_t array_element_size(const FieldDescriptor& fd)
{
    switch (fd.type)
    {
        case FieldType::Bool:
        case FieldType::Byte:
        case FieldType::Char:
        case FieldType::Int8:
        case FieldType::Uint8:
            return 1;
        case FieldType::Int16:
        case FieldType::Uint16:
            return 2;
        case FieldType::Int32:
        case FieldType::Uint32:
        case FieldType::Float32:
            return 4;
        case FieldType::Int64:
        case FieldType::Uint64:
        case FieldType::Float64:
            return 8;
        case FieldType::String:
            return sizeof(std::string);
        case FieldType::WString:
            return sizeof(std::u16string);
        case FieldType::Message:
            return fd.message_size;
        default:
            return 0;
    }
}

}   // namespace

/*static*/ void TopicEchoPanel::extract_fields(const void*                         msg_ptr,
                                               const std::vector<FieldDescriptor>& fields,
                                               std::vector<EchoFieldValue>&        out,
                                               int                                 depth,
                                               const std::string&                  prefix,
                                               size_t                              skip)
{
    for (const auto& fd : fields)
    {
        // The schema path of a field in an array element has no index:
        // "status.name" of element 2 is "status[2]" + ".name".
        const std::string path = prefix + fd.full_path.substr(skip);

        if (fd.type == FieldType::Message && !fd.children.empty() && !fd.is_array)
        {
            // Nested message: emit a header entry then recurse.
            EchoFieldValue hdr;
            hdr.path         = path;
            hdr.display_name = fd.name;
            hdr.depth        = depth;
            hdr.kind         = EchoFieldValue::Kind::NestedHead;
            out.push_back(std::move(hdr));

            // The nested struct starts at offset fd.offset inside msg_ptr.
            const uint8_t* nested_ptr = static_cast<const uint8_t*>(msg_ptr) + fd.offset;
            extract_fields(nested_ptr, fd.children, out, depth + 1, prefix, skip);
            continue;
        }

        if (fd.is_array || fd.is_dynamic_array)
        {
            extract_array(static_cast<const uint8_t*>(msg_ptr) + fd.offset, fd, out, depth, path);
            continue;
        }

        // Scalar field.
        out.push_back(make_scalar_value(msg_ptr, fd, depth));
        out.back().path = path;
    }
}

// An array: a header with its length, then its first elements.
/*static*/ void TopicEchoPanel::extract_array(const uint8_t*               field,
                                              const FieldDescriptor&       fd,
                                              std::vector<EchoFieldValue>& out,
                                              int                          depth,
                                              const std::string&           path)
{
    // std::vector<bool> is a bit set; its bytes are not elements.
    const auto* bits = fd.is_dynamic_array && fd.type == FieldType::Bool
                           ? reinterpret_cast<const std::vector<bool>*>(field)
                           : nullptr;

    const size_t   stride = array_element_size(fd);
    const uint8_t* data   = field;
    size_t         count  = fd.array_size;
    if (bits)
    {
        count = bits->size();
    }
    else if (fd.is_dynamic_array)
    {
        // std::vector starts with its begin and end pointers (libstdc++, libc++).
        const uint8_t* finish = nullptr;
        std::memcpy(&data, field, sizeof(void*));
        std::memcpy(&finish, field + sizeof(void*), sizeof(void*));
        count =
            data && finish >= data && stride > 0 ? static_cast<size_t>(finish - data) / stride : 0;
    }

    EchoFieldValue head;
    head.path               = path;
    head.display_name       = fd.name;
    head.depth              = depth;
    head.kind               = EchoFieldValue::Kind::ArrayHead;
    head.array_len          = static_cast<int>(count);
    const size_t head_index = out.size();
    out.push_back(std::move(head));

    const bool messages = fd.type == FieldType::Message;
    if (stride == 0 || (messages && fd.children.empty())
        || (!messages && !is_text(fd.type) && !is_numeric(fd.type)))
        return;

    const size_t shown =
        std::min(count, messages ? kMaxTreeMessageArrayElements : kMaxTreeArrayElements);
    for (size_t i = 0; i < shown; ++i)
    {
        if (messages && out.size() >= kMaxEchoFields)
            return;
        out[head_index].array_shown = static_cast<int>(i + 1);
        const uint8_t* element      = bits ? nullptr : data + i * stride;

        EchoFieldValue value;
        value.path         = array_element_path(path, i);
        value.display_name = "[" + std::to_string(i) + "]";
        value.depth        = depth + 1;
        if (messages)
        {
            const std::string element_path = value.path;
            value.kind                     = EchoFieldValue::Kind::NestedHead;
            out.push_back(std::move(value));
            extract_fields(element, fd.children, out, depth + 2, element_path, fd.full_path.size());
            continue;
        }
        if (is_text(fd.type))
        {
            value.kind = EchoFieldValue::Kind::Text;
            value.text = read_string(fd.type, element);
        }
        else
        {
            value.kind = EchoFieldValue::Kind::ArrayElement;
            if (bits)
                value.numeric = (*bits)[i] ? 1.0 : 0.0;
            else
                set_number(value, fd.type, element);
        }
        out.push_back(std::move(value));
    }
}

/*static*/ EchoFieldValue TopicEchoPanel::make_scalar_value(const void*            msg_ptr,
                                                            const FieldDescriptor& fd,
                                                            int                    depth)
{
    EchoFieldValue fv;
    fv.path         = fd.full_path;
    fv.display_name = fd.name;
    fv.depth        = depth;

    const uint8_t* ptr = static_cast<const uint8_t*>(msg_ptr) + fd.offset;
    if (is_numeric(fd.type))
    {
        fv.kind = EchoFieldValue::Kind::Numeric;
        set_number(fv, fd.type, ptr);
    }
    else
    {
        fv.kind = EchoFieldValue::Kind::Text;
        fv.text = is_text(fd.type) ? read_string(fd.type, ptr) : "(unsupported)";
    }
    return fv;
}

// ---------------------------------------------------------------------------
// Formatting utilities
// ---------------------------------------------------------------------------

/*static*/ std::string TopicEchoPanel::format_timestamp(int64_t ns)
{
    const int64_t sec  = ns / 1'000'000'000LL;
    const int64_t nsec = ns % 1'000'000'000LL;
    return std::format("{}.{:09}", sec, nsec);
}

/*static*/ std::string TopicEchoPanel::format_numeric(double v)
{
    if (std::isnan(v))
        return "nan";
    if (std::isinf(v))
        return v > 0.0 ? "inf" : "-inf";

    // Use shorter representation: if integer-valued, show no decimal.
    if (v == std::floor(v) && std::abs(v) < 1e15)
        return std::format("{:.0f}", v);
    return std::format("{}", v);
}

/*static*/ std::string TopicEchoPanel::field_value_text(const EchoFieldValue& fv, size_t max_text)
{
    switch (fv.kind)
    {
        case EchoFieldValue::Kind::Numeric:
        case EchoFieldValue::Kind::ArrayElement:
            if (fv.exact == EchoFieldValue::Exact::Signed)
                return std::to_string(static_cast<int64_t>(fv.bits));
            if (fv.exact == EchoFieldValue::Exact::Unsigned)
                return std::to_string(fv.bits);
            return format_numeric(fv.numeric);
        case EchoFieldValue::Kind::Text:
            return cut_text(fv.text, max_text);
        default:
            return fv.display_name;
    }
}

/*static*/ std::string TopicEchoPanel::format_message_raw(const EchoMessage& msg, size_t max_text)
{
    std::string out;
    out += std::format("seq: {}\n", msg.seq);
    out += std::format("stamp: {}\n", format_timestamp(msg.timestamp_ns));
    for (const auto& fv : msg.fields)
    {
        const std::string rest = array_rest_text(fv);
        if (fv.kind == EchoFieldValue::Kind::NestedHead
            || (fv.kind == EchoFieldValue::Kind::ArrayHead && rest.empty()))
            continue;
        const std::string indent(static_cast<size_t>(fv.depth) * 2, ' ');
        if (fv.kind == EchoFieldValue::Kind::ArrayHead)
            out += indent + fv.path + "[...]: " + rest + "\n";
        else
            out += indent + fv.path + ": " + field_value_text(fv, max_text) + "\n";
    }
    return out;
}

namespace
{

std::string json_escape(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char uc : text)
    {
        const char c = static_cast<char>(uc);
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
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            default:
                if (uc < 0x20)
                    out += std::format("\\u{:04x}", static_cast<unsigned int>(uc));
                else
                    out += c;
                break;
        }
    }
    return out;
}

}   // namespace

/*static*/ std::string TopicEchoPanel::format_message_json(const EchoMessage& msg, size_t max_text)
{
    std::string out = "{\n";
    out += std::format("  \"seq\": {},\n", msg.seq);
    out += std::format("  \"stamp_ns\": {},\n", msg.timestamp_ns);
    out += "  \"fields\": {\n";
    bool first = true;
    for (const auto& fv : msg.fields)
    {
        const bool        array = fv.kind == EchoFieldValue::Kind::ArrayHead;
        const std::string rest  = array_rest_text(fv);
        if (fv.kind == EchoFieldValue::Kind::NestedHead || (array && rest.empty()))
            continue;
        if (!first)
            out += ",\n";
        first                     = false;
        const std::string value   = array ? rest : field_value_text(fv, max_text);
        const bool        numeric = fv.kind == EchoFieldValue::Kind::Numeric
                             || fv.kind == EchoFieldValue::Kind::ArrayElement;
        const bool quoted = !numeric || !std::isfinite(fv.numeric);
        out += std::format("    \"{}\": ", json_escape(array ? fv.path + "[...]" : fv.path));
        if (quoted)
            out += std::format("\"{}\"", json_escape(value));
        else
            out += value;
    }
    out += "\n  }\n}";
    return out;
}

// ---------------------------------------------------------------------------
// ImGui rendering
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI

namespace
{

// How much of a text the views show.
constexpr size_t kTreeText = 128;
constexpr size_t kViewText = 4096;

static constexpr ImVec4 kColorPaused   = {0.90f, 0.60f, 0.10f, 1.0f};   // amber
static constexpr ImVec4 kColorLive     = {0.20f, 0.80f, 0.30f, 1.0f};   // green
static constexpr ImVec4 kColorDisabled = {0.50f, 0.50f, 0.50f, 1.0f};   // gray
static constexpr ImVec4 kColorNumeric  = {0.60f, 0.88f, 1.00f, 1.0f};   // light blue
static constexpr ImVec4 kColorText     = {0.90f, 0.90f, 0.65f, 1.0f};   // light yellow
static constexpr ImVec4 kColorNested   = {0.80f, 0.70f, 0.50f, 1.0f};   // tan
static constexpr ImVec4 kColorArray    = {0.75f, 0.60f, 0.90f, 1.0f};   // lavender

}   // anonymous namespace

void TopicEchoPanel::draw(bool* p_open)
{
    if (!ImGui::GetCurrentContext())
        return;

    ImGui::SetNextWindowSize(ImVec2(600, 520), ImGuiCond_FirstUseEver);
    if (!spectra::ui::shell::begin_panel(title_.c_str(), p_open))
    {
        spectra::ui::shell::end_panel();
        return;
    }

    note_shown();
    draw_controls();
    draw_view_mode_bar();

    ImGui::Separator();

    if (topic_name_.empty())
    {
        ImGui::TextDisabled("Select a topic in Topic Monitor to stream messages here.");
        spectra::ui::shell::end_panel();
        return;
    }

    Messages snap;
    {
        std::lock_guard<std::mutex> lk(ring_mutex_);
        snap = ring_;
    }

    if (waits_for_permission())
    {
        ImGui::TextWrapped("%s messages are large. They are received only if you ask for them.",
                           type_name_.c_str());
        if (ImGui::Button("Receive messages"))
            allow_large();
        spectra::ui::shell::end_panel();
        return;
    }

    if (snap.empty())
    {
        ImGui::TextDisabled("Waiting for messages on %s …", topic_name_.c_str());
        spectra::ui::shell::end_panel();
        return;
    }

    const std::shared_ptr<const EchoMessage> shown   = message_to_show(snap);
    const float                              avail_h = ImGui::GetContentRegionAvail().y;

    draw_message_list(snap, *shown);

    ImGui::SameLine();
    ImGui::BeginChild("##msg_detail", ImVec2(0, avail_h), ImGuiChildFlags_Borders);

    const EchoMessage& display_msg = *shown;

    if (bag_echo_mode_)
    {
        ImGui::TextColored(kColorPaused, "Bag playhead  %.3f s", bag_playhead_sec_);
        ImGui::SameLine();
        if (ImGui::SmallButton(bag_playhead_follow_ ? "Follow##bag_echo" : "Pinned##bag_echo"))
        {
            bag_playhead_follow_ = !bag_playhead_follow_;
            selected_msg_        = bag_playhead_follow_ ? nullptr : shown;
        }
    }

    ImGui::TextDisabled("msg #%llu  |  t = %s",
                        static_cast<unsigned long long>(display_msg.seq),
                        format_timestamp(display_msg.timestamp_ns).c_str());
    if (shown == snap.back() && echo_live_)
    {
        ImGui::SameLine();
        const auto& th = spectra::ui::theme();
        ImGui::TextColored(ImVec4(th.accent.r, th.accent.g, th.accent.b, 1.0f), "LIVE");
    }
    ImGui::Separator();

    draw_message_content(display_msg);

    ImGui::EndChild();

    spectra::ui::shell::end_panel();
}

void TopicEchoPanel::draw_view_mode_bar()
{
    const float avail_w = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::min(avail_w * 0.42f, 220.0f));
    ImGui::InputTextWithHint("##echo_filter",
                             "Filter messages…",
                             message_filter_,
                             sizeof(message_filter_));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Filter by sequence number or timestamp");

    ImGui::SameLine();
    if (spectra::ui::widgets::chip("Tree", view_mode_ == EchoViewMode::Tree))
        view_mode_ = EchoViewMode::Tree;
    ImGui::SameLine(0.0f, 4.0f);
    if (spectra::ui::widgets::chip("Raw", view_mode_ == EchoViewMode::Raw))
        view_mode_ = EchoViewMode::Raw;
    ImGui::SameLine(0.0f, 4.0f);
    if (spectra::ui::widgets::chip("JSON", view_mode_ == EchoViewMode::Json))
        view_mode_ = EchoViewMode::Json;

    ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 72.0f);
    const char* copy_tip = view_mode_ == EchoViewMode::Json ? "Copy displayed message as JSON"
                                                            : "Copy displayed message";
    if (spectra::ui::widgets::icon_button_small(spectra::ui::icon_str(spectra::ui::Icon::Copy),
                                                copy_tip))
    {
        if (const auto msg = shown_message())
        {
            const std::string text = view_mode_ == EchoViewMode::Json ? format_message_json(*msg)
                                                                      : format_message_raw(*msg);
            ImGui::SetClipboardText(text.c_str());
        }
    }
}

void TopicEchoPanel::draw_message_list(const Messages& snap, const EchoMessage& shown)
{
    const float avail_h = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("##msg_list", ImVec2(210.0f, avail_h), ImGuiChildFlags_Borders);

    ImGui::TextDisabled("%zu / %zu msg", snap.size(), static_cast<size_t>(total_received_.load()));
    ImGui::Separator();

    const std::string filter = message_filter_;
    const auto&       th     = spectra::ui::theme();
    const float row_h = ImGui::GetTextLineHeight() + spectra::ui::tokens::ROW_PADDING_V * 2.0f;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 6.0f));
    for (int i = static_cast<int>(snap.size()) - 1; i >= 0; --i)
    {
        const auto& msg   = *snap[static_cast<size_t>(i)];
        const auto  label = std::format("#{}  {}", msg.seq, format_timestamp(msg.timestamp_ns));

        if (!filter.empty())
        {
            const std::string seq_str = std::to_string(msg.seq);
            if (label.find(filter) == std::string::npos
                && seq_str.find(filter) == std::string::npos)
                continue;
        }

        const bool is_latest = (i == static_cast<int>(snap.size()) - 1);
        const bool is_sel    = (&shown == &msg);

        if (is_latest)
        {
            ImGui::PushStyleColor(ImGuiCol_Header,
                                  ImVec4(th.accent.r, th.accent.g, th.accent.b, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                                  ImVec4(th.accent.r, th.accent.g, th.accent.b, 0.28f));
        }

        // On the press: until the release the row may have moved from under the mouse.
        if (ImGui::Selectable(label.c_str(), is_sel, 0, ImVec2(0, row_h)) || ImGui::IsItemClicked())
            select_message(msg.seq);

        if (is_latest)
            ImGui::PopStyleColor(2);
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
}

void TopicEchoPanel::draw_message_content(const EchoMessage& msg)
{
    switch (view_mode_)
    {
        case EchoViewMode::Tree:
        {
            EchoMessage editable = msg;
            draw_message_tree(editable);
            break;
        }
        case EchoViewMode::Raw:
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kColorText);
            ImGui::TextUnformatted(format_message_raw(msg, kViewText).c_str());
            ImGui::PopStyleColor();
            break;
        }
        case EchoViewMode::Json:
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kColorNumeric);
            ImGui::TextUnformatted(format_message_json(msg, kViewText).c_str());
            ImGui::PopStyleColor();
            break;
        }
    }
}

void TopicEchoPanel::sync_workspace(const std::string& topic,
                                    const std::string& type,
                                    bool               selection_changed)
{
    if (manually_pinned_ || !selection_changed || topic.empty())
        return;
    if (topic == topic_name_)
        return;
    set_topic(topic, type);
}

void TopicEchoPanel::draw_controls()
{
    const auto& th = spectra::ui::theme();

    if (topic_name_.empty())
    {
        ImGui::TextColored(kColorDisabled, "%s No topic", ui::icon_str(ui::Icon::Circle));
        return;
    }

    const ImVec4   status_col  = is_paused() ? kColorPaused : kColorLive;
    const ui::Icon status_icon = is_paused() ? ui::Icon::Pause : ui::Icon::Circle;
    ImGui::TextColored(status_col, "%s %s", ui::icon_str(status_icon), topic_name_.c_str());

    ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_3);
    if (ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Pin),
                                       manually_pinned_ ? "Unpin topic" : "Pin topic",
                                       manually_pinned_))
        manually_pinned_ = !manually_pinned_;

    ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_2);
    if (ui::widgets::icon_button_small(ui::icon_str(is_paused() ? ui::Icon::Play : ui::Icon::Pause),
                                       is_paused() ? "Resume receiving" : "Pause receiving",
                                       is_paused()))
    {
        if (is_paused())
            resume();
        else
            pause();
    }

    ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_2);
    ImGui::BeginDisabled(message_count() == 0);
    if (ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Trash), "Clear captured messages"))
        clear();
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_3);
    if (ui::widgets::chip("Echo live", echo_live_))
        set_echo_live(!echo_live_);

    if (!type_name_.empty())
    {
        const auto  slash = type_name_.rfind('/');
        const char* short_type =
            (slash != std::string::npos) ? type_name_.c_str() + slash + 1 : type_name_.c_str();
        const float type_w = ImGui::CalcTextSize(short_type).x + 8.0f;
        ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - type_w);
        ImGui::TextDisabled("%s", short_type);
    }

    (void)th;
}

void TopicEchoPanel::draw_message_tree(EchoMessage& msg)
{
    // We iterate through the flat field list and use depth to maintain a
    // logical tree via ImGui TreeNode.  Array heads track open state per
    // entry so the user can expand/collapse individual arrays.

    // Reset hovered_field_ at frame start — each field node sets it on hover.
    hovered_field_.clear();

    size_t idx = 0;
    while (idx < msg.fields.size())
    {
        draw_field_node(msg.fields[idx], idx, msg.fields);
    }

    // Fire hover callback if the hovered field changed.
    if (hovered_field_ != prev_hovered_field_)
    {
        prev_hovered_field_ = hovered_field_;
        if (hover_cb_)
            hover_cb_(topic_name_, hovered_field_);
    }
}

void TopicEchoPanel::draw_field_node(EchoFieldValue&                    fv,
                                     size_t&                            idx,
                                     const std::vector<EchoFieldValue>& all_fields)
{
    const float indent = static_cast<float>(fv.depth) * ImGui::GetStyle().IndentSpacing;
    if (indent > 0.0f)
        ImGui::Indent(indent);

    switch (fv.kind)
    {
        case EchoFieldValue::Kind::NestedHead:
        {
            // Non-leaf: just a label; children follow at depth+1.
            ImGui::TextColored(kColorNested, "%s:", fv.display_name.c_str());
            ++idx;
            // Consume children (depth > fv.depth).
            const int parent_depth = fv.depth;
            while (idx < all_fields.size() && all_fields[idx].depth > parent_depth)
            {
                auto& child = const_cast<EchoFieldValue&>(all_fields[idx]);
                draw_field_node(child, idx, all_fields);
            }
            break;
        }
        case EchoFieldValue::Kind::ArrayHead:
        {
            const std::string label = std::format("{}  [{} items]", fv.display_name, fv.array_len);
            const bool        open  = ImGui::TreeNodeEx(fv.path.c_str(),
                                                ImGuiTreeNodeFlags_SpanFullWidth,
                                                "%s",
                                                label.c_str());
            fv.is_open              = open;
            ++idx;
            const int parent_depth = fv.depth;
            if (open)
            {
                // Render children (Kind::ArrayElement at depth+1).
                while (idx < all_fields.size() && all_fields[idx].depth > parent_depth)
                {
                    auto& child = const_cast<EchoFieldValue&>(all_fields[idx]);
                    draw_field_node(child, idx, all_fields);
                }
                if (const std::string rest = array_rest_text(fv); !rest.empty())
                    ImGui::TextDisabled("... %s", rest.c_str());
                ImGui::TreePop();
            }
            else
            {
                // Skip children.
                while (idx < all_fields.size() && all_fields[idx].depth > parent_depth)
                {
                    ++idx;
                }
            }
            break;
        }
        case EchoFieldValue::Kind::ArrayElement:
        {
            // Invisible selectable so this row gets a drag handle.
            const std::string sel_id = std::format("##sel_{}", fv.path);
            ImGui::Selectable(
                sel_id.c_str(),
                false,
                ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_SpanAllColumns,
                ImVec2(0, ImGui::GetTextLineHeight()));
            const bool row_hovered =
                ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (row_hovered)
                hovered_field_ = fv.path;
            // Drag source for numeric array element.
            if (drag_drop_)
            {
                FieldDragPayload payload;
                payload.topic_name = topic_name_;
                payload.field_path = fv.path;
                payload.type_name  = type_name_;
                payload.label      = FieldDragPayload::make_label(topic_name_, fv.path);
                drag_drop_->begin_drag_source(payload);
                const std::string ctx_id = std::format("##fctx_{}", fv.path);
                drag_drop_->show_context_menu(payload, ctx_id.c_str());
            }
            ImGui::SameLine();
            ImGui::TextColored(kColorArray, "%-8s", fv.display_name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kColorNumeric, "%s", field_value_text(fv).c_str());
            if (row_hovered)
            {
                const float copy_x = std::max(ImGui::GetCursorPosX() + 8.0f,
                                              ImGui::GetWindowContentRegionMax().x - 24.0f);
                ImGui::SameLine(copy_x);
                const std::string copy_id =
                    std::format("{}##cp_{}", ui::icon_str(ui::Icon::Copy), fv.path);
                if (ImGui::SmallButton(copy_id.c_str()))
                    ImGui::SetClipboardText(field_value_text(fv).c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    ImGui::SetTooltip("Copy value: %s", field_value_text(fv).c_str());
            }
            ++idx;
            break;
        }
        case EchoFieldValue::Kind::Numeric:
        {
            // Invisible selectable so this row gets a drag handle.
            const std::string sel_id = std::format("##sel_{}", fv.path);
            ImGui::Selectable(
                sel_id.c_str(),
                false,
                ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_SpanAllColumns,
                ImVec2(0, ImGui::GetTextLineHeight()));
            const bool row_hovered =
                ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (row_hovered)
                hovered_field_ = fv.path;
            // Drag source + right-click menu.
            if (drag_drop_)
            {
                FieldDragPayload payload;
                payload.topic_name = topic_name_;
                payload.field_path = fv.path;
                payload.type_name  = type_name_;
                payload.label      = FieldDragPayload::make_label(topic_name_, fv.path);
                drag_drop_->begin_drag_source(payload);
                const std::string ctx_id = std::format("##fctx_{}", fv.path);
                drag_drop_->show_context_menu(payload, ctx_id.c_str());
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(fv.display_name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kColorNumeric, "%s", field_value_text(fv).c_str());
            if (row_hovered)
            {
                const float copy_x = std::max(ImGui::GetCursorPosX() + 8.0f,
                                              ImGui::GetWindowContentRegionMax().x - 24.0f);
                ImGui::SameLine(copy_x);
                const std::string copy_id =
                    std::format("{}##cp_{}", ui::icon_str(ui::Icon::Copy), fv.path);
                if (ImGui::SmallButton(copy_id.c_str()))
                    ImGui::SetClipboardText(field_value_text(fv).c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    ImGui::SetTooltip("Copy value: %s", field_value_text(fv).c_str());
            }
            ++idx;
            break;
        }
        case EchoFieldValue::Kind::Text:
        {
            ImGui::TextUnformatted(fv.display_name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kColorText, "\"%s\"", field_value_text(fv, kTreeText).c_str());
            if (ImGui::BeginPopupContextItem(fv.path.c_str()))
            {
                if (ImGui::MenuItem("Copy text"))
                    ImGui::SetClipboardText(fv.text.c_str());
                ImGui::EndPopup();
            }
            ++idx;
            break;
        }
    }

    if (indent > 0.0f)
        ImGui::Unindent(indent);
}

#else   // !SPECTRA_USE_IMGUI

void TopicEchoPanel::draw(bool* /*p_open*/) {}
void TopicEchoPanel::draw_controls() {}
void TopicEchoPanel::draw_view_mode_bar() {}
void TopicEchoPanel::draw_message_list(const Messages&, const EchoMessage&) {}
void TopicEchoPanel::draw_message_content(const EchoMessage&) {}
void TopicEchoPanel::draw_message_tree(EchoMessage& /*msg*/) {}
void TopicEchoPanel::draw_field_node(EchoFieldValue& /*fv*/,
                                     size_t& /*idx*/,
                                     const std::vector<EchoFieldValue>& /*all_fields*/)
{
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
