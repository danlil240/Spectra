#pragma once

// render_to_file.hpp — draw a copy of a figure offscreen and write it to a file.

#include <string>

namespace spectra
{

class Figure;
struct ExportOptions;

/// Draw a copy of `figure` with a headless App of its own and write it to
/// `path` as `format` ("png", "svg", "pdf" or "html").  Blocks until the file
/// is written; needs no window.  An empty ExportOptions::theme is the headless
/// default theme.  The public spectra::render_to_file() adds the choice of
/// format by extension and the "light" default.
bool render_figure_copy(const Figure&        figure,
                        const std::string&   path,
                        const std::string&   format,
                        const ExportOptions& options);

}   // namespace spectra
