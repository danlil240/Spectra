// service_message_codec.cpp — see service_message_codec.hpp.

#include "service_message_codec.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <nlohmann/json.hpp>
#include <rosidl_runtime_c/message_type_support_struct.h>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <rosidl_typesupport_introspection_cpp/identifier.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

namespace spectra::adapters::ros2::msg_codec
{

namespace
{

using json      = nlohmann::json;
namespace intro = rosidl_typesupport_introspection_cpp;

const intro::MessageMembers* members_of(const rosidl_message_type_support_t* ts)
{
    if (!ts)
        return nullptr;
    const auto* its = get_message_typesupport_handle(ts, intro::typesupport_identifier);
    if (!its)
        return nullptr;
    return static_cast<const intro::MessageMembers*>(its->data);
}

// ---------------------------------------------------------------------------
// JSON -> value conversion
// ---------------------------------------------------------------------------

struct ScalarValue
{
    bool           b{false};
    int64_t        i{0};
    uint64_t       u{0};
    double         d{0.0};
    std::string    s;
    std::u16string w;
};

bool json_to_double(const json& v, double& out)
{
    if (v.is_number())
    {
        out = v.get<double>();
        return true;
    }
    if (v.is_boolean())
    {
        out = v.get<bool>() ? 1.0 : 0.0;
        return true;
    }
    if (v.is_string())
    {
        const std::string& s = v.get_ref<const std::string&>();
        if (s.empty())
        {
            out = 0.0;
            return true;
        }
        char*  end = nullptr;
        double d   = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || *end != '\0')
            return false;
        out = d;
        return true;
    }
    return false;
}

// An integer typed as text, without the rounding of a detour through double.
template <typename T>
bool text_to_integer(const json& v, T& out)
{
    if (!v.is_string())
        return false;
    const std::string& s  = v.get_ref<const std::string&>();
    const auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), out);
    return err == std::errc() && end == s.data() + s.size() && !s.empty();
}

// Both conversions fail on a value outside the 64-bit range instead of wrapping, and on one
// with a fraction instead of rounding.
bool json_to_int(const json& v, int64_t& out)
{
    if (v.is_number_unsigned())
    {
        const uint64_t u = v.get<uint64_t>();
        if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
            return false;
        out = static_cast<int64_t>(u);
        return true;
    }
    if (v.is_number_integer())
    {
        out = v.get<int64_t>();
        return true;
    }
    if (text_to_integer(v, out))
        return true;
    double d = 0.0;
    if (!json_to_double(v, d) || !std::isfinite(d))
        return false;
    if (d != std::trunc(d) || d < -0x1p63 || d >= 0x1p63)
        return false;
    out = static_cast<int64_t>(d);
    return true;
}

bool json_to_uint(const json& v, uint64_t& out)
{
    if (v.is_number_unsigned())
    {
        out = v.get<uint64_t>();
        return true;
    }
    if (text_to_integer(v, out))
        return true;
    if (v.is_number_integer())
        return false;   // negative: the others are unsigned numbers
    double d = 0.0;
    if (!json_to_double(v, d) || !std::isfinite(d))
        return false;
    if (d != std::trunc(d) || d < 0.0 || d >= 0x1p64)
        return false;
    out = static_cast<uint64_t>(d);
    return true;
}

template <typename T, typename V>
bool fits(V value)
{
    return value >= std::numeric_limits<T>::min() && value <= std::numeric_limits<T>::max();
}

// The value is in the range of the field's own type, so storing it does not change it.
bool in_range(uint8_t type_id, int64_t i, uint64_t u, double d)
{
    switch (type_id)
    {
        case intro::ROS_TYPE_BYTE:
        case intro::ROS_TYPE_CHAR:
        case intro::ROS_TYPE_UINT8:
            return u <= std::numeric_limits<uint8_t>::max();
        case intro::ROS_TYPE_UINT16:
            return u <= std::numeric_limits<uint16_t>::max();
        case intro::ROS_TYPE_UINT32:
            return u <= std::numeric_limits<uint32_t>::max();
        case intro::ROS_TYPE_INT8:
            return fits<int8_t>(i);
        case intro::ROS_TYPE_INT16:
            return fits<int16_t>(i);
        case intro::ROS_TYPE_INT32:
            return fits<int32_t>(i);
        case intro::ROS_TYPE_FLOAT:
            return !std::isfinite(d)
                   || std::abs(d) <= static_cast<double>(std::numeric_limits<float>::max());
        default:
            return true;
    }
}

bool json_to_bool(const json& v, bool& out)
{
    if (v.is_boolean())
    {
        out = v.get<bool>();
        return true;
    }
    if (v.is_string())
    {
        const std::string& s = v.get_ref<const std::string&>();
        if (s == "true" || s == "True" || s == "1")
        {
            out = true;
            return true;
        }
        if (s == "false" || s == "False" || s == "0" || s.empty())
        {
            out = false;
            return true;
        }
        return false;
    }
    double d = 0.0;
    if (!json_to_double(v, d))
        return false;
    out = d != 0.0;
    return true;
}

bool is_unsigned_type(uint8_t t)
{
    return t == intro::ROS_TYPE_BYTE || t == intro::ROS_TYPE_CHAR || t == intro::ROS_TYPE_UINT8
           || t == intro::ROS_TYPE_UINT16 || t == intro::ROS_TYPE_UINT32
           || t == intro::ROS_TYPE_UINT64;
}

bool is_string_type(uint8_t t)
{
    return t == intro::ROS_TYPE_STRING || t == intro::ROS_TYPE_WSTRING;
}

bool convert_scalar(uint8_t type_id, const json& v, ScalarValue& out)
{
    if (type_id == intro::ROS_TYPE_BOOL)
        return json_to_bool(v, out.b);
    if (type_id == intro::ROS_TYPE_FLOAT || type_id == intro::ROS_TYPE_DOUBLE)
        return json_to_double(v, out.d) && in_range(type_id, 0, 0, out.d);
    if (type_id == intro::ROS_TYPE_STRING)
    {
        out.s = v.is_string() ? v.get<std::string>() : v.dump();
        return true;
    }
    if (type_id == intro::ROS_TYPE_WSTRING)
    {
        const std::string s = v.is_string() ? v.get<std::string>() : v.dump();
        out.w.clear();
        for (unsigned char c : s)
            out.w.push_back(static_cast<char16_t>(c));
        return true;
    }
    if (is_unsigned_type(type_id))
        return json_to_uint(v, out.u) && in_range(type_id, 0, out.u, 0.0);
    return json_to_int(v, out.i) && in_range(type_id, out.i, 0, 0.0);
}

// Write a converted scalar into `dst` (points at a value of the field's C++ type).
bool store_scalar(uint8_t type_id, const ScalarValue& v, void* dst)
{
    switch (type_id)
    {
        case intro::ROS_TYPE_BOOL:
            *static_cast<bool*>(dst) = v.b;
            return true;
        case intro::ROS_TYPE_BYTE:
        case intro::ROS_TYPE_UINT8:
        case intro::ROS_TYPE_CHAR:
            *static_cast<uint8_t*>(dst) = static_cast<uint8_t>(v.u);
            return true;
        case intro::ROS_TYPE_INT8:
            *static_cast<int8_t*>(dst) = static_cast<int8_t>(v.i);
            return true;
        case intro::ROS_TYPE_UINT16:
            *static_cast<uint16_t*>(dst) = static_cast<uint16_t>(v.u);
            return true;
        case intro::ROS_TYPE_INT16:
            *static_cast<int16_t*>(dst) = static_cast<int16_t>(v.i);
            return true;
        case intro::ROS_TYPE_UINT32:
            *static_cast<uint32_t*>(dst) = static_cast<uint32_t>(v.u);
            return true;
        case intro::ROS_TYPE_INT32:
            *static_cast<int32_t*>(dst) = static_cast<int32_t>(v.i);
            return true;
        case intro::ROS_TYPE_UINT64:
            *static_cast<uint64_t*>(dst) = v.u;
            return true;
        case intro::ROS_TYPE_INT64:
            *static_cast<int64_t*>(dst) = v.i;
            return true;
        case intro::ROS_TYPE_FLOAT:
            *static_cast<float*>(dst) = static_cast<float>(v.d);
            return true;
        case intro::ROS_TYPE_DOUBLE:
            *static_cast<double*>(dst) = v.d;
            return true;
        case intro::ROS_TYPE_STRING:
            *static_cast<std::string*>(dst) = v.s;
            return true;
        case intro::ROS_TYPE_WSTRING:
            *static_cast<std::u16string*>(dst) = v.w;
            return true;
        default:
            return false;
    }
}

// Find the value for a dotted path: first as a flat key, then through nested objects.
const json* lookup(const json& obj, const std::string& path)
{
    if (!obj.is_object())
        return nullptr;
    auto it = obj.find(path);
    if (it != obj.end())
        return &*it;
    const json* cur   = &obj;
    std::size_t start = 0;
    while (start <= path.size())
    {
        const std::size_t dot  = path.find('.', start);
        const std::string part = path.substr(start, dot == std::string::npos ? dot : dot - start);
        if (!cur->is_object())
            return nullptr;
        auto f = cur->find(part);
        if (f == cur->end())
            return nullptr;
        cur = &*f;
        if (dot == std::string::npos)
            return cur;
        start = dot + 1;
    }
    return nullptr;
}

bool fill_members(const intro::MessageMembers* mm,
                  uint8_t*                     base,
                  const std::string&           prefix,
                  const json&                  src,
                  std::string&                 error);

const intro::MessageMember* find_member(const intro::MessageMembers* mm, std::string_view name)
{
    for (uint32_t i = 0; i < mm->member_count_; ++i)
    {
        if (name == mm->members_[i].name_)
            return &mm->members_[i];
    }
    return nullptr;
}

// Every key of `obj`, which may be a dotted path, names a field of the message; what is
// given for a nested message is an object.
bool check_keys(const intro::MessageMembers* mm, const json& obj, std::string& error)
{
    for (const auto& [key, value] : obj.items())
    {
        const intro::MessageMembers* in    = mm;
        std::string_view             rest  = key;
        const intro::MessageMember*  field = nullptr;
        while (in != nullptr)
        {
            const size_t           dot  = rest.find('.');
            const std::string_view name = rest.substr(0, dot);
            field                       = find_member(in, name);
            if (field == nullptr)
            {
                error = "No field '" + std::string(name) + "' in " + in->message_name_;
                return false;
            }
            const bool nested = field->type_id_ == intro::ROS_TYPE_MESSAGE && !field->is_array_;
            if (!nested && dot != std::string_view::npos)
            {
                error = "Field '" + std::string(rest.substr(0, dot)) + "' has no fields of its own";
                return false;
            }
            in = nested ? members_of(field->members_) : nullptr;
            if (dot == std::string_view::npos)
                break;
            rest.remove_prefix(dot + 1);
        }
        if (in == nullptr)
            continue;   // a value
        if (!value.is_object())
        {
            error = "Field '" + key + "': " + value.dump() + " is not an object with fields";
            return false;
        }
        if (!check_keys(in, value, error))
            return false;
    }
    return true;
}

// All of a message from an object; also one element of a list of messages.
bool fill_object(const intro::MessageMembers* mm,
                 uint8_t*                     base,
                 const json&                  src,
                 std::string&                 error)
{
    if (!src.is_object())
    {
        error = src.dump() + " is not an object with fields";
        return false;
    }
    return check_keys(mm, src, error) && fill_members(mm, base, "", src, error);
}

bool fill_array(const intro::MessageMember& m,
                uint8_t*                    field,
                const std::string&          path,
                const json&                 arr,
                std::string&                error)
{
    if (!arr.is_array())
    {
        error = "Field '" + path + "': " + arr.dump() + " is not a list";
        return false;
    }

    const std::size_t count = arr.size();
    if (m.array_size_ > 0 && count > m.array_size_)
    {
        error = "Field '" + path + "': " + std::to_string(count) + " values, but it holds "
                + std::to_string(m.array_size_);
        return false;
    }
    if (m.resize_function)
        m.resize_function(field, count);
    else if (!m.size_function)
        return true;

    for (std::size_t i = 0; i < count; ++i)
    {
        if (m.type_id_ == intro::ROS_TYPE_MESSAGE)
        {
            const auto* nested = members_of(m.members_);
            if (!nested || !m.get_function)
                continue;
            auto* elem = static_cast<uint8_t*>(m.get_function(field, i));
            if (!elem)
                continue;
            if (!fill_object(nested, elem, arr[i], error))
            {
                error = path + "[" + std::to_string(i) + "]: " + error;
                return false;
            }
            continue;
        }
        if (!m.assign_function)
            continue;
        ScalarValue sv;
        if (!convert_scalar(m.type_id_, arr[i], sv))
        {
            error = "Field '" + path + "[" + std::to_string(i) + "]': value does not fit type";
            return false;
        }
        if (is_string_type(m.type_id_))
        {
            if (m.type_id_ == intro::ROS_TYPE_STRING)
                m.assign_function(field, i, &sv.s);
            else
                m.assign_function(field, i, &sv.w);
        }
        else
        {
            alignas(8) unsigned char tmp[8]{};
            store_scalar(m.type_id_, sv, tmp);
            m.assign_function(field, i, tmp);
        }
    }
    return true;
}

bool fill_members(const intro::MessageMembers* mm,
                  uint8_t*                     base,
                  const std::string&           prefix,
                  const json&                  src,
                  std::string&                 error)
{
    for (uint32_t i = 0; i < mm->member_count_; ++i)
    {
        const auto&       m     = mm->members_[i];
        const std::string path  = prefix.empty() ? m.name_ : prefix + "." + m.name_;
        uint8_t*          field = base + m.offset_;

        if (m.is_array_)
        {
            if (const json* v = lookup(src, path))
                if (!fill_array(m, field, path, *v, error))
                    return false;
            continue;
        }

        if (m.type_id_ == intro::ROS_TYPE_MESSAGE)
        {
            const auto* nested = members_of(m.members_);
            if (!nested)
            {
                error = "Field '" + path + "': nested type has no introspection support";
                return false;
            }
            if (!fill_members(nested, field, path, src, error))
                return false;
            continue;
        }

        const json* v = lookup(src, path);
        if (!v)
            continue;
        ScalarValue sv;
        if (!convert_scalar(m.type_id_, *v, sv) || !store_scalar(m.type_id_, sv, field))
        {
            error = "Field '" + path + "': value " + v->dump() + " does not fit its type";
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// value -> JSON
// ---------------------------------------------------------------------------

json read_scalar(uint8_t type_id, const void* p)
{
    switch (type_id)
    {
        case intro::ROS_TYPE_BOOL:
            return *static_cast<const bool*>(p);
        case intro::ROS_TYPE_BYTE:
        case intro::ROS_TYPE_UINT8:
        case intro::ROS_TYPE_CHAR:
            return static_cast<unsigned>(*static_cast<const uint8_t*>(p));
        case intro::ROS_TYPE_INT8:
            return static_cast<int>(*static_cast<const int8_t*>(p));
        case intro::ROS_TYPE_UINT16:
            return *static_cast<const uint16_t*>(p);
        case intro::ROS_TYPE_INT16:
            return *static_cast<const int16_t*>(p);
        case intro::ROS_TYPE_UINT32:
            return *static_cast<const uint32_t*>(p);
        case intro::ROS_TYPE_INT32:
            return *static_cast<const int32_t*>(p);
        case intro::ROS_TYPE_UINT64:
            return *static_cast<const uint64_t*>(p);
        case intro::ROS_TYPE_INT64:
            return *static_cast<const int64_t*>(p);
        case intro::ROS_TYPE_FLOAT:
            return static_cast<double>(*static_cast<const float*>(p));
        case intro::ROS_TYPE_DOUBLE:
            return *static_cast<const double*>(p);
        case intro::ROS_TYPE_STRING:
            return *static_cast<const std::string*>(p);
        case intro::ROS_TYPE_WSTRING:
        {
            std::string out;
            for (char16_t c : *static_cast<const std::u16string*>(p))
                out.push_back(c < 128 ? static_cast<char>(c) : '?');
            return out;
        }
        default:
            return nullptr;
    }
}

json read_members(const intro::MessageMembers* mm, const uint8_t* base, std::size_t max_elems);

json read_array(const intro::MessageMember& m, const uint8_t* field, std::size_t max_elems)
{
    json arr = json::array();
    if (!m.size_function)
        return arr;
    const std::size_t n   = m.size_function(field);
    const std::size_t cap = std::min(n, max_elems);
    for (std::size_t i = 0; i < cap; ++i)
    {
        if (m.type_id_ == intro::ROS_TYPE_MESSAGE)
        {
            const auto* nested = members_of(m.members_);
            if (!nested || !m.get_const_function)
                break;
            const auto* elem = static_cast<const uint8_t*>(m.get_const_function(field, i));
            arr.push_back(elem ? read_members(nested, elem, max_elems) : json(nullptr));
        }
        else if (m.fetch_function)
        {
            if (m.type_id_ == intro::ROS_TYPE_STRING)
            {
                std::string s;
                m.fetch_function(field, i, &s);
                arr.push_back(std::move(s));
            }
            else if (m.type_id_ == intro::ROS_TYPE_WSTRING)
            {
                std::u16string s;
                m.fetch_function(field, i, &s);
                arr.push_back(read_scalar(m.type_id_, &s));
            }
            else
            {
                alignas(8) unsigned char tmp[8]{};
                m.fetch_function(field, i, tmp);
                arr.push_back(read_scalar(m.type_id_, tmp));
            }
        }
    }
    if (n > cap)
        arr.push_back("... (" + std::to_string(n - cap) + " more)");
    return arr;
}

json read_members(const intro::MessageMembers* mm, const uint8_t* base, std::size_t max_elems)
{
    json obj = json::object();
    for (uint32_t i = 0; i < mm->member_count_; ++i)
    {
        const auto&    m     = mm->members_[i];
        const uint8_t* field = base + m.offset_;
        if (is_placeholder_field(m.name_))
            continue;
        if (m.is_array_)
            obj[m.name_] = read_array(m, field, max_elems);
        else if (m.type_id_ == intro::ROS_TYPE_MESSAGE)
        {
            const auto* nested = members_of(m.members_);
            obj[m.name_]       = nested ? read_members(nested, field, max_elems) : json(nullptr);
        }
        else
            obj[m.name_] = read_scalar(m.type_id_, field);
    }
    return obj;
}

}   // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

const rosidl_message_type_support_t* load_introspection_type_support(const std::string& type_name)
{
    // "pkg/folder/Name"
    const auto s1 = type_name.find('/');
    if (s1 == std::string::npos)
        return nullptr;
    const auto s2 = type_name.find('/', s1 + 1);
    if (s2 == std::string::npos)
        return nullptr;
    const std::string pkg    = type_name.substr(0, s1);
    const std::string folder = type_name.substr(s1 + 1, s2 - s1 - 1);
    const std::string name   = type_name.substr(s2 + 1);
    if (pkg.empty() || folder.empty() || name.empty())
        return nullptr;

    const std::string lib_name = "lib" + pkg + "__rosidl_typesupport_introspection_cpp.so";
    void*             handle   = dlopen(lib_name.c_str(), RTLD_LAZY | RTLD_GLOBAL);
    if (!handle)
        return nullptr;

    const std::string sym =
        "rosidl_typesupport_introspection_cpp__get_message_type_support_handle__" + pkg + "__"
        + folder + "__" + name;
    using GetFn = const rosidl_message_type_support_t* (*)();
    auto fn     = reinterpret_cast<GetFn>(dlsym(handle, sym.c_str()));
    return fn ? fn() : nullptr;
}

MessageBuffer::MessageBuffer(const rosidl_message_type_support_t* ts) : ts_(ts)
{
    const auto* mm = members_of(ts);
    if (!mm || mm->size_of_ == 0 || !mm->init_function)
        return;
    storage_.reset(new unsigned char[mm->size_of_]);
    std::memset(storage_.get(), 0, mm->size_of_);
    mm->init_function(storage_.get(), rosidl_runtime_cpp::MessageInitialization::ALL);
}

MessageBuffer::~MessageBuffer()
{
    if (!storage_)
        return;
    const auto* mm = members_of(ts_);
    if (mm && mm->fini_function)
        mm->fini_function(storage_.get());
}

bool fill_message(const rosidl_message_type_support_t* ts,
                  void*                                msg,
                  const std::string&                   request_json,
                  std::string&                         error)
{
    const auto* mm = members_of(ts);
    if (!mm || !msg)
    {
        error = "Message type has no introspection support";
        return false;
    }
    json src = json::object();
    if (!request_json.empty())
    {
        src = json::parse(request_json, nullptr, /*allow_exceptions=*/false);
        if (src.is_discarded() || !src.is_object())
        {
            error = "Request is not a valid JSON object";
            return false;
        }
    }
    return fill_object(mm, static_cast<uint8_t*>(msg), src, error);
}

std::string message_to_json(const rosidl_message_type_support_t* ts,
                            const void*                          msg,
                            std::size_t                          max_array_elements)
{
    const auto* mm = members_of(ts);
    if (!mm || !msg)
        return "{}";
    return read_members(mm, static_cast<const uint8_t*>(msg), max_array_elements)
        .dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string list_text_to_json(const std::string& text, bool strings)
{
    const auto trim = [](std::string s)
    {
        const auto first = s.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return std::string();
        return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
    };

    std::string body  = trim(text);
    const json  whole = json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (whole.is_array())
        return body;
    if (body.size() >= 2 && body.front() == '[' && body.back() == ']')
        body = trim(body.substr(1, body.size() - 2));

    json out = json::array();
    // "{...}, {...}": messages, whose own commas do not separate elements.
    const json messages = json::parse("[" + body + "]", nullptr, /*allow_exceptions=*/false);
    if (messages.is_array()
        && std::all_of(messages.begin(),
                       messages.end(),
                       [](const json& v) { return v.is_object(); }))
        out = messages;
    else
        for (std::size_t from = 0; from <= body.size();)
        {
            const std::size_t comma = std::min(body.find(',', from), body.size());
            const std::string item  = trim(body.substr(from, comma - from));
            from                    = comma + 1;
            if (item.empty())
                continue;
            const json value = json::parse(item, nullptr, /*allow_exceptions=*/false);
            if (value.is_string() || (!strings && !value.is_discarded()))
                out.push_back(value);
            else
                out.push_back(item);   // a value that does not fit is reported by fill_message
        }
    return out.dump(-1, ' ', false, json::error_handler_t::replace);
}

static void append_tree(const json& value, const std::string& indent, std::string& out)
{
    const auto entry = [&](const std::string& head, const json& item)
    {
        out += indent + head;
        const bool list = item.is_array()
                          && std::any_of(item.begin(),
                                         item.end(),
                                         [](const json& e) { return e.is_structured(); });
        if ((item.is_object() && !item.empty()) || list)
        {
            out += '\n';
            append_tree(item, indent + "  ", out);
        }
        else
        {
            out += ' ' + item.dump(-1, ' ', false, json::error_handler_t::replace) + '\n';
        }
    };
    if (value.is_array())
    {
        for (const json& item : value)
            entry("-", item);
        return;
    }
    for (const auto& [key, item] : value.items())
        entry(key + ":", item);
}

std::string json_tree(const std::string& text)
{
    const json value = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (!value.is_structured())
        return text;
    std::string out;
    append_tree(value, "", out);
    if (!out.empty())
        out.pop_back();   // the last line break
    return out;
}

std::string pretty_json(const std::string& text)
{
    json v = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (v.is_discarded())
        return text;
    return v.dump(2, ' ', false, json::error_handler_t::replace);
}

}   // namespace spectra::adapters::ros2::msg_codec
