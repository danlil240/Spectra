#pragma once

// export_layout.hpp — `spectra --layout dash.spectra --export report.pdf today.csv`:
// draws the figures of a layout, or of a file that was saved with its data, into
// files.  No window, no dialog, no daemon.

#include <iosfwd>

namespace spectra
{

struct LaunchArgs;

// Does what --export asks for.  Prints the name of each written file to @p out,
// and to @p err why something is not possible.  Then no file is written: a
// report with a curve missing is worse than none.  Returns the exit code.
int export_layout(const LaunchArgs& args, std::ostream& out, std::ostream& err);

}   // namespace spectra
