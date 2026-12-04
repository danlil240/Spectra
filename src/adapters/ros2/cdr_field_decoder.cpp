// cdr_field_decoder.cpp — deserialize CDR bytes through the type support, then
// read numeric fields with the introspection accessors.

#include "cdr_field_decoder.hpp"
#include "generic_subscription_compat.hpp"

#include <cmath>
#include <cstring>
#include <exception>
#include <limits>

#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <rcutils/error_handling.h>
#include <rcpputils/shared_library.hpp>
#include <rosidl_runtime_cpp/message_initialization.hpp>
#include <rosidl_runtime_cpp/message_type_support_decl.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// CdrMessageDecoder
// ---------------------------------------------------------------------------

struct CdrMessageDecoder::Impl
{
    using Members = rosidl_typesupport_introspection_cpp::MessageMembers;

    std::shared_ptr<rcpputils::SharedLibrary>  intro_lib;
    std::shared_ptr<rcpputils::SharedLibrary>  cpp_lib;
    const Members*                             members{nullptr};
    std::unique_ptr<rclcpp::SerializationBase> serializer;
    rclcpp::SerializedMessage                  serialized;   // reused input copy
    std::vector<uint8_t>                       msg_buf;
    bool                                       msg_inited{false};

    ~Impl() { fini(); }

    void init()
    {
        if (members->init_function)
            members->init_function(msg_buf.data(), rosidl_runtime_cpp::MessageInitialization::ZERO);
        msg_inited = true;
    }

    void fini()
    {
        if (msg_inited && members && members->fini_function)
            members->fini_function(msg_buf.data());
        msg_inited = false;
    }
};

CdrMessageDecoder::CdrMessageDecoder() : impl_(std::make_unique<Impl>()) {}

CdrMessageDecoder::~CdrMessageDecoder() = default;

std::unique_ptr<CdrMessageDecoder> CdrMessageDecoder::create(const std::string& type_name)
{
    std::unique_ptr<CdrMessageDecoder> dec(new CdrMessageDecoder());
    Impl&                              d = *dec->impl_;

    const rosidl_message_type_support_t* intro_ts = nullptr;
    const rosidl_message_type_support_t* cpp_ts   = nullptr;
    try
    {
        d.intro_lib =
            rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_introspection_cpp");
        intro_ts  = sub_compat::message_typesupport_handle(type_name,
                                                          "rosidl_typesupport_introspection_cpp",
                                                          *d.intro_lib);
        d.cpp_lib = rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_cpp");
        cpp_ts =
            sub_compat::message_typesupport_handle(type_name, "rosidl_typesupport_cpp", *d.cpp_lib);
        if (!intro_ts || !cpp_ts)
            return nullptr;

        d.members = static_cast<const Impl::Members*>(intro_ts->data);
        if (!d.members || d.members->size_of_ == 0)
            return nullptr;

        d.serializer = std::make_unique<rclcpp::SerializationBase>(cpp_ts);
    }
    catch (const std::exception&)
    {
        return nullptr;
    }

    // The typesupport lookup leaves an error state behind when it tries the
    // other identifier first; clear it so a later failure is not reported as
    // an overwrite.
    rcutils_reset_error();

    d.msg_buf.assign(d.members->size_of_, 0);
    d.init();
    return dec;
}

bool CdrMessageDecoder::deserialize(std::span<const uint8_t> cdr)
{
    Impl& d = *impl_;

    // 4-byte encapsulation header (representation id + options) comes first.
    if (cdr.size() < 4)
        return false;

    // Back to a default-constructed message so nothing from the previous
    // message (or from a failed partial read) is left in the sequences.
    d.fini();
    d.init();

    try
    {
        if (d.serialized.capacity() < cdr.size())
            d.serialized.reserve(cdr.size());
        rcl_serialized_message_t& rcl = d.serialized.get_rcl_serialized_message();
        std::memcpy(rcl.buffer, cdr.data(), cdr.size());
        rcl.buffer_length = cdr.size();

        d.serializer->deserialize_message(&d.serialized, d.msg_buf.data());
    }
    catch (const std::exception&)
    {
        rcutils_reset_error();   // the failure is reported through the return value
        d.fini();
        d.init();
        return false;
    }
    return true;
}

const void* CdrMessageDecoder::message() const
{
    return impl_->msg_buf.data();
}

// ---------------------------------------------------------------------------
// Shared decode function
// ---------------------------------------------------------------------------

bool decode_cdr_fields(CdrMessageDecoder&             decoder,
                       std::span<const uint8_t>       cdr,
                       std::span<const FieldAccessor> accessors,
                       std::span<double>              out)
{
    if (out.size() < accessors.size())
        return false;
    if (!decoder.deserialize(cdr))
        return false;

    const void* msg = decoder.message();
    for (size_t i = 0; i < accessors.size(); ++i)
        out[i] = accessors[i].valid() ? accessors[i].extract_double(msg, 0)
                                      : std::numeric_limits<double>::quiet_NaN();
    return true;
}

// ---------------------------------------------------------------------------
// Path scan
// ---------------------------------------------------------------------------

std::vector<std::string> cdr_decodable_paths(const MessageSchema& schema)
{
    std::vector<std::string> paths;
    for (const auto& path : schema.numeric_paths())
    {
        const FieldDescriptor* fd = schema.find_field(path);
        if (!fd)
            continue;
        // std::vector<bool> is a bit set; the accessor cannot read it.
        if (fd->type == FieldType::Bool && fd->is_dynamic_array)
            continue;
        paths.push_back(path);
    }
    return paths;
}

}   // namespace spectra::adapters::ros2
