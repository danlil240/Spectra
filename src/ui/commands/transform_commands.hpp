#pragma once

// transform_commands.hpp — the Transforms menu as commands: one for each
// transform, for Low-pass, Custom Formula and each way to combine series.  So
// Ctrl+K finds them, Settings > Shortcuts gives them keys and scripts run them.

#include <functional>
#include <string>
#include <vector>

#include "ui/commands/series_combine.hpp"

namespace spectra
{

class CommandRegistry;

inline constexpr const char* TRANSFORM_CATEGORY         = "Transforms";
inline constexpr const char* TRANSFORM_LOWPASS_COMMAND  = "transform.low_pass";
inline constexpr const char* TRANSFORM_FORMULA_COMMAND  = "transform.custom_formula";

// "transform.cumulative_sum" for a transform of Spectra; one of a plugin or a
// saved formula is "transform.custom." and its name.
std::string transform_command_id(const std::string& registry_name);
// "transform.combine.sum"
std::string combine_command_id(SeriesCombineOp op);

// What the commands do, and why they cannot now ("" = they can).
struct TransformCommandActions
{
    std::function<void(const std::string& registry_name)> apply;
    std::function<std::string()>                          apply_unavailable;
    std::function<void(SeriesCombineOp)>                  combine;
    std::function<std::string(SeriesCombineOp)>           combine_unavailable;
    std::function<void()>                                 low_pass;
    std::function<void()>                                 custom_formula;
    std::function<std::string()>                          dialog_unavailable;
};

// Registers a command for each of `names` (TransformRegistry::
// available_transforms()) and the fixed ones, and removes those of transforms
// that are gone.  Call it again when the names change: a plugin was loaded or
// a formula saved.
void sync_transform_commands(CommandRegistry&                registry,
                             const std::vector<std::string>& names,
                             const TransformCommandActions&  actions);

}   // namespace spectra
