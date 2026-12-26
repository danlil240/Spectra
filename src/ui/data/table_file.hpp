#pragma once

// table_file.hpp — which files hold a table: text, and the formats of
// table_readers.hpp.  parse_csv() reads them all.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data/table_readers.hpp"

namespace spectra
{

// For file dialogs: "*.csv", "*.npz"...  Others open too, by their content.
const std::vector<std::string>& table_file_patterns();

// The extension, lower case and without its dot, is one of those.
bool is_table_extension(std::string_view extension);

// The reader for a file that is not text, by its first bytes; null for text and
// for what cannot be read, with the reason in `error`.
using TableReader = CsvData (*)(const std::string& path, const TableRead& how);
TableReader find_table_reader(const std::string& path, std::string& error);

// What the file looks like, for a message about one that does not open: "It is a
// PNG image.", "It is text without a table of numbers.".  "" when the file can
// be opened as a table.  Reads its beginning.
std::string why_no_table(const std::string& path);

// About as many bytes as a table in memory takes work to read: the size of the
// file, or more when it is compressed.
uint64_t table_work_bytes(const std::string& path);

}   // namespace spectra
