#pragma once

// RosExpressions — the Expression Editor of one window: finds the topic and
// field each $variable of an expression reads, in the open bag and the live
// graph, and hands finished expressions to the window as plot specs.
//
// Threading: app thread.

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ros_plot_spec.hpp"
#include "ui/expression_editor.hpp"

namespace spectra::adapters::ros2
{

class RosCore;

class RosExpressions
{
   public:
    struct Actions
    {
        // Adds the line, named `label` when not empty, to a plot: a number
        // (>= 1) of the figure on screen, or ExpressionEditor::TARGET_*.
        // Returns an error, empty when it worked.
        std::function<std::string(const RosPlotSpec&, const std::string& label, int target)> plot;
        // The number of plots in the figure on screen, and the active one (1
        // is the first; 0 when there is none).
        std::function<std::pair<int, int>()> plots;
        std::function<TimeSource()>          time_source;
    };
    RosExpressions(RosCore& core, Actions actions);

    ExpressionEditor& editor() { return editor_; }

    // The plot of `expression`, each variable bound to a short name given with
    // bind() or found as $/topic.field.  Nullopt with `error` set.
    std::optional<RosPlotSpec> resolve(const std::string& expression, std::string& error) const;

    // Gives a field a short name: "$ax" for /imu linear_acceleration.x.
    // Returns an error, empty when it worked.
    std::string bind(const VariableBindingRequest& request);

    // Inside an ImGui frame; a no-op without ImGui.
    void draw(bool* p_open);

   private:
    std::vector<std::string>                  topics() const;
    std::optional<VariableBindingRequest>     find(const std::string& variable) const;
    std::vector<ExpressionEditor::FieldEntry> field_entries() const;

    RosCore&                                      core_;
    Actions                                       actions_;
    ExpressionEditor                              editor_;
    std::map<std::string, VariableBindingRequest> names_;   // "$ax" -> its field
    std::vector<std::string>                      listed_topics_;
};

// Every numeric field of messages of `type`, as paths ("position[0]" for the
// first elements of an array); empty for an unknown type.
std::vector<std::string> plottable_fields(RosCore& core, const std::string& type);

// The topics of the open bag and the live graph, sorted, each once.
std::vector<std::string> plottable_topics(RosCore& core);

}   // namespace spectra::adapters::ros2
