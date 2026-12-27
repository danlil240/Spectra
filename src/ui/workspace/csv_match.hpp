#pragma once

// csv_match.hpp — which of the CSV files and logs given with a layout takes the place of
// which of its own files (`spectra --layout dash.spectra today.csv`).

#include <string>
#include <vector>

#include "workspace.hpp"

namespace spectra
{

struct CsvMatch
{
    std::string source;      // the file as the csv:// bindings name it
    std::string file;        // full path of the one that takes its place
    std::string missing{};   // the first column that is not in it ("no column 'alt'")
};

// Finds a file of @p files for the sources of the csv:// bindings among
// @p bindings.  A file fits a source when it has the columns that its bindings
// read; of several, the one of the same name, else the first in order.  Then a
// file that has the columns of only some of the bindings may take a source that
// is left.  Reads the beginning of the files.  They can be put in place one after
// another: a file that is a source too comes after the match of that source, unless
// files take each other's place.
std::vector<CsvMatch> match_csv_files(const std::vector<std::string>& bindings,
                                      const std::vector<std::string>& files);

// The same for the logs among @p files, which are not read: one takes the place of the log of
// its name, the others go to those that are left in their order, ULogs to ULogs and
// recordings to recordings.  CsvMatch::source is "" for bindings that name no log.  A log
// that is one of the layout itself has no match.
std::vector<CsvMatch> match_log_files(const std::vector<std::string>& bindings,
                                      const std::vector<std::string>& files);

// The bindings of @p data name the files of @p matches from now on, and so do
// the labels and tab titles that were made from the names of the old ones.  A file of
// another name does not get the time shift of the old one.
void use_csv_matches(WorkspaceData& data, const std::vector<CsvMatch>& matches);

}   // namespace spectra
