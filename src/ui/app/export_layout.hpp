#pragma once

// export_layout.hpp — `spectra --layout dash.spectra --export report.pdf today.csv`:
// draws the figures of a layout, or of a file that was saved with its data, into
// files.  No window, no dialog, no daemon.

#include <functional>
#include <iosfwd>
#include <memory>

namespace spectra
{

struct LaunchArgs;
class UlogBindingProvider;
namespace ui::logs
{
class LogBrowserPanel;
}

// The fields that an add-on computes from the ULogs open in @p logs, which outlive it (the roll
// in degrees of PX4's quaternion); null without one.  Called when a layout has such curves.
using LogFieldsFn =
    std::function<std::unique_ptr<UlogBindingProvider>(const ui::logs::LogBrowserPanel& logs)>;

// Does what --export asks for.  Prints the name of each written file to @p out,
// and to @p err why something is not possible.  Then no file is written: a
// report with a curve missing is worse than none.  Returns the exit code.
int export_layout(const LaunchArgs&  args,
                  std::ostream&      out,
                  std::ostream&      err,
                  const LogFieldsFn& log_fields = {});

}   // namespace spectra
