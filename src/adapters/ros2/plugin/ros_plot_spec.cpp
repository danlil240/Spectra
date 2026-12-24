#include "ros_plot_spec.hpp"

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace spectra::adapters::ros2
{

namespace
{
void put_encoded(std::string& out, std::string_view text)
{
    for (const char c : text)
    {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F || std::string_view("%#?&=").find(c) != std::string::npos)
            out += std::format("%{:02X}", byte);
        else
            out += c;
    }
}

std::optional<std::string> decoded(std::string_view text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '%')
        {
            out += text[i];
            continue;
        }
        unsigned byte = 0;
        if (i + 2 >= text.size())
            return std::nullopt;
        const char* end = text.data() + i + 3;
        if (const auto r = std::from_chars(text.data() + i + 1, end, byte, 16);
            r.ec != std::errc{} || r.ptr != end)
            return std::nullopt;
        out += static_cast<char>(byte);
        i += 2;
    }
    return out;
}

bool to_number(const std::string& text, double& out)
{
    const auto r = std::from_chars(text.data(), text.data() + text.size(), out);
    return r.ec == std::errc{} && r.ptr == text.data() + text.size();
}
}   // namespace

std::vector<std::pair<std::string, std::string>> RosPlotSpec::fields() const
{
    std::vector<std::pair<std::string, std::string>> out;
    if (is_expression())
    {
        for (const ExpressionInput& in : inputs)
            out.emplace_back(in.topic, in.field_path);
        return out;
    }
    if (is_xy())
        out.emplace_back(topic, x_field);
    out.emplace_back(topic, field);
    return out;
}

std::vector<std::string> RosPlotSpec::topics() const
{
    std::vector<std::string> out;
    for (auto& [name, path] : fields())
    {
        if (std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    }
    return out;
}

bool valid_scale(double scale, double offset)
{
    return std::isfinite(scale) && scale != 0.0 && std::isfinite(offset);
}

std::string plot_label(const RosPlotSpec& spec)
{
    std::string out;
    if (spec.is_expression())
        out = spec.expression;
    else
        out = spec.field.empty() ? spec.topic : spec.topic + "/" + spec.field;
    if (spec.is_xy())
        out += " vs " + spec.x_field;
    if (spec.scale != 1.0)
        out += std::format(" x {:g}", spec.scale);
    if (spec.offset > 0.0)
        out += std::format(" + {:g}", spec.offset);
    else if (spec.offset < 0.0)
        out += std::format(" - {:g}", -spec.offset);
    return out;
}

LineSeries* same_line(Axes&                                                 ax,
                      const RosPlotSpec&                                    spec,
                      const std::function<const RosPlotSpec*(LineSeries&)>& spec_of)
{
    const std::string wanted = plot_binding(spec);
    for (const auto& series : ax.series())
    {
        auto*              line  = dynamic_cast<LineSeries*>(series.get());
        const RosPlotSpec* shown = line ? spec_of(*line) : nullptr;
        if (!shown || plot_binding(*shown) != wanted)
            continue;
        line->visible(true);
        return line;
    }
    return nullptr;
}

std::string plot_binding(const RosPlotSpec& spec)
{
    std::string out = std::string(kPlotBindingScheme) + "://";
    put_encoded(out, spec.topic);
    char       separator = '?';
    const auto put       = [&](std::string_view key, std::string_view value)
    {
        out += std::exchange(separator, '&');
        put_encoded(out, key);
        out += '=';
        put_encoded(out, value);
    };
    for (const ExpressionInput& in : spec.inputs)
        put(in.variable, in.topic + ":" + in.field_path);
    if (spec.is_xy())
        put("x", spec.x_field);
    if (spec.time != TimeSource::Receive)
        put("time", time_source_name(spec.time));
    if (spec.scale != 1.0)
        put("scale", std::format("{}", spec.scale));
    if (spec.offset != 0.0)
        put("offset", std::format("{}", spec.offset));
    out += '#';
    put_encoded(out, spec.is_expression() ? spec.expression : spec.field);
    return out;
}

std::optional<RosPlotSpec> parse_plot_binding(std::string_view uri)
{
    const std::string scheme = std::string(kPlotBindingScheme) + "://";
    if (!uri.starts_with(scheme))
        return std::nullopt;
    uri.remove_prefix(scheme.size());
    const size_t hash = uri.find('#');
    if (hash == std::string_view::npos)
        return std::nullopt;
    const auto             last  = decoded(uri.substr(hash + 1));
    std::string_view       query = uri.substr(0, hash);
    const std::string_view name  = query.substr(0, query.find('?'));
    query.remove_prefix(std::min(query.size(), name.size() + 1));
    const auto topic = decoded(name);
    if (!last || !topic)
        return std::nullopt;

    RosPlotSpec spec;
    spec.topic                                      = *topic;
    (topic->empty() ? spec.expression : spec.field) = *last;
    while (!query.empty())
    {
        const std::string_view part = query.substr(0, query.find('&'));
        query.remove_prefix(std::min(query.size(), part.size() + 1));
        const size_t equals = part.find('=');
        if (equals == std::string_view::npos)
            return std::nullopt;
        const auto key   = decoded(part.substr(0, equals));
        const auto value = decoded(part.substr(equals + 1));
        if (!key || !value)
            return std::nullopt;
        if (key->starts_with('$'))
        {
            const size_t colon = value->find(':');
            if (colon == std::string::npos)
                return std::nullopt;
            spec.inputs.push_back({*key, value->substr(0, colon), value->substr(colon + 1), {}});
        }
        else if (*key == "x")
            spec.x_field = *value;
        else if (*key == "time")
            spec.time = time_source_from_name(*value);
        else if ((*key == "scale" && !to_number(*value, spec.scale))
                 || (*key == "offset" && !to_number(*value, spec.offset)))
            return std::nullopt;
        // Other keys are of a newer version.
    }
    if (spec.is_expression() == spec.inputs.empty() || (topic->empty() && last->empty())
        || !valid_scale(spec.scale, spec.offset))
        return std::nullopt;
    return spec;
}

}   // namespace spectra::adapters::ros2
