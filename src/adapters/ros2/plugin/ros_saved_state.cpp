#include "ros_saved_state.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <utility>

#include "ros_start_config.hpp"

namespace spectra::adapters::ros2
{

namespace
{
using json = nlohmann::json;

constexpr std::array<std::pair<LineStyle, const char*>, 6> kLineStyles{{
    {LineStyle::None, "none"},
    {LineStyle::Solid, "solid"},
    {LineStyle::Dashed, "dashed"},
    {LineStyle::Dotted, "dotted"},
    {LineStyle::DashDot, "dashdot"},
    {LineStyle::DashDotDot, "dashdotdot"},
}};

SeriesStyleEntry style_of(const LineSeries& line, const RosPlotSpec& spec)
{
    SeriesStyleEntry out;
    if (!line.has_auto_color())
    {
        const Color& c = line.color();
        out.has_color  = true;
        out.color      = {{c.r, c.g, c.b, c.a}};
    }
    out.width   = line.width();
    out.visible = line.visible();
    out.scale   = spec.scale;
    out.offset  = spec.offset;
    if (line.label() != plot_label(spec))
        out.label = line.label();
    for (const auto& [style, name] : kLineStyles)
    {
        if (style == line.line_style())
            out.line_style = name;
    }
    return out;
}

void apply_style(const SeriesStyleEntry& style, RosPlotSpec spec, LineSeries& line)
{
    if (style.has_color)
        line.color(Color(static_cast<float>(style.color[0]),
                         static_cast<float>(style.color[1]),
                         static_cast<float>(style.color[2]),
                         static_cast<float>(style.color[3])));
    if (style.width > 0.0)
        line.width(static_cast<float>(style.width));
    line.visible(style.visible);
    for (const auto& [value, name] : kLineStyles)
    {
        if (style.line_style == name)
            line.line_style(value);
    }
    // spectra-ros also wrote the names it gave itself, without the scale.
    spec.scale  = 1.0;
    spec.offset = 0.0;
    if (!style.label.empty() && style.label != plot_label(spec))
        line.label(style.label);
}

RosPlotSpec spec_of_entry(const SubscriptionEntry& entry)
{
    RosPlotSpec spec;
    spec.topic  = entry.topic;
    spec.field  = entry.field_path;
    spec.scale  = entry.style.scale;
    spec.offset = entry.style.offset;
    spec.time   = entry.time_source;
    if (entry.axis_mode == AxisMode::CustomAxes)
    {
        if (!entry.y_field_path.empty())
            spec.field = entry.y_field_path;
        if (entry.x_field_path != AXIS_SOURCE_TIME)
            spec.x_field = entry.x_field_path;
    }
    return spec;
}

RosPlotSpec spec_of_entry(const ExpressionEntry& entry)
{
    RosPlotSpec spec;
    spec.expression = entry.expression;
    spec.scale      = entry.style.scale;
    spec.offset     = entry.style.offset;
    spec.time       = entry.time_source;
    for (const ExpressionEntry::VarBinding& b : entry.bindings)
        spec.inputs.push_back({b.variable, b.topic, b.field_path, b.type_name});
    return spec;
}
}   // namespace

void RosSavedState::add_figures(std::vector<RosSession> figures)
{
    auto it = figures.begin();
    if (it != figures.end() && session.subscriptions.empty() && session.expressions.empty())
    {
        session.subplot_rows  = it->subplot_rows;
        session.subplot_cols  = it->subplot_cols;
        session.link_x        = it->link_x;
        session.subscriptions = std::move(it->subscriptions);
        session.expressions   = std::move(it->expressions);
        ++it;
    }
    more_figures.insert(more_figures.end(),
                        std::make_move_iterator(it),
                        std::make_move_iterator(figures.end()));
}

std::string to_text(const RosSavedState& state)
{
    json out = json::parse(RosSessionManager::serialize(state.session));
    if (state.time_source)
        out["time_source"] = time_source_name(*state.time_source);
    if (state.history_s)
        out["history_s"] = *state.history_s;
    for (const RosSession& figure : state.more_figures)
        out["more_figures"].push_back(json::parse(RosSessionManager::serialize(figure)));
    for (const RosSavedState::Line& line : state.lines)
    {
        json& saved = out["lines"].emplace_back(json{{"figure", line.figure},
                                                     {"axes", line.axes},
                                                     {"series", line.series},
                                                     {"binding", line.binding}});
        if (line.right)
            saved["right_axis"] = true;
    }
    return out.dump(2);
}

bool from_text(const std::string& text, RosSavedState& state, std::string& error)
{
    state = {};
    // The version 1 reader finds something in any text.
    const json root = json::parse(text, nullptr, false);
    if (!root.is_object())
    {
        error = "not a ROS session";
        return false;
    }
    if (!RosSessionManager::deserialize(text, state.session, error))
        return false;
    if (const auto it = root.find("time_source"); it != root.end() && it->is_string())
        state.time_source = time_source_from_name(it->get<std::string>());
    if (const auto it = root.find("history_s"); it != root.end() && it->is_number())
        state.history_s = it->get<double>();
    if (const auto it = root.find("more_figures"); it != root.end() && it->is_array())
    {
        for (const json& figure : *it)
        {
            RosSession session;
            if (RosSessionManager::deserialize(figure.dump(), session, error))
                state.more_figures.push_back(std::move(session));
        }
        error.clear();
    }
    if (const auto it = root.find("lines"); it != root.end() && it->is_array())
    {
        for (const json& line : *it)
        {
            if (line.is_object())
                state.lines.push_back({line.value("figure", size_t{0}),
                                       line.value("axes", size_t{0}),
                                       line.value("series", size_t{0}),
                                       line.value("binding", std::string{}),
                                       line.value("right_axis", false)});
        }
    }
    return true;
}

namespace
{
// The ROS lines of `axes`, in cell `slot`.
bool capture_axes(const Axes& axes, int slot, const SpecOfFn& spec_of, RosSession& session)
{
    bool any = false;
    for (const auto& s : axes.series())
    {
        const auto* line = dynamic_cast<const LineSeries*>(s.get());
        if (!line)
            continue;
        const RosPlotSpec*         spec = spec_of(*line);
        std::optional<RosPlotSpec> named;
        if (!spec && (named = parse_plot_binding(line->data_binding())))
            spec = &*named;
        if (!spec)
            continue;
        any = true;
        if (spec->is_expression())
        {
            ExpressionEntry entry;
            entry.expression   = spec->expression;
            entry.subplot_slot = slot;
            entry.right_axis   = axes.is_twin();
            entry.time_source  = spec->time;
            entry.style        = style_of(*line, *spec);
            for (const ExpressionInput& in : spec->inputs)
                entry.bindings.push_back({in.variable, in.topic, in.field_path, in.type_name});
            session.expressions.push_back(std::move(entry));
            continue;
        }
        SubscriptionEntry entry;
        entry.topic        = spec->topic;
        entry.field_path   = spec->field;
        entry.subplot_slot = slot;
        entry.right_axis   = axes.is_twin();
        entry.time_source  = spec->time;
        if (spec->is_xy())
        {
            entry.axis_mode    = AxisMode::CustomAxes;
            entry.x_field_path = spec->x_field;
            entry.y_field_path = spec->field;
        }
        entry.style = style_of(*line, *spec);
        if (const auto y = axes.explicit_ylim())
        {
            entry.y_manual = true;
            entry.y_min    = y->min;
            entry.y_max    = y->max;
        }
        session.subscriptions.push_back(std::move(entry));
    }
    return any;
}
}   // namespace

bool capture_plots(const Figure& figure, const SpecOfFn& spec_of, RosSession& session)
{
    bool any             = false;
    session.subplot_rows = figure.grid_rows();
    session.subplot_cols = figure.grid_cols();
    for (size_t i = 0; i < figure.axes().size(); ++i)
    {
        const Axes* ax   = figure.axes()[i].get();
        const int   slot = static_cast<int>(i) + 1;
        if (!ax)
            continue;
        any = capture_axes(*ax, slot, spec_of, session) || any;
        if (ax->twin())
            any = capture_axes(*ax->twin(), slot, spec_of, session) || any;
    }
    return any;
}

void build_plots(const RosSession& session, Figure& figure, const AddPlotFn& add)
{
    // Old sessions may hold a plot below the rows they name.
    const int cols    = std::clamp(session.subplot_cols, 1, kMaxGridCells);
    int       highest = 1;
    for (const SubscriptionEntry& e : session.subscriptions)
        highest = std::max(highest, e.subplot_slot);
    for (const ExpressionEntry& e : session.expressions)
        highest = std::max(highest, e.subplot_slot);
    const int rows =
        std::clamp(std::max(session.subplot_rows, (highest + cols - 1) / cols), 1, kMaxGridCells);
    for (int i = 1; i <= rows * cols; ++i)
        figure.subplot(rows, cols, i);

    const auto cell = [&](int slot) -> Axes&
    {
        if (slot >= 1)
            return figure.subplot(rows, cols, std::min(slot, rows * cols));
        // A plot of its own in spectra-ros: the first free cell.
        for (int i = 1; i <= rows * cols; ++i)
        {
            if (figure.subplot(rows, cols, i).series().empty())
                return figure.subplot(rows, cols, i);
        }
        return figure.subplot(rows, cols, 1);
    };
    const auto axes_for = [&](const auto& entry) -> Axes&
    { return entry.right_axis ? cell(entry.subplot_slot).twinx() : cell(entry.subplot_slot); };
    for (const SubscriptionEntry& entry : session.subscriptions)
    {
        Axes&             ax   = axes_for(entry);
        const RosPlotSpec spec = spec_of_entry(entry);
        if (LineSeries* line = add(spec, ax))
        {
            apply_style(entry.style, spec, *line);
            if (entry.y_manual && entry.y_min < entry.y_max)
                ax.ylim(entry.y_min, entry.y_max);
        }
    }
    for (const ExpressionEntry& entry : session.expressions)
    {
        const RosPlotSpec spec = spec_of_entry(entry);
        LineSeries*       line = add(spec, axes_for(entry));
        if (!line)
            continue;
        if (!entry.label.empty() && entry.style.label.empty())
            line->label(entry.label);
        apply_style(entry.style, spec, *line);
    }
}

}   // namespace spectra::adapters::ros2
