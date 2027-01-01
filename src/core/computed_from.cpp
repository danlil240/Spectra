#include "core/computed_from.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <locale>
#include <random>
#include <sstream>
#include <system_error>
#include <utility>

#include "core/data_binding.hpp"

namespace spectra
{

namespace
{

// More curves than any figure has: a place is the size of a list.
constexpr std::size_t MAX_PLACE = 100'000;

template <typename T>
bool read_number(std::string_view text, T& out)
{
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return error == std::errc{} && end == text.data() + text.size();
}

// Not the user's locale: its decimal point may be a comma.
bool read_seconds(std::string_view text, double& out)
{
    std::istringstream in{std::string(text)};
    in.imbue(std::locale::classic());
    return in >> out && in.eof() && std::isfinite(out) && out > 0.0;
}

// "12:name"
bool read_input(std::string_view place, std::string_view text, ComputedFrom& out)
{
    ComputedFrom::Input input;
    const std::size_t   colon = text.find(':');
    if (colon == std::string_view::npos || !read_number(place, input.place)
        || input.place >= MAX_PLACE || !read_number(text.substr(0, colon), input.node)
        || input.node == 0)
        return false;
    auto name = decode_component(text.substr(colon + 1));
    if (!name)
        return false;
    input.name = std::move(*name);
    out.inputs.push_back(std::move(input));
    return true;
}

// "process:figure"
bool read_figure(std::string_view text, ComputedFrom& out)
{
    const std::size_t colon = text.find(':');
    return colon != std::string_view::npos && read_number(text.substr(0, colon), out.process)
           && read_number(text.substr(colon + 1), out.figure) && out.figure != 0;
}

bool read_text(std::string_view text, std::string& out)
{
    auto read = decode_component(text);
    if (!read || read->empty())
        return false;
    out = std::move(*read);
    return true;
}

bool read_field(std::string_view key, std::string_view value, ComputedFrom& out)
{
    if (key == "formula")
        return read_text(value, out.formula);
    if (key == "combine")
        return read_text(value, out.combine);
    if (key == "to")
        return out.to_x = value == "x";
    if (key == "seconds")
        return read_seconds(value, out.seconds_per_x);
    if (key == "of")
        return read_number(value, out.target) && out.target != 0;
    if (key == "in")
        return read_figure(value, out);
    return key.starts_with('s') && read_input(key.substr(1), value, out);
}

}   // namespace

std::uint64_t ComputedFrom::session()
{
    static const std::uint64_t number = []
    {
        std::random_device random;
        return (static_cast<std::uint64_t>(random()) << 32) | random();
    }();
    return number;
}

std::string computed_from_text(const ComputedFrom& from)
{
    std::string out = from.combine.empty() ? "formula=" + encode_component(from.formula)
                                           : "combine=" + encode_component(from.combine);
    if (from.to_x)
        out += "&to=x";
    out += std::format("&seconds={}&of={}", from.seconds_per_x, from.target);
    for (const ComputedFrom::Input& input : from.inputs)
        out += std::format("&s{}={}:{}", input.place, input.node, encode_component(input.name));
    if (from.figure != 0)
        out += std::format("&in={}:{}", from.process, from.figure);
    return out;
}

std::optional<ComputedFrom> parse_computed_from(std::string_view text)
{
    ComputedFrom out;
    while (!text.empty())
    {
        const std::string_view field  = text.substr(0, text.find('&'));
        const std::size_t      equals = field.find('=');
        if (equals == std::string_view::npos
            || !read_field(field.substr(0, equals), field.substr(equals + 1), out))
            return std::nullopt;
        text.remove_prefix(std::min(field.size() + 1, text.size()));
    }
    if (out.formula.empty() == out.combine.empty() || out.target == 0)
        return std::nullopt;
    return out;
}

std::string computed_from_scaled(const std::string& text, double factor)
{
    auto from = parse_computed_from(text);
    if (!from || from->to_x)
        return {};
    from->seconds_per_x /= factor;
    return computed_from_text(*from);
}

}   // namespace spectra
