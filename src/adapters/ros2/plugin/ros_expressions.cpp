#include "ros_expressions.hpp"

#include <algorithm>
#include <utility>

#include "bag_player.hpp"
#include "field_path.hpp"
#include "message_introspector.hpp"
#include "ros_core.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

std::vector<std::string> plottable_topics(RosCore& core)
{
    std::vector<std::string> names;
    if (const BagPlayer* bag = core.bag_player(); bag && bag->is_open())
    {
        for (const auto& info : bag->metadata().topics)
            names.push_back(info.name);
    }
    if (core.discovery())
    {
        for (const TopicInfo& info : core.discovery()->topics())
            names.push_back(info.name);
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

std::vector<std::string> plottable_fields(RosCore& core, const std::string& type)
{
    std::vector<std::string> out;
    MessageIntrospector*     intr   = core.introspector();
    const auto               schema = intr && !type.empty() ? intr->introspect(type) : nullptr;
    if (!schema)
        return out;
    // An array lists its first elements; any other index can be typed.
    constexpr size_t kElements = 8;
    for (const std::string& path : schema->numeric_paths())
    {
        const FieldDescriptor* fd = schema->find_field(path);
        if (!fd || !fd->is_array)
        {
            out.push_back(path);
            continue;
        }
        const auto plan =
            plan_array_elements(fd->is_dynamic_array, fd->array_size, std::nullopt, kElements);
        for (size_t i = 0; i < plan.count; ++i)
            out.push_back(array_element_path(path, i));
    }
    return out;
}

RosExpressions::RosExpressions(RosCore& core, Actions actions)
    : core_(core), actions_(std::move(actions))
{
    editor_.set_on_apply(
        [this](const ExpressionEditor::ApplyRequest& request) -> std::string
        {
            std::string                      error;
            const std::optional<RosPlotSpec> spec = resolve(request.expression, error);
            return spec ? actions_.plot(*spec, request.label, request.target_slot) : error;
        });
    editor_.set_on_binding([this](const VariableBindingRequest& request) { return bind(request); });
    editor_.set_variable_resolver([this](const std::string& variable) { return find(variable); });
}

std::string RosExpressions::bind(const VariableBindingRequest& request)
{
    std::string name = request.var_name;
    if (name.empty())
        return "Give the variable a name.";
    if (name.front() != '$')
        name.insert(name.begin(), '$');
    if (!ExpressionEngine::is_valid_variable(name))
        return "\"" + name + "\" is not a valid variable name.";

    const std::string type =
        request.type_name.empty() ? core_.topic_type(request.topic) : request.type_name;
    if (type.empty())
        return "Topic " + request.topic + " is not known yet (no type).";
    MessageIntrospector* intr   = core_.introspector();
    const auto           schema = intr ? intr->introspect(type) : nullptr;
    if (!schema)
        return "Cannot read the message type " + type + ".";
    if (!intr->make_accessor(*schema, request.field_path).valid())
        return request.field_path + " is not a numeric field of " + type + ".";

    names_[name] = {name, request.topic, request.field_path, type};
    return {};
}

std::optional<VariableBindingRequest> RosExpressions::find(const std::string& variable) const
{
    if (const auto it = names_.find(variable); it != names_.end())
        return it->second;
    MessageIntrospector* intr = core_.introspector();
    if (!intr)
        return std::nullopt;
    const auto field_ok = [&](const std::string& topic, const std::string& field)
    {
        const std::string type   = core_.topic_type(topic);
        const auto        schema = type.empty() ? nullptr : intr->introspect(type);
        return schema && intr->make_accessor(*schema, field).valid();
    };
    const auto resolved = resolve_expression_variable(variable, plottable_topics(core_), field_ok);
    if (!resolved)
        return std::nullopt;
    return VariableBindingRequest{variable,
                                  resolved->topic,
                                  resolved->field_path,
                                  core_.topic_type(resolved->topic)};
}

std::optional<RosPlotSpec> RosExpressions::resolve(const std::string& expression,
                                                   std::string&       error) const
{
    ExpressionEngine    engine;
    const CompileResult compiled = engine.compile(expression);
    if (!compiled.ok)
    {
        error = compiled.error;
        return std::nullopt;
    }
    if (engine.variables().empty())
    {
        error = "The expression needs at least one $variable, such as $/imu.linear_acceleration.x.";
        return std::nullopt;
    }
    RosPlotSpec spec;
    spec.expression = expression;
    spec.time       = actions_.time_source ? actions_.time_source() : TimeSource::Receive;
    for (const std::string& variable : engine.variables())
    {
        const auto binding = find(variable);
        if (!binding)
        {
            error = "No topic and field found for " + variable
                    + ". Write it as $/topic.field, or add a binding.";
            return std::nullopt;
        }
        spec.inputs.push_back({variable, binding->topic, binding->field_path, binding->type_name});
    }
    return spec;
}

std::vector<ExpressionEditor::FieldEntry> RosExpressions::field_entries() const
{
    constexpr size_t                          kMaxEntries = 8000;
    std::vector<ExpressionEditor::FieldEntry> entries;
    for (const std::string& topic : listed_topics_)
    {
        for (const std::string& path : plottable_fields(core_, core_.topic_type(topic)))
            entries.emplace_back(topic, path);
        if (entries.size() >= kMaxEntries)
            break;
    }
    return entries;
}

void RosExpressions::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::Begin("Expression Editor", p_open))
    {
        const auto [count, active] = actions_.plots();
        editor_.set_plot_context(count, active);
        // The `$` completion list follows the topics.
        if (std::vector<std::string> now = plottable_topics(core_); now != listed_topics_)
        {
            listed_topics_ = std::move(now);
            editor_.set_field_entries(field_entries());
        }
        editor_.draw();
    }
    ImGui::End();
#else
    (void)p_open;
#endif
}

}   // namespace spectra::adapters::ros2
