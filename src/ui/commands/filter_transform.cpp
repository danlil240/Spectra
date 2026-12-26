#include "ui/commands/filter_transform.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <locale>
#include <sstream>
#include <string_view>
#include <utility>

namespace spectra
{

using data::FilterKind;
using data::FilterSettings;

namespace
{

constexpr FilterInfo INFOS[] = {
    {FilterKind::MovingAverage,
     "transform.moving_average",
     "Moving Average",
     "The mean of the samples in a window around each one"},
    {FilterKind::Median,
     "transform.median",
     "Median",
     "The median of the samples in a window around each one: takes spikes out, keeps steps"},
    {FilterKind::Gaussian,
     "transform.gaussian",
     "Gaussian",
     "A mean around each sample in which the near ones count more"},
    {FilterKind::Exponential,
     "transform.exponential",
     "Exponential",
     "Follows the signal with a time constant, from the past only"},
    {FilterKind::LowPass,
     "transform.low_pass",
     "Low-pass",
     "Takes out what changes faster than a frequency"},
    {FilterKind::HighPass,
     "transform.high_pass",
     "High-pass",
     "Takes out what changes slower than a frequency"},
    {FilterKind::BandStop,
     "transform.band_stop",
     "Band-stop",
     "Takes out one frequency, such as 50 Hz hum"},
    {FilterKind::Detrend,
     "transform.detrend",
     "Detrend",
     "Takes off the straight line that fits the series best"},
};

// In a step: the names stay when those of the menu change.
constexpr const char* STEP_NAMES[] = {"MovingAverage",
                                      "Median",
                                      "Gaussian",
                                      "Exponential",
                                      "LowPass",
                                      "HighPass",
                                      "BandStop",
                                      "Detrend"};

// Not the user's locale: its decimal point may be a comma.
bool read_number(const std::string& text, double& out)
{
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    return static_cast<bool>(in >> out) && in.eof();
}

}   // namespace

std::span<const FilterInfo> filter_infos()
{
    return INFOS;
}

const FilterInfo& filter_info(FilterKind kind)
{
    return *std::find_if(std::begin(INFOS),
                         std::end(INFOS) - 1,
                         [kind](const FilterInfo& i) { return i.kind == kind; });
}

bool filter_asks(FilterKind kind)
{
    return data::filter_has_window(kind) || data::filter_has_frequency(kind);
}

std::string filter_suffix(const FilterSettings& s)
{
    std::string name = filter_info(s.kind).name;
    for (char& c : name)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    if (s.kind == FilterKind::Gaussian)
        name = filter_info(s.kind).name;   // a person
    if (data::filter_has_window(s.kind))
        return std::format("{} {:.6g}{}", name, s.window, s.in_samples ? "" : " s");
    if (data::filter_has_frequency(s.kind))
        return std::format("{} {:.6g} Hz", name, s.frequency);
    return name;
}

std::string filter_step(const FilterSettings& s, double seconds_per_x)
{
    std::string step = std::format("Filter:{}", STEP_NAMES[static_cast<std::size_t>(s.kind)]);
    if (data::filter_has_window(s.kind))
        step += s.in_samples ? std::format(":{}:samples", s.window)
                             : std::format(":{}:{}", s.window, seconds_per_x);
    else if (data::filter_has_frequency(s.kind))
    {
        step += std::format(":{}", s.frequency);
        if (s.kind == FilterKind::BandStop)
            step += std::format(":{}", s.width);
        step += std::format(":{}{}", seconds_per_x, s.zero_phase ? ":both" : "");
    }
    return step;
}

bool parse_filter_step(const std::string& step, FilterSettings& s, double& seconds_per_x)
{
    std::vector<std::string> parts;
    std::istringstream       in(step);
    for (std::string part; std::getline(in, part, ':');)
        parts.push_back(part);
    if (parts.size() < 2 || parts[0] != "Filter")
        return false;
    const auto name =
        std::ranges::find_if(STEP_NAMES, [&](std::string_view n) { return n == parts[1]; });
    if (name == std::end(STEP_NAMES))
        return false;
    s             = {};
    s.kind        = static_cast<FilterKind>(name - std::begin(STEP_NAMES));
    seconds_per_x = 1.0;
    if (s.kind == FilterKind::Detrend)
        return parts.size() == 2;
    if (data::filter_has_window(s.kind))
    {
        if (parts.size() != 4 || !read_number(parts[2], s.window))
            return false;
        s.in_samples = parts[3] == "samples";
        return s.in_samples || read_number(parts[3], seconds_per_x);
    }
    const std::size_t unit = s.kind == FilterKind::BandStop ? 4 : 3;
    s.zero_phase           = parts.size() == unit + 2 && parts[unit + 1] == "both";
    return (parts.size() == unit + 1 || s.zero_phase) && read_number(parts[2], s.frequency)
           && (unit == 3 || read_number(parts[3], s.width))
           && read_number(parts[unit], seconds_per_x);
}

SeriesTransformSpec filter_transform_spec(const FilterSettings&          settings,
                                          std::shared_ptr<FilterRefusal> refusal)
{
    SeriesTransformSpec spec;
    spec.fn_at = [settings, refusal](double,
                                     double                  seconds_per_x,
                                     const data::SampleView& x,
                                     const data::SampleView& y,
                                     std::vector<double>&    x_out,
                                     std::vector<double>&    y_out)
    {
        if (!refusal->why.empty()
            || !data::apply_filter(settings, seconds_per_x, x, y, y_out, refusal->why))
            return;
        ++refusal->applied;
        x_out.reserve(y_out.size());
        x.for_each_run(0,
                       y_out.size(),
                       [&](auto run, std::size_t)
                       { x_out.insert(x_out.end(), run.begin(), run.end()); });
    };
    spec.available   = [refusal]() { return refusal->why.empty(); };
    spec.suffix      = filter_suffix(settings);
    spec.description = std::string("Filter: ") + filter_info(settings.kind).name;
    spec.step_at     = [settings](double seconds_per_x)
    { return filter_step(settings, seconds_per_x); };
    return spec;
}

}   // namespace spectra
