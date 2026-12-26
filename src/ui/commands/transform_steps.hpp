#pragma once

#include <optional>
#include <string>
#include <vector>

#include "math/data_transform.hpp"

namespace spectra
{

// The transforms applied to a series, as text in its data binding
// (DataBinding::steps), so that a layout applies them again to the data it
// loads.  A step is the TransformRegistry name with its parameters, several
// are joined with ';': "Scale:2.5", "Clamp:-1:5;sqrt", "FFT:0:db:hann:dc"
// (sample rate, then the options that are on).  A filter's: filter_step().

// The step of a registry transform; "" when its name does not fit.
std::string transform_step(const std::string& registry_name, const TransformParams& params = {});

// The binding of a series made from one with the binding @p source by @p step.
// "" when @p step is empty: the data cannot be read from the file again.
// Nothing when @p source is not a column of a CSV file or a field of a log.
std::optional<std::string> file_binding_with_step(const std::string& source,
                                                  const std::string& step);

// Applies @p steps to the samples.  False, with the reason in @p error, when
// one is not known here (a plugin's that is not loaded).
bool apply_steps(const std::string&   steps,
                 std::vector<double>& x,
                 std::vector<double>& y,
                 std::string&         error);

}   // namespace spectra
