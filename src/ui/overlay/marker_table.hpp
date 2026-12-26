#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstddef>
    #include <string>
    #include <vector>

    #include "data_marker.hpp"

namespace spectra
{

// The data tips @p rows of @p markers (figure_marker_indices()) as a table, one line
// per tip: the series, x and y with every digit they have, and dx and dy from the tip
// with DataMarker::reference, else from the first one.  A tip whose x is a date and one
// whose x is a number have no dx; dx between dates is in seconds.  @p sep is '\t' for
// the clipboard or ',' for a CSV file, whose names are quoted where that needs it.
std::string marker_table(const std::vector<DataMarker>& markers,
                         const std::vector<size_t>&     rows,
                         char                           sep);

// Position in @p rows of the tip the differences of marker_table() count from.
size_t marker_reference(const std::vector<DataMarker>& markers, const std::vector<size_t>& rows);

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
