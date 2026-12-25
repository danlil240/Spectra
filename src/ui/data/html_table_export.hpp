#pragma once

#include <spectra/figure.hpp>
#include <string>
#include <vector>

namespace spectra
{

// Generate an accessible HTML table representation of a figure.
//
// The output is a self-contained HTML page with a <section> per axes and in it one
// <table> per series, those on a right y axis included. Each table has proper
// <caption>, <thead> and <tbody> elements so that screen readers can navigate the data.
//
// The columns are an index and what the kind of series holds: x and y (and z) of the
// points, position and height of bars, edges and count of histogram bins, the five
// numbers of boxes and violins, both edges of a band, x, y and value of image and
// contour cells. They are named after the axis labels, and times on a date axis are
// written as dates. Series without such data (shapes, meshes, RGBA pictures, plugin
// series) get a sentence instead; their names go into @p left_out.
//
// The axes titles and axis labels are embedded in the HTML as headings so that the
// structural outline is meaningful to assistive technology.
std::string figure_to_html_table(const Figure& fig, std::vector<std::string>* left_out = nullptr);

// Write the HTML table to a file.  Returns true on success.
bool figure_to_html_table_file(const Figure&             fig,
                               const std::string&        path,
                               std::vector<std::string>* left_out = nullptr);

}   // namespace spectra
