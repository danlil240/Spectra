#include "transform_steps.hpp"

#include <format>
#include <locale>
#include <sstream>
#include <utility>

#include "core/data_binding.hpp"
#include "ui/commands/filter_transform.hpp"

namespace spectra
{

namespace
{

std::vector<std::string> split(const std::string& text, char at)
{
    std::vector<std::string> parts;
    std::istringstream       in(text);
    for (std::string part; std::getline(in, part, at);)
        parts.push_back(part);
    return parts;
}

// Not the user's locale: its decimal point may be a comma.
bool read_number(const std::string& text, double& out)
{
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    return static_cast<bool>(in >> out) && in.eof();
}

bool make_transform(const std::string& step, DataTransform& out)
{
    const std::vector<std::string> parts = split(step, ':');
    if (parts.empty())
        return false;
    const std::string& name  = parts[0];
    const bool         clamp = name == "Clamp";
    if (name != "Scale" && name != "Offset" && !clamp && name != "FFT")
        return parts.size() == 1 && TransformRegistry::instance().get_transform(name, out);

    double first  = 0.0;
    double second = 0.0;
    if (parts.size() < (clamp ? 3u : 2u) || !read_number(parts[1], first)
        || (clamp && !read_number(parts[2], second)))
        return false;
    TransformParams p;
    TransformType   type = TransformType::FFT;
    if (name == "Scale")
    {
        type           = TransformType::Scale;
        p.scale_factor = static_cast<decltype(p.scale_factor)>(first);
    }
    else if (name == "Offset")
    {
        type           = TransformType::Offset;
        p.offset_value = static_cast<decltype(p.offset_value)>(first);
    }
    else if (clamp)
    {
        type        = TransformType::Clamp;
        p.clamp_min = static_cast<decltype(p.clamp_min)>(first);
        p.clamp_max = static_cast<decltype(p.clamp_max)>(second);
    }
    else
    {
        p.fft_sample_rate = static_cast<decltype(p.fft_sample_rate)>(first);
        for (size_t i = 2; i < parts.size(); ++i)
        {
            p.fft_db          = p.fft_db || parts[i] == "db";
            p.fft_hann_window = p.fft_hann_window || parts[i] == "hann";
            p.fft_remove_dc   = p.fft_remove_dc || parts[i] == "dc";
        }
    }
    out = DataTransform(type, p);
    return true;
}

}   // namespace

std::string transform_step(const std::string& name, const TransformParams& p)
{
    if (name.empty() || name.find_first_of(":;") != std::string::npos)
        return {};
    if (name == "Scale")
        return std::format("Scale:{}", p.scale_factor);
    if (name == "Offset")
        return std::format("Offset:{}", p.offset_value);
    if (name == "Clamp")
        return std::format("Clamp:{}:{}", p.clamp_min, p.clamp_max);
    if (name == "FFT")
        return std::format("FFT:{}{}{}{}",
                           p.fft_sample_rate,
                           p.fft_db ? ":db" : "",
                           p.fft_hann_window ? ":hann" : "",
                           p.fft_remove_dc ? ":dc" : "");
    return name;
}

std::optional<std::string> file_binding_with_step(const std::string& source,
                                                  const std::string& step)
{
    auto binding = parse_data_binding(source);
    if (!binding || binding->scheme == BindingScheme::Topic)
        return std::nullopt;
    if (step.empty())
        return std::string();
    if (!binding->steps.empty())
        binding->steps += ';';
    binding->steps += step;
    return format_data_binding(*binding);
}

bool apply_steps(const std::string&   steps,
                 std::vector<double>& x,
                 std::vector<double>& y,
                 std::string&         error)
{
    for (const std::string& step : split(steps, ';'))
    {
        data::FilterSettings filter;
        double               seconds_per_x = 1.0;
        if (parse_filter_step(step, filter, seconds_per_x))
        {
            std::vector<double> y_out;
            if (!data::apply_filter(filter,
                                    seconds_per_x,
                                    data::SampleView(x),
                                    data::SampleView(y),
                                    y_out,
                                    error))
            {
                error = filter_suffix(filter) + ": " + error;
                return false;
            }
            y = std::move(y_out);
            continue;
        }
        DataTransform transform;
        if (!make_transform(step, transform) || !transform.is_available())
        {
            error = "the transform '" + step + "' is not available";
            return false;
        }
        std::vector<double> x_out;
        std::vector<double> y_out;
        transform.apply_y(x, y, x_out, y_out);
        x = std::move(x_out);
        y = std::move(y_out);
    }
    return true;
}

}   // namespace spectra
