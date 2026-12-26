#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/filter_dialog.hpp"

    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/series.hpp>

    #include <algorithm>
    #include <cmath>
    #include <format>
    #include <utility>

    #include "core/stored_samples.hpp"
    #include "ui/commands/filter_transform.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/custom_transform_dialog.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/preview_plot.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

using data::FilterKind;
using data::FilterSettings;

namespace
{

// 1, 2 or 5 times a power of ten, not above `v`.
double round_down(double v)
{
    if (!(v > 0.0) || !std::isfinite(v))
        return 1.0;
    const double power = std::pow(10.0, std::floor(std::log10(v)));
    const double lead  = v / power;
    return (lead >= 5.0 ? 5.0 : lead >= 2.0 ? 2.0 : 1.0) * power;
}

// With three digits.
double rounded(double v)
{
    if (!(v > 0.0) || !std::isfinite(v))
        return v;
    const double power = std::pow(10.0, 2.0 - std::floor(std::log10(v)));
    return std::round(v * power) / power;
}

// "0.055 s", "3.2 ms"
std::string duration(double seconds)
{
    if (seconds >= 1.0 || seconds <= 0.0)
        return std::format("{:.3g} s", seconds);
    if (seconds >= 1e-3)
        return std::format("{:.3g} ms", seconds * 1e3);
    return std::format("{:.3g} us", seconds * 1e6);
}

// What it does, and whether the result is late.
const char* explain(const FilterSettings& s)
{
    switch (s.kind)
    {
        case FilterKind::MovingAverage:
            return "The mean of the samples in a window around each one. No delay.";
        case FilterKind::Median:
            return "The median of the samples in a window around each one: takes single spikes "
                   "out and keeps steps. No delay.";
        case FilterKind::Gaussian:
            return "The mean around each sample, in which near ones count more. The width is "
                   "the standard deviation. No delay.";
        case FilterKind::Exponential:
            return "Follows the signal with a time constant and uses the past only, so the "
                   "result is late by about that time.";
        case FilterKind::LowPass:
            return s.zero_phase ? "Keeps what is slower than the cutoff (second order, there and "
                                  "back). No delay."
                                : "Keeps what is slower than the cutoff (second order). The "
                                  "result is late, as in a real-time filter.";
        case FilterKind::HighPass:
            return s.zero_phase ? "Keeps what is faster than the cutoff (second order, there and "
                                  "back). No delay."
                                : "Keeps what is faster than the cutoff (second order), as a "
                                  "real-time filter does.";
        case FilterKind::BandStop:
            return s.zero_phase ? "Takes the frequency out, and what is within half the width of "
                                  "it. No delay."
                                : "Takes the frequency out, and what is within half the width of "
                                  "it, as a real-time filter does.";
        case FilterKind::Detrend:
            break;
    }
    return "Takes off the straight line that fits the series best.";
}

// A number that must be more than 0: what is typed counts at once.
bool positive_field(const char* id, double& value, double step, float width, const char* unit)
{
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::InputDouble(id, &value, step, 10.0 * step, "%.6g");
    if (unit)
    {
        ImGui::SameLine();
        ImGui::TextUnformatted(unit);
    }
    return changed;
}

void label(const char* text, float width)
{
    ImGui::AlignTextToFramePadding();
    const float left = ImGui::GetCursorPosX();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(left + width);
}

}   // namespace

void FilterDialog::open(FilterKind kind)
{
    settings_.kind   = kind;
    choose_defaults_ = true;
    open_            = true;
    focus_           = true;
    problem_.clear();
}

void FilterDialog::close()
{
    open_    = false;
    preview_ = {};
    preview_key_.clear();
}

FilterSettings FilterDialog::settings() const
{
    FilterSettings s = settings_;
    // A window around a sample has as many before it as after it.
    if ((s.kind == FilterKind::MovingAverage || s.kind == FilterKind::Median) && s.in_samples
        && s.window > 0.0)
        s.window = 2.0 * std::floor(s.window / 2.0) + 1.0;
    return s;
}

void FilterDialog::set_settings(const FilterSettings& settings)
{
    settings_         = settings;
    choose_defaults_  = false;
    typed_frequency() = settings.frequency;
}

double& FilterDialog::typed_frequency()
{
    return settings_.kind == FilterKind::BandStop ? typed_stop_ : typed_cutoff_;
}

void FilterDialog::choose_defaults(double step)
{
    choose_defaults_ = false;
    if (data::filter_has_window(settings_.kind))
    {
        settings_.in_samples = true;
        settings_.window     = settings_.kind == FilterKind::MovingAverage ? 11.0
                               : settings_.kind == FilterKind::Median      ? 5.0
                               : settings_.kind == FilterKind::Gaussian    ? 3.0
                                                                           : 10.0;
        return;
    }
    if (!(step > 0.0))
        return;
    if (const double typed = typed_frequency(); typed > 0.0 && typed * step < 0.45)
    {
        settings_.frequency = typed;
        return;
    }
    settings_.frequency = settings_.kind == FilterKind::BandStop && step < 1.0 / 120.0
                              ? 50.0
                              : round_down(0.1 / step);
    settings_.width     = round_down(settings_.frequency * 0.1);
}

FilterDialog::Preview FilterDialog::make_preview(const SeriesTransformTarget& target,
                                                 double                       seconds_per_x) const
{
    Preview           p;
    const Series&     s = *target.series;
    const auto        x = detail::stored_x(s);
    const auto        y = detail::stored_y(s);
    const std::size_t n = std::min(x.size(), y.size());

    // What the plot shows; samples that are not in the order of x: all.
    std::size_t begin  = 0;
    std::size_t end    = n;
    const auto  sorted = [&]
    {
        if (const auto* line = dynamic_cast<const LineSeries*>(&s))
            return line->x_is_sorted();
        const auto* scatter = dynamic_cast<const ScatterSeries*>(&s);
        return scatter && scatter->x_is_sorted();
    }();
    if (sorted)
    {
        const AxisLimits view = target.axes->x_limits();
        const auto       in   = x.first(n);
        begin                 = in.lower_bound(std::min(view.min, view.max) - s.x_offset());
        end                   = in.upper_bound(std::max(view.min, view.max) - s.x_offset());
        if (begin >= end)
        {
            begin = 0;
            end   = n;
        }
    }
    p.visible = end - begin;
    p.longer  = p.visible > Preview::MAX_SAMPLES;
    end       = std::min(end, begin + Preview::MAX_SAMPLES);
    // The filter needs what is next to the view too.
    const std::size_t margin = std::min<std::size_t>(p.visible + 1000, Preview::MAX_SAMPLES);
    const std::size_t from   = begin - std::min(begin, margin);
    const std::size_t to     = std::min(n, end + margin);

    std::vector<double> filtered;
    const auto          part_x = x.subview(from, to - from);
    const bool          ok     = data::apply_filter(settings(),
                                       seconds_per_x,
                                       part_x,
                                       y.subview(from, to - from),
                                       filtered,
                                       p.problem);
    p.x.reserve(end - begin);
    p.source.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i)
    {
        p.x.push_back(x[i] - x[begin]);
        p.source.push_back(y[i] + s.y_offset());
    }
    if (ok)
    {
        // The filters that keep the level of the signal keep its offset.
        const FilterKind kind   = settings_.kind;
        const double     offset = kind == FilterKind::HighPass ? 0.0 : s.y_offset();
        p.result.assign(filtered.begin() + static_cast<std::ptrdiff_t>(begin - from),
                        filtered.begin() + static_cast<std::ptrdiff_t>(end - from));
        for (double& v : p.result)
            v += offset;
    }
    std::vector<double> at;
    at.reserve(to - from);
    for (std::size_t i = 0; i < part_x.size(); ++i)
        at.push_back(part_x[i]);
    p.step = data::usual_step(at) * seconds_per_x;
    return p;
}

const FilterDialog::Preview& FilterDialog::shown_preview(const SeriesTransformTarget& target,
                                                         double                       now)
{
    const double seconds_per_x = spectrum_seconds_per_unit(
        x_time_unit(target.axes, host_.time_unit ? host_.time_unit() : SpectrumTimeUnit::Auto));
    const AxisLimits          view = target.axes->x_limits();
    const std::vector<double> key{static_cast<double>(target.series->instance_id()), seconds_per_x};
    const std::vector<double> shown{static_cast<double>(target.series->change_generation()),
                                    view.min,
                                    view.max};
    const bool                other = key != preview_key_ || preview_settings_ != settings();
    if (other || (shown != preview_view_ && now - preview_time_ > 0.25))
    {
        preview_ = make_preview(target, seconds_per_x);
        if (choose_defaults_ && preview_.step > 0.0)
        {
            choose_defaults(preview_.step);
            preview_ = make_preview(target, seconds_per_x);
        }
        preview_settings_ = settings();
        preview_key_      = key;
        preview_view_     = shown;
        preview_time_     = now;
        if (other)
            problem_.clear();
    }
    return preview_;
}

bool FilterDialog::apply()
{
    const SeriesTransformTargets targets =
        host_.targets ? host_.targets() : SeriesTransformTargets{};
    if (targets.targets.empty() || targets.needs_selection() || !host_.apply)
        return false;
    problem_ = host_.apply(targets.targets, settings());
    return problem_.empty();
}

void FilterDialog::draw_parameters(const Preview& preview)
{
    const float s       = ui::overlay_scale();
    const float label_w = 84.0f * s;
    const float field_w = 100.0f * s;

    // Which filter: the ones that have something to ask.
    label("Filter", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##filter",
                          filter_info(settings_.kind).name,
                          ImGuiComboFlags_HeightLarge))
    {
        for (const FilterInfo& info : filter_infos())
        {
            if (!filter_asks(info.kind))
                continue;
            if (ImGui::Selectable(info.name, info.kind == settings_.kind)
                && info.kind != settings_.kind)
            {
                settings_.kind   = info.kind;
                choose_defaults_ = true;
                if (preview.step > 0.0)
                    choose_defaults(preview.step);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
    ImGui::TextUnformatted(explain(settings_));
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    if (data::filter_has_window(settings_.kind))
    {
        const bool odd =
            settings_.kind == FilterKind::MovingAverage || settings_.kind == FilterKind::Median;
        label(settings_.kind == FilterKind::Gaussian      ? "Width"
              : settings_.kind == FilterKind::Exponential ? "Time"
                                                          : "Window",
              label_w);
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        positive_field("##window",
                       settings_.window,
                       !settings_.in_samples ? 0.0
                       : odd                 ? 2.0
                                             : 1.0,
                       settings_.in_samples ? 160.0f * s : field_w,
                       nullptr);
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            if (settings_.in_samples)
                settings_.window = std::max(settings_.window, 1.0);
            settings_.window = settings().window;   // shows the count that is used
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::CalcTextSize("samples").x
                                + 2.0f * ImGui::GetStyle().FramePadding.x
                                + ImGui::GetFrameHeight());
        int unit = settings_.in_samples ? 0 : 1;
        if (ImGui::Combo("##unit", &unit, "samples\0seconds\0"))
        {
            // The same window in the other unit.
            settings_.in_samples = unit == 0;
            if (preview.step > 0.0)
            {
                const double other = settings_.in_samples ? settings_.window / preview.step
                                                          : settings_.window * preview.step;
                settings_.window =
                    settings_.in_samples ? std::max(1.0, std::round(other)) : rounded(other);
                settings_.window = settings().window;
            }
        }
        if (preview.step > 0.0 && settings_.window > 0.0)
        {
            const std::string is =
                settings_.in_samples
                    ? "about " + duration(settings().window * preview.step)
                    : std::format("about {:.4g} samples", settings_.window / preview.step);
            ImGui::SameLine();
            ImGui::TextColored(ui::to_imvec4(ui::theme().text_secondary), "%s", is.c_str());
        }
    }
    else
    {
        const bool stop = settings_.kind == FilterKind::BandStop;
        label(stop ? "Frequency" : "Cutoff", label_w);
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        if (positive_field("##frequency", settings_.frequency, 0.0, field_w, "Hz"))
            typed_frequency() = settings_.frequency;
        if (stop)
        {
            label("Width", label_w);
            positive_field("##width", settings_.width, 0.0, field_w, "Hz");
        }
        label("", label_w);
        ui::widgets::checkbox_field("No delay", settings_.zero_phase);
        if (ImGui::IsItemHovered())
            ui::widgets::tooltip("Runs the filter forwards and backwards over the samples.\n"
                                 "Off: forwards only, as a filter in a real-time system");
    }
    // Hz and seconds need to know what x is counted in.
    if (host_.targets && !(data::filter_has_window(settings_.kind) && settings_.in_samples))
    {
        const auto       targets = host_.targets();
        SpectrumTimeUnit unit    = host_.time_unit ? host_.time_unit() : SpectrumTimeUnit::Auto;
        if (!targets.targets.empty()
            && ui::draw_time_unit_choice(unit, targets.targets.front().axes) && host_.set_time_unit)
            host_.set_time_unit(unit);
    }
}

void FilterDialog::draw_targets(const SeriesTransformTargets& targets)
{
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(describe_transform_targets(targets).c_str());
    ImGui::PopTextWrapPos();
    if (targets.needs_selection())
    {
        const std::string all = std::format("Select All {} Series in Plot", targets.targets.size());
        if (ImGui::Button(all.c_str()) && host_.select)
            host_.select(targets.targets);
    }
}

void FilterDialog::draw_preview(const Preview& preview)
{
    const auto& c = ui::theme();
    const float s = ui::overlay_scale();
    // Without its level the result is somewhere else: the source by its shape only.
    const bool             shape = settings_.kind == FilterKind::HighPass;
    const ui::PreviewCurve curves[]{
        {preview.x, preview.source, ui::to_imu32(c.text_secondary, 0.5f), 1.0f, false, shape},
        {std::span(preview.x).first(preview.result.size()),
         preview.result,
         ui::to_imu32(c.accent, 1.0f),
         1.5f},
    };
    ui::draw_preview_plot(ImVec2(ImGui::GetContentRegionAvail().x, 130.0f * s), curves);

    std::string note = shape ? "Grey: the series, on a scale of its own" : "Grey: the series";
    if (preview.longer)
        note +=
            std::format(", the first {} of {} samples in view", preview.x.size(), preview.visible);
    const std::string& problem = !problem_.empty() ? problem_ : preview.problem;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ui::to_imvec4(problem.empty() ? c.text_secondary : c.error));
    ImGui::TextUnformatted(problem.empty() ? note.c_str() : problem.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
}

void FilterDialog::draw()
{
    if (!open_)
        return;
    const auto& c = ui::theme();
    const float s = ui::overlay_scale();

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(display.x, display.y * 0.96f));
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (std::exchange(focus_, false))
        ImGui::SetNextWindowFocus();
    // As high as what is in it.
    ImGui::SetNextWindowSize(ImVec2(510.0f * s, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::to_imvec4(c.bg_elevated));
    ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(c.border_default));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * s, 14.0f * s));
    bool keep_open = true;
    if (ImGui::Begin("Filter###spectra_filter",
                     &keep_open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize
                         | ImGuiWindowFlags_NoSavedSettings))
    {
        ui::use_keyboard_in_dialog();
        const bool                   enter = ui::dialog_enter_pressed();
        const SeriesTransformTargets targets =
            host_.targets ? host_.targets() : SeriesTransformTargets{};
        const bool ready = !targets.targets.empty() && !targets.needs_selection();
        shown_ = std::min(shown_, targets.targets.empty() ? 0 : targets.targets.size() - 1);
        Preview none;
        if (!ready)
            none.problem = "Select a series to see what the filter does";
        const Preview& preview =
            ready ? shown_preview(targets.targets[shown_], ImGui::GetTime()) : none;

        ui::begin_dialog_body("##body");
        draw_parameters(preview);
        ImGui::Spacing();
        draw_targets(targets);
        if (ready)
        {
            if (targets.targets.size() > 1)
            {
                const auto name = [&](std::size_t i)
                {
                    const std::string& own = targets.targets[i].series->label();
                    return own.empty() ? std::format("series {}", i + 1) : own;
                };
                label("Preview", 84.0f * s);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##preview_of", name(shown_).c_str()))
                {
                    for (std::size_t i = 0; i < targets.targets.size(); ++i)
                    {
                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::Selectable(name(i).c_str(), i == shown_))
                            shown_ = i;
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
            }
            draw_preview(preview);
        }
        ImGui::Spacing();
        if (host_.output)
        {
            SeriesTransformMode mode = host_.output();
            if (ui::draw_transform_output_choice(mode) && host_.set_output)
                host_.set_output(mode);
        }
        ui::end_dialog_body();
        ImGui::Separator();
        const bool can_apply = ready && preview.problem.empty();
        const auto hit       = ui::widgets::dialog_buttons("Apply", can_apply);
        if (((hit == ui::widgets::DialogButton::Main) || (enter && can_apply)) && apply())
            keep_open = false;
        if (hit == ui::widgets::DialogButton::Cancel || ui::dialog_escape_pressed())
            keep_open = false;
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (!keep_open)
        close();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
