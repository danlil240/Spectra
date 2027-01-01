// automation_json.hpp — Shared minimal JSON helpers for automation handlers.
// Extracted from automation_server.cpp so handler groups can parse params
// and build responses without depending on the server class.

#pragma once

#include "core/json_read.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

// ── Escape helper ───────────────────────────────────────────────────

// Escape a UTF-8 string for embedding inside a JSON string literal. Multi-byte
// UTF-8 is passed through unchanged (valid JSON); every control character below
// U+0020 is escaped, and each byte that is not valid UTF-8 (a Latin-1 label)
// becomes \ufffd, so the output is always a valid JSON string body.
inline std::string json_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i)
    {
        const char c = s[i];
        if (static_cast<unsigned char>(c) >= 0x80)
        {
            const size_t n = utf8_sequence_length(s, i);
            if (n == 0)
            {
                out += "\\ufffd";
                continue;
            }
            out.append(s, i, n);
            i += n - 1;
            continue;
        }
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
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
                {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out += kHex[(static_cast<unsigned char>(c) >> 4) & 0xF];
                    out += kHex[static_cast<unsigned char>(c) & 0xF];
                }
                else
                {
                    out += c;
                }
                break;
        }
    }
    return out;
}

// ── Requests ─────────────────────────────────────────────────────────────────

// A request or an answer.  Damaged JSON is read as far as possible; an object that
// is cut off is left out.
inline JsonValue read_request(std::string_view text)
{
    return read_json(text, {.keep_unknown_escapes = true, .drop_unfinished = true});
}

// The value of `key`: a string as it is, a number or boolean as its JSON text, null
// and a missing value as no text.  A NUL becomes U+FFFD, so that none gets into
// labels, paths or C APIs.
inline std::string json_get_string(const JsonValue& json, std::string_view key)
{
    const JsonValue value = json.find(key);
    if (!value || value.is_null())
        return {};
    if (const std::optional<double> v = value.number(); v && !std::isfinite(*v))
        return std::isnan(*v) ? "nan" : *v < 0.0 ? "-inf" : "inf";
    std::optional<std::string> text = value.string();
    if (!text)
        return value.dump();
    for (size_t at = 0; (at = text->find('\0', at)) != std::string::npos;)
        text->replace(at, 1, "\xEF\xBF\xBD");
    return std::move(*text);
}

inline double json_get_number(const JsonValue& json, std::string_view key, double fb = 0.0)
{
    std::string val = json_get_string(json, key);
    if (val.empty())
        return fb;
    try
    {
        return std::stod(val);
    }
    catch (...)
    {
        return fb;
    }
}

// The nearest int when the number does not fit into one.
inline int json_get_int(const JsonValue& json, std::string_view key, int fb = 0)
{
    const double v = json_get_number(json, key, fb);
    if (std::isnan(v))
        return fb;
    return static_cast<int>(std::clamp(v,
                                       static_cast<double>(std::numeric_limits<int>::min()),
                                       static_cast<double>(std::numeric_limits<int>::max())));
}

// Reads the list of numbers `key` into @p out, which is empty when the key is
// missing.  False when an entry is no number a float can hold: leaving it out
// would move the ones after it.  @p error names the entry.
inline bool json_get_float_array(const JsonValue&    json,
                                 std::string_view    key,
                                 std::vector<float>& out,
                                 std::string&        error)
{
    out.clear();
    const std::vector<JsonValue> items = json.find(key).items();
    out.reserve(items.size());
    for (const JsonValue& item : items)
    {
        // NaN and Infinity (Python writes them) are taken, 1e99 is not.
        const std::optional<double> v = item.number();
        if (!v || (std::isfinite(*v) && std::abs(*v) > std::numeric_limits<float>::max()))
        {
            error = std::string(key) + "[" + std::to_string(out.size())
                    + "] is not a number: " + item.dump().substr(0, 40);
            return false;
        }
        out.push_back(static_cast<float>(*v));
    }
    return true;
}

inline uint64_t json_get_uint64(const JsonValue& json, std::string_view key, uint64_t fb = 0)
{
    std::string val = json_get_string(json, key);
    if (val.empty())
        return fb;
    try
    {
        return std::stoull(val);
    }
    catch (...)
    {
        return fb;
    }
}

// ── Response builders ────────────────────────────────────────────────────────

inline std::string json_ok(uint64_t id, const std::string& result_json = "{}")
{
    return "{\"id\":" + std::to_string(id) + ",\"ok\":true,\"result\":" + result_json + "}";
}

inline std::string json_error(uint64_t id, const std::string& message)
{
    return "{\"id\":" + std::to_string(id) + ",\"ok\":false,\"error\":\"" + json_escape(message)
           + "\"}";
}

}   // namespace spectra
