#include "ui/commands/transform_commands.hpp"

#include <cctype>
#include <set>
#include <string_view>
#include <utility>

#include "ui/commands/command_registry.hpp"
#include "ui/commands/filter_transform.hpp"
#include "ui/commands/series_transform.hpp"

namespace spectra
{

namespace
{

constexpr std::string_view PREFIX         = "transform.";
constexpr const char*      PLUGIN_HEADING = "Plugins";   // of transform_menu_groups()

// "CumulativeSum" -> "cumulative_sum", "FFT" -> "fft"
std::string snake_case(const std::string& name)
{
    const auto  upper = [](char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; };
    std::string out;
    for (size_t i = 0; i < name.size(); ++i)
    {
        if (i > 0 && upper(name[i]) && !upper(name[i - 1]))
            out += '_';
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
    }
    return out;
}

struct CombineCommand
{
    SeriesCombineOp op;
    const char*     id;
    const char*     label;
};
constexpr CombineCommand COMBINE[] = {
    {SeriesCombineOp::Difference, "transform.combine.difference", "Combine: Difference A - B"},
    {SeriesCombineOp::ReverseDifference,
     "transform.combine.reverse_difference",
     "Combine: Difference B - A"},
    {SeriesCombineOp::Ratio, "transform.combine.ratio", "Combine: Ratio A / B"},
    {SeriesCombineOp::Sum, "transform.combine.sum", "Combine: Sum"},
    {SeriesCombineOp::Mean, "transform.combine.mean", "Combine: Mean"},
    {SeriesCombineOp::Min, "transform.combine.minimum", "Combine: Minimum"},
    {SeriesCombineOp::Max, "transform.combine.maximum", "Combine: Maximum"},
    {SeriesCombineOp::Product, "transform.combine.product", "Combine: Product"},
    {SeriesCombineOp::Magnitude, "transform.combine.magnitude", "Combine: Magnitude"},
};

}   // namespace

std::string transform_command_id(const std::string& registry_name)
{
    const auto groups = transform_menu_groups({registry_name});
    const bool own    = !groups.empty() && groups.front().heading != PLUGIN_HEADING;
    return own ? std::string(PREFIX) + snake_case(registry_name)
               : std::string(PREFIX) + "custom." + registry_name;
}

std::string combine_command_id(SeriesCombineOp op)
{
    for (const CombineCommand& c : COMBINE)
        if (c.op == op)
            return c.id;
    return {};
}

void sync_transform_commands(CommandRegistry&                registry,
                             const std::vector<std::string>& names,
                             const TransformCommandActions&  actions)
{
    std::set<std::string> ids;
    const auto            add = [&](std::string                  id,
                         std::string                  label,
                         std::function<void()>        run,
                         std::function<std::string()> unavailable)
    {
        ids.insert(id);
        Command c;
        c.id          = std::move(id);
        c.label       = std::move(label);
        c.category    = TRANSFORM_CATEGORY;
        c.callback    = std::move(run);
        c.unavailable = std::move(unavailable);
        registry.register_command(std::move(c));
    };

    for (const TransformMenuGroup& group : transform_menu_groups(names))
        for (const TransformMenuEntry& entry : group.entries)
            add(
                transform_command_id(entry.name),
                "Transform: " + entry.label,
                [apply = actions.apply, name = entry.name]() { apply(name); },
                actions.apply_unavailable);
    for (const CombineCommand& c : COMBINE)
        add(
            c.id,
            c.label,
            [combine = actions.combine, op = c.op]() { combine(op); },
            [why = actions.combine_unavailable, op = c.op]() { return why(op); });
    for (const FilterInfo& f : filter_infos())
        add(
            f.command,
            std::string("Transform: ") + f.name + (filter_asks(f.kind) ? " Filter..." : ""),
            [filter = actions.filter, kind = f.kind]() { filter(kind); },
            filter_asks(f.kind) ? actions.dialog_unavailable : actions.apply_unavailable);
    add(TRANSFORM_FORMULA_COMMAND,
        "Transform: Custom Formula...",
        actions.custom_formula,
        actions.dialog_unavailable);

    std::vector<std::string> gone;
    for (const Command* c : registry.all_commands())
        if (c->id.starts_with(PREFIX) && !ids.contains(c->id))
            gone.push_back(c->id);
    for (const std::string& id : gone)
        registry.unregister_command(id);
}

}   // namespace spectra
