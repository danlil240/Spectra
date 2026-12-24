#pragma once

// The "key=value;key=value" text that displays keep their settings in.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>

#include <spectra/color.hpp>

namespace spectra::adapters::ros2
{

class ConfigWriter
{
   public:
    void set(std::string_view key, std::string_view value)
    {
        if (!text_.empty())
            text_ += ';';
        text_ += key;
        text_ += '=';
        // The separator cannot be part of a name in ROS.
        std::copy_if(value.begin(),
                     value.end(),
                     std::back_inserter(text_),
                     [](char c) { return c != ';'; });
    }
    void set(std::string_view key, const char* value) { set(key, std::string_view(value)); }
    void set(std::string_view key, bool value) { set(key, std::string_view(value ? "1" : "0")); }
    void set(std::string_view key, int value) { set(key, std::to_string(value)); }
    void set(std::string_view key, float value) { set(key, std::format("{}", value)); }
    void set(std::string_view key, const spectra::Color& value)
    {
        set(key, std::format("{:.4g},{:.4g},{:.4g},{:.4g}", value.r, value.g, value.b, value.a));
    }

    const std::string& text() const { return text_; }

   private:
    std::string text_;
};

// A get() leaves the value alone when the key is missing or does not parse, so
// sessions of older and newer versions load.
class ConfigReader
{
   public:
    explicit ConfigReader(std::string_view text) : text_(text) {}

    bool get(std::string_view key, std::string& out) const
    {
        std::string_view value;
        if (!find(key, value))
            return false;
        out = value;
        return true;
    }
    bool get(std::string_view key, bool& out) const
    {
        std::string_view value;
        if (!find(key, value) || value.empty())
            return false;
        out = value != "0";
        return true;
    }
    // Numbers are clamped to [low, high].
    template <typename T>
        requires(std::is_same_v<T, int> || std::is_same_v<T, float>)
    bool get(std::string_view key, T& out, T low, T high) const
    {
        std::string_view value;
        T                number{};
        if (!find(key, value) || !parse(value, number))
            return false;
        out = std::clamp(number, low, high);
        return true;
    }
    bool get(std::string_view key, spectra::Color& out) const
    {
        std::string_view value;
        if (!find(key, value))
            return false;
        float parts[4]{};
        for (size_t i = 0; i < 4; ++i)
        {
            const size_t comma = value.find(',');
            if ((i < 3) != (comma != std::string_view::npos)
                || !parse(value.substr(0, comma), parts[i]))
                return false;
            parts[i] = std::clamp(parts[i], 0.0f, 1.0f);
            value.remove_prefix(i < 3 ? comma + 1 : value.size());
        }
        out = {parts[0], parts[1], parts[2], parts[3]};
        return true;
    }

   private:
    template <typename T>
    static bool parse(std::string_view text, T& out)
    {
        const char* end    = text.data() + text.size();
        const auto  result = std::from_chars(text.data(), end, out);
        if (result.ec != std::errc{} || result.ptr != end)
            return false;
        if constexpr (std::is_floating_point_v<T>)
            return std::isfinite(out);
        return true;
    }

    bool find(std::string_view key, std::string_view& value) const
    {
        std::string_view rest = text_;
        while (!rest.empty())
        {
            const size_t           end    = rest.find(';');
            const std::string_view item   = rest.substr(0, end);
            const size_t           equals = item.find('=');
            if (equals != std::string_view::npos && item.substr(0, equals) == key)
            {
                value = item.substr(equals + 1);
                return true;
            }
            rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        }
        return false;
    }

    std::string_view text_;
};

// The settings without the place of a display's window (window_*, dock_*).  It changes with
// the size of the main window too, so a new place is no edit.
inline std::string without_window_place(std::string_view text)
{
    std::string out;
    while (!text.empty())
    {
        const size_t           end  = text.find(';');
        const std::string_view item = text.substr(0, end);
        if (!item.starts_with("window_") && !item.starts_with("dock_"))
        {
            if (!out.empty())
                out += ';';
            out += item;
        }
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    }
    return out;
}

}   // namespace spectra::adapters::ros2
