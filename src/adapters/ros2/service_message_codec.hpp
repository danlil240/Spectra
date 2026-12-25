#pragma once

// service_message_codec — build and decode in-memory ROS2 messages through the
// rosidl introspection type support.
//
// ServiceCaller uses this to turn the request form (a flat JSON object that maps
// dot-separated field paths to values) into the C++ request struct of any
// service, and to turn the C++ response struct back into JSON for display.
//
// Everything here works on the *deserialized* in-memory layout (the same layout
// rclcpp::GenericClient::async_send_request() takes and returns), never on CDR.
//
// Linux only (dlopen).  Thread-safe: every function is reentrant.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct rosidl_message_type_support_t;

namespace spectra::adapters::ros2::msg_codec
{

// Introspection type support for a message type string such as
// "std_srvs/srv/SetBool_Request" (service halves keep the "srv" folder) or
// "geometry_msgs/msg/Twist".  The owning shared library stays loaded for the
// lifetime of the process.  Returns nullptr when the library or symbol is missing.
const rosidl_message_type_support_t* load_introspection_type_support(const std::string& type_name);

// Owns one default-initialised message instance of the type described by `ts`.
class MessageBuffer
{
   public:
    // ts: any message type support that resolves to an introspection handle.
    explicit MessageBuffer(const rosidl_message_type_support_t* ts);
    ~MessageBuffer();

    MessageBuffer(const MessageBuffer&)            = delete;
    MessageBuffer& operator=(const MessageBuffer&) = delete;

    bool        valid() const { return storage_ != nullptr; }
    void*       data() { return storage_.get(); }
    const void* data() const { return storage_.get(); }

   private:
    const rosidl_message_type_support_t* ts_{nullptr};
    std::unique_ptr<unsigned char[]>     storage_;
};

// Fill `msg` from `request_json`.  The JSON is an object whose keys are field
// paths ("data", "pose.position.x"); nested objects ({"pose":{"position":{"x":1}}})
// are accepted as well.  Fields missing from the JSON keep their default value.
// Values may be JSON numbers, booleans or strings holding a number.  Sequence and
// array fields are filled from JSON arrays.  Returns false and sets `error` when
// the JSON cannot be parsed, a key names no field, or a value does not fit its
// field (a fraction in an integer, too many values for a fixed list).
bool fill_message(const rosidl_message_type_support_t* ts,
                  void*                                msg,
                  const std::string&                   request_json,
                  std::string&                         error);

// The field that a message without fields gets in C++, where a struct cannot be empty.
inline bool is_placeholder_field(std::string_view name)
{
    return name == "structure_needs_at_least_one_member";
}

// Render an in-memory message as a JSON object (nested, not flat).  Sequences
// longer than max_array_elements are cut and end with a "... (N more)" string.
std::string message_to_json(const rosidl_message_type_support_t* ts,
                            const void*                          msg,
                            std::size_t                          max_array_elements = 256);

// The JSON array for what a user typed into an array field: a JSON array is kept
// as it is, anything else is a comma-separated list, with or without brackets
// ("a, b" with strings = true gives ["a","b"], "1, 2" gives [1,2]).  Empty text
// is an empty array.
std::string list_text_to_json(const std::string& text, bool strings);

// The fields of a JSON object one per line, "success: false", nested ones indented.
// Returns the input unchanged when it is not an object or a list.
std::string json_tree(const std::string& json);

// Re-indent a JSON string for display.  Returns the input unchanged when it is
// not valid JSON.
std::string pretty_json(const std::string& json);

}   // namespace spectra::adapters::ros2::msg_codec
