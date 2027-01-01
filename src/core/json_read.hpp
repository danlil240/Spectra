#pragma once

// json_read.hpp — reads the JSON of files and requests (nlohmann/json).
//
// Every reader of settings, workspaces, themes, shortcuts, layouts and automation
// requests goes through read_json().  Text that is valid JSON goes straight to the
// library.  Damaged text (a file edited by hand or cut off, a label that is not
// UTF-8, the "nan" of an old version) is put right first, so that whatever can
// still be read is read: see Mender in json_read.cpp.
//
// json.hpp is large and is only included by json_read.cpp.

#include <concepts>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

struct JsonReadOptions
{
    // An escape that JSON does not have ("\x") in a damaged text: keep its
    // backslash instead of dropping it.
    bool keep_unknown_escapes = false;
    // A text that is cut off: leave out the object or array below the top one that
    // has no end.  Otherwise only those in an array are left out.
    bool drop_unfinished = false;
};

// A value of a JSON text, or none (the key is missing).  Cheap to copy; keeps the
// text it belongs to alive.
class JsonValue
{
   public:
    JsonValue() = default;

    // True when there is a value; null is one.
    explicit operator bool() const { return node_ != nullptr; }

    bool is_null() const;
    bool is_object() const;
    bool is_array() const;
    bool is_string() const;

    // What the value holds, or nothing when it is missing or of another type.
    std::optional<bool>        boolean() const;
    std::optional<double>      number() const;   // may be NaN or infinite
    std::optional<std::string> string() const;
    // A whole number that fits into T; 1.5 and -1 for an unsigned T are none.
    template <std::integral T>
    std::optional<T> integer() const
    {
        if constexpr (std::is_unsigned_v<T>)
        {
            const auto v = unsigned_integer();
            return v && *v <= std::numeric_limits<T>::max() ? std::optional(static_cast<T>(*v))
                                                            : std::nullopt;
        }
        else
        {
            const auto v = signed_integer();
            return v && *v >= std::numeric_limits<T>::min() && *v <= std::numeric_limits<T>::max()
                       ? std::optional(static_cast<T>(*v))
                       : std::nullopt;
        }
    }

    // The value as JSON text.
    std::string dump() const;

    // ── Objects and arrays ───────────────────────────────────────────────────

    // The value of @p key of this object.
    JsonValue member(std::string_view key) const;
    // The value of @p key in this value or in anything inside it.  The one that is
    // nested least wins, the first one of several.
    JsonValue find(std::string_view key) const;

    std::vector<JsonValue>                         items() const;     // of an array
    std::vector<std::pair<std::string, JsonValue>> members() const;   // of an object

    // ── find(key) with a fallback for a missing value or one of another type ─

    std::string text(std::string_view key, std::string_view fallback = {}) const;
    // Also the fallback for a number that is not finite.
    double number(std::string_view key, double fallback) const;
    bool   flag(std::string_view key, bool fallback) const;
    // The strings of an array; its other items are left out.
    std::vector<std::string> texts(std::string_view key) const;
    // The objects of an array; its other items are left out.
    std::vector<JsonValue> objects(std::string_view key) const;

   private:
    friend JsonValue read_json(std::string_view, const JsonReadOptions&, bool*);
    explicit JsonValue(std::shared_ptr<const void> node) : node_(std::move(node)) {}

    std::optional<uint64_t> unsigned_integer() const;
    std::optional<int64_t>  signed_integer() const;

    std::shared_ptr<const void> node_;
};

// Reads @p text; no value when there is none in it or it is nested too deeply.
// @p complete (may be null) is false for a text that was cut off or that goes on
// after its end.  Never throws.
JsonValue read_json(std::string_view       text,
                    const JsonReadOptions& options  = {},
                    bool*                  complete = nullptr);

// For text that goes to the library by another way: bytes that are not UTF-8 as
// code points that no text uses, and back.
std::string json_mark_bytes(std::string_view text);
void        json_restore_bytes(std::string& text);

}   // namespace spectra
